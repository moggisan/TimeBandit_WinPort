/* UDP datagrams for network games, directly or through a TURN relay (RFC 8656).
 *
 * dg_* gives the rest of the game "peers": numbered remote addresses it can send datagrams to
 * and receive from. Directly, a peer is an IP:port. Through TURN, our socket talks only to the
 * TURN server, which holds a relayed address for us; a peer is another player's relayed address,
 * reached through a bound channel (ChannelData), so the game data itself costs 4 bytes extra. */
#include "udp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <winsock2.h>
#  include <ws2tcpip.h>
   typedef SOCKET sock_t;
#  define BAD_SOCK INVALID_SOCKET
#  define closesock closesocket
static unsigned long now_ms(void) { return GetTickCount(); }
#else
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#  include <fcntl.h>
   typedef int sock_t;
#  define BAD_SOCK (-1)
#  define closesock close
static unsigned long now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long)(t.tv_sec * 1000 + t.tv_nsec / 1000000); }
#endif

/* ------------------------------------------------------------------ MD5, SHA-1, HMAC */
typedef struct { uint32_t s[4]; uint64_t n; uint8_t b[64]; } md5_t;
static uint32_t rol(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
static void md5_block(md5_t *m, const uint8_t *p) {
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
    static const int R[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22, 5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                               4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23, 6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
    uint32_t w[16]; for (int i = 0; i < 16; i++) w[i] = p[i*4] | p[i*4+1] << 8 | p[i*4+2] << 16 | (uint32_t)p[i*4+3] << 24;
    uint32_t a = m->s[0], b = m->s[1], c = m->s[2], d = m->s[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f; int g;
        if (i < 16) { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
        else { f = c ^ (b | ~d); g = (7 * i) & 15; }
        uint32_t t = d; d = c; c = b; b = b + rol(a + f + K[i] + w[g], R[i]); a = t;
    }
    m->s[0] += a; m->s[1] += b; m->s[2] += c; m->s[3] += d;
}
static void md5(const void *data, size_t n, uint8_t out[16]) {
    md5_t m = { { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 }, 0, { 0 } };
    const uint8_t *p = data; size_t i = 0;
    for (; i + 64 <= n; i += 64) md5_block(&m, p + i);
    uint8_t t[128] = { 0 }; size_t r = n - i; memcpy(t, p + i, r); t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128; uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) t[tl - 8 + k] = (uint8_t)(bits >> (8 * k));
    md5_block(&m, t); if (tl == 128) md5_block(&m, t + 64);
    for (int k = 0; k < 4; k++) for (int j = 0; j < 4; j++) out[k*4+j] = (uint8_t)(m.s[k] >> (8 * j));
}
static void sha1_block(uint32_t h[5], const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i*4] << 24 | p[i*4+1] << 16 | p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i]; e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
static void sha1(const uint8_t *p, size_t n, uint8_t out[20]) {
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    size_t i = 0; for (; i + 64 <= n; i += 64) sha1_block(h, p + i);
    uint8_t t[128] = { 0 }; size_t r = n - i; memcpy(t, p + i, r); t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128; uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = (uint8_t)(bits >> (8 * k));
    sha1_block(h, t); if (tl == 128) sha1_block(h, t + 64);
    for (int k = 0; k < 5; k++) for (int j = 0; j < 4; j++) out[k*4+j] = (uint8_t)(h[k] >> (24 - 8 * j));
}
static void hmac_sha1(const uint8_t *key, size_t kl, const uint8_t *msg, size_t n, uint8_t out[20]) {
    uint8_t k[64] = { 0 }, ih[20];
    if (kl > 64) { sha1(key, kl, k); kl = 20; } else memcpy(k, key, kl);
    uint8_t *b = malloc(64 + (n > 20 ? n : 20)); if (!b) return;
    for (int i = 0; i < 64; i++) b[i] = k[i] ^ 0x36;
    memcpy(b + 64, msg, n); sha1(b, 64 + n, ih);
    for (int i = 0; i < 64; i++) b[i] = k[i] ^ 0x5c;
    memcpy(b + 64, ih, 20); sha1(b, 84, out);
    free(b);
}
static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFF;
    for (size_t i = 0; i < n; i++) { c ^= p[i]; for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320 : c >> 1; }
    return ~c;
}

