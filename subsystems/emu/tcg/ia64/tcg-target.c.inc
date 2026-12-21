/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Leaf TBs take the register file in r32 and leave ar.pfs and b0 intact. */
#define NOP_SLOT 0x8000000ULL

static void
Bundle(TCGContext *s, unsigned Template, uint64_t M, uint64_t I, uint64_t X)
{
    uint64_t *Words = (uint64_t *)s->Cursor;
    Words[0] = Template | (M << 5) | (I << 46);
    Words[1] = (I >> 18) | (X << 23);
    s->Cursor += 16;
}

static void
Address(TCGContext *s, unsigned Slot)
{
    uint64_t Offset = Slot * 8;
    /* adds r14 = offset, r32 */
    Bundle(s, 1, NOP_SLOT, 0x10802000380ULL | ((Offset & 127) << 13) |
           ((Offset >> 7) << 27), NOP_SLOT);
}

static BOOLEAN
EmitOp(TCGContext *s, TCGOp *Op)
{
    TCGArg *A = Op->args;
    uint64_t V = A[1], Insn;
    unsigned Invert = 0;

    if (Op->opc == INDEX_op_mov)
    {
        if (!Op->type)
            V = (ULONG)V;
        /* MLX movl r15 = imm64 */
        Insn = 0xc0000003c0ULL | ((V & 127) << 13) | (((V >> 7) & 511) << 27) |
               (((V >> 16) & 31) << 22) | (V & (1 << 21)) | ((V >> 63) << 36);
        Bundle(s, 5, NOP_SLOT, (V >> 22) & 0x1ffffffffffULL, Insn);
    }
    else
    {
        Address(s, A[1]);
        Bundle(s, 1, 0x80c0e003c0ULL, NOP_SLOT, NOP_SLOT); /* ld8 r15 = [r14] */
        Address(s, A[2]);
        Bundle(s, 1, 0x80c0e00400ULL, NOP_SLOT, NOP_SLOT); /* ld8 r16 = [r14] */
        switch (Op->opc)
        {
            case INDEX_op_add: Insn = 0x1000101e3c0ULL; break;
            case INDEX_op_sub: Insn = 0x1002901e3c0ULL; break;
            case INDEX_op_xor: Insn = 0x1007901e3c0ULL; break;
            case INDEX_op_or:  Insn = 0x1007101e3c0ULL; break;
            case INDEX_op_and: Insn = 0x1006101e3c0ULL; break;
            case INDEX_op_setcond:
                Invert = A[3] & 1;
                switch (A[3] & ~1)
                {
                    case TCG_COND_EQ: Insn = 0x1c03901e180ULL; break;
                    case TCG_COND_LT: Insn = 0x1803901e180ULL; break;
                    case TCG_COND_LTU: Insn = 0x1a03901e180ULL; break;
                    default: return FALSE;
                }
                if (!Op->type)
                    Insn |= 1ULL << 34;
                break;
            default: return FALSE;
        }
        Bundle(s, 1, NOP_SLOT, Insn, NOP_SLOT);
        if (Op->opc == INDEX_op_setcond)
            Bundle(s, 1, NOP_SLOT, 0x120000023c6ULL ^ Invert, 0x120000003c7ULL ^ Invert);
        else if (!Op->type)
            Bundle(s, 1, NOP_SLOT, 0x90f003c0ULL, NOP_SLOT); /* zxt4 r15 = r15 */
    }
    Address(s, A[0]);
    Bundle(s, 1, 0x8cc0e1e000ULL, NOP_SLOT, NOP_SLOT); /* st8 [r14] = r15 */
    return TRUE;
}
