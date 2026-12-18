#include "net.h"
#include "ws.h"
#include "udp.h"
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <winsock2.h>
#  include <ws2tcpip.h>
   typedef SOCKET sock_t;
#  define BAD_SOCK INVALID_SOCKET
#  define closesock closesocket
#else
#  include <sys/socket.h>
#  include <sys/select.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <unistd.h>
#  include <fcntl.h>
#  include <errno.h>
#  include <ifaddrs.h>
   typedef int sock_t;
#  define BAD_SOCK (-1)
#  define closesock close
#endif

#define NCONN 3
static sock_t lsock = BAD_SOCK, conn[NCONN] = { BAD_SOCK, BAD_SOCK, BAD_SOCK };
static uint8_t rbuf[NCONN][1 << 17]; static size_t rlen[NCONN];
#define csock conn[0]

/* ---- online games through the relay (a Cloudflare Worker): one WebSocket instead of TCP
 * connections. To the rest of the game it looks the same: connection k is joiner slot k. */
static int relay;                       /* 0 direct, 1 relay host, 2 relay joiner */
static int r_open[NCONN], r_dead[NCONN], r_closed, r_acc[16], r_nacc;
static uint8_t r_out[NCONN + 1][16384]; static size_t r_outlen[NCONN + 1];   /* [NCONN] = to everyone */
static void nap(void) {
#ifdef _WIN32
    Sleep(1);
#else
    usleep(1000);
#endif
}
/* ---- UDP: the same message stream as TCP, carried in datagrams. Every chunk has a sequence
 * number; the receiver acks the highest in-order one plus a bitmap of the 32 after it. Controller
 * inputs and sync checks are sent again in every packet (at most every 15 ms) until acked, so a
 * lost packet is made up by the next one instead of waiting for a resend like TCP does. Bigger
 * things (saves, rejoins) are resent after a timeout. Packets: 'T' 'B' kind sess(4) ... */
