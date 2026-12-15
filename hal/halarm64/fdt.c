/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Early hardware discovery from a flattened device tree
 */

#include "hal.h"

#include "fdt.h"

ULONG
FdtUint(PUCHAR Data)
{
    return __builtin_bswap32(*(PULONG)Data);
}

ULONG64
FdtCells(PUCHAR Data, ULONG Count)
{
    if (Count == 1)
        return FdtUint(Data);
    return ((ULONG64)FdtUint(Data) << 32) | FdtUint(Data + 4);
}

static BOOLEAN
FdtTerminated(PCSTR Text, ULONG Size)
{
    while (Size--)
    {
        if (!*Text++)
            return TRUE;
    }
    return FALSE;
}

BOOLEAN
FdtNext(PFDT Tree, PUCHAR *Cursor, PFDT_TOKEN Token)
{
    PUCHAR Data = *Cursor;
    ULONG Offset;

    do
    {
        if (Tree->End - Data < 4)
            return FALSE;
        Token->Kind = FdtUint(Data);
        Data += 4;
    } while (Token->Kind == FDT_NOP);

    switch (Token->Kind)
    {
        case FDT_BEGIN_NODE:
            Token->Name = (PCHAR)Data;
            while (Data < Tree->End && *Data)
                Data++;
            if (Data == Tree->End)
                return FALSE;
            Data++;
            break;

        case FDT_PROP:
            if (Tree->End - Data < 8)
                return FALSE;
            Token->Size = FdtUint(Data);
            Offset = FdtUint(Data + 4);
            Data += 8;
            if (Offset >= Tree->StringsSize || Token->Size > Tree->End - Data)
                return FALSE;
            Token->Name = Tree->Strings + Offset;
            if (!FdtTerminated(Token->Name, Tree->StringsSize - Offset))
                return FALSE;
            Token->Data = Data;
            Data += Token->Size;
            break;

        case FDT_END_NODE:
        case FDT_END:
            break;

        default:
            return FALSE;
    }

    *Cursor = ALIGN_UP_POINTER_BY(Data, 4);
    return *Cursor <= Tree->End;
}

PUCHAR
FdtProperty(PFDT Tree, PUCHAR Node, PCSTR Name, PULONG Size)
{
    FDT_TOKEN Token;

    while (FdtNext(Tree, &Node, &Token) && Token.Kind == FDT_PROP)
    {
        if (!strcmp(Token.Name, Name))
        {
            *Size = Token.Size;
            return Token.Data;
        }
    }
    *Size = 0;
    return NULL;
}

ULONG
FdtValue(PFDT Tree, PUCHAR Node, PCSTR Name, ULONG Default)
{
    ULONG Size;
    PUCHAR Data = FdtProperty(Tree, Node, Name, &Size);
    return Size == 4 ? FdtUint(Data) : Default;
}

PCSTR
FdtString(PFDT Tree, PUCHAR Node, PCSTR Name)
{
    ULONG Size;
    PCSTR Data = (PCHAR)FdtProperty(Tree, Node, Name, &Size);
    return FdtTerminated(Data, Size) ? Data : NULL;
}

BOOLEAN
FdtCompatible(PFDT Tree, PUCHAR Node, PCSTR Name)
{
    ULONG Size, Length;
    PCSTR Data = (PCHAR)FdtProperty(Tree, Node, "compatible", &Size);

    while (FdtTerminated(Data, Size))
    {
        if (!strcmp(Data, Name))
            return TRUE;
        Length = strlen(Data) + 1;
        Size -= Length;
        Data += Length;
    }
    return FALSE;
}

/* Nodes are addressed by the first token after their name. */
PUCHAR
FdtParent(PFDT Tree, PUCHAR Node)
{
    FDT_TOKEN Token;
    PUCHAR Cursor = Tree->Root, Parent = NULL;
    LONG Depth = 0, TargetDepth;

    while (Cursor < Node && FdtNext(Tree, &Cursor, &Token))
    {
        if (Token.Kind == FDT_BEGIN_NODE)
            Depth++;
        else if (Token.Kind == FDT_END_NODE)
            Depth--;
    }
    TargetDepth = Depth - 1;
    Cursor = Tree->Root;
    Depth = 0;
    while (Cursor < Node && FdtNext(Tree, &Cursor, &Token))
    {
        if (Token.Kind == FDT_BEGIN_NODE && ++Depth == TargetDepth)
            Parent = Cursor;
        else if (Token.Kind == FDT_END_NODE)
            Depth--;
    }
    return Parent;
}

