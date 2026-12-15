#ifndef _IA64_KETYPES_H
#define _IA64_KETYPES_H

/* Nonvolatile registers saved on exception dispatch. */
typedef struct DECLSPEC_ALIGN(16) _KEXCEPTION_FRAME
{
    ULONGLONG ApEC, ApLC, IntNats;
    ULONGLONG IntS0, IntS1, IntS2, IntS3;
    ULONGLONG BrS0, BrS1, BrS2, BrS3, BrS4;
    FLOAT128 FltS0, FltS1, FltS2, FltS3, FltS4;
    FLOAT128 FltS5, FltS6, FltS7, FltS8, FltS9;
    FLOAT128 FltS10, FltS11, FltS12, FltS13, FltS14;
    FLOAT128 FltS15, FltS16, FltS17, FltS18, FltS19;
} KEXCEPTION_FRAME, *PKEXCEPTION_FRAME;

#define KTRAP_FRAME_ARGUMENTS (8 * 8)

typedef struct DECLSPEC_ALIGN(16) _KTRAP_FRAME
{
    /* Caller scratch area and stack arguments for system services. */
    ULONGLONG Reserved[(STACK_SCRATCH_AREA + KTRAP_FRAME_ARGUMENTS) / sizeof(ULONGLONG)];
    FLOAT128 FltT0, FltT1, FltT2, FltT3, FltT4;
    FLOAT128 FltT5, FltT6, FltT7, FltT8, FltT9;
    ULONGLONG IntGp, IntT0, IntT1;
    ULONGLONG ApUNAT, ApCCV, SegCSD, Preds;
    ULONGLONG IntV0, IntT2, IntT3, IntT4, IntSp, IntTeb, IntT5, IntT6;
    ULONGLONG IntT7, IntT8, IntT9, IntT10, IntT11, IntT12, IntT13, IntT14;
    ULONGLONG IntT15, IntT16, IntT17, IntT18, IntT19, IntT20, IntT21, IntT22;
    ULONGLONG IntNats;
    ULONGLONG BrRp, BrT0, BrT1;
    ULONGLONG RsRSC, RsBSP, RsBSPSTORE, RsRNAT, RsPFS;
    ULONGLONG StIPSR, StIIP, StIFS, StFPSR;
    ULONGLONG StISR, StIFA, StIIPA, StIIM, StIHA;
    ULONG OldIrql;
    ULONG PreviousMode;
    ULONGLONG TrapFrame;
    UCHAR ExceptionRecord[ALIGN_UP_BY(sizeof(EXCEPTION_RECORD), STACK_ALIGN)];
    ULONGLONG NewBSP;
    ULONGLONG EOFMarker;
    ULONGLONG SegSSD;
} KTRAP_FRAME, *PKTRAP_FRAME;

#ifndef NTOS_MODE_USER

#define IA64_EFI_RUNTIME_BASE 0x6000000000000000ULL
#define KSEG0_BASE            0xE000000100000000ULL
#define PTE_BASE              0xE000080000000000ULL

#ifndef CONFIG_SMP
#define SYNCH_LEVEL             DISPATCH_LEVEL
#else
#define SYNCH_LEVEL             (IPI_LEVEL - 2)
#endif

//
// IPI Types
//
#define IPI_APC                 1
#define IPI_DPC                 2
#define IPI_FREEZE              4
#define IPI_PACKET_READY        6
#define IPI_SYNCH_REQUEST       16

//
// Flags for KPRCB::IpiFrozen
//
#define IPI_FROZEN_STATE_RUNNING 0
#define IPI_FROZEN_STATE_FROZEN 2
#define IPI_FROZEN_STATE_THAW 3
#define IPI_FROZEN_STATE_OWNER 4
#define IPI_FROZEN_STATE_TARGET_FREEZE 5
#define IPI_FROZEN_FLAG_ACTIVE 0x20

