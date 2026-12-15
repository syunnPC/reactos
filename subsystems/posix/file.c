/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File descriptors backed by synchronous NT handles
 */

#include "psx.h"
#include <limits.h>
#include <ntddkbd.h>
#include <winnls.h>
#include <reactos/libs/ntcon.h>
#include <reactos/drivers/blue/ntconio.h>

int __cdecl
_snwprintf(wchar_t *, size_t, const wchar_t *, ...);

PSX_FD *PsxFiles;
int PsxCapacity;

PSX_FD *
PsxLookup(int Number)
{
    if (Number < 0 || Number >= PsxCapacity || !PsxFiles[Number].Handle)
    {
        errno = EBADF;
        return NULL;
    }
    return &PsxFiles[Number];
}

static int
Reserve(int Number)
{
    PSX_FD *Files;
    int Capacity;

    if (Number < PsxCapacity)
        return 0;
    if ((size_t)Number >= (size_t)-1 / sizeof(*Files) || Number == INT_MAX)
        return PsxFail(EMFILE);
    Capacity = max(Number + 1, PsxCapacity < INT_MAX / 2 ? PsxCapacity * 2 : INT_MAX);
    if ((size_t)Capacity > (size_t)-1 / sizeof(*Files))
        Capacity = Number + 1;
    Files = realloc(PsxFiles, Capacity * sizeof(*Files));
    if (!Files)
        return -1;
    memset(Files + PsxCapacity, 0, (Capacity - PsxCapacity) * sizeof(*Files));
    PsxFiles = Files;
    PsxCapacity = Capacity;
    return 0;
}

static int
Available(int Start)
{
    while (Start < PsxCapacity && PsxFiles[Start].Handle)
        ++Start;
    return Start;
}

int
PsxInstall(int Number, HANDLE Handle, int Flags)
{
    OBJECT_HANDLE_FLAG_INFORMATION Inherit = {TRUE, FALSE};
    FILE_FS_DEVICE_INFORMATION Device;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (Reserve(Number) < 0)
        return -1;
    /* fork inherits every descriptor, including those marked close-on-exec. */
    Status = NtSetInformationObject(Handle, ObjectHandleFlagInformation, &Inherit, sizeof(Inherit));
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    Status = NtQueryVolumeInformationFile(Handle, &Io, &Device, sizeof(Device), FileFsDeviceInformation);
    PsxFiles[Number].Handle = Handle;
    PsxFiles[Number].Flags = Flags & (O_ACCMODE | O_CLOEXEC | O_APPEND);
    PsxFiles[Number].Device = NT_SUCCESS(Status) ? Device.DeviceType : 0;
    return Number;
}

int
open(const char *Path, int Flags, ...)
{
    ACCESS_MASK Access = FILE_READ_ATTRIBUTES;
    ULONG Options = 0, Disposition;
    HANDLE File;
    int Number;

    if (Flags & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_CLOEXEC | O_DIRECTORY))
        return PsxFail(EINVAL);
    if ((Flags & O_ACCMODE) == O_ACCMODE)
        return PsxFail(EINVAL);
    if ((Flags & O_ACCMODE) != O_WRONLY)
        Access |= FILE_READ_DATA;
    if ((Flags & O_ACCMODE) != O_RDONLY)
    {
        Access |= FILE_WRITE_DATA | FILE_APPEND_DATA;
        Options |= FILE_NON_DIRECTORY_FILE;
    }
    if (Flags & O_DIRECTORY)
    {
        if (Options || (Flags & O_CREAT))
            return PsxFail(EINVAL);
        Options = FILE_DIRECTORY_FILE;
    }
    if ((Flags & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL))
        Disposition = FILE_CREATE;
    else if (Flags & O_TRUNC)
        Disposition = (Flags & O_CREAT) ? FILE_OVERWRITE_IF : FILE_OVERWRITE;
    else
        Disposition = (Flags & O_CREAT) ? FILE_OPEN_IF : FILE_OPEN;
    if (PsxOpen(Path, Access, Disposition, Options, &File) < 0)
        return -1;
    Number = PsxInstall(Available(0), File, Flags);
    if (Number < 0)
        NtClose(File);
    return Number;
}

