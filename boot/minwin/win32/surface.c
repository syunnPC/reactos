/*
 * PROJECT:     ReactOS MinWin
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Win32 presentation and input for native surfaces
 */

#include <ndk/lpcfuncs.h>
#include <ndk/obfuncs.h>
#include <reactos/subsys/surface.h>
#include <winbase.h>
#include <wingdi.h>
#include <winuser.h>

#include <undocuser.h>
#include <reactos/libs/libpng/png.h>

#if _WIN32_WINNT < 0x0600
BOOL WINAPI AddClipboardFormatListener(HWND Window);
#endif
NTSTATUS NTAPI RtlUnicodeToUTF8N(PCHAR Destination, ULONG Capacity, PULONG Written, PCWSTR Source, ULONG Size);

#include "window.h"
#include "output.h"

typedef struct _CLIENT
{
    HANDLE Port, Signal;
    REMOTE_PORT_VIEW View;
    HANDLE ProcessId;
    struct _CLIENT *Next;
    ULONG WindowId;
    HWND Window;
    RECT Bounds;
    WINDOW_STATE State;
    NT_SURFACE_LAYOUT Layout;
    FRAME Frame;
    BOOL GuestCursor, Captured, Popup, ClipWatch;
    NT_SURFACE_RECT *Damage;
    ULONG DamageCount, Capacity;
    NTSTATUS Result;
    SURFACE_MESSAGE Waiter;
    ULONG Head, Count;
    NT_SURFACE_EVENT Events[128];
} CLIENT, *PCLIENT;

static const WCHAR SurfaceClass[] = L"NativeSurface";
static HWND Manager;
static HANDLE Listener;
static FRAME Wallpaper;
static PCLIENT Windows;
static ULONG LastWindowId;

static NTSTATUS
CopyRectangle(PCLIENT Source, PULONG Pixels, const NT_SURFACE_RECT *Damage);

PFRAME
FindFrame(HWND Window)
{
    PCLIENT Client;

    if (Window == Manager)
        return &Wallpaper;
    for (Client = Windows; Client; Client = Client->Next)
    {
        if (Client->Window == Window)
            return &Client->Frame;
    }
    return NULL;
}

static ULONG
DesktopColor(VOID)
{
    COLORREF Color = GetSysColor(COLOR_DESKTOP);
    return RGB(GetBValue(Color), GetGValue(Color), GetRValue(Color));
}

static VOID
InvalidateOverlays(HWND Source, const RECT *Damage)
{
    PCLIENT Client;

    for (Client = Windows; Client; Client = Client->Next)
    {
        RECT Rect;
        if (!Client->Window || Client->Window == Source || !Client->Frame.Alpha)
            continue;
        if (Damage)
        {
            Rect = *Damage;
            MapWindowPoints(Source, Client->Window, (PPOINT)&Rect, 2);
        }
        InvalidateRect(Client->Window, Damage ? &Rect : NULL, FALSE);
    }
}

static BOOL
PositionWallpaper(VOID)
{
    return SetWindowPos(
        Manager, HWND_BOTTOM, GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static NTSTATUS
SetWallpaper(PCLIENT Client)
{
    PULONG Pixels = NULL;
    SIZE_T Bytes;

    if (Client)
    {
        NT_SURFACE_RECT Full = {0, 0, Client->Layout.Width, Client->Layout.Height};
        NTSTATUS Status;

        if (!Client->Layout.Width)
            return STATUS_INVALID_PARAMETER;
        Bytes = (SIZE_T)Client->Layout.Width * Client->Layout.Height * sizeof(ULONG);
        Pixels = HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Pixels)
            return STATUS_NO_MEMORY;
        Status = CopyRectangle(Client, Pixels, &Full);
        if (!NT_SUCCESS(Status))
        {
            HeapFree(GetProcessHeap(), 0, Pixels);
            return Status;
        }
        if ((GetShellWindow() != Manager && !SetShellWindow(Manager)) || !PositionWallpaper())
        {
            HeapFree(GetProcessHeap(), 0, Pixels);
            return STATUS_UNSUCCESSFUL;
        }
        Wallpaper.Image.Width = Wallpaper.Image.Pitch = Client->Layout.Width;
        Wallpaper.Image.Height = Client->Layout.Height;
        Wallpaper.Fit = TRUE;
        Wallpaper.Alpha = Client->Layout.Format == NtSurfaceArgb8888;
    }
    else
        ShowWindow(Manager, SW_HIDE);

    if (Wallpaper.Image.Pixels)
        HeapFree(GetProcessHeap(), 0, Wallpaper.Image.Pixels);
    Wallpaper.Image.Pixels = Pixels;
    if (Pixels)
        InvalidateRect(Manager, NULL, FALSE);
    InvalidateOverlays(Manager, NULL);
    return STATUS_SUCCESS;
}

static VOID
QueueEvent(PCLIENT Client, ULONG Type, LONG X, LONG Y, ULONG Code, LONG Value)
{
    NT_SURFACE_EVENT Event = {Type, X, Y, Code, Value};
    ULONG Tail = (Client->Head + Client->Count) % ARRAYSIZE(Client->Events);
    ULONG Last = (Tail + ARRAYSIZE(Client->Events) - 1) % ARRAYSIZE(Client->Events);

    if (Client->Waiter.Header.MessageId)
    {
        Client->Waiter.Data.Event = Event;
        Client->Waiter.Status = STATUS_SUCCESS;
        NtReplyPort(Client->Port, &Client->Waiter.Header);
        Client->Waiter.Header.MessageId = 0;
        return;
    }

    if (Client->Count && (Type == NtSurfaceMotion || Type == NtSurfaceResize) && Client->Events[Last].Type == Type)
    {
        Client->Events[Last] = Event;
        return;
    }
    /* A stalled reader must not exhaust the session heap or retain stuck keys. */
    if (Client->Count == ARRAYSIZE(Client->Events))
    {
        Client->Head = 0;
        Client->Count = Tail = 1;
        RtlZeroMemory(&Client->Events[0], sizeof(Event));
        Client->Events[0].Type = NtSurfaceInputLost;
    }
    Client->Events[Tail] = Event;
    if (!Client->Count++ && Client->Signal)
        NtSetEvent(Client->Signal, NULL);
}

/* Clipboard payloads are private copies. Never parse data in the remote view. */
typedef struct
{
    PUCHAR Data;
    ULONG Size;
} CLIP_DATA;

typedef struct
{
    DWORD Offset;
    POINT Point;
    BOOL NonClient, Wide;
} CLIP_DROPFILES;

/* A Wayland PNG is published in three native representations. */
enum { ClipDib = NtSurfaceClipCount, ClipDibV5, ClipFormatCount };
static UINT ClipFormats[ClipFormatCount];
static DWORD ClipSequence;
static LUID ManagerLogon;
static BOOL ClipReady;

static BOOL
AllocateClip(CLIP_DATA *Blob, ULONG Size)
{
    if (Size > NT_SURFACE_CLIP_LIMIT)
        return FALSE;
    Blob->Size = Size;
    Blob->Data = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Size + 1);
    return Blob->Data != NULL;
}

static VOID
ReleaseClip(CLIP_DATA *Blob)
{
    if (Blob->Data)
        HeapFree(GetProcessHeap(), 0, Blob->Data);
    Blob->Data = NULL;
    Blob->Size = 0;
}

static BOOL
CopyClip(CLIP_DATA *Blob, const VOID *Data, ULONG Size)
{
    if (!AllocateClip(Blob, Size))
        return FALSE;
    if (Size)
        RtlCopyMemory(Blob->Data, Data, Size);
    return TRUE;
}

static BOOL
ExportText(PCWSTR Text, ULONG Bytes, CLIP_DATA *Out)
{
    ULONG i, Size, Length = 0;

    while (Length < Bytes / sizeof(WCHAR) && Text[Length])
        ++Length;
    if (Length == Bytes / sizeof(WCHAR) ||
        RtlUnicodeToUTF8N(NULL, 0, &Size, Text, Length * sizeof(WCHAR)) != STATUS_SUCCESS ||
        !AllocateClip(Out, Size) ||
        RtlUnicodeToUTF8N((PCHAR)Out->Data, Size, &Size, Text, Length * sizeof(WCHAR)) != STATUS_SUCCESS)
        return FALSE;
    for (i = Length = 0; i < Size; ++i)
    {
        if (Out->Data[i] == '\r' && i + 1 < Size && Out->Data[i + 1] == '\n')
            continue;
        Out->Data[Length++] = Out->Data[i];
    }
    Out->Size = Length;
    return TRUE;
}

