/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 trap and exception frame conversion
 */

#include <ntoskrnl.h>

VOID
KiIa64SaveHighFloat(PFLOAT128 Registers);
VOID
KiIa64RestoreHighFloat(PFLOAT128 Registers);

static
ULONG64
KiIa64UserFrame(_In_ ULONG64 Ifs)
{
    ULONG Sof = Ifs & 0x7F;
    ULONG Sol = (Ifs >> 7) & 0x7F;
    ULONG Sor = ((Ifs >> 14) & 0xF) * 8;
    ULONG Rrb = (Ifs >> 18) & 0x7F;

    /* An invalid CFM would fault on rfi before reaching user mode. */
    if (Sof > 96 || Sol > Sof || Sor > Sol || (Rrb && Rrb >= Sor) || ((Ifs >> 25) & 0x7F) >= 96 ||
        ((Ifs >> 32) & 0x3F) >= 48)
        return 1ULL << 63;

    return (Ifs & ((1ULL << 38) - 1)) | (1ULL << 63);
}

#define IA64_USER_PSR (IA64_PSR_CPL | IA64_PSR_BN | IA64_PSR_IC | IA64_PSR_I | \
                       IA64_PSR_DT | IA64_PSR_RT | IA64_PSR_IT)

VOID
NTAPI
KeContextToTrapFrame(
    _In_ PCONTEXT Context,
    _Inout_ PKEXCEPTION_FRAME Exception,
    _Inout_ PKTRAP_FRAME Trap,
    _In_ ULONG Flags,
    _In_ KPROCESSOR_MODE Mode)
{
    Flags &= ~CONTEXT_IA64;
    if (Flags & CONTEXT_CONTROL)
    {
        Trap->IntSp = Context->IntSp;
        Trap->BrRp = Context->BrRp;
        Trap->RsPFS = Context->RsPFS;
        Trap->RsBSP = Context->RsBSP;
        Trap->RsBSPSTORE = Context->RsBSPSTORE;
        Trap->RsRSC = Context->RsRSC;
        Trap->RsRNAT = Context->RsRNAT;
        Trap->StIIP = Context->StIIP & ~15ULL;
        Trap->StIPSR = Context->StIPSR;
        Trap->StIFS = Context->StIFS;
        if (Mode == UserMode)
        {
            /* Privilege, translations and register stack access belong to KE. */
            Trap->StIPSR = IA64_USER_PSR | (Context->StIPSR & (IA64_PSR_RI | 0x38));
            if ((Trap->StIPSR & IA64_PSR_RI) == IA64_PSR_RI)
                Trap->StIPSR &= ~IA64_PSR_RI;
            Trap->RsRSC = (Context->RsRSC & 3) | 12;
            Trap->RsBSP &= ~7ULL;
            Trap->RsBSPSTORE = Trap->RsBSP;
            Trap->StIFS = KiIa64UserFrame(Trap->StIFS);
        }
    }

    if (Flags & CONTEXT_INTEGER)
    {
        RtlCopyMemory(&Trap->IntGp, &Context->IntGp, 3 * sizeof(ULONG64));
        RtlCopyMemory(&Exception->IntS0, &Context->IntS0, 4 * sizeof(ULONG64));
        RtlCopyMemory(&Trap->IntV0, &Context->IntV0, 4 * sizeof(ULONG64));
        RtlCopyMemory(&Trap->IntTeb, &Context->IntTeb, 19 * sizeof(ULONG64));
        Trap->IntNats = Context->IntNats & 0xFFFFFF0E;
        Exception->IntNats = Context->IntNats & 0xF0;
        Trap->Preds = Context->Preds;
        RtlCopyMemory(&Exception->BrS0, &Context->BrS0, 5 * sizeof(ULONG64));
        Trap->BrT0 = Context->BrT0;
        Trap->BrT1 = Context->BrT1;
        Trap->ApUNAT = Context->ApUNAT;
        Trap->ApCCV = Context->ApCCV;
        Trap->SegCSD = Context->SegCSD;
        Exception->ApEC = Context->ApEC;
        Exception->ApLC = Context->ApLC;
    }

    if (Flags & CONTEXT_LOWER_FLOATING_POINT)
    {
        RtlCopyMemory(&Exception->FltS0, &Context->FltS0, 4 * sizeof(FLOAT128));
        RtlCopyMemory(&Trap->FltT0, &Context->FltT0, 10 * sizeof(FLOAT128));
        RtlCopyMemory(&Exception->FltS4, &Context->FltS4, 16 * sizeof(FLOAT128));
        Trap->StFPSR = Context->StFPSR;
    }

    if (Flags & CONTEXT_HIGHER_FLOATING_POINT)
        KiIa64RestoreHighFloat(&Context->FltF32);
}

