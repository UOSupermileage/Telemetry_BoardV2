/* gpsview: live terminal dashboard for gpsd.
 *
 * Connects to gpsd, asks for its JSON stream (?WATCH) and shows the TPV
 * (position/fix) and SKY (DOP/satellites) reports. gpsd owns the receiver and
 * applies the RTK corrections, so RTK-FIXED / RTK-FLOAT appear here when the
 * corrections are working.
 *
 * Usage: gpsview [host] [port]        (default localhost 2947)
 * Keys:  q or Ctrl-C to quit.
 *
 * Reconnects automatically. Set NO_COLOR=1 to disable colours. */
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include "util.h"

#define MAX_SATS 64
#define STALE_S 3.0
#define RETRY_S 2.0

/* ---------- data model ---------- */

typedef struct {
    char sys[12];
    int prn, el, az, snr;   /* -1 = unknown */
    bool used;
} sat;

typedef struct {
    bool valid;
    char time[32], fix[16];
    double lat, lon, alt, sep, speed, track, hdop, pdop, vdop, corr_age;
    double eph, epv;        /* gpsd's estimated horizontal/vertical error, m */
    double used, view;
    sat sats[MAX_SATS];
    int nsats;
} view;

/* ---------- minimal reader for gpsd's JSON ---------- */

/* Value of "key" inside [s, end), or NULL. Objects here are flat. */
static const char *jfind(const char *s, const char *end, const char *key)
{
    size_t k = strlen(key);
    for (const char *p = s; p + k + 3 <= end; p++)
        if (p[0] == '"' && !strncmp(p + 1, key, k) && p[k + 1] == '"' && p[k + 2] == ':')
            return p + k + 3;
    return NULL;
}

static double jnum(const char *s, const char *end, const char *key)
{
    const char *v = jfind(s, end, key);
    return v && *v != 'n' ? atof(v) : NAN;
}

static int jint(const char *s, const char *end, const char *key)
{
    double v = jnum(s, end, key);
    return isnan(v) ? -1 : (int)v;
}

static void jstr(const char *s, const char *end, const char *key, char *out, size_t size)
{
    const char *v = jfind(s, end, key);
    size_t n = 0;
    if (v && *v == '"')
        for (v++; v < end && *v != '"' && n + 1 < size; v++)
            out[n++] = *v;
    out[n] = 0;
}

/* *dst = value of key, only if the key is present. */
static void update(double *dst, const char *s, const char *end, const char *key)
{
    if (jfind(s, end, key))
        *dst = jnum(s, end, key);
}

/* Fix label from TPV "mode" (1 none, 2 2D, 3 3D) and "status"
 * (2 DGPS, 3 RTK fixed, 4 RTK float, 5 dead reckoning). */
static void fix_name(int mode, int status, char *out, size_t size)
{
    const char *s = "none";
    if (mode >= 2) {
        switch (status) {
        case 2: s = "DGPS"; break;
        case 3: s = "RTK-FIXED"; break;
        case 4: s = "RTK-FLOAT"; break;
        case 5: s = "DR"; break;
        default: s = mode == 2 ? "GPS-2D" : "GPS"; break;
        }
    }
    snprintf(out, size, "%s", s);
}

/* gpsd "gnssid" to a system name. */
static const char *gnss_name(int id)
{
    static const char *names[] = {"GPS", "SBAS", "Galileo", "BeiDou", "IMES", "QZSS", "GLONASS", "NavIC"};
    return id >= 0 && id < (int)(sizeof names / sizeof *names) ? names[id] : "?";
}

/* A TPV fills the position fields, a SKY fills DOP and satellites; every
 * other class (VERSION, DEVICES, WATCH, ...) is ignored. Returns true when
 * the report updated the view. */
