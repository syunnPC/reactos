/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "termsrv.h"
#include <tlhelp32.h>
#include <winsvc.h>
#include <bcrypt.h>
#include <reactos/subsys/sm/smmsg.h>

typedef struct _STATION
{
    TS_SESSION_INFO Info;
    HANDLE Pipe;
    CONNECTION *Connection;
    DWORD Rid, DesktopWidth, DesktopHeight;
    BOOL InUse, Stopping;
} STATION;

static STATION Stations[TS_MAX_SESSIONS - 1];
static CRITICAL_SECTION Lock;
static HANDLE SmPort, MonitorPort;
static volatile LONG Clients;
static SERVICE_STATUS_HANDLE ServiceHandle;
static SERVICE_STATUS ServiceStatus = {SERVICE_WIN32_OWN_PROCESS, SERVICE_START_PENDING};
static HANDLE StopEvent;

static VOID WINAPI
ServiceControl(DWORD Code)
{
    if (Code == SERVICE_CONTROL_STOP || Code == SERVICE_CONTROL_SHUTDOWN)
        SetEvent(StopEvent);
    else if (Code == SERVICE_CONTROL_INTERROGATE)
        SetServiceStatus(ServiceHandle, &ServiceStatus);
}

static VOID
ReportRunning(VOID)
{
    if (!ServiceHandle)
        return;
    ServiceStatus.dwCurrentState = SERVICE_RUNNING;
    ServiceStatus.dwWaitHint = 0;
    ServiceStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(ServiceHandle, &ServiceStatus);
}

static void
ConsoleInfo(TS_SESSION_INFO *Info)
{
    PROCESSENTRY32W entry = {sizeof(entry)};
    HANDLE snapshot, process, token;
    TOKEN_STATISTICS stats;
    BYTE buffer[256];
    DWORD size, id;
    HDC dc;

    ZeroMemory(Info, sizeof(*Info));
    wcscpy(Info->Station, L"Console");
    Info->State = WTSConnected;
    Info->Width = GetSystemMetrics(SM_CXSCREEN);
    Info->Height = GetSystemMetrics(SM_CYSCREEN);
    dc = GetDC(NULL);
    if (dc)
    {
        Info->Depth = GetDeviceCaps(dc, BITSPIXEL);
        ReleaseDC(NULL, dc);
    }
    snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return;
    if (Process32FirstW(snapshot, &entry))
    {
        do
        {
            if (_wcsicmp(entry.szExeFile, L"explorer.exe") ||
                !ProcessIdToSessionId(entry.th32ProcessID, &id) || id)
                continue;
            process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, entry.th32ProcessID);
            if (!process) continue;
            if (OpenProcessToken(process, TOKEN_QUERY, &token))
            {
                if (GetTokenInformation(token, TokenStatistics, &stats, sizeof(stats), &size) &&
                    GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) &&
                    AccountName(((TOKEN_USER *)buffer)->User.Sid, Info->User))
                {
                    Info->Logon = stats.AuthenticationId;
                    Info->ShellPid = entry.th32ProcessID;
                    wcscpy(Info->Domain, L"MINWIN");
                    Info->State = WTSActive;
                }
                CloseHandle(token);
            }
            CloseHandle(process);
        } while (!Info->ShellPid && Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

static void DestroyStation(STATION *Station)
{
    DWORD id = Station->Info.Id;
    HANDLE pipe = Station->Pipe;
    if (pipe && pipe != INVALID_HANDLE_VALUE)
    {
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    if (id) SmStopCsr(SmPort, id);
    if (MonitorPort && Station->Info.ShellPid)
    {
        /* Final token references can outlive the SMSS stop reply. */
        DWORD delay;
        for (delay = 50; delay <= 1600; delay *= 2)
        {
            if (DeleteLogon(&Station->Info.Logon) != STATUS_BAD_LOGON_SESSION_STATE)
                break;
            Sleep(delay);
        }
    }
    EnterCriticalSection(&Lock);
    ZeroMemory(Station, sizeof(*Station));
    LeaveCriticalSection(&Lock);
}

static BOOL
Identify(HANDLE Pipe, BOOL *Admin, BOOL *System, DWORD *Session)
{
    BYTE buffer[2048];
    HANDLE token;
    DWORD size, i;
    TOKEN_GROUPS *groups = (TOKEN_GROUPS *)buffer;
    BOOL ok;

    *Admin = *System = FALSE;
    if (!ImpersonateNamedPipeClient(Pipe))
        return FALSE;
    ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token);
    if (!RevertToSelf()) ExitProcess(ERROR_CANNOT_IMPERSONATE);
    if (!ok) return FALSE;
    ok = GetTokenInformation(token, TokenSessionId, Session, sizeof(*Session), &size) &&
         GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size);
    if (ok && IsWellKnownSid(((TOKEN_USER *)buffer)->User.Sid, WinLocalSystemSid))
    {
        PRIVILEGE_SET required = {1, PRIVILEGE_SET_ALL_NECESSARY, {{{SE_TCB_PRIVILEGE, 0}, 0}}};
        *Admin = TRUE;
        if (!PrivilegeCheck(token, &required, System))
            *System = FALSE;
    }
    else if (ok && GetTokenInformation(token, TokenGroups, buffer, sizeof(buffer), &size))
    {
        for (i = 0; i < groups->GroupCount; ++i)
            if ((groups->Groups[i].Attributes & SE_GROUP_ENABLED) &&
                IsWellKnownSid(groups->Groups[i].Sid, WinBuiltinAdministratorsSid))
                *Admin = TRUE;
    }
    CloseHandle(token);
    return ok;
}

