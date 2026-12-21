/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "private.h"
#include <initguid.h>
#include "runtime_private.h"
#include <math.h>

static const WCHAR compositorName[] = L"Windows.UI.Composition.Compositor";
static const GUID compositorId = {0xb403ca50,0x7f8c,0x4e83,{0x98,0x5f,0xcc,0x45,0x06,0x00,0x36,0xd8}};
static const GUID brushId = {0xab0d7608,0x30c0,0x40e9,{0xb5,0x68,0xb6,0x0a,0x6b,0xd1,0xfb,0x46}};
static const GUID colorBrushId = {0x2b264c5e,0xbf35,0x4831,{0x86,0x42,0xcf,0x70,0xc2,0x0f,0xff,0x2f}};
static const GUID spriteId = {0x08e05581,0x1ad1,0x4f97,{0x97,0x57,0x40,0x2d,0x76,0xe4,0x23,0x3b}};
static const GUID visualId = {0x117e202d,0xa859,0x4c89,{0x87,0x3b,0xc2,0xaa,0x56,0x67,0x88,0xe3}};
static const GUID targetId = {0xa1bea8ba,0xd726,0x4663,{0x81,0x29,0x6b,0x5e,0x79,0x27,0xff,0xa6}};
static const GUID nativeVisualId = {0x6194a159,0x43fb,0x46b5,{0xbf,0x85,0x77,0xd8,0x81,0xe2,0xa7,0x66}};

static const GUID containerId = {0x02f6bc74,0xed20,0x4773,{0xaf,0xe6,0xd4,0x9b,0x4a,0x93,0xdb,0x32}};
static const GUID collectionId = {0x8b745505,0xfd3e,0x4a98,{0x84,0xa8,0xe9,0x49,0x46,0x8c,0x6b,0xcb}};
static const GUID spriteImplId = {0xc7d3767d,0xe819,0x4308,{0xa6,0xe7,0x15,0x89,0xe6,0x36,0xba,0xf5}};

struct Color { BYTE a, r, g, b; };
struct Vector2 { float x, y; };
struct Vector3 { float x, y, z; };
struct Quaternion { float x, y, z, w; };
struct Matrix4 { float m[4][4]; };

struct ColorBrush : IInspectable
{
    STDMETHOD(get_Color)(Color *) PURE;
    STDMETHOD(put_Color)(Color) PURE;
};

class SolidBrush final : public ColorBrush
{
    Color color;
public:
    explicit SolidBrush(Color color) : color(color) {}
    REFCOUNT(SolidBrush)
    QUERY_BEGIN(ColorBrush)
        QUERY(IInspectable)
        else if (iid == colorBrushId || iid == brushId) *out = this;
    QUERY_END
    INSPECTABLE(colorBrushId, L"Windows.UI.Composition.CompositionColorBrush")
    STDMETHOD(get_Color)(Color *out) override
    {
        if (!out)
            return E_POINTER;
        *out = color;
        return S_OK;
    }
    STDMETHOD(put_Color)(Color value) override { color = value; return S_OK; }
};

struct SpriteVisual : IInspectable
{
    STDMETHOD(get_Brush)(IInspectable **) PURE;
    STDMETHOD(put_Brush)(IInspectable *) PURE;
};

struct VisualProperties : IInspectable
{
#define PAIR(name, type) STDMETHOD(get_##name)(type *) PURE; STDMETHOD(put_##name)(type) PURE
    PAIR(AnchorPoint, Vector2);
    PAIR(BackfaceVisibility, int);
    PAIR(BorderMode, int);
    PAIR(CenterPoint, Vector3);
    PAIR(Clip, IInspectable *);
    PAIR(CompositeMode, int);
    PAIR(IsVisible, BYTE);
    PAIR(Offset, Vector3);
    PAIR(Opacity, float);
    PAIR(Orientation, Quaternion);
    STDMETHOD(get_Parent)(IInspectable **) PURE;
    PAIR(RotationAngle, float);
    PAIR(RotationAngleInDegrees, float);
    PAIR(RotationAxis, Vector3);
    PAIR(Scale, Vector3);
    PAIR(Size, Vector2);
    PAIR(TransformMatrix, Matrix4);
#undef PAIR
};

struct ContainerVisual : IInspectable
{
    STDMETHOD(get_Children)(IInspectable **) PURE;
};