static BOOL
ImportText(PCCH Text, ULONG Size, CLIP_DATA *Out)
{
    ULONG i, Length, Extra = 0;
    PWSTR Wide;

    if (RtlUTF8ToUnicodeN(NULL, 0, &Length, Text, Size) != STATUS_SUCCESS)
        return FALSE;
    for (i = 0; i < Size; ++i)
    {
        if (!Text[i])
            return FALSE;
        if (Text[i] == '\n' && (!i || Text[i - 1] != '\r'))
            ++Extra;
    }
    if (!AllocateClip(Out, Length + (Extra + 1) * sizeof(WCHAR)))
        return FALSE;
    Wide = (PWSTR)Out->Data;
    if (RtlUTF8ToUnicodeN(Wide, Length, &Length, Text, Size) != STATUS_SUCCESS)
        return FALSE;
    for (i = Length / sizeof(WCHAR); i && Extra; --i)
    {
        Wide[i - 1 + Extra] = Wide[i - 1];
        if (Wide[i - 1] == '\n' && (i == 1 || Wide[i - 2] != '\r'))
            Wide[i - 1 + --Extra] = '\r';
    }
    return TRUE;
}

static BOOL
HtmlOffset(PCCH Data, ULONG Size, PCSTR Field, PULONG Offset)
{
    ULONG i, Start, Value = 0, Length = strlen(Field);

    for (i = 0; i + Length < Size && i < 4096; ++i)
    {
        if ((i && Data[i - 1] != '\n') || memcmp(Data + i, Field, Length))
            continue;
        i += Length;
        while (i < Size && Data[i] == ' ')
            ++i;
        Start = i;
        while (i < Size && Data[i] >= '0' && Data[i] <= '9')
        {
            if (Value > NT_SURFACE_CLIP_LIMIT / 10)
                return FALSE;
            Value = Value * 10 + Data[i++] - '0';
        }
        if (Start == i || i >= Size || (Data[i] != '\r' && Data[i] != '\n') || Value > Size)
            return FALSE;
        *Offset = Value;
        return TRUE;
    }
    return FALSE;
}

static BOOL
ExportHtml(PCCH Data, ULONG Size, CLIP_DATA *Out)
{
    ULONG Start, End, Length;
    return HtmlOffset(Data, Size, "StartFragment:", &Start) &&
           HtmlOffset(Data, Size, "EndFragment:", &End) && Start <= End &&
           RtlUTF8ToUnicodeN(NULL, 0, &Length, Data + Start, End - Start) == STATUS_SUCCESS &&
           CopyClip(Out, Data + Start, End - Start);
}

static BOOL
ImportHtml(PCCH Data, ULONG Size, CLIP_DATA *Out)
{
    static const CHAR Header[] = "Version:0.9\r\nStartHTML:%010lu\r\nEndHTML:%010lu\r\n"
                                 "StartFragment:%010lu\r\nEndFragment:%010lu\r\n";
    static const CHAR Prefix[] = "<html><body><!--StartFragment-->";
    static const CHAR Suffix[] = "<!--EndFragment--></body></html>";
    CHAR Buffer[160];
    ULONG Length, Start, End, Total;

    if (memchr(Data, 0, Size) || RtlUTF8ToUnicodeN(NULL, 0, &Length, Data, Size) != STATUS_SUCCESS)
        return FALSE;
    Length = wsprintfA(Buffer, Header, 0ul, 0ul, 0ul, 0ul);
    Start = Length + sizeof(Prefix) - 1;
    End = Start + Size;
    Total = End + sizeof(Suffix) - 1;
    if (!AllocateClip(Out, Total + 1))
        return FALSE;
    wsprintfA((PSTR)Out->Data, Header, Length, Total, Start, End);
    RtlCopyMemory(Out->Data + Length, Prefix, sizeof(Prefix) - 1);
    RtlCopyMemory(Out->Data + Start, Data, Size);
    RtlCopyMemory(Out->Data + End, Suffix, sizeof(Suffix));
    return TRUE;
}

static BOOL
ExportDib(const BITMAPINFOHEADER *Header, ULONG Bytes, CLIP_DATA *Out)
{
    png_image Image = {0};
    png_alloc_size_t Size = 0;
    ULONG Offset, Stride;
    const BYTE *Pixels;
    LONG Step;

    if (Bytes < sizeof(*Header) || Header->biSize < sizeof(*Header) || Header->biSize > Bytes ||
        Header->biWidth <= 0 || !Header->biHeight || Header->biHeight == MINLONG ||
        Header->biPlanes != 1 || (Header->biBitCount != 24 && Header->biBitCount != 32) ||
        Header->biWidth > (LONG)(NT_SURFACE_CLIP_LIMIT / 4))
        return FALSE;
    Offset = Header->biSize;
    if (Header->biCompression == BI_BITFIELDS && Header->biBitCount == 32)
    {
        const DWORD *Masks = (const DWORD *)(Header + 1);
        if (Bytes < sizeof(*Header) + 12 || Masks[0] != 0xff0000 || Masks[1] != 0xff00 || Masks[2] != 0xff)
            return FALSE;
        if (Offset == sizeof(*Header))
            Offset += 12;
        else if (Offset < sizeof(*Header) + 12)
            return FALSE;
    }
    else if (Header->biCompression != BI_RGB)
        return FALSE;
    if (Header->biClrUsed > (Bytes - Offset) / sizeof(RGBQUAD))
        return FALSE;
    Offset += Header->biClrUsed * sizeof(RGBQUAD);
    Image.version = PNG_IMAGE_VERSION;
    Image.width = Header->biWidth;
    Image.height = Header->biHeight < 0 ? -Header->biHeight : Header->biHeight;
    Image.format = Header->biBitCount == 32 ? PNG_FORMAT_BGRA : PNG_FORMAT_BGR;
    Stride = (Image.width * (Header->biBitCount / 8) + 3) & ~3u;
    if (Image.height > (Bytes - Offset) / Stride)
        return FALSE;
    Pixels = (const BYTE *)Header + Offset;
    /* libpng interprets a negative row stride as bottom-up storage. */
    Step = Header->biHeight < 0 ? (LONG)Stride : -(LONG)Stride;
    if (!png_image_write_to_memory(&Image, NULL, &Size, 0, Pixels, Step, NULL) ||
        Size > NT_SURFACE_CLIP_LIMIT || !AllocateClip(Out, (ULONG)Size) ||
        !png_image_write_to_memory(&Image, Out->Data, &Size, 0, Pixels, Step, NULL))
        return FALSE;
    Out->Size = (ULONG)Size;
    return TRUE;
}

static BOOL
ImportPng(const VOID *Data, ULONG Size, CLIP_DATA *Out)
{
    png_image Image = {0};
    BITMAPINFOHEADER *Header;
    BOOL Result = FALSE;

    Image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&Image, Data, Size))
        return FALSE;
    Image.format = PNG_FORMAT_BGRA;
    if (Image.height && Image.width && Image.width <= (NT_SURFACE_CLIP_LIMIT - sizeof(*Header)) / 4 / Image.height &&
        AllocateClip(Out, sizeof(*Header) + Image.width * Image.height * 4))
    {
        Header = (BITMAPINFOHEADER *)Out->Data;
        Header->biSize = sizeof(*Header);
        Header->biWidth = Image.width;
        Header->biHeight = -(LONG)Image.height;
        Header->biPlanes = 1;
        Header->biBitCount = 32;
        Header->biSizeImage = Image.width * Image.height * 4;
        Result = png_image_finish_read(&Image, NULL, Header + 1, 0, NULL) != 0;
    }
    png_image_free(&Image);
    return Result;
}

