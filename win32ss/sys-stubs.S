
#include <syscalls.inc>

#ifdef _M_ARM

    TEXTAREA

#define SVC_(name, argcount) STUB_U name

#include "w32ksvc32.h"

    END

#else

#if defined(_M_ARM64) || defined(_M_IA64)
    TEXTAREA

SyscallId = 0x1000
#else
.code

SyscallId = HEX(1000)
#endif

#define SVC_(name, argcount) STUB_U name, argcount

#ifdef _WIN64
#include "w32ksvc64.h"
#else
#include "w32ksvc32.h"
#endif

    END
#endif

