/*
 * PROJECT:     ReactOS
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native in-process image emulator interface
 */

#pragma once

#define NT_EMULATOR_VERSION    1
#define NT_EMULATOR_FORMAT_RAW 0
#define NT_EMULATOR_FORMAT_PE  1
#define NT_EMULATOR_FORMAT_ELF 2

/* All pointers and handles belong to the native process. The guest file is
 * opened synchronously for read and execute. Use explicit read offsets. */
typedef struct _NT_EMULATOR_INFO
{
    ULONG Size;
    ULONG Version;
    ULONG GuestFormat;
    USHORT GuestMachine; /* PE Machine or ELF e_machine in host byte order */
    UCHAR GuestClass;
    UCHAR GuestData;
    ULONG GuestFlags; /* ImageEmulators rule Flags */
    PVOID GuestImageBase; /* NULL for a file without an image view */
    SIZE_T GuestImageSize;
    PVOID GuestEntryPoint; /* Address in the mapped view */
    HANDLE GuestFileHandle;
    struct _PEB *Peb;
    PVOID EmulatorBase;
    UNICODE_STRING RuleName;
    UNICODE_STRING EmulatorArguments;
} NT_EMULATOR_INFO, *PNT_EMULATOR_INFO;

/* Export as NtEmulatorEntry. Returning exits the process with this status. */
typedef NTSTATUS (NTAPI *PNT_EMULATOR_ENTRY)(PNT_EMULATOR_INFO Info);

#ifdef __cplusplus
extern "C"
#endif
NTSTATUS NTAPI
NtEmulatorEntry(PNT_EMULATOR_INFO Info);

#ifdef NT_EMULATOR_INTERNAL
/* Private launch record copied into the child's PEB subsystem data. */
typedef struct _NT_EMULATOR_STARTUP
{
    NT_EMULATOR_INFO Info;
    UNICODE_STRING DllPath;
} NT_EMULATOR_STARTUP, *PNT_EMULATOR_STARTUP;

typedef struct _RTL_IMAGE_EMULATOR
{
    NT_EMULATOR_STARTUP Startup;
    UNICODE_STRING Wrapper;
    UNICODE_STRING CommandLine;
    HANDLE File;
    HANDLE Section;
} RTL_IMAGE_EMULATOR, *PRTL_IMAGE_EMULATOR;

NTSTATUS NTAPI
RtlpFindImageEmulator(HANDLE File, ULONG Attributes, ACCESS_MASK Access, PRTL_IMAGE_EMULATOR Emulator);

NTSTATUS NTAPI
RtlpEmulatorParameters(PRTL_USER_PROCESS_PARAMETERS Params, PUNICODE_STRING Path, PRTL_IMAGE_EMULATOR Emulator);

VOID NTAPI
RtlpFreeImageEmulator(PRTL_IMAGE_EMULATOR Emulator);
#endif
