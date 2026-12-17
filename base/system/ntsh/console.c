/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Standard streams, script decoding and line editing
 */

/* Both UTF-8 conversion routines are linked from rtl_vista. */
#define _NTSYSTEM_
#include "ntsh.h"
#include <winioctl.h>
#include <winnls.h>

NTSTATUS NTAPI
RtlUnicodeToUTF8N(PCHAR Destination, ULONG Capacity, PULONG Written, PCWSTR Source, ULONG Length);

static NTSTATUS
FinishIo(HANDLE File, NTSTATUS Status, PIO_STATUS_BLOCK Iosb)
{
    if (Status != STATUS_PENDING)
        return Status;
    Status = NtWaitForSingleObject(File, FALSE, NULL);
    return NT_SUCCESS(Status) ? Iosb->Status : Status;
}

NTSTATUS
ReadBytes(HANDLE File, PVOID Buffer, ULONG Length, PULONG Read)
{
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;

    *Read = 0;
    Status = NtReadFile(File, NULL, NULL, NULL, &Iosb, Buffer, Length, NULL, NULL);
    Status = FinishIo(File, Status, &Iosb);
    if (Status == STATUS_END_OF_FILE || Status == STATUS_PIPE_BROKEN || Status == STATUS_PIPE_CLOSING)
        return STATUS_SUCCESS;
    if (NT_SUCCESS(Status))
        *Read = (ULONG)Iosb.Information;
    return Status;
}

