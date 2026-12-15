/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Translate SCSI disk requests to the NVM command set
 */

#include "nvme.h"

static
ULONG
NvmeGetBe(const UCHAR *Bytes, ULONG Length)
{
    ULONG Value = 0;
    while (Length--)
        Value = (Value << 8) | *Bytes++;
    return Value;
}

static
VOID
NvmePutBe(PUCHAR Bytes, ULONG Length, ULONGLONG Value)
{
    while (Length)
    {
        Bytes[--Length] = (UCHAR)Value;
        Value >>= 8;
    }
}

static
BOOLEAN
NvmeSense(PSCSI_REQUEST_BLOCK Srb, UCHAR Key, UCHAR Asc, UCHAR Qualifier)
{
    UCHAR Sense[18] = {0};
    ULONG Length = min(sizeof(Sense), Srb->SenseInfoBufferLength);

    Srb->SrbStatus = SRB_STATUS_ERROR;
    Srb->ScsiStatus = SCSISTAT_CHECK_CONDITION;
    Srb->DataTransferLength = 0;
    if (Srb->SenseInfoBuffer && Length >= 14 && !(Srb->SrbFlags & SRB_FLAGS_DISABLE_AUTOSENSE))
    {
        Sense[0] = 0x70;
        Sense[2] = Key;
        Sense[7] = (UCHAR)(Length - 8);
        Sense[12] = Asc;
        Sense[13] = Qualifier;
        RtlCopyMemory(Srb->SenseInfoBuffer, Sense, Length);
        Srb->SrbStatus |= SRB_STATUS_AUTOSENSE_VALID;
    }
    return FALSE;
}

VOID
NvmeError(PSCSI_REQUEST_BLOCK Srb, USHORT Status)
{
    switch (Status)
    {
        case 0x01:
            NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
            break;
        case 0x02:
            NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
            break;
        case 0x0b:
            NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x25, 0);
            break;
        case 0x80:
            NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);
            break;
        case 0x81:
            NvmeSense(Srb, SCSI_SENSE_DATA_PROTECT, 0x27, 7);
            break;
        case 0x82:
        case 0x84:
            NvmeSense(Srb, SCSI_SENSE_NOT_READY, 4, 1);
            break;
        case 0x83:
            Srb->SrbStatus = SRB_STATUS_ERROR;
            Srb->ScsiStatus = SCSISTAT_RESERVATION_CONFLICT;
            Srb->DataTransferLength = 0;
            break;
        case 0x20:
        case 0x182:
            NvmeSense(Srb, SCSI_SENSE_DATA_PROTECT, 0x27, 0);
            break;
        case 0x280:
            NvmeSense(Srb, SCSI_SENSE_MEDIUM_ERROR, 0x0c, 0);
            break;
        case 0x281:
            NvmeSense(Srb, SCSI_SENSE_MEDIUM_ERROR, 0x11, 0);
            break;
        case 0x07:
        case 0x08:
            NvmeSense(Srb, SCSI_SENSE_ABORTED_COMMAND, 0, 0);
            break;
        default:
            NvmeSense(Srb, SCSI_SENSE_HARDWARE_ERROR, 0x44, 0);
            break;
    }
}

static
BOOLEAN
NvmeReply(PNVME_ADAPTER Adapter, PSCSI_REQUEST_BLOCK Srb, const UCHAR *Data, ULONG Length, ULONG Allocation)
{
    PVOID Address;

    Length = min(Length, Allocation);
    Length = min(Length, Srb->DataTransferLength);
    if (Length)
    {
        if (!(Srb->SrbFlags & SRB_FLAGS_DATA_IN) ||
            StorPortGetSystemAddress(Adapter, Srb, &Address) != STOR_STATUS_SUCCESS)
        {
            return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
        }
        RtlCopyMemory(Address, Data, Length);
    }
    Srb->DataTransferLength = Length;
    Srb->SrbStatus = SRB_STATUS_SUCCESS;
    return FALSE;
}

