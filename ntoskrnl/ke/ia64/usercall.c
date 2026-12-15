/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 user callouts and kernel stack migration
 */

#include <ntoskrnl.h>

extern ULONG MmLargeStackSize;

VOID
KiIa64SetUserDispatcher(
    _Inout_ PKTRAP_FRAME Trap,
    _In_ PPLABEL_DESCRIPTOR Dispatcher,
    _In_ PVOID Stack)
{
    PLABEL_DESCRIPTOR Entry = *Dispatcher;

    /* The interrupted register frame remains in the user's backing store. */
    Trap->RsBSP = KiIa64AdvanceBsp(Trap->RsBSP, Trap->StIFS & 0x7F);
    Trap->StIFS = 1ULL << 63;
    Trap->StIPSR &= ~IA64_PSR_RI;
    Trap->StIIP = Entry.EntryPoint;
    Trap->IntGp = Entry.GlobalPointer;
    Trap->IntSp = (ULONG_PTR)Stack - STACK_SCRATCH_AREA;
    Trap->IntNats &= ~0x7D002ULL;
    if (PsGetCurrentThread()->ElfDispatcher)
    {
        /* r13 holds Linux TLS outside NT dispatchers. */
        Trap->IntTeb = (ULONG_PTR)KeGetCurrentThread()->Teb;
        Trap->IntNats &= ~(1ULL << 13);
    }
}

NTSTATUS
NTAPI
KeRaiseUserException(_In_ NTSTATUS Code)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKTRAP_FRAME Trap = Thread->TrapFrame;
    PPLABEL_DESCRIPTOR Dispatcher = KeRaiseUserExceptionDispatcher;

    _SEH2_TRY
    {
        PLABEL_DESCRIPTOR Entry = *Dispatcher;

        Thread->Teb->ExceptionCode = Code;
        Trap->StIIP = Entry.EntryPoint;
        Trap->IntGp = Entry.GlobalPointer;
        Trap->StIPSR &= ~IA64_PSR_RI;
        Trap->IntNats &= ~2ULL;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;
    return Code;
}

NTSTATUS
NTAPI
KeUserModeCallback(
    _In_ ULONG Index,
    _In_ PVOID Argument,
    _In_ ULONG Length,
    _Out_ PVOID *Result,
    _Out_ PULONG ResultLength)
{
    PKTRAP_FRAME Trap = KeGetCurrentThread()->TrapFrame;
    PVOID Buffer = ALIGN_DOWN_POINTER_BY(Trap->IntSp - Length, STACK_ALIGN);
    ULONG64 Saved[3], Nats = Trap->IntNats;
    NTSTATUS Status;

    _SEH2_TRY
    {
        ProbeForWrite(Buffer, Length, STACK_ALIGN);
        RtlCopyMemory(Buffer, Argument, Length);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    RtlCopyMemory(Saved, &Trap->IntT5, sizeof(Saved));
    Trap->IntT5 = Index;
    Trap->IntT6 = (ULONG_PTR)Buffer;
    Trap->IntT7 = Length;
    Status = KiCallUserMode(Result, ResultLength);
    if (Status != STATUS_CALLBACK_POP_STACK)
    {
        RtlCopyMemory(&Trap->IntT5, Saved, sizeof(Saved));
        Trap->IntNats = Nats;
    }
    return Status;
}

static
VOID
KiIa64StartCallback(_In_ PKSWITCH_FRAME Stack, _In_ PVOID Argument)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKCALLOUT_FRAME Frame = Argument;

    Frame->Stack = Stack;
    Thread->CallbackStack = Frame;
    Thread->InitialStack = Stack;
    __asm__ __volatile__("mov ar.k3 = %0;; mov ar.k2 = %1;;"
                         :: "r" (Stack), "r" (Stack->BspStore) : "memory");
    KiExceptionExit(&Frame->Trap, &Frame->Exception);
}

