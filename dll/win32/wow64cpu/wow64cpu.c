/* SPDX-License-Identifier: GPL-2.0-or-later */
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/mmfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>

typedef NTSTATUS (*TRANSLATE_X86)(PVOID);

#ifdef _M_AMD64
/* R10 and R11 retain the native stack and context across compatibility mode.
 * The 32-bit entry gates push a service index before jumping back to CS 33. */
extern VOID Wow64Enter(PULONG Context);
extern VOID Wow64Leave(VOID);
#endif

NTSTATUS NTAPI
Wow64CpuPrepare(PVOID Page, PULONG Gates, ULONG Count)
{
#ifdef _M_AMD64
    PUCHAR Code = Page;
    ULONG i, Old;
    SIZE_T Size = 4096;
    ULONG_PTR Leave = (ULONG_PTR)Wow64Leave;
    NTSTATUS Status;

    if ((ULONG_PTR)Page > MAXULONG - Size || Count > (Size - 16) / 16)
        return STATUS_INVALID_PARAMETER;
    Code[0] = 0x48; Code[1] = 0xb8; /* mov rax, Wow64Leave */
    RtlCopyMemory(Code + 2, &Leave, 8);
    Code[10] = 0xff; Code[11] = 0xe0; /* jmp rax */
    for (i = 0; i < Count; ++i)
    {
        Code += 16;
        Gates[i] = PtrToUlong(Code);
        Code[0] = 0x68;
        RtlCopyMemory(Code + 1, &i, 4);
        Code[5] = 0xea; /* jmp far 33:Page */
        RtlCopyMemory(Code + 6, &Page, 4);
        Code[10] = 0x33; Code[11] = 0;
    }
    Status = NtProtectVirtualMemory(NtCurrentProcess(), &Page, &Size, PAGE_EXECUTE_READ, &Old);
    if (!NT_SUCCESS(Status))
        return Status;
    return NtFlushInstructionCache(NtCurrentProcess(), Page, Size);
#else
    return STATUS_NOT_SUPPORTED;
#endif
}

NTSTATUS NTAPI
Wow64CpuSimulate(PULONG Context, TRANSLATE_X86 Translate, PVOID Cpu)
{
#ifdef _M_AMD64
    if (Context)
    {
        Wow64Enter(Context);
        return STATUS_SUCCESS;
    }
#endif
    return Translate ? Translate(Cpu) : STATUS_INVALID_PARAMETER;
}
