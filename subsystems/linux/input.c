/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     NT keyboard and pointer class readers and Linux evdev ABI
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "input.h"
#include "drm.h"
#include <ndk/kefuncs.h>
#include <ntddkbd.h>
#include <ntddmou.h>

enum { EvSyn, EvKey, EvRel, EvAbs, EvMsc, EvSw, EvLed = 17 };
enum { SynReport, SynDropped = 3, MscScan = 4, RelHWheel = 6, RelWheel = 8, BtnLeft = 272 };

typedef struct
{
    LONG_PTR Seconds, Microseconds;
    USHORT Type, Code;
    LONG Value;
} LX_INPUT_EVENT;

C_ASSERT(sizeof(LX_INPUT_EVENT) == (sizeof(LONG_PTR) == 4 ? 16 : 24));

typedef struct
{
    ULONG Index, Generation;
    HANDLE Device, Owner;
} LX_READER;

static const struct
{
    USHORT Scan, Key;
} ExtendedKeys[] = {
    {0x54, 99}, {0x56, 86}, {0x57, 87}, {0x58, 88},
    {0x59, 117}, {0x70, 93}, {0x73, 89}, {0x79, 92}, {0x7b, 94}, {0x7d, 124},
    {0xe010, 165}, {0xe019, 163}, {0xe01c, 96}, {0xe01d, 97}, {0xe020, 113},
    {0xe021, 140}, {0xe022, 164}, {0xe024, 166}, {0xe02e, 114}, {0xe030, 115},
    {0xe032, 172}, {0xe035, 98}, {0xe037, 99}, {0xe038, 100}, {0xe046, 119},
    {0xe047, 102}, {0xe048, 103}, {0xe049, 104}, {0xe04b, 105}, {0xe04d, 106},
    {0xe04f, 107}, {0xe050, 108}, {0xe051, 109}, {0xe052, 110}, {0xe053, 111},
    {0xe05b, 125}, {0xe05c, 126}, {0xe05d, 127}, {0xe05e, 116}, {0xe05f, 142},
    {0xe063, 143}, {0xe065, 217}, {0xe066, 156}, {0xe067, 173}, {0xe068, 128},
    {0xe069, 159}, {0xe06a, 158}, {0xe06b, 157}, {0xe06c, 155}, {0xe06d, 226},
    {0xe11d, 119}, {0xe145, 119}
};

static VOID
SetBit(PUCHAR Bits, ULONG Code)
{
    Bits[Code / 8] |= 1 << (Code % 8);
}

ULONG
LxInputBits(ULONG Index, ULONG Type, PUCHAR Bits)
{
    ULONG i;
    BOOLEAN Mouse = Index & 1, Absolute = LxInput->Device[Index].Absolute;

    RtlZeroMemory(Bits, LX_INPUT_KEYS);
    switch (Type)
    {
        case 0:
            SetBit(Bits, EvSyn);
            SetBit(Bits, EvKey);
            SetBit(Bits, Mouse ? EvRel : EvMsc);
            if (Absolute)
                SetBit(Bits, EvAbs);
            break;
        case EvKey:
            if (Mouse)
            {
                for (i = 0; i < 5; ++i)
                    SetBit(Bits, BtnLeft + i);
            }
            else
            {
                for (i = 1; i <= 0x53; ++i)
                    SetBit(Bits, i);
                for (i = 0; i < RTL_NUMBER_OF(ExtendedKeys); ++i)
                    SetBit(Bits, ExtendedKeys[i].Key);
            }
            return LX_INPUT_KEYS;
        case EvRel:
            if (Mouse)
            {
                if (!Absolute)
                    Bits[0] = 3;
                SetBit(Bits, RelWheel);
                SetBit(Bits, RelHWheel);
            }
            break;
        case EvAbs:
            Bits[0] = Absolute ? 3 : 0;
            return 8;
        case EvMsc:
            if (!Mouse)
                SetBit(Bits, MscScan);
            break;
        case 21: /* EV_FF */
            return 16;
        case LX_INPUT_PROPERTY: /* INPUT_PROP_POINTER */
            Bits[0] = Mouse;
            break;
    }
    return sizeof(ULONG_PTR);
}

