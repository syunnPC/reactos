/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 PE virtual unwind
 */

#include <rtl.h>
#include <ndk/arm64/ketypes.h>
#include "unwind.h"

typedef enum
{
    IntegerRegister,
    DoubleRegister,
    VectorRegister,
    LinkPair
} REGISTER_KIND;

typedef struct
{
    PCONTEXT Context;
    PKNONVOLATILE_CONTEXT_POINTERS Pointers;
    ULONG64 LowLimit;
    ULONG64 HighLimit;
    BOOLEAN ReturnToLr;
} UNWIND_STATE, *PUNWIND_STATE;

static
BOOLEAN
RtlpStackRange(PUNWIND_STATE State, ULONG64 Address, ULONG Size)
{
    return Address >= State->LowLimit && Address <= State->HighLimit && Size <= State->HighLimit - Address;
}

/* A negative displacement denotes a pre-indexed store in the prologue. */
static
BOOLEAN
RtlpRestoreRegisters(
    PUNWIND_STATE State,
    REGISTER_KIND Kind,
    ULONG Reg,
    ULONG Count,
    LONG Offset)
{
    PCONTEXT Context = State->Context;
    PKNONVOLATILE_CONTEXT_POINTERS Pointers = State->Pointers;
    ULONG Size = (Kind == VectorRegister) ? 16 : 8;
    ULONG64 Address = Context->Sp + max(Offset, 0);
    ULONG i;

    if (Reg + Count > (Kind == IntegerRegister ? 31 : 32) || !RtlpStackRange(State, Address, Size * Count))
        return FALSE;

    for (i = 0; i < Count; i++, Reg++, Address += Size)
    {
        if (Kind == IntegerRegister || Kind == LinkPair)
        {
            if (Kind == LinkPair && i == 1)
                Reg = 30;

            Context->X[Reg] = *(PULONG64)Address;
            if (Pointers && Reg >= 19)
                (&Pointers->X19)[Reg - 19] = (PULONG64)Address;
        }
        else
        {
            Context->V[Reg].Low = *(PULONG64)Address;
            if (Kind == VectorRegister)
                Context->V[Reg].High = *(PLONG64)(Address + 8);
            if (Pointers && Reg >= 8 && Reg <= 15)
                (&Pointers->D8)[Reg - 8] = (PULONG64)Address;
        }
    }

    if (Offset < 0)
        Context->Sp -= Offset;
    return TRUE;
}

static
BOOLEAN
RtlpUnwindPacked(
    PUNWIND_STATE State,
    PRUNTIME_FUNCTION Function,
    ULONG Offset,
    BOOLEAN Fragment)
{
    PCONTEXT Context = State->Context;
    BOOLEAN Chained = Function->CR >= 2;
    BOOLEAN SignedLr = Function->CR == 2;
    BOOLEAN SaveLr = Function->CR == 1;
    ULONG IntCount = Function->RegI + SaveLr;
    ULONG FpCount = Function->RegF ? Function->RegF + 1 : 0;
    ULONG SaveSize = ROUND_UP((IntCount + FpCount) * 8 + Function->H * 64, 16);
    ULONG LocalSize = Function->FrameSize * 16;
    ULONG Saves, Allocations, Prolog, Epilog, Executed, Index;
    REGISTER_KIND Kind;
    ULONG Count, Reg;
    LONG Displacement;

    if (Function->RegI > 10 || LocalSize < SaveSize + 16 * Chained)
        return FALSE;
    LocalSize -= SaveSize;

    /* Count instructions in execution order. The epilogue omits homing and mov fp,sp. */
    Saves = (IntCount + 1) / 2 + (FpCount + 1) / 2;
    Allocations = (LocalSize != 0 && (!Chained || LocalSize > 512)) + (LocalSize > 4080);
    Epilog = SignedLr + Saves + Allocations + Chained;
    Prolog = Epilog + 4 * Function->H + Chained;
    Executed = Prolog;

    if (!Fragment && Offset < Prolog)
        Executed = Offset;
    else if (!Fragment && Function->FunctionLength - Offset <= Epilog + 1)
    {
        Executed = Function->FunctionLength - Offset - 1;
        if (Executed > SignedLr + Saves)
            Executed += 4 * Function->H;
    }

    Index = Prolog;
    if (Chained)
    {
        if (--Index < Executed)
            Context->Sp = Context->Fp;
        if (--Index < Executed &&
            !RtlpRestoreRegisters(State, IntegerRegister, 29, 2, LocalSize <= 512 ? -(LONG)LocalSize : 0))
            return FALSE;
    }

    if (Allocations == 2 && --Index < Executed)
        Context->Sp += LocalSize - 4080;
    if (Allocations && --Index < Executed)
        Context->Sp += min(LocalSize, 4080);

    Index -= 4 * Function->H;
    if (!Saves && Function->H && Executed > Index)
        Context->Sp += SaveSize;

    /* The first save allocates the entire register and parameter area. */
    while (FpCount)
    {
        Count = (FpCount & 1) ? 1 : 2;
        FpCount -= Count;
        Displacement = (IntCount + FpCount) * 8;
        if (--Index < Executed &&
            !RtlpRestoreRegisters(
                State, DoubleRegister, 8 + FpCount, Count, Displacement ? Displacement : -(LONG)SaveSize))
            return FALSE;
    }

    while (IntCount)
    {
        Count = (IntCount & 1) ? 1 : 2;
        IntCount -= Count;
        Reg = 19 + IntCount;
        Kind = IntegerRegister;
        if (SaveLr)
        {
            if (Count == 1)
                Reg = 30;
            else
                Kind = LinkPair;
            SaveLr = FALSE;
        }
        if (--Index < Executed &&
            !RtlpRestoreRegisters(State, Kind, Reg, Count, IntCount ? (LONG)IntCount * 8 : -(LONG)SaveSize))
            return FALSE;
    }

    if (SignedLr && Executed)
        Context->Lr = RtlpStripPac(Context->Lr);
    return TRUE;
}

