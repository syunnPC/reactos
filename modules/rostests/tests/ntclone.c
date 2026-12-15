/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native process cloning
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/umfuncs.h>

static HANDLE ActiveChild;
static volatile ULONG GlobalValue;
static HANDLE Inheritable, Private;
static volatile ULONG *Shared;
static LARGE_INTEGER Zero;
static RTL_CRITICAL_SECTION WorkerLock;
static RTL_CONDITION_VARIABLE WorkerReady;
static BOOLEAN Started;

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntclone: line %d failed: %s\n", __LINE__, #Expression); \
        if (ActiveChild) NtTerminateProcess(ActiveChild, STATUS_UNSUCCESSFUL); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static ULONG TlsIndex;
#ifdef _MSC_VER
#pragma section(".tls", long, read, write)
__declspec(allocate(".tls"))
#else
__attribute__((section(".tls")))
#endif
static ULONG TlsTemplate = 0x12345678;

#ifdef _MSC_VER
#pragma section(".rdata$T", long, read)
__declspec(allocate(".rdata$T"))
#else
__attribute__((section(".rdata$T")))
#endif
const IMAGE_TLS_DIRECTORY _tls_used = {
    (ULONG_PTR)&TlsTemplate, (ULONG_PTR)(&TlsTemplate + 1), (ULONG_PTR)&TlsIndex, 0, 0, 0};

static PULONG
TlsValue(VOID)
{
    PVOID *Vector = NtCurrentTeb()->ThreadLocalStoragePointer;

    Check(Vector && Vector[TlsIndex]);
    return Vector[TlsIndex];
}

static VOID
Wait(HANDLE Object)
{
    LARGE_INTEGER Timeout;

    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Object, FALSE, &Timeout) == STATUS_SUCCESS);
}

static VOID
CheckRuntime(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"ntdll.dll");
    PVOID Module, Buffer;
    RTL_CRITICAL_SECTION Lock;

    Check(NT_SUCCESS(LdrGetDllHandle(NULL, NULL, &Name, &Module)));
    Check(Module != NULL);
    RtlAcquirePebLock();
    Check(RtlGetCurrentPeb() == NtCurrentPeb());
    RtlReleasePebLock();
    Check(NT_SUCCESS(RtlInitializeCriticalSection(&Lock)));
    RtlEnterCriticalSection(&Lock);
    Buffer = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, 8192);
    Check(Buffer && !*(PULONG)Buffer);
    Check(RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer));
    RtlLeaveCriticalSection(&Lock);
    Check(NT_SUCCESS(RtlDeleteCriticalSection(&Lock)));
}

static NTSTATUS NTAPI
Worker(PVOID Parameter)
{
    Check(NtCurrentTeb() != Parameter);
    Check(*TlsValue() == TlsTemplate);
    Check(!NtCurrentTeb()->TlsSlots[0]);
    CheckRuntime();
    RtlEnterCriticalSection(&WorkerLock);
    Started = TRUE;
    RtlWakeConditionVariable(&WorkerReady);
    RtlLeaveCriticalSection(&WorkerLock);
    return 42;
}

static VOID
CheckThread(HANDLE Thread)
{
    THREAD_BASIC_INFORMATION Info;

    Wait(Thread);
    Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), NULL)));
    Check(Info.ExitStatus == 42);
    NtClose(Thread);
}

static VOID
RunWorker(VOID)
{
    HANDLE Thread;

    Started = FALSE;
    RtlInitializeConditionVariable(&WorkerReady);
    Check(NT_SUCCESS(RtlInitializeCriticalSection(&WorkerLock)));
    RtlEnterCriticalSection(&WorkerLock);
    Check(NT_SUCCESS(NtCreateThreadEx(
        &Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), Worker, NtCurrentTeb(), 0, 0, 0, 0, NULL)));
    while (!Started)
        Check(RtlSleepConditionVariableCS(&WorkerReady, &WorkerLock, NULL) == STATUS_SUCCESS);
    RtlLeaveCriticalSection(&WorkerLock);
    CheckThread(Thread);
    Check(NT_SUCCESS(RtlDeleteCriticalSection(&WorkerLock)));
}

static VOID
CheckChild(PRTL_USER_PROCESS_INFORMATION Child)
{
    PROCESS_BASIC_INFORMATION Info;

    Wait(Child->ProcessHandle);
    Check(NT_SUCCESS(
        NtQueryInformationProcess(Child->ProcessHandle, ProcessBasicInformation, &Info, sizeof(Info), NULL)));
    Check(Info.ExitStatus == 73);
    Check((HANDLE)Info.UniqueProcessId == Child->ClientId.UniqueProcess);
    Check((HANDLE)Info.InheritedFromUniqueProcessId == NtCurrentTeb()->ClientId.UniqueProcess);
    NtClose(Child->ThreadHandle);
    NtClose(Child->ProcessHandle);
    ActiveChild = NULL;
}