static bool parse(const char *line, view *v)
{
    const char *end = line + strlen(line);
    char cls[16];
    jstr(line, end, "class", cls, sizeof cls);

    if (!strcmp(cls, "TPV")) {
        jstr(line, end, "time", v->time, sizeof v->time);
        fix_name(jint(line, end, "mode"), jint(line, end, "status"), v->fix, sizeof v->fix);
        v->lat = jnum(line, end, "lat");
        v->lon = jnum(line, end, "lon");
        v->alt = jnum(line, end, "altMSL");
        v->sep = jnum(line, end, "geoidSep");
        v->speed = jnum(line, end, "speed");
        v->track = jnum(line, end, "track");
        v->corr_age = jnum(line, end, "dgpsAge");
        v->eph = jnum(line, end, "eph");
        v->epv = jnum(line, end, "epv");
        v->valid = true;
        return true;
    }

    if (!strcmp(cls, "SKY")) {
        const char *sats = strstr(line, "\"satellites\":[");
        const char *top = sats ? sats : end; /* "satellites" comes last */
        /* Some SKY reports carry only part of the data (e.g. just hdop):
         * update what is present, keep the rest from earlier reports. */
        update(&v->hdop, line, top, "hdop");
        update(&v->pdop, line, top, "pdop");
        update(&v->vdop, line, top, "vdop");
        update(&v->used, line, top, "uSat");
        update(&v->view, line, top, "nSat");
        if (!sats)
            return true;
        v->nsats = 0;
        for (const char *o = sats; v->nsats < MAX_SATS && (o = strchr(o, '{'));) {
            const char *c = strchr(o, '}');
            if (!c)
                break;
            sat *s = &v->sats[v->nsats++];
            snprintf(s->sys, sizeof s->sys, "%s", gnss_name(jint(o, c, "gnssid")));
            s->prn = jint(o, c, "svid");
            if (s->prn < 0)
                s->prn = jint(o, c, "PRN");
            s->el = jint(o, c, "el");
            s->az = jint(o, c, "az");
            s->snr = jint(o, c, "ss");
            const char *u = jfind(o, c, "used");
            s->used = u && *u == 't';
            o = c;
        }
        if (isnan(v->view))
            v->view = v->nsats;
        return true;
    }
    return false;
}

/* ---------- terminal ---------- */

static volatile sig_atomic_t running = 1;
static struct termios saved_tty;
static bool tty_raw, color;

static void on_signal(int s)
{
    (void)s;
    running = 0;
}

static void term_restore(void)
{
    printf("\x1b[?25h\x1b[?1049l"); /* show cursor, leave alternate screen */
    fflush(stdout);
    if (tty_raw)
        tcsetattr(STDIN_FILENO, TCSANOW, &saved_tty);
}

static void term_setup(void)
{
    color = isatty(STDOUT_FILENO) && !getenv("NO_COLOR");
    if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &saved_tty) == 0) {
        struct termios t = saved_tty;
        t.c_lflag &= ~(ICANON | ECHO);
        t.c_cc[VMIN] = 0;
        t.c_cc[VTIME] = 0;
        tty_raw = tcsetattr(STDIN_FILENO, TCSANOW, &t) == 0;
    }
    printf("\x1b[?1049h\x1b[?25l"); /* alternate screen, hide cursor */
    atexit(term_restore);
}

static int term_rows(void)
{
    struct winsize w;
    return ioctl(STDOUT_FILENO, TIOCGWINSZ, &w) == 0 && w.ws_row ? w.ws_row : 40;
}

/* Colours, empty when disabled. */
#define C(code) (color ? "\x1b[" code "m" : "")
#define RESET C("0")
#define BOLD C("1")
#define DIM C("2")
#define RED C("31")
#define GREEN C("32")
#define YELLOW C("33")
#define CYAN C("36")

/* ---------- rendering ---------- */

static char screen[32768];
static size_t slen;

static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(screen + slen, sizeof screen - slen, fmt, ap);
    va_end(ap);
    if (k > 0)
        slen = slen + (size_t)k < sizeof screen ? slen + (size_t)k : sizeof screen - 1;
}

static void endline(void)
{
    out("\x1b[K\n"); /* clear rest of line */
}

static const char *fix_color(const char *fix)
{
    if (!strcmp(fix, "RTK-FIXED"))
        return GREEN;
    if (!strcmp(fix, "RTK-FLOAT"))
        return CYAN;
    if (!strncmp(fix, "GPS", 3) || !strcmp(fix, "DGPS"))
        return YELLOW;
    return RED;
}

static const char *snr_color(int snr)
{
    return snr >= 35 ? GREEN : snr >= 25 ? YELLOW : RED;
}

/* Display columns of a UTF-8 string (°, —, █ are one column each). */
static int columns(const char *s)
{
    int n = 0;
    for (; *s; s++)
        n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}

/* s padded to cols display columns, left- or right-aligned. */
static void cell(const char *s, int cols, bool right)
{
    int pad = cols - columns(s);
    if (right)
        out("%*s%s", pad > 0 ? pad : 0, "", s);
    else
        out("%s%*s", s, pad > 0 ? pad : 0, "");
}

