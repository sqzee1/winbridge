/* kuser.c - KUSER_SHARED_DATA and system information services.
 *
 * Windows maps a read-only page at 0x7FFE0000 into every process; kernel32,
 * the CRT and many programs read time, tick count and OS version from it
 * directly. We map the same page and refresh the clocks from a host
 * thread every 15.6 ms (the classic Windows timer tick).
 *
 * Reported OS: Windows 10, build 19045 (22H2).
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "wb/fileinfo.h"

#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define WIN_MAJOR 10
#define WIN_MINOR 0
#define WIN_BUILD 19045

static uint8_t *kusd;
static struct timespec boot_mono;

/* KSYSTEM_TIME: LowPart, High1Time, High2Time. Readers loop until High1 == High2. */
static void put_ksystem_time(uint8_t *p, int64_t v)
{
    volatile uint32_t *k = (volatile uint32_t *)p;
    k[2] = (uint32_t)(v >> 32);         /* High2Time first */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    k[0] = (uint32_t)v;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    k[1] = (uint32_t)(v >> 32);         /* High1Time last */
}

static void update_clocks(void)
{
    struct timespec now, mono;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_MONOTONIC, &mono);
    LARGE_INTEGER sys;
    wb_unix_time_to_nt(&now, &sys);
    int64_t since_boot = (int64_t)(mono.tv_sec - boot_mono.tv_sec) * 10000000 + (mono.tv_nsec - boot_mono.tv_nsec) / 100;
    put_ksystem_time(kusd + KUSD_SYSTEM_TIME, sys.QuadPart);
    put_ksystem_time(kusd + KUSD_INTERRUPT_TIME, since_boot);
    /* TickCount * TickCountMultiplier >> 24 = milliseconds; multiplier 0x0FA00000 -> ticks of 1 ms * 15.625 / 1000 */
    put_ksystem_time(kusd + KUSD_TICK_COUNT, since_boot / 156250);   /* 15.625 ms ticks */
    *(volatile uint32_t *)(kusd + 0x0) = (uint32_t)(since_boot / 156250);  /* TickCountLowDeprecated */

    struct tm lt;
    time_t t = now.tv_sec;
    localtime_r(&t, &lt);
    put_ksystem_time(kusd + KUSD_TIME_ZONE_BIAS, -(int64_t)lt.tm_gmtoff * 10000000);
}

static void *updater(void *arg)
{
    (void)arg;
    struct timespec tick = { 0, 15625000 };
    for (;;) {
        nanosleep(&tick, NULL);
        mprotect(kusd, 0x1000, PROT_READ | PROT_WRITE);
        update_clocks();
        mprotect(kusd, 0x1000, PROT_READ);
    }
    return NULL;
}

int wb_kuser_init(void)
{
    void *p = mmap((void *)KUSER_SHARED_DATA_ADDR, 0x1000, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || p != (void *)KUSER_SHARED_DATA_ADDR) return -1;
    kusd = p;
    clock_gettime(CLOCK_MONOTONIC, &boot_mono);
    boot_mono.tv_sec -= 3600;                         /* pretend the machine booted an hour ago */

    *(uint32_t *)(kusd + KUSD_TICK_COUNT_MULT) = 0x0FA00000;   /* 15.625 << 24 */
    wb_utf8_to_utf16("C:\\windows", (WCHAR *)(kusd + KUSD_NT_SYSTEM_ROOT), 260);
    *(uint32_t *)(kusd + KUSD_NT_BUILD_NUMBER) = WIN_BUILD;
    *(uint32_t *)(kusd + KUSD_NT_PRODUCT_TYPE) = 1;           /* NtProductWinNt (workstation) */
    *(uint8_t  *)(kusd + KUSD_PRODUCT_TYPE_VALID) = 1;
    *(uint32_t *)(kusd + KUSD_NT_MAJOR_VERSION) = WIN_MAJOR;
    *(uint32_t *)(kusd + KUSD_NT_MINOR_VERSION) = WIN_MINOR;
    *(uint32_t *)(kusd + KUSD_ACTIVE_PROCESSORS) = (uint32_t)sysconf(_SC_NPROCESSORS_ONLN);
    update_clocks();
    mprotect(kusd, 0x1000, PROT_READ);

    pthread_t th;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 64 * 1024);
    int r = pthread_create(&th, &a, updater, NULL);
    pthread_attr_destroy(&a);
    return r ? -1 : 0;
}

NTSTATUS wb_NtQuerySystemTime(PLARGE_INTEGER SystemTime)
{
    if (!SystemTime) return STATUS_ACCESS_VIOLATION;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    wb_unix_time_to_nt(&now, SystemTime);
    return STATUS_SUCCESS;
}

NTSTATUS wb_NtQuerySystemInformation(ULONG SystemInformationClass, PVOID SystemInformation,
                                     ULONG SystemInformationLength, PULONG ReturnLength)
{
    if (SystemInformationClass != SystemBasicInformation)        /* sysinfo.c */
        return wb_sysinfo_query(SystemInformationClass, SystemInformation, SystemInformationLength, ReturnLength);
    if (SystemInformationLength < sizeof(SYSTEM_BASIC_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
    SYSTEM_BASIC_INFORMATION *b = SystemInformation;
    memset(b, 0, sizeof *b);
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    b->TimerResolution = 156250;
    b->PageSize = 0x1000;
    b->NumberOfPhysicalPages = (ULONG)(sysconf(_SC_PHYS_PAGES) > 0xFFFFFFFFL ? 0xFFFFFFFF : sysconf(_SC_PHYS_PAGES));
    b->LowestPhysicalPageNumber = 1;
    b->HighestPhysicalPageNumber = b->NumberOfPhysicalPages;
    b->AllocationGranularity = 0x10000;
    b->MinimumUserModeAddress = 0x10000;
    b->MaximumUserModeAddress = 0x00007FFFFFFEFFFFULL;
    b->ActiveProcessorsAffinityMask = cpus >= 64 ? ~0ULL : ((1ULL << cpus) - 1);
    b->NumberOfProcessors = (uint8_t)(cpus > 64 ? 64 : cpus);
    if (ReturnLength) *ReturnLength = sizeof *b;
    return STATUS_SUCCESS;
}
