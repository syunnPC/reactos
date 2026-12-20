/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     In-process RV32I interpreter for native image execution tests
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/elf/common.h>
#include <reactos/emulator.h>

#define IMAGE_BASE 0x400000
#define STACK_BASE 0x7fff0000

typedef struct _RV32
{
    PNT_EMULATOR_INFO Info;
    ULONG Registers[32];
    UCHAR Stack[4096];
} RV32;

static PVOID
Translate(RV32 *Cpu, ULONG Address, ULONG Size)
{
    ULONG Offset = Address - IMAGE_BASE;

    if (Offset < Cpu->Info->GuestImageSize && Size <= Cpu->Info->GuestImageSize - Offset)
        return (PUCHAR)Cpu->Info->GuestImageBase + Offset;
    Offset = Address - STACK_BASE;
    if (Offset < sizeof(Cpu->Stack) && Size <= sizeof(Cpu->Stack) - Offset)
        return Cpu->Stack + Offset;
    return NULL;
}

static NTSTATUS
SystemCall(RV32 *Cpu)
{
    ULONG *X = Cpu->Registers;
    PVOID Buffer;
    IO_STATUS_BLOCK Io;
    NTSTATUS Status;

    switch (X[17])
    {
        case 64: /* write */
            Buffer = Translate(Cpu, X[11], X[12]);
            if (!Buffer || X[10] != 1)
                return STATUS_INVALID_PARAMETER;
            Status = NtWriteFile(
                Cpu->Info->Peb->ProcessParameters->StandardOutput, NULL, NULL, NULL, &Io, Buffer, X[12], NULL, NULL);
            if (NT_SUCCESS(Status))
                X[10] = (ULONG)Io.Information;
            return Status;
        case 93: /* exit */
            return NtTerminateProcess(NtCurrentProcess(), X[10]);
        case 172: /* getpid */
            X[10] = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
            return STATUS_SUCCESS;
        default:
            return STATUS_INVALID_SYSTEM_SERVICE;
    }
}

static NTSTATUS
Interpret(RV32 *Cpu, ULONG Pc)
{
    ULONG *X = Cpu->Registers;
    ULONG Inst, Next, Rd, Op, Fn, A, B, Imm, Value, Size;
    PVOID Pointer;
    NTSTATUS Status;

    X[2] = STACK_BASE + sizeof(Cpu->Stack);
    for (;;)
    {
        Pointer = Translate(Cpu, Pc, 4);
        if (!Pointer || (Pc & 3))
            return STATUS_ACCESS_VIOLATION;
        RtlCopyMemory(&Inst, Pointer, 4);
        Next = Pc + 4;
        Op = Inst & 127;
        Rd = (Inst >> 7) & 31;
        Fn = (Inst >> 12) & 7;
        A = X[(Inst >> 15) & 31];
        B = X[(Inst >> 20) & 31];
        Imm = (LONG)Inst >> 20;
        switch (Op)
        {
            case 0x37: /* LUI */
                Value = Inst & ~4095u;
                break;
            case 0x17: /* AUIPC */
                Value = Pc + (Inst & ~4095u);
                break;
            case 0x6f: /* JAL */
                Value = Next;
                Next = Pc + ((Imm & 0xfff00000) | (Inst & 0xff000) | ((Inst >> 9) & 0x800) | ((Inst >> 20) & 0x7fe));
                break;
            case 0x67: /* JALR */
                if (Fn)
                    return STATUS_ILLEGAL_INSTRUCTION;
                Value = Next;
                Next = (A + Imm) & ~1u;
                break;
            case 0x63: /* conditional branches */
                switch (Fn & 6)
                {
                    case 0:
                        Value = A == B;
                        break;
                    case 4:
                        Value = (LONG)A < (LONG)B;
                        break;
                    case 6:
                        Value = A < B;
                        break;
                    default:
                        return STATUS_ILLEGAL_INSTRUCTION;
                }
                if (Value != (Fn & 1))
                    Next = Pc + ((Imm & 0xfffff000) | ((Inst << 4) & 0x800) | ((Inst >> 20) & 0x7e0) | (Rd & 30));
                Rd = 0;
                break;
            case 0x03: /* loads */
            case 0x23: /* stores */
                if (Fn > (Op == 3 ? 5 : 2) || Fn == 3)
                    return STATUS_ILLEGAL_INSTRUCTION;
                Size = 1u << (Fn & 3);
                if (Op == 0x23)
                    Imm = (Imm & ~31u) | Rd;
                Pointer = Translate(Cpu, A + Imm, Size);
                if (!Pointer)
                    return STATUS_ACCESS_VIOLATION;
                Value = 0;
                if (Op == 0x23)
                {
                    RtlCopyMemory(Pointer, &B, Size);
                    Rd = 0;
                }
                else
                {
                    RtlCopyMemory(&Value, Pointer, Size);
                    if (Fn == 0)
                        Value = (signed char)Value;
                    if (Fn == 1)
                        Value = (SHORT)Value;
                }
                break;
            case 0x13: /* immediate ALU */
            case 0x33: /* register ALU */
                if (Op == 0x13)
                    B = Imm;
                if ((Op == 0x33 || Fn == 1 || Fn == 5) && (Inst >> 25) &&
                    !((Inst >> 25) == 32 && (Fn == 5 || (Op == 0x33 && !Fn))))
                    return STATUS_ILLEGAL_INSTRUCTION;
                switch (Fn)
                {
                    case 0:
                        Value = Op == 0x33 && (Inst >> 25) ? A - B : A + B;
                        break;
                    case 1:
                        Value = A << (B & 31);
                        break;
                    case 2:
                        Value = (LONG)A < (LONG)B;
                        break;
                    case 3:
                        Value = A < B;
                        break;
                    case 4:
                        Value = A ^ B;
                        break;
                    case 5:
                        Value = (Inst >> 25) ? (ULONG)((LONG)A >> (B & 31)) : A >> (B & 31);
                        break;
                    case 6:
                        Value = A | B;
                        break;
                    default:
                        Value = A & B;
                        break;
                }
                break;
            case 0x0f: /* FENCE, single hart */
                if (Fn)
                    return STATUS_ILLEGAL_INSTRUCTION;
                Pc = Next;
                continue;
            case 0x73:
                if (Inst == 0x100073)
                    return STATUS_BREAKPOINT;
                if (Inst != 0x73)
                    return STATUS_ILLEGAL_INSTRUCTION;
                Status = SystemCall(Cpu);
                if (!NT_SUCCESS(Status))
                    return Status;
                Pc = Next;
                continue;
            default:
                return STATUS_ILLEGAL_INSTRUCTION;
        }
        if (Rd)
            X[Rd] = Value;
        Pc = Next;
    }
}

