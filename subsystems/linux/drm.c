/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Legacy KMS, dumb GEM objects and PRIME on the boot display
 */

#define _NTSYSTEM_
#include <stdio.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"
#include "drm.h"
#include "drmabi.h"
#include <ndk/kefuncs.h>

#define CRTC 1
#define ENCODER 2
#define PLANE 4
#define SECOND 10000000LL
#define USER(Address) ((PVOID)(ULONG_PTR)(Address))
#define COUNT RTL_NUMBER_OF

typedef struct
{
    ULONGLONG NextOffset;
    ULONG Clients, Magic, Head, Count, Next, Generation;
    BOOLEAN Flipping;
    DRM_EVENT Events[128];
} DRM_CLIENT;

typedef struct _LX_DRM_OBJECT
{
    struct _LX_DRM_OBJECT *Next;
    LX_FILE *Buffer;
    ULONGLONG Offset;
    ULONG Handle;
    DRM_FB2 Fb;
} DRM_OBJECT;

static DRM_CLIENT *
Client(LX_FILE *File)
{
    return (DRM_CLIENT *)(File->State + 1);
}

static NTSTATUS
Control(HANDLE Screen, ULONG Code, PVOID In, ULONG InSize, PVOID Out, ULONG OutSize)
{
    IO_STATUS_BLOCK Io;
    return NtDeviceIoControlFile(Screen, NULL, NULL, NULL, &Io, Code, In, InSize, Out, OutSize);
}

static LONG
OpenScreen(PHANDLE Screen)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\BlueScreen");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE | OBJ_INHERIT, NULL, NULL);
    Status = NtOpenFile(Screen, GENERIC_WRITE | SYNCHRONIZE, &Attributes, &Io, 0, FILE_SYNCHRONOUS_IO_NONALERT);
    if (Status == STATUS_ACCESS_DENIED || Status == STATUS_SHARING_VIOLATION || Status == STATUS_DEVICE_BUSY)
        return -16;
    return NT_SUCCESS(Status) ? 0 : -19;
}

static LONG
Inspect(HANDLE Screen)
{
    BOOT_DISPLAY_STATE State;
    ULONG i;
    NTSTATUS Status = Control(Screen, IOCTL_BOOT_DISPLAY_QUERY_MODE, NULL, 0, &State, sizeof(State));

    if (Status == STATUS_DEVICE_BUSY || Status == STATUS_ACCESS_DENIED || Status == STATUS_SHARING_VIOLATION)
        return -16;
    if (!NT_SUCCESS(Status) || !State.ModeCount || State.ModeCount > LX_DRM_MODES)
        return -19;
    for (i = 0; i < State.ModeCount; ++i)
    {
        BOOT_DISPLAY_MODE *Mode = &LxDrm->Modes[i];
        Status = Control(Screen, IOCTL_BOOT_DISPLAY_ENUM_MODE, &i, sizeof(i), Mode, sizeof(*Mode));
        if (!NT_SUCCESS(Status) || !Mode->Width || !Mode->Height || Mode->Width > 16384 || Mode->Height > 16384)
            return -19;
    }
    LxDrm->Display = State;
    /* The boot display has a current mode before a DRM framebuffer is installed. */
    LxDrm->ModeValid = State.Mode.Width && State.Mode.Height;
    return 0;
}

typedef struct
{
    NT_SURFACE Window;
    NT_SURFACE_BUFFER Buffer[2];
    ULONG Next, Generation;
    LONG References;
} DRM_PRESENTER;

static DRM_PRESENTER *Presenter;
static enum { BackendAuto, BackendDirect, BackendHosted } Backend;
static NT_SURFACE_OUTPUT Output;

VOID
LxDrmAfterFork(VOID)
{
    Presenter = NULL;
}

BOOLEAN
LxHostedInput(VOID)
{
    return Backend == BackendHosted || LxDrm->Hosted;
}

static LONG
HostedMode(VOID)
{
    BOOT_DISPLAY_MODE Mode = {640, 480, 32, 60, BOOT_MODE_NATIVE, 0};

    if (!Output.Width || Backend == BackendDirect)
        return -16;
    if (Output.Width >= 1366 && Output.Height >= 720)
    {
        Mode.Width = 960;
        Mode.Height = 640;
    }
    else if (Output.Width >= 1024 && Output.Height >= 700)
    {
        Mode.Width = 800;
        Mode.Height = 600;
    }
    RtlZeroMemory(&LxDrm->Display, sizeof(LxDrm->Display));
    LxDrm->Display.Mode = LxDrm->Modes[0] = Mode;
    LxDrm->Display.ModeCount = 1;
    LxDrm->Display.Connector = BOOT_CONNECTOR_VGA;
    LxDrm->Display.Stride = Mode.Width * 4;
    LxDrm->Hosted = LxDrm->ModeValid = TRUE;
    return 0;
}

VOID
LxDrmInitialize(VOID)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"LX_DRM_BACKEND");
    UNICODE_STRING Hosted = RTL_CONSTANT_STRING(L"hosted"), Direct = RTL_CONSTANT_STRING(L"direct");
    WCHAR Text[16];
    UNICODE_STRING Value;
    NT_SURFACE_OUTPUT Current;
    ULONG Index;

    RtlInitEmptyUnicodeString(&Value, Text, sizeof(Text));
    if (NT_SUCCESS(RtlQueryEnvironmentVariable_U(NULL, &Name, &Value)))
    {
        if (RtlEqualUnicodeString(&Value, &Hosted, TRUE))
            Backend = BackendHosted;
        else if (RtlEqualUnicodeString(&Value, &Direct, TRUE))
            Backend = BackendDirect;
    }
    if (Backend != BackendDirect)
    {
        for (Index = 0; NT_SUCCESS(NtSurfaceGetOutput(Index, &Current)); ++Index)
        {
            if (!Index || Current.Primary)
                Output = Current;
            if (Current.Primary)
                break;
        }
    }
    if (Backend == BackendHosted || Output.Width)
        LxDrmProbe();
}

LONG
LxDrmProbe(VOID)
{
    HANDLE Screen;
    LONG Result = 0;
    LxIpcLock();
    if (LxDrm->Master)
    {
        if ((Backend == BackendHosted && !LxDrm->Hosted) || (Backend == BackendDirect && LxDrm->Hosted))
            Result = -16;
    }
    else if (Backend == BackendHosted)
        Result = HostedMode();
    else if (!LxDrm->Display.ModeCount || (Backend == BackendDirect && LxDrm->Hosted))
    {
        Result = OpenScreen(&Screen);
        if (!Result)
        {
            Result = Inspect(Screen);
            NtClose(Screen);
            if (!Result)
                LxDrm->Hosted = FALSE;
        }
        if (Result == -16)
            Result = HostedMode();
    }
    LxIpcUnlock();
    return Result;
}

