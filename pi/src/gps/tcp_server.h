/* Broadcast-only TCP server: every client gets every byte sent.
 * Clients that disconnect or fall behind are dropped. */
#ifndef TCP_SERVER_H
#define TCP_SERVER_H

#include <stddef.h>

typedef struct tcp_server tcp_server;

/* Listen on all interfaces (IPv4 + IPv6). name is used in log lines. */
tcp_server *tcp_server_new(int port, const char *name);
void tcp_server_free(tcp_server *s);

int tcp_server_fd(const tcp_server *s);   /* poll for POLLIN, then accept */
void tcp_server_accept(tcp_server *s);
void tcp_server_send(tcp_server *s, const void *buf, size_t n);
int tcp_server_clients(const tcp_server *s);

#endif
