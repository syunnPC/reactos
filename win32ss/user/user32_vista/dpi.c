/*
 * PROJECT:     ReactOS Kernel - Vista+ APIs
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     DPI functions for user32 and user32_vista.
 * COPYRIGHT:   Copyright 2024 Carl Bialorucki <cbialo2@outlook.com>
 */

#define WIN32_NO_STATUS
#define _INC_WINDOWS
#define COM_NO_WINDOWS_H
#include <windef.h>
#include <winbase.h>
#include <winerror.h>
#include <wingdi.h>
#include <winuser.h>

HDC APIENTRY
NtUserGetDC(HWND hWnd);

BOOL APIENTRY
NtUserSetWindowPos(HWND, HWND, INT, INT, INT, INT, UINT);

#define NDEBUG
#include <debug.h>

static DPI_AWARENESS_CONTEXT ProcessContext;
static LONG ThreadSlot = -1;

static DWORD
GetDpiSlot(VOID)
{
    LONG Slot = InterlockedCompareExchange(&ThreadSlot, -1, -1);
    if (Slot == -1)
    {
        DWORD Index = TlsAlloc();
        if (Index == TLS_OUT_OF_INDEXES)
            return Index;
        Slot = InterlockedCompareExchange(&ThreadSlot, Index, -1);
        if (Slot == -1)
            return Index;
        TlsFree(Index);
    }
    return Slot;
}

DPI_AWARENESS WINAPI
GetAwarenessFromDpiAwarenessContext(DPI_AWARENESS_CONTEXT Context)
{
    if (Context == DPI_AWARENESS_CONTEXT_UNAWARE || Context == DPI_AWARENESS_CONTEXT_UNAWARE_GDISCALED)
        return DPI_AWARENESS_UNAWARE;
    if (Context == DPI_AWARENESS_CONTEXT_SYSTEM_AWARE)
        return DPI_AWARENESS_SYSTEM_AWARE;
    if (Context == DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE ||
        Context == DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)
        return DPI_AWARENESS_PER_MONITOR_AWARE;
    return DPI_AWARENESS_INVALID;
}

BOOL WINAPI
IsValidDpiAwarenessContext(DPI_AWARENESS_CONTEXT Context)
{
    return GetAwarenessFromDpiAwarenessContext(Context) != DPI_AWARENESS_INVALID;
}

BOOL WINAPI
AreDpiAwarenessContextsEqual(DPI_AWARENESS_CONTEXT First, DPI_AWARENESS_CONTEXT Second)
{
    return First == Second && IsValidDpiAwarenessContext(First);
}

DPI_AWARENESS_CONTEXT WINAPI
GetDpiAwarenessContextForProcess(HANDLE Process)
{
    DPI_AWARENESS_CONTEXT Context;

    if (Process && Process != GetCurrentProcess() && GetProcessId(Process) != GetCurrentProcessId())
    {
        SetLastError(ERROR_NOT_SUPPORTED);
        return NULL;
    }
    Context = InterlockedCompareExchangePointer((PVOID volatile *)&ProcessContext, NULL, NULL);
    return Context ? Context : DPI_AWARENESS_CONTEXT_UNAWARE;
}

