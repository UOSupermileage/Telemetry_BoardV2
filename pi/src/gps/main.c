/* ntrip_rtk: GNSS service for the LC29H(DA) HAT.
 *
 *   UART  -> nmea parser -> JSON fixes  (TCP JSON_TCP_PORT, default 10111)
 *         -> raw NMEA passthrough       (TCP NMEA_TCP_PORT, default 10110)
 *   caster -> RTCM3 -> UART, with GGA uploaded back to the caster
 *
 * Config comes from the environment (/etc/default/ntrip-rtk), see config.h. */
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#include "config.h"
#include "json.h"
#include "nmea.h"
#include "ntrip.h"
#include "serial.h"
#include "tcp_server.h"
#include "util.h"

/* The receiver sends each epoch as one burst; this much silence ends it. */
#define EPOCH_GAP_MS 50

static void log_status(const gps_fix *f, const ntrip_client *ntrip,
                       const tcp_server *nmea, const tcp_server *json)
{
    char sats[16] = "?", hdop[16] = "?";
    if (f->sats_used >= 0)
        snprintf(sats, sizeof sats, "%02d", f->sats_used);
    if (!isnan(f->hdop))
        snprintf(hdop, sizeof hdop, "%.2f", f->hdop);
    log_msg("fix=%s sats=%s hdop=%s rtcm_rx=%luB caster=%s nmea_clients=%d json_clients=%d",
            f->quality < 0 ? "?" : fix_quality_name(f->quality), sats, hdop,
            ntrip_rtcm_bytes(ntrip), ntrip_connected(ntrip) ? "up" : "down",
            tcp_server_clients(nmea), tcp_server_clients(json));
}

/* Hand each completed epoch to JSON clients and remember it for status. */
static void publish_fixes(nmea_parser *parser, const ntrip_client *ntrip,
                          tcp_server *json, gps_fix *latest)
{
    static gps_fix fix;
    static char line[JSON_MAX_LINE];
    while (nmea_take(parser, &fix)) {
        *latest = fix;
        size_t n = fix_to_json(&fix, ntrip_connected(ntrip), ntrip_rtcm_bytes(ntrip),
                               line, sizeof line);
        if (n)
            tcp_server_send(json, line, n);
    }
}

int main(void)
{
    gps_config cfg;
    config_load(&cfg);
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    int uart = serial_open(cfg.gps_dev);
    if (uart < 0)
        return 1;
    tcp_server *nmea_srv = cfg.nmea_port ? tcp_server_new(cfg.nmea_port, "NMEA") : NULL;
    tcp_server *json_srv = cfg.json_port ? tcp_server_new(cfg.json_port, "JSON") : NULL;
    if ((cfg.nmea_port && !nmea_srv) || (cfg.json_port && !json_srv))
        return 1;
    nmea_parser *parser = nmea_new();
    ntrip_client *ntrip = ntrip_new(&cfg, uart);
    if (!parser || !ntrip)
        return 1;

    gps_fix latest = {.quality = -1, .sats_used = -1, .hdop = NAN};
    double last_status = 0;
    char buf[8192];

    for (;;) {
        ntrip_tick(ntrip, now(), nmea_last_gga(parser));

        enum { P_UART, P_NMEA, P_JSON, P_CASTER, P_COUNT };
        struct pollfd p[P_COUNT] = {
            [P_UART] = {uart, POLLIN, 0},
            [P_NMEA] = {tcp_server_fd(nmea_srv), POLLIN, 0},
            [P_JSON] = {tcp_server_fd(json_srv), POLLIN, 0},
            [P_CASTER] = {ntrip_fd(ntrip), ntrip_events(ntrip), 0},
        };
        int timeout = nmea_pending(parser) ? EPOCH_GAP_MS : 1000;
        int ready = poll(p, P_COUNT, timeout);
        double t = now();

        if (p[P_UART].revents & POLLIN) {
            ssize_t r = read(uart, buf, sizeof buf);
            if (r > 0) {
                tcp_server_send(nmea_srv, buf, (size_t)r);
                nmea_feed(parser, buf, (size_t)r);
            }
        } else if (ready == 0 && nmea_pending(parser)) {
            nmea_flush(parser); /* UART went quiet: epoch complete */
        }
        publish_fixes(parser, ntrip, json_srv, &latest);

        if (p[P_NMEA].revents & POLLIN)
            tcp_server_accept(nmea_srv);
        if (p[P_JSON].revents & POLLIN)
            tcp_server_accept(json_srv);
        ntrip_on_ready(ntrip, p[P_CASTER].revents, t);

        if (t - last_status >= cfg.status_interval) {
            last_status = t;
            log_status(&latest, ntrip, nmea_srv, json_srv);
        }
    }
}
