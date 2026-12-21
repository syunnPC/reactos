/*
 * PROJECT:     ReactOS Intel Gen6 display miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Sandy Bridge display modes, GGTT and pipe transactions
 */

#include "intelg6.h"

#define TX_PLL (1 << 14)
#define RX_PLL (1 << 13)
#define RX_PCD (1 << 4)
#define FDI_BIT_LOCK (1 << 8)
#define FDI_SYMBOL_LOCK (1 << 9)

static const ULONG RatioOffsets[] = {0x30, 0x34, 0x40, 0x44};
static const ULONG Backlight[] = {0x48250, 0x48254, 0xc8250, 0xc8254};

BOOLEAN
G6Wait(_In_ PG6_DEVICE Device, _In_ ULONG Register, _In_ ULONG Mask, _In_ ULONG Value, _In_ ULONG Timeout)
{
    ULONG Interval = Timeout >= 100000 ? 1000 : 10;
    ULONGLONG Deadline = KeQueryInterruptTime() + (ULONGLONG)Timeout * 10;

    do
    {
        if ((G6Read(Device, Register) & Mask) == Value)
            return TRUE;
        G6Delay(Interval);
        if (Timeout <= Interval)
            break;
        Timeout -= Interval;
    } while (KeQueryInterruptTime() < Deadline);
    return FALSE;
}

BOOLEAN
G6Frame(_In_ PG6_DEVICE Device)
{
    ULONG Register = G6_PIPE_FRAME + Device->Pipe * 4096;
    ULONG Start = G6Read(Device, Register), Try;
    ULONGLONG Deadline = KeQueryInterruptTime() + 1000000;

    for (Try = 0; Try < 100; ++Try)
    {
        G6Delay(1000);
        if (G6Read(Device, Register) != Start)
            return TRUE;
        if (KeQueryInterruptTime() >= Deadline)
            break;
    }
    return FALSE;
}

ULONG
G6Stride(_In_ ULONG Width)
{
    return (Width * 4 + 63) & ~63u;
}

ULONG
G6Pte(_In_ ULONGLONG Physical)
{
    /* Use address bits 35:32 in bits 7:4, uncached and present. */
    return (ULONG)(Physical & 0xfffff000) | (ULONG)((Physical >> 28) & 0x0f0) | 3;
}

static VOID
G6FlushGtt(_In_ PG6_DEVICE Device)
{
    G6Read(Device, G6_GGTT + ((Device->Address + Device->GttLength) >> 10) - 4);
    G6Write(Device, 0x101008, 1);
    G6Read(Device, 0x101008);
}

VOID
G6UnmapPages(_Inout_ PG6_DEVICE Device)
{
    ULONG Offset;

    if (!Device->PagesInstalled)
        return;
    for (Offset = 0; Offset < Device->GttLength; Offset += PAGE_SIZE)
        G6Write(Device, G6_GGTT + ((Device->Address + Offset) >> 10), Device->SavedPtes[Offset >> 12]);
    G6FlushGtt(Device);
    Device->PagesInstalled = FALSE;
}

typedef struct _G6_RANGE
{
    ULONG Start, End;
} G6_RANGE;

static VOID
G6PlaneRanges(_In_ PG6_DEVICE Device, _Out_writes_(4) G6_RANGE *Planes)
{
    ULONG Pipe, Base;
    ULONGLONG Bytes;

    for (Pipe = 0; Pipe < 2; ++Pipe)
    {
        /* Protect the firmware cursor even on the other pipe. Reserve
         * the largest supported cursor size for any active format. */
        Planes[2 + Pipe].Start = Planes[2 + Pipe].End = 0;
        if (G6Read(Device, G6_CUR_CTL(Pipe)) & 0x27)
        {
            Base = G6Read(Device, G6_CUR_BASE(Pipe)) & ~0xfffu;
            if (Base < Device->ApertureSize)
            {
                Planes[2 + Pipe].Start = Base;
                Planes[2 + Pipe].End = Base + 256 * 256 * 4;
            }
        }
        Base = Pipe * 4096;
        Planes[Pipe].Start = Planes[Pipe].End = 0;
        if (!(G6Read(Device, G6_PLANE + Base) & G6_ENABLE))
            continue;
        Planes[Pipe].Start = G6Read(Device, G6_SURFACE + Base) & ~0xfffu;
        Bytes = (ULONGLONG)G6Read(Device, G6_STRIDE + Base) *
                ((G6Read(Device, G6_SOURCE + Base) & 0xfff) + 1 +
                 (G6Read(Device, G6_TILEOFF + Base) >> 16)) + G6Read(Device, G6_LINOFF + Base);
        Bytes = (Bytes + PAGE_SIZE - 1) & ~((ULONGLONG)PAGE_SIZE - 1);
        Planes[Pipe].End = (ULONG)min(Device->ApertureSize, Planes[Pipe].Start + Bytes);
    }
}

static BOOLEAN
G6OverlapsPlane(_In_reads_(4) const G6_RANGE *Planes, _In_ ULONG Start, _In_ ULONG End)
{
    ULONG Index;

    for (Index = 0; Index < 4; ++Index)
        if (Start < Planes[Index].End && End > Planes[Index].Start)
            return TRUE;
    return FALSE;
}

static BOOLEAN
G6StolenPte(_In_ PG6_DEVICE Device, _In_ ULONG Entry)
{
    /* Firmware PTEs can use the full address extension in bits 11:4. */
    ULONGLONG Physical = (Entry & 0xfffff000) | ((ULONGLONG)(Entry & 0xff0) << 28);

    return Device->StolenBase && Physical >= Device->StolenBase &&
           Physical - Device->StolenBase < Device->StolenSize;
}

