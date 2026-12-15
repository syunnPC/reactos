/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI firmware console and serial redirection
 */

#include <uefildr.h>
#include <cportlib/cportlib.h>

extern EFI_SYSTEM_TABLE *GlobalSystemTable;

typedef struct _EFI_SERIAL_IO_PROTOCOL EFI_SERIAL_IO_PROTOCOL;
typedef EFI_STATUS(EFIAPI *EFI_SERIAL_TRANSFER)(EFI_SERIAL_IO_PROTOCOL *This, UINTN *Size, VOID *Buffer);

struct _EFI_SERIAL_IO_PROTOCOL
{
    UINT32 Revision;
    EFI_STATUS(EFIAPI *Reset)(EFI_SERIAL_IO_PROTOCOL *);
    EFI_STATUS(EFIAPI *SetAttributes)(EFI_SERIAL_IO_PROTOCOL *, UINT64, UINT32, UINT32, UINT32, UINT8, UINT32);
    EFI_STATUS(EFIAPI *SetControl)(EFI_SERIAL_IO_PROTOCOL *, UINT32);
    EFI_STATUS(EFIAPI *GetControl)(EFI_SERIAL_IO_PROTOCOL *, UINT32 *);
    EFI_SERIAL_TRANSFER Write;
    EFI_SERIAL_TRANSFER Read;
    VOID *Mode;
};

static EFI_SERIAL_IO_PROTOCOL *SerialIo;

#if DBG
BOOLEAN
Rs232PortInitialize(
    _In_ PUCHAR PortAddress,
    _In_ ULONG BaudRate)
{
    EFI_GUID SerialIoGuid = {0xbb25cf6f, 0xf1d4, 0x11d2, {0x9a, 0x0c, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0xfd}};
    EFI_STATUS Status;

    /* The firmware owns this UART and its line settings until ExitBootServices. */
    if (PortAddress)
        return FALSE;

    Status = GlobalSystemTable->BootServices->LocateProtocol(&SerialIoGuid, NULL, (VOID **)&SerialIo);
    return !EFI_ERROR(Status);
}

BOOLEAN
Rs232PortGetByte(PUCHAR ByteReceived)
{
    UINTN Size = 1;

    return SerialIo && !EFI_ERROR(SerialIo->Read(SerialIo, &Size, ByteReceived)) && Size == 1;
}

VOID
Rs232PortPutByte(UCHAR ByteToSend)
{
    UINTN Size = 1;

    if (SerialIo)
        SerialIo->Write(SerialIo, &Size, &ByteToSend);
}
#endif

VOID
UefiCloseSerialPort(VOID)
{
    SerialIo = NULL;
}

#include <pshpack1.h>
typedef struct _SPCR_CONSOLE
{
    DESCRIPTION_HEADER Header;
    UCHAR InterfaceType;
    UCHAR Reserved[3];
    GEN_ADDR SerialPort;
    UCHAR InterruptType;
    UCHAR Irq;
    ULONG GlobalInterrupt;
    UCHAR BaudRate;
} SPCR_CONSOLE;

#ifdef _M_IA64
#define HCDP_EDGE_SENSITIVE  0x01
#define HCDP_PRIMARY_CONSOLE 0x04
#define HCDP_INTERRUPT_VALID 0x40
#define SPCR_8259            0x01
#define SPCR_APIC            0x02
#define SPCR_SAPIC           0x04

typedef struct _HCDP_UART
{
    UCHAR Type;
    UCHAR DataBits;
    UCHAR Parity;
    UCHAR StopBits;
    UCHAR PciSegment;
    UCHAR PciBus;
    UCHAR PciDevice;
    UCHAR PciFunction;
    ULONGLONG BaudRate;
    GEN_ADDR SerialPort;
    USHORT DeviceId;
    USHORT VendorId;
    ULONG Interrupt;
    ULONG Clock;
    UCHAR Interface;
    UCHAR Flags;
    USHORT ConsoleIndex;
    ULONG Reserved;
} HCDP_UART;

typedef struct _HCDP_TABLE
{
    DESCRIPTION_HEADER Header;
    ULONG Count;
    HCDP_UART Uarts[ANYSIZE_ARRAY];
} HCDP_TABLE;
#endif
#include <poppack.h>

#ifdef _M_IA64
static
BOOLEAN
UefiValidUartAddress(_In_ const GEN_ADDR *Base)
{
    return Base->Address.QuadPart && Base->AddressSpaceID <= 1 && !Base->BitOffset && Base->Reserved <= 4;
}

