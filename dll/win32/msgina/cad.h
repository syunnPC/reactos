/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define CAD_POLICY_KEY L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"
#define CAD_WINLOGON_KEY L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon"

static inline BOOL
IsSasDisabled(VOID)
{
    static PCWSTR const Keys[] = {CAD_POLICY_KEY, CAD_WINLOGON_KEY};
    DWORD i, Type, Size;
    union { DWORD Number; WCHAR Text[2]; } Value;
    HKEY Key;
    LONG Error;

    for (i = 0; i < ARRAYSIZE(Keys); ++i)
    {
        Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, Keys[i], 0, KEY_QUERY_VALUE, &Key);
        if (Error == ERROR_FILE_NOT_FOUND || Error == ERROR_PATH_NOT_FOUND)
            continue;
        if (Error)
            return FALSE;
        Size = sizeof(Value);
        Error = RegQueryValueExW(Key, L"DisableCAD", NULL, &Type, (PBYTE)&Value, &Size);
        RegCloseKey(Key);
        if (Error == ERROR_FILE_NOT_FOUND)
            continue;
        if (Error)
            return FALSE;
        if (Type == REG_DWORD && Size == sizeof(DWORD))
            return Value.Number == 1;
        /* Older Winlogon configurations use a string. */
        return Type == REG_SZ && Size == sizeof(Value.Text) &&
               Value.Text[0] == L'1' && Value.Text[1] == UNICODE_NULL;
    }
    return FALSE;
}