BOOLEAN
FdtReg(PFDT Tree, PUCHAR Node, ULONG Index, PULONG64 Address, PULONG64 Length)
{
    PUCHAR Bus = FdtParent(Tree, Node), Data;
    ULONG Ac, Sc, Size, Entry;

    if (!Bus)
        return FALSE;
    Ac = FdtValue(Tree, Bus, "#address-cells", 2);
    Sc = FdtValue(Tree, Bus, "#size-cells", 1);
    if (!Ac || Ac > 2 || !Sc || Sc > 2)
        return FALSE;
    Data = FdtProperty(Tree, Node, "reg", &Size);
    Entry = 4 * (Ac + Sc);
    if (Index >= Size / Entry)
        return FALSE;

    Data += Index * Entry;
    *Address = FdtCells(Data, Ac);
    *Length = FdtCells(Data + 4 * Ac, Sc);
    return FdtTranslate(Tree, Bus, Address, Length);
}

BOOLEAN
FdtTranslate(PFDT Tree, PUCHAR Bus, PULONG64 Address, PULONG64 Length)
{
    PUCHAR Parent, Data;
    ULONG Ac, Sc, Pac, Size, Entry;
    ULONG64 Start, Base, Span;

    Ac = FdtValue(Tree, Bus, "#address-cells", 2);
    Sc = FdtValue(Tree, Bus, "#size-cells", 1);
    if (!Ac || Ac > 2)
        return FALSE;

    while ((Parent = FdtParent(Tree, Bus)))
    {
        Pac = FdtValue(Tree, Parent, "#address-cells", 2);
        Data = FdtProperty(Tree, Bus, "ranges", &Size);
        if (!Data || !Pac || Pac > 2 || !Sc || Sc > 2)
            return FALSE;
        if (Size)
        {
            Entry = 4 * (Ac + Pac + Sc);
            for (; Size >= Entry; Size -= Entry, Data += Entry)
            {
                Start = FdtCells(Data, Ac);
                Base = FdtCells(Data + 4 * Ac, Pac);
                Span = FdtCells(Data + 4 * (Ac + Pac), Sc);
                if (*Address >= Start && *Length <= Span && *Address - Start <= Span - *Length)
                {
                    if (Base + (*Address - Start) < Base)
                        return FALSE;
                    *Address = Base + (*Address - Start);
                    break;
                }
            }
            if (Size < Entry)
                return FALSE;
        }
        Ac = Pac;
        Sc = FdtValue(Tree, Parent, "#size-cells", 1);
        Bus = Parent;
    }
    return *Length && *Address + *Length > *Address;
}

static PUCHAR
FdtPath(PFDT Tree, PCSTR Path)
{
    PUCHAR Cursor = Tree->Root;
    FDT_TOKEN Token;
    ULONG Depth = 0, Match = 0, Length;

    while (FdtNext(Tree, &Cursor, &Token))
    {
        if (Token.Kind == FDT_END_NODE)
        {
            if (Depth-- == Match)
                break;
        }
        else if (Token.Kind == FDT_BEGIN_NODE && Depth++ == Match)
        {
            Length = strlen(Token.Name);
            if (!strncmp(Path, Token.Name, Length))
            {
                if (!Path[Length] || Path[Length] == ':')
                    return Cursor;
                if (Path[Length] == '/')
                {
                    Path += Length + 1;
                    Match++;
                }
            }
        }
    }
    return NULL;
}

static PUCHAR
FdtConsole(PFDT Tree, PULONG Baud)
{
    PUCHAR Node = FdtPath(Tree, "/chosen");
    PCSTR Path, Option;
    FDT_TOKEN Token;
    ULONG Length = 0, Rate = 0;

    if (!Node || !(Path = FdtString(Tree, Node, "stdout-path")))
        return NULL;
    Option = Path;
    while (*Option && *Option != ':')
        Option++;
    if (*Option)
    {
        for (Option++; *Option >= '0' && *Option <= '9'; Option++)
        {
            if (Rate > (MAXULONG - (*Option - '0')) / 10)
                return NULL;
            Rate = Rate * 10 + (*Option - '0');
        }
        *Baud = Rate;
    }
    if (*Path == '/')
        return FdtPath(Tree, Path);

    Node = FdtPath(Tree, "/aliases");
    while (Path[Length] && Path[Length] != ':')
        Length++;
    while (Node && FdtNext(Tree, &Node, &Token) && Token.Kind == FDT_PROP)
    {
        if (strlen(Token.Name) == Length && !strncmp(Token.Name, Path, Length) &&
            FdtTerminated((PCHAR)Token.Data, Token.Size))
        {
            return FdtPath(Tree, (PCHAR)Token.Data);
        }
    }
    return NULL;
}

