/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "dwm.h"

static HANDLE wake;
static VISUAL *visuals;
static ULONG_PTR nextId;
static BOOL active;
PREVIEW *previews;
DWORD tint = DWM_DEFAULT_COLOR, frames;

static void
ReadColor(void)
{
    HKEY key;
    DWORD value, size = sizeof(value), type;
    if (!RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
                       0, KEY_QUERY_VALUE, &key))
    {
        if (!RegQueryValueExW(key, L"ColorizationColor", NULL, &type, (BYTE *)&value,
                              &size) && type == REG_DWORD && size == sizeof(value))
            tint = value;
        RegCloseKey(key);
    }
}

VISUAL *
GetVisual(HWND hwnd)
{
    VISUAL *v;
    WCHAR name[64];

    for (v = visuals; v; v = v->next)
        if (v->hwnd == hwnd)
            return v;

    v = calloc(1, sizeof(*v));
    if (v)
    {
        v->hwnd = hwnd;
        v->next = visuals;
        v->changed = TRUE;
        v->taskbar = GetClassNameW(hwnd, name, ARRAYSIZE(name)) &&
                     !lstrcmpiW(name, L"Shell_TrayWnd");
        visuals = v;
    }
    return v;
}

RGNDATA *
CopyMask(HRGN region)
{
    DWORD bytes = GetRegionData(region, 0, NULL);
    RGNDATA *data;
    if (bytes < sizeof(RGNDATAHEADER) || bytes > DWM_REGION_LIMIT)
        return NULL;
    data = malloc(bytes);
    if (data && !GetRegionData(region, bytes, data))
    {
        free(data);
        return NULL;
    }
    return data;
}

static void
Prune(BOOL all)
{
    VISUAL **link = &visuals;
    PREVIEW **item = &previews;
    while (*item)
    {
        PREVIEW *p = *item;
        if (all || !IsWindow(p->source) || !IsWindow(p->dest))
        {
            VISUAL *dest;
            if (!all && IsWindow(p->dest) && (dest = GetVisual(p->dest)))
                dest->changed = TRUE;
            *item = p->next;
            free(p);
        }
        else
            item = &p->next;
    }
    while (*link)
    {
        VISUAL *v = *link;
        if (all || !IsWindow(v->hwnd))
        {
            *link = v->next;
            free(v->iconic);
            free(v->live);
            free(v->region);
            free(v->shape);
            free(v->blurCache);
            free(v);
        }
        else
            link = &v->next;
    }
}

static BOOL
Toggle(HWND hwnd, BOOL enable)
{
    if (active == enable)
        return TRUE;
    if (enable)
    {
        if (!GetDCEx(hwnd, (HRGN)wake, DCX_DWM_ATTACH))
            return FALSE;
        active = TRUE;
        /* Report enabled only after the first successful screen transfer. */
        if (!Present() || !GetDCEx(NULL, NULL, DCX_DWM_READY))
        {
            Toggle(hwnd, FALSE);
            return FALSE;
        }
    }
    else
    {
        GetDCEx(NULL, NULL, DCX_DWM_DETACH);
        active = FALSE;
        ReleaseScene();
        Prune(TRUE);
    }
    return TRUE;
}

static BOOL
Render(HWND hwnd)
{
    if (!active)
        return FALSE;
    Prune(FALSE);
    if (Present())
        return TRUE;
    Toggle(hwnd, FALSE);
    return FALSE;
}

