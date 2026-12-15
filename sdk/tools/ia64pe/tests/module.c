/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <ntdef.h>

extern long (*volatile Callback)(long);
extern volatile long *volatile Result;

#ifdef TEST_DLL
#include <ndk/section_attribs.h>
#include <wdmguid.h>

DATA_SEG("PAGECONS") const GUID *const Events[] =
{&GUID_PNP_CUSTOM_NOTIFICATION, &GUID_TARGET_DEVICE_QUERY_REMOVE};
DATA_SEG("PAGEDATA") const GUID *const *CurrentEvent = Events;

volatile LONG Value;

int
NTAPI
DllMain(PVOID Module, ULONG Reason, PVOID Reserved)
{
    if (!Module || Reason != 1 || Reserved || *Result)
        return FALSE;

    if ((*CurrentEvent)->Data1 != 0xaca73f8e)
        return FALSE;
    ++CurrentEvent;
    if ((*CurrentEvent)->Data1 != 0xcb3a4006)
        return FALSE;

    Value = Callback(8);
    return *Result == 15;
}
#else
extern long
AliasSum(long, long, long, long, long, long, long, long, long, long);
extern volatile LONG *__imp_Value;
extern volatile LONG Value;
extern volatile LONG AliasValue;

NTSTATUS
NTAPI
NativeEntry(PVOID Driver, PUNICODE_STRING Path)
{
    LONG Total = AliasSum(-1, 2, 3, 4, 5, 6, 7, 8, 9, 10);

    if (AliasValue != 15)
        return -1;
    Value = 42;
    return (Driver && Path && Path->Length == 2 && Path->Buffer[0] == L'X' && *__imp_Value == 42 && !*Result &&
            Callback(Total) == 60 && *Result == 60)
               ? 0
               : -1;
}
#endif
