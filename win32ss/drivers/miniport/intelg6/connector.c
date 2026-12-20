/*
 * PROJECT:     ReactOS Intel Gen6 display miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Cougar Point DDC, AUX and DisplayPort link management
 */

#include "intelg6.h"

#define GMBUS_SELECT  0xc5100
#define GMBUS_COMMAND 0xc5104
#define GMBUS_STATUS  0xc5108
#define GMBUS_DATA    0xc510c
#define GMBUS_READY   (1 << 11)
#define GMBUS_NAK     (1 << 10)
#define GMBUS_ACTIVE  (1 << 9)
#define GPIO_CLOCK    (1 << 4)
#define GPIO_DATA     (1 << 12)

static BOOLEAN
G6ValidEdid(_In_reads_(128) const UCHAR *Data)
{
    static const UCHAR Header[] = {0, 255, 255, 255, 255, 255, 255, 0};
    ULONG Index, Sum = 0;

    for (Index = 0; Index < 128; Index++)
        Sum += Data[Index];
    return !(Sum & 255) && Data[18] == 1 && RtlCompareMemory(Header, Data, sizeof(Header)) == sizeof(Header);
}

static BOOLEAN
G6Gmbus(_In_ PG6_DEVICE Device, _In_ ULONG Pin, _Out_writes_(128) PUCHAR Data)
{
    ULONG Index, Value, Status, Retry;
    BOOLEAN Success;

    /* Select 100 kHz and perform an indexed read at offset zero. */
    G6Write(Device, GMBUS_SELECT, Pin);
    G6Write(Device, GMBUS_COMMAND, (1u << 30) | (3 << 25) | (128 << 16) | 0xa1);
    for (Index = 0; Index < 128; Index += 4)
    {
        for (Retry = 0; Retry < 1000; ++Retry)
        {
            Status = G6Read(Device, GMBUS_STATUS);
            if (Status & GMBUS_NAK)
                goto Stop;
            if (Status & GMBUS_READY)
                break;
            G6Delay(10);
        }
        if (Retry == 1000)
            goto Stop;
        Value = G6Read(Device, GMBUS_DATA);
        RtlCopyMemory(Data + Index, &Value, sizeof(Value));
    }

Stop:
    Success = Index == 128 && G6Wait(Device, GMBUS_STATUS, (1 << 14) | GMBUS_NAK, 1 << 14, 10000);
    G6Write(Device, GMBUS_COMMAND, (1u << 30) | (4 << 25));
    if (!G6Wait(Device, GMBUS_STATUS, GMBUS_ACTIVE, 0, 10000))
        Success = FALSE;
    G6Write(Device, GMBUS_COMMAND, G6_ENABLE);
    G6Write(Device, GMBUS_COMMAND, 0);
    G6Write(Device, GMBUS_SELECT, 0);
    return Success && G6ValidEdid(Data);
}

/* GPIO outputs are open drain. Release a line by switching it to input. */
static BOOLEAN
G6Lines(_In_ PG6_DEVICE Device, _In_ ULONG Gpio, _In_ BOOLEAN Clock, _In_ BOOLEAN Data)
{
    ULONG Value = (Clock ? 1 : 7) | (Data ? 0x100 : 0x700);

    G6Write(Device, Gpio, Value);
    G6Delay(5);
    return !Clock || G6Wait(Device, Gpio, GPIO_CLOCK, GPIO_CLOCK, 2000);
}

static BOOLEAN
G6Byte(_In_ PG6_DEVICE Device, _In_ ULONG Gpio, _Inout_ PUCHAR Byte, _In_ BOOLEAN Read, _In_ BOOLEAN Last)
{
    ULONG Bit;
    BOOLEAN High;

    for (Bit = 0x80; Bit; Bit >>= 1)
    {
        High = Read || (*Byte & Bit);
        G6Lines(Device, Gpio, FALSE, High);
        if (!G6Lines(Device, Gpio, TRUE, High))
            return FALSE;
        if (Read && (G6Read(Device, Gpio) & GPIO_DATA))
            *Byte |= Bit;
        G6Lines(Device, Gpio, FALSE, High);
    }
    High = !Read || Last;
    G6Lines(Device, Gpio, FALSE, High);
    if (!G6Lines(Device, Gpio, TRUE, High) || (!Read && (G6Read(Device, Gpio) & GPIO_DATA)))
        return FALSE;
    return G6Lines(Device, Gpio, FALSE, High);
}

