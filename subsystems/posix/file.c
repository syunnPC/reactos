/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File descriptors backed by synchronous NT handles
 */

#include "psx.h"
#include <limits.h>

int __cdecl
_snwprintf(wchar_t *, size_t, const wchar_t *, ...);

PSX_FD *PsxFiles;
int PsxCapacity;
static ULONG Description;

void
PsxRestoreDescription(int Number, ULONG Id)
{
    PsxFiles[Number].Description = Id;
    if (Id > Description)
        Description = Id;
}

int
PsxReference(int Number, PSX_FD *Copy)
{
    PSX_FD *File;
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    /* A blocking transfer must survive close, dup2 and table growth without
     * keeping the descriptor lock held while the peer runs. */
    PsxEnter();
    File = PsxLookup(Number);
    if (File)
    {
        *Copy = *File;
        Status = NtDuplicateObject(
            NtCurrentProcess(), File->Handle, NtCurrentProcess(), &Copy->Handle, 0, 0, DUPLICATE_SAME_ACCESS);
    }
    PsxLeave();
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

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
    PsxFiles[Number].Description = ++Description;
    PsxFiles[Number].Handle = Handle;
    PsxFiles[Number].Flags = Flags & (O_ACCMODE | O_CLOEXEC | O_APPEND | O_NONBLOCK);
    PsxFiles[Number].Device = NT_SUCCESS(Status) ? Device.DeviceType : 0;
    return Number;
}

static int
OpenTerminal(int Flags)
{
    int i, Number = -1;
    BOOLEAN Write = (Flags & O_ACCMODE) == O_WRONLY;
    NTSTATUS Status = STATUS_NO_SUCH_DEVICE;
    HANDLE Copy;

    PsxEnter();
    for (i = 0; i < PsxCapacity; ++i)
    {
        PSX_FD *File = &PsxFiles[i];
        if (!File->Handle || !PsxIsTerminal(File))
            continue;
        if (File->Device == (Write ? FILE_DEVICE_KEYBOARD : FILE_DEVICE_SCREEN) ||
            (File->Flags & O_ACCMODE) == (Write ? O_RDONLY : O_WRONLY))
            continue;
        Status =
            NtDuplicateObject(NtCurrentProcess(), File->Handle, NtCurrentProcess(), &Copy, 0, 0, DUPLICATE_SAME_ACCESS);
        if (NT_SUCCESS(Status))
        {
            Number = PsxInstall(Available(0), Copy, Flags);
            if (Number < 0)
                NtClose(Copy);
        }
        break;
    }
    PsxLeave();
    if (Status == STATUS_NO_SUCH_DEVICE)
        return PsxFail(ENXIO);
    return NT_SUCCESS(Status) ? Number : PsxError(Status);
}

int
open(const char *Path, int Flags, ...)
{
    ACCESS_MASK Access = FILE_READ_ATTRIBUTES;
    ULONG Options = 0, Disposition;
    HANDLE File;
    int Number;
    mode_t Mode = 0666;

    if (Flags & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_CLOEXEC | O_DIRECTORY | O_NONBLOCK))
        return PsxFail(EINVAL);
    if ((Flags & O_ACCMODE) == O_ACCMODE)
        return PsxFail(EINVAL);
    if (!strcmp(Path, "/dev/tty"))
    {
        if (Flags & O_DIRECTORY)
            return PsxFail(ENOTDIR);
        return OpenTerminal(Flags);
    }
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
    if (Flags & O_CREAT)
    {
        va_list Args;
        va_start(Args, Flags);
        Mode = va_arg(Args, mode_t);
        va_end(Args);
    }
    /* Obtain attribute access for fchmod when the ACL permits it. */
    if (PsxCreate(Path, Access | FILE_WRITE_ATTRIBUTES, Disposition, Options, Mode, &File) < 0)
    {
        if ((errno != EACCES && errno != EROFS) || PsxCreate(Path, Access, Disposition, Options, Mode, &File) < 0)
            return -1;
    }
    PsxEnter();
    Number = PsxInstall(Available(0), File, Flags);
    PsxLeave();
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
    PSX_FD *File;
    NTSTATUS Status = STATUS_INVALID_HANDLE;

    PsxEnter();
    File = PsxLookup(Number);
    if (File)
    {
        Status = NtClose(File->Handle);
        File->Handle = NULL;
    }
    PsxLeave();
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
    int Number;
    PsxEnter();
    Number = Duplicate(Old, Available(0), 0);
    PsxLeave();
    return Number;
}

int
dup2(int Old, int New)
{
    int Number;
    PsxEnter();
    Number = Duplicate(Old, New, 0);
    PsxLeave();
    return Number;
}

static int
SetFlags(PSX_FD *File, int Flags)
{
    int i;
    const int Mutable = O_NONBLOCK | O_APPEND;
    if (File->Device == FILE_DEVICE_NAMED_PIPE && ((File->Flags ^ Flags) & O_NONBLOCK))
    {
        IO_STATUS_BLOCK Io;
        NTSTATUS Status;
        FILE_PIPE_INFORMATION Info;
        Info.ReadMode = FILE_PIPE_BYTE_STREAM_MODE;
        Info.CompletionMode = Flags & O_NONBLOCK ? FILE_PIPE_COMPLETE_OPERATION : FILE_PIPE_QUEUE_OPERATION;
        Status = NtSetInformationFile(File->Handle, &Io, &Info, sizeof(Info), FilePipeInformation);
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
    }
    for (i = 0; i < PsxCapacity; ++i)
    {
        if (PsxFiles[i].Handle && PsxFiles[i].Description == File->Description)
            PsxFiles[i].Flags = (PsxFiles[i].Flags & ~Mutable) | (Flags & Mutable);
    }
    return 0;
}

