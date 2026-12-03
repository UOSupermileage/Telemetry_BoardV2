#include "ntrip.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

#define RETRY_S 15       /* after every address failed */
#define RECONNECT_S 5    /* after the caster drops a working stream */
#define ATTEMPT_S 8      /* per address: connect + response header */
#define WATCHDOG_S 30    /* no RTCM for this long = reconnect */
#define MAX_ADDRS 8

typedef enum {
    IDLE,       /* waiting for next_connect */
    CONNECTING, /* non-blocking connect in progress */
    HANDSHAKE,  /* request sent, reading the response header */
    STREAMING,  /* forwarding RTCM to the UART */
} ntrip_state;

struct ntrip_client {
    const gps_config *cfg;
    int uart;
    char request[1024];

    ntrip_state state;
    int fd;
    struct sockaddr_storage addrs[MAX_ADDRS];
    socklen_t addr_lens[MAX_ADDRS];
    int naddrs, next_addr;
    char ip[INET6_ADDRSTRLEN];   /* address of the current attempt */
    char hdr[1024];
    size_t hdr_len;

    double next_connect, deadline, last_rtcm, last_gga;
    unsigned long rtcm_bytes;
};

/* ---------- request ---------- */

static void base64(const char *in, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *s = (const unsigned char *)in;
    size_t n = strlen(in);
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = s[i] << 16 | (i + 1 < n ? s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        *out++ = t[v >> 18 & 63];
        *out++ = t[v >> 12 & 63];
        *out++ = i + 1 < n ? t[v >> 6 & 63] : '=';
        *out++ = i + 2 < n ? t[v & 63] : '=';
    }
    *out = 0;
}

static void build_request(ntrip_client *c)
{
    const gps_config *cfg = c->cfg;
    size_t size = sizeof c->request;
    int k = snprintf(c->request, size,
                     "GET /%s HTTP/1.0\r\nUser-Agent: NTRIP ntrip-rtk/2.0\r\nAccept: */*\r\n",
                     cfg->ntrip_mount);
    if (*cfg->ntrip_user) {
        char cred[256], tok[352];
        snprintf(cred, sizeof cred, "%s:%s", cfg->ntrip_user, cfg->ntrip_pass);
        base64(cred, tok);
        k += snprintf(c->request + k, size - k, "Authorization: Basic %s\r\n", tok);
    }
    snprintf(c->request + k, size - k, "\r\n");
}

/* Only a 200 status line means a stream follows; SOURCETABLE 200 means the
 * caster did not recognise the mount. */
static bool accepted(const char *line, size_t len)
{
    static const char *ok[] = {"ICY 200", "HTTP/1.0 200", "HTTP/1.1 200"};
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++)
        if (len >= strlen(ok[i]) && !memcmp(line, ok[i], strlen(ok[i])))
            return true;
    return false;
}

/* ---------- addresses ---------- */

static void add_addr(ntrip_client *c, const void *sa, socklen_t len)
{
    if (c->naddrs < MAX_ADDRS) {
        memcpy(&c->addrs[c->naddrs], sa, len);
        c->addr_lens[c->naddrs++] = len;
    }
}

/* Every resolved address, then NAT64 for IPv4 literals. */
static void resolve(ntrip_client *c)
{
    const gps_config *cfg = c->cfg;
    c->naddrs = c->next_addr = 0;
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *res, *ai;
    if (getaddrinfo(cfg->ntrip_host, cfg->ntrip_port, &hints, &res) == 0) {
        for (ai = res; ai; ai = ai->ai_next)
            add_addr(c, ai->ai_addr, ai->ai_addrlen);
        freeaddrinfo(res);
    } else {
        log_msg("caster %s: cannot resolve", cfg->ntrip_host);
    }

    struct in_addr v4;
    if (inet_pton(AF_INET, cfg->ntrip_host, &v4) == 1) {
        struct sockaddr_in6 a = {.sin6_family = AF_INET6, .sin6_port = htons(atoi(cfg->ntrip_port))};
        a.sin6_addr.s6_addr[1] = 0x64;
        a.sin6_addr.s6_addr[2] = 0xff;
        a.sin6_addr.s6_addr[3] = 0x9b;
        memcpy(&a.sin6_addr.s6_addr[12], &v4, 4);
        add_addr(c, &a, sizeof a);
    }
}

/* ---------- state machine ---------- */

static void close_socket(ntrip_client *c)
{
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
}

/* Start a connection to the next untried address, or go IDLE until the
 * retry time once every address has failed. */
static void attempt_next(ntrip_client *c, double t);

/* Give up on the current address and move to the next one. */
static void attempt_failed(ntrip_client *c, double t, const char *why)
{
    log_msg("caster %s failed: %s", c->ip, why);
    close_socket(c);
    attempt_next(c, t);
}

static void attempt_next(ntrip_client *c, double t)
{
    while (c->next_addr < c->naddrs) {
        int i = c->next_addr++;
        const struct sockaddr *sa = (const struct sockaddr *)&c->addrs[i];
        const void *a = sa->sa_family == AF_INET6 ? (const void *)&((const struct sockaddr_in6 *)sa)->sin6_addr
                                                  : (const void *)&((const struct sockaddr_in *)sa)->sin_addr;
        inet_ntop(sa->sa_family, a, c->ip, sizeof c->ip);

        c->fd = socket(sa->sa_family, SOCK_STREAM | SOCK_NONBLOCK, 0);
        if (c->fd < 0)
            continue;
        c->hdr_len = 0;
        c->deadline = t + ATTEMPT_S;
        if (connect(c->fd, sa, c->addr_lens[i]) == 0 || errno == EINPROGRESS) {
            c->state = CONNECTING;
            return;
        }
        log_msg("caster %s failed: %s", c->ip, strerror(errno));
        close_socket(c);
    }
    c->state = IDLE;
    c->next_connect = t + RETRY_S;
}

