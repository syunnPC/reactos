/*
 * PROJECT:     ReactOS exFAT file system
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     File system driver structures
 */

#pragma once

#include "exfat.h"
#include <ntdddisk.h>

#define TAG_EXFAT 'tFxE'

typedef struct _EXFAT_FCB
{
    FSRTL_COMMON_FCB_HEADER Header;
    SECTION_OBJECT_POINTERS Sections;
    SHARE_ACCESS Share;
    LIST_ENTRY Link;
    struct _EXFAT_FCB *Parent;
    EXFAT_NODE *Node;
    ULONG References;
    ULONG Handles;
    BOOLEAN Delete;
    BOOLEAN Removed;
} EXFAT_FCB;

typedef struct _EXFAT_CCB
{
    ULONG Index;
    UNICODE_STRING Pattern;
    BOOLEAN Queried;
    BOOLEAN Delete;
} EXFAT_CCB;

typedef struct _EXFAT_VCB
{
    PDEVICE_OBJECT Device;
    PDEVICE_OBJECT Storage;
    PVPB SpareVpb;
    ERESOURCE Resource;
    EXFAT_FCB Root;
    EXFAT_FCB Raw;
    LIST_ENTRY Files;
    ULONG Requests;
    ULONG FileObjects;
    ULONG Handles;
    PFILE_OBJECT LockOwner;
    PFILE_OBJECT DismountOwner;
    BOOLEAN Dismounted;
    BOOLEAN Override;
    BOOLEAN ForceBounce;
    PVOID Bounce;
    EXFAT_VOLUME Volume;
} EXFAT_VCB;

VOID
ExfatUnlockVolume(
    EXFAT_VCB *Vcb);

VOID
ExfatPurgeImages(
    EXFAT_VCB *Vcb);

VOID
ExfatInitFcb(
    EXFAT_VCB *Vcb,
    EXFAT_FCB *Fcb,
    EXFAT_NODE *Node);

NTSTATUS
ExfatFileRequest(
    EXFAT_VCB *Vcb,
    PIRP Irp,
    PIO_STACK_LOCATION Stack);