ULONG
LxDrmConnector(VOID)
{
    switch (LxDrm->Display.Connector)
    {
        case BOOT_CONNECTOR_VGA: return 1;
        case BOOT_CONNECTOR_LVDS: return 7;
        case BOOT_CONNECTOR_DP_B:
        case BOOT_CONNECTOR_DP_C:
        case BOOT_CONNECTOR_DP_D: return 10;
        default: return 0;
    }
}

static LONG
Acquire(LX_FILE *File, BOOLEAN Opening)
{
    BOOT_DISPLAY_INFO Info;
    HANDLE Screen;
    LONG Result;
    NTSTATUS Status;

    if (LxDrm->Master)
    {
        if (LxDrm->Master == File->Id && Client(File)->Generation == LxDrm->Generation)
            return 0;
        return Opening ? 0 : -16;
    }
    if (File->Handle)
    {
        NtClose(File->Handle);
        File->Handle = NULL;
    }
    if (Backend != BackendHosted && !LxDrm->Hosted)
    {
        Result = OpenScreen(&Screen);
        if (!Result)
        {
            Status = Control(Screen, IOCTL_BOOT_DISPLAY_ACQUIRE, NULL, 0, &Info, sizeof(Info));
            Result = NT_SUCCESS(Status) ? Inspect(Screen) : -16;
            if (Result)
                NtClose(Screen);
        }
        if (Result && (Result != -16 || HostedMode()))
            return Result;
    }
    if (LxHostedInput())
    {
        OBJECT_ATTRIBUTES Attributes;
        if (HostedMode())
            return -16;
        InitializeObjectAttributes(&Attributes, NULL, OBJ_INHERIT, NULL, NULL);
        Status = NtCreateEvent(&Screen, SYNCHRONIZE, &Attributes, NotificationEvent, FALSE);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
    }
    Client(File)->Generation = ++LxDrm->Generation;
    File->Handle = Screen;
    LxDrm->Master = File->Id;
    LxDrm->Active = LxDrm->X = LxDrm->Y = LxDrm->Dpms = 0;
    return 0;
}

static NTSTATUS
BlankDisplay(HANDLE Screen, BOOT_DISPLAY_MODE *Mode)
{
    BOOT_DISPLAY_UPDATE Update = {0};
    NTSTATUS Status;
    PVOID Pixels;
    ULONG Size;

    /* Firmware scanout has no power control or text cells to repaint. */
    Update.Width = Mode->Width;
    Update.Height = Mode->Height;
    Update.Stride = Mode->Width * 4;
    Size = Update.Stride * Update.Height;
    Pixels = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
    if (!Pixels)
        return STATUS_NO_MEMORY;
    Status = Control(Screen, IOCTL_BOOT_DISPLAY_UPDATE, &Update, sizeof(Update), Pixels, Size);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Pixels);
    return Status;
}

static LONG
Drop(LX_FILE *File, BOOLEAN Closing)
{
    OBJECT_BASIC_INFORMATION Info;
    if (!File->Handle)
        return -22;
    if (File->Id == LxDrm->Master && Client(File)->Generation == LxDrm->Generation &&
        (!Closing || (NT_SUCCESS(NtQueryObject(File->Handle, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
                      Info.HandleCount == 1)))
    {
        if (!LxDrm->Hosted)
        {
            if (LxDrm->Active && !LxDrm->Dpms)
                BlankDisplay(File->Handle, &LxDrm->Display.Mode);
            Control(File->Handle, IOCTL_BOOT_DISPLAY_RESET_MODE, NULL, 0, NULL, 0);
        }
        ++LxDrm->Generation;
        LxDrm->Presenter = 0;
        LxDrm->Presenting = FALSE;
        LxDrm->Master = LxDrm->Active = LxDrm->Dpms = 0;
        LxDrm->Display.ModeCount = 0;
        RtlZeroMemory(LxDrm->Magic, sizeof(LxDrm->Magic));
    }
    NtClose(File->Handle);
    File->Handle = NULL;
    return 0;
}

LONG
LxDrmOpen(LX_FILE *File)
{
    LONG Result;
    NTSTATUS Status;
    if (File->Flags & LX_O_PATH)
        return 0;
    Status = LxCreateState(File, sizeof(DRM_CLIENT));
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    File->State->Flags = File->Flags;
    LxIpcLock();
    Result = Acquire(File, TRUE);
    LxIpcUnlock();
    return Result;
}

static VOID
RemoveObject(LX_FILE *File, DRM_OBJECT *Object)
{
    DRM_OBJECT **Link = &File->Objects;
    while (*Link != Object)
        Link = &(*Link)->Next;
    *Link = Object->Next;
    LxRelease(Object->Buffer);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Object);
}

VOID
LxDrmClose(LX_FILE *File)
{
    ULONG i;
    LxIpcLock();
    Drop(File, TRUE);
    if (Client(File)->Magic)
    {
        OBJECT_BASIC_INFORMATION Info;
        if (NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
            Info.HandleCount == 1)
            for (i = 0; i < COUNT(LxDrm->Magic); ++i)
                if (LxDrm->Magic[i] == Client(File)->Magic)
                    LxDrm->Magic[i] = 0;
    }
    while (File->Objects)
        RemoveObject(File, File->Objects);
    LxIpcUnlock();
}

static LONG
Magic(LX_FILE *File, PULONG Value, BOOLEAN Authenticate)
{
    ULONG i;
    if (Authenticate && !File->Handle)
        return -13;
    if (!Authenticate && Client(File)->Magic)
    {
        *Value = Client(File)->Magic;
        return 0;
    }
    for (i = 0; i < COUNT(LxDrm->Magic); ++i)
    {
        if (Authenticate)
        {
            if (!*Value || LxDrm->Magic[i] != *Value)
                continue;
            LxDrm->Magic[i] = 0;
        }
        else
        {
            if (LxDrm->Magic[i])
                continue;
            *Value = LxDrm->Magic[i] = Client(File)->Magic = (ULONG)File->Id;
        }
        return 0;
    }
    return Authenticate ? -22 : -28;
}

static DRM_OBJECT *
Find(LX_FILE *File, ULONG Id, BOOLEAN Fb)
{
    DRM_OBJECT *Object;
    for (Object = File->Objects; Object; Object = Object->Next)
        if (Id && Id == (Fb ? Object->Fb.Id : Object->Handle))
            return Object;
    return NULL;
}

static LONG
AddObject(LX_FILE *File, LX_FILE *Buffer, DRM_FB2 *Fb, PULONG Handle)
{
    DRM_OBJECT *Object = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Object));
    if (!Object)
        return -12;
    Object->Buffer = Buffer;
    InterlockedIncrement(&Buffer->References);
    if (Fb)
    {
        Fb->Id = 100 + ++LxDrm->NextFb;
        Object->Fb = *Fb;
    }
    else
    {
        DRM_CLIENT *State = Client(File);
        *Handle = Object->Handle = ++State->Next;
        Object->Offset = PAGE_SIZE + State->NextOffset;
        State->NextOffset += Buffer->State->Size;
    }
    Object->Next = File->Objects;
    File->Objects = Object;
    return 0;
}

