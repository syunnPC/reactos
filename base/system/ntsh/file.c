/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Paths and file commands
 */

#include "ntsh.h"
#include <winioctl.h>

static BOOLEAN
IsNativePath(PCWSTR Path)
{
    return !_wcsnicmp(Path, L"\\Device\\", 8) || !_wcsnicmp(Path, L"\\??\\", 4) ||
           !_wcsnicmp(Path, L"\\DosDevices\\", 12) || !_wcsnicmp(Path, L"\\GLOBAL??\\", 10) ||
           (!_wcsnicmp(Path, L"\\SystemRoot", 11) && (!Path[11] || Path[11] == L'\\'));
}

NTSTATUS
NativePath(PCWSTR Path, PUNICODE_STRING Name)
{
    if (!*Path || wcslen(Path) >= UNICODE_STRING_MAX_CHARS)
        return STATUS_OBJECT_NAME_INVALID;
    if (IsNativePath(Path))
        return RtlCreateUnicodeString(Name, Path) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    if (!RtlDosPathNameToNtPathName_U(Path, Name, NULL, NULL))
        return STATUS_OBJECT_NAME_INVALID;
    return STATUS_SUCCESS;
}

PWSTR
CombinePath(PCWSTR Directory, PCWSTR Name)
{
    SIZE_T Length = wcslen(Directory);
    return Join(Directory, Length && Directory[Length - 1] != L'\\' ? L"\\" : L"", Name);
}

NTSTATUS
OpenFilePath(PHANDLE File, PCWSTR Path, ACCESS_MASK Access, ULONG Action, ULONG Options)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    Status = NativePath(Path, &Name);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateFile(
        File, Access | SYNCHRONIZE, &Attributes, &Iosb, NULL, FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Action, Options | FILE_SYNCHRONOUS_IO_NONALERT, NULL,
        0);
    RtlFreeUnicodeString(&Name);
    return Status;
}

static NTSTATUS
VolumeControl(HANDLE Volume, ULONG Code)
{
    IO_STATUS_BLOCK Iosb;

    return NtFsControlFile(Volume, NULL, NULL, NULL, &Iosb, Code, NULL, 0, NULL, 0);
}

