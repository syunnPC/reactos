/*
 * PROJECT:     ReactOS Tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native thread creation and termination
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <intrin.h>
#define NTOS_MODE_USER
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>

C_ASSERT(sizeof(PS_ATTRIBUTE) == 4 * sizeof(ULONG_PTR));
C_ASSERT(sizeof(PS_ATTRIBUTE_LIST) == 5 * sizeof(ULONG_PTR));
C_ASSERT(PS_ATTRIBUTE_CLIENT_ID == 0x10003);
C_ASSERT(PS_ATTRIBUTE_TEB_ADDRESS == 0x10004);
C_ASSERT(PS_ATTRIBUTE_IMAGE_NAME == 0x20005);

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntthread_test failed at %u: %s\n", __LINE__, #Expression); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

#define RESULT ((NTSTATUS)0xC0012345)
static PTEB WorkerTeb;
static PVOID Stack;
static CLIENT_ID WorkerId;

static ULONG TlsIndex;
#ifdef _MSC_VER
#pragma section(".tls", long, read, write)
__declspec(allocate(".tls"))
#else
__attribute__((section(".tls")))
#endif
static ULONG TlsTemplate = 0x12345678;
static ULONG AttachCount, DetachCount;

static VOID NTAPI
TlsCallback(PVOID Module, ULONG Reason, PVOID Reserved)
{
    if (Reason == DLL_THREAD_ATTACH)
        ++AttachCount;
    if (Reason == DLL_THREAD_DETACH)
        ++DetachCount;
}

static PIMAGE_TLS_CALLBACK Callbacks[] = {TlsCallback, NULL};

#ifdef _MSC_VER
#pragma section(".rdata$T", long, read)
__declspec(allocate(".rdata$T"))
#else
__attribute__((section(".rdata$T")))
#endif
const IMAGE_TLS_DIRECTORY _tls_used = {
    (ULONG_PTR)&TlsTemplate, (ULONG_PTR)(&TlsTemplate + 1), (ULONG_PTR)&TlsIndex, (ULONG_PTR)Callbacks, 0, 0};

static PULONG
GetTlsValue(VOID)
{
    PVOID *Vector = NtCurrentTeb()->ThreadLocalStoragePointer;

    Check(Vector && Vector[TlsIndex]);
    return Vector[TlsIndex];
}

#ifdef _M_AMD64
static VOID
CheckEntryStack(ULONG_PTR EntrySp, PTEB Teb)
{
    /* RSP points to the return address, with four home slots above it. */
    Check((EntrySp & 15) == 8);
    Check(EntrySp <= (ULONG_PTR)Teb->NtTib.StackBase - 5 * sizeof(PVOID));
}
#endif

static NTSTATUS NTAPI
Worker(PVOID Argument)
{
    PTEB Teb = NtCurrentTeb();

#ifdef _M_AMD64
    CheckEntryStack((ULONG_PTR)_AddressOfReturnAddress(), Teb);
#endif
    Check(Argument == &WorkerId);
    Check(Teb->TlsSlots[0] == NULL);
    Check(*GetTlsValue() == TlsTemplate);
    *GetTlsValue() = 42;
    Teb->TlsSlots[0] = Argument;
    WorkerId = Teb->ClientId;
    WorkerTeb = Teb;
    Stack = Teb->DeallocationStack;
    return RESULT;
}

static VOID
CheckExit(HANDLE Thread)
{
    THREAD_BASIC_INFORMATION Info;
    MEMORY_BASIC_INFORMATION Memory;
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Thread, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), NULL)));
    Check(Info.ExitStatus == RESULT);
    Check(Info.ClientId.UniqueThread == WorkerId.UniqueThread);
    Check(WorkerId.UniqueProcess == NtCurrentTeb()->ClientId.UniqueProcess);
    Check(WorkerTeb && WorkerTeb != NtCurrentTeb());
    Check(Info.TebBaseAddress == NULL);
    Check(*GetTlsValue() == 7);
    Check(NtCurrentTeb()->TlsSlots[0] == &Stack);
    Check(NT_SUCCESS(
        NtQueryVirtualMemory(NtCurrentProcess(), Stack, MemoryBasicInformation, &Memory, sizeof(Memory), NULL)));
    Check(Memory.State == MEM_FREE);
    Check(NT_SUCCESS(NtClose(Thread)));
}

