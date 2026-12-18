#ifndef WS_H
#define WS_H
#include <stddef.h>
#include <stdint.h>
/* 0 = connected; an HTTP status (e.g. 404, 409) or -1 on failure, with ws_error() saying why */
int  ws_open(const char *url, int timeout_ms);
int  ws_send(const uint8_t *d, size_t n);              /* one binary message */
int  ws_poll(uint8_t *buf, size_t cap, size_t *len);   /* 1 = a message, 0 = none yet, -1 = closed */
void ws_close(void);
const char *ws_error(void);
#endif
