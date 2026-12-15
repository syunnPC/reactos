/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 unwind descriptors and register stack frames
 */

#include <rtl.h>
#include "unwind.h"

enum
{
    Rp,
    Pfs,
    Psp,
    Pred,
    Unat,
    Lc,
    Fpsr,
    PriUnat,
    Bsp,
    BspStore,
    Rnat,
    Gr,
    Br = Gr + 4,
    Fr = Br + 5,
    RegCount = Fr + 20
};

enum
{
    None,
    General,
    Branch,
    Float,
    SpRelative,
    PspRelative,
    Fixed,
    Spill,
    Restore
};

typedef struct
{
    LONG Value;
    ULONG When;
    UCHAR Kind;
} LOCATION;

typedef struct
{
    LOCATION Reg[RegCount];
    ULONG Length;
    ULONG Pop;
    ULONG Epilogue;
    ULONG Label;
    ULONG Copy;
    BOOLEAN Body;
} REGION;

typedef struct
{
    const UCHAR *Next;
    const UCHAR *End;
    BOOLEAN Error;
} STREAM;

static
UCHAR
ReadByte(STREAM *Stream)
{
    if (Stream->Next < Stream->End)
        return *Stream->Next++;

    Stream->Error = TRUE;
    return 0;
}

static
ULONG
ReadUleb(STREAM *Stream)
{
    ULONG Value = 0, Shift = 0;
    UCHAR Byte;

    do
    {
        Byte = ReadByte(Stream);
        if (Shift == 28 && Byte > 15)
        {
            Stream->Error = TRUE;
            return 0;
        }
        Value |= (Byte & 127UL) << Shift;
        Shift += 7;
    } while (Byte & 128);

    return Value;
}

static
VOID
Save(LOCATION *Reg, UCHAR Kind, LONG Value)
{
    Reg->Kind = Kind;
    Reg->Value = Value;
}

static
VOID
SaveMask(LOCATION *Reg, ULONG Mask, UCHAR Kind, ULONG First)
{
    for (; Mask; Mask >>= 1, Reg++)
    {
        if (Mask & 1)
            Save(Reg, Kind, First++);
    }
}

static
BOOLEAN
ReadExtended(STREAM *Stream, REGION *Region, UCHAR Op, ULONG64 Predicates, ULONG Slot)
{
    static const UCHAR Special[] = {Pred, Psp, PriUnat, Rp, Bsp, BspStore, Rnat, Unat, Fpsr, Pfs, Lc};
    ULONG Predicate = Op >= 0xfb ? ReadByte(Stream) : 0;
    ULONG Source = ReadByte(Stream);
    ULONG Reg = Source & 127;
    ULONG Target = !(Op & 1) ? ReadByte(Stream) : 0;
    ULONG When = ReadUleb(Stream);
    ULONG Offset = (Op & 1) ? ReadUleb(Stream) : 0;
    LOCATION *Loc;

    if (When >= Slot || !((Predicates | 1) & (1ULL << (Predicate & 63))))
        return TRUE;

    if (Reg >= 4 && Reg <= 7)
        Reg = Gr + Reg - 4;
    else if (Reg >= 34 && Reg <= 37)
        Reg = Fr + Reg - 34;
    else if (Reg >= 48 && Reg <= 63)
        Reg = Fr + Reg - 44;
    else if (Reg >= 65 && Reg <= 69)
        Reg = Br + Reg - 65;
    else if (Reg >= 96 && Reg < 96 + RTL_NUMBER_OF(Special))
        Reg = Special[Reg - 96];
    else
        return FALSE;

    Loc = Region->Reg + Reg;
    Loc->When = When;
    if (Op & 1)
    {
        if ((Op == 0xf9 ? Source : Predicate) & 128)
            Save(Loc, SpRelative, Offset * 4);
        else
            Save(Loc, PspRelative, 16 - Offset * 4);
    }
    else if (Source & 128)
        Save(Loc, Branch, Target);
    else if (Target & 128)
        Save(Loc, Float, Target & 127);
    else
        Save(Loc, Target ? General : Restore, Target);

    return TRUE;
}

