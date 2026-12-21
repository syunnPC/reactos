/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "private.h"
#define D3D10_NO_HELPERS
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverloaded-virtual"
#endif
#include <d2d1_1.h>
#ifdef __GNUC__
#pragma GCC diagnostic pop
#endif

class Bitmap final : public IDXGISurface1
{
    HBITMAP bitmap = NULL;
    HGDIOBJ previous = NULL;
    HDC dc = NULL;
    bool mapped = false;
    bool acquired = false;
    IUnknown *device;

public:
    DXGI_SURFACE_DESC desc;
    DWORD *bits = NULL;

    Bitmap(IUnknown *owner, UINT width, UINT height, DXGI_FORMAT format)
        : device(owner), desc{width, height, format, {1, 0}}
    {
        if (device)
            device->AddRef();
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -(LONG)height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        dc = CreateCompatibleDC(NULL);
        if (dc)
            bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
        if (bitmap)
            previous = SelectObject(dc, bitmap);
    }

    ~Bitmap()
    {
        if (previous)
            SelectObject(dc, previous);
        if (bitmap)
            DeleteObject(bitmap);
        if (dc)
            DeleteDC(dc);
        if (device)
            device->Release();
    }

    REFCOUNT(Bitmap)
    QUERY_BEGIN(IDXGISurface1)
        QUERY(IDXGIObject)
        QUERY(IDXGIDeviceSubObject)
        QUERY(IDXGISurface)
        QUERY(IDXGISurface1)
    QUERY_END

    STDMETHOD(SetPrivateData)(REFGUID, UINT, const void *) override { return E_NOTIMPL; }
    STDMETHOD(SetPrivateDataInterface)(REFGUID, const IUnknown *) override { return E_NOTIMPL; }
    STDMETHOD(GetPrivateData)(REFGUID, UINT *, void *) override { return DXGI_ERROR_NOT_FOUND; }
    STDMETHOD(GetParent)(REFIID iid, void **out) override { return GetDevice(iid, out); }
    STDMETHOD(GetDevice)(REFIID iid, void **out) override
    {
        if (!out)
            return E_POINTER;
        *out = NULL;
        return device ? device->QueryInterface(iid, out) : E_NOINTERFACE;
    }
    STDMETHOD(GetDesc)(DXGI_SURFACE_DESC *out) override
    {
        if (!out)
            return E_POINTER;
        *out = desc;
        return S_OK;
    }
    STDMETHOD(Map)(DXGI_MAPPED_RECT *rect, UINT flags) override
    {
        if (!rect || !(flags & (DXGI_MAP_READ | DXGI_MAP_WRITE)) || mapped || acquired)
            return DXGI_ERROR_INVALID_CALL;
        mapped = true;
        rect->Pitch = desc.Width * 4;
        rect->pBits = (BYTE *)bits;
        return S_OK;
    }
    STDMETHOD(Unmap)() override
    {
        if (!mapped)
            return DXGI_ERROR_INVALID_CALL;
        mapped = false;
        return S_OK;
    }
    STDMETHOD(GetDC)(BOOL, HDC *out) override
    {
        if (!out || acquired || mapped || desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return DXGI_ERROR_INVALID_CALL;
        acquired = true;
        *out = dc;
        return S_OK;
    }
    STDMETHOD(ReleaseDC)(RECT *) override
    {
        if (!acquired)
            return DXGI_ERROR_INVALID_CALL;
        GdiFlush();
        acquired = false;
        return S_OK;
    }
};

static const GUID surfaceContentId = {0xca15492a,0xbc04,0x4045,{0x93,0x89,0xa2,0xec,0x75,0xa8,0x2e,0x34}};

struct SurfaceContent : public IUnknown
{
    STDMETHOD(GetPixels)(IDXGISurface **surface, DXGI_ALPHA_MODE *mode) PURE;
};

class Surface final : public IDCompositionVirtualSurface, public SurfaceContent
{
    IUnknown *device;
    DXGI_FORMAT format;
    bool virt, drawing = false, suspended = false;

public:
    DXGI_ALPHA_MODE alpha;
    Bitmap *image = NULL;

