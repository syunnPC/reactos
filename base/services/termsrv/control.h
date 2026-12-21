/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define TS_CONTROL_PIPE L"\\\\.\\pipe\\ReactOS.TerminalServices"
#define TS_PROTOCOL_VERSION 1
#define TS_MAX_SESSIONS 32

enum TS_COMMAND
{
    TsEnumerate,
    TsQuery,
    TsDisconnect,
    TsLogoff,
    TsQueryToken
};

typedef struct _TS_REQUEST
{
    DWORD Version, Command, SessionId, Wait;
} TS_REQUEST;

typedef struct _TS_SESSION_INFO
{
    DWORD Id, State;
    DWORD Width, Height, Depth;
    DWORD ShellPid;
    LUID Logon;
    WCHAR Station[32], User[64], Domain[64], Client[32];
} TS_SESSION_INFO;

typedef struct _TS_REPLY
{
    DWORD Version, Error, Count;
    TS_SESSION_INFO Sessions[TS_MAX_SESSIONS];
} TS_REPLY;
