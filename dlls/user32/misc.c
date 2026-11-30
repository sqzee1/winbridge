/* misc.c - user32: wsprintf, MessageBox (7a: printed, first button),
 * cursors and icons (placeholders until resources in 7b), system
 * metrics and parameters, DPI and character helpers.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

/* ---------------- wsprintf ---------------- */

typedef struct { void *buf; int wide, n, cap; } outbuf;

static void put(outbuf *o, unsigned c)
{
    if (o->n >= o->cap - 1) return;
    if (o->wide) ((WCHAR *)o->buf)[o->n++] = (WCHAR)c;
    else ((char *)o->buf)[o->n++] = (char)c;
}

static int vformat(outbuf *o, const void *fmt, __builtin_va_list ap)
{
    const WCHAR *fw = fmt;
    const char *fa = fmt;
#define FCH(i) (o->wide ? (unsigned)fw[i] : (unsigned)(unsigned char)fa[i])
    for (int i = 0; FCH(i); i++) {
        unsigned c = FCH(i);
        if (c != '%') { put(o, c); continue; }
        i++;
        int left = 0, zero = 0, width = 0, prec = -1, wide_arg = o->wide, i64 = 0;
        for (;; i++) {
            if (FCH(i) == '-') left = 1;
            else if (FCH(i) == '0') zero = 1;
            else if (FCH(i) == '#') {}
            else break;
        }
        while (FCH(i) >= '0' && FCH(i) <= '9') width = width * 10 + (int)(FCH(i++) - '0');
        if (FCH(i) == '.') { i++; prec = 0; while (FCH(i) >= '0' && FCH(i) <= '9') prec = prec * 10 + (int)(FCH(i++) - '0'); }
        for (;; i++) {
            unsigned m = FCH(i);
            if (m == 'l') wide_arg = 1;
            else if (m == 'h') wide_arg = 0;
            else if (m == 'I' && FCH(i + 1) == '6' && FCH(i + 2) == '4') { i64 = 1; i += 2; }
            else if (m == 'w') wide_arg = 1;
            else break;
        }
        unsigned spec = FCH(i);
        if (!spec) break;
        char num[32];
        int nlen = 0, neg = 0;
        const void *str = NULL;
        int slen = 0, swide = 0;
        WCHAR wc1[2] = { 0, 0 };
        char ac1[2] = { 0, 0 };
        switch (spec) {
        case 'c': case 'C': {
            unsigned ch = (unsigned)__builtin_va_arg(ap, int);
            if (spec == 'C') wide_arg = !o->wide;
            wc1[0] = (WCHAR)ch;
            ac1[0] = (char)ch;
            swide = wide_arg;
            str = swide ? (const void *)wc1 : (const void *)ac1;
            slen = 1;
            break;
        }
        case 's': case 'S':
            if (spec == 'S') wide_arg = !o->wide;
            str = __builtin_va_arg(ap, const void *);
            swide = wide_arg;
            if (!str) { str = "(null)"; swide = 0; }
            if (swide) { const WCHAR *p = str; while (p[slen] && (prec < 0 || slen < prec)) slen++; }
            else { const char *p = str; while (p[slen] && (prec < 0 || slen < prec)) slen++; }
            break;
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            uint64_t v;
            if (spec == 'p') { v = (uint64_t)(uintptr_t)__builtin_va_arg(ap, void *); width = 16; zero = 1; }
            else if (i64) v = __builtin_va_arg(ap, uint64_t);
            else v = (uint32_t)__builtin_va_arg(ap, int);
            if ((spec == 'd' || spec == 'i')) {
                int64_t s = i64 ? (int64_t)v : (int64_t)(int32_t)v;
                if (s < 0) { neg = 1; v = (uint64_t)-s; } else v = (uint64_t)s;
            }
            unsigned base = (spec == 'x' || spec == 'X' || spec == 'p') ? 16 : 10;
            const char *dig = spec == 'x' ? "0123456789abcdef" : "0123456789ABCDEF";
            do { num[nlen++] = dig[v % base]; v /= base; } while (v);
            break;
        }
        default:
            put(o, spec);
            continue;
        }
        int body = str ? slen : nlen + neg;
        int pad = width > body ? width - body : 0;
        if (!left && !(zero && !str)) while (pad-- > 0) put(o, ' ');
        if (str) {
            for (int k = 0; k < slen; k++) {
                if (swide) put(o, ((const WCHAR *)str)[k]);
                else put(o, (unsigned char)((const char *)str)[k]);
            }
        } else {
            if (neg) put(o, '-');
            if (zero && !left) while (pad-- > 0) put(o, '0');
            while (nlen) put(o, (unsigned char)num[--nlen]);
        }
        if (left) while (pad-- > 0) put(o, ' ');
    }
