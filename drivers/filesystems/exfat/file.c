/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File objects, handles and file operations
 */

#include "driver.h"

static VOID
ExfatSizes(EXFAT_VCB *Vcb, EXFAT_FCB *Fcb)
{
    EXFAT_NODE *Node = Fcb->Node;
    ULONGLONG Length = Node ? Node->Stream.Length : Vcb->Volume.Size;

    Fcb->Header.FileSize.QuadPart = Length;
    Fcb->Header.ValidDataLength.QuadPart = Node ? Node->Stream.Valid : Length;
    Fcb->Header.AllocationSize.QuadPart = ExfatAllocated(&Vcb->Volume, Length);
}

VOID
ExfatInitFcb(EXFAT_VCB *Vcb, EXFAT_FCB *Fcb, EXFAT_NODE *Node)
{
    Fcb->Node = Node;
    Fcb->References = 1;
    Fcb->Header.NodeByteSize = sizeof(*Fcb);
    /* Paging writes reenter the exclusive volume resource in ExfatDispatch. */
    Fcb->Header.Flags = FSRTL_FLAG_ACQUIRE_MAIN_RSRC_EX;
    Fcb->Header.Resource = &Vcb->Resource;
    Fcb->Header.PagingIoResource = &Vcb->Resource;
    Fcb->Header.IsFastIoPossible = FastIoIsNotPossible;
    ExfatSizes(Vcb, Fcb);
}

static VOID
ExfatDrop(EXFAT_FCB *Fcb)
{
    while (!--Fcb->References)
    {
        EXFAT_FCB *Parent = Fcb->Parent;
        RemoveEntryList(&Fcb->Link);
        ExFreePoolWithTag(Fcb, TAG_EXFAT);
        Fcb = Parent;
    }
}

VOID
ExfatPurgeImages(EXFAT_VCB *Vcb)
{
    EXFAT_FCB *Previous = NULL;
    PLIST_ENTRY Link;

    for (Link = Vcb->Files.Flink; Link != &Vcb->Files; Link = Link->Flink)
    {
        EXFAT_FCB *Fcb = CONTAINING_RECORD(Link, EXFAT_FCB, Link);

        if (!Fcb->Sections.ImageSectionObject)
            continue;

        /* Flushing the image can close its file object and release parent FCBs. */
        Fcb->References++;
        if (Previous)
            ExfatDrop(Previous);
        Previous = Fcb;
        MmFlushImageSection(&Fcb->Sections, MmFlushForWrite);
    }
    if (Previous)
        ExfatDrop(Previous);
}

static EXFAT_FCB *
ExfatFindFcb(EXFAT_VCB *Vcb, EXFAT_FCB *Parent, ULONG Index)
{
    PLIST_ENTRY Link;

    for (Link = Vcb->Files.Flink; Link != &Vcb->Files; Link = Link->Flink)
    {
        EXFAT_FCB *Fcb = CONTAINING_RECORD(Link, EXFAT_FCB, Link);
        if (Fcb->Parent == Parent && Fcb->Node->Entry == Index && !Fcb->Removed)
            return Fcb;
    }
    return NULL;
}