/* ------------------------------------------------------------------ state */
static sock_t sk = BAD_SOCK;
#define MAXPEERS 8
typedef struct { int used; struct sockaddr_in addr; uint16_t chan; unsigned long refreshed; } peer_t;
static peer_t peers[MAXPEERS];
static int via_turn;                          /* 0 direct, 1 through TURN */
static struct sockaddr_in turn_addr;
static char t_user[256], t_pass[256], t_realm[256], t_nonce[256];
static uint8_t t_key[16];
static unsigned long t_refreshed;
static char dg_err[200];
const char *dg_error(void) { return dg_err; }

static int set_nonblock(sock_t s) {
#ifdef _WIN32
    u_long one = 1; return ioctlsocket(s, FIONBIO, &one);
#else
    return fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
}
static int resolve(const char *host, int port, struct sockaddr_in *out) {
    struct addrinfo hints, *res; memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
    char ps[16]; snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(host, ps, &hints, &res) || !res) return -1;
    memcpy(out, res->ai_addr, sizeof *out); freeaddrinfo(res);
    return 0;
}
int dg_open(int port) {
    dg_close();
    sk = socket(AF_INET, SOCK_DGRAM, 0);
    if (sk == BAD_SOCK) { snprintf(dg_err, sizeof dg_err, "no UDP socket"); return -1; }
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sk, (struct sockaddr *)&a, sizeof a)) { snprintf(dg_err, sizeof dg_err, "UDP port %d is in use", port); dg_close(); return -1; }
    int big = 1 << 20; setsockopt(sk, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big);
#ifdef _WIN32
#  ifndef SIO_UDP_CONNRESET
#    define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#  endif
    { BOOL f = FALSE; DWORD br = 0; WSAIoctl(sk, SIO_UDP_CONNRESET, &f, sizeof f, NULL, 0, &br, NULL, NULL); }  /* a closed peer mustn't break recvfrom */
#endif
    set_nonblock(sk);
    return 0;
}
void dg_close(void) {
    if (sk != BAD_SOCK) closesock(sk);
    sk = BAD_SOCK; via_turn = 0; memset(peers, 0, sizeof peers);
}
static int raw_send(const struct sockaddr_in *to, const void *d, size_t n) {
    return sendto(sk, (const char *)d, (int)n, 0, (const struct sockaddr *)to, sizeof *to) == (int)n ? 0 : -1;
}
static int raw_recv(struct sockaddr_in *from, uint8_t *buf, size_t cap) {
    socklen_t fl = sizeof *from;
    int r = recvfrom(sk, (char *)buf, (int)cap, 0, (struct sockaddr *)from, &fl);
    return r;                                         /* <0: nothing waiting (or an error) */
}

