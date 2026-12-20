/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Firmware display discovery and framebuffer management
 */

#include "blue.h"
#include <ndk/halfuncs.h>

#define NDEBUG
#include <debug.h>

#include <drivers/bootvid/framebuf.c>

static NTSTATUS
NTAPI
ScrQueryDisplay(
    _In_ PVOID Context,
    _In_ PUNICODE_STRING PathName,
    _In_ INTERFACE_TYPE BusType,
    _In_ ULONG BusNumber,
    _In_ PKEY_VALUE_FULL_INFORMATION *BusInformation,
    _In_ CONFIGURATION_TYPE ControllerType,
    _In_ ULONG ControllerNumber,
    _In_ PKEY_VALUE_FULL_INFORMATION *ControllerInformation,
    _In_ CONFIGURATION_TYPE PeripheralType,
    _In_ ULONG PeripheralNumber,
    _In_ PKEY_VALUE_FULL_INFORMATION *PeripheralInformation)
{
    PDEVICE_EXTENSION DeviceExtension = Context;
    PKEY_VALUE_FULL_INFORMATION Value;
    PCM_FULL_RESOURCE_DESCRIPTOR Resources;
    PCM_PARTIAL_RESOURCE_LIST List;
    ULONG Size;
    CM_FRAMEBUF_DEVICE_DATA Config = {0};
    PHYSICAL_ADDRESS Address;
    ULONG Length;

    if (DeviceExtension->VideoConfig.BitsPerPixel)
        return STATUS_SUCCESS;

    Value = ControllerInformation[IoQueryDeviceConfigurationData];
    if (!Value || Value->Type != REG_FULL_RESOURCE_DESCRIPTOR ||
        Value->DataLength < FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList.PartialDescriptors))
    {
        return STATUS_SUCCESS;
    }

    Resources = (PCM_FULL_RESOURCE_DESCRIPTOR)((PUCHAR)Value + Value->DataOffset);
    List = &Resources->PartialResourceList;
    Size = Value->DataLength - FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList.PartialDescriptors);
    if (Size < sizeof(Config) || List->Count > (Size - sizeof(Config)) / sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR))
    {
        return STATUS_SUCCESS;
    }

    if (NT_SUCCESS(GetFramebufferVideoData(
            &Address, &Length, &Config, List,
            Value->DataLength - FIELD_OFFSET(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList))) &&
        Config.BitsPerPixel && Address.QuadPart && Length)
    {
        DeviceExtension->VideoConfig = Config;
        DeviceExtension->VideoRam = Address;
        DeviceExtension->VideoRamSize = Length;
        DeviceExtension->Interface = Resources->InterfaceType;
        DeviceExtension->BusNumber = Resources->BusNumber;
    }
    return STATUS_SUCCESS;
}

VOID
ScrFindFramebuffer(
    _Inout_ PDEVICE_EXTENSION DeviceExtension)
{
    CONFIGURATION_TYPE Controller = DisplayController;
    INTERFACE_TYPE Types[] = {Internal, PCIBus, Isa, Eisa, TurboChannel};
    ULONG i;

    if (KeLoaderBlock &&
        NT_SUCCESS(FindBootDisplay(
            &DeviceExtension->VideoRam, &DeviceExtension->VideoRamSize, &DeviceExtension->VideoConfig, NULL,
            &DeviceExtension->Interface, &DeviceExtension->BusNumber)) &&
        DeviceExtension->VideoConfig.BitsPerPixel)
    {
        return;
    }

    /* Demand-start drivers only have the HARDWARE\\DESCRIPTION copy of the ARC tree. */
    for (i = 0; i < RTL_NUMBER_OF(Types); i++)
    {
        IoQueryDeviceDescription(&Types[i], NULL, &Controller, NULL, NULL, NULL, ScrQueryDisplay, DeviceExtension);
        if (DeviceExtension->VideoConfig.BitsPerPixel)
            return;
    }
}