BOOLEAN
G6InstallPages(_Inout_ PG6_DEVICE Device, _In_ PPFN_NUMBER Pages)
{
    G6_RANGE Planes[4];
    ULONG Base = G6_GGTT + (Device->Address >> 10);
    ULONG Count = Device->GttLength / PAGE_SIZE, Index, Entry, Want;

    if (Device->PagesInstalled)
        return TRUE;

    /* Recheck the entire window before any writes. Firmware may change
     * both the scanout surfaces and the GGTT while we are asleep. */
    Device->PteWanted = Device->PteRead = 0;
    G6PlaneRanges(Device, Planes);
    if (!Count || Device->Address < max(0x100000u, Device->StolenSize) ||
        Device->Address + Device->GttLength > Device->ApertureSize - PAGE_SIZE ||
        G6OverlapsPlane(Planes, Device->Address, Device->Address + Device->GttLength))
        return FALSE;

    for (Index = 0; Index < Count; ++Index)
    {
        Entry = G6Read(Device, Base + Index * 4);
        if ((Device->GttPass == G6GttFree && (Entry & 1)) ||
            (Device->GttPass == G6GttScratch && Entry != Device->ScratchPte) ||
            (Device->GttPass == G6GttReclaim && G6StolenPte(Device, Entry)))
            return FALSE;
        Device->SavedPtes[Index] = Entry;
    }
    Device->PteFirst = Device->SavedPtes[0];
    Device->PteLast = Device->SavedPtes[Count - 1];
    for (Index = 0; Index < Count; ++Index)
        G6Write(Device, Base + Index * 4, G6Pte((ULONGLONG)Pages[Index] << 12));
    G6FlushGtt(Device);
    Device->PagesInstalled = TRUE;
    for (Index = 0; Index < Count; ++Index)
    {
        Want = G6Pte((ULONGLONG)Pages[Index] << 12);
        Entry = G6Read(Device, Base + Index * 4);
        if (Entry != Want)
        {
            Device->PteIndex = Index;
            Device->PteWanted = Want;
            Device->PteRead = Entry;
            G6UnmapPages(Device);
            return FALSE;
        }
    }
    return TRUE;
}

BOOLEAN
G6MapPages(_Inout_ PG6_DEVICE Device, _In_ PPFN_NUMBER Pages)
{
    G6_RANGE Planes[4];
    ULONG Floor = max(0x100000u, Device->StolenSize);
    ULONG Guard = Device->ApertureSize - PAGE_SIZE;
    ULONG Offset, Run, Entry, Scratch, Pipe;
    G6_GTT_PASS Pass;

    if (Floor >= Guard || !Device->Length || Device->Length > Guard - Floor)
        return FALSE;

    G6PlaneRanges(Device, Planes);
    Device->PteFirst = G6Read(Device, G6_GGTT + (Floor >> 10));
    Device->PteLast = Scratch = G6Read(Device, G6_GGTT + (Guard >> 10));
    for (Pipe = 0; Pipe < RTL_NUMBER_OF(Planes); ++Pipe)
        if (Planes[Pipe].End > Planes[Pipe].Start &&
            G6Read(Device, G6_GGTT + (Planes[Pipe].Start >> 10)) == Scratch)
            Scratch = 0;

    /* Prefer holes, then the firmware scratch mapping (even when the scratch
     * page resides in stolen RAM), then non-stolen entries, and finally any
     * unassigned aperture range outside stolen memory and both live planes. */
    for (Pass = G6GttFree; Pass <= G6GttReclaimAny; ++Pass)
    {
        if (Pass == G6GttScratch && !(Scratch & 1))
            continue;
        /* Only holes and scratch entries may back the optional cursor.
         * Keep the original scanout-only fallback on a crowded aperture. */
        if (Pass == G6GttReclaim)
            Device->GttLength = Device->Length;
        Device->GttPass = Pass;
        Run = 0;
        for (Offset = Guard; Offset > Floor; )
        {
            Offset -= PAGE_SIZE;
            Entry = G6Read(Device, G6_GGTT + (Offset >> 10));
            if (G6OverlapsPlane(Planes, Offset, Offset + PAGE_SIZE) ||
                (Pass == G6GttFree && (Entry & 1)) ||
                (Pass == G6GttScratch && Entry != Scratch) ||
                (Pass == G6GttReclaim && G6StolenPte(Device, Entry)))
            {
                Run = 0;
                continue;
            }
            Run += PAGE_SIZE;
            if (Run == Device->GttLength)
            {
                Device->Address = Offset;
                Device->ScratchPte = Scratch;
                return G6InstallPages(Device, Pages);
            }
        }
    }
    return FALSE;
}

