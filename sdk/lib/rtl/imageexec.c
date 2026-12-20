/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native image execution and registered image interpreters
 */

#include <rtl.h>
#include <ndk/cmfuncs.h>
#define NT_EMULATOR_INTERNAL
#include <reactos/emulator.h>

#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>
#include <reactos/elf/reactos.h>

#define TAG_IMAGE_EMULATOR 'umER'

static NTSTATUS
RtlpOpenImage(PUNICODE_STRING Path, ULONG Attributes, PHANDLE File)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK Io;

    InitializeObjectAttributes(&ObjectAttributes, Path, Attributes & (OBJ_CASE_INSENSITIVE | OBJ_INHERIT), NULL, NULL);
    return ZwOpenFile(
        File, SYNCHRONIZE | FILE_EXECUTE | FILE_READ_DATA, &ObjectAttributes, &Io, FILE_SHARE_DELETE | FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
}

static BOOLEAN
RtlpReadImage(HANDLE File, LONGLONG Offset, PVOID Buffer, ULONG Size)
{
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Position;

    Position.QuadPart = Offset;
    return NT_SUCCESS(ZwReadFile(File, NULL, NULL, NULL, &Io, Buffer, Size, &Position, NULL)) && Io.Information == Size;
}

static NTSTATUS
RtlpReadImageValue(HANDLE Key, PCWSTR Name, PKEY_VALUE_PARTIAL_INFORMATION *Value)
{
    UNICODE_STRING String;
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    ULONG Size;
    NTSTATUS Status;

    RtlInitUnicodeString(&String, Name);
    Status = ZwQueryValueKey(Key, &String, KeyValuePartialInformation, NULL, 0, &Size);
    if (Status != STATUS_BUFFER_TOO_SMALL && Status != STATUS_BUFFER_OVERFLOW)
        return Status;

    Info = RtlpAllocateMemory(Size, TAG_IMAGE_EMULATOR);
    if (!Info)
        return STATUS_NO_MEMORY;
    Status = ZwQueryValueKey(Key, &String, KeyValuePartialInformation, Info, Size, &Size);
    if (NT_SUCCESS(Status))
        *Value = Info;
    else
        RtlpFreeMemory(Info, TAG_IMAGE_EMULATOR);
    return Status;
}

static NTSTATUS
RtlpReadImageNumber(HANDLE Key, PCWSTR Name, PULONGLONG Number, BOOLEAN Wide)
{
    UNICODE_STRING String;
    ULONG Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) / sizeof(ULONG) + 2];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    ULONG Size;
    NTSTATUS Status;

    RtlInitUnicodeString(&String, Name);
    Status = ZwQueryValueKey(Key, &String, KeyValuePartialInformation, Info, sizeof(Buffer), &Size);
    if (!NT_SUCCESS(Status))
        return Status;
    if ((Info->Type != REG_DWORD || Info->DataLength != sizeof(ULONG)) &&
        (!Wide || Info->Type != REG_QWORD || Info->DataLength != sizeof(ULONGLONG)))
        return STATUS_OBJECT_TYPE_MISMATCH;
    *Number = 0;
    RtlCopyMemory(Number, Info->Data, Info->DataLength);
    return STATUS_SUCCESS;
}

