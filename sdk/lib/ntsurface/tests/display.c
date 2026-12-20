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
#include <stdio.h>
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

static HANDLE Output;

static VOID
Print(PCSTR Format, ...)
{
    CHAR Buffer[512];
    IO_STATUS_BLOCK Io;
    va_list Args;
    int Length;

    va_start(Args, Format);
    Length = _vsnprintf(Buffer, sizeof(Buffer), Format, Args);
    va_end(Args);
    if (Length <= 0 || Length >= sizeof(Buffer))
        return;
    DbgPrint("%s", Buffer);
    if (Output)
        NtWriteFile(Output, NULL, NULL, NULL, &Io, Buffer, Length, NULL, NULL);
}

static VOID
PrintStatus(VOID)
{
    WCHAR Text[320];
    UNICODE_STRING Value = {0, sizeof(Text), Text};
    RTL_QUERY_REGISTRY_TABLE Query[2] = {{0}};

    Query[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED;
    Query[0].Name = L"Status";
    Query[0].EntryContext = &Value;
    if (NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_SERVICES, L"intelg6\\Diagnostics", Query, NULL, NULL)) &&
        Value.Length < sizeof(Text))
    {
        Text[Value.Length / sizeof(WCHAR)] = UNICODE_NULL;
        Print("intelg6 %ls\r\n", Text);
    }
}

static BOOLEAN
IsScreen(HANDLE Handle)
{
    FILE_FS_DEVICE_INFORMATION Info;
    IO_STATUS_BLOCK Io;

    return Handle && NT_SUCCESS(NtQueryVolumeInformationFile(Handle, &Io, &Info, sizeof(Info),
                                                              FileFsDeviceInformation)) &&
           Info.DeviceType == FILE_DEVICE_SCREEN;
}

