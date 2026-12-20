/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 debugger register state, unwinding and breakpoints
 */

#include <ntoskrnl.h>
#include "../kdb.h"
#include <ia64/unwind.h>

#define PSR_DB (1ULL << 24)
#define PSR_ID (1ULL << 37)
#define PSR_DD (1ULL << 39)
#define DB_READ (1ULL << 63)
#define DB_WRITE (1ULL << 62)
#define DB_PLM (15ULL << 56)
#define DB_MASK ((1ULL << 56) - 1)

typedef struct _KDB_IA64_EXCEPTION
{
    PKTRAP_FRAME Trap;
    ULONG Vector;
    BOOLEAN Retry;
    ULONG_PTR Low, High, BStore;
} KDB_IA64_EXCEPTION, *PKDB_IA64_EXCEPTION;

static PKDB_IA64_EXCEPTION KdbExceptions[MAXIMUM_PROCESSORS];

BOOLEAN
KdbpIa64DispatchException(ULONG Vector, PKTRAP_FRAME Trap, PKEXCEPTION_FRAME Exception)
{
    KDB_IA64_EXCEPTION State = {0};
    ULONG Cpu = KeGetCurrentProcessorNumber();
    PKDB_IA64_EXCEPTION Previous = KdbExceptions[Cpu];

    /* KD transfers a CONTEXT, which lacks the fault address and vector.
     * Retain the original frame until the debugger decides whether to retry. */
    if (Vector != 0x2C00 && Vector != 0x5900 && Vector != 0x5F00 && Vector != 0x6000)
    {
        KiIa64Exception(Vector, Trap, Exception);
        return FALSE;
    }
    State.Trap = Trap;
    State.Vector = Vector;
    State.Low = KeGetCurrentThread()->StackLimit;
    State.High = (ULONG_PTR)KeGetCurrentThread()->StackBase;
    __asm__ volatile("mov %0 = ar.k2;;" : "=r"(State.BStore));
    if ((ULONG_PTR)KeGetCurrentPrcb()->DpcStack - Trap->IntSp <= KERNEL_STACK_SIZE)
    {
        State.High = (ULONG_PTR)KeGetCurrentPrcb()->DpcStack;
        State.Low = State.High - KERNEL_STACK_SIZE;
        State.BStore = State.Low - KERNEL_BSTORE_SIZE;
    }
    KdbExceptions[Cpu] = &State;
    KiIa64Exception(Vector, Trap, Exception);
    KdbExceptions[Cpu] = Previous;
    return State.Retry;
}

VOID
KdbpIa64AdvancePc(PCONTEXT Context)
{
    ULONG_PTR Pc = KeGetContextPc(Context);
    UCHAR Template;

    if ((Pc & 15) == 2 || ((Pc & 15) == 1 &&
        NT_SUCCESS(KdbpSafeReadMemory(&Template, (PVOID)Context->StIIP, 1)) && (Template & 30) == 4))
        Pc = Context->StIIP + 16;
    else
        Pc++;
    KeSetContextPc(Context, Pc);
}

VOID
KdbpIa64SwitchContext(PVOID Stack, PCONTEXT Context)
{
    KSWITCH_FRAME Frame;

    if (!NT_SUCCESS(KdbpSafeReadMemory(&Frame, Stack, sizeof(Frame))))
        return;

    Context->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    Context->StIIP = Context->BrRp = Frame.Return;
    Context->IntSp = (ULONG_PTR)Stack + sizeof(Frame);
    Context->IntGp = Frame.Gp;
    Context->IntTeb = Frame.Teb;
    Context->RsPFS = Frame.Pfs;
    Context->StIFS = Frame.Pfs & ((1ULL << 38) - 1);
    Context->RsBSPSTORE = Frame.BspStore;
    Context->RsBSP = KiIa64AdvanceBsp(Frame.BspStore, -(LONG)((Frame.Pfs >> 7) & 127));
    Context->RsRNAT = Frame.Rnat;
    Context->RsRSC = Frame.Rsc;
    Context->ApLC = Frame.Lc;
    Context->ApUNAT = Frame.Unat;
    Context->Preds = Frame.Predicates;
    Context->StFPSR = Frame.Fpsr;
    RtlCopyMemory(&Context->IntS0, Frame.S, sizeof(Frame.S));
    RtlCopyMemory(&Context->BrS0, Frame.B, sizeof(Frame.B));
}