class Sprite final : public SpriteVisual, public VisualProperties, public ContainerVisual
{
    class Collection final : public IInspectable
    {
        Sprite *owner;
        HRESULT insert(VisualProperties *child, VisualProperties *reference, BOOL above)
        {
            Sprite *item;
            if (!child || FAILED(child->QueryInterface(spriteImplId, (void **)&item)))
                return E_INVALIDARG;
            Sprite **link = &owner->children;
            while (*link && static_cast<VisualProperties *>(*link) != reference)
                link = &(*link)->next;
            if (item->device != owner->device || item->parent || (reference && !*link))
            {
                item->Release();
                return E_INVALIDARG;
            }
            HRESULT hr = owner->visual->AddVisual(item->visual, above, reference ? (*link)->visual : NULL);
            if (FAILED(hr))
            {
                item->Release();
                return hr;
            }
            if (!reference && !above)
                link = &owner->children;
            else if (reference && above)
                link = &(*link)->next;
            item->parent = owner;
            item->next = *link;
            *link = item;
            return owner->device->Commit();
        }

    public:
        explicit Collection(Sprite *owner) : owner(owner) {}
        STDMETHOD_(ULONG, AddRef)() override { return owner->AddRef(); }
        STDMETHOD_(ULONG, Release)() override { return owner->Release(); }
        QUERY_BEGIN(IInspectable)
            else if (iid == IID_IInspectable || iid == collectionId) *out = this;
        QUERY_END
        INSPECTABLE(collectionId, L"Windows.UI.Composition.VisualCollection")
        STDMETHOD(get_Count)(INT32 *out)
        {
            if (!out)
                return E_POINTER;
            *out = 0;
            for (Sprite *item = owner->children; item; item = item->next)
                ++*out;
            return S_OK;
        }
        STDMETHOD(InsertAbove)(VisualProperties *child, VisualProperties *sibling)
        {
            return sibling ? insert(child, sibling, TRUE) : E_INVALIDARG;
        }
        STDMETHOD(InsertAtBottom)(VisualProperties *child) { return insert(child, NULL, FALSE); }
        STDMETHOD(InsertAtTop)(VisualProperties *child) { return insert(child, NULL, TRUE); }
        STDMETHOD(InsertBelow)(VisualProperties *child, VisualProperties *sibling)
        {
            return sibling ? insert(child, sibling, FALSE) : E_INVALIDARG;
        }
        STDMETHOD(Remove)(VisualProperties *child)
        {
            Sprite **link = &owner->children;
            while (*link && static_cast<VisualProperties *>(*link) != child)
                link = &(*link)->next;
            if (!*link)
                return E_INVALIDARG;
            Sprite *item = *link;
            HRESULT hr = owner->visual->RemoveVisual(item->visual);
            if (FAILED(hr))
                return hr;
            *link = item->next;
            item->parent = item->next = NULL;
            item->Release();
            return owner->device->Commit();
        }
        STDMETHOD(RemoveAll)()
        {
            owner->clearChildren();
            return owner->device->Commit();
        }
    };

    Collection collection;
    Sprite *parent = NULL, *children = NULL, *next = NULL;
    bool container;

    void clearChildren()
    {
        visual->RemoveAllVisuals();
        while (children)
        {
            Sprite *item = children;
            children = item->next;
            item->parent = item->next = NULL;
            item->Release();
        }
    }

    IDCompositionDesktopDevice *device;
    IDCompositionVisual2 *visual;
    IDCompositionEffectGroup *effect;
    ColorBrush *brush = NULL;
    Vector2 size = {}, anchor = {};
    Vector3 offset = {}, center = {}, scale = {1, 1, 1};
    float opacity = 1, angle = 0;
    BYTE visible = TRUE;

