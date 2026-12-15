/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Boot region, cluster chains and stream I/O
 */

#include "exfat.h"

static NTSTATUS
ExfatCache(EXFAT_VOLUME *V, EXFAT_CACHE *Cache, ULONGLONG Offset)
{
    Offset &= ~((ULONGLONG)V->SectorSize - 1);
    if (Cache->Offset != Offset)
    {
        Cache->Offset = 0;
        EXFAT_TRY(ExfatTransfer(V, FALSE, Offset, V->SectorSize, Cache->Bytes));
        Cache->Offset = Offset;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatStore(EXFAT_VOLUME *V, EXFAT_CACHE *Cache)
{
    NTSTATUS Status = ExfatTransfer(V, TRUE, Cache->Offset, V->SectorSize, Cache->Bytes);
    if (!NT_SUCCESS(Status))
        Cache->Offset = 0;
    return Status;
}

static NTSTATUS
ExfatFat(EXFAT_VOLUME *V, ULONG Cluster, ULONG *Value, BOOLEAN Write)
{
    ULONGLONG Offset = V->Fat + 4ULL * Cluster;
    UCHAR *P;

    EXFAT_TRY(ExfatCache(V, &V->FatCache, Offset));
    P = V->FatCache.Bytes + (ULONG)(Offset - V->FatCache.Offset);
    if (Write)
    {
        ExfatPut32(P, *Value);
        return ExfatStore(V, &V->FatCache);
    }
    *Value = ExfatGet32(P);
    if (*Value != EXFAT_EOC && !ExfatClusterValid(V, *Value))
        return STATUS_FILE_CORRUPT_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatCluster(EXFAT_VOLUME *V, EXFAT_STREAM *Stream, ULONG Index, ULONG *Cluster)
{
    ULONG Next;

    if (Index >= V->Clusters || !ExfatClusterValid(V, Stream->First))
        return STATUS_FILE_CORRUPT_ERROR;
    if (Stream->Contiguous)
    {
        if (Index > V->Clusters + 1 - Stream->First)
            return STATUS_FILE_CORRUPT_ERROR;
        *Cluster = Stream->First + Index;
        return STATUS_SUCCESS;
    }

    if (!Stream->Current || Index < Stream->Index)
    {
        Stream->Current = Stream->First;
        Stream->Index = 0;
    }
    while (Index > Stream->Index)
    {
        EXFAT_TRY(ExfatFat(V, Stream->Current, &Next, FALSE));
        if (Next == EXFAT_EOC || Next == Stream->Current || Next == Stream->First)
            return STATUS_FILE_CORRUPT_ERROR;
        Stream->Current = Next;
        Stream->Index++;
    }
    *Cluster = Stream->Current;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatMap(EXFAT_VOLUME *V, EXFAT_STREAM *Stream, ULONGLONG Position, ULONGLONG *Offset)
{
    ULONG Cluster;

    EXFAT_TRY(ExfatCluster(V, Stream, (ULONG)(Position >> V->ClusterShift), &Cluster));
    *Offset = V->Heap + ((ULONGLONG)(Cluster - 2) << V->ClusterShift) + (Position & (V->ClusterSize - 1));
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatEntry(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Index, UCHAR *Entry)
{
    ULONGLONG Offset;
    UCHAR *P;

    if (32ULL * Index >= Dir->Stream.Length)
        return STATUS_NO_MORE_FILES;
    EXFAT_TRY(ExfatMap(V, &Dir->Stream, 32ULL * Index, &Offset));
    EXFAT_TRY(ExfatCache(V, &V->DirectoryCache, Offset));
    P = V->DirectoryCache.Bytes + (ULONG)(Offset - V->DirectoryCache.Offset);
    RtlCopyMemory(Entry, P, 32);
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatStoreSet(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Index, ULONG Count, UCHAR *Set)
{
    EXFAT_CACHE *Cache = &V->DirectoryCache;
    ULONGLONG Offset;
    ULONG Entries, End;

    /* Write each sector once and publish the primary entry last. */
    while (Count)
    {
        EXFAT_TRY(ExfatMap(V, &Dir->Stream, 32ULL * (Index + Count - 1), &Offset));
        EXFAT_TRY(ExfatCache(V, Cache, Offset));
        End = (ULONG)(Offset - Cache->Offset) + 32;
        Entries = End / 32;
        if (Entries > Count)
            Entries = Count;
        Count -= Entries;
        RtlCopyMemory(Cache->Bytes + End - Entries * 32, Set + Count * 32, Entries * 32);
        EXFAT_TRY(ExfatStore(V, Cache));
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatWriteSet(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Index, ULONG Count)
{
    NTSTATUS Status;
    ULONG i;

    for (i = 0; i < Count; i++)
        EXFAT_TRY(ExfatEntry(V, Dir, Index + i, V->Previous + 32 * i));
    Status = ExfatStoreSet(V, Dir, Index, Count, V->Set);
    if (!NT_SUCCESS(Status) && !NT_SUCCESS(ExfatStoreSet(V, Dir, Index, Count, V->Previous)))
    {
        V->WasDirty = TRUE;
        V->ReadOnly = TRUE;
    }
    return Status;
}

static NTSTATUS
ExfatBit(EXFAT_VOLUME *V, ULONG Cluster, UCHAR **Byte, UCHAR *Mask)
{
    ULONGLONG Offset;

    EXFAT_TRY(ExfatMap(V, &V->Bitmap, (Cluster - 2) >> 3, &Offset));
    EXFAT_TRY(ExfatCache(V, &V->BitmapCache, Offset));
    *Byte = V->BitmapCache.Bytes + (ULONG)(Offset - V->BitmapCache.Offset);
    *Mask = 1 << ((Cluster - 2) & 7);
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatFreeCount(EXFAT_VOLUME *V, ULONG *Free)
{
    ULONG Count = 0, i;
    UCHAR *Byte, Mask;

    if (V->Free == EXFAT_EOC)
    {
        for (i = 0; i < V->Clusters;)
        {
            EXFAT_TRY(ExfatBit(V, i + 2, &Byte, &Mask));
            do
            {
                Count += !(*Byte & Mask);
                i++;
                Mask <<= 1;
            } while (Mask && i < V->Clusters);
        }
        V->Free = Count;
    }
    *Free = V->Free;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatAllocate(EXFAT_VOLUME *V, ULONG Preferred, ULONG *Cluster)
{
    ULONG i, Current = V->Hint;
    UCHAR *Byte, Mask;

    if (!V->Free)
        return STATUS_DISK_FULL;
    if (ExfatClusterValid(V, Preferred))
    {
        EXFAT_TRY(ExfatBit(V, Preferred, &Byte, &Mask));
        if (!(*Byte & Mask))
            Current = Preferred;
    }
    for (i = 0; i < V->Clusters; i++)
    {
        EXFAT_TRY(ExfatBit(V, Current, &Byte, &Mask));
        if (!(*Byte & Mask))
        {
            *Byte |= Mask;
            EXFAT_TRY(ExfatStore(V, &V->BitmapCache));
            if (V->Free != EXFAT_EOC)
                V->Free--;
            *Cluster = Current;
            V->Hint = Current == V->Clusters + 1 ? 2 : Current + 1;
            return STATUS_SUCCESS;
        }
        if (++Current > V->Clusters + 1)
            Current = 2;
    }
    V->Free = 0;
    return STATUS_DISK_FULL;
}

static NTSTATUS
ExfatRelease(EXFAT_VOLUME *V, ULONG First, ULONG Count, BOOLEAN Contiguous)
{
    ULONG Next;
    UCHAR Mask, *Byte;

    while (Count--)
    {
        if (!ExfatClusterValid(V, First))
            return STATUS_FILE_CORRUPT_ERROR;
        Next = First + 1;
        if (Count && !Contiguous)
            EXFAT_TRY(ExfatFat(V, First, &Next, FALSE));
        EXFAT_TRY(ExfatBit(V, First, &Byte, &Mask));
        if (!(*Byte & Mask))
            return STATUS_FILE_CORRUPT_ERROR;
        *Byte &= ~Mask;
        EXFAT_TRY(ExfatStore(V, &V->BitmapCache));
        if (V->Free != EXFAT_EOC)
            V->Free++;
        if (First < V->Hint)
            V->Hint = First;
        First = Next;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatStreamIo(EXFAT_VOLUME *V, EXFAT_STREAM *Stream, BOOLEAN Write, ULONGLONG Position, UCHAR *Data, ULONGLONG Length)
{
    ULONGLONG Offset;
    ULONG InSector, Chunk, Remaining;

    while (Length)
    {
        EXFAT_TRY(ExfatMap(V, Stream, Position, &Offset));
        Remaining = V->ClusterSize - (ULONG)(Position & (V->ClusterSize - 1));
        Chunk = Length < Remaining ? (ULONG)Length : Remaining;
        InSector = (ULONG)Offset & (V->SectorSize - 1);
        if (!InSector && Chunk >= V->SectorSize && Data)
        {
            Chunk &= ~(V->SectorSize - 1);
            EXFAT_TRY(ExfatTransfer(V, Write, Offset, Chunk, Data));
        }
        else
        {
            Offset -= InSector;
            if (Chunk > V->SectorSize - InSector)
                Chunk = V->SectorSize - InSector;
            if (Chunk != V->SectorSize || !Write)
                EXFAT_TRY(ExfatTransfer(V, FALSE, Offset, V->SectorSize, V->Sector));
            if (Write)
            {
                if (Data)
                    RtlCopyMemory(V->Sector + InSector, Data, Chunk);
                else
                    RtlZeroMemory(V->Sector + InSector, Chunk);
                EXFAT_TRY(ExfatTransfer(V, TRUE, Offset, V->SectorSize, V->Sector));
            }
            else
            {
                RtlCopyMemory(Data, V->Sector + InSector, Chunk);
            }
        }
        Position += Chunk;
        Length -= Chunk;
        if (Data)
            Data += Chunk;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatExtend(EXFAT_VOLUME *V, EXFAT_STREAM *Stream, ULONG Count, ULONG Target)
{
    ULONG Last = 0, Cluster, Next, i, End = EXFAT_EOC;
    NTSTATUS Status;

    if (Count >= Target)
        return STATUS_SUCCESS;
    if (Count)
        EXFAT_TRY(ExfatCluster(V, Stream, Count - 1, &Last));
    while (Count < Target)
    {
        EXFAT_TRY(ExfatAllocate(V, Last + 1, &Cluster));
        if (!Count)
        {
            Stream->First = Cluster;
            Stream->Contiguous = TRUE;
        }
        else if (!Stream->Contiguous || Cluster != Last + 1)
        {
            /* A contiguous extent acquires a FAT chain only when fragmented. */
            Status = ExfatFat(V, Cluster, &End, TRUE);
            if (Stream->Contiguous)
            {
                for (i = Stream->First; i < Last && NT_SUCCESS(Status); i++)
                {
                    Next = i + 1;
                    Status = ExfatFat(V, i, &Next, TRUE);
                }
            }
            if (NT_SUCCESS(Status))
                Status = ExfatFat(V, Last, &Cluster, TRUE);
            if (!NT_SUCCESS(Status))
            {
                ExfatRelease(V, Cluster, 1, TRUE);
                return Status;
            }
            Stream->Contiguous = FALSE;
        }
        Stream->Index = Count++;
        Stream->Current = Last = Cluster;
        Stream->Length = (ULONGLONG)Count << V->ClusterShift;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatTrim(EXFAT_VOLUME *V, EXFAT_STREAM *Stream, ULONG Count, ULONG Target)
{
    ULONG First, Last, End = EXFAT_EOC;

    if (Target >= Count)
        return STATUS_SUCCESS;
    EXFAT_TRY(ExfatCluster(V, Stream, Target, &First));
    if (Target && !Stream->Contiguous)
    {
        EXFAT_TRY(ExfatCluster(V, Stream, Target - 1, &Last));
        EXFAT_TRY(ExfatFat(V, Last, &End, TRUE));
    }
    return ExfatRelease(V, First, Count - Target, Stream->Contiguous);
}

static ULONG
ExfatCount(EXFAT_VOLUME *V, ULONGLONG Length)
{
    return (ULONG)(ExfatAllocated(V, Length) >> V->ClusterShift);
}

static NTSTATUS
ExfatChange(EXFAT_VOLUME *V, EXFAT_NODE *Node, ULONGLONG Length, ULONGLONG Offset, const VOID *Data, ULONG Bytes)
{
    EXFAT_STREAM Old = Node->Stream, *Stream = &Node->Stream;
    ULONG Count, Target;
    NTSTATUS Status;
    BOOLEAN Directory = !!(Node->Attributes & FILE_ATTRIBUTE_DIRECTORY);
    UCHAR Times[17];
    USHORT Attributes = Node->Attributes;

    if (Length > ((ULONGLONG)V->Clusters << V->ClusterShift))
        return STATUS_DISK_FULL;
    if (Directory && Length > EXFAT_MAX_DIRECTORY)
        return STATUS_CANNOT_MAKE;
    EXFAT_TRY(ExfatMarkDirty(V));
    Count = ExfatCount(V, Old.Length);
    Target = ExfatCount(V, Length);
    RtlCopyMemory(Times, Node->Times, sizeof(Times));
    Status = ExfatExtend(V, Stream, Count, Target);
    if (!NT_SUCCESS(Status))
        goto Rollback;

    if (Directory && Length > Old.Length)
    {
        V->DirectoryCache.Offset = 0;
        Status = ExfatStreamIo(V, Stream, TRUE, Old.Length, NULL, Length - Old.Length);
        Stream->Valid = Length;
    }
    else if (Bytes)
    {
        if (Offset > Old.Valid)
            Status = ExfatStreamIo(V, Stream, TRUE, Old.Valid, NULL, Offset - Old.Valid);
        if (NT_SUCCESS(Status))
            Status = ExfatStreamIo(V, Stream, TRUE, Offset, (UCHAR *)Data, Bytes);
        if (Offset + Bytes > Old.Valid)
            Stream->Valid = Offset + Bytes;
    }
    if (!NT_SUCCESS(Status))
        goto Rollback;

    Stream->Length = Length;
    if (Stream->Valid > Length)
        Stream->Valid = Length;
    if (!Length)
        RtlZeroMemory(Stream, sizeof(*Stream));
    else if (Target < Count)
        Stream->Current = 0;
    if (!Directory)
        Node->Attributes |= FILE_ATTRIBUTE_ARCHIVE;
    ExfatNow(Node->Times + 4, Node->Times + 13, Node->Times + 15);
    if (Node->Parent)
    {
        Status = ExfatUpdate(V, Node);
        if (!NT_SUCCESS(Status))
            goto Rollback;
    }
    return ExfatTrim(V, &Old, Count, Target);

Rollback:
    ExfatTrim(V, Stream, ExfatCount(V, Stream->Length), Count);
    *Stream = Old;
    Node->Attributes = Attributes;
    RtlCopyMemory(Node->Times, Times, sizeof(Times));
    return Status;
}

NTSTATUS
ExfatResize(EXFAT_VOLUME *V, EXFAT_NODE *Node, ULONGLONG Length)
{
    if (Length == Node->Stream.Length)
        return STATUS_SUCCESS;
    return ExfatChange(V, Node, Length, 0, NULL, 0);
}

NTSTATUS
ExfatWrite(EXFAT_VOLUME *V, EXFAT_NODE *Node, ULONGLONG Offset, const VOID *Data, ULONG Length, ULONG *Done)
{
    ULONGLONG Size = Offset + Length;

    *Done = 0;
    if (!Length)
        return STATUS_SUCCESS;
    if (Size < Offset)
        return STATUS_INVALID_PARAMETER;
    if (Size < Node->Stream.Length)
        Size = Node->Stream.Length;
    EXFAT_TRY(ExfatChange(V, Node, Size, Offset, Data, Length));
    *Done = Length;
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatRead(EXFAT_VOLUME *V, EXFAT_NODE *Node, ULONGLONG Offset, UCHAR *Data, ULONG Length, ULONG *Done)
{
    EXFAT_STREAM *Stream = &Node->Stream;
    ULONG Valid = 0;

    *Done = 0;
    if (!Length)
        return STATUS_SUCCESS;
    if (Offset >= Stream->Length)
        return STATUS_END_OF_FILE;
    if (Length > Stream->Length - Offset)
        Length = (ULONG)(Stream->Length - Offset);
    if (Offset < Stream->Valid)
    {
        Valid = Length;
        if (Valid > Stream->Valid - Offset)
            Valid = (ULONG)(Stream->Valid - Offset);
        EXFAT_TRY(ExfatStreamIo(V, Stream, FALSE, Offset, Data, Valid));
    }
    RtlZeroMemory(Data + Valid, Length - Valid);
    *Done = Length;
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatMarkDirty(EXFAT_VOLUME *V)
{
    if (V->ReadOnly)
        return STATUS_MEDIA_WRITE_PROTECTED;
    if (!V->Dirty)
    {
        EXFAT_TRY(ExfatTransfer(V, FALSE, 0, V->SectorSize, V->Sector));
        V->Sector[106] |= 2;
        EXFAT_TRY(ExfatTransfer(V, TRUE, 0, V->SectorSize, V->Sector));
        V->Dirty = TRUE;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatFlush(EXFAT_VOLUME *V)
{
    EXFAT_TRY(ExfatSync(V));
    if (!V->Dirty || V->WasDirty)
        return STATUS_SUCCESS;
    EXFAT_TRY(ExfatTransfer(V, FALSE, 0, V->SectorSize, V->Sector));
    V->Sector[106] &= ~2;
    V->Sector[112] = 0xff;
    if (V->Free != EXFAT_EOC)
        V->Sector[112] = (UCHAR)((V->Clusters - V->Free) * 100ULL / V->Clusters);
    EXFAT_TRY(ExfatTransfer(V, TRUE, 0, V->SectorSize, V->Sector));
    V->Dirty = FALSE;
    return ExfatSync(V);
}

static ULONG
ExfatChecksum(ULONG Value, UCHAR Byte)
{
    return ((Value >> 1) | (Value << 31)) + Byte;
}

static NTSTATUS
ExfatUpcase(EXFAT_VOLUME *V, EXFAT_STREAM *Table, ULONG Expected)
{
    ULONG Sum = 0, i, Index = 0, Offset, Bytes, Count;
    USHORT Value;
    BOOLEAN Skip = FALSE;

    if (!Table->Length || Table->Length > sizeof(V->Upcase) || (Table->Length & 1))
        return STATUS_DISK_CORRUPT_ERROR;

    for (Offset = 0; Offset < Table->Length; Offset += Bytes)
    {
        Bytes = (ULONG)Table->Length - Offset;
        if (Bytes > V->SectorSize)
            Bytes = V->SectorSize;
        EXFAT_TRY(ExfatStreamIo(V, Table, FALSE, Offset, V->Set, Bytes));
        for (i = 0; i < Bytes; i += 2)
        {
            Sum = ExfatChecksum(ExfatChecksum(Sum, V->Set[i]), V->Set[i + 1]);
            Value = ExfatGet16(V->Set + i);
            if (Index >= 65536)
                return STATUS_DISK_CORRUPT_ERROR;
            if (Skip)
            {
                if (!Value || Value > 65536 - Index)
                    return STATUS_DISK_CORRUPT_ERROR;
                for (Count = Value; Count; Count--, Index++)
                    V->Upcase[Index] = (WCHAR)Index;
                Skip = FALSE;
            }
            else if (Value == 0xffff && Index != 0xffff)
            {
                Skip = TRUE;
            }
            else
            {
                V->Upcase[Index++] = Value;
            }
        }
    }
    if (Index != 65536 || Sum != Expected)
        return STATUS_DISK_CORRUPT_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatBoot(EXFAT_VOLUME *V, ULONG SectorSize, ULONG Start, UCHAR *Active)
{
    UCHAR *P = V->Sector;
    ULONG i, j, Sum = 0, Fat, FatLength, Heap;
    ULONGLONG Sectors;
    static const UCHAR Signature[] = {0xeb, 0x76, 0x90, 'E', 'X', 'F', 'A', 'T', ' ', ' ', ' '};

    EXFAT_TRY(ExfatTransfer(V, FALSE, (ULONGLONG)Start * SectorSize, SectorSize, P));
    if (memcmp(P, Signature, sizeof(Signature)) || ExfatGet16(P + 510) != 0xaa55 || P[108] < 9 || P[108] > 12 ||
        P[109] + P[108] > 25 || P[105] != 1 || (P[110] != 1 && P[110] != 2))
        return STATUS_UNRECOGNIZED_VOLUME;
    for (i = 11; i < 64; i++)
        if (P[i])
            return STATUS_UNRECOGNIZED_VOLUME;

    V->SectorSize = 1UL << P[108];
    if (V->SectorSize < SectorSize || (Start && V->SectorSize != SectorSize))
        return STATUS_UNRECOGNIZED_VOLUME;
    if (V->SectorSize > SectorSize)
        return ExfatBoot(V, V->SectorSize, 0, Active);

    V->ClusterShift = P[108] + P[109];
    V->ClusterSize = 1UL << V->ClusterShift;
    Sectors = ExfatGet64(P + 72);
    Fat = ExfatGet32(P + 80);
    FatLength = ExfatGet32(P + 84);
    Heap = ExfatGet32(P + 88);
    V->Clusters = ExfatGet32(P + 92);
    V->Root.Stream.First = ExfatGet32(P + 96);
    V->Serial = ExfatGet32(P + 100);
    *Active = P[110] == 2 ? P[106] & 1 : 0;
    V->WasDirty = !!(P[106] & 2);
    V->ReadOnly = Start != 0 || P[110] == 2 || (P[106] & 4);
    if (Fat < 24 || Fat + (ULONGLONG)FatLength * P[110] > Heap ||
        (V->Clusters + 2ULL) * 4 > (ULONGLONG)FatLength * SectorSize || !V->Clusters || V->Clusters > 0xfffffff5 ||
        !ExfatClusterValid(V, V->Root.Stream.First) || Heap + ((ULONGLONG)V->Clusters << P[109]) > Sectors ||
        Sectors > (0x7fffffffffffffffULL >> P[108]))
        return STATUS_UNRECOGNIZED_VOLUME;

    V->Size = Sectors << P[108];
    V->Fat = (ULONGLONG)(Fat + *Active * FatLength) * SectorSize;
    V->Heap = (ULONGLONG)Heap * SectorSize;
    for (i = 0; i < 11; i++)
    {
        if (i)
            EXFAT_TRY(ExfatTransfer(V, FALSE, (ULONGLONG)(Start + i) * SectorSize, SectorSize, P));
        for (j = 0; j < SectorSize; j++)
            if (i || (j != 106 && j != 107 && j != 112))
                Sum = ExfatChecksum(Sum, P[j]);
    }
    EXFAT_TRY(ExfatTransfer(V, FALSE, (ULONGLONG)(Start + 11) * SectorSize, SectorSize, P));
    for (j = 0; j < SectorSize; j += 4)
        if (ExfatGet32(P + j) != Sum)
            return STATUS_UNRECOGNIZED_VOLUME;
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatMount(EXFAT_VOLUME *V, ULONG SectorSize)
{
    EXFAT_STREAM Table = {0}, *Root = &V->Root.Stream;
    UCHAR Entry[32], Active;
    ULONG Cluster, Checksum = 0, i, j;
    NTSTATUS Status;

    if (SectorSize < 512 || SectorSize > EXFAT_MAX_SECTOR || (SectorSize & (SectorSize - 1)))
        return STATUS_UNRECOGNIZED_VOLUME;
    Status = ExfatBoot(V, SectorSize, 0, &Active);
    if (Status == STATUS_UNRECOGNIZED_VOLUME)
        Status = ExfatBoot(V, SectorSize, 12, &Active);
    if (!NT_SUCCESS(Status))
        return Status;

    V->Hint = 2;
    V->Free = EXFAT_EOC;
    V->Root.Attributes = FILE_ATTRIBUTE_DIRECTORY;
    Cluster = Root->First;
    do
    {
        Root->Length += V->ClusterSize;
        if (Root->Length > EXFAT_MAX_DIRECTORY || Root->Length > ((ULONGLONG)V->Clusters << V->ClusterShift))
            return STATUS_DISK_CORRUPT_ERROR;
        EXFAT_TRY(ExfatFat(V, Cluster, &Cluster, FALSE));
    } while (Cluster != EXFAT_EOC);
    Root->Valid = Root->Length;

    for (i = 0; i < Root->Length / 32; i++)
    {
        EXFAT_TRY(ExfatEntry(V, &V->Root, i, Entry));
        if (!Entry[0])
            break;
        switch (Entry[0])
        {
            case 0x81:
                if ((Entry[1] & 1) == Active)
                {
                    if (V->Bitmap.First)
                        return STATUS_DISK_CORRUPT_ERROR;
                    V->Bitmap.First = ExfatGet32(Entry + 20);
                    V->Bitmap.Length = ExfatGet64(Entry + 24);
                }
                break;
            case 0x82:
                if (Table.First)
                    return STATUS_DISK_CORRUPT_ERROR;
                Table.First = ExfatGet32(Entry + 20);
                Table.Length = ExfatGet64(Entry + 24);
                Checksum = ExfatGet32(Entry + 4);
                break;
            case 0x83:
                if (Entry[1] > 11)
                    return STATUS_DISK_CORRUPT_ERROR;
                V->LabelLength = Entry[1];
                for (j = 0; j < V->LabelLength; j++)
                    V->Label[j] = ExfatGet16(Entry + 2 + j * 2);
                break;
            case 0x85:
                i += Entry[1];
                break;
            default:
                if ((Entry[0] & 0xe0) == 0x80)
                    V->ReadOnly = TRUE;
                break;
        }
    }
    if (V->Bitmap.Length < (V->Clusters + 7ULL) / 8 || !ExfatClusterValid(V, V->Bitmap.First) ||
        !ExfatClusterValid(V, Table.First))
        return STATUS_DISK_CORRUPT_ERROR;
    return ExfatUpcase(V, &Table, Checksum);
}

NTSTATUS
ExfatFreeStream(EXFAT_VOLUME *V, EXFAT_STREAM *Stream)
{
    return ExfatRelease(V, Stream->First, ExfatCount(V, Stream->Length), Stream->Contiguous);
}