BOOLEAN
KdbpIa64NextFrame(PCONTEXT Context)
{
    ULONG64 Sp = Context->IntSp, Bsp = Context->RsBSP, Pc = Context->StIIP;
    ULONG64 Base = 0, ControlPc;
    PRUNTIME_FUNCTION Entry;
    FRAME_POINTERS Frame;
    BOOLEAN Active;
    PKDB_IA64_EXCEPTION State = KdbExceptions[KeGetCurrentProcessorNumber()];
    ULONG_PTR Low, High, BStore;

    if (State && KdbCurrentThread == PsGetCurrentThread())
    {
        Low = State->Low;
        High = State->High;
        BStore = State->BStore;
    }
    else
    {
        Low = KdbCurrentThread->Tcb.StackLimit;
        High = (ULONG_PTR)KdbCurrentThread->Tcb.StackBase;
        BStore = Low - KERNEL_BSTORE_SIZE;
    }
    if (Sp < Low || Sp >= High || Bsp < BStore || Bsp > Context->RsBSPSTORE)
        return FALSE;

    /* The IVT calls KiIa64DispatchTrap with the exception and trap frames
     * above the ABI scratch area. There are no unwind descriptors in the IVT. */
    if (Pc - KeGetCurrentPrcb()->ProcessorState.SpecialRegisters.Iva < 0x8000)
    {
        struct
        {
            KEXCEPTION_FRAME Exception;
            KTRAP_FRAME Trap;
        } Saved;

        if (!NT_SUCCESS(KdbpSafeReadMemory(&Saved, (PVOID)(Sp + STACK_SCRATCH_AREA), sizeof(Saved))) ||
            Saved.Trap.IntSp <= Sp || (Saved.Trap.StIIP & 15) || KiUserTrap(&Saved.Trap))
            return FALSE;
        Context->ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_EXCEPTION_ACTIVE;
        KeTrapFrameToContext(&Saved.Trap, &Saved.Exception, Context);
        return TRUE;
    }

    /* The first fault names the issuing slot. A saved RP names the bundle
     * after br.call. RTL decodes the unwind descriptors and RNAT crossings. */
    ControlPc = Context->ContextFlags & CONTEXT_EXCEPTION_ACTIVE ? KeGetContextPc(Context) : Pc - 16 + 2;
    _SEH2_TRY
    {
        Entry = RtlLookupFunctionEntry(ControlPc, &Base, &Context->IntGp);
        /* An outer leaf without unwind data cannot recover another RP. */
        if (!Entry && !(Context->ContextFlags & CONTEXT_EXCEPTION_ACTIVE))
        {
            KeSetContextPc(Context, 0);
            _SEH2_YIELD(return TRUE);
        }
        if (!RtlpVirtualUnwind(Base, ControlPc, Entry, Context, &Active, &Frame, NULL, Low, High))
            _SEH2_YIELD(return FALSE);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        return FALSE;
    }
    _SEH2_END;
    Context->ContextFlags &= ~CONTEXT_EXCEPTION_ACTIVE;
    if ((Context->StIIP & 15) || Context->IntSp < Sp || Context->RsBSP > Bsp || Context->RsBSP < BStore)
        return FALSE;
    if (Context->IntSp == Sp && Context->RsBSP == Bsp && Context->StIIP == Pc)
        KeSetContextPc(Context, 0);
    return TRUE;
}

VOID
KdbpIa64ReadDebugRegisters(PCONTEXT Context)
{
    ULONG64 Index;

    for (Index = 0; Index < 8; Index++)
    {
        __asm__ volatile("mov %0 = ibr[%1];;" : "=r"((&Context->DbI0)[Index]) : "r"(Index));
        __asm__ volatile("mov %0 = dbr[%1];;" : "=r"((&Context->DbD0)[Index]) : "r"(Index));
    }
}

