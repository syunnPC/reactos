/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Processor, interrupt and firmware interfaces
 */

#pragma once

#include <ntifs.h>
#include <arc/arc.h>
#include <ndk/halfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/iofuncs.h>

#define HALP_READ_REG(Name) \
    __extension__ ({ ULONG64 Value; __asm__ volatile("mov %0 = " #Name ";;" : "=r"(Value) :: "memory"); Value; })
#define HALP_WRITE_REG(Name, Value) \
    __asm__ volatile("mov " #Name " = %0;; srlz.d;;" :: "r"((ULONG64)(Value)) : "memory")

#define PSR_I (1ULL << 14)
#define PSR_DT (1ULL << 17)
#define HALP_VECTOR(Irql) ((ULONG)(Irql) << 4)
#define HALP_TIMER_VECTOR HALP_VECTOR(CLOCK_LEVEL)
#define HALP_IPI_VECTOR HALP_VECTOR(IPI_LEVEL)
#define HALP_MASKED (1UL << 16)

#define PAL_CACHE_FLUSH 1
#define PAL_CACHE_INFO 2
#define PAL_CACHE_SUMMARY 4
#define PAL_PTCE_INFO 6
#define PAL_FREQ_RATIOS 14
#define PAL_HALT_LIGHT 29
#define PAL_CACHE_TYPE_INSTRUCTION_DATA 3
#define PAL_CACHE_FLUSH_INVALIDATE 1
#define SAL_SET_VECTORS 0x01000000
#define SAL_VECTOR_OS_BOOT_RENDEZ 2
#define SAL_PCI_CONFIG_READ 0x01000010
#define SAL_PCI_CONFIG_WRITE 0x01000011
#define SAL_FREQ_BASE 0x01000012

typedef struct _HALP_RESULT
{
    LONG64 Status;
    ULONG64 Value;
    ULONG64 Value2;
    ULONG64 Value3;
} HALP_RESULT;

typedef struct _HALP_PROCESSOR_DATA
{
    ULONG64 Frequency;
    ULONG64 Deadline;
    ULONG64 ProfileDeadline;
    ULONG Fraction;
    ULONG Increment;
    ULONG Pending;
    ULONG64 PurgeBase;
    ULONG OuterCount;
    ULONG InnerCount;
    ULONG OuterStride;
    ULONG InnerStride;
} HALP_PROCESSOR_DATA, *PHALP_PROCESSOR_DATA;

extern ULONG64 HalpPalEntry;
extern ULONG64 HalpIoBase;
extern ULONG64 HalpInterruptBlock;
extern ULONG HalpProcessorCount;
extern ULONG HalpWakeVector;
extern ULONG HalpLocalId[MAXIMUM_PROCESSORS];

FORCEINLINE
PHALP_PROCESSOR_DATA
HalpProcessorData(VOID)
{
    C_ASSERT(sizeof(HALP_PROCESSOR_DATA) <= sizeof(KeGetCurrentPrcb()->HalReserved));
    return (PHALP_PROCESSOR_DATA)KeGetCurrentPrcb()->HalReserved;
}

FORCEINLINE
ULONG64
HalpMaskInterrupts(VOID)
{
    ULONG64 Psr;
    __asm__ volatile("mov %0 = psr;; rsm psr.i;; srlz.d;;" : "=r"(Psr) :: "memory");
    return Psr;
}

FORCEINLINE
VOID
HalpRestoreInterrupts(ULONG64 Psr)
{
    if (Psr & PSR_I)
        __asm__ volatile("ssm psr.i;; srlz.d;;" ::: "memory");
}

FORCEINLINE
PVOID
HalpMmio(ULONG64 Address)
{
    /* Physical accesses use the uncached alias. RR5 supplies UC after translation. */
    return (PVOID)(Address | ((HALP_READ_REG(psr) & PSR_DT) ? 0xA000000000000000ULL : 0x8000000000000000ULL));
}

FORCEINLINE
ULONG64
HalpAcquireLock(PKSPIN_LOCK Lock)
{
    ULONG64 Psr = HalpMaskInterrupts();

    while (__atomic_exchange_n(Lock, 1, __ATOMIC_ACQUIRE))
        YieldProcessor();
    return Psr;
}

FORCEINLINE
VOID
HalpReleaseLock(PKSPIN_LOCK Lock, ULONG64 Psr)
{
    __atomic_store_n(Lock, 0, __ATOMIC_RELEASE);
    HalpRestoreInterrupts(Psr);
}

VOID
FASTCALL
KeUpdateSystemTime(
    PKTRAP_FRAME TrapFrame,
    ULONG Increment,
    KIRQL Irql);

VOID
NTAPI
KeUpdateRunTime(
    PKTRAP_FRAME TrapFrame,
    KIRQL Irql);

KIRQL
FASTCALL
KfRaiseIrql(
    KIRQL NewIrql);

VOID
FASTCALL
KfLowerIrql(
    KIRQL NewIrql);

VOID
NTAPI
HalpDispatchInterrupt(
    ULONG Vector,
    PKTRAP_FRAME TrapFrame);

VOID
NTAPI
HalpFlushEntireTb(VOID);

BOOLEAN
NTAPI
HalpIa64FlushCaches(VOID);

HALP_RESULT
HalpCallPal(
    ULONG64 Entry,
    ULONG64 Function,
    ULONG64 Arg1,
    ULONG64 Arg2);

HALP_RESULT
HalpCallSal(
    ULONG64 Function,
    ULONG64 Arg1,
    ULONG64 Arg2,
    ULONG64 Arg3,
    ULONG64 Arg4);

BOOLEAN
HalpInitializeFirmware(
    PIA64_LOADER_BLOCK Loader);

VOID
HalpInitializeDma(VOID);

BOOLEAN
HalpInitializePci(
    PIA64_LOADER_BLOCK Loader);

BOOLEAN
HalpReadAcpi(
    PVOID Root,
    PVOID Hcdp);

VOID
HalpSetSerialPort(
    ULONG64 Address,
    BOOLEAN PortIo,
    ULONG Stride,
    ULONG Clock,
    ULONG BaudRate);

BOOLEAN
HalpAddIoSapic(
    UCHAR Id,
    ULONG64 Address,
    ULONG Gsi);

VOID
HalpOverrideIrq(
    UCHAR Irq,
    ULONG Gsi,
    USHORT Flags);

VOID
HalpSetIrql(
    KIRQL Irql);

VOID
HalpSendInterrupt(
    ULONG Processor,
    ULONG Vector);

BOOLEAN
HalpInitializeCounter(VOID);

VOID
HalpStartClock(VOID);

VOID
HalpClockInterrupt(
    PKTRAP_FRAME TrapFrame,
    KIRQL OldIrql);

BOOLEAN
HalpChecksum(
    PVOID Buffer,
    ULONG Length);

FORCEINLINE
PVOID
HalpPhysicalMemory(PVOID Address)
{
    if (Address && !((ULONG_PTR)Address & VRN_MASK) && (HALP_READ_REG(psr) & PSR_DT))
        return (PVOID)((ULONG_PTR)Address | 0xC000000000000000ULL);
    return Address;
}

typedef struct _HALP_PCI_CONFIG
{
    ULONG Bus;
    ULONG Slot;
    ULONG64 Mask;
} HALP_PCI_CONFIG, *PHALP_PCI_CONFIG;

extern ULONG64 HalpPciDsdt;
NTSTATUS
NTAPI
HalpInitPnpDriver(VOID);
