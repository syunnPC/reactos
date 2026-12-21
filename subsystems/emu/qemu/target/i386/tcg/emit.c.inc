/*
 * New-style TCG opcode generator for i386 instructions
 *
 *  Copyright (c) 2022 Red Hat, Inc.
 *
 * Author: Paolo Bonzini <pbonzini@redhat.com>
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

/* Integer register and immediate forms, with ZF and SF live at block exits. */
static BOOLEAN
X86(CPU *Cpu, TCGContext *s)
{
    BLOCK *B = s->Block;
    uint64_t Pc = B->Next, Imm = 0;
    BOOLEAN LongMode = Cpu->Machine == IMAGE_FILE_MACHINE_AMD64;
    UCHAR Bytes[15] = {0};
    unsigned Len = 0, Rex = 0, I, D, N, Mod, Wide, Size, Count = 0;
    TCGOpcode Opc;
    PUCHAR P;

    while (Count < sizeof(Bytes) && (P = GuestPointer(Cpu, Pc + Count, 1, PF_X)))
    {
        Bytes[Count++] = *P;
    }
    I = Bytes[Len++];
    /* Absolute FS/GS loads and stores used by NT's inline TEB accessors. */
    if (Cpu->Teb && I == (LongMode ? 0x65 : 0x64))
    {
        ULONG Offset;
        I = Bytes[Len++];
        if (LongMode && (I & 0xf0) == 0x40)
        {
            Rex = I;
            I = Bytes[Len++];
        }
        if (I == 0x8b || I == 0x89)
        {
            Mod = Bytes[Len++];
            if (LongMode ? ((Mod & 0xc7) != 4 || Bytes[Len++] != 0x25) : (Mod & 0xc7) != 5)
                return FALSE;
            N = ((Mod >> 3) & 7) | ((Rex & 4) << 1);
        }
        else if (!LongMode && (I == 0xa1 || I == 0xa3))
            N = 0;
        else
            return FALSE;
        RtlCopyMemory(&Offset, Bytes + Len, 4);
        Len += 4;
        Memory(s, I == 0x8b || I == 0xa1, N, ZERO, Cpu->Teb + (LONG)Offset, Rex & 8 ? 8 : 4);
        B->Next = Pc + Len;
        return Len <= Count;
    }
    if (LongMode && (I & 0xf0) == 0x40)
    {
        Rex = I;
        I = Bytes[Len++];
    }
    Wide = (Rex >> 3) & 1;
    if ((I & 0xf8) == 0xb8)
    {
        Size = Wide ? 8 : 4;
        RtlCopyMemory(&Imm, Bytes + Len, Size);
        Len += Size;
        Immediate(s, (I & 7) | ((Rex & 1) << 3), Imm);
    }
    else if ((I == 0x0f && LongMode && Bytes[Len] == 5) ||
             (I == 0xcd && !LongMode && Bytes[Len] == 0x80))
    {
        B->Kind = Syscall;
        Len++;
    }
    else if (I == 0x0f && (Bytes[Len] & 0xfe) == 0x44)
    {
        I = Bytes[Len++];
        Mod = Bytes[Len++];
        if ((Mod >> 6) != 3) return FALSE;
        D = ((Mod >> 3) & 7) | ((Rex & 4) << 1);
        N = (Mod & 7) | ((Rex & 1) << 3);
        SelectValue(s, Wide, D, N, D, I & 1);
    }
    else if (I == 0x0f && ((Bytes[Len] & 0xfe) == 0x94 || Bytes[Len] == 0xb6))
    {
        I = Bytes[Len++];
        Mod = Bytes[Len++];
        if ((Mod >> 6) != 3 || (!Rex && (Mod & 7) > 3)) return FALSE;
        D = ((Mod >> 3) & 7) | ((Rex & 4) << 1);
        N = (Mod & 7) | ((Rex & 1) << 3);
        if (I == 0xb6)
        {
            Immediate(s, TMP, 255);
            Alu(s, INDEX_op_and, 1, D, N, TMP);
        }
        else
        {
            Compare(s, 1, TAKEN, RESULT, ZERO, (I & 1) ? TCG_COND_NE : TCG_COND_EQ);
            Immediate(s, TMP, ~255ULL);
            Alu(s, INDEX_op_and, 1, N, N, TMP);
            Alu(s, INDEX_op_or, 1, N, N, TAKEN);
        }
    }
    else if (I == 0x78 || I == 0x79)
    {
        LONG Offset = (CHAR)Bytes[Len++];
        Conditional(s, 1, SIGN, !(I & 1), Pc + Len + Offset);
    }
    else if (I == 0x74 || I == 0x75)
    {
        LONG Offset = (CHAR)Bytes[Len++];
        Conditional(s, 1, RESULT, I & 1, Pc + Len + Offset);
    }
    else if (I == 0xeb || I == 0xe9)
    {
        LONG Offset;
        if (I == 0xeb)
            Offset = (CHAR)Bytes[Len++];
        else
        {
            RtlCopyMemory(&Offset, Bytes + Len, 4);
            Len += 4;
        }
        B->Next = Pc + Len + Offset;
        B->Kind = Branch;
        return Len <= Count;
    }
    else if (I == 0xe8)
    {
        LONG Offset;
        RtlCopyMemory(&Offset, Bytes + Len, 4);
        Len += 4;
        Size = LongMode ? 8 : 4;
        Immediate(s, TMP, Size);
        Alu(s, INDEX_op_sub, LongMode, 4, 4, TMP);
        Immediate(s, TAKEN, Pc + Len);
        Memory(s, FALSE, TAKEN, 4, 0, Size);
        B->Next = Pc + Len + Offset;
        return Len <= Count;
    }
    else if (I == 0xc3)
        B->Kind = Return;
    else if ((I & 0xf8) == 0x50)
    {
        Size = LongMode ? 8 : 4;
        Alu(s, INDEX_op_or, LongMode, TAKEN, (I & 7) | ((Rex & 1) << 3), ZERO);
        Immediate(s, TMP, Size);
        Alu(s, INDEX_op_sub, LongMode, 4, 4, TMP);
        Memory(s, FALSE, TAKEN, 4, 0, Size);
    }
    else if (!LongMode && (I == 0x6a || I == 0x68))
    {
        if (I == 0x6a)
            Imm = (ULONG)(LONG)(CHAR)Bytes[Len++];
        else
        {
            RtlCopyMemory(&Imm, Bytes + Len, 4);
            Len += 4;
        }
        Immediate(s, TMP, 4);
        Alu(s, INDEX_op_sub, 0, 4, 4, TMP);
        Immediate(s, TAKEN, Imm);
        Memory(s, FALSE, TAKEN, 4, 0, 4);
    }
    else if (I != 0x90)
    {
        Mod = Bytes[Len++];
        D = (Mod & 7) | ((Rex & 1) << 3);
        N = ((Mod >> 3) & 7) | ((Rex & 4) << 1);
        if ((Mod >> 6) != 3)
        {
            if ((Mod & 7) == 4)
            {
                if (Bytes[Len++] != 0x24) return FALSE;
            }
            if ((Mod & 0xc7) == 5 || (Mod >> 6) == 2)
            {
                LONG Disp;
                RtlCopyMemory(&Disp, Bytes + Len, 4);
                Len += 4;
                Imm = Disp;
                if ((Mod & 0xc7) == 5)
                {
                    D = ZERO;
                    Imm = LongMode ? Pc + Len + Disp : (ULONG)Disp;
                }
            }
            else if ((Mod >> 6) == 1)
                Imm = (CHAR)Bytes[Len++];
            if (I == 0x83 && N == 7)
            {
                if ((Mod & 0xc7) == 5 && LongMode) ++Imm;
                Memory(s, TRUE, RESULT, D, Imm, Wide ? 8 : 4);
                B->Kind = CompareLoad;
                B->CompareValue = (int64_t)(CHAR)Bytes[Len++];
            }
            else if (I == 0xc7 && N == 0)
            {
                LONG Value;
                RtlCopyMemory(&Value, Bytes + Len, 4);
                Len += 4;
                if ((Mod & 0xc7) == 5 && LongMode) Imm += 4;
                Immediate(s, TAKEN, Value);
                Memory(s, FALSE, TAKEN, D, Imm, Wide ? 8 : 4);
            }
            else if (I == 0x8d)
            {
                Immediate(s, TMP, Imm);
                Alu(s, INDEX_op_add, Wide, N, D, TMP);
            }
            else if (I == 0x8b || I == 0x89)
                Memory(s, I == 0x8b, N, D, Imm, Wide ? 8 : 4);
            else if (I == 0xff && (N == 2 || N == 4))
            {
                Memory(s, TRUE, ADDR, D, Imm, LongMode ? 8 : 4);
                B->Kind = Call;
                B->Indirect = N == 2;
            }
            else
                return FALSE;
        }
        else if (I == 0x89 || I == 0x8b)
            Alu(s, INDEX_op_or, Wide, I == 0x89 ? D : N, I == 0x89 ? N : D, ZERO);
        else
        {
            if (I == 0x83 || I == 0x81 || (I == 0xc7 && N == 0))
            {
                LONG Value;
                if (I == 0x83)
                    Value = (CHAR)Bytes[Len++];
                else
                {
                    RtlCopyMemory(&Value, Bytes + Len, 4);
                    Len += 4;
                }
                if (I == 0xc7)
                {
                    Immediate(s, D, Wide ? (uint64_t)(int64_t)Value : (ULONG)Value);
                    B->Next = Pc + Len;
                    return Len <= Count;
                }
                Immediate(s, TMP, Value);
                I = (N << 3) | 1;
                N = TMP;
            }
            switch (I)
            {
                case 0x01: Opc = INDEX_op_add; break;
                case 0x09: Opc = INDEX_op_or; break;
                case 0x21: case 0x85: Opc = INDEX_op_and; break;
                case 0x29: case 0x39: Opc = INDEX_op_sub; break;
                case 0x31: Opc = INDEX_op_xor; break;
                default: return FALSE;
            }
            Alu(s, Opc, Wide, RESULT, D, N);
            Immediate(s, TMP, Wide ? 1ULL << 63 : 1ULL << 31);
            Alu(s, INDEX_op_and, Wide, SIGN, RESULT, TMP);
            if (I != 0x39 && I != 0x85)
                Alu(s, INDEX_op_or, Wide, D, RESULT, ZERO);
        }
    }
    B->Next = Pc + Len;
    return Len <= Count;
}
