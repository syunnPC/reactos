/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Sparse port space and firmware-configured 16550 console
 */

#include "hal.h"

ULONG64 HalpIoBase;
PUCHAR KdComPortInUse;

static PUCHAR HalpSerialAddress;
static ULONG HalpSerialClock;
static ULONG HalpSerialBaud;
static ULONG HalpSerialStride;
static BOOLEAN HalpSerialIo;

static PVOID
HalpPort(ULONG_PTR Port)
{
    /* Each group of four consecutive ports occupies a separate 4 KiB page. */
    return HalpMmio(HalpIoBase + (((Port >> 2) << 12) | (Port & 0xFFF)));
}

#define DEFINE_PORT_ACCESS(Type) \
Type NTAPI READ_PORT_##Type(P##Type Port) \
{ \
    Type Value = *(volatile Type *)HalpPort((ULONG_PTR)Port); \
    __mf(); \
    return Value; \
} \
VOID NTAPI WRITE_PORT_##Type(P##Type Port, Type Value) \
{ \
    *(volatile Type *)HalpPort((ULONG_PTR)Port) = Value; \
    __mf(); \
} \
VOID NTAPI READ_PORT_BUFFER_##Type(P##Type Port, P##Type Buffer, ULONG Count) \
{ \
    while (Count--) \
        *Buffer++ = READ_PORT_##Type(Port); \
} \
VOID NTAPI WRITE_PORT_BUFFER_##Type(P##Type Port, P##Type Buffer, ULONG Count) \
{ \
    while (Count--) \
        WRITE_PORT_##Type(Port, *Buffer++); \
}

DEFINE_PORT_ACCESS(USHORT)
DEFINE_PORT_ACCESS(ULONG)

VOID
HalpSetSerialPort(ULONG64 Address, BOOLEAN PortIo, ULONG Stride, ULONG Clock, ULONG BaudRate)
{
    HalpSerialAddress = PortIo ? (PUCHAR)Address : HalpMmio(Address);
    HalpSerialIo = PortIo;
    HalpSerialStride = Stride;
    HalpSerialBaud = BaudRate ? BaudRate : 115200;
    /* Some HCDP entries give the baud generator frequency after division by 16. */
    HalpSerialClock = !Clock ? 1843200 : Clock < HalpSerialBaud * 16 ? Clock * 16 : Clock;
}

BOOLEAN
NTAPI
HalIa64GetSerialPort(PUCHAR *Address, PULONG Clock, PULONG BaudRate)
{
    if (!HalpSerialAddress)
        return FALSE;
    *Address = HalpSerialAddress;
    *Clock = HalpSerialClock;
    *BaudRate = HalpSerialBaud;
    return TRUE;
}

static PVOID
HalpBytePort(PUCHAR Port, PULONG Width)
{
    ULONG_PTR Offset = (ULONG_PTR)Port - (ULONG_PTR)HalpSerialAddress;

    if (Offset < 8 && HalpSerialAddress)
    {
        *Width = HalpSerialStride;
        Port = HalpSerialAddress + Offset * HalpSerialStride;
        if (!HalpSerialIo)
            return Port;
    }
    else
    {
        *Width = 1;
    }
    return HalpPort((ULONG_PTR)Port);
}

UCHAR
NTAPI
READ_PORT_UCHAR(PUCHAR Port)
{
    ULONG Width;
    PVOID Address = HalpBytePort(Port, &Width);
    UCHAR Value;

    switch (Width)
    {
        case 8:
            Value = *(volatile ULONG64 *)Address;
            break;
        case 4:
            Value = *(volatile ULONG *)Address;
            break;
        case 2:
            Value = *(volatile USHORT *)Address;
            break;
        default:
            Value = *(volatile UCHAR *)Address;
            break;
    }
    __mf();
    return Value;
}

VOID
NTAPI
WRITE_PORT_UCHAR(PUCHAR Port, UCHAR Value)
{
    ULONG Width;
    PVOID Address = HalpBytePort(Port, &Width);

    switch (Width)
    {
        case 8:
            *(volatile ULONG64 *)Address = Value;
            break;
        case 4:
            *(volatile ULONG *)Address = Value;
            break;
        case 2:
            *(volatile USHORT *)Address = Value;
            break;
        default:
            *(volatile UCHAR *)Address = Value;
            break;
    }
    __mf();
}

VOID
NTAPI
READ_PORT_BUFFER_UCHAR(PUCHAR Port, PUCHAR Buffer, ULONG Count)
{
    while (Count--)
        *Buffer++ = READ_PORT_UCHAR(Port);
}

VOID
NTAPI
WRITE_PORT_BUFFER_UCHAR(PUCHAR Port, PUCHAR Buffer, ULONG Count)
{
    while (Count--)
        WRITE_PORT_UCHAR(Port, *Buffer++);
}

static BOOLEAN
HalpPutByte(UCHAR Byte)
{
    ULONG64 Start = HALP_READ_REG(ar.itc);
    ULONG64 Timeout = HalpProcessorData()->Frequency / 10;
    UCHAR Status;

    for (;;)
    {
        Status = READ_PORT_UCHAR(HalpSerialAddress + 5);
        if (Status == 0xFF)
            return FALSE;
        if (Status & 0x20)
            break;
        if (HALP_READ_REG(ar.itc) - Start >= Timeout)
            return FALSE;
        YieldProcessor();
    }

    WRITE_PORT_UCHAR(HalpSerialAddress, Byte);
    return TRUE;
}

VOID
NTAPI
HalDisplayString(PCSTR String)
{
    CHAR Previous = 0;

    if (!HalpSerialAddress)
        return;
    while (*String)
    {
        if (*String == '\n' && Previous != '\r' && !HalpPutByte('\r'))
            break;
        Previous = *String++;
        if (!HalpPutByte(Previous))
            break;
    }
}
