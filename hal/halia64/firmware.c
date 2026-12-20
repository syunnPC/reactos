/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     EFI configuration tables, SAL and runtime services
 */

#include "hal.h"
#include <Uefi.h>
#include <Acpi.h>

typedef HALP_RESULT (*PHALP_SAL_ENTRY)(ULONG64, ULONG64, ULONG64, ULONG64, ULONG64, ULONG64, ULONG64, ULONG64);

typedef struct _HALP_SAL_TABLE
{
    ULONG Signature;
    ULONG Length;
    USHORT Revision;
    USHORT Count;
    UCHAR Checksum;
    UCHAR Reserved[83];
} HALP_SAL_TABLE, *PHALP_SAL_TABLE;

typedef struct _HALP_SAL_ENTRY
{
    UCHAR Type;
    UCHAR Reserved[7];
    ULONG64 Pal;
    PLABEL_DESCRIPTOR Sal;
    UCHAR Reserved2[16];
} HALP_SAL_ENTRY, *PHALP_SAL_DESCRIPTOR;

static const EFI_GUID HalpAcpiGuid = EFI_ACPI_20_TABLE_GUID;
static const EFI_GUID HalpAcpiLegacyGuid = ACPI_10_TABLE_GUID;
static const EFI_GUID HalpSalGuid = {0xeb9d2d32, 0x2d88, 0x11d3, {0x9a, 0x16, 0, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};
static const EFI_GUID HalpHcdpGuid = {0xf951938d, 0x620b, 0x42ef, {0x82, 0x79, 0xa8, 0x4b, 0x79, 0x61, 0x78, 0x98}};
static EFI_GUID HalpArcGuid = {0xccbacbb2, 0x32b7, 0x4430, {0x92, 0xcc, 0x51, 0x99, 0xbb, 0x1c, 0x82, 0xd6}};

ULONG64 HalpPalEntry;
ULONG HalpWakeVector;
static PLABEL_DESCRIPTOR HalpSalDescriptor;
static EFI_RUNTIME_SERVICES *HalpRuntime;
static KSPIN_LOCK HalpFirmwareLock;

BOOLEAN
HalpChecksum(PVOID Buffer, ULONG Length)
{
    PUCHAR Byte = Buffer;
    UCHAR Sum = 0;

    while (Length--)
        Sum += *Byte++;
    return Sum == 0;
}

static PVOID
HalpFindTable(EFI_SYSTEM_TABLE *System, const EFI_GUID *Guid)
{
    EFI_CONFIGURATION_TABLE *Table = HalpPhysicalMemory(System->ConfigurationTable);
    SIZE_T Index;

    for (Index = 0; Index < System->NumberOfTableEntries; Index++)
    {
        if (RtlCompareMemory(&Table[Index].VendorGuid, Guid, sizeof(*Guid)) == sizeof(*Guid))
            return HalpPhysicalMemory(Table[Index].VendorTable);
    }
    return NULL;
}

static BOOLEAN
HalpReadSal(PHALP_SAL_TABLE Table)
{
    static const UCHAR Sizes[] = {48, 32, 16, 32, 16, 16};
    PHALP_SAL_DESCRIPTOR Entry;
    PUCHAR Cursor, End;
    ULONG Index, Type;
    ULONG64 Vector;

    /* The entry point descriptor must be first in the SAL system table. */
    if (!Table || Table->Signature != '_TSS' || !Table->Count || Table->Length < sizeof(*Table) + sizeof(*Entry) ||
        !HalpChecksum(Table, Table->Length))
        return FALSE;

    Entry = (PHALP_SAL_DESCRIPTOR)(Table + 1);
    if (Entry->Type != 0 || !Entry->Pal || !Entry->Sal.EntryPoint)
        return FALSE;

    Cursor = (PUCHAR)(Entry + 1);
    End = (PUCHAR)Table + Table->Length;
    for (Index = 1; Index < Table->Count && Cursor < End; Index++)
    {
        Type = Cursor[0];
        if (Type >= RTL_NUMBER_OF(Sizes) || End - Cursor < Sizes[Type])
            break;
        if (Type == 5 && Cursor[1] == 0) /* AP wake-up by external interrupt */
        {
            RtlCopyMemory(&Vector, Cursor + 8, sizeof(Vector));
            if (Vector >= 0x10 && Vector <= 0xFF)
                HalpWakeVector = (ULONG)Vector;
            break;
        }
        Cursor += Sizes[Type];
    }

    HalpPalEntry = Entry->Pal;
    HalpSalDescriptor = Entry->Sal;
    if (HALP_READ_REG(psr) & PSR_DT)
    {
        /* SAL advertises physical addresses even after SetVirtualAddressMap. */
        HalpPalEntry |= IA64_EFI_RUNTIME_BASE;
        HalpSalDescriptor.EntryPoint |= IA64_EFI_RUNTIME_BASE;
        HalpSalDescriptor.GlobalPointer |= IA64_EFI_RUNTIME_BASE;
    }
    return TRUE;
}

HALP_RESULT
HalpCallSal(ULONG64 Function, ULONG64 Arg1, ULONG64 Arg2, ULONG64 Arg3, ULONG64 Arg4)
{
    /* Force an indirect branch through the SAL code and GP descriptor. */
    PHALP_SAL_ENTRY volatile Entry = (PHALP_SAL_ENTRY)&HalpSalDescriptor;
    ULONG64 Psr = HalpAcquireLock(&HalpFirmwareLock);
    HALP_RESULT Result = Entry(Function, Arg1, Arg2, Arg3, Arg4, 0, 0, 0);

    HalpReleaseLock(&HalpFirmwareLock, Psr);
    return Result;
}

BOOLEAN
HalpInitializeFirmware(PIA64_LOADER_BLOCK Loader)
{
    EFI_SYSTEM_TABLE *System = HalpPhysicalMemory(Loader->SystemTable);
    EFI_MEMORY_DESCRIPTOR *Descriptor;
    SIZE_T Offset;
    PVOID Root;

    if (!System || System->Hdr.Signature != EFI_SYSTEM_TABLE_SIGNATURE || !Loader->MemoryMap ||
        Loader->DescriptorSize < sizeof(*Descriptor) || Loader->MemoryMapSize % Loader->DescriptorSize)
        return FALSE;

    for (Offset = 0; Offset < Loader->MemoryMapSize; Offset += Loader->DescriptorSize)
    {
        Descriptor = (EFI_MEMORY_DESCRIPTOR *)((PUCHAR)Loader->MemoryMap + Offset);
        if (Descriptor->Type == EfiMemoryMappedIOPortSpace)
            HalpIoBase = Descriptor->PhysicalStart;
    }

    Root = HalpFindTable(System, &HalpAcpiGuid);
    if (!Root)
        Root = HalpFindTable(System, &HalpAcpiLegacyGuid);
    HalpRuntime = EFI_ERROR(Loader->SetVirtualAddressMapStatus) ? NULL : System->RuntimeServices;
    return HalpReadAcpi(Root, HalpFindTable(System, &HalpHcdpGuid)) && HalpReadSal(HalpFindTable(System, &HalpSalGuid));
}

BOOLEAN
NTAPI
HalQueryRealTimeClock(PTIME_FIELDS RtcTime)
{
    EFI_TIME Time;
    EFI_STATUS Status;
    LARGE_INTEGER Ticks;
    ULONG64 Psr;

    if (!HalpRuntime || !HalpRuntime->GetTime)
        return FALSE;

    Psr = HalpAcquireLock(&HalpFirmwareLock);
    Status = HalpRuntime->GetTime(&Time, NULL);
    HalpReleaseLock(&HalpFirmwareLock, Psr);
    if (EFI_ERROR(Status))
        return FALSE;

    RtcTime->Year = Time.Year;
    RtcTime->Month = Time.Month;
    RtcTime->Day = Time.Day;
    RtcTime->Hour = Time.Hour;
    RtcTime->Minute = Time.Minute;
    RtcTime->Second = Time.Second;
    RtcTime->Milliseconds = Time.Nanosecond / 1000000;
    if (!RtlTimeFieldsToTime(RtcTime, &Ticks))
        return FALSE;
    RtlTimeToTimeFields(&Ticks, RtcTime);
    return TRUE;
}

BOOLEAN
NTAPI
HalSetRealTimeClock(PTIME_FIELDS RtcTime)
{
    LARGE_INTEGER Ticks;
    EFI_TIME Time = {0};
    EFI_STATUS Status;
    ULONG64 Psr;

    if (!HalpRuntime || !HalpRuntime->SetTime || !RtlTimeFieldsToTime(RtcTime, &Ticks))
        return FALSE;

    Time.Year = RtcTime->Year;
    Time.Month = RtcTime->Month;
    Time.Day = RtcTime->Day;
    Time.Hour = RtcTime->Hour;
    Time.Minute = RtcTime->Minute;
    Time.Second = RtcTime->Second;
    Time.Nanosecond = RtcTime->Milliseconds * 1000000;
    Time.TimeZone = EFI_UNSPECIFIED_TIMEZONE;
    Psr = HalpAcquireLock(&HalpFirmwareLock);
    Status = HalpRuntime->SetTime(&Time);
    HalpReleaseLock(&HalpFirmwareLock, Psr);
    return !EFI_ERROR(Status);
}

static ARC_STATUS
HalpVariable(PCH Name, PCH Buffer, SIZE_T Length, BOOLEAN Write)
{
    SIZE_T NameSize, Returned = Length;
    PWCHAR Variable;
    PCHAR Data;
    EFI_STATUS Status;
    ULONG64 Psr;
    UINT32 Attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;

    if (!HalpRuntime || (Write ? !HalpRuntime->SetVariable : !HalpRuntime->GetVariable))
        return ENODEV;
    if (!Name || !*Name || !Buffer || (!Write && !Length))
        return EINVAL;

    NameSize = (strlen(Name) + 1) * sizeof(WCHAR);
    if (NameSize > MAXULONG || Length > MAXULONG_PTR - NameSize)
        return ENAMETOOLONG;
    Variable = ExAllocatePoolWithTag(NonPagedPool, NameSize + Length, 'vrAH');
    if (!Variable)
        return ENOMEM;

    Data = (PCHAR)Variable + NameSize;
    if (!NT_SUCCESS(RtlMultiByteToUnicodeN(Variable, NameSize, NULL, Name, NameSize / sizeof(WCHAR))))
    {
        ExFreePoolWithTag(Variable, 'vrAH');
        return EINVAL;
    }

    if (Write)
        RtlCopyMemory(Data, Buffer, Length);
    Psr = HalpAcquireLock(&HalpFirmwareLock);
    if (Write)
        Status = HalpRuntime->SetVariable(Variable, &HalpArcGuid, Attributes, Length, Data);
    else
        Status = HalpRuntime->GetVariable(Variable, &HalpArcGuid, NULL, &Returned, Data);
    HalpReleaseLock(&HalpFirmwareLock, Psr);

    if (!Write && Status == EFI_SUCCESS)
    {
        if (Returned && Returned <= Length && Data[Returned - 1] == ANSI_NULL)
            RtlCopyMemory(Buffer, Data, Returned);
        else
            Status = EFI_DEVICE_ERROR;
    }
    ExFreePoolWithTag(Variable, 'vrAH');

    switch (Status)
    {
        case EFI_SUCCESS:
            return ESUCCESS;
        case EFI_NOT_FOUND:
            return ENOENT;
        case EFI_BUFFER_TOO_SMALL:
            return E2BIG;
        case EFI_INVALID_PARAMETER:
            return EINVAL;
        case EFI_OUT_OF_RESOURCES:
            return ENOSPC;
        case EFI_WRITE_PROTECTED:
            return EROFS;
        case EFI_SECURITY_VIOLATION:
            return EACCES;
        case EFI_UNSUPPORTED:
            return ENODEV;
        default:
            return EIO;
    }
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

VOID
NTAPI
HalReturnToFirmware(FIRMWARE_REENTRY Action)
{
    EFI_RESET_TYPE Reset = Action == HalPowerDownRoutine ? EfiResetShutdown : EfiResetCold;

    HalpMaskInterrupts();
    HalpSetIrql(HIGH_LEVEL);
    if (Action != HalHaltRoutine && HalpRuntime && HalpRuntime->ResetSystem)
        HalpRuntime->ResetSystem(Reset, EFI_SUCCESS, 0, NULL);
    for (;;)
        HalpCallPal(HalpPalEntry, PAL_HALT_LIGHT, 0, 0);
}
