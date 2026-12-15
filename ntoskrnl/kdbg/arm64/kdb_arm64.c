/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 kernel debugger register and exception handling
 */

#include <ntoskrnl.h>
#include "../kdb.h"

#define ARM64_MDSCR_EL1 ARM64_SYSREG(2, 0, 0, 2, 2)
#define MDSCR_SS        (1UL << 0)
#define MDSCR_KDE       (1UL << 13)
#define MDSCR_MDE       (1UL << 15)

#define KDB_BREAKPOINTS() min(KeGetCurrentPrcb()->MaxBreakpoints, ARM64_MAX_BREAKPOINTS)
#define KDB_WATCHPOINTS() min(KeGetCurrentPrcb()->MaxWatchpoints, ARM64_MAX_WATCHPOINTS)
#define DBG_ENABLE 1
#define DBG_EL0_EL1 (3 << 1)
#define DBG_LOAD (1 << 3)
#define DBG_STORE (2 << 3)
#define DBG_BAS(Mask) ((Mask) << 5)

/* The debug register number is encoded in the system instruction. */
#define KDB_DEBUG_REGISTERS(Operation) \
    Operation(B, 0, 4, KDB_BREAKPOINTS()); \
    Operation(B, 1, 4, KDB_BREAKPOINTS()); \
    Operation(B, 2, 4, KDB_BREAKPOINTS()); \
    Operation(B, 3, 4, KDB_BREAKPOINTS()); \
    Operation(B, 4, 4, KDB_BREAKPOINTS()); \
    Operation(B, 5, 4, KDB_BREAKPOINTS()); \
    Operation(B, 6, 4, KDB_BREAKPOINTS()); \
    Operation(B, 7, 4, KDB_BREAKPOINTS()); \
    Operation(W, 0, 6, KDB_WATCHPOINTS()); \
    Operation(W, 1, 6, KDB_WATCHPOINTS())

BOOLEAN
KdbpArm64Vectors(
    _In_ ULONG Argc,
    _In_ PCHAR Argv[])
{
    static const PCSTR Origins[] = {"EL1 SP0", "EL1 SPx", "EL0 AArch64", "EL0 AArch32"};
    static const PCSTR Kinds[] = {"Sync", "IRQ", "FIQ", "SError"};
    ULONG_PTR Base = KeArm64ReadRegister(ARM64_VBAR_EL1);
    ULONG Index;

    for (Index = 0; Index < 16; Index++)
        KdbpPrint("%-12s %-6s 0x%p\n", Origins[Index / 4], Kinds[Index % 4], Base + Index * 128);
    return TRUE;
}

VOID
KdbpArm64ReadDebugRegisters(
    _Inout_ PCONTEXT Context)
{
#define READ_DEBUG(Type, Index, Op, Count) \
    if (Index < Count) \
    { \
        Context->Type##vr[Index] = KeArm64ReadRegister(ARM64_SYSREG(2, 0, 0, Index, Op)); \
        Context->Type##cr[Index] = KeArm64ReadRegister(ARM64_SYSREG(2, 0, 0, Index, Op + 1)); \
    }
    KDB_DEBUG_REGISTERS(READ_DEBUG);
#undef READ_DEBUG
}

VOID
KdbpArm64SetDebugState(
    _Inout_ PCONTEXT Context,
    _In_ BOOLEAN Resume)
{
    ULONG64 Control = KeArm64ReadRegister(ARM64_MDSCR_EL1);
    BOOLEAN Active = FALSE;
    PKSPECIAL_REGISTERS Special = &KeGetCurrentPrcb()->ProcessorState.SpecialRegisters;

#define WRITE_DEBUG(Type, Index, Op, Count) \
    if (Index < Count) \
    { \
        ULONG64 Value = Context->Type##vr[Index]; \
        ULONG Enable = Context->Type##cr[Index]; \
        Special->Kernel##Type##vr[Index] = Value; \
        Special->Kernel##Type##cr[Index] = Enable; \
        KeArm64WriteRegister(ARM64_SYSREG(2, 0, 0, Index, Op), Value); \
        KeArm64WriteRegister(ARM64_SYSREG(2, 0, 0, Index, Op + 1), Enable); \
        Active |= Enable & DBG_ENABLE; \
    }
    KDB_DEBUG_REGISTERS(WRITE_DEBUG);
#undef WRITE_DEBUG

    Control &= ~(MDSCR_SS | MDSCR_MDE | MDSCR_KDE);
    if (Context->Cpsr & KDB_SINGLE_STEP)
        Control |= MDSCR_SS | MDSCR_KDE;
    /* Step through the instruction that caused the debug exception before
     * enabling address matching again. */
    if (Active && !Resume)
        Control |= MDSCR_MDE | MDSCR_KDE;
    if (Control & MDSCR_KDE)
        Context->Cpsr &= ~ARM64_PSR_D;
    KeArm64WriteRegister(ARM64_MDSCR_EL1, Control);
    __isb(_ARM64_BARRIER_SY);
}

