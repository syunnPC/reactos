/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Boot display and DRM device namespace
 */

#pragma once

#include <reactos/drivers/blue/display.h>

#define LX_DRM_CARD L"/dev/dri/card0"
#define LX_DRM_MODES 64
#define LX_DRM_CONNECTOR 3

typedef struct
{
    BOOT_DISPLAY_STATE Display;
    BOOT_DISPLAY_MODE Modes[LX_DRM_MODES];
    ULONGLONG Master;
    ULONG Magic[128], NextFb, Active, X, Y, Dpms;
    BOOLEAN ModeValid;
} LX_DRM_SESSION;

extern LX_DRM_SESSION *LxDrm;
LONG LxDrmProbe(VOID);
ULONG LxDrmConnector(VOID);
LX_TYPE LxDrmType(PCWSTR Path);
BOOLEAN LxDrmLink(PCWSTR Path, PWSTR Target, BOOLEAN Absolute);
NTSTATUS LxDrmEntry(PCWSTR Path, PULONG Position, PWSTR Name, PULONG Type);
LONG LxDrmText(PCWSTR Path, PCHAR Text, ULONG Size);
LONG LxDrmOpen(LX_FILE *File);
VOID LxDrmClose(LX_FILE *File);
LONG LxDrmRead(LX_FILE *File, PVOID Buffer, ULONG Count);
LONG LxDrmEvents(LX_FILE *File, PULONG Sequence);
LONG LxDrmControl(LX_FILE *File, ULONG Code, PVOID Data);
LX_FILE *LxDrmMap(LX_FILE *File, ULONGLONG Offset);
