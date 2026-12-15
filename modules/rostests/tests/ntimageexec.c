/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native image emulator selection and process creation
 */

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/sefuncs.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>

#define ELF_RISCV 243
#define PE_RISCV32 0x5032
#define CODE_OFFSET 512
#define ARGUMENTS L"  \"\" \"\x65e5\x672c \x8a9e\" \"a\\\"b\" \"end \\\\\""

static UNICODE_STRING RootName =
    RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\ImageEmulators");
static UNICODE_STRING RuleName = RTL_CONSTANT_STRING(L"NtImageExecTest");
static UNICODE_STRING Command = RTL_CONSTANT_STRING(L"\"guest program\"" ARGUMENTS);
static UNICODE_STRING Options = RTL_CONSTANT_STRING(L"--abi \"\x8a66\x9a13 mode\" \"\" %IMAGE_TEST%");
static PUNICODE_STRING ExpectedOptions;
static WCHAR Environment[] = L"IMAGE_TEST=\x74b0\x5883\0";
static UNICODE_STRING Guest, Emulator;
static OBJECT_ATTRIBUTES FileAttributes;
static HANDLE RootKey, Rule, Child;
static BOOLEAN CreatedRoot, CreatedFile;

static VOID
Cleanup(VOID)
{
    if (Child)
        NtTerminateProcess(Child, STATUS_UNSUCCESSFUL);
    if (Rule)
        NtDeleteKey(Rule);
    if (CreatedRoot)
        NtDeleteKey(RootKey);
    if (CreatedFile)
        NtDeleteFile(&FileAttributes);
}

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntimageexec: line %d failed: %s\n", __LINE__, #Expression); \
        Cleanup(); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

/* RV32I ADDI and ECALL, using the Linux exit calling convention. */
static ULONG
Execute(PULONG Code, ULONG Count)
{
    ULONG Registers[32] = {0};
    ULONG i, Word, Rd;

    for (i = 0; i < Count; i++)
    {
        Word = Code[i];
        if (Word == 0x73)
        {
            Check(Registers[17] == 93);
            return Registers[10];
        }
        Check((Word & 0x707f) == 0x13);
        Rd = (Word >> 7) & 31;
        if (Rd)
            Registers[Rd] = Registers[(Word >> 15) & 31] + ((LONG)Word >> 20);
    }
    return STATUS_ILLEGAL_INSTRUCTION;
}

static VOID
RunEmulator(PRTL_USER_PROCESS_PARAMETERS Params)
{
    UNICODE_STRING Path;
    PWSTR Text = Params->CommandLine.Buffer;
    ULONG Code[4];
    LARGE_INTEGER Offset, Zero = {0};
    HANDLE File;
    IO_STATUS_BLOCK Io;
    OBJECT_ATTRIBUTES Attributes;
    static CHAR Message[] = "ntimageexec: RV32I\r\n";

    Check(*Text++ == L'"');
    Check(!wcsncmp(Text, Params->ImagePathName.Buffer, Params->ImagePathName.Length / sizeof(WCHAR)));
    Text += Params->ImagePathName.Length / sizeof(WCHAR);
    Check(*Text++ == L'"' && *Text++ == L' ');
    if (Params->RuntimeData.Length)
    {
        Check(!wcsncmp(Text, Options.Buffer, Options.Length / sizeof(WCHAR)));
        Text += Options.Length / sizeof(WCHAR);
        Check(*Text++ == L' ');
    }
    Check(*Text++ == L'"');
    Path.Buffer = Text;
    Text = wcschr(Path.Buffer, L'"');
    Check(Text && !wcscmp(Text + 1, ARGUMENTS));
    Path.MaximumLength = Path.Length = (Text - Path.Buffer) * sizeof(WCHAR);
    Check(RtlEqualUnicodeString(&Path, &Params->WindowTitle, FALSE));
    Check(RtlEqualUnicodeString(&Params->CurrentDirectory.DosPath, &Params->ShellInfo, FALSE));
    Check(Params->EnvironmentSize == sizeof(Environment));
    Check(RtlEqualMemory(Params->Environment, Environment, sizeof(Environment)));
    Check(NtWaitForSingleObject(Params->StandardInput, FALSE, &Zero) == STATUS_SUCCESS);
    Check(NT_SUCCESS(NtSetEvent(Params->StandardError, NULL)));

    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Check(NT_SUCCESS(NtOpenFile(
        &File, FILE_READ_DATA | SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT)));
    Offset.QuadPart = CODE_OFFSET;
    Check(NT_SUCCESS(NtReadFile(File, NULL, NULL, NULL, &Io, Code, sizeof(Code), &Offset, NULL)));
    Check(Io.Information == sizeof(Code));
    NtClose(File);
    Check(NT_SUCCESS(
        NtWriteFile(Params->StandardOutput, NULL, NULL, NULL, &Io, Message, sizeof(Message) - 1, NULL, NULL)));
    NtTerminateProcess(NtCurrentProcess(), Execute(Code, RTL_NUMBER_OF(Code)));
}