static NTSTATUS
ExfatChild(
    EXFAT_VCB *Vcb,
    EXFAT_FCB *Parent,
    WCHAR *Name,
    ULONG Length,
    BOOLEAN Create,
    USHORT Attributes,
    EXFAT_FCB **Child,
    BOOLEAN *Created)
{
    EXFAT_NODE Entry;
    EXFAT_FCB *Fcb;
    NTSTATUS Status;

    if (Parent->Delete)
        return STATUS_DELETE_PENDING;
    Status = ExfatLookup(&Vcb->Volume, Parent->Node, Name, Length, &Entry);
    if (NT_SUCCESS(Status))
    {
        Fcb = ExfatFindFcb(Vcb, Parent, Entry.Entry);
        if (Fcb)
        {
            if (Fcb->Delete)
                return STATUS_DELETE_PENDING;
            Fcb->References++;
            *Child = Fcb;
            return STATUS_SUCCESS;
        }
    }
    else if (!Create || Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    Fcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Fcb) + sizeof(Entry), TAG_EXFAT);
    if (!Fcb)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Fcb, sizeof(*Fcb));
    if (!NT_SUCCESS(Status))
    {
        Status = ExfatCreate(&Vcb->Volume, Parent->Node, Name, Length, Attributes, &Entry);
        ExfatSizes(Vcb, Parent);
        if (!NT_SUCCESS(Status))
        {
            ExFreePoolWithTag(Fcb, TAG_EXFAT);
            return Status;
        }
        *Created = TRUE;
    }
    *(EXFAT_NODE *)(Fcb + 1) = Entry;
    ExfatInitFcb(Vcb, Fcb, (EXFAT_NODE *)(Fcb + 1));
    Fcb->Parent = Parent;
    Parent->References++;
    InsertTailList(&Vcb->Files, &Fcb->Link);
    *Child = Fcb;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatResolve(EXFAT_VCB *Vcb, PIO_STACK_LOCATION Stack, EXFAT_FCB **Result, ULONG_PTR *Action)
{
    PFILE_OBJECT File = Stack->FileObject, Related = File->RelatedFileObject;
    WCHAR *Path = File->FileName.Buffer;
    ULONG Length = File->FileName.Length / sizeof(WCHAR), Start = 0, End;
    ULONG Options = Stack->Parameters.Create.Options;
    ULONG Disposition = Options >> 24;
    USHORT Attributes = Stack->Parameters.Create.FileAttributes & 0x27;
    BOOLEAN Target = !!(Stack->Flags & SL_OPEN_TARGET_DIRECTORY);
    BOOLEAN Directory = !!(Options & FILE_DIRECTORY_FILE);
    BOOLEAN Create = Disposition != FILE_OPEN && Disposition != FILE_OVERWRITE;
    BOOLEAN Created = FALSE;
    EXFAT_FCB *Parent, *Child;
    NTSTATUS Status;

    if (Vcb->LockOwner)
        return STATUS_ACCESS_DENIED;
    if (Options & FILE_OPEN_BY_FILE_ID || Stack->Flags & SL_OPEN_PAGING_FILE)
        return STATUS_NOT_SUPPORTED;
    if (Disposition > FILE_OVERWRITE_IF || (Directory && (Options & FILE_NON_DIRECTORY_FILE)))
        return STATUS_INVALID_PARAMETER;
    if (Related && (Related->Vpb != Vcb->Device->Vpb || !Related->FsContext))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    Parent = Related ? Related->FsContext : &Vcb->Root;
    if (!Length && (!Related || Parent == &Vcb->Raw))
    {
        if (Directory || Target)
            return STATUS_NOT_A_DIRECTORY;
        if (Disposition != FILE_OPEN && Disposition != FILE_OPEN_IF)
            return STATUS_ACCESS_DENIED;
        Parent = &Vcb->Raw;
    }
    else if (!Parent->Node || !(Parent->Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    if (Length && Path[0] == '\\')
    {
        if (Related)
            return STATUS_OBJECT_NAME_INVALID;
        Start++;
    }
    if (Length > Start && Path[Length - 1] == '\\')
    {
        Length--;
        if (Length == Start || Path[Length - 1] == '\\')
            return STATUS_OBJECT_NAME_INVALID;
        if (!Directory && Create && Disposition == FILE_CREATE)
            return STATUS_OBJECT_NAME_INVALID;
        Directory = TRUE;
    }
    if (Directory)
        Attributes |= FILE_ATTRIBUTE_DIRECTORY;
    if (Target && Start == Length)
        return STATUS_INVALID_PARAMETER;
    Parent->References++;
    *Action = FILE_OPENED;
    while (Start < Length)
    {
        End = Start;
        while (End < Length && Path[End] != '\\')
            End++;
        if (Target && End == Length)
        {
            EXFAT_NODE Entry;

            Status = ExfatLookup(&Vcb->Volume, Parent->Node, Path + Start, End - Start, &Entry);
            if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_NOT_FOUND)
                goto Failure;
            *Action = NT_SUCCESS(Status) ? FILE_EXISTS : FILE_DOES_NOT_EXIST;
            *Result = Parent;
            return STATUS_SUCCESS;
        }
        Status =
            ExfatChild(Vcb, Parent, Path + Start, End - Start, Create && End == Length, Attributes, &Child, &Created);
        if (!NT_SUCCESS(Status))
        {
            if (End < Length && (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_NOT_A_DIRECTORY))
                Status = STATUS_OBJECT_PATH_NOT_FOUND;
            goto Failure;
        }
        ExfatDrop(Parent);
        Parent = Child;
        Start = End + 1;
    }
    if (!Created && Disposition == FILE_CREATE)
    {
        Status = STATUS_OBJECT_NAME_COLLISION;
        goto Failure;
    }
    if (Directory && !(Parent->Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        Status = STATUS_NOT_A_DIRECTORY;
        goto Failure;
    }
    if ((Options & FILE_NON_DIRECTORY_FILE) && Parent->Node && (Parent->Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        Status = STATUS_FILE_IS_A_DIRECTORY;
        goto Failure;
    }
    if (Created)
        *Action = FILE_CREATED;
    *Result = Parent;
    return STATUS_SUCCESS;

Failure:
    ExfatDrop(Parent);
    return Status;
}

static NTSTATUS
ExfatOpen(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PFILE_OBJECT File = Stack->FileObject;
    PIO_SECURITY_CONTEXT Security = Stack->Parameters.Create.SecurityContext;
    ACCESS_MASK Access = Security->DesiredAccess | Security->AccessState->PreviouslyGrantedAccess;
    USHORT Share = Stack->Parameters.Create.ShareAccess;
    ULONG Options = Stack->Parameters.Create.Options, Disposition = Options >> 24;
    EXFAT_CCB *Ccb;
    EXFAT_FCB *Fcb;
    EXFAT_NODE *Node;
    ULONG_PTR Action;
    BOOLEAN Overwrite;
    NTSTATUS Status;

    Ccb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Ccb), TAG_EXFAT);
    if (!Ccb)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Ccb, sizeof(*Ccb));
    Status = ExfatResolve(Vcb, Stack, &Fcb, &Action);
    if (!NT_SUCCESS(Status))
    {
        ExFreePoolWithTag(Ccb, TAG_EXFAT);
        return Status;
    }
    Node = Fcb->Node;
    if (Action != FILE_CREATED && Node && !(Node->Attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        (Node->Attributes & FILE_ATTRIBUTE_READONLY) && (Access & (FILE_WRITE_DATA | FILE_APPEND_DATA)))
    {
        Status = STATUS_ACCESS_DENIED;
        goto Failure;
    }
    Status = IoCheckShareAccess(Access, Share, File, &Fcb->Share, FALSE);
    if (!NT_SUCCESS(Status))
        goto Failure;
    if (Options & FILE_DELETE_ON_CLOSE)
    {
        Status = Node ? ExfatCanDelete(&Vcb->Volume, Node) : STATUS_CANNOT_DELETE;
        if (!NT_SUCCESS(Status))
            goto Failure;
        Ccb->Delete = TRUE;
    }
    Overwrite = Action == FILE_OPENED &&
                (Disposition == FILE_SUPERSEDE || Disposition == FILE_OVERWRITE || Disposition == FILE_OVERWRITE_IF);
    if ((Overwrite || Ccb->Delete || File->WriteAccess) &&
        !MmFlushImageSection(&Fcb->Sections, Ccb->Delete ? MmFlushForDelete : MmFlushForWrite))
    {
        Status = Ccb->Delete ? STATUS_CANNOT_DELETE : STATUS_SHARING_VIOLATION;
        goto Failure;
    }
    if (Overwrite)
    {
        if (!Node || (Node->Attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)))
        {
            Status = STATUS_ACCESS_DENIED;
            goto Failure;
        }
        if (!MmCanFileBeTruncated(&Fcb->Sections, NULL))
        {
            Status = STATUS_USER_MAPPED_FILE;
            goto Failure;
        }
        Status = ExfatResize(&Vcb->Volume, Node, 0);
        if (!NT_SUCCESS(Status))
            goto Failure;
        ExfatSizes(Vcb, Fcb);
        Action = Disposition == FILE_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
    }
    IoUpdateShareAccess(File, &Fcb->Share);
    Fcb->Handles++;
    Vcb->Handles++;
    Vcb->FileObjects++;
    File->FsContext = Fcb;
    File->FsContext2 = Ccb;
    File->SectionObjectPointer = &Fcb->Sections;
    File->Vpb = Vcb->Device->Vpb;
    if (!Node)
        File->Flags |= FO_VOLUME_OPEN;
    Irp->IoStatus.Information = Action;
    return STATUS_SUCCESS;

Failure:
    if (Action == FILE_CREATED)
        ExfatDelete(&Vcb->Volume, Node);
    ExfatDrop(Fcb);
    ExFreePoolWithTag(Ccb, TAG_EXFAT);
    return Status;
}

