/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Input class sysfs, udev database and kobject datagrams
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "input.h"

#define INPUT_ROOT L"/sys/devices/ntinput"
#define INPUT_CLASS L"/sys/class/input"
#define INPUT_CHAR L"/sys/dev/char"
#define INPUT_DATA L"/run/udev/data"

static const struct
{
    PCWSTR Prefix;
    ULONG Base, Type;
} Devices[] = {
    {L"/dev/input/event", 0, 2},
    {INPUT_CLASS L"/event", 0, 10},
    {INPUT_CLASS L"/input", 0, 10},
    {INPUT_CHAR L"/13:", 64, 10},
    {INPUT_DATA L"/c13:", 64, 8},
    {INPUT_ROOT L"/input", 0, 4}
};

static const struct
{
    PCWSTR Path;
    ULONG Type, Bit;
} Attributes[] = {
    {L"name", 8}, {L"phys", 8}, {L"uniq", 8}, {L"properties", 8, LX_INPUT_PROPERTY},
    {L"uevent", 8}, {L"subsystem", 10}, {L"id", 4}, {L"id/bustype", 8},
    {L"id/vendor", 8}, {L"id/product", 8}, {L"id/version", 8},
    {L"capabilities", 4}, {L"capabilities/ev", 8}, {L"capabilities/key", 8, 1},
    {L"capabilities/rel", 8, 2}, {L"capabilities/abs", 8, 3}, {L"capabilities/msc", 8, 4},
    {L"capabilities/led", 8, 17}, {L"capabilities/sw", 8, 5}, {L"capabilities/snd", 8, 18},
    {L"capabilities/ff", 8, 21}
};

static const struct
{
    PCWSTR Name;
    ULONG Type;
} EventFiles[] = {
    {L"dev", 8}, {L"uevent", 8}, {L"subsystem", 10}, {L"device", 10}
};

static BOOLEAN
Number(PCWSTR *Text, ULONG Base, PULONG Index)
{
    PCWSTR Start = *Text, End = Start;
    ULONG Value = 0;

    while (*End >= '0' && *End <= '9')
    {
        Value = Value * 10 + *End++ - '0';
        if (Value >= Base + LX_INPUT_COUNT)
            return FALSE;
    }
    if (End == Start || (*Start == '0' && End > Start + 1) || Value < Base)
        return FALSE;
    *Text = End;
    *Index = Value - Base;
    return TRUE;
}

static BOOLEAN
InputPath(PCWSTR Path, PULONG Index, PCWSTR *Leaf, PBOOLEAN Event)
{
    ULONG Child;
    if (wcsncmp(Path, INPUT_ROOT L"/input", RTL_NUMBER_OF(INPUT_ROOT L"/input") - 1))
        return FALSE;
    Path += RTL_NUMBER_OF(INPUT_ROOT L"/input") - 1;
    if (!Number(&Path, 0, Index))
        return FALSE;
    *Event = !wcsncmp(Path, L"/event", 6);
    if (*Event)
    {
        Path += 6;
        if (!Number(&Path, 0, &Child) || Child != *Index)
            return FALSE;
    }
    if (*Path && *Path != '/')
        return FALSE;
    *Leaf = *Path ? Path + 1 : Path;
    return TRUE;
}

static BOOLEAN
Present(ULONG Index)
{
    LxScanInput();
    return LxInput->Device[Index].Present;
}

static LX_TYPE
DeviceAttribute(PCWSTR Leaf, BOOLEAN Event)
{
    ULONG i;
    if (!*Leaf)
        return LxDirectory;
    if (Event)
    {
        for (i = 0; i < RTL_NUMBER_OF(EventFiles); ++i)
            if (!wcscmp(Leaf, EventFiles[i].Name))
                return EventFiles[i].Type == 8 ? LxVirtualFile : LxDirectory;
    }
    else
    {
        for (i = 0; i < RTL_NUMBER_OF(Attributes); ++i)
            if (!wcscmp(Leaf, Attributes[i].Path))
                return Attributes[i].Type == 8 ? LxVirtualFile : LxDirectory;
    }
    return LxRegular;
}

