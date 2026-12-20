/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native process creation and inheritance
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#include <intrin.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/sefuncs.h>

#ifdef _WIN64
C_ASSERT(sizeof(PS_CREATE_INFO) == 0x58);
#else
C_ASSERT(sizeof(PS_CREATE_INFO) == 0x48);
#endif

static HANDLE ActiveChild;

#define Check(Condition) do { \
    if (!(Condition)) { \
        DbgPrint("ntuserprocess: line %d failed: %s\n", __LINE__, #Condition); \
        if (ActiveChild) NtTerminateProcess(ActiveChild, STATUS_UNSUCCESSFUL); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static UNICODE_STRING Command = RTL_CONSTANT_STRING(L"child \"\x65e5\x672c\x8a9e \x5f15\x6570\"");
static WCHAR Environment[] = L"FIRST=1\0TEST=\x74b0\x5883\0";
static LARGE_INTEGER Zero;
static GROUP_AFFINITY Affinity = {1};
static const CHAR Message[] = "ntuserprocess: child output\r\n";

static VOID
Child(PRTL_USER_PROCESS_PARAMETERS Params)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"TEST");
    UNICODE_STRING Expected = RTL_CONSTANT_STRING(L"\x74b0\x5883");
    WCHAR Buffer[16];
    UNICODE_STRING Value = {0, sizeof(Buffer), Buffer};
    IO_STATUS_BLOCK IoStatus;
    THREAD_BASIC_INFORMATION ThreadInfo;
    HANDLE Excluded;

    Check(NT_SUCCESS(
        NtQueryInformationThread(NtCurrentThread(), ThreadBasicInformation, &ThreadInfo, sizeof(ThreadInfo), NULL)));
    Check(ThreadInfo.AffinityMask == Affinity.Mask);
    Check(Params->Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED);
    Check(RtlEqualUnicodeString(&Params->WindowTitle, &Params->ImagePathName, FALSE));
    Check(Params->EnvironmentSize == sizeof(Environment));
    Check(Params->RuntimeData.Length == sizeof(Excluded));
    RtlCopyMemory(&Excluded, Params->RuntimeData.Buffer, sizeof(Excluded));
    NtSetEvent(Excluded, NULL);
    Check(NT_SUCCESS(RtlQueryEnvironmentVariable_U(NULL, &Name, &Value)));
    Check(RtlEqualUnicodeString(&Value, &Expected, FALSE));
    Check(NtWaitForSingleObject(Params->StandardInput, FALSE, &Zero) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtSetEvent(Params->StandardError, NULL)));
    Check(NT_SUCCESS(NtWriteFile(
        Params->StandardOutput, NULL, NULL, NULL, &IoStatus, (PVOID)Message, sizeof(Message) - 1, NULL, NULL)));
    Check(IoStatus.Information == sizeof(Message) - 1);
    NtTerminateProcess(NtCurrentProcess(), 42);
}

static ULONG
CountHandles(VOID)
{
    ULONG Count;
    Check(NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &Count, sizeof(Count), NULL)));
    return Count;
}

static VOID
SetAttribute(PPS_ATTRIBUTE Attribute, ULONG_PTR Type, SIZE_T Size, PVOID Value)
{
    Attribute->Attribute = Type;
    Attribute->Size = Size;
    Attribute->ValuePtr = Value;
    Attribute->ReturnLength = NULL;
}

static volatile LONG StopWorker;
static ULONG WorkerCpu;

static NTSTATUS NTAPI
FlushWorker(PVOID Ready)
{
    WorkerCpu = NtGetCurrentProcessorNumber();
    Check(NT_SUCCESS(NtSetEvent(Ready, NULL)));
    do
    {
        Check(ZwFlushProcessWriteBuffers() == STATUS_SUCCESS);
    } while (!StopWorker);
    return STATUS_SUCCESS;
}