#undef FCH
    if (o->wide) ((WCHAR *)o->buf)[o->n] = 0;
    else ((char *)o->buf)[o->n] = 0;
    return o->n;
}

USER int wvsprintfW(LPWSTR buf, LPCWSTR fmt, __builtin_va_list ap)
{
    outbuf o = { buf, 1, 0, 1024 };
    return buf && fmt ? vformat(&o, fmt, ap) : 0;
}

USER int wvsprintfA(LPSTR buf, LPCSTR fmt, __builtin_va_list ap)
{
    outbuf o = { buf, 0, 0, 1024 };
    return buf && fmt ? vformat(&o, fmt, ap) : 0;
}

USER int wsprintfW(LPWSTR buf, LPCWSTR fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int r = wvsprintfW(buf, fmt, ap);
    __builtin_va_end(ap);
    return r;
}

USER int wsprintfA(LPSTR buf, LPCSTR fmt, ...)
{
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int r = wvsprintfA(buf, fmt, ap);
    __builtin_va_end(ap);
    return r;
}

/* ---------------- MessageBox ---------------- */

static void err_utf8(LPCWSTR s)
{
    char buf[1024];
    if (!s) return;
    int n = WideCharToMultiByte(65001, 0, s, -1, buf, sizeof buf, NULL, NULL);
    DWORD w;
    if (n > 1) WriteFile(GetStdHandle((DWORD)-12), buf, (DWORD)(n - 1), &w, NULL);
}

USER int MessageBoxExW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type, WORD lang)
{
    (void)owner; (void)lang;
    /* 7a: no dialogs yet (7b). Print it and answer with the first button. */
    static const WCHAR pre[] = { '[', 'M', 'e', 's', 's', 'a', 'g', 'e', 'B', 'o', 'x', ']', ' ', 0 };
    static const WCHAR sep[] = { ':', ' ', 0 }, nl[] = { '\n', 0 };
    static const WCHAR err[] = { 'E', 'r', 'r', 'o', 'r', 0 };
    err_utf8(pre);
    err_utf8(caption ? caption : err);
    err_utf8(sep);
    err_utf8(text);
    err_utf8(nl);
    switch (type & 0xF) {
    case MB_ABORTRETRYIGNORE:  return IDABORT;
    case MB_YESNOCANCEL:
    case MB_YESNO:             return IDYES;
    case MB_RETRYCANCEL:       return IDRETRY;
    case MB_CANCELTRYCONTINUE: return IDCANCEL;
    default:                   return IDOK;
    }
}

USER int MessageBoxW(HWND owner, LPCWSTR text, LPCWSTR caption, UINT type) { return MessageBoxExW(owner, text, caption, type, 0); }

USER int MessageBoxExA(HWND owner, LPCSTR text, LPCSTR caption, UINT type, WORD lang)
{
    WCHAR *t = a_to_w(text), *c = a_to_w(caption);
    int r = MessageBoxExW(owner, t, c, type, lang);
    free_conv(t, text);
    free_conv(c, caption);
    return r;
}

