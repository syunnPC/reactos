/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Processor initialization, platform console and power control
 */

#include "hal.h"

HALP_PLATFORM HalpPlatform;
PUCHAR KdComPortInUse;
static CPPORT HalpSerial;
static KAFFINITY HalpProcessors;
static KAFFINITY HalpTimers;

BOOLEAN
NTAPI
HalArm64GetSerialPort(PUCHAR *Address, PULONG Clock, PULONG BaudRate)
{
    if (!HalpSerial.Address)
        return FALSE;

    *Address = HalpSerial.Address;
    *Clock = HalpPlatform.SerialClock;
    *BaudRate = HalpSerial.BaudRate;
    return TRUE;
}

VOID
NTAPI
HalDisplayString(PCSTR String)
{
    if (!HalpSerial.Address)
        return;

    while (*String)
    {
        if (*String == '\n')
            CpPutByte(&HalpSerial, '\r');
        CpPutByte(&HalpSerial, *String++);
    }
}

static VOID
HalpInitializeSerial(VOID)
{
    PUCHAR Address = HalpMapPhysical(HalpPlatform.Serial, PAGE_SIZE, TRUE);

    if (!Address)
        return;

    CpSetSerialPort(Address, HalpPlatform.SerialClock, HalpPlatform.BaudRate);
    if (NT_SUCCESS(CpInitialize(&HalpSerial, Address, HalpPlatform.BaudRate)))
        HalpRegisterMemory(HalpPlatform.Serial, PAGE_SIZE);
    else
        HalpUnmapPhysical(Address, PAGE_SIZE);
}

VOID
NTAPI
HalInitializeProcessor(ULONG ProcessorNumber, PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    if (!ProcessorNumber)
    {
        HalpInitializeFirmware(LoaderBlock);
        if (!HalpReadAcpi(LoaderBlock, &HalpPlatform))
        {
            RtlZeroMemory(&HalpPlatform, sizeof(HalpPlatform));
            if (!HalpReadDeviceTree(
                    LoaderBlock->u.Arm64.DeviceTree, LoaderBlock->u.Arm64.DeviceTreeSize, &HalpPlatform))
                KeBugCheck(HAL_INITIALIZATION_FAILED);
        }
        if (HalpPlatform.Serial)
            HalpInitializeSerial();
    }

    if (!HALP_READ_SYSREG(cntfrq_el0) || !HalpInitializeGic(ProcessorNumber))
        KeBugCheck(HAL_INITIALIZATION_FAILED);

    KeGetPcr()->HalReserved[2] = UlongToPtr(ProcessorNumber);
    HalpProcessors |= (KAFFINITY)1 << ProcessorNumber;
}

BOOLEAN
NTAPI
HalInitSystem(ULONG BootPhase, PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    ULONG Processor = PtrToUlong(KeGetPcr()->HalReserved[2]);
    KAFFINITY Bit = (KAFFINITY)1 << Processor;

    if (!(HalpProcessors & Bit) || BootPhase > 1)
        return FALSE;

    if (BootPhase == 0 && Processor == 0)
    {
        HalInitPnpDriver = HalpInitPnpDriver;
        HalpInitializeDma();
    }

    if (!(HalpTimers & Bit))
    {
        HalpStartClock(Processor);
        HalpTimers |= Bit;
    }

    if (BootPhase == 1 && Processor == 0 && (!HalpInitializeRtc() || !HalpInitializePci(LoaderBlock)))
        return FALSE;
    return (HALP_READ_SYSREG(cntv_ctl_el0) & 3) == 1;
}

BOOLEAN
NTAPI
HalAllProcessorsStarted(VOID)
{
    return HalpProcessors && HalpTimers == HalpProcessors;
}

VOID
NTAPI
HalProcessorIdle(VOID)
{
    __asm__ volatile("dsb sy; wfi; msr daifclr, #2" ::: "memory");
}

VOID
NTAPI
HalReturnToFirmware(FIRMWARE_REENTRY Action)
{
    ULONG Function;

    HalpMaskInterrupts();
    if (Action != HalHaltRoutine)
        HalpResetFirmware(Action);
    if (HalpPlatform.Psci && Action != HalHaltRoutine)
    {
        Function = Action == HalPowerDownRoutine ? 0x84000008 : 0x84000009;
        HalpPsciCall(Function, 0, 0, 0, HalpPlatform.Hvc);
    }
    for (;;)
        __asm__ volatile("wfi");
}

VOID
NTAPI
KeFlushWriteBuffer(VOID)
{
    __asm__ volatile("dsb sy" ::: "memory");
}
