/* Runtime configuration, read from the environment
 * (systemd loads /etc/default/ntrip-rtk). */
#ifndef CONFIG_H
#define CONFIG_H

typedef struct {
    const char *gps_dev;      /* GPS_DEV        UART device */
    const char *ntrip_host;   /* NTRIP_HOST     caster address */
    const char *ntrip_port;   /* NTRIP_PORT */
    const char *ntrip_mount;  /* NTRIP_MOUNT    case sensitive */
    const char *ntrip_user;   /* NTRIP_USER     empty = no auth */
    const char *ntrip_pass;   /* NTRIP_PASS */
    double gga_interval;      /* GGA_INTERVAL   s between position uploads */
    int nmea_port;            /* NMEA_TCP_PORT  raw NMEA passthrough, 0 = off */
    int json_port;            /* JSON_TCP_PORT  one JSON fix per line, 0 = off */
    double status_interval;   /* STATUS_INTERVAL s between journal status lines */
} gps_config;

void config_load(gps_config *cfg);

#endif
