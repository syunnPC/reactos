/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Firmware-configured kernel debugger serial transport
 */

#include <ntoskrnl.h>
#include <cportlib/uartinfo.h>

BOOLEAN
NTAPI
KdPortInitializeEx(PCPPORT PortInformation, ULONG ComPortNumber)
{
    PUCHAR Address;
    ULONG Clock, Baud;

    if (ComPortNumber > MAX_COM_PORTS || !HalGetSerialPort(&Address, &Clock, &Baud) ||
        (!ComPortNumber && PortInformation->Address && PortInformation->Address != Address))
        return FALSE;

    CpSetSerialPort(Address, Clock, Baud);
    if (PortInformation->BaudRate && (Clock || PortInformation->BaudRate != DEFAULT_DEBUG_BAUD_RATE))
        Baud = PortInformation->BaudRate;
    if (!NT_SUCCESS(CpInitialize(PortInformation, Address, Baud)))
        return FALSE;

    return TRUE;
}

BOOLEAN
NTAPI
KdPortGetByteEx(PCPPORT PortInformation, PUCHAR ByteReceived)
{
    return CpGetByte(PortInformation, ByteReceived, FALSE, FALSE) == CP_GET_SUCCESS;
}

VOID
NTAPI
KdPortPutByteEx(PCPPORT PortInformation, UCHAR ByteToSend)
{
    CpPutByte(PortInformation, ByteToSend);
}
