/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define LUA_POLICY_KEY L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System"

static inline BOOL
LuaEnabled(VOID)
{
    DWORD Enabled, Size = sizeof(Enabled);
    return RegGetValueW(HKEY_LOCAL_MACHINE, LUA_POLICY_KEY, L"EnableLUA", RRF_RT_REG_DWORD,
                        NULL, &Enabled, &Size) != ERROR_SUCCESS || Enabled != 0;
}

/* The section identifies a handle in LSASS. It never grants access to it. */
typedef struct
{
    DWORD ProcessId;
    HANDLE Token;
} LUA_TOKEN_REFERENCE;

static inline VOID
LuaSectionName(PWSTR Name, LUID Id)
{
    _swprintf(Name, L"Global\\ReactOS.AppInfo.%08lx%08lx", Id.HighPart, Id.LowPart);
}
