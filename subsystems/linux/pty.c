/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Shared pseudoterminals and terminal line discipline
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include <ndk/kefuncs.h>

#define LX_RING_SIZE 8192
#define LX_ISIG 1
#define LX_ICANON 2
#define LX_ECHO 8

typedef struct
{
    ULONG Head, Count, Ready;
    UCHAR Data[LX_RING_SIZE];
    UCHAR End[LX_RING_SIZE];
} LX_RING;

typedef struct
{
    LX_STATE State;
    ULONG Group, Session;
    BOOLEAN Locked, Connected;
    LX_TERMIOS Settings;
    LX_WINSIZE Size;
    LX_RING Input, Output;
} LX_PTY_STATE;

/* Each end owns a named event. Its lifetime includes inherited and
 * duplicated handles, even when a process exits without closing its fds. */
static VOID
PtyName(POBJECT_ATTRIBUTES Attributes, PUNICODE_STRING Name, PWSTR Buffer, ULONG Index, WCHAR Kind)
{
    _snwprintf(Buffer, 80, L"\\RPC Control\\LxPty-%08lx%08lx-%lu-%c",
               LxLogon.HighPart, LxLogon.LowPart, Index, Kind);
    RtlInitUnicodeString(Name, Buffer);
    InitializeObjectAttributes(Attributes, Name, OBJ_INHERIT, NULL, NULL);
}

static BOOLEAN
Present(ULONG Index, WCHAR Kind)
{
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    HANDLE Handle;

    PtyName(&Attributes, &Name, Buffer, Index, Kind);
    if (!NT_SUCCESS(NtOpenEvent(&Handle, SYNCHRONIZE, &Attributes)))
        return FALSE;
    NtClose(Handle);
    return TRUE;
}

BOOLEAN
LxPtyExists(ULONG Index)
{
    return Index < LX_PTY_COUNT && Present(Index, L'm');
}

