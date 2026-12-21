/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "accounts.h"
#include <winsock2.h>
#include <wtsapi32.h>
#include "control.h"
#include "rdpdisp.h"
#include "rdp.h"

#define TS_PIPE_PREFIX L"\\\\.\\pipe\\ReactOS.Rdp."
#define TS_KEY_PATH L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server"
#define TS_TCP_PATH TS_KEY_PATH L"\\WinStations\\RDP-Tcp"

typedef struct _CONNECTION
{
    RDP Protocol;
    SOCKET Socket;
    void *Tls;
    struct _STATION *Station;
} CONNECTION;

enum SESSION_COMMAND
{
    SessionInit, SessionPoll, SessionInput, SessionClipboard, SessionRefresh, SessionStart, SessionEnd
};

typedef struct _SESSION_REQUEST
{
    DWORD Command, X, Y, Flags, Type, Size;
    ULONG_PTR Monitor;
} SESSION_REQUEST;

typedef struct _SESSION_UPDATE
{
    DWORD Status, Rid, ShellPid, ClipboardBytes;
    LUID Logon;
    WCHAR User[33];
    LONG MouseX, MouseY;
    RDP_TILE Tile;
} SESSION_UPDATE;

BOOL InitIdentity(void);
void CloseTransport(CONNECTION *Connection);
int TransportReady(CONNECTION *Connection);
int SessionWorker(PCWSTR PipeName);
int ClipboardWorker(void);
BOOL Transfer(HANDLE Pipe, void *Data, DWORD Size, BOOL Write);
BOOL OpenAccounts(HANDLE MonitorPort);
BOOL AccountName(PSID Sid, PWSTR Name);
int ReadClientRandom(const BYTE *Encrypted, unsigned Size, BYTE Random[32]);
BOOL InitStandardIdentity(void);