static
const SPCR_CONSOLE *
UefiFindSpcrUart(VOID)
{
    const SPCR_CONSOLE *Spcr = (const SPCR_CONSOLE *)UefiFindAcpiTable('RCPS');

    if (!Spcr || Spcr->Header.Length < sizeof(*Spcr) || Spcr->InterfaceType > 1 ||
        !UefiValidUartAddress(&Spcr->SerialPort) || !UefiAcpiTableValid(&Spcr->Header))
        return NULL;

    return Spcr;
}

static
const HCDP_UART *
UefiFindHcdpUart(_In_opt_ PUCHAR PortAddress)
{
    static const EFI_GUID HcdpGuid = {0xf951938d, 0x620b, 0x42ef, {0x82, 0x79, 0xa8, 0x4b, 0x79, 0x61, 0x78, 0x98}};
    const EFI_CONFIGURATION_TABLE *Table;
    const HCDP_TABLE *Hcdp = NULL;
    const HCDP_UART *Uart, *Console = NULL;
    UINTN Index;

    /* IA-64 firmware may publish the console table only through EFI. */
    for (Index = 0; Index < GlobalSystemTable->NumberOfTableEntries; ++Index)
    {
        Table = &GlobalSystemTable->ConfigurationTable[Index];
        if (RtlEqualMemory(&Table->VendorGuid, &HcdpGuid, sizeof(HcdpGuid)))
        {
            Hcdp = Table->VendorTable;
            break;
        }
    }
    if (!Hcdp)
        Hcdp = (const HCDP_TABLE *)UefiFindAcpiTable('PDCH');
    if (!Hcdp || Hcdp->Header.Signature != 'PDCH' || Hcdp->Header.Length < FIELD_OFFSET(HCDP_TABLE, Uarts) ||
        Hcdp->Count > (Hcdp->Header.Length - FIELD_OFFSET(HCDP_TABLE, Uarts)) / sizeof(HCDP_UART) ||
        !UefiAcpiTableValid(&Hcdp->Header))
        return NULL;

    /* Prefer the primary console and skip dedicated debug ports. */
    for (Index = 0; Index < Hcdp->Count; ++Index)
    {
        Uart = &Hcdp->Uarts[Index];
        if (Uart->Type != 0 || !UefiValidUartAddress(&Uart->SerialPort) || Uart->BaudRate > MAXULONG ||
            (PortAddress && PortAddress != (PUCHAR)(ULONG_PTR)Uart->SerialPort.Address.QuadPart))
            continue;

        if (Uart->Flags & HCDP_PRIMARY_CONSOLE)
        {
            Console = Uart;
            break;
        }
        if (!Console)
            Console = Uart;
    }
    return Console;
}

static
BOOLEAN
UefiGetHcdpPort(_Inout_ PHEADLESS_LOADER_BLOCK Headless)
{
    const HCDP_UART *Console = UefiFindHcdpUart(Headless->PortAddress);

    if (!Console)
        return FALSE;

    Headless->IsMMIODevice = (Console->SerialPort.AddressSpaceID == 0);
    Headless->PortAddress = (PUCHAR)(ULONG_PTR)Console->SerialPort.Address.QuadPart;
    Headless->PortNumber = 1;
    if (Console->BaudRate)
        Headless->BaudRate = (ULONG)Console->BaudRate;
    Headless->DataBits = Console->DataBits;
    Headless->Parity = Console->Parity;
    Headless->StopBits = Console->StopBits;
    return TRUE;
}
#endif

BOOLEAN
UefiGetHeadlessPort(
    _Inout_ PHEADLESS_LOADER_BLOCK Headless)
{
    const SPCR_CONSOLE *Spcr;
    PUCHAR Address;
    ULONG BaudRate;

#ifdef _M_IA64
    Spcr = UefiFindSpcrUart();
    if (!Spcr)
        return UefiGetHcdpPort(Headless);
#else
    /* MMIO PL011 */
    Spcr = (const SPCR_CONSOLE *)UefiFindAcpiTable('RCPS');
    if (!Spcr || Spcr->Header.Length < sizeof(*Spcr) || Spcr->InterfaceType != 3 ||
        Spcr->SerialPort.AddressSpaceID != 0)
        return FALSE;
#endif

    Address = (PUCHAR)(ULONG_PTR)Spcr->SerialPort.Address.QuadPart;
    if (!Address || (Headless->PortAddress && Headless->PortAddress != Address))
        return FALSE;

    switch (Spcr->BaudRate)
    {
        case 3:
            BaudRate = 9600;
            break;
        case 4:
            BaudRate = 19200;
            break;
        case 6:
            BaudRate = 57600;
            break;
        case 7:
            BaudRate = 115200;
            break;
        default:
            BaudRate = Headless->BaudRate;
            break;
    }

#ifdef _M_ARM64
    CpSetSerialPort(Address, 0, BaudRate);
#endif
    Headless->IsMMIODevice = (Spcr->SerialPort.AddressSpaceID == 0);
    Headless->PortAddress = Address;
    Headless->PortNumber = 1;
    Headless->BaudRate = BaudRate;
    return TRUE;
}

