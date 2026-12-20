/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AMD64 Application Processor (AP) spinup setup
 * COPYRIGHT:   Copyright 2023 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES ******************************************************************/

#include <hal.h>
#include <smp.h>

#define NDEBUG
#include <debug.h>

extern BOOLEAN HalpOnlyBootProcessor;
extern PHYSICAL_ADDRESS HalpLowStubPhysicalAddress;
extern PVOID HalpLowStub;
extern PVOID HalpApPageTables;
extern PHYSICAL_ADDRESS HalpApPageTablesPhysicalAddress;
extern HALP_APIC_INFO_TABLE HalpApicInfoTable;
extern UCHAR HalpAPEntry16, HalpAPEntry32, HalpAPEntry64;
extern UCHAR HalpAPEntryEnd, HalpAPEntryData, HalpAPResume;

#include <pshpack1.h>
typedef struct _AP_ENTRY_DATA
{
    ULONG ProtectedMode;
    USHORT ProtectedSelector;
    USHORT GdtLimit;
    ULONG GdtBase;
    ULONG64 Gdt[4];
    ULONG PageTableRoot;
    ULONG LongMode;
    USHORT LongSelector;
    ULONG64 Efer;
    PKPROCESSOR_STATE ProcessorState;
    PVOID Resume;
} AP_ENTRY_DATA, *PAP_ENTRY_DATA;
#include <poppack.h>

#define AP_OFFSET(Label) ((ULONG)((ULONG_PTR)&Label - (ULONG_PTR)&HalpAPEntry16))

BOOLEAN
NTAPI
HalStartNextProcessor(
    _In_ PLOADER_PARAMETER_BLOCK LoaderBlock,
    _In_ PKPROCESSOR_STATE ProcessorState)
{
    ULONG Cpu = KeNumberProcessors;
    ULONG Base = HalpLowStubPhysicalAddress.LowPart;
    ULONG Root = HalpApPageTablesPhysicalAddress.LowPart;
    PULONG64 Pml4, Pdpt, Pd, Pt;
    PAP_ENTRY_DATA Data;

    if (HalpOnlyBootProcessor || Cpu >= HalpApicInfoTable.ProcessorCount ||
        !HalpApPageTables || !HalpLowStub || !Base || AP_OFFSET(HalpAPEntryEnd) > PAGE_SIZE - sizeof(LONG))
        return FALSE;

    /* APs start serially. Rebuild the same four reserved pages for each one. */
    Pml4 = HalpApPageTables;
    Pdpt = Pml4 + 512;
    Pd = Pdpt + 512;
    Pt = Pd + 512;
    RtlZeroMemory(Pml4, 4 * PAGE_SIZE);
    if (__readcr3() != ProcessorState->SpecialRegisters.Cr3)
        return FALSE;
    RtlCopyMemory(Pml4 + 256, (PULONG64)PXE_BASE + 256, PAGE_SIZE / 2);
    Pml4[0] = (Root + PAGE_SIZE) | 3;
    Pdpt[0] = (Root + 2 * PAGE_SIZE) | 3;
    Pd[0] = (Root + 3 * PAGE_SIZE) | 3;
    Pt[Base >> PAGE_SHIFT] = Base | 3;

    RtlCopyMemory(HalpLowStub, &HalpAPEntry16, AP_OFFSET(HalpAPEntryEnd));
    Data = (PAP_ENTRY_DATA)((PUCHAR)HalpLowStub + AP_OFFSET(HalpAPEntryData));
    Data->ProtectedMode = Base + AP_OFFSET(HalpAPEntry32);
    Data->GdtBase = Base + AP_OFFSET(HalpAPEntryData) + FIELD_OFFSET(AP_ENTRY_DATA, Gdt);
    Data->PageTableRoot = Root;
    Data->LongMode = Base + AP_OFFSET(HalpAPEntry64);
    Data->Efer = __readmsr(0xC0000080);
    Data->ProcessorState = ProcessorState;
    Data->Resume = &HalpAPResume;
    return ApicStartApplicationProcessor(Cpu, HalpLowStubPhysicalAddress, HalpLowStub);
}
