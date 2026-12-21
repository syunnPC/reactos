/*
 * ErrorInfo API
 *
 * Copyright 2000 Patrik Stridvall, Juergen Schmied
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#define COBJMACROS
#define WINOLEAUTAPI

#include "oleauto.h"
#include "roerrorapi.h"
#include "winstring.h"

#include "combase_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(ole);

static LONG reporting_flags;

static const GUID language_info_id =
    {0x04a2dbf3,0xdf83,0x116c,{0x09,0x46,0x08,0x12,0xab,0xf6,0xe0,0x7d}};

struct language_info
{
    const struct language_info_vtbl *lpVtbl;
};

struct language_info_vtbl
{
    HRESULT (WINAPI *QueryInterface)(struct language_info *, REFIID, void **);
    ULONG (WINAPI *AddRef)(struct language_info *);
    ULONG (WINAPI *Release)(struct language_info *);
    HRESULT (WINAPI *GetLanguageException)(struct language_info *, IUnknown **);
};

struct error_info
{
    IErrorInfo IErrorInfo_iface;
    ICreateErrorInfo ICreateErrorInfo_iface;
    ISupportErrorInfo ISupportErrorInfo_iface;
    IRestrictedErrorInfo IRestrictedErrorInfo_iface;
    struct language_info language;
    IUnknown *exception;
    HRESULT error;
    LONG refcount;

    GUID guid;
    WCHAR *source;
    WCHAR *description;
    WCHAR *help_file;
    DWORD help_context;
};

static struct error_info *impl_from_IErrorInfo(IErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error_info, IErrorInfo_iface);
}

static struct error_info *impl_from_ICreateErrorInfo(ICreateErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error_info, ICreateErrorInfo_iface);
}

static struct error_info *impl_from_ISupportErrorInfo(ISupportErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error_info, ISupportErrorInfo_iface);
}

static HRESULT WINAPI errorinfo_QueryInterface(IErrorInfo *iface, REFIID riid, void **obj)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %s, %p.\n", iface, debugstr_guid(riid), obj);

    *obj = NULL;

    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IErrorInfo))
    {
        *obj = &error_info->IErrorInfo_iface;
    }
    else if (FAILED(error_info->error) && IsEqualIID(riid, &IID_IRestrictedErrorInfo))
    {
        *obj = &error_info->IRestrictedErrorInfo_iface;
    }
    else if (error_info->exception && IsEqualIID(riid, &language_info_id))
    {
        *obj = &error_info->language;
    }
    else if (IsEqualIID(riid, &IID_ICreateErrorInfo))
    {
        *obj = &error_info->ICreateErrorInfo_iface;
    }
    else if (IsEqualIID(riid, &IID_ISupportErrorInfo))
    {
        *obj = &error_info->ISupportErrorInfo_iface;
    }

    if (*obj)
    {
        IUnknown_AddRef((IUnknown *)*obj);
        return S_OK;
    }

    WARN("Unsupported interface %s.\n", debugstr_guid(riid));
    return E_NOINTERFACE;
}

static ULONG WINAPI errorinfo_AddRef(IErrorInfo *iface)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);
    ULONG refcount = InterlockedIncrement(&error_info->refcount);

    TRACE("%p, refcount %lu.\n", iface, refcount);

    return refcount;
}

static ULONG WINAPI errorinfo_Release(IErrorInfo *iface)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);
    ULONG refcount = InterlockedDecrement(&error_info->refcount);

    TRACE("%p, refcount %lu.\n", iface, refcount);

    if (!refcount)
    {
        if (error_info->exception)
            IUnknown_Release(error_info->exception);
        free(error_info->source);
        free(error_info->description);
        free(error_info->help_file);
        free(error_info);
    }

    return refcount;
}

static HRESULT WINAPI errorinfo_GetGUID(IErrorInfo *iface, GUID *guid)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %p.\n", iface, guid);

    if (!guid) return E_INVALIDARG;
    *guid = error_info->guid;
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetSource(IErrorInfo* iface, BSTR *source)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %p.\n", iface, source);

    if (!source)
        return E_INVALIDARG;
    *source = SysAllocString(error_info->source);
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetDescription(IErrorInfo *iface, BSTR *description)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %p.\n", iface, description);

    if (!description)
        return E_INVALIDARG;
    *description = SysAllocString(error_info->description);
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetHelpFile(IErrorInfo *iface, BSTR *helpfile)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %p.\n", iface, helpfile);

    if (!helpfile)
        return E_INVALIDARG;
    *helpfile = SysAllocString(error_info->help_file);
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetHelpContext(IErrorInfo *iface, DWORD *help_context)
{
    struct error_info *error_info = impl_from_IErrorInfo(iface);

    TRACE("%p, %p.\n", iface, help_context);

    if (!help_context)
        return E_INVALIDARG;
    *help_context = error_info->help_context;

    return S_OK;
}

static const IErrorInfoVtbl errorinfo_vtbl =
{
    errorinfo_QueryInterface,
    errorinfo_AddRef,
    errorinfo_Release,
    errorinfo_GetGUID,
    errorinfo_GetSource,
    errorinfo_GetDescription,
    errorinfo_GetHelpFile,
    errorinfo_GetHelpContext
};

static HRESULT WINAPI create_errorinfo_QueryInterface(ICreateErrorInfo *iface, REFIID riid, void **obj)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);
    return IErrorInfo_QueryInterface(&error_info->IErrorInfo_iface, riid, obj);
}

static ULONG WINAPI create_errorinfo_AddRef(ICreateErrorInfo *iface)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);
    return IErrorInfo_AddRef(&error_info->IErrorInfo_iface);
}

static ULONG WINAPI create_errorinfo_Release(ICreateErrorInfo *iface)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);
    return IErrorInfo_Release(&error_info->IErrorInfo_iface);
}

static HRESULT WINAPI create_errorinfo_SetGUID(ICreateErrorInfo *iface, REFGUID guid)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);

    TRACE("%p, %s.\n", iface, debugstr_guid(guid));

    error_info->guid = *guid;

    return S_OK;
}

static HRESULT WINAPI create_errorinfo_SetSource(ICreateErrorInfo *iface, LPOLESTR source)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);

    TRACE("%p, %s.\n", iface, debugstr_w(source));

    free(error_info->source);
    error_info->source = wcsdup(source);

    return S_OK;
}

static HRESULT WINAPI create_errorinfo_SetDescription(ICreateErrorInfo *iface, LPOLESTR description)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);

    TRACE("%p, %s.\n", iface, debugstr_w(description));

    free(error_info->description);
    error_info->description = wcsdup(description);

    return S_OK;
}

static HRESULT WINAPI create_errorinfo_SetHelpFile(ICreateErrorInfo *iface, LPOLESTR helpfile)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);

    TRACE("%p, %s.\n", iface, debugstr_w(helpfile));

    free(error_info->help_file);
    error_info->help_file = wcsdup(helpfile);

    return S_OK;
}

static HRESULT WINAPI create_errorinfo_SetHelpContext(ICreateErrorInfo *iface, DWORD help_context)
{
    struct error_info *error_info = impl_from_ICreateErrorInfo(iface);

    TRACE("%p, %#lx.\n", iface, help_context);

    error_info->help_context = help_context;

    return S_OK;
}

static const ICreateErrorInfoVtbl create_errorinfo_vtbl =
{
    create_errorinfo_QueryInterface,
    create_errorinfo_AddRef,
    create_errorinfo_Release,
    create_errorinfo_SetGUID,
    create_errorinfo_SetSource,
    create_errorinfo_SetDescription,
    create_errorinfo_SetHelpFile,
    create_errorinfo_SetHelpContext
};

static HRESULT WINAPI support_errorinfo_QueryInterface(ISupportErrorInfo *iface, REFIID riid, void **obj)
{
    struct error_info *error_info = impl_from_ISupportErrorInfo(iface);
    return IErrorInfo_QueryInterface(&error_info->IErrorInfo_iface, riid, obj);
}

static ULONG WINAPI support_errorinfo_AddRef(ISupportErrorInfo *iface)
{
    struct error_info *error_info = impl_from_ISupportErrorInfo(iface);
    return IErrorInfo_AddRef(&error_info->IErrorInfo_iface);
}

static ULONG WINAPI support_errorinfo_Release(ISupportErrorInfo *iface)
{
    struct error_info *error_info = impl_from_ISupportErrorInfo(iface);
    return IErrorInfo_Release(&error_info->IErrorInfo_iface);
}

static HRESULT WINAPI support_errorinfo_InterfaceSupportsErrorInfo(ISupportErrorInfo *iface, REFIID riid)
{
    struct error_info *error_info = impl_from_ISupportErrorInfo(iface);

    TRACE("%p, %s.\n", iface, debugstr_guid(riid));

    return IsEqualIID(riid, &error_info->guid) ? S_OK : S_FALSE;
}

static const ISupportErrorInfoVtbl support_errorinfo_vtbl =
{
    support_errorinfo_QueryInterface,
    support_errorinfo_AddRef,
    support_errorinfo_Release,
    support_errorinfo_InterfaceSupportsErrorInfo
};

/***********************************************************************
 *                CreateErrorInfo (combase.@)
 */