#define U_CHUNK 1100
#define U_SENDQ 2048
#define U_RECVQ 512
#define U_WIN 256
#define U_TIMEOUT 10000
enum { UK_CONNECT = 1, UK_ACCEPT = 2, UK_DATA = 3, UK_CLOSE = 4 };
typedef struct { uint32_t seq; uint16_t len; uint8_t red, acked; int sent; unsigned long last, first; uint8_t d[U_CHUNK]; } uchunk_t;
typedef struct {
    int used, peer, dead, accepted; uint32_t sess;
    uint32_t base, next; uchunk_t *q;
    uint32_t rseq; uint8_t *rhave; uint16_t *rl; uint8_t *rd;
    unsigned long last_rx, last_tx; int ack_dirty, srtt;
} usess_t;
static usess_t us[NCONN];
static int u_sock, u_listen, u_acc[16], u_nacc, u_turn, u_bound_peer[NCONN] = { -1, -1, -1 };
static char u_relayed[64];
static unsigned long now_ms(void) {
#ifdef _WIN32
    return GetTickCount();
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (unsigned long)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
#endif
}
static uint32_t u_rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void u_wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void u_hdr(uint8_t *b, int kind, uint32_t sess) { b[0] = 'T'; b[1] = 'B'; b[2] = (uint8_t)kind; u_wr32(b + 3, sess); }
static void u_ctl(int peer, int kind, uint32_t sess) { uint8_t b[7]; u_hdr(b, kind, sess); dg_send(peer, b, 7); }
static void u_free(int k) {
    usess_t *s = &us[k];
    if (s->used && !u_turn && s->peer >= 0) dg_forget(s->peer);
    free(s->q); free(s->rhave); free(s->rl); free(s->rd);
    memset(s, 0, sizeof *s);
}
static int u_start(int k, int peer, uint32_t sess) {
    u_free(k);
    usess_t *s = &us[k];
    s->q = calloc(U_SENDQ, sizeof *s->q); s->rhave = calloc(U_RECVQ, 1); s->rl = calloc(U_RECVQ, 2); s->rd = malloc(U_RECVQ * U_CHUNK);
    if (!s->q || !s->rhave || !s->rl || !s->rd) { free(s->q); free(s->rhave); free(s->rl); free(s->rd); memset(s, 0, sizeof *s); return -1; }
    s->used = 1; s->peer = peer; s->sess = sess; s->srtt = 100;
    s->last_rx = s->last_tx = now_ms();
    rlen[k] = 0;
    return 0;
}
static size_t u_data_hdr(int k, uint8_t *b) {
    usess_t *s = &us[k]; uint32_t sack = 0;
    for (int i = 0; i < 32; i++) if (s->rhave[(s->rseq + 1 + i) % U_RECVQ]) sack |= 1u << i;
    u_hdr(b, UK_DATA, s->sess); u_wr32(b + 7, s->rseq); u_wr32(b + 11, sack);
    return 15;
}
/* send what's due: new chunks, inputs not yet acked (every 15 ms), others after a timeout */
static void u_service(int k) {
    usess_t *s = &us[k];
    if (!s->used || s->dead || !s->accepted) return;
    unsigned long t = now_ms();
    int rto = s->srtt * 2 + 30; if (rto > 1000) rto = 1000;
    uint8_t b[1300]; int any = 0;
    uint32_t i = s->base;
    for (int pk = 0; pk < 16; pk++) {
        size_t o = u_data_hdr(k, b); int put = 0;
        for (; i != s->next && (int32_t)(i - s->base) < U_WIN; i++) {
            uchunk_t *ch = &s->q[i % U_SENDQ];
            if (ch->acked) continue;
            if (ch->sent && (int)(t - ch->last) < (ch->red ? 15 : rto)) continue;
            if (o + 6 + ch->len > 1200) break;
            u_wr32(b + o, ch->seq); b[o + 4] = ch->len & 0xFF; b[o + 5] = ch->len >> 8;
            memcpy(b + o + 6, ch->d, ch->len); o += 6 + ch->len;
            if (!ch->sent++) ch->first = t;
            ch->last = t; put++;
        }
        if (!put) break;
        dg_send(s->peer, b, o); any = 1;
        if (i == s->next || (int32_t)(i - s->base) >= U_WIN) break;
    }
    if (any || (s->ack_dirty && t - s->last_tx >= 4) || t - s->last_tx >= 250) {
        if (!any) { size_t o = u_data_hdr(k, b); dg_send(s->peer, b, o); }
        s->last_tx = t; s->ack_dirty = 0;
    }
}
static void u_deliver(int k) {
    usess_t *s = &us[k];
    for (;;) {
        int slot = s->rseq % U_RECVQ;
        if (!s->rhave[slot] || rlen[k] + s->rl[slot] > sizeof rbuf[k]) return;
        memcpy(rbuf[k] + rlen[k], s->rd + (size_t)slot * U_CHUNK, s->rl[slot]); rlen[k] += s->rl[slot];
        s->rhave[slot] = 0; s->rseq++;
    }
}
static void u_on_data(int k, const uint8_t *b, size_t n) {
    usess_t *s = &us[k]; unsigned long t = now_ms();
    s->last_rx = t; s->accepted = 1;
    if (n < 15) return;
    uint32_t ack = u_rd32(b + 7), sack = u_rd32(b + 11);
    while (s->base != s->next && (int32_t)(ack - s->base) > 0) {
        uchunk_t *ch = &s->q[s->base % U_SENDQ];
        if (ch->sent == 1) { int r = (int)(t - ch->first); s->srtt = (7 * s->srtt + r) / 8; }
        s->base++;
    }
    for (int i = 0; i < 32; i++) if (sack >> i & 1) {
        uint32_t q = ack + 1 + i;
        if ((int32_t)(q - s->base) >= 0 && (int32_t)(q - s->next) < 0) s->q[q % U_SENDQ].acked = 1;
    }
    size_t o = 15;
    while (o + 6 <= n) {
        uint32_t seq = u_rd32(b + o); uint16_t l = b[o + 4] | b[o + 5] << 8; o += 6;
        if (o + l > n || l > U_CHUNK) break;
        int32_t d = (int32_t)(seq - s->rseq);
        if (d >= 0 && d < U_RECVQ) {
            int slot = seq % U_RECVQ;
            if (!s->rhave[slot]) { s->rhave[slot] = 1; s->rl[slot] = l; memcpy(s->rd + (size_t)slot * U_CHUNK, b + o, l); }
        }
        s->ack_dirty = 1; o += l;
    }
    u_deliver(k);
}
static void u_poll(void) {
    if (!u_sock) return;
    uint8_t b[2048]; size_t n; int peer; char from[64];
    dg_tick();
    while (dg_recv(&peer, from, sizeof from, b, sizeof b, &n) == 1) {
        if (n < 7 || b[0] != 'T' || b[1] != 'B') continue;
        uint32_t sess = u_rd32(b + 3); int kind = b[2], k = -1;
        if (peer >= 0) for (int i = 0; i < NCONN; i++) if (us[i].used && us[i].peer == peer && us[i].sess == sess) k = i;
        if (kind == UK_DATA && k >= 0 && !us[k].dead) u_on_data(k, b, n);
        else if (kind == UK_CLOSE && k >= 0) us[k].dead = 1;
        else if (kind == UK_ACCEPT && k >= 0) { us[k].accepted = 1; us[k].last_rx = now_ms(); }
        else if (kind == UK_CONNECT && u_listen) {
            if (k >= 0) { u_ctl(peer, UK_ACCEPT, sess); continue; }       /* our answer got lost */
            int slot = -1;
            if (u_turn) { for (int i = 0; i < NCONN; i++) if (peer >= 0 && u_bound_peer[i] == peer) slot = i; }
            else {
                if (peer < 0 && (peer = dg_peer(from)) < 0) continue;
                int old = 0;                         /* the same PC again with a new game: retire the old one first */
                for (int i = 0; i < NCONN; i++) if (us[i].used && us[i].peer == peer) { us[i].dead = 1; old = 1; }
                if (old) continue;                   /* it keeps asking; by then the game has let the old one go */
                for (int i = 0; i < NCONN; i++) if (conn[i] == BAD_SOCK && !us[i].used && !(relay == 1 && r_open[i])) { slot = i; break; }
            }
            if (slot < 0) continue;
            if (us[slot].used) { us[slot].dead = 1; continue; }
            if (u_start(slot, peer, sess)) continue;
            us[slot].accepted = 1;
            u_ctl(peer, UK_ACCEPT, sess);
            if (!u_turn && u_nacc < 16) u_acc[u_nacc++] = slot;
        }
    }
    unsigned long t = now_ms();
    for (int i = 0; i < NCONN; i++) if (us[i].used && !us[i].dead) {
        if (t - us[i].last_rx > U_TIMEOUT) us[i].dead = 1;
        else u_service(i);
    }
}
/* joiner: open a UDP session with the host's peer; 0 = it answered */
static int u_connect(int peer, int timeout_ms) {
    uint32_t sess = (uint32_t)rand() << 16 ^ (uint32_t)rand() ^ (uint32_t)now_ms();
    if (u_start(0, peer, sess)) return -1;
    unsigned long t0 = now_ms(), last = 0;
    while (now_ms() - t0 < (unsigned long)timeout_ms) {
        if (!last || now_ms() - last >= 200) { u_ctl(peer, UK_CONNECT, sess); last = now_ms(); }
        u_poll();
        if (us[0].accepted) { us[0].last_rx = now_ms(); return 0; }
        nap();
    }
    u_free(0);
    return -1;
}
static int any_udp(void) { for (int k = 0; k < NCONN; k++) if (us[k].used) return 1; return 0; }

