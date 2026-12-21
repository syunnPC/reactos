/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "winlogon.h"
#include "volume.h"

static BOOL
SetLivePath(PCWSTR KeyName, PCWSTR Value, PCWSTR Path)
{
    HKEY Key;
    LONG Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, KeyName, 0, KEY_SET_VALUE, &Key);
    if (Error == ERROR_SUCCESS)
    {
        Error = RegSetValueExW(Key, Value, 0, REG_SZ, (const BYTE *)Path,
                               (wcslen(Path) + 1) * sizeof(WCHAR));
        RegCloseKey(Key);
    }
    if (Error != ERROR_SUCCESS)
        SetLastError(Error);
    return Error == ERROR_SUCCESS;
}

/* Resolve writable storage once, before the SCM opens the event logs. */
BOOL
InitializeLiveProfiles(VOID)
{
    static PCWSTR const Logs[] = {L"Application", L"Security", L"System"};
    WCHAR Profiles[] = L"?:\\Users", Path[MAX_PATH], Key[MAX_PATH];
    DWORD Enabled, Size = sizeof(Enabled), i;
    WCHAR Drive;

    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
                     L"LiveProfiles", RRF_RT_REG_DWORD, NULL, &Enabled, &Size) != ERROR_SUCCESS ||
        Enabled != 1)
        return TRUE;

    Drive = FindPersistentRoot();
    if (!Drive)
        Drive = ScratchDrive();
    if (!Drive)
        return FALSE;

    Profiles[0] = Drive;
    if (!SetLivePath(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
                     L"ProfilesDirectory", Profiles))
        return FALSE;

    for (i = 0; i < ARRAYSIZE(Logs); ++i)
    {
        StringCchPrintfW(Key, ARRAYSIZE(Key), L"SYSTEM\\CurrentControlSet\\Services\\EventLog\\%s", Logs[i]);
        StringCchPrintfW(Path, ARRAYSIZE(Path), L"%c:\\%s.evt", Drive, Logs[i]);
        if (!SetLivePath(Key, L"File", Path))
            return FALSE;
    }
    return TRUE;
}
