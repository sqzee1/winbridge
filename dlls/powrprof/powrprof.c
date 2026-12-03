/* powrprof.c - power information (phase 9a). The machine is a desktop on
 * AC power; processor speeds come from the ~MHz value the registry fills
 * from the host's /proc/cpuinfo.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#define WB_MINIDLL_MAIN
#include "wb/minidll.h"


enum {
    SystemPowerPolicyAc = 0, SystemPowerCapabilities = 4, SystemBatteryState = 5,
    ProcessorInformation = 11, SystemPowerInformation = 12, SystemExecutionState = 16,
};

typedef struct {
    ULONG Number, MaxMhz, CurrentMhz, MhzLimit, MaxIdleState, CurrentIdleState;
} PROCESSOR_POWER_INFORMATION;

typedef struct {
    BOOLEAN AcOnLine, BatteryPresent, Charging, Discharging, Spare1[4];
    ULONG   MaxCapacity, RemainingCapacity;
    LONG    Rate;
    ULONG   EstimatedTime, DefaultAlert1, DefaultAlert2;
} SYSTEM_BATTERY_STATE;

typedef struct {
    ULONG MaxIdlenessAllowed, Idleness, TimeRemaining;
    BYTE  CoolingMode;
} SYSTEM_POWER_INFORMATION;

typedef struct {
    WORD  wProcessorArchitecture, wReserved;
    DWORD dwPageSize;
    LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
    ULONG_PTR dwActiveProcessorMask;
    DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
    WORD  wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO;

IMPORT void GetSystemInfo(SYSTEM_INFO *);
IMPORT LONG RegGetValueW(HANDLE, LPCWSTR, LPCWSTR, DWORD, DWORD *, void *, DWORD *);

#define HKEY_LOCAL_MACHINE ((HANDLE)(ULONG_PTR)0x80000002)
#define RRF_RT_REG_DWORD   0x00000010

static ULONG cpu_mhz(void)
{
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, u"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", u"~MHz",
                     RRF_RT_REG_DWORD, NULL, &v, &n) || !v)
        v = 3000;
    return v;
}

EXPORT LONG CallNtPowerInformation(int level, void *in, ULONG in_len, void *out, ULONG out_len)
{
    (void)in; (void)in_len;
    switch (level) {
    case ProcessorInformation: {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        ULONG need = si.dwNumberOfProcessors * (ULONG)sizeof(PROCESSOR_POWER_INFORMATION);
        if (!out) return (LONG)STATUS_INVALID_PARAMETER;
        if (out_len < need) return (LONG)STATUS_BUFFER_TOO_SMALL;
        PROCESSOR_POWER_INFORMATION *p = out;
        ULONG mhz = cpu_mhz();
        for (DWORD i = 0; i < si.dwNumberOfProcessors; i++) {
            p[i].Number = i;
            p[i].MaxMhz = p[i].CurrentMhz = p[i].MhzLimit = mhz;
            p[i].MaxIdleState = 0;
            p[i].CurrentIdleState = 0;
        }
        return STATUS_SUCCESS;
    }
    case SystemBatteryState: {
        if (!out) return (LONG)STATUS_INVALID_PARAMETER;
        if (out_len < sizeof(SYSTEM_BATTERY_STATE)) return (LONG)STATUS_BUFFER_TOO_SMALL;
        SYSTEM_BATTERY_STATE *b = out;
        memset(b, 0, sizeof *b);
        b->AcOnLine = 1;
        b->EstimatedTime = (ULONG)-1;
        return STATUS_SUCCESS;
    }
    case SystemPowerInformation: {
        if (!out) return (LONG)STATUS_INVALID_PARAMETER;
        if (out_len < sizeof(SYSTEM_POWER_INFORMATION)) return (LONG)STATUS_BUFFER_TOO_SMALL;
        memset(out, 0, sizeof(SYSTEM_POWER_INFORMATION));
        return STATUS_SUCCESS;
    }
    case SystemExecutionState: {
        if (!out) return (LONG)STATUS_INVALID_PARAMETER;
        if (out_len < sizeof(ULONG)) return (LONG)STATUS_BUFFER_TOO_SMALL;
        *(ULONG *)out = 0;
        return STATUS_SUCCESS;
    }
    default:
        return (LONG)STATUS_NOT_IMPLEMENTED;
    }
}

/* suspend/resume never happens: registration succeeds, nothing is delivered */
EXPORT DWORD PowerRegisterSuspendResumeNotification(DWORD flags, HANDLE recipient, HANDLE *reg)
{
    (void)flags; (void)recipient;
    if (reg) *reg = (HANDLE)1;
    return 0;
}
EXPORT DWORD PowerUnregisterSuspendResumeNotification(HANDLE reg) { (void)reg; return 0; }
