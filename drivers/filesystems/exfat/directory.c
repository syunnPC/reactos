/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File entry sets and directory management
 */

#include "exfat.h"

static USHORT
ExfatAdd(USHORT Sum, UCHAR Byte)
{
    return (USHORT)(((Sum >> 1) | (Sum << 15)) + Byte);
}

static USHORT
ExfatSetChecksum(UCHAR *Set)
{
    ULONG i;
    USHORT Sum = 0;

    for (i = 0; i < (Set[1] + 1UL) * 32; i++)
        if (i != 2 && i != 3)
            Sum = ExfatAdd(Sum, Set[i]);
    return Sum;
}

static USHORT
ExfatHash(EXFAT_VOLUME *V, const WCHAR *Name, ULONG Length)
{
    ULONG i;
    USHORT Sum = 0, Value;

    for (i = 0; i < Length; i++)
    {
        Value = V->Upcase[Name[i]];
        Sum = ExfatAdd(ExfatAdd(Sum, (UCHAR)Value), (UCHAR)(Value >> 8));
    }
    return Sum;
}

static BOOLEAN
ExfatValidName(const WCHAR *Name, ULONG Length)
{
    ULONG i;

    if (!Length || Length > 255 || (Name[0] == '.' && (Length == 1 || (Length == 2 && Name[1] == '.'))))
        return FALSE;
    for (i = 0; i < Length; i++)
    {
        if (Name[i] < 32)
            return FALSE;
        switch (Name[i])
        {
            case '"':
            case '*':
            case '/':
            case ':':
            case '<':
            case '>':
            case '?':
            case '\\':
            case '|':
                return FALSE;
        }
    }
    return TRUE;
}