NTSTATUS
NTAPI
KiCallUserMode(_Out_ PVOID *OutputBuffer, _Out_ PULONG OutputLength)
{
    PKTHREAD Thread = KeGetCurrentThread();
    KCALLOUT_FRAME Frame;
    ULONG_PTR Stack;
    NTSTATUS Status;

    __asm__ __volatile__("mov %0 = sp;;" : "=r" (Stack));
    Stack -= sizeof(KSWITCH_FRAME);
    if (Stack - KERNEL_STACK_SIZE < Thread->StackLimit)
    {
        Status = MmGrowKernelStack((PVOID)Stack);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Frame.OutputBuffer = OutputBuffer;
    Frame.OutputLength = OutputLength;
    Frame.CallbackStack = Thread->CallbackStack;
    Frame.InitialStack = Thread->InitialStack;
    Frame.TrapFrame = Thread->TrapFrame;
    Frame.Trap = *Thread->TrapFrame;
    Frame.Exception = *((PKEXCEPTION_FRAME)Thread->TrapFrame - 1);
    _SEH2_TRY
    {
        KiIa64SetUserDispatcher(&Frame.Trap, KeUserCallbackDispatcher, (PVOID)Frame.Trap.IntT6);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    _disable();
    Status = (NTSTATUS)KiIa64SaveStack(KiIa64StartCallback, &Frame);
    _enable();
    KiIa64FlushUserBatch();
    return Status;
}

NTSTATUS
NTAPI
NtCallbackReturn(
    _In_opt_ PVOID Result,
    _In_ ULONG ResultLength,
    _In_ NTSTATUS Status)
{
    PKTHREAD Thread = KeGetCurrentThread();
    PKCALLOUT_FRAME Frame = Thread->CallbackStack;
    PKTRAP_FRAME Trap;

    if (!Frame)
        return STATUS_NO_CALLBACK_ACTIVE;

    *Frame->OutputBuffer = Result;
    *Frame->OutputLength = ResultLength;
    Trap = Frame->TrapFrame;
    if (Status == STATUS_CALLBACK_POP_STACK)
    {
        ULONG_PTR Link = Trap->TrapFrame;

        *Trap = *Thread->TrapFrame;
        *((PKEXCEPTION_FRAME)Trap - 1) = *((PKEXCEPTION_FRAME)Thread->TrapFrame - 1);
        Trap->TrapFrame = Link;
        /* This break will never return through its own trap dispatcher. */
        KiIa64AdvanceBreak(Trap);
    }

    _disable();
    Thread->CallbackStack = Frame->CallbackStack;
    Thread->InitialStack = Frame->InitialStack;
    Thread->TrapFrame = Trap;
    __asm__ __volatile__("mov ar.k3 = %0;;" :: "r" (Frame->InitialStack) : "memory");
    KiIa64ResumeStack(Frame->Stack, Status);
}

typedef struct _KI_STACK_LIMITS
{
    PVOID Base;
    PVOID Limit;
} KI_STACK_LIMITS;

static
VOID
KiIa64MoveStack(_In_ PKSWITCH_FRAME Stack, _In_ PVOID Argument)
{
    KI_STACK_LIMITS *New = Argument;
    PKTHREAD Thread = KeGetCurrentThread();
    PVOID OldBase = Thread->StackBase;
    LONG_PTR Offset = (ULONG_PTR)New->Base - (ULONG_PTR)OldBase;
    PKSWITCH_FRAME Target = Add2Ptr(Stack, Offset);
    ULONG_PTR BStore = (ULONG_PTR)New->Base - MmLargeStackSize - KERNEL_LARGE_BSTORE_SIZE;
    SIZE_T Size = Stack->BspStore - Stack->KernelBStore;

    /* Both backing stores are page aligned, preserving the RNAT word positions. */
    RtlCopyMemory((PVOID)BStore, (PVOID)Stack->KernelBStore, Size);
    RtlCopyMemory(Target, Stack, (ULONG_PTR)OldBase - (ULONG_PTR)Stack);
    Target->KernelBStore = BStore;
    Target->BspStore = BStore + Size;
    Thread->StackBase = New->Base;
    Thread->StackLimit = (ULONG_PTR)New->Limit;
    Thread->InitialStack = Add2Ptr(Thread->InitialStack, Offset);
    Thread->LargeStack = TRUE;
    if (Thread->TrapFrame)
        Thread->TrapFrame = Add2Ptr(Thread->TrapFrame, Offset);

    __asm__ __volatile__("mov ar.k3 = %0;;" :: "r" (Thread->InitialStack) : "memory");
    KiIa64ResumeStack(Target, (ULONG_PTR)OldBase);
}

PVOID
NTAPI
KeSwitchKernelStack(_In_ PVOID StackBase, _In_ PVOID StackLimit)
{
    KI_STACK_LIMITS New = {StackBase, StackLimit};
    BOOLEAN Enable = KeDisableInterrupts();
    PVOID Old = (PVOID)KiIa64SaveStack(KiIa64MoveStack, &New);

    KeRestoreInterrupts(Enable);
    return Old;
}
