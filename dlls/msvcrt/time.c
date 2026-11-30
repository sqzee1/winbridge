/* time.c - <time.h>: time, clock, gmtime/localtime/mktime, strftime,
 * asctime/ctime. "C" locale. Local time uses the current offset from
 * GetTimeZoneInformation (no historical DST rules yet).
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "crt.h"

struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; };

static uint64_t start_ticks;

static int64_t now_unix(void)
{
    uint64_t ft;
    GetSystemTimeAsFileTime(&ft);
    return (int64_t)(ft / 10000000ULL) - 11644473600LL;
}

CRT int64_t _time64(int64_t *t) { int64_t v = now_unix(); if (t) *t = v; return v; }
CRT int32_t _time32(int32_t *t) { int32_t v = (int32_t)now_unix(); if (t) *t = v; return v; }
CRT int32_t time(int32_t *t)    { return _time32(t); }   /* msvcrt.dll's time() is 32-bit */

CRT long clock(void)
{
    if (!start_ticks) start_ticks = GetTickCount64();
    return (long)(GetTickCount64() - start_ticks);       /* CLOCKS_PER_SEC = 1000 */
}

static long bias_seconds(void)
{
    uint8_t tz[172];
    GetTimeZoneInformation(tz);
    return *(int32_t *)tz * 60L;                         /* Bias: minutes, UTC = local + bias */
}

/* ---- days <-> civil ---- */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void to_tm(int64_t t, struct tm *tm)
{
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int64_t secs = t - days * 86400;
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    int64_t y = (int64_t)yoe + era * 400 + (m <= 2);
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = (int)m - 1;
    tm->tm_mday = (int)d;
    tm->tm_hour = (int)(secs / 3600);
    tm->tm_min = (int)(secs / 60 % 60);
    tm->tm_sec = (int)(secs % 60);
    tm->tm_wday = (int)((days % 7 + 11) % 7);
    tm->tm_yday = (int)(days - days_from_civil(y, 1, 1));
    tm->tm_isdst = 0;
}

static struct tm tm_buf;   /* msvcrt shares one buffer per thread; one per process here */

CRT struct tm *_gmtime64(const int64_t *t)    { if (*t < 0) { crt_set_errno(EINVAL); return NULL; } to_tm(*t, &tm_buf); return &tm_buf; }
CRT struct tm *_gmtime32(const int32_t *t)    { int64_t v = *t; return _gmtime64(&v); }
CRT struct tm *gmtime(const int32_t *t)       { return _gmtime32(t); }
CRT struct tm *_localtime64(const int64_t *t) { if (*t < 0) { crt_set_errno(EINVAL); return NULL; } to_tm(*t - bias_seconds(), &tm_buf); return &tm_buf; }
CRT struct tm *_localtime32(const int32_t *t) { int64_t v = *t; return _localtime64(&v); }
CRT struct tm *localtime(const int32_t *t)    { return _localtime32(t); }

static int64_t from_tm(struct tm *tm)
{
    int64_t y = tm->tm_year + 1900LL, mon = tm->tm_mon;
    y += mon / 12;
    mon %= 12;
    if (mon < 0) { mon += 12; y--; }
    int64_t days = days_from_civil(y, (unsigned)mon + 1, 1) + tm->tm_mday - 1;
    return days * 86400 + tm->tm_hour * 3600LL + tm->tm_min * 60LL + tm->tm_sec;
}

CRT int64_t _mktime64(struct tm *tm)
{
    int64_t t = from_tm(tm) + bias_seconds();
    to_tm(t - bias_seconds(), tm);                   /* normalize the fields */
    return t;
}
CRT int32_t _mktime32(struct tm *tm) { return (int32_t)_mktime64(tm); }
CRT int32_t mktime(struct tm *tm)    { return _mktime32(tm); }
CRT int64_t _mkgmtime64(struct tm *tm) { int64_t t = from_tm(tm); to_tm(t, tm); return t; }