static DWORD
ControlRequest(HANDLE pipe, const TS_REQUEST *r, TS_REPLY *reply)
{
    DWORD i, caller, error = ERROR_SUCCESS;
    BOOL admin, system;
    STATION *s = NULL, *destroy = NULL;
    TS_SESSION_INFO *info = reply->Sessions;

    if (r->Version != TS_PROTOCOL_VERSION || r->Command > TsQueryToken)
        return ERROR_INVALID_PARAMETER;
    if (!Identify(pipe, &admin, &system, &caller))
        return ERROR_ACCESS_DENIED;
    if (r->Command == TsQueryToken && !system)
        return ERROR_PRIVILEGE_NOT_HELD;
    if (r->Command != TsEnumerate && !admin && caller != r->SessionId)
        return ERROR_ACCESS_DENIED;
    if (r->Command == TsEnumerate || !r->SessionId)
    {
        ConsoleInfo(info);
        reply->Count = 1;
    }
    EnterCriticalSection(&Lock);
    for (i = 0; i < ARRAYSIZE(Stations); ++i)
    {
        STATION *candidate = Stations + i;
        if (!candidate->InUse || candidate->Stopping || !candidate->Info.Id)
            continue;
        if (r->Command == TsEnumerate)
            info[reply->Count++] = candidate->Info;
        else if (candidate->Info.Id == r->SessionId)
        {
            s = candidate;
            *info = s->Info;
            reply->Count = 1;
            break;
        }
    }
    if (!reply->Count)
        error = ERROR_CTX_WINSTATION_NOT_FOUND;
    else if (r->Command == TsQueryToken && !info->ShellPid)
        error = ERROR_NO_TOKEN;
    else if (r->Command == TsLogoff || r->Command == TsDisconnect)
    {
        if (!s)
            error = ERROR_NOT_SUPPORTED;
        else
        {
            if (r->Command == TsLogoff)
                s->Stopping = TRUE;
            if (s->Connection)
                shutdown(s->Connection->Socket, SD_BOTH);
            else if (s->Stopping)
                destroy = s;
        }
    }
    LeaveCriticalSection(&Lock);
    if (destroy) DestroyStation(destroy);
    if (!error && s && r->Wait && (r->Command == TsLogoff || r->Command == TsDisconnect))
    {
        for (i = 0; i < 300; ++i)
        {
            BOOL done;
            EnterCriticalSection(&Lock);
            done = s->Info.Id != r->SessionId || (r->Command == TsDisconnect && !s->Connection);
            LeaveCriticalSection(&Lock);
            if (done) return ERROR_SUCCESS;
            Sleep(50);
        }
        return ERROR_TIMEOUT;
    }
    return error;
}