NTSTATUS NTAPI
NtEmulatorEntry(PNT_EMULATOR_INFO Info)
{
    UNICODE_STRING Rule = RTL_CONSTANT_STRING(L"NtImageExecTest");
    UNICODE_STRING Arguments = RTL_CONSTANT_STRING(L"--rv32i");
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Offset = {0};
    UCHAR Magic[4];
    RV32 *Cpu;

    if (Info->Size < sizeof(*Info) || Info->Version != NT_EMULATOR_VERSION || Info->Peb != NtCurrentPeb() ||
        !Info->EmulatorBase || Info->GuestFlags != 123 || !RtlEqualUnicodeString(&Info->RuleName, &Rule, FALSE) ||
        !RtlEqualUnicodeString(&Info->EmulatorArguments, &Arguments, FALSE) ||
        !NT_SUCCESS(NtReadFile(Info->GuestFileHandle, NULL, NULL, NULL, &Io, Magic, sizeof(Magic), &Offset, NULL)))
        return STATUS_INVALID_PARAMETER;
    if (Info->GuestFormat == NT_EMULATOR_FORMAT_RAW)
        return !Info->GuestImageBase && !Info->GuestEntryPoint && !Info->GuestImageSize ? 97 : STATUS_INVALID_PARAMETER;
    if (!Info->GuestImageBase || Info->GuestImageBase != Info->Peb->ImageBaseAddress ||
        !RtlEqualMemory(Magic, Info->GuestImageBase, sizeof(Magic)))
        return STATUS_INVALID_IMAGE_FORMAT;
    if (Info->GuestFormat == NT_EMULATOR_FORMAT_ELF)
    {
        if (Info->GuestMachine != 243 || Info->GuestClass != ELFCLASS32 || Info->GuestData != ELFDATA2LSB)
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    else if (Info->GuestFormat != NT_EMULATOR_FORMAT_PE || Info->GuestMachine != 0x5032)
        return STATUS_INVALID_IMAGE_FORMAT;

    Cpu = RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*Cpu));
    if (!Cpu)
        return STATUS_NO_MEMORY;
    Cpu->Info = Info;
    return Interpret(Cpu, IMAGE_BASE + (ULONG)((PUCHAR)Info->GuestEntryPoint - (PUCHAR)Info->GuestImageBase));
}
