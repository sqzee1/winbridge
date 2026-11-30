/* sysinfo.c - NtQuerySystemInformation classes beyond SystemBasicInformation
 * (phase 9a), all read from the host:
 *
 *   SystemProcessInformation (5)              this process and its threads;
 *                                             other processes are not visible
 *   SystemProcessorPerformanceInformation (8) per-CPU times from /proc/stat
 *   SystemLogicalProcessorInformation (73)    cores, caches, packages and the
 *                                             NUMA node from /sys/devices/system/cpu
 *   SystemWbMemoryInformation (private)       physical memory and commit for
 *                                             GlobalMemoryStatusEx, from /proc/meminfo
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define _GNU_SOURCE
#include "wbcore.h"
#include "teb.h"
#include "wb/fileinfo.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_CPUS 64
#define TICKS_100NS(t) ((int64_t)(t) * (10000000 / sysconf(_SC_CLK_TCK)))

static int read_line(const char *path, char *buf, size_t n)
{
    FILE *f = fopen(path, "re");
    if (!f) return 0;
    int ok = fgets(buf, (int)n, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\n")] = 0;
    return ok;
}

/* "0-3,8,10-11" -> bit mask (CPUs 0..63) */
static uint64_t parse_cpu_list(const char *s)
{
    uint64_t m = 0;
    while (*s) {
        char *end;
        long a = strtol(s, &end, 10), b = a;
        if (end == s) break;
        if (*end == '-') b = strtol(end + 1, &end, 10);
        for (long i = a; i <= b && i < MAX_CPUS; i++) if (i >= 0) m |= 1ULL << i;
        s = *end == ',' ? end + 1 : end;
    }
    return m;
}

/* ---------------- SystemLogicalProcessorInformation ---------------- */

typedef struct {
    uint64_t ProcessorMask;
    int32_t  Relationship;      /* 0 core, 1 NUMA node, 2 cache, 3 package */
    int32_t  pad;
    union {
        struct { uint8_t Flags; } ProcessorCore;
        struct { uint32_t NodeNumber; } NumaNode;
        struct { uint8_t Level, Associativity; uint16_t LineSize; uint32_t Size; int32_t Type; } Cache;
        uint64_t Reserved[2];
    } u;
} SLPI;
_Static_assert(sizeof(SLPI) == 32, "SYSTEM_LOGICAL_PROCESSOR_INFORMATION");

static int add_unique(SLPI *v, int n, int cap, const SLPI *e)
{
    for (int i = 0; i < n; i++)
        if (v[i].Relationship == e->Relationship && v[i].ProcessorMask == e->ProcessorMask &&
            (e->Relationship != 2 || (v[i].u.Cache.Level == e->u.Cache.Level && v[i].u.Cache.Type == e->u.Cache.Type)))
            return n;
    if (n < cap) v[n++] = *e;
    return n;
}