static VOID
G6Save(_In_ PG6_DEVICE Device, _Out_ G6_STATE *State)
{
    ULONG Pipe = Device->Pipe * 4096, Fitter = Pipe / 2, Index;

    State->Vga = G6Read(Device, G6_VGA);
    State->Sequencer = (State->Vga & G6_ENABLE) ? 0 : G6ReadSequencer();
    State->Plane = G6Read(Device, G6_PLANE + Pipe);
    State->Stride = G6Read(Device, G6_STRIDE + Pipe);
    State->Offset = G6Read(Device, G6_LINOFF + Pipe);
    State->Tile = G6Read(Device, G6_TILEOFF + Pipe);
    State->Surface = G6Read(Device, G6_SURFACE + Pipe);
    State->Cursor = G6Read(Device, G6_CUR_CTL(Device->Pipe));
    State->CursorPos = G6Read(Device, G6_CUR_POS(Device->Pipe));
    State->CursorBase = G6Read(Device, G6_CUR_BASE(Device->Pipe));
    State->Source = G6Read(Device, G6_SOURCE + Pipe);
    State->Fitter = G6Read(Device, G6_PF_CTL + Fitter);
    State->Position = G6Read(Device, G6_PF_POS + Fitter);
    State->Size = G6Read(Device, G6_PF_SIZE + Fitter);
    State->Pipe = G6Read(Device, G6_PIPE_CONF + Pipe);
    State->Trans = G6Read(Device, G6_TRANS + Pipe);
    State->Tx = G6Read(Device, G6_TX + Pipe);
    State->Rx = G6Read(Device, G6_RX + Pipe);
    State->Tu = G6Read(Device, G6_RX_TU + Pipe);
    State->TransDp = G6Read(Device, G6_TRANS_DP + Pipe);
    State->Port = G6Read(Device, Device->Port);
    State->Select = G6Read(Device, G6_DPLL_SEL);
    State->Dpll = G6Read(Device, 0xc6014 + Device->Pll * 4);
    State->Fp0 = G6Read(Device, 0xc6040 + Device->Pll * 8);
    State->Fp1 = G6Read(Device, 0xc6044 + Device->Pll * 8);
    State->Watermark = G6Read(Device, 0x45100 + Device->Pipe * 4);
    State->Power = G6Read(Device, G6_PP_CONTROL);
    for (Index = 0; Index < 3; ++Index)
        State->LowPower[Index] = G6Read(Device, 0x45108 + Index * 4);
    for (Index = 0; Index < 4; ++Index)
    {
        State->Pwm[Index] = G6Read(Device, Backlight[Index]);
        State->FdiRatio[Index] = G6Read(Device, 0x60000 + Pipe + RatioOffsets[Index]);
        State->DpRatio[Index] = G6Read(Device, 0xe0000 + Pipe + RatioOffsets[Index]);
    }
    for (Index = 0; Index < 6; ++Index)
    {
        State->Cpu[Index] = G6Read(Device, 0x60000 + Pipe + Index * 4);
        State->Pch[Index] = G6Read(Device, 0xe0000 + Pipe + Index * 4);
    }
}

static BOOLEAN
G6DetailedTiming(_In_reads_(18) const UCHAR *Data, _Out_ G6_TIMING *Timing)
{
    ULONG Width = Data[2] | ((Data[4] & 0xf0) << 4);
    ULONG Height = Data[5] | ((Data[7] & 0xf0) << 4);
    ULONG HTotal = Width + Data[3] + ((Data[4] & 15) << 8);
    ULONG VTotal = Height + Data[6] + ((Data[7] & 15) << 8);
    ULONG HSync = Width + Data[8] + ((Data[11] & 0xc0) << 2);
    ULONG VSync = Height + (Data[10] >> 4) + ((Data[11] & 12) << 2);
    ULONG HEnd = HSync + Data[9] + ((Data[11] & 0x30) << 4);
    ULONG VEnd = VSync + (Data[10] & 15) + ((Data[11] & 3) << 4);

    Timing->Clock = (Data[0] | (Data[1] << 8)) * 10;
    if (Timing->Clock < 20000 || Timing->Clock > 350000 || (Data[17] & 0x80) ||
        Width < 320 || Height < 200 || HSync <= Width || VSync <= Height ||
        HEnd <= HSync || VEnd <= VSync || HEnd > HTotal || VEnd > VTotal)
        return FALSE;
    Timing->Reg[0] = Timing->Reg[1] = ((HTotal - 1) << 16) | (Width - 1);
    Timing->Reg[2] = ((HEnd - 1) << 16) | (HSync - 1);
    Timing->Reg[3] = Timing->Reg[4] = ((VTotal - 1) << 16) | (Height - 1);
    Timing->Reg[5] = ((VEnd - 1) << 16) | (VSync - 1);
    Timing->Sync = (Data[17] & 6) << 2;
    return TRUE;
}

static ULONG
G6Refresh(_In_ const G6_TIMING *Timing)
{
    ULONG Pixels = ((Timing->Reg[0] >> 16) + 1) * ((Timing->Reg[3] >> 16) + 1);

    return Pixels ? (Timing->Clock * 1000 + Pixels / 2) / Pixels : 0;
}

static BOOLEAN
G6Prepare(_In_ PG6_DEVICE Device, _In_ ULONG Index, _Out_ G6_STATE *State);

static VOID
G6AddMode(_Inout_ PG6_DEVICE Device, _In_ ULONG Width, _In_ ULONG Height, _In_ const G6_TIMING *Timing)
{
    G6_MODE *Mode;
    G6_STATE Candidate;
    ULONG Index, Refresh = G6Refresh(Timing);

    if (Width < 320 || Height < 200 || Width > 4096 || Height > 4096 || Refresh < 20 || Refresh > 240 ||
        Device->Count >= G6_MAX_MODES)
        return;
    if (Device->Count && (Width > Device->Modes[0].Info.Width || Height > Device->Modes[0].Info.Height))
        return;
    for (Index = 0; Index < Device->Count; Index++)
    {
        Mode = &Device->Modes[Index];
        if (Mode->Info.Width == Width && Mode->Info.Height == Height && Mode->Info.RefreshRate == Refresh)
            return;
    }
    Mode = &Device->Modes[Device->Count];
    Mode->Info.ModeIndex = Device->Count++;
    Mode->Info.Width = Width;
    Mode->Info.Height = Height;
    Mode->Info.BitsPerPixel = 32;
    Mode->Info.RefreshRate = Refresh;
    Mode->Info.Flags = Index ? 0 : BOOT_MODE_NATIVE;
    if (Width != (Timing->Reg[0] & 0xffff) + 1 || Height != (Timing->Reg[3] & 0xffff) + 1)
        Mode->Info.Flags |= BOOT_MODE_SCALED;
    Mode->Timing = *Timing;
    if (!G6Prepare(Device, Index, &Candidate))
        --Device->Count;
}

/* Established 60 Hz timings in EDID bytes 35 and 36. Do not change
 * the cable timing for modes the monitor has not advertised. */