BOOL WINAPI
SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT Context)
{
    if (!IsValidDpiAwarenessContext(Context))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (InterlockedCompareExchangePointer((PVOID volatile *)&ProcessContext, Context, NULL))
    {
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI
GetProcessDpiAwarenessInternal(HANDLE Process, DPI_AWARENESS *Awareness)
{
    DPI_AWARENESS_CONTEXT Context;
    if (!Awareness)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    Context = GetDpiAwarenessContextForProcess(Process);
    if (!Context)
        return FALSE;
    *Awareness = GetAwarenessFromDpiAwarenessContext(Context);
    return TRUE;
}

BOOL WINAPI
SetProcessDpiAwarenessInternal(DPI_AWARENESS Awareness)
{
    if (Awareness < DPI_AWARENESS_UNAWARE || Awareness > DPI_AWARENESS_PER_MONITOR_AWARE)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return SetProcessDpiAwarenessContext((DPI_AWARENESS_CONTEXT)(LONG_PTR)(-1 - Awareness));
}

BOOL WINAPI
IsProcessDPIAware(VOID)
{
    return GetAwarenessFromDpiAwarenessContext(GetDpiAwarenessContextForProcess(NULL)) != DPI_AWARENESS_UNAWARE;
}

BOOL WINAPI
SetProcessDPIAware(VOID)
{
    return SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
}

/* Store the signed context in the low byte and the hosting mode in bit 8. */
DPI_AWARENESS_CONTEXT WINAPI
GetThreadDpiAwarenessContext(VOID)
{
    DWORD Slot = GetDpiSlot();
    LONG_PTR Context = Slot == TLS_OUT_OF_INDEXES ? 0 : (signed char)(LONG_PTR)TlsGetValue(Slot);
    return Context ? (DPI_AWARENESS_CONTEXT)Context : GetDpiAwarenessContextForProcess(NULL);
}

DPI_AWARENESS_CONTEXT WINAPI
SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT Context)
{
    DWORD Slot = GetDpiSlot();
    DPI_AWARENESS_CONTEXT Previous;
    ULONG_PTR Value;

    if (!IsValidDpiAwarenessContext(Context))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (Slot == TLS_OUT_OF_INDEXES)
        return NULL;
    Previous = GetThreadDpiAwarenessContext();
    Value = ((ULONG_PTR)TlsGetValue(Slot) & 0x100) | ((ULONG_PTR)Context & 0xff);
    return TlsSetValue(Slot, (PVOID)Value) ? Previous : NULL;
}

DPI_HOSTING_BEHAVIOR WINAPI
GetThreadDpiHostingBehavior(VOID)
{
    DWORD Slot = GetDpiSlot();
    if (Slot == TLS_OUT_OF_INDEXES)
        return DPI_HOSTING_BEHAVIOR_INVALID;
    return (DPI_HOSTING_BEHAVIOR)(((ULONG_PTR)TlsGetValue(Slot) >> 8) & 1);
}

DPI_HOSTING_BEHAVIOR WINAPI
SetThreadDpiHostingBehavior(DPI_HOSTING_BEHAVIOR Behavior)
{
    ULONG_PTR Value;
    DWORD Slot = GetDpiSlot();

    if (Behavior != DPI_HOSTING_BEHAVIOR_DEFAULT && Behavior != DPI_HOSTING_BEHAVIOR_MIXED)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return DPI_HOSTING_BEHAVIOR_INVALID;
    }
    if (Slot == TLS_OUT_OF_INDEXES)
        return DPI_HOSTING_BEHAVIOR_INVALID;
    Value = (ULONG_PTR)TlsGetValue(Slot);
    if (!TlsSetValue(Slot, (PVOID)((Value & 0xff) | ((ULONG_PTR)Behavior << 8))))
        return DPI_HOSTING_BEHAVIOR_INVALID;
    return (DPI_HOSTING_BEHAVIOR)(Value >> 8);
}

DPI_HOSTING_BEHAVIOR WINAPI
GetWindowDpiHostingBehavior(HWND Window)
{
    DWORD Thread = GetWindowThreadProcessId(Window, NULL);
    if (!Thread)
        return DPI_HOSTING_BEHAVIOR_INVALID;
    return Thread == GetCurrentThreadId() ? GetThreadDpiHostingBehavior() : DPI_HOSTING_BEHAVIOR_DEFAULT;
}

DPI_AWARENESS_CONTEXT WINAPI
GetWindowDpiAwarenessContext(HWND Window)
{
    DWORD Process, Thread = GetWindowThreadProcessId(Window, &Process);
    if (!Thread)
        return NULL;
    if (Thread == GetCurrentThreadId())
        return GetThreadDpiAwarenessContext();
    if (Process == GetCurrentProcessId())
        return GetDpiAwarenessContextForProcess(NULL);
    return DPI_AWARENESS_CONTEXT_UNAWARE;
}

static UINT
DisplayDpi(INT Index)
{
    HDC Dc = NtUserGetDC(NULL);
    UINT Dpi;
    if (!Dc)
        return 0;
    Dpi = GetDeviceCaps(Dc, Index);
    ReleaseDC(NULL, Dc);
    return Dpi;
}

UINT WINAPI
GetDpiForSystem(VOID)
{
    return DisplayDpi(LOGPIXELSY);
}

UINT WINAPI
GetDpiForWindow(HWND Window)
{
    DPI_AWARENESS_CONTEXT Context = GetWindowDpiAwarenessContext(Window);
    if (!Context)
        return 0;
    return GetAwarenessFromDpiAwarenessContext(Context) == DPI_AWARENESS_UNAWARE ? 96 : GetDpiForSystem();
}

BOOL WINAPI
GetDpiForMonitorInternal(HMONITOR Monitor, UINT Type, UINT *X, UINT *Y)
{
    MONITORINFO Info;
    Info.cbSize = sizeof(Info);
    if (!X || !Y || Type > 2 || !GetMonitorInfoW(Monitor, &Info))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *X = DisplayDpi(LOGPIXELSX);
    *Y = DisplayDpi(LOGPIXELSY);
    return *X && *Y;
}

static BOOL
ScalePoint(HWND Window, POINT *Point, BOOL Physical)
{
    UINT Dpi = GetDpiForWindow(Window), ScreenDpi = GetDpiForSystem();
    if (!Dpi || !ScreenDpi || !Point)
        return FALSE;
    Point->x = MulDiv(Point->x, Physical ? ScreenDpi : Dpi, Physical ? Dpi : ScreenDpi);
    Point->y = MulDiv(Point->y, Physical ? ScreenDpi : Dpi, Physical ? Dpi : ScreenDpi);
    return TRUE;
}

BOOL WINAPI
LogicalToPhysicalPoint(HWND Window, POINT *Point)
{
    return ScalePoint(Window, Point, TRUE);
}

BOOL WINAPI
LogicalToPhysicalPointForPerMonitorDPI(HWND Window, POINT *Point)
{
    return ScalePoint(Window, Point, TRUE);
}

