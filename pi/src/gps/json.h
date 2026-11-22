/* JSON Lines encoding of a fix, for telemetry consumers.
 *
 * {"class":"fix","time":"2026-11-04T20:37:22.000Z","fix":"GPS","quality":1,
 *  "lat":45.42049037,"lon":-75.68055223,"alt_msl_m":71.713,"geoid_sep_m":-34.148,
 *  "speed_mps":0.009,"track_deg":72.42,"sats_used":24,"sats_view":38,
 *  "hdop":0.90,"pdop":1.11,"vdop":0.84,"corr_age_s":null,
 *  "caster":"down","rtcm_bytes":0,
 *  "sats":[{"sys":"GPS","prn":7,"el":45,"az":304,"snr":27,"used":true},...]}
 *
 * Unknown values are null. One object per line, newline terminated.
 * "sats" is always the last key. A full sky fits in JSON_MAX_LINE. */
#ifndef JSON_H
#define JSON_H

#include <stdbool.h>
#include <stddef.h>

#include "nmea.h"

#define JSON_MAX_LINE 8192

/* Returns the length written (excluding NUL), or 0 if buf is too small. */
size_t fix_to_json(const gps_fix *fix, bool caster_up, unsigned long rtcm_bytes,
                   char *buf, size_t size);

#endif
