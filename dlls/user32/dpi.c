/* dpi.c - DPI awareness (phase 7c-4).
 *
 * The process awareness lives in the host (NtUserWbDpi, src/wbcore/win_dpi.c):
 * it decides how windows are scaled on screen and what GetSystemMetrics
 * returns. Here: the DPI_AWARENESS_CONTEXT API on top of it, the exe
 * manifest's <dpiAware>/<dpiAwareness> read at process attach, and the
 * per-DPI variants of metrics and parameters.
 *
 * Contexts: the documented pseudo handles (-1 unaware, -2 system, -3 per
 * monitor, -4 per monitor v2, -5 unaware GDI-scaled) go in; the Get
 * functions return Windows 10's real values (0x6010 unaware, dpi << 8 |
 * 0x11 system, 0x12 per monitor, 0x22 per monitor v2, 0x40006010 GDI
 * scaled), which the other functions accept as well.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "user32.h"

typedef HANDLE DPI_AWARENESS_CONTEXT;

#define CTX_UNAWARE    0x00006010
#define CTX_SYSTEM     0x00000011              /* | dpi << 8 */
#define CTX_PERMONITOR 0x00000012
#define CTX_PMV2       0x00000022
#define CTX_GDISCALED  0x40006010

#define ERROR_ACCESS_DENIED 5

void  *GetModuleHandleW(const WCHAR *name);     /* kernel32 */

static int dpi_info(wb_dpi_info *i)
{
    if (NT_SUCCESS(NtUserWbDpi(WB_DPI_GET_PROCESS, 0, i))) return 1;
    i->awareness = 0; i->flags = 0; i->system_dpi = 96;
    return 0;
}

/* a context (pseudo or real) as awareness | WB_DPIF_* << 8; -1 if invalid */
static int ctx_decode(DPI_AWARENESS_CONTEXT ctx)
{
    intptr_t v = (intptr_t)ctx;
    switch (v) {
    case -1: return 0;
    case -2: return 1;
    case -3: return 2;
    case -4: return 2 | WB_DPIF_V2 << 8;
    case -5: return 0 | WB_DPIF_GDISCALED << 8;
    }
    if (v == CTX_UNAWARE) return 0;
    if (v == CTX_GDISCALED) return WB_DPIF_GDISCALED << 8;
    if (v == CTX_PERMONITOR) return 2;
    if (v == CTX_PMV2) return 2 | WB_DPIF_V2 << 8;
    if ((v & ~(intptr_t)0x1FF00) == CTX_SYSTEM) return 1;
    return -1;
}

static DPI_AWARENESS_CONTEXT ctx_encode(int awareness, uint32_t flags, uint32_t system_dpi)
{
    switch (awareness) {
    case 1:  return (DPI_AWARENESS_CONTEXT)(intptr_t)(CTX_SYSTEM | (system_dpi & 0x1FF) << 8);
    case 2:  return (DPI_AWARENESS_CONTEXT)(intptr_t)(flags & WB_DPIF_V2 ? CTX_PMV2 : CTX_PERMONITOR);
    default: return (DPI_AWARENESS_CONTEXT)(intptr_t)(flags & WB_DPIF_GDISCALED ? CTX_GDISCALED : CTX_UNAWARE);
    }
}

static DPI_AWARENESS_CONTEXT process_ctx(void)
{
    wb_dpi_info i;
    dpi_info(&i);
    return ctx_encode(i.awareness, i.flags, i.system_dpi);
}

/* ---------------- process ---------------- */

static BOOL set_process(int code)
{
    NTSTATUS st = NtUserWbDpi(WB_DPI_SET_PROCESS, (ULONG_PTR)code, NULL);
    if (st == (NTSTATUS)0xC0000022) { set_error(ERROR_ACCESS_DENIED); return FALSE; }
    if (!NT_SUCCESS(st)) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    return TRUE;
}

USER BOOL SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT ctx)
{
    int code = ctx_decode(ctx);
    if (code < 0) { set_error(ERROR_INVALID_PARAMETER); return FALSE; }
    return set_process(code);
}

/* Windows ignores a second call and still says TRUE */
USER BOOL SetProcessDPIAware(void) { set_process(1); return TRUE; }