static void r_append(int k, const uint8_t *d, size_t n) {
    if (rlen[k] + n > sizeof rbuf[k]) return;
    memcpy(rbuf[k] + rlen[k], d, n); rlen[k] += n;
}
static char t_creds[600]; static int t_have;   /* TURN login the room handed out: "host:port\nuser\npass" */
static void r_queue_now(int d, uint8_t type, const void *p, uint16_t len);
/* a joiner's address on the TURN relay arrived (host side): open the way and answer with ours */
static void sig_from_joiner(int k, const uint8_t *p, uint16_t len) {
    char a[64]; int peer = -1;
    if (u_turn && len && len < sizeof a) { memcpy(a, p, len); a[len] = 0; peer = dg_peer(a); }
    u_bound_peer[k] = peer;
    r_queue_now(k, 13, peer >= 0 ? u_relayed : "", peer >= 0 ? (uint16_t)strlen(u_relayed) : 0);
}
static char sig_reply[64]; static int sig_got;
/* one WebSocket message's game messages: pull out the relay's own (13 = UDP address, 14 = keep-alive) */
static void r_take(int k, const uint8_t *m, size_t n) {
    size_t o = 0;
    while (o + 3 <= n) {
        uint16_t l = m[o + 1] | m[o + 2] << 8;
        if (o + 3 + l > n) break;
        if (m[o] == 13) {
            if (relay == 1) sig_from_joiner(k, m + o + 3, l);
            else { size_t c = l < sizeof sig_reply - 1 ? l : sizeof sig_reply - 1; memcpy(sig_reply, m + o + 3, c); sig_reply[c] = 0; sig_got = 1; }
        } else if (m[o] != 14 && !us[k].used) r_append(k, m + o, 3 + l);    /* on UDP: the WebSocket only keeps the place */
        o += 3 + l;
    }
}
static void relay_pump(void) {
    static uint8_t m[1 << 17]; size_t n; int r;
    while ((r = ws_poll(m, sizeof m, &n)) == 1) {
        if (n > 5 && m[0] == 0xFC && !memcmp(m + 1, "TURN", 4)) {
            size_t c = n - 5 < sizeof t_creds - 1 ? n - 5 : sizeof t_creds - 1;
            memcpy(t_creds, m + 5, c); t_creds[c] = 0; t_have = 1; continue;
        }
        if (relay == 1) {
            if (n < 2 || m[0] >= NCONN) continue;
            int k = m[0];
            if (n == 2 && m[1] == 0xFE) {
                if (us[k].used) u_free(k);
                u_bound_peer[k] = -1; r_dead[k] = 0; rlen[k] = 0; if (r_nacc < 16) r_acc[r_nacc++] = k; continue; }
            if (n == 2 && m[1] == 0xFD) { r_dead[k] = 1; if (us[k].used) us[k].dead = 1; continue; }
            r_take(k, m + 1, n - 1);
        } else r_take(0, m, n);
    }
    if (r < 0) r_closed = 1;
}
static int turn_from_creds(char *relayed, size_t rn) {
    char c[600]; snprintf(c, sizeof c, "%s", t_creds);
    char *user = strchr(c, '\n'); if (!user) return -1; *user++ = 0;
    char *pass = strchr(user, '\n'); if (!pass) return -1; *pass++ = 0;
    char *col = strrchr(c, ':'); if (!col || !c[0]) return -1; *col = 0;
    if (dg_open(0)) return -1;
    if (dg_turn(c, atoi(col + 1), user, pass, relayed, rn, 4000)) { dg_close(); return -1; }
    u_sock = 1;
    return 0;
}
static void wait_creds(int ms) { for (int w = 0; w < ms && !t_have && !r_closed; w++) { relay_pump(); nap(); } }
static int relay_open(const char *url, const char *code, const char *role, int timeout_ms) {
    char u[700]; size_t l = strlen(url);
    while (l && url[l - 1] == '/') l--;
    snprintf(u, sizeof u, "%.*s/room/%s?role=%s", (int)l, url, code, role);
    t_have = 0; sig_got = 0;
    int r = ws_open(u, timeout_ms);
    if (r) return r;
    relay = role[0] == 'h' ? 1 : 2; r_closed = 0; r_nacc = 0;
    for (int d = 0; d <= NCONN; d++) r_outlen[d] = 0;
    for (int k = 0; k < NCONN; k++) { r_open[k] = r_dead[k] = 0; rlen[k] = 0; u_bound_peer[k] = -1; }
    if (relay == 2) r_open[0] = 1;
    if (getenv("TBNOTURN")) return 0;                                       /* tests: WebSocket only */
    /* try to move the game itself onto UDP through Cloudflare's TURN relay; else stay on the WebSocket */
    wait_creds(3000);
    if (!t_have || !t_creds[0]) return 0;
    if (relay == 1) {
        if (!turn_from_creds(u_relayed, sizeof u_relayed)) { u_turn = 1; u_listen = 1; }
        return 0;
    }
    char mine[64];
    if (turn_from_creds(mine, sizeof mine)) return 0;
    u_turn = 1;
    r_queue_now(0, 13, mine, (uint16_t)strlen(mine));
    for (int w = 0; w < 5000 && !sig_got && !r_closed; w++) { relay_pump(); nap(); }
    int peer = sig_got && sig_reply[0] ? dg_peer(sig_reply) : -1;
    if (peer < 0 || u_connect(peer, 4000)) { dg_close(); u_sock = 0; u_turn = 0; }
    return 0;
}
/* outgoing batches: controller inputs and sync checks wait for net_flush(), which the game
 * calls once a frame (sending every other frame); anything else goes at once, after them */
