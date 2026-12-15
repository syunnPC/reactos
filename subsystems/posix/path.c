/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     UTF-8 path translation, directories and file metadata
 */

#include "psx.h"

static SIZE_T
RootLength(void)
{
    SIZE_T Length = PsxRoot.Length / sizeof(WCHAR);
    while (Length && PsxRoot.Buffer[Length - 1] == L'\\')
        --Length;
    return Length;
}

static PWSTR
DosPath(const char *Path)
{
    PWSTR Result, Tail, p, End, Part;
    SIZE_T Prefix, Count, Length;
    PCWSTR Root = PsxRoot.Buffer;
    WCHAR Drive[] = L"C:";
    char *Current, *Joined;

    if (!*Path)
    {
        errno = ENOENT;
        return NULL;
    }
    if (strchr(Path, '\\') || strchr(Path, ':'))
    {
        errno = EINVAL;
        return NULL;
    }
    if (*Path != '/')
    {
        Current = getcwd(NULL, 0);
        if (!Current)
            return NULL;
        Joined = malloc(strlen(Current) + strlen(Path) + 2);
        if (Joined)
        {
            strcpy(Joined, Current);
            strcat(Joined, "/");
            strcat(Joined, Path);
        }
        free(Current);
        if (!Joined)
            return NULL;
        Tail = PsxWide(Joined);
        free(Joined);
    }
    else
        Tail = PsxWide(Path);
    if (!Tail)
        return NULL;
    p = Tail;
    while (p[1] == '/')
        ++p;
    if (!wcsncmp(p, L"/mnt/", 5) && (p[5] | 32) >= 'a' && (p[5] | 32) <= 'z' && (!p[6] || p[6] == '/'))
    {
        Drive[0] = p[5] & ~32;
        Root = Drive;
        Prefix = 2;
        p += 6;
    }
    else
        Prefix = RootLength();
    Count = wcslen(p);
    if (Prefix + Count > UNICODE_STRING_MAX_CHARS - 6)
    {
        free(Tail);
        errno = ENAMETOOLONG;
        return NULL;
    }
    Result = malloc((Prefix + Count + 2) * sizeof(WCHAR));
    if (!Result)
    {
        free(Tail);
        return NULL;
    }
    memcpy(Result, Root, Prefix * sizeof(WCHAR));
    End = Result + Prefix;
    while (*p)
    {
        while (*p == '/')
            ++p;
        Part = p;
        while (*p && *p != '/')
            ++p;
        Length = p - Part;
        if (!Length || (Length == 1 && *Part == '.'))
            continue;
        if (Length == 2 && Part[0] == '.' && Part[1] == '.')
        {
            while (End > Result + Prefix && *--End != L'\\')
                ;
            continue;
        }
        *End++ = L'\\';
        memcpy(End, Part, Length * sizeof(WCHAR));
        End += Length;
    }
    if (End == Result + 2)
        *End++ = L'\\';
    *End = 0;
    free(Tail);
    return Result;
}

int
PsxPath(const char *Path, PUNICODE_STRING Name)
{
    PWSTR Dos;
    SIZE_T Length;

    if (!strcmp(Path, "/dev/null"))
        return RtlCreateUnicodeString(Name, L"\\Device\\Null") ? 0 : PsxFail(ENOMEM);
    Dos = DosPath(Path);
    if (!Dos)
        return -1;
    Length = (wcslen(Dos) + 4) * sizeof(WCHAR);
    Name->Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Length + sizeof(WCHAR));
    if (!Name->Buffer)
    {
        free(Dos);
        return PsxFail(ENOMEM);
    }
    wcscpy(Name->Buffer, L"\\??\\");
    wcscpy(Name->Buffer + 4, Dos);
    Name->Length = (USHORT)Length;
    Name->MaximumLength = Name->Length + sizeof(WCHAR);
    free(Dos);
    return 0;
}

