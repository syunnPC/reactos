/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native client tests for a running surface manager
 */

#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/libs/ntsurface.h>

VOID TestComposition(VOID);

#define Check(Condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(Condition))                                                                                              \
            NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)(0xC0000000 | __LINE__));                                 \
    } while (0)

static VOID
TestOutputs(VOID)
{
    NT_SURFACE_OUTPUT Output;
    NT_SURFACE Window;
    NT_SURFACE_PLACEMENT Placement;
    ULONG Index, Primary = 0, Current;
    NTSTATUS Status;

    Check(NT_SUCCESS(NtSurfaceOpen(&Window, 240, 120, NULL)));
    Check(NT_SUCCESS(NtSurfacePresent(&Window, NULL)));
    for (Index = 0;; ++Index)
    {
        Status = NtSurfaceGetOutput(Index, &Output);
        if (Status == STATUS_NO_MORE_ENTRIES)
            break;
        Check(NT_SUCCESS(Status));
        Check(Output.Width && Output.Height);
        if (Output.Primary)
            ++Primary;
        Check(NT_SUCCESS(NtSurfaceFullscreenOnOutput(&Window, Index)));
        Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
        Check(Placement.State == NtSurfaceFullscreen);
        Check(Placement.X == Output.X && Placement.Y == Output.Y);
        Check(Placement.Width == Output.Width && Placement.Height == Output.Height);
        Check(NT_SUCCESS(NtSurfaceGetWindowOutput(&Window, &Current)));
        Check(Current == Index);
    }
    Check(Index && Primary == 1);
    Check(NtSurfaceFullscreenOnOutput(&Window, Index) == STATUS_NO_MORE_ENTRIES);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceRestore)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.State == NtSurfaceRestore);
    NtSurfaceClose(&Window);
}

static VOID
TestWindows(VOID)
{
    NT_SURFACE Window, Popup;
    NT_SURFACE_PLACEMENT Placement;
    NT_SURFACE_EVENT Event;
    NT_SURFACE_BUFFER Icon;
    NT_SURFACE_LAYOUT Layout = {16, 16, 64, NtSurfaceXrgb8888};

    Check(NT_SUCCESS(NtSurfaceOpen(&Window, 240, 160, L"Window")));
    Check(NT_SUCCESS(NtSurfacePresent(&Window, NULL)));
    Check(NT_SUCCESS(NtSurfaceSetTitle(&Window, L"New title")));
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Icon, &Layout)));
    RtlFillMemory(Icon.Pixels, 16 * 64, 0xFF);
    Check(NT_SUCCESS(NtSurfaceSetIcon(&Window, &Icon)));
    NtSurfaceDestroyBuffer(&Icon);
    Check(NT_SUCCESS(NtSurfaceMoveResize(&Window, 70, 90, 320, 200)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.X == 70 && Placement.Y == 90 && Placement.Width == 320 && Placement.Height == 200);
    Check(NtSurfaceMoveResize(&Window, 10, 10, 0, 200) == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceFullscreen)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.State == NtSurfaceFullscreen);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceRestore)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.X == 70 && Placement.Y == 90 && Placement.Width == 320 && Placement.Height == 200);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceMaximize)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.State == NtSurfaceMaximize);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceMinimize)));
    Check(NT_SUCCESS(NtSurfaceGetPlacement(&Window, &Placement)));
    Check(Placement.State == NtSurfaceMinimize);
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceRestore)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceHideFrame)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceShowFrame)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceLower)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceRaise)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceActivate)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceFit)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceStretch)));
    Check(NT_SUCCESS(NtSurfaceCreatePopup(&Popup, &Window, 128, 64, L"Popup")));
    Check(NT_SUCCESS(NtSurfaceMoveResize(&Popup, 90, 110, 128, 64)));
    Check(NT_SUCCESS(NtSurfacePresent(&Popup, NULL)));
    NtSurfaceClose(&Window);
    do
    {
        Check(NT_SUCCESS(NtSurfaceGetEvent(&Popup, FALSE, &Event)));
    } while (Event.Type != NtSurfaceCloseRequest);
    NtSurfaceClose(&Popup);
}

