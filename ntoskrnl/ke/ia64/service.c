/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 native service arguments
 */

#include <ntoskrnl.h>

ULONG_PTR
KiIa64InvokeService(PPLABEL_DESCRIPTOR Routine, PULONG_PTR Arguments, ULONG Count);

VOID
KiIa64FlushUserBatch(VOID)
{
    ULONG BatchCount;

    _SEH2_TRY
    {
        BatchCount = KeGetCurrentThread()->Teb->GdiBatchCount;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return);
    }
    _SEH2_END;

    if (BatchCount)
        KeGdiFlushUserBatch();
}

ULONG_PTR
KiIa64SystemService(_Inout_ PKTRAP_FRAME Trap)
{
    PKSERVICE_TABLE_DESCRIPTOR Table = KeGetCurrentThread()->ServiceTable;
    ULONG Service = (ULONG)Trap->IntT6;
    ULONG Index = Service >> TABLE_OFFSET_BITS;
    ULONG_PTR Arguments[MAXUCHAR / sizeof(ULONG_PTR)] = {0};
    ULONG Count, RegisterCount, Slot;
    PULONG_PTR Source;

    KeGetCurrentPrcb()->KeSystemCalls++;
    if (Index >= NUMBER_SERVICE_TABLES)
        return STATUS_INVALID_SYSTEM_SERVICE;
    if (Index == WIN32K_SERVICE_INDEX && !PsGetWin32Session())
        return STATUS_ACCESS_DENIED;
    Table += Index;
    Service &= SERVICE_NUMBER_MASK;
    if (Service >= Table->Limit || !Table->Base[Service])
        return STATUS_INVALID_SYSTEM_SERVICE;

    if (Index == WIN32K_SERVICE_INDEX && KiUserTrap(Trap))
        KiIa64FlushUserBatch();

    Count = Table->Number[Service] / sizeof(ULONG_PTR);
    RegisterCount = min(Count, 8);
    if (RegisterCount > (Trap->StIFS & 0x7F))
        return STATUS_INVALID_PARAMETER;

    _SEH2_TRY
    {
        for (Slot = 0; Slot < RegisterCount; Slot++)
        {
            Source = (PULONG_PTR)KiIa64AdvanceBsp(Trap->RsBSP, Slot);
            if (KiUserTrap(Trap))
                ProbeForRead(Source, sizeof(*Source), sizeof(*Source));
            Arguments[Slot] = *Source;
        }
        if (Count > 8)
        {
            ULONG Bytes = (Count - 8) * sizeof(ULONG_PTR);
            Source = (PULONG_PTR)(Trap->IntSp + STACK_SCRATCH_AREA);
            if (KiUserTrap(Trap))
                ProbeForRead(Source, Bytes, sizeof(*Source));
            RtlCopyMemory(&Arguments[8], Source, Bytes);
        }
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    return KiIa64InvokeService((PPLABEL_DESCRIPTOR)Table->Base[Service], Arguments, Count);
}