/* "12.3 unit", or a dash when unknown. */
static void val(int cols, double v, int decimals, const char *unit)
{
    char b[48];
    if (isnan(v))
        snprintf(b, sizeof b, "—");
    else
        snprintf(b, sizeof b, "%.*f%s", decimals, v, unit);
    cell(b, cols, false);
}

static void coord(double v, char pos, char neg)
{
    char b[32];
    if (isnan(v))
        snprintf(b, sizeof b, "—");
    else
        snprintf(b, sizeof b, "%.7f° %c", fabs(v), v < 0 ? neg : pos);
    cell(b, 24, false);
}

static int by_use_then_snr(const void *a, const void *b)
{
    const sat *x = a, *y = b;
    if (x->used != y->used)
        return y->used - x->used;
    return y->snr - x->snr;
}

static void render(const view *v, const char *where, bool connected, double age)
{
    slen = 0;
    out("\x1b[H");
    const char *rule = "────────────────────────────────────────────────────────────────────";

    /* header */
    char date[16] = "", clock[16] = "";
    if (v->valid && strlen(v->time) >= 19) {
        snprintf(date, sizeof date, "%.10s", v->time);
        snprintf(clock, sizeof clock, "%.8s", v->time + 11);
    }
    out(" %sUOSM GPS%s  %s%s%s", BOLD, RESET, DIM, where, RESET);
    if (!connected)
        out("   %sdisconnected, retrying%s", RED, RESET);
    else if (!v->valid || age > STALE_S)
        out("   %sno data%s", RED, RESET);
    if (*clock)
        out("%*s%s UTC  %s", 6, "", clock, date);
    endline();
    out(" %s%s%s", DIM, rule, RESET);
    endline();

    if (!v->valid) {
        out("\x1b[J");
        fwrite(screen, 1, slen, stdout);
        fflush(stdout);
        return;
    }

    /* position block: two columns of label/value */
    out("  %sFix%s        %s%s", DIM, RESET, BOLD, fix_color(v->fix));
    cell(v->fix, 24, false);
    out("%s", RESET);
    out("%sError est%s H ", DIM, RESET);
    val(10, v->eph, 2, " m");
    out("V ");
    val(10, v->epv, 2, " m");
    endline();

    out("  %sLatitude%s   ", DIM, RESET);
    coord(v->lat, 'N', 'S');
    out("%sCorr age%s  ", DIM, RESET);
    val(10, v->corr_age, 1, " s");
    endline();

    out("  %sLongitude%s  ", DIM, RESET);
    coord(v->lon, 'E', 'W');
    out("%sSpeed%s     ", DIM, RESET);
    val(11, v->speed, 2, " m/s");
    if (!isnan(v->speed))
        out("%s%.1f km/h%s", DIM, v->speed * 3.6, RESET);
    endline();

    out("  %sAltitude%s   ", DIM, RESET);
    val(24, v->alt, 1, " m MSL");
    out("%sHeading%s   ", DIM, RESET);
    val(10, v->track, 1, "°");
    endline();

    out("  %sEllipsoid%s  ", DIM, RESET);
    val(24, isnan(v->alt) || isnan(v->sep) ? NAN : v->alt + v->sep, 1, " m");
    out("%sDOP%s       H ", DIM, RESET);
    val(6, v->hdop, 2, "");
    out("P ");
    val(6, v->pdop, 2, "");
    out("V ");
    val(6, v->vdop, 2, "");
    endline();

    char sats[48];
    if (isnan(v->used) && isnan(v->view))
        snprintf(sats, sizeof sats, "—");
    else
        snprintf(sats, sizeof sats, "%.0f used / %.0f in view", isnan(v->used) ? 0 : v->used,
                 isnan(v->view) ? 0 : v->view);
    out("  %sSatellites%s %s", DIM, RESET, sats);
    endline();

    /* satellite table */
    out(" %s%s%s", DIM, rule, RESET);
    endline();
    out("  %s%-9s %4s %6s %6s %5s  %-10s %s%s", DIM, "System", "PRN", "Elev", "Azim", "SNR", "Signal", "Used", RESET);
    endline();

    sat sorted[MAX_SATS];
    memcpy(sorted, v->sats, sizeof(sat) * (size_t)v->nsats);
    qsort(sorted, (size_t)v->nsats, sizeof *sorted, by_use_then_snr);

    int room = term_rows() - 14, shown = v->nsats < room ? v->nsats : room;
    for (int i = 0; i < shown; i++) {
        const sat *s = &sorted[i];
        char el[16] = "—", az[16] = "—", snr[16] = "—";
        if (s->el >= 0)
            snprintf(el, sizeof el, "%d°", s->el);
        if (s->az >= 0)
            snprintf(az, sizeof az, "%d°", s->az);
        if (s->snr >= 0)
            snprintf(snr, sizeof snr, "%d", s->snr);
        int bars = s->snr > 0 ? (s->snr + 4) / 5 : 0; /* one block per 5 dB */
        if (bars > 10)
            bars = 10;
        out("  %s%-9s%s %4d ", s->used ? "" : DIM, s->sys, RESET, s->prn);
        cell(el, 6, true);
        out(" ");
        cell(az, 6, true);
        out(" ");
        cell(snr, 5, true);
        out("  %s", snr_color(s->snr));
        for (int b = 0; b < 10; b++)
            out("%s", b < bars ? "█" : " ");
        out("%s %s%s%s", RESET, s->used ? GREEN : DIM, s->used ? "●" : "·", RESET);
        endline();
    }
    if (shown < v->nsats) {
        out("  %s+%d more (enlarge the window)%s", DIM, v->nsats - shown, RESET);
        endline();
    }

    /* footer */
    out(" %s%s%s", DIM, rule, RESET);
    endline();
    out("  %supdated %.1f s ago%s%*s%sq to quit%s", age > STALE_S ? RED : DIM, age, RESET, 38, "", DIM, RESET);
    endline();
    out("\x1b[J"); /* clear anything below */
    fwrite(screen, 1, slen, stdout);
    fflush(stdout);
}

