/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Driver Management Functions.
 * COPYRIGHT:   Copyright 1999 Boudewijn Dekker
 *              Copyright 1999-2019 Eric Kohl
 *              Copyright 2006 Filip Navara
 *              Copyright 2019 Hermes Belusca-Maito
 */

/* INCLUDES ******************************************************************/

#include "blue.h"
#include <ndk/inbvfuncs.h>

#define NDEBUG
#include <debug.h>

const UCHAR DefaultPalette[] =
{
    0, 0, 0,
    0, 0, 0xC0,
    0, 0xC0, 0,
    0, 0xC0, 0xC0,
    0xC0, 0, 0,
    0xC0, 0, 0xC0,
    0xC0, 0xC0, 0,
    0xC0, 0xC0, 0xC0,
    0x80, 0x80, 0x80,
    0, 0, 0xFF,
    0, 0xFF, 0,
    0, 0xFF, 0xFF,
    0xFF, 0, 0,
    0xFF, 0, 0xFF,
    0xFF, 0xFF, 0,
    0xFF, 0xFF, 0xFF
};

static PDEVICE_EXTENSION DisplayDevice;

/* INBV can call at HIGH_LEVEL. Defer recovery to the monitor or the next blit. */
static BOOLEAN
NTAPI
ScrResetDisplayParameters(
    _In_ ULONG Columns,
    _In_ ULONG Rows)
{
    DisplayDevice->Enabled = FALSE;
    return TRUE;
}

static VOID
ScrEnable(
    _Inout_ PDEVICE_EXTENSION DeviceExtension)
{
    DeviceExtension->Enabled = TRUE;
    InbvNotifyDisplayOwnershipLost(ScrResetDisplayParameters);
}

static VOID
ScrFlush(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN Redraw)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    ULONG Cursor = Screen->CursorY * Screen->Columns + Screen->CursorX;
    USHORT Top = DeviceExtension->WindowTop;

    if (!DeviceExtension->Enabled || !Screen->Cells)
        return;

    if (Screen->Unicode)
    {
#ifdef BLUE_VGA
        /* Planar graphics avoid the 256-glyph limit of a VGA text font. */
        if (!DeviceExtension->Frame.Base && !DeviceExtension->Planar)
        {
            DeviceExtension->Planar = TRUE;
            DeviceExtension->WindowRows = 480 / BLUE_FONT_HEIGHT;
            Redraw = TRUE;
        }
#endif
        if (DeviceExtension->Frame.Compact)
        {
            DeviceExtension->Frame.Compact = FALSE;
            DeviceExtension->WindowRows =
                DeviceExtension->VideoConfig.ScreenHeight / (BLUE_FONT_HEIGHT * DeviceExtension->Frame.Scale);
            Redraw = TRUE;
        }
    }

    if (Screen->CursorY < Top)
        Top = Screen->CursorY;
    else if (Screen->CursorY >= Top + DeviceExtension->WindowRows)
        Top = Screen->CursorY + 1 - DeviceExtension->WindowRows;
    if (Top != DeviceExtension->WindowTop)
    {
        ULONG i, Offset = Top * Screen->Columns;
        DeviceExtension->WindowTop = Top;
        for (i = 0; i < DeviceExtension->WindowRows * Screen->Columns; i++)
            Screen->Cells[Offset + i].Dirty = TRUE;
    }

    Screen->Cells[DeviceExtension->LastCursor].Dirty = TRUE;
    Screen->Cells[Cursor].Dirty = TRUE;
    DeviceExtension->LastCursor = Cursor;

    if (DeviceExtension->Frame.Base)
        ScrFlushFramebuffer(DeviceExtension, Redraw);
#ifdef BLUE_VGA
    else
        ScrFlushVga(DeviceExtension, Redraw);
#endif
}

static VOID
NTAPI
InbvMonitorThread(
    _In_ PVOID Context)
{
    PDEVICE_EXTENSION DeviceExtension = Context;
    LARGE_INTEGER Delay;

    /* INBV has no notification for release after a debugger break. */
    for (;;)
    {
        Delay.QuadPart = DeviceExtension->Enabled ? -10000000 : -1000000;
        KeDelayExecutionThread(KernelMode, FALSE, &Delay);
        KeWaitForSingleObject(&DeviceExtension->Lock, Executive, KernelMode, FALSE, NULL);
        if (!DeviceExtension->Screen.Cells)
        {
            DeviceExtension->Monitoring = FALSE;
            KeReleaseMutex(&DeviceExtension->Lock, FALSE);
            PsTerminateSystemThread(STATUS_SUCCESS);
            return;
        }
        if (!DeviceExtension->Enabled && !InbvCheckDisplayOwnership())
        {
            ScrEnable(DeviceExtension);
            ScrFlush(DeviceExtension, TRUE);
        }
        KeReleaseMutex(&DeviceExtension->Lock, FALSE);
    }
}