/* ------------------------------------------------------------------ STUN / TURN messages */
#define STUN_COOKIE 0x2112A442u
typedef struct { uint8_t b[1500]; size_t n; uint8_t tid[12]; } stun_t;
static void st_begin(stun_t *m, uint16_t type) {
    m->n = 20;
    m->b[0] = type >> 8; m->b[1] = type & 0xFF; m->b[2] = m->b[3] = 0;
    m->b[4] = 0x21; m->b[5] = 0x12; m->b[6] = 0xA4; m->b[7] = 0x42;
    for (int i = 0; i < 12; i++) m->tid[i] = (uint8_t)rand();
    memcpy(m->b + 8, m->tid, 12);
}
static void st_len(stun_t *m) { size_t l = m->n - 20; m->b[2] = (uint8_t)(l >> 8); m->b[3] = (uint8_t)l; }
static void st_attr(stun_t *m, uint16_t t, const void *v, size_t l) {
    uint8_t *p = m->b + m->n;
    p[0] = t >> 8; p[1] = t & 0xFF; p[2] = (uint8_t)(l >> 8); p[3] = (uint8_t)l;
    memcpy(p + 4, v, l);
    size_t pad = (4 - (l & 3)) & 3; memset(p + 4 + l, 0, pad);
    m->n += 4 + l + pad; st_len(m);
}
static void st_u32(stun_t *m, uint16_t t, uint32_t v) { uint8_t b[4] = { v >> 24, v >> 16, v >> 8, v }; st_attr(m, t, b, 4); }
static void st_xaddr(stun_t *m, uint16_t t, const struct sockaddr_in *a) {
    uint8_t b[8]; uint16_t port = ntohs(a->sin_port) ^ (STUN_COOKIE >> 16); uint32_t ip = ntohl(a->sin_addr.s_addr) ^ STUN_COOKIE;
    b[0] = 0; b[1] = 1; b[2] = port >> 8; b[3] = port & 0xFF; b[4] = ip >> 24; b[5] = ip >> 16; b[6] = ip >> 8; b[7] = ip;
    st_attr(m, t, b, 8);
}
static void st_auth(stun_t *m) {               /* USERNAME, REALM, NONCE, MESSAGE-INTEGRITY, FINGERPRINT */
    st_attr(m, 0x0006, t_user, strlen(t_user));
    st_attr(m, 0x0014, t_realm, strlen(t_realm));
    st_attr(m, 0x0015, t_nonce, strlen(t_nonce));
    size_t at = m->n; m->n += 24; st_len(m); m->n = at;  /* length counts the integrity attribute */
    uint8_t mac[20]; hmac_sha1(t_key, 16, m->b, at, mac);
    st_attr(m, 0x0008, mac, 20);
    m->n += 8; st_len(m); m->n -= 8;
    uint32_t fp = crc32(m->b, m->n) ^ 0x5354554E;
    st_u32(m, 0x8028, fp);
}
/* find an attribute in a STUN message */
static const uint8_t *st_find(const uint8_t *b, size_t n, uint16_t t, size_t *len) {
    size_t o = 20;
    while (o + 4 <= n) {
        uint16_t at = b[o] << 8 | b[o+1], l = b[o+2] << 8 | b[o+3];
        if (o + 4 + l > n) break;
        if (at == t) { *len = l; return b + o + 4; }
        o += 4 + l + ((4 - (l & 3)) & 3);
    }
    return NULL;
}
static int st_xaddr_get(const uint8_t *b, size_t n, uint16_t t, struct sockaddr_in *a) {
    size_t l; const uint8_t *v = st_find(b, n, t, &l);
    if (!v || l < 8 || v[1] != 1) return -1;
    memset(a, 0, sizeof *a); a->sin_family = AF_INET;
    a->sin_port = htons((uint16_t)((v[2] << 8 | v[3]) ^ (STUN_COOKIE >> 16)));
    a->sin_addr.s_addr = htonl(((uint32_t)v[4] << 24 | v[5] << 16 | v[6] << 8 | v[7]) ^ STUN_COOKIE);
    return 0;
}
static int st_error(const uint8_t *b, size_t n) {
    size_t l; const uint8_t *v = st_find(b, n, 0x0009, &l);
    return v && l >= 4 ? (v[2] & 7) * 100 + v[3] : 0;
}
static void st_take_nonce(const uint8_t *b, size_t n) {
    size_t l; const uint8_t *v;
    if ((v = st_find(b, n, 0x0015, &l)) && l < sizeof t_nonce) { memcpy(t_nonce, v, l); t_nonce[l] = 0; }
    if ((v = st_find(b, n, 0x0014, &l)) && l < sizeof t_realm) {
        memcpy(t_realm, v, l); t_realm[l] = 0;
        char k[800]; int kl = snprintf(k, sizeof k, "%s:%s:%s", t_user, t_realm, t_pass);
        md5(k, (size_t)kl, t_key);
    }
}
/* send a request to the TURN server and wait for its answer (retrying), up to timeout_ms.
 * Game datagrams that arrive meanwhile are lost; this is only used while setting up. */
