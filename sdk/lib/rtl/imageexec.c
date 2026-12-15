/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native image execution and registered image interpreters
 */

#include <rtl.h>
#include <ndk/cmfuncs.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>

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

    Info = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Info)
        return STATUS_NO_MEMORY;
    Status = ZwQueryValueKey(Key, &String, KeyValuePartialInformation, Info, Size, &Size);
    if (NT_SUCCESS(Status))
        *Value = Info;
    else
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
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

    Data = RtlAllocateHeap(RtlGetProcessHeap(), 0, Magic->DataLength);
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
        RtlFreeHeap(RtlGetProcessHeap(), 0, Data);
    }

Cleanup:
    if (Mask)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Mask);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Magic);
    return Match;
}

/* SEC_IMAGE may have rejected a foreign optional header or address width. */
static BOOLEAN
RtlpMatchImage(HANDLE Key, HANDLE File)
{
    ULONGLONG Machine, Class, Data;
    NTSTATUS Status;

    Status = RtlpReadImageNumber(Key, L"PeMachine", &Machine, FALSE);
    if (NT_SUCCESS(Status))
    {
        IMAGE_DOS_HEADER Dos;
        IMAGE_NT_HEADERS32 Nt;

        return RtlpReadImage(File, 0, &Dos, sizeof(Dos)) && Dos.e_magic == IMAGE_DOS_SIGNATURE && Dos.e_lfanew >= 0 &&
               RtlpReadImage(File, Dos.e_lfanew, &Nt, FIELD_OFFSET(IMAGE_NT_HEADERS32, OptionalHeader)) &&
               Nt.Signature == IMAGE_NT_SIGNATURE && Nt.FileHeader.Machine == Machine;
    }
    if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return FALSE;

    Status = RtlpReadImageNumber(Key, L"ElfMachine", &Machine, FALSE);
    if (NT_SUCCESS(Status))
    {
        Elf32_Ehdr Header;

        /* Both ELF classes have the same prefix through e_machine. */
        if (!RtlpReadImage(File, 0, &Header, RTL_SIZEOF_THROUGH_FIELD(Elf32_Ehdr, e_machine)) || !IS_ELF(Header) ||
            !NT_SUCCESS(RtlpReadImageNumber(Key, L"ElfClass", &Class, FALSE)) ||
            !NT_SUCCESS(RtlpReadImageNumber(Key, L"ElfData", &Data, FALSE)) || Header.e_ident[EI_CLASS] != Class ||
            Header.e_ident[EI_DATA] != Data || (Class != ELFCLASS32 && Class != ELFCLASS64))
            return FALSE;
        if (Data == ELFDATA2MSB)
            return Machine == RtlUshortByteSwap(Header.e_machine);
        return Data == ELFDATA2LSB && Machine == Header.e_machine;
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
    RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
    return Status;
}

static BOOLEAN
RtlpFindImageEmulator(HANDLE File, PUNICODE_STRING Emulator, PUNICODE_STRING Options)
{
    UNICODE_STRING Path =
        RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\ImageEmulators");
    WCHAR Name[256]; /* Maximum registry key component */
    UNICODE_STRING SubKey;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE RootKey, Key;
    ULONG Index;
    NTSTATUS Status;
    BOOLEAN Found = FALSE;

    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&RootKey, KEY_ENUMERATE_SUB_KEYS, &Attributes)))
        return FALSE;

    RtlInitEmptyUnicodeString(&SubKey, Name, sizeof(Name));
    InitializeObjectAttributes(&Attributes, &SubKey, OBJ_CASE_INSENSITIVE, RootKey, NULL);
    for (Index = 0; NT_SUCCESS(RtlpNtEnumerateSubKey(RootKey, &SubKey, Index, 0)); ++Index)
    {
        if (!NT_SUCCESS(ZwOpenKey(&Key, KEY_QUERY_VALUE, &Attributes)))
            continue;
        if (RtlpMatchImage(Key, File) && NT_SUCCESS(RtlpReadImageString(Key, L"Emulator", Emulator)))
        {
            if (Emulator->Buffer[0] == L'\\' && !wcschr(Emulator->Buffer, L'"'))
            {
                Status = RtlpReadImageString(Key, L"Arguments", Options);
                Found = NT_SUCCESS(Status) || Status == STATUS_OBJECT_NAME_NOT_FOUND;
            }
            if (!Found)
                RtlFreeUnicodeString(Emulator);
        }
        ZwClose(Key);
        if (Found)
            break;
    }
    ZwClose(RootKey);
    return Found;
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
    if (!(Params->Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED))
    {
        Line.Buffer = (PWSTR)((PUCHAR)Params + (ULONG_PTR)Line.Buffer);
        Image.Buffer = (PWSTR)((PUCHAR)Params + (ULONG_PTR)Image.Buffer);
    }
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

