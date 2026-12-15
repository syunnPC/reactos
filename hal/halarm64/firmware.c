/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     EFI runtime services and PL031 real-time clock
 */

#include "hal.h"
#include <Uefi.h>

#define TAG_ENVIRONMENT 'vnEH'

static VIRTUAL_EFI_RUNTIME_SERVICES HalpRuntime;
static UCHAR HalpRuntimeLock;
static DECLSPEC_ALIGN(16) UCHAR HalpRuntimeStack[KERNEL_STACK_SIZE];
static PUCHAR HalpRtc;

/* ARC variable names belong to a private namespace, separate from EFI globals. */
static const GUID HalpArcVendor = {0xccbacbb2, 0x32b7, 0x4430, {0x92, 0xcc, 0x51, 0x99, 0xbb, 0x1c, 0x82, 0xd6}};

EFI_STATUS
HalpInvokeFirmware(
    ULONG_PTR Entry,
    PVOID Stack,
    ULONG_PTR Arg1,
    ULONG_PTR Arg2,
    ULONG_PTR Arg3,
    ULONG_PTR Arg4,
    ULONG_PTR Arg5);

VOID
HalpInitializeFirmware(PLOADER_PARAMETER_BLOCK LoaderBlock)
{
    if (LoaderBlock->u.Arm64.RuntimeServices)
        HalpRuntime = *LoaderBlock->u.Arm64.RuntimeServices;
}

BOOLEAN
HalpInitializeRtc(VOID)
{
    if (HalpPlatform.Rtc && !HalpRtc)
    {
        HalpRtc = HalpMapPhysical(HalpPlatform.Rtc, PAGE_SIZE, TRUE);
        if (!HalpRtc)
            return FALSE;
        HalpRegisterMemory(HalpPlatform.Rtc, PAGE_SIZE);
    }
    return TRUE;
}