HRESULT WINAPI CreateErrorInfo(ICreateErrorInfo **ret)
{
    struct error_info *error_info;

    TRACE("%p.\n", ret);

    if (!ret) return E_INVALIDARG;

    if (!(error_info = calloc(1, sizeof(*error_info))))
        return E_OUTOFMEMORY;

    error_info->IErrorInfo_iface.lpVtbl = &errorinfo_vtbl;
    error_info->ICreateErrorInfo_iface.lpVtbl = &create_errorinfo_vtbl;
    error_info->ISupportErrorInfo_iface.lpVtbl = &support_errorinfo_vtbl;
    error_info->refcount = 1;
    error_info->source = NULL;
    error_info->description = NULL;
    error_info->help_file = NULL;
    error_info->help_context = 0;

    *ret = &error_info->ICreateErrorInfo_iface;

    return S_OK;
}

/***********************************************************************
 *                GetErrorInfo    (combase.@)
 */
HRESULT WINAPI GetErrorInfo(ULONG reserved, IErrorInfo **error_info)
{
    struct tlsdata *tlsdata;
    HRESULT hr;

    TRACE("%lu, %p\n", reserved, error_info);

    if (reserved || !error_info)
        return E_INVALIDARG;

    if (FAILED(hr = com_get_tlsdata(&tlsdata)))
        return hr;

    if (!tlsdata->errorinfo)
    {
        *error_info = NULL;
        return S_FALSE;
    }

    *error_info = tlsdata->errorinfo;
    tlsdata->errorinfo = NULL;

    return S_OK;
}

