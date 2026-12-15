/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Volume devices and lower device I/O
 */

#include "driver.h"

static PDEVICE_OBJECT ExfatControl;

static IO_COMPLETION_ROUTINE ExfatDiskComplete;

static NTSTATUS NTAPI
ExfatDiskComplete(PDEVICE_OBJECT Device, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(Irp);

    KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
ExfatDiskRequest(EXFAT_VCB *Vcb, ULONG Major, ULONGLONG Offset, ULONG Length, PVOID Data)
{
    PIO_STACK_LOCATION Stack;
    KEVENT Event;
    NTSTATUS Status;
    PIRP Irp;

    Irp = IoAllocateIrp(Vcb->Storage->StackSize, FALSE);
    if (!Irp)
        return STATUS_INSUFFICIENT_RESOURCES;
    Irp->Tail.Overlay.Thread = PsGetCurrentThread();
    Stack = IoGetNextIrpStackLocation(Irp);
    Stack->MajorFunction = (UCHAR)Major;
    if (Vcb->Override)
        Stack->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
    if (Length)
    {
        Stack->Parameters.Read.ByteOffset.QuadPart = Offset;
        Stack->Parameters.Read.Length = Length;
        if (Vcb->Storage->Flags & DO_BUFFERED_IO)
        {
            Irp->AssociatedIrp.SystemBuffer = Data;
            Irp->Flags |= IRP_BUFFERED_IO;
        }
        else if (Vcb->Storage->Flags & DO_DIRECT_IO)
        {
            /* Volume buffers are nonpaged and the caller's MDL already pins file data. */
            if (!IoAllocateMdl(Data, Length, FALSE, FALSE, Irp))
            {
                IoFreeIrp(Irp);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            MmBuildMdlForNonPagedPool(Irp->MdlAddress);
        }
        else
            Irp->UserBuffer = Data;
    }

    /* Paging I/O can run at APC_LEVEL and cannot wait for a completion APC. */
    KeInitializeEvent(&Event, NotificationEvent, FALSE);
    IoSetCompletionRoutine(Irp, ExfatDiskComplete, &Event, TRUE, TRUE, TRUE);
    Status = IoCallDriver(Vcb->Storage, Irp);
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(&Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }
    if (NT_SUCCESS(Status) && Length && Irp->IoStatus.Information != Length)
        Status = STATUS_DEVICE_DATA_ERROR;

    if (Irp->MdlAddress)
        IoFreeMdl(Irp->MdlAddress);
    IoFreeIrp(Irp);
    return Status;
}

NTSTATUS
ExfatTransfer(EXFAT_VOLUME *V, BOOLEAN Write, ULONGLONG Offset, ULONG Length, PVOID Buffer)
{
    EXFAT_VCB *Vcb = CONTAINING_RECORD(V, EXFAT_VCB, Volume);
    ULONG Major = Write ? IRP_MJ_WRITE : IRP_MJ_READ;
    ULONG Chunk;
    UCHAR *Data = Buffer;

    if (!Vcb->ForceBounce && !((ULONG_PTR)Data & Vcb->Storage->AlignmentRequirement))
        return ExfatDiskRequest(Vcb, Major, Offset, Length, Data);

    while (Length)
    {
        Chunk = min(Length, PAGE_SIZE);
        if (Write)
            RtlCopyMemory(Vcb->Bounce, Data, Chunk);
        EXFAT_TRY(ExfatDiskRequest(Vcb, Major, Offset, Chunk, Vcb->Bounce));
        if (!Write)
            RtlCopyMemory(Data, Vcb->Bounce, Chunk);
        Offset += Chunk;
        Data += Chunk;
        Length -= Chunk;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatSync(EXFAT_VOLUME *V)
{
    EXFAT_VCB *Vcb = CONTAINING_RECORD(V, EXFAT_VCB, Volume);
    NTSTATUS Status = ExfatDiskRequest(Vcb, IRP_MJ_FLUSH_BUFFERS, 0, 0, NULL);

    if (Status == STATUS_INVALID_DEVICE_REQUEST || Status == STATUS_NOT_SUPPORTED)
        return STATUS_SUCCESS;
    return Status;
}

static NTSTATUS
ExfatMountDevice(PDRIVER_OBJECT Driver, PIO_STACK_LOCATION Stack)
{
    PDEVICE_OBJECT Storage = Stack->Parameters.MountVolume.DeviceObject, Device;
    PVPB Vpb = Stack->Parameters.MountVolume.Vpb;
    EXFAT_VCB *Vcb;
    NTSTATUS Status;

    Vcb = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Vcb), TAG_EXFAT);
    if (!Vcb)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Vcb, sizeof(*Vcb));
    Vcb->Bounce = ExAllocatePoolWithTag(NonPagedPool, PAGE_SIZE, TAG_EXFAT);
    if (!Vcb->Bounce)
    {
        ExFreePoolWithTag(Vcb, TAG_EXFAT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Vcb->Storage = Storage;
    Vcb->Override = TRUE;
    Status = ExfatMount(&Vcb->Volume, Storage->SectorSize ? Storage->SectorSize : 512);
    Vcb->Override = FALSE;
    if (!NT_SUCCESS(Status))
        goto Failure;

    Vcb->SpareVpb = ExAllocatePoolWithTag(NonPagedPool, sizeof(VPB), TAG_EXFAT);
    if (!Vcb->SpareVpb)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Failure;
    }
    RtlZeroMemory(Vcb->SpareVpb, sizeof(VPB));
    Vcb->SpareVpb->Type = IO_TYPE_VPB;
    Vcb->SpareVpb->Size = sizeof(VPB);
    Vcb->SpareVpb->RealDevice = Vpb->RealDevice;

    Status = IoCreateDevice(
        Driver, sizeof(EXFAT_VCB *), NULL, FILE_DEVICE_DISK_FILE_SYSTEM, Storage->Characteristics, FALSE, &Device);
    if (!NT_SUCCESS(Status))
        goto Failure;
    Status = ExInitializeResourceLite(&Vcb->Resource);
    if (!NT_SUCCESS(Status))
    {
        IoDeleteDevice(Device);
        goto Failure;
    }
    Vcb->Device = Device;
    *(EXFAT_VCB **)Device->DeviceExtension = Vcb;
    InitializeListHead(&Vcb->Files);
    ExfatInitFcb(Vcb, &Vcb->Root, &Vcb->Volume.Root);
    ExfatInitFcb(Vcb, &Vcb->Raw, NULL);
    Device->StackSize = Storage->StackSize + 1;
    Device->SectorSize = (USHORT)Vcb->Volume.SectorSize;
    Device->AlignmentRequirement = Storage->AlignmentRequirement;
    Device->Flags |= DO_DIRECT_IO;
    Status = IoRegisterShutdownNotification(Device);
    if (!NT_SUCCESS(Status))
    {
        ExDeleteResourceLite(&Vcb->Resource);
        IoDeleteDevice(Device);
        goto Failure;
    }
    Device->Vpb = Vpb;
    Vpb->DeviceObject = Device;
    Vpb->SerialNumber = Vcb->Volume.Serial;
    Vpb->VolumeLabelLength = Vcb->Volume.LabelLength * sizeof(WCHAR);
    RtlCopyMemory(Vpb->VolumeLabel, Vcb->Volume.Label, Vpb->VolumeLabelLength);
    Device->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;

Failure:
    if (Vcb->SpareVpb)
        ExFreePoolWithTag(Vcb->SpareVpb, TAG_EXFAT);
    ExFreePoolWithTag(Vcb->Bounce, TAG_EXFAT);
    ExFreePoolWithTag(Vcb, TAG_EXFAT);
    return Status;
}

VOID
ExfatUnlockVolume(EXFAT_VCB *Vcb)
{
    KIRQL Irql;

    IoAcquireVpbSpinLock(&Irql);
    Vcb->Device->Vpb->Flags &= ~VPB_LOCKED;
    IoReleaseVpbSpinLock(Irql);
    Vcb->LockOwner = NULL;
}

static VOID
ExfatDetachVolume(EXFAT_VCB *Vcb)
{
    PVPB Vpb = Vcb->Device->Vpb;
    KIRQL Irql;

    Vcb->Dismounted = TRUE;
    Vcb->DismountOwner = NULL;
    IoUnregisterShutdownNotification(Vcb->Device);
    ExfatPurgeImages(Vcb);

    /* Keep the old VPB pointing to this volume for outstanding file objects. */
    IoAcquireVpbSpinLock(&Irql);
    if (Vpb->RealDevice->Vpb == Vpb)
    {
        Vcb->SpareVpb->Flags = Vpb->Flags & VPB_REMOVE_PENDING;
        Vpb->RealDevice->Vpb = Vcb->SpareVpb;
        Vcb->SpareVpb = NULL;
    }
    Vpb->Flags &= ~(VPB_MOUNTED | VPB_LOCKED);
    Vpb->Flags |= VPB_PERSISTENT;
    IoReleaseVpbSpinLock(Irql);

    /* File objects can outlive the storage stack after surprise removal. */
    ObDereferenceObject(Vcb->Storage);
    Vcb->Storage = NULL;
}

static VOID
ExfatReleaseVolume(EXFAT_VCB *Vcb, BOOLEAN FailedCreate)
{
    PDEVICE_OBJECT Device = Vcb->Device;
    PVPB Vpb = Device->Vpb;
    KIRQL Irql;

    /* The I/O manager drops the VPB reference before CLOSE, but after a failed CREATE. */
    IoAcquireVpbSpinLock(&Irql);
    if (--Vcb->Requests || Vcb->Storage || Vcb->FileObjects || Vpb->ReferenceCount > FailedCreate)
    {
        IoReleaseVpbSpinLock(Irql);
        return;
    }
    *(EXFAT_VCB **)Device->DeviceExtension = NULL;
    Device->Vpb = NULL;
    Vpb->DeviceObject = NULL;
    Vpb->Flags &= ~VPB_PERSISTENT;
    IoReleaseVpbSpinLock(Irql);

    if (!FailedCreate)
        ExFreePool(Vpb);
    if (Vcb->SpareVpb)
        ExFreePoolWithTag(Vcb->SpareVpb, TAG_EXFAT);
    ExDeleteResourceLite(&Vcb->Resource);
    ExFreePoolWithTag(Vcb->Bounce, TAG_EXFAT);
    ExFreePoolWithTag(Vcb, TAG_EXFAT);
    IoDeleteDevice(Device);
}

static NTSTATUS
ExfatPnp(EXFAT_VCB *Vcb, PIRP Irp, UCHAR Minor)
{
    NTSTATUS Status;

    if (Minor == IRP_MN_QUERY_REMOVE_DEVICE)
    {
        ExfatPurgeImages(Vcb);
        if (Vcb->FileObjects)
            return STATUS_DEVICE_BUSY;
        EXFAT_TRY(ExfatFlush(&Vcb->Volume));
    }
    if (!IoForwardIrpSynchronously(Vcb->Storage, Irp))
        return STATUS_INSUFFICIENT_RESOURCES;
    Status = Irp->IoStatus.Status;
    if (Minor == IRP_MN_SURPRISE_REMOVAL || Minor == IRP_MN_REMOVE_DEVICE ||
        (Minor == IRP_MN_QUERY_REMOVE_DEVICE && NT_SUCCESS(Status)))
        ExfatDetachVolume(Vcb);
    return Status;
}

static NTSTATUS
ExfatFsControl(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    PFILE_OBJECT File = Stack->FileObject;
    EXFAT_VOLUME *V = &Vcb->Volume;
    NTSTATUS Status;
    KIRQL Irql;

    if (Stack->MinorFunction == IRP_MN_VERIFY_VOLUME)
    {
        Vcb->Override = TRUE;
        Status = ExfatTransfer(V, FALSE, 0, V->SectorSize, V->Sector);
        Vcb->Override = FALSE;
        if (!NT_SUCCESS(Status))
            return Status;
        if (memcmp(V->Sector + 3, "EXFAT   ", 8) || ExfatGet32(V->Sector + 100) != V->Serial)
            return STATUS_WRONG_VOLUME;
        V->DirectoryCache.Offset = V->BitmapCache.Offset = V->FatCache.Offset = 0;
        V->Free = EXFAT_EOC;
        Vcb->Device->Vpb->RealDevice->Flags &= ~DO_VERIFY_VOLUME;
        return STATUS_SUCCESS;
    }
    if (Stack->MinorFunction != IRP_MN_USER_FS_REQUEST && Stack->MinorFunction != IRP_MN_KERNEL_CALL)
        return STATUS_INVALID_DEVICE_REQUEST;

    switch (Stack->Parameters.FileSystemControl.FsControlCode)
    {
        case FSCTL_IS_VOLUME_MOUNTED:
            return STATUS_SUCCESS;
        case FSCTL_IS_VOLUME_DIRTY:
            if (Stack->Parameters.FileSystemControl.OutputBufferLength < sizeof(ULONG))
                return STATUS_BUFFER_TOO_SMALL;
            *(PULONG)Irp->AssociatedIrp.SystemBuffer = V->WasDirty || V->Dirty ? VOLUME_IS_DIRTY : 0;
            Irp->IoStatus.Information = sizeof(ULONG);
            return STATUS_SUCCESS;
        case FSCTL_LOCK_VOLUME:
            if (!File || File->FsContext != &Vcb->Raw || Vcb->Handles != 1 || Vcb->LockOwner)
                return STATUS_ACCESS_DENIED;
            ExfatPurgeImages(Vcb);
            if (Vcb->FileObjects != 1)
                return STATUS_ACCESS_DENIED;
            EXFAT_TRY(ExfatFlush(V));
            Vcb->LockOwner = File;
            IoAcquireVpbSpinLock(&Irql);
            Vcb->Device->Vpb->Flags |= VPB_LOCKED;
            IoReleaseVpbSpinLock(Irql);
            return STATUS_SUCCESS;
        case FSCTL_UNLOCK_VOLUME:
            if (!File || File != Vcb->LockOwner)
                return STATUS_NOT_LOCKED;
            ExfatUnlockVolume(Vcb);
            return STATUS_SUCCESS;
        case FSCTL_DISMOUNT_VOLUME:
            if (!File || File->FsContext != &Vcb->Raw || (Vcb->LockOwner && Vcb->LockOwner != File))
                return STATUS_ACCESS_DENIED;
            EXFAT_TRY(ExfatFlush(V));
            Vcb->Dismounted = TRUE;
            Vcb->DismountOwner = File;
            return STATUS_SUCCESS;
        default:
            return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS
ExfatVolumeInfo(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    EXFAT_VOLUME *V = &Vcb->Volume;
    ULONG Length = Stack->Parameters.QueryVolume.Length, Size, Bytes, Free;
    PVOID Buffer = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS Status = STATUS_SUCCESS;
    static const WCHAR Name[] = L"exFAT";

    if (!Buffer)
        return STATUS_BUFFER_TOO_SMALL;
    switch (Stack->Parameters.QueryVolume.FsInformationClass)
    {
        case FileFsVolumeInformation:
        {
            PFILE_FS_VOLUME_INFORMATION Info = Buffer;
            Size = FIELD_OFFSET(FILE_FS_VOLUME_INFORMATION, VolumeLabel);
            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            RtlZeroMemory(Info, Size);
            Info->VolumeSerialNumber = V->Serial;
            Info->VolumeLabelLength = V->LabelLength * sizeof(WCHAR);
            Bytes = min(Length - Size, Info->VolumeLabelLength);
            if (Bytes < Info->VolumeLabelLength)
                Status = STATUS_BUFFER_OVERFLOW;
            RtlCopyMemory(Info->VolumeLabel, V->Label, Bytes);
            Size += Bytes;
            break;
        }
        case FileFsAttributeInformation:
        {
            PFILE_FS_ATTRIBUTE_INFORMATION Info = Buffer;
            Size = FIELD_OFFSET(FILE_FS_ATTRIBUTE_INFORMATION, FileSystemName);
            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            Info->FileSystemAttributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
            if (V->ReadOnly)
                Info->FileSystemAttributes |= FILE_READ_ONLY_VOLUME;
            Info->MaximumComponentNameLength = 255;
            Info->FileSystemNameLength = sizeof(Name) - sizeof(WCHAR);
            Bytes = min(Length - Size, Info->FileSystemNameLength);
            if (Bytes < Info->FileSystemNameLength)
                Status = STATUS_BUFFER_OVERFLOW;
            RtlCopyMemory(Info->FileSystemName, Name, Bytes);
            Size += Bytes;
            break;
        }
        case FileFsDeviceInformation:
        {
            PFILE_FS_DEVICE_INFORMATION Info = Buffer;
            Size = sizeof(*Info);
            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            Info->DeviceType = FILE_DEVICE_DISK;
            Info->Characteristics = Vcb->Storage->Characteristics;
            break;
        }
        case FileFsSizeInformation:
        {
            PFILE_FS_SIZE_INFORMATION Info = Buffer;
            Size = sizeof(*Info);
            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            EXFAT_TRY(ExfatFreeCount(V, &Free));
            Info->TotalAllocationUnits.QuadPart = V->Clusters;
            Info->AvailableAllocationUnits.QuadPart = Free;
            Info->SectorsPerAllocationUnit = V->ClusterSize / V->SectorSize;
            Info->BytesPerSector = V->SectorSize;
            break;
        }
        case FileFsFullSizeInformation:
        {
            PFILE_FS_FULL_SIZE_INFORMATION Info = Buffer;
            Size = sizeof(*Info);
            if (Length < Size)
                return STATUS_BUFFER_TOO_SMALL;
            EXFAT_TRY(ExfatFreeCount(V, &Free));
            Info->TotalAllocationUnits.QuadPart = V->Clusters;
            Info->CallerAvailableAllocationUnits.QuadPart = Free;
            Info->ActualAvailableAllocationUnits.QuadPart = Free;
            Info->SectorsPerAllocationUnit = V->ClusterSize / V->SectorSize;
            Info->BytesPerSector = V->SectorSize;
            break;
        }
        default:
            return STATUS_INVALID_INFO_CLASS;
    }
    Irp->IoStatus.Information = Size;
    return Status;
}

static NTSTATUS
ExfatVolumeRequest(EXFAT_VCB *Vcb, PIRP Irp, PIO_STACK_LOCATION Stack)
{
    UCHAR Major = Stack->MajorFunction;
    NTSTATUS Status;

    if (Major == IRP_MJ_CLOSE || Major == IRP_MJ_CLEANUP)
    {
        Status = ExfatFileRequest(Vcb, Irp, Stack);
        if (Major == IRP_MJ_CLEANUP && Vcb->DismountOwner && Vcb->DismountOwner == Stack->FileObject)
            ExfatDetachVolume(Vcb);
        return Status;
    }
    if (Major == IRP_MJ_PNP && Vcb->Storage)
        return ExfatPnp(Vcb, Irp, Stack->MinorFunction);
    if (Vcb->Dismounted)
    {
        if (Major == IRP_MJ_FILE_SYSTEM_CONTROL && Stack->MinorFunction == IRP_MN_USER_FS_REQUEST &&
            Stack->Parameters.FileSystemControl.FsControlCode == FSCTL_UNLOCK_VOLUME)
            return ExfatFsControl(Vcb, Irp, Stack);
        return STATUS_VOLUME_DISMOUNTED;
    }
    switch (Major)
    {
        case IRP_MJ_FILE_SYSTEM_CONTROL:
            return ExfatFsControl(Vcb, Irp, Stack);
        case IRP_MJ_FLUSH_BUFFERS:
        case IRP_MJ_SHUTDOWN:
            return ExfatFlush(&Vcb->Volume);
        case IRP_MJ_QUERY_VOLUME_INFORMATION:
            return ExfatVolumeInfo(Vcb, Irp, Stack);
        default:
            return ExfatFileRequest(Vcb, Irp, Stack);
    }
}

static DRIVER_DISPATCH ExfatDispatch;

static NTSTATUS NTAPI
ExfatDispatch(PDEVICE_OBJECT Device, PIRP Irp)
{
    PIO_STACK_LOCATION Stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS Status;
    EXFAT_VCB *Vcb;
    PDEVICE_OBJECT Storage = NULL;
    KIRQL Irql;

    if (Stack->MajorFunction != IRP_MJ_PNP)
        Irp->IoStatus.Information = 0;
    FsRtlEnterFileSystem();
    if (Device == ExfatControl)
    {
        if (Stack->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL && Stack->MinorFunction == IRP_MN_MOUNT_VOLUME)
            Status = ExfatMountDevice(Device->DriverObject, Stack);
        else if (
            Stack->MajorFunction == IRP_MJ_CREATE || Stack->MajorFunction == IRP_MJ_CLOSE ||
            Stack->MajorFunction == IRP_MJ_CLEANUP)
            Status = STATUS_SUCCESS;
        else
            Status = STATUS_INVALID_DEVICE_REQUEST;
    }
    else
    {
        IoAcquireVpbSpinLock(&Irql);
        Vcb = *(EXFAT_VCB **)Device->DeviceExtension;
        if (Vcb)
            Vcb->Requests++;
        IoReleaseVpbSpinLock(Irql);
        if (!Vcb)
            Status = STATUS_VOLUME_DISMOUNTED;
        else
        {
            ExAcquireResourceExclusiveLite(&Vcb->Resource, TRUE);
            if (Stack->MajorFunction == IRP_MJ_DEVICE_CONTROL && Stack->FileObject &&
                Stack->FileObject->FsContext == &Vcb->Raw &&
                (!Vcb->Dismounted || Vcb->DismountOwner == Stack->FileObject))
            {
                Storage = Vcb->Storage;
                ObReferenceObject(Storage);
                Status = STATUS_SUCCESS;
            }
            else
                Status = ExfatVolumeRequest(Vcb, Irp, Stack);
            ExReleaseResourceLite(&Vcb->Resource);
            ExfatReleaseVolume(Vcb, Stack->MajorFunction == IRP_MJ_CREATE && !NT_SUCCESS(Status));
        }
    }
    FsRtlExitFileSystem();
    if (Storage)
    {
        IoSkipCurrentIrpStackLocation(Irp);
        Status = IoCallDriver(Storage, Irp);
        ObDereferenceObject(Storage);
        return Status;
    }
    Irp->IoStatus.Status = Status;
    IoCompleteRequest(Irp, IO_DISK_INCREMENT);
    return Status;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT Driver, PUNICODE_STRING RegistryPath)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\FileSystem\\ExFatFileSystem");
    ULONG i;
    static const UCHAR Functions[] = {
        IRP_MJ_CREATE,
        IRP_MJ_CLOSE,
        IRP_MJ_CLEANUP,
        IRP_MJ_READ,
        IRP_MJ_WRITE,
        IRP_MJ_DIRECTORY_CONTROL,
        IRP_MJ_FILE_SYSTEM_CONTROL,
        IRP_MJ_DEVICE_CONTROL,
        IRP_MJ_QUERY_INFORMATION,
        IRP_MJ_SET_INFORMATION,
        IRP_MJ_QUERY_VOLUME_INFORMATION,
        IRP_MJ_FLUSH_BUFFERS,
        IRP_MJ_SHUTDOWN,
        IRP_MJ_PNP};

    UNREFERENCED_PARAMETER(RegistryPath);
    EXFAT_TRY(IoCreateDevice(Driver, 0, &Name, FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &ExfatControl));
    for (i = 0; i < RTL_NUMBER_OF(Functions); i++)
        Driver->MajorFunction[Functions[i]] = ExfatDispatch;
    ExfatControl->Flags &= ~DO_DEVICE_INITIALIZING;
    IoRegisterFileSystem(ExfatControl);
    return STATUS_SUCCESS;
}
