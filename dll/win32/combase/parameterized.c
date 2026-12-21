/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 * PROJECT:     ReactOS WinRT support
 * PURPOSE:     WinRT parameterized type signatures and version-5 UUIDs
 */

#define COBJMACROS
#include <objbase.h>
#define _NTDEF_
#include <sha1.h>
#include <roparameterizediid.h>
#include <stdio.h>

struct signature
{
    IRoMetaDataLocator *locator;
    char *bytes;
    unsigned int used, capacity, depth;
};

struct builder
{
    IRoSimpleMetaDataBuilder iface;
    struct signature *sig;
    unsigned int arity;
};

static const IRoSimpleMetaDataBuilderVtbl builder_vtbl;

static HRESULT append(struct signature *sig, const char *text)
{
    unsigned int size = strlen(text);
    char *next;

    if (size >= UINT_MAX - sig->used)
        return E_OUTOFMEMORY;
    if (sig->used + size >= sig->capacity)
    {
        unsigned int capacity = sig->used + size + 1;
        if (capacity < UINT_MAX / 2)
            capacity *= 2;
        if (!(next = realloc(sig->bytes, capacity)))
            return E_OUTOFMEMORY;
        sig->capacity = capacity;
        sig->bytes = next;
    }
    memcpy(sig->bytes + sig->used, text, size + 1);
    sig->used += size;
    return S_OK;
}

static HRESULT append_name(struct signature *sig, const WCHAR *name)
{
    int size;
    char *text;
    HRESULT hr;

    if (!name || !*name)
        return E_INVALIDARG;
    if (!(size = WideCharToMultiByte(CP_UTF8, 0, name, -1, NULL, 0, NULL, NULL)))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!(text = malloc(size)))
        return E_OUTOFMEMORY;
    if (WideCharToMultiByte(CP_UTF8, 0, name, -1, text, size, NULL, NULL))
        hr = append(sig, text);
    else
        hr = HRESULT_FROM_WIN32(GetLastError());
    free(text);
    return hr;
}

static HRESULT append_iid(struct signature *sig, const GUID *iid)
{
    char guid[39];
    if (!iid)
        return E_INVALIDARG;
    sprintf(guid, "{%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}",
            iid->Data1, iid->Data2, iid->Data3, iid->Data4[0], iid->Data4[1], iid->Data4[2],
            iid->Data4[3], iid->Data4[4], iid->Data4[5], iid->Data4[6], iid->Data4[7]);
    return append(sig, guid);
}

#define CHECK(expr) do { HRESULT result = (expr); if (FAILED(result)) return result; } while (0)

static HRESULT append_type(struct signature *sig, UINT32 count, const WCHAR **names, UINT32 *cursor)
{
    static const struct { const WCHAR *name; const char *code; } types[] =
    {
        {L"Boolean", "b1"}, {L"UInt8", "u1"}, {L"Int16", "i2"}, {L"UInt16", "u2"},
        {L"Int32", "i4"}, {L"UInt32", "u4"}, {L"Int64", "i8"}, {L"UInt64", "u8"},
        {L"Single", "f4"}, {L"Double", "f8"}, {L"Char16", "c2"}, {L"String", "string"},
        {L"Guid", "g16"}, {L"Object", "cinterface(IInspectable)"},
        {L"IInspectable", "cinterface(IInspectable)"}
    };
    struct builder builder = {{&builder_vtbl}, sig, 0};
    unsigned int i, previous = sig->used;
    const WCHAR *name;
    HRESULT hr;

    if (!names || *cursor >= count || !(name = names[(*cursor)++]) || !*name || sig->depth >= 64)
        return E_INVALIDARG;
    for (i = 0; i < ARRAYSIZE(types); ++i)
        if (!wcscmp(name, types[i].name))
            return append(sig, types[i].code);
    ++sig->depth;
    hr = IRoMetaDataLocator_Locate(sig->locator, name, &builder.iface);
    if (SUCCEEDED(hr) && sig->used == previous)
        hr = E_INVALIDARG;
    for (i = 0; SUCCEEDED(hr) && i < builder.arity; ++i)
        if (SUCCEEDED(hr = append(sig, ";")))
            hr = append_type(sig, count, names, cursor);
    if (SUCCEEDED(hr) && builder.arity)
        hr = append(sig, ")");
    --sig->depth;
    return hr;
}

static HRESULT append_metadata(struct signature *sig, const char *kind, const WCHAR *name,
                               const GUID *iid, UINT32 count, const WCHAR **names, BOOL fields)
{
    UINT32 cursor = 0;
    CHECK(append(sig, kind));
    CHECK(append_name(sig, name));
    CHECK(append(sig, ";"));
    if (iid)
        CHECK(append_iid(sig, iid));
    else
    {
        CHECK(append_type(sig, count, names, &cursor));
        while (fields && cursor < count)
        {
            CHECK(append(sig, ";"));
            CHECK(append_type(sig, count, names, &cursor));
        }
        if (cursor != count)
            return E_INVALIDARG;
    }
    return append(sig, ")");
}

