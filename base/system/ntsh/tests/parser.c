/*
 * PROJECT:     ReactOS Native Shell
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native command line regression tests
 */

#include "../ntsh.h"
#include <reactos/elf/reactos.h>

#define Check(Condition) do { \
    if (!(Condition)) { \
        DbgPrint("ntsh_test: line %u failed: %s\n", __LINE__, #Condition); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
        return; \
    } \
} while (0)

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    static PCWSTR Invalid[] = {L"| type",     L"echo |",     L"echo >",           L"echo \"abc",
                               L"echo >x >y", L"type <a <b", L"echo 2>&1 2>error"};
    PWSTR Args[] = {
        L"\\SystemRoot\\System32\\ntsh.exe",
        L"\x65e5\x672c\x8a9e",
        L"foo bar\\",
        L"",
        L"abc\\\"def",
        L"^^|<>%foo%",
        L"\\\\host\\a",
        L"\\",
        NULL};
    PCOMMAND Command;
    PWSTR Text, *Program;
    ULONG Index, Flags;

    RtlNormalizeProcessParams(Peb->ProcessParameters);
    Check(DriveLetter(L"d:") == L'D');
    Check(DriveLetter(L"Z:") == L'Z');
    Check(!DriveLetter(L"") && !DriveLetter(L"D") && !DriveLetter(L"1:"));
    Check(!DriveLetter(L"D:\\") && !DriveLetter(L"D:relative"));
    Check(!DriveLetter(L"\\Device\\HarddiskVolume2"));

    Check(NT_SUCCESS(ParseLine(L" echo \"a | b\" \"\" ^> | type <x >> \"two words\" 2>e", &Command)));
    Check(Command->Count == 4 && Command->Next && Command->Next->Count == 1);
    Check(!wcscmp(Command->Args[1], L"a | b") && !Command->Args[2][0]);
    Check(!wcscmp(Command->Args[3], L">"));
    Check(Command->Next->Append && !Command->Next->AppendError);
    Check(!wcscmp(Command->Next->Input, L"x"));
    Check(!wcscmp(Command->Next->Output, L"two words"));
    Check(!wcscmp(Command->Next->Error, L"e"));
    FreeCommands(Command);

    Check(NT_SUCCESS(ParseLine(L"echo 42>out 2>&1", &Command)));
    Check(!wcscmp(Command->Args[1], L"42") && !wcscmp(Command->Output, L"out"));
    Check(Command->MergeError);
    FreeCommands(Command);

    Check(NT_SUCCESS(ParseLine(L"echo a\\^>b", &Command)));
    Check(!wcscmp(Command->Args[1], L"a\\>b"));
    FreeCommands(Command);

    Check(NT_SUCCESS(ParseLine(L"LiNuX \"\x65e5\x672c \x8a9e\" \"\" linux | tool linux", &Command)));
    Program = ParseProgram(Command->Args, &Flags);
    Check(Program == Command->Args + 1 && Flags == RTL_USER_PROCESS_PARAMETERS_LINUX);
    Check(!wcscmp(Program[0], L"\x65e5\x672c \x8a9e") && !Program[1][0]);
    Check(!wcscmp(Program[2], L"linux") && !Program[3]);
    Program = ParseProgram(Command->Next->Args, &Flags);
    Check(Program == Command->Next->Args && Flags == 0);
    FreeCommands(Command);

    Check(NT_SUCCESS(ParseLine(L"start linux linux >out", &Command)));
    Program = ParseProgram(Command->Args + 1, &Flags);
    Check(Program == Command->Args + 2 && Flags == RTL_USER_PROCESS_PARAMETERS_LINUX);
    Check(!wcscmp(Program[0], L"linux") && !Program[1]);
    Check(!wcscmp(Command->Output, L"out"));
    FreeCommands(Command);

    Check(NT_SUCCESS(ParseLine(L"linux | linux \"\"", &Command)));
    Check(!ParseProgram(Command->Args, &Flags));
    Check(!ParseProgram(Command->Next->Args, &Flags));
    FreeCommands(Command);

    for (Index = 0; Index < ARRAYSIZE(Invalid); ++Index)
        Check(ParseLine(Invalid[Index], &Command) == STATUS_INVALID_PARAMETER);

    Text = BuildCommandLine(Args);
    Check(Text && NT_SUCCESS(ParseLine(Text, &Command)));
    Check(Command->Count == ARRAYSIZE(Args) - 1 && !Command->Next);
    for (Index = 0; Index < Command->Count; ++Index)
        Check(!wcscmp(Command->Args[Index], Args[Index]));
    FreeCommands(Command);
    Free(Text);
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
