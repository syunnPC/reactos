/*
 * PROJECT:     ReactOS Environment Subsystems
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     SM session server image validation
 */

#pragma once

extern const USHORT SbImageType;

NTSTATUS
SbValidateImage(
    HANDLE Process);