static BOOLEAN
G6Ddc(_In_ PG6_DEVICE Device, _In_ ULONG Pin, _Out_writes_(128) PUCHAR Data)
{
    ULONG Gpio = Pin == 3 ? 0xc5018 : 0xc5010;
    ULONG Index, Saved = G6Read(Device, GMBUS_SELECT);
    ULONG Interrupts = G6Read(Device, 0xc5110);
    ULONG ExtendedIndex = G6Read(Device, 0xc5120);
    UCHAR Address = 0xa0, Offset = 0;
    BOOLEAN Success;

    if (G6Read(Device, GMBUS_STATUS) & GMBUS_ACTIVE)
        return FALSE;
    G6Write(Device, 0xc5110, 0);
    G6Write(Device, 0xc5120, 0);
    Success = G6Gmbus(Device, Pin, Data);
    if (!Success)
    {
        /* Recover a slave left halfway through a byte before START. */
        for (Index = 0; Index < 9 && !(G6Read(Device, Gpio) & GPIO_DATA); ++Index)
        {
            G6Lines(Device, Gpio, FALSE, TRUE);
            if (!G6Lines(Device, Gpio, TRUE, TRUE))
                break;
        }
        for (Index = 0; Index < 2; ++Index)
        {
            if (!G6Lines(Device, Gpio, TRUE, TRUE) || !G6Lines(Device, Gpio, TRUE, FALSE) ||
                !G6Byte(Device, Gpio, &Address, FALSE, FALSE))
                goto Stop;
            if (!Index && !G6Byte(Device, Gpio, &Offset, FALSE, FALSE))
                goto Stop;
            Address = 0xa1;
        }
        RtlZeroMemory(Data, 128);
        for (Index = 0; Index < 128; ++Index)
            if (!G6Byte(Device, Gpio, &Data[Index], TRUE, Index == 127))
                goto Stop;
        Success = G6ValidEdid(Data);
Stop:
        G6Lines(Device, Gpio, FALSE, FALSE);
        G6Lines(Device, Gpio, TRUE, FALSE);
        G6Lines(Device, Gpio, TRUE, TRUE);
    }
    G6Write(Device, 0xc5120, ExtendedIndex);
    G6Write(Device, 0xc5110, Interrupts);
    G6Write(Device, GMBUS_SELECT, Saved);
    return Success;
}

