#ifndef TB_UDP_H
#define TB_UDP_H
#include <stddef.h>
#include <stdint.h>
/* UDP datagrams to numbered peers, directly or through a TURN relay */
int  dg_open(int port);                         /* bind (0 = any port); 0 = ok */
int  dg_turn(const char *server, int port, const char *user, const char *pass,
             char *relayed, size_t rn, int timeout_ms);   /* get a relayed address "ip:port" */
int  dg_peer(const char *ipport);               /* peer id (opens the TURN channel to it) */
int  dg_send(int peer, const void *d, size_t n);
int  dg_recv(int *peer, char *from_ipport, size_t fn, uint8_t *buf, size_t cap, size_t *len);
void dg_tick(void);
void dg_forget(int peer);
void dg_close(void);
const char *dg_error(void);
#endif
