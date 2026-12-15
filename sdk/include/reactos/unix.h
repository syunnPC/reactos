/*
 * PROJECT:     ReactOS system libraries
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Unix subsystem configuration
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define RTL_UNIX_UNMAPPED_ID 65534

/* Free the absolute DOS path with RtlFreeUnicodeString. */
NTSYSAPI
NTSTATUS
NTAPI
RtlQueryUnixRoot(
    _In_opt_ PCWSTR Subsystem,
    _Out_ PUNICODE_STRING Root);

NTSYSAPI
NTSTATUS
NTAPI
RtlQueryUnixId(
    _In_opt_ PCWSTR Subsystem,
    _In_ PSID Sid,
    _In_ BOOLEAN Group,
    _Out_ PULONG Id);

#ifdef __cplusplus
}
#endif
