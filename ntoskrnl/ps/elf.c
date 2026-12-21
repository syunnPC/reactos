/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Per-thread ELF system call dispatch and thread-local storage
 */

#include <ntoskrnl.h>

#if defined(_M_IX86) || defined(_M_AMD64) || defined(_M_ARM64) || defined(_M_IA64)

#ifdef _M_IX86
static NTSTATUS
PspSetElfTls(PETHREAD Thread, ELF_TLS_DESCRIPTOR *Tls)
{
    KGDTENTRY Entry = {0};
    KIRQL OldIrql;

    C_ASSERT(RTL_NUMBER_OF(Thread->ElfTls) == ELF_TLS_COUNT);
    if (Tls->Index - ELF_TLS_FIRST >= ELF_TLS_COUNT)
        return STATUS_INVALID_PARAMETER;

    /* Only present 32-bit user data segments or empty descriptors. */
    if (Tls->Base || Tls->Limit || (Tls->Flags != 0 && Tls->Flags != 0x28))
    {
        if ((Tls->Flags & ~0x5aUL) != 1)
            return STATUS_INVALID_PARAMETER;

        Entry.LimitLow = (USHORT)Tls->Limit;
        Entry.HighWord.Bits.LimitHi = Tls->Limit >> 16;
        Entry.BaseLow = (USHORT)Tls->Base;
        Entry.HighWord.Bits.BaseMid = Tls->Base >> 16;
        Entry.HighWord.Bits.BaseHi = Tls->Base >> 24;
        Entry.HighWord.Bits.Type = 0x11 | ((Tls->Flags & 2) << 1) | ((Tls->Flags & 8) ? 0 : 2);
        Entry.HighWord.Bits.Dpl = 3;
        Entry.HighWord.Bits.Pres = 1;
        Entry.HighWord.Bits.Default_Big = 1;
        Entry.HighWord.Bits.Granularity = !!(Tls->Flags & 16);
        Entry.HighWord.Bits.Sys = !!(Tls->Flags & 64);
    }

    OldIrql = KeRaiseIrqlToDpcLevel();
    Thread->ElfTls[Tls->Index - ELF_TLS_FIRST] = Entry;
    ((PKIPCR)KeGetPcr())->GDT[Tls->Index] = Entry;
    KeLowerIrql(OldIrql);
    return STATUS_SUCCESS;
}
#endif