static VOID
CheckWriteBuffers(VOID)
{
    PS_ATTRIBUTE_LIST List;
    GROUP_AFFINITY WorkerAffinity = {0};
    THREAD_BASIC_INFORMATION Basic;
    PROCESS_BASIC_INFORMATION Process;
    KAFFINITY Mask, First;
    HANDLE Ready, Worker;
    LARGE_INTEGER Timeout;
    ULONG Index;

    Check(NT_SUCCESS(NtQueryInformationThread(NtCurrentThread(), ThreadBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(NT_SUCCESS(NtQueryInformationProcess(
        NtCurrentProcess(), ProcessBasicInformation, &Process, sizeof(Process), NULL)));
    First = Basic.AffinityMask & -Basic.AffinityMask;
    Mask = Process.AffinityMask & ~First;
    WorkerAffinity.Mask = Mask ? Mask & -Mask : First;
    Check(NT_SUCCESS(NtSetInformationThread(NtCurrentThread(), ThreadAffinityMask, &First, sizeof(First))));
    Check(NT_SUCCESS(NtCreateEvent(&Ready, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE)));
    List.TotalLength = sizeof(List);
    SetAttribute(&List.Attributes[0], PS_ATTRIBUTE_GROUP_AFFINITY, sizeof(WorkerAffinity), &WorkerAffinity);
    Check(NT_SUCCESS(NtCreateThreadEx(
        &Worker, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), FlushWorker, Ready, 0, 0, 0, 0, &List)));
    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Ready, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(((KAFFINITY)1 << WorkerCpu) == WorkerAffinity.Mask);
    Check(((KAFFINITY)1 << NtGetCurrentProcessorNumber()) == First);
    for (Index = 0; Index < 128; ++Index)
        Check(NtFlushProcessWriteBuffers() == STATUS_SUCCESS);
    InterlockedExchange(&StopWorker, TRUE);
    Check(NtWaitForSingleObject(Worker, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtSetInformationThread(
        NtCurrentThread(), ThreadAffinityMask, &Basic.AffinityMask, sizeof(Basic.AffinityMask))));
    NtClose(Worker);
    NtClose(Ready);
    DbgPrint("ntuserprocess: flushed on masks %Ix and %Ix\n", First, WorkerAffinity.Mask);
}

static VOID
CheckJobAndToken(PUNICODE_STRING Image)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[3];
    } List;
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Jobs[2], Process = NULL, Thread = NULL, Token, Impersonation, Limited;
    JOBOBJECT_BASIC_PROCESS_ID_LIST Ids;
    PROCESS_BASIC_INFORMATION Basic;
    LARGE_INTEGER Timeout;
    HANDLE Parent = NtCurrentProcess();
    CLIENT_ID Id = {0};
    ULONG Before, Length;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Check(NT_SUCCESS(NtCreateJobObject(&Jobs[0], JOB_OBJECT_ALL_ACCESS, &Attributes)));
    Check(NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_DUPLICATE, &Token)));
    Check(NT_SUCCESS(NtDuplicateToken(Token, TOKEN_ASSIGN_PRIMARY, NULL, FALSE, TokenImpersonation, &Impersonation)));
    Check(NT_SUCCESS(NtDuplicateObject(
        NtCurrentProcess(), Jobs[0], NtCurrentProcess(), &Limited, JOB_OBJECT_QUERY, 0, 0)));
    /* A supervised shell may already be in a non-breakaway job. Select
     * an ancestor outside that job for the explicit assignment. */
    while (NtIsProcessInJob(Parent, NULL) == STATUS_PROCESS_IN_JOB)
    {
        Check(NT_SUCCESS(NtQueryInformationProcess(Parent, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
        Id.UniqueProcess = (HANDLE)Basic.InheritedFromUniqueProcessId;
        if (Parent != NtCurrentProcess())
            NtClose(Parent);
        Check(NT_SUCCESS(NtOpenProcess(&Parent, PROCESS_CREATE_PROCESS | PROCESS_QUERY_INFORMATION, &Attributes, &Id)));
    }
    Before = CountHandles();
    List.TotalLength = sizeof(List);
    SetAttribute(&List.Attributes[0], PS_ATTRIBUTE_IMAGE_NAME, Image->Length, Image->Buffer);
    SetAttribute(&List.Attributes[2], PS_ATTRIBUTE_PARENT_PROCESS, sizeof(Parent), Parent);
    Info.InitState.IFEOSkipDebugger = TRUE;
#define CreateSuspended() \
    NtCreateUserProcess(&Process, &Thread, PROCESS_QUERY_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, \
                        THREAD_QUERY_INFORMATION, NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, \
                        NULL, &Info, (PPS_ATTRIBUTE_LIST)&List)

    SetAttribute(&List.Attributes[1], PS_ATTRIBUTE_TOKEN, sizeof(HANDLE), UlongToHandle(0xdead));
    Check(CreateSuspended() == STATUS_INVALID_HANDLE);
    List.Attributes[1].ValuePtr = Impersonation;
    Check(CreateSuspended() == STATUS_BAD_TOKEN_TYPE);
    List.Attributes[1].ValuePtr = Token;
    Check(CreateSuspended() == STATUS_ACCESS_DENIED);

    SetAttribute(&List.Attributes[1], PS_ATTRIBUTE_JOB_LIST, sizeof(Jobs) - 1, Jobs);
    Info.InitState.WriteOutputOnExit = TRUE;
    Check(CreateSuspended() == STATUS_INVALID_PARAMETER);
    Check(Info.Size == sizeof(Info) && Info.State == PsCreateInitialState && !Info.InitState.InitFlags);
    Info.InitState.IFEOSkipDebugger = TRUE;
    List.Attributes[1].Size = 0;
    Check(CreateSuspended() == STATUS_INVALID_PARAMETER);
    List.Attributes[1].Size = sizeof(HANDLE);
    List.Attributes[1].ValuePtr = (PUCHAR)Jobs + 1;
    Check(CreateSuspended() == STATUS_DATATYPE_MISALIGNMENT);
    List.Attributes[1].ValuePtr = (PVOID)(ULONG_PTR)-PAGE_SIZE;
    Check(CreateSuspended() == STATUS_ACCESS_VIOLATION);
    List.Attributes[1].ValuePtr = Jobs;
    List.Attributes[1].Size = sizeof(Jobs);
    Jobs[1] = NULL;
    Check(CreateSuspended() == STATUS_INVALID_HANDLE);
    Jobs[1] = Token;
    Check(CreateSuspended() == STATUS_OBJECT_TYPE_MISMATCH);
    Jobs[1] = Limited;
    Check(CreateSuspended() == STATUS_ACCESS_DENIED);
    Jobs[1] = Jobs[0];
    Check(CreateSuspended() == STATUS_ACCESS_DENIED);
    List.Attributes[1].Size = sizeof(HANDLE);
    if (Parent != NtCurrentProcess())
    {
        /* Assignment must unwind a child that already inherited a job. */
        List.Attributes[2].ValuePtr = NtCurrentProcess();
        Check(CreateSuspended() == STATUS_ACCESS_DENIED);
        List.Attributes[2].ValuePtr = Parent;
    }
    Check(!Process && !Thread && CountHandles() == Before);
    Check(NT_SUCCESS(NtQueryInformationJobObject(Jobs[0], JobObjectBasicProcessIdList, &Ids, sizeof(Ids), &Length)));
    Check(!Ids.NumberOfAssignedProcesses && !Ids.NumberOfProcessIdsInList);

    Status = CreateSuspended();
    if (!NT_SUCCESS(Status))
        DbgPrint("ntuserprocess: job creation failed %08lx state %d\n", Status, Info.State);
    Check(NT_SUCCESS(Status));
#undef CreateSuspended
    ActiveChild = Process;
    Check(NT_SUCCESS(NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(NT_SUCCESS(NtQueryInformationJobObject(Jobs[0], JobObjectBasicProcessIdList, &Ids, sizeof(Ids), &Length)));
    Check(Ids.NumberOfAssignedProcesses == 1 && Ids.NumberOfProcessIdsInList == 1);
    Check(Ids.ProcessIdList[0] == Basic.UniqueProcessId);
    Check(NT_SUCCESS(NtTerminateJobObject(Jobs[0], 73)));
    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Process, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(Basic.ExitStatus == 73);
    ActiveChild = NULL;
    NtClose(Info.SuccessState.SectionHandle);
    NtClose(Info.SuccessState.FileHandle);
    NtClose(Thread);
    NtClose(Process);
    if (Parent != NtCurrentProcess())
        NtClose(Parent);
    NtClose(Limited);
    NtClose(Impersonation);
    NtClose(Token);
    NtClose(Jobs[0]);
}

static VOID
CheckImageInformation(VOID)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[2];
    } List;
    UNICODE_STRING Path = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\autochk.exe");
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    SECTION_IMAGE_INFORMATION Parent, Created, Section, Image;
    PIMAGE_NT_HEADERS Headers = RtlImageNtHeader(NtCurrentPeb()->ImageBaseAddress);
    PPEB Peb;
    PVOID ImageBase;
    HANDLE Process, Thread, Query, Limited;
    ULONG Length = 0, Cookie;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Check(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessImageInformation, &Parent, sizeof(Parent), &Length) ==
        STATUS_SUCCESS);
    Check(Length == sizeof(Parent));
    Check(Parent.SubSystemType == IMAGE_SUBSYSTEM_NATIVE);
    Check(Parent.SubSystemMajorVersion == Headers->OptionalHeader.MajorSubsystemVersion);
    Check(Parent.SubSystemMinorVersion == Headers->OptionalHeader.MinorSubsystemVersion);
    Check(
        NtQueryInformationProcess(NULL, ProcessImageInformation, &Image, sizeof(Image), NULL) == STATUS_INVALID_HANDLE);
    Check(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessImageInformation, &Image, sizeof(Image) - 1, NULL) ==
        STATUS_INFO_LENGTH_MISMATCH);
    Check(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessImageInformation, &Image, sizeof(Image) + 1, NULL) ==
        STATUS_INFO_LENGTH_MISMATCH);
    Check(NT_SUCCESS(NtDuplicateObject(
        NtCurrentProcess(), NtCurrentProcess(), NtCurrentProcess(), &Query, PROCESS_QUERY_INFORMATION, 0, 0)));
    Check(NtQueryInformationProcess(Query, ProcessImageInformation, &Image, sizeof(Image), NULL) == STATUS_SUCCESS);
    Check(RtlEqualMemory(&Image, &Parent, sizeof(Image)));
    Check(NtQueryInformationProcess(Query, ProcessCookie, &Cookie, sizeof(Cookie), NULL) == STATUS_INVALID_PARAMETER);
    NtClose(Query);

    List.TotalLength = sizeof(List);
    SetAttribute(&List.Attributes[0], PS_ATTRIBUTE_IMAGE_NAME, Path.Length, Path.Buffer);
    SetAttribute(&List.Attributes[1], PS_ATTRIBUTE_IMAGE_INFO, sizeof(Created), &Created);
    Check(NT_SUCCESS(NtCreateUserProcess(
        &Process, &Thread,
        PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_TERMINATE | SYNCHRONIZE,
        THREAD_QUERY_INFORMATION, NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED, NULL, &Info,
        (PPS_ATTRIBUTE_LIST)&List)));
    ActiveChild = Process;
    Check(NT_SUCCESS(
        NtQuerySection(Info.SuccessState.SectionHandle, SectionImageInformation, &Section, sizeof(Section), NULL)));
    NtClose(Info.SuccessState.SectionHandle);
    NtClose(Info.SuccessState.FileHandle);
    Check(Section.TransferAddress != Parent.TransferAddress || Section.ImageFileSize != Parent.ImageFileSize);
    Check(NT_SUCCESS(
        NtDuplicateObject(NtCurrentProcess(), Process, NtCurrentProcess(), &Query, PROCESS_QUERY_INFORMATION, 0, 0)));
    Check(NT_SUCCESS(NtDuplicateObject(NtCurrentProcess(), Process, NtCurrentProcess(), &Limited, SYNCHRONIZE, 0, 0)));
    RtlFillMemory(&Image, sizeof(Image), 0xcc);
    Check(
        NtQueryInformationProcess(Limited, ProcessImageInformation, &Image, sizeof(Image), NULL) ==
        STATUS_ACCESS_DENIED);
    Check(
        NtQueryInformationProcess(Thread, ProcessImageInformation, &Image, sizeof(Image), NULL) ==
        STATUS_OBJECT_TYPE_MISMATCH);
    Check(Image.Machine == 0xcccc);
    NtClose(Limited);
    Length = 0;
    Check(NtQueryInformationProcess(Query, ProcessImageInformation, &Image, sizeof(Image), &Length) == STATUS_SUCCESS);
    Check(Length == sizeof(Image));
    Check(Image.SubSystemType == IMAGE_SUBSYSTEM_NATIVE);
    Check(Image.SubSystemVersion == Created.SubSystemVersion);
    Check(RtlEqualMemory(&Image, &Section, sizeof(Image)));

    /* The process retains its image section even after the view is gone. */
    Peb = (PPEB)(ULONG_PTR)Info.SuccessState.PebAddressNative;
    Check(NT_SUCCESS(NtReadVirtualMemory(Process, &Peb->ImageBaseAddress, &ImageBase, sizeof(ImageBase), NULL)));
    Check(NT_SUCCESS(NtUnmapViewOfSection(Process, ImageBase)));
    RtlZeroMemory(&Image, sizeof(Image));
    Check(NtQueryInformationProcess(Query, ProcessImageInformation, &Image, sizeof(Image), NULL) == STATUS_SUCCESS);
    Check(RtlEqualMemory(&Image, &Section, sizeof(Image)));
    Check(NT_SUCCESS(NtTerminateProcess(Process, STATUS_SUCCESS)));
    RtlFillMemory(&Image, sizeof(Image), 0xcc);
    Status = NtQueryInformationProcess(Query, ProcessImageInformation, &Image, sizeof(Image), NULL);
    if (Status == STATUS_SUCCESS)
        Check(RtlEqualMemory(&Image, &Section, sizeof(Image)));
    else
        Check(Status == STATUS_PROCESS_IS_TERMINATING && Image.Machine == 0xcccc);
    Timeout.QuadPart = -100000000LL;
    Check(NtWaitForSingleObject(Process, FALSE, &Timeout) == STATUS_SUCCESS);
    ActiveChild = NULL;
    RtlFillMemory(&Image, sizeof(Image), 0xcc);
    Check(
        NtQueryInformationProcess(Query, ProcessImageInformation, &Image, sizeof(Image), NULL) ==
        STATUS_PROCESS_IS_TERMINATING);
    Check(Image.Machine == 0xcccc);
    NtClose(Query);
    NtClose(Thread);
    NtClose(Process);
}

