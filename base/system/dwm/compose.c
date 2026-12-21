/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "dwm.h"

#define SHADOW 12
#define STEP 4
#define RADIUS 2
#define HALO (STEP * (RADIUS + 1))

static DWM_SCENE *scene;
static ULONG count;
static HDC buffer;
static HBITMAP bitmap;
static HGDIOBJ original;
static RECT screen;
static DWORD *pixels;
static ULONG *cover;

static inline int
Width(const RECT *r)
{
    return r->right - r->left;
}

static inline int
Height(const RECT *r)
{
    return r->bottom - r->top;
}

static inline DWORD
Blend(DWORD back, DWORD front, unsigned alpha)
{
    unsigned other = 256 - alpha;
    return ((((back & 0xff00ff) * other + (front & 0xff00ff) * alpha) >> 8) & 0xff00ff) |
           ((((back & 0xff00) * other + (front & 0xff00) * alpha) >> 8) & 0xff00);
}

static inline DWORD
Over(DWORD back, DWORD src, const DWM_SURFACE_INFO *w)
{
    if (!(w->ExStyle & WS_EX_LAYERED))
        return src;
    if ((w->LayerFlags & LWA_COLORKEY) &&
        RGB((src >> 16) & 255, (src >> 8) & 255, src & 255) == w->Key)
        return back;
    if (w->PerPixel)
    {
        unsigned a = src >> 24;
        if (!a)
            return back;
        src = (src & 0xffffff) + Blend(back, 0, a + 1);
    }
    return w->Alpha == 255 ? src : Blend(back, src, w->Alpha);
}

static void
ReleaseBuffer(void)
{
    if (original)
        SelectObject(buffer, original);
    if (bitmap)
        DeleteObject(bitmap);
    if (buffer)
        DeleteDC(buffer);
    free(cover);
    cover = NULL;
    original = NULL;
    bitmap = NULL;
    buffer = NULL;
    pixels = NULL;
}

static BOOL
CreateBuffer(int width, int height)
{
    BITMAPINFO info = {0};
    ReleaseBuffer();
    SetRect(&screen, 0, 0, width, height);
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    buffer = CreateCompatibleDC(NULL);
    if (!buffer)
        return FALSE;
    bitmap = CreateDIBSection(buffer, &info, DIB_RGB_COLORS, (void **)&pixels, NULL, 0);
    if (!bitmap || !(original = SelectObject(buffer, bitmap)))
        return FALSE;
    cover = calloc((size_t)width * height, sizeof(*cover));
    return cover != NULL;
}

void
ReleaseScene(void)
{
    ULONG i;
    for (i = 0; i < count; ++i)
        UnmapViewOfFile(scene->Windows[i].Bits);
    free(scene);
    scene = NULL;
    count = 0;
    ReleaseBuffer();
}

static BOOL
Snapshot(RECT *damage)
{
    ULONG capacity = scene ? scene->Capacity : 32, n, i, j, previous = 0;
    DWM_SCENE *next;
    for (;;)
    {
        next = malloc(FIELD_OFFSET(DWM_SCENE, Windows) + capacity * sizeof(DWM_SURFACE_INFO));
        if (!next)
            return FALSE;
        next->Capacity = capacity;
        n = (ULONG)(ULONG_PTR)GetDCEx(NULL, (HRGN)next, DCX_DWM_SNAPSHOT);
        if (n && n <= capacity)
            break;
        free(next);
        if (!n || n > 65536)
            return FALSE;
        capacity = n;
    }

    /* Inserting or closing one window shifts every subsequent index.
     * Match by HWND and invalidate both extents only for actual changes. */
    for (i = 0; i < count; ++i)
    {
        DWM_SURFACE_INFO *old = scene->Windows + i;
        RECT rect = old->Bounds;
        DWM_SURFACE_INFO *w;
        VISUAL *v;
        for (j = 0; j < n && old->Window != next->Windows[j].Window; ++j)
            ;
        if (j == n || old->Bits != next->Windows[j].Bits)
            UnmapViewOfFile(old->Bits);
        if (j != n)
        {
            BOOL reordered = j < previous;
            previous = j + 1;
            w = next->Windows + j;
            if (!reordered && old->Bits == w->Bits && EqualRect(&old->Bounds, &w->Bounds) &&
                EqualRect(&old->Client, &w->Client) && old->Style == w->Style &&
                old->ExStyle == w->ExStyle && old->LayerFlags == w->LayerFlags &&
                old->Alpha == w->Alpha && old->PerPixel == w->PerPixel && old->Key == w->Key)
                continue;
            if ((v = GetVisual(w->Window)))
                v->changed = TRUE;
        }
        InflateRect(&rect, SHADOW, SHADOW);
        UnionRect(damage, damage, &rect);
    }
    free(scene);
    scene = next;
    count = n;
    return TRUE;
}

