/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Platform and interrupt interfaces
 */

#pragma once

#include <ntdef.h>
#undef NTSYSAPI
#define NTSYSAPI __declspec(dllimport)
#include <ntifs.h>
#include <arc/arc.h>
#include <ndk/halfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/iofuncs.h>
#include <cportlib/cportlib.h>

#define HALP_READ_SYSREG(Name) \
    __extension__ ({ ULONG64 Value; __asm__ volatile("mrs %0, " #Name : "=r"(Value)); Value; })
#define HALP_WRITE_SYSREG(Name, Value) \
    __asm__ volatile("msr " #Name ", %0" :: "r"((ULONG64)(Value)) : "memory")

typedef struct _HALP_PLATFORM
{
    ULONG64 Distributor;
    ULONG64 CpuInterface;
    struct
    {
        ULONG64 Base;
        ULONG64 Size;
    } Regions[MAXIMUM_PROCESSORS];
    ULONG RegionCount;
    struct
    {
        ULONG64 Affinity;
        ULONG64 Redistributor;
    } Cpus[MAXIMUM_PROCESSORS - 1];
    ULONG CpuCount;
    ULONG64 BootRedistributor;
    ULONG64 RedistributorStride;
    ULONG64 Serial;
    ULONG64 Rtc;
    ULONG SerialClock;
    ULONG BaudRate;
    ULONG TimerId;
    ULONG ProfileId;
    BOOLEAN TimerEdge;
    BOOLEAN ProfileEdge;
    BOOLEAN Psci;
    BOOLEAN Hvc;
} HALP_PLATFORM, *PHALP_PLATFORM;

extern HALP_PLATFORM HalpPlatform;

FORCEINLINE
ULONG64
HalpAffinity(VOID)
{
    return HALP_READ_SYSREG(mpidr_el1) & 0xFF00FFFFFFULL;
}

FORCEINLINE
ULONG
HalpRead32(PUCHAR Address, ULONG Offset)
{
    return *(volatile ULONG *)(Address + Offset);
}

FORCEINLINE
VOID
HalpWrite32(PUCHAR Address, ULONG Offset, ULONG Value)
{
    *(volatile ULONG *)(Address + Offset) = Value;
}

FORCEINLINE
ULONG64
HalpMaskInterrupts(VOID)
{
    ULONG64 Mask;
    __asm__ volatile("mrs %0, daif; msr daifset, #3" : "=r"(Mask) :: "memory");
    return Mask;
}

FORCEINLINE
VOID
HalpRestoreInterrupts(ULONG64 Mask)
{
    HALP_WRITE_SYSREG(daif, Mask);
}

NTSYSAPI VOID FASTCALL
KeUpdateSystemTime(PKTRAP_FRAME TrapFrame, ULONG Increment, KIRQL Irql);
NTSYSAPI VOID NTAPI
KeUpdateRunTime(PKTRAP_FRAME TrapFrame, KIRQL Irql);

PVOID
HalpMapPhysical(
    ULONG64 Address,
    SIZE_T Bytes,
    BOOLEAN Device);

VOID
HalpUnmapPhysical(
    PVOID Base,
    SIZE_T Bytes);

BOOLEAN
HalpReadAcpi(
    PLOADER_PARAMETER_BLOCK LoaderBlock,
    PHALP_PLATFORM Platform);

BOOLEAN
HalpReadDeviceTree(
    PVOID Base,
    ULONG Size,
    PHALP_PLATFORM Platform);

BOOLEAN
HalpInitializeGic(
    ULONG Processor);

VOID
HalpSetPriority(
    KIRQL Irql);

VOID
HalpClockInterrupt(
    PKTRAP_FRAME TrapFrame,
    KIRQL OldIrql);

VOID
HalpProfileInterrupt(
    PKTRAP_FRAME TrapFrame);

VOID
HalpStartClock(
    ULONG Processor);

VOID
HalpEnableTimer(VOID);

VOID
HalpInitializeFirmware(
    PLOADER_PARAMETER_BLOCK LoaderBlock);

BOOLEAN
HalpInitializeRtc(VOID);

VOID
HalpResetFirmware(
    FIRMWARE_REENTRY Action);

LONG
HalpPsciCall(
    ULONG Function,
    ULONG64 Target,
    ULONG64 Entry,
    ULONG64 Context,
    BOOLEAN Hvc);

VOID
HalpRegisterMemory(
    ULONG64 Address,
    ULONG Size);

VOID
HalpInitializeDma(VOID);

BOOLEAN
HalpRegisterDmaRange(
    INTERFACE_TYPE Type,
    ULONG FirstBus,
    ULONG LastBus,
    ULONG64 SystemBase,
    ULONG64 DeviceBase,
    ULONG64 Size);
BOOLEAN
HalpInitializePci(
    PLOADER_PARAMETER_BLOCK LoaderBlock);

NTSTATUS
NTAPI
HalpInitPnpDriver(VOID);

typedef struct _HALP_PCI_CONFIG
{
    volatile PCI_COMMON_HEADER *Registers;
    ULONG64 Mask;
} HALP_PCI_CONFIG, *PHALP_PCI_CONFIG;

struct _HALP_PCI_BUS;
BOOLEAN
HalpPciReadFirmware(
    PLOADER_PARAMETER_BLOCK LoaderBlock);

volatile PCI_COMMON_HEADER *
HalpPciMap(struct _HALP_PCI_BUS *Bus, ULONG Slot);
VOID
HalpPciUnmap(
    volatile PCI_COMMON_HEADER *Config);

BOOLEAN
HalpPciConfigure(
    struct _HALP_PCI_BUS *Root);
