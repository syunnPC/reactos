/*
 * PROJECT:     ReactOS Native Console
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native console interface
 */

#pragma once

#include <ndk/umtypes.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Unicode noncharacters reserved for editing keys. */
#define NTCON_KEY_LEFT   0xFDD0
#define NTCON_KEY_RIGHT  0xFDD1
#define NTCON_KEY_UP     0xFDD2
#define NTCON_KEY_DOWN   0xFDD3
#define NTCON_KEY_HOME   0xFDD4
#define NTCON_KEY_END    0xFDD5
#define NTCON_KEY_DELETE 0xFDD6

ULONG
NTAPI
NtConGetSerialPort(VOID);

struct _KEYBOARD_INPUT_DATA;
BOOLEAN
NTAPI
NtConTranslateInput(
    _In_opt_ struct _KEYBOARD_INPUT_DATA *Input,
    _Out_ PWCHAR Key);

NTSTATUS
NTAPI
NtConOpen(VOID);

VOID
NTAPI
NtConClose(VOID);

VOID
NTAPI
NtConGetHandles(
    _Out_ PHANDLE Input,
    _Out_ PHANDLE Output);

NTSTATUS
NTAPI
NtConWrite(
    _In_reads_(Length) PCWSTR Text,
    _In_ ULONG Length);

NTSTATUS
NTAPI
NtConReadKey(
    _Out_ PWCHAR Key);

VOID
NTAPI
NtConClear(VOID);

#ifdef __cplusplus
}
#endif
