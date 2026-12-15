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

const USHORT SbImageType = IMAGE_SUBSYSTEM_POSIX_CUI;

NTSTATUS
SbValidateImage(HANDLE Process)
{
    SECTION_IMAGE_INFORMATION Image;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(Process, ProcessImageInformation, &Image, sizeof(Image), NULL);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Image.SubSystemType != SbImageType || (Image.ImageCharacteristics & IMAGE_FILE_DLL))
        return STATUS_INVALID_IMAGE_FORMAT;
    return STATUS_SUCCESS;
}