static DWORD WINAPI
ControlThread(void *Context)
{
    HANDLE pipe = Context;
    TS_REQUEST request;
    TS_REPLY reply;
    DWORD size;

    for (;;)
    {
        if (ConnectNamedPipe(pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED)
        {
            if (ReadFile(pipe, &request, sizeof(request), &size, NULL) && size == sizeof(request))
            {
                ZeroMemory(&reply, sizeof(reply));
                reply.Version = TS_PROTOCOL_VERSION;
                reply.Error = ControlRequest(pipe, &request, &reply);
                size = FIELD_OFFSET(TS_REPLY, Sessions) + reply.Count * sizeof(TS_SESSION_INFO);
                if (Transfer(pipe, &reply, size, TRUE))
                    FlushFileBuffers(pipe);
            }
        }
        DisconnectNamedPipe(pipe);
    }
    return 0;
}

static BOOL
StartControl(void)
{
    SID authenticated = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_AUTHENTICATED_USER_RID}};
    SECURITY security;
    HANDLE pipe, thread;
    DWORD i;
    if (!SecurityFor(&security, &authenticated, FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES, 0))
        return FALSE;
    for (i = 0; i < 4; ++i)
    {
        pipe = CreateNamedPipeW(TS_CONTROL_PIPE, PIPE_ACCESS_DUPLEX | (i ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE),
                                PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 4,
                                sizeof(TS_REPLY), sizeof(TS_REQUEST), 0, &security.Attributes);
        if (pipe == INVALID_HANDLE_VALUE) return FALSE;
        thread = CreateThread(NULL, 0, ControlThread, pipe, 0, NULL);
        if (!thread) return FALSE;
        CloseHandle(thread);
    }
    return TRUE;
}

static BOOL
Issue(CONNECTION *Connection, SESSION_REQUEST *Request)
{
    return Connection->Station &&
           Transfer(Connection->Station->Pipe, Request, sizeof(*Request), TRUE);
}

int RdpInput(RDP *Client, unsigned Type, unsigned Flags, unsigned X, unsigned Y)
{
    CONNECTION *connection = Client->Context;
    SESSION_REQUEST request = {Type == TS_REFRESH ? SessionRefresh : SessionInput, X, Y, Flags, Type};
    if (Type == TS_MOUSE)
    {
        if (connection->Station)
        {
            request.X = X * connection->Station->DesktopWidth / Client->Width;
            request.Y = Y * connection->Station->DesktopHeight / Client->Height;
        }
        Client->MouseX = request.X;
        Client->MouseY = request.Y;
    }
    return !connection->Station || Issue(connection, &request);
}

int RdpClipboard(RDP *Client, const uint8_t *Text, size_t Bytes)
{
    CONNECTION *connection = Client->Context;
    SESSION_REQUEST request = {SessionClipboard};
    if (!connection->Station || !connection->Station->Info.ShellPid) return 1;
    request.Size = Bytes;
    return Issue(connection, &request) &&
           Transfer(connection->Station->Pipe, (void *)Text, request.Size, TRUE);
}