VOID
LxInputName(ULONG Index, BOOLEAN Physical, PCHAR Name)
{
    _snprintf(Name, 64, Physical ? "ntinput/%sClass%lu" : "NT %s Class %lu",
              Index & 1 ? "Pointer" : "Keyboard", Index / 2);
}

static NTSTATUS
OpenClass(ULONG Index, PHANDLE Handle)
{
    UNICODE_STRING Name;
    WCHAR Text[64];
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;

    _snwprintf(Text, RTL_NUMBER_OF(Text), L"\\Device\\%sClass%lu", Index & 1 ? L"Pointer" : L"Keyboard", Index / 2);
    RtlInitUnicodeString(&Name, Text);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NtOpenFile(Handle, GENERIC_READ | SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE, 0);
}

/* Pair class instances by number so a removal never renumbers other nodes. */
VOID
LxScanInput(VOID)
{
    LONGLONG Now = LxMonotonicTime();
    LX_INPUT_DEVICE *Device;
    ULONG i;
    HANDLE Handle;
    NTSTATUS Status;

    LxIpcLock();
    if (LxHostedInput())
    {
        if (!LxInput->Hosted)
        {
            LxInput->Hosted = TRUE;
            for (i = 0; i < LX_INPUT_COUNT; ++i)
            {
                ULONG Generation;
                Device = &LxInput->Device[i];
                Generation = Device->Generation + 1;
                if (Device->Present)
                    LxInputNotify(i, "remove");
                RtlZeroMemory(Device, sizeof(*Device));
                Device->Generation = Generation;
                if (i < 2)
                {
                    Device->Present = TRUE;
                    Device->Absolute = i == 1;
                    Device->Added = Now / 10;
                    LxInputNotify(i, "add");
                }
            }
            LxNotify();
        }
        LxIpcUnlock();
        return;
    }
    if (LxInput->Hosted)
    {
        LxInput->Hosted = FALSE;
        LxInput->NextScan = 0;
        for (i = 0; i < 2; ++i)
        {
            LxInput->Device[i].Present = FALSE;
            LxInputNotify(i, "remove");
        }
    }
    if (Now >= LxInput->NextScan)
    {
        LxInput->NextScan = Now + LX_INPUT_INTERVAL;
        for (i = 0; i < LX_INPUT_COUNT; ++i)
        {
            Device = &LxInput->Device[i];
            Status = OpenClass(i, &Handle);
            if (NT_SUCCESS(Status))
            {
                NtClose(Handle);
                if (!Device->Present)
                {
                    ULONG Generation = Device->Generation + 1;
                    RtlZeroMemory(Device, sizeof(*Device));
                    Device->Generation = Generation;
                    Device->Present = TRUE;
                    Device->Added = Now / 10;
                    LxInputNotify(i, "add");
                }
            }
            else if (Device->Present && (Status == STATUS_OBJECT_NAME_NOT_FOUND ||
                     Status == STATUS_NO_SUCH_DEVICE || Status == STATUS_DEVICE_NOT_CONNECTED ||
                     Status == STATUS_DELETE_PENDING))
            {
                Device->Present = FALSE;
                LxInputNotify(i, "remove");
                LxNotify();
            }
        }
    }
    LxIpcUnlock();
}

static VOID
Emit(LX_INPUT_DEVICE *Device, LX_INPUT_RECORD *Record, USHORT Type, USHORT Code, LONG Value)
{
    Record->Type = Type;
    Record->Code = Code;
    Record->Value = Value;
    Device->Ring[Device->Head++ % LX_INPUT_RING] = *Record;
}

