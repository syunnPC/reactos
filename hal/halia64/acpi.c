/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ACPI interrupt topology and firmware console discovery
 */

#include "hal.h"
#include <drivers/acpi/acpi.h>

ULONG64 HalpPciDsdt;
ULONG HalpProcessorCount;

#include <pshpack1.h>
typedef struct _HALP_MADT
{
    DESCRIPTION_HEADER Header;
    ULONG LocalAddress;
    ULONG Flags;
} HALP_MADT, *PHALP_MADT;

typedef struct _HALP_MADT_ENTRY
{
    UCHAR Type;
    UCHAR Length;
    UCHAR Id;
    UCHAR Source;
    ULONG Base;
    union
    {
        ULONG64 Address;
        USHORT Flags;
    };
} HALP_MADT_ENTRY, *PHALP_MADT_ENTRY;

typedef struct _HALP_HCDP_UART
{
    UCHAR Type;
    UCHAR Configuration[7];
    ULONG64 Baud;
    GEN_ADDR Base;
    USHORT Device;
    USHORT Vendor;
    ULONG Interrupt;
    ULONG Clock;
    UCHAR Interface;
    UCHAR Flags;
    USHORT Index;
    ULONG Reserved;
} HALP_HCDP_UART, *PHALP_HCDP_UART;
#include <poppack.h>

static BOOLEAN
HalpReadMadt(PHALP_MADT Madt)
{
    PUCHAR Cursor = (PUCHAR)(Madt + 1);
    PUCHAR End = (PUCHAR)Madt + Madt->Header.Length;
    PHALP_MADT_ENTRY Entry;

    if (Madt->Header.Length < sizeof(*Madt))
        return FALSE;

    /* The boot processor need not be the first Local SAPIC in the MADT. */
    HalpProcessorCount = 1;
    HalpInterruptBlock = Madt->LocalAddress;
    while (Cursor < End)
    {
        Entry = (PHALP_MADT_ENTRY)Cursor;
        if (End - Cursor < 2 || Entry->Length < 2 || Entry->Length > End - Cursor)
            return FALSE;

        switch (Entry->Type)
        {
            case 2: /* Interrupt source override */
                if (Entry->Length < 10)
                    return FALSE;
                if (!Entry->Id)
                    HalpOverrideIrq(Entry->Source, Entry->Base, Entry->Flags);
                break;
            case 5: /* Local SAPIC address override */
                if (Entry->Length < 12)
                    return FALSE;
                RtlCopyMemory(&HalpInterruptBlock, Cursor + 4, sizeof(HalpInterruptBlock));
                break;
            case 6: /* I/O SAPIC */
                if (Entry->Length < sizeof(*Entry) || !HalpAddIoSapic(Entry->Id, Entry->Address, Entry->Base))
                    return FALSE;
                break;
            case 7: /* Processor Local SAPIC */
            {
                ULONG LocalId;
                if (Entry->Length < 12)
                    return FALSE;

                /* CR.LID and the high RTE word hold ID:EID in bits 31:16. */
                LocalId = ((ULONG)Cursor[3] << 24) | ((ULONG)Cursor[4] << 16);
                if ((Cursor[8] & 1) && LocalId != HalpLocalId[0] && HalpProcessorCount < MAXIMUM_PROCESSORS)
                    HalpLocalId[HalpProcessorCount++] = LocalId;
                break;
            }
        }
        Cursor += Entry->Length;
    }
    return HalpInterruptBlock != 0;
}

static BOOLEAN
HalpReadSerial(PGEN_ADDR Base, ULONG Clock, ULONG BaudRate)
{
    ULONG Stride;
    ULONG64 Address = Base->Address.QuadPart;

    /* The fourth GAS byte is the access size on ACPI 3.0 and later. */
    if (!Address || Base->AddressSpaceID > 1 || Base->BitOffset || Base->Reserved > 4 ||
        (Base->AddressSpaceID && !HalpIoBase))
        return FALSE;

    Stride = Base->Reserved ? 1UL << (Base->Reserved - 1) : 1;
    HalpSetSerialPort(Address, Base->AddressSpaceID == 1, Stride, Clock, BaudRate);
    return TRUE;
}

