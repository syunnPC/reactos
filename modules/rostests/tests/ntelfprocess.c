/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native process creation from ELF images
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/elf/common.h>
#include <reactos/elf/reactos.h>

#ifdef _WIN64
#include <reactos/elf/elf64.h>
typedef Elf64_Ehdr ELF_HEADER;
typedef Elf64_Phdr PROGRAM_HEADER;
#else
#include <reactos/elf/elf32.h>
typedef Elf32_Ehdr ELF_HEADER;
typedef Elf32_Phdr PROGRAM_HEADER;
#endif

static HANDLE Child;
static WCHAR Command[] = L"ntelf.elf \"test value\" \x65e5\x672c\x8a9e \"\"";
static WCHAR Environment[] = L"NTELF_TEST=\x74b0\x5883\0";

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntelfprocess: line %d failed: %s\n", __LINE__, #Expression); \
        if (Child) NtTerminateProcess(Child, STATUS_UNSUCCESSFUL); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static VOID
ReadImage(HANDLE File, ULONGLONG Offset, PVOID Buffer, ULONG Size)
{
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Position;

    Position.QuadPart = Offset;
    Check(NtReadFile(File, NULL, NULL, NULL, &Io, Buffer, Size, &Position, NULL) == STATUS_SUCCESS);
    Check(Io.Information == Size);
}

static VOID
CheckData(HANDLE File, PROCESSINFOCLASS Class, ULONGLONG Offset, ULONG Size)
{
    ULONG Length = MAXULONG;
    PVOID Actual, Expected;

    if (!Size)
    {
        Check(NtQueryInformationProcess(Child, Class, NULL, 0, &Length) == STATUS_SUCCESS);
        Check(Length == 0);
        return;
    }

    Check(NtQueryInformationProcess(Child, Class, NULL, 0, &Length) == STATUS_INFO_LENGTH_MISMATCH);
    Check(Length == Size);
    Actual = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    Expected = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    Check(Actual && Expected);
    ReadImage(File, Offset, Expected, Size);
    Length = 0;
    Check(NtQueryInformationProcess(Child, Class, Actual, Size, &Length) == STATUS_SUCCESS);
    Check(Length == Size && RtlEqualMemory(Actual, Expected, Size));
    RtlFreeHeap(RtlGetProcessHeap(), 0, Expected);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Actual);
}

static VOID
CheckParameters(PRTL_USER_PROCESS_PARAMETERS Remote)
{
    RTL_USER_PROCESS_PARAMETERS Params;
    WCHAR Text[RTL_NUMBER_OF(Command)], Env[RTL_NUMBER_OF(Environment)];
    PWSTR Buffer;
    HANDLE Input;
    LARGE_INTEGER Zero = {0};

    Check(NT_SUCCESS(NtReadVirtualMemory(Child, Remote, &Params, sizeof(Params), NULL)));
    Check(Params.CommandLine.Length == sizeof(Command) - sizeof(WCHAR));
    Buffer = Params.CommandLine.Buffer;
    if (!(Params.Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED))
        Buffer = (PWSTR)((PUCHAR)Remote + (ULONG_PTR)Buffer);
    Check(NT_SUCCESS(NtReadVirtualMemory(Child, Buffer, Text, sizeof(Text), NULL)));
    Check(RtlEqualMemory(Text, Command, sizeof(Command)));
    Check(Params.EnvironmentSize == sizeof(Environment));
    Check(NT_SUCCESS(NtReadVirtualMemory(Child, Params.Environment, Env, sizeof(Env), NULL)));
    Check(RtlEqualMemory(Env, Environment, sizeof(Environment)));
    Check(Params.StandardOutput && Params.StandardError);
    Check(NT_SUCCESS(
        NtDuplicateObject(Child, Params.StandardInput, NtCurrentProcess(), &Input, 0, 0, DUPLICATE_SAME_ACCESS)));
    Check(NtWaitForSingleObject(Input, FALSE, &Zero) == STATUS_SUCCESS);
    NtClose(Input);
}