static BOOL
Framed(const DWM_SURFACE_INFO *w, const VISUAL *v)
{
    return v->attr[DWMWA_NCRENDERING_POLICY] != DWMNCRP_DISABLED &&
           (w->Style & WS_CAPTION) == WS_CAPTION;
}

static BOOL
HasGlass(const DWM_SURFACE_INFO *w, const VISUAL *v)
{
    const MARGINS *m = &v->margins;
    return Framed(w, v) || v->taskbar || v->blur || m->cxLeftWidth ||
           m->cxRightWidth || m->cyTopHeight || m->cyBottomHeight;
}

static RECT
Opaque(const DWM_SURFACE_INFO *w, const VISUAL *v)
{
    RECT r = w->Bounds;
    const MARGINS *m = &v->margins;
    if (HasGlass(w, v))
    {
        r = w->Client;
        if (v->blur || v->taskbar || m->cxLeftWidth < 0 || m->cxRightWidth < 0 ||
            m->cyTopHeight < 0 || m->cyBottomHeight < 0)
            SetRectEmpty(&r);
        else
        {
            r.left += min(m->cxLeftWidth, 16384);
            r.right -= min(m->cxRightWidth, 16384);
            r.top += min(m->cyTopHeight, 16384);
            r.bottom -= min(m->cyBottomHeight, 16384);
        }
    }
    if (w->ExStyle & WS_EX_LAYERED)
        SetRectEmpty(&r);
    return r;
}

static inline BOOL
Inside(const RECT *r, int x, int y)
{
    return x >= r->left && x < r->right && y >= r->top && y < r->bottom;
}

/* Box downsample followed by two five-tap integer passes. Each cache is in
 * screen coordinates and belongs to the layer immediately above the samples. */
static DWORD
Average(const DWORD *p, int stride, int first, int last)
{
    int i, n = last - first;
    DWORD rb = 0, g = 0;
    for (i = first; i < last; ++i)
    {
        DWORD c = p[i * stride];
        rb += c & 0xff00ff;
        g += c & 0xff00;
    }
    return (((rb >> 16) / n) << 16) | ((g / n) & 0xff00) | ((rb & 0xffff) / n);
}