static
ULONG
RtlpCodeSize(UCHAR Op)
{
    if (Op < 0xc0)
        return 1;
    if (Op < 0xe0 || Op == 0xe2)
        return 2;
    if (Op == 0xe0)
        return 4;
    if (Op == 0xe7)
        return 3;
    if (Op >= 0xf8 && Op <= 0xfb)
        return Op - 0xf8 + 2;
    return 1;
}

static
ULONG
RtlpScopeLength(PUCHAR Code, PUCHAR End)
{
    ULONG Length = 0;

    while (Code < End && *Code != 0xe4 && *Code != 0xe5)
    {
        /* Custom frames are established outside the instruction stream. */
        if (*Code < 0xe8 || *Code > 0xec)
            Length++;
        Code += RtlpCodeSize(*Code);
    }
    return Length;
}

static
BOOLEAN
RtlpUnwindCustom(PUNWIND_STATE State, UCHAR Op)
{
    PCONTEXT Context = State->Context;
    PKNONVOLATILE_CONTEXT_POINTERS Pointers = State->Pointers;
    PCONTEXT Saved = (PCONTEXT)Context->Sp;
    PKTRAP_FRAME Trap = (PKTRAP_FRAME)Context->Sp;
    PKEXCEPTION_FRAME Exception;
    PARM64EC_NT_CONTEXT Ec = (PARM64EC_NT_CONTEXT)Context->Sp;
    PULONG64 Machine = (PULONG64)Context->Sp;
    ULONG Flags = Context->ContextFlags & ~CONTEXT_ARM64_UNWOUND_TO_CALL;
    ULONG i;

    switch (Op)
    {
        case 0xe8: /* trap_frame */
            if (!RtlpStackRange(State, Context->Sp, sizeof(*Trap)))
                return FALSE;
            RtlCopyMemory(Context->X, Trap->X, sizeof(Trap->X));
            Context->Fp = Trap->Fp;
            Context->Lr = Trap->Lr;
            Context->Sp = Trap->Sp;
            Context->Pc = Trap->Pc;
            Context->Cpsr = Trap->Spsr;
            if (Trap->ContextFromKFramesUnwound)
                Flags |= CONTEXT_ARM64_UNWOUND_TO_CALL;
            if (Pointers)
            {
                Pointers->Fp = &Trap->Fp;
                Pointers->Lr = &Trap->Lr;
            }
            if (Trap->VfpState)
            {
                /* The kernel saves the vector state in the paired exception frame. */
                Exception = CONTAINING_RECORD((PVOID)Trap->VfpState, KEXCEPTION_FRAME, V);
                if (!RtlpStackRange(State, (ULONG_PTR)Exception, sizeof(*Exception)))
                    return FALSE;
                RtlCopyMemory(&Context->X19, &Exception->X19, 10 * sizeof(ULONG64));
                RtlCopyMemory(Context->V, Exception->V, sizeof(Context->V));
                Context->Fpcr = Exception->Fpcr;
                Context->Fpsr = Exception->Fpsr;
                if (Pointers)
                {
                    for (i = 0; i < 10; i++)
                        (&Pointers->X19)[i] = &Exception->X19 + i;
                    for (i = 0; i < 8; i++)
                        (&Pointers->D8)[i] = &Exception->V[8 + i].Low;
                }
            }
            break;

        case 0xe9: /* machine_frame */
            if (!RtlpStackRange(State, Context->Sp, 2 * sizeof(*Machine)))
                return FALSE;
            Context->Sp = Machine[0];
            Context->Pc = Machine[1];
            break;

        case 0xea: /* context */
            if (!RtlpStackRange(State, Context->Sp, sizeof(*Saved)))
                return FALSE;
            *Context = *Saved;
            Flags |= Saved->ContextFlags & CONTEXT_ARM64_UNWOUND_TO_CALL;
            if (Pointers)
            {
                for (i = 0; i < 10; i++)
                    (&Pointers->X19)[i] = &Saved->X[19 + i];
                for (i = 0; i < 8; i++)
                    (&Pointers->D8)[i] = &Saved->V[8 + i].Low;
            }
            break;

        case 0xeb: /* ec_context */
            if (!RtlpStackRange(State, Context->Sp, sizeof(*Ec)))
                return FALSE;
            RtlZeroMemory(Context->X, sizeof(Context->X));
            RtlCopyMemory(&Context->X0, &Ec->X0, 2 * sizeof(ULONG64));
            RtlCopyMemory(&Context->X2, &Ec->X2, 4 * sizeof(ULONG64));
            Context->X6 = Ec->X6;
            Context->X7 = Ec->X7;
            Context->X8 = Ec->X8;
            Context->X9 = Ec->X9;
            Context->X10 = Ec->X10;
            Context->X11 = Ec->X11;
            Context->X12 = Ec->X12;
            Context->X15 = Ec->X15;
            Context->X16 =
                Ec->X16_0 | ((ULONG64)Ec->X16_1 << 16) | ((ULONG64)Ec->X16_2 << 32) | ((ULONG64)Ec->X16_3 << 48);
            Context->X17 =
                Ec->X17_0 | ((ULONG64)Ec->X17_1 << 16) | ((ULONG64)Ec->X17_2 << 32) | ((ULONG64)Ec->X17_3 << 48);
            RtlCopyMemory(&Context->X19, &Ec->X19, 4 * sizeof(ULONG64));
            Context->X25 = Ec->X25;
            Context->X26 = Ec->X26;
            Context->X27 = Ec->X27;
            Context->Fp = Ec->Fp;
            Context->Lr = Ec->Lr;
            Context->Pc = Ec->Pc;
            Context->Sp = Ec->Sp;
            RtlCopyMemory(Context->V, Ec->V, sizeof(Ec->V));
            if (Pointers)
                for (i = 0; i < 8; i++)
                    (&Pointers->D8)[i] = &Ec->V[8 + i].Low;
            Flags |= Ec->ContextFlags & CONTEXT_ARM64_UNWOUND_TO_CALL;
            break;

        case 0xec: /* clear_unwound_to_call */
            Context->Pc = Context->Lr;
            break;

        default:
            return FALSE;
    }

    Context->ContextFlags = Flags;
    State->ReturnToLr = FALSE;
    return TRUE;
}

