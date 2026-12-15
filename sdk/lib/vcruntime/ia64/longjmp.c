/*
 * PROJECT:     ReactOS vcruntime library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Restore an IA-64 nonlocal jump target
 */

#include <setjmp.h>
#include <windef.h>
#include <string.h>

C_ASSERT(sizeof(_JUMP_BUFFER) == sizeof(jmp_buf));
C_ASSERT(FIELD_OFFSET(_JUMP_BUFFER, FltS0) == 64);
C_ASSERT(FIELD_OFFSET(_JUMP_BUFFER, FPSR) == 384);
C_ASSERT(FIELD_OFFSET(_JUMP_BUFFER, IntS0) == 440);
C_ASSERT(FIELD_OFFSET(_JUMP_BUFFER, RsBSP) == 472);
C_ASSERT(FIELD_OFFSET(_JUMP_BUFFER, Preds) == 520);

static ULONG64 NTAPI
RestoreJump(PEXCEPTION_RECORD Record)
{
    PCONTEXT Context = (PCONTEXT)Record->ExceptionInformation[1];
    RtlRestoreContext(Context, NULL);
    __builtin_unreachable();
}

void __cdecl
longjmp(jmp_buf Buffer, int Value)
{
    const _JUMP_BUFFER *Jump = (const _JUMP_BUFFER *)Buffer;
    FRAME_POINTERS Frame;
    ULONG Slots = (Jump->RsPFS >> 7) & 127;
    CONTEXT Context;

    /* The saved BSP points beyond the caller's locals. Skip RNAT slots. */
    Frame.BackingStoreFp = Jump->RsBSP;
    while (Slots)
    {
        Frame.BackingStoreFp -= 8;
        if ((Frame.BackingStoreFp & 0x1f8) != 0x1f8)
            --Slots;
    }

    RtlCaptureContext(&Context);
    memcpy(&Frame.MemoryStackFp, Jump->iAReserved, sizeof(ULONG64));
    memcpy(&Context.IntGp, Jump->iAReserved + 2, sizeof(ULONG64));
    memcpy(&Context.FltS0, &Jump->FltS0, 4 * sizeof(FLOAT128));
    memcpy(&Context.FltS4, &Jump->FltS4, 16 * sizeof(FLOAT128));
    memcpy(&Context.BrS0, &Jump->BrS0, 5 * sizeof(ULONG64));
    memcpy(&Context.IntS0, &Jump->IntS0, 4 * sizeof(ULONG64));
    Context.StFPSR = Jump->FPSR;
    Context.StIIP = Jump->StIIP;
    Context.IntSp = Jump->IntSp;
    Context.IntNats = Jump->IntNats;
    Context.Preds = Jump->Preds;
    Context.ApUNAT = Jump->ApUNAT;
    Context.ApLC = Jump->ApLC;
    Context.ApEC = (Jump->RsPFS >> 52) & 63;
    Context.RsBSP = Frame.BackingStoreFp;
    Context.StIFS = (Jump->RsPFS & ((1ULL << 38) - 1)) | (1ULL << 63);
    Context.IntV0 = Value ? Value : 1;

    if (Frame.MemoryStackFp)
    {
        EXCEPTION_RECORD Record = {0};
        CONTEXT UnwindContext;

        /* Run termination handlers before restoring the saved registers. */
        Record.ExceptionCode = STATUS_UNWIND_CONSOLIDATE;
        Record.NumberParameters = 2;
        Record.ExceptionInformation[0] = (ULONG_PTR)RestoreJump;
        Record.ExceptionInformation[1] = (ULONG_PTR)&Context;
        RtlUnwindEx(Frame, (PVOID)Jump->StIIP, &Record, NULL, &UnwindContext, NULL);
    }
    RtlRestoreContext(&Context, NULL);
    __builtin_unreachable();
}
