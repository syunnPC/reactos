/*
 * PROJECT:     ReactOS RPC Runtime
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     IA-64 stubless proxy and server calls
 */

    .text
    .auto
    .align 16

    .macro proxy index
    .global ObjectStublessClient\index
    .proc ObjectStublessClient\index
ObjectStublessClient\index:
    mov r14 = \index
    br.sptk.many .Lclient
    .endp ObjectStublessClient\index

    .global NdrProxyForwardingFunction\index
    .proc NdrProxyForwardingFunction\index
NdrProxyForwardingFunction\index:
    mov r14 = 8 * \index
    br.sptk.many .Lforward
    .endp NdrProxyForwardingFunction\index
    .endm

    .altmacro
    .set slot, 3
    .rept 1021
    proxy %slot
    .set slot, slot + 1
    .endr
    .noaltmacro

    /* Replace This with pvServerObject and tail-call its method descriptor. */
    .proc .Lforward
.Lforward:
    adds r15 = 32, r32
    ld8 r32 = [r15]
    ld8 r16 = [r32]
    add r16 = r16, r14
    ld8 r17 = [r16]
    ld8 r18 = [r17], 8
    ld8 gp = [r17]
    mov b6 = r18
    br.sptk.many b6
    .endp .Lforward

    .proc .Lclient
.Lclient:
    .prologue
    .save ar.pfs, r40
    alloc loc0 = ar.pfs, 8, 3, 3, 0
    .save rp, r41
    mov loc1 = b0
    .save ar.unat, r42
    mov loc2 = ar.unat
    .fframe 128
    adds sp = -128, sp
    .body
    /* Place the eight register slots directly before the memory arguments. */
    adds r15 = 16, sp
    mov out0 = r14
    mov out2 = r15
    .irp n,8,9,10,11,12,13,14,15
    stfd [r15] = f\n, 8
    .endr
    mov out1 = r15
    .irp n,32,33,34,35,36,37,38,39
    st8.spill [r15] = r\n, 8
    .endr
    br.call.sptk.many b0 = ndr_stubless_client_call
    mov ar.unat = loc2
    mov b0 = loc1
    mov ar.pfs = loc0
    .restore sp
    adds sp = 128, sp
    br.ret.sptk.many b0
    .endp .Lclient

    .global NdrpCallServer
    .proc NdrpCallServer
NdrpCallServer:
    .prologue
    .save ar.pfs, r36
    alloc loc0 = ar.pfs, 4, 4, 8, 0
    .save rp, r37
    mov loc1 = b0
    .vframe r38
    mov loc2 = sp
    mov loc3 = gp
    .body
    /* in0 = plabel, in1 = argument slots, in2 = byte count, in3 = FP bank. */
    .irp n,8,9,10,11,12,13,14,15
    ldfd f\n = [in3], 8
    .endr
    .irp n,0,1,2,3,4,5,6,7
    cmp.ltu p6, p7 = 7, in2
(p6) ld8 out\n = [in1], 8
(p6) adds in2 = -8, in2
    .endr
    cmp.eq p6, p7 = 0, in2
(p6) br.cond.sptk .Linvoke

    /* The caller provides 16 bytes of scratch space above the new sp. */
    adds r14 = 15, in2
    and r14 = -16, r14
    sub sp = sp, r14
    adds r15 = 16, sp
.Lcopy:
    ld8 r16 = [in1], 8
    adds in2 = -8, in2
    st8 [r15] = r16, 8
    cmp.ne p6, p7 = 0, in2
(p6) br.cond.dptk .Lcopy

.Linvoke:
    ld8 r14 = [in0], 8
    ld8 gp = [in0]
    mov b6 = r14
    br.call.sptk.many b0 = b6
    mov gp = loc3
    mov b0 = loc1
    mov ar.pfs = loc0
    .restore sp
    mov sp = loc2
    br.ret.sptk.many b0
    .endp NdrpCallServer
