/*
 * PROJECT:     ReactOS Video Miniport Drivers
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Expose the linear framebuffer left active by UEFI GOP
 */

#include <ntifs.h>
#include <ndk/halfuncs.h>

#define NDEBUG
#include <debug.h>
#include <drivers/bootvid/framebuf.c>

#define __BROKEN__
#include <miniport.h>
#include <video.h>
#include <dderror.h>

typedef struct _GOP_DEVICE_EXTENSION
{
    PHYSICAL_ADDRESS Address;
    ULONG Length;
    VIDEO_MODE_INFORMATION Mode;
} GOP_DEVICE_EXTENSION, *PGOP_DEVICE_EXTENSION;

static VP_STATUS
NTAPI
GopFindAdapter(
    _In_ PVOID HwDeviceExtension,
    _In_opt_ PVOID HwContext,
    _In_opt_ PWSTR ArgumentString,
    _Inout_ PVIDEO_PORT_CONFIG_INFO ConfigInfo,
    _Out_ PUCHAR Again)
{
    PGOP_DEVICE_EXTENSION Device = HwDeviceExtension;
    CM_FRAMEBUF_DEVICE_DATA Config = {0};
    PVIDEO_MODE_INFORMATION Mode = &Device->Mode;
    INTERFACE_TYPE Interface;
    ULONG BusNumber, Size, Bytes;
    NTSTATUS Status;

    *Again = FALSE;

    /* The loader's ARC tree is available during system driver initialization. */
    Status = FindBootDisplay(&Device->Address, &Size, &Config, NULL, &Interface, &BusNumber);
    if (!NT_SUCCESS(Status) || Interface != ConfigInfo->AdapterInterfaceType ||
        BusNumber != ConfigInfo->SystemIoBusNumber)
    {
        return ERROR_DEV_NOT_EXIST;
    }

    /* Bound the complete scanout, including scan line padding, before
     * multiplying the dimensions or adding the framebuffer offset. */
    Bytes = (Config.BitsPerPixel + 7) / 8;
    if (Bytes < 2 || Bytes > 4 || !Config.ScreenWidth || !Config.ScreenHeight ||
        Config.PixelsPerScanLine < Config.ScreenWidth || Config.FrameBufferOffset >= Size ||
        Config.PixelsPerScanLine > (Size - Config.FrameBufferOffset) / Config.ScreenHeight / Bytes ||
        (ULONGLONG)Device->Address.QuadPart > MAXLONGLONG - Size)
    {
        return ERROR_INVALID_PARAMETER;
    }

    Device->Address.QuadPart += Config.FrameBufferOffset;
    Device->Length = Config.PixelsPerScanLine * Bytes * Config.ScreenHeight;

    /* GOP mode changes are unavailable after ExitBootServices. */
    Mode->Length = sizeof(*Mode);
    Mode->VisScreenWidth = Config.ScreenWidth;
    Mode->VisScreenHeight = Config.ScreenHeight;
    Mode->ScreenStride = Config.PixelsPerScanLine * Bytes;
    Mode->NumberOfPlanes = 1;
    Mode->BitsPerPlane = Bytes * 8;
    Mode->Frequency = 1;
    Mode->RedMask = Config.PixelMasks.RedMask;
    Mode->GreenMask = Config.PixelMasks.GreenMask;
    Mode->BlueMask = Config.PixelMasks.BlueMask;
    Mode->AttributeFlags = VIDEO_MODE_COLOR | VIDEO_MODE_GRAPHICS | VIDEO_MODE_LINEAR | VIDEO_MODE_NO_OFF_SCREEN;
    Mode->VideoMemoryBitmapWidth = Config.PixelsPerScanLine;
    Mode->VideoMemoryBitmapHeight = Config.ScreenHeight;
    return NO_ERROR;
}

static ULONG
GopColorBits(
    _In_ ULONG Mask)
{
    ULONG Bits = 0;

    while (Mask)
    {
        Mask &= Mask - 1;
        ++Bits;
    }
    return Bits;
}

static BOOLEAN
NTAPI
GopInitialize(
    _In_ PVOID HwDeviceExtension)
{
    PGOP_DEVICE_EXTENSION Device = HwDeviceExtension;
    PVIDEO_MODE_INFORMATION Mode = &Device->Mode;
    ULONG Colors = Mode->RedMask | Mode->GreenMask | Mode->BlueMask;

    /* framebuf.dll describes true-color surfaces with GDI bitfields. */
    if (!Mode->RedMask || !Mode->GreenMask || !Mode->BlueMask || (Mode->RedMask & Mode->GreenMask) ||
        (Mode->BlueMask & (Mode->RedMask | Mode->GreenMask)) || ((ULONGLONG)Colors >> Mode->BitsPerPlane))
    {
        return FALSE;
    }

    Mode->NumberRedBits = GopColorBits(Mode->RedMask);
    Mode->NumberGreenBits = GopColorBits(Mode->GreenMask);
    Mode->NumberBlueBits = GopColorBits(Mode->BlueMask);
    return TRUE;
}