static VOID
SetValue(PCWSTR Name, ULONG Type, PVOID Data, ULONG Size)
{
    UNICODE_STRING Value;

    RtlInitUnicodeString(&Value, Name);
    Check(NT_SUCCESS(NtSetValueKey(Rule, &Value, 0, Type, Data, Size)));
}

static VOID
SetNumber(PCWSTR Name, ULONG Number)
{
    SetValue(Name, REG_DWORD, &Number, sizeof(Number));
}

static VOID
Register(VOID)
{
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Key;
    ULONG Disposition;

    InitializeObjectAttributes(&Attributes, &RuleName, OBJ_CASE_INSENSITIVE, RootKey, NULL);
    Check(NT_SUCCESS(NtCreateKey(&Key, KEY_ALL_ACCESS, &Attributes, 0, NULL, REG_OPTION_VOLATILE, &Disposition)));
    Check(Disposition == REG_CREATED_NEW_KEY);
    Rule = Key;
    SetValue(L"Emulator", REG_SZ, Emulator.Buffer, Emulator.Length + sizeof(WCHAR));
}

static VOID
Unregister(VOID)
{
    Check(NT_SUCCESS(NtDeleteKey(Rule)));
    NtClose(Rule);
    Rule = NULL;
}

static VOID
WriteGuest(ULONG Format, ULONG Result, BOOLEAN BigEndian)
{
    ULONG Image[256] = {0};
    PULONG Code = Image + CODE_OFFSET / sizeof(ULONG);
    HANDLE File;
    IO_STATUS_BLOCK Io;

    if (Format == PE_RISCV32)
    {
        PIMAGE_DOS_HEADER Dos = (PVOID)Image;
        PIMAGE_NT_HEADERS32 Nt = (PVOID)(Dos + 1);
        PIMAGE_SECTION_HEADER Text = (PVOID)(Nt + 1);

        Dos->e_magic = IMAGE_DOS_SIGNATURE;
        Dos->e_lfanew = sizeof(*Dos);
        Nt->Signature = IMAGE_NT_SIGNATURE;
        Nt->FileHeader.Machine = Format;
        Nt->FileHeader.NumberOfSections = 1;
        Nt->FileHeader.SizeOfOptionalHeader = sizeof(Nt->OptionalHeader);
        Nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_32BIT_MACHINE;
        Nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
        Nt->OptionalHeader.ImageBase = 0x400000;
        Nt->OptionalHeader.AddressOfEntryPoint = 4096;
        Nt->OptionalHeader.SectionAlignment = 4096;
        Nt->OptionalHeader.FileAlignment = CODE_OFFSET;
        Nt->OptionalHeader.SizeOfHeaders = CODE_OFFSET;
        Nt->OptionalHeader.SizeOfImage = 8192;
        Nt->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_NATIVE;
        Text->VirtualAddress = 4096;
        Text->PointerToRawData = CODE_OFFSET;
        Text->Misc.VirtualSize = Text->SizeOfRawData = CODE_OFFSET;
        Text->Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;
    }
    else if (Format == ELF_RISCV)
    {
        Elf32_Ehdr *Header = (PVOID)Image;
        Elf32_Phdr *Load = (PVOID)(Header + 1);

        RtlCopyMemory(Header->e_ident, ELFMAG, SELFMAG);
        Header->e_ident[EI_CLASS] = ELFCLASS32;
        Header->e_ident[EI_DATA] = ELFDATA2LSB;
        Header->e_ident[EI_VERSION] = Header->e_version = EV_CURRENT;
        Header->e_type = ET_EXEC;
        Header->e_machine = Format;
        Header->e_ehsize = Header->e_phoff = sizeof(*Header);
        Header->e_phnum = 1;
        Header->e_phentsize = sizeof(*Load);
        Load->p_type = PT_LOAD;
        Load->p_vaddr = 0x400000;
        Load->p_filesz = Load->p_memsz = sizeof(Image);
        Load->p_flags = PF_R | PF_X;
        Load->p_align = 4096;
        Header->e_entry = Load->p_vaddr + CODE_OFFSET;
        if (BigEndian)
        {
            /* RISC-V instruction parcels remain little-endian. */
            Header->e_ident[EI_DATA] = ELFDATA2MSB;
            Header->e_type = RtlUshortByteSwap(Header->e_type);
            Header->e_machine = RtlUshortByteSwap(Header->e_machine);
            Header->e_version = RtlUlongByteSwap(Header->e_version);
            Header->e_ehsize = RtlUshortByteSwap(Header->e_ehsize);
            Header->e_phoff = RtlUlongByteSwap(Header->e_phoff);
            Header->e_phnum = RtlUshortByteSwap(Header->e_phnum);
            Header->e_phentsize = RtlUshortByteSwap(Header->e_phentsize);
            Header->e_entry = RtlUlongByteSwap(Header->e_entry);
            Load->p_type = RtlUlongByteSwap(Load->p_type);
            Load->p_vaddr = RtlUlongByteSwap(Load->p_vaddr);
            Load->p_filesz = Load->p_memsz = RtlUlongByteSwap(Load->p_filesz);
            Load->p_flags = RtlUlongByteSwap(Load->p_flags);
            Load->p_align = RtlUlongByteSwap(Load->p_align);
        }
    }
    else
    {
        Image[17] = 0x1234abcd;
    }
    Code[0] = ((Result + 16) << 20) | 0x513; /* addi a0, zero, result+16 */
    Code[1] = 0xff050513; /* addi a0, a0, -16 */
    Code[2] = 0x05d00893; /* addi a7, zero, 93 */
    Code[3] = 0x00000073; /* ecall */

    Check(NT_SUCCESS(NtCreateFile(
        &File, FILE_WRITE_DATA | SYNCHRONIZE, &FileAttributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE,
        FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)));
    CreatedFile = TRUE;
    Check(NT_SUCCESS(NtWriteFile(File, NULL, NULL, NULL, &Io, Image, sizeof(Image), NULL, NULL)));
    Check(Io.Information == sizeof(Image));
    NtClose(File);
}