USER int MessageBoxA(HWND owner, LPCSTR text, LPCSTR caption, UINT type) { return MessageBoxExA(owner, text, caption, type, 0); }

USER BOOL MessageBeep(UINT type) { (void)type; return TRUE; }

/* ---------------- metrics, parameters, DPI ---------------- */

USER int GetSystemMetrics(int index)
{
    LONG v = 0;
    NtUserGetSystemMetrics(index, &v);
    return v;
}

USER UINT GetDoubleClickTime(void) { return 500; }
USER UINT GetCaretBlinkTime(void) { return 530; }

#define SPI_GETBORDER          0x0005
#define SPI_GETKEYBOARDSPEED   0x000A
#define SPI_GETWORKAREA        0x0030
#define SPI_GETKEYBOARDDELAY   0x0016
#define SPI_GETWHEELSCROLLLINES 0x0068
#define SPI_GETWHEELSCROLLCHARS 0x006C
#define SPI_GETFONTSMOOTHING   0x004A
#define SPI_GETSCREENREADER    0x0046
#define SPI_GETHIGHCONTRAST    0x0042
#define SPI_GETCLIENTAREAANIMATION 0x1042
#define SPI_GETDROPSHADOW      0x1024

#define SPI_GETICONTITLELOGFONT 0x001F
#define SPI_GETNONCLIENTMETRICS 0x0029
#define SPI_GETICONMETRICS     0x002D

typedef struct {
    UINT cbSize;
    int iBorderWidth, iScrollWidth, iScrollHeight, iCaptionWidth, iCaptionHeight;
    LOGFONTW lfCaptionFont;
    int iSmCaptionWidth, iSmCaptionHeight;
    LOGFONTW lfSmCaptionFont;
    int iMenuWidth, iMenuHeight;
    LOGFONTW lfMenuFont, lfStatusFont, lfMessageFont;
    int iPaddedBorderWidth;
} NONCLIENTMETRICSW;
typedef struct {
    UINT cbSize;
    int iBorderWidth, iScrollWidth, iScrollHeight, iCaptionWidth, iCaptionHeight;
    LOGFONTA lfCaptionFont;
    int iSmCaptionWidth, iSmCaptionHeight;
    LOGFONTA lfSmCaptionFont;
    int iMenuWidth, iMenuHeight;
    LOGFONTA lfMenuFont, lfStatusFont, lfMessageFont;
    int iPaddedBorderWidth;
} NONCLIENTMETRICSA;
typedef struct { UINT cbSize; int iHorzSpacing, iVertSpacing, iTitleWrap; LOGFONTW lfFont; } ICONMETRICSW;
typedef struct { UINT cbSize; int iHorzSpacing, iVertSpacing, iTitleWrap; LOGFONTA lfFont; } ICONMETRICSA;

static int scale_dpi(int v, UINT dpi) { return dpi == 96 ? v : (v * (int)dpi + (v < 0 ? -48 : 48)) / 96; }

/* the Windows 10 UI font: Segoe UI 9 pt (-12 at 96 DPI) */
static void ui_font(LOGFONTW *lf, UINT dpi)
{
    static const WCHAR face[] = L"Segoe UI";
    memset(lf, 0, sizeof *lf);
    lf->lfHeight = scale_dpi(-12, dpi);
    lf->lfWeight = 400;
    lf->lfCharSet = 1;                              /* DEFAULT_CHARSET */
    for (int i = 0; face[i]; i++) lf->lfFaceName[i] = face[i];
}

static void ui_font_a(LOGFONTA *lf, UINT dpi)
{
    LOGFONTW w;
    ui_font(&w, dpi);
    memcpy(lf, &w, __builtin_offsetof(LOGFONTW, lfFaceName));
    for (int i = 0; i < 32; i++) lf->lfFaceName[i] = (char)w.lfFaceName[i];
}

