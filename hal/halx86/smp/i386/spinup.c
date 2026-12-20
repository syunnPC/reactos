/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     i386 Application Processor (AP) spinup setup
 * COPYRIGHT:   Copyright 2021 Victor Perevertkin <victor.perevertkin@reactos.org>
 *              Copyright 2021-2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include <smp.h>

#define NDEBUG
#include <debug.h>

/* GLOBALS *******************************************************************/

extern BOOLEAN HalpOnlyBootProcessor;

extern PHYSICAL_ADDRESS HalpLowStubPhysicalAddress;
extern PVOID HalpLowStub;
extern PVOID HalpApPageTables;
extern PHYSICAL_ADDRESS HalpApPageTablesPhysicalAddress;

// The data necessary for a boot (stored inside HalpLowStub)
extern PVOID HalpAPEntry16;
extern PVOID HalpAPEntryData;
extern PVOID HalpAPEntry32;
extern PVOID HalpAPEntry16End;
extern HALP_APIC_INFO_TABLE HalpApicInfoTable;

#ifndef Add2Ptr
#define Add2Ptr(P,I) ((PVOID)((PUCHAR)(P) + (I)))
#endif
#ifndef PtrOffset
#define PtrOffset(B,O) ((ULONG)((ULONG_PTR)(O) - (ULONG_PTR)(B)))
#endif

typedef struct _AP_ENTRY_DATA
{
    UINT32 Jump32Offset;
    ULONG Jump32Segment;
    PVOID SelfPtr;
    ULONG PageTableRoot;
    PKPROCESSOR_STATE ProcessorState;
    KDESCRIPTOR Gdtr;
    KDESCRIPTOR Idtr;
} AP_ENTRY_DATA, *PAP_ENTRY_DATA;

/* FUNCTIONS *****************************************************************/

static
ULONG
HalpSetupTemporaryMappings(
    _In_ PKPROCESSOR_STATE ProcessorState)
{
    PMMPDE RootPageTable = HalpApPageTables;
    PMMPDE LowMapPde = Add2Ptr(HalpApPageTables, PAGE_SIZE);
    ULONG Index = HalpLowStubPhysicalAddress.LowPart >> PAGE_SHIFT;

    if (__readcr3() != ProcessorState->SpecialRegisters.Cr3)
        return 0;

    /* Reuse the two reserved pages, without inheriting low user mappings. */
    RtlZeroMemory(RootPageTable, 2 * PAGE_SIZE);
    RtlCopyMemory(RootPageTable + 512, MiAddressToPde(NULL) + 512, PAGE_SIZE / 2);
    RootPageTable[0].u.Long = (HalpApPageTablesPhysicalAddress.LowPart + PAGE_SIZE) | 3;
    LowMapPde[Index].u.Long = HalpLowStubPhysicalAddress.LowPart | 3;

    return HalpApPageTablesPhysicalAddress.LowPart;
}

BOOLEAN
NTAPI
HalStartNextProcessor(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PKPROCESSOR_STATE ProcessorState)
{
    ULONG Cpu = KeNumberProcessors;
    ULONG Size = PtrOffset(&HalpAPEntry16, &HalpAPEntry16End);
    ULONG InitialCr3;
    PAP_ENTRY_DATA Data;

    if (HalpOnlyBootProcessor || Cpu >= HalpApicInfoTable.ProcessorCount ||
        !HalpApPageTables || !HalpLowStub || Size > PAGE_SIZE - sizeof(LONG))
        return FALSE;

    InitialCr3 = HalpSetupTemporaryMappings(ProcessorState);
    if (!InitialCr3)
        return FALSE;

    RtlCopyMemory(HalpLowStub, &HalpAPEntry16, Size);
    Data = Add2Ptr(HalpLowStub, PtrOffset(&HalpAPEntry16, &HalpAPEntryData));
    *Data = (AP_ENTRY_DATA){
        .Jump32Offset = (ULONG)&HalpAPEntry32,
        .Jump32Segment = (ULONG)ProcessorState->ContextFrame.SegCs,
        .SelfPtr = (PVOID)Data,
        .PageTableRoot = InitialCr3,
        .ProcessorState = ProcessorState,
        .Gdtr = ProcessorState->SpecialRegisters.Gdtr,
        .Idtr = ProcessorState->SpecialRegisters.Idtr,
    };

    return ApicStartApplicationProcessor(Cpu, HalpLowStubPhysicalAddress, HalpLowStub);
}