static VOID
Key(LX_INPUT_DEVICE *Device, LX_INPUT_RECORD *Record, USHORT Code, BOOLEAN Down)
{
    PUCHAR Byte = Device->Keys + Code / 8;
    UCHAR Mask = 1 << (Code % 8);
    LONG Value = Down ? (*Byte & Mask ? 2 : 1) : 0;

    *Byte = Down ? *Byte | Mask : *Byte & ~Mask;
    Emit(Device, Record, EvKey, Code, Value);
}

static VOID
Keyboard(LX_INPUT_DEVICE *Device, LX_INPUT_RECORD *Record, PKEYBOARD_INPUT_DATA Data)
{
    USHORT Scan = Data->MakeCode, Code = 0;
    ULONG i;

    if (Scan == KEYBOARD_OVERRUN_MAKE_CODE)
    {
        RtlZeroMemory(Device->Keys, sizeof(Device->Keys));
        Emit(Device, Record, EvSyn, SynDropped, 0);
        return;
    }
    if (Data->Flags & KEY_E0)
        Scan |= 0xe000;
    else if (Data->Flags & KEY_E1)
        Scan |= 0xe100;
    if (Scan <= 0x53)
        Code = Scan;
    else
        for (i = 0; i < RTL_NUMBER_OF(ExtendedKeys); ++i)
            if (ExtendedKeys[i].Scan == Scan)
            {
                Code = ExtendedKeys[i].Key;
                break;
            }
    if (Code)
    {
        Emit(Device, Record, EvMsc, MscScan, Scan);
        Key(Device, Record, Code, !(Data->Flags & KEY_BREAK));
    }
}

static VOID
Pointer(ULONG Index, LX_INPUT_DEVICE *Device, LX_INPUT_RECORD *Record, PMOUSE_INPUT_DATA Data)
{
    ULONG i;
    USHORT Flags = Data->ButtonFlags;
    BOOLEAN Absolute = !!(Data->Flags & MOUSE_MOVE_ABSOLUTE);

    if (Absolute && !Device->Absolute)
    {
        Device->Absolute = TRUE;
        LxInputNotify(Index, "change");
    }
    for (i = 0; i < 2; ++i)
    {
        LONG Value = i ? Data->LastY : Data->LastX;
        if (Absolute)
        {
            Device->Axis[i] = min(65535, max(0, Value));
            Emit(Device, Record, EvAbs, i, Device->Axis[i]);
        }
        else if (Value)
            Emit(Device, Record, EvRel, i, Value);
        if (Flags & (i ? MOUSE_HWHEEL : MOUSE_WHEEL))
        {
            Device->Wheel[i] += (SHORT)Data->ButtonData;
            Value = Device->Wheel[i] / 120;
            Device->Wheel[i] %= 120;
            if (Value)
                Emit(Device, Record, EvRel, i ? RelHWheel : RelWheel, Value);
        }
    }
    for (i = 0; i < 5; ++i)
    {
        if (Flags & (1 << (2 * i)))
            Key(Device, Record, BtnLeft + i, TRUE);
        if (Flags & (2 << (2 * i)))
            Key(Device, Record, BtnLeft + i, FALSE);
    }
}

static LONG
AbsoluteAxis(LONG Position, ULONG Extent)
{
    ULONG Pixel = min((ULONG)max(Position, 0), Extent - 1);
    return ((2ULL * Pixel + 1) * 65536) / (2 * Extent);
}