static BOOL
NewStation(CONNECTION *Connection)
{
    SECURITY security;
    WCHAR name[96], command[MAX_PATH + 128];
    UNICODE_STRING line;
    HANDLE server, worker, process, monitor = NULL;
    DWORD i, id = 0, mode = PIPE_WAIT, random[4];
    STATION *s = NULL;
    SESSION_REQUEST request = {SessionInit};
    RDP *c = &Connection->Protocol;
    NTSTATUS status;

    if (BCryptGenRandom(NULL, (BYTE *)random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) ||
        !SecurityFor(&security, NULL, 0, 0))
        return FALSE;
    EnterCriticalSection(&Lock);
    for (i = 0; i < ARRAYSIZE(Stations); ++i)
        if (!Stations[i].InUse)
        {
            s = Stations + i;
            s->InUse = TRUE;
            s->Connection = Connection;
            Connection->Station = s;
            break;
        }
    LeaveCriticalSection(&Lock);
    if (!s) return FALSE;

    _swprintf(name, TS_PIPE_PREFIX L"%08lx%08lx%08lx%08lx", random[0], random[1], random[2], random[3]);
    s->Pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                               PIPE_TYPE_BYTE | PIPE_NOWAIT, 1, TS_CLIP_LIMIT, TS_CLIP_LIMIT, 0, &security.Attributes);
    if (s->Pipe == INVALID_HANDLE_VALUE) return FALSE;
    /* SMSS resolves the first token as a DOS path. Use the trusted broker image. */
    i = GetModuleFileNameW(NULL, command, MAX_PATH);
    if (!i || i >= MAX_PATH || wcschr(command, L' ')) return FALSE;
    _swprintf(command + i, L" --worker %s", name);
    RtlInitUnicodeString(&line, command);
    status = SmStartCsr(SmPort, &id, &line, &server, &worker);
    if (!NT_SUCCESS(status) || !id)
    {
        DbgPrint("termsrv: SmStartCsr failed %08lx\n", status);
        return FALSE;
    }
    EnterCriticalSection(&Lock);
    s->Info.Id = id;
    s->Info.State = WTSConnected;
    s->DesktopWidth = s->Info.Width = request.X = c->Width;
    s->DesktopHeight = s->Info.Height = request.Y = c->Height;
    s->Info.Depth = c->Bpp;
    _swprintf(s->Info.Station, L"RDP-Tcp#%lu", id);
    wcscpy(s->Info.Client, (PCWSTR)c->Client);
    LeaveCriticalSection(&Lock);

    process = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, HandleToUlong(worker));
    if (!process) return FALSE;
    if (MonitorPort && !DuplicateHandle(GetCurrentProcess(), MonitorPort, process, &monitor, 0, FALSE, DUPLICATE_SAME_ACCESS))
    {
        CloseHandle(process);
        return FALSE;
    }
    request.Monitor = (ULONG_PTR)monitor;
    for (i = 0; i < 600; ++i)
    {
        if (ConnectNamedPipe(s->Pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED)
            break;
        if (WaitForSingleObject(process, 50) != WAIT_TIMEOUT)
            break;
    }
    CloseHandle(process);
    return i < 600 && SetNamedPipeHandleState(s->Pipe, &mode, NULL, NULL) && Issue(Connection, &request);
}

static BOOL
AuthenticateStation(CONNECTION *Connection, SESSION_UPDATE *Update)
{
    STATION *s = Connection->Station, *existing = NULL;
    SESSION_REQUEST request = {SessionStart};
    DWORD i;
    EnterCriticalSection(&Lock);
    for (i = 0; i < ARRAYSIZE(Stations); ++i)
    {
        STATION *other = Stations + i;
        if (!other->InUse || other == s || other->Stopping || other->Connection ||
            other->Info.State != WTSDisconnected || other->Rid != Update->Rid ||
            _wcsicmp(other->Info.User, Update->User))
            continue;
        existing = other;
        break;
    }
    if (existing)
    {
        existing->Connection = Connection;
        existing->Info.State = WTSActive;
        existing->Info.Width = s->Info.Width;
        existing->Info.Height = s->Info.Height;
        existing->Info.Depth = s->Info.Depth;
        wcscpy(existing->Info.Client, s->Info.Client);
        s->Stopping = TRUE;
        Connection->Station = existing;
        request.Command = SessionRefresh;
    }
    else
        s->Rid = Update->Rid;
    LeaveCriticalSection(&Lock);
    if (existing)
        DestroyStation(s);
    return Issue(Connection, &request);
}