CRT double _difftime64(int64_t a, int64_t b) { return (double)(a - b); }
CRT double difftime(int32_t a, int32_t b)    { return (double)(a - b); }

static const char *const wday_s[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
static const char *const wday_l[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
static const char *const mon_s[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const mon_l[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                     "September", "October", "November", "December" };

CRT size_t strftime(char *s, size_t max, const char *fmt, const struct tm *tm)
{
    size_t o = 0;
    char tmp[64];
#define PUTS(str) do { for (const char *q = (str); *q; q++) { if (o + 1 >= max) return 0; s[o++] = *q; } } while (0)
#define PUTN(v, w) do { int _v = (v), _w = (w); char *_p = tmp + sizeof tmp - 1; *_p = 0; \
        do { *--_p = (char)('0' + _v % 10); _v /= 10; } while (--_w > 0 || _v); PUTS(_p); } while (0)
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') { if (o + 1 >= max) return 0; s[o++] = *f; continue; }
        f++;
        if (*f == '#') f++;                              /* msvcrt alternate form: ignore */
        switch (*f) {
        case 'a': PUTS(wday_s[tm->tm_wday % 7]); break;
        case 'A': PUTS(wday_l[tm->tm_wday % 7]); break;
        case 'b': PUTS(mon_s[tm->tm_mon % 12]); break;
        case 'B': PUTS(mon_l[tm->tm_mon % 12]); break;
        case 'c': PUTN(tm->tm_mon + 1, 2); PUTS("/"); PUTN(tm->tm_mday, 2); PUTS("/"); PUTN(tm->tm_year % 100, 2);
                  PUTS(" "); PUTN(tm->tm_hour, 2); PUTS(":"); PUTN(tm->tm_min, 2); PUTS(":"); PUTN(tm->tm_sec, 2); break;
        case 'd': PUTN(tm->tm_mday, 2); break;
        case 'H': PUTN(tm->tm_hour, 2); break;
        case 'I': PUTN(tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, 2); break;
        case 'j': PUTN(tm->tm_yday + 1, 3); break;
        case 'm': PUTN(tm->tm_mon + 1, 2); break;
        case 'M': PUTN(tm->tm_min, 2); break;
        case 'p': PUTS(tm->tm_hour < 12 ? "AM" : "PM"); break;
        case 'S': PUTN(tm->tm_sec, 2); break;
        case 'U': PUTN((tm->tm_yday + 7 - tm->tm_wday) / 7, 2); break;
        case 'w': PUTN(tm->tm_wday, 1); break;
        case 'W': PUTN((tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, 2); break;
        case 'x': PUTN(tm->tm_mon + 1, 2); PUTS("/"); PUTN(tm->tm_mday, 2); PUTS("/"); PUTN(tm->tm_year % 100, 2); break;
        case 'X': PUTN(tm->tm_hour, 2); PUTS(":"); PUTN(tm->tm_min, 2); PUTS(":"); PUTN(tm->tm_sec, 2); break;
        case 'y': PUTN(tm->tm_year % 100, 2); break;
        case 'Y': PUTN(tm->tm_year + 1900, 1); break;
        case 'z': case 'Z': break;                       /* time zone name: none yet */
        case '%': PUTS("%"); break;
        default:  return 0;
        }
    }
    s[o] = 0;
    return o;
#undef PUTS
#undef PUTN
}

static char asc_buf[32];

CRT char *asctime(const struct tm *tm)
{
    /* "Wed Jan 02 02:03:55 1980\n" */
    strftime(asc_buf, sizeof asc_buf, "%a %b %d %H:%M:%S %Y\n", tm);
    return asc_buf;
}

CRT char *_ctime64(const int64_t *t) { struct tm *tm = _localtime64(t); return tm ? asctime(tm) : NULL; }
CRT char *ctime(const int32_t *t)    { int64_t v = *t; return _ctime64(&v); }
