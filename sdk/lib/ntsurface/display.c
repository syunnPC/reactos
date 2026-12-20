/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Present software-composited regions to the boot display
 */

#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/drivers/blue/display.h>
#include <reactos/libs/ntdisplay.h>
#include <reactos/subsys/surface.h>

NTSTATUS NTAPI
NtDisplayOpen(PNT_DISPLAY Display)
{
    return NtDisplayOpenEx(Display, NULL, FALSE);
}

NTSTATUS NTAPI
NtDisplayOpenEx(_Out_ PNT_DISPLAY Display, _In_opt_ HANDLE Screen, _In_ BOOLEAN QueryOnly)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\BlueScreen");
    OBJECT_ATTRIBUTES Attributes;
    BOOT_DISPLAY_INFO Info;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    RtlZeroMemory(Display, sizeof(*Display));
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (Screen)
        Status = NtDuplicateObject(NtCurrentProcess(), Screen, NtCurrentProcess(), &Display->Handle,
                                   0, 0, DUPLICATE_SAME_ACCESS);
    else
        Status = NtOpenFile(&Display->Handle, GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Io, 0,
                            FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status) || QueryOnly)
        return Status;
    Status = NtDeviceIoControlFile(Display->Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_ACQUIRE,
                                   NULL, 0, &Info, sizeof(Info));
    if (NT_SUCCESS(Status))
    {
        if (Io.Information != sizeof(Info) || !SurfaceValidSize(Info.Width, Info.Height) ||
            Info.Width > MAXULONG / sizeof(ULONG) / Info.Height)
            Status = STATUS_INVALID_BUFFER_SIZE;
        else
        {
            Display->Image.Width = Display->Image.Pitch = Info.Width;
            Display->Image.Height = Info.Height;
            Display->Image.Pixels = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY,
                                                    (SIZE_T)Info.Width * Info.Height * sizeof(ULONG));
            if (!Display->Image.Pixels)
                Status = STATUS_NO_MEMORY;
        }
    }
    if (!NT_SUCCESS(Status))
        NtDisplayClose(Display);
    return Status;
}

NTSTATUS NTAPI
NtDisplayPresent(PNT_DISPLAY Display, const NT_SURFACE_RECT *Damage)
{
    NT_COMPOSE_IMAGE *Image = &Display->Image;
    NT_SURFACE_RECT Full = {0, 0, Image->Width, Image->Height};
    BOOT_DISPLAY_UPDATE Update;
    IO_STATUS_BLOCK Io;
    ULONG Length;
    PULONG Start;

    if (!Damage)
        Damage = &Full;
    if (!Image->Pixels || !SurfaceValidDamage(Image->Width, Image->Height, Damage) ||
        Image->Pitch < Image->Width || Image->Pitch > MAXULONG / sizeof(ULONG) / Image->Height)
        return STATUS_INVALID_PARAMETER;
    Update.X = Damage->X;
    Update.Y = Damage->Y;
    Update.Width = Damage->Width;
    Update.Height = Damage->Height;
    Update.Stride = Image->Pitch * sizeof(ULONG);
    Start = Image->Pixels + (SIZE_T)Update.Y * Image->Pitch + Update.X;
    Length = (Update.Height - 1) * Update.Stride + Update.Width * sizeof(ULONG);
    return NtDeviceIoControlFile(Display->Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_UPDATE,
                                 &Update, sizeof(Update), Start, Length);
}

VOID NTAPI
NtDisplayClose(PNT_DISPLAY Display)
{
    if (Display->Handle)
        NtClose(Display->Handle);
    if (Display->Image.Pixels)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Display->Image.Pixels);
    RtlZeroMemory(Display, sizeof(*Display));
}