VOID
NTAPI
KeTrapFrameToContext(
    _In_ PKTRAP_FRAME Trap,
    _In_ PKEXCEPTION_FRAME Exception,
    _Inout_ PCONTEXT Context)
{
    ULONG Flags = Context->ContextFlags & ~CONTEXT_IA64;

    if (Flags & CONTEXT_CONTROL)
    {
        Context->IntSp = Trap->IntSp;
        Context->BrRp = Trap->BrRp;
        Context->RsPFS = Trap->RsPFS;
        Context->RsBSP = Trap->RsBSP;
        Context->RsBSPSTORE = Trap->RsBSPSTORE;
        Context->RsRSC = Trap->RsRSC;
        Context->RsRNAT = Trap->RsRNAT;
        Context->StIIP = Trap->StIIP;
        Context->StIPSR = Trap->StIPSR;
        Context->StIFS = Trap->StIFS;
    }

    if (Flags & CONTEXT_INTEGER)
    {
        RtlCopyMemory(&Context->IntGp, &Trap->IntGp, 3 * sizeof(ULONG64));
        RtlCopyMemory(&Context->IntS0, &Exception->IntS0, 4 * sizeof(ULONG64));
        RtlCopyMemory(&Context->IntV0, &Trap->IntV0, 4 * sizeof(ULONG64));
        RtlCopyMemory(&Context->IntTeb, &Trap->IntTeb, 19 * sizeof(ULONG64));
        Context->IntNats = Trap->IntNats | Exception->IntNats;
        Context->Preds = Trap->Preds;
        RtlCopyMemory(&Context->BrS0, &Exception->BrS0, 5 * sizeof(ULONG64));
        Context->BrT0 = Trap->BrT0;
        Context->BrT1 = Trap->BrT1;
        Context->ApUNAT = Trap->ApUNAT;
        Context->ApCCV = Trap->ApCCV;
        Context->SegCSD = Trap->SegCSD;
        Context->ApEC = Exception->ApEC;
        Context->ApLC = Exception->ApLC;
    }

    if (Flags & CONTEXT_LOWER_FLOATING_POINT)
    {
        RtlCopyMemory(&Context->FltS0, &Exception->FltS0, 4 * sizeof(FLOAT128));
        RtlCopyMemory(&Context->FltT0, &Trap->FltT0, 10 * sizeof(FLOAT128));
        RtlCopyMemory(&Context->FltS4, &Exception->FltS4, 16 * sizeof(FLOAT128));
        Context->StFPSR = Trap->StFPSR;
    }

    if (Flags & CONTEXT_HIGHER_FLOATING_POINT)
        KiIa64SaveHighFloat(&Context->FltF32);
}

VOID
KiGetTrapContext(_In_ PKTRAP_FRAME Trap, _Inout_ PCONTEXT Context)
{
    KeTrapFrameToContext(Trap, (PKEXCEPTION_FRAME)Trap - 1, Context);
}

VOID
KiSetTrapContext(_Inout_ PKTRAP_FRAME Trap, _In_ PCONTEXT Context, _In_ KPROCESSOR_MODE Mode)
{
    KeContextToTrapFrame(
        Context, (PKEXCEPTION_FRAME)Trap - 1, Trap, Context->ContextFlags, KiUserTrap(Trap) ? UserMode : Mode);
}
