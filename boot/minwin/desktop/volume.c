/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "accounts.h"
#include "volume.h"
#include <ndk/iofuncs.h>
#include <winioctl.h>
#include <vfdtypes.h>
#include <vfdio.h>

DWORD FormatBufferFat(PUCHAR Buffer, ULONG Sectors);

/* Both ISO paths use CDFS. Mount only a newly allocated, empty VFD image. */
WCHAR
ScratchDrive(VOID)
{
    static WCHAR Mounted;
    UNICODE_STRING Service = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\VirtualFD");
    VFD_IMAGE_INFO Image = {VFD_DISKTYPE_RAM, VFD_MEDIA_F3_2P8, 0, VFD_FILETYPE_RAW, 5760 * 512};
    BOOLEAN Old;
    HANDLE Device;
    PBYTE Buffer;
    DWORD Used, Bytes;
    CHAR Letter, Current;
    VFD_IMAGE_INFO Existing;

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
    /* Reuse only a RAM image with the expected geometry and no backing file. */
    if (DeviceIoControl(Device, IOCTL_VFD_QUERY_LINK, NULL, 0, &Current, sizeof(Current), &Bytes, NULL) &&
        Bytes == sizeof(Current) && Current >= 'D' && Current <= 'Z' &&
        DeviceIoControl(Device, IOCTL_VFD_QUERY_IMAGE, NULL, 0, &Existing, sizeof(Existing), &Bytes, NULL) &&
        Bytes >= sizeof(Existing) && Existing.DiskType == Image.DiskType &&
        Existing.MediaType == Image.MediaType && Existing.ImageSize == Image.ImageSize && !Existing.NameLength)
    {
        CloseHandle(Device);
        Mounted = Current;
        return Mounted;
    }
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

/* The configuration manager records this boot's choice in the volatile
 * HARDWARE hive. Never reuse a drive letter left in a saved profile. */
static BOOL
WritableDrive(WCHAR Letter)
{
    WCHAR Path[] = L"?:\\";
    UINT Type;
    HANDLE Directory;

    Path[0] = Letter;
    Type = GetDriveTypeW(Path);
    if (Type != DRIVE_FIXED && Type != DRIVE_REMOVABLE)
        return FALSE;
    Directory = CreateFileW(Path, FILE_ADD_SUBDIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (Directory == INVALID_HANDLE_VALUE)
        return FALSE;
    CloseHandle(Directory);
    return TRUE;
}

WCHAR
FindPersistentRoot(VOID)
{
    WCHAR System[MAX_PATH], Root[4];
    DWORD Size = sizeof(Root), Type, Drives, Mode;
    WCHAR Letter = 0;
    HKEY Key;

    Mode = SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    if (GetWindowsDirectoryW(System, ARRAYSIZE(System)) && WritableDrive(System[0]))
        Letter = System[0];
    else if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE", 0, KEY_QUERY_VALUE, &Key))
    {
        Drives = GetLogicalDrives();
        if (!RegQueryValueExW(Key, L"PersistRoot", NULL, &Type, (PBYTE)Root, &Size) &&
            Type == REG_SZ && Size == sizeof(Root) && Root[0] >= L'A' && Root[0] <= L'Z' &&
            Root[1] == L':' && Root[2] == L'\\' && !Root[3] &&
            (Drives & (1UL << (Root[0] - L'A'))) && WritableDrive(Root[0]))
            Letter = Root[0];
        RegCloseKey(Key);
    }
    SetErrorMode(Mode);
    return Letter;
}