static BOOL
MakeDibV5(const CLIP_DATA *Dib, CLIP_DATA *Out)
{
    const BITMAPINFOHEADER *Header = (const BITMAPINFOHEADER *)Dib->Data;
    BITMAPV5HEADER *V5;

    if (!AllocateClip(Out, sizeof(*V5) + Header->biSizeImage))
        return FALSE;
    V5 = (BITMAPV5HEADER *)Out->Data;
    RtlCopyMemory(V5, Header, sizeof(*Header));
    V5->bV5Size = sizeof(*V5);
    V5->bV5Compression = BI_BITFIELDS;
    V5->bV5RedMask = 0x00ff0000;
    V5->bV5GreenMask = 0x0000ff00;
    V5->bV5BlueMask = 0x000000ff;
    V5->bV5AlphaMask = 0xff000000;
    V5->bV5CSType = LCS_sRGB;
    V5->bV5Intent = LCS_GM_IMAGES;
    RtlCopyMemory(V5 + 1, Header + 1, Header->biSizeImage);
    return TRUE;
}

static BOOL
DriveLetter(WCHAR Ch)
{
    return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z');
}

static BOOL
ValidPath(PCWSTR Path, ULONG Length)
{
    ULONG i, Start = 3;

    if (Length < 4 || Length >= 32767 || !DriveLetter(Path[0]) || Path[1] != ':' ||
        Path[2] != '\\' || RtlIsDosDeviceName_U(Path))
        return FALSE;
    for (i = 3; i <= Length; ++i)
    {
        if (i == Length || Path[i] == '\\')
        {
            if (i == Start || Path[i - 1] == '.' || Path[i - 1] == ' ')
                return FALSE;
            Start = i + 1;
        }
        else if (Path[i] < 32 || wcschr(L"/:*?\"<>|", Path[i]))
            return FALSE;
    }
    return TRUE;
}

static BOOL
Unreserved(UCHAR Ch)
{
    return DriveLetter(Ch) || (Ch >= '0' && Ch <= '9') || Ch == '-' || Ch == '_' || Ch == '.' || Ch == '~';
}

static INT
HexDigit(UCHAR Ch)
{
    if (Ch >= '0' && Ch <= '9')
        return Ch - '0';
    Ch |= 32;
    return Ch >= 'a' && Ch <= 'f' ? Ch - 'a' + 10 : -1;
}

static const CHAR FilePrefix[] = "file:///mnt/";

static BOOL
ImportUris(PUCHAR Bytes, ULONG Size, CLIP_DATA *Out)
{
    CLIP_DROPFILES *Drop;
    PWSTR Path;
    ULONG i = 0, Used = 0;

    if (!AllocateClip(Out, sizeof(*Drop) + (Size + 1) * sizeof(WCHAR)))
        return FALSE;
    Drop = (CLIP_DROPFILES *)Out->Data;
    Drop->Offset = sizeof(*Drop);
    Drop->Wide = TRUE;
    Path = (PWSTR)(Drop + 1);
    while (i < Size)
    {
        ULONG Start = i, End, Length, n = 0;
        while (i < Size && Bytes[i] != '\n')
            ++i;
        End = i;
        if (i < Size)
            ++i;
        if (End > Start && Bytes[End - 1] == '\r')
            --End;
        if (End == Start || Bytes[Start] == '#')
            continue;
        if (End - Start < sizeof(FilePrefix) + 2 || memcmp(Bytes + Start, FilePrefix, sizeof(FilePrefix) - 1))
            return FALSE;
        Start += sizeof(FilePrefix) - 1;
        if (!DriveLetter(Bytes[Start]) || Bytes[Start + 1] != '/')
            return FALSE;
        Path[Used] = Bytes[Start] & ~32;
        Path[Used + 1] = ':';
        for (++Start; Start < End; ++Start)
        {
            UCHAR Ch = Bytes[Start];
            if (Ch == '%')
            {
                INT High, Low;
                if (End - Start < 3 || (High = HexDigit(Bytes[Start + 1])) < 0 ||
                    (Low = HexDigit(Bytes[Start + 2])) < 0)
                    return FALSE;
                Ch = High * 16 + Low;
                if (Ch == '/' || Ch == '\\' || !Ch)
                    return FALSE;
                Start += 2;
            }
            else if (Ch == '/')
                Ch = '\\';
            else if (!Unreserved(Ch))
                return FALSE;
            Bytes[n++] = Ch;
        }
        if (RtlUTF8ToUnicodeN(Path + Used + 2, n * sizeof(WCHAR), &Length, (PCHAR)Bytes, n) != STATUS_SUCCESS ||
            !ValidPath(Path + Used, 2 + Length / sizeof(WCHAR)))
            return FALSE;
        Used += 3 + Length / sizeof(WCHAR);
    }
    Out->Size = sizeof(*Drop) + (Used + 1) * sizeof(WCHAR);
    return Used != 0;
}

static BOOL
ExportWideUris(PCWSTR Path, ULONG Remaining, CLIP_DATA *Out)
{
    static const CHAR Hex[] = "0123456789ABCDEF";
    ULONG Used = 0;
    CLIP_DATA Utf8 = {0};

    while (Remaining && *Path)
    {
        ULONG i, Length = 0, Bytes, Required;
        PUCHAR Buffer;
        while (Length < Remaining && Path[Length])
            ++Length;
        if (Length == Remaining || !ValidPath(Path, Length) ||
            RtlUnicodeToUTF8N(NULL, 0, &Bytes, Path + 2, (Length - 2) * sizeof(WCHAR)) != STATUS_SUCCESS ||
            !AllocateClip(&Utf8, Bytes))
            return FALSE;
        if (RtlUnicodeToUTF8N((PSTR)Utf8.Data, Bytes, &Bytes, Path + 2, (Length - 2) * sizeof(WCHAR)) != STATUS_SUCCESS)
            goto Failure;
        Required = Used + sizeof(FilePrefix) + 2 + 3 * Bytes;
        if (Required > NT_SURFACE_CLIP_LIMIT)
            goto Failure;
        Buffer = Out->Data ? HeapReAlloc(GetProcessHeap(), 0, Out->Data, Required)
                           : HeapAlloc(GetProcessHeap(), 0, Required);
        if (!Buffer)
            goto Failure;
        Out->Data = Buffer;
        RtlCopyMemory(Buffer + Used, FilePrefix, sizeof(FilePrefix) - 1);
        Used += sizeof(FilePrefix) - 1;
        Buffer[Used++] = Path[0] | 32;
        for (i = 0; i < Bytes; ++i)
        {
            UCHAR Ch = Utf8.Data[i];
            if (Ch == '\\')
                Buffer[Used++] = '/';
            else if (Unreserved(Ch))
                Buffer[Used++] = Ch;
            else
            {
                Buffer[Used++] = '%';
                Buffer[Used++] = Hex[Ch >> 4];
                Buffer[Used++] = Hex[Ch & 15];
            }
        }
        ReleaseClip(&Utf8);
        Buffer[Used++] = '\r';
        Buffer[Used++] = '\n';
        Path += Length + 1;
        Remaining -= Length + 1;
    }
    Out->Size = Used;
    return Used && Remaining;

Failure:
    ReleaseClip(&Utf8);
    return FALSE;
}

static BOOL
ExportUris(const CLIP_DROPFILES *Drop, ULONG Size, CLIP_DATA *Out)
{
    CLIP_DATA Wide = {0};
    const BYTE *Paths;
    ULONG Bytes;
    BOOL Result;

    if (Size < sizeof(*Drop) || Drop->Offset < sizeof(*Drop) || Drop->Offset >= Size)
        return FALSE;
    Paths = (const BYTE *)Drop + Drop->Offset;
    Size -= Drop->Offset;
    if (Drop->Wide)
        return !(Drop->Offset % sizeof(WCHAR)) && ExportWideUris((PCWSTR)Paths, Size / sizeof(WCHAR), Out);
    if (!AllocateClip(&Wide, Size * sizeof(WCHAR)))
        return FALSE;
    Result = RtlMultiByteToUnicodeN((PWSTR)Wide.Data, Wide.Size, &Bytes, (PCCH)Paths, Size) == STATUS_SUCCESS &&
             ExportWideUris((PCWSTR)Wide.Data, Bytes / sizeof(WCHAR), Out);
    ReleaseClip(&Wide);
    return Result;
}