LX_TYPE
LxInputType(PCWSTR Path)
{
    ULONG i, Index;
    BOOLEAN Event;
    PCWSTR Leaf;

    if (InputPath(Path, &Index, &Leaf, &Event) && Present(Index))
        return DeviceAttribute(Leaf, Event);
    for (i = 0; i < RTL_NUMBER_OF(Devices); ++i)
    {
        ULONG Length = wcslen(Devices[i].Prefix);
        if (wcsncmp(Path, Devices[i].Prefix, Length))
            continue;
        Leaf = Path + Length;
        if (!Number(&Leaf, Devices[i].Base, &Index) || *Leaf || !Present(Index))
            return LxRegular;
        if (Devices[i].Type == 2)
            return LxEvdev;
        return Devices[i].Type == 8 ? LxVirtualFile : LxDirectory;
    }
    return LxRegular;
}

NTSTATUS
LxInputEntry(PCWSTR Path, ULONG Position, PWSTR Name, PULONG Type)
{
    ULONG i, Index, Length = wcslen(Path);
    BOOLEAN Event;
    PCWSTR Leaf, Child;

    for (i = 0; i < RTL_NUMBER_OF(Devices); ++i)
    {
        if (wcsncmp(Path, Devices[i].Prefix, Length) || Devices[i].Prefix[Length] != '/' ||
            wcschr(Devices[i].Prefix + Length + 1, '/'))
            continue;
        LxScanInput();
        for (Index = 0; Index < LX_INPUT_COUNT; ++Index)
        {
            if (LxInput->Device[Index].Present && !Position--)
            {
                _snwprintf(Name, 64, L"%s%lu", Devices[i].Prefix + Length + 1, Index + Devices[i].Base);
                *Type = Devices[i].Type;
                return STATUS_SUCCESS;
            }
        }
    }
    if (!InputPath(Path, &Index, &Leaf, &Event))
        return STATUS_NO_MORE_FILES;
    if (Event)
    {
        if (Position >= RTL_NUMBER_OF(EventFiles))
            return STATUS_NO_MORE_FILES;
        wcscpy(Name, EventFiles[Position].Name);
        *Type = EventFiles[Position].Type;
        return STATUS_SUCCESS;
    }
    Length = wcslen(Leaf);
    if (!Length && !Position--)
    {
        _snwprintf(Name, 64, L"event%lu", Index);
        *Type = 4;
        return STATUS_SUCCESS;
    }
    for (i = 0; i < RTL_NUMBER_OF(Attributes); ++i)
    {
        Child = Attributes[i].Path;
        if (Length && (wcsncmp(Child, Leaf, Length) || Child[Length] != '/'))
            continue;
        Child += Length ? Length + 1 : 0;
        if (!wcschr(Child, '/') && !Position--)
        {
            wcscpy(Name, Child);
            *Type = Attributes[i].Type;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_NO_MORE_FILES;
}

BOOLEAN
LxInputLink(PCWSTR Path, PWSTR Target, BOOLEAN Absolute)
{
    ULONG Index, i;
    BOOLEAN Event;
    PCWSTR Leaf, Prefix = Absolute ? L"/sys/devices/ntinput" : L"../../devices/ntinput";

    if (wcsncmp(Path, L"/sys/", 5))
        return FALSE;
    if (InputPath(Path, &Index, &Leaf, &Event))
    {
        if (!wcscmp(Leaf, L"subsystem"))
        {
            if (Target)
                wcscpy(Target, Absolute ? INPUT_CLASS : Event ? L"../../../../class/input" : L"../../../class/input");
        }
        else if (Event && !wcscmp(Leaf, L"device"))
        {
            if (Target)
                _snwprintf(Target, LX_INPUT_LINK_SIZE, Absolute ? INPUT_ROOT L"/input%lu" : L"..", Index);
        }
        else
            return FALSE;
        return Present(Index);
    }
    for (i = 0; i < RTL_NUMBER_OF(Devices); ++i)
    {
        ULONG Length = wcslen(Devices[i].Prefix);
        if (Devices[i].Type != 10 || wcsncmp(Path, Devices[i].Prefix, Length))
            continue;
        Leaf = Path + Length;
        if (!Number(&Leaf, Devices[i].Base, &Index) || *Leaf || !Present(Index))
            return FALSE;
        if (Target)
            _snwprintf(Target, LX_INPUT_LINK_SIZE, i == 2 ? L"%s/input%lu" : L"%s/input%lu/event%lu", Prefix, Index, Index);
        return TRUE;
    }
    return FALSE;
}

static PCSTR
InputKind(ULONG Index)
{
    return !(Index & 1) ? "KEYBOARD" : !LxInput->Hosted && LxInput->Device[Index].Absolute ? "TABLET" : "MOUSE";
}

static LONG
Bitmap(ULONG Index, ULONG Type, PCHAR Text, ULONG Size)
{
    ULONG_PTR Bits[LX_INPUT_KEYS / sizeof(ULONG_PTR)];
    ULONG Count = LxInputBits(Index, Type, (PUCHAR)Bits) / sizeof(ULONG_PTR), Used = 0;

    while (Count > 1 && !Bits[Count - 1])
        --Count;
    while (Count)
    {
        --Count;
        Used += _snprintf(Text + Used, Size - Used, Count ? "%Ix " : "%Ix\n", Bits[Count]);
    }
    return Used;
}

LONG
LxInputText(PCWSTR Path, PCHAR Text, ULONG Size)
{
    ULONG Index, i;
    BOOLEAN Event;
    PCWSTR Leaf;
    CHAR Name[64];

    if (!wcsncmp(Path, INPUT_DATA L"/c13:", RTL_NUMBER_OF(INPUT_DATA L"/c13:") - 1))
    {
        Index = _wtoi(Path + RTL_NUMBER_OF(INPUT_DATA L"/c13:") - 1) - 64;
        if (Index >= LX_INPUT_COUNT || !Present(Index))
            return -19;
        return _snprintf(Text, Size, "I:%I64d\nE:ID_INPUT=1\nE:ID_INPUT_%s=1\n%sE:ID_SEAT=seat0\nG:seat\nQ:seat\nV:1\n",
                         LxInput->Device[Index].Added, InputKind(Index), Index & 1 ? "" : "E:ID_INPUT_KEY=1\n");
    }
    if (!InputPath(Path, &Index, &Leaf, &Event) || !Present(Index))
        return -19;
    if (Event)
    {
        if (!wcscmp(Leaf, L"dev"))
            return _snprintf(Text, Size, "13:%lu\n", Index + 64);
        return _snprintf(Text, Size, "MAJOR=13\nMINOR=%lu\nDEVNAME=input/event%lu\n", Index + 64, Index);
    }
    LxInputName(Index, !wcscmp(Leaf, L"phys"), Name);
    if (!wcscmp(Leaf, L"uevent"))
        return _snprintf(Text, Size, "PRODUCT=6/0/%lx/1\nNAME=\"%s\"\n", (Index & 1) + 1, Name);
    if (!wcscmp(Leaf, L"name") || !wcscmp(Leaf, L"phys"))
        return _snprintf(Text, Size, "%s\n", Name);
    if (!wcscmp(Leaf, L"uniq"))
        return _snprintf(Text, Size, "\n");
    if (!wcsncmp(Leaf, L"id/", 3))
    {
        ULONG Id = !wcscmp(Leaf + 3, L"bustype") ? 6 : !wcscmp(Leaf + 3, L"vendor") ? 0 :
                   !wcscmp(Leaf + 3, L"product") ? (Index & 1) + 1 : 1;
        return _snprintf(Text, Size, "%04lx\n", Id);
    }
    for (i = 0; i < RTL_NUMBER_OF(Attributes); ++i)
        if (!wcscmp(Leaf, Attributes[i].Path))
            return Bitmap(Index, Attributes[i].Bit, Text, Size);
    return -2;
}

BOOLEAN
LxInputTrigger(PCWSTR Path)
{
    PCWSTR Leaf;
    BOOLEAN Event;
    ULONG Index;
    return InputPath(Path, &Index, &Leaf, &Event) && Event && !wcscmp(Leaf, L"uevent");
}

LONG
LxInputWrite(PCWSTR Path, PVOID Buffer, ULONG Count)
{
    PCWSTR Leaf;
    BOOLEAN Event;
    ULONG Index;
    CHAR Action[16];

    if (!InputPath(Path, &Index, &Leaf, &Event) || !Event || wcscmp(Leaf, L"uevent"))
        return -9;
    if (!Count || Count >= sizeof(Action))
        return -22;
    if (!FileCopyIn(Action, Buffer, Count))
        return -14;
    if (memchr(Action, 0, Count))
        return -22;
    Action[Count - (Action[Count - 1] == '\n')] = 0;
    if (strcmp(Action, "add") && strcmp(Action, "remove") && strcmp(Action, "change"))
        return -22;
    LxIpcLock();
    LxInputNotify(Index, Action);
    LxIpcUnlock();
    return Count;
}

typedef struct
{
    CHAR Prefix[8];
    ULONG Magic, Size, Offset, Length;
    ULONG Subsystem, Devtype, BloomHigh, BloomLow;
} LX_UDEV_HEADER;

C_ASSERT(sizeof(LX_UDEV_HEADER) == 40);

VOID
LxInputNotify(ULONG Index, PCSTR Action)
{
    union { LX_UDEV_HEADER Header; CHAR Bytes[512]; } Message = {0};
    LX_UDEV_HEADER *Header = &Message.Header;
    CHAR Path[80], Properties[384];
    ULONG Size, Length, i;

    _snprintf(Path, sizeof(Path), "/devices/ntinput/input%lu/event%lu", Index, Index);
    Size = _snprintf(Properties, sizeof(Properties),
                     "ACTION=%s\nDEVPATH=%s\nSUBSYSTEM=input\nDEVNAME=input/event%lu\n"
                     "MAJOR=13\nMINOR=%lu\nSEQNUM=%I64u\nID_INPUT=1\nID_INPUT_%s=1\n%sID_SEAT=seat0\nTAGS=:seat:\n",
                     Action, Path, Index, 64 + Index, ++LxInput->Sequence, InputKind(Index),
                     Index & 1 ? "" : "ID_INPUT_KEY=1\n");
    for (i = 0; i < Size; ++i)
        if (Properties[i] == '\n')
            Properties[i] = 0;
    Length = _snprintf(Message.Bytes, sizeof(Message.Bytes), "%s@%s", Action, Path) + 1;
    RtlCopyMemory(Message.Bytes + Length, Properties, Size);
    LxMulticast(1, Message.Bytes, Length + Size);

    RtlZeroMemory(Header, sizeof(*Header));
    strcpy(Header->Prefix, "libudev");
    Header->Magic = RtlUlongByteSwap(0xfeedcafe);
    Header->Subsystem = RtlUlongByteSwap(0xc1a28470); /* udev hash of "input" */
    Header->Size = Header->Offset = sizeof(*Header);
    Header->BloomHigh = RtlUlongByteSwap(0x02080000); /* "seat" tag */
    Header->BloomLow = RtlUlongByteSwap(0x00400001);
    Header->Length = Size;
    RtlCopyMemory(Message.Bytes + sizeof(*Header), Properties, Size);
    LxMulticast(2, Message.Bytes, sizeof(*Header) + Size);
}