static
BOOLEAN
ReadRegion(STREAM *Stream, REGION *Region, ULONG64 Predicates, ULONG Slot)
{
    static const UCHAR P3[] = {Psp, Rp, Pfs, Pred, Unat, Lc, Rp, Rnat, Bsp, BspStore, Fpsr, PriUnat};
    static const UCHAR P7[] = {Rp, Pfs, Pred, Lc, Unat, Fpsr};
    static const UCHAR Groups[] = {0, Fr, Gr, Br};
    static const UCHAR Ends[] = {0, RegCount, Br, Fr};
    ULONG i, Index, Value, Mask = 0, First = 32;
    LONG Base = 16;
    const UCHAR *Times = NULL;
    LOCATION PrimaryMemory = {0, MAXULONG, None};
    LOCATION *Regs = Region->Reg, *Loc;
    UCHAR Op = ReadByte(Stream);

    RtlZeroMemory(Region, sizeof(*Region));
    Region->Label = Region->Copy = MAXULONG;
    if (Op < 0x40)
    {
        Region->Body = !!(Op & 32);
        Region->Length = Op & 31;
    }
    else if (Op < 0x48)
    {
        Value = ReadByte(Stream);
        Mask = ((Op & 7) << 1) | (Value >> 7);
        First = Value & 127;
        Region->Length = ReadUleb(Stream);
    }
    else if (Op == 0x60 || Op == 0x61)
    {
        Region->Body = Op & 1;
        Region->Length = ReadUleb(Stream);
    }
    else
        return FALSE;

    for (i = 0; i < RegCount; i++)
        Regs[i].When = MAXULONG;

    while (Stream->Next < Stream->End && *Stream->Next >= 0x80)
    {
        Op = ReadByte(Stream);
        if (Op >= 0xf9 && Op <= 0xfc)
        {
            if (!ReadExtended(Stream, Region, Op, Predicates, Slot))
                return FALSE;
        }
        else if (Region->Body)
        {
            if (Op < 0xc0 || Op == 0xf0 || Op == 0xf8)
            {
                Value = Op < 0xc0 ? Op & 31 : ReadUleb(Stream);
                if (Op < 0xc0 ? (Op & 32) : (Op & 8))
                    Region->Copy = Value;
                else
                    Region->Label = Value;
            }
            else if (Op <= 0xe0)
            {
                Value = ReadUleb(Stream);
                if (Value >= Region->Length)
                    return FALSE;
                Region->Epilogue = Region->Length - Value;
                Region->Pop = 1 + (Op == 0xe0 ? ReadUleb(Stream) : (Op & 31));
            }
            else
                return FALSE;
        }
        else if (Op < 0xa0)
            SaveMask(Regs + Br, Op & 31, Spill, 0);
        else if (Op < 0xb0)
        {
            Value = ReadByte(Stream);
            SaveMask(Regs + Br, ((Op & 15) << 1) | (Value >> 7), General, Value & 127);
        }
        else if (Op < 0xb8)
        {
            Value = ReadByte(Stream);
            Index = ((Op & 7) << 1) | (Value >> 7);
            if (Index >= RTL_NUMBER_OF(P3))
                return FALSE;
            Save(Regs + P3[Index], Index == 6 ? Branch : General, Value & 127);
        }
        else if (Op == 0xb8)
        {
            Value = (Region->Length + 3ULL) / 4;
            if (Value > Stream->End - Stream->Next)
                return FALSE;
            Times = Stream->Next;
            Stream->Next += Value;
        }
        else if (Op == 0xb9)
        {
            Value = ReadByte(Stream);
            SaveMask(Regs + Gr, Value >> 4, Spill, 0);
            Value = ((Value & 15) << 8) | ReadByte(Stream);
            Value = (Value << 8) | ReadByte(Stream);
            SaveMask(Regs + Fr, Value, Spill, 0);
        }
        else if (Op >= 0xc0 && Op < 0xe0)
            SaveMask(Regs + ((Op & 16) ? Gr : Fr), Op & 15, Spill, 0);
        else if (Op >= 0xe0 && Op < 0xf0)
        {
            Value = ReadUleb(Stream);
            if (Op == 0xe0)
            {
                Regs[Psp].When = Value;
                Save(Regs + Psp, Fixed, ReadUleb(Stream) * 16);
            }
            else if (Op == 0xe1)
                Regs[Psp].When = Value;
            else if (Op == 0xe2)
                Base = 16 - Value * 4;
            else if (Op == 0xe3)
                Save(Regs + Psp, SpRelative, Value * 4);
            else
            {
                Loc = Regs + P7[(Op - 0xe4) / 2];
                if (Op & 1)
                    Save(Loc, PspRelative, 16 - Value * 4);
                else
                    Loc->When = Value;
            }
        }
        else if (Op == 0xf0)
        {
            Index = ReadByte(Stream);
            Value = ReadUleb(Stream);
            if (!Index || Index > 19)
                return FALSE;
            if (Index <= 6)
                Save(Regs + P7[Index - 1], SpRelative, Value * 4);
            else
            {
                if (Index >= 17)
                    Loc = &PrimaryMemory;
                else
                    Loc = Regs + (Index == 16 ? PriUnat : Bsp + (Index - 7) / 3);
                switch ((Index - 7) % 3)
                {
                    case 0:
                        Loc->When = Value;
                        break;
                    case 1:
                        Save(Loc, PspRelative, 16 - Value * 4);
                        break;
                    case 2:
                        Save(Loc, SpRelative, Value * 4);
                        break;
                }
            }
        }
        else if (Op == 0xf1)
        {
            Value = ReadByte(Stream);
            if (Value > 15)
                return FALSE;
            SaveMask(Regs + Gr, Value, General, ReadByte(Stream));
        }
        else
            return FALSE;
    }

    /* R2 assigns successive GRs to rp, pfs, psp and pr. */
    for (i = 0; i <= PriUnat; i++)
    {
        if (!Regs[i].Kind && ((i < 4 && (Mask & (8 >> i))) || Regs[i].When != MAXULONG))
            Save(Regs + i, General, First++);
    }

    for (i = 0; i < RegCount; i++)
    {
        if (Regs[i].When == MAXULONG)
            Regs[i].When = Region->Length - 1;
    }

    /* The primary UNAT collection may move through a GR before the store. */
    if (PrimaryMemory.Kind)
    {
        if (PrimaryMemory.When == MAXULONG)
            PrimaryMemory.When = Region->Length - 1;
        if (PrimaryMemory.When < Slot)
            Regs[PriUnat] = PrimaryMemory;
    }

    if (Times)
    {
        for (i = 0; i < Region->Length; i++)
        {
            Value = (Times[i / 4] >> (6 - 2 * (i & 3))) & 3;
            if (!Value)
                continue;
            Index = Groups[Value];
            while (Index < Ends[Value] && (!Regs[Index].Kind || Regs[Index].When < i))
                Index++;
            if (Index == Ends[Value])
                return FALSE;
            Regs[Index].When = i;
        }
    }

    /* The spill area ends at psp+16 unless spill_base moves it down. */
    for (i = RegCount; i-- > Gr;)
    {
        if (Regs[i].Kind == Spill)
        {
            Base -= i >= Fr ? 16 : 8;
            Save(Regs + i, PspRelative, Base);
        }
    }
    return !Stream->Error;
}