BOOLEAN
KdbpIa64EnableBreakPoint(PKDB_BREAKPOINT BreakPoint, PCONTEXT Context)
{
    KDB_ACCESS_TYPE Access = BreakPoint->Data.Hw.AccessType;
    PULONG64 Registers = Access == KdbAccessExec ? &Context->DbI0 : &Context->DbD0;
    ULONG64 Mask = DB_PLM | (DB_MASK & ~(ULONG64)(BreakPoint->Data.Hw.Size - 1));
    ULONG Index;

    for (Index = 0; Index < 8; Index += 2)
    {
        if (!(Registers[Index + 1] & (DB_READ | DB_WRITE)))
        {
            if (Access != KdbAccessWrite)
                Mask |= DB_READ;
            if (Access == KdbAccessWrite || Access == KdbAccessReadWrite)
                Mask |= DB_WRITE;
            Registers[Index] = BreakPoint->Address;
            Registers[Index + 1] = Mask;
            BreakPoint->Data.Hw.DebugReg = Index;
            return TRUE;
        }
    }
    KdbPrintf("No free %s breakpoint register pair.\n", Access == KdbAccessExec ? "instruction" : "data");
    return FALSE;
}

BOOLEAN
KdbpIa64BreakPointHit(PKDB_BREAKPOINT BreakPoint, PCONTEXT Context)
{
    PKDB_IA64_EXCEPTION State = KdbExceptions[KeGetCurrentProcessorNumber()];
    KDB_ACCESS_TYPE Access = BreakPoint->Data.Hw.AccessType;

    if (!State || State->Vector != 0x5900)
        return FALSE;
    if (Access == KdbAccessExec)
        return Context->StIIP == BreakPoint->Address && (State->Trap->StISR & (1ULL << 32));
    if (Access != KdbAccessReadWrite && Access != ((State->Trap->StISR & (1ULL << 33)) ? KdbAccessWrite : KdbAccessRead))
        return FALSE;
    return State->Trap->StIFA - BreakPoint->Address < BreakPoint->Data.Hw.Size;
}

VOID
KdbpIa64Resume(PCONTEXT Context, BOOLEAN RetryBreak, BOOLEAN Resume)
{
    PKDB_IA64_EXCEPTION State = KdbExceptions[KeGetCurrentProcessorNumber()];
    ULONG64 Index, Control = 0;

    if (State)
    {
        State->Retry = RetryBreak;
        if (State->Vector == 0x5900)
            Context->StIPSR |= Resume ? PSR_ID : PSR_DD;
    }
    for (Index = 0; Index < 8; Index++)
    {
        __asm__ volatile("mov ibr[%0] = %1;;" :: "r"(Index), "r"((&Context->DbI0)[Index]) : "memory");
        __asm__ volatile("mov dbr[%0] = %1;; srlz.d;;" :: "r"(Index), "r"((&Context->DbD0)[Index]) : "memory");
        if (Index & 1)
            Control |= (&Context->DbI0)[Index] | (&Context->DbD0)[Index];
    }
    __asm__ volatile("srlz.i;;" ::: "memory");
    Context->StIPSR &= ~PSR_DB;
    if (Control & (DB_READ | DB_WRITE))
        Context->StIPSR |= PSR_DB;
}

