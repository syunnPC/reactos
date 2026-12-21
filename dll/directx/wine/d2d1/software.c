/* SPDX-License-Identifier: LGPL-2.1-or-later */

#include "d2d1_private.h"

static float clamp(float value)
{
    return min(1.0f, max(0.0f, value));
}

static D2D1_COLOR_F sample_brush(const struct d2d_brush *brush, D2D1_POINT_2F point)
{
    D2D1_COLOR_F color;
    if (brush->type == D2D_BRUSH_TYPE_SOLID)
        color = brush->u.solid.color;
    else
    {
        const struct d2d_gradient *gradient = brush->u.linear.gradient;
        const D2D1_GRADIENT_STOP *a = gradient->stops, *b;
        float dx = brush->u.linear.end.x - brush->u.linear.start.x;
        float dy = brush->u.linear.end.y - brush->u.linear.start.y;
        float length = dx * dx + dy * dy, t = 0.0f;
        D2D1_MATRIX_3X2_F inverse;
        unsigned int i;

        if (d2d_matrix_invert(&inverse, &brush->transform))
            d2d_point_transform(&point, &inverse, point.x, point.y);
        if (length)
            t = ((point.x - brush->u.linear.start.x) * dx + (point.y - brush->u.linear.start.y) * dy) / length;
        for (i = 1; i < gradient->stop_count && a[1].position <= t; ++i)
            ++a;
        color = a->color;
        if (i < gradient->stop_count && t > a->position)
        {
            b = a + 1;
            t = (t - a->position) / (b->position - a->position);
            color.r += t * (b->color.r - color.r);
            color.g += t * (b->color.g - color.g);
            color.b += t * (b->color.b - color.b);
            color.a += t * (b->color.a - color.a);
        }
    }
    color.a *= brush->opacity;
    return color;
}

static BOOL in_rounded_rect(const D2D1_ROUNDED_RECT *r, D2D1_POINT_2F p, float expand)
{
    float x = min(p.x - r->rect.left, r->rect.right - p.x) + expand;
    float y = min(p.y - r->rect.top, r->rect.bottom - p.y) + expand;
    float rx = min(fabsf(r->radiusX), (r->rect.right - r->rect.left) / 2) + expand;
    float ry = min(fabsf(r->radiusY), (r->rect.bottom - r->rect.top) / 2) + expand;

    if (x < 0 || y < 0)
        return FALSE;
    if (x >= rx || y >= ry)
        return TRUE;
    x = 1 - x / rx;
    y = 1 - y / ry;
    return x * x + y * y <= 1;
}