static NTSTATUS
ExfatCleanup(EXFAT_VCB *Vcb, PFILE_OBJECT File, EXFAT_FCB *Fcb, EXFAT_CCB *Ccb)
{
    NTSTATUS Status = STATUS_SUCCESS;

    if (File->Flags & FO_CLEANUP_COMPLETE)
        return STATUS_SUCCESS;
    File->Flags |= FO_CLEANUP_COMPLETE;
    if (Vcb->LockOwner == File)
        ExfatUnlockVolume(Vcb);
    IoRemoveShareAccess(File, &Fcb->Share);
    Vcb->Handles--;
    Fcb->Handles--;
    if (Vcb->Dismounted)
        return STATUS_SUCCESS;
    if (Ccb->Delete)
        Fcb->Delete = TRUE;
    if (Fcb->Delete && !Fcb->Handles)
    {
        Status = ExfatDelete(&Vcb->Volume, Fcb->Node);
        Fcb->Removed = NT_SUCCESS(Status);
        if (!Fcb->Removed)
            Fcb->Delete = FALSE;
    }
    if (NT_SUCCESS(Status) && !Vcb->Handles && Vcb->Volume.Dirty)
        Status = ExfatFlush(&Vcb->Volume);
    return Status;
}

static PVOID
ExfatBuffer(PIRP Irp)
{
    if (Irp->MdlAddress)
        return MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority);
    if (Irp->Flags & IRP_BUFFERED_IO)
        return Irp->AssociatedIrp.SystemBuffer;
    return Irp->RequestorMode == KernelMode ? Irp->UserBuffer : NULL;
}

