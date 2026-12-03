#include "config.h"

#include "util.h"

void config_load(gps_config *cfg)
{
    cfg->gps_dev = env_str("GPS_DEV", "/dev/ttyS0");
    cfg->ntrip_host = env_str("NTRIP_HOST", "142.41.245.88");
    cfg->ntrip_port = env_str("NTRIP_PORT", "2107");
    cfg->ntrip_mount = env_str("NTRIP_MOUNT", "Gatineau_RTCM3x");
    cfg->ntrip_user = env_str("NTRIP_USER", "");
    cfg->ntrip_pass = env_str("NTRIP_PASS", "");
    cfg->gga_interval = env_double("GGA_INTERVAL", 10);
    cfg->nmea_port = env_int("NMEA_TCP_PORT", 10110);
    cfg->json_port = env_int("JSON_TCP_PORT", 10111);
    cfg->status_interval = env_double("STATUS_INTERVAL", 30);
}