static VOID
G6EstablishedModes(_Inout_ PG6_DEVICE Device, _In_ const G6_TIMING *Wire)
{
    static const struct
    {
        UCHAR Byte, Mask;
        USHORT Width, Height, HStart, HEnd, HTotal, VStart, VEnd, VTotal;
        ULONG Clock, Sync;
    } Timings[] = {
        {35, 0x20, 640, 480, 656, 752, 800, 490, 492, 525, 25175, 0},
        {35, 0x01, 800, 600, 840, 968, 1056, 601, 605, 628, 40000, 0x18},
        {36, 0x08, 1024, 768, 1048, 1184, 1344, 771, 777, 806, 65000, 0}};
    G6_TIMING Timing;
    ULONG Index;

    for (Index = 0; Index < RTL_NUMBER_OF(Timings); ++Index)
    {
        if (!(Device->Edid[Timings[Index].Byte] & Timings[Index].Mask))
            continue;
        Timing.Clock = Timings[Index].Clock;
        Timing.Sync = Timings[Index].Sync;
        Timing.Reg[0] = Timing.Reg[1] = ((Timings[Index].HTotal - 1) << 16) | (Timings[Index].Width - 1);
        Timing.Reg[2] = ((Timings[Index].HEnd - 1) << 16) | (Timings[Index].HStart - 1);
        Timing.Reg[3] = Timing.Reg[4] = ((Timings[Index].VTotal - 1) << 16) | (Timings[Index].Height - 1);
        Timing.Reg[5] = ((Timings[Index].VEnd - 1) << 16) | (Timings[Index].VStart - 1);
        G6AddMode(Device, Timings[Index].Width, Timings[Index].Height,
                  Device->Connector == BOOT_CONNECTOR_LVDS || Device->SharedPll ? Wire : &Timing);
    }
}

BOOLEAN
G6BuildModes(_Inout_ PG6_DEVICE Device)
{
    static const USHORT Sizes[][2] = {
        {640, 480}, {800, 600}, {1024, 768}, {1280, 720}, {1280, 768}, {1280, 800},
        {1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050}, {1920, 1080}, {1920, 1200}};
    G6_STATE *Boot = &Device->Boot;
    G6_TIMING Wire, Detailed, Firmware;
    ULONG Width, Height, Index, Other, Select, N, M;

    Device->Count = 0;
    Device->Current = G6_BOOT;
    Select = G6Read(Device, G6_DPLL_SEL);
    Other = Select >> ((1 - Device->Pipe) * 4);
    Device->Pll = (Select >> (Device->Pipe * 4)) & 1;
    Device->SharedPll = (Other & 8) && ((Other & 1) == Device->Pll);
    Device->Reference = G6Read(Device, 0xc6200);
    for (Index = 0; Index < 3; ++Index)
        Device->PanelDelays[Index] = G6Read(Device, 0xc7208 + Index * 4);
    G6Save(Device, Boot);
    /* An already lit panel can have a clear target or asset-ready bit.
     * Only the power state and sequence progress describe the live panel. */
    Device->Stage = L"panel";
    if (Device->Connector == BOOT_CONNECTOR_LVDS &&
        !G6Wait(Device, G6_PP_STATUS, 0xb0000000, G6_ENABLE, 2000000))
        return FALSE;
    Device->Stage = L"pipe";
    if (!(Boot->Vga & G6_ENABLE) && ((Boot->Vga >> 29) & 1) != Device->Pipe)
        return FALSE;
    if (!(Boot->Dpll & G6_ENABLE) || !(Boot->Tx & Boot->Rx & G6_ENABLE) ||
        (Boot->Pipe & (7 << 21)) || !G6Frame(Device))
        return FALSE;

    Device->Stage = L"timings";
    RtlCopyMemory(Wire.Reg, Boot->Cpu, sizeof(Wire.Reg));
    Width = (Wire.Reg[0] & 0xffff) + 1;
    Height = (Wire.Reg[3] & 0xffff) + 1;
    if (Width > (Wire.Reg[0] >> 16) || Height > (Wire.Reg[3] >> 16) ||
        Wire.Reg[0] != Boot->Pch[0] || Wire.Reg[3] != Boot->Pch[3])
        return FALSE;
    M = Boot->FdiRatio[2] & 0xffffff;
    N = Boot->FdiRatio[3] & 0xffffff;
    Wire.Clock = N ? (ULONG)(((ULONGLONG)270000 * M + N / 2) / N) : 0;
    Device->FirmwareClock = Wire.Clock;
    Wire.Sync = (Device->Connector == BOOT_CONNECTOR_VGA ? Boot->Port : Boot->TransDp) & 0x18;
    Firmware = Wire;
    if (Device->HasEdid && G6DetailedTiming(Device->Edid + 54, &Detailed))
    {
        if (Device->Connector == BOOT_CONNECTOR_LVDS)
        {
            if (Detailed.Reg[0] == Wire.Reg[0] && Detailed.Reg[3] == Wire.Reg[3])
                Wire.Clock = Detailed.Clock;
        }
        else if (!Device->SharedPll && Detailed.Clock <= 270000)
            Wire = Detailed;
    }
    Device->Stage = L"modes";
    G6AddMode(Device, (Wire.Reg[0] & 0xffff) + 1, (Wire.Reg[3] & 0xffff) + 1, &Wire);
    if (!Device->Count)
    {
        Wire = Firmware;
        G6AddMode(Device, Width, Height, &Wire);
        if (!Device->Count)
            return FALSE;
    }
    if (Device->HasEdid)
    {
        G6EstablishedModes(Device, &Wire);
        for (Index = 54; Index <= 108; Index += 18)
        {
            if (!G6DetailedTiming(Device->Edid + Index, &Detailed))
                continue;
            G6AddMode(Device, (Detailed.Reg[0] & 0xffff) + 1, (Detailed.Reg[3] & 0xffff) + 1,
                      Device->Connector == BOOT_CONNECTOR_LVDS || Device->SharedPll ? &Wire : &Detailed);
        }
        for (Index = 38; Index < 54; Index += 2)
        {
            static const ULONG Numerator[] = {10, 3, 4, 9};
            static const ULONG Denominator[] = {16, 4, 5, 16};
            ULONG Aspect = Device->Edid[Index + 1] >> 6;

            if (Device->Edid[Index] <= 1)
                continue;
            Width = (Device->Edid[Index] + 31) * 8;
            Height = !Aspect && Device->Edid[19] < 3 ? Width : Width * Numerator[Aspect] / Denominator[Aspect];
            G6AddMode(Device, Width, Height, &Wire);
        }
    }
    for (Index = 0; Index < RTL_NUMBER_OF(Sizes); Index++)
        G6AddMode(Device, Sizes[Index][0], Sizes[Index][1], &Wire);
    Device->Length = ROUND_TO_PAGES(G6Stride(Device->Modes[0].Info.Width) * Device->Modes[0].Info.Height);
    return TRUE;
}

