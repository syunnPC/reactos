/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Flattened device tree traversal
 */

#pragma once

#define FDT_BEGIN_NODE 1
#define FDT_END_NODE   2
#define FDT_PROP       3
#define FDT_NOP        4
#define FDT_END        9

typedef struct _FDT
{
    PUCHAR Root;
    PUCHAR End;
    PCHAR Strings;
    ULONG StringsSize;
} FDT, *PFDT;

typedef struct _FDT_TOKEN
{
    PCSTR Name;
    PUCHAR Data;
    ULONG Size;
    ULONG Kind;
} FDT_TOKEN, *PFDT_TOKEN;

BOOLEAN
FdtOpen(
    PFDT Tree,
    PVOID Base,
    ULONG Size);

ULONG
FdtUint(
    PUCHAR Data);

ULONG64
FdtCells(
    PUCHAR Data,
    ULONG Count);

BOOLEAN
FdtNext(
    PFDT Tree,
    PUCHAR *Cursor,
    PFDT_TOKEN Token);

PUCHAR
FdtProperty(
    PFDT Tree,
    PUCHAR Node,
    PCSTR Name,
    PULONG Size);

ULONG
FdtValue(
    PFDT Tree,
    PUCHAR Node,
    PCSTR Name,
    ULONG Default);

BOOLEAN
FdtCompatible(
    PFDT Tree,
    PUCHAR Node,
    PCSTR Name);

PUCHAR
FdtParent(
    PFDT Tree,
    PUCHAR Node);

BOOLEAN
FdtReg(
    PFDT Tree,
    PUCHAR Node,
    ULONG Index,
    PULONG64 Address,
    PULONG64 Length);

PCSTR
FdtString(
    PFDT Tree,
    PUCHAR Node,
    PCSTR Name);

BOOLEAN
FdtTranslate(
    PFDT Tree,
    PUCHAR Bus,
    PULONG64 Address,
    PULONG64 Length);