static BOOLEAN
RtlpMatchImageMagic(HANDLE Key, HANDLE File)
{
    PKEY_VALUE_PARTIAL_INFORMATION Magic, Mask = NULL;
    ULONGLONG Offset = 0;
    PUCHAR Data;
    ULONG i;
    BOOLEAN Match = FALSE;
    NTSTATUS Status;

    Status = RtlpReadImageNumber(Key, L"Offset", &Offset, TRUE);
    if ((!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND) ||
        !NT_SUCCESS(RtlpReadImageValue(Key, L"Magic", &Magic)))
        return FALSE;
    if (Magic->Type != REG_BINARY || !Magic->DataLength || Offset > MAXLONGLONG - Magic->DataLength)
        goto Cleanup;

    Status = RtlpReadImageValue(Key, L"Mask", &Mask);
    if (Status != STATUS_OBJECT_NAME_NOT_FOUND &&
        (!NT_SUCCESS(Status) || Mask->Type != REG_BINARY || Mask->DataLength != Magic->DataLength))
        goto Cleanup;

    Data = RtlpAllocateMemory(Magic->DataLength, TAG_IMAGE_EMULATOR);
    if (Data)
    {
        if (RtlpReadImage(File, Offset, Data, Magic->DataLength))
        {
            for (i = 0; i < Magic->DataLength; ++i)
            {
                if ((Data[i] ^ Magic->Data[i]) & (Mask ? Mask->Data[i] : 0xff))
                    break;
            }
            Match = i == Magic->DataLength;
        }
        RtlpFreeMemory(Data, TAG_IMAGE_EMULATOR);
    }

Cleanup:
    if (Mask)
        RtlpFreeMemory(Mask, TAG_IMAGE_EMULATOR);
    RtlpFreeMemory(Magic, TAG_IMAGE_EMULATOR);
    return Match;
}

/* SEC_IMAGE may have rejected a foreign optional header or address width. */
static VOID
RtlpIdentifyImage(HANDLE File, PNT_EMULATOR_INFO Info)
{
    IMAGE_DOS_HEADER Dos;
    IMAGE_NT_HEADERS32 Nt;
    Elf32_Ehdr Header;

    if (RtlpReadImage(File, 0, &Dos, sizeof(Dos)) && Dos.e_magic == IMAGE_DOS_SIGNATURE && Dos.e_lfanew >= 0 &&
        RtlpReadImage(File, Dos.e_lfanew, &Nt, FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader)) &&
        Nt.Signature == IMAGE_NT_SIGNATURE)
    {
        Info->GuestFormat = NT_EMULATOR_FORMAT_PE;
        Info->GuestMachine = Nt.FileHeader.Machine;
    }
    else if (
        RtlpReadImage(File, 0, &Header, RTL_SIZEOF_THROUGH_FIELD(Elf32_Ehdr, e_machine)) && IS_ELF(Header) &&
        (Header.e_ident[EI_CLASS] == ELFCLASS32 || Header.e_ident[EI_CLASS] == ELFCLASS64) &&
        (Header.e_ident[EI_DATA] == ELFDATA2LSB || Header.e_ident[EI_DATA] == ELFDATA2MSB))
    {
        Info->GuestFormat = NT_EMULATOR_FORMAT_ELF;
        Info->GuestClass = Header.e_ident[EI_CLASS];
        Info->GuestData = Header.e_ident[EI_DATA];
        Info->GuestMachine = Info->GuestData == ELFDATA2MSB ? RtlUshortByteSwap(Header.e_machine) : Header.e_machine;
    }
}

static BOOLEAN
RtlpMatchImage(HANDLE Key, HANDLE File, PNT_EMULATOR_INFO Info)
{
    ULONGLONG Machine, Class, Data;
    NTSTATUS Status;

    Status = RtlpReadImageNumber(Key, L"PeMachine", &Machine, FALSE);
    if (NT_SUCCESS(Status))
        return Info->GuestFormat == NT_EMULATOR_FORMAT_PE && Machine == Info->GuestMachine;
    if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return FALSE;

    Status = RtlpReadImageNumber(Key, L"ElfMachine", &Machine, FALSE);
    if (NT_SUCCESS(Status))
    {
        return Info->GuestFormat == NT_EMULATOR_FORMAT_ELF && Info->GuestMachine == Machine &&
               NT_SUCCESS(RtlpReadImageNumber(Key, L"ElfClass", &Class, FALSE)) && Info->GuestClass == Class &&
               NT_SUCCESS(RtlpReadImageNumber(Key, L"ElfData", &Data, FALSE)) && Info->GuestData == Data;
    }
    return Status == STATUS_OBJECT_NAME_NOT_FOUND && RtlpMatchImageMagic(Key, File);
}

