/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     SAL boot rendezvous for application processors
 */

#include "hal.h"

typedef struct _HALP_AP_CONTEXT
{
    ULONG64 Loader, Root, Stack, BStore;
    ULONG64 Entry, Gp, Psr, Iva, Pta, Dcr;
    ULONG64 Vectors, Scratch;
    ULONG64 Rr[8];
} HALP_AP_CONTEXT;

extern VOID HalpApStartup(VOID);

/* SAL supplies the physical address of this block as the rendezvous GP.
 * The kernel waits for the AP to release the loader before starting another. */
static DECLSPEC_ALIGN(256) HALP_AP_CONTEXT HalpApContext;
static ULONG HalpNextProcessor = 1;

BOOLEAN
NTAPI
HalStartNextProcessor(PLOADER_PARAMETER_BLOCK LoaderBlock, PKPROCESSOR_STATE ProcessorState)
{
    PPLABEL_DESCRIPTOR Startup = (PPLABEL_DESCRIPTOR)HalpApStartup;
    PCONTEXT Context = &ProcessorState->ContextFrame;
    PKSPECIAL_REGISTERS Control = &ProcessorState->SpecialRegisters;
    HALP_RESULT Result;

    if (HalpNextProcessor >= HalpProcessorCount || !HalpWakeVector)
        return FALSE;

    if (HalpNextProcessor == 1)
    {
        Result = HalpCallSal(SAL_SET_VECTORS, SAL_VECTOR_OS_BOOT_RENDEZ,
                             MmGetPhysicalAddress((PVOID)Startup->EntryPoint).QuadPart,
                             MmGetPhysicalAddress(&HalpApContext).QuadPart, 0);
        if (Result.Status < 0)
            return FALSE;
    }

    HalpApContext.Loader = (ULONG_PTR)LoaderBlock;
    HalpApContext.Root = Control->Kr[6];
    HalpApContext.Stack = Context->IntSp;
    HalpApContext.BStore = Context->RsBSPSTORE;
    HalpApContext.Entry = Context->StIIP;
    HalpApContext.Gp = Context->IntGp;
    HalpApContext.Psr = Context->StIPSR;
    HalpApContext.Iva = Control->Iva;
    HalpApContext.Pta = Control->Pta;
    HalpApContext.Dcr = Control->Dcr;
    HalpApContext.Vectors = MmGetPhysicalAddress((PVOID)Context->IntT5).QuadPart;
    HalpApContext.Scratch = MmGetPhysicalAddress((PVOID)Context->IntT6).QuadPart;
    RtlCopyMemory(HalpApContext.Rr, Control->Rr, sizeof(HalpApContext.Rr));

    HalpSendInterrupt(HalpNextProcessor++, HalpWakeVector);
    return TRUE;
}
