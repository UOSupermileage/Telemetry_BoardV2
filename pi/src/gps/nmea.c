#include "nmea.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FIELDS 40
#define MAX_USED 64

/* State for the epoch being accumulated. */
typedef struct {
    bool active;
    char hms[16];      /* hhmmss.sss of this epoch */
    char dmy[8];       /* ddmmyy from RMC */
    bool have_dop;
    gps_fix fix;
    struct { gnss_system sys; int prn; } used[MAX_USED]; /* from GSA */
    int nused;
} epoch;

struct nmea_parser {
    char line[512];
    size_t len;
    epoch cur;
    gps_fix done;
    bool ready;
    char last_dmy[8];  /* date carried over when an epoch has no RMC */
    char gga[520];     /* line + CRLF, never truncated */
};

const char *fix_quality_name(int q)
{
    switch (q) {
    case FIX_NONE: return "none";
    case FIX_GPS: return "GPS";
    case FIX_DGPS: return "DGPS";
    case FIX_RTK_FIXED: return "RTK-FIXED";
    case FIX_RTK_FLOAT: return "RTK-FLOAT";
    case FIX_DEAD_RECKONING: return "DR";
    default: return "unknown";
    }
}

const char *gnss_system_name(gnss_system sys)
{
    static const char *names[] = {"GPS", "GLONASS", "Galileo", "BeiDou", "QZSS", "NavIC", "other"};
    return names[sys <= SYS_UNKNOWN ? sys : SYS_UNKNOWN];
}

/* ---------- helpers ---------- */

static void fix_reset(gps_fix *f)
{
    memset(f, 0, sizeof *f);
    f->quality = -1;
    f->sats_used = -1;
    f->sats_view = -1;
    f->lat = f->lon = f->alt_msl = f->geoid_sep = NAN;
    f->speed_mps = f->track_deg = NAN;
    f->hdop = f->pdop = f->vdop = f->corr_age = NAN;
}

static void epoch_reset(epoch *e)
{
    memset(e, 0, sizeof *e);
    fix_reset(&e->fix);
}

static double num(const char *s)
{
    return *s ? atof(s) : NAN;
}

static int inum(const char *s)
{
    return *s ? atoi(s) : -1;
}

/* NMEA ddmm.mmmm / dddmm.mmmm plus hemisphere -> signed degrees. */
static double coord(const char *v, const char *hemi)
{
    if (!*v)
        return NAN;
    double raw = atof(v);
    double deg = floor(raw / 100);
    double d = deg + (raw - deg * 100) / 60;
    return *hemi == 'S' || *hemi == 'W' ? -d : d;
}

/* Validate "$...*HH" and split the body into comma fields (in place). */
static int split(char *line, char **f)
{
    if (line[0] != '$')
        return 0;
    char *star = strrchr(line, '*');
    if (!star || strlen(star) < 3)
        return 0;
    unsigned char cs = 0;
    for (char *c = line + 1; c < star; c++)
        cs ^= (unsigned char)*c;
    if (strtoul(star + 1, NULL, 16) != cs)
        return 0;
    *star = 0;

    int n = 0;
    char *s = line + 1;
    while (n < MAX_FIELDS) {
        f[n++] = s;
        char *comma = strchr(s, ',');
        if (!comma)
            break;
        *comma = 0;
        s = comma + 1;
    }
    return n;
}

static gnss_system talker_system(const char *talker)
{
    static const struct { const char *id; gnss_system sys; } t[] = {
        {"GP", SYS_GPS}, {"GL", SYS_GLONASS}, {"GA", SYS_GALILEO}, {"GB", SYS_BEIDOU},
        {"BD", SYS_BEIDOU}, {"GQ", SYS_QZSS}, {"GI", SYS_NAVIC},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++)
        if (!strncmp(talker, t[i].id, 2))
            return t[i].sys;
    return SYS_UNKNOWN;
}

/* NMEA 4.11 GSA system id (field 18). */
static gnss_system gsa_system(int id)
{
    static const gnss_system map[] = {SYS_UNKNOWN, SYS_GPS, SYS_GLONASS, SYS_GALILEO,
                                      SYS_BEIDOU, SYS_QZSS, SYS_NAVIC};
    return id > 0 && id < (int)(sizeof map / sizeof *map) ? map[id] : SYS_UNKNOWN;
}

/* ---------- epochs ---------- */

static void close_epoch(nmea_parser *p)
{
    epoch *e = &p->cur;
    if (!e->active)
        return;
    const char *dmy = *e->dmy ? e->dmy : p->last_dmy;
    if (strlen(e->hms) >= 6 && strlen(dmy) == 6)
        snprintf(e->fix.time, sizeof e->fix.time, "20%.2s-%.2s-%.2sT%.2s:%.2s:%s%sZ",
                 dmy + 4, dmy + 2, dmy, e->hms, e->hms + 2, e->hms + 4,
                 strchr(e->hms, '.') ? "" : ".000");
    gps_fix *x = &e->fix;
    for (int i = 0; i < x->nsats; i++)
        for (int j = 0; j < e->nused; j++)
            if (x->sats[i].prn == e->used[j].prn &&
                (e->used[j].sys == SYS_UNKNOWN || x->sats[i].sys == e->used[j].sys))
                x->sats[i].used = true;
    if (x->nsats)
        x->sats_view = x->nsats;
    p->done = *x;
    p->ready = true;
    epoch_reset(e);
}

