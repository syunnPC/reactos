/*
 * PROJECT:     ReactOS Console Text-Mode Device Driver
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     VGA text and planar graphics modes.
 * COPYRIGHT:   Copyright 1999 Boudewijn Dekker
 *              Copyright 1999-2019 Eric Kohl
 *              Copyright 2006 Filip Navara
 *              Copyright 2007 Alex Ionescu <alex.ionescu@reactos.org>
 *              Copyright 2019 Hermes Belusca-Maito
 */

/* INCLUDES ******************************************************************/

#include "blue.h"

typedef struct _VGA_REGISTERS
{
    UCHAR CRT[25];
    UCHAR Attribute[21];
    UCHAR Graphics[9];
    UCHAR Sequencer[5];
    UCHAR Misc;
} VGA_REGISTERS, *PVGA_REGISTERS;

static const VGA_REGISTERS VidpMode3Regs = {
    /* CRT Controller Registers */
    {0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00, 0x47, 0x1E, 0x00, 0x00,
     0x00, 0x05, 0xF0, 0x9C, 0x8E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3, 0xFF},
    /* Attribute Controller Registers */
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
     0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x04, 0x00, 0x0F, 0x08, 0x00},
    /* Graphics Controller Registers */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF},
    /* Sequencer Registers */
    {0x03, 0x00, 0x03, 0x00, 0x02},
    /* Misc Output Register */
    0x67};

/* 640x480, four bit planes. See bootvid/i386/pc/bootdata.c. */
static const VGA_REGISTERS VidpMode12Regs = {
    {0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF},
    {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A,
     0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x01, 0x00, 0x0F, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x0F, 0xFF},
    {0x03, 0x01, 0x0F, 0x00, 0x06},
    0xE3};

static VOID
FASTCALL
ScrSetRegisters(const VGA_REGISTERS *Registers)
{
    UINT32 i;

    /* Update misc output register */
    WRITE_PORT_UCHAR(MISC, Registers->Misc);

    /* Synchronous reset on */
    WRITE_PORT_UCHAR(SEQ, 0x00);
    WRITE_PORT_UCHAR(SEQDATA, 0x01);

    /* Write sequencer registers */
    for (i = 1; i < sizeof(Registers->Sequencer); i++)
    {
        WRITE_PORT_UCHAR(SEQ, i);
        WRITE_PORT_UCHAR(SEQDATA, Registers->Sequencer[i]);
    }

    /* Synchronous reset off */
    WRITE_PORT_UCHAR(SEQ, 0x00);
    WRITE_PORT_UCHAR(SEQDATA, 0x03);

    /* Deprotect CRT registers 0-7 */
    WRITE_PORT_UCHAR(CRTC, 0x11);
    WRITE_PORT_UCHAR(CRTCDATA, Registers->CRT[0x11] & 0x7f);

    /* Write CRT registers */
    for (i = 0; i < sizeof(Registers->CRT); i++)
    {
        WRITE_PORT_UCHAR(CRTC, i);
        WRITE_PORT_UCHAR(CRTCDATA, Registers->CRT[i]);
    }

    /* Write graphics controller registers */
    for (i = 0; i < sizeof(Registers->Graphics); i++)
    {
        WRITE_PORT_UCHAR(GRAPHICS, i);
        WRITE_PORT_UCHAR(GRAPHICSDATA, Registers->Graphics[i]);
    }

    /* Write attribute controller registers */
    for (i = 0; i < sizeof(Registers->Attribute); i++)
    {
        READ_PORT_UCHAR(STATUS);
        WRITE_PORT_UCHAR(ATTRIB, i);
        WRITE_PORT_UCHAR(ATTRIB, Registers->Attribute[i]);
    }

    /* Set the PEL mask */
    WRITE_PORT_UCHAR(PELMASK, 0xff);
}

static VOID
ScrSetMode(
    _In_ PDEVICE_EXTENSION DeviceExtension)
{
    ULONG Index;
    PUCHAR Font = DeviceExtension->Screen.FontBitfield;

    _disable();
    ScrSetRegisters(DeviceExtension->Planar ? &VidpMode12Regs : &VidpMode3Regs);

    /* Disable screen and enable palette access */
    READ_PORT_UCHAR(STATUS);
    WRITE_PORT_UCHAR(ATTRIB, 0x00);

    for (Index = 0; Index < sizeof(DefaultPalette) / 3; Index++)
    {
        WRITE_PORT_UCHAR(PELINDEX, Index);
        WRITE_PORT_UCHAR(PELDATA, DefaultPalette[Index * 3] >> 2);
        WRITE_PORT_UCHAR(PELDATA, DefaultPalette[Index * 3 + 1] >> 2);
        WRITE_PORT_UCHAR(PELDATA, DefaultPalette[Index * 3 + 2] >> 2);
    }

    /* Enable screen and disable palette access */
    READ_PORT_UCHAR(STATUS);
    WRITE_PORT_UCHAR(ATTRIB, 0x20);

    _enable();

    if (!DeviceExtension->Planar)
        ScrSetFont(DeviceExtension->VideoMemory, Font ? Font : ScrDefaultFont());
}

