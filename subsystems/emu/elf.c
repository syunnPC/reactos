/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "emu.h"

#define ARENA_SIZE (16 * 1024 * 1024)

BOOLEAN
ReadAt(CPU *Cpu, uint64_t Offset, PVOID Buffer, ULONG Size)
{
    IO_STATUS_BLOCK Io = {0};
    LARGE_INTEGER Position;
    NTSTATUS Status;

    Position.QuadPart = Offset;
    if (Position.QuadPart < 0)
        return FALSE;
    Status = NtReadFile(Cpu->Info->GuestFileHandle, NULL, NULL, NULL, &Io, Buffer, Size, &Position, NULL);
    return Status == STATUS_SUCCESS && Io.Information == Size;
}

NTSTATUS
LoadElf(CPU *Cpu)
{
    Elf64_Ehdr H;
    Elf64_Phdr Ph[32];
    uint64_t Start = UINT64_MAX, End = 0, Headers = 0, Sp, *Stack;
    unsigned i;
    BOOLEAN Small = Cpu->Info->GuestClass == ELFCLASS32;

    if (!ReadAt(Cpu, 0, &H, sizeof(H)) || !IS_ELF(H) || H.e_ident[EI_DATA] != ELFDATA2LSB ||
        H.e_type != ET_EXEC || H.e_machine != Cpu->Info->GuestMachine ||
        H.e_ident[EI_CLASS] != (Small ? ELFCLASS32 : ELFCLASS64))
        return STATUS_INVALID_IMAGE_FORMAT;
    switch (H.e_machine)
    {
        case EM_AARCH64: Cpu->Machine = IMAGE_FILE_MACHINE_ARM64; break;
        case EM_X86_64: Cpu->Machine = IMAGE_FILE_MACHINE_AMD64; break;
        case EM_IA_64: Cpu->Machine = IMAGE_FILE_MACHINE_IA64; break;
        case EM_386: Cpu->Machine = IMAGE_FILE_MACHINE_I386; break;
        default: return STATUS_NOT_SUPPORTED;
    }
    if (Small != (H.e_machine == EM_386))
        return STATUS_INVALID_IMAGE_FORMAT;
    if (Small)
    {
        Elf32_Ehdr H32;
        RtlCopyMemory(&H32, &H, sizeof(H32));
        H.e_entry = H32.e_entry;
        H.e_phoff = H32.e_phoff;
        H.e_phnum = H32.e_phnum;
        H.e_phentsize = H32.e_phentsize;
    }
    if (H.e_phnum > RTL_NUMBER_OF(Ph) || !H.e_phnum ||
        H.e_phentsize != (Small ? sizeof(Elf32_Phdr) : sizeof(Elf64_Phdr)) ||
        H.e_phoff > MAXULONG)
        return STATUS_INVALID_IMAGE_FORMAT;
    for (i = 0; i < H.e_phnum; i++)
    {
        Elf64_Phdr *P = Ph + i;
        uint64_t Offset = H.e_phoff + i * H.e_phentsize;
        if (Small)
        {
            Elf32_Phdr P32;
            if (!ReadAt(Cpu, Offset, &P32, sizeof(P32)))
                return STATUS_INVALID_IMAGE_FORMAT;
            P->p_type = P32.p_type;
            P->p_flags = P32.p_flags;
            P->p_offset = P32.p_offset;
            P->p_vaddr = P32.p_vaddr;
            P->p_filesz = P32.p_filesz;
            P->p_memsz = P32.p_memsz;
        }
        else if (!ReadAt(Cpu, Offset, P, sizeof(*P)))
            return STATUS_INVALID_IMAGE_FORMAT;
        if (P->p_type == PT_INTERP || P->p_type == PT_DYNAMIC)
            return STATUS_NOT_SUPPORTED;
        if (P->p_type != PT_LOAD || !P->p_memsz)
            continue;
        if (P->p_filesz > P->p_memsz || P->p_memsz > 128 * 1024 * 1024 ||
            P->p_vaddr + P->p_memsz < P->p_vaddr || (P->p_flags & (PF_W | PF_X)) == (PF_W | PF_X))
            return STATUS_INVALID_IMAGE_FORMAT;
        if (P->p_vaddr < Start) Start = P->p_vaddr;
        if (P->p_vaddr + P->p_memsz > End) End = P->p_vaddr + P->p_memsz;
        if (P->p_offset <= H.e_phoff && H.e_phoff - P->p_offset + H.e_phnum * H.e_phentsize <= P->p_filesz)
            Headers = P->p_vaddr + (H.e_phoff - P->p_offset);
    }
    if (Start >= End || End - Start > 128 * 1024 * 1024 || End > UINT64_MAX - ARENA_SIZE - 4096)
        return STATUS_INVALID_IMAGE_FORMAT;
    Cpu->ImageSize = End - Start;
    Cpu->Image = RtlAllocateHeap(Cpu->Info->Peb->ProcessHeap, HEAP_ZERO_MEMORY, Cpu->ImageSize + ARENA_SIZE);
    if (!Cpu->Image)
        return STATUS_NO_MEMORY;
    for (i = 0; i < H.e_phnum; i++)
    {
        Elf64_Phdr *P = Ph + i;
        PUCHAR Data;
        if (P->p_type != PT_LOAD || !P->p_memsz)
            continue;
        Data = Cpu->Image + (P->p_vaddr - Start);
        if (!AddRegion(Cpu, P->p_vaddr, P->p_memsz, Data, P->p_flags) ||
            (P->p_filesz && !ReadAt(Cpu, P->p_offset, Data, P->p_filesz)))
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    Cpu->Heap = Cpu->Brk = (End + 4095) & ~4095ULL;
    Cpu->MapEnd = Cpu->Heap + ARENA_SIZE;
    if (!AddRegion(Cpu, Cpu->Heap, ARENA_SIZE, Cpu->Image + Cpu->ImageSize, PF_R | PF_W))
        return STATUS_INVALID_IMAGE_FORMAT;
    Cpu->Pc = H.e_entry;
    Sp = Cpu->Stack + STACK_SIZE - 256;
    Stack = (uint64_t *)(Cpu->StackData + STACK_SIZE - 256);
    /* argc, argv, envp, then AT_PHDR, PHENT, PHNUM, PAGESZ, ENTRY and NULL. */
    Stack[0] = 1;
    Stack[1] = Sp + 192;
    RtlCopyMemory(Stack + 24, "guest", 6);
    Stack[4] = 3; Stack[5] = Headers;
    Stack[6] = 4; Stack[7] = H.e_phentsize;
    Stack[8] = 5; Stack[9] = H.e_phnum;
    Stack[10] = 6; Stack[11] = 4096;
    Stack[12] = 9; Stack[13] = Cpu->Pc;
    if (Small)
    {
        for (i = 0; i < 16; ++i)
            ((PULONG)Stack)[i] = (ULONG)Stack[i];
    }
    if (Cpu->Machine == IMAGE_FILE_MACHINE_IA64)
    {
        Cpu->R[12] = Sp - 16;
        Cpu->R[PRED] = 1;
    }
    else
        Cpu->R[Cpu->Machine == IMAGE_FILE_MACHINE_ARM64 ? 31 : 4] = Sp;
    return STATUS_SUCCESS;
}

enum { Read, Write, Terminate, TerminateGroup, Pid, Break, Map, Clock, Uname };
static const USHORT Numbers[][9] = {
    {0, 1, 60, 231, 39, 12, 9, 228, 63},
    {63, 64, 93, 94, 172, 214, 222, 113, 160},
    {1026, 1027, 1025, 1236, 1041, 1060, 1151, 1254, 1130},
    {3, 4, 1, 252, 20, 45, 192, 265, 122}
};

NTSTATUS
LinuxCall(CPU *Cpu, PBOOLEAN Done)
{
    uint64_t *R = Cpu->R, Nr, A, B, C, D, Result = -38;
    unsigned Abi, i, Ret;
    PVOID Buffer;
    IO_STATUS_BLOCK Io = {0};
    LARGE_INTEGER Time;
    NTSTATUS Status;
    PRTL_USER_PROCESS_PARAMETERS Params = Cpu->Info->Peb->ProcessParameters;
    static const char *Names[] = {"x86_64", "aarch64", "ia64", "i686"};

    switch (Cpu->Machine)
    {
        case IMAGE_FILE_MACHINE_AMD64:
            Abi = 0; Nr = R[0]; A = R[7]; B = R[6]; C = R[2]; D = R[10]; Ret = 0;
            break;
        case IMAGE_FILE_MACHINE_ARM64:
            Abi = 1; Nr = R[8]; A = R[0]; B = R[1]; C = R[2]; D = R[3]; Ret = 0;
            break;
        case IMAGE_FILE_MACHINE_IA64:
            Abi = 2; Nr = R[15]; A = R[32]; B = R[33]; C = R[34]; D = R[35]; Ret = 8;
            break;
        default:
            Abi = 3; Nr = R[0]; A = R[3]; B = R[1]; C = R[2]; D = R[6]; Ret = 0;
            break;
    }
    for (i = 0; i < RTL_NUMBER_OF(Numbers[0]); ++i)
        if (Numbers[Abi][i] == Nr) break;
    switch (i)
    {
        case Terminate: case TerminateGroup:
            *Done = TRUE;
            return (NTSTATUS)(A & 255);
        case Pid:
            Result = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
            break;
        case Break:
            if (A >= Cpu->Heap && A <= Cpu->MapEnd) Cpu->Brk = A;
            Result = Cpu->Brk;
            break;
        case Map:
            Result = -12;
            if (!A && B && B <= ARENA_SIZE && (D & 0x32) == 0x22 && C == 3)
            {
                B = (B + 4095) & ~4095ULL;
                if (B <= Cpu->MapEnd - Cpu->Brk)
                    Result = Cpu->MapEnd -= B;
            }
            break;
        case Uname:
            Buffer = GuestPointer(Cpu, A, 65 * 6, PF_W);
            if (!Buffer) { Result = -14; break; }
            RtlZeroMemory(Buffer, 65 * 6);
            RtlCopyMemory(Buffer, "Linux", 5);
            RtlCopyMemory((PUCHAR)Buffer + 65, "reactos", 7);
            RtlCopyMemory((PUCHAR)Buffer + 130, "5.10.0", 6);
            RtlCopyMemory((PUCHAR)Buffer + 260, Names[Abi], strlen(Names[Abi]));
            Result = 0;
            break;
        case Clock:
            if (A) { Result = -22; break; }
            Buffer = GuestPointer(Cpu, B, Abi == 3 ? 8 : 16, PF_W);
            if (!Buffer) { Result = -14; break; }
            if (!NT_SUCCESS(NtQuerySystemTime(&Time))) { Result = -5; break; }
            Time.QuadPart -= 116444736000000000LL;
            A = Time.QuadPart / 10000000;
            C = (Time.QuadPart % 10000000) * 100;
            RtlCopyMemory(Buffer, &A, Abi == 3 ? 4 : 8);
            RtlCopyMemory((PUCHAR)Buffer + (Abi == 3 ? 4 : 8), &C, Abi == 3 ? 4 : 8);
            Result = 0;
            break;
        case Read: case Write:
            if ((i == Read && A) || (i == Write && A != 1 && A != 2)) { Result = -9; break; }
            if (!C) { Result = 0; break; }
            Buffer = GuestPointer(Cpu, B, C, i == Read ? PF_W : PF_R);
            if (!Buffer || C > MAXLONG) { Result = -14; break; }
            Status = GuestIo(i == Read ? Params->StandardInput :
                             A == 1 ? Params->StandardOutput : Params->StandardError,
                             i == Read, Buffer, (ULONG)C, &Io);
            Result = Status == STATUS_END_OF_FILE ? 0 : NT_SUCCESS(Status) ? Io.Information : (uint64_t)-5;
            break;
    }
    if (Abi == 2)
    {
        R[10] = Result >= (uint64_t)-4095 ? -1 : 0;
        if (R[10]) Result = -Result;
    }
    R[Ret] = Abi == 3 ? (ULONG)Result : Result;
    return STATUS_SUCCESS;
}