static VOID
CheckNoSynchronize(VOID)
{
    RTL_USER_PROCESS_INFORMATION Child;
    HANDLE Owner = NtCurrentTeb()->ClientId.UniqueThread;
    NTSTATUS Status;

    RtlAcquirePebLock();
    Status = RtlCloneUserProcess(RTL_CLONE_PROCESS_FLAGS_NO_SYNCHRONIZE, NULL, NULL, NULL, &Child);
    if (Status == STATUS_PROCESS_CLONED)
    {
        /* The caller requested that lock ownership be left untouched. */
        Check(NtCurrentPeb()->FastPebLock->OwningThread == Owner);
        NtTerminateProcess(NtCurrentProcess(), 73);
    }
    RtlReleasePebLock();
    Check(Status == STATUS_SUCCESS);
    ActiveChild = Child.ProcessHandle;
    CheckChild(&Child);
}

static VOID
Clone(ULONG Flags, BOOLEAN Nested)
{
    RTL_USER_PROCESS_INFORMATION Child;
    THREAD_BASIC_INFORMATION Thread;
    PTEB Teb = NtCurrentTeb();
    PPEB Peb = NtCurrentPeb();
    CLIENT_ID Parent = Teb->ClientId;
    PTEB_ACTIVE_FRAME PreviousFrame = RtlGetFrame();
    PVOID Encoded = RtlEncodePointer(Teb);
    volatile ULONG StackValue = 11;
    volatile ULONG *HeapValue;
    ULONG Count;
    NTSTATUS Status;
    BOOLEAN Inherit = !!(Flags & RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES);

    GlobalValue = 12;
    HeapValue = RtlAllocateHeap(Peb->ProcessHeap, 0, sizeof(ULONG));
    Check(HeapValue);
    *HeapValue = 13;
    *TlsValue() = 14;
    Teb->TlsSlots[0] = (PVOID)&StackValue;
    *Shared = 0;

    RtlAcquirePebLock();
    Status = RtlCloneUserProcess(Flags, NULL, NULL, NULL, &Child);
    Check(RtlGetFrame() == PreviousFrame);
    Check(RtlDecodePointer(Encoded) == Teb);
    Check(Peb->FastPebLock->OwningThread == Teb->ClientId.UniqueThread);
    Check(Peb->FastPebLock->RecursionCount == 1);
    RtlReleasePebLock();
    if (Status == STATUS_PROCESS_CLONED)
    {
        Check(NtCurrentTeb() == Teb && NtCurrentPeb() == Peb);
        Check(Teb->ClientId.UniqueProcess != Parent.UniqueProcess);
        Check(Teb->ClientId.UniqueThread != Parent.UniqueThread);
        Check(Teb->RealClientId.UniqueThread == Teb->ClientId.UniqueThread);
        Check(Teb->RealClientId.UniqueProcess == Teb->ClientId.UniqueProcess);
        Check(!Peb->InheritedAddressSpace);
        Check(Teb->TlsSlots[0] == (PVOID)&StackValue);
        Check(StackValue == 11 && GlobalValue == 12 && *HeapValue == 13 && *TlsValue() == 14);
        Check(!NT_SUCCESS(NtSetEvent(Private, NULL)));
        Check(NT_SUCCESS(NtSetEvent(Inheritable, NULL)) == Inherit);
        StackValue = 21;
        GlobalValue = 22;
        *HeapValue = 23;
        *TlsValue() = 24;
        CheckRuntime();
        RunWorker();
        if (Nested)
        {
            Clone(0, FALSE);
            Check(*Shared == 1);
        }
        *Shared = Nested ? 2 : 1;
        Check(RtlFreeHeap(Peb->ProcessHeap, 0, (PVOID)HeapValue));
        LdrShutdownProcess();
        NtTerminateProcess(NtCurrentProcess(), 73);
    }

    if (Status != STATUS_SUCCESS)
        DbgPrint("ntclone: clone returned %lx\n", Status);
    Check(Status == STATUS_SUCCESS);
    ActiveChild = Child.ProcessHandle;
    Check(Child.Size == sizeof(Child));
    Check(Child.ImageInformation.SubSystemType == IMAGE_SUBSYSTEM_NATIVE);
    Check(Child.ClientId.UniqueProcess != Parent.UniqueProcess);
    Check(Child.ClientId.UniqueThread != Parent.UniqueThread);
    if (Flags & RTL_CLONE_PROCESS_FLAGS_CREATE_SUSPENDED)
    {
        Check(NtWaitForSingleObject(Child.ProcessHandle, FALSE, &Zero) == STATUS_TIMEOUT);
        Check(*Shared == 0);
        Check(NT_SUCCESS(
            NtQueryInformationThread(Child.ThreadHandle, ThreadBasicInformation, &Thread, sizeof(Thread), NULL)));
        Check(Thread.ClientId.UniqueThread == Child.ClientId.UniqueThread);
        Check(Thread.ClientId.UniqueProcess == Child.ClientId.UniqueProcess);
        Check(Thread.TebBaseAddress == Teb);
        StackValue = 31;
        GlobalValue = 32;
        *HeapValue = 33;
        *TlsValue() = 34;
        Check(NT_SUCCESS(NtResumeThread(Child.ThreadHandle, &Count)));
        Check(Count == 1);
    }
    CheckChild(&Child);
    Check(*Shared == (Nested ? 2 : 1));
    if (Flags & RTL_CLONE_PROCESS_FLAGS_CREATE_SUSPENDED)
        Check(StackValue == 31 && GlobalValue == 32 && *HeapValue == 33 && *TlsValue() == 34);
    else
        Check(StackValue == 11 && GlobalValue == 12 && *HeapValue == 13 && *TlsValue() == 14);
    Check(Teb->TlsSlots[0] == (PVOID)&StackValue);
    Teb->TlsSlots[0] = NULL;
    Check(RtlFreeHeap(Peb->ProcessHeap, 0, (PVOID)HeapValue));
    CheckRuntime();
}