static NTSTATUS
RtlpReadImageString(HANDLE Key, PCWSTR Name, PUNICODE_STRING String)
{
    PKEY_VALUE_PARTIAL_INFORMATION Info;
    NTSTATUS Status;
    PWSTR Text;
    ULONG Count;

    Status = RtlpReadImageValue(Key, Name, &Info);
    if (!NT_SUCCESS(Status))
        return Status;
    Text = (PWSTR)Info->Data;
    Count = Info->DataLength / sizeof(WCHAR);
    if (Info->Type != REG_SZ || !Count || Info->DataLength > UNICODE_STRING_MAX_BYTES ||
        Info->DataLength % sizeof(WCHAR) || Text[Count - 1] || wcslen(Text) != Count - 1)
        Status = STATUS_INVALID_PARAMETER;
    else if (!RtlCreateUnicodeString(String, Text))
        Status = STATUS_NO_MEMORY;
    RtlpFreeMemory(Info, TAG_IMAGE_EMULATOR);
    return Status;
}

/* Replace argv[0] with the resolved target. Leave all following text verbatim. */
static UNICODE_STRING
RtlpImageArguments(PRTL_USER_PROCESS_PARAMETERS Params, PUNICODE_STRING Path)
{
    UNICODE_STRING Line = Params->CommandLine, Image = Params->ImagePathName;
    BOOLEAN Quoted = FALSE;
    USHORT i, Count = Line.Length / sizeof(WCHAR);

    if (!Count)
        return Line;
    /* RtlCreateProcessParameters defaults to the unquoted image name. */
    if (RtlEqualUnicodeString(&Line, Path, FALSE) || RtlEqualUnicodeString(&Line, &Image, FALSE))
        i = Count;
    else
    {
        i = 0;
        while (i < Count && (Line.Buffer[i] == L' ' || Line.Buffer[i] == L'\t'))
            ++i;
        for (; i < Count; ++i)
        {
            if (Line.Buffer[i] == L'"')
                Quoted = !Quoted;
            else if (!Quoted && (Line.Buffer[i] == L' ' || Line.Buffer[i] == L'\t'))
                break;
        }
    }
    Line.Buffer += i;
    Line.Length -= i * sizeof(WCHAR);
    Line.MaximumLength = Line.Length;
    return Line;
}

/* Backslashes preceding a literal quote or the closing quote must be doubled. */
static ULONG
RtlpQuoteImagePath(PUNICODE_STRING Path, PWSTR Output)
{
    ULONG i, Slashes = 0, Length = 0;
    WCHAR Ch;

    for (i = 0; i <= Path->Length / sizeof(WCHAR); ++i)
    {
        Ch = i == Path->Length / sizeof(WCHAR) ? L'"' : Path->Buffer[i];
        if (Ch == L'\\')
        {
            ++Slashes;
            continue;
        }
        if (Ch == L'"')
            Slashes = 2 * Slashes + (i != Path->Length / sizeof(WCHAR));
        while (Slashes)
        {
            if (Output)
                Output[Length] = L'\\';
            ++Length;
            --Slashes;
        }
        if (Output)
            Output[Length] = Ch;
        ++Length;
    }
    return Length * sizeof(WCHAR);
}