static int logical_processors(SLPI *v, int cap)
{
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (cpus > MAX_CPUS) cpus = MAX_CPUS;
    uint64_t all = cpus >= 64 ? ~0ULL : ((1ULL << cpus) - 1);
    int n = 0;
    char path[160], buf[256];
    SLPI e;

    for (long c = 0; c < cpus; c++) {                          /* cores, with their private caches */
        memset(&e, 0, sizeof e);
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/thread_siblings_list", c);
        e.ProcessorMask = read_line(path, buf, sizeof buf) ? parse_cpu_list(buf) & all : 1ULL << c;
        if (!e.ProcessorMask) e.ProcessorMask = 1ULL << c;
        e.Relationship = 0;
        e.u.ProcessorCore.Flags = (e.ProcessorMask & (e.ProcessorMask - 1)) ? 1 : 0;   /* SMT */
        n = add_unique(v, n, cap, &e);

        for (int k = 0; k < 8; k++) {
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/level", c, k);
            if (!read_line(path, buf, sizeof buf)) break;
            memset(&e, 0, sizeof e);
            e.Relationship = 2;
            e.u.Cache.Level = (uint8_t)atoi(buf);
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/type", c, k);
            if (read_line(path, buf, sizeof buf))
                e.u.Cache.Type = !strcmp(buf, "Instruction") ? 1 : !strcmp(buf, "Data") ? 2 : 0;
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/size", c, k);
            if (read_line(path, buf, sizeof buf)) {
                char *end;
                unsigned long sz = strtoul(buf, &end, 10);
                if (*end == 'K') sz <<= 10; else if (*end == 'M') sz <<= 20;
                e.u.Cache.Size = (uint32_t)sz;
            }
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/ways_of_associativity", c, k);
            if (read_line(path, buf, sizeof buf)) e.u.Cache.Associativity = (uint8_t)atoi(buf);
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/coherency_line_size", c, k);
            e.u.Cache.LineSize = read_line(path, buf, sizeof buf) ? (uint16_t)atoi(buf) : 64;
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/cache/index%d/shared_cpu_list", c, k);
            e.ProcessorMask = read_line(path, buf, sizeof buf) ? parse_cpu_list(buf) & all : 1ULL << c;
            if (!e.ProcessorMask) e.ProcessorMask = 1ULL << c;
            n = add_unique(v, n, cap, &e);
        }
    }
    for (long c = 0; c < cpus; c++) {                          /* packages */
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/physical_package_id", c);
        int pkg = read_line(path, buf, sizeof buf) ? atoi(buf) : 0;
        uint64_t m = 0;
        for (long d = 0; d < cpus; d++) {
            snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%ld/topology/physical_package_id", d);
            int p2 = read_line(path, buf, sizeof buf) ? atoi(buf) : 0;
            if (p2 == pkg) m |= 1ULL << d;
        }
        memset(&e, 0, sizeof e);
        e.Relationship = 3;
        e.ProcessorMask = m;
        n = add_unique(v, n, cap, &e);
    }
    memset(&e, 0, sizeof e);                                    /* one NUMA node */
    e.Relationship = 1;
    e.ProcessorMask = all;
    n = add_unique(v, n, cap, &e);
    return n;
}

/* ---------------- SystemProcessorPerformanceInformation ---------------- */

typedef struct {
    int64_t IdleTime, KernelTime, UserTime, DpcTime, InterruptTime;
    uint32_t InterruptCount, pad;
} SPPI;
_Static_assert(sizeof(SPPI) == 48, "SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION");

static int processor_times(SPPI *v, int cap)
{
    FILE *f = fopen("/proc/stat", "re");
    if (!f) return 0;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f) && n < cap) {
        if (strncmp(line, "cpu", 3) || line[3] < '0' || line[3] > '9') continue;
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0;
        sscanf(line + 3, "%*d %llu %llu %llu %llu %llu %llu %llu", &user, &nice, &sys, &idle, &iowait, &irq, &softirq);
        SPPI *p = &v[n++];
        memset(p, 0, sizeof *p);
        p->IdleTime = TICKS_100NS(idle + iowait);
        p->KernelTime = TICKS_100NS(sys + irq + softirq + idle + iowait);   /* Windows counts idle as kernel */
        p->UserTime = TICKS_100NS(user + nice);
        p->DpcTime = TICKS_100NS(softirq);
        p->InterruptTime = TICKS_100NS(irq);
    }
    fclose(f);
    return n;
}

/* ---------------- SystemProcessInformation (this process) ---------------- */

typedef struct {
    int64_t KernelTime, UserTime, CreateTime;
    uint32_t WaitTime, pad0;
    void *StartAddress;
    CLIENT_ID ClientId;
    int32_t Priority, BasePriority;
    uint32_t ContextSwitches, ThreadState, WaitReason, pad1;
} STI;
_Static_assert(sizeof(STI) == 0x50, "SYSTEM_THREAD_INFORMATION");