static VOID
CheckPrimaryToken(HANDLE Process, HANDLE Expected)
{
    HANDLE Token;
    TOKEN_STATISTICS Actual, Reference;
    ULONG Size;

    Check(NT_SUCCESS(NtOpenProcessToken(Process, TOKEN_QUERY, &Token)));
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenStatistics, &Actual, sizeof(Actual), &Size)));
    Check(NT_SUCCESS(NtQueryInformationToken(Expected, TokenStatistics, &Reference, sizeof(Reference), &Size)));
    Check(RtlEqualLuid(&Actual.TokenId, &Reference.TokenId));
    NtClose(Token);
}

static VOID
Parent(PRTL_USER_PROCESS_PARAMETERS ParentParams)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[11];
    } List;
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    UNICODE_STRING Missing = RTL_CONSTANT_STRING(L"\\SystemRoot\\ntuserprocess-missing.exe");
    UNICODE_STRING NotImage = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32\\c_1252.nls");
    HANDLE Extra;
    UNICODE_STRING Runtime = {sizeof(Extra), sizeof(Extra) + sizeof(WCHAR), (PWSTR)&Extra};
    PUNICODE_STRING Image = &ParentParams->ImagePathName;
    HANDLE Process = NULL, Thread = NULL, Input, Error, Output;
    OBJECT_ATTRIBUTES Attributes;
    PROCESS_BASIC_INFORMATION Basic;
    THREAD_BASIC_INFORMATION ThreadInfo;
    SECTION_IMAGE_INFORMATION ImageInfo;
    PRTL_USER_PROCESS_PARAMETERS Params;
    CLIENT_ID ClientId;
    SIZE_T Length;
    PVOID Teb;
    NTSTATUS Status;
    ULONG Before, Count, Index, ErrorMode;
    DECLSPEC_ALIGN(4) PROCESS_PRIORITY_CLASS Priority;
    HANDLE ParentToken, ChildToken = NULL;
    PS_STD_HANDLE_INFO StdInfo = {0};
    LARGE_INTEGER Timeout;
    HANDLE Handles[3];
    PROCESSOR_NUMBER Processor = {0};
    BOOLEAN Hidden;
    BOOLEAN CheckOptions = wcsstr(ParentParams->CommandLine.Buffer, L"/ifeo") != NULL;

    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Check(NT_SUCCESS(NtCreateEvent(&Input, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, TRUE)));
    Check(NT_SUCCESS(NtCreateEvent(&Error, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE)));
    Check(NT_SUCCESS(NtDuplicateObject(
        NtCurrentProcess(), ParentParams->StandardOutput, NtCurrentProcess(), &Output, 0, OBJ_INHERIT,
        DUPLICATE_SAME_ACCESS)));
    Check(NT_SUCCESS(NtCreateEvent(&Extra, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE)));
    Handles[0] = Input;
    Handles[1] = Output;
    Handles[2] = Error;
    Check(NT_SUCCESS(
        RtlCreateProcessParameters(&Params, Image, NULL, NULL, &Command, Environment, Image, NULL, NULL, &Runtime)));
    Params->StandardInput = Input;
    Params->StandardOutput = Output;
    Params->StandardError = Error;

    List.TotalLength = sizeof(List) - sizeof(PS_ATTRIBUTE);
    SetAttribute(&List.Attributes[0], PS_ATTRIBUTE_IMAGE_NAME, Image->Length, Image->Buffer);
    SetAttribute(&List.Attributes[1], PS_ATTRIBUTE_CLIENT_ID, sizeof(ClientId), &ClientId);
    List.Attributes[1].ReturnLength = &Length;
    SetAttribute(&List.Attributes[2], PS_ATTRIBUTE_TEB_ADDRESS, sizeof(Teb), &Teb);
    SetAttribute(&List.Attributes[3], PS_ATTRIBUTE_IMAGE_INFO, sizeof(ImageInfo), &ImageInfo);
    SetAttribute(&List.Attributes[4], PS_ATTRIBUTE_PARENT_PROCESS, sizeof(HANDLE), NtCurrentProcess());
    SetAttribute(&List.Attributes[5], PS_ATTRIBUTE_GROUP_AFFINITY, sizeof(Affinity), &Affinity);
    SetAttribute(&List.Attributes[6], PS_ATTRIBUTE_IDEAL_PROCESSOR, sizeof(Processor), &Processor);
    SetAttribute(
        &List.Attributes[7], PS_ATTRIBUTE_PRIORITY_CLASS, sizeof(UCHAR),
        UlongToPtr(PROCESS_PRIORITY_CLASS_BELOW_NORMAL));
    SetAttribute(&List.Attributes[8], PS_ATTRIBUTE_ERROR_MODE, sizeof(ULONG), UlongToPtr(SEM_FAILCRITICALERRORS));
    SetAttribute(&List.Attributes[9], PS_ATTRIBUTE_HANDLE_LIST, sizeof(Handles), Handles);
    Before = CountHandles();
    CheckWriteBuffers();
    CheckJobAndToken(Image);
    CheckImageInformation();
    Check(CountHandles() == Before);