USER BOOL IsProcessDPIAware(void)
{
    wb_dpi_info i;
    dpi_info(&i);
    return i.awareness != 0;
}

USER DPI_AWARENESS_CONTEXT GetDpiAwarenessContextForProcess(HANDLE process) { (void)process; return process_ctx(); }

USER UINT GetDpiForSystem(void)
{
    wb_dpi_info i;
    dpi_info(&i);
    return i.system_dpi;
}

USER UINT GetSystemDpiForProcess(HANDLE process) { (void)process; return GetDpiForSystem(); }

/* ---------------- threads and windows ---------------- */

/* threads that changed their context; the others follow the process */
#define MAX_THREAD_CTX 64
static struct { DWORD tid; DPI_AWARENESS_CONTEXT ctx; } thread_ctx[MAX_THREAD_CTX];

static DWORD cur_tid(void) { return GetCurrentThreadId(); }

USER DPI_AWARENESS_CONTEXT GetThreadDpiAwarenessContext(void)
{
    DWORD tid = cur_tid();
    for (int i = 0; i < MAX_THREAD_CTX; i++)
        if (thread_ctx[i].tid == tid) return thread_ctx[i].ctx;
    return process_ctx();
}

USER DPI_AWARENESS_CONTEXT SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT ctx)
{
    int code = ctx_decode(ctx);
    if (code < 0) { set_error(ERROR_INVALID_PARAMETER); return NULL; }
    DPI_AWARENESS_CONTEXT old = GetThreadDpiAwarenessContext();
    wb_dpi_info i;
    dpi_info(&i);
    DPI_AWARENESS_CONTEXT real = ctx_encode(code & 0xFF, (uint32_t)code >> 8, i.system_dpi);
    DWORD tid = cur_tid();
    int slot = -1;
    for (int k = 0; k < MAX_THREAD_CTX; k++) {
        if (thread_ctx[k].tid == tid) { slot = k; break; }
        if (slot < 0 && !thread_ctx[k].tid) slot = k;
    }
    if (slot >= 0) {
        thread_ctx[slot].ctx = real;
        __atomic_store_n(&thread_ctx[slot].tid, tid, __ATOMIC_RELEASE);
    }
    return old;
}

USER DPI_AWARENESS_CONTEXT GetWindowDpiAwarenessContext(HWND hwnd)
{
    if (!win_valid(hwnd)) { set_error(1400); return NULL; }   /* ERROR_INVALID_WINDOW_HANDLE */
    return process_ctx();
}

USER int GetAwarenessFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT ctx)
{
    int code = ctx_decode(ctx);
    return code < 0 ? -1 : code & 0xFF;                       /* DPI_AWARENESS_INVALID */
}

USER UINT GetDpiFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT ctx)
{
    intptr_t v = (intptr_t)ctx;
    int code = ctx_decode(ctx);
    if (code < 0 || (code & 0xFF) == 2) return 0;
    if ((code & 0xFF) == 0) return 96;
    if (v == -2) return GetDpiForSystem();
    return (UINT)((v >> 8) & 0x1FF);
}

USER BOOL IsValidDpiAwarenessContext(DPI_AWARENESS_CONTEXT ctx) { return ctx_decode(ctx) >= 0; }

USER BOOL AreDpiAwarenessContextsEqual(DPI_AWARENESS_CONTEXT a, DPI_AWARENESS_CONTEXT b)
{
    int x = ctx_decode(a), y = ctx_decode(b);
    return x >= 0 && x == y;
}

USER UINT GetDpiForWindow(HWND hwnd)
{
    ULONG dpi = 0;
    if (!NT_SUCCESS(NtUserWbDpi(WB_DPI_WINDOW, (ULONG_PTR)hwnd, &dpi))) { set_error(1400); return 0; }
    return dpi;
}

/* ---------------- metrics ---------------- */

USER int GetSystemMetricsForDpi(int index, UINT dpi)
{
    LONG v = 0;
    if (!dpi) dpi = 96;
    NtUserWbDpi(WB_DPI_METRIC, (ULONG_PTR)(index & 0xFFFF) | (ULONG_PTR)(dpi & 0xFFFF) << 16, &v);
    return v;
}