int
creat(const char *Path, mode_t Mode)
{
    return open(Path, O_WRONLY | O_CREAT | O_TRUNC, Mode);
}

int
close(int Number)
{
    PSX_FD *File = PsxLookup(Number);
    NTSTATUS Status;
    if (!File)
        return -1;
    Status = NtClose(File->Handle);
    File->Handle = NULL;
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

static int
Duplicate(int Old, int New, int Flags)
{
    HANDLE Handle;
    NTSTATUS Status;

    if (!PsxLookup(Old))
        return -1;
    if (New < 0)
        return PsxFail(EBADF);
    if (Old == New)
        return New;
    if (Reserve(New) < 0)
        return -1;
    Status = NtDuplicateObject(
        NtCurrentProcess(), PsxFiles[Old].Handle, NtCurrentProcess(), &Handle, 0, OBJ_INHERIT, DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    if (PsxFiles[New].Handle)
        NtClose(PsxFiles[New].Handle);
    PsxFiles[New] = PsxFiles[Old];
    PsxFiles[New].Handle = Handle;
    PsxFiles[New].Flags = (PsxFiles[New].Flags & ~O_CLOEXEC) | Flags;
    return New;
}

int
dup(int Old)
{
    return Duplicate(Old, Available(0), 0);
}

int
dup2(int Old, int New)
{
    return Duplicate(Old, New, 0);
}

int
fcntl(int Number, int Command, ...)
{
    PSX_FD *File = PsxLookup(Number);
    int Arg;
    va_list Args;

    if (!File)
        return -1;
    switch (Command)
    {
        case F_GETFD:
            return (File->Flags & O_CLOEXEC) ? FD_CLOEXEC : 0;
        case F_GETFL:
            return File->Flags & ~O_CLOEXEC;
        case F_SETFD:
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
            va_start(Args, Command);
            Arg = va_arg(Args, int);
            va_end(Args);
            if (Command == F_SETFD)
            {
                File->Flags = (File->Flags & ~O_CLOEXEC) | ((Arg & FD_CLOEXEC) ? O_CLOEXEC : 0);
                return 0;
            }
            if (Arg < 0)
                return PsxFail(EINVAL);
            return Duplicate(Number, Available(Arg), Command == F_DUPFD ? 0 : O_CLOEXEC);
        default:
            return PsxFail(EINVAL);
    }
}

int
isatty(int Number)
{
    PSX_FD *File = PsxLookup(Number);
    if (!File)
        return 0;
    if (File->Device == FILE_DEVICE_KEYBOARD || File->Device == FILE_DEVICE_SCREEN ||
        File->Device == FILE_DEVICE_SERIAL_PORT)
        return 1;
    errno = ENOTTY;
    return 0;
}

static NTSTATUS
FinishIo(HANDLE Handle, NTSTATUS Status, PIO_STATUS_BLOCK Io)
{
    if (Status != STATUS_PENDING)
        return Status;
    Status = NtWaitForSingleObject(Handle, FALSE, NULL);
    return NT_SUCCESS(Status) ? Io->Status : Status;
}

static ssize_t
ReadKeyboard(HANDLE Handle, void *Buffer, ULONG Size)
{
    static char Bytes[4];
    static ULONG Remaining;
    KEYBOARD_INPUT_DATA Input;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Offset = {0};
    WCHAR Key[2];
    ULONG Count;
    NTSTATUS Status;

    if (!Remaining)
    {
        if (!NtConTranslateInput(NULL, Key))
        {
            do
            {
                Status = NtReadFile(Handle, NULL, NULL, NULL, &Io, &Input, sizeof(Input), &Offset, NULL);
                Status = FinishIo(Handle, Status, &Io);
                if (!NT_SUCCESS(Status))
                    return PsxError(Status);
                if (Io.Information != sizeof(Input))
                    return PsxFail(EIO);
            } while (!NtConTranslateInput(&Input, Key));
        }
        if (Key[0] == L'\r')
            Key[0] = L'\n';
        if (Key[0] == 4)
            return 0;
        Count = 1;
        if (IS_HIGH_SURROGATE(Key[0]) && NtConTranslateInput(NULL, Key + 1))
            ++Count;
        Status = RtlUnicodeToUTF8N(Bytes, sizeof(Bytes), &Remaining, Key, Count * sizeof(WCHAR));
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
    }
    Count = min(Remaining, Size);
    memcpy(Buffer, Bytes, Count);
    Remaining -= Count;
    memmove(Bytes, Bytes + Count, Remaining);
    return Count;
}

static ssize_t
WriteScreen(HANDLE Handle, const char *Bytes, ULONG Size)
{
    WCHAR Text[512];
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    ULONG Count, Length, Used = 0;

    while (Used < Size)
    {
        Count = min(Size - Used, ARRAYSIZE(Text));
        if (Used + Count < Size)
        {
            while (Count && (Bytes[Used + Count] & 0xc0) == 0x80)
                --Count;
            if (!Count)
                Count = ARRAYSIZE(Text);
        }
        Status = RtlUTF8ToUnicodeN(Text, sizeof(Text), &Length, Bytes + Used, Count);
        if (NT_SUCCESS(Status))
        {
            Status = NtDeviceIoControlFile(
                Handle, NULL, NULL, NULL, &Io, IOCTL_CONSOLE_WRITE_UNICODE, Text, Length, NULL, 0);
            Status = FinishIo(Handle, Status, &Io);
        }
        if (!NT_SUCCESS(Status))
        {
            if (Used)
                return Used;
            return PsxError(Status);
        }
        Used += Count;
    }
    return Used;
}

static ssize_t
Transfer(int Number, void *Buffer, size_t Count, BOOLEAN Write)
{
    PSX_FD *File = PsxLookup(Number);
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    LARGE_INTEGER Offset = {0};
    PLARGE_INTEGER Position = NULL;
    ULONG Size = (ULONG)min(Count, INT_MAX);

    if (!File)
        return -1;
    if ((File->Flags & O_ACCMODE) == (Write ? O_RDONLY : O_WRONLY))
        return PsxFail(EBADF);
    if (!Size)
        return 0;
    if (!Write && File->Device == FILE_DEVICE_KEYBOARD)
        return ReadKeyboard(File->Handle, Buffer, Size);
    if (Write && File->Device == FILE_DEVICE_SCREEN)
        return WriteScreen(File->Handle, Buffer, Size);
    if (File->Device == FILE_DEVICE_SERIAL_PORT)
        Position = &Offset;
    else if (Write && (File->Flags & O_APPEND))
    {
        Offset.QuadPart = -1;
        Position = &Offset;
    }
    if (Write)
        Status = NtWriteFile(File->Handle, NULL, NULL, NULL, &Io, Buffer, Size, Position, NULL);
    else
        Status = NtReadFile(File->Handle, NULL, NULL, NULL, &Io, Buffer, Size, Position, NULL);
    Status = FinishIo(File->Handle, Status, &Io);
    if (!Write && (Status == STATUS_END_OF_FILE || Status == STATUS_PIPE_BROKEN || Status == STATUS_PIPE_CLOSING ||
                   Status == STATUS_PIPE_DISCONNECTED))
        return 0;
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    return Io.Information;
}

ssize_t
read(int Number, void *Buffer, size_t Count)
{
    return Transfer(Number, Buffer, Count, FALSE);
}

ssize_t
write(int Number, const void *Buffer, size_t Count)
{
    return Transfer(Number, (void *)Buffer, Count, TRUE);
}

off_t
lseek(int Number, off_t Offset, int Origin)
{
    PSX_FD *File = PsxLookup(Number);
    FILE_POSITION_INFORMATION Position;
    FILE_STANDARD_INFORMATION Standard;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    off_t Base = 0;

    if (!File)
        return -1;
    if (File->Device == FILE_DEVICE_NAMED_PIPE)
        return PsxFail(ESPIPE);
    if (Origin == SEEK_CUR)
    {
        Status = NtQueryInformationFile(File->Handle, &Io, &Position, sizeof(Position), FilePositionInformation);
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
        Base = Position.CurrentByteOffset.QuadPart;
        if (!Offset)
            return Base;
    }
    else if (Origin == SEEK_END)
    {
        Status = NtQueryInformationFile(File->Handle, &Io, &Standard, sizeof(Standard), FileStandardInformation);
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
        Base = Standard.EndOfFile.QuadPart;
    }
    else if (Origin != SEEK_SET)
        return PsxFail(EINVAL);
    if (Offset < -Base)
        return PsxFail(EINVAL);
    if (Offset > MAXLONGLONG - Base)
        return PsxFail(EOVERFLOW);
    Position.CurrentByteOffset.QuadPart = Base + Offset;
    Status = NtSetInformationFile(File->Handle, &Io, &Position, sizeof(Position), FilePositionInformation);
    return NT_SUCCESS(Status) ? Position.CurrentByteOffset.QuadPart : PsxError(Status);
}

int
ftruncate(int Number, off_t Size)
{
    PSX_FD *File = PsxLookup(Number);
    FILE_END_OF_FILE_INFORMATION End;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    if (!File)
        return -1;
    if (Size < 0 || (File->Flags & O_ACCMODE) == O_RDONLY)
        return PsxFail(EINVAL);
    End.EndOfFile.QuadPart = Size;
    Status = NtSetInformationFile(File->Handle, &Io, &End, sizeof(End), FileEndOfFileInformation);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

int
fsync(int Number)
{
    PSX_FD *File = PsxLookup(Number);
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    if (!File)
        return -1;
    Status = NtFlushBuffersFile(File->Handle, &Io);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

int
pipe(int Pair[2])
{
    static ULONG Serial;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Timeout;
    HANDLE Reader, Writer;
    NTSTATUS Status;
    int Input, Output;

    _snwprintf(
        Buffer, ARRAYSIZE(Buffer), L"\\Device\\NamedPipe\\psx.%p.%lu", NtCurrentTeb()->ClientId.UniqueProcess,
        ++Serial);
    RtlInitUnicodeString(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Timeout.QuadPart = -1200000000;
    Status = NtCreateNamedPipeFile(
        &Reader, FILE_GENERIC_READ | FILE_WRITE_ATTRIBUTES, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_CREATE, FILE_SYNCHRONOUS_IO_NONALERT, FILE_PIPE_BYTE_STREAM_TYPE, FILE_PIPE_BYTE_STREAM_MODE,
        FILE_PIPE_QUEUE_OPERATION, 1, 16384, 16384, &Timeout);
    if (!NT_SUCCESS(Status))
        return PsxError(Status);
    Status = NtOpenFile(
        &Writer, FILE_GENERIC_WRITE, &Attributes, &Io, FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Reader);
        return PsxError(Status);
    }
    Input = PsxInstall(Available(0), Reader, O_RDONLY);
    Output = Input < 0 ? -1 : PsxInstall(Available(0), Writer, O_WRONLY);
    if (Output < 0)
    {
        if (Input >= 0)
            PsxFiles[Input].Handle = NULL;
        NtClose(Reader);
        NtClose(Writer);
        return -1;
    }
    Pair[0] = Input;
    Pair[1] = Output;
    return 0;
}
