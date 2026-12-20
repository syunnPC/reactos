/*
 * PROJECT:     ReactOS IA-64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Physical SAL rendezvous and transition to the kernel IVT
 */

    .text
    .align 1024
    .global HalpApStartup
    .proc HalpApStartup
HalpApStartup:
    rsm psr.i | psr.ic
    mov r14 = gp
    mov ar.rsc = r0
    ;;
    srlz.i
    ;;
    loadrs
    ;;
    /* HALP_AP_CONTEXT is addressed physically until rfi. */
    .macro next reg
    ld8 \reg = [r14], 8
    ;;
    .endm
    next r9
    next r8
    next sp
    next r15
    next r16
    next gp
    next r17
    next r18
    next r19
    next r20
    next r21
    next r22
    .irp n, 2, 3, 4, 5, 6, 7, 10, 11
    next r\n
    .endr
    mov ar.k6 = r8
    mov ar.bspstore = r15
    mov cr.iip = r16
    mov cr.ipsr = r17
    mov cr.ifs = r0
    mov cr.iva = r18
    mov cr.pta = r19
    mov cr.dcr = r20
    mov r23 = r0
    movl r24 = 1 << 61
    ;;
    mov ar.rnat = r0
    .irp n, 2, 3, 4, 5, 6, 7, 10, 11
    mov rr[r23] = r\n
    add r23 = r24, r23
    ;;
    .endr
    srlz.i
    ;;
    /* Match the BSP's four 8 KiB IVT pages and private scratch DTR. */
    mov r15 = 13 << 2
    mov r16 = r0
    mov r17 = 8192
    add r21 = 0x261, r21
    ;;
    mov cr.itir = r15
    .rept 4
    mov cr.ifa = r18
    ;;
    itr.i itr[r16] = r21
    add r18 = r17, r18
    add r21 = r17, r21
    add r16 = 1, r16
    ;;
    .endr
    mov cr.ifa = r18
    add r22 = 0x461, r22
    ;;
    itr.d dtr[r0] = r22
    ;;
    srlz.i
    ;;
    rfi
    .endp HalpApStartup
