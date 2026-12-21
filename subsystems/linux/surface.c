/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native window descriptions, section mappings and event waits
 */

#define _NTSYSTEM_
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "surface.h"
#include "weston/ntsurface_abi.h"
#include <reactos/libs/ntsurface.h>

typedef struct _LX_SURFACE
{
    NT_SURFACE Window;
    NT_SURFACE_BUFFER Buffer;
    HANDLE Signal;
    ULONGLONG BufferId;
} LX_SURFACE;

C_ASSERT(sizeof(struct nts_event) == sizeof(NT_SURFACE_EVENT));
C_ASSERT(sizeof(struct nts_rect) == sizeof(NT_SURFACE_RECT));
C_ASSERT(sizeof(struct nts_placement) == sizeof(NT_SURFACE_PLACEMENT));
C_ASSERT(NTS_INPUT_LOST == (int)NtSurfaceInputLost);
C_ASSERT(NTS_CLIPBOARD_CHANGED == (int)NtSurfaceClipboardChanged);
C_ASSERT(sizeof(struct nts_clip) == sizeof(NT_SURFACE_CLIPBOARD));
C_ASSERT(NTS_CLIP_LIMIT == NT_SURFACE_CLIP_LIMIT);
C_ASSERT(NTS_HOST_CURSOR == (int)NtSurfaceHostCursor);

VOID
LxSurfaceClose(LX_FILE *File)
{
    LX_SURFACE *Surface = File->Surface;

    if (!Surface)
        return;
    NtSurfaceDestroyBuffer(&Surface->Buffer);
    NtSurfaceClose(&Surface->Window);
    if (Surface->Signal)
        NtClose(Surface->Signal);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Surface);
    File->Surface = NULL;
}

static LONG
Caption(PCSTR Bytes, PWSTR Title)
{
    ULONG Size, Length = strnlen(Bytes, NTS_CAPTION);
    if (Length == NTS_CAPTION)
        return -36;
    if (RtlUTF8ToUnicodeN(Title, NTS_CAPTION * sizeof(WCHAR), &Size, Bytes, Length) != STATUS_SUCCESS)
        return -84;
    Title[Size / sizeof(WCHAR)] = 0;
    return 0;
}

static LONG
Create(LX_FILE *File, struct nts_create *Request, LX_FILE *Owner)
{
    WCHAR Title[NTS_CAPTION];
    LX_SURFACE *Surface;
    NTSTATUS Status;
    LONG Result;

    if (File->Surface)
        return -16;
    if (!Request->width || !Request->height || Request->width > 16384 || Request->height > 16384 ||
        (Request->flags & ~(NTS_FRAMELESS | NTS_POPUP)))
        return -22;
    if ((Request->flags & NTS_POPUP) && (!Owner || Owner->Type != LxSurface || !Owner->Surface))
        return -9;
    Result = Caption(Request->title, Title);
    if (Result)
        return Result;
    Surface = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Surface));
    if (!Surface)
        return -12;
    if (Owner)
        Status = NtSurfaceCreatePopup(&Surface->Window, &Owner->Surface->Window, Request->width, Request->height, Title);
    else
        Status = NtSurfaceCreateWindow(&Surface->Window, Request->width, Request->height, Title);
    if (NT_SUCCESS(Status) && !Owner && (Request->flags & NTS_FRAMELESS))
        Status = NtSurfaceWindowAction(&Surface->Window, NtSurfaceHideFrame);
    if (NT_SUCCESS(Status))
        Status = NtSurfaceWatchEvents(&Surface->Window, &Surface->Signal);
    /* Publish only a fully initialized owner to concurrent popup creation. */
    if (NT_SUCCESS(Status))
        InterlockedExchangePointer((PVOID volatile *)&File->Surface, Surface);
    else
    {
        NtSurfaceClose(&Surface->Window);
        RtlFreeHeap(RtlGetProcessHeap(), 0, Surface);
    }
    return LxError(Status);
}

static LONG
ReplaceBuffer(LX_SURFACE *Surface, struct nts_buffer *Request)
{
    NT_SURFACE_LAYOUT Layout;
    NT_SURFACE_BUFFER Buffer;
    NTSTATUS Status;
    LUID Id;

    if ((Request->format != NTS_XRGB && Request->format != NTS_ARGB) ||
        !Request->width || !Request->height || Request->width > LX_MEM_LIMIT / 4 / Request->height)
        return -22;
    Status = NtAllocateLocallyUniqueId(&Id);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Layout.Width = Request->width;
    Layout.Height = Request->height;
    Layout.Stride = Layout.Width * 4;
    Layout.Format = Request->format;
    Status = NtSurfaceCreateBuffer(&Buffer, &Layout);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    NtSurfaceDestroyBuffer(&Surface->Buffer);
    Surface->Buffer = Buffer;
    RtlCopyMemory(&Surface->BufferId, &Id, sizeof(Id));
    return 0;
}

