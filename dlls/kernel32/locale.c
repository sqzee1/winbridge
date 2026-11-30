/* locale.c - NLS: locale data, string types, comparison, case mapping and
 * sort keys, date/time/number/currency formatting, geo and UI languages.
 *
 * One locale for now, en-US (LCID 0x0409), with data dumped from real
 * Windows (tools/winref/locale_dump.c -> locale_table.h). The code pages
 * are UTF-8, as GetACP says. The user default, system default and
 * invariant locales all resolve to it.
 *
 * Sorting follows the shape of Windows' word sort with our own weights:
 * level 1 compares base letters ignoring case and diacritics (symbols <
 * digits < letters), level 2 diacritics, level 3 case (lower first),
 * level 4 the hyphens and apostrophes word sort ignores. LCMapString
 * sort keys encode the same levels, so memcmp of two keys agrees with
 * CompareString.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"
#include "locale_table.h"
#include "ctype.h"

void GetLocalTime(LPSYSTEMTIME st);
int  lstrlenW(LPCWSTR s);

#ifndef ERROR_INSUFFICIENT_BUFFER
#define ERROR_INSUFFICIENT_BUFFER 122
#endif
#ifndef ERROR_INVALID_FLAGS
#define ERROR_INVALID_FLAGS 1004
#endif

#define LCID_EN_US 0x0409

#define LOCALE_NOUSEROVERRIDE       0x80000000u
#define LOCALE_USE_CP_ACP           0x40000000u
#define LOCALE_RETURN_NUMBER        0x20000000u
#define LOCALE_RETURN_GENITIVE_NAMES 0x10000000u
#define LOCALE_ALLOW_NEUTRAL_NAMES  0x08000000u
#define LOCALE_FLAG_MASK            0xF8000000u

#define LOCALE_IDEFAULTCODEPAGE     0x000B
#define LOCALE_IDEFAULTANSICODEPAGE 0x1004
#define LOCALE_SSHORTDATE  0x001F
#define LOCALE_SLONGDATE   0x0020
#define LOCALE_STIMEFORMAT 0x1003
#define LOCALE_SYEARMONTH  0x1006
#define LOCALE_SMONTHDAY   0x0078
#define LOCALE_S1159       0x0028
#define LOCALE_S2359       0x0029
#define LOCALE_SDAYNAME1   0x002A
#define LOCALE_SABBREVDAYNAME1 0x0031
#define LOCALE_SMONTHNAME1 0x0038
#define LOCALE_SABBREVMONTHNAME1 0x0044

/* ---------------- small helpers ---------------- */

static size_t wlen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

static int weq_i(const WCHAR *a, const WCHAR *b)
{
    while (*a && *b && RtlDowncaseUnicodeChar(*a) == RtlDowncaseUnicodeChar(*b)) { a++; b++; }
    return !*a && !*b;
}