static BOOL
ClipboardLogon(HANDLE Process, PLUID Logon)
{
    TOKEN_STATISTICS Stats;
    ULONG Size, Session;
    HANDLE Token;
    BOOL Result;

    if (!NT_SUCCESS(NtOpenProcessToken(Process, TOKEN_QUERY, &Token)))
        return FALSE;
    Result = NT_SUCCESS(NtQueryInformationToken(Token, TokenStatistics, &Stats, sizeof(Stats), &Size)) &&
             NT_SUCCESS(NtQueryInformationToken(Token, TokenSessionId, &Session, sizeof(Session), &Size)) &&
             Session == NtCurrentPeb()->SessionId;
    if (Result)
        *Logon = Stats.AuthenticationId;
    NtClose(Token);
    return Result;
}

static BOOL
ClipboardClient(PCLIENT Client)
{
    HANDLE Process;
    LUID Logon;
    BOOL Result;

    if (!ClipReady)
        return FALSE;
    Process = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, HandleToULong(Client->ProcessId));
    if (!Process)
        return FALSE;
    Result = ClipboardLogon(Process, &Logon) && RtlEqualLuid(&Logon, &ManagerLogon);
    CloseHandle(Process);
    return Result;
}

static VOID
ClipboardChanged(HANDLE Origin)
{
    DWORD Sequence = GetClipboardSequenceNumber();
    PCLIENT Client;

    if (Sequence == ClipSequence)
        return;
    ClipSequence = Sequence;
    for (Client = Windows; Client; Client = Client->Next)
        if (Client->ClipWatch && Client->ProcessId != Origin)
            QueueEvent(Client, NtSurfaceClipboardChanged, 0, 0, Sequence, 0);
}

static NTSTATUS
ReadClipboard(PCLIENT Client, NT_SURFACE_CLIPBOARD *Info)
{
    ULONG i, Size;
    UINT Format;
    HANDLE Memory;
    PVOID Data;
    BOOL Success = FALSE;
    CLIP_DATA Blob = {0};
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    for (i = 0; i < NtSurfaceClipCount; ++i)
        if (Info->Formats == (1u << i))
            break;
    if (i == NtSurfaceClipCount)
        return STATUS_INVALID_PARAMETER;
    Format = ClipFormats[i];
    if (i == NtSurfaceClipPng && !IsClipboardFormatAvailable(Format))
        Format = IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : CF_DIB;
    Memory = GetClipboardData(Format);
    if (!Memory || GlobalSize(Memory) > NT_SURFACE_CLIP_LIMIT || !(Data = GlobalLock(Memory)))
        return STATUS_NOT_FOUND;
    Size = (ULONG)GlobalSize(Memory);
    switch (i)
    {
        case NtSurfaceClipText:
            Success = ExportText(Data, Size, &Blob);
            break;
        case NtSurfaceClipHtml:
            Success = ExportHtml(Data, Size, &Blob);
            break;
        case NtSurfaceClipPng:
            if (Format == ClipFormats[i])
            {
                /* GlobalSize can include allocator padding after IEND. */
                ULONG End = 8;
                while (End <= Size && Size - End >= 12)
                {
                    PUCHAR Chunk = (PUCHAR)Data + End;
                    ULONG Length = ((ULONG)Chunk[0] << 24) | (Chunk[1] << 16) | (Chunk[2] << 8) | Chunk[3];
                    if (Length > Size - End - 12)
                        break;
                    End += Length + 12;
                    if (!memcmp(Chunk + 4, "IEND", 4))
                    {
                        Success = !Length && !png_sig_cmp(Data, 0, 8) && CopyClip(&Blob, Data, End);
                        break;
                    }
                }
            }
            else
                Success = ExportDib(Data, Size, &Blob);
            break;
        case NtSurfaceClipUris:
            Success = ExportUris(Data, Size, &Blob);
            break;
    }
    GlobalUnlock(Memory);
    if (Success)
    {
        if (Info->Length[i] < Blob.Size)
            Status = STATUS_BUFFER_TOO_SMALL;
        else if (Blob.Size && !WriteProcessMemory(GetCurrentProcess(), Client->View.ViewBase, Blob.Data, Blob.Size, NULL))
            Status = STATUS_ACCESS_VIOLATION;
        else
            Status = STATUS_SUCCESS;
        Info->Length[i] = Blob.Size;
    }
    ReleaseClip(&Blob);
    return Status;
}

static NTSTATUS
WriteClipboard(PCLIENT Client, NT_SURFACE_CLIPBOARD *Info, ULONG Size)
{
    CLIP_DATA Input = {0}, Converted[ClipFormatCount] = {{0}};
    HGLOBAL Memory[ClipFormatCount] = {0};
    ULONG i, Offset = 0;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    BOOL Success;

    if (!AllocateClip(&Input, Size))
        return STATUS_NO_MEMORY;
    if (Size && !ReadProcessMemory(GetCurrentProcess(), Client->View.ViewBase, Input.Data, Size, NULL))
    {
        Status = STATUS_ACCESS_VIOLATION;
        goto Done;
    }
    for (i = 0; i < NtSurfaceClipCount; ++i)
    {
        PUCHAR Data = Input.Data + Offset;
        ULONG Length = Info->Length[i];
        if (!(Info->Formats & (1u << i)))
            continue;
        switch (i)
        {
            case NtSurfaceClipText:
                Success = ImportText((PCCH)Data, Length, &Converted[i]);
                break;
            case NtSurfaceClipHtml:
                Success = ImportHtml((PCCH)Data, Length, &Converted[i]);
                break;
            case NtSurfaceClipPng:
                Success = ImportPng(Data, Length, &Converted[ClipDib]) &&
                          MakeDibV5(&Converted[ClipDib], &Converted[ClipDibV5]) &&
                          CopyClip(&Converted[i], Data, Length);
                break;
            default:
                Success = ImportUris(Data, Length, &Converted[i]);
                break;
        }
        if (!Success)
            goto Done;
        Offset += Length;
    }
    for (i = 0; i < ARRAYSIZE(Memory); ++i)
    {
        PVOID Target;
        if (!Converted[i].Data)
            continue;
        Memory[i] = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, Converted[i].Size);
        if (!Memory[i] || !(Target = GlobalLock(Memory[i])))
        {
            Status = STATUS_NO_MEMORY;
            goto Done;
        }
        RtlCopyMemory(Target, Converted[i].Data, Converted[i].Size);
        GlobalUnlock(Memory[i]);
        ReleaseClip(&Converted[i]);
    }

    if (!OpenClipboard(Manager))
    {
        Status = STATUS_DEVICE_BUSY;
        goto Done;
    }
    if (GetClipboardSequenceNumber() != Info->Generation)
        Status = STATUS_RETRY;
    else if (!EmptyClipboard())
        Status = STATUS_UNSUCCESSFUL;
    else
    {
        Status = STATUS_SUCCESS;
        for (i = 0; i < ARRAYSIZE(Memory); ++i)
        {
            if (!Memory[i])
                continue;
            if (!SetClipboardData(ClipFormats[i], Memory[i]))
            {
                Status = STATUS_UNSUCCESSFUL;
                break;
            }
            Memory[i] = NULL;
        }
        Info->Generation = GetClipboardSequenceNumber();
    }
    CloseClipboard();
    if (NT_SUCCESS(Status) && GetClipboardOwner() == Manager && Info->Generation == GetClipboardSequenceNumber())
        ClipboardChanged(Client->ProcessId);

Done:
    for (i = 0; i < ARRAYSIZE(Memory); ++i)
    {
        if (Memory[i])
            GlobalFree(Memory[i]);
        ReleaseClip(&Converted[i]);
    }
    ReleaseClip(&Input);
    return Status;
}