/* Keep the original PDEV and live window layout across a differently sized
 * reconnect. Round both edges up so each output pixel belongs to exactly
 * one dirty tile, using the same inverse mapping as incoming pointer events. */
static BOOL
SendTile(RDP *c, const STATION *s, const RDP_TILE *tile)
{
    DWORD sw = s->DesktopWidth, sh = s->DesktopHeight;
    DWORD left, right, top, bottom, x, y, w, h, row, col;
    uint32_t pixels[RDP_TILE_WIDTH * RDP_TILE_HEIGHT];

    if (sw == c->Width && sh == c->Height)
        return RdpBitmap(c, tile->X, tile->Y, tile->Width, tile->Height,
                         (const uint32_t *)tile->Pixels);

    left = (tile->X * c->Width + sw - 1) / sw;
    right = ((tile->X + tile->Width) * c->Width + sw - 1) / sw;
    top = (tile->Y * c->Height + sh - 1) / sh;
    bottom = ((tile->Y + tile->Height) * c->Height + sh - 1) / sh;
    for (y = top; y < bottom; y += RDP_TILE_HEIGHT)
    {
        h = min(RDP_TILE_HEIGHT, bottom - y);
        for (x = left; x < right; x += RDP_TILE_WIDTH)
        {
            w = min(RDP_TILE_WIDTH, right - x);
            for (row = 0; row < h; ++row)
            {
                DWORD sy = (y + row) * sh / c->Height - tile->Y;
                for (col = 0; col < w; ++col)
                {
                    DWORD sx = (x + col) * sw / c->Width - tile->X;
                    pixels[row * w + col] = tile->Pixels[sy * tile->Width + sx];
                }
            }
            if (!RdpBitmap(c, x, y, w, h, pixels))
                return FALSE;
        }
    }
    return TRUE;
}

static BOOL
UpdateDesktop(CONNECTION *Connection, BOOL *Idle, BOOL *WorkerFailed)
{
    SESSION_REQUEST request = {SessionPoll};
    SESSION_UPDATE update;
    STATION *s = Connection->Station;
    RDP *c = &Connection->Protocol;
    RDP_TILE *tile = &update.Tile;
    if (!Issue(Connection, &request) || !Transfer(s->Pipe, &update, sizeof(update), FALSE))
    {
        *WorkerFailed = TRUE;
        return FALSE;
    }
    if (update.ClipboardBytes)
    {
        if (update.ClipboardBytes > sizeof(c->Local) ||
            !Transfer(s->Pipe, c->Local, update.ClipboardBytes, FALSE))
            return FALSE;
        c->LocalBytes = update.ClipboardBytes;
        if (!RdpAnnounce(c)) return FALSE;
    }
    if (update.Rid && !s->Rid)
        return AuthenticateStation(Connection, &update);
    if (update.ShellPid && !s->Info.ShellPid)
    {
        EnterCriticalSection(&Lock);
        s->Info.ShellPid = update.ShellPid;
        s->Info.Logon = update.Logon;
        s->Info.State = WTSActive;
        wcscpy(s->Info.User, update.User);
        wcscpy(s->Info.Domain, L"MINWIN");
        LeaveCriticalSection(&Lock);
    }
    if ((DWORD)update.MouseX < s->DesktopWidth && (DWORD)update.MouseY < s->DesktopHeight &&
        (c->MouseX != (DWORD)update.MouseX || c->MouseY != (DWORD)update.MouseY))
    {
        c->MouseX = update.MouseX;
        c->MouseY = update.MouseY;
        if (!RdpPointer(c, c->MouseX * c->Width / s->DesktopWidth,
                       c->MouseY * c->Height / s->DesktopHeight))
            return FALSE;
    }
    *Idle = !tile->Width && !tile->Pointer;
    if (tile->Pointer)
        return RdpShape(c, tile->X, tile->Y,
                        tile->Pointer == RDP_POINTER_COLOR ? (const BYTE *)tile->Pixels : NULL,
                        tile->Pointer != RDP_POINTER_HIDDEN);
    return !tile->Width || SendTile(c, s, tile);
}