NTSTATUS
PspSetElfThreadInformation(THREADINFOCLASS Class, PVOID Buffer, ULONG Length)
{
    PETHREAD Thread = PsGetCurrentThread();
    ELF_IMAGE_INFORMATION Image;
    NTSTATUS Status;
    PVOID Address = NULL;
#ifdef _M_IX86
    ELF_TLS_DESCRIPTOR Tls;
    ULONG Size = Class == ThreadElfTls ? sizeof(Tls) : sizeof(Address);
#elif defined(_M_AMD64)
    /* The two-word TLS form registers a user GS base and optionally
     * activates it on the final return from the Linux dispatcher. */
    BOOLEAN Gs = Class == ThreadElfTls && Length == 2 * sizeof(Address);
    ULONG Size = Gs ? Length : sizeof(Address);
    ULONG_PTR Activate = 0;
#else
    ULONG Size = sizeof(Address);
#endif

    if (Length != Size)
        return STATUS_INFO_LENGTH_MISMATCH;

    _SEH2_TRY
    {
        ProbeForRead(Buffer, Size, sizeof(ULONG));
#ifdef _M_IX86
        if (Class == ThreadElfTls)
            Tls = *(ELF_TLS_DESCRIPTOR *)Buffer;
        else
#endif
            Address = *(PVOID *)Buffer;
#ifdef _M_AMD64
        if (Gs)
            Activate = ((PULONG_PTR)Buffer)[1];
#endif
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if ((ULONG_PTR)Address >= MmUserProbeAddress)
        return STATUS_ACCESS_VIOLATION;
    if (Class == ThreadElfDispatcher)
    {
        if (!Address || Thread->ElfDispatcher)
            return STATUS_INVALID_PARAMETER;
        Status = MmGetElfImageInformation(PsGetCurrentProcess()->SectionObject, &Image);
        if (!NT_SUCCESS(Status))
            return Status;

        Thread->ElfDispatcher = Address;
        return STATUS_SUCCESS;
    }

    if (!Thread->ElfDispatcher)
        return STATUS_INVALID_DEVICE_STATE;
#ifdef _M_IX86
    return PspSetElfTls(Thread, &Tls);
#elif defined(_M_AMD64)
    if (Gs)
    {
        if (Activate > 1)
            return STATUS_INVALID_PARAMETER;
        Thread->ElfGsSet = TRUE;
        Thread->ElfGsBase = (ULONG_PTR)Address;
        Thread->ElfGsActive = (BOOLEAN)Activate;
        __writemsr(MSR_GS_SWAP, Activate ? Thread->ElfGsBase : (ULONG_PTR)Thread->Tcb.Teb);
        return STATUS_SUCCESS;
    }
    Thread->ElfFsBase = (ULONG_PTR)Address;
    __writemsr(MSR_FS_BASE, Thread->ElfFsBase);
    return STATUS_SUCCESS;
#else
    return STATUS_INVALID_INFO_CLASS;
#endif
}

BOOLEAN
PspDispatchElfCall(PKTRAP_FRAME Frame)
{
    PETHREAD Thread = PsGetCurrentThread();

#ifdef _M_AMD64
    /* Calls through the NT system DLL keep the native calling convention. */
    if (Frame->Rip - 2 - (ULONG_PTR)PspSystemDllBase < PspSystemDllSize)
        return FALSE;

    /* The native dispatcher and ntdll use GS for the TEB. */
    if (Thread->ElfGsActive)
    {
        Thread->ElfGsActive = FALSE;
        __writemsr(MSR_GS_SWAP, (ULONG_PTR)Thread->Tcb.Teb);
    }

    /* IRETQ leaves the SYSCALL return PC in RCX for the user dispatcher. */
    Frame->R10 = Frame->Rcx;
    Frame->Rcx = Frame->Rip;
    Frame->R11 = Frame->EFlags;
    Frame->PreviousIrql = PASSIVE_LEVEL;
    Frame->SegCs = KGDT64_R3_CODE | RPL_MASK;
    Frame->SegSs = KGDT64_R3_DATA | RPL_MASK;
    Frame->EFlags = (Frame->EFlags & EFLAGS_USER_SANITIZE) | EFLAGS_INTERRUPT_MASK;
    Frame->Rip = (ULONG_PTR)Thread->ElfDispatcher;
    /* Leave room for the System V red zone, including during APC delivery. */
    Frame->Rsp = Frame->Rsp >= 128 && Frame->Rsp < MmUserProbeAddress ? Frame->Rsp - 128 : 0;
#elif defined(_M_ARM64)
    if (Frame->Pc - sizeof(ULONG) - (ULONG_PTR)PspSystemDllBase < PspSystemDllSize)
        return FALSE;

    /* NtContinue restores the Linux register set, including the original X18. */
    if (KiArm64PushUserContext((PKEXCEPTION_FRAME)Frame - 1, Frame))
    {
        Frame->X0 = Frame->Sp;
        Frame->Pc = (ULONG_PTR)Thread->ElfDispatcher;
    }
#elif defined(_M_IA64)
    CONTEXT Context = {0};
    PCONTEXT UserContext;
    ULONG_PTR Pc;

    /* NT and Linux both issue break.i 0x100000. */
    if (Frame->StIIP - (ULONG_PTR)PspSystemDllBase < PspSystemDllSize)
        return FALSE;

    Context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT;
    KiGetTrapContext(Frame, &Context);
    Pc = KeGetContextPc(&Context);
    KeSetContextPc(&Context, (Pc & 3) == 2 ? Context.StIIP + 16 : Pc + 1);
    UserContext = ALIGN_DOWN_POINTER_BY(Frame->IntSp - sizeof(Context), STACK_ALIGN);
    _SEH2_TRY
    {
        ProbeForRead(Thread->ElfDispatcher, sizeof(PLABEL_DESCRIPTOR), sizeof(ULONG_PTR));
        ProbeForWrite(UserContext, sizeof(Context), STACK_ALIGN);
        *UserContext = Context;
        KiIa64SetUserDispatcher(Frame, Thread->ElfDispatcher, UserContext);
        Frame->IntT5 = (ULONG_PTR)UserContext;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Frame->IntV0 = 14; /* EFAULT */
        Frame->IntT3 = -1;
        Frame->IntNats &= ~((1ULL << 8) | (1ULL << 10));
    }
    _SEH2_END;
#else
    PULONG_PTR Stack = (PULONG_PTR)Frame->HardwareEsp - 1;

    if (!Thread->ElfDispatcher)
        return FALSE;
    _SEH2_TRY
    {
        ProbeForRead((PVOID)Frame->Eip, 2, 1);
        if (*(UNALIGNED USHORT *)Frame->Eip != 0x80cd)
            _SEH2_YIELD(return FALSE);
        ProbeForWrite(Stack, sizeof(*Stack), 1);
        *Stack = Frame->Eip + 2;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;

    Frame->HardwareEsp = (ULONG_PTR)Stack;
    Frame->Eip = (ULONG_PTR)Thread->ElfDispatcher;
#endif
    return TRUE;
}
#endif