static
BOOLEAN
RtlpUnwindCodes(
    PUNWIND_STATE State,
    PUCHAR Code,
    PUCHAR End,
    ULONG Skip)
{
    PCONTEXT Context = State->Context;
    ULONG Extra = 0;

    while (Code < End)
    {
        UCHAR Op = *Code;
        ULONG Size = RtlpCodeSize(Op);
        ULONG Value = 0, Reg, Count = 2;
        LONG Offset;
        REGISTER_KIND Kind = IntegerRegister;

        if (Size > End - Code)
            return FALSE;
        if (Size >= 2)
            Value = (Op << 8) | Code[1];
        Code += Size;
        if (Skip)
        {
            Skip--;
            continue;
        }

        if (Op < 0x20) /* alloc_s */
        {
            Context->Sp += Op * 16;
            continue;
        }
        else if (Op < 0x40) /* save_r19r20_x */
        {
            Reg = 19;
            Offset = -(Op & 31) * 8;
        }
        else if (Op < 0xc0) /* save_fplr, save_fplr_x */
        {
            Reg = 29;
            Offset = (Op < 0x80) ? (Op & 63) * 8 : -((Op & 63) + 1) * 8;
        }
        else if (Op < 0xc8) /* alloc_m */
        {
            Context->Sp += (Value & 0x7ff) * 16;
            continue;
        }
        else if (Op < 0xd4) /* save_regp, save_regp_x, save_reg */
        {
            Reg = 19 + ((Value >> 6) & 15);
            Offset = (Value & 63) * 8;
            if (Op >= 0xd0)
                Count = 1;
            else if (Op >= 0xcc)
                Offset = -Offset - 8;
        }
        else if (Op < 0xd6) /* save_reg_x */
        {
            Reg = 19 + ((Value >> 5) & 15);
            Offset = -((Value & 31) + 1) * 8;
            Count = 1;
        }
        else if (Op < 0xd8) /* save_lrpair */
        {
            Kind = LinkPair;
            Reg = 19 + ((Value >> 6) & 7) * 2;
            Offset = (Value & 63) * 8;
        }
        else if (Op < 0xde) /* save_fregp, save_fregp_x, save_freg */
        {
            Kind = DoubleRegister;
            Reg = 8 + ((Value >> 6) & 7);
            Offset = (Value & 63) * 8;
            if (Op >= 0xdc)
                Count = 1;
            else if (Op >= 0xda)
                Offset = -Offset - 8;
        }
        else if (Op == 0xde) /* save_freg_x */
        {
            Kind = DoubleRegister;
            Reg = 8 + ((Value >> 5) & 7);
            Offset = -((Value & 31) + 1) * 8;
            Count = 1;
        }
        else if (Op == 0xe7) /* save_any_reg */
        {
            Kind = Code[-1] >> 6;
            if ((Value & 0x80) || Kind > VectorRegister)
                return FALSE;
            Reg = Value & 31;
            Count = (Value & 0x40) ? 2 : 1;
            Offset = Code[-1] & 63;
            if (Value & 0x20)
                Offset = -(Offset + 1) * 16;
            else
                Offset *= (Count == 2 || Kind == VectorRegister) ? 16 : 8;
        }
        else
        {
            switch (Op)
            {
                case 0xe0: /* alloc_l */
                    Context->Sp += ((Code[-3] << 16) | (Code[-2] << 8) | Code[-1]) * 16;
                    break;
                case 0xe1: /* set_fp */
                    Context->Sp = Context->Fp;
                    break;
                case 0xe2: /* add_fp */
                    Context->Sp = Context->Fp - Code[-1] * 8;
                    break;
                case 0xe3: /* nop */
                case 0xe5: /* end_c: continue with the parent prologue */
                    break;
                case 0xe4: /* end */
                    return Extra == 0;
                case 0xe6: /* save_next */
                    Extra += 2;
                    break;
                case 0xfc: /* pac_sign_lr */
                    Context->Lr = RtlpStripPac(Context->Lr);
                    break;
                default:
                    if (!RtlpUnwindCustom(State, Op))
                        return FALSE;
            }
            continue;
        }

        if ((Extra && (Count != 2 || Kind == LinkPair)) ||
            !RtlpRestoreRegisters(State, Kind, Reg, Count + Extra, Offset))
            return FALSE;
        Extra = 0;
    }
    return FALSE;
}