NTSTATUS NTAPI
RtlpEmulatorParameters(PRTL_USER_PROCESS_PARAMETERS Params, PUNICODE_STRING Path, PRTL_IMAGE_EMULATOR Emulator)
{
    UNICODE_STRING Arguments = {0};
    PUNICODE_STRING Options = &Emulator->Startup.Info.EmulatorArguments;
    PUNICODE_STRING Line = &Emulator->CommandLine;
    ULONG Size;
    PWSTR Buffer;

    if (Params)
        Arguments = RtlpImageArguments(Params, Path);
    Size = Emulator->Wrapper.Length + RtlpQuoteImagePath(Path, NULL) + Arguments.Length + sizeof(L"\"\" \"");

    if (Options->Length)
        Size += Options->Length + sizeof(WCHAR);
    if (Size > UNICODE_STRING_MAX_BYTES)
        return STATUS_NAME_TOO_LONG;
    Buffer = RtlpAllocateStringMemory(Size, TAG_USTR);
    if (!Buffer)
        return STATUS_NO_MEMORY;

    RtlInitEmptyUnicodeString(Line, Buffer, Size);
    RtlAppendUnicodeToString(Line, L"\"");
    RtlAppendUnicodeStringToString(Line, &Emulator->Wrapper);
    RtlAppendUnicodeToString(Line, L"\" ");
    if (Options->Length)
    {
        RtlAppendUnicodeStringToString(Line, Options);
        RtlAppendUnicodeToString(Line, L" ");
    }
    RtlAppendUnicodeToString(Line, L"\"");
    Line->Length += RtlpQuoteImagePath(Path, Buffer + Line->Length / sizeof(WCHAR));
    RtlAppendUnicodeStringToString(Line, &Arguments);
    Buffer[Line->Length / sizeof(WCHAR)] = UNICODE_NULL;
    return STATUS_SUCCESS;
}

typedef struct _RTL_IMAGE_RULE
{
    LIST_ENTRY Link;
    ULONG Priority;
    HANDLE Key;
    UNICODE_STRING Name;
} RTL_IMAGE_RULE, *PRTL_IMAGE_RULE;

static NTSTATUS
RtlpCollectImageRules(HANDLE Root, ULONG Attributes, HANDLE File, PNT_EMULATOR_INFO Info, PLIST_ENTRY Rules)
{
    ULONG Buffer[(sizeof(KEY_BASIC_INFORMATION) + 256 * sizeof(WCHAR)) / sizeof(ULONG)];
    PKEY_BASIC_INFORMATION Basic = (PVOID)Buffer;
    OBJECT_ATTRIBUTES Object;
    HANDLE Key;
    ULONG Index, Size;
    ULONGLONG Priority;
    UNICODE_STRING Name;
    PRTL_IMAGE_RULE Rule, Other;
    PLIST_ENTRY Link;
    NTSTATUS Status;

    InitializeObjectAttributes(&Object, &Name, Attributes, Root, NULL);
    for (Index = 0;; ++Index)
    {
        Status = ZwEnumerateKey(Root, Index, KeyBasicInformation, Basic, sizeof(Buffer), &Size);
        if (Status == STATUS_NO_MORE_ENTRIES)
            return STATUS_SUCCESS;
        if (!NT_SUCCESS(Status))
            return Status;
        Name.Buffer = Basic->Name;
        Name.MaximumLength = Name.Length = Basic->NameLength;
        if (!NT_SUCCESS(ZwOpenKey(&Key, KEY_QUERY_VALUE, &Object)))
            continue;
        if (!RtlpMatchImage(Key, File, Info))
        {
            ZwClose(Key);
            continue;
        }
        if (!NT_SUCCESS(RtlpReadImageNumber(Key, L"Priority", &Priority, FALSE)))
            Priority = MAXULONG;

        Rule = RtlpAllocateMemory(sizeof(*Rule) + Name.Length + sizeof(WCHAR), TAG_IMAGE_EMULATOR);
        if (!Rule)
        {
            ZwClose(Key);
            return STATUS_NO_MEMORY;
        }
        Rule->Key = Key;
        Rule->Priority = (ULONG)Priority;
        RtlInitEmptyUnicodeString(&Rule->Name, (PWSTR)(Rule + 1), Name.Length + sizeof(WCHAR));
        RtlCopyUnicodeString(&Rule->Name, &Name);
        for (Link = Rules->Flink; Link != Rules; Link = Link->Flink)
        {
            Other = CONTAINING_RECORD(Link, RTL_IMAGE_RULE, Link);
            if (Rule->Priority < Other->Priority ||
                (Rule->Priority == Other->Priority && RtlCompareUnicodeString(&Name, &Other->Name, TRUE) < 0))
                break;
        }
        InsertTailList(Link, &Rule->Link);
    }
}

