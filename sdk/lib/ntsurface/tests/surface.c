/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native client tests for a running surface manager
 */

#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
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
    PCWSTR Line = RtlNormalizeProcessParams(Peb->ProcessParameters)->CommandLine.Buffer;

    if (wcsstr(Line, L" /clear"))
    {
        Check(NT_SUCCESS(NtSurfaceSetWallpaper(NULL)));
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }
    if (wcsstr(Line, L" /wallpaper"))
    {
        Check(NT_SUCCESS(NtSurfaceOpen(&First, 2, 2, NULL)));
        First.Pixels[0] = 0xFF0000;
        First.Pixels[1] = 0x00FF00;
        First.Pixels[2] = 0x0000FF;
        First.Pixels[3] = 0xFFFFFF;
        Check(NT_SUCCESS(NtSurfaceSetWallpaper(&First)));
        RtlZeroMemory(First.Pixels, 4 * sizeof(ULONG));
        NtSurfaceClose(&First);
        NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
    }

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
    Check(NT_SUCCESS(NtSurfaceReconnect(&Second, L"Reconnected")));
    Check(Second.Pixels[0] == 0x128070 && Second.Pixels[Second.Width * Second.Height - 1] == 0x128070);
    Check(NT_SUCCESS(NtSurfacePresent(&Second, NULL)));
    do
    {
        Status = NtSurfaceGetEvent(&Second, FALSE, &Event);
    } while (Status == STATUS_SUCCESS);
    Check(Status == STATUS_NO_MORE_ENTRIES);
    NtSurfaceClose(&Second);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