static void r_flush_one(int d) {
    if (!r_outlen[d]) return;
    static uint8_t m[16385]; size_t o = 0;
    if (relay == 1) m[o++] = d == NCONN ? 0xFF : (uint8_t)d;
    memcpy(m + o, r_out[d], r_outlen[d]); o += r_outlen[d];
    r_outlen[d] = 0;
    ws_send(m, o);
}
static void r_flush_all(void) { for (int d = 0; d <= NCONN; d++) r_flush_one(d); }
static unsigned long ka_last;
void net_flush(int frame) {
    if (relay && (frame & 1)) r_flush_all();
    if (u_sock) {
        u_poll();
        if (relay && !r_closed && now_ms() - ka_last > 30000) {          /* keep the room's place while playing over UDP */
            ka_last = now_ms();
            if (relay == 1) r_queue_now(NCONN, 14, "", 0); else r_queue_now(0, 14, "", 0);
        }
    }
}
static int r_queue(int d, uint8_t type, const void *p, uint16_t len) {
    if (r_outlen[d] + 3 + len > sizeof r_out[d]) r_flush_one(d);
    uint8_t *q = r_out[d] + r_outlen[d];
    q[0] = type; q[1] = len & 0xFF; q[2] = len >> 8; memcpy(q + 3, p, len);
    r_outlen[d] += 3 + (size_t)len;
    if (type != 3 && type != 4) r_flush_all();     /* not an input / sync check: send now, in order */
    return 0;
}
static void r_queue_now(int d, uint8_t type, const void *p, uint16_t len) { r_queue(d, type, p, len); r_flush_all(); }
int net_send_all(uint8_t type, const void *p, uint16_t len) {   /* host: one message for every joiner */
    if (any_udp()) { int r = 0; for (int k = 0; k < NCONN; k++) if (us[k].used || (relay == 1 && r_open[k]) || conn[k] != BAD_SOCK) r |= net_send_to(k, type, p, len); return r; }
    if (relay == 1) return r_closed ? -1 : r_queue(NCONN, type, p, len);
    int r = 0; for (int k = 0; k < NCONN; k++) if (conn[k] != BAD_SOCK) r |= net_send_to(k, type, p, len);
    return r;
}
int net_is_relay(void) { return relay && !any_udp(); }   /* the relay passes joiners' inputs on itself */
const char *net_transport(void) { return any_udp() ? (u_turn ? "UDP via relay" : "UDP") : relay ? "relay" : "TCP"; }
int net_relay_host(const char *url, const char *code, int timeout_ms) { return relay_open(url, code, "host", timeout_ms); }
int net_relay_join(const char *url, const char *code, int timeout_ms) { return relay_open(url, code, "join", timeout_ms); }
const char *net_relay_error(void) { return ws_error(); }