static DWORD WINAPI
ClientThread(void *Param)
{
    CONNECTION *connection = Param;
    RDP *c = &connection->Protocol;
    STATION *s;
    BOOL idle = FALSE, failed = FALSE, destroy;
    int ready;
    u_long nonblocking = 1;

    c->Context = connection;
    if (!ioctlsocket(connection->Socket, FIONBIO, &nonblocking) && RdpConnect(c) && NewStation(connection))
    {
        for (;;)
        {
            ready = TransportReady(connection);
            if (ready < 0 || (ready && !RdpReceive(c)))
                break;
            if (!UpdateDesktop(connection, &idle, &failed))
                break;
            if (idle && !ready) Sleep(15);
        }
    }
    if ((s = connection->Station))
    {
        EnterCriticalSection(&Lock);
        destroy = s->Stopping || failed || !s->Info.ShellPid;
        s->Connection = NULL;
        s->Stopping = destroy;
        s->Info.State = WTSDisconnected;
        LeaveCriticalSection(&Lock);
        if (destroy) DestroyStation(s);
    }
    CloseTransport(connection);
    SecureZeroMemory(connection, sizeof(*connection));
    LocalFree(connection);
    InterlockedDecrement(&Clients);
    return 0;
}

static int
RunServer(void)
{
    WSADATA data;
    SOCKET listener, client;
    struct sockaddr_in address = {0};
    DWORD layer = 2, port = 3389, deny = 1, size = sizeof(DWORD), timeout = 20000;
    HANDLE thread;
    CONNECTION *connection;

    if (NtCurrentPeb()->SessionId || !OpenAccounts(MonitorPort) ||
        !NT_SUCCESS(SmConnectToSm(NULL, NULL, 0, &SmPort)))
        return ERROR_ACCESS_DENIED;
    InitializeCriticalSection(&Lock);
    if (!StartControl()) return GetLastError();
    RegGetValueW(HKEY_LOCAL_MACHINE, TS_KEY_PATH, L"fDenyTSConnections", RRF_RT_REG_DWORD, NULL, &deny, &size);
    if (deny)
    {
        ReportRunning();
        if (StopEvent)
            WaitForSingleObject(StopEvent, INFINITE);
        else
            Sleep(INFINITE);
        return ERROR_SUCCESS;
    }
    RegGetValueW(HKEY_LOCAL_MACHINE, TS_TCP_PATH, L"PortNumber", RRF_RT_REG_DWORD, NULL, &port, &size);
    if (!port || port > 65535 || !InitIdentity() || WSAStartup(MAKEWORD(2,2), &data))
        return ERROR_NOT_READY;
    RegGetValueW(HKEY_LOCAL_MACHINE, TS_TCP_PATH, L"SecurityLayer", RRF_RT_REG_DWORD, NULL, &layer, &size);
    if (layer == 1 && !InitStandardIdentity())
        layer = 2;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    address.sin_family = AF_INET;
    address.sin_port = htons((USHORT)port);
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&address, sizeof(address)) ||
        listen(listener, SOMAXCONN))
        return WSAGetLastError();
    DbgPrint("termsrv: listening on TCP %lu\n", port);
    ReportRunning();
    while (!StopEvent || WaitForSingleObject(StopEvent, 0) == WAIT_TIMEOUT)
    {
        struct timeval timeoutValue = {1, 0};
        fd_set readSet;
        int ready;

        FD_ZERO(&readSet);
        FD_SET(listener, &readSet);
        ready = select(0, &readSet, NULL, NULL, &timeoutValue);
        if (ready == SOCKET_ERROR)
            break;
        if (!ready)
            continue;
        client = accept(listener, NULL, NULL);
        if (client == INVALID_SOCKET)
            break;

        if (InterlockedIncrement(&Clients) > TS_MAX_SESSIONS ||
            !(connection = LocalAlloc(LPTR, sizeof(*connection))))
        {
            InterlockedDecrement(&Clients);
            closesocket(client);
            continue;
        }
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof(timeout));
        connection->Protocol.AllowLegacy = layer == 1;
        connection->Socket = client;
        thread = CreateThread(NULL, 0, ClientThread, connection, 0, NULL);
        if (thread) CloseHandle(thread);
        else
        {
            InterlockedDecrement(&Clients);
            closesocket(client);
            LocalFree(connection);
        }
    }
    if (StopEvent && WaitForSingleObject(StopEvent, 0) == WAIT_OBJECT_0)
    {
        DWORD i;
        ServiceStatus.dwCurrentState = SERVICE_STOP_PENDING;
        ServiceStatus.dwControlsAccepted = 0;
        ServiceStatus.dwWaitHint = 30000;
        SetServiceStatus(ServiceHandle, &ServiceStatus);
        closesocket(listener);
        EnterCriticalSection(&Lock);
        for (i = 0; i < ARRAYSIZE(Stations); ++i)
        {
            STATION *s = &Stations[i];
            if (!s->InUse || s->Stopping)
                continue;
            s->Stopping = TRUE;
            if (s->Connection)
                shutdown(s->Connection->Socket, SD_BOTH);
            else
                DestroyStation(s);
        }
        LeaveCriticalSection(&Lock);
        for (i = 0; Clients && i < 200; ++i)
            Sleep(100);
        return ERROR_SUCCESS;
    }
    timeout = WSAGetLastError();
    closesocket(listener);
    return timeout;
}