static NTSTATUS
ClipboardCommand(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    NT_SURFACE_CLIPBOARD *Info = &Message->Data.Clipboard;
    ULONG Size, i;
    NTSTATUS Status;
    BOOL Set = Message->Operation == SurfaceSetClipboard;

    if (Client->ProcessId != Message->Header.ClientId.UniqueProcess || !ClipboardClient(Client))
        return STATUS_ACCESS_DENIED;
    if (Message->Operation == SurfaceOpenClipboard)
    {
        if (Client->WindowId || Client->Layout.Width || Client->ClipWatch)
            return STATUS_INVALID_DEVICE_STATE;
        Client->ClipWatch = TRUE;
        Client->Next = Windows;
        Windows = Client;
        return STATUS_SUCCESS;
    }
    if (Message->Operation == SurfaceQueryClipboard)
    {
        if (!Client->Window && !Client->ClipWatch)
            return STATUS_INVALID_HANDLE;
        Client->ClipWatch = TRUE;
        RtlZeroMemory(Info, sizeof(*Info));
        Info->Generation = GetClipboardSequenceNumber();
        for (i = 0; i < NtSurfaceClipCount; ++i)
            if (IsClipboardFormatAvailable(ClipFormats[i]))
                Info->Formats |= 1u << i;
        if (IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_DIBV5))
            Info->Formats |= 1u << NtSurfaceClipPng;
        return STATUS_SUCCESS;
    }
    if (!SurfaceClipboardSize(Info, Set, &Size) || Size > Client->View.ViewSize)
        return STATUS_INVALID_PARAMETER;
    if (Set)
        return WriteClipboard(Client, Info, Size);
    if (!OpenClipboard(Manager))
        return STATUS_DEVICE_BUSY;
    Status = GetClipboardSequenceNumber() == Info->Generation ? ReadClipboard(Client, Info) : STATUS_RETRY;
    CloseClipboard();
    return Status;
}

static LONG
ImageCoordinate(LONG Point, LONG Origin, LONG Extent, ULONG Pixels)
{
    LONGLONG Offset = ((LONGLONG)Point - Origin) * Pixels;
    LONGLONG Coordinate = Offset < 0 ? (Offset - Extent + 1) / Extent : Offset / Extent;
    return (LONG)max((LONG)MINLONG, min(MAXLONG, Coordinate));
}

static LRESULT CALLBACK
SurfaceProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    PCLIENT Client = (PCLIENT)GetWindowLongPtrW(Window, GWLP_USERDATA);
    LONG X, Y;
    RECT Rect;
    POINT Point;
    ULONG Button;

    if (Message == WM_NCCREATE)
    {
        Client = ((LPCREATESTRUCTW)lParam)->lpCreateParams;
        SetWindowLongPtrW(Window, GWLP_USERDATA, (LONG_PTR)Client);
    }
    if (!Client)
        return DefWindowProcW(Window, Message, wParam, lParam);
    switch (Message)
    {
        case WM_PAINT:
            PaintFrame(Window, &Client->Frame, Client->Frame.Alpha ? DesktopColor() : 0);
            return 0;
        case WM_WINDOWPOSCHANGED:
        {
            const WINDOWPOS *Pos = (const WINDOWPOS *)lParam;
            RECT Previous = Client->Bounds;
            BOOL Moved;

            if (!IsWindowVisible(Window) || IsIconic(Window) || !GetWindowRect(Window, &Client->Bounds))
                SetRectEmpty(&Client->Bounds);

            /* Alpha surfaces sample the windows beneath them. Only the old
             * and new screen rectangles can have changed their background. */
            Moved = !EqualRect(&Previous, &Client->Bounds);
            if (Moved && !IsRectEmpty(&Previous))
                InvalidateOverlays(NULL, &Previous);
            if ((Moved || !(Pos->flags & SWP_NOZORDER) || (Pos->flags & SWP_FRAMECHANGED)) &&
                !IsRectEmpty(&Client->Bounds))
                InvalidateOverlays(NULL, &Client->Bounds);
            break;
        }
        case WM_MOUSEACTIVATE:
            if (Client->Popup)
                return MA_NOACTIVATE;
            break;
        case WM_CLOSE:
            QueueEvent(Client, NtSurfaceCloseRequest, 0, 0, 0, 0);
            return 0;
        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED)
                QueueEvent(Client, NtSurfaceResize, LOWORD(lParam), HIWORD(lParam), 0, 0);
            return 0;
        case WM_SETCURSOR:
            if (Client->GuestCursor && LOWORD(lParam) == HTCLIENT && GetFocus() == Window &&
                GetCursorPos(&Point) && ScreenToClient(Window, &Point))
            {
                GetFrameRect(Window, &Client->Frame, &Rect);
                if (PtInRect(&Rect, Point))
                {
                    SetCursor(NULL);
                    return TRUE;
                }
            }
            break;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
            if (Client->Captured)
            {
                Client->Captured = FALSE;
                QueueEvent(Client, NtSurfaceInputLost, 0, 0, 0, 0);
            }
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            if (Message == WM_KILLFOCUS && Client->GuestCursor)
                SetCursor(LoadCursorW(NULL, IDC_ARROW));
            QueueEvent(Client, NtSurfaceFocus, 0, 0, 0, Message == WM_SETFOCUS);
            return 0;
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            QueueEvent(Client, NtSurfaceKey, 0, 0, HIWORD(lParam) & 0x1ff, !(HIWORD(lParam) & KF_UP));
            break;
        case WM_CHAR:
            QueueEvent(Client, NtSurfaceText, 0, 0, (WCHAR)wParam, 0);
            return 0;
        case WM_MOUSEMOVE:
        case WM_MOUSEWHEEL:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
            Point.x = (SHORT)LOWORD(lParam);
            Point.y = (SHORT)HIWORD(lParam);
            if (Message == WM_MOUSEWHEEL)
                ScreenToClient(Window, &Point);
            GetFrameRect(Window, &Client->Frame, &Rect);
            if (IsRectEmpty(&Rect))
                return 0;
            X = ImageCoordinate(Point.x, Rect.left, Rect.right - Rect.left, Client->Frame.Image.Width);
            Y = ImageCoordinate(Point.y, Rect.top, Rect.bottom - Rect.top, Client->Frame.Image.Height);
            if (Message == WM_MOUSEMOVE)
                QueueEvent(Client, NtSurfaceMotion, X, Y, 0, 0);
            else if (Message == WM_MOUSEWHEEL)
                QueueEvent(Client, NtSurfaceScroll, X, Y, 0, (SHORT)HIWORD(wParam));
            else
            {
                BOOL Down = Message == WM_LBUTTONDOWN || Message == WM_RBUTTONDOWN || Message == WM_MBUTTONDOWN;
                Button = Message <= WM_LBUTTONUP ? 1 : Message <= WM_RBUTTONUP ? 3 : 2;
                if (Down)
                {
                    SetCapture(Window);
                    Client->Captured = TRUE;
                }
                else if (!(wParam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)))
                {
                    Client->Captured = FALSE;
                    ReleaseCapture();
                }
                QueueEvent(Client, NtSurfaceButton, X, Y, Button, Down);
            }
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(Window, GWLP_USERDATA, 0);
            Client->Window = NULL;
            if (!IsRectEmpty(&Client->Bounds))
            {
                InvalidateOverlays(NULL, &Client->Bounds);
                SetRectEmpty(&Client->Bounds);
            }
            if (Client->WindowId)
                QueueEvent(Client, NtSurfaceCloseRequest, 0, 0, 0, 0);
            break;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static PCLIENT
FindSurface(PCLIENT Source, ULONG ManagerId, ULONG WindowId)
{
    PCLIENT Window;

    if (ManagerId == GetCurrentProcessId())
    {
        for (Window = Windows; Window; Window = Window->Next)
        {
            if (Window->Window && Window->WindowId == WindowId && Window->ProcessId == Source->ProcessId)
                return Window;
        }
    }
    return NULL;
}

static NTSTATUS
ReadTitle(PCLIENT Client, ULONG Bytes, PWSTR *Result)
{
    PWSTR Title;

    if (Bytes > Client->View.ViewSize || Bytes > UNICODE_STRING_MAX_BYTES || Bytes % sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;
    Title = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, Bytes + sizeof(WCHAR));
    if (!Title)
        return STATUS_NO_MEMORY;
    if (Bytes && !ReadProcessMemory(GetCurrentProcess(), Client->View.ViewBase, Title, Bytes, NULL))
    {
        HeapFree(GetProcessHeap(), 0, Title);
        return STATUS_ACCESS_VIOLATION;
    }
    *Result = Title;
    return STATUS_SUCCESS;
}