int net_init(void) {
#ifdef _WIN32
    WSADATA w; return WSAStartup(MAKEWORD(2, 2), &w) ? -1 : 0;
#else
    return 0;
#endif
}

static void tune(sock_t s) {
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
}

static int wait_readable(sock_t s, int timeout_ms) {
    fd_set f; FD_ZERO(&f); FD_SET(s, &f);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    return select((int)s + 1, &f, NULL, NULL, &tv);
}

int net_listen(uint16_t port) {
    lsock = socket(AF_INET, SOCK_STREAM, 0);
    if (lsock == BAD_SOCK) return -1;
    int one = 1; setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(lsock, (struct sockaddr *)&a, sizeof a) || listen(lsock, 4)) { closesock(lsock); lsock = BAD_SOCK; return -1; }
    if (!getenv("TBNOUDP") && !dg_open(port)) { u_sock = 1; u_listen = 1; }     /* UDP on the same port; TCP stays for old/blocked networks */
    return 0;
}

int net_accept_poll(int timeout_ms) {
    if (relay == 1) {
        int waited = 0;
        for (;;) {
            relay_pump(); u_poll();
            if (r_nacc) { int k = r_acc[0]; memmove(r_acc, r_acc + 1, --r_nacc * sizeof r_acc[0]); r_open[k] = 1; return k + 1; }
            if (r_closed) return -1;
            if (waited >= timeout_ms) return 0;
            nap(); waited++;
        }
    }
    if (lsock == BAD_SOCK) return -1;
    for (int waited = 0;; ) {
        u_poll();
        if (u_nacc) { int k = u_acc[0]; memmove(u_acc, u_acc + 1, --u_nacc * sizeof u_acc[0]); return k + 1; }
        int step = timeout_ms - waited < 2 ? timeout_ms - waited : 2;
        int r = wait_readable(lsock, step < 0 ? 0 : step);
        if (r < 0) return -1;
        if (r > 0) break;
        waited += 2;
        if (waited >= timeout_ms) return 0;
    }
    int k = 0; while (k < NCONN && (conn[k] != BAD_SOCK || us[k].used)) k++;
    if (k == NCONN) return -1;
    conn[k] = accept(lsock, NULL, NULL);
    if (conn[k] == BAD_SOCK) return -1;
    rlen[k] = 0;
    tune(conn[k]);
    return k + 1;
}
void net_stop_listening(void) {
    u_listen = 0;
    if (relay) return; if (lsock != BAD_SOCK) { closesock(lsock); lsock = BAD_SOCK; } }