static VP_STATUS
GopSetMode(
    _In_ PGOP_DEVICE_EXTENSION Device,
    _In_ ULONG RequestedMode)
{
    PVOID Base;

    if (RequestedMode & ~(VIDEO_MODE_MAP_MEM_LINEAR | VIDEO_MODE_NO_ZERO_MEMORY))
        return ERROR_INVALID_PARAMETER;

    if (!(RequestedMode & VIDEO_MODE_NO_ZERO_MEMORY))
    {
        Base = VideoPortGetDeviceBase(Device, Device->Address, Device->Length, VIDEO_MEMORY_SPACE_P6CACHE);
        if (!Base)
            return ERROR_NOT_ENOUGH_MEMORY;

        VideoPortZeroDeviceMemory(Base, Device->Length);
        VideoPortFreeDeviceBase(Device, Base);
    }
    return NO_ERROR;
}

static BOOLEAN
NTAPI
GopStartIO(
    _In_ PVOID HwDeviceExtension,
    _Inout_ PVIDEO_REQUEST_PACKET Request)
{
    PGOP_DEVICE_EXTENSION Device = HwDeviceExtension;
    PSTATUS_BLOCK Status = Request->StatusBlock;
    PVIDEO_MEMORY Memory = Request->InputBuffer;
    PVIDEO_MEMORY_INFORMATION Mapping = Request->OutputBuffer;
    PVIDEO_NUM_MODES Modes = Request->OutputBuffer;

    Status->Information = 0;
    Status->Status = ERROR_INSUFFICIENT_BUFFER;

    switch (Request->IoControlCode)
    {
        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
            if (Request->OutputBufferLength < sizeof(*Modes))
                break;

            Modes->NumModes = 1;
            Modes->ModeInformationLength = sizeof(Device->Mode);
            Status->Information = sizeof(*Modes);
            Status->Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            if (Request->OutputBufferLength < sizeof(Device->Mode))
                break;

            *(PVIDEO_MODE_INFORMATION)Request->OutputBuffer = Device->Mode;
            Status->Information = sizeof(Device->Mode);
            Status->Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_SET_CURRENT_MODE:
            if (Request->InputBufferLength < sizeof(VIDEO_MODE))
                break;

            Status->Status = GopSetMode(Device, ((PVIDEO_MODE)Request->InputBuffer)->RequestedMode);
            break;

        case IOCTL_VIDEO_RESET_DEVICE:
            /* The boot display already uses the firmware mode. */
            Status->Status = NO_ERROR;
            break;

        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
        {
            ULONG Space = VIDEO_MEMORY_SPACE_P6CACHE;
            PVOID Base;

            if (Request->InputBufferLength < sizeof(*Memory) || Request->OutputBufferLength < sizeof(*Mapping))
            {
                break;
            }

            /* The buffered request shares input and output storage. */
            Base = Memory->RequestedVirtualAddress;
            RtlZeroMemory(Mapping, sizeof(*Mapping));
            Mapping->VideoRamLength = Device->Length;
            Status->Status = VideoPortMapMemory(Device, Device->Address, &Mapping->VideoRamLength, &Space, &Base);
            if (Status->Status == NO_ERROR)
            {
                Mapping->VideoRamBase = Base;
                Mapping->FrameBufferBase = Base;
                Mapping->FrameBufferLength = Device->Length;
                Status->Information = sizeof(*Mapping);
            }
            break;
        }

        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            if (Request->InputBufferLength < sizeof(*Memory))
                break;

            Status->Status = VideoPortUnmapMemory(Device, Memory->RequestedVirtualAddress, NULL);
            break;

        default:
            Status->Status = ERROR_INVALID_FUNCTION;
            return FALSE;
    }
    return TRUE;
}

ULONG
NTAPI
DriverEntry(
    _In_ PVOID DriverObject,
    _In_ PVOID RegistryPath)
{
    VIDEO_HW_INITIALIZATION_DATA Init = {0};

    Init.HwInitDataSize = SIZE_OF_NT4_VIDEO_HW_INITIALIZATION_DATA;
    Init.AdapterInterfaceType = Internal;
    Init.HwDeviceExtensionSize = sizeof(GOP_DEVICE_EXTENSION);
    Init.HwFindAdapter = GopFindAdapter;
    Init.HwInitialize = GopInitialize;
    Init.HwStartIO = GopStartIO;
    return VideoPortInitialize(DriverObject, RegistryPath, &Init, NULL);
}
