/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "emu.h"

NTSTATUS
GuestIo(HANDLE File, BOOLEAN Read, PVOID Buffer, ULONG Length, PIO_STATUS_BLOCK Io)
{
    NTSTATUS Status;

    if (Read)
        Status = NtReadFile(File, NULL, NULL, NULL, Io, Buffer, Length, NULL, NULL);
    else
        Status = NtWriteFile(File, NULL, NULL, NULL, Io, Buffer, Length, NULL, NULL);
    if (Status == STATUS_PENDING)
    {
        Status = NtWaitForSingleObject(File, FALSE, NULL);
        if (NT_SUCCESS(Status))
            Status = Io->Status;
    }
    return Status;
}

BOOLEAN
AddRegion(CPU *Cpu, uint64_t Base, uint64_t Size, PUCHAR Data, ULONG Flags)
{
    unsigned i;
    REGION *R;

    if (!Size || Base + Size < Base || Cpu->RegionCount == RTL_NUMBER_OF(Cpu->Regions))
        return FALSE;
    for (i = 0; i < Cpu->RegionCount; ++i)
    {
        R = &Cpu->Regions[i];
        if (Base < R->Base + R->Size && R->Base < Base + Size)
            return FALSE;
    }
    R = &Cpu->Regions[Cpu->RegionCount++];
    R->Base = Base;
    R->Size = Size;
    R->Data = Data;
    R->Flags = Flags;
    return TRUE;
}

PVOID
GuestPointer(CPU *Cpu, uint64_t Address, SIZE_T Size, ULONG Flags)
{
    unsigned i;
    for (i = 0; i < Cpu->RegionCount; ++i)
    {
        REGION *R = &Cpu->Regions[i];
        uint64_t Offset = Address - R->Base;
        if (Offset < R->Size && Size <= R->Size - Offset && (R->Flags & Flags) == Flags)
            return R->Data + Offset;
    }
    return NULL;
}

