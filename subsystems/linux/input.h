/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Session input devices and kobject notifications
 */

#pragma once

#define LX_INPUT_COUNT 64
#define LX_INPUT_RING 256
#define LX_INPUT_KEYS 96
#define LX_INPUT_LINK_SIZE 96
#define LX_INPUT_PROPERTY 0x100
#define LX_INPUT_INTERVAL 2500000

typedef struct
{
    LONGLONG Time, Wall;
    ULONGLONG Grab;
    USHORT Type, Code;
    LONG Value;
} LX_INPUT_RECORD;

typedef struct
{
    LONGLONG NextReaderCheck, Added;
    ULONG Generation;
    BOOLEAN Present, Absolute;
    UCHAR Keys[LX_INPUT_KEYS];
    LONG Axis[2], Wheel[2];
    ULONGLONG Head, Grab;
    LX_INPUT_RECORD Ring[LX_INPUT_RING];
} LX_INPUT_DEVICE;

typedef struct
{
    BOOLEAN Hosted;
    LONGLONG NextScan;
    ULONGLONG Sequence;
    LX_INPUT_DEVICE Device[LX_INPUT_COUNT];
} LX_INPUT_SESSION;

extern LX_INPUT_SESSION *LxInput;
VOID LxScanInput(VOID);
VOID LxInputNotify(ULONG Index, PCSTR Action);
VOID LxMulticast(ULONG Group, PVOID Data, ULONG Length);
LONG LxInputOpen(LX_FILE *File);
VOID LxInputClose(LX_FILE *File);
LONG LxInputRead(LX_FILE *File, PVOID Buffer, ULONG Count);
LONG LxInputControl(LX_FILE *File, ULONG Code, PVOID Data);
SHORT LxInputEvents(LX_FILE *File, LX_WAIT_SET *Set, PULONG Sequence);
ULONG LxInputBits(ULONG Index, ULONG Type, PUCHAR Bits);
VOID LxInputName(ULONG Index, BOOLEAN Physical, PCHAR Name);
LX_TYPE LxInputType(PCWSTR Path);
NTSTATUS LxInputEntry(PCWSTR Path, ULONG Position, PWSTR Name, PULONG Type);
BOOLEAN LxInputLink(PCWSTR Path, PWSTR Target, BOOLEAN Absolute);
LONG LxInputText(PCWSTR Path, PCHAR Text, ULONG Size);
BOOLEAN LxInputTrigger(PCWSTR Path);
LONG LxInputWrite(PCWSTR Path, PVOID Buffer, ULONG Count);