static LONG
CreateDumb(LX_FILE *File, DRM_DUMB *Dumb)
{
    LX_FILE *Buffer;
    LONG Result;

    if (!Dumb->Width || !Dumb->Height || Dumb->Width > 16384 || Dumb->Height > 16384 ||
        !Dumb->Bpp || Dumb->Bpp > 32 || Dumb->Flags)
        return -22;
    Dumb->Pitch = ALIGN_UP_BY(Dumb->Width * ((Dumb->Bpp + 7) / 8), 64);
    Dumb->Size = ROUND_TO_PAGES((SIZE_T)Dumb->Pitch * Dumb->Height);
    if (Dumb->Size > LX_MEM_LIMIT)
        return -12;
    Result = LxDmaBuffer(NULL, Dumb->Size, LX_O_RDWR, &Buffer);
    if (Result)
        return Result;
    Result = AddObject(File, Buffer, NULL, &Dumb->Handle);
    LxRelease(Buffer);
    return Result;
}

LX_FILE *
LxDrmMap(LX_FILE *File, ULONGLONG Offset)
{
    LX_FILE *Buffer = NULL;
    DRM_OBJECT *Object;
    LxIpcLock();
    for (Object = File->Objects; Object; Object = Object->Next)
    {
        if (Object->Handle && Object->Offset == Offset)
        {
            Buffer = Object->Buffer;
            InterlockedIncrement(&Buffer->References);
            break;
        }
    }
    LxIpcUnlock();
    return Buffer;
}

static LONG
Prime(LX_FILE *File, DRM_PRIME *Prime, BOOLEAN Import)
{
    DRM_OBJECT *Object;
    LX_FILE *Buffer;
    LONG Result;
    if (Import)
    {
        Buffer = LxLookup(Prime->Fd);
        if (!Buffer)
            return -9;
        if (Buffer->Type != LxMemfd || !Buffer->State->DmaBuf)
            Result = -22;
        else
        {
            for (Object = File->Objects; Object; Object = Object->Next)
                if (Object->Handle && Object->Buffer->Id == Buffer->Id)
                    break;
            if (Object)
            {
                Prime->Handle = Object->Handle;
                Result = 0;
            }
            else
            {
                LX_FILE *Copy;
                Result = LxDmaBuffer(Buffer, 0, LX_O_RDWR, &Copy);
                if (!Result)
                {
                    Result = AddObject(File, Copy, NULL, &Prime->Handle);
                    LxRelease(Copy);
                }
            }
        }
        LxRelease(Buffer);
        return Result;
    }
    if (Prime->Flags & ~(LX_O_CLOEXEC | LX_O_RDWR))
        return -22;
    Object = Find(File, Prime->Handle, FALSE);
    if (!Object)
        return -2;
    Result = LxDmaBuffer(Object->Buffer, 0, Prime->Flags & LX_O_RDWR, &Buffer);
    if (Result)
        return Result;
    Prime->Fd = LxInstall(Buffer, 0, FALSE, !!(Prime->Flags & LX_O_CLOEXEC));
    return Prime->Fd < 0 ? Prime->Fd : 0;
}

static LONG
AddFb(LX_FILE *File, DRM_FB2 *Fb)
{
    DRM_OBJECT *Gem = Find(File, Fb->Handles[0], FALSE);
    ULONGLONG End;

    if (!Gem)
        return -2;
    if (!Fb->Width || !Fb->Height || Fb->Width > 16384 || Fb->Height > 16384 ||
        (Fb->Format != DRM_XRGB8888 && Fb->Format != DRM_ARGB8888) || Fb->Flags ||
        Fb->Width > Fb->Pitches[0] / 4 || ((Fb->Pitches[0] | Fb->Offsets[0]) & 3))
        return -22;
    End = (ULONGLONG)(Fb->Height - 1) * Fb->Pitches[0] + Fb->Offsets[0] + Fb->Width * 4;
    if (End > Gem->Buffer->State->Size)
        return -22;
    return AddObject(File, Gem->Buffer, Fb, NULL);
}

static LONG
GetFb(LX_FILE *File, DRM_FB2 *Fb)
{
    DRM_OBJECT *Object = Find(File, Fb->Id, TRUE);
    if (!Object)
        return -2;
    *Fb = Object->Fb;
    Fb->Handles[0] = 0;
    return File->Handle ? AddObject(File, Object->Buffer, NULL, &Fb->Handles[0]) : 0;
}

static LONG
LegacyFb(LX_FILE *File, DRM_FB *Old, BOOLEAN Add)
{
    DRM_FB2 Fb = {0};
    LONG Result;
    if (Add)
    {
        if (Old->Bpp != 32 || (Old->Depth != 24 && Old->Depth != 32))
            return -22;
        Fb.Width = Old->Width;
        Fb.Height = Old->Height;
        Fb.Format = Old->Depth == 24 ? DRM_XRGB8888 : DRM_ARGB8888;
        Fb.Pitches[0] = Old->Pitch;
        Fb.Handles[0] = Old->Handle;
        Result = AddFb(File, &Fb);
        Old->Id = Fb.Id;
    }
    else
    {
        Fb.Id = Old->Id;
        Result = GetFb(File, &Fb);
        Old->Width = Fb.Width;
        Old->Height = Fb.Height;
        Old->Bpp = 32;
        Old->Depth = Fb.Format == DRM_XRGB8888 ? 24 : 32;
        Old->Pitch = Fb.Pitches[0];
        Old->Handle = Fb.Handles[0];
    }
    return Result;
}