#if defined(_M_IX86) || defined(_M_AMD64)
static VOID
CheckContext(HANDLE Thread, BOOLEAN UseRtl, PVOID Entry, PPEB Peb)
{
    CONTEXT Context;

    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    Check(NT_SUCCESS(NtGetContextThread(Thread, &Context)));
#ifdef _M_AMD64
    if (UseRtl)
    {
        Check(Context.Rip == (ULONG_PTR)Entry && Context.Rcx == (ULONG_PTR)Peb);
    }
    else
    {
        Check(Context.Rip == (ULONG_PTR)RtlUserThreadStart);
        Check(Context.Rcx == (ULONG_PTR)Entry && Context.Rdx == (ULONG_PTR)Peb);
    }
#else
    if (UseRtl)
    {
        PPEB Argument;

        Check(Context.Eip == (ULONG_PTR)Entry);
        Check(NT_SUCCESS(
            NtReadVirtualMemory(Child, (PVOID *)(ULONG_PTR)Context.Esp + 1, &Argument, sizeof(Argument), NULL)));
        Check(Argument == Peb);
    }
    else
    {
        Check(Context.Eip == (ULONG_PTR)RtlUserThreadStart);
        Check(Context.Eax == (ULONG_PTR)Entry && Context.Ebx == (ULONG_PTR)Peb);
    }
#endif
}
#endif

