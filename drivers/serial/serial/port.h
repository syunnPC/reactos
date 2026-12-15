/*
 * PROJECT:     ReactOS Serial Port Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     COM port numbering
 */

#pragma once

static ULONG
SerialParsePortName(PCWSTR Name, ULONG Length)
{
    ULONG Number = 0, Digit, i;

    /* A registry string need not be null-terminated. */
    if (Length && Name[Length - 1] == L'\0')
        --Length;
    if (Length < 4 || (Name[0] != L'C' && Name[0] != L'c') || (Name[1] != L'O' && Name[1] != L'o') ||
        (Name[2] != L'M' && Name[2] != L'm'))
    {
        return 0;
    }

    for (i = 3; i < Length; ++i)
    {
        Digit = Name[i] - L'0';
        if (Digit > 9 || Number > (MAXULONG - Digit) / 10)
            return 0;
        Number = Number * 10 + Digit;
    }
    return Number;
}

/* Keep COM1 through COM4 free for ISA ports enumerated later. */
#define SERIAL_FIRST_DYNAMIC_PORT 5

static ULONG
SerialGetPortNumber(ULONG ConfiguredPort, ULONGLONG Address)
{
    if (ConfiguredPort)
        return ConfiguredPort;

    /* Match the Ports class installer on systems without a PortName. */
    switch (Address)
    {
        case 0x3F8:
            return 1;
        case 0x2F8:
            return 2;
        case 0x3E8:
            return 3;
        case 0x2E8:
            return 4;
        default:
            return SERIAL_FIRST_DYNAMIC_PORT;
    }
}

static ULONG
SerialNextPortNumber(ULONG Current)
{
    if (Current < SERIAL_FIRST_DYNAMIC_PORT)
        return SERIAL_FIRST_DYNAMIC_PORT;
    return Current + 1;
}
