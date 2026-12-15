/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System interrupt and MMIO resource reporting
 */

#include "hal.h"

/* Distributor, CPU interface or redistributors, console, RTC and timer PPIs. */
typedef struct _HALP_RESOURCES
{
    CM_RESOURCE_LIST List;
    CM_PARTIAL_RESOURCE_DESCRIPTOR Extra[MAXIMUM_PROCESSORS + 4];
} HALP_RESOURCES;

static HALP_RESOURCES HalpRaw, HalpTranslated;

VOID
HalpRegisterMemory(ULONG64 Address, ULONG Size)
{
    PCM_PARTIAL_RESOURCE_LIST List = &HalpRaw.List.List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Desc = &List->PartialDescriptors[List->Count++];

    Desc->Type = CmResourceTypeMemory;
    Desc->ShareDisposition = CmResourceShareDeviceExclusive;
    Desc->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
    Desc->u.Memory.Start.QuadPart = Address;
    Desc->u.Memory.Length = Size;
}

static VOID
HalpReportTimer(ULONG Id, BOOLEAN Edge, KIRQL Irql)
{
    PCM_PARTIAL_RESOURCE_LIST Raw = &HalpRaw.List.List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_LIST Translated = &HalpTranslated.List.List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Timer = &Raw->PartialDescriptors[Raw->Count++];

    Timer->Type = CmResourceTypeInterrupt;
    Timer->ShareDisposition = CmResourceShareDeviceExclusive;
    Timer->Flags = Edge ? CM_RESOURCE_INTERRUPT_LATCHED : CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
    Timer->u.Interrupt.Level = Timer->u.Interrupt.Vector = Id;
    Timer->u.Interrupt.Affinity = (KAFFINITY)-1;

    Translated->PartialDescriptors[Translated->Count] = *Timer;
    Translated->PartialDescriptors[Translated->Count++].u.Interrupt.Level = Irql;
}

VOID
NTAPI
HalReportResourceUsage(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"ARM64 Hardware Abstraction Layer");
    PCM_PARTIAL_RESOURCE_LIST List = &HalpRaw.List.List[0].PartialResourceList;
    ULONG Size, MemoryCount = List->Count;

    HalpRaw.List.Count = 1;
    HalpRaw.List.List[0].InterfaceType = Internal;
    List->Version = List->Revision = 1;
    HalpTranslated = HalpRaw;
    HalpReportTimer(HalpPlatform.TimerId, HalpPlatform.TimerEdge, CLOCK_LEVEL);
    if (HalpPlatform.ProfileId)
        HalpReportTimer(HalpPlatform.ProfileId, HalpPlatform.ProfileEdge, PROFILE_LEVEL);

    Size = FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList.PartialDescriptors) +
           List->Count * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR);
    IoReportHalResourceUsage(&Name, &HalpRaw.List, &HalpTranslated.List, Size);
    List->Count = MemoryCount;
}