/* ---------- network ---------- */

static int dial(const char *host, const char *port)
{
    struct addrinfo hints = {.ai_socktype = SOCK_STREAM}, *res, *ai;
    if (getaddrinfo(host, port, &hints, &res) != 0)
        return -1;
    int fd = -1;
    for (ai = res; ai && fd < 0; ai = ai->ai_next) {
        fd = socket(ai->ai_family, SOCK_STREAM, 0);
        if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    return fd;
}

int main(int argc, char **argv)
{
    if (argc > 3 || (argc > 1 && !strcmp(argv[1], "--help"))) {
        printf("Usage: gpsview [host] [port]   (default localhost 2947, gpsd)\n");
        return argc > 3;
    }
    const char *host = argc > 1 ? argv[1] : "localhost";
    const char *port = argc > 2 ? argv[2] : "2947";
    char where[128];
    snprintf(where, sizeof where, "%s:%s", host, port);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);
    term_setup();

    static view v; /* numbers start unknown (shown as —) until gpsd reports them */
    v.lat = v.lon = v.alt = v.sep = v.speed = v.track = v.corr_age = NAN;
    v.hdop = v.pdop = v.vdop = v.eph = v.epv = v.used = v.view = NAN;
    static char buf[16384];
    size_t len = 0;
    int fd = -1;
    double last_data = now(), next_dial = 0;

    while (running) {
        double t = now();
        if (fd < 0 && t >= next_dial) {
            fd = dial(host, port);
            next_dial = t + RETRY_S;
            len = 0;
            /* gpsd sends nothing until a client asks for the JSON stream. */
            static const char watch[] = "?WATCH={\"enable\":true,\"json\":true};\n";
            if (fd >= 0 && write_all(fd, watch, sizeof watch - 1) < 0) {
                close(fd);
                fd = -1;
            }
        }

        struct pollfd p[2] = {{STDIN_FILENO, POLLIN, 0}, {fd, POLLIN, 0}};
        poll(p, 2, 250);

        if (p[0].revents & POLLIN) {
            char k;
            if (read(STDIN_FILENO, &k, 1) == 1 && (k == 'q' || k == 'Q'))
                break;
        }

        if (fd >= 0 && p[1].revents) {
            ssize_t r = read(fd, buf + len, sizeof buf - 1 - len);
            if (r <= 0) {
                close(fd);
                fd = -1;
            } else {
                len += (size_t)r;
                buf[len] = 0;
                char *nl, *start = buf;
                while ((nl = strchr(start, '\n'))) {
                    *nl = 0;
                    if (parse(start, &v))
                        last_data = now();
                    start = nl + 1;
                }
                len = (size_t)(buf + len - start);
                memmove(buf, start, len);
                if (len == sizeof buf - 1)
                    len = 0; /* oversized line: drop it */
            }
        }
        render(&v, where, fd >= 0, now() - last_data);
    }
    if (fd >= 0)
        close(fd);
    return 0;
}