static NTSTATUS
ExfatLoadSet(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Index)
{
    UCHAR *Set = V->Set;
    ULONG i, Names;

    EXFAT_TRY(ExfatEntry(V, Dir, Index, Set));
    if (Set[0] != 0x85 || Set[1] < 2 || (Index + Set[1]) * 32ULL >= Dir->Stream.Length)
        return STATUS_FILE_CORRUPT_ERROR;
    for (i = 1; i <= Set[1]; i++)
        EXFAT_TRY(ExfatEntry(V, Dir, Index + i, Set + i * 32));
    if (ExfatGet16(Set + 2) != ExfatSetChecksum(Set) || Set[32] != 0xc0 || !(Set[33] & 1) || !Set[35])
        return STATUS_FILE_CORRUPT_ERROR;
    Names = (Set[35] + 14) / 15;
    if (Names + 1 > Set[1])
        return STATUS_FILE_CORRUPT_ERROR;
    for (i = 2; i <= Set[1]; i++)
    {
        if (i <= Names + 1)
        {
            if (Set[i * 32] != 0xc1)
                return STATUS_FILE_CORRUPT_ERROR;
        }
        else if ((Set[i * 32] & 0xe0) != 0xe0)
            return STATUS_NOT_SUPPORTED;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatNext(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG *Index, EXFAT_NODE *Node)
{
    UCHAR *Set = V->Set;
    EXFAT_STREAM *Stream = &Node->Stream;
    ULONG i;

    if (!(Dir->Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return STATUS_NOT_A_DIRECTORY;
    for (;; (*Index)++)
    {
        EXFAT_TRY(ExfatEntry(V, Dir, *Index, Set));
        if (!Set[0])
            return STATUS_NO_MORE_FILES;
        if (Set[0] == 0x85)
            break;
    }
    EXFAT_TRY(ExfatLoadSet(V, Dir, *Index));
    RtlZeroMemory(Node, sizeof(*Node));
    Node->Parent = Dir;
    Node->Entry = *Index;
    Node->Attributes = ExfatGet16(Set + 4);
    RtlCopyMemory(Node->Times, Set + 8, sizeof(Node->Times));
    Stream->First = ExfatGet32(Set + 52);
    Stream->Length = ExfatGet64(Set + 56);
    Stream->Valid = ExfatGet64(Set + 40);
    Stream->Contiguous = !!(Set[33] & 2);
    if (Stream->Valid > Stream->Length || Stream->Length > ((ULONGLONG)V->Clusters << V->ClusterShift) ||
        (Stream->Length && !ExfatClusterValid(V, Stream->First)) ||
        (!Stream->Length && (Stream->First || Stream->Contiguous)) ||
        (Stream->Contiguous && Stream->Length > ((ULONGLONG)(V->Clusters + 2 - Stream->First) << V->ClusterShift)))
        return STATUS_FILE_CORRUPT_ERROR;
    if ((Node->Attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        (!Stream->Length || Stream->Length != Stream->Valid || Stream->Length > EXFAT_MAX_DIRECTORY ||
         (Stream->Length & (V->ClusterSize - 1))))
        return STATUS_FILE_CORRUPT_ERROR;
    Node->NameLength = Set[35];
    for (i = 0; i < Node->NameLength; i++)
        Node->Name[i] = ExfatGet16(Set + 66 + 32 * (i / 15) + 2 * (i % 15));
    if (!ExfatValidName(Node->Name, Node->NameLength) ||
        ExfatGet16(Set + 36) != ExfatHash(V, Node->Name, Node->NameLength))
        return STATUS_FILE_CORRUPT_ERROR;
    *Index += Set[1] + 1;
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatLookup(EXFAT_VOLUME *V, EXFAT_NODE *Dir, const WCHAR *Name, ULONG Length, EXFAT_NODE *Node)
{
    ULONG Index = 0, i;
    NTSTATUS Status;

    if (!ExfatValidName(Name, Length))
        return STATUS_OBJECT_NAME_INVALID;
    while (NT_SUCCESS(Status = ExfatNext(V, Dir, &Index, Node)))
    {
        if (Node->NameLength != Length)
            continue;
        for (i = 0; i < Length; i++)
            if (V->Upcase[Name[i]] != V->Upcase[Node->Name[i]])
                break;
        if (i == Length)
            return STATUS_SUCCESS;
    }
    return Status == STATUS_NO_MORE_FILES ? STATUS_OBJECT_NAME_NOT_FOUND : Status;
}

static NTSTATUS
ExfatSlots(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Count, ULONG *Index)
{
    UCHAR Entry[32];
    ULONG i, Run = 0;

    for (i = 0; i < Dir->Stream.Length / 32; i++)
    {
        EXFAT_TRY(ExfatEntry(V, Dir, i, Entry));
        if (Entry[0] & 0x80)
            Run = 0;
        else if (++Run == Count)
        {
            *Index = i + 1 - Count;
            return STATUS_SUCCESS;
        }
    }
    *Index = i - Run;
    return ExfatResize(V, Dir, ExfatAllocated(V, (*Index + Count) * 32ULL));
}

static VOID
ExfatEncode(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    UCHAR *Set = V->Set;

    ExfatPut16(Set + 4, Node->Attributes);
    RtlCopyMemory(Set + 8, Node->Times, sizeof(Node->Times));
    Set[33] = (Set[33] & ~2) | (Node->Stream.Contiguous ? 2 : 0);
    ExfatPut64(Set + 40, Node->Stream.Valid);
    ExfatPut32(Set + 52, Node->Stream.First);
    ExfatPut64(Set + 56, Node->Stream.Length);
    ExfatPut16(Set + 2, ExfatSetChecksum(Set));
}

NTSTATUS
ExfatUpdate(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    EXFAT_TRY(ExfatMarkDirty(V));
    EXFAT_TRY(ExfatLoadSet(V, Node->Parent, Node->Entry));
    ExfatEncode(V, Node);
    return ExfatWriteSet(V, Node->Parent, Node->Entry, 2);
}

static NTSTATUS
ExfatInsert(
    EXFAT_VOLUME *V,
    EXFAT_NODE *Node,
    EXFAT_NODE *Dir,
    ULONG Index,
    const WCHAR *Name,
    ULONG Length,
    ULONG Extra)
{
    UCHAR *Set = V->Set;
    ULONG i, Names = (Length + 14) / 15;

    if (Node->Parent)
    {
        EXFAT_TRY(ExfatLoadSet(V, Node->Parent, Node->Entry));
        RtlMoveMemory(Set + (Names + 2) * 32, Set + (Set[1] + 1 - Extra) * 32, Extra * 32);
    }
    else
    {
        RtlZeroMemory(Set, 64);
        Set[0] = 0x85;
        Set[32] = 0xc0;
        Set[33] = 1;
    }
    Set[1] = (UCHAR)(1 + Names + Extra);
    Set[35] = (UCHAR)Length;
    ExfatPut16(Set + 36, ExfatHash(V, Name, Length));
    RtlZeroMemory(Set + 64, Names * 32);
    for (i = 0; i < Names; i++)
        Set[64 + 32 * i] = 0xc1;
    for (i = 0; i < Length; i++)
        ExfatPut16(Set + 66 + 32 * (i / 15) + 2 * (i % 15), Name[i]);
    ExfatEncode(V, Node);
    return ExfatWriteSet(V, Dir, Index, Set[1] + 1);
}

NTSTATUS
ExfatCreate(EXFAT_VOLUME *V, EXFAT_NODE *Dir, const WCHAR *Name, ULONG Length, USHORT Attributes, EXFAT_NODE *Node)
{
    ULONG Index;
    NTSTATUS Status = ExfatLookup(V, Dir, Name, Length, Node);

    if (NT_SUCCESS(Status))
        return STATUS_OBJECT_NAME_COLLISION;
    if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;
    EXFAT_TRY(ExfatMarkDirty(V));
    EXFAT_TRY(ExfatSlots(V, Dir, 2 + (Length + 14) / 15, &Index));
    RtlZeroMemory(Node, sizeof(*Node));
    Node->Attributes = Attributes;
    ExfatNow(Node->Times, Node->Times + 12, Node->Times + 14);
    RtlCopyMemory(Node->Times + 4, Node->Times, 4);
    RtlCopyMemory(Node->Times + 8, Node->Times, 4);
    Node->Times[13] = Node->Times[12];
    Node->Times[15] = Node->Times[16] = Node->Times[14];
    if (Attributes & FILE_ATTRIBUTE_DIRECTORY)
        EXFAT_TRY(ExfatResize(V, Node, V->ClusterSize));
    else
        Node->Attributes |= FILE_ATTRIBUTE_ARCHIVE;
    Status = ExfatInsert(V, Node, Dir, Index, Name, Length, 0);
    if (!NT_SUCCESS(Status))
    {
        ExfatFreeStream(V, &Node->Stream);
        return Status;
    }
    Node->Parent = Dir;
    Node->Entry = Index;
    Node->NameLength = (UCHAR)Length;
    RtlCopyMemory(Node->Name, Name, Length * 2);
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatCanDelete(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    ULONG i;
    UCHAR Entry[32];

    if (!Node->Parent || (Node->Attributes & FILE_ATTRIBUTE_READONLY))
        return STATUS_CANNOT_DELETE;
    if (V->ReadOnly)
        return STATUS_MEDIA_WRITE_PROTECTED;
    if (Node->Attributes & FILE_ATTRIBUTE_DIRECTORY)
    {
        for (i = 0; i < Node->Stream.Length / 32; i++)
        {
            EXFAT_TRY(ExfatEntry(V, Node, i, Entry));
            if (!Entry[0])
                break;
            if (Entry[0] & 0x80)
                return STATUS_DIRECTORY_NOT_EMPTY;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatUnlink(EXFAT_VOLUME *V, EXFAT_NODE *Dir, ULONG Index)
{
    ULONG i;

    EXFAT_TRY(ExfatLoadSet(V, Dir, Index));
    for (i = 0; i <= V->Set[1]; i++)
        V->Set[32 * i] &= 0x7f;
    return ExfatWriteSet(V, Dir, Index, V->Set[1] + 1);
}

static NTSTATUS
ExfatRestore(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    ULONG i;

    /* The volume resource prevents reuse of these slots during a rename. */
    EXFAT_TRY(ExfatEntry(V, Node->Parent, Node->Entry, V->Set));
    V->Set[0] |= 0x80;
    for (i = 1; i <= V->Set[1]; i++)
    {
        EXFAT_TRY(ExfatEntry(V, Node->Parent, Node->Entry + i, V->Set + i * 32));
        V->Set[i * 32] |= 0x80;
    }
    if (ExfatGet16(V->Set + 2) != ExfatSetChecksum(V->Set))
        return STATUS_FILE_CORRUPT_ERROR;
    return ExfatWriteSet(V, Node->Parent, Node->Entry, V->Set[1] + 1);
}

static NTSTATUS
ExfatFreeEntry(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    ULONG i;

    for (i = 2 + (Node->NameLength + 14) / 15; i <= V->Set[1]; i++)
    {
        UCHAR *P = V->Set + 32 * i;
        EXFAT_STREAM Stream = {0};

        if (P[1] & 1)
        {
            Stream.First = ExfatGet32(P + 20);
            Stream.Length = ExfatGet64(P + 24);
            Stream.Contiguous = !!(P[1] & 2);
            if (Stream.Length > ((ULONGLONG)V->Clusters << V->ClusterShift))
                return STATUS_FILE_CORRUPT_ERROR;
            EXFAT_TRY(ExfatFreeStream(V, &Stream));
        }
    }
    return ExfatFreeStream(V, &Node->Stream);
}

NTSTATUS
ExfatDelete(EXFAT_VOLUME *V, EXFAT_NODE *Node)
{
    EXFAT_TRY(ExfatCanDelete(V, Node));
    EXFAT_TRY(ExfatMarkDirty(V));
    EXFAT_TRY(ExfatUnlink(V, Node->Parent, Node->Entry));
    return ExfatFreeEntry(V, Node);
}

NTSTATUS
ExfatRename(EXFAT_VOLUME *V, EXFAT_NODE *Node, EXFAT_NODE *Dir, const WCHAR *Name, ULONG Length, BOOLEAN Replace)
{
    EXFAT_NODE Target, *Parent;
    ULONG Index, Extra, Count;
    NTSTATUS Status;
    BOOLEAN Existing;

    if (!Node->Parent)
        return STATUS_ACCESS_DENIED;
    for (Parent = Dir; Parent; Parent = Parent->Parent)
        if (Parent == Node)
            return STATUS_INVALID_PARAMETER;
    Status = ExfatLookup(V, Dir, Name, Length, &Target);
    Existing = NT_SUCCESS(Status);
    if (Existing && Dir == Node->Parent && Target.Entry == Node->Entry)
        Existing = FALSE;
    else if (Existing)
    {
        if (!Replace)
            return STATUS_OBJECT_NAME_COLLISION;
        if ((Node->Attributes | Target.Attributes) & FILE_ATTRIBUTE_DIRECTORY)
            return STATUS_ACCESS_DENIED;
        EXFAT_TRY(ExfatCanDelete(V, &Target));
    }
    else if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    EXFAT_TRY(ExfatMarkDirty(V));
    EXFAT_TRY(ExfatLoadSet(V, Node->Parent, Node->Entry));
    Extra = V->Set[1] - 1 - (Node->NameLength + 14) / 15;
    Count = 2 + (Length + 14) / 15 + Extra;
    if (Count > 256)
        return STATUS_CANNOT_MAKE;
    if (Dir == Node->Parent && Count == V->Set[1] + 1UL && !Existing)
        Index = Node->Entry;
    else
        EXFAT_TRY(ExfatSlots(V, Dir, Count, &Index));
    EXFAT_TRY(ExfatInsert(V, Node, Dir, Index, Name, Length, Extra));
    if (Dir != Node->Parent || Index != Node->Entry)
    {
        Status = ExfatUnlink(V, Node->Parent, Node->Entry);
        if (NT_SUCCESS(Status) && Existing)
        {
            Status = ExfatUnlink(V, Dir, Target.Entry);
            if (!NT_SUCCESS(Status) && !NT_SUCCESS(ExfatRestore(V, Node)))
            {
                V->WasDirty = V->ReadOnly = TRUE;
                return Status;
            }
        }
        if (!NT_SUCCESS(Status))
        {
            if (!NT_SUCCESS(ExfatUnlink(V, Dir, Index)))
                V->WasDirty = V->ReadOnly = TRUE;
            return Status;
        }
    }
    Node->Parent = Dir;
    Node->Entry = Index;
    Node->NameLength = (UCHAR)Length;
    RtlCopyMemory(Node->Name, Name, Length * 2);
    if (Existing)
        return ExfatFreeEntry(V, &Target);
    return STATUS_SUCCESS;
}
