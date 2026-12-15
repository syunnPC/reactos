/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PCI host bridges and bus resources
 */

#pragma once

#define TAG_PCI 'icPH'
#define PCI_BUS_SHIFT 20
#define PCI_SLOT(Device, Function) ((Device) | ((Function) << 5))
#define PCI_DEVFN(Slot) ((((Slot) & 31) << 3) | ((Slot) >> 5))

typedef struct _HALP_PCI_WINDOW
{
    struct _HALP_PCI_WINDOW *Next;
    ULONG64 Base;
    ULONG64 Limit;
    ULONG64 SystemBase;
    BOOLEAN Io;
    BOOLEAN Prefetch;
} HALP_PCI_WINDOW, *PHALP_PCI_WINDOW;

typedef struct _HALP_PCI_ROUTE
{
    struct _HALP_PCI_ROUTE *Next;
    ULONG Address;
    ULONG Mask;
    ULONG Pin;
    ULONG PinMask;
    ULONG Interrupt;
} HALP_PCI_ROUTE, *PHALP_PCI_ROUTE;

typedef enum _HALP_PCI_HOST_TYPE
{
    PciHostMcfg,
    PciHostDeviceTree,
    PciHostSal
} HALP_PCI_HOST_TYPE;

typedef struct _HALP_PCI_BUS
{
    struct _HALP_PCI_BUS *Parent;
    PHALP_PCI_WINDOW Windows;
    PHALP_PCI_ROUTE Routes;
    ULONG64 Ecam;
    ULONG Number;
    ULONG BridgeSlot;
    ULONG LastBus;
    BOOLEAN Firmware;
    BOOLEAN Express;
    HALP_PCI_HOST_TYPE HostType;
} HALP_PCI_BUS, *PHALP_PCI_BUS;

typedef struct _HALP_PCI_HOST
{
    struct _HALP_PCI_HOST *Next;
    ULONG First;
    ULONG Last;
    HALP_PCI_BUS Bus[ANYSIZE_ARRAY];
} HALP_PCI_HOST, *PHALP_PCI_HOST;

extern PHALP_PCI_HOST HalpPciHosts;

/* Host bus ranges include spare bus numbers. */
FORCEINLINE
BOOLEAN
HalpPciIsRoot(PHALP_PCI_BUS Bus)
{
    return !Bus->Parent && Bus->LastBus >= Bus->Number;
}

PVOID
HalpPciAllocate(
    SIZE_T Size);

PHALP_PCI_BUS
HalpPciFindBus(
    ULONG Number);

BOOLEAN
HalpPciAddHost(
    ULONG Segment,
    ULONG First,
    ULONG Last,
    ULONG64 Ecam,
    HALP_PCI_HOST_TYPE Type);

BOOLEAN
HalpPciEfi(
    PEFI_PCI_ROOT_BRIDGE Bridge,
    BOOLEAN CreateHost);

BOOLEAN
HalpPciParseDsdt(
    PVOID Table);

BOOLEAN
HalpPciValidInterrupt(
    ULONG Interrupt);

BOOLEAN
HalpPciScanFirmware(
    PHALP_PCI_BUS Root);

BOOLEAN
HalpPciAddWindow(
    PHALP_PCI_BUS Bus,
    BOOLEAN Io,
    BOOLEAN Prefetch,
    ULONG64 Base,
    ULONG64 SystemBase,
    ULONG64 Length);

BOOLEAN
HalpPciAddRoute(
    PHALP_PCI_BUS Bus,
    ULONG Address,
    ULONG Mask,
    ULONG Pin,
    ULONG PinMask,
    ULONG Interrupt);

PHALP_PCI_BUS
HalpPciResourceBus(
    ULONG Number);

BOOLEAN
HalpPciTranslate(
    ULONG Number,
    ULONG Space,
    PULONG64 Address);

ULONG
HalpPciInterrupt(
    PHALP_PCI_BUS Bus,
    ULONG Slot,
    UCHAR Pin,
    UCHAR Line);

NTSTATUS
HalpPciOpen(
    PHALP_PCI_CONFIG Config,
    PHALP_PCI_BUS Bus,
    ULONG Slot,
    PPCI_COMMON_HEADER Header);

VOID
HalpPciClose(
    PHALP_PCI_CONFIG Config);

BOOLEAN
HalpPciTransfer(
    PHALP_PCI_CONFIG Config,
    ULONG Offset,
    PVOID Buffer,
    ULONG Length,
    BOOLEAN Write);

BOOLEAN
HalpPciReadWindows(
    PHALP_PCI_BUS Child,
    volatile PCI_COMMON_HEADER *Config);

#define PCI_DECODE (PCI_ENABLE_IO_SPACE | PCI_ENABLE_MEMORY_SPACE)
#define PCI_BAR_COUNT (PCI_TYPE0_ADDRESSES + 1)

typedef enum _HALP_PCI_SPACE
{
    PciIo,
    PciMemory,
    PciPrefetch
} HALP_PCI_SPACE;

typedef struct _HALP_PCI_BAR
{
    ULONG64 Base;
    ULONG64 Size;
    ULONG64 Maximum;
    HALP_PCI_SPACE Space;
    ULONG Offset;
    BOOLEAN Wide;
    BOOLEAN Rom;
    BOOLEAN Assigned;
} HALP_PCI_BAR, *PHALP_PCI_BAR;

NTSTATUS
HalpPciProbe(
    PHALP_PCI_CONFIG Config,
    PPCI_COMMON_HEADER Header,
    PHALP_PCI_BAR Bars,
    PULONG Count);
