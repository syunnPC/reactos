/*
 * PROJECT:     ReactOS NT User-Mode Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux ABI selection for System V ELF images
 */

#include <ntdll.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>
#include <reactos/elf/elf64.h>
#include "ldrelf.h"

#ifdef _WIN64
typedef Elf64_Phdr ELF_PHDR;
#else
typedef Elf32_Phdr ELF_PHDR;
#endif

typedef NTSTATUS(NTAPI *PLX_INITIALIZE)(ULONG Uid, ULONG Gid, PULONG_PTR Argv0, PCHAR *ExecName);

static BOOLEAN
LdrpLinuxNotes(PUCHAR Notes, SIZE_T Size)
{
    while (Size >= 3 * sizeof(ULONG))
    {
        const ULONG UNALIGNED *Header = (const ULONG UNALIGNED *)Notes;
        SIZE_T NameSize = Header[0], DescSize = Header[1];
        ULONG Type = Header[2];

        Notes += 3 * sizeof(ULONG);
        Size -= 3 * sizeof(ULONG);
        if (NameSize > Size)
            break;
        if (Type == 1 && NameSize == 4 && DescSize == 16 && Size >= 20 && RtlEqualMemory(Notes, "GNU", 4) &&
            *(ULONG UNALIGNED *)(Notes + 4) == 0)
            return TRUE;

        NameSize = ALIGN_UP_BY(NameSize, 4);
        if (NameSize > Size || DescSize > Size - NameSize)
            break;
        DescSize = ALIGN_UP_BY(DescSize, 4);
        if (DescSize > Size - NameSize)
            break;
        Size -= NameSize + DescSize;
        Notes += NameSize + DescSize;
    }
    return FALSE;
}

BOOLEAN
LdrpLinuxImage(PELF_IMAGE_INFORMATION Elf, PVOID Table)
{
    const ELF_PHDR *Headers = Table;
    ULONG i, j;
    ULONG_PTR Bias = (ULONG_PTR)NtCurrentPeb()->ImageBaseAddress - Elf->ImageBase;

    if ((NtCurrentPeb()->ProcessParameters->Flags & RTL_USER_PROCESS_PARAMETERS_LINUX) || Elf->OsAbi == ELFOSABI_LINUX)
        return TRUE;
    if (Elf->OsAbi != ELFOSABI_SYSV)
        return FALSE;

    for (i = 0; i < Elf->PhNum; i++)
    {
        const ELF_PHDR *Note = &Headers[i];
        if (Note->p_type != PT_NOTE || !Note->p_filesz)
            continue;

        for (j = 0; j < Elf->PhNum; j++)
        {
            const ELF_PHDR *Load = &Headers[j];
            SIZE_T Offset = Note->p_offset - Load->p_offset;
            if (Load->p_type != PT_LOAD || !(Load->p_flags & PF_R) || Offset > Load->p_filesz ||
                Note->p_filesz > Load->p_filesz - Offset)
                continue;
            if (LdrpLinuxNotes((PUCHAR)(Bias + Load->p_vaddr + Offset), Note->p_filesz))
                return TRUE;
            break;
        }
    }
    return FALSE;
}

BOOLEAN
LdrpLinuxInterpreter(PCSTR Path)
{
    PCSTR Base = strrchr(Path, '/');
    Base = Base ? Base + 1 : Path;
    return !strncmp(Base, "ld-linux", 8) || !strncmp(Base, "ld-musl-", 8) || !strncmp(Base, "ld-uClibc", 9);
}

NTSTATUS
LdrpInitializeLinux(ULONG Uid, ULONG Gid, PULONG_PTR Argv0, PCHAR *ExecName)
{
    WCHAR Buffer[MAX_PATH + RTL_NUMBER_OF(L"\\System32\\lxabi.dll")];
    UNICODE_STRING Name;
    ANSI_STRING Procedure = RTL_CONSTANT_STRING("LxInitialize");
    PLX_INITIALIZE Initialize;
    PVOID Module;
    NTSTATUS Status;

    RtlInitEmptyUnicodeString(&Name, Buffer, sizeof(Buffer));
    Status = RtlAppendUnicodeToString(&Name, SharedUserData->NtSystemRoot);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = RtlAppendUnicodeToString(&Name, L"\\System32\\lxabi.dll");
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LdrLoadDll(NULL, NULL, &Name, &Module);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LdrGetProcedureAddress(Module, &Procedure, 0, (PVOID *)&Initialize);
    if (!NT_SUCCESS(Status))
        return Status;
    return Initialize(Uid, Gid, Argv0, ExecName);
}
