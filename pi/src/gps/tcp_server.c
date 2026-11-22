#include "tcp_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

#define MAX_CLIENTS 8

struct tcp_server {
    int fd;
    const char *name;
    int clients[MAX_CLIENTS];
    int n;
};

tcp_server *tcp_server_new(int port, const char *name)
{
    int fd = socket(AF_INET6, SOCK_STREAM, 0), on = 1, off = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
    struct sockaddr_in6 a = {.sin6_family = AF_INET6, .sin6_port = htons(port), .sin6_addr = in6addr_any};
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 8) < 0) {
        perror(name);
        if (fd >= 0)
            close(fd);
        return NULL;
    }
    tcp_server *s = calloc(1, sizeof *s);
    s->fd = fd;
    s->name = name;
    log_msg("%s server listening on port %d", name, port);
    return s;
}

void tcp_server_free(tcp_server *s)
{
    if (!s)
        return;
    for (int i = 0; i < s->n; i++)
        close(s->clients[i]);
    close(s->fd);
    free(s);
}

int tcp_server_fd(const tcp_server *s)
{
    return s ? s->fd : -1;
}

int tcp_server_clients(const tcp_server *s)
{
    return s ? s->n : 0;
}

void tcp_server_accept(tcp_server *s)
{
    struct sockaddr_in6 a;
    socklen_t al = sizeof a;
    int c = accept(s->fd, (struct sockaddr *)&a, &al);
    if (c < 0)
        return;
    if (s->n == MAX_CLIENTS) {
        close(c);
        return;
    }
    char ip[INET6_ADDRSTRLEN];
    inet_ntop(AF_INET6, &a.sin6_addr, ip, sizeof ip);
    s->clients[s->n++] = c;
    log_msg("%s client connected: %s", s->name, ip);
}

void tcp_server_send(tcp_server *s, const void *buf, size_t n)
{
    if (!s)
        return;
    int kept = 0;
    for (int i = 0; i < s->n; i++) {
        if (send(s->clients[i], buf, n, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)n)
            s->clients[kept++] = s->clients[i];
        else
            close(s->clients[i]);
    }
    s->n = kept;
}