static NTSTATUS
SwitchMode(PNT_DISPLAY Display, ULONG Target, BOOLEAN Test, BOOLEAN Hold)
{
    BOOT_DISPLAY_STATE State, Previous;
    NT_COMPOSE_IMAGE *Image;
    LARGE_INTEGER Delay;
    ULONG X, Y, Index;
    NTSTATUS Status;

    Status = NtDisplayQueryMode(Display, &Previous);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDisplaySetMode(Display, Target, Test ? (Hold ? 30000 : 2000) : 15000);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDisplayQueryMode(Display, &State);
    if (!NT_SUCCESS(Status))
        return Status;
    if (State.Mode.ModeIndex != Target || !State.Pending)
        return STATUS_IO_DEVICE_ERROR;

    Image = &Display->Image;
    for (Y = 0; Y < Image->Height; ++Y)
        for (X = 0; X < Image->Width; ++X)
            Image->Pixels[Y * Image->Pitch + X] =
                (!X || !Y || X + 1 == Image->Width || Y + 1 == Image->Height) ?
                0xFFFFFF : ((X * 255 / Image->Width) << 16) | (Y * 255 / Image->Height);
    Status = NtDisplayPresent(Display, NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    Print("Switched to %lux%lu, pitch %lu, frame %lu\r\n",
          State.Mode.Width, State.Mode.Height, State.Stride, State.FrameCounter);
    if (!Test)
    {
        Status = NtDisplayConfirmMode(Display);
        if (!NT_SUCCESS(Status))
            return Status;
        Delay.QuadPart = Hold ? -300000000 : -30000000;
        NtDelayExecution(FALSE, &Delay);
        return STATUS_SUCCESS;
    }

    Delay.QuadPart = -1000000;
    for (Index = 0; Index < (Hold ? 380 : 100) && State.Pending; ++Index)
    {
        NtDelayExecution(FALSE, &Delay);
        Status = NtDisplayQueryMode(Display, &State);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (State.Pending || State.Mode.ModeIndex != Previous.Mode.ModeIndex ||
        State.ModeGeneration == Previous.ModeGeneration || State.Stride != Previous.Stride)
        return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS
DisplayCommand(PRTL_USER_PROCESS_PARAMETERS Params)
{
    static const PCSTR Connectors[] = {"unknown", "LVDS", "VGA", "DP-B", "DP-C", "DP-D"};
    PCWSTR Line = Params->CommandLine.Buffer, Set = wcsstr(Line, L" /setmode");
    BOOLEAN Test = wcsstr(Line, L" /testswitch") != NULL;
    BOOLEAN List = wcsstr(Line, L" /modes") != NULL;
    BOOLEAN Inspect = wcsstr(Line, L" /status") != NULL;
    HANDLE Screen = IsScreen(Output) ? Output : IsScreen(Params->StandardError) ? Params->StandardError : NULL;
    ULONG Index, Target = MAXULONG, Width = 800, Height = 600, Enable = TRUE;
    NT_DISPLAY Display;
    BOOT_DISPLAY_STATE State;
    BOOT_DISPLAY_MODE Mode;
    NTSTATUS Status, Reset;
    IO_STATUS_BLOCK Io;
    PWSTR End;

    PrintStatus();
    if ((Set && Test) || ((Set || Test) && (List || Inspect)))
        return STATUS_INVALID_PARAMETER;
    if (Set)
    {
        Set += 9;
        if (*Set != L' ')
            return STATUS_INVALID_PARAMETER;
        Width = wcstoul(Set, &End, 10);
        if (!Width || (*End != L'x' && *End != L'X'))
            return STATUS_INVALID_PARAMETER;
        Height = wcstoul(End + 1, &End, 10);
        if (!Height || (*End && *End != L' '))
            return STATUS_INVALID_PARAMETER;
    }

    Status = NtDisplayOpenEx(&Display, Screen, TRUE);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDisplayQueryMode(&Display, &State);
    if (!NT_SUCCESS(Status))
        goto Done;
    if (State.Provider == BOOT_PROVIDER_INTELG6)
        Print("Provider intelg6, connector %s, pipe %lu, preferred ",
              State.Connector < RTL_NUMBER_OF(Connectors) ? Connectors[State.Connector] : "unknown", State.Pipe);
    else
        Print("Firmware framebuffer, connector and pipe unknown, ");
    Print("%lux%lux%lu, pitch %lu\r\n", State.Mode.Width, State.Mode.Height, State.Mode.BitsPerPixel, State.Stride);
    if (!Set && !Test && !List)
        goto Done;
    for (Index = 0; Index < State.ModeCount; ++Index)
    {
        Status = NtDisplayEnumMode(&Display, Index, &Mode);
        if (!NT_SUCCESS(Status))
            goto Done;
        Print("  Mode %lu  %lux%lux%lu", Index, Mode.Width, Mode.Height, Mode.BitsPerPixel);
        if (Mode.RefreshRate)
            Print(" @ %lu Hz", Mode.RefreshRate);
        Print("  flags %lx\r\n", Mode.Flags);
        if (Mode.Width == Width && Mode.Height == Height)
            Target = Index;
    }
    if (!Set && !Test)
        goto Done;
    if (!State.Provider || Target == MAXULONG)
    {
        Print("Cannot switch to %lux%lu on this adapter.\r\n", Width, Height);
        Status = STATUS_NOT_SUPPORTED;
        goto Done;
    }

    NtDisplayClose(&Display);
    Status = NtDisplayOpenEx(&Display, Screen, FALSE);
    if (NT_SUCCESS(Status))
        Status = SwitchMode(&Display, Target, Test, wcsstr(Line, L" /hold") != NULL);
    if (Screen && Status != STATUS_DEVICE_BUSY)
    {
        Reset = NtDeviceIoControlFile(Screen, NULL, NULL, NULL, &Io, IOCTL_CONSOLE_RESET_SCREEN,
                                      &Enable, sizeof(Enable), NULL, 0);
        if (NT_SUCCESS(Status))
            Status = Reset;
    }
Done:
    NtDisplayClose(&Display);
    if ((Set || Test) && NT_SUCCESS(Status))
        Print("Tested %lux%lu and restored the boot display.\r\n", Width, Height);
    return Status;
}

static VOID
TestModes(_Inout_ PNT_DISPLAY Display)
{
    BOOT_DISPLAY_STATE Previous;
    BOOT_DISPLAY_MODE Mode;
    ULONG Index;

    Check(NT_SUCCESS(NtDisplayQueryMode(Display, &Previous)));
    Check(Previous.Mode.Width == Display->Image.Width && Previous.Mode.Height == Display->Image.Height);
    Check(Previous.ModeCount && Previous.Stride >= Previous.Mode.Width * ((Previous.Mode.BitsPerPixel + 7) / 8));
    Check(!NT_SUCCESS(NtDisplayConfirmMode(Display)));
    Check(!NT_SUCCESS(NtDisplaySetMode(Display, MAXULONG, 1000)));
    Check(!NT_SUCCESS(NtDisplayEnumMode(Display, Previous.ModeCount, &Mode)));
    for (Index = 0; Index < Previous.ModeCount; ++Index)
    {
        Check(NT_SUCCESS(NtDisplayEnumMode(Display, Index, &Mode)));
        Check(Mode.ModeIndex == Index && Mode.Width && Mode.Height);
    }
    if (!Previous.Provider)
    {
        Check(NtDisplaySetMode(Display, 0, 1000) == STATUS_NOT_SUPPORTED);
        Check(NT_SUCCESS(NtDisplayResetMode(Display)));
    }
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
    BOOLEAN Command = wcsstr(Line, L" /modes") || wcsstr(Line, L" /status") ||
                      wcsstr(Line, L" /setmode") || wcsstr(Line, L" /testswitch");

    Output = Peb->ProcessParameters->StandardOutput;
    Status = Command ? DisplayCommand(Peb->ProcessParameters) : NtDisplayOpen(&Display);
    if (Command || (!NT_SUCCESS(Status) && !wcsstr(Line, L" /text") && !wcsstr(Line, L" /busy")))
    {
        if (Status == STATUS_DEVICE_BUSY)
            Print("STATUS_DEVICE_BUSY: Win32 owns the display. Use mwdisp /modes.\r\n");
        else if (Status == STATUS_NOT_SUPPORTED)
            Print("STATUS_NOT_SUPPORTED: No native display mode is available for this request.\r\n");
        else if (Status == STATUS_INVALID_PARAMETER)
            Print("Usage: ntdisplay_test [/modes | /status | /setmode WxH | /testswitch] [/hold]\r\n");
        else if (!NT_SUCCESS(Status))
            Print("ntdisplay_test failed (0x%08lx)\r\n", Status);
        NtTerminateProcess(NtCurrentProcess(), Status);
    }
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
    TestModes(&Display);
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