NTSTATUS
LxSurfaceMap(LX_FILE *File, PHANDLE Handle, PULONGLONG Id, PULONGLONG Length)
{
    LX_SURFACE *Surface;
    NTSTATUS Status = STATUS_INVALID_PARAMETER;

    RtlEnterCriticalSection(&File->Lock);
    Surface = File->Surface;
    if (Surface && Surface->Buffer.Section)
    {
        *Length = Surface->Buffer.Layout.Stride * Surface->Buffer.Layout.Height;
        *Id = Surface->BufferId;
        Status = NtDuplicateObject(NtCurrentProcess(), Surface->Buffer.Section, NtCurrentProcess(), Handle,
                                   0, 0, DUPLICATE_SAME_ACCESS);
    }
    RtlLeaveCriticalSection(&File->Lock);
    return Status;
}

static LONG
Control(LX_SURFACE *Surface, ULONG Code, PVOID Data)
{
    struct nts_buffer Request;
    struct nts_damage Damage;
    NT_SURFACE_PLACEMENT Place;
    WCHAR Title[NTS_CAPTION];
    CHAR Bytes[NTS_CAPTION];
    NTSTATUS Status;
    ULONG Action;
    LONG Result;

    if (!Surface)
        return -19;
    switch (Code)
    {
        case NTS_BUFFER:
            if (!FileCopyIn(&Request, Data, sizeof(Request)))
                return -14;
            return ReplaceBuffer(Surface, &Request);
        case NTS_PRESENT:
            if (!FileCopyIn(&Damage, Data, sizeof(Damage)))
                return -14;
            if (Damage.count > NTS_MAX_RECTS || !Surface->Buffer.Section)
                return -22;
            Status = NtSurfaceSubmit(&Surface->Window, &Surface->Buffer,
                                     (NT_SURFACE_RECT *)Damage.rects, Damage.count);
            if (NT_SUCCESS(Status))
                Status = NtSurfaceWaitBuffer(&Surface->Buffer);
            break;
        case NTS_TITLE:
            if (!FileCopyIn(Bytes, Data, sizeof(Bytes)))
                return -14;
            Result = Caption(Bytes, Title);
            return Result ? Result : LxError(NtSurfaceSetTitle(&Surface->Window, Title));
        case NTS_GET_PLACEMENT:
            Status = NtSurfaceGetPlacement(&Surface->Window, &Place);
            if (NT_SUCCESS(Status))
                return FileCopyOut(Data, &Place, sizeof(Place));
            break;
        case NTS_MOVE_RESIZE:
            if (!FileCopyIn(&Place, Data, sizeof(Place)))
                return -14;
            Status = NtSurfaceMoveResize(&Surface->Window, Place.X, Place.Y, Place.Width, Place.Height);
            break;
        case NTS_ACTION:
            if (!FileCopyIn(&Action, Data, sizeof(Action)))
                return -14;
            if (Action < NTS_RESTORE || Action > NTS_SIZE_BOTTOM_RIGHT)
                return -22;
            Status = NtSurfaceWindowAction(&Surface->Window, Action);
            break;
        default:
            return -25;
    }
    return LxError(Status);
}

