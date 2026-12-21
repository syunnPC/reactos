/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <activation.h>
#include <winstring.h>

static HRESULT getIids(REFIID id, ULONG *count, IID **ids)
{
    if (!count || !ids)
        return E_POINTER;
    *count = 0;
    if (!(*ids = (IID *)CoTaskMemAlloc(sizeof(IID))))
        return E_OUTOFMEMORY;
    **ids = id;
    *count = 1;
    return S_OK;
}

#define INSPECTABLE(id, name) \
    STDMETHOD(GetIids)(ULONG *count, IID **ids) override { return getIids(id, count, ids); } \
    STDMETHOD(GetRuntimeClassName)(HSTRING *out) override \
    { \
        return WindowsCreateString(name, ARRAYSIZE(name) - 1, out); \
    } \
    STDMETHOD(GetTrustLevel)(TrustLevel *out) override \
    { \
        if (!out) return E_POINTER; \
        *out = BaseTrust; \
        return S_OK; \
    }