static LRESULT
PreviewRequest(const DWM_COMMAND *cmd)
{
    PREVIEW **link = &previews, *p;
    VISUAL *v;
    if (cmd->Request == DwmRegister)
    {
        if (!cmd->Source || GetAncestor(cmd->Source, GA_ROOT) != cmd->Source ||
            !cmd->Window || GetAncestor(cmd->Window, GA_ROOT) != cmd->Window ||
            cmd->Window == cmd->Source)
            return 0;
        p = calloc(1, sizeof(*p));
        if (!p)
            return 0;
        p->next = previews;
        p->source = cmd->Source;
        p->dest = cmd->Window;
        p->props.opacity = 255;
        p->id = (HTHUMBNAIL)++nextId;
        previews = p;
        return (LRESULT)p->id;
    }

    while (*link && (*link)->id != cmd->Thumbnail)
        link = &(*link)->next;
    if (!(p = *link))
        return 0;
    if (cmd->Request == DwmSource)
        return (LRESULT)p->source;
    if (!(v = GetVisual(p->dest)))
        return 0;
    if (cmd->Request == DwmUnregister)
    {
        *link = p->next;
        free(p);
    }
    else
    {
        DWORD flags = cmd->Props.dwFlags;
        if (flags & ~31u)
            return 0;
        if (flags & DWM_TNP_RECTDESTINATION)
        {
            const RECT *r = &cmd->Props.rcDestination;
            if (IsRectEmpty(r) || r->left < -65536 || r->top < -65536 ||
                r->right > 65536 || r->bottom > 65536)
                return 0;
            p->props.rcDestination = *r;
        }
        if (flags & DWM_TNP_RECTSOURCE)
            p->props.rcSource = cmd->Props.rcSource;
        if (flags & DWM_TNP_OPACITY)
            p->props.opacity = cmd->Props.opacity;
        if (flags & DWM_TNP_VISIBLE)
            p->props.fVisible = cmd->Props.fVisible;
        if (flags & DWM_TNP_SOURCECLIENTAREAONLY)
            p->props.fSourceClientAreaOnly = cmd->Props.fSourceClientAreaOnly;
        p->props.dwFlags |= flags;
    }
    v->changed = TRUE;
    SetEvent(wake);
    return TRUE;
}

static LRESULT
Dispatch(HWND hwnd, const DWM_COMMAND *cmd)
{
    DWORD attr = cmd->Attribute;
    VISUAL *v;
    if (cmd->Request == DwmToggle)
        return Toggle(hwnd, !!cmd->Value);
    if (!active)
        return 0;
    switch (cmd->Request)
    {
        case DwmSync:
            return Render(hwnd);
        case DwmColor:
            return tint;
        case DwmFrames:
            return frames + 1;
        case DwmRegister:
        case DwmUpdate:
        case DwmUnregister:
        case DwmSource:
            return PreviewRequest(cmd);
    }

    if (!cmd->Window || GetAncestor(cmd->Window, GA_ROOT) != cmd->Window ||
        !(v = GetVisual(cmd->Window)))
        return 0;
    switch (cmd->Request)
    {
        case DwmGet:
            if (!attr || attr >= DWMWA_LAST || attr == DWMWA_CAPTION_BUTTON_BOUNDS)
                return 0;
            if (attr == DWMWA_NCRENDERING_ENABLED)
                return 1 + (v->attr[DWMWA_NCRENDERING_POLICY] != DWMNCRP_DISABLED);
            if (attr == DWMWA_CLOAKED)
                return 1 + !!v->attr[DWMWA_CLOAK];
            return 1 + v->attr[attr];
        case DwmSet:
            if (attr <= DWMWA_NCRENDERING_ENABLED || attr >= DWMWA_LAST ||
                attr == DWMWA_CAPTION_BUTTON_BOUNDS || attr == DWMWA_EXTENDED_FRAME_BOUNDS ||
                attr == DWMWA_CLOAKED)
                return 0;
            if (attr == DWMWA_NCRENDERING_POLICY || attr == DWMWA_FLIP3D_POLICY)
            {
                if (cmd->Value > 2)
                    return 0;
                v->attr[attr] = cmd->Value;
            }
            else
                v->attr[attr] = !!cmd->Value;
            break;
        case DwmMargins:
            v->margins = cmd->Margins;
            break;
        case DwmBlur:
            if (attr & DWM_BB_BLURREGION)
            {
                HRGN region = NULL;
                if (cmd->DataSize)
                {
                    const RGNDATA *data = (const RGNDATA *)(cmd + 1);
                    if (cmd->DataSize < sizeof(RGNDATAHEADER) ||
                        data->rdh.dwSize != sizeof(RGNDATAHEADER) ||
                        data->rdh.nCount > (cmd->DataSize - sizeof(RGNDATAHEADER)) / sizeof(RECT))
                        return 0;
                    region = ExtCreateRegion(NULL, cmd->DataSize, data);
                    if (!region)
                        return 0;
                }
                free(v->region);
                v->region = region ? CopyMask(region) : NULL;
                if (region)
                {
                    DeleteObject(region);
                    if (!v->region)
                        return 0;
                }
            }
            if (attr & DWM_BB_ENABLE)
                v->blur = cmd->Value;
            break;
        case DwmIconicBitmap:
        case DwmLiveBitmap:
        {
            DWM_COMMAND **slot = cmd->Request == DwmIconicBitmap ? &v->iconic : &v->live;
            LONG width = cmd->BitmapSize.cx, height = cmd->BitmapSize.cy;
            DWM_COMMAND *copy;
            if (width <= 0 || height <= 0 || width > DWM_BITMAP_LIMIT / sizeof(DWORD) / height ||
                cmd->DataSize != width * height * sizeof(DWORD))
                return 0;
            copy = malloc(sizeof(*cmd) + cmd->DataSize);
            if (!copy)
                return 0;
            memcpy(copy, cmd, sizeof(*cmd) + cmd->DataSize);
            free(*slot);
            *slot = copy;
            break;
        }
        case DwmInvalidate:
            free(v->iconic);
            free(v->live);
            v->iconic = v->live = NULL;
            break;
        default:
            return 0;
    }
    v->changed = TRUE;
    if (cmd->Request == DwmInvalidate || cmd->Request == DwmIconicBitmap || cmd->Request == DwmLiveBitmap)
    {
        PREVIEW *p;
        for (p = previews; p; p = p->next)
            if (p->source == v->hwnd && p->props.fVisible)
            {
                VISUAL *dest = GetVisual(p->dest);
                if (dest)
                    dest->changed = TRUE;
            }
    }
    SetEvent(wake);
    return TRUE;
}

