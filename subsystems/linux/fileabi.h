/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux file system ABI
 */

#pragma once

#define LX_STARTUP_VERSION 0x4c585001

#define LX_AT_FDCWD        (-100)
#define LX_AT_NOFOLLOW     0x100
#define LX_AT_REMOVEDIR    0x200
#define LX_AT_EMPTY_PATH   0x1000
#define LX_O_WRONLY        01
#define LX_O_RDWR          02
#define LX_O_ACCMODE       03
#define LX_O_CREAT         0100
#define LX_O_EXCL          0200
#define LX_O_TRUNC         01000
#define LX_O_APPEND        02000
#define LX_O_NONBLOCK      04000
#define LX_O_DSYNC         010000
#ifdef _M_ARM64
#define LX_O_DIRECTORY     040000
#define LX_O_NOFOLLOW      0100000
#define LX_O_LARGEFILE     0400000
#else
#define LX_O_LARGEFILE     0100000
#define LX_O_DIRECTORY     0200000
#define LX_O_NOFOLLOW      0400000
#endif
#define LX_O_CLOEXEC       02000000
#define LX_O_PATH          010000000
#define LX_O_TMPFILE       020000000

#define LX_S_IFIFO         0010000
#define LX_S_IFCHR         0020000
#define LX_S_IFDIR         0040000
#define LX_S_IFREG         0100000

#define LX_POLLIN          0x001
#define LX_POLLOUT         0x004
#define LX_POLLERR         0x008
#define LX_POLLHUP         0x010
#define LX_POLLNVAL        0x020
#define LX_POLLRDNORM      0x040
#define LX_POLLWRNORM      0x100

typedef struct
{
    LONG Fd;
    SHORT Events, Returned;
} LX_POLLFD;

typedef struct
{
    PVOID Base;
    SIZE_T Length;
} LX_IOVEC;

typedef struct
{
    ULONG Input, Output, Control, Local;
    UCHAR Line, Chars[19];
    ULONG InputSpeed, OutputSpeed;
} LX_TERMIOS;

#define LX_TCGETS2  0x802c542a
#define LX_TCSETS2  0x402c542b
#define LX_TCSETSW2 0x402c542c
#define LX_TCSETSF2 0x402c542d

LONG LxReadTermios(LX_TERMIOS *Settings, ULONG Code, PVOID Data);
LONG LxWriteTermios(LX_TERMIOS *Settings, ULONG Code, PVOID Data);

typedef struct
{
    USHORT Rows, Columns, Width, Height;
} LX_WINSIZE;

typedef struct
{
    LONGLONG Seconds;
    ULONG Nanoseconds, Reserved;
} LX_TIMESTAMP;

typedef struct
{
    ULONG Mask, BlockSize;
    ULONGLONG Attributes;
    ULONG Links, Uid, Gid;
    USHORT Mode, Reserved;
    ULONGLONG Inode, Size, Blocks, AttributesMask;
    LX_TIMESTAMP Access, Birth, Change, Write;
    ULONG RdevMajor, RdevMinor, Major, Minor;
    ULONGLONG MountId, Tail[13];
} LX_STATX;
C_ASSERT(sizeof(LX_STATX) == 256);

#ifdef _M_ARM64
typedef struct
{
    ULONGLONG Device, Inode;
    ULONG Mode, Links, Uid, Gid;
    ULONGLONG Rdev, Pad, Size;
    ULONG BlockSize, Pad2;
    ULONGLONG Blocks;
    LX_TIMESTAMP Access, Write, Change;
    ULONG Reserved[2];
} LX_STAT;
C_ASSERT(sizeof(LX_STAT) == 128);
#elif defined(_M_IA64)
typedef struct
{
    ULONGLONG Device, Inode, Links;
    ULONG Mode, Uid, Gid, Pad;
    ULONGLONG Rdev, Size;
    LX_TIMESTAMP Access, Write, Change;
    ULONGLONG BlockSize, Blocks, Reserved[3];
} LX_STAT;
C_ASSERT(sizeof(LX_STAT) == 144);
#elif defined(_WIN64)
typedef struct
{
    ULONGLONG Device, Inode, Links;
    ULONG Mode, Uid, Gid, Pad;
    ULONGLONG Rdev, Size, BlockSize, Blocks;
    LX_TIMESTAMP Access, Write, Change;
    ULONGLONG Reserved[3];
} LX_STAT;
C_ASSERT(sizeof(LX_STAT) == 144);
#else
#include <pshpack4.h>
typedef struct
{
    ULONGLONG Device;
    ULONG Pad, OldInode, Mode, Links, Uid, Gid;
    ULONGLONG Rdev;
    ULONG Pad2;
    LONGLONG Size;
    ULONG BlockSize;
    ULONGLONG Blocks;
    ULONG Access, AccessNs, Write, WriteNs, Change, ChangeNs;
    ULONGLONG Inode;
} LX_STAT;
C_ASSERT(sizeof(LX_STAT) == 96);

typedef struct
{
    ULONG Device, Inode;
    USHORT Mode, Links, Uid, Gid;
    ULONG Rdev, Size, BlockSize, Blocks;
    ULONG Access, AccessNs, Write, WriteNs, Change, ChangeNs;
    ULONG Reserved[2];
} LX_STAT32;
C_ASSERT(sizeof(LX_STAT32) == 64);
#include <poppack.h>
#endif

#include <pshpack4.h>
typedef struct
{
    ULONG_PTR Type, BlockSize;
    ULONGLONG Blocks, FreeBlocks, Available, Files, FreeFiles, Id;
    ULONG_PTR NameLength, FragmentSize, Flags, Spare[4];
} LX_STATFS;
#ifdef _WIN64
C_ASSERT(sizeof(LX_STATFS) == 120);
#else
C_ASSERT(sizeof(LX_STATFS) == 84);
typedef struct
{
    ULONG Type, BlockSize, Blocks, FreeBlocks, Available, Files, FreeFiles;
    ULONGLONG Id;
    ULONG NameLength, FragmentSize, Flags, Spare[4];
} LX_STATFS32;
C_ASSERT(sizeof(LX_STATFS32) == 64);
#endif
#include <poppack.h>