LONG
LxPtyOpen(LX_FILE *File)
{
    static const LX_TERMIOS Defaults = {0x500, 5, 0xbf, 0x8a3b, 0,
                                        {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22}, 38400, 38400};
    BOOLEAN Master = File->Type == LxPtyMaster;
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[80];
    UNICODE_STRING Name;
    HANDLE Section;
    LARGE_INTEGER Size;
    LX_PTY_STATE *Pty;
    NTSTATUS Status = STATUS_OBJECT_NAME_NOT_FOUND;
    ULONG Index = 0;

    LxIpcLock();
    if (Master)
    {
        Size.QuadPart = sizeof(*Pty);
        for (; Index < LX_PTY_COUNT; ++Index)
        {
            PtyName(&Attributes, &Name, Buffer, Index, L'd');
            Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
            if (Status != STATUS_OBJECT_NAME_COLLISION)
                break;
        }
    }
    else
    {
        Index = !wcscmp(File->Path, L"/dev/tty") ? LxTerminalId() - 1 : _wtoi(File->Path + 9);
        if (LxPtyExists(Index))
        {
            PtyName(&Attributes, &Name, Buffer, Index, L'd');
            Status = NtOpenSection(&Section, SECTION_MAP_READ | SECTION_MAP_WRITE, &Attributes);
        }
    }
    if (NT_SUCCESS(Status))
        Status = LxAttachState(File, Section);
    if (NT_SUCCESS(Status))
    {
        File->Socket = Index;
        Pty = (LX_PTY_STATE *)File->State;
        if (Master)
        {
            Pty->Locked = TRUE;
            Pty->Settings = Defaults;
            Pty->Size.Rows = 24;
            Pty->Size.Columns = 80;
        }
        else if (Pty->Locked)
            Status = STATUS_IO_DEVICE_ERROR;
        if (NT_SUCCESS(Status))
        {
            PtyName(&Attributes, &Name, Buffer, Index, Master ? L'm' : L's');
            Attributes.Attributes |= OBJ_OPENIF;
            Status = NtCreateEvent(&File->Handle, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
            if (NT_SUCCESS(Status) && !Master)
                Pty->Connected = TRUE;
            ++Pty->State.Sequence;
            LxNotify();
        }
    }
    LxIpcUnlock();
    return LxError(Status);
}

VOID
LxPtyClose(LX_FILE *File)
{
    LX_PTY_STATE *Pty = (LX_PTY_STATE *)File->State;

    LxIpcLock();
    NtClose(File->Handle);
    File->Handle = NULL;
    if (File->Type == LxPtyMaster && !LxPtyExists(File->Socket) && Pty->Session)
    {
        LxSetTerminal(Pty->Session, 0);
        if (Pty->Group)
            LxKill(-(LONG)Pty->Group, 1);
    }
    ++Pty->State.Sequence;
    LxNotify();
    LxIpcUnlock();
}

static VOID
Append(LX_RING *Ring, UCHAR Byte, UCHAR End)
{
    ULONG Index = (Ring->Head + Ring->Count++) % LX_RING_SIZE;
    Ring->Data[Index] = Byte;
    Ring->End[Index] = End;
}

static BOOLEAN
Output(LX_PTY_STATE *Pty, UCHAR Byte)
{
    BOOLEAN Convert = Byte == '\n' && (Pty->Settings.Output & 5) == 5;
    if (Pty->Output.Count + Convert >= LX_RING_SIZE)
        return FALSE;
    if (Convert)
        Append(&Pty->Output, '\r', 0);
    Append(&Pty->Output, Byte, 0);
    Pty->Output.Ready = Pty->Output.Count;
    return TRUE;
}

static BOOLEAN
Input(LX_PTY_STATE *Pty, UCHAR Byte)
{
    LX_RING *Ring = &Pty->Input;
    LX_TERMIOS *T = &Pty->Settings;
    BOOLEAN Canon = !!(T->Local & LX_ICANON);
    ULONG Signal;
    UCHAR End = 0;

    if (Byte == '\r' && (T->Input & 0x100))
        Byte = '\n';
    if (Byte && (T->Local & LX_ISIG))
    {
        Signal = Byte == T->Chars[0] ? 2 : Byte == T->Chars[1] ? 3 : Byte == T->Chars[10] ? 20 : 0;
        if (Signal)
        {
            if (Pty->Group)
                LxKill(-(LONG)Pty->Group, Signal);
            if (!(T->Local & 0x80))
                Ring->Ready = Ring->Count = 0;
            return TRUE;
        }
    }
    if (Canon && Byte && (Byte == T->Chars[2] || Byte == T->Chars[3]))
    {
        while (Ring->Count > Ring->Ready)
        {
            --Ring->Count;
            if (T->Local & LX_ECHO)
            {
                Output(Pty, '\b');
                Output(Pty, ' ');
                Output(Pty, '\b');
            }
            if (Byte == T->Chars[2])
                break;
        }
        return TRUE;
    }
    if (Canon)
        End = Byte && Byte == T->Chars[4] ? 2 : Byte == '\n' || (Byte && Byte == T->Chars[11]);
    if (Ring->Count == LX_RING_SIZE || (Canon && !End && Ring->Count == LX_RING_SIZE - 1))
        return FALSE;
    if (End != 2 && (T->Local & LX_ECHO) && !Output(Pty, Byte))
        return FALSE;
    Append(Ring, Byte, End);
    if (!Canon || End)
        Ring->Ready = Ring->Count;
    return TRUE;
}

SHORT
LxPtyEvents(LX_FILE *File, PULONG Sequence)
{
    LX_PTY_STATE *Pty = (LX_PTY_STATE *)File->State;
    BOOLEAN Master = File->Type == LxPtyMaster;
    LX_RING *Read = Master ? &Pty->Output : &Pty->Input, *Write = Master ? &Pty->Input : &Pty->Output;
    SHORT Events = 0;
    ULONG Minimum = 1;

    LxIpcLock();
    if (Sequence)
        *Sequence = Pty->State.Sequence;
    if (!Master && !(Pty->Settings.Local & LX_ICANON) && !Pty->Settings.Chars[5])
        Minimum = max(1, Pty->Settings.Chars[6]);
    if (Read->Ready >= Minimum)
        Events |= LX_POLLIN | LX_POLLRDNORM;
    if (Write->Count < LX_RING_SIZE)
        Events |= LX_POLLOUT | LX_POLLWRNORM;
    if (Pty->Connected && !Present(File->Socket, Master ? L's' : L'm'))
        Events |= LX_POLLHUP;
    LxIpcUnlock();
    return Events;
}

LONG
LxPtyTransfer(LX_FILE *File, PUCHAR Buffer, ULONG Count, BOOLEAN Write)
{
    LX_PTY_STATE *Pty = (LX_PTY_STATE *)File->State;
    BOOLEAN Master = File->Type == LxPtyMaster;
    LX_RING *Ring = Master ? &Pty->Output : &Pty->Input;
    ULONG Done = 0, Minimum, Timeout;
    LONGLONG Deadline = 0;
    LONG Result = 0;
    BOOLEAN Raw, End = FALSE;
    LX_WAIT_SET Set;

    LxIpcLock();
    Raw = !Master && !(Pty->Settings.Local & LX_ICANON);
    Minimum = Raw ? min(Count, Pty->Settings.Chars[6]) : 1;
    Timeout = Raw ? Pty->Settings.Chars[5] : 0;
    for (;;)
    {
        if (Write)
        {
            if (!Master && !LxPtyExists(File->Socket))
            {
                Result = -5;
                break;
            }
            while (Done < Count && (Master ? Input(Pty, Buffer[Done]) : Output(Pty, Buffer[Done])))
                ++Done;
        }
        else
        {
            while (Done < Count && Ring->Ready)
            {
                ULONG Index = Ring->Head;
                Ring->Head = (Index + 1) % LX_RING_SIZE;
                --Ring->Count;
                --Ring->Ready;
                if (Ring->End[Index] != 2)
                    Buffer[Done++] = Ring->Data[Index];
                if (Timeout)
                    Deadline = LxMonotonicTime() + Timeout * 1000000LL;
                if (Ring->End[Index])
                {
                    End = TRUE;
                    break;
                }
            }
            if (End || (Done >= Minimum && (Done || !Timeout)))
                break;
            if (Pty->Connected && !Present(File->Socket, Master ? L's' : L'm'))
            {
                Result = Master ? -5 : 0;
                break;
            }
        }
        if (Done == Count || (Write && Done))
            break;
        if (File->Flags & LX_O_NONBLOCK)
        {
            Result = -11;
            break;
        }
        if (!Write && !Minimum && Timeout && !Deadline)
            Deadline = LxMonotonicTime() + Timeout * 1000000LL;
        if (Deadline && Deadline <= LxMonotonicTime())
            break;
        if (Done)
            LxNotify();
        LxBeginWait(&Set, TRUE);
        LxIpcUnlock();
        Result = LxWaitSet(&Set, Deadline ? Deadline - LxMonotonicTime() : MAXLONGLONG);
        LxIpcLock();
        if (Result)
            break;
    }
    if (Done || End)
    {
        ++Pty->State.Sequence;
        LxNotify();
    }
    LxIpcUnlock();
    return Done ? (LONG)Done : Result;
}

static ULONG
BaudRate(ULONG Flags, ULONG Custom)
{
    static const ULONG Speeds[] = {
        0, 50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800, 9600, 19200, 38400,
        0, 57600, 115200, 230400, 460800, 500000, 576000, 921600, 1000000, 1152000, 1500000,
        2000000, 2500000, 3000000, 3500000, 4000000
    };
    ULONG Index = (Flags & 15) | ((Flags & 0x1000) >> 8);
    return Index == 16 ? Custom : Speeds[Index];
}

LONG
LxReadTermios(LX_TERMIOS *Settings, ULONG Code, PVOID Data)
{
    ULONG Size = Code == LX_TCGETS2 ? sizeof(*Settings) : FIELD_OFFSET(LX_TERMIOS, InputSpeed);
    return LxCopyOut(Data, Settings, Size);
}

LONG
LxWriteTermios(LX_TERMIOS *Settings, ULONG Code, PVOID Data)
{
    LX_TERMIOS New = *Settings;
    ULONG Size = Code >= LX_TCSETS2 ? sizeof(New) : FIELD_OFFSET(LX_TERMIOS, InputSpeed);
    if (LxCopyIn(&New, Data, Size))
        return -14;
    New.OutputSpeed = BaudRate(New.Control, New.OutputSpeed);
    New.InputSpeed = New.Control & 0x100f0000 ? BaudRate(New.Control >> 16, New.InputSpeed) : New.OutputSpeed;
    *Settings = New;
    return 0;
}

LONG
LxPtyControl(LX_FILE *File, ULONG Code, PVOID Data)
{
    LX_PTY_STATE *Pty = (LX_PTY_STATE *)File->State;
    LX_WINSIZE Size;
    ULONG Value;
    LONG Result = 0;
    BOOLEAN Master = File->Type == LxPtyMaster;

    LxIpcLock();
    switch (Code)
    {
        case 0x80045430:
            Result = Master ? LxCopyOut(Data, &File->Socket, sizeof(ULONG)) : -25;
            break;
        case 0x40045431:
            if (!Master)
                Result = -25;
            else if (!(Result = LxCopyIn(&Value, Data, sizeof(Value))))
                Pty->Locked = !!Value;
            break;
        case 0x5413:
            Result = LxCopyOut(Data, &Pty->Size, sizeof(Size));
            break;
        case 0x5414:
            Result = LxCopyIn(&Size, Data, sizeof(Size));
            if (!Result && RtlCompareMemory(&Pty->Size, &Size, sizeof(Size)) != sizeof(Size))
            {
                Pty->Size = Size;
                if (Pty->Group)
                    LxKill(-(LONG)Pty->Group, 28);
            }
            break;
        case 0x5401:
        case LX_TCGETS2:
            Result = LxReadTermios(&Pty->Settings, Code, Data);
            break;
        case 0x5402:
        case 0x5403:
        case 0x5404:
        case LX_TCSETS2:
        case LX_TCSETSW2:
        case LX_TCSETSF2:
            Result = LxWriteTermios(&Pty->Settings, Code, Data);
            if (!Result)
            {
                if (Code == 0x5404 || Code == LX_TCSETSF2)
                    Pty->Input.Count = Pty->Input.Ready = 0;
                if (!(Pty->Settings.Local & LX_ICANON))
                    Pty->Input.Ready = Pty->Input.Count;
                LxNotify();
            }
            break;
        case 0x541b:
            Value = Master ? Pty->Output.Ready : Pty->Input.Ready;
            Result = LxCopyOut(Data, &Value, sizeof(Value));
            break;
        case 0x540e:
            if (LxSession() != LxGetPid() || (Pty->Session && Pty->Session != LxSession()) ||
                (LxTerminalId() && LxTerminalId() != File->Socket + 1))
                Result = -1;
            else
            {
                Pty->Session = LxSession();
                LxSetTerminal(Pty->Session, File->Socket + 1);
                Pty->Group = LxGroup();
            }
            break;
        case 0x540f:
            Result = LxCopyOut(Data, &Pty->Group, sizeof(Pty->Group));
            break;
        case 0x5410:
            if (!(Result = LxCopyIn(&Value, Data, sizeof(Value))))
            {
                if ((LONG)Value <= 0 || Pty->Session != LxSession() || !LxSessionGroup(Value))
                    Result = -1;
                else
                    Pty->Group = Value;
            }
            break;
        default:
            Result = -25;
    }
    LxIpcUnlock();
    return Result;
}