/***********************************************************************
 *               SetErrorInfo    (combase.@)
 */
HRESULT WINAPI SetErrorInfo(ULONG reserved, IErrorInfo *error_info)
{
    struct tlsdata *tlsdata;
    HRESULT hr;

    TRACE("%lu, %p\n", reserved, error_info);

    if (reserved)
        return E_INVALIDARG;

    if (FAILED(hr = com_get_tlsdata(&tlsdata)))
        return hr;

    if (tlsdata->errorinfo)
        IErrorInfo_Release(tlsdata->errorinfo);

    tlsdata->errorinfo = error_info;
    if (error_info)
        IErrorInfo_AddRef(error_info);

    return S_OK;
}

static struct error_info *impl_from_IRestrictedErrorInfo(IRestrictedErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error_info, IRestrictedErrorInfo_iface);
}

static HRESULT WINAPI restricted_QueryInterface(IRestrictedErrorInfo *iface, REFIID iid, void **out)
{
    return errorinfo_QueryInterface(&impl_from_IRestrictedErrorInfo(iface)->IErrorInfo_iface, iid, out);
}

static ULONG WINAPI restricted_AddRef(IRestrictedErrorInfo *iface)
{
    return errorinfo_AddRef(&impl_from_IRestrictedErrorInfo(iface)->IErrorInfo_iface);
}

static ULONG WINAPI restricted_Release(IRestrictedErrorInfo *iface)
{
    return errorinfo_Release(&impl_from_IRestrictedErrorInfo(iface)->IErrorInfo_iface);
}

static HRESULT WINAPI restricted_GetErrorDetails(IRestrictedErrorInfo *iface, BSTR *description,
        HRESULT *code, BSTR *restricted, BSTR *sid)
{
    struct error_info *info = impl_from_IRestrictedErrorInfo(iface);

    if (!description || !code || !restricted || !sid)
        return E_POINTER;
    *code = info->error;
    *sid = NULL;
    *restricted = NULL;
    *description = SysAllocString(info->description);
    return info->description && !*description ? E_OUTOFMEMORY : S_OK;
}

static HRESULT WINAPI restricted_GetReference(IRestrictedErrorInfo *iface, BSTR *reference)
{
    if (!reference)
        return E_POINTER;
    *reference = NULL;
    return S_FALSE;
}

static const IRestrictedErrorInfoVtbl restricted_vtbl =
{
    restricted_QueryInterface,
    restricted_AddRef,
    restricted_Release,
    restricted_GetErrorDetails,
    restricted_GetReference,
};

static HRESULT WINAPI language_query(struct language_info *iface, REFIID iid, void **out)
{
    return errorinfo_QueryInterface(&CONTAINING_RECORD(iface, struct error_info, language)->IErrorInfo_iface, iid, out);
}

