/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux signal frames and exception translation
 */

#define _NTSYSTEM_
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "signals.h"
#include <ndk/kefuncs.h>

extern VOID __cdecl LxRestorer(VOID);

#if defined(_M_AMD64)
#define SP(C) ((C)->Rsp)
#define PC(C) ((C)->Rip)
#elif defined(_M_IX86)
#define SP(C) ((C)->Esp)
#define PC(C) ((C)->Eip)
#elif defined(_M_ARM64)
#define SP(C) ((C)->Sp)
#define PC(C) ((C)->Pc)
#else
#define SP(C) ((C)->IntSp)
#define PC(C) ((C)->StIIP)
#endif

#include <pshpack4.h>
typedef struct
{
#ifdef _M_IA64
    ULONG_PTR Flags, Nat;
    LX_STACK Stack;
    ULONG_PTR Ip, Cfm, Um, Rsc, Bsp, Rnat, Ccv, Unat, Fpsr, Pfs, Lc, Pr;
    ULONG_PTR Br[8], Gr[32], Pad;
    UCHAR Fr[128][16];
    ULONG_PTR Reserved[16];
    ULONGLONG Mask;
#else
    ULONG_PTR Flags, Link;
    LX_STACK Stack;
#ifdef _M_ARM64
    ULONGLONG Mask, Reserved[15], Pad, Fault, X[31], Sp, Pc, Pstate, Align;
    ULONG Magic, Length, Fpsr, Fpcr;
    UCHAR V[32][16], Tail[3568];
#else
    ULONG_PTR Gpr[LX_X86_NR(22, 32)];
    ULONGLONG Mask;
#endif
#endif
} LX_UCONTEXT;

typedef struct
{
#ifdef _M_IX86
    ULONG_PTR Return, Signal, PInfo, PContext;
    LX_SIGINFO Info;
    LX_UCONTEXT User;
#elif defined(_M_AMD64)
    ULONG_PTR Return;
    LX_UCONTEXT User;
    LX_SIGINFO Info;
#else
    LX_SIGINFO Info;
    LX_UCONTEXT User;
#endif
    UCHAR Saved[sizeof(CONTEXT) + 15];
} LX_FRAME;
#include <poppack.h>

ULONG_PTR
LxSignalSp(PULONG_PTR Args)
{
#ifdef _M_AMD64
    return (ULONG_PTR)(Args + 15) + 128;
#elif defined(_M_IX86)
    return (ULONG_PTR)(Args + 10);
#else
    return SP((PCONTEXT)Args[8]);
#endif
}

