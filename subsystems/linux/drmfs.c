/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     DRM class device, connector and udev database
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "drm.h"

#define ROOT L"/sys/devices/ntdrm"
#define BUS L"/sys/bus/platform"
#define CLASS L"/sys/class/drm"
#define CARD ROOT L"/drm/card0"
#define OUTPUT CARD L"/card0-%s-1"
#define DATABASE L"/run/udev/data/c226:0"

static const struct
{
    PCWSTR Path;
    ULONG Type;
    PCWSTR Target, Relative;
} Entries[] = {
    {L"/dev/dri", 4}, {LX_DRM_CARD, 2}, {ROOT, 4}, {ROOT L"/drm", 4}, {CARD, 4},
    {BUS, 4}, {BUS L"/devices", 4},
    {BUS L"/devices/ntdrm", 10, ROOT, L"../../../devices/ntdrm"},
    {ROOT L"/subsystem", 10, BUS, L"../../bus/platform"},
    {ROOT L"/uevent", 8}, {ROOT L"/modalias", 8},
    {CLASS L"/card0", 10, CARD, L"../../devices/ntdrm/drm/card0"},
    {L"/sys/dev/char/226:0", 10, CARD, L"../../devices/ntdrm/drm/card0"},
    {CARD L"/subsystem", 10, CLASS, L"../../../../class/drm"},
    {CARD L"/device", 10, ROOT, L"../.."},
    {CARD L"/dev", 8}, {CARD L"/uevent", 8}, {CARD L"/enabled", 8}, {CARD L"/status", 8},
    {CLASS L"/card0-%s-1", 10, OUTPUT, L"../../devices/ntdrm/drm/card0/card0-%s-1"},
    {OUTPUT, 4}, {OUTPUT L"/subsystem", 10, CLASS, L"../../../../../class/drm"},
    {OUTPUT L"/device", 10, CARD, L".."}, {OUTPUT L"/status", 8}, {OUTPUT L"/enabled", 8},
    {OUTPUT L"/uevent", 8}, {OUTPUT L"/modes", 8}, {OUTPUT L"/connector_id", 8},
    {DATABASE, 8}
};

static PCWSTR
OutputName(VOID)
{
    switch (LxDrmConnector())
    {
        case 7: return L"LVDS";
        case 1: return L"VGA";
        case 10: return L"DP";
        default: return L"Unknown";
    }
}

static LONG
FindEntry(PCWSTR Path, BOOLEAN Link)
{
    WCHAR Name[96];
    ULONG i;
    if (wcsncmp(Path, BUS, wcslen(BUS)) &&
        wcsncmp(Path, ROOT, wcslen(ROOT)) && wcsncmp(Path, CLASS L"/", wcslen(CLASS L"/")) &&
        wcscmp(Path, L"/sys/dev/char/226:0") && wcscmp(Path, DATABASE) &&
        wcscmp(Path, L"/dev/dri") && wcscmp(Path, LX_DRM_CARD))
        return -1;
    if (LxDrmProbe())
        return -1;
    for (i = 0; i < RTL_NUMBER_OF(Entries); ++i)
    {
        if (Link && !Entries[i].Target)
            continue;
        _snwprintf(Name, RTL_NUMBER_OF(Name), Entries[i].Path, OutputName());
        if (!wcscmp(Name, Path))
            return i;
    }
    return -1;
}

LX_TYPE
LxDrmType(PCWSTR Path)
{
    LONG i = FindEntry(Path, FALSE);
    if (i < 0)
        return LxRegular;
    return Entries[i].Type == 2 ? LxDrmCard : Entries[i].Type == 8 ? LxVirtualFile : LxDirectory;
}

BOOLEAN
LxDrmLink(PCWSTR Path, PWSTR Target, BOOLEAN Absolute)
{
    LONG i = FindEntry(Path, TRUE);
    if (i < 0)
        return FALSE;
    if (Target)
        _snwprintf(Target, 96, Absolute ? Entries[i].Target : Entries[i].Relative, OutputName());
    return TRUE;
}

NTSTATUS
LxDrmEntry(PCWSTR Path, PULONG Position, PWSTR Name, PULONG Type)
{
    WCHAR Entry[96];
    ULONG i, Length = wcslen(Path);
    if (wcscmp(Path, L"/sys/bus") && wcscmp(Path, BUS) && wcscmp(Path, BUS L"/devices") &&
        wcscmp(Path, L"/dev") && wcscmp(Path, L"/dev/dri") && wcscmp(Path, CLASS) &&
        wcscmp(Path, L"/sys/devices") && wcsncmp(Path, ROOT, wcslen(ROOT)) &&
        wcscmp(Path, L"/sys/dev/char") && wcscmp(Path, L"/run/udev/data"))
        return STATUS_NO_MORE_FILES;
    if (LxDrmProbe())
        return STATUS_NO_MORE_FILES;
    for (i = 0; i < RTL_NUMBER_OF(Entries); ++i)
    {
        _snwprintf(Entry, RTL_NUMBER_OF(Entry), Entries[i].Path, OutputName());
        if (wcsncmp(Entry, Path, Length) || Entry[Length] != '/' || wcschr(Entry + Length + 1, '/'))
            continue;
        if (!(*Position)--)
        {
            wcscpy(Name, Entry + Length + 1);
            *Type = Entries[i].Type;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_NO_MORE_FILES;
}

LONG
LxDrmText(PCWSTR Path, PCHAR Text, ULONG Size)
{
    PCWSTR Leaf = wcsrchr(Path, '/') + 1;
    ULONG Used = 0, i;

    if (!wcscmp(Path, ROOT L"/uevent"))
        return _snprintf(Text, Size, "DRIVER=ntdrm\nMODALIAS=platform:ntdrm\n");
    if (!wcscmp(Path, ROOT L"/modalias"))
        return _snprintf(Text, Size, "platform:ntdrm\n");
    if (!wcscmp(Path, DATABASE))
        return _snprintf(Text, Size, "I:1\nE:ID_SEAT=seat0\nE:DEVNAME=/dev/dri/card0\nE:SUBSYSTEM=drm\n"
                         "E:TAGS=:seat:master-of-seat:\nG:seat\nG:master-of-seat\nQ:seat\nQ:master-of-seat\nV:1\n");
    if (!wcscmp(Path, CARD L"/uevent"))
        return _snprintf(Text, Size, "MAJOR=226\nMINOR=0\nDEVNAME=dri/card0\nDEVTYPE=drm_minor\n");
    if (!wcscmp(Leaf, L"dev"))
        return _snprintf(Text, Size, "226:0\n");
    if (!wcscmp(Leaf, L"status"))
        return _snprintf(Text, Size, "connected\n");
    if (!wcscmp(Leaf, L"enabled"))
        return _snprintf(Text, Size, LxDrm->Dpms ? "disabled\n" : "enabled\n");
    if (!wcscmp(Leaf, L"connector_id"))
        return _snprintf(Text, Size, "%u\n", LX_DRM_CONNECTOR);
    if (!wcscmp(Leaf, L"uevent"))
        return _snprintf(Text, Size, "DEVTYPE=drm_connector\n");
    if (wcscmp(Leaf, L"modes"))
        return -2;
    LxIpcLock();
    for (i = 0; i < LxDrm->Display.ModeCount && Size - Used >= 16; ++i)
        Used += _snprintf(Text + Used, Size - Used, "%lux%lu\n", LxDrm->Modes[i].Width, LxDrm->Modes[i].Height);
    LxIpcUnlock();
    return Used;
}