//
// PRCB Flags
//
#define PRCB_MAJOR_VERSION      1
#define PRCB_MINOR_VERSION      1
#define PRCB_BUILD_DEBUG        1
#define PRCB_BUILD_UNIPROCESSOR 2

#define PCR_MAJOR_VERSION           1
#define PCR_MINOR_VERSION           1
#define NUMBER_POOL_LOOKASIDE_LISTS 32

typedef struct _KSPECIAL_REGISTERS
{
    ULONG64 Dcr;
    ULONG64 Iva;
    ULONG64 Pta;
    ULONG64 Tpr;
    ULONG64 Itv;
    ULONG64 Itm;
    ULONG64 Rr[8];
    ULONG64 Kr[8];
} KSPECIAL_REGISTERS, *PKSPECIAL_REGISTERS;

typedef struct _KPROCESSOR_STATE
{
    KSPECIAL_REGISTERS SpecialRegisters;
    CONTEXT ContextFrame;
} KPROCESSOR_STATE, *PKPROCESSOR_STATE;

typedef struct _KPRCB
{
    UCHAR LegacyNumber;
    UCHAR IdleHalt;
    struct _KTHREAD *CurrentThread;
    struct _KTHREAD *NextThread;
    struct _KTHREAD *IdleThread;
    UCHAR NestingLevel;
    UCHAR ClockOwner;
    union
    {
        UCHAR PendingTickFlags;
        struct
        {
            UCHAR PendingTick : 1;
            UCHAR PendingBackupTick : 1;
        };
    };
    UCHAR IdleState;
    ULONG Number;
    UINT64 PrcbLock;
    KAFFINITY SetMember;
    KPROCESSOR_STATE ProcessorState;
    CHAR CpuType;
    CHAR CpuID;
    USHORT CpuStep;
    ULONG MHz;
    ULONG64 CycleCounterFrequency;
    UINT64 HalReserved[8];
    USHORT MinorVersion;
    USHORT MajorVersion;
    UCHAR BuildType;
    UCHAR CpuVendor;
    UCHAR CoresPerPhysicalProcessor;
    UCHAR LogicalProcessorsPerCore;
    PVOID AcpiReserved;
    PVOID PanicStackBase;
    PVOID IsrStack;
    KSPIN_LOCK_QUEUE LockQueue[LockQueueMaximumLock];
    PP_LOOKASIDE_LIST PPLookasideList[16];
    PP_LOOKASIDE_LIST PPNPagedLookasideList[NUMBER_POOL_LOOKASIDE_LISTS];
    PP_LOOKASIDE_LIST PPPagedLookasideList[NUMBER_POOL_LOOKASIDE_LISTS];
    UINT64 PacketBarrier;
    SINGLE_LIST_ENTRY DeferredReadyListHead;
    LONG MmPageFaultCount;
    LONG MmCopyOnWriteCount;
    LONG MmTransitionCount;
    LONG MmCacheTransitionCount;
    LONG MmDemandZeroCount;
    LONG MmPageReadCount;
    LONG MmPageReadIoCount;
    LONG MmCacheReadCount;
    LONG MmCacheIoCount;
    LONG MmDirtyPagesWriteCount;
    LONG MmDirtyWriteIoCount;
    LONG MmMappedPagesWriteCount;
    LONG MmMappedWriteIoCount;
    LONG LookasideIrpFloat;
    ULONG KeSystemCalls;
    LONG IoReadOperationCount;
    LONG IoWriteOperationCount;
    LONG IoOtherOperationCount;
    LARGE_INTEGER IoReadTransferCount;
    LARGE_INTEGER IoWriteTransferCount;
    LARGE_INTEGER IoOtherTransferCount;
    ULONG KeContextSwitches;
    volatile ULONG IpiFrozen;
    volatile KAFFINITY TargetSet;
    volatile ULONG64 RequestSummary;
    struct _KPRCB *volatile SignalDone;
    PVOID CurrentPacket[3];
    PKIPI_WORKER WorkerRoutine;
    KDPC_DATA DpcData[2];
    PVOID DpcStack;
    PVOID SavedSp;
    LONG MaximumDpcQueueDepth;
    ULONG DpcRequestRate;
    ULONG MinimumDpcRate;
    UCHAR DpcInterruptRequested;
    UCHAR DpcThreadRequested;
    UCHAR DpcRoutineActive;
    UCHAR DpcThreadActive;
    UINT64 TimerHand;
    UINT64 TimerRequest;
    LONG TickOffset;
    LONG MasterOffset;
    ULONG DpcLastCount;
    UCHAR ThreadDpcEnable;
    UCHAR QuantumEnd;
    UCHAR IdleSchedule;
    LONG DpcSetEventRequest;
    PVOID DpcThread;
    KEVENT DpcEvent;
    KDPC CallDpc;
    LIST_ENTRY WaitListHead;
    ULONG ReadySummary;
    ULONG QueueIndex;
    LIST_ENTRY DispatcherReadyListHead[32];
    ULONG InterruptCount;
    ULONG KernelTime;
    ULONG UserTime;
    ULONG DpcTime;
    ULONG InterruptTime;
    ULONG AdjustDpcThreshold;
    UCHAR SkipTick;
    UCHAR DebuggerSavedIRQL;
    UCHAR PollSlot;
    struct _KNODE *ParentNode;
    KAFFINITY MultiThreadProcessorSet;
    struct _KPRCB *MultiThreadSetMaster;
    ULONG DebugDpcTime;
    ULONG PageColor;
    ULONG NodeColor;
    ULONG NodeShiftedColor;
    ULONG SecondaryColorMask;
    ULONG CcFastReadNoWait;
    ULONG CcFastReadWait;
    ULONG CcFastReadNotPossible;
    ULONG CcCopyReadNoWait;
    ULONG CcCopyReadWait;
    ULONG CcCopyReadNoWaitMiss;
    ULONG KeAlignmentFixupCount;
    ULONG KeDcacheFlushCount;
    ULONG KeExceptionDispatchCount;
    ULONG KeFirstLevelTbFills;
    ULONG KeFloatingEmulationCount;
    ULONG KeIcacheFlushCount;
    ULONG KeSecondLevelTbFills;
    LONG Sleeping;
    UCHAR VendorString[17];
    ULONG FeatureBits;
    ULONG MaxBreakpoints;
    ULONG MaxWatchpoints;
    LARGE_INTEGER UpdateSignature;
    PROCESSOR_POWER_STATE PowerState;
    CACHE_DESCRIPTOR Cache[5];
    ULONG CacheCount;
    UINT64 StartCycles;
    UINT64 CycleTime;
    ULONG FeatureBitsHigh;
    struct _KINTERRUPT *InterruptObject[256];
    UINT64 BootCycles;
} KPRCB;

typedef struct _KIPCR
{
    struct _KIPCR *Self;
    USHORT MajorVersion;
    USHORT MinorVersion;
    KIRQL CurrentIrql;
    ULONG SecondLevelCacheSize;
    ULONG SecondLevelCacheAssociativity;
    ULONG StallScaleFactor;
    PKSPIN_LOCK_QUEUE LockArray;
    KPRCB Prcb;
    PVOID KdVersionBlock;
} KIPCR, *PKIPCR, KPCR, *PKPCR;

FORCEINLINE
PKPCR
KeGetPcr(VOID)
{
    PKPCR Pcr;
    __asm__ __volatile__("mov %0 = ar.k7" : "=r" (Pcr));
    return Pcr;
}

FORCEINLINE
PKPRCB
KeGetCurrentPrcb(VOID)
{
    return &KeGetPcr()->Prcb;
}

C_ASSERT(FIELD_OFFSET(KPCR, Prcb.Number) == IA64_PCR_PROCESSOR_NUMBER);

#define _KeIsExecutingDpc() (KeGetCurrentPrcb()->DpcRoutineActive != 0)

#endif /* !NTOS_MODE_USER */

#endif /* _IA64_KETYPES_H */