static
BOOLEAN
NvmeInquiry(PNVME_ADAPTER Adapter, PSCSI_REQUEST_BLOCK Srb, PNVME_NAMESPACE Ns)
{
    UCHAR Data[96] = {0};
    ULONG Length, Allocation = NvmeGetBe(Srb->Cdb + 3, 2);
    static const UCHAR Zero[16] = {0};

    if (!(Srb->Cdb[1] & 1))
    {
        if (Srb->Cdb[2])
            return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
        Data[2] = 6;
        Data[3] = 2;
        Data[4] = sizeof(Data) - 5;
        Data[7] = 2; /* Command queueing */
        RtlCopyMemory(Data + 8, "NVMe    ", 8);
        RtlCopyMemory(Data + 16, Adapter->Model, 16);
        RtlCopyMemory(Data + 32, Adapter->Revision, 4);
        return NvmeReply(Adapter, Srb, Data, sizeof(Data), Allocation);
    }

    Data[1] = Srb->Cdb[2];
    switch (Data[1])
    {
        case 0:
            Data[4] = 0;
            Data[5] = 0x80;
            Data[6] = 0x83;
            Length = 3;
            break;
        case 0x80:
            Length = sizeof(Adapter->Serial);
            RtlCopyMemory(Data + 4, Adapter->Serial, Length);
            break;
        case 0x83:
            if (RtlCompareMemory(Ns->Nguid, Zero, 16) != 16 || RtlCompareMemory(Ns->Eui64, Zero, 8) != 8)
            {
                Data[4] = 1;
                Data[5] = 2; /* Binary EUI-64 based designator */
                Data[7] = RtlCompareMemory(Ns->Nguid, Zero, 16) == 16 ? 8 : 16;
                RtlCopyMemory(Data + 8, Data[7] == 8 ? Ns->Eui64 : Ns->Nguid, Data[7]);
            }
            else
            {
                /* T10 vendor ID followed by controller serial and NSID. */
                Data[4] = 2;
                Data[5] = 1;
                Data[7] = 36;
                RtlCopyMemory(Data + 8, "NVMe    ", 8);
                RtlCopyMemory(Data + 16, Adapter->Serial, 20);
                for (Length = 0; Length < 8; Length++)
                    Data[43 - Length] = "0123456789ABCDEF"[(Ns->Id >> (Length * 4)) & 15];
            }
            Length = 4 + Data[7];
            break;
        default:
            return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
    }

    Data[3] = (UCHAR)Length;
    return NvmeReply(Adapter, Srb, Data, Length + 4, Allocation);
}

static
BOOLEAN
NvmeModeSense(PNVME_ADAPTER Adapter, PSCSI_REQUEST_BLOCK Srb, PNVME_NAMESPACE Ns)
{
    UCHAR Data[36] = {0};
    PUCHAR Cdb = Srb->Cdb;
    BOOLEAN LongHeader = Cdb[0] == SCSIOP_MODE_SENSE10;
    ULONG Header = LongHeader ? 8 : 4;
    ULONG Allocation = LongHeader ? NvmeGetBe(Cdb + 7, 2) : Cdb[4];
    ULONG Offset = Header;
    UCHAR Page = Cdb[2] & 0x3f;

    if ((Page != 8 && Page != 0x3f) || (Cdb[2] >> 6) == 3)
        return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);

    Data[LongHeader ? 3 : 2] = (Ns->ReadOnly ? 0x80 : 0) | 0x10;
    if (!(Cdb[1] & 8))
    {
        Data[Header - 1] = 8;
        NvmePutBe(Data + Header + 5, 3, 1UL << Ns->BlockShift);
        Offset += 8;
    }
    Data[Offset] = 8;
    Data[Offset + 1] = 18;
    if (Adapter->WriteCache && (Cdb[2] >> 6) != 1)
        Data[Offset + 2] = 4;
    Offset += 20;
    Data[LongHeader ? 1 : 0] = (UCHAR)(Offset - (LongHeader ? 2 : 1));
    return NvmeReply(Adapter, Srb, Data, Offset, Allocation);
}