static NTSTATUS
CreateSurface(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    ULONG Width = Message->Data.Create.Width, Height = Message->Data.Create.Height;
    DWORD Style = WS_OVERLAPPEDWINDOW;
    RECT Work, Rect = {0};
    PCLIENT Owner = NULL;
    NTSTATUS Status;
    PWSTR Title;

    if (!SurfaceValidSize(Width, Height) ||
        (Message->Operation != SurfaceCreateWindow &&
         (Width > MAXULONG / sizeof(ULONG) || (SIZE_T)Width * Height * sizeof(ULONG) > Client->View.ViewSize)))
        return STATUS_INVALID_PARAMETER;
    if (Message->Operation == SurfaceCreatePopup)
    {
        Owner = FindSurface(Client, Message->Data.Create.ManagerId, Message->Data.Create.OwnerId);
        if (!Owner)
            return STATUS_INVALID_HANDLE;
        Style = WS_POPUP;
    }
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &Work, 0) || !AdjustWindowRect(&Rect, Style, FALSE))
        return STATUS_UNSUCCESSFUL;
    Status = ReadTitle(Client, Message->Data.Create.TitleBytes, &Title);
    if (!NT_SUCCESS(Status))
        return Status;
    Client->Frame.Image.Width = Client->Frame.Image.Pitch = Width;
    Client->Frame.Image.Height = Height;
    Client->Popup = Owner != NULL;
    Client->Window = CreateWindowExW(
        Owner ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : WS_EX_APPWINDOW, SurfaceClass, Title, Style, CW_USEDEFAULT, CW_USEDEFAULT,
        min(Width + Rect.right - Rect.left, (ULONG)(Work.right - Work.left)),
        min(Height + Rect.bottom - Rect.top, (ULONG)(Work.bottom - Work.top)), Owner ? Owner->Window : NULL, NULL,
        GetModuleHandleW(NULL), Client);
    HeapFree(GetProcessHeap(), 0, Title);
    if (!Client->Window)
        return STATUS_UNSUCCESSFUL;
    if (Message->Operation != SurfaceCreateWindow)
    {
        Client->Layout.Width = Width;
        Client->Layout.Height = Height;
        Client->Layout.Stride = Width * sizeof(ULONG);
        Client->Layout.Format = NtSurfaceXrgb8888;
    }
    Client->WindowId = ++LastWindowId;
    if (!Client->WindowId)
        Client->WindowId = ++LastWindowId;
    Client->Next = Windows;
    Windows = Client;
    Message->Data.Submit.ManagerId = GetCurrentProcessId();
    Message->Data.Submit.WindowId = Client->WindowId;
    return STATUS_SUCCESS;
}

static NTSTATUS
CopyRectangle(PCLIENT Source, PULONG Pixels, const NT_SURFACE_RECT *Damage)
{
    NT_SURFACE_LAYOUT *Layout = &Source->Layout;
    ULONG Width = Layout->Width, Stride = Layout->Stride;
    ULONG PixelSize = Layout->Format == NtSurfaceRgb565 ? 2 : 4;
    PUCHAR Src = Source->View.ViewBase;
    ULONG Row, X;

    if (!SurfaceValidDamage(Width, Layout->Height, Damage))
        return STATUS_INVALID_PARAMETER;
    Src += (SIZE_T)Damage->Y * Stride + Damage->X * PixelSize;
    Pixels += (SIZE_T)Damage->Y * Width + Damage->X;
    if (PixelSize == 4 && Damage->Width == Width && Stride == (SIZE_T)Width * 4)
        return ReadProcessMemory(GetCurrentProcess(), Src, Pixels, (SIZE_T)Stride * Damage->Height, NULL)
                   ? STATUS_SUCCESS
                   : STATUS_ACCESS_VIOLATION;

    for (Row = 0; Row < Damage->Height; ++Row)
    {
        PULONG Dest = Pixels + (SIZE_T)Row * Width;
        if (!ReadProcessMemory(GetCurrentProcess(), Src + (SIZE_T)Row * Stride, Dest, Damage->Width * PixelSize, NULL))
            return STATUS_ACCESS_VIOLATION;
        if (PixelSize == 2)
        {
            /* Expand from the right so that the source row fits in the destination. */
            for (X = Damage->Width; X--;)
            {
                PUCHAR Pair = (PUCHAR)Dest + X * 2;
                ULONG Word = Pair[0] | (Pair[1] << 8);
                ULONG Color = ((Word & 0xF800) << 8) | ((Word & 0x07E0) << 5) | ((Word & 31) << 3);
                Dest[X] = Color | ((Color >> 5) & 0x070007) | ((Color >> 6) & 0x000300);
            }
        }
    }
    return STATUS_SUCCESS;
}

/* Invert floor(output * source / extent) at both ends of a half-open interval. */
static LONG
DamageEdge(ULONG Pixel, ULONG Source, LONG Origin, LONG End)
{
    return Origin + (LONG)(((ULONGLONG)Pixel * (End - Origin) + Source - 1) / Source);
}

