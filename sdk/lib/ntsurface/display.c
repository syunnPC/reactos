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
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\BlueScreen");
    OBJECT_ATTRIBUTES Attributes;
    BOOT_DISPLAY_INFO Info;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    RtlZeroMemory(Display, sizeof(*Display));
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&Display->Handle, GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Io, 0, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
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
