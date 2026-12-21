/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include <initguid.h>
#include "private.h"
#include <math.h>

typedef D2D_MATRIX_3X2_F Matrix;

static const Matrix identity = {{{1, 0, 0, 1, 0, 0}}};

static Matrix multiply(const Matrix &a, const Matrix &b)
{
    Matrix c;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 2; ++j)
            c.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j];
    c.dx += b.dx;
    c.dy += b.dy;
    return c;
}

static bool invert(const Matrix &m, Matrix &result)
{
    float det = m.m11 * m.m22 - m.m12 * m.m21;
    if (!det || !_finite(det))
        return false;
    result.m11 = m.m22 / det;
    result.m12 = -m.m12 / det;
    result.m21 = -m.m21 / det;
    result.m22 = m.m11 / det;
    result.dx = -m.dx * result.m11 - m.dy * result.m21;
    result.dy = -m.dx * result.m12 - m.dy * result.m22;
    return true;
}

#define PROPERTY(name, member) \
    STDMETHOD(Set##name)(float value) override \
    { \
        if (!_finite(value)) return E_INVALIDARG; \
        this->member = value; \
        return S_OK; \
    } \
    STDMETHOD(Set##name)(IDCompositionAnimation *) override { return E_NOTIMPL; }

/* Only objects created by this compositor expose its internal interfaces. */
static const GUID transformId = {0xaef77811, 0x272b, 0x48b1, {0xa8,0xba,0x62,0xc4,0xf1,0x7d,0x3d,0x8e}};
static const GUID effectId = {0xdb962648, 0xa3ae, 0x423b, {0xb1,0x02,0xb5,0xd3,0x65,0xcb,0xb2,0x19}};
static const GUID visualId = {0x931f1778, 0xa616, 0x4cf2, {0x87,0x79,0x9d,0xc9,0xa6,0x42,0x3e,0x7b}};
static const GUID clipId = {0x41302f13, 0xfc06, 0x4992, {0x8b,0xde,0x46,0x9d,0x83,0x81,0xee,0x73}};

template<class T>
static HRESULT assign(T *&value, IUnknown *object, REFIID id)
{
    T *next = NULL;
    if (object && FAILED(object->QueryInterface(id, (void **)&next)))
        return E_INVALIDARG;
    T *old = value;
    value = next;
    if (old)
        old->Release();
    return S_OK;
}

class Transform final : public IDCompositionTranslateTransform, public IDCompositionScaleTransform,
                        public IDCompositionMatrixTransform, public IDCompositionRotateTransform,
                        public IDCompositionSkewTransform
{
    IID type;
    Matrix value = identity;
    float cx = 0, cy = 0, angle = 0, ax = 0, ay = 0;

public:
    explicit Transform(REFIID type) : type(type) {}
    REFCOUNT(Transform)
    QUERY_BEGIN(IDCompositionTranslateTransform)
        else if (iid == transformId)
            *out = this;
        else if (iid == IID_IDCompositionEffect || iid == IID_IDCompositionTransform3D ||
                 iid == IID_IDCompositionTransform)
            *out = static_cast<IDCompositionTranslateTransform *>(this);
        else if (iid == type)
        {
            if (iid == IID_IDCompositionTranslateTransform)
                *out = static_cast<IDCompositionTranslateTransform *>(this);
            QUERY(IDCompositionScaleTransform)
            QUERY(IDCompositionMatrixTransform)
            QUERY(IDCompositionRotateTransform)
            QUERY(IDCompositionSkewTransform)
        }
    QUERY_END

    PROPERTY(OffsetX, value.dx)
    PROPERTY(OffsetY, value.dy)
    PROPERTY(ScaleX, value.m11)
    PROPERTY(ScaleY, value.m22)
    PROPERTY(CenterX, cx)
    PROPERTY(CenterY, cy)
    PROPERTY(Angle, angle)
    PROPERTY(AngleX, ax)
    PROPERTY(AngleY, ay)
    STDMETHOD(SetMatrix)(const Matrix &m) override
    {
        value = m;
        return S_OK;
    }
    STDMETHOD(SetMatrixElement)(int row, int column, float element) override
    {
        if ((UINT)row >= 3 || (UINT)column >= 2 || !_finite(element))
            return E_INVALIDARG;
        value.m[row][column] = element;
        return S_OK;
    }
    STDMETHOD(SetMatrixElement)(int, int, IDCompositionAnimation *) override { return E_NOTIMPL; }

    Matrix matrix() const
    {
        Matrix m = value;
        const double radians = 3.141592653589793 / 180;
        if (type == IID_IDCompositionRotateTransform)
        {
            m.m11 = m.m22 = (float)cos(angle * radians);
            m.m12 = (float)sin(angle * radians);
            m.m21 = -m.m12;
        }
        else if (type == IID_IDCompositionSkewTransform)
        {
            m.m21 = (float)tan(ax * radians);
            m.m12 = (float)tan(ay * radians);
        }
        m.dx += cx - cx * m.m11 - cy * m.m21;
        m.dy += cy - cx * m.m12 - cy * m.m22;
        return m;
    }
};

class Effect final : public IDCompositionEffectGroup
{
public:
    float opacity = 1;
    Transform *transform = NULL;
    ~Effect() { if (transform) transform->Release(); }
    REFCOUNT(Effect)
    QUERY_BEGIN(IDCompositionEffectGroup)
        QUERY(IDCompositionEffectGroup)
        QUERY(IDCompositionEffect)
        else if (iid == effectId) *out = this;
    QUERY_END
    PROPERTY(Opacity, opacity)
    STDMETHOD(SetTransform3D)(IDCompositionTransform3D *t) override
    {
        return assign(transform, t, transformId);
    }
};

class Clip final : public IDCompositionRectangleClip
{
public:
    D2D_RECT_F bounds = {};
    float rx[4] = {}, ry[4] = {};
    REFCOUNT(Clip)
    QUERY_BEGIN(IDCompositionRectangleClip)
        QUERY(IDCompositionRectangleClip)
        QUERY(IDCompositionClip)
        else if (iid == clipId) *out = this;
    QUERY_END
    PROPERTY(Left, bounds.left)
    PROPERTY(Top, bounds.top)
    PROPERTY(Right, bounds.right)
    PROPERTY(Bottom, bounds.bottom)
    PROPERTY(TopLeftRadiusX, rx[0])
    PROPERTY(TopLeftRadiusY, ry[0])
    PROPERTY(TopRightRadiusX, rx[1])
    PROPERTY(TopRightRadiusY, ry[1])
    PROPERTY(BottomLeftRadiusX, rx[2])
    PROPERTY(BottomLeftRadiusY, ry[2])
    PROPERTY(BottomRightRadiusX, rx[3])
    PROPERTY(BottomRightRadiusY, ry[3])

    bool contains(float x, float y) const
    {
        if (x < bounds.left || x >= bounds.right || y < bounds.top || y >= bounds.bottom)
            return false;
        int i = (x > (bounds.left + bounds.right) / 2) + 2 * (y > (bounds.top + bounds.bottom) / 2);
        if (rx[i] <= 0 || ry[i] <= 0)
            return true;
        float dx = 1 - smaller(x - bounds.left, bounds.right - x) / rx[i];
        float dy = 1 - smaller(y - bounds.top, bounds.bottom - y) / ry[i];
        return dx <= 0 || dy <= 0 || dx * dx + dy * dy <= 1;
    }
};

struct Frame
{
    DWORD *bits;
    int width, height;
};

struct Layer
{
    Matrix world, inverse;
    Clip *clip;
    const Layer *parent;
    float opacity;
};

static void blend(Frame &frame, const Layer &layer, const DXGI_SURFACE_DESC &desc,
                  const DXGI_MAPPED_RECT &map, DXGI_ALPHA_MODE alpha)
{
    const Matrix &m = layer.inverse;
    UINT opacity = (UINT)(layer.opacity * 255 + 0.5f);
    for (int y = 0; y < frame.height; ++y)
    {
        DWORD *row = frame.bits + y * frame.width;
        for (int x = 0; x < frame.width; ++x)
        {
            float px = x + 0.5f, py = y + 0.5f;
            float u = px * m.m11 + py * m.m21 + m.dx;
            float v = px * m.m12 + py * m.m22 + m.dy;
            if (!(u >= 0 && u < desc.Width && v >= 0 && v < desc.Height))
                continue;
            const Layer *p = &layer;
            for (; p; p = p->parent)
            {
                const Matrix &t = p->inverse;
                if (p->clip && !p->clip->contains(px * t.m11 + py * t.m21 + t.dx,
                                                  px * t.m12 + py * t.m22 + t.dy))
                    break;
            }
            if (p)
                continue;
            const BYTE *src = map.pBits + (SIZE_T)(UINT)v * map.Pitch + (UINT)u * 4;
            BYTE *dst = (BYTE *)&row[x];
            UINT a = alpha == DXGI_ALPHA_MODE_IGNORE ? 255 : src[3];
            UINT inv = 255 - (a * opacity + 127) / 255;
            for (int c = 0; c < 3; ++c)
            {
                UINT color = src[desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ? 2 - c : c];
                if (alpha == DXGI_ALPHA_MODE_STRAIGHT)
                    color = (color * a + 127) / 255;
                UINT value = (color * opacity + dst[c] * inv + 127) / 255;
                dst[c] = (BYTE)smaller(value, 255u);
            }
        }
    }
}

class Visual final : public IDCompositionVisual2
{
    Visual *parent = NULL, *first = NULL, *next = NULL;
    IUnknown *content = NULL;
    Transform *transform = NULL;
    Effect *effect = NULL;
    Clip *clip = NULL;
    Matrix matrix = identity;
    float x = 0, y = 0;

public:
    ~Visual()
    {
        RemoveAllVisuals();
        if (content) content->Release();
        if (transform) transform->Release();
        if (effect) effect->Release();
        if (clip) clip->Release();
    }
    REFCOUNT(Visual)
    QUERY_BEGIN(IDCompositionVisual2)
        QUERY(IDCompositionVisual)
        QUERY(IDCompositionVisual2)
        else if (iid == visualId) *out = this;
    QUERY_END
    PROPERTY(OffsetX, x)
    PROPERTY(OffsetY, y)
    STDMETHOD(SetTransform)(const Matrix &m) override
    {
        matrix = m;
        replace<Transform>(transform, NULL);
        return S_OK;
    }
    STDMETHOD(SetTransform)(IDCompositionTransform *t) override
    {
        if (!t)
            return SetTransform(identity);
        return assign(transform, t, transformId);
    }
    STDMETHOD(SetTransformParent)(IDCompositionVisual *) override { return E_NOTIMPL; }
    STDMETHOD(SetEffect)(IDCompositionEffect *e) override { return assign(effect, e, effectId); }
    STDMETHOD(SetClip)(IDCompositionClip *c) override { return assign(clip, c, clipId); }
    STDMETHOD(SetClip)(const D2D_RECT_F &bounds) override
    {
        Clip *c = new(std::nothrow) Clip;
        if (!c)
            return E_OUTOFMEMORY;
        c->bounds = bounds;
        if (clip)
            clip->Release();
        clip = c;
        return S_OK;
    }
    STDMETHOD(SetContent)(IUnknown *object) override
    {
        if (object && !supportsContent(object))
            return E_INVALIDARG;
        replace(content, object);
        return S_OK;
    }
    STDMETHOD(AddVisual)(IDCompositionVisual *object, BOOL above, IDCompositionVisual *reference) override
    {
        Visual *child = NULL;
        if (!object || FAILED(assign(child, object, visualId)))
            return E_INVALIDARG;
        Visual **pos = &first;
        while (*pos && *pos != reference)
            pos = &(*pos)->next;
        Visual *ancestor = this;
        while (ancestor && ancestor != child)
            ancestor = ancestor->parent;
        if (child->parent || ancestor || (reference && !*pos))
        {
            child->Release();
            return E_INVALIDARG;
        }
        if (!reference && !above)
            pos = &first;
        else if (reference && above)
            pos = &(*pos)->next;
        child->parent = this;
        child->next = *pos;
        *pos = child;
        return S_OK;
    }
    STDMETHOD(RemoveVisual)(IDCompositionVisual *child) override
    {
        Visual **pos = &first;
        while (*pos && *pos != child)
            pos = &(*pos)->next;
        if (!*pos)
            return E_INVALIDARG;
        Visual *old = *pos;
        *pos = old->next;
        old->parent = old->next = NULL;
        old->Release();
        return S_OK;
    }
    STDMETHOD(RemoveAllVisuals)() override
    {
        while (first)
            RemoveVisual(first);
        return S_OK;
    }
    STDMETHOD(SetBitmapInterpolationMode)(DCOMPOSITION_BITMAP_INTERPOLATION_MODE mode) override
    {
        return mode == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR ||
               mode == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_INHERIT ? S_OK : E_NOTIMPL;
    }
    STDMETHOD(SetBorderMode)(DCOMPOSITION_BORDER_MODE mode) override
    {
        return mode == DCOMPOSITION_BORDER_MODE_SOFT ? E_NOTIMPL : S_OK;
    }
    STDMETHOD(SetCompositeMode)(DCOMPOSITION_COMPOSITE_MODE mode) override
    {
        return mode == DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER ||
               mode == DCOMPOSITION_COMPOSITE_MODE_INHERIT ? S_OK : E_NOTIMPL;
    }
    STDMETHOD(SetOpacityMode)(DCOMPOSITION_OPACITY_MODE mode) override
    {
        return mode == DCOMPOSITION_OPACITY_MODE_LAYER ? E_NOTIMPL : S_OK;
    }
    STDMETHOD(SetBackFaceVisibility)(DCOMPOSITION_BACKFACE_VISIBILITY mode) override
    {
        return mode == DCOMPOSITION_BACKFACE_VISIBILITY_HIDDEN ? E_NOTIMPL : S_OK;
    }

    HRESULT draw(Frame &frame, const Layer *previous, UINT depth)
    {
        if (depth > 256)
            return HRESULT_FROM_WIN32(ERROR_STACK_OVERFLOW);
        Layer layer;
        layer.parent = previous;
        layer.clip = clip;
        layer.world = transform ? transform->matrix() : matrix;
        layer.world.dx += x;
        layer.world.dy += y;
        layer.opacity = previous ? previous->opacity : 1;
        if (effect)
        {
            layer.opacity *= smaller(1.f, larger(0.f, effect->opacity));
            if (effect->transform)
                layer.world = multiply(layer.world, effect->transform->matrix());
        }
        if (previous)
            layer.world = multiply(layer.world, previous->world);
        if (!layer.opacity || !invert(layer.world, layer.inverse))
            return S_OK;
        HRESULT hr;
        if (content)
        {
            IDXGISurface *surface;
            DXGI_ALPHA_MODE alpha;
            if (FAILED(hr = getPixels(content, &surface, &alpha)))
                return hr;
            DXGI_SURFACE_DESC desc;
            DXGI_MAPPED_RECT map;
            hr = surface->GetDesc(&desc);
            if (SUCCEEDED(hr) && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
                hr = DXGI_ERROR_UNSUPPORTED;
            if (SUCCEEDED(hr) && SUCCEEDED(hr = surface->Map(&map, DXGI_MAP_READ)))
            {
                blend(frame, layer, desc, map, alpha);
                surface->Unmap();
            }
            surface->Release();
            if (FAILED(hr))
                return hr;
        }
        for (Visual *v = first; v; v = v->next)
            if (FAILED(hr = v->draw(frame, &layer, depth + 1)))
                return hr;
        return S_OK;
    }
};

class Target final : public IDCompositionTarget
{
    Visual *root = NULL;
    IUnknown *owner;
    Target **head;
    DWORD *bits = NULL;
    SIZE_T capacity = 0;

public:
    HWND window;
    BOOL topmost;
    Target *next;

    Target(IUnknown *owner, Target **head, HWND window, BOOL topmost)
        : owner(owner), head(head), window(window), topmost(topmost), next(*head)
    {
        owner->AddRef();
        *head = this;
    }
    ~Target()
    {
        Target **pos = head;
        while (*pos != this)
            pos = &(*pos)->next;
        *pos = next;
        free(bits);
        if (root)
            root->Release();
        owner->Release();
    }
    REFCOUNT(Target)
    QUERY_BEGIN(IDCompositionTarget)
        QUERY(IDCompositionTarget)
    QUERY_END
    STDMETHOD(SetRoot)(IDCompositionVisual *visual) override
    {
        return assign(root, visual, visualId);
    }

    HRESULT present()
    {
        RECT rect;
        if (!GetClientRect(window, &rect))
            return HRESULT_FROM_WIN32(ERROR_INVALID_WINDOW_HANDLE);
        if (IsRectEmpty(&rect))
            return S_OK;
        if (rect.right > 16384 || rect.bottom > 16384)
            return E_OUTOFMEMORY;
        SIZE_T size = (SIZE_T)rect.right * rect.bottom * sizeof(DWORD);
        if (size > capacity)
        {
            DWORD *buffer = (DWORD *)realloc(bits, size);
            if (!buffer)
                return E_OUTOFMEMORY;
            bits = buffer;
            capacity = size;
        }
        memset(bits, 0, size);
        Frame frame = {bits, rect.right, rect.bottom};
        HRESULT hr;
        if (root && FAILED(hr = root->draw(frame, NULL, 0)))
            return hr;

        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = rect.right;
        info.bmiHeader.biHeight = -rect.bottom;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        HDC dc = GetDC(window);
        if (!dc)
            return E_FAIL;
        int lines = SetDIBitsToDevice(dc, 0, 0, rect.right, rect.bottom, 0, 0, 0, rect.bottom,
                                      bits, &info, DIB_RGB_COLORS);
        ReleaseDC(window, dc);
        return lines ? S_OK : E_FAIL;
    }
};

class SurfaceFactory final : public IDCompositionSurfaceFactory
{
protected:
    IUnknown *renderer;
public:
    explicit SurfaceFactory(IUnknown *renderer) : renderer(renderer)
    {
        if (renderer)
            renderer->AddRef();
    }
    ~SurfaceFactory() { if (renderer) renderer->Release(); }
    REFCOUNT(SurfaceFactory)
    QUERY_BEGIN(IDCompositionSurfaceFactory)
        QUERY(IDCompositionSurfaceFactory)
    QUERY_END
    STDMETHOD(CreateSurface)(UINT w, UINT h, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha,
                             IDCompositionSurface **out) override
    {
        return createSurface(renderer, w, h, format, alpha, false, out);
    }
    STDMETHOD(CreateVirtualSurface)(UINT w, UINT h, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha,
                                    IDCompositionVirtualSurface **out) override
    {
        if (!out)
            return E_POINTER;
        IDCompositionSurface *surface = NULL;
        HRESULT hr = createSurface(renderer, w, h, format, alpha, true, &surface);
        *out = static_cast<IDCompositionVirtualSurface *>(surface);
        return hr;
    }
};

class Device final : public IDCompositionDevice, public IDCompositionDesktopDevice,
                     public IDCompositionDevice3
{
    Target *targets = NULL;
    SurfaceFactory *factory;
    LARGE_INTEGER last = {};

public:
    explicit Device(SurfaceFactory *factory) : factory(factory) {}
    ~Device() { factory->Release(); }
    REFCOUNT(Device)
    QUERY_BEGIN(IDCompositionDevice)
        QUERY(IDCompositionDevice)
        QUERY(IDCompositionDesktopDevice)
        QUERY(IDCompositionDevice3)
        else if (iid == IID_IDCompositionDevice2)
            *out = static_cast<IDCompositionDesktopDevice *>(this);
    QUERY_END
    STDMETHOD(Commit)() override
    {
        for (Target *target = targets; target; target = target->next)
        {
            HRESULT hr = target->present();
            if (FAILED(hr))
                return hr;
        }
        GdiFlush();
        QueryPerformanceCounter(&last);
        return S_OK;
    }
    STDMETHOD(WaitForCommitCompletion)() override { return GdiFlush() ? S_OK : E_FAIL; }
    STDMETHOD(GetFrameStatistics)(DCOMPOSITION_FRAME_STATISTICS *stats) override
    {
        if (!stats)
            return E_POINTER;
        HDC dc = GetDC(NULL);
        if (!dc)
            return E_FAIL;
        UINT hz = GetDeviceCaps(dc, VREFRESH);
        ReleaseDC(NULL, dc);
        stats->currentCompositionRate.Numerator = hz;
        stats->currentCompositionRate.Denominator = 1;
        QueryPerformanceFrequency(&stats->timeFrequency);
        QueryPerformanceCounter(&stats->currentTime);
        stats->lastFrameTime = last;
        stats->nextEstimatedFrameTime.QuadPart = stats->currentTime.QuadPart +
            (hz > 1 ? stats->timeFrequency.QuadPart / hz : 0);
        return S_OK;
    }
    STDMETHOD(CheckDeviceState)(BOOL *valid) override
    {
        if (!valid)
            return E_POINTER;
        *valid = TRUE;
        for (Target *t = targets; t; t = t->next)
            if (!IsWindow(t->window))
                *valid = FALSE;
        return S_OK;
    }
    STDMETHOD(CreateTargetForHwnd)(HWND hwnd, BOOL top, IDCompositionTarget **out) override
    {
        if (!out)
            return E_POINTER;
        *out = NULL;
        DWORD pid;
        if (!GetWindowThreadProcessId(hwnd, &pid) || pid != GetCurrentProcessId())
            return E_INVALIDARG;
        for (Target *t = targets; t; t = t->next)
            if (t->window == hwnd && !t->topmost == !top)
                return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
        *out = new(std::nothrow) Target(static_cast<IDCompositionDevice *>(this), &targets, hwnd, top);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHOD(CreateVisual)(IDCompositionVisual **out) override { return create<Visual>(out); }
    STDMETHOD(CreateVisual)(IDCompositionVisual2 **out) override { return create<Visual>(out); }
    STDMETHOD(CreateSurfaceFactory)(IUnknown *renderer, IDCompositionSurfaceFactory **out) override
    {
        if (!out)
            return E_POINTER;
        *out = new(std::nothrow) SurfaceFactory(renderer);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHOD(CreateSurface)(UINT w, UINT h, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha,
                             IDCompositionSurface **out) override
    {
        return factory->CreateSurface(w, h, format, alpha, out);
    }
    STDMETHOD(CreateVirtualSurface)(UINT w, UINT h, DXGI_FORMAT format, DXGI_ALPHA_MODE alpha,
                                    IDCompositionVirtualSurface **out) override
    {
        return factory->CreateVirtualSurface(w, h, format, alpha, out);
    }
    STDMETHOD(CreateRectangleClip)(IDCompositionRectangleClip **out) override { return create<Clip>(out); }
    STDMETHOD(CreateEffectGroup)(IDCompositionEffectGroup **out) override { return create<Effect>(out); }

#define TRANSFORM(name) \
    STDMETHOD(Create##name)(IDComposition##name **out) override \
    { \
        if (!out) return E_POINTER; \
        *out = new(std::nothrow) Transform(IID_IDComposition##name); \
        return *out ? S_OK : E_OUTOFMEMORY; \
    }
    TRANSFORM(TranslateTransform)
    TRANSFORM(ScaleTransform)
    TRANSFORM(RotateTransform)
    TRANSFORM(SkewTransform)
    TRANSFORM(MatrixTransform)
#undef TRANSFORM

    STDMETHOD(CreateSurfaceFromHandle)(HANDLE, IUnknown **) override { return E_NOTIMPL; }
    STDMETHOD(CreateSurfaceFromHwnd)(HWND, IUnknown **) override { return E_NOTIMPL; }
    STDMETHOD(CreateTransformGroup)(IDCompositionTransform **, UINT, IDCompositionTransform **) override
    {
        return E_NOTIMPL;
    }
    STDMETHOD(CreateTransform3DGroup)(IDCompositionTransform3D **, UINT, IDCompositionTransform3D **) override
    {
        return E_NOTIMPL;
    }
#define UNSUPPORTED(name) \
    STDMETHOD(Create##name)(IDComposition##name **out) override \
    { \
        if (!out) return E_POINTER; \
        *out = NULL; \
        return E_NOTIMPL; \
    }
    UNSUPPORTED(TranslateTransform3D)
    UNSUPPORTED(ScaleTransform3D)
    UNSUPPORTED(RotateTransform3D)
    UNSUPPORTED(MatrixTransform3D)
    UNSUPPORTED(Animation)
    UNSUPPORTED(GaussianBlurEffect)
    UNSUPPORTED(BrightnessEffect)
    UNSUPPORTED(ColorMatrixEffect)
    UNSUPPORTED(ShadowEffect)
    UNSUPPORTED(HueRotationEffect)
    UNSUPPORTED(SaturationEffect)
    UNSUPPORTED(TurbulenceEffect)
    UNSUPPORTED(LinearTransferEffect)
    UNSUPPORTED(TableTransferEffect)
    UNSUPPORTED(CompositeEffect)
    UNSUPPORTED(BlendEffect)
    UNSUPPORTED(ArithmeticCompositeEffect)
    UNSUPPORTED(AffineTransform2DEffect)
#undef UNSUPPORTED
};

STDAPI DCompositionCreateDevice2(IUnknown *renderer, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    SurfaceFactory *factory = new(std::nothrow) SurfaceFactory(renderer);
    if (!factory)
        return E_OUTOFMEMORY;
    Device *device = new(std::nothrow) Device(factory);
    if (!device)
    {
        factory->Release();
        return E_OUTOFMEMORY;
    }
    HRESULT hr = device->QueryInterface(iid, out);
    device->Release();
    return hr;
}

STDAPI DCompositionCreateDevice(IDXGIDevice *renderer, REFIID iid, void **out)
{
    return DCompositionCreateDevice2(renderer, iid, out);
}

STDAPI DCompositionCreateDevice3(IUnknown *renderer, REFIID iid, void **out)
{
    return DCompositionCreateDevice2(renderer, iid, out);
}