static VOID
RemoveGuest(VOID)
{
    Check(NT_SUCCESS(NtDeleteFile(&FileAttributes)));
    CreatedFile = FALSE;
}

static ULONG
HandleCount(VOID)
{
    ULONG Count;

    Check(NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessHandleCount, &Count, sizeof(Count), NULL)));
    return Count;
}

static NTSTATUS
CheckDirectCreate(PS_CREATE_STATE Expected)
{
    PS_ATTRIBUTE_LIST List = {sizeof(List)};
    PS_CREATE_INFO Info = {sizeof(Info), PsCreateInitialState};
    HANDLE Process = NULL, Thread = NULL;
    ULONG Count = HandleCount();
    NTSTATUS Status;

    List.Attributes[0].Attribute = PS_ATTRIBUTE_IMAGE_NAME;
    List.Attributes[0].Size = Guest.Length;
    List.Attributes[0].ValuePtr = Guest.Buffer;
    Status = NtCreateUserProcess(
        &Process, &Thread, PROCESS_ALL_ACCESS, THREAD_ALL_ACCESS, NULL, NULL, 0, THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
        NULL, &Info, &List);
    Check(!NT_SUCCESS(Status) && !Process && !Thread && Info.State == Expected);
    if (Info.State == PsCreateFailOnSectionCreate)
        Check(NT_SUCCESS(NtClose(Info.FailSection.FileHandle)));
    Check(Count == HandleCount());
    return Status;
}

static LUID
AuthenticationId(HANDLE Process)
{
    HANDLE Token;
    TOKEN_STATISTICS Statistics;
    ULONG Size;

    Check(NT_SUCCESS(NtOpenProcessToken(Process, TOKEN_QUERY, &Token)));
    Check(NT_SUCCESS(NtQueryInformationToken(Token, TokenStatistics, &Statistics, sizeof(Statistics), &Size)));
    NtClose(Token);
    return Statistics.AuthenticationId;
}

