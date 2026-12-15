/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <stdint.h>
#include <string.h>
typedef int32_t NTSTATUS;
typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT, WCHAR;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef void VOID;
typedef void *PVOID;
#define NT_SUCCESS(s) ((s) >= 0)
#define TRUE 1
#define FALSE 0
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define FILE_ATTRIBUTE_READONLY 1
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define RtlCopyMemory memcpy
#define RtlMoveMemory memmove
#include "../../../../sdk/include/psdk/ntstatus.h"
