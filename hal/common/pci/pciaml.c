/*
 * PROJECT:     ReactOS HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Declarative ACPI PCI resources available before ACPI.SYS starts
 */

#include "hal.h"
#include <drivers/acpi/acpi.h>
#include "pci.h"

typedef struct _HALP_AML
{
    PUCHAR Data;
    PUCHAR End;
} HALP_AML, *PHALP_AML;

static ULONG64
HalpAmlValue(PUCHAR Data, ULONG Width)
{
    ULONG64 Result = 0;

    RtlCopyMemory(&Result, Data, Width);
    return Result;
}

static BOOLEAN
HalpAmlInteger(PHALP_AML Aml, PULONG64 Value)
{
    UCHAR Op;
    ULONG Size;

    if (Aml->Data == Aml->End)
        return FALSE;
    Op = *Aml->Data++;
    if (Op <= 1 || Op == 0xff)
    {
        *Value = Op == 0xff ? MAXULONG_PTR : Op;
        return TRUE;
    }
    if (Op < 0x0a || Op > 0x0e || Op == 0x0d)
        return FALSE;
    Size = Op == 0x0e ? 8 : 1 << (Op - 0x0a);
    if (Aml->End - Aml->Data < Size)
        return FALSE;
    *Value = HalpAmlValue(Aml->Data, Size);
    Aml->Data += Size;
    return TRUE;
}

/* PkgLength includes the encoded length itself. */
static BOOLEAN
HalpAmlPackage(PHALP_AML Aml, PHALP_AML Body)
{
    ULONG Extra, Length, Index;
    PUCHAR Data = Aml->Data;

    if (Data == Aml->End)
        return FALSE;
    Extra = *Data >> 6;
    if (Aml->End - Data <= Extra)
        return FALSE;
    Length = *Data & (Extra ? 0x0f : 0x3f);
    for (Index = 0; Index < Extra; Index++)
        Length |= (ULONG)Data[Index + 1] << (4 + 8 * Index);
    if (Length <= Extra || Aml->End - Data < Length)
        return FALSE;
    Body->Data = Data + Extra + 1;
    Body->End = Aml->Data = Data + Length;
    return TRUE;
}

static BOOLEAN
HalpAmlName(PHALP_AML Aml, PULONG Name)
{
    PUCHAR Data = Aml->Data;
    ULONG Count = 1;

    while (Data < Aml->End && (*Data == '\\' || *Data == '^'))
        Data++;
    if (Data == Aml->End)
        return FALSE;
    if (*Data == 0x2e)
    {
        Count = 2;
        Data++;
    }
    else if (*Data == 0x2f && Aml->End - Data >= 2)
    {
        Count = Data[1];
        Data += 2;
    }
    if (!Count || Aml->End - Data < 4 * Count)
        return FALSE;
    Aml->Data = Data + 4 * Count;
    *Name = HalpAmlValue(Aml->Data - 4, 4);
    return TRUE;
}

/* Only walk complete namespace terms. Never search inside method bytecode. */
static BOOLEAN
HalpAmlNext(PHALP_AML Scope, PULONG Op, PULONG Name, PHALP_AML Body)
{
    ULONG64 Value;
    UCHAR Type;

    while (Scope->Data < Scope->End)
    {
        *Op = *Scope->Data++;
        if (*Op == 0xa3)
            continue;
        if (*Op == 0x5b && Scope->Data < Scope->End)
            *Op = 0x5b00 | *Scope->Data++;
        if (*Op == 0x10 || *Op == 0x14 || *Op == 0x5b82)
        {
            return HalpAmlPackage(Scope, Body) && HalpAmlName(Body, Name);
        }
        if (*Op != 0x08 || !HalpAmlName(Scope, Name) || Scope->Data == Scope->End)
            return FALSE;

        Body->Data = Scope->Data;
        Type = *Scope->Data;
        if (Type == 0x11 || Type == 0x12 || Type == 0x13)
        {
            HALP_AML Object;
            Scope->Data++;
            if (!HalpAmlPackage(Scope, &Object))
                return FALSE;
        }
        else if (Type == 0x0d)
        {
            Scope->Data++;
            while (Scope->Data < Scope->End && *Scope->Data)
                Scope->Data++;
            if (Scope->Data == Scope->End)
                return FALSE;
            Scope->Data++;
        }
        else if (!HalpAmlInteger(Scope, &Value))
        {
            return FALSE;
        }
        Body->End = Scope->Data;
        return TRUE;
    }
    return FALSE;
}

