/*
 * PROJECT:     ReactOS Serial Port Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host tests for COM port numbering
 */

#include <assert.h>
#include <stdint.h>
#include <stddef.h>

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef const wchar_t *PCWSTR;
#define MAXULONG UINT32_MAX

#include "../port.h"

#define PORT_NUMBER(Name) SerialParsePortName(Name, sizeof(Name) / sizeof(*Name))

int
main(void)
{
    /* The debugger's port can be enumerated last, or absent altogether. */
    assert(SerialGetPortNumber(0, 0x2f8) == 2);
    assert(SerialGetPortNumber(0, 0x3f8) == 1);
    assert(SerialGetPortNumber(0, 0x2e8) == 4);
    assert(SerialGetPortNumber(0, 0x3e8) == 3);
    assert(SerialGetPortNumber(0, 0x1200) == 5);
    assert(SerialGetPortNumber(0, 0x1000002f8ULL) == 5);
    assert(SerialNextPortNumber(2) == 5);
    assert(SerialNextPortNumber(5) == 6);
    assert(SerialNextPortNumber(MAXULONG) == 0);

    assert(SerialGetPortNumber(PORT_NUMBER(L"cOm17"), 0x2f8) == 17);
    assert(SerialGetPortNumber(PORT_NUMBER(L"COM256"), 0x1200) == 256);
    assert(SerialGetPortNumber(PORT_NUMBER(L"LPT2"), 0x3f8) == 1);
    assert(SerialParsePortName(L"COM12", 4) == 1);
    assert(PORT_NUMBER(L"COM4294967295") == MAXULONG);
    assert(PORT_NUMBER(L"COM4294967296") == 0);
    assert(PORT_NUMBER(L"COM") == 0);
    assert(PORT_NUMBER(L"") == 0);
    assert(PORT_NUMBER(L"COM0") == 0);
    assert(PORT_NUMBER(L"COM-1") == 0);
    assert(PORT_NUMBER(L"COM1:") == 0);
    assert(PORT_NUMBER(L"COM2\0x") == 0);
    return 0;
}
