/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Local user profiles on installed systems and live media
 */
#include "accounts.h"
#include <ndk/iofuncs.h>
#include <winioctl.h>
#include <vfdtypes.h>
#include <vfdio.h>

DWORD FormatBufferFat(PUCHAR Buffer, ULONG Sectors);

/* Both ISO paths use CDFS. Mount only a newly allocated, empty VFD image. */
static WCHAR
ScratchDrive(VOID)
{
    static WCHAR Mounted;
    UNICODE_STRING Service = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\VirtualFD");
    VFD_IMAGE_INFO Image = {VFD_DISKTYPE_RAM, VFD_MEDIA_F3_2P8, 0, VFD_FILETYPE_RAW, 5760 * 512};
    BOOLEAN Old;
    HANDLE Device;
    PBYTE Buffer;
    DWORD Used, Bytes;
    CHAR Letter;

    if (Mounted)
        return Mounted;
    Used = GetLogicalDrives();
    for (Letter = 'Z'; Letter >= 'D' && (Used & (1UL << (Letter - 'A'))); --Letter)
        ;
    if (Letter < 'D' || !NT_SUCCESS(RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, TRUE, FALSE, &Old)))
        return 0;
    NtLoadDriver(&Service);
    RtlAdjustPrivilege(SE_LOAD_DRIVER_PRIVILEGE, Old, FALSE, &Old);
    Device = CreateFileW(L"\\\\.\\VirtualFD0", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
    if (Device == INVALID_HANDLE_VALUE)
        return 0;
    Buffer = VirtualAlloc(NULL, Image.ImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (Buffer && !FormatBufferFat(Buffer, 5760) &&
        DeviceIoControl(Device, IOCTL_VFD_OPEN_IMAGE, &Image, sizeof(Image), NULL, 0, &Bytes, NULL) &&
        WriteFile(Device, Buffer, Image.ImageSize, &Bytes, NULL) && Bytes == Image.ImageSize &&
        DeviceIoControl(Device, IOCTL_VFD_SET_LINK, &Letter, 1, NULL, 0, &Bytes, NULL))
        Mounted = Letter;
    if (Buffer)
        VirtualFree(Buffer, 0, MEM_RELEASE);
    CloseHandle(Device);
    return Mounted;
}

static BOOL
SetVariable(SESSION *Session, PCWSTR Name, PCWSTR Value)
{
    UNICODE_STRING Variable, Data;
    RtlInitUnicodeString(&Variable, Name);
    RtlInitUnicodeString(&Data, Value);
    return NT_SUCCESS(RtlSetEnvironmentVariable(&Session->Environment, &Variable, &Data));
}

static BOOL
BuildEnvironment(SESSION *Session)
{
    WCHAR Drive[] = L"C:", Roaming[MAX_PATH], Local[MAX_PATH], Temp[MAX_PATH];
    Drive[0] = Session->Profile[0];
    _swprintf(Roaming, L"%s\\AppData\\Roaming", Session->Profile);
    _swprintf(Local, L"%s\\AppData\\Local", Session->Profile);
    _swprintf(Temp, L"%s\\Temp", Local);
    return NT_SUCCESS(RtlCreateEnvironment(TRUE, &Session->Environment)) &&
           SetVariable(Session, L"USERNAME", Session->Account.Name) &&
           SetVariable(Session, L"USERDOMAIN", L"MINWIN") &&
           SetVariable(Session, L"USERPROFILE", Session->Profile) &&
           SetVariable(Session, L"HOMEDRIVE", Drive) && SetVariable(Session, L"HOMEPATH", Session->Profile + 2) &&
           SetVariable(Session, L"APPDATA", Roaming) && SetVariable(Session, L"LOCALAPPDATA", Local) &&
           SetVariable(Session, L"TEMP", Temp) && SetVariable(Session, L"TMP", Temp);
}

static VOID
CopyLinks(WCHAR Drive, PCWSTR Folder, PCWSTR Target)
{
    WIN32_FIND_DATAW Data;
    WCHAR Path[MAX_PATH], Dest[MAX_PATH];
    HANDLE Search;
    _swprintf(Path, L"%c:\\Users\\Default\\%s\\*.lnk", Drive, Folder);
    Search = FindFirstFileW(Path, &Data);
    if (Search == INVALID_HANDLE_VALUE)
        return;
    do
    {
        if (wcslen(Data.cFileName) > 64 || (Data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            continue;
        _swprintf(Path, L"%c:\\Users\\Default\\%s\\%s", Drive, Folder, Data.cFileName);
        _swprintf(Dest, L"%s\\%s", Target, Data.cFileName);
        if (CopyFileW(Path, Dest, TRUE))
            SetFileAttributesW(Dest, FILE_ATTRIBUTE_NORMAL);
    } while (FindNextFileW(Search, &Data));
    FindClose(Search);
}

static BOOL
CreateFolders(SESSION *Session, PCWSTR Root, WCHAR System)
{
    static PCWSTR const Folders[] = {L"Desktop", L"Start Menu", L"Start Menu\\Programs",
        L"Start Menu\\Programs\\Startup", L"Documents", L"AppData", L"AppData\\Local",
        L"AppData\\Local\\Temp", L"AppData\\Roaming"};
    SECURITY Security;
    WCHAR Path[MAX_PATH];
    DWORD i;

    if (!SecurityFor(&Security, Session->Sid, GENERIC_ALL, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE))
        return FALSE;
    CreateDirectoryW(Root, NULL);
    _swprintf(Session->Profile, L"%s\\%s", Root, Session->Account.Name);
    if (!CreateDirectoryW(Session->Profile, &Security.Attributes))
    {
        if (GetLastError() != ERROR_ALREADY_EXISTS)
            return FALSE;
        _swprintf(Session->Profile, L"%s\\%s.%lu", Root, Session->Account.Name, Session->Account.Rid);
        if (!CreateDirectoryW(Session->Profile, &Security.Attributes))
            return FALSE;
    }
    for (i = 0; i < ARRAYSIZE(Folders); ++i)
    {
        _swprintf(Path, L"%s\\%s", Session->Profile, Folders[i]);
        if (CreateDirectoryW(Path, &Security.Attributes))
        {
            if (i < 3)
                CopyLinks(System, Folders[i], Path);
        }
        else if (GetLastError() != ERROR_ALREADY_EXISTS)
            return FALSE;
    }
    return TRUE;
}

static BOOL
SetString(HKEY Key, PCWSTR Name, PCWSTR Value)
{
    return !RegSetValueExW(Key, Name, 0, REG_SZ, (PBYTE)Value, (wcslen(Value) + 1) * sizeof(WCHAR));
}

static DWORD
ProtectHive(HKEY Key, PSECURITY_DESCRIPTOR Descriptor)
{
    WCHAR Name[256];
    HKEY Child;
    DWORD i, Error;

    Error = RegSetKeySecurity(Key, DACL_SECURITY_INFORMATION, Descriptor);
    if (Error)
        return Error;
    for (i = 0; ; ++i)
    {
        Error = RegEnumKeyW(Key, i, Name, ARRAYSIZE(Name));
        if (Error == ERROR_NO_MORE_ITEMS)
            return ERROR_SUCCESS;
        if (Error)
            return Error;
        Error = RegOpenKeyExW(Key, Name, 0, WRITE_DAC | KEY_ENUMERATE_SUB_KEYS, &Child);
        if (Error)
            return Error;
        Error = ProtectHive(Child, Descriptor);
        RegCloseKey(Child);
        if (Error)
            return Error;
    }
}

/* HKU is the master hive. Only a hive mount may create a direct child. */
static BOOL
LoadProfile(SESSION *Session, WCHAR System)
{
    WCHAR Source[MAX_PATH], File[MAX_PATH];
    HKEY User;
    SECURITY Security;
    BOOLEAN Old;
    DWORD Error;
    BOOL New;
    if (!RegOpenKeyExW(HKEY_USERS, Session->SidString, 0, KEY_READ, &User))
    {
        RegCloseKey(User);
        return TRUE;
    }
    _swprintf(Source, L"%c:\\Users\\Default\\NTUSER.DAT", System);
    _swprintf(File, L"%s\\NTUSER.DAT", Session->Profile);
    New = CopyFileW(Source, File, TRUE);
    if (!New && GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS)
    {
        DbgPrint("mwdesk: copying user hive failed %lu\n", GetLastError());
        return FALSE;
    }
    if (New)
        SetFileAttributesW(File, FILE_ATTRIBUTE_NORMAL);
    if (!SecurityFor(&Security, Session->Sid, KEY_ALL_ACCESS, CONTAINER_INHERIT_ACE) ||
        !NT_SUCCESS(RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, TRUE, FALSE, &Old)))
        return FALSE;
    Error = RegLoadKeyW(HKEY_USERS, Session->SidString, File);
    RtlAdjustPrivilege(SE_RESTORE_PRIVILEGE, Old, FALSE, &Old);
    if (!Error && New)
    {
        Error = RegOpenKeyExW(HKEY_USERS, Session->SidString, 0, KEY_ALL_ACCESS, &User);
        if (!Error)
        {
            Error = ProtectHive(User, &Security.Descriptor);
            RegCloseKey(User);
        }
    }
    if (Error)
    {
        DbgPrint("mwdesk: loading user hive failed %lu\n", Error);
        SetLastError(Error);
    }
    return !Error;
}

BOOL
PrepareProfile(SESSION *Session)
{
    HKEY Key;
    WCHAR System[MAX_PATH], Root[MAX_PATH], Path[MAX_PATH];
    DWORD Size;
    BOOL Result, Existing;
    WCHAR Scratch;

    if (!GetWindowsDirectoryW(System, ARRAYSIZE(System)))
        return FALSE;
    _swprintf(Path, MW_PROFILES L"\\%s", Session->SidString);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, Path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &Key, NULL))
        return FALSE;
    Size = sizeof(Session->Profile);
    Existing = !RegQueryValueExW(Key, L"ProfileImagePath", NULL, NULL, (PBYTE)Session->Profile, &Size) &&
               Size >= 3 * sizeof(WCHAR) && Size < 150 * sizeof(WCHAR) &&
               !Session->Profile[Size / sizeof(WCHAR) - 1] &&
               GetFileAttributesW(Session->Profile) != INVALID_FILE_ATTRIBUTES;
    if (!Existing)
    {
        _swprintf(Root, L"%c:\\Users", System[0]);
        Result = CreateFolders(Session, Root, System[0]);
        if (!Result)
        {
            Size = GetTempPathW(100, Root);
            if (Size && Size < 100)
            {
                wcscat(Root, L"Profiles");
                Result = CreateFolders(Session, Root, System[0]);
            }
        }
        if (!Result && (Scratch = ScratchDrive()))
        {
            _swprintf(Root, L"%c:\\Users", Scratch);
            Result = CreateFolders(Session, Root, System[0]);
        }
        if (!Result)
        {
            RegCloseKey(Key);
            DbgPrint("mwdesk: failed to create user profile, error %lu\n", GetLastError());
            return FALSE;
        }
    }
    Result = SetString(Key, L"ProfileImagePath", Session->Profile) &&
             SetString(Key, L"MinWinUserName", Session->Account.Name);
    RegCloseKey(Key);
    return Result && LoadProfile(Session, System[0]) && BuildEnvironment(Session);
}
