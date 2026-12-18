/*
 * PROJECT:     ReactOS Native Image Viewer
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     View bitmap files and set the session wallpaper
 */

#include "bitmap.h"
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/libs/ntcon.h>
#include <reactos/libs/ntsurface.h>
#include <stdio.h>

static NTSTATUS
ReadBytes(HANDLE File, LONGLONG Offset, PVOID Buffer, ULONG Bytes)
{
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Position;
    NTSTATUS Status;

    Position.QuadPart = Offset;
    Status = NtReadFile(File, NULL, NULL, NULL, &Io, Buffer, Bytes, &Position, NULL);
    if (NT_SUCCESS(Status) && Io.Information != Bytes)
        return STATUS_END_OF_FILE;
    return Status;
}

static NTSTATUS
LoadBitmap(HANDLE File, PNT_SURFACE_BUFFER Buffer)
{
    BITMAPFILEHEADER Header;
    BITMAPINFOHEADER Info;
    FILE_STANDARD_INFORMATION Standard;
    IO_STATUS_BLOCK Io;
    BMP_LAYOUT Layout;
    NT_SURFACE_LAYOUT Output;
    PUCHAR Row;
    ULONG Index, Y;
    NTSTATUS Status;

    Status = NtQueryInformationFile(File, &Io, &Standard, sizeof(Standard), FileStandardInformation);
    if (NT_SUCCESS(Status))
        Status = ReadBytes(File, 0, &Header, sizeof(Header));
    if (NT_SUCCESS(Status))
        Status = ReadBytes(File, sizeof(Header), &Info, sizeof(Info));
    if (NT_SUCCESS(Status))
        Status = BmpLayout(&Header, &Info, Standard.EndOfFile.QuadPart, &Layout);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Layout.Colors)
    {
        Status = ReadBytes(File, sizeof(Header) + Info.biSize, Layout.Palette, Layout.Colors * sizeof(ULONG));
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Row = RtlAllocateHeap(RtlGetProcessHeap(), 0, Layout.Stride);
    if (!Row)
        return STATUS_NO_MEMORY;
    Output.Width = Layout.Width;
    Output.Height = Layout.Height;
    Output.Stride = Layout.Width * sizeof(ULONG);
    Output.Format = NtSurfaceXrgb8888;
    Status = NtSurfaceCreateBuffer(Buffer, &Output);
    for (Index = 0; NT_SUCCESS(Status) && Index < Layout.Height; ++Index)
    {
        Status = ReadBytes(File, Header.bfOffBits + (LONGLONG)Index * Layout.Stride, Row, Layout.Stride);
        Y = Layout.BottomUp ? Layout.Height - 1 - Index : Index;
        if (NT_SUCCESS(Status))
            Status = BmpDecodeRow(&Layout, Row, (PULONG)Buffer->Pixels + (SIZE_T)Y * Layout.Width);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Row);
    return Status;
}

static VOID
Flip(PNT_SURFACE_BUFFER Buffer, BOOLEAN Horizontal)
{
    ULONG X, Y, Width = Buffer->Layout.Width, Height = Buffer->Layout.Height;
    ULONG Columns = Horizontal ? Width / 2 : Width;
    ULONG Rows = Horizontal ? Height : Height / 2;

    for (Y = 0; Y < Rows; ++Y)
    {
        PULONG Row = (PULONG)Buffer->Pixels + (SIZE_T)Y * Width;
        PULONG Other = Horizontal ? Row : (PULONG)Buffer->Pixels + (SIZE_T)(Height - 1 - Y) * Width;
        for (X = 0; X < Columns; ++X)
        {
            ULONG Dest = Horizontal ? Width - 1 - X : X;
            ULONG Pixel = Row[X];
            Row[X] = Other[Dest];
            Other[Dest] = Pixel;
        }
    }
}

static NTSTATUS
Display(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer)
{
    NTSTATUS Status = NtSurfaceSubmit(Surface, Buffer, NULL, 0);
    return NT_SUCCESS(Status) ? NtSurfaceWaitBuffer(Buffer) : Status;
}

static NTSTATUS
View(PNT_SURFACE Surface, PNT_SURFACE_BUFFER Buffer)
{
    NT_SURFACE_EVENT Event;
    NTSTATUS Status = NtSurfaceWindowAction(Surface, NtSurfaceFit);

    if (NT_SUCCESS(Status))
        Status = Display(Surface, Buffer);

    while (NT_SUCCESS(Status))
    {
        Status = NtSurfaceGetEvent(Surface, TRUE, &Event);
        if (!NT_SUCCESS(Status) || Event.Type == NtSurfaceCloseRequest)
            break;
        if (Event.Type == NtSurfaceText)
        {
            WCHAR Key = RtlUpcaseUnicodeChar((WCHAR)Event.Code);
            if (Key == L'Q' || Key == 27)
                break;
            if (Key == L'F')
            {
                NT_SURFACE_PLACEMENT Placement;
                Status = NtSurfaceGetPlacement(Surface, &Placement);
                if (NT_SUCCESS(Status))
                    Status = NtSurfaceWindowAction(
                        Surface, Placement.State == NtSurfaceFullscreen ? NtSurfaceRestore : NtSurfaceFullscreen);
                continue;
            }
            if (Key == L'N')
            {
                ULONG Output;
                Status = NtSurfaceGetWindowOutput(Surface, &Output);
                if (NT_SUCCESS(Status))
                {
                    Status = NtSurfaceFullscreenOnOutput(Surface, Output + 1);
                    if (Status == STATUS_NO_MORE_ENTRIES)
                        Status = NtSurfaceFullscreenOnOutput(Surface, 0);
                }
                continue;
            }
            if (Key == L'W')
            {
                Status = NtSurfaceSetBufferWallpaper(Buffer);
                continue;
            }
            if (Key != L'H' && Key != L'V')
                continue;
            Flip(Buffer, Key == L'H');
        }
        else if (
            Event.Type == NtSurfaceButton && Event.Value && (Event.Code == 1 || Event.Code == 3) &&
            (ULONG)Event.X < Buffer->Layout.Width && (ULONG)Event.Y < Buffer->Layout.Height)
            Flip(Buffer, Event.Code == 1);
        else
            continue;
        Status = Display(Surface, Buffer);
    }
    return Status;
}