static void on_connected(ntrip_client *c, double t)
{
    int err = 0;
    socklen_t len = sizeof err;
    getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len);
    if (err) {
        attempt_failed(c, t, strerror(err));
        return;
    }
    /* The request is far smaller than any socket buffer. */
    if (send(c->fd, c->request, strlen(c->request), MSG_NOSIGNAL) < 0) {
        attempt_failed(c, t, strerror(errno));
        return;
    }
    c->state = HANDSHAKE;
}

static void start_streaming(ntrip_client *c, double t, const char *body, size_t n)
{
    write_all(c->uart, body, n);
    c->rtcm_bytes += n;
    int on = 1;
    setsockopt(c->fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
    c->state = STREAMING;
    c->last_rtcm = t;
    c->last_gga = 0;
    log_msg("connected to caster %s:%s/%s", c->ip, c->cfg->ntrip_port, c->cfg->ntrip_mount);
}

static void on_header_data(ntrip_client *c, double t)
{
    ssize_t r = recv(c->fd, c->hdr + c->hdr_len, sizeof c->hdr - c->hdr_len, 0);
    if (r < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (r > 0)
        c->hdr_len += (size_t)r;

    char *eol = memmem(c->hdr, c->hdr_len, "\r\n", 2);
    if (!eol && r > 0 && c->hdr_len < sizeof c->hdr)
        return; /* status line incomplete */

    size_t l1 = eol ? (size_t)(eol - c->hdr) : c->hdr_len;
    if (!eol || !accepted(c->hdr, l1)) {
        char why[128];
        if (l1) {
            int k = snprintf(why, sizeof why, "refused: ");
            for (size_t i = 0; i < l1 && i < 80; i++) /* printable only */
                why[k++] = c->hdr[i] >= ' ' && c->hdr[i] <= '~' ? c->hdr[i] : '.';
            why[k] = 0;
        } else
            snprintf(why, sizeof why, "refused: closed without a reply");
        attempt_failed(c, t, why);
        return;
    }

    /* Wait for the end of the header unless the caster skips it (ICY). */
    char *end = memmem(c->hdr, c->hdr_len, "\r\n\r\n", 4);
    if (!end && r > 0 && c->hdr_len < sizeof c->hdr && strncmp(c->hdr, "ICY", 3))
        return;
    char *body = end ? end + 4 : eol + 2;
    start_streaming(c, t, body, (size_t)(c->hdr + c->hdr_len - body));
}

static void on_stream_data(ntrip_client *c, double t)
{
    char buf[4096];
    ssize_t r = recv(c->fd, buf, sizeof buf, 0);
    if (r > 0) {
        write_all(c->uart, buf, (size_t)r);
        c->rtcm_bytes += (size_t)r;
        c->last_rtcm = t;
        return;
    }
    if (r < 0 && (errno == EAGAIN || errno == EINTR))
        return;
    if (r == 0)
        log_msg("caster closed connection");
    else
        log_msg("caster read error: %s", strerror(errno));
    close_socket(c);
    c->state = IDLE;
    c->next_connect = t + RECONNECT_S;
}

/* ---------- public ---------- */

ntrip_client *ntrip_new(const gps_config *cfg, int uart_fd)
{
    ntrip_client *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->cfg = cfg;
    c->uart = uart_fd;
    c->fd = -1;
    c->state = IDLE;
    build_request(c);
    return c;
}

void ntrip_free(ntrip_client *c)
{
    if (!c)
        return;
    close_socket(c);
    free(c);
}

void ntrip_tick(ntrip_client *c, double t, const char *gga)
{
    switch (c->state) {
    case IDLE:
        if (t >= c->next_connect) {
            resolve(c);
            attempt_next(c, t);
        }
        break;
    case CONNECTING:
    case HANDSHAKE:
        if (t > c->deadline)
            attempt_failed(c, t, "timed out");
        break;
    case STREAMING:
        if (t - c->last_rtcm > WATCHDOG_S) {
            log_msg("no RTCM for %ds, reconnecting", WATCHDOG_S);
            close_socket(c);
            c->state = IDLE;
            c->next_connect = t + 2;
        } else if (*gga && t - c->last_gga >= c->cfg->gga_interval) {
            send(c->fd, gga, strlen(gga), MSG_NOSIGNAL | MSG_DONTWAIT);
            c->last_gga = t;
        }
        break;
    }
}

int ntrip_fd(const ntrip_client *c)
{
    return c->fd;
}

short ntrip_events(const ntrip_client *c)
{
    return c->state == CONNECTING ? POLLOUT : POLLIN;
}

void ntrip_on_ready(ntrip_client *c, short revents, double t)
{
    if (!revents)
        return;
    switch (c->state) {
    case CONNECTING:
        on_connected(c, t);
        break;
    case HANDSHAKE:
        on_header_data(c, t);
        break;
    case STREAMING:
        on_stream_data(c, t);
        break;
    case IDLE:
        break;
    }
}

bool ntrip_connected(const ntrip_client *c)
{
    return c->state == STREAMING;
}

unsigned long ntrip_rtcm_bytes(const ntrip_client *c)
{
    return c->rtcm_bytes;
}
