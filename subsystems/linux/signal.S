/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <asm.inc>
.code
#ifdef _M_AMD64
PUBLIC LxRestorer
LxRestorer:
    mov eax, 15
    syscall
#else
PUBLIC _LxRestoreGs
_LxRestoreGs:
    pop gs
    ret
PUBLIC _LxRestorer
_LxRestorer:
    mov eax, 173
    int 0x80
#endif
END
