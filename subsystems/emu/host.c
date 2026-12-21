/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Scalar TCG lowering for the native NT calling conventions. */
#include "emu.h"

#define tcg_debug_assert(x) ASSERT(x)
#ifndef _M_IA64
static void tcg_out32(TCGContext *s, uint32_t Value)
{
    RtlCopyMemory(s->Cursor, &Value, 4);
    s->Cursor += 4;
}
#endif

#if defined(_M_AMD64) || defined(_M_IX86)
static void tcg_out8(TCGContext *s, uint8_t Value)
{
    *s->Cursor++ = Value;
}

#include "tcg/x86_64/tcg-target.c.inc"

#ifdef _M_IX86
/* ECX addresses the register file. Split 64-bit arithmetic into low and
 * high operations, retaining carry across loads and stores. */
static void
Word(TCGContext *s, unsigned Reg, unsigned Slot, unsigned High, BOOLEAN Write)
{
    tcg_out_opc(s, Write ? 0x89 : 0x8b, Reg, 1, 0);
    tcg_out8(s, 0x81 | (Reg << 3));
    tcg_out32(s, Slot * 8 + High * 4);
}

static BOOLEAN
EmitOp(TCGContext *s, TCGOp *Op)
{
    TCGArg *A = Op->args;
    unsigned High;
    int Alu;

    if (Op->opc == INDEX_op_setcond)
    {
        if (A[3] != TCG_COND_EQ && A[3] != TCG_COND_NE)
            return FALSE;
        Word(s, 0, A[1], 0, FALSE);
        Word(s, 2, A[2], 0, FALSE);
        tgen_arithr(s, ARITH_XOR, 0, 2);
        if (Op->type)
        {
            Word(s, 2, A[1], 1, FALSE);
            tcg_out8(s, 0x33); /* xor edx, [ecx + displacement] */
            tcg_out8(s, 0x91);
            tcg_out32(s, A[2] * 8 + 4);
            tgen_arithr(s, ARITH_OR, 0, 2);
        }
        tcg_out_modrm(s, (P_EXT | 0x90) + tcg_cond_to_jcc[A[3]], 0, 0);
        tcg_out_modrm(s, P_EXT | 0xb6, 0, 0);
        Word(s, 0, A[0], 0, TRUE);
        tgen_arithr(s, ARITH_XOR, 0, 0);
        Word(s, 0, A[0], 1, TRUE);
        return TRUE;
    }
    for (High = 0; High < 2; ++High)
    {
        if (High && !Op->type)
            tgen_arithr(s, ARITH_XOR, 0, 0);
        else if (Op->opc == INDEX_op_mov)
        {
            tcg_out8(s, 0xb8);
            tcg_out32(s, A[1] >> (High * 32));
        }
        else
        {
            Word(s, 0, A[1], High, FALSE);
            Word(s, 2, A[2], High, FALSE);
            switch (Op->opc)
            {
                case INDEX_op_add: Alu = High ? ARITH_ADC : ARITH_ADD; break;
                case INDEX_op_sub: Alu = High ? ARITH_SBB : ARITH_SUB; break;
                case INDEX_op_xor: Alu = ARITH_XOR; break;
                case INDEX_op_or: Alu = ARITH_OR; break;
                case INDEX_op_and: Alu = ARITH_AND; break;
                default: return FALSE;
            }
            tgen_arithr(s, Alu, 0, 2);
        }
        Word(s, 0, A[0], High, TRUE);
    }
    return TRUE;
}
#else
/* RCX holds the register file. Only volatile registers RAX and RDX are used. */
static void
AccessReg(TCGContext *s, unsigned Reg, unsigned Slot, BOOLEAN Write)
{
    tcg_out_opc(s, P_REXW | (Write ? 0x89 : 0x8b), Reg, 1, 0);
    tcg_out8(s, 0x81 | (Reg << 3));
    tcg_out32(s, Slot * 8);
}