BOOLEAN
LxGuestContext(PCONTEXT Context)
{
    PLIST_ENTRY Head = &NtCurrentPeb()->Ldr->InLoadOrderModuleList, Link;
    for (Link = Head->Flink; Link != Head; Link = Link->Flink)
    {
        PLDR_DATA_TABLE_ENTRY Module = CONTAINING_RECORD(Link, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (Module->DllBase != NtCurrentPeb()->ImageBaseAddress &&
            PC(Context) - (ULONG_PTR)Module->DllBase < Module->SizeOfImage)
            return FALSE;
    }
    return TRUE;
}

VOID
LxSignalContext(PCONTEXT Context, PULONG_PTR Args, LONG_PTR Result, BOOLEAN Restart)
{
#ifdef LX_X86_NR
    RtlZeroMemory(Context, sizeof(*Context));
    RtlCaptureContext(Context);
    SP(Context) = LxSignalSp(Args);
    PC(Context) = Args[9] - (Restart ? 2 : 0);
    Context->EFlags = Args[8];
#ifdef _M_AMD64
    Context->P5Home = (ULONG_PTR)NtCurrentTeb();
    Context->P6Home = ~Context->P5Home;
    Context->Rax = Restart ? Args[0] : Result;
    Context->Rdi = Args[1];
    Context->Rsi = Args[2];
    Context->Rdx = Args[3];
    Context->R10 = Args[4];
    Context->R8 = Args[5];
    Context->R9 = Args[6];
    Context->Rbp = Args[7];
    Context->Rcx = Args[9];
    Context->Rbx = Args[10];
    Context->R11 = Args[8];
    RtlCopyMemory(&Context->R12, Args + 11, 4 * sizeof(ULONG_PTR));
    RtlCopyMemory(&Context->FltSave, (PUCHAR)ALIGN_DOWN_POINTER_BY(Args, 16) - 512, 512);
    Context->MxCsr = Context->FltSave.MxCsr;
    Context->ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
#else
    Context->Eax = Restart ? Args[0] : Result;
    Context->Ebx = Args[1];
    Context->Ecx = Args[2];
    Context->Edx = Args[3];
    Context->Esi = Args[4];
    Context->Edi = Args[5];
    Context->Ebp = Args[6];
    Context->SegGs = Args[7] & 0xffff;
    RtlCopyMemory(Context->ExtendedRegisters, (PUCHAR)ALIGN_DOWN_POINTER_BY(Args, 16) - 512, 512);
    Context->ContextFlags = CONTEXT_FULL | CONTEXT_EXTENDED_REGISTERS;
#endif
#else
    *Context = *(PCONTEXT)Args[8];
#ifdef _M_ARM64
    if (Restart)
        Context->Pc -= 4;
    else
        Context->X0 = Result;
#else
    if (Restart)
    {
        ULONG Slot = (Context->StIPSR >> 41) & 3;
        if (!Slot)
            Context->StIIP -= 16;
        Context->StIPSR = (Context->StIPSR & ~(3ULL << 41)) | ((ULONGLONG)(Slot ? Slot - 1 : 2) << 41);
    }
    else
    {
        Context->IntT3 = Result < 0 ? -1 : 0;
        Context->IntV0 = Result < 0 ? -Result : Result;
    }
#endif
#endif
}

static VOID
SyncContext(LX_UCONTEXT *User, PCONTEXT C, BOOLEAN Restore)
{
#define SYNC(Field, Register) do { if (Restore) C->Register = User->Field; else User->Field = C->Register; } while (0)
#define BLOCK(Field, Register, Size) do { if (Restore) RtlCopyMemory(&C->Register, &User->Field, Size); \
    else RtlCopyMemory(&User->Field, &C->Register, Size); } while (0)
#ifdef _M_AMD64
    BLOCK(Gpr[0], R8, 8 * sizeof(ULONG_PTR));
    SYNC(Gpr[8], Rdi);
    SYNC(Gpr[9], Rsi);
    SYNC(Gpr[10], Rbp);
    SYNC(Gpr[11], Rbx);
    SYNC(Gpr[12], Rdx);
    SYNC(Gpr[13], Rax);
    SYNC(Gpr[14], Rcx);
    SYNC(Gpr[15], Rsp);
    SYNC(Gpr[16], Rip);
    SYNC(Gpr[17], EFlags);
    if (!Restore)
    {
        User->Gpr[18] = C->SegCs | ((ULONG_PTR)C->SegSs << 48);
        User->Gpr[23] = (ULONG_PTR)&C->FltSave;
    }
#elif defined(_M_IX86)
    SYNC(Gpr[0], SegGs);
    SYNC(Gpr[1], SegFs);
    SYNC(Gpr[2], SegEs);
    SYNC(Gpr[3], SegDs);
    SYNC(Gpr[4], Edi);
    SYNC(Gpr[5], Esi);
    SYNC(Gpr[6], Ebp);
    SYNC(Gpr[7], Esp);
    SYNC(Gpr[8], Ebx);
    SYNC(Gpr[9], Edx);
    SYNC(Gpr[10], Ecx);
    SYNC(Gpr[11], Eax);
    SYNC(Gpr[14], Eip);
    SYNC(Gpr[15], SegCs);
    SYNC(Gpr[16], EFlags);
    SYNC(Gpr[18], SegSs);
    if (!Restore)
    {
        User->Gpr[17] = C->Esp;
        User->Gpr[19] = (ULONG_PTR)&C->FloatSave;
    }
#elif defined(_M_ARM64)
    BLOCK(X, X, sizeof(User->X));
    SYNC(Sp, Sp);
    SYNC(Pc, Pc);
    SYNC(Pstate, Cpsr);
    SYNC(Fpsr, Fpsr);
    SYNC(Fpcr, Fpcr);
    BLOCK(V, V, sizeof(User->V));
    User->Magic = 0x46508001;
    User->Length = 528;
#else
    SYNC(Nat, IntNats);
    SYNC(Cfm, StIFS);
    SYNC(Rsc, RsRSC);
    SYNC(Bsp, RsBSP);
    SYNC(Rnat, RsRNAT);
    SYNC(Ccv, ApCCV);
    SYNC(Unat, ApUNAT);
    SYNC(Fpsr, StFPSR);
    SYNC(Pfs, RsPFS);
    SYNC(Lc, ApLC);
    SYNC(Pr, Preds);
    BLOCK(Br, BrRp, sizeof(User->Br));
    BLOCK(Gr[1], IntGp, 31 * sizeof(ULONG_PTR));
    BLOCK(Fr[2], FltS0, 126 * 16);
    if (Restore)
    {
        C->StIIP = User->Ip & ~15ULL;
        C->StIPSR = (C->StIPSR & ~(3ULL << 41)) | ((User->Ip & 3) << 41);
    }
    else
        User->Ip = C->StIIP | ((C->StIPSR >> 41) & 3);
#endif
#undef BLOCK
#undef SYNC
}

