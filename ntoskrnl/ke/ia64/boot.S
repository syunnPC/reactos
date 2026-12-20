/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     IA-64 kernel entry and transition to virtual addressing
 */

    .text
    .align 32
    .global KiSystemStartup
    .proc KiSystemStartup
KiSystemStartup:
    .prologue
    alloc r14 = ar.pfs, 1, 2, 1, 0
    rsm psr.i | psr.pk | psr.dfl | psr.dfh
    movl r15 = 0x0009804c0270033f
    ;;
    srlz.i
    mov ar.fpsr = r15
    mov ar.rsc = 3
    mov r13 = r0
    mov loc0 = gp
    mov loc1 = ar.bsp
    mov out0 = in0
    ;;
    .body
    br.call.sptk.many b0 = MiInitializeBootPageTables
    ;;
    mov gp = loc0
    mov r9 = in0
    mov r10 = loc1
    cmp.eq p6, p0 = r0, r8
    ;;
(p6) br.cond.spnt .LnoMemory

    /* The loader has already relocated the PE, including its GOT. Only
     * the entry plabel, in0, memory stack and RSE are still physical. */
    movl r11 = 0xe000000100000000
    addl r14 = @ltoff(KiIa64VectorTable), gp
    addl r15 = @ltoff(KiInitialScratch), gp
    ;;
    ld8 r21 = [r14]
    ld8 r22 = [r15]
    add r9 = r9, r11
    add r10 = r10, r11
    ;;
    sub r21 = r21, r11
    sub r22 = r22, r11
    add sp = sp, r11
    add gp = gp, r11
    ;;
    add r22 = 8191, r22
    alloc r14 = ar.pfs, 0, 0, 0, 0
    ;;
    dep r22 = r0, r22, 0, 13
    mov ar.rsc = r0
    ;;
    loadrs
    ;;
    mov ar.bspstore = r10
    ;;
    mov ar.rnat = r0
    mov ar.k6 = r8
    ;;
    /* Pin the IVT and a per-CPU scratch page for use with psr.ic clear. */
    rsm psr.i | psr.ic
    ;;
    srlz.i
    ;;
    mov r15 = 15 << 2
    ;;
    mov cr.pta = r15
    mov cr.dcr = r0
    mov r16 = r0
    mov r17 = 13 << 2
    movl r18 = 1 << 61
    ;;
    .rept 8
    mov rr[r16] = r17
    add r16 = r18, r16
    add r17 = 256, r17
    ;;
    .endr
    srlz.i
    ;;
    movl r16 = 0x8000000000000000
    mov r17 = 13 << 2
    mov r18 = r0
    mov r20 = 8192
    add r19 = 0x261, r21
    ;;
    mov cr.iva = r16
    mov cr.itir = r17
    ;;
    .rept 4
    mov cr.ifa = r16
    ;;
    itr.i itr[r18] = r19
    add r16 = r20, r16
    add r19 = r20, r19
    add r18 = 1, r18
    ;;
    .endr
    mov cr.ifa = r16
    add r19 = 0x461, r22
    ;;
    itr.d dtr[r0] = r19
    ;;
    srlz.i
    ;;
.Lhere:
    mov r16 = ip
    movl r17 = 0x101008022000
    ;;
    add r16 = .Lvirtual - .Lhere, r16
    mov cr.ipsr = r17
    mov cr.ifs = r0
    ;;
    add r16 = r11, r16
    ;;
    mov cr.iip = r16
    ;;
    rfi
    ;;
.Lvirtual:
    alloc r14 = ar.pfs, 0, 0, 2, 0
    mov ar.rsc = 3
    ;;
    mov r32 = r9
    mov r33 = r8
    br.call.sptk.many b0 = KiIa64PrepareProcessor
    ;;
.LnoMemory:
    /* There is no virtual stack on which to dispatch a bug check. */
    break.i 0x100029
    .endp KiSystemStartup

    /* The HAL has installed the AP's translations and register backing store.
     * As on the BSP, r8 holds the physical root and r9 the virtual loader. */
    .align 16
    .global KiIa64ApStartup
    .proc KiIa64ApStartup
KiIa64ApStartup:
    movl r15 = 0x0009804c0270033f
    mov r13 = r0
    ;;
    mov ar.fpsr = r15
    br.sptk.many .Lvirtual
    .endp KiIa64ApStartup