static NTSTATUS
ExfatReadWrite(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack, EXFAT_FCB *Fcb)
{
    BOOLEAN Write = Stack->MajorFunction == IRP_MJ_WRITE;
    EXFAT_VOLUME *V = &Vcb->Volume;
    EXFAT_NODE *Node = Fcb->Node;
    PFILE_OBJECT File = Stack->FileObject;
    ULONG Length = Stack->Parameters.Read.Length, Done = 0;
    LONGLONG Offset = Stack->Parameters.Read.ByteOffset.QuadPart;
    UCHAR *Buffer;
    NTSTATUS Status;

    if (!Length)
        return STATUS_SUCCESS;
    if (Node && (Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return STATUS_FILE_IS_A_DIRECTORY;
    if (Write && Offset == -1)
        Offset = Fcb->Header.FileSize.QuadPart;
    if (Offset < 0)
        return STATUS_INVALID_PARAMETER;
    Buffer = ExfatBuffer(Irp);
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    if (!Node)
    {
        if (Write)
            return STATUS_ACCESS_DENIED;
        if ((ULONGLONG)Offset >= V->Size)
            return STATUS_END_OF_FILE;
        if ((Offset | Length) & (V->SectorSize - 1))
            return STATUS_INVALID_PARAMETER;
        Done = (ULONG)min(V->Size - Offset, Length);
        Status = ExfatTransfer(V, FALSE, Offset, Done, Buffer);
    }
    else if (Write)
    {
        if (Irp->Flags & IRP_PAGING_IO)
        {
            if ((ULONGLONG)Offset >= Node->Stream.Length)
                return STATUS_SUCCESS;
            Length = (ULONG)min(Length, Node->Stream.Length - Offset);
        }
        Status = ExfatWrite(V, Node, Offset, Buffer, Length, &Done);
        ExfatSizes(Vcb, Fcb);
        if (NT_SUCCESS(Status))
        {
            File->Flags |= FO_FILE_MODIFIED;
            if (File->Flags & FO_WRITE_THROUGH)
                Status = ExfatFlush(V);
        }
    }
    else
    {
        Status = ExfatRead(V, Node, Offset, Buffer, Length, &Done);
        if (NT_SUCCESS(Status) && (Irp->Flags & IRP_PAGING_IO) && Done < Length)
            RtlZeroMemory(Buffer + Done, Length - Done);
    }
    if (NT_SUCCESS(Status))
    {
        Irp->IoStatus.Information = Done;
        if ((File->Flags & FO_SYNCHRONOUS_IO) && !(Irp->Flags & IRP_PAGING_IO))
            File->CurrentByteOffset.QuadPart = Offset + Done;
    }
    return Status;
}

static BOOLEAN
ExfatPackTime(LARGE_INTEGER Time, UCHAR *Stamp, UCHAR *Ticks, UCHAR *Zone)
{
    TIME_FIELDS Fields;
    ULONG Value;

    RtlTimeToTimeFields(&Time, &Fields);
    if (Fields.Year < 1980 || Fields.Year > 2107)
        return FALSE;
    Value = ((ULONG)(Fields.Year - 1980) << 25) | (Fields.Month << 21) | (Fields.Day << 16) | (Fields.Hour << 11) |
            (Fields.Minute << 5) | (Fields.Second >> 1);
    ExfatPut32(Stamp, Value);
    if (Ticks)
        *Ticks = (UCHAR)((Fields.Second & 1) * 100 + Fields.Milliseconds / 10);
    *Zone = 0x80;
    return TRUE;
}

VOID
ExfatNow(UCHAR *Stamp, UCHAR *Ticks, UCHAR *Zone)
{
    LARGE_INTEGER Time;

    KeQuerySystemTime(&Time);
    if (!ExfatPackTime(Time, Stamp, Ticks, Zone))
    {
        ExfatPut32(Stamp, 0x00210000);
        *Ticks = 0;
        *Zone = 0x80;
    }
}

static LARGE_INTEGER
ExfatTime(UCHAR *Stamp, UCHAR Ticks, UCHAR Zone)
{
    ULONG Value = ExfatGet32(Stamp);
    TIME_FIELDS Fields;
    LARGE_INTEGER Time;
    LONG Offset;

    Fields.Year = 1980 + (Value >> 25);
    Fields.Month = (Value >> 21) & 15;
    Fields.Day = (Value >> 16) & 31;
    Fields.Hour = (Value >> 11) & 31;
    Fields.Minute = (Value >> 5) & 63;
    Fields.Second = (Value & 31) * 2 + Ticks / 100;
    Fields.Milliseconds = (Ticks % 100) * 10;
    if (!RtlTimeFieldsToTime(&Fields, &Time))
        Time.QuadPart = 0;
    else if (Zone & 0x80)
    {
        Offset = (Zone & 0x3f) - (Zone & 0x40);
        Time.QuadPart -= Offset * 9000000000LL;
    }
    else
    {
        LARGE_INTEGER Local = Time;
        ExLocalTimeToSystemTime(&Local, &Time);
    }
    return Time;
}

static VOID
ExfatBasic(EXFAT_NODE *Node, PFILE_BASIC_INFORMATION Info)
{
    UCHAR *T = Node->Times;

    RtlZeroMemory(Info, sizeof(*Info));
    Info->CreationTime = ExfatTime(T, T[12], T[14]);
    Info->LastAccessTime = ExfatTime(T + 8, 0, T[16]);
    Info->LastWriteTime = ExfatTime(T + 4, T[13], T[15]);
    Info->ChangeTime = Info->LastWriteTime;
    Info->FileAttributes = Node->Attributes ? Node->Attributes : FILE_ATTRIBUTE_NORMAL;
}

static LARGE_INTEGER
ExfatId(EXFAT_NODE *Node)
{
    LARGE_INTEGER Id;

    Id.QuadPart = Node->Parent ? ((ULONGLONG)Node->Parent->Stream.First << 32) | Node->Entry : 1;
    return Id;
}

static NTSTATUS
ExfatQueryDirectory(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack, EXFAT_FCB *Fcb, EXFAT_CCB *Ccb)
{
    FILE_INFORMATION_CLASS Class = Stack->Parameters.QueryDirectory.FileInformationClass;
    ULONG Length = Stack->Parameters.QueryDirectory.Length;
    PUNICODE_STRING Pattern = Stack->Parameters.QueryDirectory.FileName;
    EXFAT_VOLUME *V = &Vcb->Volume;
    EXFAT_NODE Entry;
    ULONG Head, Previous = 0, Offset = 0, Index, Size, Copy;
    UCHAR *Buffer = ExfatBuffer(Irp);
    UNICODE_STRING Name;
    NTSTATUS Status;
    BOOLEAN First;

    if (Stack->MinorFunction != IRP_MN_QUERY_DIRECTORY)
        return STATUS_INVALID_DEVICE_REQUEST;
    if (!Fcb->Node || !(Fcb->Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return STATUS_NOT_A_DIRECTORY;
    if (!Buffer)
        return STATUS_INSUFFICIENT_RESOURCES;
    switch (Class)
    {
        case FileDirectoryInformation:
            Head = FIELD_OFFSET(FILE_DIRECTORY_INFORMATION, FileName);
            break;
        case FileFullDirectoryInformation:
            Head = FIELD_OFFSET(FILE_FULL_DIR_INFORMATION, FileName);
            break;
        case FileBothDirectoryInformation:
            Head = FIELD_OFFSET(FILE_BOTH_DIR_INFORMATION, FileName);
            break;
        case FileIdBothDirectoryInformation:
            Head = FIELD_OFFSET(FILE_ID_BOTH_DIR_INFORMATION, FileName);
            break;
        case FileIdFullDirectoryInformation:
            Head = FIELD_OFFSET(FILE_ID_FULL_DIR_INFORMATION, FileName);
            break;
        case FileNamesInformation:
            Head = FIELD_OFFSET(FILE_NAMES_INFORMATION, FileName);
            break;
        default:
            return STATUS_INVALID_INFO_CLASS;
    }
    if (Length < Head)
        return STATUS_INFO_LENGTH_MISMATCH;

    First = !Ccb->Queried;
    if (First && Pattern && Pattern->Length)
    {
        Ccb->Pattern.Buffer = ExAllocatePoolWithTag(PagedPool, Pattern->Length, TAG_EXFAT);
        if (!Ccb->Pattern.Buffer)
            return STATUS_INSUFFICIENT_RESOURCES;
        Ccb->Pattern.MaximumLength = Pattern->Length;
        RtlCopyUnicodeString(&Ccb->Pattern, Pattern);
    }
    Ccb->Queried = TRUE;
    if (Stack->Flags & SL_INDEX_SPECIFIED)
        Ccb->Index = Stack->Parameters.QueryDirectory.FileIndex;
    else if (Stack->Flags & SL_RESTART_SCAN)
        Ccb->Index = 0;
    for (;;)
    {
        PFILE_DIRECTORY_INFORMATION Info;

        Index = Ccb->Index;
        Status = ExfatNext(V, Fcb->Node, &Index, &Entry);
        if (Status == STATUS_NO_MORE_FILES)
        {
            if (Offset)
                return STATUS_SUCCESS;
            return First ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
        }
        if (!NT_SUCCESS(Status))
            return Status;
        Name.Buffer = Entry.Name;
        Name.Length = Name.MaximumLength = Entry.NameLength * sizeof(WCHAR);
        if (Ccb->Pattern.Length && !FsRtlIsNameInExpression(&Ccb->Pattern, &Name, TRUE, V->Upcase))
        {
            Ccb->Index = Index;
            continue;
        }

        Size = Head + Name.Length;
        if (Offset && Size > Length - Offset)
            return STATUS_SUCCESS;
        Copy = min(Name.Length, Length - Offset - Head);
        Info = (PFILE_DIRECTORY_INFORMATION)(Buffer + Offset);
        RtlZeroMemory(Info, Head);
        Info->FileIndex = Entry.Entry;
        if (Class == FileNamesInformation)
            ((PFILE_NAMES_INFORMATION)Info)->FileNameLength = Name.Length;
        else
        {
            FILE_BASIC_INFORMATION Basic;

            ExfatBasic(&Entry, &Basic);
            Info->CreationTime = Basic.CreationTime;
            Info->LastAccessTime = Basic.LastAccessTime;
            Info->LastWriteTime = Basic.LastWriteTime;
            Info->ChangeTime = Basic.ChangeTime;
            Info->FileAttributes = Basic.FileAttributes;
            if (!(Entry.Attributes & FILE_ATTRIBUTE_DIRECTORY))
            {
                Info->EndOfFile.QuadPart = Entry.Stream.Length;
                Info->AllocationSize.QuadPart = ExfatAllocated(V, Entry.Stream.Length);
            }
            Info->FileNameLength = Name.Length;
            if (Class == FileIdBothDirectoryInformation)
                ((PFILE_ID_BOTH_DIR_INFORMATION)Info)->FileId = ExfatId(&Entry);
            if (Class == FileIdFullDirectoryInformation)
                ((PFILE_ID_FULL_DIR_INFORMATION)Info)->FileId = ExfatId(&Entry);
        }
        RtlCopyMemory(Buffer + Offset + Head, Name.Buffer, Copy);
        if (Offset)
            ((PFILE_DIRECTORY_INFORMATION)(Buffer + Previous))->NextEntryOffset = Offset - Previous;
        Irp->IoStatus.Information = Offset + Head + Copy;
        if (Copy < Name.Length)
            return STATUS_BUFFER_OVERFLOW;
        Ccb->Index = Index;
        Previous = Offset;
        Size = (Size + 7) & ~7UL;
        if ((Stack->Flags & SL_RETURN_SINGLE_ENTRY) || Size >= Length - Offset)
            return STATUS_SUCCESS;
        RtlZeroMemory(Buffer + Offset + Head + Copy, Size - Head - Copy);
        Offset += Size;
    }
}

static NTSTATUS
ExfatQueryName(PIRP Irp, EXFAT_NODE *Node, ULONG Head, ULONG Length)
{
    PFILE_NAME_INFORMATION Info;
    EXFAT_NODE *Part;
    ULONG Chars = 0, Position, Available;

    if (Length < Head + FIELD_OFFSET(FILE_NAME_INFORMATION, FileName))
        return STATUS_INFO_LENGTH_MISMATCH;
    Info = (PFILE_NAME_INFORMATION)((UCHAR *)Irp->AssociatedIrp.SystemBuffer + Head);
    Head += FIELD_OFFSET(FILE_NAME_INFORMATION, FileName);
    Available = (Length - Head) / sizeof(WCHAR);
    for (Part = Node; Part && Part->Parent; Part = Part->Parent)
        Chars += Part->NameLength + 1;
    if (Node && !Node->Parent)
        Chars = 1;
    Info->FileNameLength = Chars * sizeof(WCHAR);
    Position = Chars;
    for (Part = Node; Part && Part->Parent; Part = Part->Parent)
    {
        Position -= Part->NameLength;
        if (Position < Available)
            RtlCopyMemory(
                Info->FileName + Position, Part->Name, min(Available - Position, Part->NameLength) * sizeof(WCHAR));
        if (--Position < Available)
            Info->FileName[Position] = L'\\';
    }
    if (Available && Node && !Node->Parent)
        Info->FileName[0] = L'\\';
    Irp->IoStatus.Information = Head + min(Available, Chars) * sizeof(WCHAR);
    return Chars > Available ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

static NTSTATUS
ExfatQueryInfo(PIRP Irp, PIO_STACK_LOCATION Stack, EXFAT_FCB *Fcb)
{
    FILE_INFORMATION_CLASS Class = Stack->Parameters.QueryFile.FileInformationClass;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    EXFAT_NODE *Node = Fcb->Node;
    ULONG Size, Length = Stack->Parameters.QueryFile.Length;
    FILE_BASIC_INFORMATION Basic;
    FILE_STANDARD_INFORMATION Standard;

    if (Class == FileNameInformation)
        return ExfatQueryName(Irp, Node, 0, Length);
    if (!Node)
        return STATUS_INVALID_PARAMETER;
    ExfatBasic(Node, &Basic);
    RtlZeroMemory(&Standard, sizeof(Standard));
    Standard.NumberOfLinks = 1;
    Standard.Directory = !!(Node->Attributes & FILE_ATTRIBUTE_DIRECTORY);
    Standard.DeletePending = Fcb->Delete;
    if (!Standard.Directory)
    {
        Standard.AllocationSize = Fcb->Header.AllocationSize;
        Standard.EndOfFile = Fcb->Header.FileSize;
    }
    switch (Class)
    {
        case FileBasicInformation:
            Size = sizeof(Basic);
            if (Length >= Size)
                *(PFILE_BASIC_INFORMATION)Buffer = Basic;
            break;
        case FileStandardInformation:
            Size = sizeof(Standard);
            if (Length >= Size)
                *(PFILE_STANDARD_INFORMATION)Buffer = Standard;
            break;
        case FileInternalInformation:
            Size = sizeof(FILE_INTERNAL_INFORMATION);
            if (Length >= Size)
                ((PFILE_INTERNAL_INFORMATION)Buffer)->IndexNumber = ExfatId(Node);
            break;
        case FilePositionInformation:
            Size = sizeof(FILE_POSITION_INFORMATION);
            if (Length >= Size)
                ((PFILE_POSITION_INFORMATION)Buffer)->CurrentByteOffset = Stack->FileObject->CurrentByteOffset;
            break;
        case FileEaInformation:
            Size = sizeof(FILE_EA_INFORMATION);
            if (Length >= Size)
                ((PFILE_EA_INFORMATION)Buffer)->EaSize = 0;
            break;
        case FileAttributeTagInformation:
            Size = sizeof(FILE_ATTRIBUTE_TAG_INFORMATION);
            if (Length >= Size)
            {
                ((PFILE_ATTRIBUTE_TAG_INFORMATION)Buffer)->FileAttributes = Basic.FileAttributes;
                ((PFILE_ATTRIBUTE_TAG_INFORMATION)Buffer)->ReparseTag = 0;
            }
            break;
        case FileNetworkOpenInformation:
        {
            PFILE_NETWORK_OPEN_INFORMATION Info = Buffer;
            Size = sizeof(*Info);
            if (Length >= Size)
            {
                RtlZeroMemory(Info, Size);
                Info->CreationTime = Basic.CreationTime;
                Info->LastAccessTime = Basic.LastAccessTime;
                Info->LastWriteTime = Basic.LastWriteTime;
                Info->ChangeTime = Basic.ChangeTime;
                Info->FileAttributes = Basic.FileAttributes;
                Info->AllocationSize = Standard.AllocationSize;
                Info->EndOfFile = Standard.EndOfFile;
            }
            break;
        }
        case FileAllInformation:
        {
            PFILE_ALL_INFORMATION Info = Buffer;
            Size = FIELD_OFFSET(FILE_ALL_INFORMATION, NameInformation);
            if (Length < Size)
                return STATUS_INFO_LENGTH_MISMATCH;
            Info->BasicInformation = Basic;
            Info->StandardInformation = Standard;
            Info->InternalInformation.IndexNumber = ExfatId(Node);
            Info->EaInformation.EaSize = 0;
            Info->PositionInformation.CurrentByteOffset = Stack->FileObject->CurrentByteOffset;
            return ExfatQueryName(Irp, Node, Size, Length);
        }
        default:
            return STATUS_INVALID_INFO_CLASS;
    }
    if (Length < Size)
        return STATUS_INFO_LENGTH_MISMATCH;
    Irp->IoStatus.Information = Size;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatSetBasic(EXFAT_VOLUME *V, EXFAT_NODE *Node, PFILE_BASIC_INFORMATION Info)
{
    EXFAT_NODE Updated = *Node;
    UCHAR *T = Updated.Times;

    if (!Node->Parent)
        return STATUS_ACCESS_DENIED;
    if (Info->CreationTime.QuadPart > 0 && !ExfatPackTime(Info->CreationTime, T, T + 12, T + 14))
        return STATUS_INVALID_PARAMETER;
    if (Info->LastWriteTime.QuadPart > 0 && !ExfatPackTime(Info->LastWriteTime, T + 4, T + 13, T + 15))
        return STATUS_INVALID_PARAMETER;
    if (Info->LastAccessTime.QuadPart > 0 && !ExfatPackTime(Info->LastAccessTime, T + 8, NULL, T + 16))
        return STATUS_INVALID_PARAMETER;
    if (Info->FileAttributes)
    {
        if ((Info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
            return STATUS_INVALID_PARAMETER;
        Updated.Attributes = (Node->Attributes & ~0x27) | (Info->FileAttributes & 0x27);
    }
    EXFAT_TRY(ExfatUpdate(V, &Updated));
    *Node = Updated;
    return STATUS_SUCCESS;
}

static NTSTATUS
ExfatSetName(EXFAT_VCB *Vcb, PIO_STACK_LOCATION Stack, EXFAT_FCB *Fcb, PFILE_RENAME_INFORMATION Info)
{
    PFILE_OBJECT Target = Stack->Parameters.SetFile.FileObject;
    EXFAT_FCB *Parent = Fcb->Parent, *Existing;
    EXFAT_NODE Entry;
    ULONG Length = Info->FileNameLength / sizeof(WCHAR), Start = 0;
    WCHAR *Name = Info->FileName;
    NTSTATUS Status;

    if (!Parent || Fcb->Delete)
        return STATUS_ACCESS_DENIED;
    if (!Length || (Info->FileNameLength & 1) ||
        Info->FileNameLength > Stack->Parameters.SetFile.Length - FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName))
        return STATUS_INVALID_PARAMETER;
    if (Target)
    {
        if (Target->Vpb != Vcb->Device->Vpb || !Target->FsContext)
            return STATUS_NOT_SAME_DEVICE;
        Parent = Target->FsContext;
        Start = Length;
        while (Start && Name[Start - 1] != L'\\')
            Start--;
    }
    if (!Parent->Node || !(Parent->Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
        return STATUS_NOT_A_DIRECTORY;
    if (Parent->Delete)
        return STATUS_DELETE_PENDING;
    Status = ExfatLookup(&Vcb->Volume, Parent->Node, Name + Start, Length - Start, &Entry);
    if (NT_SUCCESS(Status))
    {
        Existing = ExfatFindFcb(Vcb, Parent, Entry.Entry);
        if (Existing && Existing != Fcb)
            return STATUS_SHARING_VIOLATION;
    }
    else if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return Status;

    Status = ExfatRename(&Vcb->Volume, Fcb->Node, Parent->Node, Name + Start, Length - Start, Info->ReplaceIfExists);
    ExfatSizes(Vcb, Parent);
    if (Fcb->Node->Parent != Fcb->Parent->Node)
    {
        Parent->References++;
        ExfatDrop(Fcb->Parent);
        Fcb->Parent = Parent;
    }
    return Status;
}

static NTSTATUS
ExfatSetInfo(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack, EXFAT_FCB *Fcb)
{
    EXFAT_NODE *Node = Fcb->Node;
    EXFAT_VOLUME *V = &Vcb->Volume;
    PFILE_OBJECT File = Stack->FileObject;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    FILE_INFORMATION_CLASS Class = Stack->Parameters.SetFile.FileInformationClass;
    ULONG Length = Stack->Parameters.SetFile.Length;
    LONGLONG Value;

    if (!Buffer)
        return STATUS_INFO_LENGTH_MISMATCH;
    if (Class == FilePositionInformation)
    {
        if (Length < sizeof(FILE_POSITION_INFORMATION))
            return STATUS_INFO_LENGTH_MISMATCH;
        Value = ((PFILE_POSITION_INFORMATION)Buffer)->CurrentByteOffset.QuadPart;
        if (Value < 0 || ((File->Flags & FO_NO_INTERMEDIATE_BUFFERING) && (Value & (V->SectorSize - 1))))
            return STATUS_INVALID_PARAMETER;
        File->CurrentByteOffset.QuadPart = Value;
        return STATUS_SUCCESS;
    }
    if (!Node)
        return STATUS_INVALID_PARAMETER;
    if (V->ReadOnly)
        return STATUS_MEDIA_WRITE_PROTECTED;
    switch (Class)
    {
        case FileBasicInformation:
            if (Length < sizeof(FILE_BASIC_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            return ExfatSetBasic(V, Node, Buffer);
        case FileDispositionInformation:
        {
            BOOLEAN Delete;
            if (Length < sizeof(FILE_DISPOSITION_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            Delete = ((PFILE_DISPOSITION_INFORMATION)Buffer)->DeleteFile;
            if (Delete)
            {
                EXFAT_TRY(ExfatCanDelete(V, Node));
                if (!MmFlushImageSection(&Fcb->Sections, MmFlushForDelete))
                    return STATUS_CANNOT_DELETE;
            }
            Fcb->Delete = File->DeletePending = Delete;
            return STATUS_SUCCESS;
        }
        case FileRenameInformation:
            if (Length < FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName))
                return STATUS_INFO_LENGTH_MISMATCH;
            return ExfatSetName(Vcb, Stack, Fcb, Buffer);
        case FileAllocationInformation:
        case FileEndOfFileInformation:
            if (Length < sizeof(LARGE_INTEGER))
                return STATUS_INFO_LENGTH_MISMATCH;
            Value = ((PLARGE_INTEGER)Buffer)->QuadPart;
            if (Value < 0 || (Node->Attributes & FILE_ATTRIBUTE_DIRECTORY))
                return STATUS_INVALID_PARAMETER;
            if (Class == FileAllocationInformation && (ULONGLONG)Value >= Node->Stream.Length)
            {
                if ((ULONGLONG)Value <= ExfatAllocated(V, Node->Stream.Length))
                    return STATUS_SUCCESS;
                return STATUS_NOT_SUPPORTED;
            }
            if ((ULONGLONG)Value < Node->Stream.Length && !MmCanFileBeTruncated(&Fcb->Sections, Buffer))
                return STATUS_USER_MAPPED_FILE;
            EXFAT_TRY(ExfatResize(V, Node, Value));
            ExfatSizes(Vcb, Fcb);
            File->Flags |= FO_FILE_MODIFIED;
            return STATUS_SUCCESS;
        default:
            return STATUS_INVALID_INFO_CLASS;
    }
}

NTSTATUS
ExfatFileRequest(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PFILE_OBJECT File = Stack->FileObject;
    EXFAT_FCB *Fcb = File ? File->FsContext : NULL;
    EXFAT_CCB *Ccb = File ? File->FsContext2 : NULL;

    if (Stack->MajorFunction == IRP_MJ_CREATE)
        return ExfatOpen(Vcb, Irp, Stack);
    if (!Fcb || !Ccb)
        return (Stack->MajorFunction == IRP_MJ_CLOSE || Stack->MajorFunction == IRP_MJ_CLEANUP)
                   ? STATUS_SUCCESS
                   : STATUS_INVALID_DEVICE_REQUEST;
    switch (Stack->MajorFunction)
    {
        case IRP_MJ_CLEANUP:
            return ExfatCleanup(Vcb, File, Fcb, Ccb);
        case IRP_MJ_CLOSE:
            if (Ccb->Pattern.Buffer)
                ExFreePoolWithTag(Ccb->Pattern.Buffer, TAG_EXFAT);
            ExFreePoolWithTag(Ccb, TAG_EXFAT);
            File->FsContext = File->FsContext2 = NULL;
            File->SectionObjectPointer = NULL;
            ExfatDrop(Fcb);
            Vcb->FileObjects--;
            return STATUS_SUCCESS;
        case IRP_MJ_READ:
        case IRP_MJ_WRITE:
        {
            BOOLEAN ForceBounce = Vcb->ForceBounce;
            NTSTATUS Status;

            /* A kernel caller can supply a pageable buffer without an MDL. */
            Vcb->ForceBounce = !Irp->MdlAddress && !(Irp->Flags & IRP_BUFFERED_IO);
            Status = ExfatReadWrite(Vcb, Irp, Stack, Fcb);
            Vcb->ForceBounce = ForceBounce;
            return Status;
        }
        case IRP_MJ_DIRECTORY_CONTROL:
            return ExfatQueryDirectory(Vcb, Irp, Stack, Fcb, Ccb);
        case IRP_MJ_QUERY_INFORMATION:
            return ExfatQueryInfo(Irp, Stack, Fcb);
        case IRP_MJ_SET_INFORMATION:
            return ExfatSetInfo(Vcb, Irp, Stack, Fcb);
        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}