VOID NTAPI
RtlpFreeImageEmulator(PRTL_IMAGE_EMULATOR Emulator)
{
    if (Emulator->File)
        ZwClose(Emulator->File);
    if (Emulator->Section)
        ZwClose(Emulator->Section);
    RtlFreeUnicodeString(&Emulator->Wrapper);
    RtlFreeUnicodeString(&Emulator->CommandLine);
    RtlFreeUnicodeString(&Emulator->Startup.DllPath);
    RtlFreeUnicodeString(&Emulator->Startup.Info.RuleName);
    RtlFreeUnicodeString(&Emulator->Startup.Info.EmulatorArguments);
    RtlZeroMemory(Emulator, sizeof(*Emulator));
}

static NTSTATUS
RtlpEmulatorPath(HANDLE Key, PCWSTR Name, PUNICODE_STRING Path)
{
    UNICODE_STRING Value;
    NTSTATUS Status = RtlpReadImageString(Key, Name, &Value);

    if (!NT_SUCCESS(Status))
        return Status;
    if (!Value.Length || wcschr(Value.Buffer, L'"'))
        Status = STATUS_INVALID_PARAMETER;
    else if (Value.Length >= 3 * sizeof(WCHAR) && Value.Buffer[1] == L':' && Value.Buffer[2] == L'\\')
    {
        UNICODE_STRING Prefix = RTL_CONSTANT_STRING(L"\\??\\");
        ULONG Size = Value.MaximumLength + Prefix.Length;
        if (Size > UNICODE_STRING_MAX_BYTES)
            Status = STATUS_NAME_TOO_LONG;
        else
        {
            PWSTR Buffer = RtlpAllocateStringMemory(Size, TAG_USTR);
            if (!Buffer)
                Status = STATUS_NO_MEMORY;
            else
            {
                RtlInitEmptyUnicodeString(Path, Buffer, Size);
                RtlAppendUnicodeStringToString(Path, &Prefix);
                RtlAppendUnicodeStringToString(Path, &Value);
            }
        }
    }
    else if (Value.Buffer[0] == L'\\')
    {
        *Path = Value;
        return STATUS_SUCCESS;
    }
    else
        Status = STATUS_OBJECT_PATH_SYNTAX_BAD;
    RtlFreeUnicodeString(&Value);
    return Status;
}

/* Read the export tables from the open file. Mapping the candidate into the
 * caller would expose mutable user addresses to the kernel during lookup. */
static BOOLEAN
RtlpReadEmulatorRva(
    HANDLE File,
    PIMAGE_SECTION_HEADER Sections,
    USHORT Count,
    ULONGLONG Rva,
    PVOID Buffer,
    ULONG Size,
    BOOLEAN Partial)
{
    ULONG i;

    for (i = 0; i < Count; ++i)
    {
        ULONGLONG Offset = Rva - Sections[i].VirtualAddress;
        if (Offset < Sections[i].SizeOfRawData)
        {
            ULONGLONG Remaining = Sections[i].SizeOfRawData - Offset;
            ULONG Chunk = Partial ? (ULONG)min((ULONGLONG)Size, Remaining) : Size;
            if (Chunk > Remaining)
                return FALSE;
            return RtlpReadImage(File, Sections[i].PointerToRawData + Offset, Buffer, Chunk);
        }
    }
    return FALSE;
}

