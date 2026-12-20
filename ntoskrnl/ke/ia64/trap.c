/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 interruption entry and return
 */

#include <ntoskrnl.h>

NTSTATUS NTAPI PsConvertToGuiThread(VOID);

C_ASSERT(sizeof(KTRAP_FRAME) == 832);
C_ASSERT(sizeof(KEXCEPTION_FRAME) == 416);
C_ASSERT(FIELD_OFFSET(KTRAP_FRAME, IntGp) == 240);
C_ASSERT(FIELD_OFFSET(KTRAP_FRAME, IntT7) == 360);
C_ASSERT(FIELD_OFFSET(KTRAP_FRAME, BrRp) == 496);
C_ASSERT(FIELD_OFFSET(KTRAP_FRAME, StIPSR) == 560);
C_ASSERT(FIELD_OFFSET(KTRAP_FRAME, StIHA) == 624);
C_ASSERT(FIELD_OFFSET(KEXCEPTION_FRAME, FltS0) == 96);

static
VOID
KiIa64PrepareReturn(_Inout_ PKTRAP_FRAME Trap, _Inout_ PKEXCEPTION_FRAME Exception)
{
    if (KiUserTrap(Trap))
    {
        while (KeGetCurrentThread()->ApcState.UserApcPending)
        {
            KfRaiseIrql(APC_LEVEL);
            _enable();
            KiDeliverApc(UserMode, Exception, Trap);
            KeLowerIrql(PASSIVE_LEVEL);
            _disable();
        }
    }

    /* rfi consumes a covered frame. The NT context names its first slot. */
    Trap->RsBSPSTORE = KiIa64AdvanceBsp(Trap->RsBSP, Trap->StIFS & 0x7F);
}

DECLSPEC_NORETURN
VOID
KiExceptionExit(_Inout_ PKTRAP_FRAME Trap, _Inout_ PKEXCEPTION_FRAME Exception)
{
    _disable();
    KiIa64PrepareReturn(Trap, Exception);
    KeGetCurrentThread()->TrapFrame = (PKTRAP_FRAME)Trap->TrapFrame;
    KiIa64RestoreTrap(Exception);
}

VOID
KiIa64DispatchTrap(
    _In_ ULONG Vector,
    _Inout_ PKTRAP_FRAME Trap,
    _Inout_ PKEXCEPTION_FRAME Exception)
{
    PKTHREAD Thread = KeGetCurrentThread();
    KPROCESSOR_MODE Mode = KiGetPreviousMode(Trap);
    KPROCESSOR_MODE PreviousMode = Thread->PreviousMode;
    BOOLEAN Service = Vector == 0x2C00 && Trap->StIIM == 0x100000;

    Trap->RsBSP = KiIa64AdvanceBsp(Trap->RsBSP, -(LONG)(Trap->StIFS & 0x7F));
    Trap->PreviousMode = Mode;
    Trap->OldIrql = KeGetPcr()->CurrentIrql;
    Trap->TrapFrame = (ULONG_PTR)Thread->TrapFrame;
    if (Mode == UserMode || Service)
    {
        Thread->TrapFrame = Trap;
        Thread->PreviousMode = Mode;
    }

    if (Vector == 0x3000)
    {
        KiIa64ExternalInterrupt(Trap);
    }
    else
    {
        ULONG_PTR FaultPc = KeGetTrapFramePc(Trap);
        BOOLEAN Retry = FALSE;

        if (KeGetTrapFrameInterruptState(Trap))
            _enable();

        if (Service)
        {
            if (Mode != UserMode || !PsGetCurrentThread()->ElfDispatcher || !PspDispatchElfCall(Trap))
            {
                NTSTATUS Status = STATUS_SUCCESS;

                if (Mode == UserMode && ((ULONG)Trap->IntT6 >> TABLE_OFFSET_BITS) == WIN32K_SERVICE_INDEX &&
                    Thread->ServiceTable == KeServiceDescriptorTable)
                {
                    Status = PsConvertToGuiThread();

                    /* Both frames move even if a subsequent callout fails. */
                    Trap = Thread->TrapFrame;
                    Exception = (PKEXCEPTION_FRAME)Trap - 1;
                }

                if (NT_SUCCESS(Status))
                {
                    Trap->IntV0 = KiIa64SystemService(Trap);
                }
                else
                {
                    KeGetCurrentPrcb()->KeSystemCalls++;
                    Trap->IntV0 = Status;
                }
                Trap->IntNats &= ~(1ULL << 8);
            }
        }
        else
        {
#ifdef KDBG
            Retry = KdbpIa64DispatchException(Vector, Trap, Exception);
#else
            KiIa64Exception(Vector, Trap, Exception);
#endif
        }

        if (Vector == 0x2C00 && !Retry && FaultPc == KeGetTrapFramePc(Trap))
            KiIa64AdvanceBreak(Trap);
    }

    _disable();
    KiIa64PrepareReturn(Trap, Exception);
    if (Mode == UserMode || Service)
    {
        Thread->TrapFrame = (PKTRAP_FRAME)Trap->TrapFrame;
        Thread->PreviousMode = PreviousMode;
    }
}