static NTSTATUS
FlushVolume(HANDLE Volume, BOOLEAN Dismount)
{
    static const WCHAR Btrfs[] = L"Btrfs";
    struct
    {
        FILE_FS_ATTRIBUTE_INFORMATION Info;
        WCHAR Extra[ARRAYSIZE(Btrfs) - 1];
    } Fs;
    FILE_NAME_INFORMATION Name;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    BOOLEAN Lock = Dismount;

    /* A drive link can also point at an ordinary file. Volume opens have
     * an empty file name or reject FileNameInformation altogether. */
    Status = NtQueryInformationFile(Volume, &Iosb, &Name, sizeof(Name), FileNameInformation);
    if (Status == STATUS_BUFFER_OVERFLOW || (NT_SUCCESS(Status) && Name.FileNameLength))
        return STATUS_INVALID_PARAMETER;
    if (!NT_SUCCESS(Status) && Status != STATUS_INVALID_PARAMETER)
        return Status;

    if (!Dismount)
    {
        /* Btrfs commits pending transactions on volume lock. Its flush
         * dispatch only writes back individual file handles. */
        Status = NtQueryVolumeInformationFile(Volume, &Iosb, &Fs, sizeof(Fs), FileFsAttributeInformation);
        if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
            return Status;
        Lock = NT_SUCCESS(Status) && Fs.Info.FileSystemNameLength == sizeof(Btrfs) - sizeof(WCHAR) &&
               !_wcsnicmp(Fs.Info.FileSystemName, Btrfs, ARRAYSIZE(Btrfs) - 1);
    }
    if (Lock)
    {
        Status = VolumeControl(Volume, FSCTL_LOCK_VOLUME);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    Status = NtFlushBuffersFile(Volume, &Iosb);
    if (NT_SUCCESS(Status) && Dismount)
        Status = VolumeControl(Volume, FSCTL_DISMOUNT_VOLUME);
    return Status;
}

NTSTATUS
VolumeCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    WCHAR Drive[] = L"\\??\\A:";
    PCWSTR Path;
    HANDLE Volume;
    NTSTATUS Status, CloseStatus;

    if (Count != 2)
        return STATUS_INVALID_PARAMETER;
    Path = Args[1];
    Drive[4] = DriveLetter(Path);
    if (Drive[4])
        Path = Drive;
    else if (!IsNativePath(Path) || Path[wcslen(Path) - 1] == L'\\')
        return STATUS_INVALID_PARAMETER;

    Status = OpenFilePath(&Volume, Path, FILE_WRITE_DATA | FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = FlushVolume(Volume, Equal(Args[0], L"dismount"));
    /* Keep any lock until cleanup, including on error. */
    CloseStatus = NtClose(Volume);
    return NT_SUCCESS(Status) ? CloseStatus : Status;
}

static NTSTATUS
ChangeDirectory(PSTREAMS Io, PCWSTR Path)
{
    UNICODE_STRING Name;
    NTSTATUS Status;
    WCHAR Directory[MAX_PATH];
    PWSTR Dos = NULL;

    if (!Path)
    {
        RtlGetCurrentDirectory_U(sizeof(Directory), Directory);
        return Print(Io->Output, L"%s\r\n", Directory);
    }
    if (!_wcsnicmp(Path, L"\\??\\", 4) && Path[4] && Path[5] == L':')
        Path += 4;
    else if (IsNativePath(Path))
    {
        Dos = Join(L"\\\\?\\GLOBALROOT", L"", Path);
        if (!Dos)
            return STATUS_NO_MEMORY;
        Path = Dos;
    }
    Status = RtlInitUnicodeStringEx(&Name, Path);
    if (NT_SUCCESS(Status))
        Status = RtlSetCurrentDirectory_U(&Name);
    Free(Dos);
    return Status;
}

NTSTATUS
EnumerateFiles(PCWSTR Path, PCWSTR Mask, DIRECTORY_CALLBACK Callback, PVOID Context)
{
    NTSTATUS Status;
    HANDLE Directory;
    UNICODE_STRING Pattern;
    IO_STATUS_BLOCK Iosb;
    PVOID Buffer;
    PFILE_DIRECTORY_INFORMATION Info;
    BOOLEAN Restart = TRUE;

    Status = OpenFilePath(&Directory, Path, FILE_LIST_DIRECTORY, FILE_OPEN, FILE_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;
    Buffer = Alloc(65536);
    if (!Buffer)
    {
        NtClose(Directory);
        return STATUS_NO_MEMORY;
    }
    RtlInitUnicodeString(&Pattern, Mask);
    for (;;)
    {
        Status = NtQueryDirectoryFile(
            Directory, NULL, NULL, NULL, &Iosb, Buffer, 65536, FileDirectoryInformation, FALSE, Mask ? &Pattern : NULL,
            Restart);
        /* Some file systems report an empty first scan as a failed search. */
        if (Status == STATUS_NO_MORE_FILES || (Restart && Status == STATUS_NO_SUCH_FILE))
        {
            Status = Restart && Mask ? STATUS_NO_SUCH_FILE : STATUS_SUCCESS;
            break;
        }
        if (!NT_SUCCESS(Status))
            break;
        Restart = FALSE;
        Info = Buffer;
        for (;;)
        {
            Status = Callback(Info, Context);
            if (!NT_SUCCESS(Status) || !Info->NextEntryOffset)
                break;
            Info = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)Info + Info->NextEntryOffset);
        }
        if (!NT_SUCCESS(Status))
            break;
    }
    Free(Buffer);
    NtClose(Directory);
    return Status;
}

