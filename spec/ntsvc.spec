# ntsvc.spec - NT system services exposed through the WinBridge gate.
#
# Single source of truth. tools/gen_ntsvc.py generates from this file:
#   - ntdll PE stubs        (mov r10,rcx; mov eax,<id>; jmp [__wb_gate])
#   - ntdll export .def     (Nt* and Zw* aliases)
#   - host service table    (id -> name, arg count, unpacking wrapper)
#   - PE-side prototypes    (wbntapi.h, used by tests and later DLLs)
#
# Format:   <id>  <impl|stub>  <Name>(<type name>, ...)
#   id     stable forever: never renumber, only append (ABI between ntdll and host)
#   impl   host provides  NTSTATUS wb_<Name>(...)  with exactly these parameters
#   stub   generated host side returns STATUS_NOT_IMPLEMENTED and is counted
# Types must come from include/wb/nttypes.h.

0   impl  NtClose(HANDLE Handle)
1   impl  NtWriteFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG Key)
2   impl  NtReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG Key)
3   impl  NtCreateEvent(PHANDLE EventHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, EVENT_TYPE EventType, BOOLEAN InitialState)
4   impl  NtSetEvent(HANDLE EventHandle, PLONG PreviousState)
5   impl  NtResetEvent(HANDLE EventHandle, PLONG PreviousState)
6   impl  NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
7   impl  NtWaitForMultipleObjects(ULONG Count, PHANDLE Handles, WAIT_TYPE WaitType, BOOLEAN Alertable, PLARGE_INTEGER Timeout)
8   impl  NtCreateThreadEx(PHANDLE ThreadHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, HANDLE ProcessHandle, PVOID StartRoutine, PVOID Argument, ULONG CreateFlags, SIZE_T ZeroBits, SIZE_T StackSize, SIZE_T MaximumStackSize, PVOID AttributeList)
9   impl  NtTerminateThread(HANDLE ThreadHandle, NTSTATUS ExitStatus)
10  impl  NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus)
11  impl  NtAllocateVirtualMemory(HANDLE ProcessHandle, PPVOID BaseAddress, SIZE_T ZeroBits, PSIZE_T RegionSize, ULONG AllocationType, ULONG Protect)
12  impl  NtFreeVirtualMemory(HANDLE ProcessHandle, PPVOID BaseAddress, PSIZE_T RegionSize, ULONG FreeType)
13  impl  NtProtectVirtualMemory(HANDLE ProcessHandle, PPVOID BaseAddress, PSIZE_T RegionSize, ULONG NewProtect, PULONG OldProtect)
14  impl  NtQueryVirtualMemory(HANDLE ProcessHandle, PVOID BaseAddress, ULONG MemoryInformationClass, PVOID MemoryInformation, SIZE_T MemoryInformationLength, PSIZE_T ReturnLength)
15  impl  NtDelayExecution(BOOLEAN Alertable, PLARGE_INTEGER DelayInterval)
16  impl  NtYieldExecution()
17  impl  NtQueryPerformanceCounter(PLARGE_INTEGER PerformanceCounter, PLARGE_INTEGER PerformanceFrequency)
18  impl  NtResumeThread(HANDLE ThreadHandle, PULONG PreviousSuspendCount)
19  impl  NtCreateMutant(PHANDLE MutantHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN InitialOwner)
20  impl  NtReleaseMutant(HANDLE MutantHandle, PLONG PreviousCount)
21  impl  NtCreateSemaphore(PHANDLE SemaphoreHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, LONG InitialCount, LONG MaximumCount)
22  impl  NtReleaseSemaphore(HANDLE SemaphoreHandle, LONG ReleaseCount, PLONG PreviousCount)
23  impl  NtCreateFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength)
24  impl  NtOpenFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions)
25  impl  NtCreateSection(PHANDLE SectionHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PLARGE_INTEGER MaximumSize, ULONG SectionPageProtection, ULONG AllocationAttributes, HANDLE FileHandle)
26  impl  NtMapViewOfSection(HANDLE SectionHandle, HANDLE ProcessHandle, PPVOID BaseAddress, ULONG_PTR ZeroBits, SIZE_T CommitSize, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize, ULONG InheritDisposition, ULONG AllocationType, ULONG Win32Protect)
27  impl  NtUnmapViewOfSection(HANDLE ProcessHandle, PVOID BaseAddress)
28  impl  NtQueryInformationThread(HANDLE ThreadHandle, ULONG ThreadInformationClass, PVOID ThreadInformation, ULONG ThreadInformationLength, PULONG ReturnLength)