BOOL WINAPI
PhysicalToLogicalPointForPerMonitorDPI(HWND Window, POINT *Point)
{
    return ScalePoint(Window, Point, FALSE);
}

BOOL WINAPI
UserAdjustWindowRectForDpi(RECT *Rect, DWORD Style, BOOL Menu, DWORD ExStyle, UINT Dpi)
{
    UINT Base = GetDpiForSystem();
    RECT Frame = {0};
    if (!Rect || !Dpi || !Base || !AdjustWindowRectEx(&Frame, Style, Menu, ExStyle))
        return FALSE;
    Rect->left += MulDiv(Frame.left, Dpi, Base);
    Rect->top += MulDiv(Frame.top, Dpi, Base);
    Rect->right += MulDiv(Frame.right, Dpi, Base);
    Rect->bottom += MulDiv(Frame.bottom, Dpi, Base);
    return TRUE;
}

INT WINAPI
UserGetSystemMetricsForDpi(INT Index, UINT Dpi)
{
    INT Value = GetSystemMetrics(Index);
    switch (Index)
    {
        case SM_CXVSCROLL: case SM_CYHSCROLL: case SM_CYCAPTION:
        case SM_CXBORDER: case SM_CYBORDER: case SM_CXDLGFRAME: case SM_CYDLGFRAME:
        case SM_CYVTHUMB: case SM_CXHTHUMB: case SM_CXICON: case SM_CYICON:
        case SM_CXCURSOR: case SM_CYCURSOR: case SM_CYMENU:
        case SM_CXFRAME: case SM_CYFRAME: case SM_CXEDGE: case SM_CYEDGE:
        case SM_CXSMICON: case SM_CYSMICON: case SM_CXSIZE: case SM_CYSIZE:
        case SM_CXSMSIZE: case SM_CYSMSIZE: case SM_CYSMCAPTION:
        case SM_CXMENUCHECK: case SM_CYMENUCHECK: case SM_CXMENUSIZE: case SM_CYMENUSIZE:
            return MulDiv(Value, Dpi, GetDpiForSystem());
        default:
            return Value;
    }
}

static VOID
ScaleFont(LOGFONTW *Font, UINT Dpi, UINT Base)
{
    Font->lfHeight = MulDiv(Font->lfHeight, Dpi, Base);
    Font->lfWidth = MulDiv(Font->lfWidth, Dpi, Base);
}

BOOL WINAPI
SystemParametersInfoForDpi(UINT Action, UINT Param, PVOID Data, UINT Flags, UINT Dpi)
{
    NONCLIENTMETRICSW *Metrics = Data;
    ICONMETRICSW *Icons = Data;
    UINT Base = GetDpiForSystem();

    if (!Base || !Dpi || !Data || (Action != SPI_GETICONTITLELOGFONT &&
        Action != SPI_GETNONCLIENTMETRICS && Action != SPI_GETICONMETRICS))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    if (!SystemParametersInfoW(Action, Param, Data, Flags))
        return FALSE;
    if (Action == SPI_GETICONTITLELOGFONT)
        ScaleFont(Data, Dpi, Base);
    else if (Action == SPI_GETICONMETRICS)
    {
        Icons->iHorzSpacing = MulDiv(Icons->iHorzSpacing, Dpi, Base);
        Icons->iVertSpacing = MulDiv(Icons->iVertSpacing, Dpi, Base);
        ScaleFont(&Icons->lfFont, Dpi, Base);
    }
    else
    {
#define SCALE_METRIC(Name) Metrics->Name = MulDiv(Metrics->Name, Dpi, Base)
        SCALE_METRIC(iBorderWidth);
        SCALE_METRIC(iScrollWidth);
        SCALE_METRIC(iScrollHeight);
        SCALE_METRIC(iCaptionWidth);
        SCALE_METRIC(iCaptionHeight);
        SCALE_METRIC(iSmCaptionWidth);
        SCALE_METRIC(iSmCaptionHeight);
        SCALE_METRIC(iMenuWidth);
        SCALE_METRIC(iMenuHeight);
#undef SCALE_METRIC
        ScaleFont(&Metrics->lfCaptionFont, Dpi, Base);
        ScaleFont(&Metrics->lfSmCaptionFont, Dpi, Base);
        ScaleFont(&Metrics->lfMenuFont, Dpi, Base);
        ScaleFont(&Metrics->lfStatusFont, Dpi, Base);
        ScaleFont(&Metrics->lfMessageFont, Dpi, Base);
    }
    return TRUE;
}

BOOL WINAPI
EnableNonClientDpiScaling(HWND Window)
{
    if (GetWindowThreadProcessId(Window, NULL) != GetCurrentThreadId())
    {
        SetLastError(ERROR_INVALID_WINDOW_HANDLE);
        return FALSE;
    }
    if (!SetPropW(Window, L"NonClientDpiScaling", (HANDLE)1))
        return FALSE;
    return NtUserSetWindowPos(Window, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOSIZE |
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}
