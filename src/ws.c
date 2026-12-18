/* Minimal WebSocket client for the online (relay) games: binary messages only.
 * Windows: WinHTTP (handles wss:// and TLS itself). Elsewhere: plain ws:// over a TCP socket,
 * used for local testing against `wrangler dev`.
 * A receiver thread queues whole incoming messages; ws_poll() takes them one at a time. */
#include "ws.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct msg { struct msg *next; size_t len; uint8_t data[]; } msg_t;
static msg_t *q_head, *q_tail;
static volatile int ws_state;           /* 0 closed, 1 open, -1 failed / closed by the other side */
static char ws_err[160];

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <winhttp.h>
static CRITICAL_SECTION q_lock; static int q_lock_init;
static void lock(void) { if (!q_lock_init) { InitializeCriticalSection(&q_lock); q_lock_init = 1; } EnterCriticalSection(&q_lock); }
static void unlock(void) { LeaveCriticalSection(&q_lock); }
#else
#  include <pthread.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <netdb.h>
#  include <unistd.h>
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER, s_lock = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&q_lock); }
static void unlock(void) { pthread_mutex_unlock(&q_lock); }
#endif

static void q_push(const uint8_t *d, size_t n) {
    msg_t *m = malloc(sizeof *m + n); if (!m) return;
    m->next = NULL; m->len = n; memcpy(m->data, d, n);
    lock(); if (q_tail) q_tail->next = m; else q_head = m; q_tail = m; unlock();
}
int ws_poll(uint8_t *buf, size_t cap, size_t *len) {
    lock();
    msg_t *m = q_head;
    if (m) { q_head = m->next; if (!q_head) q_tail = NULL; }
    unlock();
    if (m) { size_t n = m->len < cap ? m->len : cap; memcpy(buf, m->data, n); *len = n; free(m); return 1; }
    return ws_state == 1 ? 0 : -1;
}
const char *ws_error(void) { return ws_err; }

/* split ws[s]://host[:port]/path */
static int parse_url(const char *url, int *secure, char *host, size_t hn, int *port, char *path, size_t pn) {
    const char *p;
    if (!strncmp(url, "wss://", 6)) { *secure = 1; p = url + 6; *port = 443; }
    else if (!strncmp(url, "ws://", 5)) { *secure = 0; p = url + 5; *port = 80; }
    else return -1;
    const char *slash = strchr(p, '/'), *colon = strchr(p, ':');
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    if (colon && (!slash || colon < slash)) { hl = colon - p; *port = atoi(colon + 1); }
    if (hl == 0 || hl >= hn) return -1;
    memcpy(host, p, hl); host[hl] = 0;
    snprintf(path, pn, "%s", slash ? slash : "/");
    return 0;
}