static VOID
TestInvalidParameters(VOID)
{
    PS_ATTRIBUTE_LIST List = {0};
    HANDLE Thread = NULL, Process;
    PVOID Inaccessible = NULL;
    SIZE_T RegionSize = PAGE_SIZE;
    CLIENT_ID Id;
    NTSTATUS Status;

    Check(
        NtCreateThreadEx(
            &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0x80000000, 0, 0, 0, NULL) ==
        STATUS_INVALID_PARAMETER);
    Check(!NT_SUCCESS(NtCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, (SIZE_T)-1, 0, NULL)));
    Status =
        NtCreateThreadEx((PHANDLE)-1, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, NULL);
    Check(Status == STATUS_ACCESS_VIOLATION);
    Status = NtCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0,
        (PPS_ATTRIBUTE_LIST)(ULONG_PTR)-PAGE_SIZE);
    Check(Status == STATUS_ACCESS_VIOLATION);

    Check(NT_SUCCESS(
        NtAllocateVirtualMemory(NtCurrentProcess(), &Inaccessible, 0, &RegionSize, MEM_RESERVE, PAGE_NOACCESS)));
    Status = NtCreateThreadEx(
        Inaccessible, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, NULL);
    Check(Status == STATUS_ACCESS_VIOLATION);
    Status = NtCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, Inaccessible);
    Check(Status == STATUS_ACCESS_VIOLATION);
    RegionSize = 0;
    Check(NT_SUCCESS(NtFreeVirtualMemory(NtCurrentProcess(), &Inaccessible, &RegionSize, MEM_RELEASE)));

    List.TotalLength = sizeof(List) - 1;
    List.Attributes[0].Attribute = PS_ATTRIBUTE_CLIENT_ID;
    List.Attributes[0].Size = sizeof(Id);
    List.Attributes[0].ValuePtr = &Id;
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, &List) ==
        STATUS_INVALID_PARAMETER);
    List.TotalLength = sizeof(List);
    List.Attributes[0].Size--;
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, &List) ==
        STATUS_INVALID_PARAMETER);
    List.Attributes[0].Size++;
    List.Attributes[0].ReturnLength = (PSIZE_T)-1;
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, &List) ==
        STATUS_ACCESS_VIOLATION);
    List.Attributes[0].ReturnLength = NULL;
    List.Attributes[0].ValuePtr = (PVOID)(ULONG_PTR)-PAGE_SIZE;
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, &List) ==
        STATUS_ACCESS_VIOLATION);

    Status = NtDuplicateObject(
        NtCurrentProcess(), NtCurrentProcess(), NtCurrentProcess(), &Process, PROCESS_QUERY_INFORMATION, 0, 0);
    Check(NT_SUCCESS(Status));
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, Process, Worker, &WorkerId, 0, 0, 0, 0, NULL) ==
        STATUS_ACCESS_DENIED);
    Check(NT_SUCCESS(NtClose(Process)));
    Check(!Thread && !WorkerTeb);
}

static ULONG NTAPI
LegacyWorker(PVOID Parameter)
{
#ifdef _M_AMD64
    CheckEntryStack((ULONG_PTR)_AddressOfReturnAddress(), NtCurrentTeb());
#endif
    RtlExitUserThread(Worker(Parameter));
    return 0;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[2];
    } List = {0};
    PPS_ATTRIBUTE_LIST Attributes = (PPS_ATTRIBUTE_LIST)&List;
    HANDLE Thread;
    ULONG Count, Size, HandlesBefore, HandlesAfter;
    SIZE_T IdSize = 0, TebSize = 0;
    CLIENT_ID Id;
    PTEB Teb;
    PVOID Start;
    BOOLEAN Hidden;
    MEMORY_BASIC_INFORMATION Memory;
    PROCESSOR_NUMBER Processor = {0};
    GROUP_AFFINITY Affinity = {0};
    HANDLE Process;
    OBJECT_ATTRIBUTES ObjectAttributes;
    PROCESS_BASIC_INFORMATION ProcessInfo;
    THREAD_BASIC_INFORMATION ThreadInfo;
    LARGE_INTEGER Timeout;
    PVOID ReservedStack;
    VM_COUNTERS Before, After;