static NTSTATUS
Transfer(CPU *Cpu, BLOCK *B)
{
    uint64_t *R = Cpu->R, Value = 0;
    unsigned Size = B->Size;
    BOOLEAN StoreOp = B->Kind == Store;
    PVOID Pointer;

    if (Cpu->Machine == IMAGE_FILE_MACHINE_IA64 && (B->Kind == Call || B->Kind == Return))
    {
        unsigned Local;
        if (B->Kind == Call)
        {
            Local = (R[FRAME] >> 7) & 127;
            if (Local > 96 || Local > (R[FRAME] & 127) || Cpu->Depth >= RTL_NUMBER_OF(Cpu->Frames))
                return STATUS_STACK_OVERFLOW;
            R[PFS] = R[FRAME];
            RtlCopyMemory(Cpu->Frames[Cpu->Depth++], &R[32], 96 * sizeof(uint64_t));
            RtlMoveMemory(&R[32], &R[32 + Local], (96 - Local) * sizeof(uint64_t));
            R[FRAME] = (R[PFS] & 127) - Local;
        }
        else
        {
            if (!Cpu->Depth)
                return STATUS_BAD_STACK;
            R[FRAME] = R[PFS];
            RtlCopyMemory(&R[32], Cpu->Frames[--Cpu->Depth], 96 * sizeof(uint64_t));
        }
        Cpu->Pc = R[ADDR];
        return STATUS_SUCCESS;
    }
    if (B->Kind == Return)
    {
        Size = Cpu->Machine == IMAGE_FILE_MACHINE_I386 ? 4 : 8;
        R[ADDR] = R[4];
        R[4] += Size;
    }
    Pointer = GuestPointer(Cpu, R[ADDR], B->Pair ? Size * 2 : Size, StoreOp ? PF_W : PF_R);
    if (!Pointer)
        return STATUS_ACCESS_VIOLATION;
    if (StoreOp)
    {
        RtlCopyMemory(Pointer, &R[B->Reg], Size);
        if (B->Pair)
            RtlCopyMemory((PUCHAR)Pointer + Size, &R[B->Reg2], Size);
    }
    else
    {
        RtlCopyMemory(&Value, Pointer, Size);
        if (B->Kind == CompareLoad)
        {
            Value -= B->CompareValue;
            R[RESULT] = Size == 4 ? (ULONG)Value : Value;
            R[SIGN] = R[RESULT] >> (8 * Size - 1);
        }
        else if (B->Kind == Load)
        {
            if (B->Reg != ZERO && (Cpu->Machine != IMAGE_FILE_MACHINE_IA64 || B->Reg))
                R[B->Reg] = Value;
            if (B->Pair && B->Reg2 != ZERO)
            {
                R[B->Reg2] = 0;
                RtlCopyMemory(&R[B->Reg2], (PUCHAR)Pointer + Size, Size);
            }
        }
        else
        {
            if (B->Kind == Call && B->Indirect)
            {
                R[4] -= Size;
                Pointer = GuestPointer(Cpu, R[4], Size, PF_W);
                if (!Pointer)
                    return STATUS_BAD_STACK;
                RtlCopyMemory(Pointer, &Cpu->Pc, Size);
            }
            Cpu->Pc = Value;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS
Execute(CPU *Cpu)
{
    typedef VOID (__cdecl *TB_ENTRY)(uint64_t *);
    BOOLEAN Done = FALSE;
    BLOCK *B = NULL;
    NTSTATUS Status;
    unsigned Index;
    uint64_t *R = Cpu->R;

    while (!Done)
    {
        if (Cpu->Info->GuestFormat == NT_EMULATOR_FORMAT_PE && Cpu->Pc >= IMPORT_BASE &&
            Cpu->Pc < IMPORT_BASE + IMPORT_SIZE)
        {
            Status = PeCall(Cpu, &Done);
            if (!NT_SUCCESS(Status) || Done)
                return Status;
            B = NULL;
            continue;
        }
        if (!B || B->Pc != Cpu->Pc || !B->Length)
        {
            Index = (Cpu->Pc ^ (Cpu->Pc >> 8)) % TB_COUNT;
            B = &Cpu->Blocks[Index];
            if (B->Pc != Cpu->Pc || !B->Length)
            {
                RtlZeroMemory(B, sizeof(*B));
                B->Pc = Cpu->Pc;
                B->Code = Cpu->Code + Index * TB_BYTES;
                Status = Translate(Cpu, B);
                if (!NT_SUCCESS(Status))
                    return Status;
#if DBG
                DbgPrint("NTTCG: %I64x -> %p %lu bytes %02x %02x %02x %02x\n",
                         B->Pc, B->Code, B->Length, B->Code[0], B->Code[1], B->Code[2], B->Code[3]);
#endif
            }
        }
        if (B->Predicate && !R[PRED + B->Predicate])
        {
            Cpu->Pc = B->Next;
            B = NULL;
            continue;
        }
#ifdef _M_IA64
        {
            /* The compiler's indirect call reads both words outside C's alias model. */
            volatile ULONG_PTR Descriptor[] = {(ULONG_PTR)B->Code, 0};
            ((TB_ENTRY)Descriptor)(R);
        }
#else
        ((TB_ENTRY)B->Code)(R);
#endif
        Cpu->Pc = R[TARGET];
        if (B->Kind == Syscall)
        {
            if (Cpu->Info->GuestFormat != NT_EMULATOR_FORMAT_ELF)
                return STATUS_INVALID_SYSTEM_SERVICE;
            Status = LinuxCall(Cpu, &Done);
            if (!NT_SUCCESS(Status) || Done)
                return Status;
        }
        else if (B->Kind == Branch)
        {
            if (B->Indirect)
                Cpu->Pc = R[ADDR];
            else if (B->Conditional && R[TAKEN])
                Cpu->Pc = B->Taken;
        }
        else if (B->Kind != ContinueBlock)
        {
            Status = Transfer(Cpu, B);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Index = Cpu->Pc == B->Next;
        if (!B->Link[Index] || B->Link[Index]->Pc != Cpu->Pc)
            B->Link[Index] = &Cpu->Blocks[(Cpu->Pc ^ (Cpu->Pc >> 8)) % TB_COUNT];
        B = B->Link[Index];
    }
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
NtEmulatorEntry(PNT_EMULATOR_INFO Info)
{
    CPU *Cpu;
    NTSTATUS Status;
    SIZE_T Size = TB_COUNT * TB_BYTES;
    PVOID Heap;

    if (!Info || Info->Size != sizeof(*Info) || Info->Version != NT_EMULATOR_VERSION ||
        !Info->Peb || !Info->GuestFileHandle)
        return STATUS_INVALID_PARAMETER;
    Heap = Info->Peb->ProcessHeap;
    Cpu = RtlAllocateHeap(Heap, HEAP_ZERO_MEMORY, sizeof(*Cpu));
    if (!Cpu)
        return STATUS_NO_MEMORY;
    Cpu->Info = Info;
    Cpu->Stack = 0x70000000;
    Cpu->StackData = RtlAllocateHeap(Heap, HEAP_ZERO_MEMORY, STACK_SIZE);
    Status = STATUS_NO_MEMORY;
    if (Cpu->StackData && AddRegion(Cpu, Cpu->Stack, STACK_SIZE, Cpu->StackData, PF_R | PF_W))
    {
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&Cpu->Code, 0, &Size,
                                         MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (NT_SUCCESS(Status))
        {
            if (Info->GuestFormat == NT_EMULATOR_FORMAT_ELF)
                Status = LoadElf(Cpu);
            else if (Info->GuestFormat == NT_EMULATOR_FORMAT_PE)
                Status = LoadPe(Cpu);
            else
                Status = STATUS_INVALID_IMAGE_FORMAT;
            if (NT_SUCCESS(Status))
                Status = Info->GuestFormat == NT_EMULATOR_FORMAT_PE ? RunPe(Cpu) : Execute(Cpu);
            Size = 0;
            NtFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&Cpu->Code, &Size, MEM_RELEASE);
        }
    }
    if (Cpu->WowMemory)
    {
        Size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), &Cpu->WowMemory, &Size, MEM_RELEASE);
    }
    if (Cpu->PrivateImage)
    {
        Size = 0;
        NtFreeVirtualMemory(NtCurrentProcess(), (PVOID *)&Cpu->Image, &Size, MEM_RELEASE);
    }
    else if (Cpu->Image)
        RtlFreeHeap(Heap, 0, Cpu->Image);
    if (Cpu->StackData)
        RtlFreeHeap(Heap, 0, Cpu->StackData);
    RtlFreeHeap(Heap, 0, Cpu);
    return Status;
}