static BOOLEAN
RtlpHasEmulatorEntry(HANDLE File)
{
    IMAGE_DOS_HEADER Dos;
    IMAGE_NT_HEADERS Nt;
    IMAGE_EXPORT_DIRECTORY Exports;
    PIMAGE_SECTION_HEADER Sections;
    ULONG Size, Low = 0, High, Index, Rva;
    USHORT Count, Ordinal;
    CHAR Name[sizeof("NtEmulatorEntry")];
    INT Compare;
    BOOLEAN Found = FALSE;

    if (!RtlpReadImage(File, 0, &Dos, sizeof(Dos)) || Dos.e_magic != IMAGE_DOS_SIGNATURE || Dos.e_lfanew < 0 ||
        !RtlpReadImage(File, Dos.e_lfanew, &Nt, sizeof(Nt)) || Nt.Signature != IMAGE_NT_SIGNATURE ||
        Nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC || !Nt.OptionalHeader.NumberOfRvaAndSizes ||
        !Nt.FileHeader.NumberOfSections)
        return FALSE;
    Rva = Nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
    if (!Rva)
        return FALSE;

    Count = Nt.FileHeader.NumberOfSections;
    Size = Count * sizeof(*Sections);
    Sections = RtlpAllocateMemory(Size, TAG_IMAGE_EMULATOR);
    if (!Sections)
        return FALSE;
    if (!RtlpReadImage(
            File,
            (LONGLONG)Dos.e_lfanew + FIELD_OFFSET(IMAGE_NT_HEADERS, OptionalHeader) +
                Nt.FileHeader.SizeOfOptionalHeader,
            Sections, Size) ||
        !RtlpReadEmulatorRva(File, Sections, Count, Rva, &Exports, sizeof(Exports), FALSE))
        goto Cleanup;

    High = Exports.NumberOfNames;
    while (Low < High)
    {
        Index = Low + (High - Low) / 2;
        RtlZeroMemory(Name, sizeof(Name));
        if (!RtlpReadEmulatorRva(
                File, Sections, Count, Exports.AddressOfNames + (ULONGLONG)Index * sizeof(ULONG), &Rva, sizeof(Rva),
                FALSE) ||
            !RtlpReadEmulatorRva(File, Sections, Count, Rva, Name, sizeof(Name), TRUE))
            break;
        Compare = strncmp(Name, "NtEmulatorEntry", sizeof(Name));
        if (Compare < 0)
            Low = Index + 1;
        else if (Compare > 0)
            High = Index;
        else
        {
            Found = RtlpReadEmulatorRva(
                        File, Sections, Count, Exports.AddressOfNameOrdinals + (ULONGLONG)Index * sizeof(USHORT),
                        &Ordinal, sizeof(Ordinal), FALSE) &&
                    Ordinal < Exports.NumberOfFunctions &&
                    RtlpReadEmulatorRva(
                        File, Sections, Count, Exports.AddressOfFunctions + (ULONGLONG)Ordinal * sizeof(ULONG), &Rva,
                        sizeof(Rva), FALSE) &&
                    Rva && Rva < Nt.OptionalHeader.SizeOfImage;
            break;
        }
    }

Cleanup:
    RtlpFreeMemory(Sections, TAG_IMAGE_EMULATOR);
    return Found;
}