static int turn_call(stun_t *m, uint8_t *resp, size_t cap, int timeout_ms) {
    unsigned long t0 = now_ms(), last = 0;
    for (;;) {
        unsigned long t = now_ms();
        if (t - t0 > (unsigned long)timeout_ms) return -1;
        if (!last || t - last > 300) { raw_send(&turn_addr, m->b, m->n); last = t; }
        struct sockaddr_in from; int r = raw_recv(&from, resp, cap);
        if (r >= 20 && (resp[0] & 0xC0) == 0 && !memcmp(resp + 8, m->tid, 12)) return r;
        if (r < 0) {
#ifdef _WIN32
            Sleep(2);
#else
            usleep(2000);
#endif
        }
    }
}
/* authenticated request, redoing it once on 401 / 438 with a fresh nonce */
static int turn_request(uint16_t type, const struct sockaddr_in *peer, uint16_t chan, uint8_t *resp, size_t cap, int timeout_ms) {
    for (int attempt = 0; attempt < 3; attempt++) {
        stun_t m; st_begin(&m, type);
        if (type == 0x0003) { st_u32(&m, 0x0019, 17u << 24); st_u32(&m, 0x000D, 600); }   /* UDP, 10 min */
        if (type == 0x0004) st_u32(&m, 0x000D, 600);
        if (type == 0x0009) st_u32(&m, 0x000C, (uint32_t)chan << 16);   /* 0x0008 CreatePermission needs only the peer */
        if (peer) st_xaddr(&m, 0x0012, peer);
        if (t_nonce[0]) st_auth(&m);
        int r = turn_call(&m, resp, cap, timeout_ms);
        if (r < 0) { snprintf(dg_err, sizeof dg_err, "no answer from the TURN relay"); return -1; }
        int cls = ((resp[0] & 1) << 1) | ((resp[1] >> 4) & 1);
        if (cls == 2) return r;                                       /* success */
        int e = st_error(resp, (size_t)r);
        if (e == 401 || e == 438) { st_take_nonce(resp, (size_t)r); continue; }
        snprintf(dg_err, sizeof dg_err, "TURN relay refused (error %d)", e);
        return -1;
    }
    snprintf(dg_err, sizeof dg_err, "TURN relay login failed");
    return -1;
}

int dg_turn(const char *server, int port, const char *user, const char *pass, char *relayed, size_t rn, int timeout_ms) {
    if (sk == BAD_SOCK && dg_open(0)) return -1;
    if (resolve(server, port, &turn_addr)) { snprintf(dg_err, sizeof dg_err, "can't find %s", server); return -1; }
    snprintf(t_user, sizeof t_user, "%s", user); snprintf(t_pass, sizeof t_pass, "%s", pass);
    t_nonce[0] = t_realm[0] = 0;
    uint8_t resp[1500];
    int r = turn_request(0x0003, NULL, 0, resp, sizeof resp, timeout_ms);
    if (r < 0) return -1;
    struct sockaddr_in rel;
    if (st_xaddr_get(resp, (size_t)r, 0x0016, &rel)) { snprintf(dg_err, sizeof dg_err, "TURN relay gave no address"); return -1; }
    snprintf(relayed, rn, "%s:%d", inet_ntoa(rel.sin_addr), ntohs(rel.sin_port));
    via_turn = 1; t_refreshed = now_ms();
    return 0;
}
/* a peer by "ip:port": through TURN this also opens the way to it (permission + channel) */
int dg_peer(const char *ipport) {
    char h[128]; snprintf(h, sizeof h, "%s", ipport);
    char *c = strrchr(h, ':'); if (!c) return -1;
    *c = 0; struct sockaddr_in a;
    if (resolve(h, atoi(c + 1), &a)) return -1;
    for (int i = 0; i < MAXPEERS; i++) if (peers[i].used && peers[i].addr.sin_addr.s_addr == a.sin_addr.s_addr && peers[i].addr.sin_port == a.sin_port) return i;
    int i = 0; while (i < MAXPEERS && peers[i].used) i++;
    if (i == MAXPEERS) return -1;
    peers[i].used = 1; peers[i].addr = a; peers[i].chan = 0;
    if (via_turn) {
        uint8_t resp[1500];
        uint16_t ch = (uint16_t)(0x4000 + i);
        if (!getenv("TBNOCHAN") && turn_request(0x0009, &a, ch, resp, sizeof resp, 3000) >= 0) peers[i].chan = ch;
        else if (turn_request(0x0008, &a, 0, resp, sizeof resp, 3000) >= 0) peers[i].chan = 0;   /* no channels: Send indications */
        else { peers[i].used = 0; return -1; }
        peers[i].refreshed = now_ms();
    }
    return i;
}
int dg_send(int p, const void *d, size_t n) {
    if (p < 0 || p >= MAXPEERS || !peers[p].used || sk == BAD_SOCK) return -1;
    static int loss = -1; if (loss < 0) loss = getenv("NETLOSS") ? atoi(getenv("NETLOSS")) : 0;   /* tests: drop this % of packets */
    if (loss && rand() % 100 < loss) return 0;
    if (!via_turn) return raw_send(&peers[p].addr, d, n);
    if (n > 1500) return -1;
    if (!peers[p].chan) {                                    /* Send indication */
        stun_t m; st_begin(&m, 0x0016); st_xaddr(&m, 0x0012, &peers[p].addr); st_attr(&m, 0x0013, d, n);
        return raw_send(&turn_addr, m.b, m.n);
    }
    uint8_t b[1600];
    b[0] = peers[p].chan >> 8; b[1] = peers[p].chan & 0xFF; b[2] = (uint8_t)(n >> 8); b[3] = (uint8_t)n;
    memcpy(b + 4, d, n);
    return raw_send(&turn_addr, b, 4 + n);
}
/* keep the TURN allocation and channels alive (fire and forget; answers are read in dg_recv) */
void dg_tick(void) {
    if (!via_turn) return;
    unsigned long t = now_ms();
    if (t - t_refreshed > 240000) {
        stun_t m; st_begin(&m, 0x0004); st_u32(&m, 0x000D, 600); st_auth(&m);
        raw_send(&turn_addr, m.b, m.n); t_refreshed = t;
    }
    for (int i = 0; i < MAXPEERS; i++) if (peers[i].used && t - peers[i].refreshed > 180000) {
        stun_t m; st_begin(&m, peers[i].chan ? 0x0009 : 0x0008);
        if (peers[i].chan) st_u32(&m, 0x000C, (uint32_t)peers[i].chan << 16);
        st_xaddr(&m, 0x0012, &peers[i].addr); st_auth(&m);
        raw_send(&turn_addr, m.b, m.n); peers[i].refreshed = t;
    }
}
/* next datagram: 1 with *peer set (-1 for a sender we don't know yet, with its address in
 * from_ipport), 0 if none is waiting */