/* Walk region ancestry without allocating a register state per label or
 * prologue on the exception stack. A copy refers to an earlier entry state. */
static
BOOLEAN
Decode(
    const ULONG64 *Info,
    ULONG Slot,
    ULONG64 Predicates,
    LOCATION *Result,
    PBOOLEAN InFunction)
{
    const UCHAR *Start = (const UCHAR *)(Info + 1);
    const UCHAR *End = Start + (ULONG)*Info * 8ULL;
    const UCHAR *Limit = End, *Header;
    ULONG Label = MAXULONG, Pop = 0, Offset, i;
    REGION Region;
    STREAM Stream;
    BOOLEAN First = TRUE;

    if ((*Info >> 48) != 1)
        return FALSE;

    while (Limit > Start)
    {
        Stream = (STREAM){Start, Limit, FALSE};
        Offset = 0;
        do
        {
            Header = Stream.Next;
            if (!ReadRegion(&Stream, &Region, Predicates, Slot - Offset))
                return FALSE;
            if (Label != MAXULONG && Label == Region.Label)
                break;
            if (First && Slot - Offset < Region.Length)
                break;
            Offset += Region.Length;
        } while (Stream.Next < Limit);

        if (First)
        {
            if (Slot - Offset >= Region.Length)
                return FALSE;
            *InFunction = Region.Body;
        }
        if (Label != MAXULONG && Label != Region.Label)
            return FALSE;

        if (Region.Body && Region.Pop && Label == MAXULONG && (!First || Slot - Offset >= Region.Epilogue))
        {
            Pop += Region.Pop;
            if (First)
                *InFunction = FALSE;
        }
        if (Pop)
        {
            if (!Region.Body)
                Pop--;
        }
        else
        {
            for (i = 0; i < RegCount; i++)
            {
                if (Region.Reg[i].Kind && !Result[i].Kind && (!First || Region.Reg[i].When < Slot - Offset))
                    Result[i] = Region.Reg[i];
            }
        }

        First = FALSE;
        Label = Region.Copy;
        Limit = Header;
    }
    return Label == MAXULONG && !Pop;
}