static BOOLEAN
HalpAmlFind(HALP_AML Device, ULONG Key, PHALP_AML Value)
{
    ULONG Op, Name;

    while (HalpAmlNext(&Device, &Op, &Name, Value))
    {
        if (Name != Key)
            continue;
        if (Op == 0x08)
            return TRUE;
        /* Zero-argument method returning a literal. */
        if (Op == 0x14 && Value->End - Value->Data >= 3 && !(Value->Data[0] & 7) && Value->Data[1] == 0xa4)
        {
            Value->Data += 2;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOLEAN
HalpAmlMatchId(HALP_AML Device, ULONG Key, PCSTR String, ULONG Id)
{
    HALP_AML Value;
    ULONG64 Integer;

    if (!HalpAmlFind(Device, Key, &Value))
        return FALSE;
    if (*Value.Data == 0x0d)
        return Value.End - Value.Data == 9 && !strncmp((PCHAR)Value.Data + 1, String, 8);
    return HalpAmlInteger(&Value, &Integer) && Integer == Id;
}

static BOOLEAN
HalpAmlId(HALP_AML Device, PCSTR String, ULONG Id)
{
    return HalpAmlMatchId(Device, 'DIH_', String, Id) || HalpAmlMatchId(Device, 'DIC_', String, Id);
}

static BOOLEAN
HalpAmlResources(HALP_AML Device, PHALP_AML Resources)
{
    HALP_AML Value;
    ULONG64 Size;

    if (!HalpAmlFind(Device, 'SRC_', &Value) || *Value.Data++ != 0x11 || !HalpAmlPackage(&Value, Resources) ||
        !HalpAmlInteger(Resources, &Size) || Size > Resources->End - Resources->Data)
        return FALSE;

    Resources->End = Resources->Data + Size;
    return TRUE;
}

static PUCHAR
HalpAmlDescriptor(PHALP_AML Resources, PULONG Size)
{
    PUCHAR Data = Resources->Data;
    ULONG Length;

    if (Data == Resources->End || *Data == 0x79)
        return NULL;
    if (*Data & 0x80)
    {
        if (Resources->End - Data < 3)
            return NULL;
        Length = 3 + HalpAmlValue(Data + 1, 2);
    }
    else
    {
        Length = 1 + (*Data & 7);
    }
    if (Resources->End - Data < Length)
        return NULL;
    Resources->Data += Length;
    *Size = Length;
    return Data;
}

static ULONG
HalpAmlLink(HALP_AML Scope, ULONG Link, ULONG Index)
{
    HALP_AML Device, Resources;
    ULONG Name, Op, Size;
    PUCHAR Data;

    while (HalpAmlNext(&Scope, &Op, &Name, &Device))
    {
        if (Op != 0x5b82 || Name != Link || !HalpAmlId(Device, "PNP0C0F", 0x0f0cd041) ||
            !HalpAmlResources(Device, &Resources))
            continue;
        while ((Data = HalpAmlDescriptor(&Resources, &Size)))
        {
            if (Index-- == 0)
            {
                if (*Data == 0x89 && Size >= 9 && Data[4])
                    return HalpAmlValue(Data + 5, 4);
                return 0;
            }
        }
    }
    return 0;
}

static BOOLEAN
HalpAmlRouting(HALP_AML Scope, HALP_AML Device, PHALP_PCI_BUS Bus)
{
    HALP_AML Value, Table, Row;
    ULONG Link, Interrupt, Mask;
    ULONG64 Count, Address, Pin, Index;
    UCHAR Op;

    if (!HalpAmlFind(Device, 'TRP_', &Value))
        return TRUE;

    Op = *Value.Data++;
    if ((Op != 0x12 && Op != 0x13) || !HalpAmlPackage(&Value, &Table) || Table.Data == Table.End)
        return TRUE;
    if (Op == 0x12)
        Count = *Table.Data++;
    else if (!HalpAmlInteger(&Table, &Count))
        return TRUE;
    while (Count-- && Table.Data < Table.End)
    {
        if (*Table.Data++ != 0x12 || !HalpAmlPackage(&Table, &Row))
            break;
        if (Row.Data == Row.End || *Row.Data++ != 4 || !HalpAmlInteger(&Row, &Address) || !HalpAmlInteger(&Row, &Pin) ||
            Row.Data == Row.End || Pin > 3 || Address > 0x1fffff)
            continue;
        Link = 0;
        if (*Row.Data == 0 || *Row.Data == 0x0a || *Row.Data == 0x0b || *Row.Data == 0x0c || *Row.Data == 0x0e)
        {
            ULONG64 Source;
            if (!HalpAmlInteger(&Row, &Source) || Source)
                continue;
        }
        else if (!HalpAmlName(&Row, &Link))
            continue;
        if (!HalpAmlInteger(&Row, &Index) || Index > MAXULONG)
            continue;
        Interrupt = Link ? HalpAmlLink(Scope, Link, Index) : Index;
        Mask = (Address & 0xffff) == 0xffff ? 0xf800 : 0xff00;
        if (!HalpPciAddRoute(Bus, ((Address >> 16) << 11) | ((Address & 7) << 8), Mask, Pin + 1, MAXULONG, Interrupt))
            return FALSE;
    }
    return TRUE;
}

static BOOLEAN
HalpAmlBridge(HALP_AML Scope, HALP_AML Device, BOOLEAN Express)
{
    HALP_AML Value, Resources;
    ULONG64 Segment = 0, Number = 0, Base, Translation, Length;
    PHALP_PCI_BUS Bus;
    ULONG Size, Width;
    PUCHAR Data;

    if ((HalpAmlFind(Device, 'GES_', &Value) && !HalpAmlInteger(&Value, &Segment)) ||
        (HalpAmlFind(Device, 'NBB_', &Value) && !HalpAmlInteger(&Value, &Number)) || Segment > MAXUSHORT ||
        Number > 255)
        return TRUE;
    Bus = HalpPciFindBus((Segment << 8) | Number);
    if (!Bus)
        return TRUE;

    Bus->Express = Express;
    if (!Bus->Windows && HalpAmlResources(Device, &Resources))
    {
        while ((Data = HalpAmlDescriptor(&Resources, &Size)))
        {
            Width = *Data == 0x88 ? 2 : *Data == 0x87 ? 4 : *Data == 0x8a ? 8 : 0;
            if (!Width || Size < 6 + 5 * Width || (Data[4] & 1))
                continue;
            Base = HalpAmlValue(Data + 6 + Width, Width);
            Translation = HalpAmlValue(Data + 6 + 3 * Width, Width);
            Length = HalpAmlValue(Data + 6 + 4 * Width, Width);
            if (Data[3] == 2 && Base == Number && Length && Length <= 256 - Base)
                Bus->LastBus = Bus->Number + Length - 1;
            else if (
                Data[3] <= 1 &&
                !HalpPciAddWindow(Bus, Data[3] == 1, (Data[5] & 6) == 6, Base, Base + Translation, Length))
                return FALSE;
        }
    }
    return Bus->Routes || HalpAmlRouting(Scope, Device, Bus);
}

/* Host bridges can be children of ACPI system bus devices. */
typedef struct _HALP_AML_SCOPE
{
    struct _HALP_AML_SCOPE *Parent;
    HALP_AML Scope;
    HALP_AML Cursor;
} HALP_AML_SCOPE, *PHALP_AML_SCOPE;

static BOOLEAN
HalpAmlSystemBus(HALP_AML Scope)
{
    HALP_AML_SCOPE Root = {NULL, Scope, Scope};
    PHALP_AML_SCOPE Current = &Root, Parent;
    HALP_AML Device;
    ULONG Op, Name;
    BOOLEAN Express, Success = TRUE;

    while (Current)
    {
        if (!Success || !HalpAmlNext(&Current->Cursor, &Op, &Name, &Device))
        {
            Parent = Current->Parent;
            if (Parent)
                ExFreePoolWithTag(Current, TAG_PCI);
            Current = Parent;
            continue;
        }
        if (Op != 0x5b82 && Op != 0x10)
            continue;

        Express = HalpAmlId(Device, "PNP0A08", 0x080ad041);
        if (Express || HalpAmlId(Device, "PNP0A03", 0x030ad041))
        {
            Success = HalpAmlBridge(Current->Scope, Device, Express);
            continue;
        }

        /* Keep firmware-controlled nesting off the kernel stack. */
        Parent = Current;
        Current = HalpPciAllocate(sizeof(*Current));
        if (!Current)
        {
            Current = Parent;
            Success = FALSE;
            continue;
        }
        Current->Parent = Parent;
        Current->Scope = Current->Cursor = Device;
    }
    return Success;
}

BOOLEAN
HalpPciParseDsdt(PVOID Table)
{
    PDESCRIPTION_HEADER Header = Table;
    HALP_AML Root, Scope;
    ULONG Name, Op;

    if (Header->Signature != DSDT_SIGNATURE || Header->Length < sizeof(*Header))
        return TRUE;
    Root.Data = (PUCHAR)(Header + 1);
    Root.End = (PUCHAR)Header + Header->Length;
    while (HalpAmlNext(&Root, &Op, &Name, &Scope))
    {
        if (Op == 0x10 && Name == '_BS_' && !HalpAmlSystemBus(Scope))
            return FALSE;
    }
    return TRUE;
}