static VOID
CheckProcess(HANDLE File, PUNICODE_STRING Path, BOOLEAN UseRtl, PULONG ExpectedExit)
{
    struct
    {
        SIZE_T TotalLength;
        PS_ATTRIBUTE Attributes[2];
    } List = {sizeof(List)};
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    RTL_USER_PROCESS_INFORMATION Created = {0};
    PROCESS_BASIC_INFORMATION Basic;
    SECTION_IMAGE_INFORMATION Image;
    ELF_IMAGE_INFORMATION Elf, Section;
    ELF_HEADER Header;
    PRTL_USER_PROCESS_PARAMETERS Params;
    UNICODE_STRING Line = RTL_CONSTANT_STRING(Command);
    HANDLE Input, Limited;
    PEB Peb;
    ULONG Length, SuspendCount;
    LARGE_INTEGER Timeout;
    NTSTATUS Status;

    Check(
        NT_SUCCESS(RtlCreateProcessParameters(&Params, Path, NULL, NULL, &Line, Environment, NULL, NULL, NULL, NULL)));
    Check(NT_SUCCESS(NtCreateEvent(&Input, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE)));
    Params->StandardInput = Input;
    Params->StandardOutput = NtCurrentPeb()->ProcessParameters->StandardOutput;
    Params->StandardError = Params->StandardOutput;
    if (UseRtl)
    {
        Status = RtlCreateUserProcess(
            Path, OBJ_CASE_INSENSITIVE, RtlNormalizeProcessParams(Params), NULL, NULL, NULL, FALSE, NULL, NULL,
            &Created);
    }
    else
    {
        Info.InitState.DetectManifest = TRUE;
        List.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
        List.Attributes[0].Size = Path->Length;
        List.Attributes[0].ValuePtr = Path->Buffer;
        List.Attributes[1].Attribute = PS_ATTRIBUTE_IMAGE_INFO;
        List.Attributes[1].Size = sizeof(Created.ImageInformation);
        List.Attributes[1].ValuePtr = &Created.ImageInformation;
        Status = NtCreateUserProcess(
            &Created.ProcessHandle, &Created.ThreadHandle, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, NULL, 0,
            THREAD_CREATE_FLAGS_CREATE_SUSPENDED, Params, &Info, (PPS_ATTRIBUTE_LIST)&List);
    }
    if (!NT_SUCCESS(Status))
        DbgPrint("ntelfprocess: %s failed with %lx\n", UseRtl ? "Rtl" : "Nt", Status);
    Check(NT_SUCCESS(Status));
    Child = Created.ProcessHandle;
    NtClose(Input);
    RtlDestroyProcessParameters(Params);

    Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check(NT_SUCCESS(NtReadVirtualMemory(Child, Basic.PebBaseAddress, &Peb, sizeof(Peb), NULL)));
    Check(Peb.ImageSubsystem == IMAGE_SUBSYSTEM_ELF && Peb.ImageBaseAddress);
    Check(!Peb.InheritedAddressSpace && !Peb.Ldr);
    CheckParameters(Peb.ProcessParameters);
    Check(NT_SUCCESS(NtDuplicateObject(NtCurrentProcess(), Child, NtCurrentProcess(), &Limited, SYNCHRONIZE, 0, 0)));
    Check(
        NtQueryInformationProcess(Limited, ProcessElfImageInformation, &Elf, sizeof(Elf), NULL) ==
        STATUS_ACCESS_DENIED);
    NtClose(Limited);
    Check(
        NtQueryInformationProcess(Child, ProcessElfImageInformation, &Elf, sizeof(Elf) - 1, NULL) ==
        STATUS_INFO_LENGTH_MISMATCH);
    Check(NtQueryInformationProcess(Child, ProcessElfImageInformation, &Elf, sizeof(Elf), &Length) == STATUS_SUCCESS);
    Check(Length == sizeof(Elf));
    if (!UseRtl)
    {
        Check(Info.State == PsCreateSuccess && !Info.SuccessState.ManifestDetected);
        Check(Info.SuccessState.PebAddressNative == (ULONG_PTR)Basic.PebBaseAddress);
        Check(NT_SUCCESS(NtQuerySection(
            Info.SuccessState.SectionHandle, SectionElfImageInformation, &Section, sizeof(Section), NULL)));
        Check(RtlEqualMemory(&Section, &Elf, sizeof(Elf)));
        NtClose(Info.SuccessState.SectionHandle);
        NtClose(Info.SuccessState.FileHandle);
    }

    ReadImage(File, 0, &Header, sizeof(Header));
    Check(IS_ELF(Header) && Header.e_entry == Elf.EntryPoint);
    Check(Header.e_type == Elf.Type && Header.e_machine == Elf.Machine);
    Check(Header.e_ident[EI_CLASS] == Elf.Class && Header.e_phoff == Elf.PhOffset);
    Check(Header.e_phentsize == sizeof(PROGRAM_HEADER) && Elf.PhEntSize == sizeof(PROGRAM_HEADER));
    Check(Header.e_phnum == Elf.PhNum);
    CheckData(File, ProcessElfProgramHeaders, Header.e_phoff, Header.e_phnum * sizeof(PROGRAM_HEADER));
    CheckData(File, ProcessElfInterpreter, Elf.InterpOffset, (ULONG)Elf.InterpSize);
    Check(Elf.Type == ET_DYN || (Elf.Type == ET_EXEC && Elf.ImageBase == (ULONG_PTR)Peb.ImageBaseAddress));
    Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessImageInformation, &Image, sizeof(Image), NULL)));
    Check(Image.SubSystemType == IMAGE_SUBSYSTEM_ELF && Image.Machine == IMAGE_FILE_MACHINE_NATIVE);
    Check(Image.MaximumStackSize >= max(0x100000, Elf.StackSize) && Image.CommittedStackSize);
    for (ULONG i = 0; i < Elf.PhNum; ++i)
    {
        PROGRAM_HEADER Ph;
        ReadImage(File, Elf.PhOffset + i * Elf.PhEntSize, &Ph, sizeof(Ph));
        if (Ph.p_type == PT_GNU_STACK)
            Check(Elf.StackSize == Ph.p_memsz && Elf.StackFlags == Ph.p_flags);
        if (Ph.p_type == PT_GNU_RELRO)
            Check(Elf.RelroAddress == Ph.p_vaddr && Elf.RelroSize == Ph.p_memsz);
    }
    Check(Image.ImageFileSize == min(Elf.ImageSize, MAXULONG));
    Check(Peb.ImageSubsystemMajorVersion == Image.SubSystemMajorVersion);
    Check(Peb.ImageSubsystemMinorVersion == Image.SubSystemMinorVersion);
    Check(Image.TransferAddress == (PUCHAR)Peb.ImageBaseAddress + (ULONG_PTR)(Header.e_entry - Elf.ImageBase));
    Check(RtlEqualMemory(&Image, &Created.ImageInformation, sizeof(Image)));

