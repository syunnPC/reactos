/*
 * PROJECT:     ReactOS Environment Subsystems
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     SM session server image validation
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>

#define NTOS_MODE_USER
#include <ndk/psfuncs.h>
#include "../sbserver.h"
#include <reactos/elf/common.h>
#include <reactos/elf/reactos.h>

const USHORT SbImageType = IMAGE_SUBSYSTEM_ELF;

NTSTATUS
SbValidateImage(HANDLE Process)
{
    ELF_IMAGE_INFORMATION Image;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(Process, ProcessElfImageInformation, &Image, sizeof(Image), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Image.Type != ET_EXEC && Image.Type != ET_DYN)
        return STATUS_INVALID_IMAGE_FORMAT;
    return STATUS_SUCCESS;
}
