/*
 * PROJECT:     FreeLoader
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     UEFI loader error reporting
 */

#include <uefildr.h>

DECLSPEC_NORETURN
VOID
FrLdrBugCheckWithMessage(
    ULONG BugCode,
    PCHAR File,
    ULONG Line,
    PCSTR Format,
    ...)
{
    CHAR Message[512];
    va_list Args;

    va_start(Args, Format);
    RtlStringCbVPrintfA(Message, sizeof(Message), Format, Args);
    va_end(Args);

    DbgPrint("FreeLoader fatal error %lu (%s:%lu): %s\n", BugCode, File, Line, Message);
    MachVideoClearScreen(ATTR(COLOR_WHITE, COLOR_BLUE));
    TuiPrintf("FreeLoader fatal error %lu: %s\n%s:%lu\n%s\n", BugCode, BugCodeStrings[BugCode], File, Line, Message);

    for (;;)
        YieldProcessor();
}

DECLSPEC_NORETURN
VOID
NTAPI
FrLdrBugCheck(ULONG BugCode)
{
    FrLdrBugCheckWithMessage(
        BugCode, __FILE__, __LINE__, "%p %p %p %p %p", BugCheckInfo[0], BugCheckInfo[1], BugCheckInfo[2],
        BugCheckInfo[3], BugCheckInfo[4]);
}