static NTSTATUS
RunViewer(PCWSTR Path, PNT_SURFACE_BUFFER Buffer)
{
    NT_SURFACE Window;
    LARGE_INTEGER Delay;
    ULONG Attempt;
    NTSTATUS Status;

    Delay.QuadPart = -100 * 10000;
    Status = NtSurfaceCreateWindow(&Window, Buffer->Layout.Width, Buffer->Layout.Height, Path);
    while (NT_SUCCESS(Status))
    {
        Status = View(&Window, Buffer);
        if (Status != STATUS_PORT_DISCONNECTED && Status != STATUS_LPC_REPLY_LOST)
            break;
        /* Reattach the edited section when the session replaces its manager. */
        for (Attempt = 0; Attempt < 100; ++Attempt)
        {
            NtDelayExecution(FALSE, &Delay);
            Status = NtSurfaceReconnectBuffer(Buffer);
            if (NT_SUCCESS(Status))
                Status = NtSurfaceReconnect(&Window, Path);
            if (Status != STATUS_OBJECT_NAME_NOT_FOUND && Status != STATUS_PORT_CONNECTION_REFUSED &&
                Status != STATUS_PORT_DISCONNECTED && Status != STATUS_LPC_REPLY_LOST)
                break;
        }
    }
    NtSurfaceClose(&Window);
    return Status;
}

static NTSTATUS
OpenImage(PCWSTR Path, BOOLEAN Wallpaper)
{
    NT_SURFACE_BUFFER Buffer = {0};
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File;
    NTSTATUS Status;

    if (!RtlDosPathNameToNtPathName_U(Path, &Name, NULL, NULL))
        return STATUS_OBJECT_NAME_INVALID;
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(
        &File, FILE_GENERIC_READ, &Attributes, &Io, FILE_SHARE_READ,
        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    RtlFreeUnicodeString(&Name);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LoadBitmap(File, &Buffer);
    NtClose(File);
    if (NT_SUCCESS(Status))
        Status = Wallpaper ? NtSurfaceSetBufferWallpaper(&Buffer) : RunViewer(Path, &Buffer);
    NtSurfaceDestroyBuffer(&Buffer);
    return Status;
}

static PWSTR
NextWord(PWSTR *Line)
{
    PWSTR Start = *Line + wcsspn(*Line, L" \t"), End = Start, Dest = Start;
    BOOLEAN Quoted = FALSE;

    while (*End && (Quoted || (*End != L' ' && *End != L'\t')))
    {
        if (*End == L'"')
            Quoted = !Quoted;
        else
            *Dest++ = *End;
        ++End;
    }
    *Line = End + wcsspn(End, L" \t");
    *Dest = 0;
    return Quoted ? NULL : Start;
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    static const WCHAR Usage[] =
        L"ntview [/wallpaper] file.bmp | ntview /clear\r\n"
        L"Uncompressed BMP. H/left click: flip horizontally. V/right click: flip vertically.\r\n"
        L"F: toggle fullscreen. N: fullscreen on next display. W: set wallpaper. Esc or Q: close.\r\n";
    PWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;
    PWSTR Path;
    BOOLEAN Wallpaper;
    NTSTATUS Status;

    NextWord(&Line);
    Path = NextWord(&Line);
    Wallpaper = Path && !_wcsicmp(Path, L"/wallpaper");
    if (Wallpaper)
        Path = NextWord(&Line);
    if (!Wallpaper && Path && !*Line && !_wcsicmp(Path, L"/clear"))
        Status = NtSurfaceSetWallpaper(NULL);
    else if (Path && *Path && !*Line && *Path != L'/')
        Status = OpenImage(Path, Wallpaper);
    else
    {
        Status = !Wallpaper && Path && !*Line && !wcscmp(Path, L"/?") ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        if (NT_SUCCESS(NtConOpen()))
        {
            NtConWrite(Usage, ARRAYSIZE(Usage) - 1);
            NtConClose();
        }
        NtTerminateProcess(NtCurrentProcess(), Status);
    }
    if (!NT_SUCCESS(Status) && NT_SUCCESS(NtConOpen()))
    {
        WCHAR Error[64];
        int Length = _swprintf(Error, L"ntview: error 0x%08lx\r\n", Status);
        NtConWrite(Error, Length);
        NtConClose();
    }
    NtTerminateProcess(NtCurrentProcess(), Status);
}
