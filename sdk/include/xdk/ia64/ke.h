$if (_WDMDDK_)
/** Kernel definitions for IA64 **/

$include(ia64/context.h)
$include(ldt.h)

#define PAGE_SIZE               0x2000
#define PAGE_SHIFT              13L

/* Interrupt request levels */
#define PASSIVE_LEVEL           0
#define LOW_LEVEL               0
#define APC_LEVEL               1
#define DISPATCH_LEVEL          2
#define CMC_LEVEL               3
#define DEVICE_LEVEL_BASE       4
#define PC_LEVEL                12
#define IPI_LEVEL               14
#define DRS_LEVEL               14
#define CLOCK_LEVEL             13
#define POWER_LEVEL             15
#define PROFILE_LEVEL           15
#define HIGH_LEVEL              15

#define VRN_MASK                0xE000000000000000ULL
#define UREGION_INDEX           0
#define KREGION_INDEX           7
#define UADDRESS_BASE           ((ULONGLONG)UREGION_INDEX << 61)
#define KADDRESS_BASE           ((ULONGLONG)KREGION_INDEX << 61)
#define KI_USER_SHARED_DATA     (KADDRESS_BASE + 0xFFFE0000)
#define SharedUserData          ((KUSER_SHARED_DATA * const)KI_USER_SHARED_DATA)
#define MM_LOWEST_SYSTEM_ADDRESS ((PVOID)(KADDRESS_BASE + 0xC0C00000))
extern NTKERNELAPI volatile KSYSTEM_TIME KeTickCount;

FORCEINLINE
VOID
DbgRaiseAssertionFailure(VOID)
{
    __asm__ __volatile__("break.i 0x10002c;;" ::: "memory");
}

#define YieldProcessor __yield
#define PAUSE_PROCESSOR YieldProcessor();
#define KE_MEMORY_BARRIER_REQUIRED
#define KeMemoryBarrier() __mf()

typedef struct _KFLOATING_SAVE
{
    ULONG64 Fpsr;
} KFLOATING_SAVE, *PKFLOATING_SAVE;

/* Trap and switch frames preserve the FP registers. Scope changes to the
 * floating-point environment to the caller's save/restore pair. */
_IRQL_requires_max_(DISPATCH_LEVEL)
_Kernel_float_saved_
_At_(*FloatSave, _Kernel_requires_resource_not_held_(FloatState) _Kernel_acquires_resource_(FloatState))
FORCEINLINE
NTSTATUS
KeSaveFloatingPointState(
    _Out_ PKFLOATING_SAVE FloatSave)
{
    __asm__ __volatile__("mov %0 = ar.fpsr;; mov ar.fpsr = %1;;"
                         : "=&r" (FloatSave->Fpsr)
                         : "r" (0x0009804C0270033FULL) : "memory");
    return STATUS_SUCCESS;
}

_Kernel_float_restored_
_At_(*FloatSave, _Kernel_requires_resource_held_(FloatState) _Kernel_releases_resource_(FloatState))
FORCEINLINE
NTSTATUS
KeRestoreFloatingPointState(
    _In_ PKFLOATING_SAVE FloatSave)
{
    __asm__ __volatile__("mov ar.fpsr = %0;;" :: "r" (FloatSave->Fpsr) : "memory");
    return STATUS_SUCCESS;
}

FORCEINLINE
VOID
KeFlushWriteBuffer(VOID)
{
    __mf();
}

NTKERNELAPI
VOID
NTAPI
KeFlushIoBuffers(
    _In_ PMDL Mdl,
    _In_ BOOLEAN ReadOperation,
    _In_ BOOLEAN DmaOperation);

NTKERNELAPI
KIRQL
NTAPI
KeGetCurrentIrql(VOID);

NTKERNELAPI
VOID
NTAPI
KeLowerIrql(_In_ KIRQL NewIrql);

NTKERNELAPI
VOID
NTAPI
KeRaiseIrql(_In_ KIRQL NewIrql, _Out_ PKIRQL OldIrql);

NTHALAPI
KIRQL
FASTCALL
KfRaiseIrql(_In_ KIRQL NewIrql);

NTHALAPI
VOID
FASTCALL
KfLowerIrql(_In_ KIRQL NewIrql);

FORCEINLINE
KIRQL
KeRaiseIrqlToDpcLevel(VOID)
{
    return KfRaiseIrql(DISPATCH_LEVEL);
}

FORCEINLINE
KIRQL
KeRaiseIrqlToSynchLevel(VOID)
{
#ifdef CONFIG_SMP
    return KfRaiseIrql(IPI_LEVEL - 2);
#else
    return KfRaiseIrql(DISPATCH_LEVEL);
#endif
}

NTKERNELAPI
VOID
NTAPI
KeQueryTickCount(_Out_ PLARGE_INTEGER CurrentCount);

NTSYSAPI
PKTHREAD
NTAPI
KeGetCurrentThread(VOID);

#define IA64_PCR_PROCESSOR_NUMBER 0x54

FORCEINLINE
ULONG
KeGetCurrentProcessorNumber(VOID)
{
    PUCHAR Pcr;
    __asm__ __volatile__("mov %0 = ar.k7" : "=r" (Pcr));
    return *(PULONG)(Pcr + IA64_PCR_PROCESSOR_NUMBER);
}

#if (NTDDI_VERSION >= NTDDI_WIN7)
FORCEINLINE
ULONG
KeGetCurrentProcessorIndex(VOID)
{
    return KeGetCurrentProcessorNumber();
}
#endif

$endif (_WDMDDK_)
$if (_NTDDK_)

/* The memory stack and the register backing store grow independently. */
#define KERNEL_STACK_SIZE          0x8000
#define KERNEL_LARGE_STACK_SIZE    0x1A000
#define KERNEL_LARGE_STACK_COMMIT  KERNEL_STACK_SIZE
#define KERNEL_BSTORE_SIZE         0x8000
#define KERNEL_LARGE_BSTORE_SIZE   0x10000
#define KERNEL_LARGE_BSTORE_COMMIT KERNEL_BSTORE_SIZE

$endif (_NTDDK_)