static int
Control(int Number, int Command, va_list Args)
{
    PSX_FD *File = PsxLookup(Number);
    int Arg;

    if (!File)
        return -1;
    switch (Command)
    {
        case F_GETFD:
            return (File->Flags & O_CLOEXEC) ? FD_CLOEXEC : 0;
        case F_GETFL:
            return File->Flags & ~O_CLOEXEC;
        case F_SETFL:
            return SetFlags(File, va_arg(Args, int));
        case F_SETFD:
        case F_DUPFD:
        case F_DUPFD_CLOEXEC:
            Arg = va_arg(Args, int);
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
fcntl(int Number, int Command, ...)
{
    int Result;
    va_list Args;
    va_start(Args, Command);
    PsxEnter();
    Result = Control(Number, Command, Args);
    PsxLeave();
    va_end(Args);
    return Result;
}

int
isatty(int Number)
{
    PSX_FD *File;
    int Terminal = 0;
    PsxEnter();
    File = PsxLookup(Number);
    if (File)
    {
        Terminal = PsxIsTerminal(File);
        if (!Terminal)
            errno = ENOTTY;
    }
    PsxLeave();
    return Terminal;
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
Transfer(PSX_FD *File, void *Buffer, size_t Count, BOOLEAN Write)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    LARGE_INTEGER Offset = {0};
    PLARGE_INTEGER Position = NULL;
    ULONG Size = (ULONG)min(Count, INT_MAX);

    if ((File->Flags & O_ACCMODE) == (Write ? O_RDONLY : O_WRONLY))
        return PsxFail(EBADF);
    if (!Size)
        return 0;
    if (PsxDispatch() && !pthread_self()->Restart)
        return PsxFail(EINTR);
    if (PsxIsTerminal(File))
        return Write ? PsxTerminalWrite(File, Buffer, Size) : PsxTerminalRead(File, Buffer, Size);
    if (File->Device == FILE_DEVICE_NAMED_PIPE)
    {
        while (!(PsxEvents(File) & ((Write ? POLLOUT : POLLIN) | POLLERR | POLLHUP)))
        {
            if (File->Flags & O_NONBLOCK)
                return PsxFail(EAGAIN);
            if (PsxPause(100000) && !pthread_self()->Restart)
                return PsxFail(EINTR);
        }
    }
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
    if (Write && !Io.Information && (File->Flags & O_NONBLOCK))
        return PsxFail(EAGAIN);
    return Io.Information;
}

ssize_t
read(int Number, void *Buffer, size_t Count)
{
    PSX_FD File;
    ssize_t Result;
    if (PsxReference(Number, &File) < 0)
        return -1;
    Result = Transfer(&File, Buffer, Count, FALSE);
    NtClose(File.Handle);
    return Result;
}

ssize_t
write(int Number, const void *Buffer, size_t Count)
{
    PSX_FD File;
    ssize_t Result;
    if (PsxReference(Number, &File) < 0)
        return -1;
    Result = Transfer(&File, (void *)Buffer, Count, TRUE);
    NtClose(File.Handle);
    if (Result < 0 && errno == EPIPE)
        raise(SIGPIPE);
    return Result;
}

static off_t
LseekLocked(int Number, off_t Offset, int Origin)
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

off_t
lseek(int Number, off_t Offset, int Origin)
{
    off_t Result;
    PsxEnter();
    Result = LseekLocked(Number, Offset, Origin);
    PsxLeave();
    return Result;
}

static int
FtruncateLocked(int Number, off_t Size)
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
ftruncate(int Number, off_t Size)
{
    int Result;
    PsxEnter();
    Result = FtruncateLocked(Number, Size);
    PsxLeave();
    return Result;
}

int
fsync(int Number)
{
    PSX_FD File;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;
    if (PsxReference(Number, &File) < 0)
        return -1;
    Status = NtFlushBuffersFile(File.Handle, &Io);
    NtClose(File.Handle);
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

    PsxEnter();
    _snwprintf(
        Buffer, ARRAYSIZE(Buffer), L"\\Device\\NamedPipe\\psx.%p.%lu", NtCurrentTeb()->ClientId.UniqueProcess,
        ++Serial);
    PsxLeave();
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
        &Writer, FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES, &Attributes, &Io, FILE_SHARE_READ,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Reader);
        return PsxError(Status);
    }
    PsxEnter();
    Input = PsxInstall(Available(0), Reader, O_RDONLY);
    Output = Input < 0 ? -1 : PsxInstall(Available(0), Writer, O_WRONLY);
    if (Output < 0)
    {
        if (Input >= 0)
            PsxFiles[Input].Handle = NULL;
        PsxLeave();
        NtClose(Reader);
        NtClose(Writer);
        return -1;
    }
    PsxLeave();
    Pair[0] = Input;
    Pair[1] = Output;
    return 0;
}