VOID
LxSurfaceInput(NT_SURFACE_EVENT *Event, ULONG Width, ULONG Height)
{
    LX_INPUT_RECORD Record = {0};
    LARGE_INTEGER Wall;
    ULONG Index, Code;
    BOOLEAN Reset = Event->Type == NtSurfaceInputLost || (Event->Type == NtSurfaceFocus && !Event->Value);

    Record.Time = LxMonotonicTime();
    NtQuerySystemTime(&Wall);
    Record.Wall = Wall.QuadPart - 116444736000000000LL;
    for (Index = 0; Index < 2; ++Index)
    {
        LX_INPUT_DEVICE *Device = &LxInput->Device[Index];
        ULONGLONG Before = Device->Head;
        Record.Grab = Device->Grab;
        if (Reset)
        {
            for (Code = 0; Code < LX_INPUT_KEYS * 8; ++Code)
                if (Device->Keys[Code / 8] & (1 << (Code % 8)))
                    Key(Device, &Record, Code, FALSE);
            Device->Wheel[0] = 0;
        }
        else if (!Index && Event->Type == NtSurfaceKey)
        {
            KEYBOARD_INPUT_DATA Data = {0};
            Data.MakeCode = Event->Code & 255;
            Data.Flags = (Event->Code & 256 ? KEY_E0 : 0) | (Event->Value ? 0 : KEY_BREAK);
            Keyboard(Device, &Record, &Data);
        }
        else if (Index && (Event->Type == NtSurfaceMotion || Event->Type == NtSurfaceButton ||
                           Event->Type == NtSurfaceScroll))
        {
            MOUSE_INPUT_DATA Data = {0};
            Data.Flags = MOUSE_MOVE_ABSOLUTE;
            Data.LastX = AbsoluteAxis(Event->X, Width);
            Data.LastY = AbsoluteAxis(Event->Y, Height);
            if (Event->Type == NtSurfaceScroll)
            {
                Data.ButtonFlags = MOUSE_WHEEL;
                Data.ButtonData = Event->Value;
            }
            else if (Event->Type == NtSurfaceButton && Event->Code && Event->Code <= 3)
            {
                static const UCHAR Buttons[] = {0, 0, 2, 1};
                Data.ButtonFlags = (Event->Value ? 1 : 2) << (2 * Buttons[Event->Code]);
            }
            Pointer(Index, Device, &Record, &Data);
        }
        if (Before != Device->Head)
        {
            Emit(Device, &Record, EvSyn, SynReport, 0);
            LxNotify();
        }
    }
}

/* The class driver accepts a single pending IRP. An uninherited owner
 * handle elects its reader. Client handles survive fork and SCM_RIGHTS. */