static BOOL
Blur(VISUAL *v, const RECT *bounds, const RECT *input, BOOL reset)
{
    RECT r, area;
    int x, y, k, left, right, top, bottom, cols, rows, stride = screen.right;
    DWORD *sample, *horizontal;

    area = *bounds;
    InflateRect(&area, HALO, HALO);
    if (!IntersectRect(&area, &area, &screen))
        return TRUE;
    cols = (Width(&area) + STEP - 1) / STEP;
    rows = (Height(&area) + STEP - 1) / STEP;
    if (!v->blurCache || !EqualRect(&area, &v->glass))
    {
        DWORD *cache = realloc(v->blurCache, (size_t)cols * rows * 3 * sizeof(DWORD));
        if (!cache)
            return FALSE;
        v->glass = area;
        v->cols = cols;
        v->rows = rows;
        v->blurCache = cache;
        reset = TRUE;
    }
    if (reset)
        r = area;
    else if (!IntersectRect(&r, &area, input))
        return TRUE;

    left = (r.left - area.left) / STEP;
    right = (r.right - area.left + STEP - 1) / STEP;
    top = (r.top - area.top) / STEP;
    bottom = (r.bottom - area.top + STEP - 1) / STEP;
    sample = v->blurCache + cols * rows;
    horizontal = sample + cols * rows;
    for (y = top; y < bottom; ++y)
        for (x = left; x < right; ++x)
        {
            DWORD line[STEP];
            int sx = area.left + x * STEP, sy = area.top + y * STEP;
            int h = min(STEP, area.bottom - sy);
            for (k = 0; k < h; ++k)
                line[k] = Average(pixels + (sy + k) * stride + sx, 1, 0, min(STEP, area.right - sx));
            sample[y * cols + x] = Average(line, 1, 0, h);
        }
    left = max(0, left - RADIUS);
    right = min(cols, right + RADIUS);
    for (y = top; y < bottom; ++y)
        for (x = left; x < right; ++x)
            horizontal[y * cols + x] = Average(sample + y * cols, 1, max(0, x - RADIUS),
                                                min(cols, x + RADIUS + 1));
    top = max(0, top - RADIUS);
    bottom = min(rows, bottom + RADIUS);
    for (y = top; y < bottom; ++y)
        for (x = left; x < right; ++x)
            v->blurCache[y * cols + x] = Average(horizontal + x, cols, max(0, y - RADIUS),
                                                 min(rows, y + RADIUS + 1));
    return TRUE;
}

/* Reflections stay fixed to the screen as a window moves across them. */
static unsigned
Reflection(int x, int y)
{
    int phase = (x + (y * 3) / 5) & 511;
    if (phase < 70)
        return (70 - phase) / 2;
    if (phase >= 80 && phase < 94)
        return 94 - phase;
    if (phase >= 233 && phase < 330)
        return (330 - phase) / 5;
    return 0;
}

static DWORD
Glass(const DWM_SURFACE_INFO *w, const VISUAL *v, DWORD src, int x, int y)
{
    int cx = x - v->glass.left, cy = y - v->glass.top;
    int col = cx / STEP, row = cy / STEP;
    int i = row * v->cols + col, dx = col + 1 < v->cols, dy = row + 1 < v->rows ? v->cols : 0;
    const DWORD *cache = v->blurCache;
    DWORD a = Blend(cache[i], cache[i + dx], (cx % STEP) * 64);
    DWORD b = Blend(cache[i + dy], cache[i + dy + dx], (cx % STEP) * 64);
    DWORD back = Blend(a, b, (cy % STEP) * 64);
    DWORD glass = Blend(back, tint, tint >> 24);
    int red = (src >> 16) & 255, green = (src >> 8) & 255, blue = src & 255;
    unsigned light = Reflection(x, y);

    /* The Sky bitmaps use fixed channel differences for their glass ramps.
     * Leave text, icons, button artwork and classic GDI backgrounds intact. */
    if (v->taskbar)
    {
        if (green - red == 20 && blue - red == 37 && red <= 51)
            return Blend(Blend(back, src, 182), 0xc6eaff, light / 2);
        return src;
    }
    if (Inside(&w->Client, x, y))
    {
        glass = Blend(glass, 0xffffff, light + 24);
        if (!(src & 0xffffff))
            return glass;
        return Blend(glass, src, (src >> 24) ? src >> 24 : 175);
    }
    /* USER paints menu text and highlights directly into the non-client
     * surface. Shade only the style's MenuBar background below the caption. */
    if ((src & 0xffffff) == 0xeef3fa && y < w->Client.top)
    {
        int bottom = w->Client.top - y - 1;
        return bottom == 0 ? 0xb6c5dc : Blend(0xe5edf8, 0xf6f9fd, min(256, bottom * 14));
    }
    if (green - red == 26 && blue - red == 46 && red >= 93 && red <= 192)
        return Blend(glass, src, 180);
    if (green - red == 40 && blue - red == 60 && red >= 124 && red <= 166)
    {
        glass = Blend(glass, 0x358ac8, 52);
        return Blend(glass, 0xffffff, light + 20 + (red - 124) * 3);
    }
    if (green - red == 11 && blue - red == 21 && red >= 183 && red <= 225)
    {
        glass = Blend(back, 0xd9e7f2, 153);
        return Blend(glass, 0xffffff, light + red - 183);
    }
    return src;
}