static NTSTATUS
DisplayControl(
    _In_ PNT_DISPLAY Display,
    _In_ ULONG Code,
    _In_opt_ PVOID Input,
    _In_ ULONG InputLength,
    _Out_opt_ PVOID Output,
    _In_ ULONG OutputLength)
{
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    Status = NtDeviceIoControlFile(Display->Handle, NULL, NULL, NULL, &Io, Code,
                                   Input, InputLength, Output, OutputLength);
    if (NT_SUCCESS(Status) && Io.Information != OutputLength)
        return STATUS_INVALID_BUFFER_SIZE;
    return Status;
}

NTSTATUS NTAPI
NtDisplayEnumMode(_In_ PNT_DISPLAY Display, _In_ ULONG Index, _Out_ BOOT_DISPLAY_MODE *Mode)
{
    return DisplayControl(Display, IOCTL_BOOT_DISPLAY_ENUM_MODE, &Index, sizeof(Index), Mode, sizeof(*Mode));
}

static NTSTATUS
DisplayAllocateImage(_In_ const BOOT_DISPLAY_MODE *Mode, _Out_ NT_COMPOSE_IMAGE *Image)
{
    if (!SurfaceValidSize(Mode->Width, Mode->Height) || Mode->Width > MAXULONG / sizeof(ULONG) / Mode->Height)
        return STATUS_INVALID_BUFFER_SIZE;
    Image->Width = Image->Pitch = Mode->Width;
    Image->Height = Mode->Height;
    Image->Pixels = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY,
                                    (SIZE_T)Mode->Width * Mode->Height * sizeof(ULONG));
    return Image->Pixels ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

NTSTATUS NTAPI
NtDisplayQueryMode(_Inout_ PNT_DISPLAY Display, _Out_ BOOT_DISPLAY_STATE *State)
{
    NT_COMPOSE_IMAGE Image;
    NTSTATUS Status;

    Status = DisplayControl(Display, IOCTL_BOOT_DISPLAY_QUERY_MODE, NULL, 0, State, sizeof(*State));
    if (!NT_SUCCESS(Status) || !Display->Image.Pixels ||
        (State->Mode.Width == Display->Image.Width && State->Mode.Height == Display->Image.Height))
        return Status;

    Status = DisplayAllocateImage(&State->Mode, &Image);
    if (NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Display->Image.Pixels);
        Display->Image = Image;
    }
    return Status;
}

NTSTATUS NTAPI
NtDisplaySetMode(_Inout_ PNT_DISPLAY Display, _In_ ULONG Index, _In_ ULONG ConfirmTimeoutMs)
{
    BOOT_DISPLAY_SET Set = {Index, ConfirmTimeoutMs};
    BOOT_DISPLAY_MODE Mode;
    NT_COMPOSE_IMAGE Image;
    NTSTATUS Status;

    Status = NtDisplayEnumMode(Display, Index, &Mode);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = DisplayAllocateImage(&Mode, &Image);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = DisplayControl(Display, IOCTL_BOOT_DISPLAY_SET_MODE, &Set, sizeof(Set), NULL, 0);
    if (NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Display->Image.Pixels);
        Display->Image = Image;
    }
    else
        RtlFreeHeap(RtlGetProcessHeap(), 0, Image.Pixels);
    return Status;
}

NTSTATUS NTAPI
NtDisplayConfirmMode(_In_ PNT_DISPLAY Display)
{
    return DisplayControl(Display, IOCTL_BOOT_DISPLAY_CONFIRM_MODE, NULL, 0, NULL, 0);
}

NTSTATUS NTAPI
NtDisplayResetMode(_Inout_ PNT_DISPLAY Display)
{
    BOOT_DISPLAY_STATE State;
    NTSTATUS Status = DisplayControl(Display, IOCTL_BOOT_DISPLAY_RESET_MODE, NULL, 0, NULL, 0);

    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDisplayQueryMode(Display, &State);
    if (Status == STATUS_INVALID_DEVICE_STATE)
    {
        /* A legacy VGA boot console has no linear image after reset. */
        RtlFreeHeap(RtlGetProcessHeap(), 0, Display->Image.Pixels);
        RtlZeroMemory(&Display->Image, sizeof(Display->Image));
        return STATUS_SUCCESS;
    }
    return Status;
}
