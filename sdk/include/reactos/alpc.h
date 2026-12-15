/*
 * PROJECT:     ReactOS
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Private ALPC completion list interface between NTDLL and the kernel
 */

#pragma once

#include <ndk/alpcfuncs.h>

#define AlpcCompletionListOperation ((ALPC_PORT_INFORMATION_CLASS)0x80000000)
#define ALPC_LIST_START_MAGIC 0x414C50434C495354ULL
#define ALPC_LIST_END_MAGIC   0x454E444C49535400ULL

typedef enum _ALPC_LIST_OPERATION
{
    AlpcListRegisterWorker,
    AlpcListUnregisterWorker,
    AlpcListGetMessage,
    AlpcListFreeMessage
} ALPC_LIST_OPERATION;

typedef struct _ALPC_LIST_REQUEST
{
    PALPC_COMPLETION_LIST_HEADER List;
    ALPC_LIST_OPERATION Operation;
    PPORT_MESSAGE Message;
} ALPC_LIST_REQUEST, *PALPC_LIST_REQUEST;

/* The port handle precedes the array of offsets. */
#define ALPC_LIST_PORT(List) (*(PHANDLE)((List) + 1))