static BOOLEAN
EmitOp(TCGContext *s, TCGOp *Op)
{
    TCGArg *A = Op->args;
    int Ext = Op->type ? P_REXW : 0;
    int Alu;

    if (Op->opc == INDEX_op_mov)
    {
        tcg_out_opc(s, 0xb8 | Ext, 0, 0, 0);
        tcg_out32(s, A[1]);
        if (Ext)
            tcg_out32(s, A[1] >> 32);
    }
    else
    {
        AccessReg(s, 0, A[1], FALSE);
        AccessReg(s, 2, A[2], FALSE);
        switch (Op->opc)
        {
            case INDEX_op_add: Alu = ARITH_ADD; break;
            case INDEX_op_sub: Alu = ARITH_SUB; break;
            case INDEX_op_xor: Alu = ARITH_XOR; break;
            case INDEX_op_or: Alu = ARITH_OR; break;
            case INDEX_op_and: Alu = ARITH_AND; break;
            case INDEX_op_setcond: Alu = ARITH_CMP; break;
            default: return FALSE;
        }
        tgen_arithr(s, Alu | Ext, 0, 2);
        if (Alu == ARITH_CMP)
        {
            tcg_out_modrm(s, (P_EXT | 0x90) + tcg_cond_to_jcc[A[3]], 0, 0);
            tcg_out_modrm(s, P_EXT | 0xb6, 0, 0);
        }
    }
    AccessReg(s, 0, A[0], TRUE);
    return TRUE;
}

#endif
#elif defined(_M_ARM64)
#include "tcg/aarch64/tcg-target.c.inc"

static BOOLEAN
EmitOp(TCGContext *s, TCGOp *Op)
{
    TCGArg *A = Op->args;
    ULONG Insn, Shift;

    if (Op->opc == INDEX_op_mov)
    {
        tcg_out_insn_movw(s, 0x52800000, Op->type, 1, A[1], 0);
        for (Shift = 16; Shift < (Op->type ? 64 : 32); Shift += 16)
            tcg_out_insn_movw(s, 0x72800000, Op->type, 1, A[1] >> Shift, Shift);
    }
    else
    {
        tcg_out_insn_ldst_uimm(s, 0xf8400000, 1, 0, A[1]);
        tcg_out_insn_ldst_uimm(s, 0xf8400000, 2, 0, A[2]);
        switch (Op->opc)
        {
            case INDEX_op_add: Insn = 0x0b000000; break;
            case INDEX_op_sub: Insn = 0x4b000000; break;
            case INDEX_op_xor: Insn = 0x4a000000; break;
            case INDEX_op_or: Insn = 0x2a000000; break;
            case INDEX_op_and: Insn = 0x0a000000; break;
            case INDEX_op_setcond: Insn = 0x6b000000; break;
            default: return FALSE;
        }
        tcg_out_insn_addsub_shift(s, Insn, Op->type, 1, 1, 2);
        if (Op->opc == INDEX_op_setcond)
            tcg_out_insn_csel(s, 0x1a800400, 0, 1, 31, 31, tcg_invert_cond(A[3]));
    }
    tcg_out_insn_ldst_uimm(s, 0xf8000000, 1, 0, A[0]);
    return TRUE;
}

#elif defined(_M_IA64)
#include "tcg/ia64/tcg-target.c.inc"
#endif

NTSTATUS
Compile(CPU *Cpu, BLOCK *Block)
{
    TCGContext *s = &Cpu->Tcg;
    ULONG Old;
    PVOID Base = Block->Code;
    SIZE_T Size = TB_BYTES;
    unsigned i;
    NTSTATUS Status;

    Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READWRITE, &Old);
    if (!NT_SUCCESS(Status))
        return Status;
    s->Cursor = Block->Code;
#ifdef _M_IX86
    tcg_out32(s, 0x04244c8b); /* mov ecx, [esp + 4] */
#endif
    for (i = 0; i < s->Count; ++i)
    {
        /* The largest expansion is ten Itanium bundles. */
        if (s->Cursor > Block->Code + TB_BYTES - 256 || !EmitOp(s, &s->Ops[i]))
            return STATUS_NOT_SUPPORTED;
    }
#if defined(_M_AMD64) || defined(_M_IX86)
    tcg_out8(s, 0xc3);
#elif defined(_M_ARM64)
    tcg_out32(s, 0xd65f03c0);
#elif defined(_M_IA64)
    Bundle(s, 0x11, NOP_SLOT, NOP_SLOT, 0x108001100ULL);
    for (i = 0; Block->Code + i < s->Cursor; i += 16)
        __asm__ volatile("fc %0;;" : : "r"(Block->Code + i) : "memory");
    __asm__ volatile("sync.i;; srlz.i;;" ::: "memory");
#endif
    Block->Length = s->Cursor - Block->Code;
    if (!Block->Length)
        return STATUS_ILLEGAL_INSTRUCTION;
    Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_EXECUTE_READ, &Old);
    if (!NT_SUCCESS(Status))
        return Status;
    return NtFlushInstructionCache(NtCurrentProcess(), Block->Code, Block->Length);
}
