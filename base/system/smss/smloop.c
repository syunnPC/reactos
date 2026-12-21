/*
 * PROJECT:         ReactOS Windows-Compatible Session Manager
 * LICENSE:         BSD 2-Clause License
 * FILE:            base/system/smss/smloop.c
 * PURPOSE:         Main SMSS Code
 * PROGRAMMERS:     Alex Ionescu
 */

/* INCLUDES *******************************************************************/

#include "smss.h"
#include <ndk/sefuncs.h>

#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

typedef struct _SMP_CLIENT_CONTEXT
{
    PSMP_SUBSYSTEM Subsystem;
    HANDLE ProcessHandle;
    HANDLE PortHandle;
    LIST_ENTRY Entry;
    PVOID Key;
    HANDLE ProcessId;
    LONG References;
} SMP_CLIENT_CONTEXT, *PSMP_CLIENT_CONTEXT;

typedef
NTSTATUS
(NTAPI *PSM_API_HANDLER)(
    _In_ PSM_API_MSG SmApiMsg,
    _In_ PSMP_CLIENT_CONTEXT ClientContext,
    _In_ HANDLE SmApiPort);

/* API HANDLERS ***************************************************************/

static NTSTATUS
SmpCheckAdminOrSystem(PSMP_CLIENT_CONTEXT Client)
{
    static const SID SystemSid = {SID_REVISION, 1, {SECURITY_NT_AUTHORITY}, {SECURITY_LOCAL_SYSTEM_RID}};
    static const struct
    {
        UCHAR Revision, SubAuthorityCount;
        SID_IDENTIFIER_AUTHORITY Authority;
        ULONG SubAuthority[2];
    } AdminSid = {SID_REVISION, 2, {SECURITY_NT_AUTHORITY}, {SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS}};
    HANDLE Token;
    ULONG Length = 0, Index;
    PTOKEN_USER User = NULL;
    PTOKEN_GROUPS Groups = NULL;
    BOOLEAN Allowed = FALSE;
    NTSTATUS Status;

    Status = NtOpenProcessToken(Client->ProcessHandle, TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtQueryInformationToken(Token, TokenUser, NULL, 0, &Length);
    if (Status == STATUS_BUFFER_TOO_SMALL && Length)
    {
        User = RtlAllocateHeap(SmpHeap, 0, Length);
        if (User && NT_SUCCESS(NtQueryInformationToken(Token, TokenUser, User, Length, &Length)))
            Allowed = RtlEqualSid(User->User.Sid, (PSID)&SystemSid);
        if (User)
            RtlFreeHeap(SmpHeap, 0, User);
    }
    if (!Allowed)
    {
        Length = 0;
        Status = NtQueryInformationToken(Token, TokenGroups, NULL, 0, &Length);
        if (Status == STATUS_BUFFER_TOO_SMALL && Length)
        {
            Groups = RtlAllocateHeap(SmpHeap, 0, Length);
            if (Groups && NT_SUCCESS(NtQueryInformationToken(Token, TokenGroups, Groups, Length, &Length)))
            {
                for (Index = 0; Index < Groups->GroupCount; ++Index)
                {
                    if ((Groups->Groups[Index].Attributes & SE_GROUP_ENABLED) &&
                        RtlEqualSid(Groups->Groups[Index].Sid, (PSID)&AdminSid))
                    {
                        Allowed = TRUE;
                        break;
                    }
                }
            }
            if (Groups)
                RtlFreeHeap(SmpHeap, 0, Groups);
        }
    }
    NtClose(Token);
    return Allowed ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

static NTSTATUS
SmpCreateClientSession(PSM_API_MSG SmApiMsg, PSMP_CLIENT_CONTEXT ClientContext, BOOLEAN Foreign)
{
    PSM_EXEC_PGM_MSG Request = &SmApiMsg->u.ExecPgm;
    PSM_CREATE_FOREIGN_SESSION_MSG Create = &SmApiMsg->u.CreateForeignSession;
    RTL_USER_PROCESS_INFORMATION Info = Foreign ? Create->ProcessInformation : Request->ProcessInformation;
    PROCESS_BASIC_INFORMATION Process;
    THREAD_BASIC_INFORMATION Thread;
    ULONG SessionId, CallerSession;
    NTSTATUS Status;

    Status = NtDuplicateObject(
        ClientContext->ProcessHandle, Info.ProcessHandle, NtCurrentProcess(), &Info.ProcessHandle, 0, 0,
        DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = NtDuplicateObject(
        ClientContext->ProcessHandle, Info.ThreadHandle, NtCurrentProcess(), &Info.ThreadHandle, 0, 0,
        DUPLICATE_SAME_ACCESS);
    if (!NT_SUCCESS(Status))
    {
        NtClose(Info.ProcessHandle);
        return Status;
    }

    Status = NtQueryInformationProcess(Info.ProcessHandle, ProcessBasicInformation, &Process, sizeof(Process), NULL);
    if (!NT_SUCCESS(Status))
        goto Done;
    Status = NtQueryInformationThread(Info.ThreadHandle, ThreadBasicInformation, &Thread, sizeof(Thread), NULL);
    if (!NT_SUCCESS(Status))
        goto Done;
    if ((HANDLE)Process.UniqueProcessId != Thread.ClientId.UniqueProcess ||
        Thread.ClientId.UniqueProcess != Info.ClientId.UniqueProcess ||
        Thread.ClientId.UniqueThread != Info.ClientId.UniqueThread ||
        (HANDLE)Process.InheritedFromUniqueProcessId != SmApiMsg->h.ClientId.UniqueProcess)
    {
        Status = STATUS_INVALID_CID;
        goto Done;
    }

    Status = SmpGetProcessMuSessionId(Info.ProcessHandle, &SessionId);
    if (!NT_SUCCESS(Status))
        goto Done;
    if (ClientContext->ProcessId != NtCurrentTeb()->ClientId.UniqueProcess)
    {
        Status = SmpGetProcessMuSessionId(ClientContext->ProcessHandle, &CallerSession);
        if (!NT_SUCCESS(Status))
            goto Done;
        if (SessionId != CallerSession)
        {
            Status = STATUS_ACCESS_DENIED;
            goto Done;
        }
    }

    /* Use the image section mapped at process creation for routing. */
    Status = NtQueryInformationProcess(
        Info.ProcessHandle, ProcessImageInformation, &Info.ImageInformation, sizeof(Info.ImageInformation), NULL);
    if (NT_SUCCESS(Status))
    {
        Info.Size = sizeof(Info);
        if (Foreign)
        {
            if (SessionId != ClientContext->Subsystem->MuSessionId)
                Status = STATUS_ACCESS_DENIED;
            else
                Status = SmpSbCreateSessionEx(SessionId, &Info, NULL, ClientContext->Subsystem, &Create->SessionId);
        }
        else if (Info.ImageInformation.SubSystemType == IMAGE_SUBSYSTEM_NATIVE &&
                 !NT_SUCCESS(SmpCheckAdminOrSystem(ClientContext)))
            Status = STATUS_ACCESS_DENIED;
        else
            Status = SmpSbCreateSession(SessionId, &Info, Request->DebugFlag ? &SmApiMsg->h.ClientId : NULL);
    }

Done:
    NtClose(Info.ThreadHandle);
    NtClose(Info.ProcessHandle);
    return Status;
}

NTSTATUS
NTAPI
SmpCreateForeignSession(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    return SmpCreateClientSession(Message, Client, TRUE);
}

NTSTATUS
NTAPI
SmpSessionComplete(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    return SmpCompleteSession(Message->u.SessionComplete.SessionId, Client->Subsystem);
}

NTSTATUS
NTAPI
SmpTerminateForeignSession(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    return SmpTerminateSession(Message->u.TerminateForeignSession.SessionId, Client->Subsystem);
}

NTSTATUS
NTAPI
SmpExecPgm(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    return SmpCreateClientSession(Message, Client, FALSE);
}

NTSTATUS
NTAPI
SmpLoadDeferedSubsystem(
    _In_ PSM_API_MSG SmApiMsg,
    _In_ PSMP_CLIENT_CONTEXT ClientContext,
    _In_ HANDLE SmApiPort)
{
    NTSTATUS Status;
    PSM_LOAD_DEFERED_SUBSYSTEM_MSG SmLoadDefered = &SmApiMsg->u.LoadDefered;
    UNICODE_STRING DeferedSubsystem;
    ULONG MuSessionId;

    /* Restrict deferred subsystem loading to SYSTEM and Administrators */
    Status = SmpCheckAdminOrSystem(ClientContext);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Validate DeferedSubsystem's length */
    if (!SmLoadDefered->Length || (SmLoadDefered->Length % sizeof(WCHAR)) ||
        (SmLoadDefered->Length > sizeof(SmLoadDefered->Buffer)))
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Get the name of the subsystem to start */
    DeferedSubsystem.Length = (USHORT)SmLoadDefered->Length;
    DeferedSubsystem.MaximumLength = DeferedSubsystem.Length;
    DeferedSubsystem.Buffer = SmLoadDefered->Buffer;

    /* Find a subsystem responsible for this session */
    Status = SmpGetProcessMuSessionId(ClientContext->ProcessHandle, &MuSessionId);
    if (!NT_SUCCESS(Status))
        return Status;
    return SmpLoadDeferredSubsystem(MuSessionId, &DeferedSubsystem, IMAGE_SUBSYSTEM_UNKNOWN);
}

static NTSTATUS
SmpCheckSessionPrivilege(PSMP_CLIENT_CONTEXT Client)
{
    PRIVILEGE_SET Required = {0};
    BOOLEAN Granted;
    HANDLE Token;
    NTSTATUS Status;

    Status = NtOpenProcessToken(Client->ProcessHandle, TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;
    Required.PrivilegeCount = 1;
    Required.Privilege[0].Luid = RtlConvertUlongToLuid(SE_TCB_PRIVILEGE);
    Status = NtPrivilegeCheck(Token, &Required, &Granted);
    NtClose(Token);
    if (!NT_SUCCESS(Status))
        return Status;
    return Granted ? STATUS_SUCCESS : STATUS_PRIVILEGE_NOT_HELD;
}

NTSTATUS
NTAPI
SmpStartCsr(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    PSM_START_CSR_MSG Request = &Message->u.StartCsr;
    NTSTATUS Status;

    if (Request->Length > sizeof(Request->Buffer) || Request->Length % sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;
    Status = SmpCheckSessionPrivilege(Client);
    if (!NT_SUCCESS(Status))
        return Status;
    return SmpStartMuSession(Request);
}

NTSTATUS
NTAPI
SmpStopCsr(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    NTSTATUS Status = SmpCheckSessionPrivilege(Client);
    if (!NT_SUCCESS(Status))
        return Status;
    return SmpStopMuSession(Message->u.StopCsr.MuSessionId);
}

const PSM_API_HANDLER SmpApiDispatch[SmpMaxApiNumber - SmpCreateForeignSessionApi] =
{
    SmpCreateForeignSession,
    SmpSessionComplete,
    SmpTerminateForeignSession,
    SmpExecPgm,
    SmpLoadDeferedSubsystem,
    SmpStartCsr,
    SmpStopCsr
};

/* FUNCTIONS ******************************************************************/

static LIST_ENTRY SmpClients = {&SmpClients, &SmpClients};
static ULONG_PTR SmpNextClientId;

static VOID
SmpDereferenceClient(PSMP_CLIENT_CONTEXT Client)
{
    if (InterlockedDecrement(&Client->References))
        return;
    if (Client->PortHandle)
        NtClose(Client->PortHandle);
    if (Client->ProcessHandle)
        NtClose(Client->ProcessHandle);
    if (Client->Subsystem)
        SmpDereferenceSubsystem(Client->Subsystem);
    RtlFreeHeap(SmpHeap, 0, Client);
}

/* A second receiver may already have dequeued the port-close notification. */
static PSMP_CLIENT_CONTEXT
SmpReferenceClient(PVOID Key, BOOLEAN Closing)
{
    PSMP_CLIENT_CONTEXT Client = NULL;
    PLIST_ENTRY Entry;

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    for (Entry = SmpClients.Flink; Entry != &SmpClients; Entry = Entry->Flink)
    {
        Client = CONTAINING_RECORD(Entry, SMP_CLIENT_CONTEXT, Entry);
        if (Client->Key == Key)
        {
            if (Closing)
                RemoveEntryList(Entry);
            else
                InterlockedIncrement(&Client->References);
            break;
        }
        Client = NULL;
    }
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Client;
}

static VOID
SmpCloseClient(PVOID Key)
{
    PSMP_CLIENT_CONTEXT Client = SmpReferenceClient(Key, TRUE);
    if (Client)
    {
        if (Client->Subsystem)
            SmpRemoveSubsystem(Client->Subsystem, STATUS_PORT_DISCONNECTED);
        SmpDereferenceClient(Client);
    }
}

static NTSTATUS
SmpRegisterSubsystem(PSMP_CLIENT_CONTEXT Client, PCLIENT_ID ClientId, PSB_CONNECTION_INFO Info)
{
    PSMP_SUBSYSTEM Server, Owner;
    ULONG SessionId;
    NTSTATUS Status;

    if ((SmpMinWin && Info->SubsystemType == IMAGE_SUBSYSTEM_NATIVE) || Info->SubsystemType > MAXUSHORT ||
        !Info->SbApiPortName[0] || Info->SbApiPortName[ARRAYSIZE(Info->SbApiPortName) - 1] != UNICODE_NULL)
        return STATUS_INVALID_PARAMETER;

    Status = SmpGetProcessMuSessionId(Client->ProcessHandle, &SessionId);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Reserve the type atomically, but publish the port only after connect. */
    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    Server = SmpLocateKnownSubSysByCid(ClientId);
    Status = STATUS_ACCESS_DENIED;
    if (Server && Server->MuSessionId == SessionId && !Server->ImageType)
    {
        Owner = SmpLocateKnownSubSysByType(SessionId, Info->SubsystemType);
        if (Owner)
        {
            SmpDereferenceSubsystem(Owner);
            Status = STATUS_OBJECT_NAME_COLLISION;
        }
        else
        {
            Server->ImageType = Info->SubsystemType;
            Client->Subsystem = Server;
            Status = STATUS_SUCCESS;
        }
    }
    if (Server && !NT_SUCCESS(Status))
        SmpDereferenceSubsystem(Server);
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    return Status;
}

static NTSTATUS
SmpHandleConnectionRequest(PSB_API_MSG Message)
{
    PSB_CONNECTION_INFO Info = &Message->ConnectionInfo;
    PSMP_CLIENT_CONTEXT Client = NULL;
    PSMP_SUBSYSTEM Server;
    HANDLE Port;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING Name;
    SECURITY_QUALITY_OF_SERVICE Qos = {sizeof(Qos), SecurityIdentification, SECURITY_DYNAMIC_TRACKING, TRUE};
    SID SystemSid;
    SID_IDENTIFIER_AUTHORITY Authority = {SECURITY_NT_AUTHORITY};
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    if (Message->h.u1.s1.DataLength != sizeof(*Info) && Message->h.u1.s1.DataLength != 0)
        goto Reject;
    Client = RtlAllocateHeap(SmpHeap, HEAP_ZERO_MEMORY, sizeof(*Client));
    if (!Client)
    {
        Status = STATUS_NO_MEMORY;
        goto Reject;
    }
    Client->References = 1;
    Client->ProcessId = Message->h.ClientId.UniqueProcess;
    InitializeObjectAttributes(&Attributes, NULL, 0, NULL, NULL);
    Status = NtOpenProcess(
        &Client->ProcessHandle, PROCESS_QUERY_INFORMATION | PROCESS_DUP_HANDLE, &Attributes, &Message->h.ClientId);
    if (!NT_SUCCESS(Status))
        goto Reject;

    if (Message->h.u1.s1.DataLength && Info->SubsystemType)
    {
        Status = SmpRegisterSubsystem(Client, &Message->h.ClientId, Info);
        if (!NT_SUCCESS(Status))
            goto Reject;
    }

    RtlEnterCriticalSection(&SmpKnownSubSysLock);
    if (!++SmpNextClientId)
        ++SmpNextClientId;
    Client->Key = (PVOID)SmpNextClientId;
    RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    Server = Client->Subsystem;
    Status = NtAcceptConnectPort(&Client->PortHandle, Client->Key, &Message->h, TRUE, NULL, NULL);
    if (NT_SUCCESS(Status))
    {
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
        InterlockedIncrement(&Client->References);
        InsertTailList(&SmpClients, &Client->Entry);
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
        Status = NtCompleteConnectPort(Client->PortHandle);
        if (!NT_SUCCESS(Status))
            SmpCloseClient(Client->Key);
    }
    if (Server)
    {
        if (NT_SUCCESS(Status))
        {
            RtlInitUnicodeString(&Name, Info->SbApiPortName);
            RtlInitializeSid(&SystemSid, &Authority, 1);
            *RtlSubAuthoritySid(&SystemSid, 0) = SECURITY_LOCAL_SYSTEM_RID;
            Status = NtSecureConnectPort(
                &Server->SbApiPort, &Name, &Qos, NULL, SmpMinWin ? &SystemSid : NULL, NULL, NULL, NULL, NULL);
        }
        RtlEnterCriticalSection(&SmpKnownSubSysLock);
        if (!Server->Terminating)
        {
            Server->Status = Status;
            NtSetEvent(Server->Event, NULL);
        }
        RtlLeaveCriticalSection(&SmpKnownSubSysLock);
    }
    SmpDereferenceClient(Client);
    return Status;

Reject:
    NtAcceptConnectPort(&Port, NULL, &Message->h, FALSE, NULL, NULL);
    if (Client)
        SmpDereferenceClient(Client);
    return Status;
}

typedef struct _SMP_WORK
{
    SM_API_MSG Message;
    HANDLE Port;
    PSMP_CLIENT_CONTEXT Client;
} SMP_WORK, *PSMP_WORK;

static VOID NTAPI
SmpProcessRequest(PVOID Parameter)
{
    PSMP_WORK Work = Parameter;
    PSM_API_MSG Message = &Work->Message;

    Message->ReturnValue = SmpApiDispatch[Message->ApiNumber](Message, Work->Client, Work->Port);
    NtReplyPort(Work->Port, &Message->h);
    SmpDereferenceClient(Work->Client);
    RtlFreeHeap(SmpHeap, 0, Work);
}

static NTSTATUS
SmpQueueRequest(PSM_API_MSG Message, PSMP_CLIENT_CONTEXT Client, HANDLE Port)
{
    PSMP_WORK Work;
    NTSTATUS Status;

    Work = RtlAllocateHeap(SmpHeap, 0, sizeof(*Work));
    if (!Work)
        return STATUS_NO_MEMORY;
    Work->Message = *Message;
    Work->Port = Port;
    Work->Client = Client;
    Status = RtlQueueWorkItem(SmpProcessRequest, Work, WT_EXECUTELONGFUNCTION);
    if (!NT_SUCCESS(Status))
        RtlFreeHeap(SmpHeap, 0, Work);
    return Status;
}

static
VOID
SmpHandleHardError(
    _Inout_ PHARDERROR_MSG Message)
{
    UNICODE_STRING Text;
    WCHAR Buffer[128];

    RtlStringCbPrintfW(
        Buffer, sizeof(Buffer), L"Hard error 0x%08lx in process %p, thread %p\r\n", Message->Status,
        Message->h.ClientId.UniqueProcess, Message->h.ClientId.UniqueThread);
    RtlInitUnicodeString(&Text, Buffer);
    DbgPrint("SMSS: %wZ", &Text);
    NtDisplayString(&Text);

    /* Never retry or approve an operation without user interaction. */
    switch (Message->ValidResponseOptions)
    {
        case OptionOk:
        case OptionOkNoWait:
            Message->Response = ResponseOk;
            break;
        case OptionAbortRetryIgnore:
            Message->Response = ResponseAbort;
            break;
        case OptionYesNo:
            Message->Response = ResponseNo;
            break;
        case OptionOkCancel:
        case OptionRetryCancel:
        case OptionYesNoCancel:
        case OptionCancelTryContinue:
            Message->Response = ResponseCancel;
            break;
        default:
            Message->Response = ResponseNotHandled;
            break;
    }
}

ULONG
NTAPI
SmpApiLoop(
    _In_ PVOID Parameter)
{
    HANDLE SmApiPort = (HANDLE)Parameter;
    NTSTATUS Status;
    PVOID Key;
    PSMP_CLIENT_CONTEXT ClientContext;
    PSM_API_MSG ReplyMsg = NULL;
    SM_API_MSG RequestMsg;
    LARGE_INTEGER Timeout;

    RtlSetThreadIsCritical(TRUE, NULL, TRUE);

    /* Now process incoming messages */
    while (TRUE)
    {
        /* Begin waiting on a request */
        Status = NtReplyWaitReceivePort(SmApiPort,
                                        &Key,
                                        ReplyMsg ? &ReplyMsg->h : NULL,
                                        &RequestMsg.h);
        if (Status == STATUS_NO_MEMORY)
        {
            /* Ran out of memory, so do a little timeout and try again */
            if (ReplyMsg) DPRINT1("SMSS: Failed to reply to calling thread, retrying.\n");
            Timeout.QuadPart = -50000000;
            NtDelayExecution(FALSE, &Timeout);
            continue;
        }
        if (!NT_SUCCESS(Status))
        {
            ReplyMsg = NULL;
            continue;
        }

        /* Check what kind of request we received */
        switch (RequestMsg.h.u2.s2.Type)
        {
            case LPC_ERROR_EVENT:
                ReplyMsg = NULL;
                if (SmpMinWin && RequestMsg.h.u1.s1.TotalLength == sizeof(HARDERROR_MSG))
                {
                    SmpHandleHardError((PHARDERROR_MSG)&RequestMsg);
                    ReplyMsg = &RequestMsg;
                }
                break;

            /* A new connection */
            case LPC_CONNECTION_REQUEST:
                /* Create the right structures for it */
                SmpHandleConnectionRequest((PSB_API_MSG)&RequestMsg);
                ReplyMsg = NULL;
                break;

            /* A closed connection */
            case LPC_PORT_CLOSED:
                SmpCloseClient(Key);
                ReplyMsg = NULL;
                break;

            case LPC_REQUEST:
            {
                static const USHORT Sizes[SmpMaxApiNumber] =
                {
                    sizeof(SM_CREATE_FOREIGN_SESSION_MSG),
                    sizeof(SM_SESSION_COMPLETE_MSG),
                    sizeof(SM_TERMINATE_FOREIGN_SESSION_MSG),
                    sizeof(SM_EXEC_PGM_MSG),
                    sizeof(SM_LOAD_DEFERED_SUBSYSTEM_MSG),
                    sizeof(SM_START_CSR_MSG),
                    sizeof(SM_STOP_CSR_MSG)};
                const ULONG Header = FIELD_OFFSET(SM_API_MSG, u) - sizeof(PORT_MESSAGE);

                ClientContext = SmpReferenceClient(Key, FALSE);
                if (!ClientContext || ClientContext->ProcessId != RequestMsg.h.ClientId.UniqueProcess)
                    Status = STATUS_ACCESS_DENIED;
                else if (RequestMsg.h.u1.s1.DataLength < Header)
                {
                    RequestMsg.h.u1.s1.DataLength = Header;
                    RequestMsg.h.u1.s1.TotalLength = FIELD_OFFSET(SM_API_MSG, u);
                    RequestMsg.ApiNumber = SmpMaxApiNumber;
                    Status = STATUS_INVALID_PARAMETER;
                }
                else if ((ULONG)RequestMsg.ApiNumber >= SmpMaxApiNumber)
                    Status = STATUS_NOT_IMPLEMENTED;
                else if (RequestMsg.h.u1.s1.DataLength < Header + Sizes[RequestMsg.ApiNumber])
                    Status = STATUS_INFO_LENGTH_MISMATCH;
                else if (RequestMsg.ApiNumber <= SmpTerminateForeignSessionApi && !ClientContext->Subsystem)
                    Status = STATUS_ACCESS_DENIED;
                else if (
                    RequestMsg.ApiNumber == SmpCreateForeignSessionApi ||
                    RequestMsg.ApiNumber == SmpTerminateForeignSessionApi ||
                    RequestMsg.ApiNumber == SmpStartCsrApi || RequestMsg.ApiNumber == SmpStopCsrApi ||
                    RequestMsg.ApiNumber == SmpLoadDeferedSubsystemApi || (SmpMinWin && RequestMsg.ApiNumber == SmpExecPgmApi))
                {
                    /* Keep receivers available for registration and session completion. */
                    Status = SmpQueueRequest(&RequestMsg, ClientContext, SmApiPort);
                    if (NT_SUCCESS(Status))
                    {
                        ReplyMsg = NULL;
                        break;
                    }
                }
                else
                {
                    Status = SmpApiDispatch[RequestMsg.ApiNumber](&RequestMsg, ClientContext, SmApiPort);
                }
                if (ClientContext)
                    SmpDereferenceClient(ClientContext);

                /* Write the result value and return the message back */
                RequestMsg.ReturnValue = Status;
                ReplyMsg = &RequestMsg;
                break;
            }

            default:
                ReplyMsg = NULL;
                break;
        }
    }

    UNREACHABLE;
    return STATUS_UNSUCCESSFUL;
}
