/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ALPC port and message management
 */

#pragma once

#include <ndk/alpcfuncs.h>

typedef struct _ALPCP_ATTRIBUTES
{
    PALPC_SECURITY_ATTR Security;
    PALPC_DATA_VIEW_ATTR View;
    PALPC_CONTEXT_ATTR Context;
    PALPC_HANDLE_ATTR Handle;
} ALPCP_ATTRIBUTES, *PALPCP_ATTRIBUTES;

typedef struct _ALPCP_RECEIVE
{
    PPORT_MESSAGE Buffer;
    PSIZE_T Length;
    SIZE_T Capacity;
    PALPC_MESSAGE_ATTRIBUTES Attributes;
    ALPCP_ATTRIBUTES Slots;
    LARGE_INTEGER Timeout;
    PLARGE_INTEGER Interval;
    BOOLEAN Alertable;
    KPROCESSOR_MODE Mode;
    ULONG ExpectedMessageId;
    PALPC_HANDLE_ATTR_ENTRY ReceivedHandles;
    ULONG ReceivedCount;
    struct _ALPCP_VIEW *MappedView;
} ALPCP_RECEIVE, *PALPCP_RECEIVE;

typedef enum _ALPCP_PORT_TYPE
{
    AlpcConnectionPort,
    AlpcClientPort,
    AlpcServerPort
} ALPCP_PORT_TYPE;

typedef struct _ALPCP_VIEW ALPCP_VIEW, *PALPCP_VIEW;
typedef struct _ALPCP_RESERVE ALPCP_RESERVE, *PALPCP_RESERVE;

typedef struct _ALPCP_PORT
{
    KEVENT Event;
    ALPCP_PORT_TYPE Type;
    ALPC_PORT_ATTRIBUTES Attributes;
    PVOID Context;
    ULONG Sequence;
    CLIENT_ID Creator;
    ULONG SessionId;
    ULONG OwnerSid[(SECURITY_MAX_SID_SIZE + 3) / 4];
    BOOLEAN Disconnected;
    struct _ALPCP_PORT *ConnectionPort;
    struct _ALPCP_PORT *Peer;
    LIST_ENTRY Link;
    SIZE_T PoolUsage;
    struct _ALPCP_COMPLETION *Completion;
    PVOID CompletionPort;
    PVOID CompletionKey;
    LIST_ENTRY Resources;
    LIST_ENTRY SecurityContexts;
    SIZE_T TotalSectionSize;

    /* The connection port lock protects both endpoints and all its queues. */
    KGUARDED_MUTEX Lock;
    LIST_ENTRY Connections;
    LIST_ENTRY Messages;
} ALPCP_PORT, *PALPCP_PORT;

typedef struct _ALPCP_HANDLE
{
    PVOID Object;
    ULONG Attributes;
    ALPC_MESSAGE_HANDLE_INFORMATION Info;
} ALPCP_HANDLE, *PALPCP_HANDLE;

typedef struct _ALPCP_SECURITY
{
    LIST_ENTRY Link;
    LONG References;
    ALPC_HANDLE Handle;
    BOOLEAN Revoked;
    SECURITY_CLIENT_CONTEXT Client;
} ALPCP_SECURITY, *PALPCP_SECURITY;

typedef struct _ALPCP_MESSAGE
{
    LIST_ENTRY Link;
    LONG References;
    PEPROCESS QuotaProcess;
    PALPCP_PORT Sender;
    PALPCP_PORT Target;
    PKEVENT Event;
    NTSTATUS Status;
    struct _ALPCP_MESSAGE *Reply;
    BOOLEAN Busy;
    BOOLEAN Delivered;
    ULONG CompletionOffset[2];
    ALPC_CONTEXT_ATTR Context;
    PVOID SenderContext;
    PALPCP_VIEW View;
    ULONG ViewFlags;
    PALPCP_RESERVE Reserve;
    PETHREAD SenderThread;
    PALPCP_SECURITY Security;
    BOOLEAN SecurityAttribute;
    BOOLEAN Indirect;
    ULONG HandleCount;
    PALPCP_HANDLE Handles;
    LUID ModifiedId;
    ULONG SenderSid[(SECURITY_MAX_SID_SIZE + 3) / 4];
    PORT_MESSAGE Header;
} ALPCP_MESSAGE, *PALPCP_MESSAGE;