static NTSTATUS
Present(PCLIENT Client, PCLIENT Source, const NT_SURFACE_RECT *Damage, ULONG Count)
{
    NT_COMPOSE_IMAGE *Image = &Client->Frame.Image;
    ULONG Width = Source->Layout.Width, Height = Source->Layout.Height;
    NT_SURFACE_RECT Full = {0, 0, Width, Height};
    PULONG Pixels = Image->Pixels;
    BOOLEAN Alpha = Source->Layout.Format == NtSurfaceArgb8888;
    RECT Rect, Dirty;
    NTSTATUS Status;
    ULONG Index;

    if (!Width)
        return STATUS_INVALID_PARAMETER;
    if (!Count)
    {
        Damage = &Full;
        Count = 1;
    }
    if (!Pixels || Image->Width != Width || Image->Height != Height || Client->Frame.Alpha != Alpha)
    {
        Pixels = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)Width * Height * sizeof(ULONG));
        if (!Pixels)
            return STATUS_NO_MEMORY;
    }
    for (Index = 0; Index < Count; ++Index)
    {
        Status = CopyRectangle(Source, Pixels, &Damage[Index]);
        if (!NT_SUCCESS(Status))
        {
            if (Pixels != Image->Pixels)
                HeapFree(GetProcessHeap(), 0, Pixels);
            return Status;
        }
    }
    if (Pixels != Image->Pixels)
    {
        if (Image->Pixels)
            HeapFree(GetProcessHeap(), 0, Image->Pixels);
        Image->Pixels = Pixels;
        Image->Width = Image->Pitch = Width;
        Image->Height = Height;
        Client->Frame.Alpha = Alpha;
        /* A new image can also change the extent of the letterbox bars. */
        Count = 0;
    }
    if (!IsWindowVisible(Client->Window))
    {
        HWND Foreground = GetForegroundWindow();

        ShowWindow(Client->Window, Client->Popup ? SW_SHOWNOACTIVATE : SW_SHOW);
        if (!Client->Popup && (!Foreground || Foreground == Manager || Foreground == GetDesktopWindow()))
            SetForegroundWindow(Client->Window);
    }
    if (!Count)
    {
        GetClientRect(Client->Window, &Rect);
        InvalidateRect(Client->Window, NULL, FALSE);
        InvalidateOverlays(Client->Window, &Rect);
        return STATUS_SUCCESS;
    }
    GetFrameRect(Client->Window, &Client->Frame, &Rect);
    for (Index = 0; Index < Count; ++Index, ++Damage)
    {
        Dirty.left = DamageEdge(Damage->X, Width, Rect.left, Rect.right);
        Dirty.top = DamageEdge(Damage->Y, Height, Rect.top, Rect.bottom);
        Dirty.right = DamageEdge(Damage->X + Damage->Width, Width, Rect.left, Rect.right);
        Dirty.bottom = DamageEdge(Damage->Y + Damage->Height, Height, Rect.top, Rect.bottom);
        if (IsRectEmpty(&Dirty))
            continue;
        InvalidateRect(Client->Window, &Dirty, FALSE);
        InvalidateOverlays(Client->Window, &Dirty);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
QueueDamage(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    ULONG Index = Message->Data.Region.Index;
    NT_SURFACE_RECT *Rect = &Message->Data.Region.Rect;

    if (!Index)
        Client->DamageCount = 0;
    if (Index != Client->DamageCount || !SurfaceValidDamage(Client->Layout.Width, Client->Layout.Height, Rect))
        return STATUS_INVALID_PARAMETER;
    if (Index == Client->Capacity)
    {
        ULONG Capacity = Index ? Index * 2 : 4;
        SIZE_T Bytes = (SIZE_T)Capacity * sizeof(*Rect);
        NT_SURFACE_RECT *Damage;

        if (Capacity <= Index || Bytes / sizeof(*Rect) != Capacity)
            return STATUS_NO_MEMORY;
        Damage = Client->Damage ? HeapReAlloc(GetProcessHeap(), 0, Client->Damage, Bytes)
                                : HeapAlloc(GetProcessHeap(), 0, Bytes);
        if (!Damage)
            return STATUS_NO_MEMORY;
        Client->Damage = Damage;
        Client->Capacity = Capacity;
    }
    Client->Damage[Client->DamageCount++] = *Rect;
    return STATUS_SUCCESS;
}

static NTSTATUS
SubmitBuffer(PCLIENT Buffer, PSURFACE_MESSAGE Message)
{
    PCLIENT Window;
    ULONG Count = Message->Data.Submit.Count;
    NTSTATUS Status;

    if (Message->Data.Submit.ManagerId != GetCurrentProcessId())
        return STATUS_PORT_DISCONNECTED;
    Window = FindSurface(Buffer, Message->Data.Submit.ManagerId, Message->Data.Submit.WindowId);
    if (!Window)
        return STATUS_INVALID_HANDLE;
    if (Count && Count != Buffer->DamageCount)
        Status = NT_SUCCESS(Buffer->Result) ? STATUS_INVALID_PARAMETER : Buffer->Result;
    else
        Status = Present(Window, Buffer, Buffer->Damage, Count);
    if (Message->Operation == SurfaceSubmitNotify)
        QueueEvent(Window, NtSurfaceBufferReleased, 0, 0, Message->Data.Submit.Tag, Status);
    return Status;
}

static NTSTATUS
SetWindowMetadata(PCLIENT Source, PSURFACE_MESSAGE Message)
{
    PCLIENT Window = FindSurface(Source, Message->Data.Submit.ManagerId, Message->Data.Submit.WindowId);
    NTSTATUS Status;
    PWSTR Title;
    PULONG Icon;
    NT_SURFACE_RECT Full = {0, 0, Source->Layout.Width, Source->Layout.Height};

    if (!Window)
        return STATUS_INVALID_HANDLE;
    if (Message->Operation == SurfaceSetTitle)
    {
        Status = ReadTitle(Source, Message->Data.Submit.Count, &Title);
        if (!NT_SUCCESS(Status))
            return Status;
        if (!SetWindowTextW(Window->Window, Title))
            Status = STATUS_UNSUCCESSFUL;
        HeapFree(GetProcessHeap(), 0, Title);
        return Status;
    }
    if (!Full.Width)
        return STATUS_INVALID_PARAMETER;
    Icon = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)Full.Width * Full.Height * sizeof(ULONG));
    if (!Icon)
        return STATUS_NO_MEMORY;
    Status = CopyRectangle(Source, Icon, &Full);
    if (NT_SUCCESS(Status))
        Status = SetSurfaceIcon(Window->Window, &Window->State, &Source->Layout, Icon);
    HeapFree(GetProcessHeap(), 0, Icon);
    return Status;
}

static NTSTATUS
Dispatch(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    if (Message->Header.u1.s1.TotalLength != sizeof(*Message) ||
        Message->Header.u1.s1.DataLength != sizeof(*Message) - sizeof(PORT_MESSAGE))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (Message->Version != SURFACE_PROTOCOL_VERSION)
        return STATUS_REVISION_MISMATCH;
    if (Message->Operation >= SurfaceOpenClipboard && Message->Operation <= SurfaceSetClipboard)
        return ClipboardCommand(Client, Message);
    if (Client->ClipWatch && !Client->WindowId && Message->Operation != SurfaceWatchEvents &&
        Message->Operation != SurfacePollEvent && Message->Operation != SurfaceWaitEvent)
        return STATUS_INVALID_DEVICE_STATE;
    if (Message->Operation == SurfaceGetOutput)
        return OutputCommand(NULL, NULL, Message);
    if (Message->Operation == SurfaceClearWallpaper)
        return SetWallpaper(NULL);
    if (Message->Operation == SurfaceSetWallpaper)
        return SetWallpaper(Client);
    if (Message->Operation == SurfaceSetTitle || Message->Operation == SurfaceSetIcon)
        return SetWindowMetadata(Client, Message);
    if (!Client->WindowId && !Client->Layout.Width)
    {
        if (Message->Operation == SurfaceCreate || Message->Operation == SurfaceCreateWindow ||
            Message->Operation == SurfaceCreatePopup)
            return CreateSurface(Client, Message);
        if (Message->Operation == SurfaceCreateBuffer)
        {
            NT_SURFACE_LAYOUT *Layout = &Message->Data.Layout;
            if (!SurfaceValidLayout(Layout) || (SIZE_T)Layout->Stride * Layout->Height > Client->View.ViewSize)
                return STATUS_INVALID_PARAMETER;
            Client->Layout = *Layout;
            return STATUS_SUCCESS;
        }
    }
    if (!Client->Window && (!Client->ClipWatch || Client->WindowId) &&
        !(Client->Count && (Message->Operation == SurfacePollEvent || Message->Operation == SurfaceWaitEvent)))
        return Client->Layout.Width && Message->Operation == SurfaceWaitBuffer ? Client->Result : STATUS_INVALID_HANDLE;
    switch (Message->Operation)
    {
        case SurfaceGetWindowOutput:
        case SurfaceFullscreenOnOutput:
            return OutputCommand(Client->Window, &Client->State, Message);
        case SurfaceWindowAction:
            if (Message->Data.Placement.State >= NtSurfaceBeginMove &&
                Message->Data.Placement.State <= NtSurfaceSizeBottomRight)
            {
                ULONG Action = Message->Data.Placement.State;
                WPARAM Command = Action == NtSurfaceBeginMove ? SC_MOVE | HTCAPTION
                                                              : SC_SIZE | (Action - NtSurfaceSizeLeft + WMSZ_LEFT);
                if (GetCapture() != Client->Window)
                    return STATUS_INVALID_DEVICE_STATE;
                ReleaseCapture();
                /* Do not enter the modal move loop while the client is waiting on LPC. */
                return PostMessageW(Client->Window, WM_SYSCOMMAND, Command, GetMessagePos())
                           ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
            }
            if (Message->Data.Placement.State == NtSurfaceGuestCursor ||
                Message->Data.Placement.State == NtSurfaceHostCursor)
            {
                Client->GuestCursor = Message->Data.Placement.State == NtSurfaceGuestCursor;
                return STATUS_SUCCESS;
            }
            if (Message->Data.Placement.State == NtSurfaceFit || Message->Data.Placement.State == NtSurfaceStretch)
            {
                Client->Frame.Fit = Message->Data.Placement.State == NtSurfaceFit;
                InvalidateRect(Client->Window, NULL, FALSE);
                InvalidateOverlays(Client->Window, NULL);
                return STATUS_SUCCESS;
            }
            /* Fall through */
        case SurfaceGetPlacement:
        case SurfaceMoveResize:
            return WindowCommand(Client->Window, &Client->State, Message);
        case SurfacePresent:
            return Present(Client, Client, &Message->Data.Damage, 1);
        case SurfaceWatchEvents:
            return SurfaceWatch(&Client->Signal, Client->Count, &Message->Data.Watch);
        case SurfacePollEvent:
        case SurfaceWaitEvent:
            if (Client->Count)
            {
                Message->Data.Event = Client->Events[Client->Head];
                Client->Head = (Client->Head + 1) % ARRAYSIZE(Client->Events);
                if (!--Client->Count && Client->Signal)
                    NtClearEvent(Client->Signal);
                return STATUS_SUCCESS;
            }
            if (Message->Operation == SurfacePollEvent)
                return STATUS_NO_MORE_ENTRIES;
            if (Client->Waiter.Header.MessageId)
                return STATUS_DEVICE_BUSY;
            Client->Waiter = *Message;
            return STATUS_PENDING;
        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static VOID
HandleMessage(PCLIENT Client, PSURFACE_MESSAGE Message)
{
    HANDLE Port;
    NTSTATUS Status;

    if (Message->Header.u2.s2.Type == LPC_CONNECTION_REQUEST)
    {
        Message->Header.u1.s1.DataLength = 0;
        Message->Header.u1.s1.TotalLength = sizeof(PORT_MESSAGE);
        Client = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Client));
        if (!Client)
        {
            NtAcceptConnectPort(&Port, NULL, &Message->Header, FALSE, NULL, NULL);
            return;
        }
        Client->View.Length = sizeof(Client->View);
        Client->ProcessId = Message->Header.ClientId.UniqueProcess;
        Status = NtAcceptConnectPort(&Port, Client, &Message->Header, TRUE, NULL, &Client->View);
        if (NT_SUCCESS(Status))
        {
            Client->Port = Port;
            if (NT_SUCCESS(NtCompleteConnectPort(Port)))
                return;
            NtClose(Port);
        }
        HeapFree(GetProcessHeap(), 0, Client);
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_PORT_CLOSED)
    {
        if (Client->WindowId || Client->ClipWatch)
        {
            PCLIENT *Link = &Windows;
            while (*Link && *Link != Client)
                Link = &(*Link)->Next;
            if (*Link)
                *Link = Client->Next;
            Client->WindowId = 0;
        }
        if (Client->Window)
            DestroyWindow(Client->Window);
        if (Client->State.Icon)
            DestroyIcon(Client->State.Icon);
        if (Client->Damage)
            HeapFree(GetProcessHeap(), 0, Client->Damage);
        if (Client->Frame.Image.Pixels)
            HeapFree(GetProcessHeap(), 0, Client->Frame.Image.Pixels);
        if (Client->Signal)
            NtClose(Client->Signal);
        NtClose(Client->Port);
        HeapFree(GetProcessHeap(), 0, Client);
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_DATAGRAM && !Client->WindowId && Client->Layout.Width)
    {
        if (Message->Header.u1.s1.DataLength != sizeof(*Message) - sizeof(PORT_MESSAGE) ||
            Message->Version != SURFACE_PROTOCOL_VERSION)
            return;
        if (Message->Operation == SurfaceQueueDamage)
            Client->Result = QueueDamage(Client, Message);
        else if (Message->Operation == SurfaceSubmit || Message->Operation == SurfaceSubmitNotify)
        {
            Client->Result = SubmitBuffer(Client, Message);
            Client->DamageCount = 0;
        }
    }
    else if (Client && Message->Header.u2.s2.Type == LPC_REQUEST)
    {
        Message->Status = Dispatch(Client, Message);
        if (Message->Status != STATUS_PENDING)
            NtReplyPort(Client->Port, &Message->Header);
    }
}

