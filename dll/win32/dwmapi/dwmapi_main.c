/*
 * Dwmapi
 *
 * Copyright 2007 Andras Kovacs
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
 *
 */

#include <windows.h>
#include <dwmapi.h>
#include "../../../base/system/dwm/channel.h"

static HRESULT
CallServer(DWM_COMMAND *cmd, DWORD_PTR *result)
{
    HWND server = DwmServer();
    COPYDATASTRUCT packet;
    DWORD_PTR value;

    if (!server && cmd->Request == DwmToggle)
        server = FindWindowW(DWM_CLASS, NULL);
    if (!server)
        return DWM_E_COMPOSITIONDISABLED;

    packet.dwData = DWM_PACKET;
    packet.cbData = sizeof(*cmd) + cmd->DataSize;
    packet.lpData = cmd;
    if (!SendMessageTimeoutW(server, WM_COPYDATA, 0, (LPARAM)&packet,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 5000, &value))
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    if (!value && cmd->Request != DwmColor)
        return E_INVALIDARG;
    if (result)
        *result = value;
    return S_OK;
}

HRESULT WINAPI DwmIsCompositionEnabled(BOOL *enabled)
{
    if (!enabled)
        return E_INVALIDARG;
    *enabled = DwmServer() != NULL;
    return S_OK;
}