typedef struct {
    uint32_t NextEntryOffset, NumberOfThreads;
    int64_t  WorkingSetPrivateSize;
    uint32_t HardFaultCount, NumberOfThreadsHighWatermark;
    uint64_t CycleTime;
    int64_t  CreateTime, UserTime, KernelTime;
    UNICODE_STRING ImageName;
    int32_t  BasePriority, pad0;
    HANDLE   UniqueProcessId, InheritedFromUniqueProcessId;
    uint32_t HandleCount, SessionId;
    uint64_t UniqueProcessKey, PeakVirtualSize, VirtualSize;
    uint32_t PageFaultCount, pad1;
    uint64_t PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage;
    uint64_t QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivatePageCount;
    int64_t  ReadOperationCount, WriteOperationCount, OtherOperationCount;
    int64_t  ReadTransferCount, WriteTransferCount, OtherTransferCount;
} SPI;
_Static_assert(sizeof(SPI) == 0x100, "SYSTEM_PROCESS_INFORMATION");

#define MAX_LISTED_THREADS 1024
struct tcollect { STI *v; int n; };

static void collect_thread(wb_object *t, void *ctx)
{
    struct tcollect *c = ctx;
    if (c->n >= MAX_LISTED_THREADS || t->u.thread.remote) return;
    STI *s = &c->v[c->n++];
    memset(s, 0, sizeof *s);
    s->StartAddress = t->u.thread.start;
    s->ClientId.UniqueProcess = (HANDLE)(uintptr_t)getpid();
    s->ClientId.UniqueThread = (HANDLE)(uintptr_t)t->u.thread.tid;
    s->Priority = s->BasePriority = 8;
    s->ThreadState = 5;                       /* Waiting: the usual answer for a thread not on this CPU */
}

static NTSTATUS process_info(PVOID buf, ULONG len, PULONG ret)
{
    STI *threads = calloc(MAX_LISTED_THREADS, sizeof *threads);
    if (!threads) return STATUS_NO_MEMORY;
    struct tcollect c = { threads, 0 };
    pthread_mutex_lock(&wb_disp_lock);
    wb_thread_enum_locked(collect_thread, &c);
    pthread_mutex_unlock(&wb_disp_lock);

    /* image name: the base name of the PEB's ImagePathName */
    const WCHAR *path = NULL;
    USHORT plen = 0;
    uint8_t *teb = wb_teb();
    uint8_t *peb = teb ? *(uint8_t **)(teb + TEB_PEB) : NULL;
    uint8_t *params = peb ? *(uint8_t **)(peb + PEB_PROCESS_PARAMETERS) : NULL;
    if (params) {
        UNICODE_STRING *u = (UNICODE_STRING *)(params + PARAMS_IMAGE_PATH_NAME);
        path = u->Buffer;
        plen = u->Length / 2;
    }
    const WCHAR *name = path;
    for (USHORT i = 0; i < plen; i++) if (path[i] == '\\' || path[i] == '/') name = path + i + 1;
    USHORT nlen = path ? (USHORT)(plen - (name - path)) : 0;

    ULONG need = sizeof(SPI) + (ULONG)c.n * sizeof(STI) + (nlen + 1) * 2;
    if (ret) *ret = need;
    if (len < need) { free(threads); return STATUS_INFO_LENGTH_MISMATCH; }
    if (!buf) { free(threads); return STATUS_ACCESS_VIOLATION; }

    SPI *p = buf;
    memset(p, 0, sizeof *p);
    p->NextEntryOffset = 0;
    p->NumberOfThreads = (uint32_t)c.n;
    p->BasePriority = 8;
    p->UniqueProcessId = (HANDLE)(uintptr_t)getpid();
    p->InheritedFromUniqueProcessId = (HANDLE)(uintptr_t)getppid();
    p->SessionId = 1;
    p->HandleCount = 0;
    int64_t times[4] = { 0 };
    if (NT_SUCCESS(wb_stat_times("/proc/self/stat", times))) {
        p->CreateTime = times[0];
        p->KernelTime = times[2];
        p->UserTime = times[3];
    }
    FILE *f = fopen("/proc/self/statm", "re");
    if (f) {
        unsigned long long size = 0, rss = 0;
        if (fscanf(f, "%llu %llu", &size, &rss) == 2) {
            long pg = sysconf(_SC_PAGESIZE);
            p->VirtualSize = p->PeakVirtualSize = size * (uint64_t)pg;
            p->WorkingSetSize = p->PeakWorkingSetSize = rss * (uint64_t)pg;
            p->PagefileUsage = p->PeakPagefileUsage = p->PrivatePageCount = rss * (uint64_t)pg;
        }
        fclose(f);
    }
    memcpy(p + 1, threads, (size_t)c.n * sizeof(STI));
    WCHAR *img = (WCHAR *)((uint8_t *)(p + 1) + (size_t)c.n * sizeof(STI));
    if (nlen) memcpy(img, name, nlen * 2u);
    img[nlen] = 0;
    p->ImageName.Length = (USHORT)(nlen * 2);
    p->ImageName.MaximumLength = (USHORT)(nlen * 2 + 2);
    p->ImageName.Buffer = img;
    free(threads);
    return STATUS_SUCCESS;
}

