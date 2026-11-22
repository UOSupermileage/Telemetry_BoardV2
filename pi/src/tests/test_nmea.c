/* Parser tests using sentences recorded from the LC29H on UOSM-PI-01. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "json.h"
#include "nmea.h"

static int failures;

#define CHECK(cond)                                                   \
    do {                                                              \
        if (!(cond)) {                                                \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                               \
        }                                                             \
    } while (0)

#define NEAR(a, b, eps) CHECK(fabs((a) - (b)) < (eps))

static void feed(nmea_parser *p, const char *s)
{
    nmea_feed(p, s, strlen(s));
}

/* No fix yet: satellites heard but no position. */
static const char *NO_FIX =
    "$GNGGA,194550.000,,,,,0,00,99.99,,M,,M,,*44\r\n"
    "$GNRMC,194550.000,V,,,,,,,041126,,,N,V*25\r\n"
    "$GNGSA,A,1,,,,,,,,,,,,,99.99,99.99,99.99,1*33\r\n"
    "$GPGSV,1,1,04,07,,,28,09,,,30,18,,,21,26,,,23,1*68\r\n"
    "$GPGSV,1,1,02,09,,,19,26,,,24,8*6C\r\n" /* same sats, L5 band */
    "$GLGSV,1,1,02,66,,,25,75,,,32,1*7E\r\n"
    "$GBGSV,1,1,02,25,,,17,41,,,36,1*75\r\n";

static const char *FIXED =
    "$GNGGA,203722.000,4525.229422,N,07540.833134,W,1,24,0.90,71.713,M,-34.148,M,,*7E\r\n"
    "$GNRMC,203722.000,A,4525.229422,N,07540.833134,W,0.018,072.42,041126,,,A,V*27\r\n";

static void test_no_fix_epoch(void)
{
    nmea_parser *p = nmea_new();
    gps_fix f;
    feed(p, NO_FIX);
    CHECK(!nmea_take(p, &f)); /* still accumulating */
    CHECK(nmea_pending(p));
    CHECK(!strcmp(nmea_last_gga(p), "")); /* no-fix GGA is not uploaded */

    feed(p, FIXED); /* new time closes the previous epoch */
    CHECK(nmea_take(p, &f));
    CHECK(!strcmp(f.time, "2026-11-04T19:45:50.000Z"));
    CHECK(f.quality == FIX_NONE);
    CHECK(isnan(f.lat) && isnan(f.lon));
    CHECK(f.sats_used == 0);
    CHECK(f.sats_view == 8); /* 4 GPS + 2 GLONASS + 2 BeiDou, deduplicated */
    NEAR(f.pdop, 99.99, 1e-6);
    nmea_free(p);
}

static void test_fixed_epoch(void)
{
    nmea_parser *p = nmea_new();
    gps_fix f;
    feed(p, FIXED);
    nmea_flush(p); /* UART went quiet */
    CHECK(nmea_take(p, &f));
    CHECK(!strcmp(f.time, "2026-11-04T20:37:22.000Z"));
    CHECK(f.quality == FIX_GPS);
    NEAR(f.lat, 45.42049037, 1e-7);
    NEAR(f.lon, -75.68055223, 1e-7);
    NEAR(f.alt_msl, 71.713, 1e-6);
    NEAR(f.geoid_sep, -34.148, 1e-6);
    NEAR(f.speed_mps, 0.018 * 0.514444, 1e-6);
    NEAR(f.track_deg, 72.42, 1e-6);
    CHECK(f.sats_used == 24);
    NEAR(f.hdop, 0.90, 1e-6);
    CHECK(isnan(f.corr_age));
    CHECK(!strncmp(nmea_last_gga(p), "$GNGGA,203722.000", 17));

    static char json[JSON_MAX_LINE];
    size_t n = fix_to_json(&f, false, 0, json, sizeof json);
    CHECK(n > 0 && json[n - 1] == '\n');
    CHECK(strstr(json, "\"fix\":\"GPS\""));
    CHECK(strstr(json, "\"lat\":45.42049037"));
    CHECK(strstr(json, "\"corr_age_s\":null"));
    CHECK(fix_to_json(&f, false, 0, json, 16) == 0); /* too small */
    nmea_free(p);
}

static const gps_sat *find_sat(const gps_fix *f, gnss_system sys, int prn)
{
    for (int i = 0; i < f->nsats; i++)
        if (f->sats[i].sys == sys && f->sats[i].prn == prn)
            return &f->sats[i];
    return NULL;
}

static void test_satellites(void)
{
    nmea_parser *p = nmea_new();
    gps_fix f;
    feed(p, NO_FIX);
    feed(p, FIXED);
    CHECK(nmea_take(p, &f));
    const gps_sat *s = find_sat(&f, SYS_GPS, 9);
    CHECK(s && s->snr_db == 30); /* strongest of its two bands (30, 19) */
    CHECK(s && s->elev_deg == -1 && !s->used);
    CHECK(find_sat(&f, SYS_BEIDOU, 41) != NULL);

    /* GSA (system 1 = GPS) marks GPS 07 and 09 used, not GLONASS 07. */
    feed(p, "$GNGSA,A,3,07,09,,,,,,,,,,,1.11,0.73,0.84,1*06\r\n"
            "$GPGSV,1,1,03,07,45,304,27,09,46,244,25,16,43,062,29,1*52\r\n"
            "$GLGSV,1,1,01,07,20,100,33,1*4D\r\n");
    nmea_flush(p);
    CHECK(nmea_take(p, &f));
    CHECK(f.nsats == 4 && f.sats_view == 4);
    s = find_sat(&f, SYS_GPS, 7);
    CHECK(s && s->used && s->elev_deg == 45 && s->azim_deg == 304 && s->snr_db == 27);
    CHECK(find_sat(&f, SYS_GPS, 9)->used);
    CHECK(!find_sat(&f, SYS_GPS, 16)->used);
    CHECK(!find_sat(&f, SYS_GLONASS, 7)->used);

    static char json[JSON_MAX_LINE];
    CHECK(fix_to_json(&f, true, 5, json, sizeof json) > 0);
    CHECK(strstr(json, "\"sats\":[{\"sys\":\"GPS\",\"prn\":7,\"el\":45,\"az\":304,\"snr\":27,\"used\":true}"));
    CHECK(strstr(json, "{\"sys\":\"GLONASS\",\"prn\":7,\"el\":20,\"az\":100,\"snr\":33,\"used\":false}]}\n"));
    nmea_free(p);
}

static void test_rejects_bad_input(void)
{
    nmea_parser *p = nmea_new();
    gps_fix f;
    /* Wrong checksum, then a sentence split across reads after garbage. */
    feed(p, "$GNGGA,203722.000,4525.229422,N,07540.833134,W,1,24,0.90,71.713,M,-34.148,M,,*00\r\n");
    CHECK(!nmea_pending(p));
    feed(p, "\xff\x01junk$GNGGA,203722.000,4525.229422,N,0754");
    feed(p, "0.833134,W,1,24,0.90,71.713,M,-34.148,M,,*7E\r\n");
    nmea_flush(p);
    CHECK(nmea_take(p, &f) && f.quality == FIX_GPS);
    nmea_free(p);
}

int main(void)
{
    test_no_fix_epoch();
    test_fixed_epoch();
    test_satellites();
    test_rejects_bad_input();
    printf(failures ? "%d test(s) failed\n" : "all tests passed\n", failures);
    return failures != 0;
}