int net_connect(const char *host, uint16_t port, int timeout_ms) {
    char ps[8]; snprintf(ps, sizeof ps, "%u", port);
    if (!getenv("TBNOUDP") && !dg_open(0)) {                  /* UDP first; TCP if the host doesn't answer on it */
        char hp[300]; snprintf(hp, sizeof hp, "%s:%u", host, port);
        int peer = dg_peer(hp);
        u_sock = 1;
        if (peer >= 0 && !u_connect(peer, 2500)) return 0;
        dg_close(); u_sock = 0;
        timeout_ms -= 2500; if (timeout_ms < 2000) timeout_ms = 2000;
    }
    struct addrinfo hints, *res = NULL; memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, ps, &hints, &res) || !res) return -1;
    csock = socket(AF_INET, SOCK_STREAM, 0);
    if (csock == BAD_SOCK) { freeaddrinfo(res); return -1; }
    /* non-blocking connect with timeout */
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(csock, FIONBIO, &nb);
#else
    int fl = fcntl(csock, F_GETFL, 0); fcntl(csock, F_SETFL, fl | O_NONBLOCK);
#endif
    connect(csock, res->ai_addr, (int)res->ai_addrlen);
    freeaddrinfo(res);
    fd_set w; FD_ZERO(&w); FD_SET(csock, &w);
    fd_set e; FD_ZERO(&e); FD_SET(csock, &e);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = select((int)csock + 1, NULL, &w, &e, &tv);
    int err = 0; socklen_t el = sizeof err;
    if (r <= 0 || FD_ISSET(csock, &e)) err = 1;
    else getsockopt(csock, SOL_SOCKET, SO_ERROR, (char *)&err, &el);