NTSTATUS
AlpcpRead(
    PVOID Destination,
    const VOID *Source,
    SIZE_T Length);

NTSTATUS
AlpcpWrite(
    PVOID Destination,
    const VOID *Source,
    SIZE_T Length);

BOOLEAN
NTAPI
AlpcInitSystem(VOID);

NTSTATUS
AlpcpReferencePort(
    _In_ HANDLE Handle,
    _Out_ PALPCP_PORT *Port);

PALPCP_MESSAGE
AlpcpFindMessage(
    _In_ PALPCP_PORT Port,
    _In_ PPORT_MESSAGE Header);

NTSTATUS
AlpcpPrepareReceive(
    PALPCP_RECEIVE Receive,
    PPORT_MESSAGE Buffer,
    PSIZE_T Length,
    PALPC_MESSAGE_ATTRIBUTES Attributes,
    PLARGE_INTEGER Timeout,
    ULONG Flags);

NTSTATUS
AlpcpReceiveMessage(
    PALPCP_PORT Port,
    PALPCP_RECEIVE Receive);

BOOLEAN
AlpcpCheckResourceLimits(
    _In_ PALPCP_PORT Port,
    _In_ PALPC_PORT_ATTRIBUTES Attributes);

BOOLEAN
AlpcpViewAllowed(
    _In_ PALPCP_PORT Port,
    _In_ PALPCP_VIEW View);

NTSTATUS
AlpcpCaptureView(
    _In_ PALPCP_PORT Port,
    _Inout_ PALPCP_MESSAGE Message,
    _In_ PALPC_DATA_VIEW_ATTR UserView);

NTSTATUS
AlpcpDeliverView(
    _In_ PALPCP_PORT Port,
    _In_ PALPCP_MESSAGE Message,
    _Out_ PALPC_DATA_VIEW_ATTR UserView,
    _Out_ PALPCP_VIEW *MappedView);

VOID
AlpcpFinishView(
    _In_ PALPCP_VIEW View,
    _In_ BOOLEAN Commit);

VOID
AlpcpReleaseView(
    _In_ PALPCP_VIEW View);

NTSTATUS
AlpcpUseReserve(
    _In_ PALPCP_PORT Port,
    _In_ ULONG ResourceId,
    _In_ USHORT Length,
    _Out_ PALPCP_MESSAGE *Message);

VOID
AlpcpReturnReserve(
    _In_ PALPCP_MESSAGE Message);

VOID
AlpcpDetachResources(
    _In_ PALPCP_PORT Port,
    _Inout_ PLIST_ENTRY Resources);

VOID
AlpcpFreeResources(
    _Inout_ PLIST_ENTRY Resources);

VOID
AlpcpCloseProcessResources(
    _In_ PALPCP_PORT Port,
    _In_ PEPROCESS Process);

VOID
AlpcpPostCompletion(
    _Inout_ PALPCP_MESSAGE Message);

VOID
AlpcpRemoveCompletion(
    _Inout_ PALPCP_MESSAGE Message);

VOID
AlpcpDisconnectCompletion(
    _Inout_ PALPCP_PORT Port);

VOID
AlpcpDeleteCompletion(
    _In_ PALPCP_PORT Port);

VOID
AlpcpCloseProcessCompletion(
    _Inout_ PALPCP_PORT Port,
    _In_ PEPROCESS Process);

NTSTATUS
AlpcpSetCompletionInformation(
    _In_ HANDLE PortHandle,
    _In_ ALPC_PORT_INFORMATION_CLASS InformationClass,
    _In_opt_ PVOID Information,
    _In_ ULONG Length);

NTSTATUS
AlpcpQueryCompletionInformation(
    _In_ PALPCP_PORT Port,
    _In_ ALPC_PORT_INFORMATION_CLASS InformationClass,
    _Inout_ PVOID Information,
    _In_ ULONG Length,
    _Out_opt_ PULONG ReturnLength);