int
chdir(const char *Path)
{
    PWSTR Dos = DosPath(Path);
    UNICODE_STRING Name;
    NTSTATUS Status;

    if (!Dos)
        return -1;
    RtlInitUnicodeString(&Name, Dos);
    Status = RtlSetCurrentDirectory_U(&Name);
    free(Dos);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

char *
getcwd(char *Buffer, size_t Size)
{
    WCHAR Dos[MAX_PATH];
    ULONG Length = RtlGetCurrentDirectory_U(sizeof(Dos), Dos) / sizeof(WCHAR);
    size_t Prefix = RootLength(), Bytes;
    BOOLEAN Mounted;
    PWSTR p;
    char *Text;

    if (!Length || Length >= ARRAYSIZE(Dos))
    {
        errno = ENAMETOOLONG;
        return NULL;
    }
    Mounted = _wcsnicmp(Dos, PsxRoot.Buffer, Prefix) || (Dos[Prefix] && Dos[Prefix] != L'\\');
    p = Dos + (Mounted ? 2 : Prefix);
    for (PWSTR q = p; *q; ++q)
        if (*q == L'\\')
            *q = L'/';
    Text = PsxUtf8(*p ? p : L"/", (*p ? wcslen(p) : 1) * sizeof(WCHAR));
    if (!Text)
        return NULL;
    if (Mounted)
    {
        char *Full = malloc(strlen(Text) + 7);
        if (Full)
        {
            strcpy(Full, "/mnt/c");
            Full[5] = (char)(Dos[0] | 32);
            if (strcmp(Text, "/"))
                strcat(Full, Text);
        }
        free(Text);
        Text = Full;
        if (!Text)
            return NULL;
    }
    Bytes = strlen(Text) + 1;
    if (!Buffer && !Size)
        return Text;
    if (Bytes > Size)
    {
        errno = Size ? ERANGE : EINVAL;
        Buffer = NULL;
    }
    else
    {
        if (!Buffer)
            Buffer = malloc(Size);
        if (Buffer)
            memcpy(Buffer, Text, Bytes);
    }
    free(Text);
    return Buffer;
}

int
PsxOpen(const char *Path, ACCESS_MASK Access, ULONG Disposition, ULONG Options, PHANDLE File)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (PsxPath(Path, &Name) < 0)
        return -1;
    if (Path[strlen(Path) - 1] == '/')
    {
        if (Options & FILE_NON_DIRECTORY_FILE)
        {
            RtlFreeUnicodeString(&Name);
            return PsxFail(ENOTDIR);
        }
        Options |= FILE_DIRECTORY_FILE;
    }
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateFile(
        File, Access | SYNCHRONIZE, &Attributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, Disposition, Options | FILE_SYNCHRONOUS_IO_NONALERT,
        NULL, 0);
    RtlFreeUnicodeString(&Name);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

int
access(const char *Path, int Mode)
{
    HANDLE File;
    ACCESS_MASK Access = FILE_READ_ATTRIBUTES;

    if (Mode & ~(R_OK | W_OK | X_OK))
        return PsxFail(EINVAL);
    if (Mode & R_OK)
        Access |= FILE_READ_DATA;
    if (Mode & W_OK)
        Access |= FILE_WRITE_DATA;
    if (Mode & X_OK)
        Access |= FILE_EXECUTE;
    if (PsxOpen(Path, Access, FILE_OPEN, 0, &File) < 0)
        return -1;
    NtClose(File);
    return 0;
}

int
mkdir(const char *Path, mode_t Mode)
{
    HANDLE File;
    if (PsxOpen(Path, FILE_READ_ATTRIBUTES, FILE_CREATE, FILE_DIRECTORY_FILE, &File) < 0)
        return -1;
    NtClose(File);
    return 0;
}

static int
DeletePath(const char *Path, ULONG Options)
{
    HANDLE File;
    IO_STATUS_BLOCK Io;
    FILE_DISPOSITION_INFORMATION Info = {TRUE};
    NTSTATUS Status;

    if (PsxOpen(Path, DELETE, FILE_OPEN, Options, &File) < 0)
        return -1;
    Status = NtSetInformationFile(File, &Io, &Info, sizeof(Info), FileDispositionInformation);
    NtClose(File);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

int
unlink(const char *Path)
{
    return DeletePath(Path, FILE_NON_DIRECTORY_FILE);
}

int
rmdir(const char *Path)
{
    return DeletePath(Path, FILE_DIRECTORY_FILE);
}

int
remove(const char *Path)
{
    return DeletePath(Path, 0);
}

int
rename(const char *Old, const char *New)
{
    FILE_RENAME_INFORMATION *Info;
    UNICODE_STRING Name;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    HANDLE File;
    ULONG Size;

    if (PsxPath(New, &Name) < 0)
        return -1;
    Size = sizeof(*Info) + Name.Length;
    Info = malloc(Size);
    if (!Info || PsxOpen(Old, DELETE, FILE_OPEN, 0, &File) < 0)
    {
        RtlFreeUnicodeString(&Name);
        free(Info);
        return -1;
    }
    Info->ReplaceIfExists = TRUE;
    Info->RootDirectory = NULL;
    Info->FileNameLength = Name.Length;
    memcpy(Info->FileName, Name.Buffer, Name.Length);
    RtlFreeUnicodeString(&Name);
    Status = NtSetInformationFile(File, &Io, Info, Size, FileRenameInformation);
    free(Info);
    NtClose(File);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

static time_t
UnixTime(LARGE_INTEGER Time)
{
    return (Time.QuadPart - 116444736000000000LL) / 10000000;
}

static int
QueryStat(HANDLE File, struct stat *Info)
{
    FILE_STANDARD_INFORMATION Standard;
    FILE_BASIC_INFORMATION Basic;
    FILE_INTERNAL_INFORMATION Internal;
    FILE_FS_SIZE_INFORMATION Size;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Length;
    union
    {
        FILE_FS_VOLUME_INFORMATION Volume;
        BYTE Buffer[sizeof(FILE_FS_VOLUME_INFORMATION) + 256 * sizeof(WCHAR)];
    } Fs;
    union
    {
        SECURITY_DESCRIPTOR Descriptor;
        BYTE Buffer[sizeof(SECURITY_DESCRIPTOR) + 2 * SECURITY_MAX_SID_SIZE];
    } Security;
    PSID Sid;
    BOOLEAN Defaulted;

    Status = NtQueryInformationFile(File, &Io, &Standard, sizeof(Standard), FileStandardInformation);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    Status = NtQueryInformationFile(File, &Io, &Basic, sizeof(Basic), FileBasicInformation);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    memset(Info, 0, sizeof(*Info));
    Info->st_mode = Standard.Directory ? S_IFDIR | 0777 : S_IFREG | 0666;
    if (Basic.FileAttributes & FILE_ATTRIBUTE_READONLY)
        Info->st_mode &= ~0222;
    Info->st_size = Standard.EndOfFile.QuadPart;
    Info->st_blocks = (Standard.AllocationSize.QuadPart + 511) / 512;
    Info->st_atime = UnixTime(Basic.LastAccessTime);
    Info->st_mtime = UnixTime(Basic.LastWriteTime);
    Info->st_ctime = UnixTime(Basic.ChangeTime);
    Info->st_nlink = Standard.NumberOfLinks;
    if (NT_SUCCESS(NtQueryVolumeInformationFile(File, &Io, &Size, sizeof(Size), FileFsSizeInformation)))
        Info->st_blksize = Size.BytesPerSector * Size.SectorsPerAllocationUnit;
    if (NT_SUCCESS(NtQueryInformationFile(File, &Io, &Internal, sizeof(Internal), FileInternalInformation)))
        Info->st_ino = Internal.IndexNumber.QuadPart;
    if (NT_SUCCESS(NtQueryVolumeInformationFile(File, &Io, &Fs, sizeof(Fs), FileFsVolumeInformation)))
        Info->st_dev = Fs.Volume.VolumeSerialNumber;

    Info->st_uid = Info->st_gid = RTL_UNIX_UNMAPPED_ID;
    Status = NtQuerySecurityObject(
        File, OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION, &Security.Descriptor, sizeof(Security), &Length);
    if (NT_SUCCESS(Status))
    {
        if (NT_SUCCESS(RtlGetOwnerSecurityDescriptor(&Security.Descriptor, &Sid, &Defaulted)) && Sid)
            RtlQueryUnixId(NULL, Sid, FALSE, &Info->st_uid);
        if (NT_SUCCESS(RtlGetGroupSecurityDescriptor(&Security.Descriptor, &Sid, &Defaulted)) && Sid)
            RtlQueryUnixId(NULL, Sid, TRUE, &Info->st_gid);
    }
    return 0;
}

int
stat(const char *Path, struct stat *Info)
{
    HANDLE File;
    int Result;
    if (!strcmp(Path, "/dev/null"))
    {
        int Number = open(Path, O_RDONLY);
        if (Number < 0)
            return -1;
        Result = fstat(Number, Info);
        close(Number);
        return Result;
    }
    if (PsxOpen(Path, FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_OPEN, 0, &File) < 0 &&
        (errno != EACCES || PsxOpen(Path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0, &File) < 0))
        return -1;
    Result = QueryStat(File, Info);
    NtClose(File);
    return Result;
}

int
fstat(int Number, struct stat *Info)
{
    PSX_FD *File = PsxLookup(Number);
    if (!File)
        return -1;
    if (File->Device == FILE_DEVICE_NAMED_PIPE || File->Device == FILE_DEVICE_NULL ||
        File->Device == FILE_DEVICE_KEYBOARD || File->Device == FILE_DEVICE_SCREEN ||
        File->Device == FILE_DEVICE_SERIAL_PORT)
    {
        memset(Info, 0, sizeof(*Info));
        Info->st_mode = (File->Device == FILE_DEVICE_NAMED_PIPE ? S_IFIFO : S_IFCHR) | 0666;
        Info->st_nlink = 1;
        Info->st_uid = Info->st_gid = RTL_UNIX_UNMAPPED_ID;
        return 0;
    }
    return QueryStat(File->Handle, Info);
}

struct _DIR
{
    int Number;
    BOOLEAN Restart;
    struct dirent Entry;
};

DIR *
fdopendir(int Number)
{
    DIR *Directory;
    struct stat Info;
    if (fstat(Number, &Info) < 0)
        return NULL;
    if (!S_ISDIR(Info.st_mode))
    {
        errno = ENOTDIR;
        return NULL;
    }
    Directory = malloc(sizeof(*Directory));
    if (Directory)
    {
        Directory->Number = Number;
        Directory->Restart = TRUE;
    }
    return Directory;
}

DIR *
opendir(const char *Path)
{
    int Number = open(Path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *Directory;
    if (Number < 0)
        return NULL;
    Directory = fdopendir(Number);
    if (!Directory)
        close(Number);
    return Directory;
}

int
dirfd(DIR *Directory)
{
    return Directory->Number;
}

struct dirent *
readdir(DIR *Directory)
{
    union
    {
        FILE_DIRECTORY_INFORMATION Info;
        BYTE Data[sizeof(FILE_DIRECTORY_INFORMATION) + 255 * sizeof(WCHAR)];
    } Buffer;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Size;
    PSX_FD *File = PsxLookup(Directory->Number);
    if (!File)
        return NULL;
    Status = NtQueryDirectoryFile(
        File->Handle, NULL, NULL, NULL, &Io, &Buffer, sizeof(Buffer), FileDirectoryInformation, TRUE, NULL,
        Directory->Restart);
    if (Status == STATUS_NO_MORE_FILES || Status == STATUS_NO_SUCH_FILE)
        return NULL;
    if (!NT_SUCCESS(Status))
    {
        PsxError(Status);
        return NULL;
    }
    Directory->Restart = FALSE;
    Directory->Entry.d_ino = Buffer.Info.FileIndex;
    Status = RtlUnicodeToUTF8N(
        Directory->Entry.d_name, sizeof(Directory->Entry.d_name) - 1, &Size, Buffer.Info.FileName,
        Buffer.Info.FileNameLength);
    if (Status != STATUS_SUCCESS)
    {
        errno = EILSEQ;
        return NULL;
    }
    Directory->Entry.d_name[Size] = 0;
    return &Directory->Entry;
}

void
rewinddir(DIR *Directory)
{
    Directory->Restart = TRUE;
}

int
closedir(DIR *Directory)
{
    int Result = close(Directory->Number);
    free(Directory);
    return Result;
}