static
PVOID
Location(
    PCONTEXT Context,
    LOCATION *Loc,
    ULONG64 PreviousSp,
    ULONG64 Low,
    ULONG64 High,
    ULONG Size)
{
    ULONG64 Address;
    ULONG Index = Loc->Value;

    switch (Loc->Kind)
    {
        case General:
            if (Index < 32)
                return Index ? &Context->IntGp + Index - 1 : NULL;
            if (Index - 32 >= (Context->StIFS & 127))
                return NULL;
            return (PVOID)RtlpBspOffset(Context->RsBSP, Index - 32);

        case Branch:
            return Index < 8 ? &Context->BrRp + Index : NULL;

        case Float:
            return (Index >= 2 && Index < 128) ? &Context->FltS0 + Index - 2 : NULL;

        case SpRelative:
        case PspRelative:
            Address = (Loc->Kind == SpRelative ? Context->IntSp : PreviousSp) + Loc->Value;
            if ((Address & (Size - 1)) || Address < Low || Address > High - Size)
                return NULL;
            return (PVOID)Address;

        default:
            return NULL;
    }
}

BOOLEAN
RtlpVirtualUnwind(
    ULONG64 ImageBase,
    ULONG64 Pc,
    PRUNTIME_FUNCTION Function,
    PCONTEXT Context,
    PBOOLEAN InFunction,
    PFRAME_POINTERS Frame,
    PKNONVOLATILE_CONTEXT_POINTERS Pointers,
    ULONG64 Low,
    ULONG64 High)
{
    LOCATION Regs[RegCount] = {0};
    PVOID Saved[RegCount] = {0};
    ULONG64 PreviousSp = Context->IntSp;
    ULONG64 PreviousBsp, FrameState, Ip, NatBits;
    ULONG i, Slot;
    PULONG64 Source;

    *InFunction = FALSE;
    if (Function)
    {
        ULONG64 Offset = Pc - ImageBase - Function->BeginAddress;
        Slot = (Offset >> 4) * 3 + (Offset & 15);
        if (!Decode((PULONG64)(ImageBase + Function->UnwindInfoAddress), Slot, Context->Preds, Regs, InFunction))
            return FALSE;
    }

    if (Regs[Psp].Kind == Fixed)
        PreviousSp += Regs[Psp].Value;
    else if (Regs[Psp].Kind && Regs[Psp].Kind != Restore)
    {
        Source = Location(Context, Regs + Psp, 0, Low, High, 8);
        if (!Source)
            return FALSE;
        PreviousSp = *Source;
    }

    if ((PreviousSp & 15) || PreviousSp < Context->IntSp || PreviousSp > High)
        return FALSE;

    for (i = 0; i < RegCount; i++)
    {
        if (i == Psp || !Regs[i].Kind || Regs[i].Kind == Restore)
            continue;
        Saved[i] = Location(Context, Regs + i, PreviousSp, Low, High, i >= Fr ? 16 : 8);
        if (!Saved[i])
            return FALSE;
    }

    Ip = Saved[Rp] ? *(PULONG64)Saved[Rp] : Context->BrRp;
    FrameState = Saved[Pfs] ? *(PULONG64)Saved[Pfs] : Context->RsPFS;
    PreviousBsp = Saved[Bsp] ? *(PULONG64)Saved[Bsp] : Context->RsBSP;
    NatBits = Saved[PriUnat] ? *(PULONG64)Saved[PriUnat] : Context->ApUNAT;

    Frame->MemoryStackFp = PreviousSp;
    Frame->BackingStoreFp = PreviousBsp;

    if (Pointers && Saved[PriUnat])
        Pointers->IntNats = Saved[PriUnat];
    if (Saved[Pred])
        Context->Preds = *(PULONG64)Saved[Pred];
    if (Saved[Lc])
        Context->ApLC = *(PULONG64)Saved[Lc];
    if (Saved[Unat])
        Context->ApUNAT = *(PULONG64)Saved[Unat];
    if (Saved[Fpsr])
        Context->StFPSR = *(PULONG64)Saved[Fpsr];
    if (Saved[BspStore])
        Context->RsBSPSTORE = *(PULONG64)Saved[BspStore];
    if (Saved[Rnat])
        Context->RsRNAT = *(PULONG64)Saved[Rnat];

    for (i = Gr; i < RegCount; i++)
    {
        Source = Saved[i];
        if (!Source)
            continue;
        if (i < Br)
        {
            ULONG Bit = i - Gr + 4;
            ULONG64 Collection = NatBits;
            ULONG Shift = ((ULONG_PTR)Source >> 3) & 63;
            if (Regs[i].Kind == General)
            {
                if (Regs[i].Value >= 32)
                {
                    PULONG64 Nat = (PULONG64)((ULONG_PTR)Source | 0x1f8);
                    Collection = (ULONG_PTR)Nat < Context->RsBSPSTORE ? *Nat : Context->RsRNAT;
                }
                else
                {
                    Collection = Context->IntNats;
                    Shift = Regs[i].Value;
                }
            }
            (&Context->IntS0)[i - Gr] = *Source;
            Context->IntNats &= ~(1ULL << Bit);
            Context->IntNats |= ((Collection >> Shift) & 1) << Bit;
            if (Pointers)
                (&Pointers->IntS0)[i - Gr] = Source;
        }
        else if (i < Fr)
        {
            (&Context->BrS0)[i - Br] = *Source;
            if (Pointers)
                (&Pointers->BrS0)[i - Br] = Source;
        }
        else
        {
            ULONG Index = i - Fr;
            (&Context->FltS0)[Index < 4 ? Index : Index + 10] = *(FLOAT128 *)Source;
            if (Pointers)
                (&Pointers->FltS0)[Index] = (FLOAT128 *)Source;
        }
    }

    Context->IntSp = PreviousSp;
    Context->RsBSP = RtlpBspOffset(PreviousBsp, -(LONG)((FrameState >> 7) & 127));
    Context->StIFS = (FrameState & ((1ULL << 38) - 1)) | (1ULL << 63);
    Context->ApEC = (FrameState >> 52) & 63;
    Context->StIIP = Ip;
    Context->StIPSR &= ~(3ULL << 41);
    return TRUE;
}

ULONG64
NTAPI
RtlVirtualUnwind(
    ULONG64 ImageBase,
    ULONG64 ControlPc,
    PRUNTIME_FUNCTION FunctionEntry,
    PCONTEXT Context,
    PBOOLEAN InFunction,
    PFRAME_POINTERS EstablisherFrame,
    PKNONVOLATILE_CONTEXT_POINTERS ContextPointers)
{
    if (!RtlpVirtualUnwind(
            ImageBase, ControlPc, FunctionEntry, Context, InFunction, EstablisherFrame, ContextPointers, 0,
            ULONG64_MAX))
        return 0;
    return Context->StIIP;
}