void d2d_software_draw(struct d2d_device_context *context, ID2D1Geometry *geometry,
        const struct d2d_brush *brush, float stroke, const D2D1_COLOR_F *clear,
        const RECT *bounds, const BYTE *mask, unsigned int channels)
{
    D2D1_MATRIX_3X2_F inverse;
    ID2D1RoundedRectangleGeometry *rounded;
    ID2D1RectangleGeometry *rectangle;
    ID2D1EllipseGeometry *ellipse;
    D2D1_ROUNDED_RECT shape = {0};
    BOOL simple = FALSE, contains;
    RECT area = {0, 0, context->pixel_size.width, context->pixel_size.height};
    int x, y, red = context->desc.pixelFormat.format == DXGI_FORMAT_R8G8B8A8_UNORM ? 0 : 2;
    HRESULT hr;

    if (!context->cpu.drawing || !context->cpu.map.pBits || FAILED(context->error.code))
        return;
    if (brush && brush->type != D2D_BRUSH_TYPE_SOLID && brush->type != D2D_BRUSH_TYPE_LINEAR)
    {
        context->error.code = D2DERR_UNSUPPORTED_OPERATION;
        return;
    }
    if (bounds)
        IntersectRect(&area, &area, bounds);
    if (context->clip_stack.count)
    {
        const D2D1_RECT_F *clip = &context->clip_stack.stack[context->clip_stack.count - 1];
        RECT r = {clip->left, clip->top, clip->right, clip->bottom};
        IntersectRect(&area, &area, &r);
    }
    if (brush && !d2d_matrix_invert(&inverse, &context->drawing_state.transform))
        return;
    if (geometry)
    {
        if (SUCCEEDED(ID2D1Geometry_QueryInterface(geometry, &IID_ID2D1RoundedRectangleGeometry, (void **)&rounded)))
        {
            ID2D1RoundedRectangleGeometry_GetRoundedRect(rounded, &shape);
            ID2D1RoundedRectangleGeometry_Release(rounded);
            simple = TRUE;
        }
        else if (SUCCEEDED(ID2D1Geometry_QueryInterface(geometry, &IID_ID2D1RectangleGeometry, (void **)&rectangle)))
        {
            ID2D1RectangleGeometry_GetRect(rectangle, &shape.rect);
            ID2D1RectangleGeometry_Release(rectangle);
            simple = TRUE;
        }
        else if (SUCCEEDED(ID2D1Geometry_QueryInterface(geometry, &IID_ID2D1EllipseGeometry, (void **)&ellipse)))
        {
            D2D1_ELLIPSE e;
            ID2D1EllipseGeometry_GetEllipse(ellipse, &e);
            ID2D1EllipseGeometry_Release(ellipse);
            shape.rect.left = e.point.x - e.radiusX;
            shape.rect.right = e.point.x + e.radiusX;
            shape.rect.top = e.point.y - e.radiusY;
            shape.rect.bottom = e.point.y + e.radiusY;
            shape.radiusX = e.radiusX;
            shape.radiusY = e.radiusY;
            simple = TRUE;
        }
    }

    for (y = area.top; y < area.bottom; ++y)
    {
        BYTE *dst = context->cpu.map.pBits + y * context->cpu.map.Pitch + area.left * 4;
        for (x = area.left; x < area.right; ++x, dst += 4)
        {
            D2D1_COLOR_F color = {0};
            D2D1_POINT_2F point;
            float a, inv;

            if (brush)
            {
                d2d_point_transform(&point, &inverse, (x + 0.5f) * 96 / context->desc.dpiX,
                        (y + 0.5f) * 96 / context->desc.dpiY);
                if (simple)
                {
                    if (!in_rounded_rect(&shape, point, stroke / 2)
                            || (stroke > 0 && in_rounded_rect(&shape, point, -stroke / 2)))
                        continue;
                }
                else if (geometry)
                {
                    if (stroke > 0)
                        hr = ID2D1Geometry_StrokeContainsPoint(geometry, point, stroke, NULL, NULL, 0.25f, &contains);
                    else
                        hr = ID2D1Geometry_FillContainsPoint(geometry, point, NULL, 0.25f, &contains);
                    if (FAILED(hr))
                    {
                        context->error.code = hr;
                        return;
                    }
                    if (!contains)
                        continue;
                }
                color = sample_brush(brush, point);
            }
            else if (clear)
                color = *clear;
            a = clamp(color.a);
            if (mask)
            {
                const BYTE *p = mask + ((y - bounds->top) * (bounds->right - bounds->left)
                        + x - bounds->left) * channels;
                a *= channels == 1 ? p[0] / 255.0f : (p[0] + p[1] + p[2]) / 765.0f;
            }
            if (!brush && context->desc.pixelFormat.alphaMode == D2D1_ALPHA_MODE_IGNORE)
                a = 1;
            inv = brush ? 1 - a : 0;
            dst[red] = clamp(color.r) * a * 255 + dst[red] * inv + 0.5f;
            dst[1] = clamp(color.g) * a * 255 + dst[1] * inv + 0.5f;
            dst[2 - red] = clamp(color.b) * a * 255 + dst[2 - red] * inv + 0.5f;
            dst[3] = context->desc.pixelFormat.alphaMode == D2D1_ALPHA_MODE_IGNORE
                    ? 255 : a * 255 + dst[3] * inv + 0.5f;
        }
    }
}

HRESULT d2d_software_resize(ID2D1RenderTarget *target, UINT width, UINT height, HDC dc, int x, int y)
{
    struct d2d_device_context *context = CONTAINING_RECORD((ID2D1DeviceContext6 *)target,
            struct d2d_device_context, ID2D1DeviceContext6_iface);
    BYTE *bits = NULL;

    if (context->cpu.drawing || context->cpu.surface)
        return D2DERR_WRONG_STATE;
    if (width > 16384 || height > 16384)
        return D2DERR_EXCEEDS_MAX_BITMAP_SIZE;
    if (width && height && !(bits = calloc(height, width * 4)))
        return E_OUTOFMEMORY;
    free(context->cpu.map.pBits);
    context->cpu.map.pBits = bits;
    context->cpu.map.Pitch = width * 4;
    context->pixel_size.width = width;
    context->pixel_size.height = height;
    context->cpu.dc = dc;
    context->cpu.x = x;
    context->cpu.y = y;
    return S_OK;
}

HRESULT d2d_software_present(struct d2d_device_context *context)
{
    BITMAPINFO info = {0};
    int width = context->pixel_size.width, height = context->pixel_size.height;
    HDC dc;
    int lines;

    if (!context->cpu.drawing)
        return D2DERR_WRONG_STATE;
    context->cpu.drawing = FALSE;
    if (context->cpu.surface)
    {
        context->cpu.map.pBits = NULL;
        return IDXGISurface_Unmap(context->cpu.surface);
    }
    if (!width || !height)
        return S_OK;
    dc = context->cpu.hwnd ? GetDC(context->cpu.hwnd) : context->cpu.dc;
    if (!dc)
        return D2DERR_WRONG_STATE;
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    lines = SetDIBitsToDevice(dc, context->cpu.x, context->cpu.y, width, height,
            0, 0, 0, height, context->cpu.map.pBits, &info, DIB_RGB_COLORS);
    if (context->cpu.hwnd)
        ReleaseDC(context->cpu.hwnd, dc);
    return lines ? S_OK : E_FAIL;
}