static ULONG
FdtClock(PFDT Tree, PUCHAR Node)
{
    ULONG Size, Clock = FdtValue(Tree, Node, "clock-frequency", 0);
    PUCHAR Data = FdtProperty(Tree, Node, "clocks", &Size);
    PUCHAR Cursor = Tree->Root;
    FDT_TOKEN Token;

    if (Clock || Size < 4)
        return Clock;

    while (FdtNext(Tree, &Cursor, &Token) && Token.Kind != FDT_END)
    {
        if (Token.Kind == FDT_BEGIN_NODE && FdtValue(Tree, Cursor, "phandle", 0) == FdtUint(Data) &&
            FdtCompatible(Tree, Cursor, "fixed-clock"))
        {
            return FdtValue(Tree, Cursor, "clock-frequency", 0);
        }
    }
    return 0;
}

BOOLEAN
FdtOpen(PFDT Tree, PVOID Base, ULONG Size)
{
    PUCHAR Blob = Base;
    ULONG StructOffset, StringsOffset, StructSize;

    if (!Blob || Size < 40 || FdtUint(Blob) != 0xD00DFEED || FdtUint(Blob + 4) > Size || FdtUint(Blob + 20) < 17)
    {
        return FALSE;
    }
    Size = FdtUint(Blob + 4);
    StructOffset = FdtUint(Blob + 8);
    StringsOffset = FdtUint(Blob + 12);
    Tree->StringsSize = FdtUint(Blob + 32);
    StructSize = FdtUint(Blob + 36);
    if ((StructOffset & 3) || StructOffset > Size || StructSize > Size - StructOffset || StringsOffset > Size ||
        Tree->StringsSize > Size - StringsOffset)
    {
        return FALSE;
    }
    Tree->Root = Blob + StructOffset;
    Tree->End = Tree->Root + StructSize;
    Tree->Strings = (PCHAR)Blob + StringsOffset;
    return TRUE;
}