static
BOOLEAN
NvmeReadWrite(PNVME_ADAPTER Adapter, PNVME_REQUEST Request, PNVME_NAMESPACE Ns)
{
    PSCSI_REQUEST_BLOCK Srb = Request->Srb;
    PUCHAR Cdb = Srb->Cdb;
    ULONGLONG Start;
    ULONG Count;
    BOOLEAN Fua = !!(Cdb[1] & 8);
    BOOLEAN Write =
        Cdb[0] == SCSIOP_WRITE || Cdb[0] == SCSIOP_WRITE6 || Cdb[0] == SCSIOP_WRITE12 || Cdb[0] == SCSIOP_WRITE16;

    Request->Verify = Cdb[0] == SCSIOP_VERIFY || Cdb[0] == SCSIOP_VERIFY12 || Cdb[0] == SCSIOP_VERIFY16;
    if (Request->Verify && (Cdb[1] & 6))
        return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);

    switch (Cdb[0] >> 5)
    {
        case 0:
            Start = NvmeGetBe(Cdb + 1, 3) & 0x1fffff;
            Count = Cdb[4] ? Cdb[4] : 256;
            Fua = FALSE;
            break;
        case 1:
            Start = NvmeGetBe(Cdb + 2, 4);
            Count = NvmeGetBe(Cdb + 7, 2);
            break;
        case 5:
            Start = NvmeGetBe(Cdb + 2, 4);
            Count = NvmeGetBe(Cdb + 6, 4);
            break;
        default:
            Start = ((ULONGLONG)NvmeGetBe(Cdb + 2, 4) << 32) | NvmeGetBe(Cdb + 6, 4);
            Count = NvmeGetBe(Cdb + 10, 4);
            break;
    }

    if (!Count)
        return NvmeReply(Adapter, Srb, NULL, 0, 0);
    if (!NvmeInRange(Ns, Start, Count))
        return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);
    if (Write && Ns->ReadOnly)
        return NvmeSense(Srb, SCSI_SENSE_DATA_PROTECT, 0x27, 0);

    if (!Request->Verify)
    {
        if (Count > (NVME_TRANSFER >> Ns->BlockShift) || (Count << Ns->BlockShift) != Srb->DataTransferLength ||
            (Srb->SrbFlags & SRB_FLAGS_UNSPECIFIED_DIRECTION) != (Write ? SRB_FLAGS_DATA_OUT : SRB_FLAGS_DATA_IN))
        {
            return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
        }
    }

    Request->Command.Opcode = Write ? NVME_IO_WRITE : NVME_IO_READ;
    Request->Remaining = Count;
    NvmeSetTransfer(
        &Request->Command, Start, min(Count, Adapter->MaxTransfer >> Ns->BlockShift), Fua || Request->Verify);
    return TRUE;
}