#ifdef _WIN32
    nb = 0; ioctlsocket(csock, FIONBIO, &nb);
#else
    fcntl(csock, F_SETFL, fl);
#endif
    if (err) { closesock(csock); csock = BAD_SOCK; return -1; }
    tune(csock);
    return 0;
}

int net_send(uint8_t type, const void *p, uint16_t len) { return net_send_to(0, type, p, len); }
int net_send_to(int k, uint8_t type, const void *p, uint16_t len) {
    if (us[k].used) {
        static uint8_t tmp[3 + 65535];
        if (us[k].dead) return -1;
        tmp[0] = type; tmp[1] = len & 0xFF; tmp[2] = len >> 8; memcpy(tmp + 3, p, len);
        usess_t *s = &us[k]; const uint8_t *src = tmp; size_t n = 3 + (size_t)len;
        int red = type == MSG_INPUT || type == MSG_CRC;
        unsigned long t0 = now_ms();
        while (n) {
            while (s->next - s->base >= U_SENDQ) {             /* send queue full: wait for acks */
                u_poll(); if (s->dead || now_ms() - t0 > 5000) return -1; nap();
            }
            size_t c = n > U_CHUNK ? U_CHUNK : n;
            uchunk_t *ch = &s->q[s->next % U_SENDQ];
            ch->seq = s->next++; ch->len = (uint16_t)c; ch->red = (uint8_t)red; ch->acked = 0; ch->sent = 0;
            memcpy(ch->d, src, c); src += c; n -= c;
        }
        u_service(k);
        return 0;
    }
    if (relay) {
        if (!r_open[k] || r_closed) return -1;
        if (len > 16000) return -1;
        return r_queue(relay == 1 ? k : 0, type, p, len);
    }
    sock_t csk = conn[k];
    if (csk == BAD_SOCK) return -1;
    uint8_t hdr[3] = { type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8) };
    uint8_t tmp[3 + 4096];
    const uint8_t *src; size_t total;
    if (len <= 4096) { memcpy(tmp, hdr, 3); memcpy(tmp + 3, p, len); src = tmp; total = 3 + len; }
    else {
        if (send(csk, (const char *)hdr, 3, 0) != 3) return -1;
        src = p; total = len;
    }
    while (total) {
        int n = send(csk, (const char *)src, (int)total, 0);
        if (n <= 0) return -1;
        src += n; total -= n;
    }
    return 0;
}