NTSTATUS
ScrMapFramebuffer(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN PixelMode)
{
    PCM_FRAMEBUF_DEVICE_DATA Config = &DeviceExtension->VideoConfig;
    PBLUE_FRAMEBUFFER Frame = &DeviceExtension->Frame;
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    PHYSICAL_ADDRESS Address = DeviceExtension->VideoRam, Physical;
    ULONG AddressSpace = 0;
    ULONG Width = Config->ScreenWidth, Height = Config->ScreenHeight;
    ULONG Bytes = (Config->BitsPerPixel + 7) / 8;
    ULONG Size, i;

    if (Bytes < 2 || Bytes > 4 || !Width || !Height ||
        (!PixelMode && (Width < BLUE_FONT_WIDTH || Height < BLUE_FONT_HEIGHT)) ||
        Config->PixelsPerScanLine < Width || Config->FrameBufferOffset >= DeviceExtension->VideoRamSize ||
        Config->PixelsPerScanLine > (DeviceExtension->VideoRamSize - Config->FrameBufferOffset) / Height / Bytes)
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Frame->BytesPerPixel = Bytes;
    Frame->Stride = Config->PixelsPerScanLine * Bytes;
    Size = Height * Frame->Stride;
    Address.QuadPart += Config->FrameBufferOffset;
    if (!BootTranslateBusAddress(
            DeviceExtension->Interface, DeviceExtension->BusNumber, Address, &AddressSpace, &Physical))
    {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

#ifndef _WIN64
    if (Physical.HighPart)
        return STATUS_CONFLICTING_ADDRESSES;
#endif
    if (AddressSpace == 0)
    {
        DeviceExtension->VideoMemory = MmMapIoSpace(Physical, Size, MmWriteCombined);
        if (!DeviceExtension->VideoMemory)
            DeviceExtension->VideoMemory = MmMapIoSpace(Physical, Size, MmNonCached);
        if (!DeviceExtension->VideoMemory)
            return STATUS_INSUFFICIENT_RESOURCES;
        DeviceExtension->VideoMemorySize = Size;
        Frame->Base = DeviceExtension->VideoMemory;
    }
    else
    {
        Frame->Base = (PUCHAR)(ULONG_PTR)Physical.QuadPart;
    }

    if (!(Config->PixelMasks.RedMask | Config->PixelMasks.GreenMask | Config->PixelMasks.BlueMask))
    {
        Config->PixelMasks.RedMask = Bytes > 2 ? 0xFF0000 : (Config->BitsPerPixel == 15 ? 0x7C00 : 0xF800);
        Config->PixelMasks.GreenMask = Bytes > 2 ? 0x00FF00 : (Config->BitsPerPixel == 15 ? 0x03E0 : 0x07E0);
        Config->PixelMasks.BlueMask = Bytes > 2 ? 0x0000FF : 0x001F;
    }

    if (PixelMode)
    {
        DeviceExtension->DirectCopy = Bytes == 4 && Config->PixelMasks.RedMask == 0xFF0000 &&
                                      Config->PixelMasks.GreenMask == 0x00FF00 && Config->PixelMasks.BlueMask == 0x0000FF;
        if (!DeviceExtension->DirectCopy)
        {
            /* Precompute each channel independently, including non-contiguous masks. */
            for (i = 0; i < RTL_NUMBER_OF(DeviceExtension->Red); i++)
            {
                DeviceExtension->Red[i] = ScrPackColor((UCHAR)i, Config->PixelMasks.RedMask);
                DeviceExtension->Green[i] = ScrPackColor((UCHAR)i, Config->PixelMasks.GreenMask);
                DeviceExtension->Blue[i] = ScrPackColor((UCHAR)i, Config->PixelMasks.BlueMask);
            }
        }
        return STATUS_SUCCESS;
    }

    for (i = 0; i < RTL_NUMBER_OF(Frame->Palette); i++)
    {
        Frame->Palette[i] = ScrPackColor(DefaultPalette[i * 3], Config->PixelMasks.RedMask) |
                            ScrPackColor(DefaultPalette[i * 3 + 1], Config->PixelMasks.GreenMask) |
                            ScrPackColor(DefaultPalette[i * 3 + 2], Config->PixelMasks.BlueMask);
    }

    /* Scale both axes equally, retaining at least the VGA text geometry. */
    Frame->Scale = max(1, min(Width / (80 * BLUE_FONT_WIDTH), Height / (50 * BLUE_FONT_HEIGHT)));
    Screen->Columns = min(MAXSHORT, Width / (BLUE_FONT_WIDTH * Frame->Scale));
    Screen->Rows = min(MAXSHORT, Height / (BLUE_FONT_HEIGHT * Frame->Scale));
    DeviceExtension->WindowRows = Screen->Rows;
    return STATUS_SUCCESS;
}

NTSTATUS
ScrBlitFramebuffer(
    _In_ PDEVICE_EXTENSION DeviceExtension,
    _In_ const BOOT_DISPLAY_UPDATE *Update,
    _In_ const UCHAR *Source)
{
    PBLUE_FRAMEBUFFER Frame = &DeviceExtension->Frame;
    ULONG Bytes = Frame->BytesPerPixel;
    PUCHAR Base = Frame->Base + Update->Y * Frame->Stride + Update->X * Bytes;
    ULONG X, Y, Pixel;

    for (Y = 0; Y < Update->Height; Y++)
    {
        const UCHAR *Row = Source + Y * Update->Stride;
        PUCHAR Dest = Base + Y * Frame->Stride;

        if (!DeviceExtension->Enabled)
            return STATUS_DEVICE_NOT_READY;
        if (DeviceExtension->DirectCopy)
        {
            RtlCopyMemory(Dest, Row, Update->Width * sizeof(ULONG));
            continue;
        }

        for (X = 0; X < Update->Width; X++, Row += sizeof(ULONG), Dest += Bytes)
        {
            Pixel = DeviceExtension->Red[Row[2]] | DeviceExtension->Green[Row[1]] | DeviceExtension->Blue[Row[0]];
            if (Bytes == 4)
                RtlCopyMemory(Dest, &Pixel, 4);
            else if (Bytes == 2)
                RtlCopyMemory(Dest, &Pixel, 2);
            else
                RtlCopyMemory(Dest, &Pixel, 3);
        }
    }
    return STATUS_SUCCESS;
}

VOID
ScrFlushFramebuffer(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN Redraw)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    PBLUE_FRAMEBUFFER Frame = &DeviceExtension->Frame;
    ULONG X, Y, Offset = DeviceExtension->WindowTop * Screen->Columns;
    UCHAR Bits[BLUE_FONT_HEIGHT];

    if (Redraw)
    {
        PCM_FRAMEBUF_DEVICE_DATA Config = &DeviceExtension->VideoConfig;
        ULONG Width = Config->ScreenWidth * Frame->BytesPerPixel;
        for (Y = 0; Y < Config->ScreenHeight && DeviceExtension->Enabled; Y++)
            RtlZeroMemory(Frame->Base + Y * Frame->Stride, Width);
    }

    for (Y = 0; Y < DeviceExtension->WindowRows && DeviceExtension->Enabled; Y++)
    {
        for (X = 0; X < Screen->Columns; X++, Offset++)
        {
            PBLUE_CELL Cell = &Screen->Cells[Offset];
            if (!Cell->Dirty && !Redraw)
                continue;
            ScrGetBitmap(Screen, Offset, Bits);
            ScrPaintCell(Frame, X, Y, Bits, Cell->Attribute);
            Cell->Dirty = FALSE;
        }
    }
}
