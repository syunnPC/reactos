/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Inspect and change the primary Win32 display mode
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static void
PrintStatus(void)
{
    HKEY Key;
    WCHAR Text[320];
    DWORD Type, Size = sizeof(Text);

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\intelg6\\Diagnostics",
                      0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
        return;
    if (RegQueryValueExW(Key, L"Status", NULL, &Type, (LPBYTE)Text, &Size) == ERROR_SUCCESS &&
        Type == REG_SZ && Size >= sizeof(WCHAR) && !(Size % sizeof(WCHAR)) && !Text[Size / sizeof(WCHAR) - 1])
        wprintf(L"intelg6 %ls\n", Text);
    RegCloseKey(Key);
}

static DWORD
Dimension(PCWSTR Text)
{
    PWSTR End;
    DWORD Value;

    if (*Text < L'0' || *Text > L'9')
        return 0;
    Value = wcstoul(Text, &End, 10);
    return *End || Value == MAXDWORD ? 0 : Value;
}

static void
PrintMode(const DEVMODEW *Mode)
{
    wprintf(L"%lux%lu %lu bpp ", Mode->dmPelsWidth, Mode->dmPelsHeight, Mode->dmBitsPerPel);
    if (Mode->dmDisplayFrequency > 1)
        wprintf(L"%lu Hz", Mode->dmDisplayFrequency);
    else
        wprintf(L"default Hz");
}

static BOOL
ChangeMode(PCWSTR Name, DEVMODEW *Mode)
{
    DEVMODEW Actual = {0};
    LONG Result;

    Mode->dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    Result = ChangeDisplaySettingsExW(Name, Mode, NULL, 0, NULL);
    if (Result != DISP_CHANGE_SUCCESSFUL)
    {
        wprintf(L"ChangeDisplaySettingsEx failed (%ld)\n", Result);
        return FALSE;
    }
    RedrawWindow(GetDesktopWindow(), NULL, NULL,
                 RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    Actual.dmSize = sizeof(Actual);
    if (!EnumDisplaySettingsW(Name, ENUM_CURRENT_SETTINGS, &Actual) ||
        Actual.dmPelsWidth != Mode->dmPelsWidth || Actual.dmPelsHeight != Mode->dmPelsHeight)
    {
        wprintf(L"Could not verify the new resolution\n");
        return FALSE;
    }
    wprintf(L"Switched to ");
    PrintMode(&Actual);
    wprintf(L"\n");
    fflush(NULL);
    return TRUE;
}

int
wmain(int argc, WCHAR **argv)
{
    DISPLAY_DEVICEW Adapter = {0};
    DEVMODEW Current = {0}, Mode = {0}, Target = {0};
    DWORD Index, Width = 0, Height = 0;
    BOOL List = argc == 1 || (argc == 2 && !_wcsicmp(argv[1], L"/modes"));
    BOOL Test = argc == 4 && !_wcsicmp(argv[1], L"/test");

    if (!List && ((argc != 3 && !Test) || !(Width = Dimension(argv[argc - 2])) ||
                  !(Height = Dimension(argv[argc - 1]))))
    {
        wprintf(L"Usage: mwdisp [/modes] | mwdisp [/test] width height\n");
        return 2;
    }

    PrintStatus();
    Adapter.cb = sizeof(Adapter);
    for (Index = 0; EnumDisplayDevicesW(NULL, Index, &Adapter, 0); ++Index)
        if (Adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)
            break;
    Current.dmSize = sizeof(Current);
    if (!(Adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) ||
        !EnumDisplaySettingsW(Adapter.DeviceName, ENUM_CURRENT_SETTINGS, &Current))
    {
        wprintf(L"Cannot query the primary display (error %lu)\n", GetLastError());
        return 1;
    }
    wprintf(L"%ls  %ls\nCurrent ", Adapter.DeviceName, Adapter.DeviceString);
    PrintMode(&Current);
    wprintf(L"\n");

    Mode.dmSize = sizeof(Mode);
    for (Index = 0; EnumDisplaySettingsW(Adapter.DeviceName, Index, &Mode); ++Index)
    {
        if (List)
        {
            wprintf(L"  ");
            PrintMode(&Mode);
            wprintf(Index % 2 ? L"\n" : L"    ");
            continue;
        }
        if (Mode.dmPelsWidth != Width || Mode.dmPelsHeight != Height || Mode.dmBitsPerPel != Current.dmBitsPerPel)
            continue;
        if (!Target.dmSize || Mode.dmDisplayFrequency == Current.dmDisplayFrequency)
            Target = Mode;
        if (Target.dmDisplayFrequency == Current.dmDisplayFrequency)
            break;
    }
    if (List)
    {
        if (Index % 2)
            wprintf(L"\n");
        if (!Index)
            wprintf(L"No display modes available\n");
        return !Index;
    }
    if (!Target.dmSize)
    {
        wprintf(L"%lux%lu unavailable at %lu bpp. Run mwdisp /modes.\n", Width, Height, Current.dmBitsPerPel);
        return 1;
    }
    if (!ChangeMode(Adapter.DeviceName, &Target))
    {
        if (Test)
            ChangeMode(Adapter.DeviceName, &Current);
        return 1;
    }
    if (Test)
    {
        Sleep(3000);
        if (!ChangeMode(Adapter.DeviceName, &Current))
            return 1;
    }
    return 0;
}
