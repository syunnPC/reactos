/*
 * PROJECT:     ReactOS runtime library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Unwinding related functions
 * COPYRIGHT:   Copyright 2010-2025 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

/* INCLUDES *****************************************************************/

#include <rtl.h>

#include "fntable.h"
#ifdef _M_IA64
#include "ia64/unwind.h"
#endif

/*! RtlLookupFunctionTable
 * \brief Locates the table of RUNTIME_FUNCTION entries for a code address.
 * \param ControlPc
 *            Address of the code, for which the table should be searched.
 * \param ImageBase
 *            Pointer to a DWORD64 that receives the base address of the
 *            corresponding executable image.
 * \param Length
 *            Pointer to an ULONG that receives the number of table entries
 *            present in the table.
 */
PRUNTIME_FUNCTION
NTAPI
RtlLookupFunctionTable(
    IN DWORD64 ControlPc,
    OUT PDWORD64 ImageBase,
    OUT PULONG Length)
{
    PVOID Table;
    ULONG Size = 0;

    *Length = 0;

    /* Find corresponding file header from code address */
    if (!RtlPcToFileHeader((PVOID)ControlPc, (PVOID *)ImageBase))
    {
        /* Nothing found */
        return NULL;
    }

    /* Locate the exception directory */
    Table = RtlImageDirectoryEntryToData((PVOID)*ImageBase, TRUE, IMAGE_DIRECTORY_ENTRY_EXCEPTION, &Size);

    /* Return the number of entries */
    *Length = Size / sizeof(RUNTIME_FUNCTION);

    /* Return the address of the table */
    return Table;
}

PRUNTIME_FUNCTION
NTAPI
RtlpLookupDynamicFunctionEntry(
    _In_ DWORD64 ControlPc,
    _Out_ PDWORD64 ImageBase,
    _In_ PUNWIND_HISTORY_TABLE HistoryTable);

/*! RtlLookupFunctionEntry
 * \brief Locates the RUNTIME_FUNCTION entry corresponding to a code address.
 * \ref https://learn.microsoft.com/en-us/windows/win32/api/winnt/nf-winnt-rtllookupfunctionentry
 */
PRUNTIME_FUNCTION
NTAPI
#ifdef _M_IA64
RtlpLookupFunctionEntry(
    IN DWORD64 ControlPc,
    OUT PDWORD64 ImageBase,
    OUT PDWORD64 TargetGp,
#else
RtlLookupFunctionEntry(
    IN DWORD64 ControlPc,
    OUT PDWORD64 ImageBase,
#endif
    IN OUT PUNWIND_HISTORY_TABLE HistoryTable)
{
    PRUNTIME_FUNCTION FunctionTable, FunctionEntry;
    ULONG TableLength;
    ULONG IndexLo, IndexHi, IndexMid, i;
    ULONG64 Begin, End, Offset;
    PUNWIND_HISTORY_TABLE_ENTRY Cached;

    /* Find the corresponding table */
    FunctionTable = RtlLookupFunctionTable(ControlPc, ImageBase, &TableLength);

    /* If no table is found, try dynamic function tables */
    if (!FunctionTable)
    {
        return RtlpLookupDynamicFunctionEntry(ControlPc, ImageBase, HistoryTable);
    }

#ifdef _M_IA64
    if (TargetGp)
    {
        PIMAGE_NT_HEADERS Headers = RtlImageNtHeader((PVOID)*ImageBase);
        *TargetGp = *ImageBase + Headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_GLOBALPTR].VirtualAddress;
    }
#endif

    /* Only reuse entries that still belong to this image's exception directory. */
    if (HistoryTable && HistoryTable->Count <= UNWIND_HISTORY_TABLE_SIZE && ControlPc >= HistoryTable->LowAddress &&
        ControlPc < HistoryTable->HighAddress)
    {
        for (i = 0; i < HistoryTable->Count; i++)
        {
            Cached = &HistoryTable->Entry[i];
            FunctionEntry = Cached->FunctionEntry;
            Offset = (ULONG_PTR)FunctionEntry - (ULONG_PTR)FunctionTable;
            if (Cached->ImageBase == *ImageBase && Offset < TableLength * sizeof(*FunctionTable) &&
                Offset % sizeof(*FunctionTable) == 0 && ControlPc - *ImageBase >= FunctionEntry->BeginAddress &&
                ControlPc - *ImageBase < RtlpFunctionEnd(*ImageBase, FunctionEntry))
            {
                return FunctionEntry;
            }
        }
    }

    /* Use relative virtual address */
    ControlPc -= *ImageBase;

    /* Do a binary search */
    IndexLo = 0;
    IndexHi = TableLength;
    while (IndexHi > IndexLo)
    {
        IndexMid = IndexLo + (IndexHi - IndexLo) / 2;
        FunctionEntry = &FunctionTable[IndexMid];

        if (ControlPc < FunctionEntry->BeginAddress)
        {
            /* Continue search in lower half */
            IndexHi = IndexMid;
        }
        else if (ControlPc >= RtlpFunctionEnd(*ImageBase, FunctionEntry))
        {
            /* Continue search in upper half */
            IndexLo = IndexMid + 1;
        }
        else
        {
            if (HistoryTable && HistoryTable->Count < UNWIND_HISTORY_TABLE_SIZE)
            {
                Begin = *ImageBase + FunctionEntry->BeginAddress;
                End = *ImageBase + RtlpFunctionEnd(*ImageBase, FunctionEntry);
                if (!HistoryTable->Count || Begin < HistoryTable->LowAddress)
                    HistoryTable->LowAddress = Begin;
                if (!HistoryTable->Count || End > HistoryTable->HighAddress)
                    HistoryTable->HighAddress = End;
                Cached = &HistoryTable->Entry[HistoryTable->Count++];
                Cached->ImageBase = *ImageBase;
                Cached->FunctionEntry = FunctionEntry;
            }
            return FunctionEntry;
        }
    }

    /* Nothing found, return NULL */
    return NULL;
}

#ifdef _M_IA64
PRUNTIME_FUNCTION
NTAPI
RtlLookupFunctionEntry(
    ULONG64 ControlPc,
    PULONG64 ImageBase,
    PULONG64 TargetGp)
{
    return RtlpLookupFunctionEntry(ControlPc, ImageBase, TargetGp, NULL);
}
#endif
