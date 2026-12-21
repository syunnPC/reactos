/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <windows.h>
#include <wtsapi32.h>
#include <stdio.h>
#include <wchar.h>

BOOL WINAPI WTSLogoffSession(HANDLE, DWORD, BOOL);

static int Status(void)
{
    WTS_SESSION_INFOW *sessions;
    DWORD count, i, size;
    WCHAR *name;
    wprintf(L" SM_REMOTESESSION = %d\n", GetSystemMetrics(SM_REMOTESESSION));
    if (!WTSEnumerateSessionsW(NULL, 0, 1, &sessions, &count))
    {
        DWORD error = GetLastError();
        fwprintf(stderr, L"Session enumeration failed (%lu)\n", error);
        return error;
    }
    wprintf(L" SESSIONNAME          USERNAME              ID  STATE\n");
    for (i = 0; i < count; ++i)
    {
        name = NULL;
        WTSQuerySessionInformationW(NULL, sessions[i].SessionId, WTSUserName, &name, &size);
        wprintf(L" %-20ls %-20ls %4lu  %ls\n", sessions[i].pWinStationName,
                name ? name : L"", sessions[i].SessionId,
                sessions[i].State == WTSActive ? L"Active" :
                sessions[i].State == WTSDisconnected ? L"Disconnected" : L"Connected");
        WTSFreeMemory(name);
    }
    WTSFreeMemory(sessions);
    return 0;
}

int wmain(int argc, WCHAR **argv)
{
    if (argc == 1 || (argc == 2 && !wcscmp(argv[1], L"status")))
        return Status();
    if (argc == 3 && (!wcscmp(argv[1], L"disconnect") || !wcscmp(argv[1], L"logoff")))
    {
        WCHAR *end;
        DWORD id = wcstoul(argv[2], &end, 10);
        if (!*argv[2] || *end) return ERROR_INVALID_PARAMETER;
        if (!wcscmp(argv[1], L"disconnect"))
            return WTSDisconnectSession(NULL, id, TRUE) ? 0 : GetLastError();
        return WTSLogoffSession(NULL, id, TRUE) ? 0 : GetLastError();
    }
    wprintf(L"qwinsta [status] | disconnect ID | logoff ID\n");
    return ERROR_INVALID_PARAMETER;
}