static VOID
G6Fit(_In_ ULONG Width, _In_ ULONG Height, _In_ ULONG X, _In_ ULONG Y, _Out_ PULONG Position, _Out_ PULONG Size)
{
    ULONG FitWidth = Width, FitHeight = Height;

    if (Width * Y > Height * X)
        FitWidth = Height * X / Y;
    else
        FitHeight = Width * Y / X;
    *Position = (((Width - FitWidth) / 2) << 16) | ((Height - FitHeight) / 2);
    *Size = (FitWidth << 16) | FitHeight;
}

/* PCH DPLL divisors use biased M1/M2/N fields and a one-hot P1. */
static BOOLEAN
G6Clock(_Inout_ G6_STATE *State, _In_ ULONG Clock)
{
    ULONG P1, P2 = Clock > 225000 ? 5 : 10;
    ULONG M1, M2, M, N, Vco, Actual, Error, Best = MAXULONG;

    for (N = 3; N <= 8; ++N)
    for (M1 = 12; M1 <= 22; ++M1)
    for (M2 = 5; M2 <= 9; ++M2)
    {
        M = 5 * (M1 + 2) + M2 + 2;
        Vco = 120000 * M / (N + 2);
        if (M < 79 || M > 127 || Vco < 1760000 || Vco > 3510000)
            continue;
        for (P1 = 1; P1 <= 8; ++P1)
        {
            Actual = Vco / (P1 * P2);
            Error = Actual > Clock ? Actual - Clock : Clock - Actual;
            if (Error >= Best)
                continue;
            Best = Error;
            State->Fp0 = State->Fp1 = (N << 16) | (M1 << 8) | M2 | (M < 21 * (N + 2) ? 3 << 22 : 0);
            State->Dpll = G6_ENABLE | (1 << 26) | (P2 == 5 ? 1 << 24 : 0) | (0x10001u << (P1 - 1));
        }
    }
    return Best <= Clock / 200;
}

static VOID
G6Ratio(_Out_writes_(4) ULONG *Ratio, _In_ ULONG Clock, _In_ ULONG Link, _In_ ULONG Lanes, _In_ ULONG Bpp)
{
    Ratio[0] = (63u << 25) | (ULONG)(((ULONGLONG)Clock * Bpp << 23) / (Link * Lanes * 8));
    Ratio[1] = 1 << 23;
    Ratio[2] = (ULONG)(((ULONGLONG)Clock << 20) / Link);
    Ratio[3] = 1 << 20;
}

static BOOLEAN
G6Prepare(_In_ PG6_DEVICE Device, _In_ ULONG Index, _Out_ G6_STATE *State)
{
    G6_MODE *Mode = &Device->Modes[Index];
    ULONG X = Mode->Info.Width, Y = Mode->Info.Height;
    ULONG Width = (Mode->Timing.Reg[0] & 0xffff) + 1, Height = (Mode->Timing.Reg[3] & 0xffff) + 1;
    ULONG Clock = Mode->Timing.Clock, Lanes, Link, Bpp;
    static const UCHAR Depth[] = {24, 30, 18, 36};

    *State = Device->Boot;
    State->Vga |= G6_ENABLE;
    State->Plane = G6_ENABLE | (6 << 26);
    State->Cursor = State->CursorBase = State->CursorPos = 0;
    State->Surface = Device->Address;
    State->Offset = State->Tile = 0;
    State->Stride = G6Stride(X);
    State->Source = ((X - 1) << 16) | (Y - 1);
    State->Fitter = State->Size = State->Position = 0;
    if (Width != X || Height != Y)
    {
        State->Fitter = G6_ENABLE | (1 << 23);
        G6Fit(Width, Height, X, Y, &State->Position, &State->Size);
    }
    State->Watermark = 0x381818;
    State->LowPower[0] = State->LowPower[1] = State->LowPower[2] = 0;
    if (Device->Connector == BOOT_CONNECTOR_LVDS || Device->SharedPll ||
        (Clock == Device->FirmwareClock &&
         RtlCompareMemory(State->Cpu, Mode->Timing.Reg, sizeof(State->Cpu)) == sizeof(State->Cpu)))
        return TRUE;

    Bpp = Depth[(State->Pipe >> 5) & 3];
    Lanes = (Clock * Bpp * 21 + 43200000 - 1) / 43200000;
    if (!Lanes || Lanes > 4)
        return FALSE;
    State->Tx = (State->Tx & ~(7 << 19)) | ((Lanes - 1) << 19);
    State->Rx = (State->Rx & ~(7 << 19)) | ((Lanes - 1) << 19);
    State->Tu = 63u << 25;
    G6Ratio(State->FdiRatio, Clock, 270000, Lanes, Bpp);
    RtlCopyMemory(State->Cpu, Mode->Timing.Reg, sizeof(State->Cpu));
    RtlCopyMemory(State->Pch, State->Cpu, sizeof(State->Pch));

    if (Device->Connector == BOOT_CONNECTOR_VGA)
    {
        State->Port = (State->Port & ~0x8c18u) | Mode->Timing.Sync;
        return G6Clock(State, Clock);
    }

    /* DP keeps its negotiated link clock. Only the stream M/N changes. */
    Link = Device->DpConfig[0] * 27000;
    Lanes = Device->DpConfig[1] & 31;
    if (!Link || Clock * Bpp > Link * Lanes * 8)
        return FALSE;
    G6Ratio(State->DpRatio, Clock, Link, Lanes, Bpp);
    State->TransDp = (State->TransDp & ~0x18u) | Mode->Timing.Sync;
    return TRUE;
}