static LONG
Clipboard(LX_FILE *File, ULONG Code, PVOID Data)
{
    NT_SURFACE_CLIPBOARD Info;
    NTSTATUS Status;
    ULONG i, Bytes = 0;
    PVOID Buffer = NULL;
    PUCHAR Payload;
    LONG Result;

    if (!Data || (ULONG_PTR)Data > MAXULONG_PTR - sizeof(Info))
        return -14;
    Payload = (PUCHAR)Data + sizeof(Info);
    if (Code == NTS_CLIP_QUERY)
    {
        if (!File->Surface)
        {
            LX_SURFACE *Surface = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Surface));
            if (!Surface)
                return -12;
            Status = NtSurfaceOpenClipboard(&Surface->Window);
            if (NT_SUCCESS(Status))
                Status = NtSurfaceWatchEvents(&Surface->Window, &Surface->Signal);
            if (!NT_SUCCESS(Status))
            {
                NtSurfaceClose(&Surface->Window);
                RtlFreeHeap(RtlGetProcessHeap(), 0, Surface);
                return LxError(Status);
            }
            InterlockedExchangePointer((PVOID volatile *)&File->Surface, Surface);
        }
        Status = NtSurfaceQueryClipboard(&File->Surface->Window, &Info);
        return NT_SUCCESS(Status) ? FileCopyOut(Data, &Info, sizeof(Info)) : LxError(Status);
    }

    if (!FileCopyIn(&Info, Data, sizeof(Info)))
        return -14;
    for (i = 0; i < NtSurfaceClipCount; ++i)
    {
        if (Info.Length[i] > NTS_CLIP_LIMIT - Bytes)
            return -22;
        Bytes += Info.Length[i];
    }
    if (Bytes)
    {
        Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
        if (!Buffer)
            return -12;
    }
    if (Code == NTS_CLIP_SET && Bytes && !FileCopyIn(Buffer, Payload, Bytes))
        Result = -14;
    else
    {
        Status = Code == NTS_CLIP_SET ? NtSurfaceSetClipboard(&Info, Buffer)
                                      : NtSurfaceGetClipboard(&Info, Buffer);
        if (Status == STATUS_RETRY || Status == STATUS_DEVICE_BUSY)
            Result = -11;
        else if (Status == STATUS_BUFFER_TOO_SMALL)
            Result = FileCopyOut(Data, &Info, sizeof(Info)) ? -14 : -28;
        else if (!NT_SUCCESS(Status))
            Result = LxError(Status);
        else
        {
            Result = FileCopyOut(Data, &Info, sizeof(Info));
            if (!Result && Code == NTS_CLIP_GET)
            {
                for (i = 0; i < NtSurfaceClipCount; ++i)
                    if (Info.Length[i])
                        Result = FileCopyOut(Payload, Buffer, Info.Length[i]);
            }
        }
    }
    if (Buffer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
    return Result;
}

LONG
LxSurfaceControl(LX_FILE *File, ULONG Code, PVOID Data)
{
    struct nts_create Request;
    LX_FILE *Owner = NULL;
    LONG Result;

    if ((File->Flags & LX_O_ACCMODE) != LX_O_RDWR)
        return -9;
    if (Code == NTS_CREATE)
    {
        if (!FileCopyIn(&Request, Data, sizeof(Request)))
            return -14;
        if (Request.flags & NTS_POPUP)
            Owner = LxLookup(Request.owner);
    }
    RtlEnterCriticalSection(&File->Lock);
    if (Code == NTS_CLIP_QUERY || Code == NTS_CLIP_GET || Code == NTS_CLIP_SET)
        Result = Clipboard(File, Code, Data);
    else
        Result = Code == NTS_CREATE ? Create(File, &Request, Owner) : Control(File->Surface, Code, Data);
    RtlLeaveCriticalSection(&File->Lock);
    LxRelease(Owner);
    return Result;
}

LONG
LxSurfaceRead(LX_FILE *File, PVOID Buffer, ULONG Count)
{
    LX_SURFACE *Surface = File->Surface;
    NT_SURFACE_EVENT Event;
    NTSTATUS Status;
    ULONG Done = 0;

    if (!Surface)
        return -19;
    if (Count < sizeof(Event))
        return Count ? -22 : 0;
    do
    {
        Status = NtSurfaceGetEvent(&Surface->Window, FALSE, &Event);
        if (Status == STATUS_NO_MORE_ENTRIES)
        {
            ++File->Sequence;
            return Done ? (LONG)Done : -11;
        }
        if (!NT_SUCCESS(Status))
            return Done ? (LONG)Done : LxError(Status);
        if (FileCopyOut((PUCHAR)Buffer + Done, &Event, sizeof(Event)))
            return Done ? (LONG)Done : -14;
        Done += sizeof(Event);
    } while (Count - Done >= sizeof(Event));
    ++File->Sequence;
    return Done;
}

SHORT
LxSurfaceEvents(LX_FILE *File, LX_WAIT_SET *Set)
{
    LARGE_INTEGER Zero = {0};
    SHORT Events = 0;
    LX_SURFACE *Surface;

    RtlEnterCriticalSection(&File->Lock);
    Surface = File->Surface;
    if (!Surface)
        Events = LX_POLLERR;
    else if (NtWaitForSingleObject(Surface->Signal, FALSE, &Zero) == STATUS_SUCCESS)
        Events = LX_POLLIN | LX_POLLRDNORM;
    else
        LxAddWait(Set, Surface->Signal);
    RtlLeaveCriticalSection(&File->Lock);
    return Events;
}