/* SendMessage marshals work to the desktop thread, including during modal move/size loops. */
typedef struct _REQUEST
{
    PVOID Context;
    union
    {
        SURFACE_MESSAGE Message;
        UCHAR Buffer[LPC_MAX_MESSAGE_LENGTH];
    } Data;
} REQUEST;

static PVOID volatile Pending;

static DWORD WINAPI
ReceiveRequests(PVOID Parameter)
{
    REQUEST Request;
    NTSTATUS Status;

    for (;;)
    {
        Status = NtReplyWaitReceivePort(Listener, &Request.Context, NULL, &Request.Data.Message.Header);
        if (!NT_SUCCESS(Status))
            return Status;
        InterlockedExchangePointer(&Pending, &Request);
        SendMessageW(Manager, WM_APP, 0, 0);
    }
}

static LRESULT CALLBACK
ManagerProc(HWND Window, UINT Message, WPARAM wParam, LPARAM lParam)
{
    if (Message == WM_CLIPBOARDUPDATE)
    {
        ClipboardChanged(NULL);
        return 0;
    }
    if (Message == WM_CLOSE)
        return 0;
    if (Message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (Message == WM_DISPLAYCHANGE)
    {
        PCLIENT Client;
        if (Wallpaper.Image.Pixels)
            PositionWallpaper();
        for (Client = Windows; Client; Client = Client->Next)
        {
            if (!Client->Window)
                continue;
            if (Client->State.Saved.length)
                UpdateFullscreen(Client->Window);
            QueueEvent(Client, NtSurfaceOutputsChanged, 0, 0, 0, 0);
        }
        InvalidateOverlays(NULL, NULL);
    }
    if (Message == WM_PAINT)
    {
        PaintFrame(Window, &Wallpaper, DesktopColor());
        return 0;
    }
    if (Message == WM_APP)
    {
        REQUEST *Request = InterlockedExchangePointer(&Pending, NULL);
        if (Request)
        {
            SURFACE_MESSAGE Copy = Request->Data.Message;
            HandleMessage(Request->Context, &Copy);
        }
        return 0;
    }
    return DefWindowProcW(Window, Message, wParam, lParam);
}

static BOOL
StartSurfaceManager(PHANDLE Thread)
{
    WNDCLASSW Class = {0};
    OBJECT_ATTRIBUTES Attributes;
    WCHAR Buffer[64];
    UNICODE_STRING Name;

    /* A change to either dimension changes the mapping of every pixel. */
    Class.style = CS_HREDRAW | CS_VREDRAW;
    Class.lpfnWndProc = SurfaceProc;
    Class.hInstance = GetModuleHandleW(NULL);
    Class.hCursor = LoadCursorW(NULL, IDC_ARROW);
    Class.lpszClassName = SurfaceClass;
    if (!RegisterClassW(&Class))
        return FALSE;
    Class.lpfnWndProc = ManagerProc;
    Class.lpszClassName = L"NativeSurfaceManager";
    if (!RegisterClassW(&Class))
        return FALSE;
    Manager = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, Class.lpszClassName, NULL, WS_POPUP, 0, 0, 0, 0, NULL, NULL,
        Class.hInstance, NULL);
    if (!Manager)
        return FALSE;
    ClipFormats[NtSurfaceClipText] = CF_UNICODETEXT;
    ClipFormats[NtSurfaceClipHtml] = RegisterClipboardFormatW(L"HTML Format");
    ClipFormats[NtSurfaceClipPng] = RegisterClipboardFormatW(L"PNG");
    ClipFormats[NtSurfaceClipUris] = CF_HDROP;
    ClipFormats[ClipDib] = CF_DIB;
    ClipFormats[ClipDibV5] = CF_DIBV5;
    ClipReady = ClipFormats[NtSurfaceClipHtml] && ClipFormats[NtSurfaceClipPng] &&
                ClipboardLogon(GetCurrentProcess(), &ManagerLogon) && AddClipboardFormatListener(Manager);
    ClipSequence = GetClipboardSequenceNumber();
    SurfacePortName(&Name, Buffer);
    InitializeObjectAttributes(&Attributes, &Name, 0, NULL, NULL);
    if (!NT_SUCCESS(NtCreatePort(&Listener, &Attributes, 0, sizeof(SURFACE_MESSAGE), 0)))
        return FALSE;
    *Thread = CreateThread(NULL, 0, ReceiveRequests, NULL, 0, NULL);
    if (!*Thread)
    {
        NtClose(Listener);
        return FALSE;
    }
    return TRUE;
}

VOID WINAPI
SurfaceMain(VOID)
{
    HANDLE Thread, Ready;
    DWORD Code;
    MSG Message;

    if (!StartSurfaceManager(&Thread))
        ExitProcess(ERROR_SERVICE_NOT_ACTIVE);
    Ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"ReactOS.Surface.Ready");
    if (Ready)
    {
        SetEvent(Ready);
        CloseHandle(Ready);
    }
    while (MsgWaitForMultipleObjects(1, &Thread, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1)
    {
        while (PeekMessageW(&Message, NULL, 0, 0, PM_REMOVE))
        {
            if (Message.message == WM_QUIT)
                ExitProcess(Message.wParam);
            TranslateMessage(&Message);
            DispatchMessageW(&Message);
        }
    }
    if (!GetExitCodeThread(Thread, &Code))
        Code = GetLastError();
    ExitProcess(Code);
}
