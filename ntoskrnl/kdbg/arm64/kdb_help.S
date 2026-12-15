/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ARM64 debugger stack switch
 */

.text
.global KdbpStackSwitchAndCall
.seh_proc KdbpStackSwitchAndCall
KdbpStackSwitchAndCall:
    stp x29, x30, [sp, #-16]!
    .seh_save_fplr_x 16
    mov x29, sp
    .seh_set_fp
    .seh_endprologue
    mov sp, x0
    blr x1
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
.seh_endproc
