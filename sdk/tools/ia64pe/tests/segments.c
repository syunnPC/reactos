/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <ntdef.h>
#include <ntimage.h>
#include <ndk/section_attribs.h>

int Value = 42;
DATA_SEG(".data") const WCHAR *KeyName = L"Layout key";
DATA_SEG("INITDATA") int *InitialValue = &Value;

CODE_SEG("PAGE")
__attribute__((noinline))
int
ReadValue(void)
{
    return Value;
}

CODE_SEG("INIT")
int
Initialize(void)
{
    return ReadValue() + *InitialValue;
}

DATA_SEG(".tls$ZZZ") ULONG TlsEnd;
DATA_SEG(".tls") ULONG TlsStart = 42;
ULONG TlsIndex;

DATA_SEG(".CRT$XLZ") PVOID EndCallbacks;
DATA_SEG(".CRT$XLB") PVOID Callback = Initialize;
DATA_SEG(".CRT$XLA") PVOID BeginCallbacks;

const IMAGE_TLS_DIRECTORY _tls_used = {
    (ULONG_PTR)&TlsStart, (ULONG_PTR)&TlsEnd, (ULONG_PTR)&TlsIndex, (ULONG_PTR)(&BeginCallbacks + 1), 0, 0};
