/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Command lines, quoting and redirection
 */

#include "ntsh.h"
#include <reactos/elf/reactos.h>

WCHAR
DriveLetter(PCWSTR Path)
{
    WCHAR Letter = RtlUpcaseUnicodeChar(Path[0]);
    if (Letter < L'A' || Letter > L'Z' || Path[1] != L':' || Path[2])
        return 0;
    return Letter;
}

static PCWSTR
SkipSpace(PCWSTR Text)
{
    return Text + wcsspn(Text, L" \t\r\n");
}

/* An even number of backslashes before a quote leaves the quote active. */
NTSTATUS
ReadArgument(PCWSTR *Line, BOOLEAN Shell, PWSTR *Result)
{
    PCWSTR Start = SkipSpace(*Line), Ptr = Start;
    PWSTR Word, Dest;
    BOOLEAN Quoted = FALSE;
    SIZE_T Slashes;

    while (*Ptr)
    {
        if (!Quoted && (wcschr(L" \t\r\n", *Ptr) || (Shell && wcschr(L"<>|", *Ptr))))
            break;
        if (Shell && !Quoted && *Ptr == L'^' && Ptr[1])
        {
            Ptr += 2;
            continue;
        }
        Slashes = wcsspn(Ptr, L"\\");
        Ptr += Slashes;
        if (*Ptr == L'"')
        {
            if (!(Slashes & 1))
                Quoted = !Quoted;
            ++Ptr;
        }
        else if (!Slashes)
        {
            ++Ptr;
        }
    }

    if (Quoted || Ptr == Start)
        return STATUS_INVALID_PARAMETER;
    Word = Alloc((Ptr - Start + 1) * sizeof(WCHAR));
    if (!Word)
        return STATUS_NO_MEMORY;
    *Line = SkipSpace(Ptr);
    Dest = Word;
    while (Start < Ptr)
    {
        if (Shell && !Quoted && *Start == L'^' && Start + 1 < Ptr)
        {
            *Dest++ = Start[1];
            Start += 2;
            continue;
        }
        Slashes = wcsspn(Start, L"\\");
        Start += Slashes;
        if (*Start == L'"')
        {
            Start++;
            while (Slashes >= 2)
            {
                *Dest++ = L'\\';
                Slashes -= 2;
            }
            if (Slashes)
                *Dest++ = L'"';
            else
                Quoted = !Quoted;
        }
        else if (Slashes)
        {
            RtlCopyMemory(Dest, Start - Slashes, Slashes * sizeof(WCHAR));
            Dest += Slashes;
        }
        else
            *Dest++ = *Start++;
    }
    *Dest = 0;
    *Result = Word;
    return STATUS_SUCCESS;
}

VOID
FreeCommands(PCOMMAND Command)
{
    PCOMMAND Next;
    ULONG Index;

    for (; Command; Command = Next)
    {
        Next = Command->Next;
        for (Index = 0; Index < Command->Count; ++Index)
            Free(Command->Args[Index]);
        Free(Command->Args);
        Free(Command->Input);
        Free(Command->Output);
        Free(Command->Error);
        Free(Command);
    }
}

static NTSTATUS
Redirect(PCOMMAND Command, PCWSTR *Line)
{
    PCWSTR Ptr = *Line;
    PWSTR *Path;
    BOOLEAN Error = (*Ptr == L'2');

    if (*Ptr == L'<')
    {
        Path = &Command->Input;
        ++Ptr;
    }
    else
    {
        if (Error && (Command->Error || Command->MergeError))
            return STATUS_INVALID_PARAMETER;
        Ptr += Error ? 2 : 1;
        if (Error && Ptr[0] == L'&' && Ptr[1] == L'1')
        {
            Command->MergeError = TRUE;
            *Line = SkipSpace(Ptr + 2);
            return STATUS_SUCCESS;
        }
        Path = Error ? &Command->Error : &Command->Output;
        if (*Ptr == L'>')
        {
            if (Error)
                Command->AppendError = TRUE;
            else
                Command->Append = TRUE;
            ++Ptr;
        }
    }
    if (*Path)
        return STATUS_INVALID_PARAMETER;
    *Line = Ptr;
    return ReadArgument(Line, TRUE, Path);
}

NTSTATUS
ParseLine(PCWSTR Line, PCOMMAND *Result)
{
    PCOMMAND First = NULL, *Link = &First, Command;
    PWSTR *Args;
    NTSTATUS Status;
    ULONG Capacity;

    Line = SkipSpace(Line);
    for (;;)
    {
        *Link = Command = Alloc(sizeof(*Command));
        if (!Command)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }
        Capacity = 0;
        while (*Line && *Line != L'|')
        {
            if (*Line == L'<' || *Line == L'>' || (*Line == L'2' && Line[1] == L'>'))
            {
                Status = Redirect(Command, &Line);
                if (!NT_SUCCESS(Status))
                    goto Failure;
                continue;
            }
            if (Command->Count == Capacity)
            {
                Capacity = Capacity ? Capacity * 2 : 8;
                Args = Grow(Command->Args, (Capacity + 1) * sizeof(PWSTR));
                if (!Args)
                {
                    Status = STATUS_NO_MEMORY;
                    goto Failure;
                }
                Command->Args = Args;
            }
            Status = ReadArgument(&Line, TRUE, &Command->Args[Command->Count]);
            if (!NT_SUCCESS(Status))
                goto Failure;
            Command->Args[++Command->Count] = NULL;
        }
        if (!Command->Count || !Command->Args[0][0])
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (!*Line)
        {
            *Result = First;
            return STATUS_SUCCESS;
        }
        Line = SkipSpace(Line + 1);
        Link = &Command->Next;
    }

Failure:
    FreeCommands(First);
    return Status;
}

/* Select the ABI after expansion, without changing the shell's argument list. */
PWSTR *
ParseProgram(PWSTR *Args, PULONG Flags)
{
    *Flags = 0;
    if (!Equal(Args[0], L"linux"))
        return Args;

    if (!Args[1] || !Args[1][0])
        return NULL;
    *Flags = RTL_USER_PROCESS_PARAMETERS_LINUX;
    return Args + 1;
}

/* Double backslashes that precede an embedded or closing quote. */
PWSTR
BuildCommandLine(PWSTR *Args)
{
    PWSTR *Arg, Line, Dest;
    PCWSTR Ptr;
    SIZE_T Length = 1, Slashes;
    BOOLEAN Quoted;

    for (Arg = Args; *Arg; ++Arg)
        Length += 2 * wcslen(*Arg) + 3;
    Line = Alloc(Length * sizeof(WCHAR));
    if (!Line)
        return NULL;

    Dest = Line;
    for (Arg = Args; *Arg; ++Arg)
    {
        Ptr = *Arg;
        if (Arg != Args)
            *Dest++ = L' ';
        Quoted = !*Ptr || wcspbrk(Ptr, L" \t\r\n\"<>|^") != NULL;
        if (Quoted)
            *Dest++ = L'"';
        while (*Ptr)
        {
            Slashes = wcsspn(Ptr, L"\\");
            Ptr += Slashes;
            if (*Ptr == L'"' || (!*Ptr && Quoted))
                Slashes *= 2;
            while (Slashes--)
                *Dest++ = L'\\';
            if (*Ptr == L'"')
                *Dest++ = L'\\';
            if (*Ptr)
                *Dest++ = *Ptr++;
        }
        if (Quoted)
            *Dest++ = L'"';
    }
    *Dest = 0;
    return Line;
}