static VOID
HalpReadHcdp(PDESCRIPTION_HEADER Header)
{
    PHALP_HCDP_UART Uart, First = NULL;
    ULONG Count;

    if (!Header || Header->Signature != 'PDCH' || Header->Length < sizeof(*Header) + sizeof(Count) ||
        !HalpChecksum(Header, Header->Length))
        return;

    RtlCopyMemory(&Count, Header + 1, sizeof(Count));
    Uart = (PHALP_HCDP_UART)((PUCHAR)(Header + 1) + sizeof(Count));
    while (Count-- && (PUCHAR)(Uart + 1) <= (PUCHAR)Header + Header->Length)
    {
        if (Uart->Type > 1)
            break;
        if (Uart->Type == 0)
        {
            if ((Uart->Flags & 4) && HalpReadSerial(&Uart->Base, Uart->Clock, Uart->Baud))
                return;
            if (!First)
                First = Uart;
        }
        Uart++;
    }
    if (First)
        HalpReadSerial(&First->Base, First->Clock, First->Baud);
}

BOOLEAN
HalpReadAcpi(PVOID Root, PVOID Hcdp)
{
    static const ULONG Rates[] = {0, 0, 0, 9600, 19200, 0, 57600, 115200};
    PRSDP Rsdp = Root;
    PDESCRIPTION_HEADER Table, Directory;
    PDEBUG_PORT_TABLE Serial;
    ULONG64 Address;
    ULONG Width, Offset, Clock, Rate;
    BOOLEAN FoundMadt = FALSE, FoundSerial = FALSE;

    if (!Rsdp || Rsdp->Signature != RSDP_SIGNATURE || !HalpChecksum(Rsdp, 20))
        return FALSE;

    if (Rsdp->Revision >= 2 && Rsdp->Length >= sizeof(*Rsdp) && HalpChecksum(Rsdp, Rsdp->Length) &&
        Rsdp->XsdtAddress.QuadPart)
    {
        Address = Rsdp->XsdtAddress.QuadPart;
        Width = sizeof(ULONG64);
    }
    else
    {
        Address = Rsdp->RsdtAddress;
        Width = sizeof(ULONG);
    }

    Directory = HalpPhysicalMemory((PVOID)Address);
    if (!Directory || Directory->Signature != (Width == 8 ? XSDT_SIGNATURE : RSDT_SIGNATURE) ||
        Directory->Length < sizeof(*Directory) || !HalpChecksum(Directory, Directory->Length))
        return FALSE;

    for (Offset = sizeof(*Directory); Offset <= Directory->Length - Width; Offset += Width)
    {
        Address = 0;
        RtlCopyMemory(&Address, (PUCHAR)Directory + Offset, Width);
        Table = HalpPhysicalMemory((PVOID)Address);
        if (!Table || Table->Length < sizeof(*Table))
            continue;

        if (Table->Signature == APIC_SIGNATURE && HalpChecksum(Table, Table->Length))
            FoundMadt = HalpReadMadt((PHALP_MADT)Table);
        else if (
            Table->Signature == FADT_SIGNATURE && Table->Length >= RTL_SIZEOF_THROUGH_FIELD(FADT, dsdt) &&
            HalpChecksum(Table, Table->Length))
        {
            PFADT Fadt = (PFADT)Table;
            HalpPciDsdt = Fadt->dsdt;
            if (Table->Length >= RTL_SIZEOF_THROUGH_FIELD(FADT, x_dsdt) && Fadt->x_dsdt.QuadPart)
                HalpPciDsdt = Fadt->x_dsdt.QuadPart;
        }
        else if (Table->Signature == 'PDCH' && !Hcdp)
        {
            Hcdp = Table;
        }
        else if (Table->Signature == 'RCPS' && Table->Length >= 59 && HalpChecksum(Table, Table->Length))
        {
            Serial = (PDEBUG_PORT_TABLE)Table;
            if (Serial->InterfaceType <= 1)
            {
                Rate = ((PUCHAR)Table)[58];
                Clock = 0;
                if (Table->Length >= 80)
                    RtlCopyMemory(&Clock, (PUCHAR)Table + 76, sizeof(Clock));
                FoundSerial =
                    HalpReadSerial(&Serial->BaseAddress, Clock, Rate < RTL_NUMBER_OF(Rates) ? Rates[Rate] : 0);
            }
        }
    }

    if (!FoundSerial)
        HalpReadHcdp(Hcdp);
    return FoundMadt;
}