    Surface(IUnknown *device, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha, bool virt)
        : device(device), format(format), virt(virt), alpha(alpha)
    {
        if (device)
            device->AddRef();
    }
    ~Surface()
    {
        if (image)
            image->Release();
        if (device)
            device->Release();
    }

    REFCOUNT(Surface)
    QUERY_BEGIN(IDCompositionSurface)
        QUERY(IDCompositionSurface)
        else if (virt && iid == IID_IDCompositionVirtualSurface)
            *out = static_cast<IDCompositionVirtualSurface *>(this);
        else if (iid == surfaceContentId)
            *out = static_cast<SurfaceContent *>(this);
    QUERY_END

    STDMETHOD(GetPixels)(IDXGISurface **surface, DXGI_ALPHA_MODE *mode) override
    {
        if (!image || drawing)
            return DXGI_ERROR_INVALID_CALL;
        *mode = alpha;
        *surface = image;
        image->AddRef();
        return S_OK;
    }

    STDMETHOD(Resize)(UINT width, UINT height) override
    {
        if (drawing || width > 16384 || height > 16384 || (!virt && (!width || !height)))
            return E_INVALIDARG;
        Bitmap *next = NULL;
        if (width && height)
        {
            next = new(std::nothrow) Bitmap(device, width, height, format);
            if (!next || !next->bits)
            {
                if (next)
                    next->Release();
                return E_OUTOFMEMORY;
            }
            if (image)
                for (UINT y = 0; y < smaller(height, image->desc.Height); ++y)
                    memcpy(next->bits + y * width, image->bits + y * image->desc.Width,
                           smaller(width, image->desc.Width) * sizeof(DWORD));
        }
        if (image)
            image->Release();
        image = next;
        return S_OK;
    }
    STDMETHOD(BeginDraw)(const RECT *area, REFIID iid, void **out, POINT *offset) override
    {
        if (!out || !offset)
            return E_POINTER;
        *out = NULL;
        if (!image || drawing || (virt && !area))
            return DXGI_ERROR_INVALID_CALL;
        if (area && (IsRectEmpty(area) || area->left < 0 || area->top < 0 ||
                     area->right > (LONG)image->desc.Width || area->bottom > (LONG)image->desc.Height))
            return E_INVALIDARG;
        HRESULT hr = image->QueryInterface(iid, out);
        if (SUCCEEDED(hr))
        {
            drawing = true;
            offset->x = area ? area->left : 0;
            offset->y = area ? area->top : 0;
        }
        return hr;
    }
    STDMETHOD(EndDraw)() override
    {
        if (!drawing || suspended)
            return DXGI_ERROR_INVALID_CALL;
        drawing = false;
        return S_OK;
    }
    STDMETHOD(SuspendDraw)() override
    {
        if (!drawing || suspended)
            return DXGI_ERROR_INVALID_CALL;
        suspended = true;
        return S_OK;
    }
    STDMETHOD(ResumeDraw)() override
    {
        if (!suspended)
            return DXGI_ERROR_INVALID_CALL;
        suspended = false;
        return S_OK;
    }
    STDMETHOD(Scroll)(const RECT *area, const RECT *clip, int dx, int dy) override
    {
        if (drawing || !image)
            return DXGI_ERROR_INVALID_CALL;
        RECT bounds = {0, 0, (LONG)image->desc.Width, (LONG)image->desc.Height};
        RECT src = bounds, dst;
        if (area)
            IntersectRect(&src, &src, area);
        if (dx <= -bounds.right || dx >= bounds.right || dy <= -bounds.bottom || dy >= bounds.bottom)
            return S_OK;
        dst = src;
        OffsetRect(&dst, dx, dy);
        IntersectRect(&dst, &dst, &bounds);
        if (clip)
            IntersectRect(&dst, &dst, clip);
        for (LONG i = 0; i < dst.bottom - dst.top; ++i)
        {
            LONG y = dy > 0 ? dst.bottom - 1 - i : dst.top + i;
            DWORD *row = image->bits + y * bounds.right + dst.left;
            memmove(row, row - dy * bounds.right - dx, (dst.right - dst.left) * sizeof(DWORD));
        }
        return S_OK;
    }
    STDMETHOD(Trim)(const RECT *rects, UINT count) override
    {
        if (drawing || (count && !rects))
            return E_INVALIDARG;
        if (!image)
            return S_OK;
        for (LONG y = 0; y < (LONG)image->desc.Height; ++y)
            for (LONG x = 0; x < (LONG)image->desc.Width; ++x)
            {
                POINT point = {x, y};
                UINT i = 0;
                while (i < count && !PtInRect(&rects[i], point))
                    ++i;
                if (i == count)
                    image->bits[y * image->desc.Width + x] = 0;
            }
        return S_OK;
    }
};

HRESULT createSurface(IUnknown *device, UINT width, UINT height, DXGI_FORMAT format,
                      DXGI_ALPHA_MODE alpha, bool virt, IDCompositionSurface **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if ((format != DXGI_FORMAT_B8G8R8A8_UNORM && format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
        (alpha != DXGI_ALPHA_MODE_PREMULTIPLIED && alpha != DXGI_ALPHA_MODE_IGNORE))
        return E_INVALIDARG;
    Surface *surface = new(std::nothrow) Surface(device, format, alpha, virt);
    if (!surface)
        return E_OUTOFMEMORY;
    HRESULT hr = surface->Resize(width, height);
    if (FAILED(hr))
        surface->Release();
    else
        *out = surface;
    return hr;
}

bool supportsContent(IUnknown *content)
{
    static const GUID *const interfaces[] =
    {
        &surfaceContentId, &IID_IDXGISwapChain, &IID_ID2D1Bitmap1, &IID_IDXGISurface
    };
    for (const GUID *id : interfaces)
    {
        IUnknown *object;
        if (SUCCEEDED(content->QueryInterface(*id, (void **)&object)))
        {
            object->Release();
            return true;
        }
    }
    return false;
}

HRESULT getPixels(IUnknown *content, IDXGISurface **surface, DXGI_ALPHA_MODE *alpha)
{
    SurfaceContent *source;
    if (SUCCEEDED(content->QueryInterface(surfaceContentId, (void **)&source)))
    {
        HRESULT hr = source->GetPixels(surface, alpha);
        source->Release();
        return hr;
    }
    IDXGISwapChain *chain;
    ID2D1Bitmap1 *bitmap;
    *alpha = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (SUCCEEDED(content->QueryInterface(IID_IDXGISwapChain, (void **)&chain)))
    {
        IDXGISwapChain1 *chain1;
        if (SUCCEEDED(chain->QueryInterface(IID_IDXGISwapChain1, (void **)&chain1)))
        {
            DXGI_SWAP_CHAIN_DESC1 desc;
            if (SUCCEEDED(chain1->GetDesc1(&desc)))
                *alpha = desc.AlphaMode;
            chain1->Release();
        }
        static const GUID presented = {0xdc333535, 0xaa8c, 0x47e6, {0xb5,0x6b,0xfc,0x72,0xa5,0xa6,0x54,0x5c}};
        UINT size = sizeof(*surface);
        HRESULT hr = chain->GetPrivateData(presented, &size, surface);
        if (FAILED(hr))
            hr = chain->GetBuffer(0, IID_IDXGISurface, (void **)surface);
        chain->Release();
        return hr;
    }
    if (SUCCEEDED(content->QueryInterface(IID_ID2D1Bitmap1, (void **)&bitmap)))
    {
        if (bitmap->GetPixelFormat().alphaMode == D2D1_ALPHA_MODE_IGNORE)
            *alpha = DXGI_ALPHA_MODE_IGNORE;
        HRESULT hr = bitmap->GetSurface(surface);
        bitmap->Release();
        return hr;
    }
    return content->QueryInterface(IID_IDXGISurface, (void **)surface);
}