/* Query before changing INBV ownership, even on firmware-only systems. */
static NTSTATUS
ScrCheckOwnership(_Out_opt_ PCALLBACK_OBJECT *Provider)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(BOOT_DISPLAY_CALLBACK);
    OBJECT_ATTRIBUTES Attributes;
    BOOT_DISPLAY_REQUEST Request = {BootDisplayCheckOwnership};
    PCALLBACK_OBJECT Callback;
    NTSTATUS Status;

    if (Provider)
        *Provider = NULL;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ExCreateCallback(&Callback, &Attributes, FALSE, FALSE);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(Status))
        return Status;

    ExNotifyCallback(Callback, &Request, NULL);
    if (NT_SUCCESS(Request.Status) && Provider)
        *Provider = Callback;
    else
        ObDereferenceObject(Callback);
    return Request.Status;
}

static NTSTATUS
ScrProviderRequest(
    _In_ PDEVICE_EXTENSION Device,
    _Inout_ BOOT_DISPLAY_REQUEST *Request)
{
    Request->Status = STATUS_DEVICE_NOT_CONNECTED;
    if (Device->Provider)
        ExNotifyCallback(Device->Provider, Request, NULL);
    return Request->Status;
}

static NTSTATUS
ScrReleaseProvider(_Inout_ PDEVICE_EXTENSION Device)
{
    BOOT_DISPLAY_REQUEST Request = {BootDisplayRelease};
    NTSTATUS Status = STATUS_SUCCESS;

    if (Device->Provider)
    {
        Status = ScrProviderRequest(Device, &Request);
        ObDereferenceObject(Device->Provider);
        Device->Provider = NULL;
        Device->Deadline = 0;
        KeSetEvent(&Device->ModeEvent, IO_NO_INCREMENT, FALSE);
        ++Device->ModeGeneration;
    }
    return Status;
}

static NTSTATUS
ScrRestoreBootDisplay(_Inout_ PDEVICE_EXTENSION Device)
{
    NTSTATUS Status = ScrReleaseProvider(Device);

    if (NT_SUCCESS(Status) && Device->VideoConfig.BitsPerPixel)
    {
        Status = ScrMapFramebuffer(Device, TRUE);
        if (NT_SUCCESS(Status))
            return Status;
    }

    /* A VGA boot console or a failed remap has no linear pixel target. */
    Device->PixelMode = FALSE;
    Device->Enabled = FALSE;
    if (!InbvCheckDisplayOwnership())
    {
        InbvNotifyDisplayOwnershipLost(NULL);
        InbvAcquireDisplayOwnership();
    }
    return Status;
}

static NTSTATUS
ScrAcquireProvider(_Inout_ PDEVICE_EXTENSION Device, _Out_ BOOT_DISPLAY_INFO *Info)
{
    BOOT_DISPLAY_REQUEST Request = {BootDisplayAcquire};
    NTSTATUS Status;

    if (!Device->Provider)
        return STATUS_NOT_SUPPORTED;
    Status = ScrProviderRequest(Device, &Request);
    if (!NT_SUCCESS(Status))
    {
        ObDereferenceObject(Device->Provider);
        Device->Provider = NULL;
        return Status;
    }
    /* Claim the adapter before replacing INBV's current reset callback. */
    ScrEnable(Device);
    Device->PixelMode = TRUE;
    Request.Operation = BootDisplaySet;
    Status = ScrProviderRequest(Device, &Request);
    if (!NT_SUCCESS(Status))
    {
        ScrReleaseProvider(Device);
        return Status;
    }
    Device->Mode = Request.State.Mode;
    ++Device->ModeGeneration;
    Info->Width = Device->Mode.Width;
    Info->Height = Device->Mode.Height;
    return STATUS_SUCCESS;
}

/* The wait and the modeset both run at PASSIVE_LEVEL. A confirmation,
 * close or new deadline wakes the same waiter to recheck under Lock. */