static VOID
ModeInfo(const BOOT_DISPLAY_MODE *Boot, DRM_MODE *Mode)
{
    /* The boot interface exposes logical modes, including scaled modes,
     * without wire timings. Use DMT for established modes and a logical
     * raster at the provider refresh rate for other sizes. */
    static const USHORT Dmt[][9] = {
        {640, 480, 656, 752, 800, 490, 492, 525, 25175},
        {800, 600, 840, 968, 1056, 601, 605, 628, 40000},
        {1024, 768, 1048, 1184, 1344, 771, 777, 806, 65000}
    };
    ULONG i;
    RtlZeroMemory(Mode, sizeof(*Mode));
    Mode->Width = Boot->Width;
    Mode->Height = Boot->Height;
    Mode->Refresh = Boot->RefreshRate ? Boot->RefreshRate : 60;
    Mode->Type = 0x40 | (Boot->Flags & (BOOT_MODE_NATIVE | BOOT_MODE_FIRMWARE) ? 8 : 0);
    _snprintf(Mode->Name, sizeof(Mode->Name), "%lux%lu", Boot->Width, Boot->Height);
    for (i = 0; i < COUNT(Dmt); ++i)
    {
        if (Mode->Refresh != 60 || Dmt[i][0] != Boot->Width || Dmt[i][1] != Boot->Height)
            continue;
        Mode->HStart = Dmt[i][2];
        Mode->HEnd = Dmt[i][3];
        Mode->HTotal = Dmt[i][4];
        Mode->VStart = Dmt[i][5];
        Mode->VEnd = Dmt[i][6];
        Mode->VTotal = Dmt[i][7];
        Mode->Clock = Dmt[i][8];
        Mode->Flags = i == 1 ? 5 : 10;
        return;
    }
    Mode->HStart = Boot->Width + 48;
    Mode->HEnd = Boot->Width + 80;
    Mode->HTotal = Boot->Width + 160;
    Mode->VStart = Boot->Height + 3;
    Mode->VEnd = Boot->Height + 9;
    Mode->VTotal = Boot->Height + 31;
    Mode->Clock = ((ULONGLONG)Mode->HTotal * Mode->VTotal * Mode->Refresh + 500) / 1000;
}

static LONG
Ids(ULONGLONG Address, PULONG Capacity, const ULONG *Values, ULONG Count)
{
    ULONG Size = *Capacity;
    *Capacity = Count;
    return Count && Size >= Count ? FileCopyOut(USER(Address), Values, Count * sizeof(ULONG)) : 0;
}

static LONG
Resources(LX_FILE *File, DRM_RESOURCES *Res)
{
    static const ULONG Crtc = CRTC, Connector = LX_DRM_CONNECTOR, Encoder = ENCODER;
    DRM_OBJECT *Object;
    ULONG Total = 0, i = 0;
    for (Object = File->Objects; Object; Object = Object->Next)
        if (Object->Fb.Id)
            ++Total;
    if (Res->FbCount >= Total)
        for (Object = File->Objects; Object; Object = Object->Next)
            if (Object->Fb.Id && FileCopyOut((PULONG)USER(Res->Fbs) + i++, &Object->Fb.Id, sizeof(ULONG)))
                return -14;
    Res->FbCount = Total;
    Res->MinWidth = Res->MinHeight = 1;
    Res->MaxWidth = Res->MaxHeight = 16384;
    if (Ids(Res->Crtcs, &Res->CrtcCount, &Crtc, 1) ||
        Ids(Res->Connectors, &Res->ConnectorCount, &Connector, 1) ||
        Ids(Res->Encoders, &Res->EncoderCount, &Encoder, 1))
        return -14;
    return 0;
}

enum
{
    PropType = 10, PropFb, PropCrtc, PropSrcX, PropSrcY, PropSrcW, PropSrcH,
    PropX, PropY, PropW, PropH, PropDpms, PropActive
};

static const struct
{
    PCSTR Name;
    ULONG Flags;
    ULONGLONG Min, Max;
} Properties[] = {
    {"type", 12}, {"FB_ID", 64, DRM_FB_TYPE}, {"CRTC_ID", 64, DRM_CRTC_TYPE},
    {"SRC_X", 2, 0, MAXULONG}, {"SRC_Y", 2, 0, MAXULONG},
    {"SRC_W", 2, 0, MAXULONG}, {"SRC_H", 2, 0, MAXULONG},
    {"CRTC_X", 128, (ULONGLONG)(LONGLONG)MINLONG, MAXLONG},
    {"CRTC_Y", 128, (ULONGLONG)(LONGLONG)MINLONG, MAXLONG},
    {"CRTC_W", 2, 0, MAXLONG}, {"CRTC_H", 2, 0, MAXLONG},
    {"DPMS", 8}, {"ACTIVE", 2, 0, 1}
};

static LONG
Property(DRM_PROPERTY *Prop)
{
    static const struct { ULONGLONG Value; CHAR Name[32]; } Enums[] = {
        {0, "Overlay"}, {1, "Primary"}, {2, "Cursor"},
        {0, "On"}, {1, "Standby"}, {2, "Suspend"}, {3, "Off"}
    };
    ULONG i = Prop->Id - PropType, Total, Start = 0;
    ULONGLONG Values[4] = {0, 1, 2, 3};
    if (i >= COUNT(Properties))
        return -2;
    Prop->Flags = Properties[i].Flags;
    RtlZeroMemory(Prop->Name, sizeof(Prop->Name));
    strcpy(Prop->Name, Properties[i].Name);
    if (Prop->Flags & 8)
    {
        Start = Prop->Id == PropType ? 0 : 3;
        Total = Start ? 4 : 3;
        if (Prop->EnumCount >= Total && FileCopyOut(USER(Prop->Enums), Enums + Start, Total * sizeof(Enums[0])))
            return -14;
        Prop->EnumCount = Total;
    }
    else
    {
        Prop->EnumCount = 0;
        Total = Prop->Flags == 64 ? 1 : 2;
        Values[0] = Properties[i].Min;
        Values[1] = Properties[i].Max;
    }
    if (Prop->Count >= Total && FileCopyOut(USER(Prop->Values), Values, Total * sizeof(Values[0])))
        return -14;
    Prop->Count = Total;
    return 0;
}

static LONG
ObjectProperties(ULONG Object, ULONG Type, ULONGLONG Props, ULONGLONG Data, PULONG Capacity)
{
    static const ULONG Plane[] = {PropType, PropFb, PropCrtc, PropSrcX, PropSrcY, PropSrcW, PropSrcH,
                                  PropX, PropY, PropW, PropH};
    static const ULONG Connector[] = {PropDpms, PropCrtc};
    static const ULONG Crtc[] = {PropActive};
    ULONGLONG Values[COUNT(Plane)] = {0};
    const ULONG *List;
    ULONG Total, Active = LxDrm->Active;

    if (Object == PLANE && (!Type || Type == DRM_PLANE_TYPE))
    {
        List = Plane;
        Total = COUNT(Plane);
        Values[0] = 1;
        Values[1] = Active;
        if (Active)
        {
            Values[2] = CRTC;
            Values[3] = (ULONGLONG)LxDrm->X << 16;
            Values[4] = (ULONGLONG)LxDrm->Y << 16;
            Values[9] = LxDrm->Display.Mode.Width;
            Values[10] = LxDrm->Display.Mode.Height;
            Values[5] = Values[9] << 16;
            Values[6] = Values[10] << 16;
        }
    }
    else if (Object == LX_DRM_CONNECTOR && (!Type || Type == DRM_CONNECTOR_TYPE))
    {
        List = Connector;
        Total = COUNT(Connector);
        Values[0] = LxDrm->Dpms;
        Values[1] = LxDrm->ModeValid ? CRTC : 0;
    }
    else if (Object == CRTC && (!Type || Type == DRM_CRTC_TYPE))
    {
        List = Crtc;
        Total = COUNT(Crtc);
        Values[0] = LxDrm->ModeValid;
    }
    else
        return -2;
    if (*Capacity >= Total && FileCopyOut(USER(Data), Values, Total * sizeof(Values[0])))
        return -14;
    return Ids(Props, Capacity, List, Total);
}

