/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Volume and directory operations
 */

#pragma once

#include <ntifs.h>

#define EXFAT_EOC 0xffffffffUL
#define EXFAT_MAX_DIRECTORY (256UL << 20)
#define EXFAT_MAX_SECTOR 4096
#define EXFAT_TRY(Call) do { NTSTATUS Result_ = (Call); if (!NT_SUCCESS(Result_)) return Result_; } while (0)

typedef struct _EXFAT_STREAM
{
    ULONGLONG Length;
    ULONGLONG Valid;
    ULONG First;
    ULONG Current;
    ULONG Index;
    BOOLEAN Contiguous;
} EXFAT_STREAM;

typedef struct _EXFAT_NODE
{
    struct _EXFAT_NODE *Parent;
    EXFAT_STREAM Stream;
    ULONG Entry;
    USHORT Attributes;
    UCHAR Times[17];
    UCHAR NameLength;
    WCHAR Name[255];
} EXFAT_NODE;

typedef struct _EXFAT_CACHE
{
    ULONGLONG Offset;
    UCHAR Bytes[EXFAT_MAX_SECTOR];
} EXFAT_CACHE;

typedef struct _EXFAT_VOLUME
{
    ULONG SectorSize;
    ULONG ClusterSize;
    ULONG ClusterShift;
    ULONG Clusters;
    ULONG Serial;
    ULONG Hint;
    ULONG Free;
    ULONGLONG Fat;
    ULONGLONG Heap;
    ULONGLONG Size;
    BOOLEAN ReadOnly;
    BOOLEAN Dirty;
    BOOLEAN WasDirty;
    UCHAR LabelLength;
    WCHAR Label[11];
    EXFAT_STREAM Bitmap;
    EXFAT_NODE Root;
    EXFAT_CACHE FatCache;
    EXFAT_CACHE BitmapCache;
    EXFAT_CACHE DirectoryCache;
    UCHAR Sector[EXFAT_MAX_SECTOR];
    UCHAR Set[256 * 32];
    UCHAR Previous[256 * 32];
    WCHAR Upcase[65536];
} EXFAT_VOLUME;

static __inline USHORT
ExfatGet16(const UCHAR *P)
{
    return P[0] | (P[1] << 8);
}

static __inline ULONG
ExfatGet32(const UCHAR *P)
{
    return ExfatGet16(P) | ((ULONG)ExfatGet16(P + 2) << 16);
}

static __inline ULONGLONG
ExfatGet64(const UCHAR *P)
{
    return ExfatGet32(P) | ((ULONGLONG)ExfatGet32(P + 4) << 32);
}

static __inline VOID
ExfatPut16(UCHAR *P, USHORT Value)
{
    P[0] = (UCHAR)Value;
    P[1] = (UCHAR)(Value >> 8);
}

static __inline VOID
ExfatPut32(UCHAR *P, ULONG Value)
{
    ExfatPut16(P, (USHORT)Value);
    ExfatPut16(P + 2, (USHORT)(Value >> 16));
}

static __inline VOID
ExfatPut64(UCHAR *P, ULONGLONG Value)
{
    ExfatPut32(P, (ULONG)Value);
    ExfatPut32(P + 4, (ULONG)(Value >> 32));
}

static __inline BOOLEAN
ExfatClusterValid(EXFAT_VOLUME *V, ULONG Cluster)
{
    return Cluster - 2 < V->Clusters;
}

static __inline ULONGLONG
ExfatAllocated(EXFAT_VOLUME *V, ULONGLONG Length)
{
    return (Length + V->ClusterSize - 1) & ~((ULONGLONG)V->ClusterSize - 1);
}

NTSTATUS
ExfatTransfer(
    EXFAT_VOLUME *V,
    BOOLEAN Write,
    ULONGLONG Offset,
    ULONG Length,
    PVOID Buffer);

NTSTATUS
ExfatSync(
    EXFAT_VOLUME *V);

VOID
ExfatNow(
    UCHAR *Time,
    UCHAR *Ticks,
    UCHAR *Zone);

NTSTATUS
ExfatMount(
    EXFAT_VOLUME *V,
    ULONG SectorSize);

NTSTATUS
ExfatFlush(
    EXFAT_VOLUME *V);

NTSTATUS
ExfatMarkDirty(
    EXFAT_VOLUME *V);

NTSTATUS
ExfatFreeCount(
    EXFAT_VOLUME *V,
    ULONG *Free);

NTSTATUS
ExfatEntry(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Dir,
    ULONG Index,
    UCHAR *Entry);

NTSTATUS
ExfatWriteSet(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Dir,
    ULONG Index,
    ULONG Count);

NTSTATUS
ExfatFreeStream(
    EXFAT_VOLUME *V,
    EXFAT_STREAM *Stream);

NTSTATUS
ExfatResize(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node,
    ULONGLONG Length);

NTSTATUS
ExfatRead(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node,
    ULONGLONG Offset,
    UCHAR *Data,
    ULONG Length,
    ULONG *Done);

NTSTATUS
ExfatWrite(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node,
    ULONGLONG Offset,
    const VOID *Data,
    ULONG Length,
    ULONG *Done);

NTSTATUS
ExfatNext(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Dir,
    ULONG *Index,
    EXFAT_NODE *Node);

NTSTATUS
ExfatLookup(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Dir,
    const WCHAR *Name,
    ULONG Length,
    EXFAT_NODE *Node);

NTSTATUS
ExfatCreate(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Dir,
    const WCHAR *Name,
    ULONG Length,
    USHORT Attributes,
    EXFAT_NODE *Node);

NTSTATUS
ExfatUpdate(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node);

NTSTATUS
ExfatCanDelete(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node);

NTSTATUS
ExfatDelete(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node);

NTSTATUS
ExfatRename(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node,
    EXFAT_NODE *Dir,
    const WCHAR *Name,
    ULONG Length,
    BOOLEAN Replace);