static VOID NTAPI
ScrModeThread(_In_ PVOID Context)
{
    PDEVICE_EXTENSION Device = Context;
    LARGE_INTEGER Delay;
    BOOT_DISPLAY_REQUEST Request = {BootDisplayRollback};

    for (;;)
    {
        KeWaitForSingleObject(&Device->Lock, Executive, KernelMode, FALSE, NULL);
        if (!Device->Deadline)
            break;
        Delay.QuadPart = (LONGLONG)KeQueryInterruptTime() - Device->Deadline;
        if (Delay.QuadPart >= 0)
        {
            if (NT_SUCCESS(ScrProviderRequest(Device, &Request)))
            {
                Device->Mode = Request.State.Mode;
                ++Device->ModeGeneration;
            }
            else
            {
                ScrRestoreBootDisplay(Device);
            }
            Device->Deadline = 0;
            break;
        }
        KeClearEvent(&Device->ModeEvent);
        KeReleaseMutex(&Device->Lock, FALSE);
        KeWaitForSingleObject(&Device->ModeEvent, Executive, KernelMode, FALSE, &Delay);
    }
    Device->ModeThread = FALSE;
    KeReleaseMutex(&Device->Lock, FALSE);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS
ScrModeControl(
    _Inout_ PDEVICE_EXTENSION Device,
    _In_ ULONG Code,
    _Inout_ PVOID Buffer,
    _In_ ULONG InputLength,
    _In_ ULONG OutputLength,
    _Out_ PULONG_PTR Information)
{
    BOOT_DISPLAY_REQUEST Request = {BootDisplayQuery};
    BOOT_DISPLAY_STATE *State = &Request.State;
    PCM_FRAMEBUF_DEVICE_DATA Config = &Device->VideoConfig;
    OBJECT_ATTRIBUTES Attributes = RTL_CONSTANT_OBJECT_ATTRIBUTES(NULL, OBJ_KERNEL_HANDLE);
    HANDLE Thread;
    NTSTATUS Status;
    ULONG Length;

    if (!Device->PixelMode && Code != IOCTL_BOOT_DISPLAY_ENUM_MODE && Code != IOCTL_BOOT_DISPLAY_QUERY_MODE)
        return STATUS_INVALID_DEVICE_STATE;

    switch (Code)
    {
        case IOCTL_BOOT_DISPLAY_ENUM_MODE:
        case IOCTL_BOOT_DISPLAY_QUERY_MODE:
            Length = sizeof(*State);
            if (Code == IOCTL_BOOT_DISPLAY_ENUM_MODE)
            {
                if (InputLength < sizeof(ULONG))
                    return STATUS_INVALID_PARAMETER;
                Request.Operation = BootDisplayEnumerate;
                Request.Set.ModeIndex = *(PULONG)Buffer;
                Length = sizeof(State->Mode);
            }
            if (OutputLength < Length)
                return STATUS_BUFFER_TOO_SMALL;
            if (!Device->PixelMode)
            {
                /* Inspection must leave the text console and scanout intact. */
                PCALLBACK_OBJECT Callback;

                Status = ScrCheckOwnership(&Callback);
                if (!NT_SUCCESS(Status))
                    return Status;
                Request.Status = STATUS_DEVICE_NOT_CONNECTED;
                if (Callback)
                {
                    ExNotifyCallback(Callback, &Request, NULL);
                    ObDereferenceObject(Callback);
                }
                Status = Request.Status;
            }
            else if (Device->Provider)
                Status = ScrProviderRequest(Device, &Request);
            else
                Status = STATUS_DEVICE_NOT_CONNECTED;

            if (Status == STATUS_DEVICE_NOT_CONNECTED && !Device->Provider)
            {
                if (!Config->BitsPerPixel)
                    return Device->PixelMode ? STATUS_INVALID_DEVICE_STATE : STATUS_NOT_SUPPORTED;
                if (Request.Set.ModeIndex)
                    return STATUS_INVALID_PARAMETER;
                State->ModeCount = 1;
                State->Mode.Width = Config->ScreenWidth;
                State->Mode.Height = Config->ScreenHeight;
                State->Mode.BitsPerPixel = Config->BitsPerPixel;
                State->Mode.Flags = BOOT_MODE_FIRMWARE;
                State->Stride = Config->PixelsPerScanLine * ((Config->BitsPerPixel + 7) / 8);
            }
            else if (!NT_SUCCESS(Status))
                return Status;
            State->ModeGeneration = Device->ModeGeneration;
            State->Pending = Device->Deadline != 0;
            RtlCopyMemory(Buffer, State, Length);
            *Information = Length;
            return STATUS_SUCCESS;

        case IOCTL_BOOT_DISPLAY_SET_MODE:
            if (InputLength < sizeof(Request.Set))
                return STATUS_INVALID_PARAMETER;
            if (!Device->Provider)
                return STATUS_NOT_SUPPORTED;
            if (Device->Deadline)
                return STATUS_DEVICE_BUSY;
            Request.Operation = BootDisplaySet;
            Request.Set = *(BOOT_DISPLAY_SET *)Buffer;
            if (Request.Set.ConfirmTimeoutMs && !Device->ModeThread)
            {
                Status = PsCreateSystemThread(&Thread, 0, &Attributes, NULL, NULL, ScrModeThread, Device);
                if (!NT_SUCCESS(Status))
                    return Status;
                ZwClose(Thread);
                Device->ModeThread = TRUE;
            }
            Status = ScrProviderRequest(Device, &Request);
            if (NT_SUCCESS(Status))
            {
                Device->Mode = State->Mode;
                ++Device->ModeGeneration;
                if (Request.Set.ConfirmTimeoutMs)
                {
                    Device->Deadline = KeQueryInterruptTime() + (LONGLONG)Request.Set.ConfirmTimeoutMs * 10000;
                    KeSetEvent(&Device->ModeEvent, IO_NO_INCREMENT, FALSE);
                }
            }
            return Status;

        case IOCTL_BOOT_DISPLAY_CONFIRM_MODE:
            if (!Device->Deadline || (LONGLONG)KeQueryInterruptTime() >= Device->Deadline)
                return STATUS_INVALID_DEVICE_STATE;
            Request.Operation = BootDisplayConfirm;
            Status = ScrProviderRequest(Device, &Request);
            if (NT_SUCCESS(Status))
            {
                Device->Deadline = 0;
                KeSetEvent(&Device->ModeEvent, IO_NO_INCREMENT, FALSE);
            }
            return Status;

        case IOCTL_BOOT_DISPLAY_RESET_MODE:
            return Device->Provider ? ScrRestoreBootDisplay(Device) : STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static VOID
ScrDisable(
    _Inout_ PDEVICE_EXTENSION DeviceExtension)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;

    if (Screen->Cells || DeviceExtension->PixelMode)
    {
        DeviceExtension->Enabled = FALSE;
        ScrReleaseProvider(DeviceExtension);
        if (!InbvCheckDisplayOwnership())
        {
            InbvNotifyDisplayOwnershipLost(NULL);
            InbvAcquireDisplayOwnership();
        }
    }
    if (Screen->Cells)
        ExFreePoolWithTag(Screen->Cells, TAG_BLUE);
    if (DeviceExtension->VideoMemory)
        MmUnmapIoSpace(DeviceExtension->VideoMemory, DeviceExtension->VideoMemorySize);
    if (Screen->FontBitfield)
        ExFreePoolWithTag(Screen->FontBitfield, TAG_BLUE);

    DeviceExtension->VideoMemory = NULL;
    DeviceExtension->WindowTop = DeviceExtension->LastCursor = 0;
    DeviceExtension->WindowRows = 1;
    DeviceExtension->Planar = FALSE;
    DeviceExtension->PixelMode = FALSE;
    RtlZeroMemory(&DeviceExtension->Frame, sizeof(DeviceExtension->Frame));
    RtlZeroMemory(Screen, sizeof(*Screen));
    Screen->Columns = Screen->Rows = 1;
    Screen->CursorSize = 5;
    Screen->CursorVisible = TRUE;
    Screen->CharAttribute = BACKGROUND_BLUE | FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    Screen->Mode = ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT;
}

static NTSTATUS
ScrResetScreen(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN Enable)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    NTSTATUS Status;
    ULONG i, Rows, Count;

    if (Enable)
    {
        Status = ScrCheckOwnership(NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    ScrDisable(DeviceExtension);
    if (!Enable)
        return STATUS_SUCCESS;

    if (DeviceExtension->VideoConfig.BitsPerPixel)
        Status = ScrMapFramebuffer(DeviceExtension, FALSE);
#ifdef BLUE_VGA
    else
        Status = ScrMapVga(DeviceExtension);
#else
    else
        Status = STATUS_DEVICE_DOES_NOT_EXIST;
#endif
    if (!NT_SUCCESS(Status))
    {
        ScrDisable(DeviceExtension);
        return Status;
    }

    if (!DeviceExtension->Monitoring)
    {
        HANDLE Thread;
        OBJECT_ATTRIBUTES Attributes = RTL_CONSTANT_OBJECT_ATTRIBUTES(NULL, OBJ_KERNEL_HANDLE);
        Status = PsCreateSystemThread(&Thread, 0, &Attributes, NULL, NULL, InbvMonitorThread, DeviceExtension);
        if (!NT_SUCCESS(Status))
        {
            ScrDisable(DeviceExtension);
            return Status;
        }
        ZwClose(Thread);
        DeviceExtension->Monitoring = TRUE;
    }

    /* Reserve space for an 8x8 setup font on low-resolution displays. */
    Rows = Screen->Rows;
    if (DeviceExtension->Frame.Base && Rows < 50)
        Rows = min(50, DeviceExtension->VideoConfig.ScreenHeight / 8);
    Count = Rows * Screen->Columns;
    Screen->Cells = ExAllocatePoolWithTag(NonPagedPool, Count * sizeof(BLUE_CELL), TAG_BLUE);
    if (!Screen->Cells)
    {
        ScrDisable(DeviceExtension);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Screen->Cells, Count * sizeof(BLUE_CELL));
    for (i = 0; i < Count; i++)
    {
        Screen->Cells[i].Character = ' ';
        Screen->Cells[i].Attribute = Screen->CharAttribute;
    }

    ScrEnable(DeviceExtension);
    ScrFlush(DeviceExtension, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS
ScrAcquireDisplay(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _Out_ BOOT_DISPLAY_INFO *Info)
{
    PCALLBACK_OBJECT Callback;
    NTSTATUS Status = ScrCheckOwnership(&Callback);

    if (!NT_SUCCESS(Status))
        return Status;
    ScrDisable(DeviceExtension);
    DeviceExtension->Provider = Callback;
    Status = ScrAcquireProvider(DeviceExtension, Info);
    if (NT_SUCCESS(Status))
        return Status;
    if (Status == STATUS_DEVICE_NOT_CONNECTED)
        Status = STATUS_NOT_SUPPORTED;
    if (Status != STATUS_DEVICE_BUSY && DeviceExtension->VideoConfig.BitsPerPixel)
    {
        Status = ScrCheckOwnership(NULL);
        if (NT_SUCCESS(Status))
            Status = ScrMapFramebuffer(DeviceExtension, TRUE);
    }
    if (!NT_SUCCESS(Status))
    {
        ScrDisable(DeviceExtension);
        return Status;
    }

    DeviceExtension->PixelMode = TRUE;
    ScrEnable(DeviceExtension);
    ++DeviceExtension->ModeGeneration;
    Info->Width = DeviceExtension->VideoConfig.ScreenWidth;
    Info->Height = DeviceExtension->VideoConfig.ScreenHeight;
    return STATUS_SUCCESS;
}

static NTSTATUS
ScrUpdateDisplay(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ PIRP Irp,
    _In_ ULONG InputLength,
    _In_ ULONG OutputLength)
{
    const BOOT_DISPLAY_UPDATE *Update = Irp->AssociatedIrp.SystemBuffer;
    PCM_FRAMEBUF_DEVICE_DATA Config = &DeviceExtension->VideoConfig;
    ULONG Width = DeviceExtension->Provider ? DeviceExtension->Mode.Width : Config->ScreenWidth;
    ULONG Height = DeviceExtension->Provider ? DeviceExtension->Mode.Height : Config->ScreenHeight;
    ULONGLONG Length;
    PUCHAR Source;

    if (!DeviceExtension->PixelMode)
        return STATUS_INVALID_DEVICE_STATE;
    if (InputLength < sizeof(*Update) || !Update->Width || !Update->Height ||
        Update->X >= Width || Update->Y >= Height ||
        Update->Width > Width - Update->X || Update->Height > Height - Update->Y ||
        Update->Width > Update->Stride / sizeof(ULONG))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Length = (ULONGLONG)(Update->Height - 1) * Update->Stride + (ULONGLONG)Update->Width * sizeof(ULONG);
    if (!Irp->MdlAddress || Length > OutputLength || Length > MmGetMdlByteCount(Irp->MdlAddress))
        return STATUS_INVALID_BUFFER_SIZE;

    Source = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (!Source)
        return STATUS_INSUFFICIENT_RESOURCES;

    /* Pixel mode has no backing cells to redraw when the debugger releases the screen. */
    if (!DeviceExtension->Enabled)
    {
        if (InbvCheckDisplayOwnership())
            return STATUS_DEVICE_NOT_READY;
        ScrEnable(DeviceExtension);
    }
    if (DeviceExtension->Provider)
    {
        BOOT_DISPLAY_REQUEST Request = {BootDisplayPresent};
        Request.Update = Update;
        Request.Pixels = Source;
        return ScrProviderRequest(DeviceExtension, &Request);
    }
    return ScrBlitFramebuffer(DeviceExtension, Update, Source);
}

static DRIVER_DISPATCH ScrCreateClose;
static NTSTATUS
NTAPI
ScrCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PDEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;

    if (IoGetCurrentIrpStackLocation(Irp)->MajorFunction == IRP_MJ_CREATE)
        Irp->IoStatus.Information = FILE_OPENED;
    else
    {
        KeWaitForSingleObject(&DeviceExtension->Lock, Executive, KernelMode, FALSE, NULL);
        ScrDisable(DeviceExtension);
        KeReleaseMutex(&DeviceExtension->Lock, FALSE);
        Irp->IoStatus.Information = 0;
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static DRIVER_DISPATCH ScrWrite;
static NTSTATUS
NTAPI
ScrWrite(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PDEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status = STATUS_SUCCESS;

    Irp->IoStatus.Information = 0;
    KeWaitForSingleObject(&DeviceExtension->Lock, Executive, KernelMode, FALSE, NULL);
    if (DeviceExtension->PixelMode)
        Status = STATUS_INVALID_DEVICE_STATE;
    else if (DeviceExtension->Screen.Cells)
    {
        Irp->IoStatus.Information = ScrWriteText(
            &DeviceExtension->Screen, Irp->AssociatedIrp.SystemBuffer, Stack->Parameters.Write.Length, FALSE);
        ScrFlush(DeviceExtension, FALSE);
    }
    KeReleaseMutex(&DeviceExtension->Lock, FALSE);
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_VIDEO_INCREMENT);
    return Status;
}

static ULONG
ScrGetRange(
    _In_ PBLUE_SCREEN Screen,
    _In_ COORD Coord,
    _In_ ULONG Count,
    _Out_ PULONG Offset)
{
    if (!Screen->Cells || Coord.X < 0 || Coord.X >= Screen->Columns || Coord.Y < 0 || Coord.Y >= Screen->Rows)
    {
        *Offset = 0;
        return 0;
    }
    *Offset = Coord.Y * Screen->Columns + Coord.X;
    return min(Count, Screen->Rows * Screen->Columns - *Offset);
}

static NTSTATUS
ScrTransfer(
    _Inout_ PBLUE_SCREEN Screen,
    _Inout_ PIRP Irp,
    _In_ ULONG Code,
    _In_ ULONG InputLength,
    _In_ ULONG OutputLength)
{
    PVOID Input = Irp->AssociatedIrp.SystemBuffer;
    BOOLEAN Attribute = Code == IOCTL_CONSOLE_READ_OUTPUT_ATTRIBUTE || Code == IOCTL_CONSOLE_WRITE_OUTPUT_ATTRIBUTE;
    BOOLEAN Write = Code == IOCTL_CONSOLE_WRITE_OUTPUT_CHARACTER || Code == IOCTL_CONSOLE_WRITE_OUTPUT_ATTRIBUTE;
    ULONG Size = Attribute ? sizeof(USHORT) : sizeof(UCHAR);
    ULONG Offset, Count, i;
    COORD Coord;
    PUCHAR Data;

    if (Write && OutputLength < sizeof(COORD))
        return STATUS_INVALID_PARAMETER;
    if (!Write && InputLength < (Attribute ? sizeof(OUTPUT_ATTRIBUTE) : sizeof(OUTPUT_CHARACTER)))
        return STATUS_INVALID_PARAMETER;
    if (!OutputLength)
        return STATUS_SUCCESS;

    Data = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (!Data)
        return STATUS_INSUFFICIENT_RESOURCES;

    if (Write)
    {
        /* METHOD_IN_DIRECT writes start with a coordinate in the MDL. */
        RtlCopyMemory(&Coord, Data, sizeof(Coord));
        Data += sizeof(Coord);
        OutputLength -= sizeof(Coord);
    }
    else
    {
        Coord = Attribute ? ((POUTPUT_ATTRIBUTE)Input)->dwCoord : ((POUTPUT_CHARACTER)Input)->dwCoord;
    }

    Count = ScrGetRange(Screen, Coord, OutputLength / Size, &Offset);
    for (i = 0; i < Count; i++)
    {
        PBLUE_CELL Cell = &Screen->Cells[Offset + i];
        if (!Write)
        {
            if (Attribute)
            {
                USHORT Value = Cell->Attribute;
                RtlCopyMemory(Data + i * Size, &Value, sizeof(Value));
            }
            else
                Data[i] = Cell->Character;
        }
        else if (Attribute)
        {
            Cell->Attribute = Data[i * Size];
            Cell->Dirty = TRUE;
        }
        else
            ScrSetByte(Screen, Offset + i, Data[i]);
    }

    Irp->IoStatus.Information = Count * Size;
    return STATUS_SUCCESS;
}

static NTSTATUS
ScrDraw(
    _Inout_ PBLUE_SCREEN Screen,
    _Inout_ PIRP Irp,
    _In_ ULONG Length)
{
    CONSOLE_DRAW Draw;
    PUCHAR Data;
    ULONG X, Y, Offset;

    if (Length < sizeof(Draw))
        return STATUS_INVALID_PARAMETER;
    Data = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (!Data)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(&Draw, Data, sizeof(Draw));
    Data += sizeof(Draw);
    if ((Length - sizeof(Draw)) / 2 < (ULONG)Draw.SizeX * Draw.SizeY)
        return STATUS_INVALID_BUFFER_SIZE;

    Screen->CursorX = min(Draw.CursorX, Screen->Columns - 1);
    Screen->CursorY = min(Draw.CursorY, Screen->Rows - 1);
    if (!Screen->Cells || Draw.X + Draw.SizeX > Screen->Columns || Draw.Y + Draw.SizeY > Screen->Rows)
        return STATUS_SUCCESS;

    for (Y = 0; Y < Draw.SizeY; Y++)
    {
        Offset = (Draw.Y + Y) * Screen->Columns + Draw.X;
        for (X = 0; X < Draw.SizeX; X++)
        {
            ScrSetByte(Screen, Offset + X, *Data++);
            Screen->Cells[Offset + X].Attribute = *Data++;
        }
    }
    return STATUS_SUCCESS;
}

static DRIVER_DISPATCH ScrIoControl;
static NTSTATUS
NTAPI
ScrIoControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PDEVICE_EXTENSION DeviceExtension = DeviceObject->DeviceExtension;
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = Stack->Parameters.DeviceIoControl.IoControlCode;
    ULONG InputLength = Stack->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutputLength = Stack->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    PCONSOLE_SCREEN_BUFFER_INFO Info = Buffer;
    PCONSOLE_CURSOR_INFO Cursor = Buffer;
    PCONSOLE_MODE Mode = Buffer;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    BOOLEAN Redraw = FALSE, Flush = FALSE;

    Irp->IoStatus.Information = 0;
    KeWaitForSingleObject(&DeviceExtension->Lock, Executive, KernelMode, FALSE, NULL);
    if (Code >= IOCTL_BOOT_DISPLAY_ENUM_MODE && Code <= IOCTL_BOOT_DISPLAY_RESET_MODE)
    {
        Status = ScrModeControl(DeviceExtension, Code, Buffer, InputLength, OutputLength, &Irp->IoStatus.Information);
        goto Complete;
    }
    if (DeviceExtension->PixelMode && Code != IOCTL_BOOT_DISPLAY_ACQUIRE &&
        Code != IOCTL_BOOT_DISPLAY_UPDATE && Code != IOCTL_CONSOLE_RESET_SCREEN)
    {
        Status = STATUS_INVALID_DEVICE_STATE;
        goto Complete;
    }

    switch (Code)
    {
        case IOCTL_BOOT_DISPLAY_ACQUIRE:
            if (OutputLength < sizeof(BOOT_DISPLAY_INFO))
            {
                Status = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            Status = ScrAcquireDisplay(DeviceExtension, Buffer);
            if (NT_SUCCESS(Status))
                Irp->IoStatus.Information = sizeof(BOOT_DISPLAY_INFO);
            break;

        case IOCTL_BOOT_DISPLAY_UPDATE:
            Status = ScrUpdateDisplay(DeviceExtension, Irp, InputLength, OutputLength);
            break;

        case IOCTL_CONSOLE_RESET_SCREEN:
            if (InputLength >= sizeof(ULONG))
                Status = ScrResetScreen(DeviceExtension, !!*(PULONG)Buffer);
            break;

        case IOCTL_CONSOLE_WRITE_UNICODE:
            if (InputLength % sizeof(WCHAR))
                break;
            if (!Screen->Cells)
            {
                Status = STATUS_DEVICE_NOT_READY;
                break;
            }
            if (InputLength)
            {
                ScrWriteText(Screen, Buffer, InputLength, TRUE);
                Flush = TRUE;
            }
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_GET_SCREEN_BUFFER_INFO:
            if (OutputLength < sizeof(*Info))
                break;
            RtlZeroMemory(Info, sizeof(*Info));
            Info->dwSize.X = Screen->Columns;
            Info->dwSize.Y = Screen->Rows;
            Info->dwCursorPosition.X = Screen->CursorX;
            Info->dwCursorPosition.Y = Screen->CursorY;
            Info->wAttributes = Screen->CharAttribute;
            Info->srWindow.Top = DeviceExtension->WindowTop;
            Info->srWindow.Right = Screen->Columns - 1;
            Info->srWindow.Bottom = DeviceExtension->WindowTop + DeviceExtension->WindowRows - 1;
            Info->dwMaximumWindowSize.X = Screen->Columns;
            Info->dwMaximumWindowSize.Y = DeviceExtension->WindowRows;
            Irp->IoStatus.Information = sizeof(*Info);
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_SET_SCREEN_BUFFER_INFO:
            if (InputLength < sizeof(*Info) || Info->dwCursorPosition.X < 0 ||
                Info->dwCursorPosition.X >= Screen->Columns || Info->dwCursorPosition.Y < 0 ||
                Info->dwCursorPosition.Y >= Screen->Rows)
                break;
            Screen->CharAttribute = Info->wAttributes;
            Screen->CursorX = Info->dwCursorPosition.X;
            Screen->CursorY = Info->dwCursorPosition.Y;
            Flush = TRUE;
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_GET_CURSOR_INFO:
            if (OutputLength < sizeof(*Cursor))
                break;
            Cursor->dwSize = Screen->CursorSize;
            Cursor->bVisible = Screen->CursorVisible;
            Irp->IoStatus.Information = sizeof(*Cursor);
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_SET_CURSOR_INFO:
            if (InputLength < sizeof(*Cursor))
                break;
            Screen->CursorSize = min(Cursor->dwSize, 100);
            Screen->CursorVisible = Cursor->bVisible;
            Flush = TRUE;
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_GET_MODE:
            if (OutputLength < sizeof(*Mode))
                break;
            Mode->dwMode = Screen->Mode;
            Irp->IoStatus.Information = sizeof(*Mode);
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_SET_MODE:
            if (InputLength < sizeof(*Mode))
                break;
            Screen->Mode = Mode->dwMode;
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_SET_TEXT_ATTRIBUTE:
            if (InputLength < sizeof(USHORT))
                break;
            Screen->CharAttribute = *(PUSHORT)Buffer;
            Status = STATUS_SUCCESS;
            break;

        case IOCTL_CONSOLE_FILL_OUTPUT_ATTRIBUTE:
        {
            POUTPUT_ATTRIBUTE Fill = Buffer;
            ULONG Offset, i;

            if (InputLength < sizeof(*Fill) || OutputLength < sizeof(*Fill))
                break;
            Fill->dwTransfered = ScrGetRange(Screen, Fill->dwCoord, Fill->nLength, &Offset);
            for (i = 0; i < Fill->dwTransfered; i++)
            {
                Screen->Cells[Offset + i].Attribute = Fill->wAttribute;
                Screen->Cells[Offset + i].Dirty = TRUE;
            }
            Irp->IoStatus.Information = sizeof(*Fill);
            Flush = TRUE;
            Status = STATUS_SUCCESS;
            break;
        }

        case IOCTL_CONSOLE_FILL_OUTPUT_CHARACTER:
        {
            POUTPUT_CHARACTER Fill = Buffer;
            ULONG Offset, i;

            if (InputLength < sizeof(*Fill) || OutputLength < sizeof(*Fill))
                break;
            Fill->dwTransfered = ScrGetRange(Screen, Fill->dwCoord, Fill->nLength, &Offset);
            for (i = 0; i < Fill->dwTransfered; i++)
                ScrSetByte(Screen, Offset + i, Fill->cCharacter);
            Irp->IoStatus.Information = sizeof(*Fill);
            Flush = TRUE;
            Status = STATUS_SUCCESS;
            break;
        }

        case IOCTL_CONSOLE_READ_OUTPUT_ATTRIBUTE:
        case IOCTL_CONSOLE_WRITE_OUTPUT_ATTRIBUTE:
        case IOCTL_CONSOLE_READ_OUTPUT_CHARACTER:
        case IOCTL_CONSOLE_WRITE_OUTPUT_CHARACTER:
            Status = ScrTransfer(Screen, Irp, Code, InputLength, OutputLength);
            Flush = Code == IOCTL_CONSOLE_WRITE_OUTPUT_ATTRIBUTE || Code == IOCTL_CONSOLE_WRITE_OUTPUT_CHARACTER;
            break;

        case IOCTL_CONSOLE_DRAW:
            Status = ScrDraw(Screen, Irp, OutputLength);
            Flush = TRUE;
            break;

        case IOCTL_CONSOLE_LOADFONT:
            if (InputLength < 256 * 8)
                break;
            if (!Screen->FontBitfield)
                Screen->FontBitfield = ExAllocatePoolWithTag(NonPagedPool, 256 * 8, TAG_BLUE);
            if (!Screen->FontBitfield)
            {
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            RtlCopyMemory(Screen->FontBitfield, Buffer, 256 * 8);
            if (DeviceExtension->Frame.Base && !Screen->Unicode && Screen->Rows < 50)
            {
                DeviceExtension->Frame.Compact = TRUE;
                Screen->Rows = min(50, DeviceExtension->VideoConfig.ScreenHeight / 8);
                DeviceExtension->WindowRows = Screen->Rows;
            }
            Redraw = Flush = TRUE;
            Status = STATUS_SUCCESS;
            break;

        default:
            Status = STATUS_NOT_IMPLEMENTED;
            break;
    }

    if (NT_SUCCESS(Status) && Flush)
        ScrFlush(DeviceExtension, Redraw);
Complete:
    KeReleaseMutex(&DeviceExtension->Lock, FALSE);

    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_VIDEO_INCREMENT);
    return Status;
}

static DRIVER_DISPATCH ScrDispatch;
static NTSTATUS
NTAPI
ScrDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp)
{
    PIO_STACK_LOCATION stk = IoGetCurrentIrpStackLocation(Irp);

    UNREFERENCED_PARAMETER(DeviceObject);

    DPRINT1("ScrDispatch(0x%p): stk->MajorFunction = %lu UNIMPLEMENTED\n",
            DeviceObject, stk->MajorFunction);

    Irp->IoStatus.Status = STATUS_NOT_IMPLEMENTED;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_IMPLEMENTED;
}

/*
 * Module entry point
 */
NTSTATUS
NTAPI
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath)
{
    NTSTATUS Status;
    PDEVICE_OBJECT DeviceObject;
    UNICODE_STRING DeviceName = RTL_CONSTANT_STRING(L"\\Device\\BlueScreen");
    UNICODE_STRING SymlinkName = RTL_CONSTANT_STRING(L"\\??\\BlueScreen");

    DPRINT("Screen Driver 0.0.6\n");

    DriverObject->MajorFunction[IRP_MJ_CREATE] = ScrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP] = ScrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]  = ScrCreateClose;
    DriverObject->MajorFunction[IRP_MJ_READ]   = ScrDispatch;
    DriverObject->MajorFunction[IRP_MJ_WRITE]  = ScrWrite;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ScrIoControl;

    Status = IoCreateDevice(DriverObject,
                            sizeof(DEVICE_EXTENSION),
                            &DeviceName,
                            FILE_DEVICE_SCREEN,
                            FILE_DEVICE_SECURE_OPEN,
                            TRUE,
                            &DeviceObject);
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    Status = IoCreateSymbolicLink(&SymlinkName, &DeviceName);
    if (NT_SUCCESS(Status))
    {
        DisplayDevice = DeviceObject->DeviceExtension;
        KeInitializeMutex(&DisplayDevice->Lock, 0);
        KeInitializeEvent(&DisplayDevice->ModeEvent, NotificationEvent, FALSE);
        ScrDisable(DisplayDevice);
        ScrFindFramebuffer(DisplayDevice);
        DeviceObject->Flags |= DO_BUFFERED_IO;
        DeviceObject->Flags &= ~DO_DEVICE_INITIALIZING;
    }
    else
    {
        IoDeleteDevice(DeviceObject);
    }
    return Status;
}

/* EOF */
