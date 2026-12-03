/* NTRIP client: pulls RTCM3 corrections from a caster into the receiver's
 * UART and uploads the receiver's GGA so the caster can pick a base.
 *
 * Fully non-blocking (except DNS for hostnames), so a slow or dead caster
 * never stalls the NMEA/JSON output. Reconnects on failure and tries NAT64
 * (64:ff9b::/96) for IPv4 casters on IPv6-only links. */
#ifndef NTRIP_H
#define NTRIP_H

#include <stdbool.h>

#include "config.h"

typedef struct ntrip_client ntrip_client;

ntrip_client *ntrip_new(const gps_config *cfg, int uart_fd);
void ntrip_free(ntrip_client *c);

/* Call every loop iteration: starts connections when due, enforces
 * timeouts and the RTCM watchdog, and uploads gga (may be "") every
 * GGA_INTERVAL. */
void ntrip_tick(ntrip_client *c, double now, const char *gga);

/* poll() integration: fd (-1 when idle) and the events it waits for. */
int ntrip_fd(const ntrip_client *c);
short ntrip_events(const ntrip_client *c);
void ntrip_on_ready(ntrip_client *c, short revents, double now);

bool ntrip_connected(const ntrip_client *c);   /* streaming corrections */
unsigned long ntrip_rtcm_bytes(const ntrip_client *c);

#endif