static NTSTATUS
Launch(BOOLEAN Normalize, ULONG Expected)
{
    RTL_USER_PROCESS_INFORMATION Info = {sizeof(Info)};
    PROCESS_BASIC_INFORMATION Basic;
    PRTL_USER_PROCESS_PARAMETERS Params;
    PRTL_USER_PROCESS_PARAMETERS Parent = NtCurrentPeb()->ProcessParameters;
    HANDLE Input, Error;
    LARGE_INTEGER Timeout, Zero = {0};
    ULONG Count = HandleCount(), Suspended;
    PVOID Snapshot;
    NTSTATUS Status;

    Check(NT_SUCCESS(RtlCreateProcessParameters(
        &Params, &Guest, NULL, NULL, &Command, Environment, &Guest, NULL, &Parent->CurrentDirectory.DosPath,
        ExpectedOptions)));
    Check(NT_SUCCESS(NtCreateEvent(&Input, EVENT_ALL_ACCESS, NULL, NotificationEvent, TRUE)));
    Check(NT_SUCCESS(NtCreateEvent(&Error, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE)));
    Params->StandardInput = Input;
    Params->StandardOutput = Parent->StandardOutput;
    Params->StandardError = Error;
    if (Normalize)
        RtlNormalizeProcessParams(Params);
    Snapshot = RtlAllocateHeap(RtlGetProcessHeap(), 0, Params->Length);
    Check(Snapshot);
    RtlCopyMemory(Snapshot, Params, Params->Length);
    Status = RtlCreateUserProcess(&Guest, OBJ_CASE_INSENSITIVE, Params, NULL, NULL, NULL, FALSE, NULL, NULL, &Info);
    if (NT_SUCCESS(Status))
        Child = Info.ProcessHandle;
    if (Expected)
    {
        if (!NT_SUCCESS(Status))
            DbgPrint("ntimageexec: launch failed %lx\n", Status);
        Check(NT_SUCCESS(Status));
        Check(RtlEqualMemory(Snapshot, Params, Params->Length));
        Check(Info.ImageInformation.Machine == IMAGE_FILE_MACHINE_NATIVE);
    }
    else
        Check(!NT_SUCCESS(Status));
    RtlFreeHeap(RtlGetProcessHeap(), 0, Snapshot);
    RtlDestroyProcessParameters(Params);
    NtClose(Input);

    if (Child)
    {
        LUID ParentId = AuthenticationId(NtCurrentProcess());
        LUID ChildId = AuthenticationId(Child);

        Check(RtlEqualLuid(&ParentId, &ChildId));
        Check(NT_SUCCESS(NtResumeThread(Info.ThreadHandle, &Suspended)) && Suspended == 1);
        Timeout.QuadPart = -100000000;
        Check(NtWaitForSingleObject(Child, FALSE, &Timeout) == STATUS_SUCCESS);
        Check(NT_SUCCESS(NtQueryInformationProcess(Child, ProcessBasicInformation, &Basic, sizeof(Basic), NULL)));
        Check(Basic.ExitStatus == Expected);
        Check(NtWaitForSingleObject(Error, FALSE, &Zero) == STATUS_SUCCESS);
        NtClose(Info.ThreadHandle);
        NtClose(Child);
        Child = NULL;
    }
    NtClose(Error);
    Check(Count == HandleCount());
    return Status;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = Peb->ProcessParameters;
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Dll[] = L"\\SystemRoot\\System32\\ntdll.dll";
    WCHAR Missing[] = L"\\SystemRoot\\System32\\ntimageexec-missing.exe";
    ULONG Disposition, Magic = 0x123400cd, Mask = 0xffff00ff;
    ULONGLONG Offset = 17 * sizeof(ULONG);
    NTSTATUS Original;

    if (Params->CommandLine.Length && wcsstr(Params->CommandLine.Buffer, ARGUMENTS))
        RunEmulator(Params);

    Emulator = Params->ImagePathName;
    Guest.MaximumLength = UNICODE_STRING_MAX_BYTES;
    Guest.Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Guest.MaximumLength);
    Check(Guest.Buffer);
    RtlCopyUnicodeString(&Guest, &Emulator);
    Check(NT_SUCCESS(RtlAppendUnicodeToString(&Guest, L" \x8a66\x9a13.rv")));
    InitializeObjectAttributes(&FileAttributes, &Guest, OBJ_CASE_INSENSITIVE, NULL, NULL);
    InitializeObjectAttributes(&Attributes, &RootName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Check(NT_SUCCESS(NtCreateKey(&RootKey, KEY_ALL_ACCESS, &Attributes, 0, NULL, REG_OPTION_VOLATILE, &Disposition)));
    CreatedRoot = Disposition == REG_CREATED_NEW_KEY;

    WriteGuest(0, 42, FALSE);
    Original = Launch(FALSE, 0);
    Register();
    SetValue(L"Offset", REG_QWORD, &Offset, sizeof(Offset));
    SetValue(L"Magic", REG_BINARY, &Magic, sizeof(Magic));
    Check(Launch(TRUE, 0) == Original);
    SetValue(L"Mask", REG_BINARY, &Mask, sizeof(Mask) - 1);
    Check(Launch(FALSE, 0) == Original);
    SetValue(L"Mask", REG_BINARY, &Mask, sizeof(Mask));
    SetValue(L"Emulator", REG_SZ, Missing, sizeof(Missing));
    Check(Launch(FALSE, 0) == STATUS_OBJECT_NAME_NOT_FOUND);
    SetValue(L"Emulator", REG_SZ, Dll, sizeof(Dll));
    Check(Launch(FALSE, 0) == STATUS_INVALID_IMAGE_FORMAT);
    SetValue(L"Emulator", REG_SZ, Guest.Buffer, Guest.Length + sizeof(WCHAR));
    Check(Launch(FALSE, 0) == Original);
    SetValue(L"Emulator", REG_SZ, Emulator.Buffer, Emulator.Length + sizeof(WCHAR));
    Check(CheckDirectCreate(PsCreateFailOnSectionCreate) == Original);
    Launch(TRUE, 42);
    Unregister();
    Check(Launch(FALSE, 0) == Original);
    RemoveGuest();

    WriteGuest(ELF_RISCV, 63, FALSE);
    Original = Launch(FALSE, 0);
    Register();
    SetNumber(L"ElfMachine", ELF_RISCV);
    SetNumber(L"ElfClass", ELFCLASS64);
    SetNumber(L"ElfData", ELFDATA2LSB);
    Check(Launch(TRUE, 0) == Original);
    SetNumber(L"ElfClass", ELFCLASS32);
    SetNumber(L"ElfData", ELFDATA2MSB);
    Check(Launch(FALSE, 0) == Original);
    SetNumber(L"ElfData", ELFDATA2LSB);
    SetValue(L"Emulator", REG_SZ, Guest.Buffer, Guest.Length + sizeof(WCHAR));
    Check(Launch(TRUE, 0) == STATUS_INVALID_IMAGE_FORMAT);
    SetValue(L"Emulator", REG_SZ, Emulator.Buffer, Emulator.Length + sizeof(WCHAR));
    Check(CheckDirectCreate(PsCreateFailMachineMismatch) == STATUS_INVALID_IMAGE_FORMAT);
    Launch(FALSE, 63);
    Unregister();
    Check(Launch(TRUE, 0) == Original);
    RemoveGuest();

    WriteGuest(ELF_RISCV, 74, TRUE);
    Register();
    SetNumber(L"ElfMachine", ELF_RISCV);
    SetNumber(L"ElfClass", ELFCLASS32);
    SetNumber(L"ElfData", ELFDATA2MSB);
    SetValue(L"Arguments", REG_SZ, Options.Buffer, Options.Length + sizeof(WCHAR));
    ExpectedOptions = &Options;
    Launch(TRUE, 74);
    ExpectedOptions = NULL;
    Unregister();
    RemoveGuest();

    WriteGuest(PE_RISCV32, 87, FALSE);
    Register();
    SetNumber(L"PeMachine", PE_RISCV32);
    SetValue(L"Arguments", REG_SZ, L"", sizeof(WCHAR));
    Check(CheckDirectCreate(PsCreateFailMachineMismatch) == STATUS_INVALID_IMAGE_FORMAT);
    Launch(TRUE, 87);
    Unregister();
    RemoveGuest();

    if (CreatedRoot)
        Check(NT_SUCCESS(NtDeleteKey(RootKey)));
    NtClose(RootKey);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Guest.Buffer);
    DbgPrint("ntimageexec: passed\n");
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