/* copy a result out with the usual NLS rules: cap 0 asks for the size */
static int put_out(const WCHAR *v, int len, WCHAR *buf, int cap)
{
    if (cap < 0 || (cap && !buf)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (!cap) return len + 1;
    if (cap < len + 1) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    memcpy(buf, v, (size_t)len * 2);
    buf[len] = 0;
    return len + 1;
}

/* ---------------- locale identity ---------------- */

static int lcid_ok(LCID lcid)
{
    switch (lcid) {
    case 0: case 0x0009: case 0x007F: case 0x0400: case 0x0800: case 0x0C00: case 0x1000: case LCID_EN_US:
        return 1;
    }
    return 0;
}

static int name_ok(LPCWSTR name, DWORD flags)
{
    if (!name || !*name) return 1;                       /* user default / invariant */
    if (weq_i(name, u"en-US") || weq_i(name, u"!x-sys-default-locale")) return 1;
    if ((flags & LOCALE_ALLOW_NEUTRAL_NAMES) && weq_i(name, u"en")) return 1;
    return 0;
}

K32 LCID   GetUserDefaultLCID(void)        { return LCID_EN_US; }
K32 LCID   GetSystemDefaultLCID(void)      { return LCID_EN_US; }
K32 LCID   GetThreadLocale(void)           { return LCID_EN_US; }
K32 BOOL   SetThreadLocale(LCID lcid)      { return lcid_ok(lcid); }
K32 LANGID GetUserDefaultLangID(void)      { return LCID_EN_US; }
K32 LANGID GetSystemDefaultLangID(void)    { return LCID_EN_US; }
K32 LANGID GetUserDefaultUILanguage(void)  { return LCID_EN_US; }
K32 LANGID GetSystemDefaultUILanguage(void){ return LCID_EN_US; }
K32 LANGID GetThreadUILanguage(void)       { return LCID_EN_US; }
K32 LANGID SetThreadUILanguage(LANGID id)  { (void)id; return LCID_EN_US; }

K32 int GetUserDefaultLocaleName(LPWSTR buf, int cap)   { return put_out(u"en-US", 5, buf, cap); }
K32 int GetSystemDefaultLocaleName(LPWSTR buf, int cap) { return put_out(u"en-US", 5, buf, cap); }

K32 int LCIDToLocaleName(LCID lcid, LPWSTR buf, int cap, DWORD flags)
{
    (void)flags;
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (lcid == 0x007F) return put_out(u"", 0, buf, cap);
    return put_out(u"en-US", 5, buf, cap);
}

K32 LCID LocaleNameToLCID(LPCWSTR name, DWORD flags)
{
    if (!name_ok(name, flags | LOCALE_ALLOW_NEUTRAL_NAMES)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return name && !*name ? 0x007F : LCID_EN_US;
}

K32 BOOL IsValidLocale(LCID lcid, DWORD flags)    { (void)flags; return lcid_ok(lcid); }
K32 BOOL IsValidLocaleName(LPCWSTR name)          { return name && name_ok(name, 0); }

K32 BOOL EnumSystemLocalesW(BOOL (__stdcall *proc)(LPWSTR), DWORD flags)
{
    (void)flags;
    WCHAR id[] = u"00000409";
    proc(id);
    return TRUE;
}

K32 BOOL EnumSystemLocalesEx(BOOL (__stdcall *proc)(LPWSTR, DWORD, LPARAM), DWORD flags, LPARAM lp, PVOID reserved)
{
    (void)flags; (void)reserved;
    WCHAR name[] = u"en-US";
    proc(name, 2 /* LOCALE_SPECIFICDATA */, lp);
    return TRUE;
}

/* ---------------- code pages ---------------- */

typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; } CPINFO;
typedef struct { UINT MaxCharSize; BYTE DefaultChar[2]; BYTE LeadByte[12]; WCHAR UnicodeDefaultChar; UINT CodePage; WCHAR CodePageName[260]; } CPINFOEXW;

static int cp_ok(UINT cp) { return cp == CP_UTF8 || cp == 0 || cp == 1 || cp == 3 || cp == 2; }

K32 BOOL IsValidCodePage(UINT cp) { return cp == CP_UTF8; }

K32 BOOL GetCPInfo(UINT cp, CPINFO *info)
{
    if (!info || !cp_ok(cp)) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    memset(info, 0, sizeof(*info));
    info->MaxCharSize = 4;
    info->DefaultChar[0] = '?';
    return TRUE;
}

K32 BOOL GetCPInfoExW(UINT cp, DWORD flags, CPINFOEXW *info)
{
    (void)flags;
    if (!info || !GetCPInfo(cp, (CPINFO *)info)) return FALSE;
    info->UnicodeDefaultChar = 0xFFFD;
    info->CodePage = CP_UTF8;
    static const WCHAR n[] = u"65001 (UTF-8)";
    memcpy(info->CodePageName, n, sizeof(n));
    return TRUE;
}

/* ---------------- GetLocaleInfo ---------------- */

static const WCHAR *lookup(LCTYPE t, int *len)
{
    static const WCHAR utf8[] = u"65001";
    if (t == LOCALE_IDEFAULTANSICODEPAGE || t == LOCALE_IDEFAULTCODEPAGE) { *len = 5; return utf8; }
    for (size_t i = 0; i < sizeof(locale_en_us) / sizeof(locale_en_us[0]); i++)
        if (locale_en_us[i].type == t) { *len = locale_en_us[i].len; return locale_en_us[i].value; }
    return NULL;
}

static int locale_info(LCTYPE type, LPWSTR buf, int cap)
{
    int len = 0;
    const WCHAR *v = lookup(type & ~LOCALE_FLAG_MASK, &len);
    if (!v) { SetLastError(ERROR_INVALID_FLAGS); return 0; }
    if (type & LOCALE_RETURN_NUMBER) {
        DWORD n = 0;
        for (int i = 0; i < len && v[i] >= '0' && v[i] <= '9'; i++) n = n * 10 + (DWORD)(v[i] - '0');
        if (!cap) return 2;
        if (cap < 2) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
        memcpy(buf, &n, 4);
        return 2;
    }
    return put_out(v, len, buf, cap);
}

K32 int GetLocaleInfoEx(LPCWSTR name, LCTYPE type, LPWSTR buf, int cap)
{
    if (!name_ok(name, type)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return locale_info(type, buf, cap);
}

K32 int GetLocaleInfoW(LCID lcid, LCTYPE type, LPWSTR buf, int cap)
{
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return locale_info(type, buf, cap);
}

K32 int GetLocaleInfoA(LCID lcid, LCTYPE type, LPSTR buf, int cap)
{
    WCHAR w[128];
    int n = GetLocaleInfoW(lcid, type, w, 128);
    if (!n) return 0;
    if (type & LOCALE_RETURN_NUMBER) {
        if (cap && cap < 4) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
        if (cap) memcpy(buf, w, 4);
        return 4;
    }
    return WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, cap, NULL, NULL);
}

K32 BOOL SetLocaleInfoW(LCID lcid, LCTYPE type, LPCWSTR data)
{
    (void)lcid; (void)type; (void)data;
    SetLastError(ERROR_ACCESS_DENIED);
    return FALSE;
}

/* ---------------- geo ---------------- */

K32 LONG GetUserGeoID(DWORD cls) { return cls == 16 /* GEOCLASS_NATION */ ? 244 : -1; }

K32 int GetGeoInfoW(LONG geo, DWORD type, LPWSTR buf, int cap, LANGID lang)
{
    (void)lang;
    const WCHAR *v = NULL;
    if (geo == 244) {
        switch (type) {
        case 1:  v = u"244"; break;                       /* GEO_NATION */
        case 2:  v = u"39.45"; break;                     /* GEO_LATITUDE */
        case 3:  v = u"-98.908"; break;                   /* GEO_LONGITUDE */
        case 4:  v = u"US"; break;                        /* GEO_ISO2 */
        case 5:  v = u"USA"; break;                       /* GEO_ISO3 */
        case 6:  v = u"en-US"; break;                     /* GEO_RFC1766 */
        case 7:  v = u"00000409"; break;                  /* GEO_LCID */
        case 8:  v = u"United States"; break;             /* GEO_FRIENDLYNAME */
        case 9:  v = u"United States of America"; break;  /* GEO_OFFICIALNAME */
        case 12: v = u"840"; break;                       /* GEO_ISO_UN_NUMBER */
        case 13: v = u"244"; break;                       /* GEO_PARENT */
        case 15: v = u"USD"; break;                       /* GEO_CURRENCYCODE */
        case 16: v = u"$"; break;                         /* GEO_CURRENCYSYMBOL */
        case 17: v = u"US"; break;                        /* GEO_NAME */
        }
    }
    if (!v) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return put_out(v, (int)wlen(v), buf, cap);
}

/* ---------------- preferred UI languages ---------------- */

static BOOL ui_languages(DWORD flags, PULONG num, WCHAR *buf, PULONG size)
{
    const WCHAR *v = (flags & 4 /* MUI_LANGUAGE_ID */) ? u"0409\0" : u"en-US\0";
    ULONG n = (flags & 4) ? 6 : 7;
    if (!num || !size) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *num = 1;
    if (!buf) { *size = n; return TRUE; }
    if (*size < n) { *size = n; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(buf, v, n * 2);
    *size = n;
    return TRUE;
}

K32 BOOL GetUserPreferredUILanguages(DWORD f, PULONG n, WCHAR *b, PULONG s)   { return ui_languages(f, n, b, s); }
K32 BOOL GetSystemPreferredUILanguages(DWORD f, PULONG n, WCHAR *b, PULONG s) { return ui_languages(f, n, b, s); }
K32 BOOL GetThreadPreferredUILanguages(DWORD f, PULONG n, WCHAR *b, PULONG s) { return ui_languages(f, n, b, s); }
K32 BOOL GetProcessPreferredUILanguages(DWORD f, PULONG n, WCHAR *b, PULONG s) { return ui_languages(f, n, b, s); }
K32 BOOL SetThreadPreferredUILanguages(DWORD f, const WCHAR *l, PULONG n)    { (void)f; (void)l; if (n) *n = 1; return TRUE; }
K32 BOOL SetProcessPreferredUILanguages(DWORD f, const WCHAR *l, PULONG n)   { (void)f; (void)l; if (n) *n = 1; return TRUE; }

/* ---------------- character types ---------------- */

#define C1_UPPER 0x1
#define C1_LOWER 0x2
#define C1_DIGIT 0x4
#define C1_SPACE 0x8
#define C1_PUNCT 0x10
#define C1_CNTRL 0x20
#define C1_BLANK 0x40
#define C1_ALPHA 0x100

static WORD ctype1(WCHAR c)
{
    int lo = 0, hi = (int)(sizeof(ctype1_runs) / sizeof(ctype1_runs[0])) - 1;
    while (lo < hi) {                                   /* last run with first <= c */
        int mid = (lo + hi + 1) / 2;
        if (ctype1_runs[mid].first <= c) lo = mid; else hi = mid - 1;
    }
    return ctype1_runs[lo].flags;
}

static WORD ctype2(WORD c1, WCHAR c)
{
    if (c1 & C1_ALPHA) return 1;                         /* C2_LEFTTORIGHT */
    if (c1 & C1_DIGIT) return 3;                         /* C2_EUROPENUMBER */
    if (c == '+' || c == '-') return 4;                  /* C2_EUROPESEPARATOR */
    if (c == '#' || c == '$' || c == '%') return 5;      /* C2_EUROPETERMINATOR */
    if (c == ',' || c == '.' || c == ':') return 7;      /* C2_COMMONSEPARATOR */
    if (c == '\n' || c == '\r') return 8;                /* C2_BLOCKSEPARATOR */
    if (c == '\t') return 9;                             /* C2_SEGMENTSEPARATOR */
    if (c1 & C1_SPACE) return 10;                        /* C2_WHITESPACE */
    if (c1 & C1_PUNCT) return 11;                        /* C2_OTHERNEUTRAL */
    return 0;                                            /* C2_NOTAPPLICABLE */
}

static WORD ctype3(WORD c1, WCHAR c)
{
    WORD r = 0;
    if (c1 & C1_ALPHA) r |= 0x8000;                      /* C3_ALPHA */
    if ((c1 & C1_PUNCT) && c < 0x80) r |= 0x0008;        /* C3_SYMBOL */
    if (c >= 0x300 && c < 0x370) r |= 0x0001 | 0x0002;   /* C3_NONSPACING | C3_DIACRITIC */
    if (c >= 0xFF00 && c <= 0xFFEF) r |= 0x0080;         /* C3_FULLWIDTH */
    if (c >= 0x4E00 && c <= 0x9FFF) r |= 0x0100;         /* C3_IDEOGRAPH */
    return r;
}

K32 BOOL GetStringTypeW(DWORD type, LPCWSTR src, int n, LPWORD out)
{
    if (!src || !out) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (n < 0) n = (int)wlen(src) + 1;
    for (int i = 0; i < n; i++) {
        WORD c1 = ctype1(src[i]);
        switch (type) {
        case 1: out[i] = c1; break;
        case 2: out[i] = ctype2(c1, src[i]); break;
        case 4: out[i] = ctype3(c1, src[i]); break;
        default: SetLastError(ERROR_INVALID_FLAGS); return FALSE;
        }
    }
    return TRUE;
}

K32 BOOL GetStringTypeExW(LCID lcid, DWORD type, LPCWSTR src, int n, LPWORD out)
{
    (void)lcid;
    return GetStringTypeW(type, src, n, out);
}

/* ---------------- sorting ---------------- */

#define NORM_IGNORECASE      0x00000001u
#define NORM_IGNORENONSPACE  0x00000002u
#define NORM_IGNORESYMBOLS   0x00000004u
#define SORT_DIGITSASNUMBERS 0x00000008u
#define LINGUISTIC_IGNORECASE 0x00000010u
#define LINGUISTIC_IGNOREDIACRITIC 0x00000020u
#define SORT_STRINGSORT      0x00001000u
#define NORM_IGNOREKANATYPE  0x00010000u
#define NORM_IGNOREWIDTH     0x00020000u
#define NORM_LINGUISTIC_CASING 0x08000000u

static WCHAR base_letter(WCHAR c)
{
    int lo = 0, hi = (int)(sizeof(sort_base) / sizeof(sort_base[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (sort_base[mid].c == c) return sort_base[mid].base;
        if (sort_base[mid].c < c) lo = mid + 1; else hi = mid - 1;
    }
    return c;
}

/* word sort ignores these at levels 1-3 */
static int word_ignorable(WCHAR c) { return c == '-' || c == '\'' || c == 0xAD || c == 0x2010 || c == 0x2011; }

typedef struct {
    const WCHAR *p, *end;
    DWORD flags;
    int level;                  /* 1-3, or 4 for the word-sort ignorables */
    int run;                    /* digits left in the current number (DIGITSASNUMBERS) */
} sort_iter;

static int skip_char(const sort_iter *it, WCHAR c, WORD c1)
{
    if (!c) return 1;
    if (it->level == 4) return !word_ignorable(c) || (it->flags & SORT_STRINGSORT);
    if (!(it->flags & SORT_STRINGSORT) && word_ignorable(c)) return 1;
    if ((it->flags & NORM_IGNORESYMBOLS) && (c1 & (C1_PUNCT | C1_SPACE | C1_CNTRL))) return 1;
    return 0;
}

/* next weight of the level, 0 at the end; all weights are < 0x30000 */
static uint32_t next_weight(sort_iter *it)
{
    while (it->p < it->end) {
        WCHAR c = *it->p;
        WORD c1 = ctype1(c);
        if (skip_char(it, c, c1)) { it->p++; continue; }
        if (it->level == 4) { it->p++; return 2 + c; }

        if ((it->flags & SORT_DIGITSASNUMBERS) && (c1 & C1_DIGIT) && c < 0x80) {
            if (!it->run) {
                const WCHAR *q = it->p;
                while (q + 1 < it->end && *q == '0' && q[1] >= '0' && q[1] <= '9') q++;
                const WCHAR *e = q;
                while (e < it->end && *e >= '0' && *e <= '9') e++;
                if (it->level == 1) {                      /* longer numbers are bigger */
                    it->p = q;
                    it->run = (int)(e - q);
                    return 0x2100 + (uint32_t)it->run;
                }
            }
            if (it->run) it->run--;
            it->p++;
            return it->level == 1 ? 0x2000 + (uint32_t)(c - '0') : 2;
        }
        it->p++;
        if (c1 & C1_ALPHA) {
            WCHAR b = base_letter(c);
            WCHAR fold = RtlDowncaseUnicodeChar(b);
            if (it->level == 1) return 0x10000 + fold;
            if (it->level == 2) return (it->flags & (NORM_IGNORENONSPACE | LINGUISTIC_IGNOREDIACRITIC)) || b == c ? 2 : 3 + c;
            return (it->flags & (NORM_IGNORECASE | LINGUISTIC_IGNORECASE)) || !(c1 & C1_UPPER) ? 2 : 3;
        }
        if (it->level == 1) {
            if (c1 & C1_DIGIT) return 0x2000 + (uint32_t)(c & 0xF);
            return 0x100 + c;                               /* symbols, spaces, controls */
        }
        return 2;
    }
    return 0;
}

static int compare_level(const WCHAR *a, int na, const WCHAR *b, int nb, DWORD flags, int level)
{
    sort_iter x = { a, a + na, flags, level, 0 }, y = { b, b + nb, flags, level, 0 };
    for (;;) {
        uint32_t wa = next_weight(&x), wb = next_weight(&y);
        if (wa != wb) return wa < wb ? -1 : 1;
        if (!wa) return 0;
    }
}

static int compare(DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb)
{
    if (!a || !b) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (na < 0) na = (int)wlen(a);
    if (nb < 0) nb = (int)wlen(b);
    for (int level = 1; level <= 4; level++) {
        int r = compare_level(a, na, b, nb, flags, level);
        if (r) return r < 0 ? 1 : 3;                     /* CSTR_LESS_THAN / CSTR_GREATER_THAN */
    }
    return 2;                                            /* CSTR_EQUAL */
}

K32 int CompareStringEx(LPCWSTR name, DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb, PVOID ver, PVOID res, LPARAM sort)
{
    (void)ver; (void)res; (void)sort;
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return compare(flags, a, na, b, nb);
}

K32 int CompareStringW(LCID lcid, DWORD flags, LPCWSTR a, int na, LPCWSTR b, int nb)
{
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return compare(flags, a, na, b, nb);
}

K32 int CompareStringA(LCID lcid, DWORD flags, LPCSTR a, int na, LPCSTR b, int nb)
{
    WCHAR *wa = NULL, *wb = NULL;
    int la = MultiByteToWideChar(CP_UTF8, 0, a, na, NULL, 0), lb = MultiByteToWideChar(CP_UTF8, 0, b, nb, NULL, 0);
    wa = k32_alloc((SIZE_T)(la + 1) * 2);
    wb = k32_alloc((SIZE_T)(lb + 1) * 2);
    int r = 0;
    if (wa && wb) {
        MultiByteToWideChar(CP_UTF8, 0, a, na, wa, la);
        MultiByteToWideChar(CP_UTF8, 0, b, nb, wb, lb);
        if (na < 0 && la) la--;
        if (nb < 0 && lb) lb--;
        r = CompareStringW(lcid, flags, wa, la, wb, lb);
    }
    k32_free(wa);
    k32_free(wb);
    return r;
}

K32 int CompareStringOrdinal(LPCWSTR a, int na, LPCWSTR b, int nb, BOOL ignore_case)
{
    if (!a || !b) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (na < 0) na = (int)wlen(a);
    if (nb < 0) nb = (int)wlen(b);
    int n = na < nb ? na : nb;
    for (int i = 0; i < n; i++) {
        WCHAR x = a[i], y = b[i];
        if (ignore_case) { x = RtlUpcaseUnicodeChar(x); y = RtlUpcaseUnicodeChar(y); }
        if (x != y) return x < y ? 1 : 3;
    }
    return na == nb ? 2 : (na < nb ? 1 : 3);
}

/* sort key: each level's weights in 3 bytes of base 254 offset by 2 (never
 * 0 or 1), levels separated by 1, ended by 0 */
static int sort_key(DWORD flags, LPCWSTR src, int n, BYTE *out, int cap)
{
    int len = 0;
    for (int level = 1; level <= 4; level++) {
        sort_iter it = { src, src + n, flags, level, 0 };
        uint32_t w;
        while ((w = next_weight(&it))) {
            BYTE b[3] = { (BYTE)(2 + w / (254 * 254)), (BYTE)(2 + (w / 254) % 254), (BYTE)(2 + w % 254) };
            for (int k = 0; k < 3; k++, len++) if (cap && len < cap) out[len] = b[k];
        }
        if (cap && len < cap) out[len] = 1;
        len++;
    }
    if (cap && len < cap) out[len] = 0;
    len++;
    if (cap && len > cap) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    return len;
}

#define LCMAP_LOWERCASE  0x00000100u
#define LCMAP_UPPERCASE  0x00000200u
#define LCMAP_TITLECASE  0x00000300u
#define LCMAP_SORTKEY    0x00000400u
#define LCMAP_BYTEREV    0x00000800u
#define LCMAP_HASH       0x00040000u

static int map_string(DWORD flags, LPCWSTR src, int n, LPWSTR dst, int cap)
{
    if (!src || n == 0 || cap < 0 || (cap && !dst)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    int with_nul = n < 0;
    if (n < 0) n = (int)wlen(src);
    if (flags & LCMAP_SORTKEY) return sort_key(flags, src, n, (BYTE *)dst, cap);
    if (flags & LCMAP_HASH) { SetLastError(ERROR_INVALID_FLAGS); return 0; }
    int total = n + with_nul;
    if (!cap) return total;
    if (cap < total) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    DWORD op = flags & LCMAP_TITLECASE;
    int word_start = 1;
    for (int i = 0; i < n; i++) {
        WCHAR c = src[i];
        if (op == LCMAP_TITLECASE) {
            c = word_start ? RtlUpcaseUnicodeChar(c) : RtlDowncaseUnicodeChar(c);
            word_start = !(ctype1(src[i]) & C1_ALPHA);
        } else if (op == LCMAP_UPPERCASE) {
            c = RtlUpcaseUnicodeChar(c);
        } else if (op == LCMAP_LOWERCASE) {
            c = RtlDowncaseUnicodeChar(c);
        }
        if (flags & LCMAP_BYTEREV) c = (WCHAR)((c << 8) | (c >> 8));
        dst[i] = c;                                     /* kana/width maps: unchanged */
    }
    if (with_nul) dst[n] = 0;
    return total;
}

K32 int LCMapStringEx(LPCWSTR name, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int cap, PVOID ver, PVOID res, LPARAM sort)
{
    (void)ver; (void)res; (void)sort;
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return map_string(flags, src, n, dst, cap);
}

K32 int LCMapStringW(LCID lcid, DWORD flags, LPCWSTR src, int n, LPWSTR dst, int cap)
{
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return map_string(flags, src, n, dst, cap);
}

/* ---------------- date and time formatting ---------------- */

static int day_of_week(int y, int m, int d)              /* 0 = Sunday */
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

typedef struct { WCHAR *buf; int cap, len, overflow; } out_buf;

static void emit(out_buf *o, const WCHAR *s, int n)
{
    for (int i = 0; i < n; i++, o->len++)
        if (o->cap) { if (o->len < o->cap) o->buf[o->len] = s[i]; else o->overflow = 1; }
}

static void emit_num(out_buf *o, unsigned v, int width)
{
    WCHAR d[12];
    int n = 0;
    do { d[n++] = (WCHAR)('0' + v % 10); v /= 10; } while (v);
    while (n < width) d[n++] = '0';
    for (int i = n - 1; i >= 0; i--) emit(o, &d[i], 1);
}

static void emit_info(out_buf *o, LCTYPE t)
{
    int len = 0;
    const WCHAR *v = lookup(t, &len);
    if (v) emit(o, v, len);
}

static int finish(out_buf *o)
{
    WCHAR z = 0;
    emit(o, &z, 1);
    if (o->overflow) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
    return o->len;
}

/* quoted literal: 'text', '' is a quote */
static const WCHAR *emit_quoted(out_buf *o, const WCHAR *f)
{
    f++;
    while (*f) {
        if (*f == '\'') {
            if (f[1] == '\'') { emit(o, f, 1); f += 2; continue; }
            return f + 1;
        }
        emit(o, f++, 1);
    }
    return f;
}

static int valid_date(const SYSTEMTIME *st)
{
    static const int mdays[] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return st->wMonth >= 1 && st->wMonth <= 12 && st->wDay >= 1 && st->wDay <= mdays[st->wMonth - 1]
        && st->wYear >= 1601 && st->wYear <= 30827;
}

#define DATE_SHORTDATE 0x1
#define DATE_LONGDATE  0x2
#define DATE_YEARMONTH 0x8
#define DATE_MONTHDAY  0x80

static int format_date(DWORD flags, const SYSTEMTIME *st_in, LPCWSTR fmt, LPWSTR buf, int cap)
{
    SYSTEMTIME st;
    if (st_in) st = *st_in; else GetLocalTime(&st);
    if (!valid_date(&st) || cap < 0 || (cap && !buf)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    if (fmt && (flags & (DATE_SHORTDATE | DATE_LONGDATE | DATE_YEARMONTH | DATE_MONTHDAY))) {
        SetLastError(ERROR_INVALID_FLAGS);
        return 0;
    }
    if (!fmt) {
        int len = 0;
        LCTYPE t = (flags & DATE_LONGDATE) ? LOCALE_SLONGDATE : (flags & DATE_YEARMONTH) ? LOCALE_SYEARMONTH
                 : (flags & DATE_MONTHDAY) ? LOCALE_SMONTHDAY : LOCALE_SSHORTDATE;
        fmt = lookup(t, &len);
    }
    out_buf o = { buf, cap, 0, 0 };
    int dow = day_of_week(st.wYear, st.wMonth, st.wDay);
    while (*fmt) {
        WCHAR c = *fmt;
        int n = 1;
        if (c == '\'') { fmt = emit_quoted(&o, fmt); continue; }
        while (fmt[n] == c) n++;
        switch (c) {
        case 'd':
            if (n == 1) emit_num(&o, st.wDay, 1);
            else if (n == 2) emit_num(&o, st.wDay, 2);
            else emit_info(&o, (n == 3 ? LOCALE_SABBREVDAYNAME1 : LOCALE_SDAYNAME1) + (LCTYPE)((dow + 6) % 7));
            break;
        case 'M':
            if (n <= 2) emit_num(&o, st.wMonth, n);
            else emit_info(&o, (n == 3 ? LOCALE_SABBREVMONTHNAME1 : LOCALE_SMONTHNAME1) + st.wMonth - 1u);
            break;
        case 'y':
            if (n <= 2) emit_num(&o, st.wYear % 100u, n);
            else emit_num(&o, st.wYear, 1);
            break;
        case 'g':
            emit(&o, u"A.D.", 4);
            break;
        default:
            emit(&o, fmt, n);
        }
        fmt += n;
    }
    return finish(&o);
}

#define TIME_NOMINUTESORSECONDS 0x1
#define TIME_NOSECONDS          0x2
#define TIME_NOTIMEMARKER       0x4
#define TIME_FORCE24HOURFORMAT  0x8

static int format_time(DWORD flags, const SYSTEMTIME *st_in, LPCWSTR fmt, LPWSTR buf, int cap)
{
    SYSTEMTIME st;
    if (st_in) st = *st_in; else GetLocalTime(&st);
    if (st.wHour > 23 || st.wMinute > 59 || st.wSecond > 59 || cap < 0 || (cap && !buf)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (!fmt) { int len = 0; fmt = lookup(LOCALE_STIMEFORMAT, &len); }
    out_buf o = { buf, cap, 0, 0 };
    int last_field_end = 0;           /* output length after the last emitted field */
    while (*fmt) {
        WCHAR c = *fmt;
        int n = 1;
        if (c == '\'') { fmt = emit_quoted(&o, fmt); continue; }
        while (fmt[n] == c) n++;
        int skip = (c == 'm' && (flags & TIME_NOMINUTESORSECONDS))
                || (c == 's' && (flags & (TIME_NOMINUTESORSECONDS | TIME_NOSECONDS)))
                || (c == 't' && (flags & (TIME_NOTIMEMARKER | TIME_FORCE24HOURFORMAT)));
        if (skip) {
            o.len = last_field_end;                         /* drop the separator before it */
            fmt += n;
            continue;
        }
        switch (c) {
        case 'h':
            if (flags & TIME_FORCE24HOURFORMAT) emit_num(&o, st.wHour, n > 1 ? 2 : 1);
            else emit_num(&o, st.wHour % 12 ? st.wHour % 12u : 12u, n > 1 ? 2 : 1);
            break;
        case 'H': emit_num(&o, st.wHour, n > 1 ? 2 : 1); break;
        case 'm': emit_num(&o, st.wMinute, n > 1 ? 2 : 1); break;
        case 's': emit_num(&o, st.wSecond, n > 1 ? 2 : 1); break;
        case 't': {
            int len = 0;
            const WCHAR *v = lookup(st.wHour < 12 ? LOCALE_S1159 : LOCALE_S2359, &len);
            emit(&o, v, n == 1 ? 1 : len);
            break;
        }
        default:
            emit(&o, fmt, n);
            fmt += n;
            continue;
        }
        last_field_end = o.len;
        fmt += n;
    }
    return finish(&o);
}

K32 int GetDateFormatEx(LPCWSTR name, DWORD flags, const SYSTEMTIME *st, LPCWSTR fmt, LPWSTR buf, int cap, LPCWSTR cal)
{
    (void)cal;
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_date(flags, st, fmt, buf, cap);
}

K32 int GetDateFormatW(LCID lcid, DWORD flags, const SYSTEMTIME *st, LPCWSTR fmt, LPWSTR buf, int cap)
{
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_date(flags, st, fmt, buf, cap);
}

K32 int GetTimeFormatEx(LPCWSTR name, DWORD flags, const SYSTEMTIME *st, LPCWSTR fmt, LPWSTR buf, int cap)
{
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_time(flags, st, fmt, buf, cap);
}

K32 int GetTimeFormatW(LCID lcid, DWORD flags, const SYSTEMTIME *st, LPCWSTR fmt, LPWSTR buf, int cap)
{
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_time(flags, st, fmt, buf, cap);
}

/* ---------------- number and currency formatting ---------------- */

typedef struct {
    UINT NumDigits, LeadingZero, Grouping;
    LPWSTR lpDecimalSep, lpThousandSep;
    UINT NegativeOrder;
} NUMBERFMTW;

typedef struct {
    UINT NumDigits, LeadingZero, Grouping;
    LPWSTR lpDecimalSep, lpThousandSep;
    UINT NegativeOrder, PositiveOrder;
    LPWSTR lpCurrencySymbol;
} CURRENCYFMTW;

/* "-123.456" -> grouped, rounded digits (no sign) into o; *neg set */
static int format_digits(out_buf *o, LPCWSTR value, UINT digits, UINT lead_zero, UINT grouping,
                         const WCHAR *dec, const WCHAR *thou, int *neg)
{
    const WCHAR *p = value;
    *neg = 0;
    if (*p == '-') { *neg = 1; p++; }
    const WCHAR *ip = p;
    while (*p >= '0' && *p <= '9') p++;
    int ilen = (int)(p - ip);
    const WCHAR *fp = NULL;
    int flen = 0;
    if (*p == '.') { fp = ++p; while (*p >= '0' && *p <= '9') p++; flen = (int)(p - fp); }
    if (*p || (!ilen && !flen) || digits > 9) return 0;

    /* digits into a scratch array with rounding half up */
    char d[80];
    int n = 0;
    while (ilen > 1 && *ip == '0') { ip++; ilen--; }
    if (ilen + (int)digits + 2 > (int)sizeof(d)) return 0;
    d[n++] = 0;                                         /* room for a carry */
    for (int i = 0; i < ilen; i++) d[n++] = (char)(ip[i] - '0');
    int int_digits = ilen + 1;
    for (UINT i = 0; i < digits; i++) d[n++] = (char)((int)i < flen ? fp[i] - '0' : 0);
    if ((int)digits < flen && fp[digits] >= '5') {
        int k = n - 1;
        while (k >= 0 && ++d[k] == 10) d[k--] = 0;
    }
    int start = d[0] ? 0 : 1;
    int all_zero = 1;
    for (int i = 0; i < n; i++) if (d[i]) all_zero = 0;
    if (all_zero) *neg = 0;

    int idig = int_digits - start;
    if (idig == 1 && d[start] == 0 && !lead_zero && digits) idig = 0, start++;
    UINT first = grouping >= 10 ? grouping / 10 : grouping, rest = grouping >= 10 ? grouping % 10 : grouping;
    for (int i = 0; i < idig; i++) {
        WCHAR c = (WCHAR)('0' + d[start + i]);
        emit(o, &c, 1);
        int left = idig - i - 1;                         /* digits still to write */
        if (!left || !first) continue;
        int sep = 0;
        if ((UINT)left == first) sep = 1;
        else if (rest && (UINT)left > first && ((UINT)left - first) % rest == 0) sep = 1;
        if (sep) emit(o, thou, (int)wlen(thou));
    }
    if (digits) {
        emit(o, dec, (int)wlen(dec));
        for (UINT i = 0; i < digits; i++) { WCHAR c = (WCHAR)('0' + d[int_digits + i]); emit(o, &c, 1); }
    }
    return 1;
}

static int format_number(LPCWSTR value, const NUMBERFMTW *f, LPWSTR buf, int cap)
{
    if (!value || cap < 0 || (cap && !buf)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    UINT digits = f ? f->NumDigits : 2, lz = f ? f->LeadingZero : 1, grp = f ? f->Grouping : 3, neg_order = f ? f->NegativeOrder : 1;
    const WCHAR *dec = f && f->lpDecimalSep ? f->lpDecimalSep : u".";
    const WCHAR *thou = f && f->lpThousandSep ? f->lpThousandSep : u",";
    WCHAR tmp[128];
    out_buf num = { tmp, 127, 0, 0 };
    int neg;
    if (!format_digits(&num, value, digits, lz, grp, dec, thou, &neg) || num.overflow) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    out_buf o = { buf, cap, 0, 0 };
    if (!neg) emit(&o, tmp, num.len);
    else switch (neg_order) {
    case 0: emit(&o, u"(", 1); emit(&o, tmp, num.len); emit(&o, u")", 1); break;
    case 2: emit(&o, u"- ", 2); emit(&o, tmp, num.len); break;
    case 3: emit(&o, tmp, num.len); emit(&o, u"-", 1); break;
    case 4: emit(&o, tmp, num.len); emit(&o, u" -", 2); break;
    default: emit(&o, u"-", 1); emit(&o, tmp, num.len); break;
    }
    return finish(&o);
}

static int format_currency(LPCWSTR value, const CURRENCYFMTW *f, LPWSTR buf, int cap)
{
    static const char *const neg_pat[16] = {
        "(SN)", "-SN", "S-N", "SN-", "(NS)", "-NS", "N-S", "NS-",
        "-N S", "-S N", "N S-", "S N-", "S -N", "N- S", "(S N)", "(N S)" };
    static const char *const pos_pat[4] = { "SN", "NS", "S N", "N S" };
    if (!value || cap < 0 || (cap && !buf)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    UINT digits = f ? f->NumDigits : 2, lz = f ? f->LeadingZero : 1, grp = f ? f->Grouping : 3;
    UINT neg_order = f ? f->NegativeOrder : 0, pos_order = f ? f->PositiveOrder : 0;
    const WCHAR *dec = f && f->lpDecimalSep ? f->lpDecimalSep : u".";
    const WCHAR *thou = f && f->lpThousandSep ? f->lpThousandSep : u",";
    const WCHAR *sym = f && f->lpCurrencySymbol ? f->lpCurrencySymbol : u"$";
    if (neg_order > 15 || pos_order > 3) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    WCHAR tmp[128];
    out_buf num = { tmp, 127, 0, 0 };
    int neg;
    if (!format_digits(&num, value, digits, lz, grp, dec, thou, &neg) || num.overflow) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    out_buf o = { buf, cap, 0, 0 };
    for (const char *p = neg ? neg_pat[neg_order] : pos_pat[pos_order]; *p; p++) {
        if (*p == 'S') emit(&o, sym, (int)wlen(sym));
        else if (*p == 'N') emit(&o, tmp, num.len);
        else { WCHAR c = (WCHAR)*p; emit(&o, &c, 1); }
    }
    return finish(&o);
}

K32 int GetNumberFormatEx(LPCWSTR name, DWORD flags, LPCWSTR value, const NUMBERFMTW *f, LPWSTR buf, int cap)
{
    (void)flags;
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_number(value, f, buf, cap);
}

K32 int GetNumberFormatW(LCID lcid, DWORD flags, LPCWSTR value, const NUMBERFMTW *f, LPWSTR buf, int cap)
{
    (void)flags;
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_number(value, f, buf, cap);
}

K32 int GetCurrencyFormatEx(LPCWSTR name, DWORD flags, LPCWSTR value, const CURRENCYFMTW *f, LPWSTR buf, int cap)
{
    (void)flags;
    if (!name_ok(name, 0)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_currency(value, f, buf, cap);
}

K32 int GetCurrencyFormatW(LCID lcid, DWORD flags, LPCWSTR value, const CURRENCYFMTW *f, LPWSTR buf, int cap)
{
    (void)flags;
    if (!lcid_ok(lcid)) { SetLastError(ERROR_INVALID_PARAMETER); return 0; }
    return format_currency(value, f, buf, cap);
}

/* ---------------- FindNLSStringEx (ordinal, optionally case-insensitive) ---------------- */

#define FIND_STARTSWITH       0x00100000
#define FIND_ENDSWITH         0x00200000
#define FIND_FROMSTART        0x00400000
#define FIND_FROMEND          0x00800000

static int nls_match(LPCWSTR s, LPCWSTR v, int n, BOOL icase)
{
    for (int i = 0; i < n; i++) {
        WCHAR x = s[i], y = v[i];
        if (icase) { x = RtlUpcaseUnicodeChar(x); y = RtlUpcaseUnicodeChar(y); }
        if (x != y) return 0;
    }
    return 1;
}

K32 int FindNLSStringEx(LPCWSTR name, DWORD flags, LPCWSTR src, int nsrc, LPCWSTR val, int nval, int *found,
                        PVOID ver, PVOID res, LPARAM sort)
{
    (void)ver; (void)sort;
    if (!name_ok(name, 0) || !src || !val || nsrc < -1 || !nval || nval < -1 || res) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }
    if (nsrc < 0) nsrc = (int)wlen(src);
    if (!nsrc) return -1;                            /* nothing to search: no error */
    if (nval < 0) nval = (int)wlen(val);
    BOOL icase = (flags & (NORM_IGNORECASE | LINGUISTIC_IGNORECASE)) != 0;
    int pos = -1;
    if (nval <= nsrc) {
        switch (flags & (FIND_STARTSWITH | FIND_ENDSWITH | FIND_FROMSTART | FIND_FROMEND)) {
        case FIND_STARTSWITH:
            if (nls_match(src, val, nval, icase)) pos = 0;
            break;
        case FIND_ENDSWITH:
            if (nls_match(src + nsrc - nval, val, nval, icase)) pos = nsrc - nval;
            break;
        case FIND_FROMEND:
            for (int i = nsrc - nval; i >= 0 && pos < 0; i--) if (nls_match(src + i, val, nval, icase)) pos = i;
            break;
        case 0:
        case FIND_FROMSTART:
            for (int i = 0; i + nval <= nsrc && pos < 0; i++) if (nls_match(src + i, val, nval, icase)) pos = i;
            break;
        default:
            SetLastError(ERROR_INVALID_FLAGS);
            return -1;
        }
    }
    if (pos >= 0 && found) *found = nval;
    if (pos < 0) SetLastError(0);
    return pos;
}