static VOID
G6Fitter(_In_ PG6_DEVICE Device, _In_ const G6_STATE *State)
{
    ULONG Offset = Device->Pipe * 2048;

    G6Write(Device, G6_SOURCE + Offset * 2, State->Source);
    G6Write(Device, G6_PF_CTL + Offset, State->Fitter);
    G6Write(Device, G6_PF_POS + Offset, State->Position);
    /* WIN_SZ arms both window registers and the scaler control. */
    G6Write(Device, G6_PF_SIZE + Offset, State->Size);
}

static VOID
G6Plane(_In_ PG6_DEVICE Device, _In_ const G6_STATE *State)
{
    ULONG Offset = Device->Pipe * 4096;

    G6Write(Device, G6_PLANE + Offset, State->Plane);
    G6Write(Device, G6_STRIDE + Offset, State->Stride);
    G6Write(Device, G6_LINOFF + Offset, State->Offset);
    G6Write(Device, G6_TILEOFF + Offset, State->Tile);
    G6Write(Device, G6_SURFACE + Offset, State->Surface);
    G6Read(Device, G6_SURFACE + Offset);
    G6Write(Device, G6_CUR_CTL(Device->Pipe), State->Cursor);
    G6Write(Device, G6_CUR_POS(Device->Pipe), State->CursorPos);
    G6Write(Device, G6_CUR_BASE(Device->Pipe), State->CursorBase);
    if (!(State->Vga & G6_ENABLE))
    {
        G6Write(Device, G6_VGA, State->Vga);
        G6Read(Device, G6_VGA);
        G6WriteSequencer(State->Sequencer);
    }
}

static BOOLEAN
G6Disable(_In_ PG6_DEVICE Device, _In_ BOOLEAN Recovering)
{
    ULONG Pipe = Device->Pipe * 4096, Value, Index;
    ULONG Dpll = 0xc6014 + Device->Pll * 4;

    if (Device->Connector == BOOT_CONNECTOR_LVDS)
    {
        Value = G6_PP_UNLOCK | (G6Read(Device, G6_PP_CONTROL) & 0xffff);
        /* Power-down-on-reset must be disarmed during either sequence. */
        if (Value & 2)
            G6Write(Device, G6_PP_CONTROL, Value & ~2u);
        G6Write(Device, G6_PP_CONTROL, Value & ~7u);
        /* The hardware sequencer applies both programmed T6 and T3. */
        if (!G6Wait(Device, G6_PP_STATUS, 0xb0000000, 0, 2000000))
            return FALSE;
        if (Value & 2)
            G6Write(Device, G6_PP_CONTROL, Value & ~5u);
    }
    for (Index = 3; Index; --Index)
        G6Write(Device, 0x45104 + Index * 4, 0);
    Value = G6Read(Device, G6_VGA);
    if (!(Value & G6_ENABLE))
    {
        G6WriteSequencer(G6ReadSequencer() | 0x20);
        G6Delay(300);
        G6Write(Device, G6_VGA, Value | G6_ENABLE);
        G6Read(Device, G6_VGA);
    }
    G6Write(Device, G6_CUR_CTL(Device->Pipe), 0);
    G6Write(Device, G6_CUR_BASE(Device->Pipe), 0);
    G6Write(Device, G6_PLANE + Pipe, G6Read(Device, G6_PLANE + Pipe) & ~G6_ENABLE);
    G6Write(Device, G6_SURFACE + Pipe, G6Read(Device, G6_SURFACE + Pipe));
    Value = G6Read(Device, G6_PIPE_CONF + Pipe);
    if ((Value & G6_RUNNING) && !G6Frame(Device) && !Recovering)
        return FALSE;
    G6Write(Device, G6_PIPE_CONF + Pipe, Value & ~G6_ENABLE);
    if (!G6Wait(Device, G6_PIPE_CONF + Pipe, G6_RUNNING, 0, 100000))
        return FALSE;

    if (Device->Connector >= BOOT_CONNECTOR_DP_B)
        G6Write(Device, Device->Port, G6Read(Device, Device->Port) & ~G6_ENABLE);
    G6Write(Device, G6_PF_CTL + Pipe / 2, 0);
    G6Write(Device, G6_PF_SIZE + Pipe / 2, 0);
    G6Write(Device, G6_TX + Pipe, G6Read(Device, G6_TX + Pipe) & ~G6_ENABLE);
    G6Write(Device, G6_RX + Pipe, G6Read(Device, G6_RX + Pipe) & ~G6_ENABLE);
    G6Delay(100);
    if (Device->Connector < BOOT_CONNECTOR_DP_B)
        G6Write(Device, Device->Port, G6Read(Device, Device->Port) & ~G6_ENABLE);
    G6Write(Device, G6_TRANS + Pipe, G6Read(Device, G6_TRANS + Pipe) & ~G6_ENABLE);
    if (!G6Wait(Device, G6_TRANS + Pipe, G6_RUNNING, 0, 100000))
        return FALSE;
    if (Device->Connector >= BOOT_CONNECTOR_DP_B)
        G6Write(Device, G6_TRANS_DP + Pipe, (G6Read(Device, G6_TRANS_DP + Pipe) & ~G6_ENABLE) | (3u << 29));
    G6Write(Device, G6_DPLL_SEL, G6Read(Device, G6_DPLL_SEL) & ~(8u << (4 * Device->Pipe)));
    if (!Device->SharedPll)
    {
        G6Write(Device, Dpll, G6Read(Device, Dpll) & ~G6_ENABLE);
        G6Read(Device, Dpll);
        G6Delay(200);
    }
    if (!(G6Read(Device, G6_TRANS + (4096 - Pipe)) & G6_RUNNING))
    {
        Value = G6Read(Device, G6_RX + Pipe) & ~RX_PCD;
        G6Write(Device, G6_RX + Pipe, Value);
        G6Write(Device, G6_TX + Pipe, G6Read(Device, G6_TX + Pipe) & ~TX_PLL);
        G6Write(Device, G6_RX + Pipe, Value & ~RX_PLL);
        G6Delay(100);
    }
    return TRUE;
}