static NTSTATUS NTAPI
CloneWorker(PVOID Parameter)
{
    Clone(RTL_CLONE_PROCESS_FLAGS_CREATE_SUSPENDED | RTL_CLONE_PROCESS_FLAGS_INHERIT_HANDLES, TRUE);
    return 42;
}

static ULONG
HandleCount(VOID)
{
    ULONG Count;
    Check(NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &Count, sizeof(Count), NULL)));
    return Count;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    RTL_USER_PROCESS_INFORMATION Child;
    OBJECT_ATTRIBUTES Attributes;
    SECURITY_DESCRIPTOR InvalidDescriptor = {0};
    LARGE_INTEGER Size;
    SIZE_T ViewSize = 0;
    HANDLE Section, Thread;
    PVOID View = NULL;
    ULONG Count, DirectorySize;

    Check(
        RtlImageDirectoryEntryToData(Peb->ImageBaseAddress, TRUE, IMAGE_DIRECTORY_ENTRY_TLS, &DirectorySize) ==
        &_tls_used);
    Check(*TlsValue() == TlsTemplate);
    Size.QuadPart = PAGE_SIZE;
    Check(NT_SUCCESS(NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, &Size, PAGE_READWRITE, SEC_COMMIT, NULL)));
    Check(NT_SUCCESS(
        NtMapViewOfSection(Section, NtCurrentProcess(), &View, 0, 0, NULL, &ViewSize, ViewShare, 0, PAGE_READWRITE)));
    NtClose(Section);
    Shared = View;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Check(NT_SUCCESS(NtCreateEvent(&Inheritable, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE)));
    Check(NT_SUCCESS(NtCreateEvent(&Private, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE)));
    Count = HandleCount();
    Check(RtlCloneUserProcess(0x80000000, NULL, NULL, NULL, &Child) == STATUS_INVALID_PARAMETER);
    Check(RtlCloneUserProcess(0, &InvalidDescriptor, NULL, NULL, &Child) == STATUS_UNKNOWN_REVISION);
    Check(RtlCloneUserProcess(0, NULL, &InvalidDescriptor, NULL, &Child) == STATUS_UNKNOWN_REVISION);
    Check(RtlCloneUserProcess(0, NULL, NULL, NULL, (PVOID)-1) == STATUS_ACCESS_VIOLATION);
    Check(HandleCount() == Count);
    CheckRuntime();

    Clone(0, FALSE);
    CheckNoSynchronize();
    Check(NtWaitForSingleObject(Inheritable, FALSE, &Zero) == STATUS_TIMEOUT);
    Check(NT_SUCCESS(
        NtCreateThreadEx(&Thread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), CloneWorker, NULL, 0, 0, 0, 0, NULL)));
    CheckThread(Thread);
    Check(NtWaitForSingleObject(Inheritable, FALSE, &Zero) == STATUS_SUCCESS);
    Check(NtWaitForSingleObject(Private, FALSE, &Zero) == STATUS_TIMEOUT);
    Check(HandleCount() == Count);
    NtClose(Private);
    NtClose(Inheritable);
    NtUnmapViewOfSection(NtCurrentProcess(), View);
    DbgPrint("ntclone: passed\n");
    LdrShutdownProcess();
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