static HRESULT WINAPI set_interface(IRoSimpleMetaDataBuilder *iface, GUID iid)
{
    return append_iid(((struct builder *)iface)->sig, &iid);
}

static HRESULT WINAPI set_delegate(IRoSimpleMetaDataBuilder *iface, GUID iid)
{
    struct signature *sig = ((struct builder *)iface)->sig;
    CHECK(append(sig, "delegate("));
    CHECK(append_iid(sig, &iid));
    return append(sig, ")");
}

static HRESULT WINAPI set_group(IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                const WCHAR *default_name, const GUID *iid)
{
    return append_metadata(((struct builder *)iface)->sig, "ig(", name, iid, 1, &default_name, FALSE);
}

static HRESULT WINAPI set_group_generic(IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                        UINT32 count, const WCHAR **names)
{
    return append_metadata(((struct builder *)iface)->sig, "ig(", name, NULL, count, names, FALSE);
}

static HRESULT WINAPI set_class(IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                const WCHAR *default_name, const GUID *iid)
{
    return append_metadata(((struct builder *)iface)->sig, "rc(", name, iid, 1, &default_name, FALSE);
}

static HRESULT WINAPI set_class_generic(IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                        UINT32 count, const WCHAR **names)
{
    return append_metadata(((struct builder *)iface)->sig, "rc(", name, NULL, count, names, FALSE);
}

static HRESULT WINAPI set_struct(IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                 UINT32 count, const WCHAR **names)
{
    return append_metadata(((struct builder *)iface)->sig, "struct(", name, NULL, count, names, TRUE);
}

static HRESULT WINAPI set_enum(IRoSimpleMetaDataBuilder *iface, const WCHAR *name, const WCHAR *base)
{
    return append_metadata(((struct builder *)iface)->sig, "enum(", name, NULL, 1, &base, FALSE);
}

static HRESULT WINAPI set_generic(IRoSimpleMetaDataBuilder *iface, GUID iid, UINT32 count)
{
    struct builder *builder = (struct builder *)iface;
    if (!count)
        return E_INVALIDARG;
    builder->arity = count;
    CHECK(append(builder->sig, "pinterface("));
    return append_iid(builder->sig, &iid);
}

static const IRoSimpleMetaDataBuilderVtbl builder_vtbl =
{
    set_interface, set_delegate, set_group, set_group_generic, set_class, set_class_generic,
    set_struct, set_enum, set_generic, set_generic
};

HRESULT WINAPI RoGetParameterizedTypeInstanceIID(UINT32 count, const WCHAR **names,
        const IRoMetaDataLocator *locator, GUID *iid, ROPARAMIIDHANDLE *extra)
{
    static const BYTE namespace_id[16] =
        {0x11,0xf4,0x7a,0xd5,0x7b,0x73,0x42,0xc0,0xab,0xae,0x87,0x8b,0x1e,0x16,0xad,0xee};
    struct signature sig = {(IRoMetaDataLocator *)locator};
    UINT32 cursor = 0;
    SHA_CTX context;
    ULONG digest[5];
    BYTE *bytes = (BYTE *)digest;
    HRESULT hr;

    if (extra)
        *extra = NULL;
    if (!iid || !names || !locator)
        return E_POINTER;
    *iid = GUID_NULL;
    hr = append_type(&sig, count, names, &cursor);
    if (SUCCEEDED(hr) && (cursor != count || strncmp(sig.bytes, "pinterface(", 11)))
        hr = E_INVALIDARG;
    if (SUCCEEDED(hr))
    {
        A_SHAInit(&context);
        A_SHAUpdate(&context, namespace_id, sizeof(namespace_id));
        A_SHAUpdate(&context, (BYTE *)sig.bytes, sig.used);
        A_SHAFinal(&context, digest);
        iid->Data1 = (DWORD)bytes[0] << 24 | bytes[1] << 16 | bytes[2] << 8 | bytes[3];
        iid->Data2 = bytes[4] << 8 | bytes[5];
        iid->Data3 = 0x5000 | (bytes[6] & 15) << 8 | bytes[7];
        memcpy(iid->Data4, &bytes[8], sizeof(iid->Data4));
        iid->Data4[0] = (iid->Data4[0] & 0x3f) | 0x80;
        if (extra)
        {
            *extra = sig.bytes;
            return S_OK;
        }
    }
    free(sig.bytes);
    return hr;
}

const char *WINAPI RoParameterizedTypeExtraGetTypeSignature(ROPARAMIIDHANDLE extra)
{
    return extra;
}

void WINAPI RoFreeParameterizedTypeExtra(ROPARAMIIDHANDLE extra)
{
    free(extra);
}