static BOOLEAN
G6TrainFdi(_In_ PG6_DEVICE Device, _In_ const G6_STATE *State)
{
    static const UCHAR Drive[] = {0, 0x3a, 0x39, 0x38};
    ULONG Pipe = Device->Pipe * 4096;
    ULONG Tx = State->Tx & ~((3u << 28) | (63u << 22) | (1 << 10));
    ULONG Rx = State->Rx & ~(7u << 8);
    ULONG Mask = G6Read(Device, G6_RX_IMR + Pipe), Try, Swing, Lock;
    ULONG Misc = G6Read(Device, 0xf0010 + Pipe);
    BOOLEAN Success = FALSE;

    G6Write(Device, G6_RX_IMR + Pipe, Mask & ~(FDI_BIT_LOCK | FDI_SYMBOL_LOCK));
    G6Write(Device, G6_RX_TU + Pipe, State->Tu);
    for (Try = 0; Try <= RTL_NUMBER_OF(Drive); ++Try)
    {
        G6Write(Device, G6_RX_IIR + Pipe, FDI_BIT_LOCK | FDI_SYMBOL_LOCK);
        if (Try == RTL_NUMBER_OF(Drive))
        {
            /* CPT auto training uses a 48-clock pattern transition. */
            G6Write(Device, 0xf0010 + Pipe, (Misc & ~(3 << 20)) | (2 << 20));
            G6Write(Device, G6_TX + Pipe, Tx | (1 << 10));
            G6Write(Device, G6_RX + Pipe, Rx | (1 << 10));
            Lock = FDI_BIT_LOCK | FDI_SYMBOL_LOCK;
            Success = G6Wait(Device, G6_RX_IIR + Pipe, Lock, Lock, 2000);
            break;
        }
        Swing = (ULONG)Drive[Try] << 22;
        G6Write(Device, G6_TX + Pipe, Tx | Swing);
        G6Write(Device, G6_RX + Pipe, Rx);
        G6Delay(150);
        if (G6Wait(Device, G6_RX_IIR + Pipe, FDI_BIT_LOCK, FDI_BIT_LOCK, 500))
        {
            G6Write(Device, G6_RX_IIR + Pipe, FDI_BIT_LOCK);
            G6Write(Device, G6_TX + Pipe, Tx | Swing | (1 << 28));
            G6Write(Device, G6_RX + Pipe, Rx | (1 << 8));
            G6Delay(150);
            if (G6Wait(Device, G6_RX_IIR + Pipe, FDI_SYMBOL_LOCK, FDI_SYMBOL_LOCK, 500))
            {
                G6Write(Device, G6_TX + Pipe, Tx | Swing | (3 << 28));
                G6Write(Device, G6_RX + Pipe, Rx | (3 << 8));
                Success = TRUE;
                break;
            }
        }
        G6Write(Device, G6_TX + Pipe, Tx & ~G6_ENABLE);
        G6Write(Device, G6_RX + Pipe, Rx & ~G6_ENABLE);
        G6Delay(100);
    }
    G6Delay(100);
    G6Write(Device, G6_RX_IIR + Pipe, FDI_BIT_LOCK | FDI_SYMBOL_LOCK);
    G6Write(Device, G6_RX_IMR + Pipe, Mask);
    G6Write(Device, 0xf0010 + Pipe, Misc);
    return Success;
}

