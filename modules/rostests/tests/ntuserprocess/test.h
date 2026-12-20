/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define WIN32_NO_STATUS
#include <wchar.h>
#include <windef.h>
#include <winbase.h>
#include <intrin.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/sefuncs.h>

extern HANDLE ActiveChild;

#define Check(Condition) do { \
    if (!(Condition)) { \
        static const CHAR Failure[] = "ntuserprocess: failed: " #Condition "\r\n"; \
        IO_STATUS_BLOCK Io; \
        NtWriteFile(NtCurrentPeb()->ProcessParameters->StandardOutput, NULL, NULL, NULL, &Io, \
                    (PVOID)Failure, sizeof(Failure) - 1, NULL, NULL); \
        DbgPrint("ntuserprocess: line %d failed: %s\n", __LINE__, #Condition); \
        if (ActiveChild) NtTerminateProcess(ActiveChild, STATUS_UNSUCCESSFUL); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static VOID
SetAttribute(PPS_ATTRIBUTE Attribute, ULONG_PTR Type, SIZE_T Size, PVOID Value)
{
    Attribute->Attribute = Type;
    Attribute->Size = Size;
    Attribute->ValuePtr = Value;
    Attribute->ReturnLength = NULL;
}

BOOLEAN RunIsolationChild(PUNICODE_STRING Command);
VOID CheckIsolation(PUNICODE_STRING Image);