static VOID
ScrSetCursor(
    _In_ PBLUE_SCREEN Screen)
{
    ULONG Offset = Screen->CursorY * Screen->Columns + Screen->CursorX;
    ULONG Size = Screen->CursorSize * 8 / 100;

    _disable();
    WRITE_PORT_UCHAR(CRTC_COMMAND, CRTC_CURSORPOSLO);
    WRITE_PORT_UCHAR(CRTC_DATA, Offset);
    WRITE_PORT_UCHAR(CRTC_COMMAND, CRTC_CURSORPOSHI);
    WRITE_PORT_UCHAR(CRTC_DATA, Offset >> 8);
    WRITE_PORT_UCHAR(CRTC_COMMAND, CRTC_CURSORSTART);
    WRITE_PORT_UCHAR(CRTC_DATA, Screen->CursorVisible ? 8 - max(1, Size) : 0x20);
    WRITE_PORT_UCHAR(CRTC_COMMAND, CRTC_CURSOREND);
    WRITE_PORT_UCHAR(CRTC_DATA, 7);
    _enable();
}

NTSTATUS
ScrMapVga(
    _Inout_ PDEVICE_EXTENSION DeviceExtension)
{
    PHYSICAL_ADDRESS Base;

    /* Map the planar aperture and the text buffer together. */
    Base.QuadPart = BITPLANE_BASE;
    DeviceExtension->VideoMemorySize = 0x20000;
    DeviceExtension->VideoMemory = MmMapIoSpace(Base, DeviceExtension->VideoMemorySize, MmNonCached);
    if (!DeviceExtension->VideoMemory)
        return STATUS_INSUFFICIENT_RESOURCES;
    DeviceExtension->Screen.Columns = 80;
    DeviceExtension->Screen.Rows = 50;
    DeviceExtension->WindowRows = 50;
    return STATUS_SUCCESS;
}

static VOID
ScrFlushPlanar(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN Redraw)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    ULONG Plane, X, Y, Row, Offset;
    UCHAR Bits[BLUE_FONT_HEIGHT];

    /* Write mode zero, one plane at a time. Each cell spans one byte per scanline. */
    for (Plane = 1; Plane <= 8 && DeviceExtension->Enabled; Plane <<= 1)
    {
        WRITE_PORT_UCHAR(SEQ_COMMAND, SEQ_ENABLE_WRT_PLANE);
        WRITE_PORT_UCHAR(SEQ_DATA, Plane);
        Offset = DeviceExtension->WindowTop * Screen->Columns;
        for (Y = 0; Y < DeviceExtension->WindowRows && DeviceExtension->Enabled; Y++)
        {
            PUCHAR Line = DeviceExtension->VideoMemory + Y * BLUE_FONT_HEIGHT * Screen->Columns;
            for (X = 0; X < Screen->Columns; X++, Offset++)
            {
                PBLUE_CELL Cell = &Screen->Cells[Offset];
                UCHAR Foreground, Background;
                if (!Cell->Dirty && !Redraw)
                    continue;

                ScrGetBitmap(Screen, Offset, Bits);
                Foreground = (Cell->Attribute & Plane) ? 0xFF : 0;
                Background = (Cell->Attribute & (Plane << 4)) ? 0xFF : 0;
                for (Row = 0; Row < BLUE_FONT_HEIGHT; Row++)
                {
                    Line[X + Row * Screen->Columns] = (Bits[Row] & Foreground) | (~Bits[Row] & Background);
                }
                if (Plane == 8)
                    Cell->Dirty = FALSE;
            }
        }
    }
}

VOID
ScrFlushVga(
    _Inout_ PDEVICE_EXTENSION DeviceExtension,
    _In_ BOOLEAN Redraw)
{
    PBLUE_SCREEN Screen = &DeviceExtension->Screen;
    PUCHAR Text = DeviceExtension->VideoMemory + (VIDMEM_BASE - BITPLANE_BASE);
    ULONG i;

    if (Redraw)
        ScrSetMode(DeviceExtension);
    if (DeviceExtension->Planar)
    {
        ScrFlushPlanar(DeviceExtension, Redraw);
        return;
    }

    for (i = 0; i < Screen->Rows * Screen->Columns && DeviceExtension->Enabled; i++)
    {
        PBLUE_CELL Cell = &Screen->Cells[i];
        if (!Cell->Dirty && !Redraw)
            continue;
        Text[i * 2] = Cell->Character;
        Text[i * 2 + 1] = Cell->Attribute;
        Cell->Dirty = FALSE;
    }
    if (DeviceExtension->Enabled)
        ScrSetCursor(Screen);
}
