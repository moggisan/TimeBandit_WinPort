#include "net.h"
#include "ws.h"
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
static void nap(void) {
#ifdef _WIN32
    Sleep(1);
#else
    usleep(1000);
#endif
}
static void r_append(int k, const uint8_t *d, size_t n) {
    if (rlen[k] + n > sizeof rbuf[k]) return;
    memcpy(rbuf[k] + rlen[k], d, n); rlen[k] += n;
}
static void relay_pump(void) {
    static uint8_t m[1 << 17]; size_t n; int r;
    while ((r = ws_poll(m, sizeof m, &n)) == 1) {
        if (relay == 1) {
            if (n < 2 || m[0] >= NCONN) continue;
            int k = m[0];
            if (n == 2 && m[1] == 0xFE) { r_dead[k] = 0; rlen[k] = 0; if (r_nacc < 16) r_acc[r_nacc++] = k; continue; }
            if (n == 2 && m[1] == 0xFD) { r_dead[k] = 1; continue; }
            r_append(k, m + 1, n - 1);
        } else r_append(0, m, n);
    }
    if (r < 0) r_closed = 1;
}
static int relay_open(const char *url, const char *code, const char *role, int timeout_ms) {
    char u[700]; size_t l = strlen(url);
    while (l && url[l - 1] == '/') l--;
    snprintf(u, sizeof u, "%.*s/room/%s?role=%s", (int)l, url, code, role);
    int r = ws_open(u, timeout_ms);
    if (r) return r;
    relay = role[0] == 'h' ? 1 : 2; r_closed = 0; r_nacc = 0;
    for (int k = 0; k < NCONN; k++) { r_open[k] = r_dead[k] = 0; rlen[k] = 0; }
    if (relay == 2) r_open[0] = 1;
    return 0;
}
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
    return 0;
}

int net_accept_poll(int timeout_ms) {
    if (relay == 1) {
        int waited = 0;
        for (;;) {
            relay_pump();
            if (r_nacc) { int k = r_acc[0]; memmove(r_acc, r_acc + 1, --r_nacc * sizeof r_acc[0]); r_open[k] = 1; return k + 1; }
            if (r_closed) return -1;
            if (waited >= timeout_ms) return 0;
            nap(); waited++;
        }
    }
    if (lsock == BAD_SOCK) return -1;
    int r = wait_readable(lsock, timeout_ms);
    if (r < 0) return -1;
    if (r == 0) return 0;
    int k = 0; while (k < NCONN && conn[k] != BAD_SOCK) k++;
    if (k == NCONN) return -1;
    conn[k] = accept(lsock, NULL, NULL);
    if (conn[k] == BAD_SOCK) return -1;
    rlen[k] = 0;
    tune(conn[k]);
    return k + 1;
}
void net_stop_listening(void) {
    if (relay) return; if (lsock != BAD_SOCK) { closesock(lsock); lsock = BAD_SOCK; } }

int net_connect(const char *host, uint16_t port, int timeout_ms) {
    char ps[8]; snprintf(ps, sizeof ps, "%u", port);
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
    if (relay) {
        if (!r_open[k] || r_closed) return -1;
        static uint8_t m[4 + 65536]; size_t o = 0;
        if (relay == 1) m[o++] = (uint8_t)k;
        m[o++] = type; m[o++] = len & 0xFF; m[o++] = len >> 8;
        memcpy(m + o, p, len); o += len;
        return ws_send(m, o) ? -1 : 0;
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
int net_recv_from(int k, uint8_t *type, uint8_t *buf, uint16_t *len, int timeout_ms) {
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
    if (relay) { r_open[k] = 0; rlen[k] = 0; return; } if (conn[k] != BAD_SOCK) { closesock(conn[k]); conn[k] = BAD_SOCK; } rlen[k] = 0; }

void net_close(void) {
    if (relay) { ws_close(); relay = 0; for (int k = 0; k < NCONN; k++) { r_open[k] = 0; rlen[k] = 0; } return; }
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
