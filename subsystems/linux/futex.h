/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Futex backing object and byte offset
 */

#pragma once

typedef struct
{
    ULONGLONG Object;
    ULONGLONG Offset;
    ULONG Volume;
    enum
    {
        LxProcessKey,
        LxAnonymousKey,
        LxFileKey
    } Type;
} LX_FUTEX_KEY;

VOID
LxFutexKey(
    PULONG Address,
    BOOLEAN Private,
    LX_FUTEX_KEY *Key);
