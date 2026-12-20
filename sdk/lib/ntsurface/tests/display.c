/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Boot display ownership and rectangular updates
 */

#include <reactos/libs/ntdisplay.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <stdlib.h>
#include <winbase.h>
#include <wincon.h>
#include <reactos/drivers/blue/display.h>
#include <reactos/drivers/blue/ntddblue.h>
#include <reactos/drivers/blue/ntconio.h>

#define Check(Condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(Condition))                                                                                              \
            NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)(0xC0000000 | __LINE__));                                 \
    } while (0)

static NTSTATUS
UpdatePixels(HANDLE Handle, BOOT_DISPLAY_UPDATE *Update, ULONG Length)
{
    ULONG Pixels[4] = {0};
    IO_STATUS_BLOCK Io;

    return NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_UPDATE,
                                 Update, sizeof(*Update), Pixels, Length);
}

static VOID
TestControls(PNT_DISPLAY Display)
{
    HANDLE Handle = Display->Handle;
    BOOT_DISPLAY_UPDATE Update = {0, 0, 2, 2, 8};
    BOOT_DISPLAY_INFO Info;
    IO_STATUS_BLOCK Io;
    ULONG Enable = TRUE;
    WCHAR Text = L'A';

    Check(NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_ACQUIRE,
                                NULL, 0, &Info, sizeof(Info) - 1) == STATUS_BUFFER_TOO_SMALL);
    Check(NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_UPDATE,
                                &Update, sizeof(Update) - 1, NULL, 0) == STATUS_INVALID_PARAMETER);
    Check(UpdatePixels(Handle, &Update, 0) == STATUS_INVALID_BUFFER_SIZE);
    Check(UpdatePixels(Handle, &Update, 15) == STATUS_INVALID_BUFFER_SIZE);
    Update.Stride = MAXULONG;
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_BUFFER_SIZE);
    Update.Stride = 7;
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_PARAMETER);
    Update.Stride = 8;
    Update.X = MAXULONG;
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_PARAMETER);
    Update.X = 0;
    Update.Y = Display->Image.Height - 1;
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_PARAMETER);
    Update.Y = 0;
    Update.Width = 0;
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_PARAMETER);
    Update.Width = 2;

    Check(NtWriteFile(Handle, NULL, NULL, NULL, &Io, "A", 1, NULL, NULL) == STATUS_INVALID_DEVICE_STATE);
    Check(NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_CONSOLE_WRITE_UNICODE,
                                &Text, sizeof(Text), NULL, 0) == STATUS_INVALID_DEVICE_STATE);
    Check(NT_SUCCESS(NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_CONSOLE_RESET_SCREEN,
                                           &Enable, sizeof(Enable), NULL, 0)));
    Check(UpdatePixels(Handle, &Update, 16) == STATUS_INVALID_DEVICE_STATE);
    Check(NT_SUCCESS(NtWriteFile(Handle, NULL, NULL, NULL, &Io, "A", 1, NULL, NULL)) && Io.Information == 1);
    Check(NT_SUCCESS(NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &Io, IOCTL_BOOT_DISPLAY_ACQUIRE,
                                           NULL, 0, &Info, sizeof(Info))));
    Check(Io.Information == sizeof(Info) && Info.Width == Display->Image.Width && Info.Height == Display->Image.Height);
}

static VOID
DrawPattern(_Inout_ PNT_DISPLAY Display)
{
    NT_COMPOSE_IMAGE *Image = &Display->Image;
    ULONG X, Y;

    for (Y = 0; Y < Image->Height; ++Y)
        for (X = 0; X < Image->Width; ++X)
            Image->Pixels[Y * Image->Pitch + X] =
                (!X || !Y || X + 1 == Image->Width || Y + 1 == Image->Height) ?
                0xFFFFFF : ((X * 255 / Image->Width) << 16) | (Y * 255 / Image->Height);
    Check(NT_SUCCESS(NtDisplayPresent(Display, NULL)));
}

