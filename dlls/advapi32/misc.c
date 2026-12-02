/* misc.c - GetUserName, the DLL entry and the C runtime bits advapi32
 * needs. Security/crypto APIs come later, driven by real programs.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "wb/ntdllapi.h"
#include "wb/wintypes.h"

#define ADV __attribute__((used))

__declspec(dllimport) DWORD GetEnvironmentVariableW(LPCWSTR, LPWSTR, DWORD);
__declspec(dllimport) void  SetLastError(DWORD);
__declspec(dllimport) DWORD GetCurrentProcessId(void);
__declspec(dllimport) HANDLE GetProcessHeap(void);

typedef struct { DWORD LowPart; LONG HighPart; } LUID;

void *memcpy(void *d, const void *s, size_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
size_t wcslen(const WCHAR *s) { size_t n = 0; while (s[n]) n++; return n; }

ADV BOOL GetUserNameW(LPWSTR buf, LPDWORD size)
{
    WCHAR tmp[256];
    DWORD n = GetEnvironmentVariableW(u"USERNAME", tmp, 256);
    if (!n || n >= 256) { memcpy(tmp, u"user", 10); n = 4; }
    if (*size < n + 1) { *size = n + 1; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(buf, tmp, (n + 1) * 2);
    *size = n + 1;                                     /* includes the terminator, as on Windows */
    return TRUE;
}

ADV BOOL GetUserNameA(LPSTR buf, LPDWORD size)
{
    WCHAR w[256];
    DWORD n = 256;
    if (!GetUserNameW(w, &n)) return FALSE;
    ULONG bytes = 0;
    RtlUnicodeToUTF8N(NULL, 0, &bytes, w, n * 2);      /* n counts the NUL */
    if (*size < bytes) { *size = bytes; SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    RtlUnicodeToUTF8N(buf, *size, &bytes, w, n * 2);
    *size = bytes;
    return TRUE;
}

int __stdcall DllMainCRTStartup(void *module, DWORD reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}

/* LUIDs (D3D adapters, tokens): unique in the machine while the process
 * lives; the process id keeps two processes apart */
ADV BOOL AllocateLocallyUniqueId(LUID *luid)
{
    static DWORD next = 0x1000;
    if (!luid) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    luid->LowPart = __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
    luid->HighPart = (LONG)GetCurrentProcessId();
    return TRUE;
}

/* ---------------- event log ----------------
 * There is no event log service: sources open and reports are accepted and
 * dropped (WB_DEBUG shows nothing either; they are diagnostics for admins). */

#define EVENTLOG_MAGIC 0x45764C67u

ADV HANDLE RegisterEventSourceW(LPCWSTR server, LPCWSTR source)
{
    (void)source;
    if (server && server[0]) { SetLastError(53); return NULL; }   /* ERROR_BAD_NETPATH */
    DWORD *h = RtlAllocateHeap(GetProcessHeap(), 0, sizeof(DWORD));
    if (!h) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    *h = EVENTLOG_MAGIC;
    return h;
}

ADV HANDLE RegisterEventSourceA(LPCSTR server, LPCSTR source)
{
    (void)source;
    if (server && server[0]) { SetLastError(53); return NULL; }
    return RegisterEventSourceW(NULL, NULL);
}

static BOOL eventlog_ok(HANDLE h)
{
    if (!h || *(DWORD *)h != EVENTLOG_MAGIC) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    return TRUE;
}

ADV BOOL DeregisterEventSource(HANDLE h)
{
    if (!eventlog_ok(h)) return FALSE;
    *(DWORD *)h = 0;
    RtlFreeHeap(GetProcessHeap(), 0, h);
    return TRUE;
}

ADV BOOL ReportEventW(HANDLE h, WORD type, WORD category, DWORD id, PVOID sid, WORD nstrings, DWORD size,
                      LPCWSTR *strings, LPVOID data)
{
    (void)type; (void)category; (void)id; (void)sid; (void)nstrings; (void)size; (void)strings; (void)data;
    return eventlog_ok(h);
}

ADV BOOL ReportEventA(HANDLE h, WORD type, WORD category, DWORD id, PVOID sid, WORD nstrings, DWORD size,
                      LPCSTR *strings, LPVOID data)
{
    (void)type; (void)category; (void)id; (void)sid; (void)nstrings; (void)size; (void)strings; (void)data;
    return eventlog_ok(h);
}

/* ---- ETW providers: registration works, nobody ever listens ---- */

typedef uint64_t REGHANDLE;

ADV ULONG EventRegister(const void *guid, void *cb, void *ctx, REGHANDLE *h)
{
    (void)guid; (void)cb; (void)ctx;
    static uint64_t next = 1;
    *h = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    return 0;
}

ADV ULONG   EventUnregister(REGHANDLE h) { (void)h; return 0; }
ADV BOOLEAN EventEnabled(REGHANDLE h, const void *desc) { (void)h; (void)desc; return 0; }
ADV BOOLEAN EventProviderEnabled(REGHANDLE h, uint8_t level, ULONGLONG kw) { (void)h; (void)level; (void)kw; return 0; }
ADV ULONG   EventWrite(REGHANDLE h, const void *desc, ULONG n, void *data) { (void)h; (void)desc; (void)n; (void)data; return 0; }
ADV ULONG   EventWriteTransfer(REGHANDLE h, const void *desc, const void *act, const void *rel, ULONG n, void *data)
{
    (void)h; (void)desc; (void)act; (void)rel; (void)n; (void)data;
    return 0;
}
ADV ULONG   EventSetInformation(REGHANDLE h, int cls, void *info, ULONG len) { (void)h; (void)cls; (void)info; (void)len; return 0; }
