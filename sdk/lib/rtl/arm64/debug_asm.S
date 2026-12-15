/*
 * PROJECT:     ReactOS Runtime Library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ARM64 debugger entry points
 */

#include <kxarm64.h>

    TEXTAREA

    LEAF_ENTRY DbgBreakPoint
    ALTERNATE_ENTRY DbgUserBreakPoint
    brk #0xf000
    ret
    LEAF_END DbgBreakPoint

    LEAF_ENTRY DbgBreakPointWithStatus
    ALTERNATE_ENTRY RtlpBreakWithStatusInstruction
    brk #0xf000
    ret
    LEAF_END DbgBreakPointWithStatus

    LEAF_ENTRY DebugService2
    /* Reorder (Argument1, Argument2, Service) for DebugService. */
    mov w5, w2
    mov x2, x1
    mov x1, x0
    mov w0, w5
    mov x3, xzr
    mov x4, xzr
    b DebugService
    LEAF_END DebugService2

    LEAF_ENTRY DebugService
    brk #0xf002
    ret
    LEAF_END DebugService

    END