static
BOOLEAN
KdbpIa64NamedRegister(PCONTEXT Context, ULONG Argc, PCHAR Argv[])
{
    BOOLEAN Stacked = FALSE;
    PULONG64 Register = KdbpIa64Register(Context, Argv[1], &Stacked);
    BOOLEAN Pc = !_stricmp(Argv[1], "pc");
    BOOLEAN Zero = !_stricmp(Argv[1], "r0");
    ULONG64 Value;
    CHAR Error[128];
    LONG Offset;

    if (!Register && !Pc && !Zero)
    {
        KdbpPrint("Register %s unavailable.\n", Argv[1]);
        return TRUE;
    }
    if (Argc > 2)
    {
        ULONG First = Argc > 3 && !strcmp(Argv[2], "=") ? 3 : 2;
        ULONG Index;

        for (Index = First; Index + 1 < Argc; Index++)
            Argv[Index][strlen(Argv[Index])] = ' ';
        if (!KdbpRpnEvaluateExpression(Argv[First], Context, &Value, &Offset, Error))
        {
            KdbpPrint("%s\n", Error);
            return TRUE;
        }
        if (Zero || (Pc && (Value & 15) > 2) || (Register == &Context->StIIP && (Value & 15)))
        {
            KdbpPrint("Invalid assignment to %s.\n", Argv[1]);
            return TRUE;
        }
        if (Pc)
            KeSetContextPc(Context, Value);
        else if (Stacked)
        {
            if (!NT_SUCCESS(KdbpSafeWriteMemory(Register, &Value, sizeof(Value))))
            {
                KdbpPrint("Cannot write %s.\n", Argv[1]);
                return TRUE;
            }
        }
        else
            *Register = Value;
    }
    else if (Stacked)
    {
        if (!NT_SUCCESS(KdbpSafeReadMemory(&Value, Register, sizeof(Value))))
        {
            KdbpPrint("Cannot read %s.\n", Argv[1]);
            return TRUE;
        }
    }
    else
        Value = Pc ? KeGetContextPc(Context) : Zero ? 0 : *Register;
    KdbpPrint("%s 0x%p\n", Argv[1], Value);
    return TRUE;
}

BOOLEAN
KdbpIa64Regs(ULONG Argc, PCHAR Argv[])
{
    PCONTEXT Context = KdbCurrentTrapFrame;
    KSPECIAL_REGISTERS Control;
    ULONG Index;

    if (Argc > 1)
        return KdbpIa64NamedRegister(Context, Argc, Argv);

    switch (Argv[0][0])
    {
        case 'r':
            for (Index = 0; Index < 32; Index += 2)
                KdbpPrint("r%-2u 0x%p  r%-2u 0x%p\n", Index, Index ? (&Context->IntGp)[Index - 1] : 0,
                          Index + 1, (&Context->IntGp)[Index]);
            for (Index = 0; Index < 8; Index += 2)
                KdbpPrint("b%u  0x%p  b%u  0x%p\n", Index, (&Context->BrRp)[Index],
                          Index + 1, (&Context->BrRp)[Index + 1]);
            KdbpPrint("PC  0x%p  PR  0x%p\n", KeGetContextPc(Context), Context->Preds);
            break;
        case 'c':
            Control = KeGetCurrentPrcb()->ProcessorState.SpecialRegisters;
            KdbpPrint("IVA 0x%p  PTA 0x%p  DCR 0x%p  TPR 0x%p\n",
                      Control.Iva, Control.Pta, Control.Dcr, Control.Tpr);
            for (Index = 0; Index < 8; Index++)
                KdbpPrint("rr%u 0x%p  kr%u 0x%p\n", Index, Control.Rr[Index], Index, Control.Kr[Index]);
            /* Fall through */
        case 's':
            KdbpPrint("IIP 0x%p  IPSR 0x%p  IFS 0x%p\nBSP 0x%p  BSPSTORE 0x%p  RNAT 0x%p\n"
                      "PFS 0x%p  RSC 0x%p  FPSR 0x%p\n",
                      Context->StIIP, Context->StIPSR, Context->StIFS, Context->RsBSP, Context->RsBSPSTORE,
                      Context->RsRNAT, Context->RsPFS, Context->RsRSC, Context->StFPSR);
            break;
        case 'd':
            for (Index = 0; Index < 8; Index++)
                KdbpPrint("ibr%u 0x%p  dbr%u 0x%p\n", Index, (&Context->DbI0)[Index], Index, (&Context->DbD0)[Index]);
            break;
    }
    return TRUE;
}

BOOLEAN
KdbpIa64Vectors(ULONG Argc, PCHAR Argv[])
{
    ULONG64 Base = KeGetCurrentPrcb()->ProcessorState.SpecialRegisters.Iva;
    ULONG Offset;

    for (Offset = 0; Offset < 0x8000; Offset += Offset < 0x5000 ? 0x400 : 0x100)
        KdbpPrint("IVT +%04x  0x%p\n", Offset, Base + Offset);
    return TRUE;
}