static LONG
Connector(DRM_CONNECTOR *Conn)
{
    static const ULONG Encoder = ENCODER;
    DRM_MODE Mode;
    ULONG i;
    if (Conn->Id != LX_DRM_CONNECTOR)
        return -2;
    if (!LxDrm->Display.ModeCount && LxDrmProbe())
        return -19;
    Conn->Encoder = ENCODER;
    Conn->Type = LxDrmConnector();
    Conn->TypeId = Conn->Connection = 1;
    Conn->WidthMm = Conn->HeightMm = Conn->Subpixel = Conn->Pad = 0;
    if (Conn->ModeCount >= LxDrm->Display.ModeCount)
        for (i = 0; i < LxDrm->Display.ModeCount; ++i)
        {
            ModeInfo(&LxDrm->Modes[i], &Mode);
            if (FileCopyOut((DRM_MODE *)USER(Conn->Modes) + i, &Mode, sizeof(Mode)))
                return -14;
        }
    Conn->ModeCount = LxDrm->Display.ModeCount;
    if (Ids(Conn->Encoders, &Conn->EncoderCount, &Encoder, 1))
        return -14;
    return ObjectProperties(Conn->Id, DRM_CONNECTOR_TYPE, Conn->Props, Conn->Values, &Conn->PropCount);
}

static LONG
PlaneInfo(DRM_PLANE *Plane)
{
    static const ULONG Formats[] = {DRM_XRGB8888, DRM_ARGB8888};
    if (Plane->Id != PLANE)
        return -2;
    Plane->Possible = 1;
    Plane->Gamma = 0;
    Plane->Crtc = LxDrm->Active ? CRTC : 0;
    Plane->Fb = LxDrm->Active;
    return Ids(Plane->Formats, &Plane->Count, Formats, COUNT(Formats));
}

static VOID
ReleasePresenter(DRM_PRESENTER *Host)
{
    ULONG i;
    if (InterlockedDecrement(&Host->References))
        return;
    for (i = 0; i < COUNT(Host->Buffer); ++i)
    {
        NtSurfaceWaitBuffer(&Host->Buffer[i]);
        NtSurfaceDestroyBuffer(&Host->Buffer[i]);
    }
    NtSurfaceClose(&Host->Window);
    RtlFreeHeap(RtlGetProcessHeap(), 0, Host);
}

static ULONG NTAPI
ReadSurface(PVOID Parameter)
{
    DRM_PRESENTER *Host = Parameter;
    NT_SURFACE_EVENT Event;
    LARGE_INTEGER Delay;
    NTSTATUS Status;
    BOOLEAN Closing = FALSE;

    Delay.QuadPart = -80000;
    for (;;)
    {
        Status = NtSurfaceGetEvent(&Host->Window, FALSE, &Event);
        LxIpcLock();
        if (LxDrm->Generation != Host->Generation || Presenter != Host)
            break;
        if (Status == STATUS_NO_MORE_ENTRIES)
        {
            LxIpcUnlock();
            NtDelayExecution(FALSE, &Delay);
            continue;
        }
        if (!NT_SUCCESS(Status) || Event.Type == NtSurfaceCloseRequest)
        {
            Event.Type = NtSurfaceInputLost;
            if (!Closing)
                LxKill(LxDrm->Presenter, 15);
            Closing = TRUE;
        }
        LxSurfaceInput(&Event, Host->Window.Width, Host->Window.Height);
        if (!NT_SUCCESS(Status))
            break;
        LxIpcUnlock();
    }
    if (Presenter == Host)
    {
        Presenter = NULL;
        Event.Type = NtSurfaceInputLost;
        LxSurfaceInput(&Event, Host->Window.Width, Host->Window.Height);
    }
    LxIpcUnlock();
    ReleasePresenter(Host);
    RtlExitUserThread(STATUS_SUCCESS);
    return 0;
}

static NTSTATUS
CreatePresenter(DRM_PRESENTER *Host, BOOT_DISPLAY_UPDATE *Update)
{
    NT_SURFACE_LAYOUT Layout = {Update->Width, Update->Height, Update->Width * 4, NtSurfaceXrgb8888};
    ULONG i;
    NTSTATUS Status;

    Status = NtSurfaceCreateWindow(&Host->Window, Layout.Width, Layout.Height, L"Linux Desktop (DRM)");
    if (NT_SUCCESS(Status))
        Status = NtSurfaceWindowAction(&Host->Window, NtSurfaceFit);
    if (NT_SUCCESS(Status))
        Status = NtSurfaceWindowAction(&Host->Window, NtSurfaceGuestCursor);
    if (NT_SUCCESS(Status))
        Status = NtSurfaceMoveResize(&Host->Window, Output.X + 16, Output.Y + 48, Layout.Width, Layout.Height);
    for (i = 0; NT_SUCCESS(Status) && i < COUNT(Host->Buffer); ++i)
        Status = NtSurfaceCreateBuffer(&Host->Buffer[i], &Layout);
    return Status;
}

/* A seat broker can open the card and pass it to the KMS client. Only
 * the process submitting frames owns the window and its port views. */