#ifdef _M_AMD64
    CONTEXT Context;
#endif
#ifdef _WIN64
    SIZE_T ZeroBits = 0x3fffffff;
#else
    SIZE_T ZeroBits = 2;
#endif

    Check(RtlImageDirectoryEntryToData(Peb->ImageBaseAddress, TRUE, IMAGE_DIRECTORY_ENTRY_TLS, &Size) == &_tls_used);
    Check(NT_SUCCESS(NtQueryInformationProcess(
        NtCurrentProcess(), ProcessHandleCount, &HandlesBefore, sizeof(HandlesBefore), NULL)));
    TestInvalidParameters();
    Check(*GetTlsValue() == TlsTemplate);
    *GetTlsValue() = 7;
    NtCurrentTeb()->TlsSlots[0] = &Stack;
    Check(NT_SUCCESS(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, NULL)));
    CheckExit(Thread);

    Check(AttachCount == 1 && DetachCount == 1);
    WorkerTeb = NULL;
    List.TotalLength = sizeof(List);
    List.Attributes[0].Attribute = PS_ATTRIBUTE_CLIENT_ID;
    List.Attributes[0].Size = sizeof(Id);
    List.Attributes[0].ValuePtr = &Id;
    List.Attributes[0].ReturnLength = &IdSize;
    List.Attributes[1].Attribute = PS_ATTRIBUTE_TEB_ADDRESS;
    List.Attributes[1].Size = sizeof(Teb);
    List.Attributes[1].ValuePtr = &Teb;
    List.Attributes[1].ReturnLength = &TebSize;
    Check(NT_SUCCESS(ZwCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId,
        THREAD_CREATE_FLAGS_CREATE_SUSPENDED | THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER, 2, 0x10000, 0x80000,
        Attributes)));
    Check(WorkerTeb == NULL);
    Check(IdSize == sizeof(Id) && TebSize == sizeof(Teb));
#ifdef _M_AMD64
    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    Check(NT_SUCCESS(NtGetContextThread(Thread, &Context)));
    Check(Context.Rip == (ULONG_PTR)RtlUserThreadStart);
    Check(Context.Rcx == (ULONG_PTR)Worker);
    Check(Context.Rdx == (ULONG_PTR)&WorkerId);
    CheckEntryStack(Context.Rsp, Teb);
