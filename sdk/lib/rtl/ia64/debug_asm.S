/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 debugger entry points
 */

    .text
    .global DbgBreakPoint, DbgUserBreakPoint
    .proc DbgBreakPoint, DbgUserBreakPoint
DbgBreakPoint:
DbgUserBreakPoint:
    break.i 0;;
    br.ret.sptk.many b0
    .endp DbgBreakPoint, DbgUserBreakPoint

    .global DbgBreakPointWithStatus, RtlpBreakWithStatusInstruction
    .proc DbgBreakPointWithStatus
DbgBreakPointWithStatus:
    zxt4 r8 = r32;;
RtlpBreakWithStatusInstruction:
    break.i 0;;
    br.ret.sptk.many b0
    .endp DbgBreakPointWithStatus

    .global DebugService
    .proc DebugService
DebugService:
    zxt4 r8 = r32
    mov r14 = r33
    mov r15 = r34
    mov r16 = r35
    mov r17 = r36;;
    break.i 0x100002;;
    br.ret.sptk.many b0
    .endp DebugService

    .global DebugService2
    .proc DebugService2
DebugService2:
    zxt4 r8 = r34
    mov r14 = r32
    mov r15 = r33
    mov r16 = r0
    mov r17 = r0;;
    break.i 0x100002;;
    br.ret.sptk.many b0
    .endp DebugService2