static LONG
PresentHosted(LX_FILE *File, DRM_OBJECT *Object, BOOT_DISPLAY_UPDATE *Update, ULONG X, ULONG Y, BOOLEAN Blank)
{
    ULONG Generation = LxDrm->Generation, Pid = LxGetPid(), Row;
    ULONG Offset = Object->Fb.Offsets[0] + Y * Update->Stride + X * 4;
    LX_FILE *Source = Object->Buffer;
    SIZE_T Size = Source->State->Size;
    DRM_PRESENTER *Host = Presenter;
    NT_SURFACE_BUFFER *Buffer;
    NTSTATUS Status = STATUS_SUCCESS;
    PVOID View = NULL;
    BOOLEAN Create = !Host || Host->Generation != Generation;

    if (LxDrm->Presenting || (LxDrm->Presenter && LxDrm->Presenter != Pid))
        return -16;
    if (Create)
    {
        Host = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Host));
        if (!Host)
            return -12;
        Host->Generation = Generation;
    }
    InterlockedIncrement(&Host->References);
    InterlockedIncrement(&Source->References);
    LxDrm->Presenting = TRUE;
    LxIpcUnlock();

    if (Create)
        Status = CreatePresenter(Host, Update);
    Buffer = &Host->Buffer[Host->Next];
    if (NT_SUCCESS(Status))
        Status = NtSurfaceWaitBuffer(Buffer);
    if (NT_SUCCESS(Status) && !Blank)
        Status = NtMapViewOfSection(Source->Handle, NtCurrentProcess(), &View, 0, 0, NULL,
                                    &Size, ViewUnmap, 0, PAGE_READONLY);
    if (NT_SUCCESS(Status))
    {
        if (Blank)
            RtlZeroMemory(Buffer->Pixels, Buffer->Layout.Stride * Update->Height);
        else
        {
            for (Row = 0; Row < Update->Height; ++Row)
                RtlCopyMemory((PUCHAR)Buffer->Pixels + Row * Buffer->Layout.Stride,
                              (PUCHAR)View + Offset + Row * Update->Stride, Update->Width * 4);
            NtUnmapViewOfSection(NtCurrentProcess(), View);
        }
        Status = NtSurfaceSubmit(&Host->Window, Buffer, NULL, 0);
        Host->Next ^= 1;
    }
    LxRelease(Source);
    LxIpcLock();
    if (Generation == LxDrm->Generation && File->Id == LxDrm->Master)
    {
        LxDrm->Presenting = FALSE;
        if (Create && NT_SUCCESS(Status))
        {
            Presenter = Host;
            LxDrm->Presenter = Pid;
            Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, ReadSurface, Host, NULL, NULL);
            if (NT_SUCCESS(Status))
                return 0;
            Presenter = NULL;
            LxDrm->Presenter = 0;
        }
    }
    else
        Status = STATUS_ACCESS_DENIED;
    LxIpcUnlock();
    ReleasePresenter(Host);
    LxIpcLock();
    return Generation == LxDrm->Generation ? LxError(Status) : -13;
}

static LONG
Present(LX_FILE *File, ULONG Id, ULONG X, ULONG Y, BOOT_DISPLAY_MODE *Mode, BOOLEAN Blank)
{
    DRM_OBJECT *Object = Find(File, Id, TRUE);
    BOOT_DISPLAY_UPDATE Update = {0};
    BOOT_DISPLAY_SET Set;
    BOOLEAN Change = Mode->ModeIndex != LxDrm->Display.Mode.ModeIndex;
    NTSTATUS Status;
    SIZE_T Size;
    PVOID View = NULL;
    PUCHAR Pixels;
    ULONG Length;

    if (!File->Handle || File->Id != LxDrm->Master)
        return -13;
    if (!Object)
        return -2;
    if (X > Object->Fb.Width || Mode->Width > Object->Fb.Width - X ||
        Y > Object->Fb.Height || Mode->Height > Object->Fb.Height - Y)
        return -28;
    Update.Width = Mode->Width;
    Update.Height = Mode->Height;
    Update.Stride = Object->Fb.Pitches[0];
    if (LxDrm->Hosted)
    {
        LONG Result = PresentHosted(File, Object, &Update, X, Y, Blank);
        if (Result)
            return Result;
        goto Displayed;
    }
    Length = (Update.Height - 1) * Update.Stride + Update.Width * 4;
    Size = Object->Buffer->State->Size;
    Status = NtMapViewOfSection(Object->Buffer->Handle, NtCurrentProcess(), &View, 0, 0, NULL,
                                &Size, ViewUnmap, 0, PAGE_READONLY);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Pixels = (PUCHAR)View + Object->Fb.Offsets[0] + Y * Update.Stride + X * 4;
    if (Change)
    {
        Set.ModeIndex = Mode->ModeIndex;
        Set.ConfirmTimeoutMs = 5000;
        Status = Control(File->Handle, IOCTL_BOOT_DISPLAY_SET_MODE, &Set, sizeof(Set), NULL, 0);
    }
    if (NT_SUCCESS(Status) && Blank)
        Status = BlankDisplay(File->Handle, Mode);
    else if (NT_SUCCESS(Status))
        Status = Control(File->Handle, IOCTL_BOOT_DISPLAY_UPDATE, &Update, sizeof(Update), Pixels, Length);
    NtUnmapViewOfSection(NtCurrentProcess(), View);
    if (Change && NT_SUCCESS(Status))
        Status = Control(File->Handle, IOCTL_BOOT_DISPLAY_CONFIRM_MODE, NULL, 0, NULL, 0);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
Displayed:
    LxDrm->Display.Mode = *Mode;
    LxDrm->ModeValid = TRUE;
    LxDrm->Active = Id;
    LxDrm->X = X;
    LxDrm->Y = Y;
    return 0;
}

static LONG
SetCrtc(LX_FILE *File, DRM_CRTC *Crtc)
{
    ULONG Id, i;
    DRM_MODE Mode;
    if (!File->Handle)
        return -13;
    if (Crtc->Id != CRTC)
        return -2;
    if (!Crtc->Valid)
    {
        LONG Result = 0;
        if (Crtc->Count)
            return -22;
        if (LxDrm->Active)
            Result = Present(File, LxDrm->Active, LxDrm->X, LxDrm->Y, &LxDrm->Display.Mode, TRUE);
        if (!Result)
        {
            LxDrm->ModeValid = FALSE;
            LxDrm->Active = 0;
        }
        return Result;
    }
    if (Crtc->Count != 1)
        return -22;
    if (!FileCopyIn(&Id, USER(Crtc->Connectors), sizeof(Id)))
        return -14;
    if (Id != LX_DRM_CONNECTOR)
        return -2;
    for (i = 0; i < LxDrm->Display.ModeCount; ++i)
    {
        ModeInfo(&LxDrm->Modes[i], &Mode);
        if (Mode.Width == Crtc->Mode.Width && Mode.Height == Crtc->Mode.Height &&
            Mode.Clock == Crtc->Mode.Clock && Mode.HTotal == Crtc->Mode.HTotal && Mode.VTotal == Crtc->Mode.VTotal)
            return Present(File, Crtc->Fb, Crtc->X, Crtc->Y, &LxDrm->Modes[i], !!LxDrm->Dpms);
    }
    return -22;
}

static LONG
SetProperty(LX_FILE *File, DRM_SET_PROPERTY *Prop)
{
    LONG Result = 0;
    if (!File->Handle)
        return -13;
    /* Plane coordinates and object bindings are atomic state. The legacy
     * interface changes these together through SETCRTC and PAGE_FLIP. */
    if (Prop->Object != LX_DRM_CONNECTOR || Prop->Type != DRM_CONNECTOR_TYPE ||
        Prop->Id != PropDpms || Prop->Value > 3)
        return -22;
    if (LxDrm->Active && !!LxDrm->Dpms != !!Prop->Value)
        Result = Present(File, LxDrm->Active, LxDrm->X, LxDrm->Y, &LxDrm->Display.Mode, !!Prop->Value);
    if (!Result)
        LxDrm->Dpms = Prop->Value;
    return Result;
}