static
BOOLEAN
RtlpUnwindFull(
    PUNWIND_STATE State,
    ULONG64 ImageBase,
    PULONG Data,
    ULONG Offset,
    BOOLEAN Fragment,
    PVOID *HandlerData,
    PEXCEPTION_ROUTINE *Handler)
{
    ULONG Header = *Data++;
    ULONG Length = Header & 0x3ffff;
    ULONG Epilogs = (Header >> 22) & 31;
    ULONG Words = Header >> 27;
    BOOLEAN Single = (Header >> 21) & 1;
    ULONG Start, Index, Count, i;
    PUCHAR Code, End;

    if (Header & (3 << 18))
        return FALSE;
    if (!Words && !Epilogs)
    {
        Epilogs = *Data & 0xffff;
        Words = (*Data++ >> 16) & 0xff;
    }

    Code = (PUCHAR)(Data + (Single ? 0 : Epilogs));
    End = Code + 4 * Words;
    if (!Fragment)
    {
        if (Offset < 4 * Words)
        {
            Count = RtlpScopeLength(Code, End);
            if (Offset < Count)
                return RtlpUnwindCodes(State, Code, End, Count - Offset);
        }

        if (Single)
        {
            if (Epilogs >= 4 * Words)
                return FALSE;
            Count = RtlpScopeLength(Code + Epilogs, End) + 1;
            if (Length - Offset <= Count)
                return RtlpUnwindCodes(State, Code + Epilogs, End, Count - (Length - Offset));
        }
        else
        {
            for (i = 0; i < Epilogs; i++)
            {
                Start = Data[i] & 0x3ffff;
                if (Start > Offset)
                    break;
                Index = Data[i] >> 22;
                if (Index >= 4 * Words)
                    return FALSE;
                if (Offset - Start <= RtlpScopeLength(Code + Index, End))
                    return RtlpUnwindCodes(State, Code + Index, End, Offset - Start);
            }
        }
    }

    if (!RtlpUnwindCodes(State, Code, End, 0))
        return FALSE;

    if (Header & (1 << 20))
    {
        *Handler = (PEXCEPTION_ROUTINE)(ImageBase + *(PULONG)End);
        *HandlerData = End + sizeof(ULONG);
    }
    return TRUE;
}