#define Create(Flags, ThreadFlags) \
    NtCreateUserProcess(&Process, &Thread, PROCESS_QUERY_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, \
                        THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME, NULL, NULL, \
                        Flags, ThreadFlags, Params, &Info, (PPS_ATTRIBUTE_LIST)&List)

    Status = NtCreateUserProcess(
        (PHANDLE)(ULONG_PTR)-PAGE_SIZE, &Thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, NULL,
        PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0, Params, &Info, (PPS_ATTRIBUTE_LIST)&List);
    Check(Status == STATUS_ACCESS_VIOLATION);
    List.Attributes[1].ValuePtr = (PVOID)(ULONG_PTR)-PAGE_SIZE;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_ACCESS_VIOLATION);
    List.Attributes[1].ValuePtr = &ClientId;
    Info.Size--;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_INVALID_PARAMETER);
    Info.Size++;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 2) == STATUS_INVALID_PARAMETER);
    Check(Create(0, 0) == STATUS_INVALID_PARAMETER);
    List.Attributes[4].Attribute = PS_ATTRIBUTE_CLIENT_ID;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_INVALID_PARAMETER);
    List.Attributes[4].Attribute = PS_ATTRIBUTE_PARENT_PROCESS;
    List.Attributes[0].ValuePtr = Missing.Buffer;
    List.Attributes[0].Size = Missing.Length;
    Status = Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0);
    Check(Status == STATUS_OBJECT_NAME_NOT_FOUND);
    Check(Info.State == PsCreateFailOnFileOpen);
    Info.State = PsCreateInitialState;
    List.Attributes[0].ValuePtr = NotImage.Buffer;
    List.Attributes[0].Size = NotImage.Length;
    Check(!NT_SUCCESS(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0)));
    Check(Info.State == PsCreateFailOnSectionCreate && Info.FailSection.FileHandle);
    Check(NT_SUCCESS(NtClose(Info.FailSection.FileHandle)));
    RtlZeroMemory(&Info, sizeof(Info));
    Info.Size = sizeof(Info);
    List.Attributes[0].ValuePtr = Image->Buffer;
    List.Attributes[0].Size = Image->Length;
    Info.State = PsCreateInitialState;
    Info.InitState.ProhibitedImageCharacteristics = IMAGE_FILE_EXECUTABLE_IMAGE;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_INVALID_IMAGE_FORMAT);
    Check(Info.State == PsCreateFailExeFormat);
    Check(!Process && !Thread && CountHandles() == Before);

    RtlZeroMemory(&Info, sizeof(Info));
    Info.Size = sizeof(Info);
    if (CheckOptions)
    {
        Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_OBJECT_PATH_INVALID);
        Check(Info.State == PsCreateFailExeName && Info.ExeName.IFEOKey);
        Check(NT_SUCCESS(NtClose(Info.ExeName.IFEOKey)));
        Check(CountHandles() == Before);
        RtlZeroMemory(&Info, sizeof(Info));
        Info.Size = sizeof(Info);
        Info.InitState.IFEOSkipDebugger = TRUE;
    }
    Handles[0] = NULL;
    Check(Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0) == STATUS_INVALID_HANDLE);
    Handles[0] = Input;
    Check(CountHandles() == Before);

    /* Fail after the child has acquired its address space and handles. */
    Attributes.Length = 0;
    Status = NtCreateUserProcess(
        &Process, &Thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, &Attributes,
        PROCESS_CREATE_FLAGS_INHERIT_HANDLES, 0, Params, &Info, (PPS_ATTRIBUTE_LIST)&List);
    Check(Status == STATUS_INVALID_PARAMETER);
    Check(!Process && !Thread && CountHandles() == Before);

    for (Index = 0; Index < 3; Index++)
    {
        RtlZeroMemory(&Info, sizeof(Info));
        Info.Size = sizeof(Info);
        Info.InitState.WriteOutputOnExit = TRUE;
        Info.InitState.IFEOSkipDebugger = CheckOptions;
        Info.InitState.DetectManifest = TRUE;
        if (Index == 0)
        {
            Check(NT_SUCCESS(NtOpenProcessToken(NtCurrentProcess(), TOKEN_DUPLICATE, &ParentToken)));
            Check(NT_SUCCESS(NtDuplicateToken(
                ParentToken, TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY, NULL, FALSE, TokenPrimary, &ChildToken)));
            NtClose(ParentToken);
            List.TotalLength = sizeof(List);
            SetAttribute(&List.Attributes[10], PS_ATTRIBUTE_TOKEN, sizeof(HANDLE), ChildToken);
            Status = Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES,
                            THREAD_CREATE_FLAGS_CREATE_SUSPENDED | THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER);
        }
        else if (Index == 1)
        {
            RtlNormalizeProcessParams(Params);
            List.TotalLength = sizeof(List) - sizeof(PS_ATTRIBUTE);
            StdInfo.StdHandleState = PsAlwaysDuplicate;
            SetAttribute(&List.Attributes[9], PS_ATTRIBUTE_STD_HANDLE_INFO, sizeof(StdInfo), &StdInfo);
            Status = ZwCreateUserProcess(
                &Process, &Thread, PROCESS_QUERY_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
                THREAD_QUERY_INFORMATION, NULL, NULL, 0, 0, Params, &Info, (PPS_ATTRIBUTE_LIST)&List);
        }
        else
        {
            List.TotalLength -= sizeof(PS_ATTRIBUTE);
            Params->EnvironmentSize = 0;
            Status = Create(PROCESS_CREATE_FLAGS_INHERIT_HANDLES | PROCESS_CREATE_FLAGS_SUSPENDED, 0);
        }
        if (!NT_SUCCESS(Status))
            DbgPrint("ntuserprocess: create failed %08lx state %d\n", Status, Info.State);
        Check(NT_SUCCESS(Status));
        ActiveChild = Process;
        Check(Info.State == PsCreateSuccess);
        if (Index == 0)
        {
            CheckPrimaryToken(Process, ChildToken);
            NtClose(ChildToken);
        }
        Check(Info.SuccessState.SectionHandle && Info.SuccessState.FileHandle);
        Check(Info.SuccessState.UserProcessParametersNative != 0);
        Check(
            Info.SuccessState.ManifestDetected && Info.SuccessState.ManifestAddress && Info.SuccessState.ManifestSize);
        Check(Info.SuccessState.CurrentParameterFlags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED);
        Check(ImageInfo.SubSystemType == IMAGE_SUBSYSTEM_NATIVE && ImageInfo.TransferAddress);
        Check(Length == sizeof(ClientId));
        Check(NT_SUCCESS(NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
        Check(Basic.UniqueProcessId == (ULONG_PTR)ClientId.UniqueProcess);
        Check(Basic.InheritedFromUniqueProcessId == (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess);
        Check(NT_SUCCESS(
            NtQueryInformationProcess(Process, ProcessDefaultHardErrorMode, &ErrorMode, sizeof(ErrorMode), NULL)));
        Check(ErrorMode == SEM_FAILCRITICALERRORS);
        Check(NT_SUCCESS(NtQueryInformationProcess(Process, ProcessPriorityClass, &Priority, sizeof(Priority), NULL)));
        Check(Priority.PriorityClass == PROCESS_PRIORITY_CLASS_BELOW_NORMAL);
        Check((ULONG_PTR)Basic.PebBaseAddress == Info.SuccessState.PebAddressNative);
        Check(NT_SUCCESS(
            NtQueryInformationThread(Thread, ThreadBasicInformation, &ThreadInfo, sizeof(ThreadInfo), NULL)));
        Check(ThreadInfo.ClientId.UniqueThread == ClientId.UniqueThread && ThreadInfo.TebBaseAddress == Teb);
        Check(ThreadInfo.AffinityMask == Affinity.Mask);
        Check(NT_SUCCESS(NtQueryInformationThread(Thread, ThreadHideFromDebugger, &Hidden, sizeof(Hidden), NULL)));
        Check(Hidden == (Index == 0));
        if (Index != 1)
        {
            Check(NtWaitForSingleObject(Process, FALSE, &Zero) == STATUS_TIMEOUT);
            Check(NtWaitForSingleObject(Error, FALSE, &Zero) == STATUS_TIMEOUT);
            Check(NT_SUCCESS(NtResumeThread(Thread, &Count)) && Count == 1);
        }
        Timeout.QuadPart = -100000000LL;
        Check(NtWaitForSingleObject(Process, FALSE, &Timeout) == STATUS_SUCCESS);
        Check(NtWaitForSingleObject(Error, FALSE, &Zero) == STATUS_SUCCESS);
        Check(NT_SUCCESS(NtResetEvent(Error, NULL)));
        Check(NT_SUCCESS(NtQueryInformationProcess(Process, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
        Check(Basic.ExitStatus == 42);
        Status = NtWaitForSingleObject(Extra, FALSE, &Zero);
        Check(Status == (Index == 2 ? STATUS_SUCCESS : STATUS_TIMEOUT));
        NtClose(Info.SuccessState.SectionHandle);
        NtClose(Info.SuccessState.FileHandle);
        ActiveChild = NULL;
        NtClose(Process);
        NtClose(Thread);
        Check(CountHandles() == Before);
    }
    RtlDestroyProcessParameters(Params);
    NtClose(Input);
    NtClose(Output);
    NtClose(Error);
    NtClose(Extra);
    DbgPrint("ntuserprocess: passed %wZ\n", Image);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
#ifdef _M_AMD64
    ULONG_PTR EntrySp = (ULONG_PTR)_AddressOfReturnAddress();

    Check((EntrySp & 15) == 8);
    Check(EntrySp <= (ULONG_PTR)NtCurrentTeb()->NtTib.StackBase - 5 * sizeof(PVOID));
#endif
    Check(Peb == NtCurrentPeb());
    if (RtlEqualUnicodeString(&RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine, &Command, FALSE))
        Child(Peb->ProcessParameters);
    else
        Parent(Peb->ProcessParameters);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