/* GGA/RMC carry the epoch time; a new time closes the previous epoch. */
static void begin_epoch(nmea_parser *p, const char *hms)
{
    epoch *e = &p->cur;
    if (e->active && *hms && *e->hms && strcmp(hms, e->hms))
        close_epoch(p);
    e->active = true;
    if (*hms && !*e->hms)
        snprintf(e->hms, sizeof e->hms, "%s", hms);
}

/* ---------- sentences ---------- */

static void on_gga(nmea_parser *p, char **f, int n, const char *raw)
{
    if (n < 15)
        return;
    begin_epoch(p, f[1]);
    gps_fix *x = &p->cur.fix;
    x->lat = coord(f[2], f[3]);
    x->lon = coord(f[4], f[5]);
    x->quality = inum(f[6]);
    x->sats_used = inum(f[7]);
    x->hdop = num(f[8]);
    x->alt_msl = num(f[9]);
    x->geoid_sep = num(f[11]);
    x->corr_age = num(f[13]);
    if (x->quality > 0)
        snprintf(p->gga, sizeof p->gga, "%s\r\n", raw);
}

static void on_rmc(nmea_parser *p, char **f, int n)
{
    if (n < 10)
        return;
    begin_epoch(p, f[1]);
    epoch *e = &p->cur;
    if (strlen(f[9]) == 6) {
        snprintf(e->dmy, sizeof e->dmy, "%s", f[9]);
        snprintf(p->last_dmy, sizeof p->last_dmy, "%s", f[9]);
    }
    if (*f[2] == 'A') {
        e->fix.speed_mps = num(f[7]) * 0.514444;
        e->fix.track_deg = num(f[8]);
    }
}

/* One GSA per constellation: fields 3-14 are the satellites used. */
static void on_gsa(nmea_parser *p, char **f, int n)
{
    epoch *e = &p->cur;
    if (n < 18)
        return;
    e->active = true;
    gnss_system sys = n > 18 ? gsa_system(atoi(f[18])) : talker_system(f[0]);
    for (int k = 3; k <= 14; k++)
        if (*f[k] && e->nused < MAX_USED) {
            e->used[e->nused].sys = sys;
            e->used[e->nused++].prn = atoi(f[k]);
        }
    if (!e->have_dop) { /* DOPs repeat in every GSA */
        e->fix.pdop = num(f[15]);
        e->fix.hdop = isnan(e->fix.hdop) ? num(f[16]) : e->fix.hdop;
        e->fix.vdop = num(f[17]);
        e->have_dop = true;
    }
}

static void on_gsv(nmea_parser *p, char **f, int n)
{
    gps_fix *x = &p->cur.fix;
    p->cur.active = true;
    gnss_system sys = talker_system(f[0]);
    /* Fields 4.. are (prn, elevation, azimuth, snr) groups; an optional
     * trailing signal id makes the count odd and is ignored. The same
     * satellite repeats once per signal band, so merge by (system, prn). */
    for (int k = 4; k + 3 < n; k += 4) {
        if (!*f[k])
            continue;
        int prn = atoi(f[k]), snr = inum(f[k + 3]);
        int i = 0;
        while (i < x->nsats && !(x->sats[i].sys == sys && x->sats[i].prn == prn))
            i++;
        if (i == x->nsats) {
            if (x->nsats == GPS_MAX_SATS)
                continue;
            x->sats[x->nsats++] = (gps_sat){sys, prn, inum(f[k + 1]), inum(f[k + 2]), snr, false};
        } else if (snr > x->sats[i].snr_db) {
            x->sats[i].snr_db = snr;
        }
    }
}

static void on_line(nmea_parser *p, char *line)
{
    char raw[512], *f[MAX_FIELDS];
    snprintf(raw, sizeof raw, "%s", line);
    int n = split(line, f);
    if (n < 1 || strlen(f[0]) != 5)
        return;
    const char *type = f[0] + 2;
    if (!strcmp(type, "GGA"))
        on_gga(p, f, n, raw);
    else if (!strcmp(type, "RMC"))
        on_rmc(p, f, n);
    else if (!strcmp(type, "GSA"))
        on_gsa(p, f, n);
    else if (!strcmp(type, "GSV"))
        on_gsv(p, f, n);
}

/* ---------- public ---------- */

nmea_parser *nmea_new(void)
{
    nmea_parser *p = calloc(1, sizeof *p);
    if (p)
        epoch_reset(&p->cur);
    return p;
}

void nmea_free(nmea_parser *p)
{
    free(p);
}

void nmea_feed(nmea_parser *p, const char *buf, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\n') {
            while (p->len && p->line[p->len - 1] == '\r')
                p->len--;
            p->line[p->len] = 0;
            on_line(p, p->line);
            p->len = 0;
        } else if (c == '$') {
            p->len = 0; /* resync on sentence start */
            p->line[p->len++] = c;
        } else if (p->len && p->len < sizeof p->line - 1) {
            p->line[p->len++] = c;
        }
    }
}

void nmea_flush(nmea_parser *p)
{
    close_epoch(p);
}

bool nmea_pending(const nmea_parser *p)
{
    return p->cur.active;
}

bool nmea_take(nmea_parser *p, gps_fix *out)
{
    if (!p->ready)
        return false;
    *out = p->done;
    p->ready = false;
    return true;
}

const char *nmea_last_gga(const nmea_parser *p)
{
    return p->gga;
}
