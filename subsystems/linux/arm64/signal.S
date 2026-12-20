/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux signal return and thread exit
 */

.text
.global LxRestorer
LxRestorer:
    mov x8, #139
    svc #0

.global LxLeaveThread
LxLeaveThread:
    mov sp, x0
    mov w0, w1
    mov w1, wzr
    bl LxFinishThread
    brk #0