static LRESULT CALLBACK
ManagerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_COPYDATA)
    {
        const COPYDATASTRUCT *packet = (COPYDATASTRUCT *)lp;
        const DWM_COMMAND *cmd;
        if (!packet || packet->dwData != DWM_PACKET || packet->cbData < sizeof(*cmd) ||
            packet->cbData > sizeof(*cmd) + DWM_BITMAP_LIMIT)
            return 0;
        cmd = packet->lpData;
        if (!cmd || cmd->DataSize != packet->cbData - sizeof(*cmd))
            return 0;
        if (cmd->Request != DwmIconicBitmap && cmd->Request != DwmLiveBitmap &&
            cmd->DataSize > DWM_REGION_LIMIT)
            return 0;
        return Dispatch(hwnd, cmd);
    }
    if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE)
    {
        VISUAL *v;
        ReadColor();
        for (v = visuals; v; v = v->next)
            v->changed = TRUE;
        SetEvent(wake);
    }
    if (msg == WM_DESTROY)
    {
        Toggle(hwnd, FALSE);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE instance, HINSTANCE previous, LPWSTR command, int show)
{
    WNDCLASSW wc = {0};
    HWND hwnd;
    MSG msg;
    DWORD status;

    if (FindWindowW(DWM_CLASS, NULL))
        return 1;
    wc.lpfnWndProc = ManagerProc;
    wc.hInstance = instance;
    wc.lpszClassName = DWM_CLASS;
    wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!wake || !RegisterClassW(&wc))
        return 1;
    hwnd = CreateWindowW(DWM_CLASS, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!hwnd)
        return 1;
    ReadColor();
    if (!Toggle(hwnd, TRUE))
        return 1;

    for (;;)
    {
        status = MsgWaitForMultipleObjects(1, &wake, FALSE, INFINITE, QS_ALLINPUT);
        if (status == WAIT_FAILED)
            break;
        if (status == WAIT_OBJECT_0)
            Render(hwnd);
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
done:
    Toggle(hwnd, FALSE);
    CloseHandle(wake);
    return 0;
}