#ifdef _M_IA64
VOID
UefiDetectSerialController(
    _In_ PCONFIGURATION_COMPONENT_DATA BusKey)
{
    const SPCR_CONSOLE *Spcr;
    const HCDP_UART *Uart;
    const GEN_ADDR *Base;
    PCONFIGURATION_COMPONENT_DATA Controller;
    PCM_PARTIAL_RESOURCE_LIST Resources;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR Descriptor;
    ULONG Interrupt, Length, Size;
    BOOLEAN Latched;

    /* SPCR selects the port. PCDP also describes its interrupt trigger mode. */
    Spcr = UefiFindSpcrUart();
    Uart = UefiFindHcdpUart(Spcr ? (PUCHAR)Spcr->SerialPort.Address.QuadPart : NULL);
    if (Uart && (!Spcr || Spcr->SerialPort.AddressSpaceID == Uart->SerialPort.AddressSpaceID) &&
        (Uart->Flags & HCDP_INTERRUPT_VALID))
    {
        Base = &Uart->SerialPort;
        Interrupt = Uart->Interrupt;
        Latched = (Uart->Flags & HCDP_EDGE_SENSITIVE) != 0;
    }
    else if (Spcr && (Spcr->InterruptType & (SPCR_APIC | SPCR_SAPIC | SPCR_8259)))
    {
        Base = &Spcr->SerialPort;
        Interrupt = (Spcr->InterruptType & (SPCR_APIC | SPCR_SAPIC)) ? Spcr->GlobalInterrupt : Spcr->Irq;
        Latched = (Spcr->InterruptType & SPCR_8259) != 0;
    }
    else
    {
        return;
    }

    /* Reserve all eight registers, including the firmware access stride. */
    Length = 8UL << (Base->Reserved ? Base->Reserved - 1 : 0);
    Size = FIELD_OFFSET(CM_PARTIAL_RESOURCE_LIST, PartialDescriptors[2]);
    Resources = FrLdrHeapAlloc(Size, TAG_HW_RESOURCE_LIST);
    if (!Resources)
        return;

    RtlZeroMemory(Resources, Size);
    Resources->Version = 1;
    Resources->Revision = 1;
    Resources->Count = 2;

    Descriptor = &Resources->PartialDescriptors[0];
    Descriptor->ShareDisposition = CmResourceShareDeviceExclusive;
    if (Base->AddressSpaceID == 1)
    {
        Descriptor->Type = CmResourceTypePort;
        Descriptor->Flags = CM_RESOURCE_PORT_IO;
        Descriptor->u.Port.Start = Base->Address;
        Descriptor->u.Port.Length = Length;
    }
    else
    {
        Descriptor->Type = CmResourceTypeMemory;
        Descriptor->Flags = CM_RESOURCE_MEMORY_READ_WRITE;
        Descriptor->u.Memory.Start = Base->Address;
        Descriptor->u.Memory.Length = Length;
    }

    Descriptor = &Resources->PartialDescriptors[1];
    Descriptor->Type = CmResourceTypeInterrupt;
    Descriptor->ShareDisposition = Latched ? CmResourceShareDeviceExclusive : CmResourceShareShared;
    Descriptor->Flags = Latched ? CM_RESOURCE_INTERRUPT_LATCHED : CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
    Descriptor->u.Interrupt.Level = Interrupt;
    Descriptor->u.Interrupt.Vector = Interrupt;
    Descriptor->u.Interrupt.Affinity = (KAFFINITY)-1;

    FldrCreateComponentKey(
        BusKey, ControllerClass, SerialController, Input | Output | ConsoleIn | ConsoleOut, 0, MAXULONG, "COM1",
        Resources, Size, &Controller);
}
#endif
