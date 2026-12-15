/*
 * PROJECT:     ReactOS NT User-Mode DLL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ALPC message attribute buffers
 */

#include <ntdll.h>
#include <ndk/alpcfuncs.h>

ULONG
NTAPI
AlpcMaxAllowedMessageLength(VOID)
{
    return ALPC_MAXIMUM_MESSAGE_LENGTH;
}

ULONG
NTAPI
AlpcGetHeaderSize(ULONG Flags)
{
    ULONG Size = sizeof(ALPC_MESSAGE_ATTRIBUTES);

    if (Flags & ALPC_MESSAGE_SECURITY_ATTRIBUTE)
        Size += sizeof(ALPC_SECURITY_ATTR);
    if (Flags & ALPC_MESSAGE_VIEW_ATTRIBUTE)
        Size += sizeof(ALPC_DATA_VIEW_ATTR);
    if (Flags & ALPC_MESSAGE_CONTEXT_ATTRIBUTE)
        Size += sizeof(ALPC_CONTEXT_ATTR);
    if (Flags & ALPC_MESSAGE_HANDLE_ATTRIBUTE)
        Size += sizeof(ALPC_HANDLE_ATTR);
    return Size;
}

NTSTATUS
NTAPI
AlpcInitializeMessageAttribute(
    ULONG AttributeFlags,
    PALPC_MESSAGE_ATTRIBUTES Buffer,
    SIZE_T BufferSize,
    PSIZE_T RequiredBufferSize)
{
    ULONG Size = AlpcGetHeaderSize(AttributeFlags);

    if (AttributeFlags & ~ALPC_MESSAGE_ATTRIBUTES_ALL)
        return STATUS_INVALID_PARAMETER;
    *RequiredBufferSize = Size;
    if (!Buffer || BufferSize < Size)
        return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(Buffer, Size);
    Buffer->AllocatedAttributes = AttributeFlags;
    return STATUS_SUCCESS;
}

PVOID
NTAPI
AlpcGetMessageAttribute(PALPC_MESSAGE_ATTRIBUTES Buffer, ULONG AttributeFlag)
{
    ULONG Flags = Buffer->AllocatedAttributes;

    if (!(Flags & AttributeFlag) || (AttributeFlag & ~ALPC_MESSAGE_ATTRIBUTES_ALL) ||
        (AttributeFlag & (AttributeFlag - 1)))
    {
        return NULL;
    }

    /* Attributes occur in descending bit order. */
    return (PUCHAR)Buffer + AlpcGetHeaderSize(Flags & ~(AttributeFlag | (AttributeFlag - 1)));
}
