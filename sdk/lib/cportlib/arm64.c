/*
 * PROJECT:     ReactOS ComPort Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM PrimeCell PL011 and firmware-configured SBSA consoles
 */

#include <ntstatus.h>
#include <cportlib/cportlib.h>

#define UART_DR      0x00
#define UART_ECR     0x04
#define UART_FR      0x18
#define UART_IBRD    0x24
#define UART_FBRD    0x28
#define UART_LCRH    0x2C
#define UART_CR      0x30
#define UART_IMSC    0x38
#define UART_ICR     0x44

#define FR_BUSY      (1 << 3)
#define FR_RXFE      (1 << 4)
#define FR_TXFF      (1 << 5)
#define LCRH_FEN     (1 << 4)
#define LCRH_WLEN8   (3 << 5)
#define CR_UARTEN    (1 << 0)
#define CR_TXE       (1 << 8)
#define CR_RXE       (1 << 9)

#define UART(Address, Offset) (*(volatile ULONG *)((Address) + (Offset)))

static PUCHAR CpConsole;
static ULONG CpClock;
static ULONG CpCurrentBaud;

VOID
NTAPI
CpSetSerialPort(PUCHAR Address, ULONG Clock, ULONG BaudRate)
{
    CpConsole = Address;
    CpClock = Clock;
    CpCurrentBaud = BaudRate;
}

BOOLEAN
NTAPI
CpDoesPortExist(PUCHAR Address)
{
    return Address && Address == CpConsole;
}

static ULONG64
CpCounter(VOID)
{
    ULONG64 Count;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(Count));
    return Count;
}

static BOOLEAN
CpWaitClear(PUCHAR Address, ULONG Mask)
{
    ULONG64 Frequency, Start;

    if (!(UART(Address, UART_FR) & Mask))
        return TRUE;

    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(Frequency));
    Start = CpCounter();
    do
    {
        if (!(UART(Address, UART_FR) & Mask))
            return TRUE;
    } while (CpCounter() - Start < Frequency);

    return FALSE;
}

VOID
NTAPI
CpEnableFifo(PUCHAR Address, BOOLEAN Enable)
{
    ULONG Control, Format;

    if (!CpClock || !CpDoesPortExist(Address) || !CpWaitClear(Address, FR_BUSY))
        return;

    Control = UART(Address, UART_CR);
    Format = UART(Address, UART_LCRH);
    UART(Address, UART_CR) = 0;
    UART(Address, UART_LCRH) = Enable ? Format | LCRH_FEN : Format & ~LCRH_FEN;
    UART(Address, UART_CR) = Control;
}

static NTSTATUS
CpConfigure(PUCHAR Address, ULONG BaudRate)
{
    ULONG64 Divisor;

    if (!CpDoesPortExist(Address))
        return STATUS_NO_SUCH_DEVICE;

    if (!CpClock || !BaudRate)
    {
        /* SBSA only guarantees the firmware's existing line configuration. */
        if (BaudRate && BaudRate != CpCurrentBaud)
            return STATUS_NOT_SUPPORTED;
        return CpWaitClear(Address, FR_TXFF) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
    }

    /* IBRD:FBRD is the divisor in units of 1/64. */
    Divisor = (4ULL * CpClock + BaudRate / 2) / BaudRate;
    if (Divisor < 64 || Divisor > 65535 * 64)
        return STATUS_INVALID_PARAMETER;

    if (!CpWaitClear(Address, FR_BUSY))
        return STATUS_IO_TIMEOUT;

    UART(Address, UART_CR) = 0;
    UART(Address, UART_IMSC) = 0;
    UART(Address, UART_ICR) = 0x7FF;
    UART(Address, UART_IBRD) = Divisor >> 6;
    UART(Address, UART_FBRD) = Divisor & 63;
    CpCurrentBaud = BaudRate;
    UART(Address, UART_LCRH) = LCRH_WLEN8 | LCRH_FEN;
    UART(Address, UART_CR) = CR_UARTEN | CR_TXE | CR_RXE;
    return STATUS_SUCCESS;
}

VOID
NTAPI
CpSetBaud(PCPPORT Port, ULONG BaudRate)
{
    if (BaudRate && NT_SUCCESS(CpConfigure(Port->Address, BaudRate)))
        Port->BaudRate = CpCurrentBaud;
}

NTSTATUS
NTAPI
CpInitialize(PCPPORT Port, PUCHAR Address, ULONG BaudRate)
{
    NTSTATUS Status;

    if (!Port)
        return STATUS_INVALID_PARAMETER;

    Status = CpConfigure(Address, BaudRate);
    if (NT_SUCCESS(Status))
    {
        Port->Address = Address;
        Port->BaudRate = CpCurrentBaud;
        Port->Flags = 0;
    }
    return Status;
}

USHORT
NTAPI
CpGetByte(PCPPORT Port, PUCHAR Byte, BOOLEAN Wait, BOOLEAN Poll)
{
    PUCHAR Address = Port->Address;
    ULONG Data;

    if (!Address || ((UART(Address, UART_FR) & FR_RXFE) && (!Wait || !CpWaitClear(Address, FR_RXFE))))
    {
        return CP_GET_NODATA;
    }

    if (Poll)
        return CP_GET_SUCCESS;

    Data = UART(Address, UART_DR);
    if (Data & 0xF00)
    {
        if (CpClock)
            UART(Address, UART_ECR) = 0;
        return CP_GET_ERROR;
    }
    *Byte = (UCHAR)Data;
    return CP_GET_SUCCESS;
}

VOID
NTAPI
CpPutByte(PCPPORT Port, UCHAR Byte)
{
    if (Port->Address && CpWaitClear(Port->Address, FR_TXFF))
        UART(Port->Address, UART_DR) = Byte;
}