#ifdef _WIN32
static HINTERNET h_sess, h_conn, h_req, h_ws;
static HANDLE rx_thread;
static DWORD WINAPI rx_main(LPVOID arg) {
    (void)arg;
    size_t cap = 1 << 16, have = 0; uint8_t *buf = malloc(cap);
    for (;;) {
        if (have + 8192 > cap) { cap *= 2; buf = realloc(buf, cap); }
        DWORD got = 0; WINHTTP_WEB_SOCKET_BUFFER_TYPE type;
        DWORD r = WinHttpWebSocketReceive(h_ws, buf + have, (DWORD)(cap - have), &got, &type);
        if (r != NO_ERROR) { snprintf(ws_err, sizeof ws_err, "connection lost (%lu)", (unsigned long)r); break; }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) { snprintf(ws_err, sizeof ws_err, "closed by the relay"); break; }
        have += got;
        if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE || type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
            if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) q_push(buf, have);
            have = 0;
        }
    }
    free(buf);
    ws_state = -1;
    return 0;
}
int ws_open(const char *url, int timeout_ms) {
    int secure, port; char host[256], path[512];
    ws_err[0] = 0;
    if (parse_url(url, &secure, host, sizeof host, &port, path, sizeof path)) { snprintf(ws_err, sizeof ws_err, "bad relay address"); return -1; }
    wchar_t whost[256], wpath[512];
    MultiByteToWideChar(CP_UTF8, 0, host, -1, whost, 256);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 512);
    h_sess = WinHttpOpen(L"TimeBandit", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h_sess) h_sess = WinHttpOpen(L"TimeBandit", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!h_sess) { snprintf(ws_err, sizeof ws_err, "WinHTTP isn't available"); return -1; }
    WinHttpSetTimeouts(h_sess, timeout_ms, timeout_ms, timeout_ms, 0);
    h_conn = WinHttpConnect(h_sess, whost, (INTERNET_PORT)port, 0);
    h_req = h_conn ? WinHttpOpenRequest(h_conn, L"GET", wpath, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        secure ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (!h_req || !WinHttpSetOption(h_req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0) ||
        !WinHttpSendRequest(h_req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, NULL, 0, 0, 0) ||
        !WinHttpReceiveResponse(h_req, NULL)) {
        snprintf(ws_err, sizeof ws_err, "couldn't reach the relay (error %lu)", (unsigned long)GetLastError());
        ws_close(); return -1;
    }
    DWORD status = 0, sl = sizeof status;
    WinHttpQueryHeaders(h_req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sl, NULL);
    if (status != 101) {
        char body[160] = ""; DWORD got = 0;
        WinHttpReadData(h_req, body, sizeof body - 1, &got); body[got] = 0;
        snprintf(ws_err, sizeof ws_err, "%s", body[0] ? body : "the relay refused the connection");
        ws_close(); return (int)status;
    }
    h_ws = WinHttpWebSocketCompleteUpgrade(h_req, 0);
    WinHttpCloseHandle(h_req); h_req = NULL;
    if (!h_ws) { snprintf(ws_err, sizeof ws_err, "WebSocket upgrade failed"); ws_close(); return -1; }
    ws_state = 1;
    rx_thread = CreateThread(NULL, 0, rx_main, NULL, 0, NULL);
    return 0;
}
int ws_send(const uint8_t *d, size_t n) {
    if (ws_state != 1) return -1;
    return WinHttpWebSocketSend(h_ws, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE, (PVOID)d, (DWORD)n) == NO_ERROR ? 0 : -1;
}
void ws_close(void) {
    if (h_ws) { WinHttpWebSocketClose(h_ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0); }
    if (rx_thread) { WaitForSingleObject(rx_thread, 1000); CloseHandle(rx_thread); rx_thread = NULL; }
    if (h_ws) { WinHttpCloseHandle(h_ws); h_ws = NULL; }
    if (h_req) { WinHttpCloseHandle(h_req); h_req = NULL; }
    if (h_conn) { WinHttpCloseHandle(h_conn); h_conn = NULL; }
    if (h_sess) { WinHttpCloseHandle(h_sess); h_sess = NULL; }
    ws_state = 0;
}
#else
static int sk = -1; static pthread_t rx_thread; static int rx_started;
static int read_n(uint8_t *b, size_t n) {
    while (n) { ssize_t r = recv(sk, b, n, 0); if (r <= 0) return -1; b += r; n -= (size_t)r; }
    return 0;
}
static int send_frame(int op, const uint8_t *d, size_t n) {
    uint8_t h[14]; size_t hl = 0;
    h[hl++] = 0x80 | (uint8_t)op;
    if (n < 126) h[hl++] = 0x80 | (uint8_t)n;
    else if (n < 65536) { h[hl++] = 0x80 | 126; h[hl++] = n >> 8; h[hl++] = n & 0xFF; }
    else { h[hl++] = 0x80 | 127; for (int i = 7; i >= 0; i--) h[hl++] = (uint8_t)((uint64_t)n >> (8 * i)); }
    uint8_t key[4] = { (uint8_t)rand(), (uint8_t)rand(), (uint8_t)rand(), (uint8_t)rand() };
    memcpy(h + hl, key, 4); hl += 4;
    uint8_t *f = malloc(hl + n); if (!f) return -1;
    memcpy(f, h, hl);
    for (size_t i = 0; i < n; i++) f[hl + i] = d[i] ^ key[i & 3];
    pthread_mutex_lock(&s_lock);
    size_t off = 0; int ok = 0;
    while (off < hl + n) { ssize_t r = send(sk, f + off, hl + n - off, 0); if (r <= 0) { ok = -1; break; } off += (size_t)r; }
    pthread_mutex_unlock(&s_lock);
    free(f);
    return ok;
}
static void *rx_main(void *arg) {
    (void)arg;
    size_t cap = 1 << 16, have = 0; uint8_t *buf = malloc(cap);
    for (;;) {
        uint8_t h[2]; if (read_n(h, 2)) break;
        int fin = h[0] & 0x80, op = h[0] & 0x0F; uint64_t n = h[1] & 0x7F;
        if (n == 126) { uint8_t e[2]; if (read_n(e, 2)) break; n = (uint64_t)e[0] << 8 | e[1]; }
        else if (n == 127) { uint8_t e[8]; if (read_n(e, 8)) break; n = 0; for (int i = 0; i < 8; i++) n = n << 8 | e[i]; }
        uint8_t key[4] = { 0 }; int masked = h[1] & 0x80;
        if (masked && read_n(key, 4)) break;
        if (have + n > cap) { while (have + n > cap) cap *= 2; buf = realloc(buf, cap); }
        if (read_n(buf + have, (size_t)n)) break;
        if (masked) for (uint64_t i = 0; i < n; i++) buf[have + i] ^= key[i & 3];
        if (op == 8) { snprintf(ws_err, sizeof ws_err, "closed by the relay"); break; }
        if (op == 9) { send_frame(10, buf + have, (size_t)n); continue; }
        if (op == 10) continue;
        have += (size_t)n;
        if (fin) { q_push(buf, have); have = 0; }
    }
    free(buf);
    ws_state = -1;
    return NULL;
}
int ws_open(const char *url, int timeout_ms) {
    int secure, port; char host[256], path[512];
    ws_err[0] = 0;
    if (parse_url(url, &secure, host, sizeof host, &port, path, sizeof path)) { snprintf(ws_err, sizeof ws_err, "bad relay address"); return -1; }
    if (secure) { snprintf(ws_err, sizeof ws_err, "wss:// needs the Windows build"); return -1; }
    struct addrinfo hints = { 0 }, *res; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    char ps[16]; snprintf(ps, sizeof ps, "%d", port);
    if (getaddrinfo(host, ps, &hints, &res)) { snprintf(ws_err, sizeof ws_err, "can't find %s", host); return -1; }
    sk = socket(res->ai_family, SOCK_STREAM, 0);
    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    setsockopt(sk, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (sk < 0 || connect(sk, res->ai_addr, res->ai_addrlen)) { freeaddrinfo(res); snprintf(ws_err, sizeof ws_err, "couldn't reach the relay"); ws_close(); return -1; }
    freeaddrinfo(res);
    int one = 1; setsockopt(sk, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    char req[1024];
    int rl = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                      "Sec-WebSocket-Key: dGJ0aW1lYmFuZGl0a2V5MQ==\r\nSec-WebSocket-Version: 13\r\n\r\n", path, host, port);
    if (send(sk, req, rl, 0) != rl) { ws_close(); return -1; }
    char resp[2048]; size_t got = 0;
    while (got < sizeof resp - 1) {
        ssize_t r = recv(sk, resp + got, 1, 0); if (r <= 0) break; got++;
        if (got >= 4 && !memcmp(resp + got - 4, "\r\n\r\n", 4)) break;
    }
    resp[got] = 0;
    int status = 0; sscanf(resp, "HTTP/1.1 %d", &status);
    if (status != 101) {
        char body[160] = ""; ssize_t r = recv(sk, body, sizeof body - 1, 0); if (r > 0) body[r] = 0;
        snprintf(ws_err, sizeof ws_err, "%s", body[0] ? body : "the relay refused the connection");
        ws_close(); return status ? status : -1;
    }
    tv.tv_sec = 0; tv.tv_usec = 0; setsockopt(sk, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ws_state = 1;
    rx_started = pthread_create(&rx_thread, NULL, rx_main, NULL) == 0;
    return 0;
}
int ws_send(const uint8_t *d, size_t n) { return ws_state == 1 ? send_frame(2, d, n) : -1; }
void ws_close(void) {
    if (sk >= 0) { if (ws_state == 1) send_frame(8, (const uint8_t *)"\x03\xe8", 2); shutdown(sk, SHUT_RDWR); }
    if (rx_started) { pthread_join(rx_thread, NULL); rx_started = 0; }
    if (sk >= 0) { close(sk); sk = -1; }
    ws_state = 0;
}
#endif