static BOOL
InMask(const RGNDATA *mask, int x, int y)
{
    const RECT *rects = (const RECT *)mask->Buffer;
    DWORD lo = 0, hi = mask->rdh.nCount;
    /* GetRegionData orders rectangles by scan band, then by x. */
    while (lo < hi)
    {
        DWORD mid = lo + (hi - lo) / 2;
        if (rects[mid].bottom <= y || (rects[mid].top <= y && rects[mid].right <= x))
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < mask->rdh.nCount && Inside(&rects[lo], x, y);
}

static void
DrawPreviews(ULONG index, RECT damage)
{
    PREVIEW *p;
    const DWM_SURFACE_INFO *w = scene->Windows + index;
    for (p = previews; p; p = p->next)
    {
        ULONG j;
        int x, y, stride;
        ULONG stepX, stepY;
        RECT r, src, dest, bounds;
        const DWM_SURFACE_INFO *s;
        DWM_SURFACE_INFO custom = {0};
        VISUAL *source;
        const DWM_COMMAND *image;
        if (p->dest != w->Window || !p->props.fVisible)
            continue;
        source = GetVisual(p->source);
        if (!source)
            continue;
        image = source->iconic ? source->iconic : source->live;
        if (image)
        {
            custom.Bits = (const DWORD *)(image + 1);
            custom.Bounds.right = image->BitmapSize.cx;
            custom.Bounds.bottom = image->BitmapSize.cy;
            custom.Client = custom.Bounds;
            s = &custom;
        }
        else
        {
            for (j = 0; j < count && scene->Windows[j].Window != p->source; ++j)
                ;
            if (j == count)
                continue;
            s = scene->Windows + j;
        }
        src = p->props.fSourceClientAreaOnly ? s->Client : s->Bounds;
        OffsetRect(&src, -s->Bounds.left, -s->Bounds.top);
        stride = Width(&s->Bounds);
        SetRect(&bounds, 0, 0, stride, Height(&s->Bounds));
        if (!IntersectRect(&src, &src, &bounds))
            continue;
        if ((p->props.dwFlags & DWM_TNP_RECTSOURCE) &&
            !IntersectRect(&src, &src, &p->props.rcSource))
            continue;
        dest = w->Client;
        if (p->props.dwFlags & DWM_TNP_RECTDESTINATION)
        {
            dest = p->props.rcDestination;
            OffsetRect(&dest, w->Client.left, w->Client.top);
        }
        if (!IntersectRect(&r, &w->Client, &dest) || !IntersectRect(&r, &r, &damage))
            continue;
        /* Fixed-point bilinear sampling keeps text legible without a
         * division per pixel. Clamp the final tap to the source rectangle. */
        stepX = ((Width(&src) - 1) << 16) / max(1, Width(&dest) - 1);
        stepY = ((Height(&src) - 1) << 16) / max(1, Height(&dest) - 1);
        for (y = r.top; y < r.bottom; ++y)
        {
            ULONG fy = (y - dest.top) * stepY, fx = (r.left - dest.left) * stepX;
            int sy = src.top + (fy >> 16);
            const DWORD *row = s->Bits + sy * stride;
            const DWORD *next = sy + 1 < src.bottom ? row + stride : row;
            for (x = r.left; x < r.right; ++x, fx += stepX)
            {
                int k = y * screen.right + x;
                if (cover[k] >= index)
                {
                    int sx = src.left + (fx >> 16), end = min(sx + 1, src.right - 1);
                    if (!image && source->shape && !InMask(source->shape, sx, sy))
                        continue;
                    DWORD a = Blend(row[sx], row[end], (fx >> 8) & 255);
                    DWORD b = Blend(next[sx], next[end], (fx >> 8) & 255);
                    DWORD sample = Blend(a, b, (fy >> 8) & 255);
                    pixels[k] = Blend(pixels[k], sample, p->props.opacity + (p->props.opacity == 255));
                }
            }
        }
    }
}

static BOOL
DrawLayer(ULONG i, VISUAL *v, const RECT *damage, const RECT *under)
{
    const DWM_SURFACE_INFO *w = scene->Windows + i;
    RECT bounds = w->Bounds, r;
    const MARGINS *m = &v->margins;
    BOOL glass = HasGlass(w, v), shadow = Framed(w, v) && !(w->Style & WS_MAXIMIZE);
    int x, y, stride = screen.right;

    if (shadow)
        InflateRect(&bounds, SHADOW, SHADOW);
    if (!IntersectRect(&r, damage, &bounds))
        return TRUE;
    if (glass && !Blur(v, &w->Bounds, under, v->changed))
        return FALSE;
    for (y = r.top; y < r.bottom; ++y)
    {
        for (x = r.left; x < r.right; ++x)
        {
            int k = y * stride + x;
            DWORD src;
            int cx, cy;
            if (cover[k] < i)
                continue;
            if (!Inside(&w->Bounds, x, y))
            {
                int dx = max(0, max(w->Bounds.left - x, x - w->Bounds.right + 1));
                int dy = max(0, max(w->Bounds.top - y + 3, y - w->Bounds.bottom - 2));
                int falloff = max(0, SHADOW - dx) * max(0, SHADOW - dy);
                pixels[k] = Blend(pixels[k], 0x061426, (falloff * falloff) / (v->active ? 178 : 335));
                continue;
            }
            if (v->shape && !InMask(v->shape, x - w->Bounds.left, y - w->Bounds.top))
                continue;
            src = w->Bits[(y - w->Bounds.top) * Width(&w->Bounds) + x - w->Bounds.left];
            cx = x - w->Client.left;
            cy = y - w->Client.top;
            if (glass && (v->taskbar ||
                (!Inside(&w->Client, x, y) ? Framed(w, v) :
                 (m->cxLeftWidth < 0 || m->cxRightWidth < 0 || m->cyTopHeight < 0 ||
                  m->cyBottomHeight < 0 || cx < m->cxLeftWidth || cy < m->cyTopHeight ||
                  w->Client.right - x <= m->cxRightWidth ||
                  w->Client.bottom - y <= m->cyBottomHeight ||
                  (v->blur && (!v->region || InMask(v->region, cx, cy)))))))
                src = Glass(w, v, src, x, y);
            pixels[k] = Over(pixels[k], src, w);
        }
    }
    DrawPreviews(i, r);
    v->changed = FALSE;
    return TRUE;
}

BOOL
Present(void)
{
    RECT damage = {0}, r;
    RECT *under;
    VISUAL **layers;
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN);
    int x, y;
    ULONG i;
    HDC dc;
    HWND foreground = GetForegroundWindow();
    BOOL ok = FALSE;
    PREVIEW *p;

    if (!buffer || width != screen.right || height != screen.bottom)
    {
        if (!CreateBuffer(width, height))
            return FALSE;
        damage = screen;
    }
    if (!Snapshot(&damage))
        return FALSE;
    layers = calloc(count, sizeof(*layers));
    under = calloc(count, sizeof(*under));
    if (!layers || !under)
        goto done;
    for (i = 0; i < count; ++i)
    {
        DWM_SURFACE_INFO *w = scene->Windows + i;
        if (!(layers[i] = GetVisual(w->Window)))
            goto done;
        if (Framed(w, layers[i]) && layers[i]->active != (w->Window == foreground))
        {
            layers[i]->active = w->Window == foreground;
            layers[i]->changed = TRUE;
        }
        /* UXTheme can install the rounded caption region after the first
         * snapshot. Refresh it when the non-client area is repainted. */
        if (layers[i]->changed || (Framed(w, layers[i]) && !IsRectEmpty(&w->Dirty) &&
                                   w->Dirty.top == 0 && w->Dirty.left == 0))
        {
            HRGN shape = CreateRectRgn(0, 0, 0, 0);
            free(layers[i]->shape);
            layers[i]->shape = NULL;
            if (shape)
            {
                if (GetWindowRgn(w->Window, shape) != ERROR)
                    layers[i]->shape = CopyMask(shape);
                DeleteObject(shape);
            }
        }
        if (!IsRectEmpty(&w->Dirty) || layers[i]->changed)
            for (p = previews; p; p = p->next)
                if (p->source == w->Window && p->props.fVisible)
                {
                    VISUAL *dest = GetVisual(p->dest);
                    if (dest)
                        dest->changed = TRUE;
                }
    }
    for (i = count; i-- > 0;)
    {
        DWM_SURFACE_INFO *w = scene->Windows + i;
        VISUAL *v = layers[i];
        under[i] = damage;
        if (HasGlass(w, v) && !IsRectEmpty(&damage))
        {
            RECT expanded = damage;
            InflateRect(&expanded, HALO, HALO);
            if (IntersectRect(&r, &expanded, &w->Bounds))
                UnionRect(&damage, &damage, &r);
        }
        if (v->changed)
        {
            r = w->Bounds;
            InflateRect(&r, SHADOW, SHADOW);
        }
        else
        {
            r = w->Dirty;
            OffsetRect(&r, w->Bounds.left, w->Bounds.top);
        }
        if (!IsRectEmpty(&r))
        {
            ULONG j;
            for (j = 0; j < i; ++j)
            {
                RECT above = Opaque(scene->Windows + j, layers[j]);
                if (layers[j]->attr[DWMWA_CLOAK] || layers[j]->shape)
                    continue;
                if (HasGlass(scene->Windows + j, layers[j]))
                    InflateRect(&above, -HALO, -HALO);
                if (above.left <= r.left && above.right >= r.right &&
                    above.top <= r.top && above.bottom >= r.bottom)
                    break;
            }
            if (j == i)
                UnionRect(&damage, &damage, &r);
        }
    }
    if (!IntersectRect(&damage, &damage, &screen))
    {
        ok = TRUE;
        goto done;
    }

    /* A pixel is only drawn from the foremost opaque layer upward. */
    for (y = damage.top; y < damage.bottom; ++y)
        memset(cover + y * width + damage.left, 0xff, Width(&damage) * sizeof(*cover));
    for (i = count; i-- > 0;)
    {
        if (layers[i]->attr[DWMWA_CLOAK])
            continue;
        r = Opaque(scene->Windows + i, layers[i]);
        /* The filter needs the background just inside each glass edge. */
        if (HasGlass(scene->Windows + i, layers[i]))
            InflateRect(&r, -HALO, -HALO);
        if (IntersectRect(&r, &r, &damage))
            for (y = r.top; y < r.bottom; ++y)
                for (x = r.left; x < r.right; ++x)
                    if (!layers[i]->shape ||
                        InMask(layers[i]->shape, x - scene->Windows[i].Bounds.left,
                               y - scene->Windows[i].Bounds.top))
                        cover[y * width + x] = i;
    }
    for (i = count; i-- > 0;)
        if (!layers[i]->attr[DWMWA_CLOAK] && !DrawLayer(i, layers[i], &damage, &under[i]))
            goto done;
    dc = GetDC(NULL);
    if (dc)
    {
        ok = BitBlt(dc, damage.left, damage.top, Width(&damage), Height(&damage),
                    buffer, damage.left, damage.top, SRCCOPY);
        GdiFlush();
        ReleaseDC(NULL, dc);
        if (ok)
            ++frames;
    }
done:
    free(layers);
    free(under);
    return ok;
}
