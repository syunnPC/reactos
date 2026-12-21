/*
 *  AArch64 translation
 *
 *  Copyright (c) 2013 Alexander Graf <agraf@suse.de>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>.
 */

/* Scalar subset adapted to the NT register file and block exits. */
static BOOLEAN
Arm64(CPU *Cpu, TCGContext *s)
{
    BLOCK *B = s->Block;
    uint64_t Pc = B->Next, Imm;
    ULONG I, D, N, M, Wide, Pos, Op;
    PUCHAR P = GuestPointer(Cpu, Pc, 4, PF_X);
    BOOLEAN Flags, Sub;

    if (!P || (Pc & 3))
        return FALSE;
    RtlCopyMemory(&I, P, 4);
    D = I & 31;
    N = (I >> 5) & 31;
    M = (I >> 16) & 31;
    Wide = I >> 31;
    B->Next += 4;
    if (I == 0xd4000001) /* svc #0 */
        B->Kind = Syscall;
    else if (I == 0xd503201f)
        return TRUE;
    else if ((I & 0x1f800000) == 0x12800000)
    {
        Pos = ((I >> 21) & 3) << 4;
        Imm = (uint64_t)((I >> 5) & 0xffff) << Pos;
        Op = (I >> 29) & 3;
        if ((!Wide && Pos >= 32) || Op == 1)
            return FALSE;
        if (D == 31)
            return TRUE;
        if (Op == 3) /* MOVK */
        {
            Immediate(s, TMP, ~(0xffffULL << Pos));
            Alu(s, INDEX_op_and, Wide, D, D, TMP);
            Immediate(s, TMP, Imm);
            Alu(s, INDEX_op_or, Wide, D, D, TMP);
        }
        else
        {
            if (Op == 0)
                Imm = ~Imm;
            Immediate(s, D, Wide ? Imm : (ULONG)Imm);
        }
    }
    else if ((I & 0x1f000000) == 0x10000000) /* ADR, ADRP */
    {
        int64_t Offset = ((LONG)(I << 8) >> 13) * 4 + (LONG)((I >> 29) & 3);
        if (D != 31)
            Immediate(s, D, Wide ? (Pc & ~4095ULL) + Offset * 4096 : Pc + Offset);
    }
    else if ((I & 0x1f800000) == 0x11000000 || (I & 0x1fe0fc00) == 0x0b000000)
    {
        Flags = (I >> 29) & 1;
        Sub = (I >> 30) & 1;
        if (I & (1 << 28))
        {
            Immediate(s, TMP, ((I >> 10) & 4095) << ((I & (1 << 22)) ? 12 : 0));
            M = TMP;
        }
        else
        {
            if (N == 31) N = ZERO;
            if (M == 31) M = ZERO;
            if (D == 31) D = ADDR;
        }
        if (Flags && D == 31) D = ADDR;
        Alu(s, Sub ? INDEX_op_sub : INDEX_op_add, Wide, D, N, M);
        if (Flags)
            Alu(s, INDEX_op_or, Wide, RESULT, D, ZERO);
    }
    else if ((I & 0x1fe0fc00) == 0x0a000000)
    {
        Op = (I >> 29) & 3;
        if (D == 31) D = ADDR;
        Alu(s, Op == 1 ? INDEX_op_or : Op == 2 ? INDEX_op_xor : INDEX_op_and,
            Wide, D, N == 31 ? ZERO : N, M == 31 ? ZERO : M);
        if (Op == 3)
            Alu(s, INDEX_op_or, Wide, RESULT, D, ZERO);
    }
    else if ((I & 0x7fe0ec10) == 0x7a400800) /* CCMP immediate, EQ/NE */
    {
        Immediate(s, TMP, M);
        Alu(s, INDEX_op_sub, Wide, TARGET, N == 31 ? ZERO : N, TMP);
        Immediate(s, TMP, !(I & 4)); /* Z bit in the fallback NZCV */
        SelectValue(s, 1, RESULT, TARGET, TMP, (I >> 12) & 1);
    }
    else if ((I & 0x7fe0ec00) == 0x1a800400) /* CSINC, EQ/NE */
    {
        Immediate(s, TMP, 1);
        Alu(s, INDEX_op_add, Wide, TMP, M == 31 ? ZERO : M, TMP);
        if (D != 31)
            SelectValue(s, Wide, D, N == 31 ? ZERO : N, TMP, (I >> 12) & 1);
    }
    else if ((I & 0x7c000000) == 0x14000000)
    {
        if (Wide)
            Immediate(s, 30, Pc + 4);
        B->Next = Pc + ((LONG)(I << 6) >> 4);
        B->Kind = Branch;
    }
    else if ((I & 0xff00001e) == 0x54000000)
        Conditional(s, 1, RESULT, I & 1, Pc + ((LONG)(I << 8) >> 13) * 4);
    else if ((I & 0x7e000000) == 0x34000000)
        Conditional(s, Wide, D == 31 ? ZERO : D, (I >> 24) & 1, Pc + ((LONG)(I << 8) >> 13) * 4);
    else if ((I & 0xfffffc1f) == 0xd61f0000 || (I & 0xfffffc1f) == 0xd63f0000 ||
             (I & 0xfffffc1f) == 0xd65f0000)
    {
        Alu(s, INDEX_op_or, 1, ADDR, N, ZERO);
        if (I & (1 << 21))
            Immediate(s, 30, Pc + 4);
        B->Kind = Branch;
        B->Indirect = TRUE;
    }
    else if ((I & 0x7f800000) == 0x29000000) /* LDP/STP, signed offset */
    {
        LONG Offset = ((LONG)(I << 10) >> 25) * (Wide ? 8 : 4);
        Memory(s, (I >> 22) & 1, D == 31 ? ZERO : D, N, Offset, Wide ? 8 : 4);
        B->Pair = TRUE;
        B->Reg2 = (I >> 10) & 31;
        if (B->Reg2 == 31) B->Reg2 = ZERO;
    }
    else if ((I & 0x3f800000) == 0x39000000)
        Memory(s, (I >> 22) & 1, D == 31 ? ZERO : D, N, ((I >> 10) & 4095) << (I >> 30), 1 << (I >> 30));
    else
        return FALSE;
    return TRUE;
}