    HRESULT update(bool redraw)
    {
        HRESULT hr;
        if (redraw)
        {
            if (!brush || !size.x || !size.y)
                hr = visual->SetContent(NULL);
            else
            {
                IDCompositionSurface *surface;
                IDXGISurface *pixels;
                POINT origin;
                Color c;
                UINT w = (UINT)ceil(size.x), h = (UINT)ceil(size.y);
                if (FAILED(hr = brush->get_Color(&c)))
                    return hr;
                if (FAILED(hr = device->CreateSurface(w, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                        DXGI_ALPHA_MODE_PREMULTIPLIED, &surface)))
                    return hr;
                if (SUCCEEDED(hr = surface->BeginDraw(NULL, IID_IDXGISurface, (void **)&pixels, &origin)))
                {
                    DXGI_MAPPED_RECT map;
                    if (SUCCEEDED(hr = pixels->Map(&map, DXGI_MAP_WRITE)))
                    {
                        DWORD color = ((DWORD)c.a << 24) | ((c.r * c.a / 255) << 16)
                                | ((c.g * c.a / 255) << 8) | (c.b * c.a / 255);
                        for (UINT y = 0; y < h; ++y)
                            for (UINT x = 0; x < w; ++x)
                                ((DWORD *)(map.pBits + y * map.Pitch))[x] = color;
                        hr = pixels->Unmap();
                    }
                    pixels->Release();
                    surface->EndDraw();
                    if (SUCCEEDED(hr))
                        hr = visual->SetContent(surface);
                }
                surface->Release();
            }
            if (FAILED(hr))
                return hr;
        }
        D2D_MATRIX_3X2_F m;
        m.m11 = scale.x * (float)cos(angle);
        m.m12 = scale.x * (float)sin(angle);
        m.m21 = -scale.y * (float)sin(angle);
        m.m22 = scale.y * (float)cos(angle);
        m.dx = offset.x - anchor.x * size.x + center.x - center.x * m.m11 - center.y * m.m21;
        m.dy = offset.y - anchor.y * size.y + center.y - center.x * m.m12 - center.y * m.m22;
        if (FAILED(hr = visual->SetTransform(m)) || FAILED(hr = effect->SetOpacity(visible ? opacity : 0.f)))
            return hr;
        return device->Commit();
    }

public:
    Sprite(IDCompositionDesktopDevice *device, IDCompositionVisual2 *visual, IDCompositionEffectGroup *effect,
           bool container)
        : collection(this), container(container), device(device), visual(visual), effect(effect)
    {
        device->AddRef();
    }
    ~Sprite()
    {
        clearChildren();
        if (brush)
            brush->Release();
        effect->Release();
        visual->Release();
        device->Release();
    }
    REFCOUNT(Sprite)
    QUERY_BEGIN(SpriteVisual)
        else if (iid == IID_IInspectable || (iid == spriteId && !container)) *out = static_cast<SpriteVisual *>(this);
        else if (iid == containerId) *out = static_cast<ContainerVisual *>(this);
        else if (iid == spriteImplId) *out = this;
        else if (iid == visualId) *out = static_cast<VisualProperties *>(this);
        else if (iid == nativeVisualId) return visual->QueryInterface(IID_IDCompositionVisual, out);
    QUERY_END
    STDMETHOD(GetIids)(ULONG *count, IID **ids) override
    {
        if (!count || !ids)
            return E_POINTER;
        *count = 0;
        ULONG length = container ? 2 : 3;
        if (!(*ids = (IID *)CoTaskMemAlloc(sizeof(IID) * length)))
            return E_OUTOFMEMORY;
        (*ids)[0] = visualId;
        (*ids)[1] = containerId;
        if (!container)
            (*ids)[2] = spriteId;
        *count = length;
        return S_OK;
    }
    STDMETHOD(GetRuntimeClassName)(HSTRING *out) override
    {
        const WCHAR *name = container ? L"Windows.UI.Composition.ContainerVisual" : L"Windows.UI.Composition.SpriteVisual";
        return WindowsCreateString(name, wcslen(name), out);
    }
    STDMETHOD(GetTrustLevel)(TrustLevel *out) override
    {
        if (!out)
            return E_POINTER;
        *out = BaseTrust;
        return S_OK;
    }
    STDMETHOD(get_Children)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        *out = &collection;
        collection.AddRef();
        return S_OK;
    }
    STDMETHOD(get_Brush)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        *out = brush;
        if (brush)
            brush->AddRef();
        return S_OK;
    }
    STDMETHOD(put_Brush)(IInspectable *value) override
    {
        ColorBrush *next = NULL;
        if (value && FAILED(value->QueryInterface(colorBrushId, (void **)&next)))
            return E_INVALIDARG;
        if (brush)
            brush->Release();
        brush = next;
        return update(true);
    }
