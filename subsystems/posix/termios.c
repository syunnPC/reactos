/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Console line discipline and serial terminal I/O
 */

#include "psx.h"
#include <ntddkbd.h>
#undef IOCTL_SERIAL_LSRMST_INSERT
#undef SERIAL_LSRMST_ESCAPE
#undef SERIAL_LSRMST_LSR_DATA
#undef SERIAL_LSRMST_LSR_NODATA
#undef SERIAL_LSRMST_MST
#include <ntddser.h>
#include <winnls.h>
#include <reactos/libs/ntcon.h>
#include <reactos/drivers/blue/ntconio.h>

static struct termios Settings = {ICRNL,   OPOST | ONLCR, CS8 | CREAD, ICANON | ECHO | ISIG, {4, 127, 21, 1, 0, 3},
                                  B115200, B115200};
static RTL_SRWLOCK InputLock, OutputLock;
static char Line[4096];
static ULONG Used, ReadyBytes;
static BOOLEAN End;
static HANDLE KeyThread;
static NTSTATUS KeyStatus;
static WCHAR Key[2];
static ULONG Units;

void
PsxResetTerminal(void)
{
    RtlInitializeSRWLock(&InputLock);
    RtlInitializeSRWLock(&OutputLock);
    KeyThread = NULL;
    Used = ReadyBytes = 0;
    End = FALSE;
}

speed_t
cfgetispeed(const struct termios *Mode)
{
    return Mode->c_ispeed;
}

speed_t
cfgetospeed(const struct termios *Mode)
{
    return Mode->c_ospeed;
}

static int
SetSpeed(speed_t *Field, speed_t Speed)
{
    static const speed_t Rates[] = {B0,    B50,   B75,   B110,  B134,  B150,   B200,   B300,   B600,
                                    B1200, B1800, B2400, B4800, B9600, B19200, B38400, B57600, B115200};
    unsigned i;

    for (i = 0; i < ARRAYSIZE(Rates); ++i)
    {
        if (Speed == Rates[i])
        {
            *Field = Speed;
            return 0;
        }
    }
    return PsxFail(EINVAL);
}

int
cfsetispeed(struct termios *Mode, speed_t Speed)
{
    return SetSpeed(&Mode->c_ispeed, Speed ? Speed : Mode->c_ospeed);
}

int
cfsetospeed(struct termios *Mode, speed_t Speed)
{
    return SetSpeed(&Mode->c_ospeed, Speed);
}

int
tcgetattr(int Number, struct termios *Mode)
{
    if (!isatty(Number))
        return -1;
    RtlAcquireSRWLockShared(&InputLock);
    *Mode = Settings;
    RtlReleaseSRWLockShared(&InputLock);
    return 0;
}

static NTSTATUS
Finish(HANDLE Handle, NTSTATUS Status, IO_STATUS_BLOCK *Io)
{
    if (Status != STATUS_PENDING)
        return Status;
    Status = NtWaitForSingleObject(Handle, FALSE, NULL);
    return NT_SUCCESS(Status) ? Io->Status : Status;
}

static NTSTATUS
Control(HANDLE Handle, ULONG Code, void *In, ULONG Size, void *Out, ULONG Length)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status = NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, Code, In, Size, Out, Length);
    return Finish(Handle, Status, &Io);
}

