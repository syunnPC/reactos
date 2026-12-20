/*
 * PROJECT:     ReactOS Boot Display
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Synchronous kernel display requests at PASSIVE_LEVEL
 */

#pragma once

#include <reactos/drivers/blue/display.h>

#define BOOT_DISPLAY_CALLBACK L"\\Callback\\BootDisplay"

typedef enum _BOOT_DISPLAY_OPERATION
{
    BootDisplayAcquire,
    BootDisplayQuery,
    BootDisplayEnumerate,
    BootDisplaySet,
    BootDisplayConfirm,
    BootDisplayRollback,
    BootDisplayPresent,
    BootDisplayRelease,
    BootDisplayCloseAdapter,
    BootDisplayStop,
    BootDisplayRemove,
    BootDisplayCheckOwnership
} BOOT_DISPLAY_OPERATION;

/* The provider retains ownership of the aperture. The caller holds the
 * console lock and keeps the source MDL mapped until the callback returns. */
typedef struct _BOOT_DISPLAY_REQUEST
{
    BOOT_DISPLAY_OPERATION Operation;
    NTSTATUS Status;
    BOOT_DISPLAY_SET Set;
    BOOT_DISPLAY_STATE State;
    const BOOT_DISPLAY_UPDATE *Update;
    const UCHAR *Pixels;
} BOOT_DISPLAY_REQUEST;

typedef VOID (NTAPI *PBOOT_DISPLAY_PROVIDER)(_In_ PVOID Context, _Inout_ BOOT_DISPLAY_REQUEST *Request);

NTSTATUS NTAPI
VideoPortRegisterDisplayProvider(_In_ PVOID Device, _In_ PBOOT_DISPLAY_PROVIDER Provider);

BOOLEAN NTAPI
VideoPortIsBaseVideo(VOID);
