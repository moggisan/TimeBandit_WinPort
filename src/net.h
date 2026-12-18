#ifndef TB_NET_H
#define TB_NET_H
#include <stdint.h>
#include <stddef.h>

/* Minimal TCP transport with framed messages: [type u8][len u16 LE][payload]. */
enum { MSG_HELLO = 1, MSG_WELCOME = 2, MSG_INPUT = 3, MSG_CRC = 4, MSG_BYE = 5, MSG_START = 6,
       MSG_SAVE = 7, MSG_LOAD = 8, MSG_LOADDATA = 9,
       MSG_AWAY = 10, MSG_BACK = 11, MSG_RESUME = 12 };

int  net_init(void);
int  net_listen(uint16_t port);                 /* 0 ok */
int  net_accept_poll(int timeout_ms);           /* k>0: connection k-1 accepted, 0 not yet, -1 error */
void net_stop_listening(void);
int  net_connect(const char *host, uint16_t port, int timeout_ms); /* 0 ok */
int  net_send(uint8_t type, const void *p, uint16_t len);          /* 0 ok */
/* fetch one complete message if available (waits up to timeout_ms).
 * returns 1 with *type/buf/len filled, 0 none yet, -1 connection closed/error */
int  net_recv(uint8_t *type, uint8_t *buf, uint16_t *len, int timeout_ms);
void net_close(void);
/* the host has up to 3 connections (0..2); the plain calls above use connection 0 */
int  net_send_to(int k, uint8_t type, const void *p, uint16_t len);
int  net_recv_from(int k, uint8_t *type, uint8_t *buf, uint16_t *len, int timeout_ms);
void net_close_conn(int k);
/* online games through the relay: url like wss://timebandit-relay.example.workers.dev,
 * code = the room code. 0 = connected, else an HTTP status or -1 (net_relay_error says why) */
int  net_relay_host(const char *url, const char *code, int timeout_ms);
int  net_relay_join(const char *url, const char *code, int timeout_ms);
const char *net_relay_error(void);
int  net_send_all(uint8_t type, const void *p, uint16_t len);  /* host: to every joiner */
void net_flush(int frame);       /* relay: sends batched inputs (call once a frame) */
int  net_is_relay(void);
const char *net_transport(void);   /* "UDP", "UDP via relay", "relay" or "TCP" */
/* comma-separated local IPv4 addresses, for showing the host where to point the joiner */
void net_local_ips(char *out, size_t n);

#endif
