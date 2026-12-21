/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "emu.h"
#include "target/ia64/decode/decode.h"

/* Per-translation context. Fixed-size scalar operations need no global pool. */
static TCGOp *
tcg_emit_op(TCGContext *s, TCGOpcode Opc, unsigned Count)
{
    TCGOp *Op = &s->Ops[s->Count++];
    Op->opc = Opc;
    return Op;
}

#include "tcg/tcg-op.c.inc"

static void
Immediate(TCGContext *s, unsigned Rd, uint64_t Value)
{
    tcg_gen_op2(s, INDEX_op_mov, 1, Rd, Value);
}

static void
Alu(TCGContext *s, TCGOpcode Opc, unsigned Wide, unsigned D, unsigned A, unsigned B)
{
    tcg_gen_op3(s, Opc, Wide, D, A, B);
}

static void
Compare(TCGContext *s, unsigned Wide, unsigned D, unsigned A, unsigned B, TCGCond Cond)
{
    tcg_gen_op4(s, INDEX_op_setcond, Wide, D, A, B, Cond);
}

static void
Conditional(TCGContext *s, unsigned Wide, unsigned Reg, BOOLEAN Nonzero, uint64_t Target)
{
    Compare(s, Wide, TAKEN, Reg, ZERO, Nonzero ? TCG_COND_NE : TCG_COND_EQ);
    s->Block->Kind = Branch;
    s->Block->Taken = Target;
    s->Block->Conditional = TRUE;
}

/* Select A or B without branches. A one-bit condition becomes a full mask. */
static void
SelectValue(TCGContext *s, unsigned Wide, unsigned D, unsigned A, unsigned B, BOOLEAN Nonzero)
{
    Compare(s, 1, TAKEN, RESULT, ZERO, Nonzero ? TCG_COND_NE : TCG_COND_EQ);
    Alu(s, INDEX_op_sub, Wide, TAKEN, ZERO, TAKEN);
    Alu(s, INDEX_op_xor, Wide, ADDR, A, B);
    Alu(s, INDEX_op_and, Wide, ADDR, ADDR, TAKEN);
    Alu(s, INDEX_op_xor, Wide, D, ADDR, B);
}

static void
Memory(TCGContext *s, BOOLEAN Read, unsigned Rd, unsigned Rn, uint64_t Offset, unsigned Size)
{
    Immediate(s, TMP, Offset);
    Alu(s, INDEX_op_add, 1, ADDR, Rn, TMP);
    s->Block->Kind = Read ? Load : Store;
    s->Block->Size = Size;
    s->Block->Reg = Rd;
}

#include "qemu/target/arm/tcg/translate-a64.c.inc"
#include "qemu/target/i386/tcg/emit.c.inc"
#include "qemu/target/ia64/translate/gen-integer.c.inc"

NTSTATUS
Translate(CPU *Cpu, BLOCK *Block)
{
    TCGContext *s = &Cpu->Tcg;
    BOOLEAN Ok;

    s->Count = 0;
    s->Block = Block;
    Block->Next = Block->Pc;
    do
    {
        if (Cpu->Machine == IMAGE_FILE_MACHINE_ARM64)
            Ok = Arm64(Cpu, s);
        else if (Cpu->Machine == IMAGE_FILE_MACHINE_IA64)
            Ok = Itanium(Cpu, s);
        else
            Ok = X86(Cpu, s);
        if (!Ok)
        {
            DbgPrint("NTTCG: unsupported instruction at %I64x (machine %x)\n",
                     Block->Next, Cpu->Machine);
            return STATUS_ILLEGAL_INSTRUCTION;
        }
    } while (Block->Kind == ContinueBlock && !Block->Predicate && s->Count < MAX_OPS - 8 &&
             Block->Next - Block->Pc < 64);

    /* A pure control transfer still has an explicit guest PC write. */
    Immediate(s, TARGET, Block->Next);
    return Compile(Cpu, Block);
}
