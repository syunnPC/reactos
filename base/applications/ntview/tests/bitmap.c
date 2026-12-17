/*
 * PROJECT:     ReactOS Native Image Viewer
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     BMP layout and pixel conversion tests
 */

#include "../bitmap.h"
#include <ndk/psfuncs.h>

static VOID
Check(BOOLEAN Condition, ULONG Line)
{
    if (!Condition)
        NtTerminateProcess(NtCurrentProcess(), (NTSTATUS)(0xC0000000 | Line));
}

#define Test(Condition) Check((Condition), __LINE__)

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    BITMAPFILEHEADER File = {0x4D42, 78, 0, 0, 54};
    BITMAPINFOHEADER Info = {40, 3, 2, 1, 24};
    UCHAR Row[] = {0x33, 0x22, 0x11, 0x66, 0x55, 0x44, 0x99, 0x88, 0x77, 0, 0, 0};
    ULONG Pixels[3];
    BMP_LAYOUT Layout;

    Test(NT_SUCCESS(BmpLayout(&File, &Info, 78, &Layout)));
    Test(Layout.Stride == 12 && Layout.Height == 2 && Layout.BottomUp);
    Test(NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Test(Pixels[0] == 0x112233 && Pixels[1] == 0x445566 && Pixels[2] == 0x778899);
    Test(!NT_SUCCESS(BmpLayout(&File, &Info, 77, &Layout)));
    File.bfOffBits = 53;
    Test(!NT_SUCCESS(BmpLayout(&File, &Info, 78, &Layout)));
    File.bfOffBits = 54;
    Info.biBitCount = 32;
    Info.biHeight = -2;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 78, &Layout)));
    Test(!Layout.BottomUp && Layout.Height == 2 && Layout.Stride == 12);
    Test(NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Test(Pixels[0] == 0x112233 && Pixels[1] == 0x994455 && Pixels[2] == 0x77);
    Info.biBitCount = 16;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 70, &Layout)));
    Test(Layout.Stride == 8);
    {
        UCHAR Rgb555[] = {0, 0x7C, 0xE0, 3, 31, 0, 0, 0};
        Test(NT_SUCCESS(BmpDecodeRow(&Layout, Rgb555, Pixels)));
        Test(Pixels[0] == 0xFF0000 && Pixels[1] == 0x00FF00 && Pixels[2] == 0x0000FF);
    }
    Info.biWidth = MAXLONG;
    Test(!NT_SUCCESS(BmpLayout(&File, &Info, 78, &Layout)));
    Info.biWidth = 3;
    Info.biHeight = MINLONG;
    Test(!NT_SUCCESS(BmpLayout(&File, &Info, 78, &Layout)));
    Info.biHeight = 2;
    Info.biBitCount = 1;
    File.bfOffBits = 62;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 70, &Layout)));
    Test(Layout.Stride == 4 && Layout.Colors == 2);
    Layout.Palette[0] = 0x000000;
    Layout.Palette[1] = 0xFFFFFF;
    Row[0] = 0xA0;
    Test(NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Test(Pixels[0] == 0xFFFFFF && Pixels[1] == 0 && Pixels[2] == 0xFFFFFF);
    Info.biClrUsed = 1;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 70, &Layout)));
    Test(!NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Info.biBitCount = 4;
    Info.biClrUsed = 2;
    Row[0] = 0x10;
    Row[1] = 0x10;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 70, &Layout)));
    Test(NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Test(Pixels[0] == 0xFFFFFF && Pixels[1] == 0 && Pixels[2] == 0xFFFFFF);
    Info.biBitCount = 8;
    Row[0] = 0;
    Row[1] = 1;
    Row[2] = 0;
    Test(NT_SUCCESS(BmpLayout(&File, &Info, 70, &Layout)));
    Test(NT_SUCCESS(BmpDecodeRow(&Layout, Row, Pixels)));
    Test(Pixels[0] == 0 && Pixels[1] == 0xFFFFFF && Pixels[2] == 0);
    Info.biCompression = BI_RLE8;
    Test(BmpLayout(&File, &Info, 70, &Layout) == STATUS_NOT_SUPPORTED);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
