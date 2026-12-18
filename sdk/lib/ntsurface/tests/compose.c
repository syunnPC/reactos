/*
 * PROJECT:     ReactOS Native Surfaces
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Software composition tests
 */

#include <reactos/libs/ntcompose.h>
#include <ndk/psfuncs.h>

static VOID
Check(BOOLEAN Result, ULONG Line)
{
    if (!Result)
        NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)(0xC0000000 | Line));
}

#define Test(Condition) Check((Condition), __LINE__)

static VOID
TestScaling(VOID)
{
    ULONG Source[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    ULONG Pixels[5][7];
    NT_COMPOSE_IMAGE Output = {&Pixels[0][0], 7, 5, 7};
    NT_COMPOSE_LAYER Layer = {{Source, 4, 3, 4}, -1, -2, 0, 0, FALSE};
    NT_SURFACE_RECT Damage = {2, 1, 4, 3};
    ULONG X, Y;

    for (Layer.Height = 1; Layer.Height <= 9; ++Layer.Height)
    {
        for (Layer.Width = 1; Layer.Width <= 11; ++Layer.Width)
        {
            RtlFillMemory(Pixels, sizeof(Pixels), 0xAA);
            Test(NT_SUCCESS(NtCompose(&Output, &Damage, 0, &Layer, 1)));
            for (Y = 0; Y < Output.Height; ++Y)
            {
                for (X = 0; X < Output.Width; ++X)
                {
                    ULONG Expected = 0xAAAAAAAA;
                    if (X >= 2 && X < 6 && Y >= 1 && Y < 4)
                    {
                        Expected = 0;
                        if (X + 1 < Layer.Width && Y + 2 < Layer.Height)
                            Expected = Source[((Y + 2) * 3 / Layer.Height) * 4 + (X + 1) * 4 / Layer.Width];
                    }
                    Test(Pixels[Y][X] == Expected);
                }
            }
        }
    }
}

VOID
TestComposition(VOID)
{
    ULONG Pixels[3][6];
    ULONG Colors[] = {0xFF0000, 0x00FF00, 0, 0x0000FF, 0xFFFFFF, 0};
    ULONG Overlay[] = {0x80800000, 0, 0xFF00FFFF};
    NT_COMPOSE_IMAGE Output = {&Pixels[0][0], 4, 3, 6};
    NT_COMPOSE_LAYER Layers[] = {{{Colors, 2, 2, 3}, -1, 0, 4, 4, FALSE}, {{Overlay, 3, 1, 3}, 1, 1, 3, 1, TRUE}};
    NT_SURFACE_RECT Damage = {1, 1, 2, 1};

    RtlFillMemory(Pixels, sizeof(Pixels), 0x5A);
    Test(NT_SUCCESS(NtCompose(&Output, NULL, 0x112233, Layers, 2)));
    Test(Pixels[0][0] == 0xFF0000 && Pixels[0][1] == 0x00FF00 && Pixels[0][3] == 0x112233);
    Test(Pixels[1][0] == 0xFF0000 && Pixels[1][1] == 0x807F00 && Pixels[1][2] == 0x00FF00 && Pixels[1][3] == 0x00FFFF);
    Test(Pixels[2][0] == 0x0000FF && Pixels[2][1] == 0xFFFFFF && Pixels[2][2] == 0xFFFFFF);
    Test(Pixels[0][4] == 0x5A5A5A5A && Pixels[2][5] == 0x5A5A5A5A);

    Test(NT_SUCCESS(NtCompose(&Output, &Damage, 0x010203, NULL, 0)));
    Test(Pixels[1][0] == 0xFF0000 && Pixels[1][1] == 0x010203 && Pixels[1][2] == 0x010203 && Pixels[1][3] == 0x00FFFF);
    Test(Pixels[0][1] == 0x00FF00 && Pixels[2][1] == 0xFFFFFF);
    Damage.Width = 4;
    Test(NtCompose(&Output, &Damage, 0, NULL, 0) == STATUS_INVALID_PARAMETER);
    Layers[0].X = 0;
    Layers[0].Y = -1;
    Layers[0].Width = 2;
    Layers[0].Height = 2;
    Test(NT_SUCCESS(NtCompose(&Output, NULL, 0, Layers, 1)));
    Test(Pixels[0][0] == 0x0000FF && Pixels[0][1] == 0xFFFFFF && Pixels[1][1] == 0);
    Layers[0].Image.Pitch = 1;
    Test(NtCompose(&Output, NULL, 0, Layers, 1) == STATUS_INVALID_PARAMETER);
    TestScaling();
}
