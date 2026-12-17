/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native client tests for a running surface manager
 */

#include <ndk/psfuncs.h>
#include <reactos/libs/ntsurface.h>

#define Check(Condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(Condition))                                                                                              \
            NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)(0xC0000000 | __LINE__));                                 \
    } while (0)

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    NT_SURFACE First, Second;
    NT_SURFACE_EVENT Event;
    NT_SURFACE_RECT Damage = {12, 16, 32, 24};
    ULONG Index;
    NTSTATUS Status;

    Check(NtSurfaceOpen(&First, 0, 32, L"Empty") == STATUS_INVALID_PARAMETER);
    Check(NtSurfaceOpen(&First, MAXULONG, MAXULONG, L"Overflow") == STATUS_INVALID_PARAMETER);
    Check(NT_SUCCESS(NtSurfaceOpen(&First, 160, 96, L"First")));
    Check(NT_SUCCESS(NtSurfaceOpen(&Second, 240, 128, L"Second")));
    Check(First.Pixels != Second.Pixels);
    for (Index = 0; Index < First.Width * First.Height; ++Index)
        First.Pixels[Index] = 0x123456;
    Check(NT_SUCCESS(NtSurfacePresent(&First, NULL)));
    Check(NT_SUCCESS(NtSurfacePresent(&First, &Damage)));
    Damage.X = First.Width - 1;
    Check(NtSurfacePresent(&First, &Damage) == STATUS_INVALID_PARAMETER);
    NtSurfaceClose(&First);

    for (Index = 0; Index < Second.Width * Second.Height; ++Index)
        Second.Pixels[Index] = 0x128070;
    Check(NT_SUCCESS(NtSurfacePresent(&Second, NULL)));
    do
    {
        Status = NtSurfaceGetEvent(&Second, FALSE, &Event);
    } while (Status == STATUS_SUCCESS);
    Check(Status == STATUS_NO_MORE_ENTRIES);
    NtSurfaceClose(&Second);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