static int
Configure(int Number, int Queue, const struct termios *Mode)
{
    PSX_FD File;
    ULONG Purge = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    if (PsxReference(Number, &File) < 0)
        return -1;
    if (!PsxIsTerminal(&File))
    {
        NtClose(File.Handle);
        return PsxFail(ENOTTY);
    }
    RtlAcquireSRWLockExclusive(&InputLock);
    RtlAcquireSRWLockExclusive(&OutputLock);
    if (Queue == TCIFLUSH || Queue == TCIOFLUSH)
    {
        LARGE_INTEGER Zero = {0};
        Used = ReadyBytes = 0;
        End = FALSE;
        Purge |= SERIAL_PURGE_RXCLEAR;
        if (KeyThread && NtWaitForSingleObject(KeyThread, FALSE, &Zero) == STATUS_SUCCESS)
        {
            NtClose(KeyThread);
            KeyThread = NULL;
        }
    }
    if (Queue == TCOFLUSH || Queue == TCIOFLUSH)
        Purge |= SERIAL_PURGE_TXCLEAR;
    if (Purge && File.Device == FILE_DEVICE_SERIAL_PORT)
        Status = Control(File.Handle, IOCTL_SERIAL_PURGE, &Purge, sizeof(Purge), NULL, 0);
    if (Mode && NT_SUCCESS(Status))
    {
        Settings = *Mode;
        if (!(Mode->c_lflag & ICANON))
            ReadyBytes = Used;
    }
    RtlReleaseSRWLockExclusive(&OutputLock);
    RtlReleaseSRWLockExclusive(&InputLock);
    NtClose(File.Handle);
    return NT_SUCCESS(Status) ? 0 : PsxError(Status);
}

int
tcsetattr(int Number, int When, const struct termios *Mode)
{
    if (When != TCSANOW && When != TCSADRAIN && When != TCSAFLUSH)
        return PsxFail(EINVAL);
    /* Output is synchronous. Acquiring OutputLock drains the active write. */
    return Configure(Number, When == TCSAFLUSH ? TCIFLUSH : -1, Mode);
}

int
tcflush(int Number, int Queue)
{
    if (Queue != TCIFLUSH && Queue != TCOFLUSH && Queue != TCIOFLUSH)
        return PsxFail(EINVAL);
    return Configure(Number, Queue, NULL);
}

static ssize_t
Output(PSX_FD *File, const char *Buffer, ULONG Size)
{
    char Bytes[512];
    WCHAR Wide[512];
    ULONG Done = 0, Count, Length, i, Written;
    LARGE_INTEGER Offset = {0};
    NTSTATUS Status;
    IO_STATUS_BLOCK Io;
    BOOLEAN CrLf = (Settings.c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR);

    while (Done < Size)
    {
        Count = min(Size - Done, sizeof(Bytes) / 2);
        if (Done + Count < Size)
        {
            while (Count && (Buffer[Done + Count] & 0xc0) == 0x80)
                --Count;
            if (!Count)
                return Done ? (ssize_t)Done : PsxFail(EILSEQ);
        }
        Length = 0;
        for (i = 0; i < Count; ++i)
        {
            if (CrLf && Buffer[Done + i] == '\n')
                Bytes[Length++] = '\r';
            Bytes[Length++] = Buffer[Done + i];
        }
        if (File->Device == FILE_DEVICE_SCREEN)
        {
            Status = RtlUTF8ToUnicodeN(Wide, sizeof(Wide), &Length, Bytes, Length);
            if (NT_SUCCESS(Status))
                Status = Control(File->Handle, IOCTL_CONSOLE_WRITE_UNICODE, Wide, Length, NULL, 0);
        }
        else
        {
            Written = 0;
            do
            {
                Status =
                    NtWriteFile(File->Handle, NULL, NULL, NULL, &Io, Bytes + Written, Length - Written, &Offset, NULL);
                Status = Finish(File->Handle, Status, &Io);
                if (!NT_SUCCESS(Status))
                    break;
                if (!Io.Information)
                {
                    Status = STATUS_IO_DEVICE_ERROR;
                    break;
                }
                Written += Io.Information;
            } while (Written < Length);
        }
        if (!NT_SUCCESS(Status))
            return Done ? (ssize_t)Done : PsxError(Status);
        Done += Count;
    }
    return Done;
}

