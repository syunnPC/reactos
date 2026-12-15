/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Secondary processor startup through PSCI
 */

#include "hal.h"

#define PSCI_CPU_ON 0xC4000003
#define TABLE_FLAGS 0x703
#define IDENTITY_BLOCK_FLAGS 0x781

typedef struct _HALP_AP_CONTEXT
{
    ULONG64 IdentityRoot;
    ULONG64 KernelRoot;
    ULONG64 Tcr;
    ULONG64 Mair;
    ULONG64 Sctlr;
    ULONG64 Resume;
    ULONG64 Entry;
    ULONG64 Loader;
} HALP_AP_CONTEXT;

extern VOID HalpApStartup(VOID);
extern VOID HalpApVirtual(VOID);

/* PSCI starts one CPU at a time. Keep each physical object within one page. */
static DECLSPEC_ALIGN(PAGE_SIZE) ULONG64 HalpApRoot[PXE_PER_PAGE];
static DECLSPEC_ALIGN(PAGE_SIZE) ULONG64 HalpApDirectory[PPE_PER_PAGE];
static DECLSPEC_ALIGN(64) HALP_AP_CONTEXT HalpApContext;
static ULONG HalpNextCpu;

static VOID
HalpCleanForStartup(PVOID Base, SIZE_T Size)
{
    ULONG_PTR Line = 4UL << ((HALP_READ_SYSREG(ctr_el0) >> 16) & 15);
    ULONG_PTR Va = ALIGN_DOWN_BY((ULONG_PTR)Base, Line);

    for (; Va < (ULONG_PTR)Base + Size; Va += Line)
        __asm__ volatile("dc cvac, %0" :: "r"(Va) : "memory");
}

BOOLEAN
NTAPI
HalStartNextProcessor(PLOADER_PARAMETER_BLOCK LoaderBlock, PKPROCESSOR_STATE ProcessorState)
{
    ULONG64 Startup, Context, Target;
    LONG Status;

    if (!HalpPlatform.Psci || HalpNextCpu >= HalpPlatform.CpuCount)
        return FALSE;

    Startup = MmGetPhysicalAddress(HalpApStartup).QuadPart;
    Context = MmGetPhysicalAddress(&HalpApContext).QuadPart;

    /* An EL1 entry must survive the instruction fetch immediately after SCTLR.M. */
    HalpApRoot[(Startup >> PXI_SHIFT) & PXI_MASK] = MmGetPhysicalAddress(HalpApDirectory).QuadPart | TABLE_FLAGS;
    HalpApDirectory[(Startup >> PPI_SHIFT) & PPI_MASK] = (Startup & ~((1ULL << PPI_SHIFT) - 1)) | IDENTITY_BLOCK_FLAGS;
    HalpApContext.IdentityRoot = MmGetPhysicalAddress(HalpApRoot).QuadPart;
    HalpApContext.KernelRoot = HALP_READ_SYSREG(ttbr1_el1);
    HalpApContext.Tcr = HALP_READ_SYSREG(tcr_el1);
    HalpApContext.Mair = HALP_READ_SYSREG(mair_el1);
    HalpApContext.Sctlr = HALP_READ_SYSREG(sctlr_el1);
    HalpApContext.Resume = (ULONG_PTR)HalpApVirtual;
    HalpApContext.Entry = ProcessorState->ContextFrame.Pc;
    HalpApContext.Loader = (ULONG_PTR)LoaderBlock;

    HalpCleanForStartup(HalpApRoot, sizeof(HalpApRoot));
    HalpCleanForStartup(HalpApDirectory, sizeof(HalpApDirectory));
    HalpCleanForStartup(&HalpApContext, sizeof(HalpApContext));
    HalpCleanForStartup(HalpApStartup, (ULONG_PTR)HalpApVirtual - (ULONG_PTR)HalpApStartup);
    __asm__ volatile("dsb sy" ::: "memory");

    while (HalpNextCpu < HalpPlatform.CpuCount)
    {
        Target = HalpPlatform.Cpus[HalpNextCpu++].Affinity;
        Status = HalpPsciCall(PSCI_CPU_ON, Target, Startup, Context, HalpPlatform.Hvc);
        if (!Status)
            return TRUE;
    }
    return FALSE;
}