static NTSTATUS
ReaderEvent(ULONG Index, BOOLEAN Owner, BOOLEAN Create, PHANDLE Handle)
{
    WCHAR Text[96];
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    ULONG Flags = Owner ? 0 : OBJ_OPENIF | OBJ_INHERIT;

    _snwprintf(Text, RTL_NUMBER_OF(Text), L"\\RPC Control\\LxInput-%08lx%08lx-%lu-%lu-%u",
               LxLogon.HighPart, LxLogon.LowPart, Index, LxInput->Device[Index].Generation, Owner);
    RtlInitUnicodeString(&Name, Text);
    InitializeObjectAttributes(&Attributes, &Name, Create ? Flags : 0, NULL, NULL);
    if (!Create)
        return NtOpenEvent(Handle, SYNCHRONIZE, &Attributes);
    return NtCreateEvent(Handle, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
}

static ULONG NTAPI
ReadClass(PVOID Parameter)
{
    LX_READER *Reader = Parameter;
    ULONG Index = Reader->Index;
    LX_INPUT_DEVICE *Device = &LxInput->Device[Index];
    union { KEYBOARD_INPUT_DATA Key; MOUSE_INPUT_DATA Mouse; } Data;
    ULONG Size = Index & 1 ? sizeof(Data.Mouse) : sizeof(Data.Key);
    IO_STATUS_BLOCK Io, Cancel;
    LARGE_INTEGER Zero = {0}, Timeout, Wall;
    LX_INPUT_RECORD Record = {0};
    HANDLE Clients, Event = NULL;
    NTSTATUS Status;
    ULONGLONG Before;
    BOOLEAN Pending = FALSE;

    Timeout.QuadPart = -LX_INPUT_INTERVAL;
    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    LxIpcLock();
    while (NT_SUCCESS(Status) && Device->Present && Device->Generation == Reader->Generation &&
           NT_SUCCESS(ReaderEvent(Index, FALSE, FALSE, &Clients)))
    {
        NtClose(Clients);
        LxIpcUnlock();
        if (!Pending)
        {
            Status = NtReadFile(Reader->Device, Event, NULL, NULL, &Io, &Data, Size, &Zero, NULL);
            Pending = Status == STATUS_PENDING;
        }
        if (Pending)
        {
            Status = NtWaitForSingleObject(Event, FALSE, &Timeout);
            if (Status == STATUS_SUCCESS)
            {
                Pending = FALSE;
                Status = Io.Status;
            }
        }
        LxIpcLock();
        if (Pending || Device->Generation != Reader->Generation || !Device->Present)
            continue;
        if (!NT_SUCCESS(Status) || Io.Information != Size)
        {
            Device->Present = FALSE;
            LxInputNotify(Index, "remove");
            LxNotify();
            break;
        }
        Before = Device->Head;
        Record.Time = LxMonotonicTime();
        NtQuerySystemTime(&Wall);
        Record.Wall = Wall.QuadPart - 116444736000000000LL;
        Record.Grab = Device->Grab;
        if (Index & 1)
            Pointer(Index, Device, &Record, &Data.Mouse);
        else
            Keyboard(Device, &Record, &Data.Key);
        if (Before != Device->Head)
        {
            Emit(Device, &Record, EvSyn, SynReport, 0);
            LxNotify();
        }
    }
    if (Pending)
        NtCancelIoFile(Reader->Device, &Cancel);
    NtClose(Reader->Device);
    if (Event)
        NtClose(Event);
    NtClose(Reader->Owner);
    LxIpcUnlock();
    RtlFreeHeap(RtlGetProcessHeap(), 0, Reader);
    RtlExitUserThread(Status);
    return Status;
}

static LONG
StartReader(ULONG Index)
{
    LX_READER *Reader;
    HANDLE Owner;
    NTSTATUS Status;

    if (LxHostedInput())
        return Index < 2 ? 0 : -19;
    Status = ReaderEvent(Index, TRUE, TRUE, &Owner);

    LxInput->Device[Index].NextReaderCheck = LxMonotonicTime() + LX_INPUT_INTERVAL;
    if (Status == STATUS_OBJECT_NAME_COLLISION)
        return 0;
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Reader = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*Reader));
    if (!Reader)
    {
        NtClose(Owner);
        return -12;
    }
    Reader->Owner = Owner;
    Reader->Index = Index;
    Reader->Generation = LxInput->Device[Index].Generation;
    Status = OpenClass(Index, &Reader->Device);
    if (NT_SUCCESS(Status))
    {
        Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, ReadClass, Reader, NULL, NULL);
        if (NT_SUCCESS(Status))
            return 0;
        NtClose(Reader->Device);
    }
    NtClose(Owner);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Reader);
    return LxError(Status);
}

LONG
LxInputOpen(LX_FILE *File)
{
    ULONG Index = _wtoi(File->Path + RTL_NUMBER_OF(L"/dev/input/event") - 1);
    LX_INPUT_DEVICE *Device = &LxInput->Device[Index];
    OBJECT_ATTRIBUTES Attributes;
    LARGE_INTEGER Size;
    HANDLE Section;
    NTSTATUS Status;
    LONG Result;

    File->Socket = Index;
    if (File->Flags & LX_O_PATH)
        return 0;
    Size.QuadPart = sizeof(LX_STATE);
    InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
    Status = NtCreateSection(&Section, SECTION_ALL_ACCESS, &Attributes, &Size, PAGE_READWRITE, SEC_COMMIT, NULL);
    if (NT_SUCCESS(Status))
        Status = LxAttachState(File, Section);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    LxIpcLock();
    File->State->Flags = File->Flags;
    File->State->Clock = 1;
    File->State->Sequence = Device->Generation;
    File->State->Counter = Device->Head;
    Status = ReaderEvent(Index, FALSE, TRUE, &File->Handle);
    Result = !NT_SUCCESS(Status) ? LxError(Status) : !Device->Present ? -19 : StartReader(Index);
    LxIpcUnlock();
    return Result;
}