HRESULT WINAPI DwmEnableComposition(UINT action)
{
    DWM_COMMAND cmd = {DwmToggle};
    if (action > 1)
        return E_INVALIDARG;
    if (!!DwmServer() == action)
        return S_OK;
    if (action && !FindWindowW(DWM_CLASS, NULL))
    {
        WCHAR path[MAX_PATH];
        STARTUPINFOW startup = {sizeof(startup)};
        PROCESS_INFORMATION process;
        UINT length = GetSystemDirectoryW(path, ARRAYSIZE(path));
        if (!length || length >= ARRAYSIZE(path) - 9)
            return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
        lstrcatW(path, L"\\dwm.exe");
        if (!CreateProcessW(path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
            return HRESULT_FROM_WIN32(GetLastError());
        /* USER input-idle can precede the first present. Only the kernel
         * registration acknowledges a fully initialized compositor. */
        for (length = 0; length < 200 && !DwmServer(); ++length)
            if (WaitForSingleObject(process.hProcess, 25) != WAIT_TIMEOUT)
                break;
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        return DwmServer() ? S_OK : HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }
    cmd.Value = action;
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmExtendFrameIntoClientArea(HWND hwnd, const MARGINS *margins)
{
    DWM_COMMAND cmd = {DwmMargins, hwnd};
    if (!hwnd || !margins)
        return E_INVALIDARG;
    cmd.Margins = *margins;
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmEnableBlurBehindWindow(HWND hwnd, const DWM_BLURBEHIND *blur)
{
    DWM_COMMAND *cmd;
    HRESULT hr;
    DWORD size = 0;
    if (!hwnd || !blur || (blur->dwFlags & ~7))
        return E_INVALIDARG;
    if ((blur->dwFlags & DWM_BB_BLURREGION) && blur->hRgnBlur)
    {
        size = GetRegionData(blur->hRgnBlur, 0, NULL);
        if (!size || size > DWM_REGION_LIMIT)
            return E_INVALIDARG;
    }
    cmd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*cmd) + size);
    if (!cmd)
        return E_OUTOFMEMORY;
    cmd->Request = DwmBlur;
    cmd->Window = hwnd;
    cmd->Value = blur->fEnable;
    cmd->Attribute = blur->dwFlags;
    cmd->DataSize = size;
    if (size && !GetRegionData(blur->hRgnBlur, size, (RGNDATA *)(cmd + 1)))
        hr = E_INVALIDARG;
    else
        hr = CallServer(cmd, NULL);
    HeapFree(GetProcessHeap(), 0, cmd);
    return hr;
}

HRESULT WINAPI DwmGetColorizationColor(DWORD *color, BOOL *opaque)
{
    DWM_COMMAND cmd = {DwmColor};
    DWORD_PTR result;
    HRESULT hr;
    if (!color || !opaque)
        return E_INVALIDARG;
    hr = CallServer(&cmd, &result);
    if (SUCCEEDED(hr))
    {
        *color = (DWORD)result;
        *opaque = (*color >> 24) == 255;
    }
    return hr;
}

HRESULT WINAPI DwmFlush(void)
{
    DWM_COMMAND cmd = {DwmSync};
    GdiFlush();
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmInvalidateIconicBitmaps(HWND hwnd)
{
    DWM_COMMAND cmd = {DwmInvalidate, hwnd};
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmSetWindowAttribute(HWND hwnd, DWORD attribute, LPCVOID data, DWORD size)
{
    DWM_COMMAND cmd = {DwmSet, hwnd};
    if (!hwnd || !data || size != sizeof(DWORD))
        return E_INVALIDARG;
    cmd.Attribute = attribute;
    cmd.Value = *(const DWORD *)data;
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmGetWindowAttribute(HWND hwnd, DWORD attribute, PVOID data, DWORD size)
{
    DWM_COMMAND cmd = {DwmGet, hwnd};
    DWORD_PTR result;
    HRESULT hr;
    if (!hwnd || !data || size < sizeof(DWORD))
        return E_INVALIDARG;
    cmd.Attribute = attribute;
    hr = CallServer(&cmd, &result);
    if (FAILED(hr))
        return hr;
    if (attribute == DWMWA_EXTENDED_FRAME_BOUNDS)
        return size >= sizeof(RECT) && GetWindowRect(hwnd, data) ? S_OK : E_INVALIDARG;
    *(DWORD *)data = (DWORD)(result - 1);
    return S_OK;
}

HRESULT WINAPI DwmRegisterThumbnail(HWND dest, HWND src, PHTHUMBNAIL thumbnail)
{
    DWM_COMMAND cmd = {DwmRegister, dest, src};
    DWORD_PTR result;
    DWORD process;
    HRESULT hr;
    if (!thumbnail || !GetWindowThreadProcessId(dest, &process) ||
        process != GetCurrentProcessId() || dest == src || !src)
        return E_INVALIDARG;
    *thumbnail = NULL;
    hr = CallServer(&cmd, &result);
    if (SUCCEEDED(hr))
        *thumbnail = (HTHUMBNAIL)result;
    return hr;
}

HRESULT WINAPI DwmUpdateThumbnailProperties(HTHUMBNAIL thumbnail, const DWM_THUMBNAIL_PROPERTIES *props)
{
    DWM_COMMAND cmd = {DwmUpdate};
    if (!thumbnail || !props)
        return E_INVALIDARG;
    cmd.Thumbnail = thumbnail;
    cmd.Props = *props;
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmUnregisterThumbnail(HTHUMBNAIL thumbnail)
{
    DWM_COMMAND cmd = {DwmUnregister};
    cmd.Thumbnail = thumbnail;
    return CallServer(&cmd, NULL);
}

HRESULT WINAPI DwmQueryThumbnailSourceSize(HTHUMBNAIL thumbnail, SIZE *size)
{
    DWM_COMMAND cmd = {DwmSource};
    DWORD_PTR result;
    RECT rect;
    HRESULT hr;
    if (!thumbnail || !size)
        return E_INVALIDARG;
    cmd.Thumbnail = thumbnail;
    hr = CallServer(&cmd, &result);
    if (FAILED(hr))
        return hr;
    if (!GetWindowRect((HWND)result, &rect))
        return E_INVALIDARG;
    size->cx = rect.right - rect.left;
    size->cy = rect.bottom - rect.top;
    return S_OK;
}

HRESULT WINAPI DwmGetTransportAttributes(BOOL *remote, BOOL *connected, DWORD *generation)
{
    if (!remote || !connected || !generation)
        return E_INVALIDARG;
    if (!DwmServer())
        return DWM_E_COMPOSITIONDISABLED;
    *remote = GetSystemMetrics(SM_REMOTESESSION);
    *connected = TRUE;
    *generation = 0;
    return S_OK;
}

HRESULT WINAPI DwmGetCompositionTimingInfo(HWND hwnd, DWM_TIMING_INFO *info)
{
    DWM_COMMAND cmd = {DwmFrames, hwnd};
    DWORD_PTR frames;
    DEVMODEW mode = {0};
    LARGE_INTEGER frequency;
    HRESULT hr;
    if (!info)
        return E_INVALIDARG;
    if (info->cbSize != sizeof(*info))
        return MILERR_MISMATCHED_SIZE;
    hr = CallServer(&cmd, &frames);
    if (FAILED(hr))
        return hr;
    ZeroMemory(info, sizeof(*info));
    info->cbSize = sizeof(*info);
    info->cFrame = info->cFrameComplete = info->cFrameDisplayed = frames - 1;
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
    {
        info->rateRefresh.uiNumerator = mode.dmDisplayFrequency;
        info->rateRefresh.uiDenominator = 1;
        QueryPerformanceFrequency(&frequency);
        info->qpcRefreshPeriod = frequency.QuadPart / mode.dmDisplayFrequency;
    }
    return S_OK;
}

/* The software compositor leaves non-client input to USER and has no
 * Media Integration Layer, DX stream, or multimedia scheduling service. */
BOOL WINAPI DwmDefWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT *result)
{
    return FALSE;
}

HRESULT WINAPI DwmEnableMMCSS(BOOL enable) { return E_NOTIMPL; }
HRESULT WINAPI DwmAttachMilContent(HWND hwnd) { return E_NOTIMPL; }
HRESULT WINAPI DwmDetachMilContent(HWND hwnd) { return E_NOTIMPL; }
HRESULT WINAPI DwmGetGraphicsStreamClient(UINT index, UUID *uuid) { return E_NOTIMPL; }
HRESULT WINAPI DwmGetGraphicsStreamTransformHint(UINT index, MilMatrix3x2D *matrix) { return E_NOTIMPL; }
HRESULT WINAPI DwmSetPresentParameters(HWND hwnd, DWM_PRESENT_PARAMETERS *params) { return E_NOTIMPL; }
/* Bitmap handles belong to the client. Copy their pixels before returning
 * so the caller can release the bitmap as soon as the call completes. */
static HRESULT
SubmitBitmap(HWND hwnd, HBITMAP bitmap, const POINT *position, DWORD flags, UINT request)
{
    BITMAP bm;
    BITMAPINFO info = {0};
    DWM_COMMAND *cmd;
    DWORD size, owner;
    HRESULT hr = E_INVALIDARG;
    HDC dc;

    if ((flags & ~DWM_SIT_DISPLAYFRAME) || !GetWindowThreadProcessId(hwnd, &owner) ||
        owner != GetCurrentProcessId() || !GetObjectW(bitmap, sizeof(bm), &bm) ||
        bm.bmBitsPixel != 32 || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > DWM_BITMAP_LIMIT / sizeof(DWORD) / bm.bmHeight)
        return E_INVALIDARG;

    size = bm.bmWidth * bm.bmHeight * sizeof(DWORD);
    cmd = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*cmd) + size);
    if (!cmd)
        return E_OUTOFMEMORY;
    cmd->Request = request;
    cmd->Window = hwnd;
    cmd->Value = flags;
    cmd->BitmapSize.cx = bm.bmWidth;
    cmd->BitmapSize.cy = bm.bmHeight;
    if (position)
        cmd->Position = *position;
    cmd->DataSize = size;
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = bm.bmWidth;
    info.bmiHeader.biHeight = -bm.bmHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    dc = CreateCompatibleDC(NULL);
    if (dc)
    {
        if (GetDIBits(dc, bitmap, 0, bm.bmHeight, cmd + 1, &info, DIB_RGB_COLORS) == bm.bmHeight)
            hr = CallServer(cmd, NULL);
        DeleteDC(dc);
    }
    HeapFree(GetProcessHeap(), 0, cmd);
    return hr;
}

HRESULT WINAPI DwmSetIconicLivePreviewBitmap(HWND hwnd, HBITMAP bmp, POINT *pos, DWORD flags)
{
    return SubmitBitmap(hwnd, bmp, pos, flags, DwmLiveBitmap);
}

HRESULT WINAPI DwmSetIconicThumbnail(HWND hwnd, HBITMAP bmp, DWORD flags)
{
    return SubmitBitmap(hwnd, bmp, NULL, flags, DwmIconicBitmap);
}

HRESULT WINAPI DwmpGetColorizationParameters(void *params)
{
    DWORD color;
    BOOL opaque;
    HRESULT hr;
    if (!params)
        return E_INVALIDARG;
    hr = DwmGetColorizationColor(&color, &opaque);
    if (SUCCEEDED(hr))
    {
        DWORD *values = params;
        values[0] = values[1] = color;
        values[2] = (color >> 24) * 100 / 255;
        values[3] = 0;
        values[4] = 100 - values[2];
        values[5] = 0;
        values[6] = opaque;
    }
    return hr;
}