static NTSTATUS
ListEntry(PFILE_DIRECTORY_INFORMATION Info, PVOID Context)
{
    INT Length = Info->FileNameLength / sizeof(WCHAR);

    if (Info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return Print(Context, L"         <DIR>  %.*s\r\n", Length, Info->FileName);
    return Print(Context, L"%14I64d  %.*s\r\n", Info->EndOfFile.QuadPart, Length, Info->FileName);
}

static NTSTATUS
ListFiles(PSTREAMS Io, PWSTR Path)
{
    PWSTR Part, Mask;
    NTSTATUS Status;

    Part = Path + wcslen(Path);
    while (Part > Path && Part[-1] != L'\\' && Part[-1] != L'/' && Part[-1] != L':')
        --Part;
    if (!wcspbrk(Part, L"*?"))
    {
        Status = EnumerateFiles(Path, NULL, ListEntry, Io->Output);
        if (!*Part || Status != STATUS_NOT_A_DIRECTORY)
            return Status;
    }
    Mask = Join(Part, L"", L"");
    if (!Mask)
        return STATUS_NO_MEMORY;
    if (Part != Path)
        *Part = 0;
    Status = EnumerateFiles(Part == Path ? L"." : Path, Mask, ListEntry, Io->Output);
    Free(Mask);
    return Status;
}

static NTSTATUS
RemovePath(PCWSTR Path, BOOLEAN Directory)
{
    FILE_DISPOSITION_INFORMATION Info = {TRUE};
    HANDLE File;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    Status = OpenFilePath(&File, Path, DELETE, FILE_OPEN, Directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtSetInformationFile(File, &Iosb, &Info, sizeof(Info), FileDispositionInformation);
    NtClose(File);
    return Status;
}

static NTSTATUS
Transfer(HANDLE Source, HANDLE Destination)
{
    NTSTATUS Status;
    ULONG Read;
    PVOID Buffer = Alloc(65536);

    if (!Buffer)
        return STATUS_NO_MEMORY;
    for (;;)
    {
        Status = ReadBytes(Source, Buffer, 65536, &Read);
        if (!NT_SUCCESS(Status) || !Read)
            break;
        Status = WriteBytes(Destination, Buffer, Read);
        if (!NT_SUCCESS(Status))
            break;
    }
    Free(Buffer);
    return Status;
}

NTSTATUS
OpenSource(PHANDLE Input, PCWSTR Source)
{
    NTSTATUS Status;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Iosb;

    Status = NativePath(Source, &Name);
    if (!NT_SUCCESS(Status))
        return Status;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    /* Deny writes to the source, including through a second name for the file. */
    Status = NtOpenFile(
        Input, FILE_GENERIC_READ, &Attributes, &Iosb, FILE_SHARE_READ,
        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    RtlFreeUnicodeString(&Name);
    return Status;
}

static NTSTATUS
CopyPath(PCWSTR Source, PCWSTR Destination)
{
    NTSTATUS Status;
    HANDLE Input, Output;

    Status = OpenSource(&Input, Source);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = OpenFilePath(&Output, Destination, FILE_GENERIC_WRITE, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(Status))
    {
        Status = Transfer(Input, Output);
        NtClose(Output);
    }
    NtClose(Input);
    return Status;
}

static NTSTATUS
RenamePath(PCWSTR Source, PCWSTR Destination)
{
    NTSTATUS Status;
    HANDLE File;
    UNICODE_STRING Name;
    PFILE_RENAME_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;
    ULONG Size;

    Status = NativePath(Destination, &Name);
    if (!NT_SUCCESS(Status))
        return Status;
    Size = sizeof(*Info) + Name.Length;
    Info = Alloc(Size);
    if (!Info)
    {
        RtlFreeUnicodeString(&Name);
        return STATUS_NO_MEMORY;
    }
    Info->FileNameLength = Name.Length;
    RtlCopyMemory(Info->FileName, Name.Buffer, Name.Length);
    RtlFreeUnicodeString(&Name);
    Status = OpenFilePath(&File, Source, DELETE, FILE_OPEN, 0);
    if (NT_SUCCESS(Status))
    {
        Status = NtSetInformationFile(File, &Iosb, Info, Size, FileRenameInformation);
        NtClose(File);
    }
    Free(Info);
    return Status;
}

static NTSTATUS
TransferPath(PWSTR *Args)
{
    PWSTR Path = NULL, Part = Args[1] + wcslen(Args[1]);
    PCWSTR Destination = Args[2];
    HANDLE Directory;
    NTSTATUS Status;

    while (Part > Args[1] && Part[-1] != L'\\' && Part[-1] != L'/' && Part[-1] != L':')
        --Part;
    if (Equal(Args[0], L"ren") && !wcspbrk(Destination, L"\\/:"))
    {
        Path = Alloc((Part - Args[1] + wcslen(Destination) + 1) * sizeof(WCHAR));
        if (!Path)
            return STATUS_NO_MEMORY;
        RtlCopyMemory(Path, Args[1], (Part - Args[1]) * sizeof(WCHAR));
        wcscat(Path, Destination);
        Destination = Path;
    }
    else if (NT_SUCCESS(OpenFilePath(&Directory, Destination, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_DIRECTORY_FILE)))
    {
        NtClose(Directory);
        Path = CombinePath(Destination, Part);
        if (!Path)
            return STATUS_NO_MEMORY;
        Destination = Path;
    }
    if (Equal(Args[0], L"copy"))
        Status = CopyPath(Args[1], Destination);
    else
    {
        Status = RenamePath(Args[1], Destination);
        if (Status == STATUS_NOT_SAME_DEVICE && Equal(Args[0], L"move"))
        {
            Status = CopyPath(Args[1], Destination);
            if (NT_SUCCESS(Status))
                Status = RemovePath(Args[1], FALSE);
        }
    }
    Free(Path);
    return Status;
}

static NTSTATUS
HexDump(HANDLE Input, HANDLE Output)
{
    UCHAR Bytes[16];
    WCHAR Line[70];
    PCWSTR Digits = L"0123456789ABCDEF";
    ULONGLONG Offset = 0;
    ULONG Index, Read;
    NTSTATUS Status;

    for (;;)
    {
        Status = ReadBytes(Input, Bytes, sizeof(Bytes), &Read);
        if (!NT_SUCCESS(Status) || !Read)
            return Status;
        for (Index = 0; Index < 49; ++Index)
            Line[Index] = L' ';
        for (Index = 0; Index < Read; ++Index)
        {
            Line[3 * Index] = Digits[Bytes[Index] >> 4];
            Line[3 * Index + 1] = Digits[Bytes[Index] & 15];
            Line[49 + Index] = Bytes[Index] >= 32 && Bytes[Index] < 127 ? Bytes[Index] : L'.';
        }
        Line[49 + Read] = 0;
        Status = Print(Output, L"%08I64X  %s\r\n", Offset, Line);
        if (!NT_SUCCESS(Status))
            return Status;
        Offset += Read;
    }
}

static NTSTATUS
DisplayFile(PSTREAMS Io, HANDLE File, BOOLEAN Hex)
{
    if (!File)
        return STATUS_INVALID_HANDLE;
    if (Hex)
        return HexDump(File, Io->Output);
    if (Io->Output)
        return Transfer(File, Io->Output);
    return ReadText(Io, File, FALSE, 0, NULL);
}

NTSTATUS
FileCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    ULONG Index;
    HANDLE File;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN Hex = Equal(Args[0], L"hexdump");
    BOOLEAN Display = Hex || Equal(Args[0], L"type");

    if (Equal(Args[0], L"cd"))
        return Count <= 2 ? ChangeDirectory(Io, Args[1]) : STATUS_INVALID_PARAMETER;
    if (Equal(Args[0], L"dir"))
        return Count <= 2 ? ListFiles(Io, Count == 2 ? Args[1] : L".") : STATUS_INVALID_PARAMETER;
    if (Equal(Args[0], L"ren") || Equal(Args[0], L"move") || Equal(Args[0], L"copy"))
        return Count == 3 ? TransferPath(Args) : STATUS_INVALID_PARAMETER;
    if (Count == 1)
        return Display ? DisplayFile(Io, Io->Input, Hex) : STATUS_INVALID_PARAMETER;
    for (Index = 1; Index < Count && NT_SUCCESS(Status); ++Index)
    {
        if (Display)
        {
            if (Io->Output)
                Status = OpenSource(&File, Args[Index]);
            else
                Status = OpenFilePath(&File, Args[Index], FILE_GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE);
            if (NT_SUCCESS(Status))
            {
                Status = DisplayFile(Io, File, Hex);
                NtClose(File);
            }
        }
        else if (Equal(Args[0], L"mkdir"))
        {
            Status = OpenFilePath(&File, Args[Index], FILE_LIST_DIRECTORY, FILE_CREATE, FILE_DIRECTORY_FILE);
            if (NT_SUCCESS(Status))
                NtClose(File);
        }
        else
            Status = RemovePath(Args[Index], Equal(Args[0], L"rmdir"));
    }
    return Status;
}