VOID
LxInputClose(LX_FILE *File)
{
    LX_INPUT_DEVICE *Device = &LxInput->Device[File->Socket];
    OBJECT_BASIC_INFORMATION Info;

    LxIpcLock();
    if (Device->Grab == File->Id &&
        NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
        Info.HandleCount == 1)
        Device->Grab = 0;
    LxIpcUnlock();
}

/* A client excluded by a grab must not wake up for another reader's overrun. */
static ULONGLONG
LastReport(LX_FILE *File, LX_INPUT_DEVICE *Device)
{
    ULONG i;

    for (i = 1; i <= LX_INPUT_RING; ++i)
    {
        LX_INPUT_RECORD *Record = &Device->Ring[(Device->Head - i) % LX_INPUT_RING];
        if (Record->Type == EvSyn && Record->Code == SynReport &&
            (!Record->Grab || Record->Grab == File->Id))
            return Device->Head - i;
    }
    return Device->Head;
}

static LONG
Available(LX_FILE *File, LX_INPUT_DEVICE *Device)
{
    LX_STATE *State = File->State;
    LX_INPUT_RECORD *Record;

    if (State->Revoked || !Device->Present || Device->Generation != State->Sequence)
        return -19;
    /* A forked or transferred description can outlive its original reader. */
    if (LxMonotonicTime() >= Device->NextReaderCheck && StartReader(File->Socket))
        return -19;
    if (Device->Head - State->Counter > LX_INPUT_RING)
    {
        if (LastReport(File, Device) != Device->Head)
            return 1;
        State->Counter = Device->Head;
    }
    while (State->Counter != Device->Head)
    {
        Record = &Device->Ring[State->Counter % LX_INPUT_RING];
        if (!Record->Grab || Record->Grab == File->Id)
            return 1;
        ++State->Counter;
    }
    return 0;
}

SHORT
LxInputEvents(LX_FILE *File, LX_WAIT_SET *Set, PULONG Sequence)
{
    LX_INPUT_DEVICE *Device = &LxInput->Device[File->Socket];
    LONG Result;

    Set->Rescan = TRUE;
    LxScanInput();
    LxIpcLock();
    Result = Available(File, Device);
    if (Sequence)
        *Sequence = Device->Head;
    LxIpcUnlock();
    return Result < 0 ? LX_POLLHUP | LX_POLLERR : Result ? LX_POLLIN | LX_POLLRDNORM : 0;
}

LONG
LxInputRead(LX_FILE *File, PVOID Buffer, ULONG Count)
{
    LX_INPUT_DEVICE *Device = &LxInput->Device[File->Socket];
    LX_STATE *State = File->State;
    LX_INPUT_EVENT Event;
    LX_INPUT_RECORD Record;
    LX_WAIT_SET Set;
    LONG Result;
    ULONG Done = 0;
    LONGLONG Time;

    if (Count < sizeof(Event))
        return -22;
    for (;;)
    {
        LxBeginWait(&Set, !(State->Flags & LX_O_NONBLOCK));
        LxScanInput();
        LxIpcLock();
        Result = Available(File, Device);
        while (Result > 0 && Count - Done >= sizeof(Event))
        {
            ULONGLONG Next = State->Counter + 1;
            if (Device->Head - State->Counter > LX_INPUT_RING)
            {
                /* Discard the partial frame, then deliver the last report. */
                Next = LastReport(File, Device);
                Record = Device->Ring[Next % LX_INPUT_RING];
                Record.Code = SynDropped;
            }
            else
                Record = Device->Ring[State->Counter % LX_INPUT_RING];
            Time = State->Clock ? Record.Time : Record.Wall;
            Event.Seconds = Time / 10000000;
            Event.Microseconds = Time % 10000000 / 10;
            Event.Type = Record.Type;
            Event.Code = Record.Code;
            Event.Value = Record.Value;
            if (FileCopyOut((PUCHAR)Buffer + Done, &Event, sizeof(Event)))
            {
                Result = -14;
                break;
            }
            State->Counter = Next;
            Done += sizeof(Event);
            Result = Available(File, Device);
        }
        if (!Done && !Result && (State->Flags & LX_O_NONBLOCK))
            Result = -11;
        LxIpcUnlock();
        if (Done || Result)
        {
            LxWaitSet(&Set, 0);
            return Done ? (LONG)Done : Result;
        }
        Result = LxWaitSet(&Set, LX_INPUT_INTERVAL);
        if (Result)
            return Result;
    }
}