NTSTATUS
WriteBytes(HANDLE File, PVOID Buffer, ULONG Length)
{
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    PUCHAR Ptr = Buffer;

    while (Length)
    {
        Status = NtWriteFile(File, NULL, NULL, NULL, &Iosb, Ptr, Length, NULL, NULL);
        Status = FinishIo(File, Status, &Iosb);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!Iosb.Information)
            return STATUS_IO_DEVICE_ERROR;
        Ptr += Iosb.Information;
        Length -= (ULONG)Iosb.Information;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
WriteText(HANDLE File, PCWSTR Text, ULONG Length)
{
    NTSTATUS Status;
    PCHAR Buffer;
    ULONG Bytes;

    if (!File)
        return NtConWrite(Text, Length);
    if (!Length)
        return STATUS_SUCCESS;
    Buffer = Alloc(Length * 3);
    if (!Buffer)
        return STATUS_NO_MEMORY;
    Status = RtlUnicodeToUTF8N(Buffer, Length * 3, &Bytes, Text, Length * sizeof(WCHAR));
    if (NT_SUCCESS(Status))
        Status = WriteBytes(File, Buffer, Bytes);
    Free(Buffer);
    return Status;
}

NTSTATUS
Print(HANDLE File, PCWSTR Format, ...)
{
    WCHAR Local[256];
    PWSTR Buffer = Local;
    ULONG Size = ARRAYSIZE(Local);
    NTSTATUS Status;
    va_list Args;
    INT Length;

    for (;;)
    {
        va_start(Args, Format);
        Length = _vsnwprintf(Buffer, Size, Format, Args);
        va_end(Args);
        if (Length >= 0 && (ULONG)Length < Size)
            break;
        if (Buffer != Local)
            Free(Buffer);
        Size *= 2;
        Buffer = Alloc(Size * sizeof(WCHAR));
        if (!Buffer)
            return STATUS_NO_MEMORY;
    }
    Status = WriteText(File, Buffer, Length);
    if (Buffer != Local)
        Free(Buffer);
    return Status;
}

typedef struct _TEXT_READER
{
    UCHAR Bytes[8192];
    WCHAR Text[8192];
    WCHAR Line[UNICODE_STRING_MAX_CHARS + 1];
} TEXT_READER, *PTEXT_READER;

/* Keep a partial UTF-8 sequence for the next read. */
static ULONG
CompleteBytes(PUCHAR Bytes, ULONG Length)
{
    ULONG Index = Length, Need;
    UCHAR Lead;

    while (Index && (Bytes[Index - 1] & 0xc0) == 0x80)
        --Index;
    if (!Index)
        return Length;
    Lead = Bytes[--Index];
    Need = Lead >= 0xf0 ? 4 : Lead >= 0xe0 ? 3 : Lead >= 0xc0 ? 2 : 1;
    return Length - Index < Need ? Index : Length;
}

static NTSTATUS
PageText(PCWSTR Text, ULONG Length, ULONG Lines, PULONG Remaining)
{
    ULONG Start = 0, Index;
    NTSTATUS Status;
    WCHAR Key;

    for (Index = 0; Index < Length; ++Index)
    {
        if (!*Remaining)
        {
            Status = WriteText(NULL, Text + Start, Index - Start);
            if (!NT_SUCCESS(Status))
                return Status;
            Start = Index;
            Status = Print(NULL, L"-- More --");
            if (!NT_SUCCESS(Status))
                return Status;
            Status = NtConReadKey(&Key);
            Print(NULL, L"\r          \r");
            if (!NT_SUCCESS(Status))
                return Status;
            if (Key == L'q' || Key == L'Q' || Key == 3 || Key == 27)
                return STATUS_CANCELLED;
            *Remaining = Key == L'\r' || Key == L'\n' ? 1 : Lines;
        }
        if (Text[Index] == L'\n')
            --*Remaining;
    }
    return WriteText(NULL, Text + Start, Length - Start);
}

static NTSTATUS
ReadStream(PSTREAMS Io, HANDLE File, BOOLEAN Script, ULONG Count, PWSTR *Args, ULONG Lines)
{
    PTEXT_READER Reader;
    ULONG Read, Length = 0, Used, Index, Size, LineLength = 0;
    BOOLEAN Start = TRUE, Wide = FALSE, Swap = FALSE;
    NTSTATUS Status = STATUS_SUCCESS, Result = STATUS_SUCCESS;
    PUCHAR Bytes;
    WCHAR Character;
    ULONG Remaining = Lines;

    Reader = Alloc(sizeof(*Reader));
    if (!Reader)
        return STATUS_NO_MEMORY;
    Bytes = Reader->Bytes;
    do
    {
        Status = ReadBytes(File, Bytes + Length, sizeof(Reader->Bytes) - Length, &Read);
        if (!NT_SUCCESS(Status))
            break;
        Length += Read;
        if (Start)
        {
            if (Read && Length < 3)
                continue;
            Start = FALSE;
            Swap = Length >= 2 && Bytes[0] == 0xfe && Bytes[1] == 0xff;
            Wide = Swap || (Length >= 2 && Bytes[0] == 0xff && Bytes[1] == 0xfe);
            Used = Wide ? 2 : (Length >= 3 && Bytes[0] == 0xef && Bytes[1] == 0xbb && Bytes[2] == 0xbf) ? 3 : 0;
            Length -= Used;
            RtlMoveMemory(Bytes, Bytes + Used, Length);
        }
        if (Wide)
        {
            Used = Length & ~1UL;
            if (!Read && (Length & 1))
            {
                Status = STATUS_ILLEGAL_CHARACTER;
                break;
            }
            Size = Used / sizeof(WCHAR);
            for (Index = 0; Index < Size; ++Index)
                Reader->Text[Index] = Bytes[2 * Index + Swap] | (Bytes[2 * Index + !Swap] << 8);
        }
        else
        {
            Used = Read ? CompleteBytes(Bytes, Length) : Length;
            Status = RtlUTF8ToUnicodeN(Reader->Text, sizeof(Reader->Text), &Size, (PCHAR)Bytes, Used);
            if (!NT_SUCCESS(Status))
                break;
            Size /= sizeof(WCHAR);
        }
        Length -= Used;
        RtlMoveMemory(Bytes, Bytes + Used, Length);
        if (!Script)
        {
            if (Lines)
                Status = PageText(Reader->Text, Size, Lines, &Remaining);
            else
                Status = WriteText(Io->Output, Reader->Text, Size);
            if (!NT_SUCCESS(Status))
                break;
            continue;
        }
        for (Index = 0; Index < Size && !Exiting; ++Index)
        {
            Character = Reader->Text[Index];
            if (Character == L'\n' || Character == L'\r')
            {
                if (LineLength)
                {
                    Reader->Line[LineLength] = 0;
                    Result = RunLine(Io, Reader->Line, Count, Args);
                    LineLength = 0;
                }
            }
            else if (!Character || LineLength == UNICODE_STRING_MAX_CHARS)
            {
                Status = Character ? STATUS_NAME_TOO_LONG : STATUS_ILLEGAL_CHARACTER;
                break;
            }
            else
                Reader->Line[LineLength++] = Character;
        }
    } while (Read && NT_SUCCESS(Status) && !Exiting);
    if (NT_SUCCESS(Status) && LineLength && !Exiting)
    {
        Reader->Line[LineLength] = 0;
        Result = RunLine(Io, Reader->Line, Count, Args);
    }
    Free(Reader);
    return NT_SUCCESS(Status) ? Result : Status;
}

NTSTATUS
MoreCommand(PSTREAMS Io, ULONG Count, PWSTR *Args)
{
    ULONG Lines = 20;
    HANDLE Input, Output;

    if (!Io->Input || Count > 2 || (Count == 2 && (!NT_SUCCESS(Number(Args[1], &Lines)) || !Lines)))
        return STATUS_INVALID_PARAMETER;

    /* Only prompt when the keyboard is separate from the data stream. */
    NtConGetHandles(&Input, &Output);
    if (Io->Input == Input || (Io->Output && Io->Output != Output))
        Lines = 0;
    return ReadStream(Io, Io->Input, FALSE, 0, NULL, Lines);
}

NTSTATUS
ReadText(PSTREAMS Io, HANDLE File)
{
    return ReadStream(Io, File, FALSE, 0, NULL, 0);
}

NTSTATUS
RunScript(PSTREAMS Io, HANDLE File, ULONG Count, PWSTR *Args)
{
    static ULONG Depth;
    NTSTATUS Status;

    if (Depth >= 32)
        return STATUS_STACK_OVERFLOW;
    ++Depth;
    Status = ReadStream(Io, File, TRUE, Count, Args, 0);
    --Depth;
    return Status;
}

static PWSTR History[64];
static ULONG HistoryCount;

VOID
FreeHistory(VOID)
{
    while (HistoryCount)
        Free(History[--HistoryCount]);
}

static VOID
Remember(PCWSTR Text)
{
    PWSTR Entry;

    if (!*Text || (HistoryCount && !wcscmp(Text, History[HistoryCount - 1])))
        return;
    Entry = Join(Text, L"", L"");
    if (!Entry)
        return;
    if (HistoryCount == ARRAYSIZE(History))
    {
        Free(History[0]);
        --HistoryCount;
        RtlMoveMemory(History, History + 1, HistoryCount * sizeof(PWSTR));
    }
    History[HistoryCount++] = Entry;
}

typedef struct _COMPLETION
{
    PCWSTR Prefix;
    ULONG Length;
    PWSTR Match;
    BOOLEAN Directory;
    ULONG Count;
} COMPLETION, *PCOMPLETION;

static NTSTATUS
MatchName(PCOMPLETION Search, PCWSTR Name, ULONG Length, BOOLEAN Directory)
{
    ULONG Index;

    if (Length < Search->Length || _wcsnicmp(Search->Prefix, Name, Search->Length))
        return STATUS_SUCCESS;
    if (!Search->Count++)
    {
        Search->Match = Alloc((Length + 1) * sizeof(WCHAR));
        if (!Search->Match)
            return STATUS_NO_MEMORY;
        RtlCopyMemory(Search->Match, Name, Length * sizeof(WCHAR));
        Search->Directory = Directory;
    }
    else
    {
        for (Index = 0; Index < Length && Search->Match[Index]; ++Index)
        {
            if (RtlUpcaseUnicodeChar(Search->Match[Index]) != RtlUpcaseUnicodeChar(Name[Index]))
                break;
        }
        Search->Match[Index] = 0;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
MatchFile(PFILE_DIRECTORY_INFORMATION Info, PVOID Context)
{
    if (Info->FileName[0] == L'.' && (Info->FileNameLength == sizeof(WCHAR) ||
                                      (Info->FileNameLength == 2 * sizeof(WCHAR) && Info->FileName[1] == L'.')))
        return STATUS_SUCCESS;
    return MatchName(
        Context, Info->FileName, Info->FileNameLength / sizeof(WCHAR),
        !!(Info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY));
}

static VOID
Complete(PWSTR Text, PULONG Position, PULONG Length)
{
    COMPLETION Search = {0};
    ULONG Index, Start = 0, Base, Extra;
    BOOLEAN Quoted = FALSE, AddQuote;
    const ENTRY *Entry;

    for (Index = 0; Index < *Position; ++Index)
    {
        if (Text[Index] == L'"')
        {
            Quoted = !Quoted;
            if (Quoted)
                Start = Index + 1;
        }
        else if (!Quoted && wcschr(L" \t<>|", Text[Index]))
            Start = Index + 1;
    }
    Base = *Position;
    while (Base > Start && !wcschr(L"\\/:", Text[Base - 1]))
        --Base;
    Search.Prefix = Text + Base;
    Search.Length = *Position - Base;
    if (!Start && !Base)
    {
        for (Entry = Commands; Entry->Name; ++Entry)
        {
            if (!NT_SUCCESS(MatchName(&Search, Entry->Name, (ULONG)wcslen(Entry->Name), FALSE)))
                return;
        }
    }
    if (Base > Start)
    {
        PWSTR Path = Alloc((Base - Start + 1) * sizeof(WCHAR));
        if (!Path)
        {
            Free(Search.Match);
            return;
        }
        RtlCopyMemory(Path, Text + Start, (Base - Start) * sizeof(WCHAR));
        EnumerateFiles(Path, NULL, MatchFile, &Search);
        Free(Path);
    }
    else
        EnumerateFiles(L".", NULL, MatchFile, &Search);
    if (!Search.Match)
        return;
    Extra = (ULONG)wcslen(Search.Match) - Search.Length;
    AddQuote = !Quoted && wcschr(Search.Match, L' ') != NULL;
    if (*Length + Extra + 3 <= UNICODE_STRING_MAX_CHARS)
    {
        RtlMoveMemory(Text + *Position + Extra, Text + *Position, (*Length - *Position + 1) * sizeof(WCHAR));
        RtlCopyMemory(Text + Base, Search.Match, (Extra + Search.Length) * sizeof(WCHAR));
        *Position += Extra;
        *Length += Extra;
        if (AddQuote)
        {
            RtlMoveMemory(Text + Start + 1, Text + Start, (*Length - Start + 1) * sizeof(WCHAR));
            Text[Start] = L'"';
            ++*Length;
            ++*Position;
        }
        if (Search.Count == 1 && (Search.Directory || ((Quoted || AddQuote) && Text[*Position] != L'"')))
        {
            RtlMoveMemory(Text + *Position + 1, Text + *Position, (*Length - *Position + 1) * sizeof(WCHAR));
            Text[(*Position)++] = Search.Directory ? L'\\' : L'"';
            ++*Length;
        }
    }
    Free(Search.Match);
}

static BOOLEAN
IsMark(WCHAR Character)
{
    return Character == 0x3099 || Character == 0x309a || (Character >= 0xfe00 && Character <= 0xfe0f);
}

static ULONG
NextGlyph(PCWSTR Text, ULONG Position)
{
    if (IS_SURROGATE_PAIR(Text[Position], Text[Position + 1]))
        ++Position;
    while (IsMark(Text[++Position]))
        ;
    return Position;
}

static ULONG
PreviousGlyph(PCWSTR Text, ULONG Position)
{
    --Position;
    while (Position && IsMark(Text[Position]))
        --Position;
    if (Position && IS_SURROGATE_PAIR(Text[Position - 1], Text[Position]))
        --Position;
    return Position;
}

/* The screen driver steps over a whole glyph. A serial terminal steps by cell. */
static BOOLEAN
DoubleWidth(WCHAR Character)
{
    return (Character >= 0x2e80 && Character <= 0xa4cf) || (Character >= 0xac00 && Character <= 0xd7a3) ||
           (Character >= 0xf900 && Character <= 0xfaff) || (Character >= 0xff01 && Character <= 0xff60) ||
           (Character >= 0xffe0 && Character <= 0xffe6) || IS_HIGH_SURROGATE(Character);
}

static VOID
Backtrack(PCWSTR Text, ULONG Start, ULONG End, BOOLEAN Serial, BOOLEAN Erase)
{
    WCHAR Buffer[96];
    ULONG Used = 0, Width;

    while (End > Start)
    {
        End = PreviousGlyph(Text, End);
        Width = Serial && DoubleWidth(Text[End]) ? 2 : 1;
        if (Used + 3 * Width > ARRAYSIZE(Buffer))
        {
            NtConWrite(Buffer, Used);
            Used = 0;
        }
        Buffer[Used++] = L'\b';
        if (Width == 2)
            Buffer[Used++] = L'\b';
        if (Erase)
        {
            Buffer[Used++] = L' ';
            if (Width == 2)
            {
                Buffer[Used++] = L' ';
                Buffer[Used++] = L'\b';
            }
            Buffer[Used++] = L'\b';
        }
    }
    if (Used)
        NtConWrite(Buffer, Used);
}

static VOID
EraseTail(PCWSTR Text, ULONG Start, ULONG Position, ULONG Length, BOOLEAN Serial)
{
    if (Position < Length)
        NtConWrite(Text + Position, Length - Position);
    Backtrack(Text, Start, Length, Serial, TRUE);
}

NTSTATUS
ReadLine(PWSTR *Line)
{
    PWSTR Text = Alloc((UNICODE_STRING_MAX_CHARS + 1) * sizeof(WCHAR)), Draft = NULL;
    ULONG Position = 0, Length = 0, Start, End, Item = HistoryCount;
    WCHAR Key;
    NTSTATUS Status;
    PCWSTR Source;
    HANDLE Input, Output;
    FILE_FS_DEVICE_INFORMATION Info;
    IO_STATUS_BLOCK Iosb;
    BOOLEAN Serial;

    if (!Text)
        return STATUS_NO_MEMORY;
    NtConGetHandles(&Input, &Output);
    Serial = NT_SUCCESS(NtQueryVolumeInformationFile(Output, &Iosb, &Info, sizeof(Info), FileFsDeviceInformation)) &&
             Info.DeviceType == FILE_DEVICE_SERIAL_PORT;
    for (;;)
    {
        Status = NtConReadKey(&Key);
        if (!NT_SUCCESS(Status))
        {
            Free(Text);
            Free(Draft);
            return Status;
        }
        if (Key == L'\r' || Key == L'\n' || Key == 3)
        {
            if (Position < Length)
                NtConWrite(Text + Position, Length - Position);
            if (Key == 3)
                *Text = 0;
            NtConWrite(L"\r\n", 2);
            Remember(Text);
            Free(Draft);
            *Line = Text;
            return STATUS_SUCCESS;
        }
        if (Key == NTCON_KEY_LEFT || Key == NTCON_KEY_HOME || Key == 1)
        {
            if (!Position)
                continue;
            Start = Key == NTCON_KEY_LEFT ? PreviousGlyph(Text, Position) : 0;
            Backtrack(Text, Start, Position, Serial, FALSE);
            Position = Start;
            continue;
        }
        if (Key == NTCON_KEY_RIGHT || Key == NTCON_KEY_END || Key == 5)
        {
            if (Position == Length)
                continue;
            End = Key == NTCON_KEY_RIGHT ? NextGlyph(Text, Position) : Length;
            NtConWrite(Text + Position, End - Position);
            Position = End;
            continue;
        }

        Start = 0;
        if (Key == NTCON_KEY_UP || Key == NTCON_KEY_DOWN)
        {
            if (Key == NTCON_KEY_UP)
            {
                if (!Item)
                    continue;
                if (Item == HistoryCount)
                {
                    Free(Draft);
                    Draft = Join(Text, L"", L"");
                }
                --Item;
            }
            else if (Item < HistoryCount)
                ++Item;
            else
                continue;
            EraseTail(Text, Start, Position, Length, Serial);
            Source = Item < HistoryCount ? History[Item] : Draft;
            wcscpy(Text, Source ? Source : L"");
            Position = Length = (ULONG)wcslen(Text);
        }
        else if (Key == L'\t' || Key == 27 || Key == 21)
        {
            EraseTail(Text, Start, Position, Length, Serial);
            if (Key == L'\t')
                Complete(Text, &Position, &Length);
            else
                Text[Position = Length = 0] = 0;
        }
        else if (Key == NTCON_KEY_DELETE || Key == L'\b' || Key == 127)
        {
            if (Key == NTCON_KEY_DELETE)
            {
                if (Position == Length)
                    continue;
                Start = Position;
                End = NextGlyph(Text, Position);
            }
            else
            {
                if (!Position)
                    continue;
                Start = PreviousGlyph(Text, Position);
                End = Position;
            }
            EraseTail(Text, Start, Position, Length, Serial);
            RtlMoveMemory(Text + Start, Text + End, (Length - End + 1) * sizeof(WCHAR));
            Position = Start;
            Length -= End - Start;
        }
        else if (Key >= L' ' && Length < UNICODE_STRING_MAX_CHARS)
        {
            Start = Position;
            EraseTail(Text, Start, Position, Length, Serial);
            RtlMoveMemory(Text + Position + 1, Text + Position, (Length - Position + 1) * sizeof(WCHAR));
            Text[Position++] = Key;
            ++Length;
        }
        else
            continue;
        NtConWrite(Text + Start, Length - Start);
        Backtrack(Text, Position, Length, Serial, FALSE);
    }
}