USER BOOL AdjustWindowRectExForDpi(RECT *r, DWORD style, BOOL menu, DWORD exstyle, UINT dpi)
{
    (void)dpi;                                  /* no non-client area to scale: the compositor draws it */
    return AdjustWindowRectEx(r, style, menu, exstyle);
}

USER BOOL EnableNonClientDpiScaling(HWND hwnd) { return win_valid(hwnd); }

USER BOOL LogicalToPhysicalPointForPerMonitorDPI(HWND hwnd, POINT *pt) { (void)pt; return win_valid(hwnd); }
USER BOOL PhysicalToLogicalPointForPerMonitorDPI(HWND hwnd, POINT *pt) { (void)pt; return win_valid(hwnd); }
USER BOOL LogicalToPhysicalPoint(HWND hwnd, POINT *pt) { (void)pt; return win_valid(hwnd); }
USER BOOL PhysicalToLogicalPoint(HWND hwnd, POINT *pt) { (void)pt; return win_valid(hwnd); }

/* ---------------- the exe manifest ---------------- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static size_t cstrlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

static int match_ci(const char *s, const char *end, const char *word)
{
    for (; *word; s++, word++)
        if (s >= end || lower((unsigned char)*s) != *word) return 0;
    return 1;
}

/* the text of the first element named `name` (any namespace prefix); NULL if none */
static const char *element_text(const char *p, const char *end, const char *name, const char **text_end)
{
    size_t n = cstrlen(name);
    for (; p + n < end; p++) {
        if (!match_ci(p, end, name) || (p[-1] != '<' && p[-1] != ':')) continue;
        char c = p[n];
        if (c != '>' && c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '/') continue;
        const char *q = p + n;
        while (q < end && *q != '>') q++;
        if (q >= end || q[-1] == '/') continue;     /* <x/>: empty */
        const char *t = ++q;
        while (q < end && *q != '<') q++;
        *text_end = q;
        return t;
    }
    return NULL;
}

static int trim(const char **s, const char *e)
{
    while (*s < e && (**s == ' ' || **s == '\t' || **s == '\r' || **s == '\n')) (*s)++;
    while (e > *s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
    return (int)(e - *s);
}

/* <dpiAwareness>: the first known value of a comma-separated list wins */
static int parse_awareness(const char *t, const char *e)
{
    while (t < e) {
        const char *c = t;
        while (c < e && *c != ',') c++;
        const char *w = t;
        int n = trim(&w, c);
        static const struct { const char *s; int code; } v[] = {
            { "permonitorv2", 2 | WB_DPIF_V2 << 8 }, { "permonitor", 2 }, { "system", 1 },
            { "unaware-gdiscaled", WB_DPIF_GDISCALED << 8 }, { "unaware", 0 },
        };
        for (size_t i = 0; i < sizeof v / sizeof v[0]; i++)
            if ((int)cstrlen(v[i].s) == n && match_ci(w, w + n, v[i].s)) return v[i].code;
        t = c + 1;
    }
    return -1;
}

/* <dpiAware>: true, true/pm, per monitor, false */
static int parse_aware(const char *t, const char *e)
{
    int n = trim(&t, e);
    if (n >= 7 && match_ci(t, t + n, "true/pm")) return 2;
    if (n >= 11 && match_ci(t, t + n, "per monitor")) return 2;
    if (n >= 4 && match_ci(t, t + n, "true")) return 1;
    return -1;
}

void dpi_from_manifest(void)
{
    PVOID base = GetModuleHandleW(NULL), entry, data;
    ULONG size;
    const ULONG_PTR path[3] = { 24, 1, 0 };     /* RT_MANIFEST, CREATEPROCESS_MANIFEST_RESOURCE_ID */
    if (!NT_SUCCESS(LdrFindResource_U(base, path, 3, &entry)) ||
        !NT_SUCCESS(LdrAccessResource(base, entry, &data, &size)) || size < 16) return;
    const char *p = data, *end = p + size, *te;
    int code = -1;
    const char *t = element_text(p + 1, end, "dpiawareness", &te);
    if (t) code = parse_awareness(t, te);
    if (code < 0 && (t = element_text(p + 1, end, "dpiaware", &te))) code = parse_aware(t, te);
    if (code >= 0) NtUserWbDpi(WB_DPI_SET_PROCESS, (ULONG_PTR)code, NULL);
}
