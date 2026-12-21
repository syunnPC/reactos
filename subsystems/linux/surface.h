/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

VOID LxSurfaceClose(LX_FILE *File);
LONG LxSurfaceControl(LX_FILE *File, ULONG Code, PVOID Data);
LONG LxSurfaceRead(LX_FILE *File, PVOID Buffer, ULONG Count);
SHORT LxSurfaceEvents(LX_FILE *File, LX_WAIT_SET *Set);
NTSTATUS LxSurfaceMap(LX_FILE *File, PHANDLE Handle, PULONGLONG Id, PULONGLONG Length);
