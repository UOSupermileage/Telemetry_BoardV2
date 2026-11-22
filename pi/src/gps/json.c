#include "json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

typedef struct {
    char *buf;
    size_t size, len;
    bool overflow;
} writer;

static void put(writer *w, const char *fmt, ...)
{
    if (w->overflow)
        return;
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(w->buf + w->len, w->size - w->len, fmt, ap);
    va_end(ap);
    if (k < 0 || (size_t)k >= w->size - w->len)
        w->overflow = true;
    else
        w->len += (size_t)k;
}

static void field_num(writer *w, const char *key, double v, int decimals)
{
    if (isnan(v))
        put(w, ",\"%s\":null", key);
    else
        put(w, ",\"%s\":%.*f", key, decimals, v);
}

static void field_int(writer *w, const char *key, int v)
{
    if (v < 0)
        put(w, ",\"%s\":null", key);
    else
        put(w, ",\"%s\":%d", key, v);
}

size_t fix_to_json(const gps_fix *f, bool caster_up, unsigned long rtcm_bytes,
                   char *buf, size_t size)
{
    writer w = {buf, size, 0, false};
    put(&w, "{\"class\":\"fix\"");
    if (*f->time)
        put(&w, ",\"time\":\"%s\"", f->time);
    else
        put(&w, ",\"time\":null");
    put(&w, ",\"fix\":\"%s\"", fix_quality_name(f->quality));
    field_int(&w, "quality", f->quality);
    field_num(&w, "lat", f->lat, 8);
    field_num(&w, "lon", f->lon, 8);
    field_num(&w, "alt_msl_m", f->alt_msl, 3);
    field_num(&w, "geoid_sep_m", f->geoid_sep, 3);
    field_num(&w, "speed_mps", f->speed_mps, 3);
    field_num(&w, "track_deg", f->track_deg, 2);
    field_int(&w, "sats_used", f->sats_used);
    field_int(&w, "sats_view", f->sats_view);
    field_num(&w, "hdop", f->hdop, 2);
    field_num(&w, "pdop", f->pdop, 2);
    field_num(&w, "vdop", f->vdop, 2);
    field_num(&w, "corr_age_s", f->corr_age, 1);
    put(&w, ",\"caster\":\"%s\",\"rtcm_bytes\":%lu", caster_up ? "up" : "down", rtcm_bytes);

    put(&w, ",\"sats\":[");
    for (int i = 0; i < f->nsats; i++) {
        const gps_sat *s = &f->sats[i];
        put(&w, "%s{\"sys\":\"%s\",\"prn\":%d", i ? "," : "", gnss_system_name(s->sys), s->prn);
        field_int(&w, "el", s->elev_deg);
        field_int(&w, "az", s->azim_deg);
        field_int(&w, "snr", s->snr_db);
        put(&w, ",\"used\":%s}", s->used ? "true" : "false");
    }
    put(&w, "]}\n");
    return w.overflow ? 0 : w.len;
}