BOOLEAN
KdbpArm64EnableBreakPoint(
    _Inout_ PKDB_BREAKPOINT BreakPoint,
    _Inout_ PCONTEXT Context)
{
    KDB_ACCESS_TYPE Access = BreakPoint->Data.Hw.AccessType;
    ULONG_PTR Address = BreakPoint->Address;
    BOOLEAN Execute = Access == KdbAccessExec;
    ULONG Count = Execute ? KDB_BREAKPOINTS() : KDB_WATCHPOINTS();
    PULONG Registers = Execute ? Context->Bcr : Context->Wcr;
    ULONG Index, Mask, Control = DBG_ENABLE | DBG_EL0_EL1;

    for (Index = 0; Index < Count; Index++)
    {
        if (!(Registers[Index] & DBG_ENABLE))
            break;
    }
    if (Index == Count)
    {
        KdbPrintf("All %lu hardware %s are in use.\n", Count, Execute ? "breakpoints" : "watchpoints");
        return FALSE;
    }

    if (Execute)
    {
        Context->Bvr[Index] = Address;
        Control |= DBG_BAS(0xF);
    }
    else
    {
        Context->Wvr[Index] = Address & ~7ULL;
        Mask = (1UL << BreakPoint->Data.Hw.Size) - 1;
        Control |= DBG_BAS(Mask << (Address & 7));
        if (Access != KdbAccessWrite)
            Control |= DBG_LOAD;
        if (Access != KdbAccessRead)
            Control |= DBG_STORE;
    }
    Registers[Index] = Control;
    BreakPoint->Data.Hw.DebugReg = Index;
    return TRUE;
}

BOOLEAN
KdbpArm64BreakPointHit(
    _In_ PKDB_BREAKPOINT BreakPoint,
    _In_ PCONTEXT Context)
{
    PKARM64_ARCH_STATE State = &KeGetCurrentPrcb()->ProcessorState.ArchState;
    ULONG Class = State->Esr_El1 >> ESR_EC_SHIFT;
    KDB_ACCESS_TYPE Access = BreakPoint->Data.Hw.AccessType;

    if (Class == ESR_EC_BREAKPOINT_CURRENT || Class == ESR_EC_BREAKPOINT_LOWER)
        return Access == KdbAccessExec && Context->Pc == BreakPoint->Address;
    if (Class != ESR_EC_WATCHPOINT_CURRENT && Class != ESR_EC_WATCHPOINT_LOWER)
        return FALSE;
    if (Access != KdbAccessReadWrite && Access != ((State->Esr_El1 & ESR_ISS_WNR) ? KdbAccessWrite : KdbAccessRead))
        return FALSE;
    return State->Far_El1 - BreakPoint->Address < BreakPoint->Data.Hw.Size;
}

BOOLEAN
KdbpArm64Regs(
    _In_ ULONG Argc,
    _In_ PCHAR Argv[])
{
    PCONTEXT Context = KdbCurrentTrapFrame;
    PKARM64_ARCH_STATE State = &KeGetCurrentPrcb()->ProcessorState.ArchState;
    ULONG i;

    switch (Argv[0][0])
    {
        case 'r':
            for (i = 0; i < 28; i += 2)
                KdbpPrint("X%-2u 0x%p  X%-2u 0x%p\n", i, Context->X[i], i + 1, Context->X[i + 1]);
            KdbpPrint(
                "X28 0x%p  FP  0x%p\nLR  0x%p  SP  0x%p\nPC  0x%p  CPSR 0x%08lx\n", Context->X28, Context->Fp,
                Context->Lr, Context->Sp, Context->Pc, Context->Cpsr);
            break;
        case 'c':
            KdbpPrint(
                "SCTLR_EL1 0x%p  CPACR_EL1 0x%p\nTTBR0_EL1 0x%p  TTBR1_EL1 0x%p\n"
                "TCR_EL1   0x%p  MAIR_EL1  0x%p\nVBAR_EL1  0x%p  MIDR_EL1  0x%p\n",
                State->Sctlr_El1, State->Cpacr_El1, State->Ttbr0_El1, State->Ttbr1_El1, State->Tcr_El1, State->Mair_El1,
                State->Vbar_El1, State->Midr_El1);
            break;
        case 's':
            KdbpPrint(
                "CPSR 0x%08lx  EL%u  FPCR 0x%08lx  FPSR 0x%08lx\n"
                "ESR_EL1 0x%p  FAR_EL1 0x%p\n",
                Context->Cpsr, (Context->Cpsr >> 2) & 3, Context->Fpcr, Context->Fpsr, State->Esr_El1, State->Far_El1);
            break;
        case 'd':
            KdbpPrint("MDSCR_EL1 0x%p\n", KeArm64ReadRegister(ARM64_MDSCR_EL1));
            for (i = 0; i < KDB_BREAKPOINTS(); i++)
                KdbpPrint("BVR%u 0x%p  BCR%u 0x%08lx\n", i, Context->Bvr[i], i, Context->Bcr[i]);
            for (i = 0; i < KDB_WATCHPOINTS(); i++)
                KdbpPrint("WVR%u 0x%p  WCR%u 0x%08lx\n", i, Context->Wvr[i], i, Context->Wcr[i]);
            break;
    }
    return TRUE;
}