static VOID
TestLayers(BOOLEAN Overlay)
{
    NT_SURFACE Window;
    NT_SURFACE_EVENT Event;
    NT_SURFACE_BUFFER Buffer;
    NT_SURFACE_LAYOUT Layout = {2, 1, 8, Overlay ? NtSurfaceArgb8888 : NtSurfaceXrgb8888};
    NT_SURFACE_RECT Left = {0, 0, 1, 1};
    PULONG Pixels;

    Check(NT_SUCCESS(NtSurfaceCreateWindow(&Window, 240, 120, NULL)));
    Check(NT_SUCCESS(NtSurfaceWindowAction(&Window, NtSurfaceHideFrame)));
    Check(NT_SUCCESS(NtSurfaceMoveResize(&Window, Overlay ? 140 : 80, 100, 240, 120)));
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Buffer, &Layout)));
    Pixels = Buffer.Pixels;
    Pixels[0] = Overlay ? 0x80800000 : 0x00FF00;
    Pixels[1] = Overlay ? 0 : 0x0000FF;
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Buffer, NULL, 0)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffer)));
    do
    {
        Check(NT_SUCCESS(NtSurfaceGetEvent(&Window, TRUE, &Event)));
        if (Event.Type == NtSurfaceText && Event.Code == L'm')
            Check(NT_SUCCESS(NtSurfaceMoveResize(&Window, 200, 100, 240, 120)));
        if (Event.Type == NtSurfaceText && Event.Code == L'd')
        {
            Pixels[0] = 0x80008000;
            Pixels[1] = 0xFFFF0000;
            Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Buffer, &Left, 1)));
            Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffer)));
        }
    } while (Event.Type != NtSurfaceCloseRequest);
    NtSurfaceDestroyBuffer(&Buffer);
    NtSurfaceClose(&Window);
}

static VOID
TestRegions(VOID)
{
    NT_SURFACE Window;
    NT_SURFACE_BUFFER Buffer;
    NT_SURFACE_LAYOUT Layout = {240, 120, 496, NtSurfaceRgb565};
    NT_SURFACE_RECT Damage[] = {{0, 0, 120, 60}, {120, 60, 120, 60}};
    NT_SURFACE_EVENT Event;
    ULONG X, Y;

    Check(NT_SUCCESS(NtSurfaceCreateWindow(&Window, 240, 120, L"Regions")));
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Buffer, &Layout)));
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Buffer, NULL, 0)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffer)));
    for (Y = 0; Y < Layout.Height; ++Y)
    {
        PUSHORT Row = (PUSHORT)((PUCHAR)Buffer.Pixels + Y * Layout.Stride);
        for (X = 0; X < Layout.Width; ++X)
            Row[X] = Y < 60 ? (X < 120 ? 0xF800 : 0x07E0) : (X < 120 ? 0x001F : 0xFFFF);
    }
    Check(NT_SUCCESS(NtSurfaceSetBufferWallpaper(&Buffer)));
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Buffer, Damage, ARRAYSIZE(Damage))));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffer)));
    NtSurfaceDestroyBuffer(&Buffer);
    do
    {
        Check(NT_SUCCESS(NtSurfaceGetEvent(&Window, TRUE, &Event)));
    } while (Event.Type != NtSurfaceCloseRequest);
    NtSurfaceClose(&Window);
}

static VOID
TestReleaseEvents(VOID)
{
    NT_SURFACE Window;
    NT_SURFACE_EVENT Event;
    NT_SURFACE_BUFFER Buffers[2];
    NT_SURFACE_LAYOUT Layout = {120, 100, 480, NtSurfaceXrgb8888};
    ULONG Index;

    Check(NT_SUCCESS(NtSurfaceCreateWindow(&Window, 120, 100, NULL)));
    for (Index = 0; Index < ARRAYSIZE(Buffers); ++Index)
    {
        Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Buffers[Index], &Layout)));
        Check(NT_SUCCESS(NtSurfaceSubmitNotify(&Window, &Buffers[Index], NULL, 0, Index + 42)));
    }
    for (Index = 0; Index < ARRAYSIZE(Buffers); ++Index)
    {
        do
        {
            Check(NT_SUCCESS(NtSurfaceGetEvent(&Window, TRUE, &Event)));
        } while (Event.Type != NtSurfaceBufferReleased);
        Check(Event.Code == Index + 42);
        Check(Event.Value == STATUS_SUCCESS);
        Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffers[Index])));
        Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Buffers[Index], NULL, 0)));
        Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Buffers[Index])));
        NtSurfaceDestroyBuffer(&Buffers[Index]);
    }
    while (NT_SUCCESS(NtSurfaceGetEvent(&Window, FALSE, &Event)))
        Check(Event.Type != NtSurfaceBufferReleased);
    NtSurfaceClose(&Window);
}

