/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <ntdef.h>
#include <Uefi.h>

_Static_assert(sizeof(long) == 4 && sizeof(void *) == 8, "LLP64");
_Static_assert(sizeof(wchar_t) == 2 && sizeof(long double) == 8, "NT types");
_Static_assert(sizeof(size_t) == 8 && sizeof(ptrdiff_t) == 8, "pointer arithmetic");
_Static_assert(sizeof(LONG) == 4 && sizeof(ULONG_PTR) == 8, "NT integers");
_Static_assert(sizeof(UNICODE_STRING) == 16 && sizeof(OBJECT_ATTRIBUTES) == 48, "NT records");
_Static_assert(sizeof(EFI_STATUS) == 8 && CPU_STACK_ALIGNMENT == 16, "EFI ABI");
_Static_assert(FIELD_OFFSET(EFI_SYSTEM_TABLE, ConOut) == 64, "EFI_SYSTEM_TABLE");
_Static_assert(
    sizeof(struct {
        ULONG A : 2;
        UCHAR B : 3;
    }) == 8,
    "MS bitfields");

extern int
TestDelay(void);
extern int
TestModules(EFI_BOOT_SERVICES *Services);
extern long
Sum(long, long, long, long, long, long, long, long, long, long);
extern long (*volatile Callback)(long);
extern volatile long *volatile Result;

EFI_STATUS
EFIAPI
Entry(EFI_HANDLE Handle, EFI_SYSTEM_TABLE *SystemTable)
{
    long Value = Sum(-1, 2, 3, 4, 5, 6, 7, 8, 9, 10);

    if (!Handle || SystemTable->Hdr.Signature != EFI_SYSTEM_TABLE_SIGNATURE || *Result || Callback(Value) != 60 ||
        *Result != 60 || !TestDelay() || !TestModules(SystemTable->BootServices))
        return EFI_LOAD_ERROR;

    return SystemTable->ConOut->OutputString(SystemTable->ConOut, L"IA64 PE ABI PASS\r\n");
}