ssize_t
PsxTerminalWrite(PSX_FD *File, const char *Buffer, ULONG Size)
{
    ssize_t Result;
    if (File->Device == FILE_DEVICE_KEYBOARD)
    {
        int OutputFd = open("/dev/tty", O_WRONLY | O_CLOEXEC);
        if (OutputFd < 0)
            return -1;
        Result = write(OutputFd, Buffer, Size);
        close(OutputFd);
        return Result;
    }
    RtlAcquireSRWLockExclusive(&OutputLock);
    Result = Output(File, Buffer, Size);
    RtlReleaseSRWLockExclusive(&OutputLock);
    return Result;
}

/* Keep one synchronous class-driver read outstanding across timed polls. */
static NTSTATUS NTAPI
ReadKey(void *Handle)
{
    KEYBOARD_INPUT_DATA Input;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Offset = {0};

    KeyStatus = STATUS_SUCCESS;
    if (!NtConTranslateInput(NULL, Key))
    {
        do
        {
            KeyStatus = NtReadFile(Handle, NULL, NULL, NULL, &Io, &Input, sizeof(Input), &Offset, NULL);
            KeyStatus = Finish(Handle, KeyStatus, &Io);
            if (!NT_SUCCESS(KeyStatus) || Io.Information != sizeof(Input))
            {
                if (NT_SUCCESS(KeyStatus))
                    KeyStatus = STATUS_IO_DEVICE_ERROR;
                break;
            }
        } while (!NtConTranslateInput(&Input, Key));
    }
    Units = IS_HIGH_SURROGATE(Key[0]) && NtConTranslateInput(NULL, Key + 1) ? 2 : 1;
    NtClose(Handle);
    return KeyStatus;
}