#ifdef _M_IX86
/* NtContinue clears the user GS selector. Restore Linux TLS after IRET. */
static VOID
RestoreGs(PCONTEXT Context)
{
    extern VOID __cdecl LxRestoreGs(VOID);
    PULONG Words = (PULONG)Context->Esp - 2;
    if (Context->SegGs && LxAccessible(Words, 8, TRUE))
    {
        Words[0] = Context->SegGs;
        Words[1] = Context->Eip;
        Context->Esp = (ULONG_PTR)Words;
        Context->Eip = (ULONG_PTR)LxRestoreGs;
    }
}
#endif

BOOLEAN
LxBuildFrame(LX_SIGNAL_THREAD *Thread, PCONTEXT Context, LX_ACTION *Action, LX_SIGINFO *Info)
{
    LX_FRAME *Frame;
    ULONG_PTR Top = SP(Context), Restorer = (ULONG_PTR)LxRestorer;
    BOOLEAN OnStack = Top - Thread->Stack.Base < Thread->Stack.Size;
    PCONTEXT Saved;

    if ((Action->Flags & 0x08000000) && Thread->Stack.Size && !OnStack)
        Top = Thread->Stack.Base + Thread->Stack.Size;
    else
    {
        /* Synchronous dispatch and exception handling use the interrupted stack. */
        if ((ULONG_PTR)&Frame < Top && Top - (ULONG_PTR)&Frame < 1024 * 1024)
            Top = (ULONG_PTR)&Frame - 4096;
        Top -= 128;
    }
    Top = ALIGN_DOWN_BY(Top - sizeof(*Frame), 16);
#ifdef LX_X86_NR
    Top -= sizeof(ULONG_PTR);
#endif
    Frame = (LX_FRAME *)Top;
    if (!LxAccessible(Frame, sizeof(*Frame), TRUE))
        return FALSE;
    RtlZeroMemory(Frame, sizeof(*Frame));
    Saved = ALIGN_UP_POINTER_BY(Frame->Saved, 16);
    *Saved = *Context;
    Frame->Info = *Info;
    Frame->User.Stack = Thread->Stack;
    Frame->User.Stack.Flags = Thread->Stack.Size ? OnStack : 2;
    Frame->User.Mask = Thread->Restore ? Thread->RestoreMask : Thread->Mask;
    Thread->Restore = FALSE;
    SyncContext(&Frame->User, Saved, FALSE);
    if (Action->Flags & 0x80000000)
        RtlZeroMemory(&LxActions[Info->Signal], sizeof(*Action));
    Thread->Mask |= Action->Mask;
    if (!(Action->Flags & 0x40000000))
        Thread->Mask |= LX_BIT(Info->Signal);
#ifndef _M_IA64
    if ((Action->Flags & 0x04000000) && Action->Restorer)
        Restorer = Action->Restorer;
    PC(Context) = Action->Handler;
    SP(Context) = Top;
#endif
#ifdef _M_AMD64
    Frame->Return = Restorer;
    Context->Rdi = Info->Signal;
    Context->Rsi = (ULONG_PTR)&Frame->Info;
    Context->Rdx = (ULONG_PTR)&Frame->User;
    Context->Rax = 0;
    Context->EFlags &= ~0x500;
#elif defined(_M_IX86)
    Frame->Return = Action->Flags & 4 ? Restorer : (ULONG_PTR)LxRestorer;
    Frame->Signal = Context->Eax = Info->Signal;
    Frame->PInfo = Context->Edx = (ULONG_PTR)&Frame->Info;
    Frame->PContext = Context->Ecx = (ULONG_PTR)&Frame->User;
    Context->EFlags &= ~0x500;
    RestoreGs(Context);
#elif defined(_M_ARM64)
    Context->X0 = Info->Signal;
    Context->X1 = (ULONG_PTR)&Frame->Info;
    Context->X2 = (ULONG_PTR)&Frame->User;
    Context->Lr = Restorer;
#else
    Context->IntSp = Top - STACK_SCRATCH_AREA;
    Context->StIIP = *(PULONG_PTR)Restorer;
    Context->BrT0 = *(PULONG_PTR)Action->Handler;
    Context->IntGp = ((PULONG_PTR)Action->Handler)[1];
    Context->IntT5 = Info->Signal;
    Context->IntT6 = (ULONG_PTR)&Frame->Info;
    Context->IntT7 = (ULONG_PTR)&Frame->User;
    Context->IntNats &= ~0x1c002ULL;
    Context->StIPSR &= ~(3ULL << 41);
    Context->RsBSP = (ULONG_PTR)LxIa64Register(Context->RsBSP, Context->StIFS & 127);
    Context->StIFS = 1ULL << 63;
#endif
    return TRUE;
}

