/*
 * PROJECT:     ReactOS Intel Gen6 display miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     PnP resource ownership, XDDM and native display requests
 */

#include "intelg6.h"
#include <ndk/halfuncs.h>
#include <ntstrsafe.h>
#define __BROKEN__
#include <miniport.h>
#include <video.h>
#include <dderror.h>

#define G6_TAG '6GtI'

static VOID
G6Report(_In_ PG6_DEVICE Device, _In_ ULONG ErrorCode);

ULONG
G6Read(_In_ PG6_DEVICE Device, _In_ ULONG Register)
{
    return READ_REGISTER_ULONG((PULONG)(Device->Registers + Register));
}

VOID
G6Write(_In_ PG6_DEVICE Device, _In_ ULONG Register, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Device->Registers + Register), Value);
}

VOID
G6Delay(_In_ ULONG Microseconds)
{
    LARGE_INTEGER Delay;

    if (Microseconds < 1000)
        VideoPortStallExecution(Microseconds);
    else
    {
        Delay.QuadPart = -(LONGLONG)Microseconds * 10;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
    }
}

UCHAR
G6ReadSequencer(VOID)
{
    UCHAR Index = READ_PORT_UCHAR((PUCHAR)0x3c4);
    UCHAR Value;

    WRITE_PORT_UCHAR((PUCHAR)0x3c4, 1);
    Value = READ_PORT_UCHAR((PUCHAR)0x3c5);
    WRITE_PORT_UCHAR((PUCHAR)0x3c4, Index);
    return Value;
}

VOID
G6WriteSequencer(_In_ UCHAR Value)
{
    UCHAR Index = READ_PORT_UCHAR((PUCHAR)0x3c4);

    WRITE_PORT_UCHAR((PUCHAR)0x3c4, 1);
    WRITE_PORT_UCHAR((PUCHAR)0x3c5, Value);
    WRITE_PORT_UCHAR((PUCHAR)0x3c4, Index);
}

static BOOLEAN
G6Supported(_In_ USHORT Id)
{
    static const USHORT Ids[] = {0x0102, 0x0106, 0x010a, 0x010b, 0x0112, 0x0116, 0x0122, 0x0126};
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Ids); ++Index)
        if (Id == Ids[Index])
            return TRUE;
    return FALSE;
}