static VOID
TestBuffers(VOID)
{
    NT_SURFACE Window;
    NT_SURFACE_BUFFER First, Second;
    NT_SURFACE_LAYOUT Layout = {160, 96, 672, NtSurfaceXrgb8888};
    NT_SURFACE_RECT Damage[] = {{0, 0, 32, 24}, {128, 72, 32, 24}};
    ULONG Row;

    Check(NT_SUCCESS(NtSurfaceCreateWindow(&Window, 160, 96, L"Buffers")));
    Check(!Window.Pixels);
    Check(NtSurfacePresent(&Window, NULL) == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&First, &Layout)));
    Layout.Stride = 639;
    Check(NtSurfaceCreateBuffer(&Second, &Layout) == STATUS_INVALID_PARAMETER);
    Layout.Width = 200;
    Layout.Height = 120;
    Layout.Stride = 408;
    Layout.Format = NtSurfaceRgb565;
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Second, &Layout)));
    for (Row = 0; Row < First.Layout.Height; ++Row)
        RtlFillMemory((PUCHAR)First.Pixels + Row * First.Layout.Stride, 160 * 4, 0x7F);
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &First, NULL, 0)));
    Check(NtSurfaceSubmit(&Window, &First, NULL, 0) == STATUS_DEVICE_BUSY);
    Check(NtSurfaceReconnectBuffer(&First) == STATUS_DEVICE_BUSY);
    Check(NtSurfaceSetBufferWallpaper(&First) == STATUS_DEVICE_BUSY);
    for (Row = 0; Row < Second.Layout.Height; ++Row)
        RtlFillMemory((PUCHAR)Second.Pixels + Row * Second.Layout.Stride, 200 * 2, 0xFF);
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Second, NULL, 0)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&First)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Second)));
    Layout.Format = NtSurfaceArgb8888;
    Layout.Stride = 800;
    NtSurfaceDestroyBuffer(&Second);
    Check(NT_SUCCESS(NtSurfaceCreateBuffer(&Second, &Layout)));
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Second, NULL, 0)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Second)));
    Check(NT_SUCCESS(NtSurfaceReconnectBuffer(&First)));
    Check(((PULONG)First.Pixels)[0] == 0x7F7F7F7F);
    Check(((PUCHAR)First.Pixels)[95 * 672 + 639] == 0x7F);
    Check(((PUCHAR)First.Pixels)[95 * 672 + 640] == 0);
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &First, Damage, ARRAYSIZE(Damage))));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&First)));
    Damage[1].Width++;
    Check(NtSurfaceSubmit(&Window, &First, Damage, ARRAYSIZE(Damage)) == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &First, NULL, 0)));
    NtSurfaceDestroyBuffer(&First);
    NtSurfaceClose(&Window);
    Check(NT_SUCCESS(NtSurfaceCreateWindow(&Window, 200, 120, NULL)));
    Check(NT_SUCCESS(NtSurfaceSubmit(&Window, &Second, NULL, 0)));
    Check(NT_SUCCESS(NtSurfaceWaitBuffer(&Second)));
    NtSurfaceDestroyBuffer(&Second);
    NtSurfaceClose(&Window);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    NT_SURFACE First, Second;
    NT_SURFACE_EVENT Event;
    NT_SURFACE_RECT Damage = {12, 16, 32, 24};
    ULONG Index;
    NTSTATUS Status;
    PCWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;

    TestComposition();
    if (wcsstr(Line, L" /compose"))
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    if (wcsstr(Line, L" /layers"))
    {
        TestLayers(wcsstr(Line, L" /overlay") != NULL);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    if (wcsstr(Line, L" /regions"))
    {
        TestRegions();
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    if (wcsstr(Line, L" /clear"))
    {
        Check(NT_SUCCESS(NtSurfaceSetWallpaper(NULL)));
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    if (wcsstr(Line, L" /wallpaper"))
    {
        Check(NT_SUCCESS(NtSurfaceOpen(&First, 2, 2, NULL)));
        First.Pixels[0] = 0xFF0000;
        First.Pixels[1] = 0x00FF00;
        First.Pixels[2] = 0x0000FF;
        First.Pixels[3] = 0xFFFFFF;
        Check(NT_SUCCESS(NtSurfaceSetWallpaper(&First)));
        RtlZeroMemory(First.Pixels, 4 * sizeof(ULONG));
        NtSurfaceClose(&First);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }

    Check(NtSurfaceOpen(&First, 0, 32, L"Empty") == STATUS_INVALID_PARAMETER);
    Check(NtSurfaceOpen(&First, MAXULONG, MAXULONG, L"Overflow") == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtSurfaceOpen(&First, 160, 96, L"First")));
    Check(NT_SUCCESS(NtSurfaceOpen(&Second, 240, 128, L"Second")));
    Check(First.Pixels != Second.Pixels);
    for (Index = 0; Index < First.Width * First.Height; ++Index)
        First.Pixels[Index] = 0x123456;
    Check(NT_SUCCESS(NtSurfacePresent(&First, NULL)));
    Check(NT_SUCCESS(NtSurfacePresent(&First, &Damage)));
    Damage.X = First.Width - 1;
    Check(NtSurfacePresent(&First, &Damage) == STATUS_INVALID_PARAMETER);
    NtSurfaceClose(&First);

    for (Index = 0; Index < Second.Width * Second.Height; ++Index)
        Second.Pixels[Index] = 0x128070;
    Check(NT_SUCCESS(NtSurfacePresent(&Second, NULL)));
    Check(NT_SUCCESS(NtSurfaceReconnect(&Second, L"Reconnected")));
    Check(Second.Pixels[0] == 0x128070 && Second.Pixels[Second.Width * Second.Height - 1] == 0x128070);
    Check(NT_SUCCESS(NtSurfacePresent(&Second, NULL)));
    do
    {
        Status = NtSurfaceGetEvent(&Second, FALSE, &Event);
    } while (Status == STATUS_SUCCESS);
    Check(Status == STATUS_NO_MORE_ENTRIES);
    NtSurfaceClose(&Second);
    TestBuffers();
    TestReleaseEvents();
    TestWindows();
    TestOutputs();
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