static LONG
Sample(LX_FILE *File, PLONGLONG Time, PULONG Sequence)
{
    BOOT_DISPLAY_STATE State;
    if (File->Handle && !LxDrm->Hosted)
    {
        NTSTATUS Status = Control(File->Handle, IOCTL_BOOT_DISPLAY_QUERY_MODE, NULL, 0, &State, sizeof(State));
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        LxDrm->Display = State;
    }
    *Time = LxMonotonicTime();
    /* GOP has no retrace interrupt or readable frame counter. */
    *Sequence = LxDrm->Display.Provider ? LxDrm->Display.FrameCounter : (ULONG)(*Time * 60 / SECOND);
    return 0;
}

static LONG
WaitVblank(LX_FILE *File, DRM_VBLANK *Wait)
{
    LONGLONG Time, End;
    ULONG Sequence, Target = Wait->Sequence;
    LONG Result;
    LARGE_INTEGER Delay;

    if (Wait->Type & ~0x10000001U)
        return -22;
    Result = Sample(File, &Time, &Sequence);
    if (Result)
        return Result;
    if (Wait->Type & 1)
        Target += Sequence;
    if ((Wait->Type & 0x10000000) && (LONG)(Target - Sequence) <= 0)
        Target = Sequence + 1;
    End = Time + 3 * SECOND;
    while ((LONG)(Target - Sequence) > 0)
    {
        if (Time >= End)
            return -16;
        Delay.QuadPart = -10000;
        LxIpcUnlock();
        NtDelayExecution(TRUE, &Delay);
        LxIpcLock();
        if (LxInterrupted())
            return -4;
        Result = Sample(File, &Time, &Sequence);
        if (Result)
            return Result;
    }
    Wait->Sequence = Sequence;
    Wait->Seconds = Time / SECOND;
    Wait->Microseconds = Time % SECOND / 10;
    return 0;
}

static LONG
Flip(LX_FILE *File, DRM_FLIP *Request)
{
    DRM_CLIENT *State = Client(File);
    LONGLONG Time;
    DRM_EVENT *Event;
    ULONG Sequence;
    LONG Result;

    if (Request->Crtc != CRTC || Request->Flags & ~3 || Request->Reserved || !LxDrm->Active)
        return -22;
    if ((Request->Flags & 1) && State->Count == COUNT(State->Events))
        return -16;
    if (State->Flipping)
        return -16;
    State->Flipping = TRUE;
    Result = Present(File, Request->Fb, LxDrm->X, LxDrm->Y, &LxDrm->Display.Mode, !!LxDrm->Dpms);
    if (!Result && LxDrm->Hosted)
    {
        ULONG Generation = LxDrm->Generation;
        LARGE_INTEGER Delay;
        Time = LxMonotonicTime();
        Delay.QuadPart = Time - ((Time * 60 / SECOND + 1) * SECOND + 59) / 60;
        LxIpcUnlock();
        NtDelayExecution(FALSE, &Delay);
        LxIpcLock();
        if (Generation != LxDrm->Generation)
            Result = -13;
    }
    State->Flipping = FALSE;
    if (Result || !(Request->Flags & 1))
        return Result;
    Result = Sample(File, &Time, &Sequence);
    if (Result)
        return Result;
    Event = &State->Events[(State->Head + State->Count) % COUNT(State->Events)];
    Event->Type = 2;
    Event->Length = sizeof(*Event);
    Event->Data = Request->Data;
    Event->Seconds = Time / SECOND;
    Event->Microseconds = Time % SECOND / 10;
    Event->Sequence = Sequence;
    Event->Crtc = CRTC;
    if (!State->Count++)
    {
        ++File->State->Sequence;
        LxNotify();
    }
    return 0;
}

LONG
LxDrmEvents(LX_FILE *File, PULONG Sequence)
{
    LONG Events;
    LxIpcLock();
    Events = Client(File)->Count ? LX_POLLIN | LX_POLLRDNORM : 0;
    if (Sequence)
        *Sequence = File->State->Sequence;
    LxIpcUnlock();
    return Events;
}

LONG
LxDrmRead(LX_FILE *File, PVOID Buffer, ULONG Count)
{
    DRM_CLIENT *State = Client(File);
    LX_WAIT_SET Set;
    LONG Result = 0;

    LxIpcLock();
    while (!State->Count)
    {
        if (File->State->Flags & LX_O_NONBLOCK)
        {
            LxIpcUnlock();
            return -11;
        }
        LxBeginWait(&Set, TRUE);
        LxIpcUnlock();
        Result = LxWaitSet(&Set, MAXLONGLONG);
        if (Result)
            return Result;
        LxIpcLock();
    }
    while (State->Count && Count - Result >= sizeof(DRM_EVENT))
    {
        if (FileCopyOut((PUCHAR)Buffer + Result, &State->Events[State->Head], sizeof(DRM_EVENT)))
        {
            if (!Result)
                Result = -14;
            break;
        }
        State->Head = (State->Head + 1) % COUNT(State->Events);
        --State->Count;
        Result += sizeof(DRM_EVENT);
    }
    LxIpcUnlock();
    return Result;
}

typedef union
{
    ULONG Id;
    ULONGLONG Cap[2];
    DRM_VERSION Version;
    DRM_RESOURCES Resources;
    DRM_CONNECTOR Connector;
    DRM_CRTC Crtc;
    DRM_ENCODER Encoder;
    DRM_PLANES Planes;
    DRM_PLANE Plane;
    DRM_PROPERTIES Props;
    DRM_PROPERTY Property;
    DRM_SET_PROPERTY Set;
    DRM_DUMB Dumb;
    DRM_MAP Map;
    DRM_PRIME Prime;
    DRM_FB Fb;
    DRM_FB2 Fb2;
    DRM_DIRTY Dirty;
    DRM_FLIP Flip;
    DRM_VBLANK Vblank;
} DRM_ARGUMENT;

static LONG
VersionText(PCHAR Destination, PSIZE_T Length, PCSTR Text)
{
    SIZE_T Size = *Length;
    *Length = strlen(Text);
    return Destination && Size ? FileCopyOut(Destination, Text, min(*Length, Size)) : 0;
}

