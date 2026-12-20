/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 bundle display and call recognition
 */

#include <ntoskrnl.h>
#include "../kdb.h"

typedef struct _KDB_BUNDLE
{
    PCSTR Units;
    ULONG Stops;
    ULONG64 Slot[3];
} KDB_BUNDLE;

static
BOOLEAN
KdbpReadBundle(ULONG_PTR Address, KDB_BUNDLE *Bundle)
{
    static const CHAR Templates[][4] = {
        "MII", "MII", "MLX", "---", "MMI", "MMI", "MFI", "MMF",
        "MIB", "MBB", "---", "BBB", "MMB", "---", "MFB", "---"};
    KD_BREAKPOINT_TYPE Bits;
    ULONG Template, Index;

    if ((Address & 15) > 2 ||
        !NT_SUCCESS(KdbpSafeReadMemory(&Bits, (PVOID)(Address & ~15ULL), sizeof(Bits))))
        return FALSE;

    Template = Bits & 31;
    Bundle->Units = Templates[Template >> 1];
    Bundle->Stops = (Template & 1) << 2;
    if ((Template >> 1) == 1)
        Bundle->Stops |= 2;
    if ((Template >> 1) == 5)
        Bundle->Stops |= 1;

    for (Index = 0; Index < 3; Index++)
        Bundle->Slot[Index] = (Bits >> (5 + 41 * Index)) & ((1ULL << 41) - 1);
    return TRUE;
}

BOOLEAN
KdbpShouldStepOverInstruction(ULONG_PTR Address)
{
    KDB_BUNDLE Bundle;
    ULONG Index = Address & 15, Major;

    if (!KdbpReadBundle(Address, &Bundle))
        return FALSE;
    if (Bundle.Units[Index] == 'L')
        Index++;
    Major = Bundle.Slot[Index] >> 37;
    return (Bundle.Units[Index] == 'B' && (Major == 1 || Major == 5)) ||
           (Bundle.Units[Index] == 'X' && Major == 13);
}

LONG
KdbpGetInstLength(ULONG_PTR Address)
{
    /* The return address of a call is always the following bundle. */
    return (Address & 15) > 2 ? -1 : 16 - (LONG)(Address & 15);
}

static
LONG
KdbpSignedImmediate(ULONG Value, ULONG Width)
{
    ULONG Sign = 1UL << (Width - 1);
    return (LONG)((Value ^ Sign) - Sign);
}

static
VOID
KdbpPrintSlot(ULONG_PTR Base, CHAR Unit, ULONG64 Op, ULONG64 Extension)
{
    ULONG Major = Op >> 37, Sign = (Op >> 36) & 1;
    ULONG R1 = (Op >> 6) & 127, R2 = (Op >> 13) & 127, R3 = (Op >> 20) & 127;
    ULONG X6 = (Op >> 27) & 63, X3 = (Op >> 33) & 7;
    ULONG Imm = R2 | (((Op >> 27) & 511) << 7) | ((R3 >> 2) << 16);
    ULONG64 Target, Value;

    if (Unit == 'L')
    {
        KdbpPrint("extension 0x%I64x", Op);
        return;
    }
    if (Op & 63)
        KdbpPrint("(p%u) ", (ULONG)Op & 63);

    if (Major == 0 && !X6 && (!X3 || Unit == 'B'))
        KdbpPrint("break.%c 0x%x", Unit, (ULONG)((Op >> 6) & 0xFFFFF) | (Sign << 20));
    else if ((Unit == 'B' && Major == 2 && !X6) ||
             (Unit != 'B' && !Major && X6 == 1 && !X3 && !(Op & (1ULL << 26))))
        KdbpPrint("nop.%c 0x%x", Unit, (ULONG)((Op >> 6) & 0xFFFFF) | (Sign << 20));
    else if (Unit == 'M' && Major == 1 && X3 == 6)
        KdbpPrint("alloc r%u = ar.pfs, %u, %u, %u", R1, R2, R3, (X6 & 15) * 8);
    else if (Unit == 'M' && Major == 4 && !(Op & (1ULL << 27)) && ((Op >> 30) & 15) == 0)
        KdbpPrint("ld%u r%u = [r%u]", 1U << ((Op >> 28) & 3), R1, R3);
    else if (Unit == 'M' && Major == 4 && ((Op >> 30) & 15) == 12)
        KdbpPrint("st%u [r%u] = r%u", 1U << ((Op >> 28) & 3), R3, R2);
    else if ((Unit == 'I' || Unit == 'M') && Major == 8 && X3 == 4)
        KdbpPrint("adds r%u = %ld, r%u", R1, KdbpSignedImmediate(R2 | (X6 << 7) | (Sign << 13), 14), R3);
    else if ((Unit == 'I' || Unit == 'M') && Major == 9)
        KdbpPrint("addl r%u = %ld, r%u", R1, KdbpSignedImmediate(Imm | (Sign << 21), 22), R3 & 3);
    else if (Unit == 'X' && Major == 6)
    {
        Value = Imm | (Op & (1ULL << 21)) | (Extension << 22) | ((ULONG64)Sign << 63);
        KdbpPrint("movl r%u = 0x%I64x", R1, Value);
    }
    else if (Unit == 'B' && !Major && X6 == 0x21 && (R1 & 7) == 4)
        KdbpPrint("br.ret b%u", R2 & 7);
    else if (Unit == 'B' && Major == 1)
        KdbpPrint("br.call b%u = b%u", R1 & 7, R2 & 7);
    else if ((Unit == 'B' && (Major == 4 || Major == 5)) ||
             (Unit == 'X' && (Major == 12 || Major == 13)))
    {
        Value = (Op >> 13) & 0xFFFFF;
        if (Unit == 'X')
            Target = Base + ((Value | ((Extension >> 2) << 20) | ((ULONG64)Sign << 59)) << 4);
        else
            Target = Base + 16LL * KdbpSignedImmediate((ULONG)Value | (Sign << 20), 21);
        KdbpPrint(Unit == 'B' ? "br" : "brl");
        if (Major & 1)
            KdbpPrint(".call b%u =", R1 & 7);
        KdbpPrint(" 0x%p", Target);
    }
    else
    {
        /* Retain all operand bits for extensions and reserved encodings. */
        KdbpPrint("%c%X 0x%011I64x [6:12]=%u [13:19]=%u [20:26]=%u", Unit, Major, Op, R1, R2, R3);
    }
}

LONG
KdbpDisassemble(ULONG_PTR Address, ULONG IntelSyntax)
{
    KDB_BUNDLE Bundle;
    ULONG Index;

    if (!KdbpReadBundle(Address, &Bundle))
        return -1;
    KdbpPrint("[%s] { ", Bundle.Units);
    for (Index = 0; Index < 3; Index++)
    {
        KdbpPrint("%c%u: ", Index == (Address & 15) ? '>' : ' ', Index);
        KdbpPrintSlot(Address & ~15ULL, Bundle.Units[Index], Bundle.Slot[Index], Bundle.Slot[1]);
        if (Bundle.Stops & (1U << Index))
            KdbpPrint(";;");
        KdbpPrint(Index == 2 ? " }" : " | ");
    }
    return KdbpGetInstLength(Address);
}