/* ---------------- memory (private class) ---------------- */

static NTSTATUS memory_info(PVOID buf, ULONG len, PULONG ret)
{
    if (ret) *ret = sizeof(WB_MEMORY_INFORMATION);
    if (len < sizeof(WB_MEMORY_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!buf) return STATUS_ACCESS_VIOLATION;
    unsigned long long total = 0, avail = 0, swap_total = 0, swap_free = 0, v;
    char line[256], key[64];
    FILE *f = fopen("/proc/meminfo", "re");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "%63[^:]: %llu", key, &v) != 2) continue;
            if (!strcmp(key, "MemTotal")) total = v * 1024;
            else if (!strcmp(key, "MemAvailable")) avail = v * 1024;
            else if (!strcmp(key, "SwapTotal")) swap_total = v * 1024;
            else if (!strcmp(key, "SwapFree")) swap_free = v * 1024;
        }
        fclose(f);
    }
    if (!total) total = (unsigned long long)sysconf(_SC_PHYS_PAGES) * (unsigned long long)sysconf(_SC_PAGESIZE);
    if (!avail) avail = (unsigned long long)sysconf(_SC_AVPHYS_PAGES) * (unsigned long long)sysconf(_SC_PAGESIZE);
    WB_MEMORY_INFORMATION *m = buf;
    m->TotalPhys = total;
    m->AvailPhys = avail;
    m->TotalCommit = total + swap_total;
    m->AvailCommit = avail + swap_free;
    return STATUS_SUCCESS;
}

NTSTATUS wb_sysinfo_query(ULONG cls, PVOID buf, ULONG len, PULONG ret)
{
    switch (cls) {
    case 5:
        return process_info(buf, len, ret);
    case 8: {
        SPPI v[MAX_CPUS];
        int n = processor_times(v, MAX_CPUS);
        ULONG need = (ULONG)n * sizeof(SPPI);
        if (ret) *ret = need;
        if (len < need || (len % sizeof(SPPI))) return STATUS_INFO_LENGTH_MISMATCH;
        if (!buf) return STATUS_ACCESS_VIOLATION;
        memcpy(buf, v, need);
        return STATUS_SUCCESS;
    }
    case 73: {
        SLPI *v = calloc(512, sizeof *v);
        if (!v) return STATUS_NO_MEMORY;
        int n = logical_processors(v, 512);
        ULONG need = (ULONG)n * sizeof(SLPI);
        if (ret) *ret = need;
        NTSTATUS st = STATUS_SUCCESS;
        if (len < need) st = STATUS_INFO_LENGTH_MISMATCH;
        else if (!buf) st = STATUS_ACCESS_VIOLATION;
        else memcpy(buf, v, need);
        free(v);
        return st;
    }
    case SystemWbMemoryInformation:
        return memory_info(buf, len, ret);
    default:
        return STATUS_NOT_IMPLEMENTED;
    }
}
