/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Firmware text console for machines without a framebuffer
 */

#include <uefildr.h>

extern EFI_SYSTEM_TABLE *GlobalSystemTable;

static EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Console;
static ULONG Columns, Rows;
static CHAR16 *Line;
static PUSHORT Previous;
static BOOLEAN ScreenValid;

static CHAR16
UefiTextCharacter(UCHAR Ch)
{
    /* The TUI uses the IBM PC box drawing and shading characters. */
    static const CHAR16 Graphics[] = {0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563,
                                      0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510, 0x2514, 0x2534, 0x252c, 0x251c,
                                      0x2500, 0x253c, 0x255e, 0x255f, 0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550,
                                      0x256c, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b,
                                      0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580};

    if (Ch >= 0xb0 && Ch <= 0xdf)
        return Graphics[Ch - 0xb0];
    if (Ch == 0x18 || Ch == 0x19)
        return Ch == 0x18 ? ARROW_UP : ARROW_DOWN;
    return Ch < ' ' ? L' ' : Ch;
}

static VOID
UefiTextWrite(int Ch)
{
    CHAR16 String[] = {(CHAR16)Ch, 0};

    if (Console)
    {
        Console->OutputString(Console, Ch == '\n' ? L"\r\n" : String);
        ScreenValid = FALSE;
    }
}

static VOID
UefiTextClear(UCHAR Attr)
{
    if (Console)
    {
        Console->SetAttribute(Console, Attr & 0x7f);
        Console->ClearScreen(Console);
        ScreenValid = FALSE;
    }
}

static VOID
UefiTextCursor(UCHAR X, UCHAR Y)
{
    if (Console)
        Console->SetCursorPosition(Console, X, Y);
}

static VOID
UefiTextShowCursor(BOOLEAN Show)
{
    if (Console)
        Console->EnableCursor(Console, Show);
}

static VOID
UefiTextPutChar(int Ch, UCHAR Attr, unsigned X, unsigned Y)
{
    CHAR16 String[] = {UefiTextCharacter(Ch), 0};

    if (Console)
    {
        Console->SetCursorPosition(Console, X, Y);
        Console->SetAttribute(Console, Attr & 0x7f);
        Console->OutputString(Console, String);
        ScreenValid = FALSE;
    }
}

static VOID
UefiTextGetSize(PULONG Width, PULONG Height, PULONG Depth)
{
    *Width = Columns;
    *Height = Rows;
    *Depth = 4;
}

static ULONG
UefiTextBufferSize(VOID)
{
    return Columns * Rows * 2;
}

static VOID
UefiTextCopy(PVOID Buffer)
{
    PUSHORT Cells = Buffer;
    ULONG X, Y, Start, End, Index;
    UCHAR Attr;

    if (!Console)
        return;

    /* Serial consoles must not transmit an entire screen on every tick. */
    if (!ScreenValid)
    {
        Attr = Cells[0] >> 8;
        UefiTextClear(Attr);
        for (Index = 0; Index < Columns * Rows; ++Index)
            Previous[Index] = (Attr << 8) | ' ';
        ScreenValid = TRUE;
    }

    for (Y = 0; Y < Rows; ++Y)
    {
        /* Output at the bottom right would scroll the entire screen. */
        End = Columns - (Y == Rows - 1);
        Index = Y * Columns;
        while (End && Previous[Index + End - 1] == Cells[Index + End - 1])
            --End;

        for (X = 0; X < End;)
        {
            if (Previous[Index + X] == Cells[Index + X])
            {
                ++X;
                continue;
            }

            Start = X;
            Attr = Cells[Index + X] >> 8;
            do
            {
                Previous[Index + X] = Cells[Index + X];
                Line[X - Start] = UefiTextCharacter((UCHAR)Cells[Index + X]);
                ++X;
            } while (X < End && (Cells[Index + X] >> 8) == Attr);

            Line[X - Start] = 0;
            Console->SetCursorPosition(Console, Start, Y);
            Console->SetAttribute(Console, Attr & 0x7f);
            Console->OutputString(Console, Line);
        }
    }
}

EFI_STATUS
UefiInitializeTextConsole(VOID)
{
    EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *Output = GlobalSystemTable->ConOut;
    UINTN Width, Height;
    EFI_STATUS Status;

    Status = Output->QueryMode(Output, Output->Mode->Mode, &Width, &Height);
    if (EFI_ERROR(Status))
        return Status;
    if (!Height || !Width || Height >= MAXULONG || Width > (MAXULONG / 2 - 1) / (Height + 1))
        return EFI_UNSUPPORTED;

    Status = GlobalSystemTable->BootServices->AllocatePool(
        EfiLoaderData, (Width * (Height + 1) + 1) * sizeof(*Line), (VOID **)&Line);
    if (EFI_ERROR(Status))
        return Status;

    Previous = Line + Width + 1;
    Console = Output;
    Columns = Width;
    Rows = Height;
    MachVtbl.ConsPutChar = UefiTextWrite;
    MachVtbl.VideoClearScreen = UefiTextClear;
    MachVtbl.VideoGetDisplaySize = UefiTextGetSize;
    MachVtbl.VideoGetBufferSize = UefiTextBufferSize;
    MachVtbl.VideoSetTextCursorPosition = UefiTextCursor;
    MachVtbl.VideoHideShowTextCursor = UefiTextShowCursor;
    MachVtbl.VideoPutChar = UefiTextPutChar;
    MachVtbl.VideoCopyOffScreenBufferToVRAM = UefiTextCopy;
    return EFI_SUCCESS;
}

VOID
UefiCloseTextConsole(VOID)
{
    if (Console)
    {
        Console = NULL;
        GlobalSystemTable->BootServices->FreePool(Line);
    }
}