static VOID WINAPI
ServiceMain(DWORD Count, PWSTR *Arguments)
{
    StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!StopEvent)
        return;
    ServiceHandle = RegisterServiceCtrlHandlerW(L"TermService", ServiceControl);
    if (ServiceHandle)
    {
        ServiceStatus.dwWaitHint = 30000;
        SetServiceStatus(ServiceHandle, &ServiceStatus);
        ServiceStatus.dwWin32ExitCode = RunServer();
        ServiceStatus.dwCurrentState = SERVICE_STOPPED;
        ServiceStatus.dwControlsAccepted = 0;
        ServiceStatus.dwWaitHint = 0;
        SetServiceStatus(ServiceHandle, &ServiceStatus);
    }
    CloseHandle(StopEvent);
}

int wmain(int argc, WCHAR **argv)
{
    if (argc == 1)
    {
        SERVICE_TABLE_ENTRYW Table[] = {{L"TermService", ServiceMain}, {NULL, NULL}};
        return StartServiceCtrlDispatcherW(Table) ? ERROR_SUCCESS : GetLastError();
    }
    if (argc == 3 && !wcscmp(argv[1], L"--worker"))
        return SessionWorker(argv[2]);
    if (argc == 2 && !wcscmp(argv[1], L"--clipboard"))
        return ClipboardWorker();
    if (argc == 3 && !wcscmp(argv[1], L"--srm-port"))
    {
        MonitorPort = (HANDLE)(ULONG_PTR)wcstoul(argv[2], NULL, 16);
        return MonitorPort ? RunServer() : ERROR_INVALID_HANDLE;
    }
    return ERROR_INVALID_PARAMETER;
}
