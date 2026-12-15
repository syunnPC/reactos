/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     AArch64 instruction display and call recognition
 */

#include <ntoskrnl.h>
#include "../kdb.h"

static
BOOLEAN
KdbpIsCall(
    _In_ ULONG Instruction)
{
    return (Instruction >> 26) == 0x25 || (Instruction & 0xFFFFFC1F) == 0xD63F0000;
}

BOOLEAN
KdbpShouldStepOverInstruction(
    _In_ ULONG_PTR Address)
{
    ULONG Instruction;

    if (!NT_SUCCESS(KdbpSafeReadMemory(&Instruction, (PVOID)Address, sizeof(Instruction))))
    {
        KdbPrintf("Couldn't access memory at 0x%p\n", Address);
        return FALSE;
    }
    return KdbpIsCall(Instruction);
}

LONG
KdbpGetInstLength(
    _In_ ULONG_PTR Address)
{
    return (Address & 3) ? -1 : sizeof(ULONG);
}

static
PCSTR
KdbpReg(
    _In_ ULONG Index,
    _In_ BOOLEAN Wide,
    _In_ BOOLEAN Stack)
{
    static const PCSTR Names[2][32] = {
        {"w0",  "w1",  "w2",  "w3",  "w4",  "w5",  "w6",  "w7",  "w8",  "w9",  "w10",
         "w11", "w12", "w13", "w14", "w15", "w16", "w17", "w18", "w19", "w20", "w21",
         "w22", "w23", "w24", "w25", "w26", "w27", "w28", "w29", "w30", "wzr"},
        {"x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",  "x8",  "x9",  "x10",
         "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x19", "x20", "x21",
         "x22", "x23", "x24", "x25", "x26", "x27", "x28", "fp",  "lr",  "xzr"}};

    if (Index == 31 && Stack)
        return Wide ? "sp" : "wsp";
    return Names[Wide][Index];
}

LONG
KdbpDisassemble(
    _In_ ULONG_PTR Address,
    _In_ ULONG IntelSyntax)
{
    static const PCSTR Conditions[] = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                                       "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};
    ULONG Op, Rd, Rn, Rm, Size, Mode;
    LONG Offset;
    BOOLEAN Wide;

    if (KdbpGetInstLength(Address) < 0 || !NT_SUCCESS(KdbpSafeReadMemory(&Op, (PVOID)Address, sizeof(Op))))
        return -1;

    Rd = Op & 31;
    Rn = (Op >> 5) & 31;
    Rm = (Op >> 16) & 31;
    Wide = Op >> 31;
    Offset = ((LONG)(Op << 8) >> 13) * 4; /* signed imm19 scaled by four */
    KdbpPrint("%08lx  ", Op);
    if (Op == 0xD503201F)
        KdbpPrint("nop");
    else if (Op == 0xD69F03E0)
        KdbpPrint("eret");
    else if ((Op & 0xFFE0001F) == 0xD4200000 || (Op & 0xFFE0001F) == 0xD4000001)
        KdbpPrint("%s #0x%lx", Rd ? "svc" : "brk", (Op >> 5) & 0xFFFF);
    else if ((Op & 0x7C000000) == 0x14000000)
        KdbpPrint("%s 0x%p", KdbpIsCall(Op) ? "bl" : "b", Address + ((LONG)(Op << 6) >> 4));
    else if ((Op & 0xFFFFFC1F) == 0xD65F0000)
        KdbpPrint("ret %s", KdbpReg(Rn, TRUE, FALSE));
    else if ((Op & 0xFFDFFC1F) == 0xD61F0000)
        KdbpPrint("%s %s", KdbpIsCall(Op) ? "blr" : "br", KdbpReg(Rn, TRUE, FALSE));
    else if ((Op & 0xFF000010) == 0x54000000)
        KdbpPrint("b.%s 0x%p", Conditions[Op & 15], Address + Offset);
    else if ((Op & 0x7E000000) == 0x34000000)
        KdbpPrint("%s %s, 0x%p", (Op & (1 << 24)) ? "cbnz" : "cbz", KdbpReg(Rd, Wide, FALSE), Address + Offset);
    else if ((Op & 0x7E000000) == 0x36000000)
        KdbpPrint(
            "%s %s, #%u, 0x%p", (Op & (1 << 24)) ? "tbnz" : "tbz", KdbpReg(Rd, Wide, FALSE),
            (Wide << 5) | ((Op >> 19) & 31), Address + ((LONG)(Op << 13) >> 18) * 4);
    else if ((Op & 0x1F000000) == 0x10000000)
    {
        Offset |= (Op >> 29) & 3;
        KdbpPrint(
            "%s %s, 0x%p", Wide ? "adrp" : "adr", KdbpReg(Rd, TRUE, FALSE),
            Wide ? (Address & ~0xFFFULL) + (LONG64)Offset * 4096 : Address + Offset);
    }
    else if ((Op & 0x1F800000) == 0x11000000)
    {
        BOOLEAN Flags = (Op >> 29) & 1;
        KdbpPrint(
            "%s%s %s, %s, #0x%lx", (Op & (1 << 30)) ? "sub" : "add", Flags ? "s" : "", KdbpReg(Rd, Wide, !Flags),
            KdbpReg(Rn, Wide, TRUE), ((Op >> 10) & 0xFFF) << ((Op & (1 << 22)) ? 12 : 0));
    }
    else if ((Op & 0x1FE0FC00) == 0x0B000000)
    {
        BOOLEAN Flags = (Op >> 29) & 1;
        BOOLEAN Subtract = (Op >> 30) & 1;

        if (Flags && Rd == 31)
            KdbpPrint("%s ", Subtract ? "cmp" : "cmn");
        else
            KdbpPrint("%s%s %s, ", Subtract ? "sub" : "add", Flags ? "s" : "", KdbpReg(Rd, Wide, FALSE));
        KdbpPrint("%s, %s", KdbpReg(Rn, Wide, FALSE), KdbpReg(Rm, Wide, FALSE));
    }
    else if ((Op & 0x7FE0FFE0) == 0x2A0003E0)
        KdbpPrint("mov %s, %s", KdbpReg(Rd, Wide, FALSE), KdbpReg(Rm, Wide, FALSE));
    else if ((Op & 0x3FC00000) == 0x39000000 || (Op & 0x3FC00000) == 0x39400000)
    {
        Size = Op >> 30;
        KdbpPrint(
            "%s%s %s, [%s, #0x%lx]", (Op & (1 << 22)) ? "ldr" : "str",
            Size == 0   ? "b"
            : Size == 1 ? "h"
                        : "",
            KdbpReg(Rd, Size == 3, FALSE), KdbpReg(Rn, TRUE, TRUE), ((Op >> 10) & 0xFFF) << Size);
    }
    else if ((Op & 0x7E000000) == 0x28000000 && (Op & (3 << 23)))
    {
        Mode = (Op >> 23) & 3;
        Offset = ((LONG)(Op << 10) >> 25) * (Wide ? 8 : 4);
        KdbpPrint(
            "%s %s, %s, [%s%s, #%ld%s", (Op & (1 << 22)) ? "ldp" : "stp", KdbpReg(Rd, Wide, FALSE),
            KdbpReg((Op >> 10) & 31, Wide, FALSE), KdbpReg(Rn, TRUE, TRUE), Mode == 1 ? "]" : "", Offset,
            Mode == 1   ? ""
            : Mode == 2 ? "]"
                        : "]!");
    }
    else
        KdbpPrint(".inst 0x%08lx", Op);

    return sizeof(Op);
}