static BOOLEAN
G6Aux(
    _In_ PG6_DEVICE Device,
    _In_ ULONG Command,
    _In_ ULONG Address,
    _Inout_updates_(Count) PUCHAR Data,
    _In_ ULONG Count)
{
    ULONG Control = Device->Port + 0x10;
    ULONG Retry, Index, Value, Length, Reply, Divider;
    BOOLEAN Read = (Command & 1) != 0;
    UCHAR Message[20];

    if (Count > 16 || !Count)
        return FALSE;

    Divider = (G6Read(Device, 0xc6204) & 0x3ff) / 2;
    if (!Divider)
        Divider = 62; /* Cougar Point 125 MHz raw clock */
    Length = Read ? 4 : 4 + Count;
    for (Retry = 0; Retry < 7; ++Retry)
    {
        if (!G6Wait(Device, Control, G6_ENABLE, 0, 2000))
            return FALSE;
        Message[0] = (UCHAR)((Command << 4) | (Address >> 16));
        Message[1] = (UCHAR)(Address >> 8);
        Message[2] = (UCHAR)Address;
        Message[3] = (UCHAR)(Count - 1);
        if (!Read)
            RtlCopyMemory(Message + 4, Data, Count);
        Value = 0;
        for (Index = 0; Index < Length; ++Index)
        {
            Value |= (ULONG)Message[Index] << (24 - (Index & 3) * 8);
            if ((Index & 3) == 3 || Index + 1 == Length)
            {
                G6Write(Device, Control + 4 + (Index & ~3u), Value);
                Value = 0;
            }
        }
        /* Clear sticky errors, send with 10 us precharge and 600 us timeout. */
        G6Write(Device, Control, 0xd6000000 | (Length << 20) | (5 << 16) | Divider);
        if (!G6Wait(Device, Control, G6_ENABLE, 0, 2000))
            return FALSE;
        Value = G6Read(Device, Control);
        if ((Value & 0x52000000) != 0x40000000)
            continue;
        Reply = (Value >> 20) & 31;
        if (!Reply || Reply > 20)
            return FALSE;
        for (Index = 0; Index < Reply; ++Index)
        {
            if (!(Index & 3))
                Value = G6Read(Device, Control + 4 + Index);
            Message[Index] = (UCHAR)(Value >> (24 - (Index & 3) * 8));
        }
        if (Message[0] & 0xa0)
        {
            G6Delay(400);
            continue;
        }
        if ((Message[0] & 0xf0) || (Read && Reply != Count + 1))
            return FALSE;
        if (Read)
            RtlCopyMemory(Data, Message + 1, Count);
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN
G6DpEdid(_Inout_ PG6_DEVICE Device)
{
    UCHAR Offset = 0;
    ULONG Index;

    if (!G6Aux(Device, 4, 0x50, &Offset, 1))
        return FALSE;
    for (Index = 0; Index < 128; Index += 16)
        if (!G6Aux(Device, Index == 112 ? 1 : 5, 0x50, Device->Edid + Index, 16))
            return FALSE;
    return G6ValidEdid(Device->Edid);
}

BOOLEAN
G6Connected(_In_ PG6_DEVICE Device)
{
    UCHAR Revision;
    ULONG Value = G6Read(Device, Device->Port);

    if (Device->Connector == BOOT_CONNECTOR_LVDS)
        return (Value & (G6_ENABLE | 2)) != 0;
    if (Device->Connector == BOOT_CONNECTOR_VGA)
        return !(Value & (1 << 23)) || (Value & (3 << 24)) != 0;

    /* HPD pulses are latched even after unplug. Confirm presence over AUX. */
    return ((Value & (G6_ENABLE | 4)) || (G6Read(Device, 0xc4000) & (1u << (Device->Connector + 18)))) &&
           G6Aux(Device, 9, 0, &Revision, 1) && Revision >= 0x10;
}

BOOLEAN
G6Discover(_Inout_ PG6_DEVICE Device)
{
    static const ULONG Ports[] = {G6_LVDS, G6_ADPA, G6_DP_B, G6_DP_B + 0x100, G6_DP_B + 0x200};
    ULONG Index, Pipe, Port, Route;
    ULONG Vga = G6Read(Device, G6_VGA);

    /* Keep the firmware route. CPT selects a DP port at the transcoder,
     * whereas the DAC and LVDS select a transcoder at the port. */
    for (Index = 0; Index < RTL_NUMBER_OF(Ports); ++Index)
    {
        Port = G6Read(Device, Ports[Index]);
        if (!(Port & G6_ENABLE))
            continue;
        Device->Port = Ports[Index];
        Device->Connector = Index + 1;
        for (Pipe = 0; Pipe < 2; ++Pipe)
        {
            /* A legacy boot console can be routed to the external display. */
            if (!(Vga & G6_ENABLE) && ((Vga >> 29) & 1) != Pipe)
                continue;
            if (!(G6Read(Device, G6_PIPE_CONF + Pipe * 4096) & G6_RUNNING) ||
                !(G6Read(Device, G6_TRANS + Pipe * 4096) & G6_RUNNING))
                continue;
            if (Index < 2)
            {
                if (((Port >> 29) & 3) != Pipe)
                    continue;
                Device->HasEdid = G6Ddc(Device, Index == 0 ? 3 : 2, Device->Edid);
                if (Index == 1 && !Device->HasEdid && !G6Connected(Device))
                    continue;
            }
            else
            {
                Route = G6Read(Device, G6_TRANS_DP + Pipe * 4096);
                if (!(Route & G6_ENABLE) || ((Route >> 29) & 3) != Index - 2 ||
                    !G6Connected(Device) || !G6Aux(Device, 9, 0, Device->Caps, 16) ||
                    !G6Aux(Device, 9, 0x100, Device->DpConfig, 2))
                    continue;
                Device->HasEdid = G6DpEdid(Device);
            }
            Device->Pipe = Pipe;
            return TRUE;
        }
    }
    return FALSE;
}

BOOLEAN
G6LinkReady(_In_ PG6_DEVICE Device)
{
    UCHAR Status[3];
    ULONG Lane, Lanes = Device->DpConfig[1] & 31;

    if (Device->Connector < BOOT_CONNECTOR_DP_B)
        return TRUE;

    /* HPD can remain asserted across a receiver reset. Check lane lock
     * and interlane alignment before reusing a running DisplayPort pipe. */
    if ((Lanes != 1 && Lanes != 2 && Lanes != 4) ||
        !G6Aux(Device, 9, 0x202, Status, sizeof(Status)) || !(Status[2] & 1))
        return FALSE;
    for (Lane = 0; Lane < Lanes; ++Lane)
        if (((Status[Lane / 2] >> ((Lane & 1) * 4)) & 7) != 7)
            return FALSE;
    return TRUE;
}

BOOLEAN
G6TrainDp(_In_ PG6_DEVICE Device, _In_ ULONG Port)
{
    UCHAR Pattern, Settings[4] = {0}, Status[6];
    ULONG Lanes = Device->DpConfig[1] & 31;
    ULONG Phase, Try, Lane, Swing = 0, Emphasis = 0, Request, Required, Drive;
    ULONG Interval = Device->Caps[14] & 0x7f;
    ULONG Audio = Port & (1 << 6);
    BOOLEAN Locked = FALSE;

    if ((Lanes != 1 && Lanes != 2 && Lanes != 4) || Lanes > (Device->Caps[2] & 31) ||
        Device->DpConfig[0] > Device->Caps[1] || !G6Aux(Device, 8, 0x100, Device->DpConfig, 2))
        return FALSE;
    Port &= ~((0x3fu << 22) | (7 << 8) | (1 << 6));
    for (Phase = 1; Phase <= 2; ++Phase)
    {
        Pattern = (UCHAR)(0x20 | Phase);
        Required = Phase == 1 ? 1 : 7;
        Locked = FALSE;
        for (Try = 0; Try < 10; ++Try)
        {
            Drive = (Swing << 25) | (Emphasis << 22);
            G6Write(Device, Device->Port, Port | Drive | ((Phase - 1) << 8));
            if (!Try && !G6Aux(Device, 8, 0x102, &Pattern, 1))
                goto Finish;
            for (Lane = 0; Lane < Lanes; ++Lane)
                Settings[Lane] = (UCHAR)(Swing | (Emphasis << 3) | (Swing == 3 ? 4 : 0) |
                                         (Emphasis + Swing == 3 ? 32 : 0));
            if (!G6Aux(Device, 8, 0x103, Settings, Lanes))
                goto Finish;
            G6Delay(Interval && Interval <= 4 ? Interval * 4000 : (Phase == 1 ? 200 : 500));
            if (!G6Aux(Device, 9, 0x202, Status, sizeof(Status)))
                goto Finish;
            Locked = Phase == 1 || (Status[2] & 1);
            Swing = Emphasis = 0;
            for (Lane = 0; Lane < Lanes; ++Lane)
            {
                if (((Status[Lane / 2] >> ((Lane & 1) * 4)) & Required) != Required)
                    Locked = FALSE;
                Request = Status[4 + Lane / 2] >> ((Lane & 1) * 4);
                Swing = max(Swing, Request & 3);
                Emphasis = max(Emphasis, (Request >> 2) & 3);
            }
            Emphasis = min(Emphasis, 3 - Swing);
            if (Locked)
            {
                Swing = Drive >> 25;
                Emphasis = (Drive >> 22) & 7;
                break;
            }
        }
        if (!Locked)
            break;
    }
Finish:
    Pattern = 0;
    if (!G6Aux(Device, 8, 0x102, &Pattern, 1) || !Locked)
        return FALSE;
    G6Write(Device, Device->Port, Port | Drive | (3 << 8));
    if (Audio)
    {
        G6Read(Device, Device->Port);
        G6Write(Device, Device->Port, Port | Drive | Audio | (3 << 8));
    }
    return TRUE;
}