#endif
    Check((ULONG_PTR)Teb->DeallocationStack < (1UL << 30));
    Check(Teb->ClientId.UniqueThread == Id.UniqueThread);
    Check(Teb->ClientId.UniqueProcess == Id.UniqueProcess);
    Check((ULONG_PTR)Teb->NtTib.StackBase - (ULONG_PTR)Teb->DeallocationStack == 0x80000);
    Check((ULONG_PTR)Teb->NtTib.StackBase - (ULONG_PTR)Teb->NtTib.StackLimit == 0x10000);
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadQuerySetWin32StartAddress, &Start, sizeof(Start), NULL)));
    Check(Start == Worker);
    Check(NT_SUCCESS(NtQueryVirtualMemory(
        NtCurrentProcess(), (PUCHAR)Teb->NtTib.StackLimit - 1, MemoryBasicInformation, &Memory, sizeof(Memory), NULL)));
    Check(Memory.Protect == (PAGE_READWRITE | PAGE_GUARD));
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadHideFromDebugger, &Hidden, sizeof(Hidden), NULL)));
    Check(Hidden);
    Check(NT_SUCCESS(NtResumeThread(Thread, &Count)) && Count == 1);
    CheckExit(Thread);
    Check(WorkerId.UniqueThread == Id.UniqueThread && WorkerTeb == Teb);
    Check(AttachCount == 2 && DetachCount == 2);

    /* Termination before the start routine runs must also release the stack. */
    WorkerTeb = NULL;
    Check(NT_SUCCESS(NtCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
        ZeroBits, 0, 0, Attributes)));
    ReservedStack = Teb->DeallocationStack;
    Check((ULONG_PTR)ReservedStack < (1UL << 30));
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadHideFromDebugger, &Hidden, sizeof(Hidden), NULL)));
    Check(!Hidden);
    Check(NT_SUCCESS(NtTerminateThread(Thread, STATUS_CANCELLED)));
    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Thread, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(!WorkerTeb);
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadBasicInformation, &ThreadInfo, sizeof(ThreadInfo), NULL)));
    Check(ThreadInfo.ExitStatus == STATUS_CANCELLED && !ThreadInfo.TebBaseAddress);
    Check(NT_SUCCESS(NtQueryVirtualMemory(
        NtCurrentProcess(), ReservedStack, MemoryBasicInformation, &Memory, sizeof(Memory), NULL)));
    Check(Memory.State == MEM_FREE);
    Check(NT_SUCCESS(NtClose(Thread)));

    List.Attributes[1] = List.Attributes[0];
    Check(
        NtCreateThreadEx(
            &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, &WorkerId, 0, 0, 0, 0, Attributes) ==
        STATUS_INVALID_PARAMETER);

    /* A process handle with just PROCESS_CREATE_THREAD must suffice. */
    Check(NT_SUCCESS(NtDuplicateObject(
        NtCurrentProcess(), NtCurrentProcess(), NtCurrentProcess(), &Process, PROCESS_CREATE_THREAD, 0, 0)));
    InitializeObjectAttributes(&ObjectAttributes, NULL, 0, NULL, NULL);
    Check(NT_SUCCESS(NtQueryInformationProcess(
        NtCurrentProcess(), ProcessBasicInformation, &ProcessInfo, sizeof(ProcessInfo), NULL)));
    Affinity.Mask = ProcessInfo.AffinityMask & -ProcessInfo.AffinityMask;
    Check(Affinity.Mask != 0);
    while (((KAFFINITY)1 << Processor.Number) != Affinity.Mask)
        ++Processor.Number;
    List.Attributes[0].Attribute = PS_ATTRIBUTE_GROUP_AFFINITY;
    List.Attributes[0].Size = sizeof(Affinity);
    List.Attributes[0].ValuePtr = &Affinity;
    List.Attributes[0].ReturnLength = NULL;
    List.Attributes[1].Attribute = PS_ATTRIBUTE_IDEAL_PROCESSOR;
    List.Attributes[1].Size = sizeof(Processor);
    List.Attributes[1].ValuePtr = &Processor;
    List.Attributes[1].ReturnLength = NULL;
    /* The selected processor must belong to the requested affinity. */
    Check(NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters, &Before, sizeof(Before), NULL)));
    Affinity.Mask = ~Affinity.Mask;
    Check(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, Process, Worker, &WorkerId, 0, 0, 0, 0, Attributes) ==
        STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters, &After, sizeof(After), NULL)));
    Check(Before.VirtualSize == After.VirtualSize);
    Affinity.Mask = ~Affinity.Mask;
    Check(NT_SUCCESS(NtCreateThreadEx(
        &Thread, THREAD_QUERY_INFORMATION | SYNCHRONIZE, &ObjectAttributes, Process, Worker, &WorkerId,
        THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH, 0, 0x11000, 0x10000, Attributes)));
    CheckExit(Thread);
    Check(AttachCount == 2 && DetachCount == 2);
    Check(NT_SUCCESS(NtClose(Process)));

    Check(NT_SUCCESS(
        RtlCreateUserThread(NtCurrentProcess(), NULL, TRUE, 0, 0, 0, LegacyWorker, &WorkerId, &Thread, &Id)));
    Check(NT_SUCCESS(NtResumeThread(Thread, &Count)) && Count == 1);
    CheckExit(Thread);
    Check(WorkerId.UniqueThread == Id.UniqueThread);
    Check(AttachCount == 3 && DetachCount == 3);
    Check(NT_SUCCESS(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &HandlesAfter, sizeof(HandlesAfter), NULL)));
    Check(HandlesBefore == HandlesAfter);
    DbgPrint("ntthread_test passed\n");
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
