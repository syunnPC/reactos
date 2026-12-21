/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Launch a client of the seamless Weston shell
 */

#include <windef.h>
#include <winbase.h>
#include "lxlaunch.h"

VOID WINAPI
DesktopMain(VOID)
{
    PCWSTR Args = GetCommandLineW();
    BOOL Quoted = FALSE;

    /* Preserve the original quotes for the ELF argument splitter. */
    while (*Args && (Quoted || (*Args != L' ' && *Args != L'\t')))
    {
        if (*Args == L'"')
            Quoted = !Quoted;
        ++Args;
    }
    LaunchLinux(L"lxapp.sh", Args, NULL);
}