static NTSTATUS
RtlpEmulatorParameters(
    PRTL_USER_PROCESS_PARAMETERS Params,
    PUNICODE_STRING Emulator,
    PUNICODE_STRING Options,
    PUNICODE_STRING Path,
    PRTL_USER_PROCESS_PARAMETERS *Result)
{
    UNICODE_STRING Arguments = RtlpImageArguments(Params, Path);
    ULONG ImageSize = Emulator->Length + sizeof(WCHAR);
    ULONG CommandSize = Emulator->Length + Path->Length + Arguments.Length + sizeof(L"\"\" \"\"");
    PRTL_USER_PROCESS_PARAMETERS Copy;
    ULONG Size;
    PWSTR Buffer;

    if (Options->Length)
        CommandSize += Options->Length + sizeof(WCHAR);
    if (CommandSize > UNICODE_STRING_MAX_BYTES || Params->Length > MAXULONG - ImageSize - CommandSize)
        return STATUS_NAME_TOO_LONG;

    Size = Params->Length + ImageSize + CommandSize;
    Copy = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Copy)
        return STATUS_NO_MEMORY;
    RtlCopyMemory(Copy, Params, Params->Length);
    if (Params->Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED)
    {
        PUNICODE_STRING Strings[] = {
            &Copy->CurrentDirectory.DosPath,
            &Copy->DllPath,
            &Copy->WindowTitle,
            &Copy->DesktopInfo,
            &Copy->ShellInfo,
            &Copy->RuntimeData};
        ULONG i;

        for (i = 0; i < RTL_NUMBER_OF(Strings); ++i)
        {
            if (Strings[i]->Buffer)
                Strings[i]->Buffer = (PWSTR)((PUCHAR)Copy + ((PUCHAR)Strings[i]->Buffer - (PUCHAR)Params));
        }
    }
    else
        RtlNormalizeProcessParams(Copy);

    Buffer = (PWSTR)((PUCHAR)Copy + Params->Length);
    Copy->MaximumLength = Copy->Length = Size;
    RtlInitEmptyUnicodeString(&Copy->ImagePathName, Buffer, ImageSize);
    RtlCopyUnicodeString(&Copy->ImagePathName, Emulator);
    Buffer += ImageSize / sizeof(WCHAR);
    RtlInitEmptyUnicodeString(&Copy->CommandLine, Buffer, CommandSize);
    RtlAppendUnicodeToString(&Copy->CommandLine, L"\"");
    RtlAppendUnicodeStringToString(&Copy->CommandLine, Emulator);
    RtlAppendUnicodeToString(&Copy->CommandLine, L"\" ");
    if (Options->Length)
    {
        RtlAppendUnicodeStringToString(&Copy->CommandLine, Options);
        RtlAppendUnicodeToString(&Copy->CommandLine, L" ");
    }
    RtlAppendUnicodeToString(&Copy->CommandLine, L"\"");
    RtlAppendUnicodeStringToString(&Copy->CommandLine, Path);
    RtlAppendUnicodeToString(&Copy->CommandLine, L"\"");
    RtlAppendUnicodeStringToString(&Copy->CommandLine, &Arguments);
    *Result = Copy;
    return STATUS_SUCCESS;
}

static NTSTATUS
RtlpMapEmulator(PUNICODE_STRING Emulator, PHANDLE Section)
{
    HANDLE File;
    SECTION_IMAGE_INFORMATION Image;
    NTSTATUS Status;

    /* Resolve exactly once. An interpreter must itself be directly runnable. */
    Status = RtlpOpenImage(Emulator, OBJ_CASE_INSENSITIVE, &File);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ZwCreateSection(Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_EXECUTE, SEC_IMAGE, File);
    ZwClose(File);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = ZwQuerySection(*Section, SectionImageInformation, &Image, sizeof(Image), NULL);
    if (NT_SUCCESS(Status) &&
        (Image.Machine != IMAGE_FILE_MACHINE_NATIVE || !Image.TransferAddress || !Image.ImageContainsCode ||
         !(Image.ImageCharacteristics & IMAGE_FILE_EXECUTABLE_IMAGE) || (Image.ImageCharacteristics & IMAGE_FILE_DLL)))
        Status = STATUS_INVALID_IMAGE_FORMAT;
    if (!NT_SUCCESS(Status))
        ZwClose(*Section);
    return Status;
}

NTSTATUS
NTAPI
RtlpMapFile(PUNICODE_STRING Path, ULONG Attributes, PHANDLE Section, PRTL_USER_PROCESS_PARAMETERS *Parameters)
{
    HANDLE File;
    UNICODE_STRING Emulator, Options = {0};
    SECTION_IMAGE_INFORMATION Image;
    NTSTATUS Status;

    Status = RtlpOpenImage(Path, Attributes, &File);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = ZwCreateSection(Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_EXECUTE, SEC_IMAGE, File);
    if (RtlpGetMode() == KernelMode)
        goto Cleanup;
    if (NT_SUCCESS(Status))
    {
        if (!NT_SUCCESS(ZwQuerySection(*Section, SectionImageInformation, &Image, sizeof(Image), NULL)) ||
            Image.Machine == IMAGE_FILE_MACHINE_NATIVE)
            goto Cleanup;
    }
    else if (
        Status != STATUS_INVALID_IMAGE_FORMAT && Status != STATUS_INVALID_IMAGE_NOT_MZ &&
        Status != STATUS_INVALID_IMAGE_PROTECT && Status != STATUS_INVALID_IMAGE_WIN_32 &&
        Status != STATUS_INVALID_IMAGE_WIN_64)
        goto Cleanup;

    if (RtlpFindImageEmulator(File, &Emulator, &Options))
    {
        if (NT_SUCCESS(Status))
            ZwClose(*Section);
        Status = RtlpMapEmulator(&Emulator, Section);
        if (NT_SUCCESS(Status))
        {
            Status = RtlpEmulatorParameters(*Parameters, &Emulator, &Options, Path, Parameters);
            if (!NT_SUCCESS(Status))
                ZwClose(*Section);
        }
        RtlFreeUnicodeString(&Emulator);
        RtlFreeUnicodeString(&Options);
    }

Cleanup:
    ZwClose(File);
    return Status;
}