static BOOLEAN
G6Enable(_In_ PG6_DEVICE Device, _In_ const G6_STATE *State)
{
    ULONG Pipe = Device->Pipe * 4096, Index;
    ULONG Dpll = 0xc6014 + Device->Pll * 4;
    ULONG Rx = (State->Rx & ~(G6_ENABLE | RX_PCD)) | RX_PLL;

    G6Write(Device, G6_RX + Pipe, Rx);
    G6Read(Device, G6_RX + Pipe);
    G6Delay(220);
    G6Write(Device, G6_RX + Pipe, Rx | RX_PCD);
    G6Write(Device, G6_TX + Pipe, (State->Tx & ~G6_ENABLE) | TX_PLL);
    G6Read(Device, G6_TX + Pipe);
    G6Delay(100);

    G6Write(Device, 0x45100 + Device->Pipe * 4, State->Watermark);
    for (Index = 0; Index < 6; ++Index)
        G6Write(Device, 0x60000 + Pipe + Index * 4, State->Cpu[Index]);
    for (Index = 0; Index < 4; ++Index)
        G6Write(Device, 0x60000 + Pipe + RatioOffsets[Index], State->FdiRatio[Index]);
    G6Fitter(Device, State);
    G6Write(Device, G6_PIPE_CONF + Pipe, State->Pipe);
    if (!G6Wait(Device, G6_PIPE_CONF + Pipe, G6_RUNNING, G6_RUNNING, 100000))
        return FALSE;
    G6Plane(Device, State);
    if (!G6TrainFdi(Device, State))
        return FALSE;

    /* LVDS pair configuration must precede the VCO enable. The original
     * reference clock, SSC configuration and panel timers remain running. */
    if (Device->Connector == BOOT_CONNECTOR_LVDS)
        G6Write(Device, Device->Port, State->Port);
    if (!Device->SharedPll)
    {
        G6Write(Device, 0xc6040 + Device->Pll * 8, State->Fp0);
        G6Write(Device, 0xc6044 + Device->Pll * 8, State->Fp1);
        G6Write(Device, Dpll, State->Dpll & ~G6_ENABLE);
        G6Read(Device, Dpll);
        G6Delay(150);
        G6Write(Device, Dpll, State->Dpll);
        G6Read(Device, Dpll);
        G6Delay(200);
    }
    G6Write(Device, G6_DPLL_SEL, State->Select);
    for (Index = 0; Index < 6; ++Index)
        G6Write(Device, 0xe0000 + Pipe + Index * 4, State->Pch[Index]);
    if (Device->Connector >= BOOT_CONNECTOR_DP_B)
    {
        for (Index = 0; Index < 4; ++Index)
            G6Write(Device, 0xe0000 + Pipe + RatioOffsets[Index], State->DpRatio[Index]);
        G6Write(Device, G6_TRANS_DP + Pipe, State->TransDp);
    }
    G6Write(Device, G6_TRANS + Pipe, State->Trans);
    if (!G6Wait(Device, G6_TRANS + Pipe, G6_RUNNING, G6_RUNNING, 100000))
        return FALSE;
    if (Device->Connector == BOOT_CONNECTOR_LVDS)
    {
        ULONG Power = G6_PP_UNLOCK | (State->Power & 0xffff) | 1;

        if (!G6Wait(Device, G6_PP_STATUS, 0x38000000, 0, 5000000))
            return FALSE;
        if (Power & 2)
            G6Write(Device, G6_PP_CONTROL, Power & ~7u);
        G6Write(Device, G6_PP_CONTROL, Power & ~6u);
        if (!G6Wait(Device, G6_PP_STATUS, 0xb0000000, G6_ENABLE, 2000000))
            return FALSE;
        for (Index = 0; Index < 4; ++Index)
            if (G6Read(Device, Backlight[Index]) != State->Pwm[Index])
                G6Write(Device, Backlight[Index], State->Pwm[Index]);
        G6Write(Device, G6_PP_CONTROL, Power);
    }
    else if (Device->Connector == BOOT_CONNECTOR_VGA)
        G6Write(Device, Device->Port, State->Port);
    else if (!G6TrainDp(Device, State->Port))
        return FALSE;

    for (Index = 0; Index < 3; ++Index)
        G6Write(Device, 0x45108 + Index * 4, State->LowPower[Index]);
    return G6Frame(Device);
}

/* Preserve the firmware link when only the source changes. Arm an
 * identity fitter for one frame before resizing an unfitted source. */
static BOOLEAN
G6UpdatePlane(_In_ PG6_DEVICE Device, _In_ const G6_STATE *From, _In_ const G6_STATE *To)
{
    ULONG Pipe = Device->Pipe * 4096, Index;

    for (Index = 3; Index; --Index)
        G6Write(Device, 0x45104 + Index * 4, 0);
    if (!(From->Vga & G6_ENABLE) && (To->Vga & G6_ENABLE))
    {
        G6WriteSequencer(From->Sequencer | 0x20);
        G6Delay(300);
        G6Write(Device, G6_VGA, From->Vga | G6_ENABLE);
        G6Read(Device, G6_VGA);
    }
    if (From->Source != To->Source && !(From->Fitter & G6_ENABLE))
    {
        G6Write(Device, G6_PF_CTL + Pipe / 2, G6_ENABLE | (1 << 23));
        G6Write(Device, G6_PF_POS + Pipe / 2, 0);
        G6Write(Device, G6_PF_SIZE + Pipe / 2, From->Source + 0x10001);
        if (!G6Frame(Device))
            return FALSE;
    }
    if (!(To->Vga & G6_ENABLE))
    {
        G6Write(Device, G6_PLANE + Pipe, From->Plane & ~G6_ENABLE);
        G6Write(Device, G6_SURFACE + Pipe, From->Surface);
        if (!G6Frame(Device))
            return FALSE;
    }

    G6Write(Device, 0x45100 + Device->Pipe * 4, To->Watermark);
    G6Fitter(Device, To);
    G6Plane(Device, To);
    if (!G6Frame(Device))
        return FALSE;
    for (Index = 0; Index < 3; ++Index)
        G6Write(Device, 0x45108 + Index * 4, To->LowPower[Index]);
    return G6Read(Device, G6_SOURCE + Pipe) == To->Source &&
           G6Read(Device, G6_STRIDE + Pipe) == To->Stride &&
           G6Read(Device, G6_SURFACE + Pipe) == To->Surface;
}

BOOLEAN
G6SetMode(_Inout_ PG6_DEVICE Device, _In_ ULONG Index)
{
    G6_STATE Before, Target;

    if (Index == Device->Current && Index == G6_BOOT)
        return TRUE;
    if (Index == G6_BOOT)
        Target = Device->Boot;
    else if (Index >= Device->Count || !G6Connected(Device) || !G6Prepare(Device, Index, &Target))
        return FALSE;
    else if (Index == Device->Current && G6LinkReady(Device))
        return G6Frame(Device);

    G6Save(Device, &Before);
    if ((Before.Pipe & Before.Trans & G6_RUNNING) &&
        RtlCompareMemory(Before.Cpu, Target.Cpu, sizeof(Target.Cpu)) == sizeof(Target.Cpu) &&
        Before.Dpll == Target.Dpll && G6LinkReady(Device))
    {
        if (G6UpdatePlane(Device, &Before, &Target))
        {
            Device->Current = Index;
            return TRUE;
        }
        G6Save(Device, &Target);
        if (G6UpdatePlane(Device, &Target, &Before))
            return FALSE;
    }
    else if (G6Disable(Device, FALSE) && G6Enable(Device, &Target))
    {
        Device->Current = Index;
        return TRUE;
    }

    /* Partial programming is not a live mode. Always retrain on recovery. */
    if (!G6Disable(Device, TRUE) || !G6Enable(Device, &Before))
    {
        Device->Ready = G6Disable(Device, TRUE) && G6Enable(Device, &Device->Boot);
        if (Device->Ready)
            Device->Current = G6_BOOT;
    }
    return FALSE;
}