BOOLEAN
RtlpVirtualUnwind(
    ULONG64 ImageBase,
    ULONG64 ControlPc,
    PRUNTIME_FUNCTION Function,
    PCONTEXT Context,
    PVOID *HandlerData,
    PEXCEPTION_ROUTINE *Handler,
    PKNONVOLATILE_CONTEXT_POINTERS Pointers,
    ULONG64 LowLimit,
    ULONG64 HighLimit)
{
    UNWIND_STATE State = {Context, Pointers, LowLimit, HighLimit, TRUE};
    ULONG Offset;
    BOOLEAN Fragment = FALSE;

    if (!Function && ControlPc == Context->Lr)
        return FALSE;

    *Handler = NULL;
    *HandlerData = NULL;
    Context->ContextFlags |= CONTEXT_ARM64_UNWOUND_TO_CALL;

    if (Function)
    {
        Offset = (ControlPc - ImageBase - Function->BeginAddress) / 4;
        if (Function->Flag == 3)
        {
            /* Jump islands use the body of the parent function. */
            Function = (PRUNTIME_FUNCTION)(ImageBase + (Function->UnwindData & ~3u));
            if (Function->Flag == 3)
                return FALSE;
            Fragment = TRUE;
        }
        if (Function->Flag == 0)
        {
            if (!RtlpUnwindFull(
                    &State, ImageBase, (PULONG)(ImageBase + Function->UnwindData), Offset, Fragment, HandlerData,
                    Handler))
                return FALSE;
        }
        else if (!RtlpUnwindPacked(&State, Function, Offset, Fragment || Function->Flag == 2))
        {
            return FALSE;
        }
    }

    if (State.ReturnToLr)
        Context->Pc = Context->Lr;
    return TRUE;
}

PEXCEPTION_ROUTINE
NTAPI
RtlVirtualUnwind(
    _In_ ULONG HandlerType,
    _In_ ULONG64 ImageBase,
    _In_ ULONG64 ControlPc,
    _In_opt_ PRUNTIME_FUNCTION Function,
    _Inout_ PCONTEXT Context,
    _Out_ PVOID *HandlerData,
    _Out_ PULONG64 EstablisherFrame,
    _Inout_opt_ PKNONVOLATILE_CONTEXT_POINTERS Pointers)
{
    PEXCEPTION_ROUTINE Handler;

    if (!RtlpVirtualUnwind(ImageBase, ControlPc, Function, Context, HandlerData, &Handler, Pointers, 0, ULONG64_MAX))
    {
        Context->Pc = 0;
        return NULL;
    }
    *EstablisherFrame = Context->Sp;
    return HandlerType ? Handler : NULL;
}
