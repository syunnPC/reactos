/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Call a Linux signal handler with the interrupted X18
 */

.text
.global LxCallHandler
.seh_proc LxCallHandler
LxCallHandler:
    stp x29, x30, [sp, #-32]!
    .seh_save_fplr_x 32
    mov x29, sp
    .seh_set_fp
    .seh_endprologue
    str x18, [sp, #16]
    mov x18, x2
    mov x16, x0
    mov w0, w1
    blr x16
    ldr x18, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
.seh_endproc

.global LxLeaveThread
LxLeaveThread:
    mov sp, x0
    mov w0, w1
    mov w1, wzr
    bl LxFinishThread
    brk #0
