/*
 * PROJECT:     ReactOS NT User-Mode Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ELF process initialization
 */

#pragma once

#include <reactos/elf/reactos.h>

typedef struct _LDRP_ELF_STARTUP
{
    PCHAR Strings;
    ULONG ArgCount;
    ULONG EnvCount;
    ULONG StringSize;
    SIZE_T StackSize;
} LDRP_ELF_STARTUP, *PLDRP_ELF_STARTUP;

NTSTATUS
LdrpPrepareElfStack(
    _In_ PRTL_USER_PROCESS_PARAMETERS Params,
    _Out_ PLDRP_ELF_STARTUP Startup);

NTSTATUS
LdrpInitializeElf(
    _In_ PELF_IMAGE_INFORMATION Elf,
    _In_ PLDRP_ELF_STARTUP Startup,
    _In_ PULONG_PTR Stack,
    _Inout_ PCONTEXT Context);

#if defined(_M_AMD64) || defined(_M_IX86) || defined(_M_ARM64) || defined(_M_IA64)
BOOLEAN
LdrpLinuxImage(
    PELF_IMAGE_INFORMATION Elf,
    PVOID Table);

BOOLEAN
LdrpLinuxInterpreter(
    PCSTR Path);

NTSTATUS
LdrpInitializeLinux(
    ULONG Uid,
    ULONG Gid,
    PULONG_PTR Argv0,
    PCHAR *ExecName);

#endif