int net_recv(uint8_t *type, uint8_t *buf, uint16_t *len, int timeout_ms) { return net_recv_from(0, type, buf, len, timeout_ms); }
static int take_msg(int k, uint8_t *type, uint8_t *buf, uint16_t *len) {
    uint8_t *rb = rbuf[k];
    if (rlen[k] < 3) return 0;
    uint16_t l = rb[1] | rb[2] << 8;
    if (rlen[k] < 3u + l) return 0;
    *type = rb[0]; *len = l; memcpy(buf, rb + 3, l);
    memmove(rb, rb + 3 + l, rlen[k] - 3 - l); rlen[k] -= 3 + l;
    return 1;
}
int net_recv_from(int k, uint8_t *type, uint8_t *buf, uint16_t *len, int timeout_ms) {
    if (u_sock && relay) relay_pump();
    if (u_sock) u_poll();
    if (us[k].used) {
        for (int waited = 0;; ) {
            u_deliver(k);
            if (take_msg(k, type, buf, len)) return 1;
            if (us[k].dead) return -1;
            if (waited >= timeout_ms) return 0;
            nap(); waited++;
            if (relay) relay_pump();
            u_poll();
        }
    }
    if (relay) {
        uint8_t *rb = rbuf[k]; int waited = 0;
        if (!r_open[k]) return -1;
        for (;;) {
            relay_pump();
            if (rlen[k] >= 3) {
                uint16_t l = rb[1] | rb[2] << 8;
                if (rlen[k] >= 3u + l) {
                    *type = rb[0]; *len = l; memcpy(buf, rb + 3, l);
                    memmove(rb, rb + 3 + l, rlen[k] - 3 - l); rlen[k] -= 3 + l;
                    return 1;
                }
            }
            if (r_closed || (relay == 1 && r_dead[k])) return -1;
            if (waited >= timeout_ms) return 0;
            nap(); waited++;
            if (u_sock) { u_poll(); if (us[k].used) return net_recv_from(k, type, buf, len, timeout_ms - waited); }
        }
    }
    sock_t csk = conn[k];
    if (csk == BAD_SOCK) return -1;
    uint8_t *rb = rbuf[k];
    for (;;) {
        if (rlen[k] >= 3) {
            uint16_t l = rb[1] | rb[2] << 8;
            if (rlen[k] >= 3u + l) {
                *type = rb[0]; *len = l; memcpy(buf, rb + 3, l);
                memmove(rb, rb + 3 + l, rlen[k] - 3 - l); rlen[k] -= 3 + l;
                return 1;
            }
        }
        int r = wait_readable(csk, timeout_ms);
        if (r < 0) return -1;
        if (r == 0) return 0;
        int n = recv(csk, (char *)rb + rlen[k], (int)(sizeof rbuf[k] - rlen[k]), 0);
        if (n <= 0) return -1;
        rlen[k] += n;
        timeout_ms = 0;
    }
}
void net_close_conn(int k) {
    if (us[k].used) { if (!us[k].dead) u_ctl(us[k].peer, UK_CLOSE, us[k].sess); u_free(k); rlen[k] = 0; if (!relay) return; }
    if (relay) { r_open[k] = 0; rlen[k] = 0; return; } if (conn[k] != BAD_SOCK) { closesock(conn[k]); conn[k] = BAD_SOCK; } rlen[k] = 0; }

void net_close(void) {
    if (u_sock) {
        for (int k = 0; k < NCONN; k++) if (us[k].used) {
            for (int i = 0; i < 20 && us[k].base != us[k].next && !us[k].dead; i++) { u_poll(); nap(); nap(); }   /* let the last messages (BYE) go */
            if (!us[k].dead) u_ctl(us[k].peer, UK_CLOSE, us[k].sess);
            u_free(k);
        }
        dg_close(); u_sock = u_listen = u_turn = 0; u_nacc = 0;
    }
    if (relay) { r_flush_all(); ws_close(); relay = 0; for (int k = 0; k < NCONN; k++) { r_open[k] = 0; rlen[k] = 0; } return; }
    for (int k = 0; k < NCONN; k++) net_close_conn(k);
    if (lsock != BAD_SOCK) { closesock(lsock); lsock = BAD_SOCK; }
}

void net_local_ips(char *out, size_t n) {
    out[0] = 0;
#ifdef _WIN32
    char hn[256];
    if (gethostname(hn, sizeof hn)) return;
    struct addrinfo hints, *res = NULL, *p; memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    if (getaddrinfo(hn, NULL, &hints, &res)) return;
    for (p = res; p; p = p->ai_next) {
        char ip[64]; inet_ntop(AF_INET, &((struct sockaddr_in *)p->ai_addr)->sin_addr, ip, sizeof ip);
        if (!strncmp(ip, "127.", 4)) continue;
        if (strlen(out) + strlen(ip) + 3 < n) { if (out[0]) strcat(out, ", "); strcat(out, ip); }
    }
    freeaddrinfo(res);
#else
    struct ifaddrs *ia, *p;
    if (getifaddrs(&ia)) return;
    for (p = ia; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        char ip[64]; inet_ntop(AF_INET, &((struct sockaddr_in *)p->ifa_addr)->sin_addr, ip, sizeof ip);
        if (!strncmp(ip, "127.", 4)) continue;
        if (strlen(out) + strlen(ip) + 3 < n) { if (out[0]) strcat(out, ", "); strcat(out, ip); }
    }
    freeifaddrs(ia);
#endif
}
