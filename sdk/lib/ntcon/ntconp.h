/*
 * PROJECT:     ReactOS Native Console
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Internal console definitions
 */

#pragma once

#include <stdio.h>
#include <wchar.h>
#include <reactos/libs/ntcon.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <winbase.h>
#include <wincon.h>
#include <winreg.h>
#include <winnls.h>
#include <winuser.rh>
#include <ndk/kbd.h>
#include <ndk/ldrfuncs.h>
#include <ndk/umfuncs.h>
#include <ntddkbd.h>
#undef IOCTL_SERIAL_LSRMST_INSERT
#undef SERIAL_LSRMST_ESCAPE
#undef SERIAL_LSRMST_LSR_DATA
#undef SERIAL_LSRMST_LSR_NODATA
#undef SERIAL_LSRMST_MST
#include <ntddser.h>
#include <reactos/drivers/blue/ntddblue.h>
#include <reactos/drivers/blue/ntconio.h>

typedef struct _KEY_STATE
{
    ULONG Override;
    struct _KEY_LAYOUT *Layouts;
    struct _KEY_LAYOUT *Active;
    PVOID Module;
    PKBDTABLES Layout;
    BOOLEAN KanaLock;
    BOOLEAN CapsLock;
    BOOLEAN NumLock;
    USHORT Pressed;
    BOOLEAN SwitchPending;
    WCHAR DeadKey;
    PCWSTR Pending;
    UCHAR Remaining;
} KEY_STATE, *PKEY_STATE;

VOID
NtConSetLayoutOption(
    _Inout_ PKEY_STATE State,
    _In_reads_(Length) PCWSTR Option,
    _In_ SIZE_T Length);

VOID
NtConFreeLayouts(
    _Inout_ PKEY_STATE State);

NTSTATUS
NtConLoadLayout(
    _Inout_ PKEY_STATE State);

BOOLEAN
NtConTranslateKey(
    _Inout_ PKEY_STATE State,
    _In_ PKEYBOARD_INPUT_DATA Input,
    _Out_ PWCHAR Key);