static VOID
TestModes(_Inout_ PNT_DISPLAY Display, _In_ PCWSTR Line)
{
    BOOT_DISPLAY_STATE State, Previous;
    BOOT_DISPLAY_MODE Mode;
    LARGE_INTEGER Delay;
    ULONG Index, Target = MAXULONG, Width = 800, Height = 600;
    PCWSTR Set = wcsstr(Line, L" /setmode ");
    BOOLEAN Switch = wcsstr(Line, L" /testswitch") != NULL;

    Check(NT_SUCCESS(NtDisplayQueryMode(Display, &Previous)));
    Check(Previous.Mode.Width == Display->Image.Width && Previous.Mode.Height == Display->Image.Height);
    Check(Previous.ModeCount && Previous.Stride >= Previous.Mode.Width * ((Previous.Mode.BitsPerPixel + 7) / 8));
    Check(!NT_SUCCESS(NtDisplayConfirmMode(Display)));
    Check(!NT_SUCCESS(NtDisplaySetMode(Display, MAXULONG, 1000)));
    Check(!NT_SUCCESS(NtDisplayEnumMode(Display, Previous.ModeCount, &Mode)));
    if (Set)
    {
        Set += 10;
        Width = _wtoi(Set);
        Set = wcschr(Set, L'x');
        Check(Set != NULL);
        Height = _wtoi(Set + 1);
    }
    for (Index = 0; Index < Previous.ModeCount; ++Index)
    {
        Check(NT_SUCCESS(NtDisplayEnumMode(Display, Index, &Mode)));
        Check(Mode.ModeIndex == Index && Mode.Width && Mode.Height);
        if (Mode.Width == Width && Mode.Height == Height)
            Target = Index;
        if (Switch || Set || wcsstr(Line, L" /modes"))
            DbgPrint("ntdisplay_test mode %lu %lux%lux%lu @ %lu Hz flags %lx\n",
                     Index, Mode.Width, Mode.Height, Mode.BitsPerPixel, Mode.RefreshRate, Mode.Flags);
    }
    if (!Previous.Provider)
    {
        Check(NtDisplaySetMode(Display, 0, 1000) == STATUS_NOT_SUPPORTED);
        Check(NT_SUCCESS(NtDisplayResetMode(Display)));
        return;
    }
    if (!Set && !Switch)
        return;

    Check(Target != MAXULONG);
    DrawPattern(Display);
    Check(NT_SUCCESS(NtDisplaySetMode(Display, Target, Switch ? 2000 : 15000)));
    DrawPattern(Display);
    Check(NT_SUCCESS(NtDisplayQueryMode(Display, &State)));
    Check(State.Mode.Width == Width && State.Mode.Height == Height && State.Pending);
    Check(State.Stride == ((Width * 4 + 63) & ~63UL));
    DbgPrint("ntdisplay_test provider %lu port %lu pipe %lu pitch %lu frame %lu generation %lu\n",
             State.Provider, State.Connector, State.Pipe, State.Stride, State.FrameCounter, State.ModeGeneration);
    if (!Switch)
    {
        Check(NT_SUCCESS(NtDisplayConfirmMode(Display)));
        return;
    }

    Delay.QuadPart = -1000000;
    for (Index = 0; Index < 100 && State.Pending; ++Index)
    {
        NtDelayExecution(FALSE, &Delay);
        Check(NT_SUCCESS(NtDisplayQueryMode(Display, &State)));
    }
    Check(!State.Pending && State.Mode.ModeIndex == Previous.Mode.ModeIndex);
    Check(State.ModeGeneration != Previous.ModeGeneration && State.Stride == Previous.Stride);
    DrawPattern(Display);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PCWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;
    NT_DISPLAY Display, Other;
    ULONG Colors[] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFFFF};
    NT_COMPOSE_LAYER Layer = {{Colors, 2, 2, 2}};
    NT_SURFACE_RECT Area = {3, 7, 13, 9};
    LARGE_INTEGER Delay;
    NTSTATUS Status;

    Status = NtDisplayOpen(&Display);
    if (wcsstr(Line, L" /text"))
    {
        Check(Status == STATUS_NOT_SUPPORTED);
        Check(!Display.Handle && !Display.Image.Pixels);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    if (wcsstr(Line, L" /busy"))
    {
        Check(Status == STATUS_DEVICE_BUSY || Status == STATUS_ACCESS_DENIED || Status == STATUS_SHARING_VIOLATION);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    Check(NT_SUCCESS(Status));
    Check(Display.Image.Width && Display.Image.Height && Display.Image.Pixels);
    Check(!NT_SUCCESS(NtDisplayOpen(&Other)));
    TestControls(&Display);
    TestModes(&Display, Line);
    Layer.Width = Display.Image.Width;
    Layer.Height = Display.Image.Height;
    Check(NT_SUCCESS(NtCompose(&Display.Image, NULL, 0, &Layer, 1)));
    Check(NT_SUCCESS(NtDisplayPresent(&Display, NULL)));
    /* A partial present must leave this already displayed red pixel intact. */
    Display.Image.Pixels[0] = 0;
    Check(NT_SUCCESS(NtCompose(&Display.Image, &Area, 0xFFFFFF, NULL, 0)));
    Check(NT_SUCCESS(NtDisplayPresent(&Display, &Area)));
    Area.X = Display.Image.Width - 1;
    Check(NtDisplayPresent(&Display, &Area) == STATUS_INVALID_PARAMETER);
    if (wcsstr(Line, L" /hold"))
    {
        Delay.QuadPart = -300000000;
        NtDelayExecution(FALSE, &Delay);
    }
    NtDisplayClose(&Display);
    Check(NT_SUCCESS(NtDisplayOpen(&Other)));
    NtDisplayClose(&Other);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