BOOLEAN
HalpReadDeviceTree(PVOID Base, ULONG Size, PHALP_PLATFORM Platform)
{
    PUCHAR Cursor, Timer = NULL, Data, Console;
    ULONG Length, Cells = 3, Parent, Index, Baud = 0;
    ULONG64 Address, Span;
    PCSTR Status, Method;
    FDT Tree;
    FDT_TOKEN Token;
    LONG Depth = 0, Skip = 0;

    if (!FdtOpen(&Tree, Base, Size))
        return FALSE;
    Cursor = Tree.Root;
    if (!FdtNext(&Tree, &Cursor, &Token) || Token.Kind != FDT_BEGIN_NODE)
        return FALSE;
    Parent = FdtValue(&Tree, Cursor, "interrupt-parent", 0);
    Console = FdtConsole(&Tree, &Baud);

    for (;;)
    {
        if (!FdtNext(&Tree, &Cursor, &Token))
            return FALSE;
        if (Token.Kind == FDT_END)
            break;
        if (Token.Kind == FDT_END_NODE)
        {
            if (Skip == Depth)
                Skip = 0;
            if (--Depth < -1)
                return FALSE;
            continue;
        }
        if (Token.Kind != FDT_BEGIN_NODE)
            continue;
        Depth++;
        if (Skip)
            continue;
        Status = FdtString(&Tree, Cursor, "status");
        if (Status && strcmp(Status, "okay") && strcmp(Status, "ok"))
        {
            Skip = Depth;
            continue;
        }

        Method = FdtString(&Tree, Cursor, "device_type");
        if (Method && !strcmp(Method, "cpu"))
        {
            Method = FdtString(&Tree, Cursor, "enable-method");
            Data = FdtProperty(&Tree, Cursor, "reg", &Length);
            if (Method && !strcmp(Method, "psci") && (Length == 4 || Length == 8) &&
                Platform->CpuCount < RTL_NUMBER_OF(Platform->Cpus))
            {
                Address = FdtCells(Data, Length / sizeof(ULONG));
                if (Address != HalpAffinity())
                    Platform->Cpus[Platform->CpuCount++].Affinity = Address;
            }
        }
        else if (FdtCompatible(&Tree, Cursor, "arm,armv8-timer"))
        {
            Timer = Cursor;
        }
        else if (FdtCompatible(&Tree, Cursor, "arm,psci-0.2") || FdtCompatible(&Tree, Cursor, "arm,psci-1.0"))
        {
            Method = FdtString(&Tree, Cursor, "method");
            Platform->Hvc = Method && !strcmp(Method, "hvc");
            Platform->Psci = Platform->Hvc || (Method && !strcmp(Method, "smc"));
        }
        else if (
            (FdtCompatible(&Tree, Cursor, "arm,pl011") || FdtCompatible(&Tree, Cursor, "arm,sbsa-uart")) &&
            (!Console || Cursor == Console) && !Platform->Serial && FdtReg(&Tree, Cursor, 0, &Address, &Span) &&
            Span >= 0x48)
        {
            Platform->Serial = Address;
            if (!FdtCompatible(&Tree, Cursor, "arm,sbsa-uart"))
                Platform->SerialClock = FdtClock(&Tree, Cursor);
            Platform->BaudRate = Baud ? Baud : FdtValue(&Tree, Cursor, "current-speed", 0);
            if (!Platform->BaudRate && Platform->SerialClock)
                Platform->BaudRate = 115200;
        }
        else if (FdtCompatible(&Tree, Cursor, "arm,pl031") && FdtReg(&Tree, Cursor, 0, &Address, &Span) && Span >= 0x10)
        {
            Platform->Rtc = Address;
        }
        else if (
            FdtProperty(&Tree, Cursor, "interrupt-controller", &Length) &&
            (!Parent || FdtValue(&Tree, Cursor, "phandle", 0) == Parent) &&
            (FdtCompatible(&Tree, Cursor, "arm,gic-v3") || FdtCompatible(&Tree, Cursor, "arm,cortex-a15-gic") ||
             FdtCompatible(&Tree, Cursor, "arm,gic-400")))
        {
            Cells = FdtValue(&Tree, Cursor, "#interrupt-cells", 3);
            if (!FdtReg(&Tree, Cursor, 0, &Platform->Distributor, &Span) || Span < 0x1000)
                return FALSE;

            if (FdtCompatible(&Tree, Cursor, "arm,gic-v3"))
            {
                Platform->RegionCount = FdtValue(&Tree, Cursor, "#redistributor-regions", 1);
                if (Span < 0x10000 || !Platform->RegionCount ||
                    Platform->RegionCount > RTL_NUMBER_OF(Platform->Regions))
                    return FALSE;
                for (Index = 0; Index < Platform->RegionCount; Index++)
                {
                    if (!FdtReg(&Tree, Cursor, Index + 1, &Address, &Span) || Span < 0x20000)
                        return FALSE;
                    Platform->Regions[Index].Base = Address;
                    Platform->Regions[Index].Size = Span;
                }
                Data = FdtProperty(&Tree, Cursor, "redistributor-stride", &Length);
                if (Length == 8)
                    Platform->RedistributorStride = FdtCells(Data, 2);
            }
            else
            {
                if (!FdtReg(&Tree, Cursor, 1, &Address, &Span) || Span < 0x1000)
                    return FALSE;
                Platform->CpuInterface = Address;
            }
        }
    }

    if (Depth != -1 || !Timer || !Platform->Distributor || (Cells != 3 && Cells != 4))
        return FALSE;

    /* The third interrupt describes the EL1 virtual timer. */
    Data = FdtProperty(&Tree, Timer, "interrupts", &Length);
    if (Length < 3 * Cells * sizeof(ULONG))
        return FALSE;
    Data += 2 * Cells * sizeof(ULONG);
    if (FdtUint(Data) != 1 || FdtUint(Data + 4) >= 16)
        return FALSE;
    Platform->TimerId = FdtUint(Data + 4) + 16;
    Platform->TimerEdge = (FdtUint(Data + 8) & 3) != 0;
    Data -= Cells * sizeof(ULONG);
    if (FdtUint(Data) == 1 && FdtUint(Data + 4) < 16 && FdtUint(Data + 4) + 16 != Platform->TimerId)
    {
        Platform->ProfileId = FdtUint(Data + 4) + 16;
        Platform->ProfileEdge = (FdtUint(Data + 8) & 3) != 0;
    }
    return TRUE;
}
