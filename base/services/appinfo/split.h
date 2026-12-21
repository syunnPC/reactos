/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "policy.h"

/* Keep the original primary token private. TokenLinkedToken queries only
 * return identification tokens, which cannot be used to start a process. */
static inline NTSTATUS
LuaSplitToken(PHANDLE Primary, PHANDLE Full)
{
    TOKEN_LINKED_TOKEN Link;
    HANDLE Limited;
    NTSTATUS Status;

    if (!LuaEnabled())
        return STATUS_SUCCESS;
    Status = NtFilterToken(*Primary, LUA_TOKEN, NULL, NULL, NULL, &Limited);
    if (!NT_SUCCESS(Status))
        return Status;
    Link.LinkedToken = *Primary;
    Status = NtSetInformationToken(Limited, TokenLinkedToken, &Link, sizeof(Link));
    if (!NT_SUCCESS(Status))
    {
        NtClose(Limited);
        return Status;
    }
    *Full = *Primary;
    *Primary = Limited;
    return STATUS_SUCCESS;
}