static EFI_STATUS
HalpCallFirmware(ULONG_PTR Entry, ULONG_PTR Arg1, ULONG_PTR Arg2, ULONG_PTR Arg3, ULONG_PTR Arg4, ULONG_PTR Arg5)
{
    EFI_STATUS Status;
    ULONG64 Mask = HalpMaskInterrupts();

    while (__atomic_test_and_set(&HalpRuntimeLock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");

    Status = HalpInvokeFirmware(Entry, HalpRuntimeStack + sizeof(HalpRuntimeStack), Arg1, Arg2, Arg3, Arg4, Arg5);

    __atomic_clear(&HalpRuntimeLock, __ATOMIC_RELEASE);
    HalpRestoreInterrupts(Mask);
    return Status;
}

static ARC_STATUS
HalpVariableStatus(EFI_STATUS Status)
{
    switch (Status)
    {
        case EFI_SUCCESS:
            return ESUCCESS;
        case EFI_NOT_FOUND:
            return ENOENT;
        case EFI_INVALID_PARAMETER:
            return EINVAL;
        case EFI_BUFFER_TOO_SMALL:
            return E2BIG;
        case EFI_UNSUPPORTED:
            return ENODEV;
        case EFI_WRITE_PROTECTED:
            return EROFS;
        case EFI_OUT_OF_RESOURCES:
            return ENOSPC;
        case EFI_SECURITY_VIOLATION:
            return EACCES;
        default:
            return EIO;
    }
}

static ARC_STATUS
HalpVariable(PCH Name, PCH Value, SIZE_T Size, BOOLEAN Write)
{
    ULONG_PTR Entry = Write ? HalpRuntime.SetVariable : HalpRuntime.GetVariable;
    SIZE_T Length, NameSize;
    PWCHAR WideName;
    PCHAR Data;
    EFI_STATUS Status;
    ULONG Attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;

    if (!Entry)
        return ENODEV;
    if (!Name || !*Name || !Value || (!Write && !Size))
        return EINVAL;

    Length = strlen(Name) + 1;
    if (Length > MAXULONG / sizeof(WCHAR))
        return ENAMETOOLONG;

    /* Keep the firmware arguments resident while IRQs are masked. */
    NameSize = Length * sizeof(WCHAR);
    WideName = ExAllocatePoolWithTag(NonPagedPool, NameSize + Size, TAG_ENVIRONMENT);
    if (!WideName)
        return ENOMEM;
    Data = (PCHAR)WideName + NameSize;
    if (!NT_SUCCESS(RtlMultiByteToUnicodeN(WideName, NameSize, NULL, Name, Length)))
    {
        ExFreePoolWithTag(WideName, TAG_ENVIRONMENT);
        return EINVAL;
    }

    if (Write)
    {
        RtlCopyMemory(Data, Value, Size);
        Status =
            HalpCallFirmware(Entry, (ULONG_PTR)WideName, (ULONG_PTR)&HalpArcVendor, Attributes, Size, (ULONG_PTR)Data);
    }
    else
    {
        SIZE_T Returned = Size;
        Status = HalpCallFirmware(
            Entry, (ULONG_PTR)WideName, (ULONG_PTR)&HalpArcVendor, 0, (ULONG_PTR)&Returned, (ULONG_PTR)Data);
        if (Status == EFI_SUCCESS)
        {
            if (!Returned || Returned > Size || Data[Returned - 1] != ANSI_NULL)
                Status = EFI_DEVICE_ERROR;
            else
                RtlCopyMemory(Value, Data, Returned);
        }
    }
    ExFreePoolWithTag(WideName, TAG_ENVIRONMENT);
    return HalpVariableStatus(Status);
}

ARC_STATUS
NTAPI
HalGetEnvironmentVariable(PCH Name, USHORT Length, PCH Buffer)
{
    return HalpVariable(Name, Buffer, Length, FALSE);
}

ARC_STATUS
NTAPI
HalSetEnvironmentVariable(PCH Name, PCH Value)
{
    return HalpVariable(Name, Value, Value && *Value ? strlen(Value) + 1 : 0, TRUE);
}

BOOLEAN
NTAPI
HalQueryRealTimeClock(PTIME_FIELDS RtcTime)
{
    LARGE_INTEGER Time;
    EFI_TIME EfiTime;

    if (HalpRuntime.GetTime && HalpCallFirmware(HalpRuntime.GetTime, (ULONG_PTR)&EfiTime, 0, 0, 0, 0) == EFI_SUCCESS)
    {
        RtcTime->Year = EfiTime.Year;
        RtcTime->Month = EfiTime.Month;
        RtcTime->Day = EfiTime.Day;
        RtcTime->Hour = EfiTime.Hour;
        RtcTime->Minute = EfiTime.Minute;
        RtcTime->Second = EfiTime.Second;
        RtcTime->Milliseconds = EfiTime.Nanosecond / 1000000;
        if (!RtlTimeFieldsToTime(RtcTime, &Time))
            return FALSE;
    }
    else if (HalpRtc)
    {
        RtlSecondsSince1970ToTime(HalpRead32(HalpRtc, 0), &Time);
    }
    else
    {
        return FALSE;
    }
    RtlTimeToTimeFields(&Time, RtcTime);
    return TRUE;
}

BOOLEAN
NTAPI
HalSetRealTimeClock(PTIME_FIELDS RtcTime)
{
    LARGE_INTEGER Time;
    EFI_TIME EfiTime = {0};
    ULONG Seconds;

    if (!RtlTimeFieldsToTime(RtcTime, &Time))
        return FALSE;

    if (HalpRuntime.SetTime)
    {
        EfiTime.Year = RtcTime->Year;
        EfiTime.Month = RtcTime->Month;
        EfiTime.Day = RtcTime->Day;
        EfiTime.Hour = RtcTime->Hour;
        EfiTime.Minute = RtcTime->Minute;
        EfiTime.Second = RtcTime->Second;
        EfiTime.Nanosecond = RtcTime->Milliseconds * 1000000;
        EfiTime.TimeZone = EFI_UNSPECIFIED_TIMEZONE;
        if (HalpCallFirmware(HalpRuntime.SetTime, (ULONG_PTR)&EfiTime, 0, 0, 0, 0) == EFI_SUCCESS)
            return TRUE;
    }

    if (!HalpRtc || !RtlTimeToSecondsSince1970(&Time, &Seconds))
        return FALSE;
    HalpWrite32(HalpRtc, 8, Seconds);
    return TRUE;
}

VOID
HalpResetFirmware(FIRMWARE_REENTRY Action)
{
    if (HalpRuntime.ResetSystem)
    {
        EFI_RESET_TYPE Type = Action == HalPowerDownRoutine ? EfiResetShutdown : EfiResetCold;
        HalpCallFirmware(HalpRuntime.ResetSystem, Type, EFI_SUCCESS, 0, 0, 0);
    }
}
