/* NMEA 0183 parser: turns the receiver's byte stream into one gps_fix per
 * epoch (the burst of sentences the receiver sends each second).
 *
 * Usage:
 *   nmea_parser *p = nmea_new();
 *   nmea_feed(p, bytes, n);            // as UART data arrives
 *   nmea_flush(p);                     // when the UART goes quiet
 *   gps_fix fix;
 *   while (nmea_take(p, &fix)) ...     // completed epochs
 */
#ifndef NMEA_H
#define NMEA_H

#include <stdbool.h>
#include <stddef.h>

/* GGA fix quality. */
enum {
    FIX_NONE = 0,
    FIX_GPS = 1,
    FIX_DGPS = 2,
    FIX_RTK_FIXED = 4,
    FIX_RTK_FLOAT = 5,
    FIX_DEAD_RECKONING = 6,
};

/* Constellations, as reported in GSV/GSA. */
typedef enum {
    SYS_GPS,
    SYS_GLONASS,
    SYS_GALILEO,
    SYS_BEIDOU,
    SYS_QZSS,
    SYS_NAVIC,
    SYS_UNKNOWN,
} gnss_system;

#define GPS_MAX_SATS 64

/* One satellite in view. Unknown ints are -1. */
typedef struct {
    gnss_system sys;
    int prn;
    int elev_deg;
    int azim_deg;
    int snr_db;          /* strongest signal (receivers report one per band) */
    bool used;           /* in the position solution */
} gps_sat;

/* Unknown numbers are NAN, unknown ints are -1, unknown strings are "". */
typedef struct {
    char time[32];       /* ISO 8601 UTC, e.g. 2026-11-04T20:37:22.000Z */
    int quality;         /* FIX_* */
    double lat, lon;     /* degrees, south/west negative */
    double alt_msl;      /* m above mean sea level */
    double geoid_sep;    /* m, ellipsoid height = alt_msl + geoid_sep */
    double speed_mps;
    double track_deg;    /* course over ground, true north */
    int sats_used;
    int sats_view;       /* unique satellites across all constellations */
    double hdop, pdop, vdop;
    double corr_age;     /* s since last differential correction */
    int nsats;           /* entries in sats */
    gps_sat sats[GPS_MAX_SATS];
} gps_fix;

typedef struct nmea_parser nmea_parser;

nmea_parser *nmea_new(void);
void nmea_free(nmea_parser *p);

void nmea_feed(nmea_parser *p, const char *buf, size_t n);
void nmea_flush(nmea_parser *p);       /* close the current epoch now */
bool nmea_pending(const nmea_parser *p);/* an epoch is being accumulated */
bool nmea_take(nmea_parser *p, gps_fix *out);

/* Latest valid GGA sentence (with CRLF) for uploading to the caster, or "". */
const char *nmea_last_gga(const nmea_parser *p);

const char *fix_quality_name(int quality);
const char *gnss_system_name(gnss_system sys);

#endif