static int
GetInput(PSX_FD *File, char *Bytes)
{
    LARGE_INTEGER Zero = {0};
    IO_STATUS_BLOCK Io;
    SERIAL_STATUS State;
    NTSTATUS Status;
    HANDLE Copy;
    ULONG Length;

    if (File->Device == FILE_DEVICE_SERIAL_PORT)
    {
        Status = Control(File->Handle, IOCTL_SERIAL_GET_COMMSTATUS, NULL, 0, &State, sizeof(State));
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
        if (!State.AmountInInQueue)
            return 0;
        Status = NtReadFile(File->Handle, NULL, NULL, NULL, &Io, Bytes, 1, &Zero, NULL);
        Status = Finish(File->Handle, Status, &Io);
        return NT_SUCCESS(Status) ? (int)Io.Information : PsxError(Status);
    }
    if (!KeyThread)
    {
        Status =
            NtDuplicateObject(NtCurrentProcess(), File->Handle, NtCurrentProcess(), &Copy, 0, 0, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
        Status =
            NtCreateThreadEx(&KeyThread, THREAD_ALL_ACCESS, NULL, NtCurrentProcess(), ReadKey, Copy, 0, 0, 0, 0, NULL);
        if (!NT_SUCCESS(Status))
        {
            NtClose(Copy);
            return PsxError(Status);
        }
    }
    if (NtWaitForSingleObject(KeyThread, FALSE, &Zero) == STATUS_TIMEOUT)
        return 0;
    NtClose(KeyThread);
    KeyThread = NULL;
    if (!NT_SUCCESS(KeyStatus))
        return PsxError(KeyStatus);
    Status = RtlUnicodeToUTF8N(Bytes, 4, &Length, Key, Units * sizeof(WCHAR));
    return NT_SUCCESS(Status) ? (int)Length : PsxError(Status);
}

static void
Echo(PSX_FD *File, const char *Text, ULONG Count)
{
    PSX_FD Screen;
    if (!(Settings.c_lflag & ECHO))
        return;
    if (File->Device == FILE_DEVICE_SERIAL_PORT)
        PsxTerminalWrite(File, Text, Count);
    else if (PsxReference(STDOUT_FILENO, &Screen) == 0)
    {
        if (Screen.Device == FILE_DEVICE_SCREEN)
            PsxTerminalWrite(&Screen, Text, Count);
        NtClose(Screen.Handle);
    }
}

static int
Fill(PSX_FD *File, ULONG Limit)
{
    BOOLEAN Canonical = !!(Settings.c_lflag & ICANON);
    char Bytes[4];
    int Count;

    while (!End && (!Canonical || !ReadyBytes) && Used < Limit)
    {
        Count = GetInput(File, Bytes);
        if (Count <= 0)
            return Count;
        if (Bytes[0] == '\r' && (Settings.c_iflag & ICRNL))
            Bytes[0] = '\n';
        if ((Settings.c_lflag & ISIG) && Bytes[0] == Settings.c_cc[VINTR])
        {
            Used = ReadyBytes = 0;
            return -2;
        }
        if (Canonical)
        {
            if (Bytes[0] == Settings.c_cc[VEOF])
            {
                ReadyBytes = Used;
                End = !Used;
                break;
            }
            if (Bytes[0] == Settings.c_cc[VERASE] || Bytes[0] == '\b' || Bytes[0] == Settings.c_cc[VKILL])
            {
                while (Used)
                {
                    while (--Used && (Line[Used] & 0xc0) == 0x80)
                        ;
                    Echo(File, "\b \b", 3);
                    if (Bytes[0] != Settings.c_cc[VKILL])
                        break;
                }
                continue;
            }
            if (Used + Count >= sizeof(Line) && Bytes[0] != '\n')
                continue;
        }
        Count = min((ULONG)Count, sizeof(Line) - Used);
        memcpy(Line + Used, Bytes, Count);
        Used += Count;
        Echo(File, Bytes, Count);
        if (!Canonical || Bytes[0] == '\n')
            ReadyBytes = Used;
    }
    return 0;
}

static int
Input(PSX_FD *File, char *Buffer, ULONG Size)
{
    LONGLONG Deadline = 0, Delay;
    ULONG Minimum, Before;
    int Result;
    BOOLEAN Canonical;

    for (;;)
    {
        RtlAcquireSRWLockExclusive(&InputLock);
        Canonical = !!(Settings.c_lflag & ICANON);
        Minimum = Canonical ? 1 : min(Size, Settings.c_cc[VMIN]);
        Delay = Canonical ? 0 : Settings.c_cc[VTIME] * 1000000LL;
        Before = ReadyBytes;
        Result = Fill(File, Canonical ? sizeof(Line) : min(Size, sizeof(Line)));
        if (Result < 0)
        {
            RtlReleaseSRWLockExclusive(&InputLock);
            if (Result == -2)
            {
                raise(SIGINT);
                return PsxFail(EINTR);
            }
            return -1;
        }
        if (!Buffer)
        {
            Result = ReadyBytes || End;
            RtlReleaseSRWLockExclusive(&InputLock);
            return Result;
        }
        if (Delay && (!Minimum || ReadyBytes) && (!Deadline || Before != ReadyBytes))
            Deadline = PsxTicks() + Delay;
        if (End || (ReadyBytes && ReadyBytes >= Minimum) || (!Minimum && !Delay) ||
            (Deadline && PsxTicks() >= Deadline) || (File->Flags & O_NONBLOCK))
        {
            Result = min(ReadyBytes, Size);
            if (!Result && !End && (File->Flags & O_NONBLOCK))
                Result = PsxFail(EAGAIN);
            else
            {
                memcpy(Buffer, Line, Result);
                ReadyBytes -= Result;
                Used -= Result;
                memmove(Line, Line + Result, Used);
                End = FALSE;
            }
            RtlReleaseSRWLockExclusive(&InputLock);
            return Result;
        }
        RtlReleaseSRWLockExclusive(&InputLock);
        if (PsxPause(100000) && !pthread_self()->Restart)
            return PsxFail(EINTR);
    }
}

int
PsxTerminalReady(PSX_FD *File)
{
    return Input(File, NULL, 1);
}

ssize_t
PsxTerminalRead(PSX_FD *File, char *Buffer, ULONG Size)
{
    return Input(File, Buffer, Size);
}
