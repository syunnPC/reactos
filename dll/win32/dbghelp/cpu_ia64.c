/* SPDX-License-Identifier: LGPL-2.1-or-later */

#define NONAMELESSUNION
#define NONAMELESSSTRUCT
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "dbghelp_private.h"
#include "wine/debug.h"

static BOOL ia64_get_addr(HANDLE thread, const CONTEXT *ctx, enum cpu_addr kind, ADDRESS64 *addr)
{
    addr->Mode = AddrModeFlat;
    addr->Segment = 0;
    switch (kind)
    {
    case cpu_addr_pc:
        /* Unwind descriptors number the slots within a bundle. */
        addr->Offset = ctx->StIIP | ((ctx->StIPSR >> 41) & 3);
        return TRUE;
    case cpu_addr_stack:
    case cpu_addr_frame:
        addr->Offset = ctx->IntSp;
        return TRUE;
    default:
        return FALSE;
    }
}

static BOOL ia64_stack_walk(struct cpu_stack_walk *csw, STACKFRAME64 *frame, union ctx *context)
{
    CONTEXT *ctx;
    FRAME_POINTERS pointers;
    PRUNTIME_FUNCTION function;
    DWORD64 base = 0, gp, pc;
    BOOLEAN in_function;

    if (!context || !context->ctx.StIIP) return FALSE;
    ctx = &context->ctx;
    if (frame->Reserved[0])
    {
        /* RtlVirtualUnwind reads both stacks directly in the caller's address space. */
        if (csw->hProcess != GetCurrentProcess() &&
            GetProcessId(csw->hProcess) != GetCurrentProcessId()) return FALSE;
        pc = frame->AddrPC.Offset;
        function = RtlLookupFunctionEntry(pc, &base, &gp);
        if (!RtlVirtualUnwind(base, pc, function, ctx, &in_function, &pointers, NULL))
            return FALSE;
        if (pc == ctx->StIIP && frame->AddrStack.Offset == ctx->IntSp &&
            frame->AddrBStore.Offset == ctx->RsBSP) return FALSE;
    }

    ia64_get_addr(csw->hThread, ctx, cpu_addr_pc, &frame->AddrPC);
    ia64_get_addr(csw->hThread, ctx, cpu_addr_frame, &frame->AddrFrame);
    ia64_get_addr(csw->hThread, ctx, cpu_addr_stack, &frame->AddrStack);
    frame->AddrBStore.Mode = frame->AddrReturn.Mode = AddrModeFlat;
    frame->AddrBStore.Offset = ctx->RsBSP;
    frame->AddrReturn.Offset = ctx->BrRp;
    frame->Virtual = TRUE;
    frame->Reserved[0] = 1;
    return TRUE;
}

static unsigned ia64_map_dwarf_register(unsigned reg, const struct module *module, BOOL eh_frame)
{
    if (reg < 128) return CV_IA64_IntR0 + reg;
    if (reg < 256) return CV_IA64_FltF0 + reg - 128;
    if (reg >= 320 && reg < 328) return CV_IA64_Br0 + reg - 320;
    return CV_IA64_NOREG;
}

static void *ia64_fetch_context_reg(union ctx *context, unsigned reg, unsigned *size)
{
    CONTEXT *ctx = &context->ctx;
    *size = sizeof(DWORD64);
    if (reg == CV_IA64_Ip) return &ctx->StIIP;
    if (reg == CV_IA64_Preds) return &ctx->Preds;
    if (reg >= CV_IA64_Br0 && reg < CV_IA64_Br0 + 8)
        return &ctx->BrRp + (reg - CV_IA64_Br0);
    if (reg > CV_IA64_IntR0 && reg < CV_IA64_IntR0 + 32)
        return &ctx->IntGp + (reg - CV_IA64_IntR0 - 1);
    if (reg >= CV_IA64_FltF0 + 2 && reg < CV_IA64_FltF0 + 128)
    {
        *size = sizeof(ctx->FltS0);
        return &ctx->FltS0 + (reg - CV_IA64_FltF0 - 2);
    }
    return NULL;
}

static const char *ia64_fetch_regname(unsigned reg)
{
    if (reg == CV_IA64_Ip) return "ip";
    if (reg == CV_IA64_Preds) return "pr";
    if (reg >= CV_IA64_Br0 && reg < CV_IA64_Br0 + 8)
        return wine_dbg_sprintf("b%u", reg - CV_IA64_Br0);
    if (reg >= CV_IA64_IntR0 && reg < CV_IA64_IntR0 + 128)
        return wine_dbg_sprintf("r%u", reg - CV_IA64_IntR0);
    if (reg >= CV_IA64_FltF0 && reg < CV_IA64_FltF0 + 128)
        return wine_dbg_sprintf("f%u", reg - CV_IA64_FltF0);
    return NULL;
}

static BOOL ia64_fetch_minidump_thread(struct dump_context *dc, unsigned index, unsigned flags,
                                       const CONTEXT *ctx)
{
    if (ctx->ContextFlags && (flags & ThreadWriteInstructionWindow))
    {
        ULONG64 base = ctx->StIIP <= 0x80 ? 0 : ctx->StIIP - 0x80;
        minidump_add_memory_block(dc, base, ctx->StIIP + 0x80 - base, 0);
    }
    return TRUE;
}

static BOOL ia64_fetch_minidump_module(struct dump_context *dc, unsigned index, unsigned flags)
{
    /* IA-64 has no separate FPO stream. */
    return FALSE;
}

DECLSPEC_HIDDEN struct cpu cpu_ia64 = {
    IMAGE_FILE_MACHINE_IA64, 8, CV_IA64_IntR0 + 12,
    ia64_get_addr, ia64_stack_walk, NULL, ia64_map_dwarf_register,
    ia64_fetch_context_reg, ia64_fetch_regname, ia64_fetch_minidump_thread,
    ia64_fetch_minidump_module,
};