static LONG
Dispatch(LX_FILE *File, ULONG Code, DRM_ARGUMENT *Arg)
{
    static const ULONG Plane = PLANE;
    DRM_OBJECT *Object;
    DRM_VERSION *Version = &Arg->Version;

    switch (Code)
    {
        case DRM_RDWR(0, DRM_VERSION):
            Version->Major = 1;
            Version->Minor = Version->Patch = 0;
            if (VersionText(Version->Name, &Version->NameLength, "ntdrm") ||
                VersionText(Version->Date, &Version->DateLength, "20261220") ||
                VersionText(Version->Description, &Version->DescriptionLength, "ReactOS boot display"))
                return -14;
            return 0;
        case DRM_READ(2, ULONG):
        case DRM_WRITE(0x11, ULONG):
            return Magic(File, &Arg->Id, Code == DRM_WRITE(0x11, ULONG));
        case DRM_RDWR(0x0c, ULONGLONG[2]):
            switch (Arg->Cap[0])
            {
                case 1: case 6: case 7: case 0x12: Arg->Cap[1] = 1; break;
                case 3: Arg->Cap[1] = 24; break;
                case 5: Arg->Cap[1] = 3; break;
                case 4: case 0x10: case 0x11: Arg->Cap[1] = 0; break;
                default: return -22;
            }
            return 0;
        case DRM_WRITE(0x0d, ULONGLONG[2]):
            if ((Arg->Cap[0] != 1 && Arg->Cap[0] != 2 && Arg->Cap[0] != 4) || Arg->Cap[1] > 1)
                return -22;
            if (Arg->Cap[1])
                Client(File)->Clients |= Arg->Cap[0];
            else
                Client(File)->Clients &= ~Arg->Cap[0];
            return 0;
        case DRM_IO(0x1e):
            return Acquire(File, FALSE);
        case DRM_IO(0x1f):
            return Drop(File, FALSE);
        case DRM_RDWR(0x2d, DRM_PRIME):
        case DRM_RDWR(0x2e, DRM_PRIME):
            return Prime(File, &Arg->Prime, Code == DRM_RDWR(0x2e, DRM_PRIME));
        case DRM_RDWR(0x3a, DRM_VBLANK):
            return WaitVblank(File, &Arg->Vblank);
        case DRM_RDWR(0xa0, DRM_RESOURCES):
            return Resources(File, &Arg->Resources);
        case DRM_RDWR(0xa1, DRM_CRTC):
            if (Arg->Crtc.Id != CRTC)
                return -2;
            Arg->Crtc.Fb = LxDrm->Active;
            Arg->Crtc.X = LxDrm->X;
            Arg->Crtc.Y = LxDrm->Y;
            Arg->Crtc.Gamma = 0;
            Arg->Crtc.Valid = LxDrm->ModeValid;
            ModeInfo(&LxDrm->Display.Mode, &Arg->Crtc.Mode);
            return 0;
        case DRM_RDWR(0xa2, DRM_CRTC):
            return SetCrtc(File, &Arg->Crtc);
        case DRM_RDWR(0xa6, DRM_ENCODER):
            if (Arg->Encoder.Id != ENCODER)
                return -2;
            Arg->Encoder.Type = LxDrmConnector() == 7 ? 3 : LxDrmConnector() == 1 ? 1 : 2;
            Arg->Encoder.Crtc = LxDrm->ModeValid ? CRTC : 0;
            Arg->Encoder.Possible = 1;
            Arg->Encoder.Clones = 0;
            return 0;
        case DRM_RDWR(0xa7, DRM_CONNECTOR):
            return Connector(&Arg->Connector);
        case DRM_RDWR(0xaa, DRM_PROPERTY):
            return Property(&Arg->Property);
        case DRM_RDWR(0xab, ULONGLONG[2]):
            Arg->Set.Type = DRM_CONNECTOR_TYPE;
            return SetProperty(File, &Arg->Set);
        case DRM_RDWR(0xad, DRM_FB):
        case DRM_RDWR(0xae, DRM_FB):
            return LegacyFb(File, &Arg->Fb, Code == DRM_RDWR(0xae, DRM_FB));
        case DRM_RDWR(0xaf, ULONG):
        case DRM_RDWR(0xb4, ULONG):
        case DRM_WRITE(9, ULONGLONG):
            Object = Find(File, Arg->Id, Code == DRM_RDWR(0xaf, ULONG));
            if (!Object)
                return -2;
            if (Object->Fb.Id && Object->Fb.Id == LxDrm->Active)
            {
                if (File->Handle && !LxDrm->Dpms)
                    BlankDisplay(File->Handle, &LxDrm->Display.Mode);
                LxDrm->ModeValid = FALSE;
                LxDrm->Active = 0;
            }
            RemoveObject(File, Object);
            return 0;
        case DRM_RDWR(0xb0, DRM_FLIP):
            return Flip(File, &Arg->Flip);
        case DRM_RDWR(0xb1, DRM_DIRTY):
            if (!Find(File, Arg->Dirty.Fb, TRUE))
                return -2;
            if (Arg->Dirty.Count > 256 || Arg->Dirty.Flags & ~3)
                return -22;
            if (Arg->Dirty.Count && !LxAccessible(USER(Arg->Dirty.Clips), Arg->Dirty.Count * 8, FALSE))
                return -14;
            if (Arg->Dirty.Fb != LxDrm->Active || LxDrm->Dpms)
                return 0;
            return Present(File, Arg->Dirty.Fb, LxDrm->X, LxDrm->Y, &LxDrm->Display.Mode, FALSE);
        case DRM_RDWR(0xb2, DRM_DUMB):
            return CreateDumb(File, &Arg->Dumb);
        case DRM_RDWR(0xb3, DRM_MAP):
            Object = Find(File, Arg->Map.Handle, FALSE);
            if (!Object)
                return -2;
            Arg->Map.Offset = Object->Offset;
            return 0;
        case DRM_RDWR(0xb5, DRM_PLANES):
            return Ids(Arg->Planes.Ids, &Arg->Planes.Count, &Plane, !!(Client(File)->Clients & 2));
        case DRM_RDWR(0xb6, DRM_PLANE):
            return PlaneInfo(&Arg->Plane);
        case DRM_RDWR(0xb8, DRM_FB2):
            return AddFb(File, &Arg->Fb2);
        case DRM_RDWR(0xb9, DRM_PROPERTIES):
            return ObjectProperties(Arg->Props.Object, Arg->Props.Type, Arg->Props.Props,
                                    Arg->Props.Values, &Arg->Props.Count);
        case DRM_RDWR(0xba, DRM_SET_PROPERTY):
            return SetProperty(File, &Arg->Set);
        case DRM_RDWR(0xce, DRM_FB2):
            return GetFb(File, &Arg->Fb2);
        default:
            return -25;
    }
}

LONG
LxDrmControl(LX_FILE *File, ULONG Code, PVOID Data)
{
    DRM_ARGUMENT Arg = {0};
    ULONG Size = (Code >> 16) & 0x3fff;
    LONG Result;
    if ((Code & 0xff00) != DRM_IO(0) || Size > sizeof(Arg))
        return -25;
    if ((Code & 0x40000000) && !FileCopyIn(&Arg, Data, Size))
        return -14;
    if ((Code & 0x80000000) && !LxAccessible(Data, Size, TRUE))
        return -14;
    LxIpcLock();
    Result = Dispatch(File, Code, &Arg);
    LxIpcUnlock();
    if (!Result && (Code & 0x80000000))
        Result = FileCopyOut(Data, &Arg, Size);
    return Result;
}
