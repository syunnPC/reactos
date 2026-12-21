/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * IA-64 integer ALU and compare instruction generation.
 */

/* Keep a slot number in the low nibble of the translation key. This lets
 * predicated operations and memory helpers resume inside a bundle. */
static BOOLEAN
Itanium(CPU *Cpu, TCGContext *s)
{
    BLOCK *B = s->Block;
    uint64_t Pc = B->Next & ~15ULL;
    uint64_t Words[2], Slots[3];
    unsigned Slot = B->Next & 15, Template, i, D, A, C;
    const IA64TemplateInfo *Format;
    Ia64Instruction Insn;
    const IA64IntegerOperands *Op = &Insn.operands.integer;
    PUCHAR P = GuestPointer(Cpu, Pc, 16, PF_X);
    bool Skip = false;

    if (!P || Slot > 2)
        return FALSE;
    RtlCopyMemory(Words, P, 16);
    Template = ia64_bundle_template_code(Words[0]);
    Format = ia64_template_info(Template);
    if (!Format->defined)
        return FALSE;
    for (i = 0; i < 3; i++)
        Slots[i] = ia64_bundle_slot(Words[0], Words[1], i);
    Insn = ia64_decode_insn(Format->units[Slot], Slots[Slot], Pc, Slot);
    ia64_apply_mlx_long_fixup(Template, Slots, Slot, &Insn, &Skip);
    if (!Insn.valid || Insn.placement_illegal || Insn.reserved_field)
        return FALSE;
    if (Insn.qp && B->Next != B->Pc)
    {
        B->Kind = Branch;
        return TRUE;
    }
    B->Predicate = Insn.qp;
    B->Next = Slot == 2 || Skip ? Pc + 16 : Pc + Slot + 1;
    D = Op->destination;
    A = Op->source1;
    C = Op->source2;
    switch (Insn.opcode)
    {
        case IA64_OP_NOP: break;
        case IA64_OP_MOVL: Immediate(s, D, Op->immediate); break;
        case IA64_OP_ADDS:
        case IA64_OP_ADDL:
            Immediate(s, TMP, Op->immediate);
            Alu(s, INDEX_op_add, 1, D, C, TMP);
            break;
        case IA64_OP_ADD: Alu(s, INDEX_op_add, 1, D, A, C); break;
        case IA64_OP_SUB: Alu(s, INDEX_op_sub, 1, D, A, C); break;
        case IA64_OP_AND: Alu(s, INDEX_op_and, 1, D, A, C); break;
        case IA64_OP_OR: Alu(s, INDEX_op_or, 1, D, A, C); break;
        case IA64_OP_XOR: Alu(s, INDEX_op_xor, 1, D, A, C); break;
        case IA64_OP_CMP_EQ:
        case IA64_OP_CMP4_EQ:
        case IA64_OP_CMP_EQ_IMM:
        case IA64_OP_CMP4_EQ_IMM:
            if (Insn.opcode == IA64_OP_CMP_EQ_IMM || Insn.opcode == IA64_OP_CMP4_EQ_IMM)
            {
                Immediate(s, TMP, Op->immediate);
                A = TMP;
            }
            i = Insn.opcode == IA64_OP_CMP_EQ || Insn.opcode == IA64_OP_CMP_EQ_IMM;
            if (Op->predicate1)
                Compare(s, i, PRED + Op->predicate1, A, C, TCG_COND_EQ);
            if (Op->predicate2)
                Compare(s, i, PRED + Op->predicate2, A, C, TCG_COND_NE);
            break;
        case IA64_OP_ALLOC:
            if ((Op->immediate >> 14) || (Op->immediate & 127) > 96)
                return FALSE;
            if (D) Alu(s, INDEX_op_or, 1, D, PFS, ZERO);
            Immediate(s, FRAME, Op->immediate);
            break;
        case IA64_OP_MOV_BRGR: Alu(s, INDEX_op_or, 1, D, BR + (A & 7), ZERO); break;
        case IA64_OP_MOV_GRBR: Alu(s, INDEX_op_or, 1, BR + (A & 7), D, ZERO); break;
        case IA64_OP_MOV_GRAR:
            if (A != 64) return FALSE;
            Alu(s, INDEX_op_or, 1, PFS, D, ZERO);
            break;
        case IA64_OP_LD1: case IA64_OP_LD2: case IA64_OP_LD4: case IA64_OP_LD8:
        case IA64_OP_ST1REL: case IA64_OP_ST2REL: case IA64_OP_ST4REL: case IA64_OP_ST8REL:
        case IA64_OP_ST1: case IA64_OP_ST2: case IA64_OP_ST4: case IA64_OP_ST8:
            if (Insn.reg_base_update) return FALSE;
            if (Insn.opcode >= IA64_OP_ST1REL)
                Memory(s, FALSE, A, C, 0, 1 << (Insn.opcode - IA64_OP_ST1REL));
            else if (Insn.opcode >= IA64_OP_ST1)
                Memory(s, FALSE, A, C, 0, 1 << (Insn.opcode - IA64_OP_ST1));
            else
                Memory(s, TRUE, D, C, 0, 1 << (Insn.opcode - IA64_OP_LD1));
            if (Insn.imm_base_update)
            {
                Immediate(s, TMP, Op->immediate);
                Alu(s, INDEX_op_add, 1, C, C, TMP);
            }
            break;
        case IA64_OP_BR_COND: case IA64_OP_BRL_COND:
        case IA64_OP_BR_CALL: case IA64_OP_BRL_CALL:
        case IA64_OP_BR_INDIRECT: case IA64_OP_BR_CALL_INDIRECT: case IA64_OP_BR_RET:
            if (Insn.opcode == IA64_OP_BR_INDIRECT || Insn.opcode == IA64_OP_BR_CALL_INDIRECT ||
                Insn.opcode == IA64_OP_BR_RET)
                Alu(s, INDEX_op_or, 1, ADDR, BR + Op->branch2, ZERO);
            else
                Immediate(s, ADDR, Pc + Op->immediate);
            if (Insn.opcode == IA64_OP_BR_CALL || Insn.opcode == IA64_OP_BRL_CALL ||
                Insn.opcode == IA64_OP_BR_CALL_INDIRECT)
            {
                Immediate(s, BR + Op->branch1, Pc + 16);
                B->Kind = Call;
            }
            else
                B->Kind = Insn.opcode == IA64_OP_BR_RET ? Return : Branch;
            B->Indirect = TRUE;
            break;
        case IA64_OP_BREAK:
            if (Op->immediate != 0x100000)
                return FALSE;
            B->Kind = Syscall;
            break;
        default: return FALSE;
    }
    if (D == 0)
        Immediate(s, 0, 0);
    return TRUE;
}