static BOOLEAN
G6Probe(_Inout_ PG6_DEVICE Device, _Out_ PPHYSICAL_ADDRESS Registers)
{
    PCI_COMMON_CONFIG Config;
    VIDEO_ACCESS_RANGE Ranges[12] = {0};
    ULONG Index, Host, Stolen;
    PULONG Bar;
    BOOLEAN Found = FALSE;

    Device->Stage = L"pci";
    if (VideoPortGetBusData(Device, PCIConfiguration, 0, &Config, 0, PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH)
        return FALSE;
    Device->DeviceId = Config.DeviceID;
    Device->Revision = Config.RevisionID;
    if (Config.VendorID != 0x8086 || !G6Supported(Config.DeviceID) || Config.BaseClass != PCI_CLASS_DISPLAY_CTLR ||
        !(Config.Command & PCI_ENABLE_MEMORY_SPACE))
        return FALSE;

    Device->Stage = L"pch";
    if (HalGetBusDataByOffset(PCIConfiguration, 0, 31, &Device->Bridge, 0, 4) != 4 ||
        ((Device->Bridge & 0xffe0ffff) != 0x1c408086 && (Device->Bridge & 0xffe0ffff) != 0x1e408086))
        return FALSE;

    Device->Stage = L"ggc";
    if (HalGetBusDataByOffset(PCIConfiguration, 0, 0, &Host, 0, 4) != 4 || (Host & 0xffff) != 0x8086 ||
        HalGetBusDataByOffset(PCIConfiguration, 0, 0, &Device->Ggc, 0x50, 2) != 2 ||
        ((Device->Ggc >> 8) & 3) == 0 || ((Device->Ggc >> 8) & 3) == 3)
        return FALSE;

    /* IGD mirrors the host bridge's 0xb0 stolen memory base at 0x5c. */
    Device->Stage = L"bdsm";
    if (VideoPortGetBusData(Device, PCIConfiguration, 0, &Stolen, 0x5c, 4) != 4 &&
        HalGetBusDataByOffset(PCIConfiguration, 0, 0, &Stolen, 0xb0, 4) != 4)
        return FALSE;
    Device->StolenBase = Stolen & 0xfff00000;
    Device->StolenSize = ((Device->Ggc >> 3) & 31) << 25;
    Device->Stage = L"bars";
    Bar = Config.u.type0.BaseAddresses;
    if ((Bar[0] & 7) != PCI_TYPE_64BIT || (Bar[2] & 7) != PCI_TYPE_64BIT)
        return FALSE;
    Registers->LowPart = Bar[0] & ~15u;
    Registers->HighPart = Bar[1];
    Device->Aperture.LowPart = Bar[2] & ~15u;
    Device->Aperture.HighPart = Bar[3];
    if (Registers->QuadPart <= 0 || Device->Aperture.QuadPart <= 0 ||
        Registers->QuadPart == Device->Aperture.QuadPart)
        return FALSE;

    Device->Stage = L"ranges";
    Device->ProbeError = VideoPortGetAccessRanges(Device, 0, NULL, RTL_NUMBER_OF(Ranges), Ranges, NULL, NULL, NULL);
    if (Device->ProbeError != NO_ERROR)
        return FALSE;

    /* The boot framebuffer can have live mappings. Never relocate it
     * behind the loader or map a BAR that disagrees with PnP. */
    for (Index = 0; Index < RTL_NUMBER_OF(Ranges); ++Index)
    {
        if (Ranges[Index].RangeInIoSpace)
            continue;
        if (Ranges[Index].RangeStart.QuadPart == Registers->QuadPart && Ranges[Index].RangeLength >= G6_MMIO_SIZE)
            Found = TRUE;
        if (Ranges[Index].RangeStart.QuadPart == Device->Aperture.QuadPart)
            Device->ApertureSize = Ranges[Index].RangeLength;
    }
    return Found && Device->ApertureSize >= 0x4000000 && Device->ApertureSize <= 0x20000000;
}

static VOID
G6Free(_Inout_ PG6_DEVICE Device, _In_ BOOLEAN Removed)
{
    Device->Ready = FALSE;
    if (Device->Backup)
        ExFreePoolWithTag(Device->Backup, G6_TAG);
    if (Device->Pixels)
    {
        while (Device->MappingCount)
        {
            VideoPortUnmapMemory(Device, Device->Pixels, NULL);
            --Device->MappingCount;
        }
        VideoPortFreeDeviceBase(Device, Device->Pixels);
    }
    if (!Removed && Device->PowerState == VideoPowerOn)
        G6UnmapPages(Device);
    if (Device->SavedPtes)
        ExFreePoolWithTag(Device->SavedPtes, G6_TAG);
    if (Device->Pages)
    {
        MmFreePagesFromMdl(Device->Pages);
        ExFreePool(Device->Pages);
    }
    if (Device->Registers)
        VideoPortFreeDeviceBase(Device, Device->Registers);
}

/* The aperture is a device BAR, but the GGTT points at previously
 * write-back system pages. Retire the CPU's zeroing writes before the
 * display engine takes ownership of these pages through its uncached PTEs. */
static BOOLEAN
G6PrepareDisplayPages(_In_ PMDL Pages)
{
    PUCHAR Address;
    ULONG Offset, LineSize;
    int Info[4];

    __cpuid(Info, 1);
    LineSize = ((Info[1] >> 8) & 0xFF) * 8;
    if (!(Info[3] & (1 << 19)) || !LineSize)
        return FALSE;

    Address = MmMapLockedPagesSpecifyCache(Pages, KernelMode, MmCached, NULL,
                                            FALSE, NormalPagePriority);
    if (!Address)
        return FALSE;

    for (Offset = 0; Offset < MmGetMdlByteCount(Pages); Offset += LineSize)
    {
#ifdef _MSC_VER
        _mm_clflush(Address + Offset);
#else
        __asm__ __volatile__("clflush %0" :: "m"(Address[Offset]) : "memory");
#endif
    }
    KeMemoryBarrier();
    MmUnmapLockedPages(Address, Pages);
    return TRUE;
}

static BOOLEAN
G6Allocate(_Inout_ PG6_DEVICE Device)
{
    PHYSICAL_ADDRESS Zero = {0}, High, Address;

    Device->Stage = L"pages";
    High.QuadPart = 0xfffffffffLL;
    Device->GttLength = Device->Length + G6_CUR_BYTES;
    Device->Pages = MmAllocatePagesForMdl(Zero, High, Zero, Device->GttLength);
    if (Device->Pages && MmGetMdlByteCount(Device->Pages) < Device->GttLength)
        Device->GttLength = Device->Length;
    if (!Device->Pages || MmGetMdlByteCount(Device->Pages) < Device->GttLength ||
        !G6PrepareDisplayPages(Device->Pages))
        return FALSE;
    Device->SavedPtes = ExAllocatePoolWithTag(NonPagedPool, Device->GttLength / PAGE_SIZE * sizeof(ULONG), G6_TAG);
    Device->Stage = L"ggtt";
    if (!Device->SavedPtes || !G6MapPages(Device, MmGetMdlPfnArray(Device->Pages)))
        return FALSE;
    Address.QuadPart = Device->Aperture.QuadPart + Device->Address;
    Device->Stage = L"aperture";
    Device->MappingFlags = VIDEO_MEMORY_SPACE_P6CACHE;
    Device->Pixels = VideoPortGetDeviceBase(Device, Address, Device->GttLength, Device->MappingFlags);
    if (!Device->Pixels)
    {
        Device->MappingFlags = 0;
        Device->Pixels = VideoPortGetDeviceBase(Device, Address, Device->GttLength, 0);
    }
    if (!Device->Pixels)
        return FALSE;
    VideoPortZeroDeviceMemory(Device->Pixels, Device->GttLength);
    return TRUE;
}

static VOID
G6Confirm(_Inout_ PG6_DEVICE Device)
{
    if (Device->Backup)
    {
        ExFreePoolWithTag(Device->Backup, G6_TAG);
        Device->Backup = NULL;
    }
}

static BOOLEAN
G6RestorePages(_Inout_ PG6_DEVICE Device)
{
    if (!G6InstallPages(Device, MmGetMdlPfnArray(Device->Pages)))
    {
        Device->Stage = L"ggtt";
        G6Report(Device, ERROR_DEVICE_REINITIALIZATION_NEEDED);
        return FALSE;
    }
    Device->Stage = L"ready";
    return TRUE;
}

static NTSTATUS
G6ReleaseDisplay(_Inout_ PG6_DEVICE Device)
{
    if (!G6SetMode(Device, G6_BOOT))
        return STATUS_IO_DEVICE_ERROR;
    G6UnmapPages(Device);
    return STATUS_SUCCESS;
}

static NTSTATUS
G6Switch(_Inout_ PG6_DEVICE Device, _In_ const BOOT_DISPLAY_SET *Set)
{
    if (Set->ModeIndex >= Device->Count || Device->Backup)
        return STATUS_INVALID_PARAMETER;
    if (Set->ConfirmTimeoutMs)
    {
        Device->Backup = ExAllocatePoolWithTag(PagedPool, Device->Length, G6_TAG);
        if (!Device->Backup)
            return STATUS_INSUFFICIENT_RESOURCES;
        Device->Previous = Device->Current;
        RtlCopyMemory(Device->Backup, Device->Pixels, Device->Length);
    }
    if (!G6SetMode(Device, Set->ModeIndex))
    {
        G6Confirm(Device);
        return STATUS_IO_DEVICE_ERROR;
    }
    VideoPortZeroDeviceMemory(Device->Pixels, Device->Length);
    return STATUS_SUCCESS;
}

static NTSTATUS
G6Rollback(_Inout_ PG6_DEVICE Device)
{
    if (!Device->Backup)
        return STATUS_INVALID_DEVICE_STATE;
    if (!G6SetMode(Device, Device->Previous))
        return STATUS_IO_DEVICE_ERROR;
    RtlCopyMemory(Device->Pixels, Device->Backup, Device->Length);
    G6Confirm(Device);
    return STATUS_SUCCESS;
}

static NTSTATUS
G6NativeRequest(_Inout_ PG6_DEVICE Device, _Inout_ BOOT_DISPLAY_REQUEST *Request)
{
    BOOT_DISPLAY_STATE *State = &Request->State;
    const BOOT_DISPLAY_UPDATE *Update = Request->Update;
    ULONG Index, Row, Pitch;
    NTSTATUS Status;

    if (Request->Operation == BootDisplayStop || Request->Operation == BootDisplayRemove)
    {
        if (Request->Operation == BootDisplayStop &&
            (!Device->Ready || (Device->Current != G6_BOOT && !G6SetMode(Device, G6_BOOT))))
        {
            /* Do not release backing pages while the plane can fetch them. */
            Device->Ready = FALSE;
            return STATUS_IO_DEVICE_ERROR;
        }
        G6Free(Device, Request->Operation == BootDisplayRemove);
        return STATUS_SUCCESS;
    }
    if (!Device->Ready)
        return STATUS_DEVICE_NOT_READY;
    if (Device->PowerState != VideoPowerOn)
    {
        /* Suspend already returned the panel to the firmware. A handle
         * closed in this interval must not reclaim the pipe on wake. */
        if (Request->Operation == BootDisplayRelease && Device->NativeOwner)
        {
            G6Confirm(Device);
            Device->NativeOwner = FALSE;
        }
        else if (Request->Operation == BootDisplayCloseAdapter && Device->Win32Owner)
        {
            Device->Win32Owner = FALSE;
            RtlZeroMemory(&Device->Cursor, sizeof(Device->Cursor));
        }
        else
            return STATUS_DEVICE_NOT_READY;
        Device->Resume = G6_BOOT;
        return STATUS_SUCCESS;
    }
    if (Request->Operation == BootDisplayCloseAdapter)
    {
        Device->Win32Owner = FALSE;
        RtlZeroMemory(&Device->Cursor, sizeof(Device->Cursor));
        return G6ReleaseDisplay(Device);
    }
    if (Device->Win32Owner || (!Device->NativeOwner && Request->Operation != BootDisplayAcquire &&
        Request->Operation != BootDisplayQuery && Request->Operation != BootDisplayEnumerate))
        return STATUS_DEVICE_BUSY;

    switch (Request->Operation)
    {
        case BootDisplayAcquire:
            if (Device->NativeOwner)
                return STATUS_DEVICE_BUSY;
            if (!G6RestorePages(Device))
                return STATUS_IO_DEVICE_ERROR;
            Device->NativeOwner = TRUE;
            return STATUS_SUCCESS;
        case BootDisplaySet:
            Status = G6Switch(Device, &Request->Set);
            if (!NT_SUCCESS(Status))
                return Status;
            break;
        case BootDisplayConfirm:
            if (!Device->Backup)
                return STATUS_INVALID_DEVICE_STATE;
            G6Confirm(Device);
            break;
        case BootDisplayRollback:
            Status = G6Rollback(Device);
            if (!NT_SUCCESS(Status))
                return Status;
            break;
        case BootDisplayRelease:
            if (Device->Backup)
                G6Rollback(Device);
            G6Confirm(Device);
            Device->NativeOwner = FALSE;
            return G6ReleaseDisplay(Device);
        case BootDisplayPresent:
            if (Device->Current >= Device->Count)
                return STATUS_DEVICE_NOT_READY;
            if (!Update || !Request->Pixels || !Update->Width || !Update->Height ||
                Update->X >= Device->Modes[Device->Current].Info.Width ||
                Update->Y >= Device->Modes[Device->Current].Info.Height ||
                Update->Width > Device->Modes[Device->Current].Info.Width - Update->X ||
                Update->Height > Device->Modes[Device->Current].Info.Height - Update->Y ||
                Update->Stride / sizeof(ULONG) < Update->Width)
                return STATUS_INVALID_PARAMETER;
            Pitch = G6Stride(Device->Modes[Device->Current].Info.Width);
            for (Row = 0; Row < Update->Height; ++Row)
                RtlCopyMemory(Device->Pixels + (Update->Y + Row) * Pitch + Update->X * 4,
                              Request->Pixels + Row * Update->Stride, Update->Width * 4);
            return STATUS_SUCCESS;
        case BootDisplayQuery:
        case BootDisplayEnumerate:
            break;
        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }

    Index = Request->Operation == BootDisplayEnumerate ? Request->Set.ModeIndex : Device->Current;
    /* Before acquisition, advertise the preferred mode without programming it. */
    if (Request->Operation == BootDisplayQuery && Index == G6_BOOT)
        Index = 0;
    if (Index >= Device->Count)
        return STATUS_INVALID_PARAMETER;
    State->Mode = Device->Modes[Index].Info;
    State->ModeCount = Device->Count;
    State->Stride = G6Stride(State->Mode.Width);
    State->Provider = BOOT_PROVIDER_INTELG6;
    State->Connector = Device->Connector;
    State->Pipe = Device->Pipe;
    State->FrameCounter = G6Read(Device, G6_PIPE_FRAME + Device->Pipe * 4096);
    return STATUS_SUCCESS;
}

static VOID NTAPI
G6Provider(_In_ PVOID Context, _Inout_ BOOT_DISPLAY_REQUEST *Request)
{
    PG6_DEVICE Device = Context;

    KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
    Request->Status = G6NativeRequest(Device, Request);
    KeReleaseMutex(&Device->Lock, FALSE);
}

static NTSTATUS
G6FormatStatus(_In_ PG6_DEVICE Device, _In_ ULONG ErrorCode, _Out_writes_z_(Count) PWSTR Text, _In_ SIZE_T Count)
{
    ULONG Power = 0, Control = 0, Pipe = 0, Trans = 0;
    WCHAR Failure[24] = {0};

    if (Device->Registers)
    {
        Power = G6Read(Device, G6_PP_STATUS);
        Control = G6Read(Device, G6_PP_CONTROL);
        Pipe = G6Read(Device, G6_PIPE_CONF + Device->Pipe * 4096);
        Trans = G6Read(Device, G6_TRANS + Device->Pipe * 4096);
    }
    if (Device->PteWanted)
        RtlStringCchPrintfW(Failure, RTL_NUMBER_OF(Failure), L" index=%lu", Device->PteIndex);
    return RtlStringCchPrintfW(Text, Count,
        L"%ls err=%08lx pci=%04x pch=%04lx ggc=%04x bdsm=%08lx mmio=%x:%08lx ap=%x:%08lx/%lx "
        L"port=%lu pipe=%lu conf=%08lx trans=%08lx pp=%08lx/%08lx modes=%lu %lux%lu ggtt=%lx/%lx "
        L"pte=%08lx/%08lx/%08lx/%08lx pass=%lu%ls",
        Device->Stage, ErrorCode, Device->DeviceId, Device->Bridge >> 16, Device->Ggc, Device->StolenBase,
        Device->Mmio.HighPart, Device->Mmio.LowPart, Device->Aperture.HighPart, Device->Aperture.LowPart,
        Device->ApertureSize, Device->Connector, Device->Pipe, Pipe, Trans, Power, Control,
        Device->Count, Device->Modes[0].Info.Width, Device->Modes[0].Info.Height, Device->Address, Device->Length,
        Device->PteFirst, Device->PteLast, Device->PteWanted, Device->PteRead, (ULONG)Device->GttPass, Failure);
}

static VOID
G6Report(_In_ PG6_DEVICE Device, _In_ ULONG ErrorCode)
{
    UNICODE_STRING Path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\intelg6\\Diagnostics");
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"Status");
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Text[320];
    HANDLE Key;
    NTSTATUS Status;

    if (!NT_SUCCESS(G6FormatStatus(Device, ErrorCode, Text, RTL_NUMBER_OF(Text))))
        return;
    VideoPortDebugPrint(Info, "intelg6: %S\n", Text);
    InitializeObjectAttributes(&Attributes, &Path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateKey(&Key, KEY_SET_VALUE, &Attributes, 0, NULL, REG_OPTION_VOLATILE, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = ZwSetValueKey(Key, &Name, 0, REG_SZ, Text, (wcslen(Text) + 1) * sizeof(WCHAR));
        ZwClose(Key);
    }
    if (!NT_SUCCESS(Status))
        VideoPortDebugPrint(Error, "intelg6: cannot save status (0x%lx)\n", Status);
}

static VP_STATUS NTAPI
G6FindAdapter(
    _In_ PVOID Context,
    _In_opt_ PVOID HwContext,
    _In_opt_ PWSTR Arguments,
    _Inout_ PVIDEO_PORT_CONFIG_INFO Config,
    _Out_ PUCHAR Again)
{
    PG6_DEVICE Device = Context;

    *Again = FALSE;
    RtlZeroMemory(Device, sizeof(*Device));
    KeInitializeMutex(&Device->Lock, 0);
    Device->Stage = L"safe-video";
    if (VideoPortIsBaseVideo())
        goto Failure;
    Device->Stage = L"bus";
    if (Config->AdapterInterfaceType != PCIBus || !G6Probe(Device, &Device->Mmio))
        goto Failure;

    Device->Stage = L"mmio";
    Device->PowerState = VideoPowerOn;
    Device->Registers = VideoPortGetDeviceBase(Device, Device->Mmio, G6_MMIO_SIZE, 0);
    if (!Device->Registers)
        goto Failure;
    Device->Stage = L"route";
    if (!G6Discover(Device) || !G6BuildModes(Device) || !G6Allocate(Device))
        goto Failure;

    Device->Stage = L"provider";
    Device->Ready = TRUE;
    Device->ProbeError = VideoPortRegisterDisplayProvider(Device, G6Provider);
    if (!NT_SUCCESS((NTSTATUS)Device->ProbeError))
        goto Failure;

    Device->Stage = L"ready";
    G6Report(Device, NO_ERROR);
    return NO_ERROR;

Failure:
    G6Report(Device, Device->ProbeError ? Device->ProbeError : ERROR_DEV_NOT_EXIST);
    G6Free(Device, FALSE);
    return ERROR_DEV_NOT_EXIST;
}

static BOOLEAN NTAPI
G6Initialize(_In_ PVOID Context)
{
    PG6_DEVICE Device = Context;
    BOOLEAN Available;

    KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
    Available = Device->Ready && Device->PowerState == VideoPowerOn && !Device->NativeOwner &&
                G6RestorePages(Device);
    if (Available)
        Device->Win32Owner = TRUE;
    KeReleaseMutex(&Device->Lock, FALSE);
    return Available;
}

static BOOLEAN NTAPI
G6ResetHw(_In_ PVOID Context, _In_ ULONG Columns, _In_ ULONG Rows)
{
    PG6_DEVICE Device = Context;

    if (Device->Ready && Device->Win32Owner && Device->Current != G6_BOOT &&
        Device->PowerState == VideoPowerOn && Device->Cursor.Width)
    {
        G6Write(Device, G6_CUR_CTL(Device->Pipe), 0);
        G6Write(Device, G6_CUR_BASE(Device->Pipe), 0);
    }
    /* INBV can invoke this at HIGH_LEVEL. The PCH sequencer needs a
     * sleeping thread, so leave emergency VGA recovery to the HAL. */
    return FALSE;
}

static VOID
G6ModeInfo(_In_ const BOOT_DISPLAY_MODE *Mode, _Out_ PVIDEO_MODE_INFORMATION Info)
{
    RtlZeroMemory(Info, sizeof(*Info));
    Info->Length = sizeof(*Info);
    Info->ModeIndex = Mode->ModeIndex;
    Info->VisScreenWidth = Mode->Width;
    Info->VisScreenHeight = Info->VideoMemoryBitmapHeight = Mode->Height;
    Info->ScreenStride = G6Stride(Mode->Width);
    Info->VideoMemoryBitmapWidth = Info->ScreenStride / 4;
    Info->Frequency = Mode->RefreshRate;
    Info->NumberOfPlanes = 1;
    Info->BitsPerPlane = 32;
    Info->RedMask = 0xff0000;
    Info->GreenMask = 0xff00;
    Info->BlueMask = 0xff;
    Info->NumberRedBits = Info->NumberGreenBits = Info->NumberBlueBits = 8;
    Info->AttributeFlags = VIDEO_MODE_GRAPHICS | VIDEO_MODE_COLOR | VIDEO_MODE_LINEAR | VIDEO_MODE_NO_OFF_SCREEN;
}

static VOID
G6ProgramCursor(_In_ PG6_DEVICE Device)
{
    const G6_CURSOR *Cursor = &Device->Cursor;
    const BOOT_DISPLAY_MODE *Mode = &Device->Modes[Device->Current].Info;
    LONG X = Cursor->X, Y = Cursor->Y;
    ULONG Position, Control = 0, Base = 0;

    /* The PRM requires at least one visible pixel. Keep the logical enable
     * state so a subsequent position update can bring the image back. */
    if (Cursor->Enabled && X > -(LONG)Cursor->Width && Y > -(LONG)Cursor->Height &&
        X < (LONG)Mode->Width && Y < (LONG)Mode->Height)
    {
        Position = (X < 0 ? 0x8000 - X : X) | ((ULONG)(Y < 0 ? 0x8000 - Y : Y) << 16);
        G6Write(Device, G6_CUR_POS(Device->Pipe), Position);
        Control = G6_CUR_ARGB;
        Base = Device->Address + Device->Length;
    }

    /* A base write arms the buffered position and control registers. */
    G6Write(Device, G6_CUR_CTL(Device->Pipe), Control);
    G6Write(Device, G6_CUR_BASE(Device->Pipe), Base);
    G6Read(Device, G6_CUR_BASE(Device->Pipe));
}

static VP_STATUS
G6PointerIoctl(_Inout_ PG6_DEVICE Device, _Inout_ PVIDEO_REQUEST_PACKET Packet)
{
    G6_CURSOR *Cursor = &Device->Cursor;
    PVIDEO_POINTER_CAPABILITIES Caps = Packet->OutputBuffer;
    PVIDEO_POINTER_ATTRIBUTES Attr;
    PVIDEO_POINTER_POSITION Position;
    ULONG Header = FIELD_OFFSET(VIDEO_POINTER_ATTRIBUTES, Pixels);
    ULONG Row, Bytes;

    if (!Device->PagesInstalled || Device->GttLength != Device->Length + G6_CUR_BYTES)
        return ERROR_INVALID_FUNCTION;

    if (Packet->IoControlCode == IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES)
    {
        if (Packet->OutputBufferLength < sizeof(*Caps))
            return ERROR_INSUFFICIENT_BUFFER;
        Caps->Flags = VIDEO_MODE_COLOR_POINTER | VIDEO_MODE_ASYNC_POINTER;
        Caps->MaxWidth = Caps->MaxHeight = G6_CUR_SIZE;
        Caps->HWPtrBitmapStart = Device->Length;
        Caps->HWPtrBitmapEnd = Device->GttLength - 1;
        Packet->StatusBlock->Information = sizeof(*Caps);
        return NO_ERROR;
    }

    if (Device->Current >= Device->Count)
        return ERROR_INVALID_FUNCTION;

    switch (Packet->IoControlCode)
    {
        case IOCTL_VIDEO_SET_POINTER_ATTR:
            Attr = Packet->InputBuffer;
            if (Packet->InputBufferLength < Header)
                return ERROR_INSUFFICIENT_BUFFER;
            if (Attr->Flags != VIDEO_MODE_COLOR_POINTER ||
                !Attr->Width || Attr->Width > G6_CUR_SIZE ||
                !Attr->Height || Attr->Height > G6_CUR_SIZE ||
                Attr->WidthInBytes != Attr->Width * 4)
                return ERROR_INVALID_PARAMETER;
            if (Packet->InputBufferLength < Header + Attr->Height * Attr->WidthInBytes)
                return ERROR_INSUFFICIENT_BUFFER;

            /* Retire the previous fetch before reusing the single image. */
            if (Cursor->Width)
            {
                Cursor->Enabled = FALSE;
                G6ProgramCursor(Device);
                if (!G6Frame(Device))
                    return ERROR_DEV_NOT_EXIST;
            }
            Cursor->Width = Attr->Width;
            Cursor->Height = Attr->Height;
            Cursor->X = Attr->Column;
            Cursor->Y = Attr->Row;
            Cursor->Enabled = !!Attr->Enable;
            RtlZeroMemory(Cursor->Image, sizeof(Cursor->Image));
            for (Row = 0; Row < Cursor->Height; ++Row)
                RtlCopyMemory(Cursor->Image[Row], Attr->Pixels + Row * Attr->WidthInBytes, Attr->WidthInBytes);
            RtlCopyMemory(Device->Pixels + Device->Length, Cursor->Image, G6_CUR_BYTES);
            KeMemoryBarrier();
            break;

        case IOCTL_VIDEO_QUERY_POINTER_ATTR:
            Attr = Packet->OutputBuffer;
            Bytes = Cursor->Width * 4;
            if (Packet->OutputBufferLength < Header + Bytes * Cursor->Height)
                return ERROR_INSUFFICIENT_BUFFER;
            Attr->Flags = VIDEO_MODE_COLOR_POINTER;
            Attr->Width = Cursor->Width;
            Attr->Height = Cursor->Height;
            Attr->WidthInBytes = Bytes;
            Attr->Column = Cursor->X;
            Attr->Row = Cursor->Y;
            Attr->Enable = Cursor->Enabled;
            for (Row = 0; Row < Cursor->Height; ++Row)
                RtlCopyMemory(Attr->Pixels + Row * Bytes, Cursor->Image[Row], Bytes);
            Packet->StatusBlock->Information = Header + Bytes * Cursor->Height;
            return NO_ERROR;

        case IOCTL_VIDEO_QUERY_POINTER_POSITION:
            Position = Packet->OutputBuffer;
            if (Packet->OutputBufferLength < sizeof(*Position))
                return ERROR_INSUFFICIENT_BUFFER;
            Position->Column = Cursor->X;
            Position->Row = Cursor->Y;
            Packet->StatusBlock->Information = sizeof(*Position);
            return NO_ERROR;

        case IOCTL_VIDEO_SET_POINTER_POSITION:
            Position = Packet->InputBuffer;
            if (Packet->InputBufferLength < sizeof(*Position))
                return ERROR_INSUFFICIENT_BUFFER;
            Cursor->X = Position->Column;
            Cursor->Y = Position->Row;
            break;

        case IOCTL_VIDEO_ENABLE_POINTER:
            if (!Cursor->Width)
                return ERROR_INVALID_FUNCTION;
            Cursor->Enabled = TRUE;
            break;

        case IOCTL_VIDEO_DISABLE_POINTER:
            Cursor->Enabled = FALSE;
            break;

        default:
            return ERROR_INVALID_FUNCTION;
    }

    G6ProgramCursor(Device);
    return NO_ERROR;
}

static VP_STATUS
G6Ioctl(_Inout_ PG6_DEVICE Device, _Inout_ PVIDEO_REQUEST_PACKET Packet)
{
    PVIDEO_NUM_MODES Count = Packet->OutputBuffer;
    PVIDEO_MODE_INFORMATION Modes = Packet->OutputBuffer;
    PVIDEO_MEMORY Memory = Packet->InputBuffer;
    PVIDEO_MEMORY_INFORMATION Mapping = Packet->OutputBuffer;
    PSTATUS_BLOCK Status = Packet->StatusBlock;
    ULONG Input = Packet->InputBufferLength, Output = Packet->OutputBufferLength;
    ULONG Index, Flags, Length;
    PHYSICAL_ADDRESS Address;
    PVOID Base;
    VP_STATUS Result;

    if (!Device->Ready || !Device->Win32Owner || Device->PowerState != VideoPowerOn)
        return ERROR_DEV_NOT_EXIST;

    switch (Packet->IoControlCode)
    {
        case IOCTL_VIDEO_QUERY_POINTER_CAPABILITIES:
        case IOCTL_VIDEO_SET_POINTER_ATTR:
        case IOCTL_VIDEO_QUERY_POINTER_ATTR:
        case IOCTL_VIDEO_SET_POINTER_POSITION:
        case IOCTL_VIDEO_QUERY_POINTER_POSITION:
        case IOCTL_VIDEO_ENABLE_POINTER:
        case IOCTL_VIDEO_DISABLE_POINTER:
            return G6PointerIoctl(Device, Packet);

        case IOCTL_VIDEO_QUERY_NUM_AVAIL_MODES:
            if (Output < sizeof(*Count))
                break;
            Count->NumModes = Device->Count;
            Count->ModeInformationLength = sizeof(*Modes);
            Status->Information = sizeof(*Count);
            return NO_ERROR;
        case IOCTL_VIDEO_QUERY_AVAIL_MODES:
            if (Output < Device->Count * sizeof(*Modes))
                break;
            for (Index = 0; Index < Device->Count; ++Index)
                G6ModeInfo(&Device->Modes[Index].Info, &Modes[Index]);
            Status->Information = Device->Count * sizeof(*Modes);
            return NO_ERROR;
        case IOCTL_VIDEO_QUERY_CURRENT_MODE:
            if (Output < sizeof(*Modes))
                break;
            if (Device->Current >= Device->Count)
                return ERROR_INVALID_FUNCTION;
            G6ModeInfo(&Device->Modes[Device->Current].Info, Modes);
            Status->Information = sizeof(*Modes);
            return NO_ERROR;
        case IOCTL_VIDEO_SET_CURRENT_MODE:
            if (Input < sizeof(VIDEO_MODE))
                break;
            Flags = ((PVIDEO_MODE)Packet->InputBuffer)->RequestedMode;
            Index = Flags & ~(VIDEO_MODE_MAP_MEM_LINEAR | VIDEO_MODE_NO_ZERO_MEMORY);
            if (Index >= Device->Count)
                return ERROR_INVALID_PARAMETER;
            if (!G6SetMode(Device, Index))
                return ERROR_DEV_NOT_EXIST;
            if (Device->Cursor.Width)
            {
                Device->Cursor.Enabled = FALSE;
                G6ProgramCursor(Device);
            }
            if (!(Flags & VIDEO_MODE_NO_ZERO_MEMORY))
                VideoPortZeroDeviceMemory(Device->Pixels, Device->Length);
            return NO_ERROR;
        case IOCTL_VIDEO_RESET_DEVICE:
            if (!G6SetMode(Device, G6_BOOT))
                return ERROR_DEV_NOT_EXIST;
            Device->Cursor.Enabled = FALSE;
            return NO_ERROR;
        case IOCTL_VIDEO_MAP_VIDEO_MEMORY:
            if (Input < sizeof(*Memory) || Output < sizeof(*Mapping))
                break;
            if (Memory->RequestedVirtualAddress)
                return ERROR_INVALID_PARAMETER;
            /* Retain the adapter's reference across DrvAssertMode. */
            Address.QuadPart = Device->Aperture.QuadPart + Device->Address;
            Length = Device->Length;
            Flags = Device->MappingFlags;
            Base = NULL;
            Result = VideoPortMapMemory(Device, Address, &Length, &Flags, &Base);
            if (Result != NO_ERROR)
                return Result;
            if (Base != Device->Pixels)
            {
                VideoPortUnmapMemory(Device, Base, NULL);
                return ERROR_INVALID_PARAMETER;
            }
            ++Device->MappingCount;
            Mapping->VideoRamBase = Mapping->FrameBufferBase = Base;
            Mapping->VideoRamLength = Mapping->FrameBufferLength = Length;
            Status->Information = sizeof(*Mapping);
            return NO_ERROR;
        case IOCTL_VIDEO_UNMAP_VIDEO_MEMORY:
            if (Input < sizeof(*Memory))
                break;
            if (Memory->RequestedVirtualAddress != Device->Pixels || !Device->MappingCount)
                return ERROR_INVALID_PARAMETER;
            --Device->MappingCount;
            return VideoPortUnmapMemory(Device, Device->Pixels, NULL);
        case IOCTL_VIDEO_QUERY_PUBLIC_ACCESS_RANGES:
            /* The software display driver needs no register access. */
            if (Output < sizeof(VIDEO_PUBLIC_ACCESS_RANGES))
                break;
            RtlZeroMemory(Packet->OutputBuffer, sizeof(VIDEO_PUBLIC_ACCESS_RANGES));
            Status->Information = sizeof(VIDEO_PUBLIC_ACCESS_RANGES);
            return NO_ERROR;
        case IOCTL_VIDEO_FREE_PUBLIC_ACCESS_RANGES:
            return NO_ERROR;
        case IOCTL_VIDEO_GET_CHILD_STATE:
            if (Output < sizeof(ULONG))
                break;
            *(PULONG)Packet->OutputBuffer = G6Connected(Device) ? VIDEO_CHILD_ACTIVE : 0;
            Status->Information = sizeof(ULONG);
            return NO_ERROR;
        default:
            return ERROR_INVALID_FUNCTION;
    }
    return ERROR_INSUFFICIENT_BUFFER;
}

static BOOLEAN NTAPI
G6StartIo(_In_ PVOID Context, _Inout_ PVIDEO_REQUEST_PACKET Packet)
{
    PG6_DEVICE Device = Context;

    KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
    Packet->StatusBlock->Information = 0;
    Packet->StatusBlock->Status = G6Ioctl(Device, Packet);
    KeReleaseMutex(&Device->Lock, FALSE);
    return TRUE;
}

static VP_STATUS NTAPI
G6GetPower(_In_ PVOID Context, _In_ ULONG Id, _Out_ PVIDEO_POWER_MANAGEMENT Power)
{
    PG6_DEVICE Device = Context;

    Power->Length = sizeof(*Power);
    Power->DPMSVersion = 0;
    Power->PowerState = Device->PowerState;
    return NO_ERROR;
}

static VP_STATUS NTAPI
G6SetPower(_In_ PVOID Context, _In_ ULONG Id, _In_ PVIDEO_POWER_MANAGEMENT Power)
{
    PG6_DEVICE Device = Context;
    VP_STATUS Status = NO_ERROR;
    PCI_COMMON_CONFIG Config;
    PULONG Bar = Config.u.type0.BaseAddresses;

    if (Power->PowerState < VideoPowerOn || Power->PowerState >= VideoPowerMaximum)
        return ERROR_INVALID_PARAMETER;
    KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
    if (!Device->Ready)
        Status = ERROR_DEV_NOT_EXIST;
    else if (Device->PowerState == VideoPowerOn && Power->PowerState != VideoPowerOn)
    {
        Device->Resume = (Device->NativeOwner || Device->Win32Owner) ? Device->Current : G6_BOOT;
        if (!G6SetMode(Device, G6_BOOT))
            Status = ERROR_DEVICE_REINITIALIZATION_NEEDED;
        else
            G6UnmapPages(Device);
    }
    else if (Device->PowerState != VideoPowerOn && Power->PowerState == VideoPowerOn)
    {
        /* The XDDM mapping must continue to refer to this same aperture. */
        if (VideoPortGetBusData(Device, PCIConfiguration, 0, &Config, 0, PCI_COMMON_HDR_LENGTH) != PCI_COMMON_HDR_LENGTH ||
            !(Config.Command & PCI_ENABLE_MEMORY_SPACE) ||
            Device->Mmio.LowPart != (Bar[0] & ~15u) || (ULONG)Device->Mmio.HighPart != Bar[1] ||
            Device->Aperture.LowPart != (Bar[2] & ~15u) || (ULONG)Device->Aperture.HighPart != Bar[3] ||
            ((Device->NativeOwner || Device->Win32Owner) && !G6RestorePages(Device)))
            Status = ERROR_DEVICE_REINITIALIZATION_NEEDED;
        else if (!G6SetMode(Device, Device->Resume))
        {
            if (Device->Ready)
                G6UnmapPages(Device);
            Status = ERROR_DEVICE_REINITIALIZATION_NEEDED;
        }
        else if (Device->Win32Owner && Device->Current != G6_BOOT && Device->Cursor.Enabled)
            G6ProgramCursor(Device);
    }
    if (Status == NO_ERROR)
        Device->PowerState = Power->PowerState;
    KeReleaseMutex(&Device->Lock, FALSE);
    return Status;
}

static VP_STATUS NTAPI
G6Child(
    _In_ PVOID Context,
    _In_ PVIDEO_CHILD_ENUM_INFO Info,
    _Out_ PVIDEO_CHILD_TYPE Type,
    _Out_ PUCHAR Descriptor,
    _Out_ PULONG Id,
    _Out_ PULONG Reserved)
{
    PG6_DEVICE Device = Context;

    if (!Info->ChildIndex)
        return VIDEO_ENUM_INVALID_DEVICE;
    *Reserved = 0;
    *Id = Info->ChildIndex;
    if (Info->ChildIndex == DISPLAY_ADAPTER_HW_ID)
        *Type = VideoChip;
    else if (Info->ChildIndex == 1)
    {
        KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
        if (!Device->Ready || Device->PowerState != VideoPowerOn || !G6Connected(Device))
        {
            KeReleaseMutex(&Device->Lock, FALSE);
            return VIDEO_ENUM_NO_MORE_DEVICES;
        }
        *Type = Monitor;
        if (Descriptor && Device->HasEdid && Info->ChildDescriptorSize >= sizeof(Device->Edid))
            RtlCopyMemory(Descriptor, Device->Edid, sizeof(Device->Edid));
        KeReleaseMutex(&Device->Lock, FALSE);
    }
    else
        return VIDEO_ENUM_NO_MORE_DEVICES;
    return VIDEO_ENUM_MORE_DEVICES;
}

ULONG NTAPI
DriverEntry(_In_ PVOID DriverObject, _In_ PVOID RegistryPath)
{
    VIDEO_HW_INITIALIZATION_DATA Init = {0};

    Init.HwInitDataSize = sizeof(Init);
    Init.AdapterInterfaceType = PCIBus;
    Init.HwDeviceExtensionSize = sizeof(G6_DEVICE);
    Init.HwFindAdapter = G6FindAdapter;
    Init.HwInitialize = G6Initialize;
    Init.HwStartIO = G6StartIo;
    Init.HwResetHw = G6ResetHw;
    Init.HwGetPowerState = G6GetPower;
    Init.HwSetPowerState = G6SetPower;
    Init.HwGetVideoChildDescriptor = G6Child;
    return VideoPortInitialize(DriverObject, RegistryPath, &Init, NULL);
}
