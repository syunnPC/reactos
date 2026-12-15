/*
 * PROJECT:     ReactOS NT Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 user-mode dispatchers
 */

#include <kxarm64.h>

    TEXTAREA

    LEAF_ENTRY LdrInitializeThunk
    /* The APC dispatcher passes the interrupted context as argument four. */
    mov x0, x3
    b LdrpInit
    LEAF_END LdrInitializeThunk

    NESTED_ENTRY KiUserApcDispatcher
    .seh_proc KiUserApcDispatcher
    .seh_context
    .seh_endprologue
    /* x0-x2 contain the APC arguments, x3 the routine and x4 the context. */
    mov x16, x3
    mov x3, x4
    blr x16
    mov x0, sp
    mov w1, #1
    bl NtContinue
    bl RtlRaiseStatus
    .seh_endproc
    NESTED_END KiUserApcDispatcher

    NESTED_ENTRY KiUserExceptionDispatcher
    .seh_proc KiUserExceptionDispatcher
    .seh_context
    .seh_endprologue
    /* x0 is the exception record and x1 points to the context at SP. */
    bl KiUserExceptionDispatch
    .seh_endproc
    NESTED_END KiUserExceptionDispatcher

    END