LONG
LxInputControl(LX_FILE *File, ULONG Code, PVOID Data)
{
    ULONG Index = File->Socket, Request = Code & 255, Size = (Code >> 16) & 0x3fff;
    LX_INPUT_DEVICE *Device = &LxInput->Device[Index];
    UCHAR Bits[LX_INPUT_KEYS] = {0};
    CHAR Name[64] = {0};
    USHORT Id[4] = {6, 0, (Index & 1) + 1, 1};
    LONG Abs[6] = {0, 0, 65535, 0, 0, 0};
    ULONG Value = 0x10001, Length = 0;
    LONG Result = -22;
    PVOID Source = Bits;

    LxIpcLock();
    if (File->State->Revoked || !Device->Present || Device->Generation != File->State->Sequence)
        Result = -19;
    else if (Code == 0x80044501)
        Result = FileCopyOut(Data, &Value, sizeof(Value));
    else if (Code == 0x80084502)
        Result = FileCopyOut(Data, Id, sizeof(Id));
    else if (Code == 0x40044590)
    {
        if (Data && Device->Grab)
            Result = -16;
        else if (Data || Device->Grab == File->Id)
        {
            Device->Grab = Data ? File->Id : 0;
            Result = 0;
        }
    }
    else if (Code == 0x40044591) /* EVIOCREVOKE */
    {
        if (!Data)
        {
            if (Device->Grab == File->Id)
                Device->Grab = 0;
            File->State->Revoked = TRUE;
            LxNotify();
            Result = 0;
        }
    }
    else if (Code == 0x400445a0)
    {
        if (!FileCopyIn(&Value, Data, sizeof(Value)))
            Result = -14;
        else if (Value <= 1 || Value == 7)
        {
            if (File->State->Clock != Value && File->State->Counter != Device->Head)
                File->State->Counter = Device->Head;
            File->State->Clock = Value;
            Result = 0;
        }
    }
    else if ((Code & 0xc000ff00) == 0x80004500)
    {
        if (Request >= 6 && Request <= 8)
        {
            if (Request != 8)
                LxInputName(Index, Request == 7, Name);
            Source = Name;
            Length = strlen(Name) + 1;
        }
        else if (Request == 9)
            Length = LxInputBits(Index, LX_INPUT_PROPERTY, Bits);
        else if (Request == 0x18)
        {
            Source = Device->Keys;
            Length = LX_INPUT_KEYS;
        }
        else if (Request == 0x19 || Request == 0x1a || Request == 0x1b)
            Length = sizeof(ULONG_PTR);
        else if (Request >= 0x20 && Request < 0x40)
            Length = LxInputBits(Index, Request - 0x20, Bits);
        else if ((Request == 0x40 || Request == 0x41) && Device->Absolute)
        {
            Abs[0] = Device->Axis[Request - 0x40];
            Result = FileCopyOut(Data, Abs, min(Size, sizeof(Abs)));
        }
        if (Length)
        {
            Length = min(Length, Size);
            Result = FileCopyOut(Data, Source, Length) ? -14 : (LONG)Length;
        }
    }
    LxIpcUnlock();
    return Result;
}