#define PROPERTY(name, type, field) \
    STDMETHOD(get_##name)(type *out) override \
    { \
        if (!out) return E_POINTER; \
        *out = field; \
        return S_OK; \
    } \
    STDMETHOD(put_##name)(type value) override { field = value; return update(false); }
    PROPERTY(AnchorPoint, Vector2, anchor)
    PROPERTY(CenterPoint, Vector3, center)
    PROPERTY(IsVisible, BYTE, visible)
    PROPERTY(Offset, Vector3, offset)
    PROPERTY(Opacity, float, opacity)
    PROPERTY(RotationAngle, float, angle)
    PROPERTY(Scale, Vector3, scale)
#undef PROPERTY
    STDMETHOD(get_Parent)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        *out = static_cast<ContainerVisual *>(parent);
        if (parent)
            parent->AddRef();
        return S_OK;
    }
    STDMETHOD(get_Size)(Vector2 *out) override
    {
        if (!out)
            return E_POINTER;
        *out = size;
        return S_OK;
    }
    STDMETHOD(put_Size)(Vector2 value) override
    {
        if (!(value.x >= 0 && value.x <= 16384 && value.y >= 0 && value.y <= 16384))
            return E_INVALIDARG;
        size = value;
        return update(true);
    }
    STDMETHOD(get_RotationAngleInDegrees)(float *out) override
    {
        if (!out)
            return E_POINTER;
        *out = angle * 57.2957795f;
        return S_OK;
    }
    STDMETHOD(put_RotationAngleInDegrees)(float value) override
    {
        return put_RotationAngle(value * 0.0174532925f);
    }
#define UNSUPPORTED(name, type) \
    STDMETHOD(get_##name)(type *) override { return E_NOTIMPL; } \
    STDMETHOD(put_##name)(type) override { return E_NOTIMPL; }
    UNSUPPORTED(BackfaceVisibility, int)
    UNSUPPORTED(BorderMode, int)
    UNSUPPORTED(Clip, IInspectable *)
    UNSUPPORTED(CompositeMode, int)
    UNSUPPORTED(Orientation, Quaternion)
    UNSUPPORTED(RotationAxis, Vector3)
    UNSUPPORTED(TransformMatrix, Matrix4)
#undef UNSUPPORTED
};

class ViewTarget final : public IInspectable
{
    IDCompositionDesktopDevice *device;
    IDCompositionTarget *target;
    VisualProperties *root = NULL;
public:
    ViewTarget(IDCompositionDesktopDevice *device, IDCompositionTarget *target) : device(device), target(target)
    {
        device->AddRef();
    }
    ~ViewTarget()
    {
        if (root)
            root->Release();
        target->Release();
        device->Release();
    }
    REFCOUNT(ViewTarget)
    QUERY_BEGIN(IInspectable)
        QUERY(IInspectable)
        else if (iid == targetId) *out = this;
    QUERY_END
    INSPECTABLE(targetId, L"Windows.UI.Composition.CompositionTarget")
    STDMETHOD(get_Root)(VisualProperties **out)
    {
        if (!out)
            return E_POINTER;
        *out = root;
        if (root)
            root->AddRef();
        return S_OK;
    }
    STDMETHOD(put_Root)(VisualProperties *value)
    {
        IDCompositionVisual *native = NULL;
        if (value && FAILED(value->QueryInterface(nativeVisualId, (void **)&native)))
            return E_INVALIDARG;
        HRESULT hr = target->SetRoot(native);
        if (native)
            native->Release();
        if (FAILED(hr))
            return hr;
        replace(root, value);
        return device->Commit();
    }
};

class Compositor final : public IInspectable
{
    IDCompositionDesktopDevice *device;
public:
    explicit Compositor(IDCompositionDesktopDevice *device) : device(device) {}
    ~Compositor() { device->Release(); }
    REFCOUNT(Compositor)
    QUERY_BEGIN(IInspectable)
        QUERY(IInspectable)
        else if (iid == compositorId) *out = this;
    QUERY_END
    INSPECTABLE(compositorId, compositorName)

#define UNSUPPORTED(method) STDMETHOD(method)(IInspectable **) { return E_NOTIMPL; }
    UNSUPPORTED(CreateColorKeyFrameAnimation)
    STDMETHOD(CreateColorBrush)(ColorBrush **out) { return CreateColorBrushWithColor(Color{}, out); }
    STDMETHOD(CreateColorBrushWithColor)(Color color, ColorBrush **out)
    {
        if (!out)
            return E_POINTER;
        *out = new(std::nothrow) SolidBrush(color);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHOD(CreateContainerVisual)(ContainerVisual **out)
    {
        if (!out)
            return E_POINTER;
        Sprite *sprite;
        HRESULT hr = createVisual(true, &sprite);
        *out = sprite;
        return hr;
    }
    STDMETHOD(CreateCubicBezierEasingFunction)(Vector2, Vector2, IInspectable **) { return E_NOTIMPL; }
    STDMETHOD(CreateEffectFactory)(IInspectable *, IInspectable **) { return E_NOTIMPL; }
    STDMETHOD(CreateEffectFactoryWithProperties)(IInspectable *, IInspectable *, IInspectable **) { return E_NOTIMPL; }
    UNSUPPORTED(CreateExpressionAnimation)
    STDMETHOD(CreateExpressionAnimationWithExpression)(HSTRING, IInspectable **) { return E_NOTIMPL; }
    UNSUPPORTED(CreateInsetClip)
    STDMETHOD(CreateInsetClipWithInsets)(float, float, float, float, IInspectable **) { return E_NOTIMPL; }
    UNSUPPORTED(CreateLinearEasingFunction)
    UNSUPPORTED(CreatePropertySet)
    UNSUPPORTED(CreateQuaternionKeyFrameAnimation)
    UNSUPPORTED(CreateScalarKeyFrameAnimation)
    STDMETHOD(CreateScopedBatch)(int, IInspectable **) { return E_NOTIMPL; }
    STDMETHOD(CreateSpriteVisual)(SpriteVisual **out)
    {
        if (!out)
            return E_POINTER;
        Sprite *sprite;
        HRESULT hr = createVisual(false, &sprite);
        *out = sprite;
        return hr;
    }
    HRESULT createVisual(bool container, Sprite **out)
    {
        IDCompositionVisual2 *visual;
        IDCompositionEffectGroup *effect;
        HRESULT hr;
        if (!out)
            return E_POINTER;
        *out = NULL;
        if (FAILED(hr = device->CreateVisual(&visual)))
            return hr;
        if (SUCCEEDED(hr = device->CreateEffectGroup(&effect)))
        {
            if (SUCCEEDED(hr = visual->SetEffect(effect)))
            {
                if ((*out = new(std::nothrow) Sprite(device, visual, effect, container)))
                    return S_OK;
                hr = E_OUTOFMEMORY;
            }
            effect->Release();
        }
        visual->Release();
        return hr;
    }
    UNSUPPORTED(CreateSurfaceBrush)
    STDMETHOD(CreateSurfaceBrushWithSurface)(IInspectable *, IInspectable **) { return E_NOTIMPL; }
    STDMETHOD(CreateTargetForCurrentView)(IInspectable **out)
    {
        IDCompositionTarget *target;
        HRESULT hr;
        if (!out)
            return E_POINTER;
        *out = NULL;
        if (FAILED(hr = device->CreateTargetForHwnd(GetActiveWindow(), TRUE, &target)))
            return hr;
        if (!(*out = new(std::nothrow) ViewTarget(device, target)))
        {
            target->Release();
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }
    UNSUPPORTED(CreateVector2KeyFrameAnimation)
    UNSUPPORTED(CreateVector3KeyFrameAnimation)
    UNSUPPORTED(CreateVector4KeyFrameAnimation)
    STDMETHOD(GetCommitBatch)(int, IInspectable **) { return E_NOTIMPL; }
#undef UNSUPPORTED
};

class CompositorFactory final : public IActivationFactory
{
public:
    REFCOUNT(CompositorFactory)
    QUERY_BEGIN(IActivationFactory)
        QUERY(IInspectable)
        QUERY(IActivationFactory)
    QUERY_END
    INSPECTABLE(IID_IActivationFactory, compositorName)
    STDMETHOD(ActivateInstance)(IInspectable **out) override
    {
        if (!out)
            return E_POINTER;
        *out = NULL;
        IDCompositionDesktopDevice *device;
        HRESULT hr = DCompositionCreateDevice2(NULL, IID_IDCompositionDesktopDevice, (void **)&device);
        if (FAILED(hr))
            return hr;
        if (!(*out = new(std::nothrow) Compositor(device)))
        {
            device->Release();
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }
};

STDAPI DllGetActivationFactory(HSTRING name, IActivationFactory **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (WindowsGetStringLen(name) != ARRAYSIZE(compositorName) - 1 ||
        wcscmp(WindowsGetStringRawBuffer(name, NULL), compositorName))
        return CLASS_E_CLASSNOTAVAILABLE;
    return create<CompositorFactory>(out);
}