static ULONG WINAPI language_addref(struct language_info *iface)
{
    return errorinfo_AddRef(&CONTAINING_RECORD(iface, struct error_info, language)->IErrorInfo_iface);
}

static ULONG WINAPI language_release(struct language_info *iface)
{
    return errorinfo_Release(&CONTAINING_RECORD(iface, struct error_info, language)->IErrorInfo_iface);
}

static HRESULT WINAPI language_get_exception(struct language_info *iface, IUnknown **out)
{
    if (!out)
        return E_POINTER;
    *out = CONTAINING_RECORD(iface, struct error_info, language)->exception;
    IUnknown_AddRef(*out);
    return S_OK;
}

static const struct language_info_vtbl language_vtbl =
{
    language_query, language_addref, language_release, language_get_exception
};

static BOOL originate_error(HRESULT error, UINT max_len, const WCHAR *message, IUnknown *exception)
{
    struct error_info *info;
    ICreateErrorInfo *builder;
    HRESULT hr;
    UINT len = 0;

    if (SUCCEEDED(error) || (InterlockedCompareExchange(&reporting_flags, 0, 0) & RO_ERROR_REPORTING_SUPPRESSSETERRORINFO)
            || FAILED(CreateErrorInfo(&builder)))
        return FALSE;
    info = impl_from_ICreateErrorInfo(builder);
    info->IRestrictedErrorInfo_iface.lpVtbl = &restricted_vtbl;
    info->error = error;
    info->language.lpVtbl = &language_vtbl;
    if ((info->exception = exception))
        IUnknown_AddRef(exception);
    if (message)
    {
        while (len < max_len && message[len])
            ++len;
        if (!(info->description = calloc((SIZE_T)len + 1, sizeof(WCHAR))))
        {
            ICreateErrorInfo_Release(builder);
            return FALSE;
        }
        memcpy(info->description, message, len * sizeof(WCHAR));
    }
    hr = SetErrorInfo(0, &info->IErrorInfo_iface);
    ICreateErrorInfo_Release(builder);
    return SUCCEEDED(hr);
}

BOOL WINAPI RoOriginateErrorW(HRESULT error, UINT max_len, const WCHAR *message)
{
    return originate_error(error, max_len, message, NULL);
}

BOOL WINAPI RoOriginateLanguageException(HRESULT error, HSTRING message, IUnknown *exception)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);
    return originate_error(error, len, text, exception);
}

BOOL WINAPI RoOriginateError(HRESULT error, HSTRING message)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);
    return RoOriginateErrorW(error, len, text);
}

void WINAPI RoClearError(void)
{
    SetErrorInfo(0, NULL);
}

HRESULT WINAPI RoSetErrorReportingFlags(UINT32 flags)
{
    if ((flags & ~15u) || (flags & 3) == 3 || (flags & 12) == 12)
        return E_INVALIDARG;
    InterlockedExchange(&reporting_flags, flags);
    return S_OK;
}

HRESULT WINAPI RoGetErrorReportingFlags(UINT32 *flags)
{
    if (!flags)
        return E_POINTER;
    *flags = InterlockedCompareExchange(&reporting_flags, 0, 0);
    return S_OK;
}

HRESULT WINAPI RoGetMatchingRestrictedErrorInfo(HRESULT error, IRestrictedErrorInfo **out)
{
    IRestrictedErrorInfo *info;
    BSTR description = NULL, restricted = NULL, sid = NULL;
    HRESULT hr, code;

    if (!out)
        return E_POINTER;
    *out = NULL;
    if ((hr = GetRestrictedErrorInfo(&info)) != S_OK)
        return hr;
    hr = IRestrictedErrorInfo_GetErrorDetails(info, &description, &code, &restricted, &sid);
    SysFreeString(description);
    SysFreeString(restricted);
    SysFreeString(sid);
    if (SUCCEEDED(hr) && code == error)
    {
        *out = info;
        return S_OK;
    }
    IRestrictedErrorInfo_Release(info);
    return FAILED(hr) ? hr : S_FALSE;
}

BOOL WINAPI RoTransformErrorW(HRESULT old_error, HRESULT new_error, UINT len, const WCHAR *message)
{
    if (old_error == new_error || (SUCCEEDED(old_error) && SUCCEEDED(new_error)))
        return FALSE;
    if (SUCCEEDED(new_error))
        return SUCCEEDED(SetErrorInfo(0, NULL));
    return RoOriginateErrorW(new_error, len, message);
}

BOOL WINAPI RoTransformError(HRESULT old_error, HRESULT new_error, HSTRING message)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);
    return RoTransformErrorW(old_error, new_error, len, text);
}
