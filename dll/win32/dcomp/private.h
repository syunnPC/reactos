/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once

#include <windows.h>
#include <dcomp.h>
#include <new>
template<class T> static T smaller(T a, T b) { return a < b ? a : b; }
template<class T> static T larger(T a, T b) { return a > b ? a : b; }

template<class T>
static void replace(T *&slot, T *value)
{
    if (value)
        value->AddRef();
    T *old = slot;
    slot = value;
    if (old)
        old->Release();
}

template<class T, class I>
static HRESULT create(I **out)
{
    if (!out)
        return E_POINTER;
    *out = new(std::nothrow) T;
    return *out ? S_OK : E_OUTOFMEMORY;
}

#define REFCOUNT(type) \
    LONG refs = 1; \
    STDMETHOD_(ULONG, AddRef)() override { return InterlockedIncrement(&refs); } \
    STDMETHOD_(ULONG, Release)() override \
    { \
        ULONG count = InterlockedDecrement(&refs); \
        if (!count) delete static_cast<type *>(this); \
        return count; \
    }

#define QUERY_BEGIN(base) \
    STDMETHOD(QueryInterface)(REFIID iid, void **out) override \
    { \
        if (!out) return E_POINTER; \
        *out = NULL; \
        if (iid == IID_IUnknown) *out = static_cast<base *>(this);
#define QUERY(iface) else if (iid == IID_##iface) *out = static_cast<iface *>(this);
#define QUERY_END \
        if (!*out) return E_NOINTERFACE; \
        AddRef(); \
        return S_OK; \
    }

HRESULT createSurface(IUnknown *device, UINT width, UINT height, DXGI_FORMAT format,
                      DXGI_ALPHA_MODE alpha, bool virt, IDCompositionSurface **out);
bool supportsContent(IUnknown *content);
HRESULT getPixels(IUnknown *content, IDXGISurface **surface, DXGI_ALPHA_MODE *alpha);