/* Windows 10 defaults, consistent with GetSystemMetrics (SM_CYCAPTION = iCaptionHeight + 1) */
#define NCM_FILL(m, font)                                                               do {                                                                                    (m)->iBorderWidth = 1;                                                              (m)->iScrollWidth = GetSystemMetricsForDpi(2, dpi);                                            (m)->iScrollHeight = GetSystemMetricsForDpi(3, dpi);                                           (m)->iCaptionWidth = scale_dpi(36, dpi);                                                            (m)->iCaptionHeight = GetSystemMetricsForDpi(4, dpi) - 1;                                      (m)->iSmCaptionWidth = (m)->iSmCaptionHeight = scale_dpi(22, dpi);                                  (m)->iMenuWidth = (m)->iMenuHeight = GetSystemMetricsForDpi(15, dpi) - 1;                      font(&(m)->lfCaptionFont, dpi); font(&(m)->lfSmCaptionFont, dpi);                             font(&(m)->lfMenuFont, dpi); font(&(m)->lfStatusFont, dpi); font(&(m)->lfMessageFont, dpi);     } while (0)

static BOOL spi_fonts(UINT action, UINT uparam, void *pv, int ansi, UINT dpi)
{
    if (!pv) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    switch (action) {
    case SPI_GETNONCLIENTMETRICS: {
        /* cbSize with or without iPaddedBorderWidth (pre-Vista layout) */
        UINT full = ansi ? sizeof(NONCLIENTMETRICSA) : sizeof(NONCLIENTMETRICSW), size = *(UINT *)pv;
        if ((size != full && size != full - sizeof(int)) || (uparam && uparam != size)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
        if (ansi) {
            NONCLIENTMETRICSA m;
            memset(&m, 0, sizeof m);
            NCM_FILL(&m, ui_font_a);
            m.iPaddedBorderWidth = GetSystemMetricsForDpi(92, dpi);
            m.cbSize = size;
            memcpy(pv, &m, size);
        } else {
            NONCLIENTMETRICSW m;
            memset(&m, 0, sizeof m);
            NCM_FILL(&m, ui_font);
            m.iPaddedBorderWidth = GetSystemMetricsForDpi(92, dpi);
            m.cbSize = size;
            memcpy(pv, &m, size);
        }
        return TRUE;
    }
    case SPI_GETICONMETRICS: {
        UINT size = *(UINT *)pv;
        if (size != (ansi ? sizeof(ICONMETRICSA) : sizeof(ICONMETRICSW))) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
        ICONMETRICSW *m = pv;                       /* the ints lead both layouts */
        m->iHorzSpacing = m->iVertSpacing = scale_dpi(75, dpi);
        m->iTitleWrap = 1;
        if (ansi) ui_font_a(&((ICONMETRICSA *)pv)->lfFont, dpi);
        else ui_font(&m->lfFont, dpi);
        return TRUE;
    }
    case SPI_GETICONTITLELOGFONT:
        if (ansi) ui_font_a(pv, dpi);
        else ui_font(pv, dpi);
        return TRUE;
    }
    return FALSE;
}

USER BOOL SystemParametersInfoW(UINT action, UINT uparam, void *pv, UINT winini)
{
    (void)uparam; (void)winini;
    switch (action) {
    case SPI_GETNONCLIENTMETRICS:
    case SPI_GETICONMETRICS:
    case SPI_GETICONTITLELOGFONT:
        return spi_fonts(action, uparam, pv, 0, GetDpiForSystem());
    case SPI_GETWORKAREA: {
        RECT *r = pv;
        if (!r) return FALSE;
        r->left = r->top = 0;
        r->right = GetSystemMetrics(0);
        r->bottom = GetSystemMetrics(1);
        return TRUE;
    }
    case SPI_GETBORDER:            if (pv) *(int *)pv = 1; return TRUE;
    case SPI_GETKEYBOARDSPEED:     if (pv) *(DWORD *)pv = 31; return TRUE;
    case SPI_GETKEYBOARDDELAY:     if (pv) *(int *)pv = 1; return TRUE;
    case SPI_GETWHEELSCROLLLINES:
    case SPI_GETWHEELSCROLLCHARS:  if (pv) *(UINT *)pv = 3; return TRUE;
    case SPI_GETFONTSMOOTHING:
    case SPI_GETCLIENTAREAANIMATION:
    case SPI_GETDROPSHADOW:        if (pv) *(BOOL *)pv = TRUE; return TRUE;
    case SPI_GETSCREENREADER:      if (pv) *(BOOL *)pv = FALSE; return TRUE;
    case SPI_GETHIGHCONTRAST:
        if (pv && uparam >= 16) { memset((BYTE *)pv + 4, 0, uparam - 4); return TRUE; }
        return FALSE;
    }
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

/* the font and metric parameters at a given DPI (Unicode only, as on Windows) */
USER BOOL SystemParametersInfoForDpi(UINT action, UINT uparam, void *pv, UINT winini, UINT dpi)
{
    (void)winini;
    if (action == SPI_GETNONCLIENTMETRICS || action == SPI_GETICONMETRICS || action == SPI_GETICONTITLELOGFONT)
        return spi_fonts(action, uparam, pv, 0, dpi ? dpi : 96);
    set_error(ERROR_INVALID_PARAMETER);
    return FALSE;
}

USER BOOL SystemParametersInfoA(UINT action, UINT uparam, void *pv, UINT winini)
{
    if (action == SPI_GETNONCLIENTMETRICS || action == SPI_GETICONMETRICS || action == SPI_GETICONTITLELOGFONT)
        return spi_fonts(action, uparam, pv, 1, GetDpiForSystem());
    return SystemParametersInfoW(action, uparam, pv, winini);
}


/* ---------------- characters ---------------- */

USER LPWSTR CharNextW(LPCWSTR s) { return (LPWSTR)(s && *s ? s + 1 : s); }
USER LPWSTR CharPrevW(LPCWSTR start, LPCWSTR s) { return (LPWSTR)(s > start ? s - 1 : start); }
USER LPSTR  CharNextA(LPCSTR s) { return (LPSTR)(s && *s ? s + 1 : s); }
USER LPSTR  CharPrevA(LPCSTR start, LPCSTR s) { return (LPSTR)(s > start ? s - 1 : start); }

static WCHAR up(WCHAR c) { return (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7) ? (WCHAR)(c - 32) : c; }
static WCHAR lo(WCHAR c) { return (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7) ? (WCHAR)(c + 32) : c; }

USER LPWSTR CharUpperW(LPWSTR s)
{
    if (IS_INTRESOURCE(s)) return (LPWSTR)(uintptr_t)up((WCHAR)(uintptr_t)s);
    for (WCHAR *p = s; *p; p++) *p = up(*p);
    return s;
}

USER LPWSTR CharLowerW(LPWSTR s)
{
    if (IS_INTRESOURCE(s)) return (LPWSTR)(uintptr_t)lo((WCHAR)(uintptr_t)s);
    for (WCHAR *p = s; *p; p++) *p = lo(*p);
    return s;
}

USER DWORD CharUpperBuffW(LPWSTR s, DWORD n) { for (DWORD i = 0; i < n; i++) s[i] = up(s[i]); return n; }
USER DWORD CharLowerBuffW(LPWSTR s, DWORD n) { for (DWORD i = 0; i < n; i++) s[i] = lo(s[i]); return n; }

USER BOOL IsCharAlphaW(WCHAR c) { return up(c) != lo(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
USER BOOL IsCharAlphaNumericW(WCHAR c) { return IsCharAlphaW(c) || (c >= '0' && c <= '9'); }
USER BOOL IsCharUpperW(WCHAR c) { return lo(c) != c; }
USER BOOL IsCharLowerW(WCHAR c) { return up(c) != c; }
