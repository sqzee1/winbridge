/* time.c - system time, local time, FILETIME/SYSTEMTIME conversions,
 * system information. Clocks come from KUSER_SHARED_DATA like on Windows.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "k32.h"

static const volatile uint8_t *kusd(void) { return (const volatile uint8_t *)(uintptr_t)KUSER_SHARED_DATA_ADDR; }

/* KSYSTEM_TIME read protocol: High1Time, LowPart, High2Time until equal */
static int64_t read_ksystem_time(unsigned off)
{
    const volatile uint32_t *k = (const volatile uint32_t *)(kusd() + off);
    for (;;) {
        uint32_t hi1 = k[1];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t lo = k[0];
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (hi1 == k[2]) return (int64_t)(((uint64_t)hi1 << 32) | lo);
    }
}

static int64_t bias_100ns(void) { return read_ksystem_time(KUSD_TIME_ZONE_BIAS); }

K32 void GetSystemTimeAsFileTime(LPFILETIME ft)
{
    LARGE_INTEGER t;
    t.QuadPart = read_ksystem_time(KUSD_SYSTEM_TIME);
    *ft = k32_ft(t);
}

K32 void GetSystemTimePreciseAsFileTime(LPFILETIME ft)
{
    LARGE_INTEGER t;
    NtQuerySystemTime(&t);
    *ft = k32_ft(t);
}

/* ---- civil date <-> days (proleptic Gregorian, H. Hinnant's algorithm) ---- */

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;     /* days since 1970-01-01 */
}

static void civil_from_days(int64_t z, int64_t *y, unsigned *m, unsigned *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int64_t)yoe + era * 400 + (*m <= 2);
}

#define DAYS_1601_TO_1970 134774LL

K32 BOOL FileTimeToSystemTime(const FILETIME *ft, LPSYSTEMTIME st)
{
    int64_t t = k32_ft64(ft);
    if (t < 0) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    int64_t ms_total = t / 10000;
    int64_t days = ms_total / 86400000 - DAYS_1601_TO_1970;
    int64_t ms = ms_total % 86400000;
    int64_t y;
    unsigned m, d;
    civil_from_days(days, &y, &m, &d);
    st->wYear = (WORD)y; st->wMonth = (WORD)m; st->wDay = (WORD)d;
    st->wDayOfWeek = (WORD)((days % 7 + 11) % 7);   /* 1970-01-01 was a Thursday (4) */
    st->wHour = (WORD)(ms / 3600000);
    st->wMinute = (WORD)(ms / 60000 % 60);
    st->wSecond = (WORD)(ms / 1000 % 60);
    st->wMilliseconds = (WORD)(ms % 1000);
    return TRUE;
}

K32 BOOL SystemTimeToFileTime(const SYSTEMTIME *st, LPFILETIME ft)
{
    if (st->wMonth < 1 || st->wMonth > 12 || st->wDay < 1 || st->wDay > 31 || st->wHour > 23 ||
        st->wMinute > 59 || st->wSecond > 59 || st->wMilliseconds > 999 || st->wYear < 1601) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    int64_t days = days_from_civil(st->wYear, st->wMonth, st->wDay) + DAYS_1601_TO_1970;
    LARGE_INTEGER t;
    t.QuadPart = ((days * 86400 + st->wHour * 3600 + st->wMinute * 60 + st->wSecond) * 1000 + st->wMilliseconds) * 10000;
    *ft = k32_ft(t);
    return TRUE;
}

K32 void GetSystemTime(LPSYSTEMTIME st)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    FileTimeToSystemTime(&ft, st);
}

K32 BOOL FileTimeToLocalFileTime(const FILETIME *in, LPFILETIME out)
{
    LARGE_INTEGER t;
    t.QuadPart = k32_ft64(in) - bias_100ns();
    *out = k32_ft(t);
    return TRUE;
}

K32 BOOL LocalFileTimeToFileTime(const FILETIME *in, LPFILETIME out)
{
    LARGE_INTEGER t;
    t.QuadPart = k32_ft64(in) + bias_100ns();
    *out = k32_ft(t);
    return TRUE;
}

K32 void GetLocalTime(LPSYSTEMTIME st)
{
    FILETIME ft, lt;
    GetSystemTimeAsFileTime(&ft);
    FileTimeToLocalFileTime(&ft, &lt);
    FileTimeToSystemTime(&lt, st);
}

K32 LONG CompareFileTime(const FILETIME *a, const FILETIME *b)
{
    int64_t x = k32_ft64(a), y = k32_ft64(b);
    return x < y ? -1 : x > y;
}

typedef struct {
    LONG       Bias;
    WCHAR      StandardName[32];
    SYSTEMTIME StandardDate;
    LONG       StandardBias;
    WCHAR      DaylightName[32];
    SYSTEMTIME DaylightDate;
    LONG       DaylightBias;
} TIME_ZONE_INFORMATION;

/* The current offset only (no DST rules yet): TIME_ZONE_ID_UNKNOWN */
K32 DWORD GetTimeZoneInformation(TIME_ZONE_INFORMATION *tz)
{
    memset(tz, 0, sizeof *tz);
    tz->Bias = (LONG)(bias_100ns() / 600000000LL);
    static const WCHAR name[] = u"WinBridge Local Time";
    memcpy(tz->StandardName, name, sizeof name);
    memcpy(tz->DaylightName, name, sizeof name);
    return 0;
}

/* ---------------- system information ---------------- */

typedef struct {
    WORD   wProcessorArchitecture, wReserved;
    DWORD  dwPageSize;
    LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
    ULONG_PTR dwActiveProcessorMask;
    DWORD  dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
    WORD   wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO;

K32 void GetSystemInfo(SYSTEM_INFO *si)
{
    SYSTEM_BASIC_INFORMATION b;
    memset(si, 0, sizeof *si);
    if (!NT_SUCCESS(NtQuerySystemInformation(SystemBasicInformation, &b, sizeof b, NULL))) return;
    si->wProcessorArchitecture = 9;                   /* PROCESSOR_ARCHITECTURE_AMD64 */
    si->dwPageSize = b.PageSize;
    si->lpMinimumApplicationAddress = (LPVOID)b.MinimumUserModeAddress;
    si->lpMaximumApplicationAddress = (LPVOID)b.MaximumUserModeAddress;
    si->dwActiveProcessorMask = b.ActiveProcessorsAffinityMask;
    si->dwNumberOfProcessors = b.NumberOfProcessors;
    si->dwProcessorType = 8664;                       /* PROCESSOR_AMD_X8664 */
    si->dwAllocationGranularity = b.AllocationGranularity;
    si->wProcessorLevel = 6;
    si->wProcessorRevision = 0;
}

K32 void GetNativeSystemInfo(SYSTEM_INFO *si) { GetSystemInfo(si); }

K32 BOOL IsWow64Process(HANDLE process, LPBOOL wow64)
{
    (void)process;
    *wow64 = FALSE;                                   /* 64-bit only */
    return TRUE;
}

typedef struct {
    TIME_ZONE_INFORMATION tz;
    WCHAR   TimeZoneKeyName[128];
    BOOLEAN DynamicDaylightTimeDisabled;
} DYNAMIC_TIME_ZONE_INFORMATION;

K32 DWORD GetDynamicTimeZoneInformation(DYNAMIC_TIME_ZONE_INFORMATION *d)
{
    memset(d, 0, sizeof *d);
    DWORD r = GetTimeZoneInformation(&d->tz);
    memcpy(d->TimeZoneKeyName, d->tz.StandardName, sizeof d->tz.StandardName);
    d->DynamicDaylightTimeDisabled = TRUE;
    return r;
}