/* TRUE means a command needs submitting, FALSE means the SRB is complete. */
BOOLEAN
NvmeTranslate(PNVME_ADAPTER Adapter, PNVME_REQUEST Request)
{
    PSCSI_REQUEST_BLOCK Srb = Request->Srb;
    PUCHAR Cdb = Srb->Cdb;
    PNVME_NAMESPACE Ns;
    UCHAR Data[32] = {0};
    ULONG Index;
    static const UCHAR CdbSizes[] = {6, 10, 10, 0, 16, 12, 0, 0};

    Srb->ScsiStatus = SCSISTAT_GOOD;
    if (Srb->PathId || Srb->TargetId || Srb->Lun >= Adapter->NamespaceCount)
    {
        Srb->DataTransferLength = 0;
        Srb->SrbStatus = SRB_STATUS_NO_DEVICE;
        return FALSE;
    }

    Ns = &Adapter->Namespaces[Srb->Lun];
    Request->Command.Nsid = Ns->Id;
    if (Srb->Function == SRB_FUNCTION_SHUTDOWN || Srb->Function == SRB_FUNCTION_FLUSH)
    {
        Request->Command.Opcode = NVME_IO_FLUSH;
        Request->Barrier = TRUE;
        return TRUE;
    }
    if (Srb->Function != SRB_FUNCTION_EXECUTE_SCSI || !Srb->CdbLength || Srb->CdbLength < CdbSizes[Cdb[0] >> 5])
    {
        Srb->DataTransferLength = 0;
        Srb->SrbStatus = SRB_STATUS_INVALID_REQUEST;
        return FALSE;
    }

    switch (Cdb[0])
    {
        case SCSIOP_INQUIRY:
            return NvmeInquiry(Adapter, Srb, Ns);
        case SCSIOP_REPORT_LUNS:
        {
            if (Cdb[2] == 1)
                return NvmeReply(Adapter, Srb, Data, 8, NvmeGetBe(Cdb + 6, 4));
            if (Cdb[2] != 0 && Cdb[2] != 2)
                return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
            NvmePutBe(Adapter->LunList, 4, Adapter->NamespaceCount * 8);
            for (Index = 0; Index < Adapter->NamespaceCount; Index++)
                Adapter->LunList[9 + 8 * Index] = (UCHAR)Index;
            return NvmeReply(Adapter, Srb, Adapter->LunList, 8 + Adapter->NamespaceCount * 8, NvmeGetBe(Cdb + 6, 4));
        }
        case SCSIOP_READ_CAPACITY:
            NvmePutBe(Data, 4, min(Ns->Blocks - 1, MAXULONG));
            NvmePutBe(Data + 4, 4, 1UL << Ns->BlockShift);
            return NvmeReply(Adapter, Srb, Data, 8, 8);
        case SCSIOP_READ_CAPACITY16:
            if ((Cdb[1] & 31) != 0x10)
                return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x24, 0);
            NvmePutBe(Data, 8, Ns->Blocks - 1);
            NvmePutBe(Data + 8, 4, 1UL << Ns->BlockShift);
            return NvmeReply(Adapter, Srb, Data, sizeof(Data), NvmeGetBe(Cdb + 10, 4));
        case SCSIOP_MODE_SENSE:
        case SCSIOP_MODE_SENSE10:
            return NvmeModeSense(Adapter, Srb, Ns);
        case SCSIOP_REQUEST_SENSE:
            Data[0] = 0x70;
            Data[7] = 10;
            return NvmeReply(Adapter, Srb, Data, 18, Cdb[4]);
        case SCSIOP_TEST_UNIT_READY:
        case SCSIOP_MEDIUM_REMOVAL:
            return NvmeReply(Adapter, Srb, NULL, 0, 0);
        case SCSIOP_START_STOP_UNIT:
            if (Cdb[4] & 1)
                return NvmeReply(Adapter, Srb, NULL, 0, 0);
            /* A non-removable namespace must be synchronized before stopping. */
            __fallthrough;
        case SCSIOP_SYNCHRONIZE_CACHE:
        case SCSIOP_SYNCHRONIZE_CACHE16:
            Request->Command.Opcode = NVME_IO_FLUSH;
            Request->Barrier = TRUE;
            return TRUE;
        case SCSIOP_READ6:
        case SCSIOP_WRITE6:
        case SCSIOP_READ:
        case SCSIOP_WRITE:
        case SCSIOP_READ12:
        case SCSIOP_WRITE12:
        case SCSIOP_READ16:
        case SCSIOP_WRITE16:
        case SCSIOP_VERIFY:
        case SCSIOP_VERIFY12:
        case SCSIOP_VERIFY16:
            return NvmeReadWrite(Adapter, Request, Ns);
        default:
            return NvmeSense(Srb, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
    }
}