#if defined(_M_IX86) || defined(_M_AMD64)
    CheckContext(Created.ThreadHandle, UseRtl, Image.TransferAddress, Basic.PebBaseAddress);
#endif
    if (ExpectedExit)
    {
        Check(NT_SUCCESS(NtResumeThread(Created.ThreadHandle, &SuspendCount)));
        Check(SuspendCount == 1);
    }
    else
    {
        Check(NT_SUCCESS(NtTerminateProcess(Child, STATUS_SUCCESS)));
    }
    Timeout.QuadPart = -100000000;
    Check(NtWaitForSingleObject(Child, FALSE, &Timeout) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
    if (ExpectedExit)
    {
        if ((ULONG)Basic.ExitStatus != *ExpectedExit)
            DbgPrint("ntelfprocess: %s child exited with %lx\n", UseRtl ? "Rtl" : "Nt", Basic.ExitStatus);
        Check((ULONG)Basic.ExitStatus == *ExpectedExit);
    }
    NtClose(Created.ThreadHandle);
    NtClose(Child);
    Child = NULL;
}

static VOID
CheckNonImage(VOID)
{
    LARGE_INTEGER Size;
    HANDLE Section;

    Size.QuadPart = PAGE_SIZE;
    Check(NT_SUCCESS(
        NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, &Size, PAGE_EXECUTE_READWRITE, SEC_COMMIT, NULL)));
    Check(
        NtCreateProcessEx(&Child, PROCESS_ALL_ACCESS, NULL, NtCurrentProcess(), 0, Section, NULL, NULL, FALSE) ==
        STATUS_SECTION_NOT_IMAGE);
    NtClose(Section);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = RtlNormalizeProcessParams(Peb->ProcessParameters);
    ELF_IMAGE_INFORMATION Elf;
    UNICODE_STRING Path = Params->ImagePathName, Argument;
    PWSTR End = Params->CommandLine.Buffer + Params->CommandLine.Length / sizeof(WCHAR);
    PWSTR Start = End;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    ULONG ExitCode, *Expected = NULL;
    HANDLE File;

    CheckNonImage();
    Check(
        NtQueryInformationProcess(NtCurrentProcess(), ProcessElfImageInformation, &Elf, sizeof(Elf), NULL) ==
        STATUS_INVALID_IMAGE_FORMAT);
    while (Start > Params->CommandLine.Buffer && Start[-1] >= L'0' && Start[-1] <= L'9')
        --Start;
    if (Start != End && Start > Params->CommandLine.Buffer && Start[-1] == L' ')
    {
        RtlInitUnicodeString(&Argument, Start);
        Check(NT_SUCCESS(RtlUnicodeStringToInteger(&Argument, 10, &ExitCode)));
        Expected = &ExitCode;
    }

    while (Path.Length && Path.Buffer[Path.Length / sizeof(WCHAR) - 1] != L'\\')
        Path.Length -= sizeof(WCHAR);
    Check(Path.Length <= UNICODE_STRING_MAX_BYTES - sizeof(L"ntelf.elf"));
    Path.MaximumLength = Path.Length + sizeof(L"ntelf.elf");
    Path.Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Path.MaximumLength);
    Check(Path.Buffer != NULL);
    RtlCopyMemory(Path.Buffer, Params->ImagePathName.Buffer, Path.Length);
    Check(NT_SUCCESS(RtlAppendUnicodeToString(&Path, L"ntelf.elf")));
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Check(NT_SUCCESS(NtOpenFile(
        &File, FILE_READ_DATA | SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_DELETE,
        FILE_SYNCHRONOUS_IO_NONALERT)));
    CheckProcess(File, &Path, FALSE, Expected);
    CheckProcess(File, &Path, TRUE, Expected);
    NtClose(File);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Path.Buffer);
    DbgPrint("ntelfprocess: passed (%s)\n", Expected ? "executed" : "suspended");
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