LONG
LxReturnSignal(PULONG_PTR Args)
{
    ULONG_PTR Address = LxSignalSp(Args);
    LX_FRAME *Frame;
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();
    CONTEXT Context;
#ifdef LX_X86_NR
    Address -= sizeof(ULONG_PTR);
#elif defined(_M_IA64)
    Address += STACK_SCRATCH_AREA;
#endif
    Frame = (LX_FRAME *)Address;
    if (!LxAccessible(Frame, sizeof(*Frame), FALSE))
        return -14;
    Context = *(PCONTEXT)ALIGN_UP_POINTER_BY(Frame->Saved, 16);
    SyncContext(&Frame->User, &Context, TRUE);
    Thread->Mask = Frame->User.Mask & ~LX_UNBLOCKABLE;
    Thread->Stack = Frame->User.Stack;
#ifdef _M_IX86
    RestoreGs(&Context);
#elif defined(_M_AMD64)
    /* Asynchronous signals can originate from NtGetContextThread. */
    Context.P5Home = (ULONG_PTR)NtCurrentTeb();
    Context.P6Home = ~Context.P5Home;
#endif
    Thread->Busy = 0;
    return LxError(NtContinue(&Context, FALSE));
}

LONG NTAPI
LxException(PEXCEPTION_POINTERS Exception)
{
    PEXCEPTION_RECORD Record = Exception->ExceptionRecord;
    PCONTEXT Context = Exception->ContextRecord;
    LX_SIGINFO Info = {0};
    LX_ACTION Action;
    LX_SIGNAL_THREAD *Thread = LxCurrentSignals();

    if (!Thread || Thread->Busy || !LxGuestContext(Context))
        return EXCEPTION_CONTINUE_SEARCH;
    Info.Address = (ULONG_PTR)Record->ExceptionAddress;
    Info.Code = 1;
    switch (Record->ExceptionCode)
    {
        case STATUS_ACCESS_VIOLATION:
            Info.Signal = 11;
            Info.Address = Record->ExceptionInformation[1];
            break;
        case STATUS_INTEGER_DIVIDE_BY_ZERO:
        case STATUS_FLOAT_DIVIDE_BY_ZERO:
            Info.Signal = 8;
            break;
        case STATUS_ILLEGAL_INSTRUCTION:
        case STATUS_PRIVILEGED_INSTRUCTION:
            Info.Signal = 4;
            break;
        case STATUS_BREAKPOINT:
        case STATUS_SINGLE_STEP:
            Info.Signal = 5;
            break;
        case STATUS_DATATYPE_MISALIGNMENT:
        case STATUS_IN_PAGE_ERROR:
            Info.Signal = 7;
            break;
        default:
            return EXCEPTION_CONTINUE_SEARCH;
    }
    Action = LxActions[Info.Signal];
    if (Action.Handler <= 1 || (Thread->Mask & LX_BIT(Info.Signal)) ||
        !LxBuildFrame(Thread, Context, &Action, &Info))
        LxSignalExit(Info.Signal);
    return EXCEPTION_CONTINUE_EXECUTION;
}