int dg_recv(int *peer, char *from_ipport, size_t fn, uint8_t *buf, size_t cap, size_t *len) {
    if (sk == BAD_SOCK) return 0;
    for (;;) {
        uint8_t b[2048]; struct sockaddr_in from;
        int r = raw_recv(&from, b, sizeof b);
        if (r < 0) return 0;
        if (via_turn) {
            if (from.sin_addr.s_addr != turn_addr.sin_addr.s_addr || from.sin_port != turn_addr.sin_port) continue;
            if (r >= 4 && (b[0] & 0xC0) == 0x40) {                     /* ChannelData */
                uint16_t ch = b[0] << 8 | b[1], l = b[2] << 8 | b[3];
                if (l + 4 > r) continue;
                int p = ch - 0x4000;
                if (p < 0 || p >= MAXPEERS || !peers[p].used) continue;
                *peer = p; *len = l < cap ? l : cap; memcpy(buf, b + 4, *len);
                return 1;
            }
            if (r >= 20 && (b[0] & 0xC0) == 0) {                       /* STUN: data indication or an answer */
                uint16_t type = b[0] << 8 | b[1];
                if (type == 0x0017) {                                   /* Data indication */
                    struct sockaddr_in pa; size_t dl; const uint8_t *dv = st_find(b, (size_t)r, 0x0013, &dl);
                    if (!dv || st_xaddr_get(b, (size_t)r, 0x0012, &pa)) continue;
                    int p = -1;
                    for (int i = 0; i < MAXPEERS; i++) if (peers[i].used && peers[i].addr.sin_addr.s_addr == pa.sin_addr.s_addr && peers[i].addr.sin_port == pa.sin_port) p = i;
                    if (p < 0) { snprintf(from_ipport, fn, "%s:%d", inet_ntoa(pa.sin_addr), ntohs(pa.sin_port)); }
                    *peer = p; *len = dl < cap ? dl : cap; memcpy(buf, dv, *len);
                    return 1;
                }
                if (st_error(b, (size_t)r) == 438) st_take_nonce(b, (size_t)r);   /* refresh again next tick */
                if (st_error(b, (size_t)r) == 438) { t_refreshed = 0; for (int i = 0; i < MAXPEERS; i++) peers[i].refreshed = 0; }
            }
            continue;
        }
        int p = -1;
        for (int i = 0; i < MAXPEERS; i++) if (peers[i].used && peers[i].addr.sin_addr.s_addr == from.sin_addr.s_addr && peers[i].addr.sin_port == from.sin_port) p = i;
        if (p < 0) snprintf(from_ipport, fn, "%s:%d", inet_ntoa(from.sin_addr), ntohs(from.sin_port));
        *peer = p; *len = (size_t)r < cap ? (size_t)r : cap; memcpy(buf, b, *len);
        return 1;
    }
}
void dg_forget(int p) { if (p >= 0 && p < MAXPEERS) peers[p].used = 0; }
