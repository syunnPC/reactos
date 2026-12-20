/*
 * PROJECT:     Freeldr UEFI Extension
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI "mach" header
 * COPYRIGHT:   Copyright 2022 Justin Miller <justinmiller100@gmail.com>
 */

#include <machine.h>
#include <drivers/acpi/acpi.h>

VOID
UefiConsPutChar(int Ch);

BOOLEAN
UefiConsKbHit(VOID);

int
UefiConsGetCh(void);

EFI_STATUS
UefiInitializeVideo(VOID);

EFI_STATUS
UefiInitializeTextConsole(VOID);

VOID
UefiCloseTextConsole(VOID);

struct _LOADER_BOOT_GRAPHICS *
UefiPrepareBootGraphics(VOID);

VOID
UefiVideoClearScreen(UCHAR Attr);

VIDEODISPLAYMODE
UefiVideoSetDisplayMode(PCSTR DisplayMode, BOOLEAN Init);

VOID
UefiVideoGetDisplaySize(PULONG Width, PULONG Height, PULONG Depth);

ULONG
UefiVideoGetBufferSize(VOID);

VOID
UefiVideoGetFontsFromFirmware(PULONG RomFontPointers);

VOID
UefiVideoSetTextCursorPosition(UCHAR X, UCHAR Y);

VOID
UefiVideoHideShowTextCursor(BOOLEAN Show);

VOID
UefiVideoPutChar(int Ch, UCHAR Attr,
                 unsigned X, unsigned Y);


VOID
UefiVideoCopyOffScreenBufferToVRAM(PVOID Buffer);

BOOLEAN
UefiVideoIsPaletteFixed(VOID);

VOID
UefiVideoSetPaletteColor(UCHAR Color, UCHAR Red,
                         UCHAR Green, UCHAR Blue);

VOID
UefiVideoGetPaletteColor(UCHAR Color, UCHAR* Red,
                         UCHAR* Green, UCHAR* Blue);

PDESCRIPTION_HEADER
UefiFindAcpiTable(
    _In_ ULONG Signature);

#ifdef _M_IA64
BOOLEAN
UefiAcpiTableValid(
    _In_ const DESCRIPTION_HEADER *Header);

VOID
UefiDetectSerialController(
    _In_ PCONFIGURATION_COMPONENT_DATA BusKey);
#endif

VOID
UefiVideoSync(VOID);

VOID
UefiPcBeep(VOID);

PFREELDR_MEMORY_DESCRIPTOR
UefiMemGetMemoryMap(ULONG *MemoryMapSize);

VOID
UefiGetExtendedBIOSData(PULONG ExtendedBIOSDataArea,
                        PULONG ExtendedBIOSDataSize);

UCHAR
UefiGetFloppyCount(VOID);

BOOLEAN
UefiDiskReadLogicalSectors(IN UCHAR DriveNumber,
                           IN ULONGLONG SectorNumber,
                           IN ULONG SectorCount,
                           OUT PVOID Buffer);

BOOLEAN
UefiDiskGetDriveGeometry(UCHAR DriveNumber,
                         PGEOMETRY Geometry);

ULONG
UefiDiskGetCacheableBlockCount(UCHAR DriveNumber);

TIMEINFO*
UefiGetTime(VOID);

BOOLEAN
UefiInitializeBootDevices(VOID);

PCONFIGURATION_COMPONENT_DATA
UefiHwDetect(
    _In_opt_ PCSTR Options);

VOID
UefiPrepareForReactOS(VOID);

VOID
UefiHwIdle(VOID);

VOID
UefiInitializeFileSystemSupport(_In_ EFI_HANDLE ImageHandle,
                                _In_ EFI_SYSTEM_TABLE *SystemTable);

#if defined(_M_ARM64) || defined(_M_IA64)
BOOLEAN
UefiDetectPciBus(
    PCONFIGURATION_COMPONENT_DATA SystemKey,
    PULONG BusNumber,
    PPCI_REGISTRY_INFO BusData);

ULONG
UefiGetPciRootBridges(_Out_ PEFI_PCI_ROOT_BRIDGE *Bridges);

VOID
WinLdrSetVirtualAddressMap(
    EFI_MEMORY_DESCRIPTOR *Map,
    UINTN MapSize,
    UINTN DescriptorSize,
    UINT32 DescriptorVersion);
#endif