static NTSTATUS
RtlpMapEmulator(HANDLE Key, PUNICODE_STRING Name, ULONG Attributes, ACCESS_MASK Access, PRTL_IMAGE_EMULATOR Emulator)
{
    PNT_EMULATOR_INFO Info = &Emulator->Startup.Info;
    PUNICODE_STRING Path = &Emulator->Startup.DllPath;
    SECTION_IMAGE_INFORMATION Image;
    OBJECT_ATTRIBUTES Object;
    IO_STATUS_BLOCK Io;
    ULONGLONG Flags;
    BOOLEAN Dll;
    NTSTATUS Status;

    Status = RtlpEmulatorPath(Key, L"EmulatorDll", Path);
    Dll = Status != STATUS_OBJECT_NAME_NOT_FOUND;
    if (!Dll)
    {
        Path = &Emulator->Wrapper;
        Status = RtlpEmulatorPath(Key, L"Emulator", Path);
    }
    if (!NT_SUCCESS(Status))
        return Status;
    Status = RtlpReadImageString(Key, L"Arguments", &Info->EmulatorArguments);
    if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;
    if (Dll)
    {
        if (NT_SUCCESS(RtlpReadImageNumber(Key, L"Flags", &Flags, FALSE)))
            Info->GuestFlags = (ULONG)Flags;
        if (!RtlCreateUnicodeString(&Info->RuleName, Name->Buffer))
            return STATUS_NO_MEMORY;
    }

    InitializeObjectAttributes(&Object, Path, Attributes, NULL, NULL);
    Status = ZwOpenFile(
        &Emulator->File, SYNCHRONIZE | FILE_EXECUTE | FILE_READ_DATA | (Dll ? 0 : Access), &Object, &Io,
        FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Object, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(
        &Emulator->Section, SECTION_QUERY | SECTION_MAP_READ | SECTION_MAP_EXECUTE, &Object, NULL, PAGE_EXECUTE,
        SEC_IMAGE, Emulator->File);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ZwQuerySection(Emulator->Section, SectionImageInformation, &Image, sizeof(Image), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Image.Machine != IMAGE_FILE_MACHINE_NATIVE || !(Image.ImageCharacteristics & IMAGE_FILE_EXECUTABLE_IMAGE) ||
        !!(Image.ImageCharacteristics & IMAGE_FILE_DLL) != Dll ||
        (!Dll && (!Image.TransferAddress || (!Image.ImageContainsCode && Image.SubSystemType != IMAGE_SUBSYSTEM_ELF))))
        return STATUS_INVALID_IMAGE_FORMAT;
    if (Dll && !RtlpHasEmulatorEntry(Emulator->File))
        return STATUS_ENTRYPOINT_NOT_FOUND;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
RtlpFindImageEmulator(HANDLE File, ULONG Attributes, ACCESS_MASK Access, PRTL_IMAGE_EMULATOR Emulator)
{
    UNICODE_STRING Path =
        RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\ImageEmulators");
    OBJECT_ATTRIBUTES Object;
    LIST_ENTRY Rules;
    HANDLE Root;
    NT_EMULATOR_INFO Info = {0};
    PRTL_IMAGE_RULE Rule;
    NTSTATUS Status, Result = STATUS_NOT_FOUND;

    InitializeObjectAttributes(&Object, &Path, Attributes, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&Root, KEY_ENUMERATE_SUB_KEYS, &Object)))
        return STATUS_NOT_FOUND;

    InitializeListHead(&Rules);
    RtlpIdentifyImage(File, &Info);
    Status = RtlpCollectImageRules(Root, Attributes, File, &Info, &Rules);
    while (!IsListEmpty(&Rules))
    {
        Rule = CONTAINING_RECORD(RemoveHeadList(&Rules), RTL_IMAGE_RULE, Link);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(Result))
        {
            Emulator->Startup.Info = Info;
            Result = RtlpMapEmulator(Rule->Key, &Rule->Name, Attributes, Access, Emulator);
            if (!NT_SUCCESS(Result))
                RtlpFreeImageEmulator(Emulator);
        }
        ZwClose(Rule->Key);
        RtlpFreeMemory(Rule, TAG_IMAGE_EMULATOR);
    }
    ZwClose(Root);
    return NT_SUCCESS(Status) ? Result : Status;
}

NTSTATUS NTAPI
RtlpMapFile(PUNICODE_STRING Path, ULONG Attributes, PHANDLE Section, PBOOLEAN Foreign)
{
    HANDLE File;
    SECTION_IMAGE_INFORMATION Image;
    NTSTATUS Status;

    *Foreign = FALSE;
    Status = RtlpOpenImage(Path, Attributes, &File);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ZwCreateSection(Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_EXECUTE, SEC_IMAGE, File);
    ZwClose(File);
    if (NT_SUCCESS(Status))
    {
        if (!NT_SUCCESS(ZwQuerySection(*Section, SectionImageInformation, &Image, sizeof(Image), NULL)) ||
            Image.Machine == IMAGE_FILE_MACHINE_NATIVE)
            return Status;
        ZwClose(*Section);
        *Foreign = TRUE;
    }
    else if (
        Status == STATUS_INVALID_IMAGE_FORMAT || Status == STATUS_INVALID_IMAGE_NOT_MZ ||
        Status == STATUS_INVALID_IMAGE_PROTECT || Status == STATUS_INVALID_IMAGE_WIN_32 ||
        Status == STATUS_INVALID_IMAGE_WIN_64)
        *Foreign = TRUE;
    return Status;
}
