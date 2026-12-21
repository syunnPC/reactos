/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/ldrfuncs.h>
#include <ndk/umfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>
#include <reactos/elf/elf64.h>
#include <reactos/emulator.h>
#include <stdbool.h>
#include <stdint.h>
#include "tcg/tcg-cond.h"

typedef enum {
#define DEF(Name, Outputs, Inputs, Constants, Flags) INDEX_op_##Name,
#include "tcg/tcg-opc.h"
} TCGOpcode;

typedef unsigned TCGType;
typedef unsigned TCGReg;
typedef uint64_t TCGArg;
typedef struct
{
    TCGOpcode opc;
    TCGType type;
    TCGArg args[4];
} TCGOp;

/* Registers 0..127 are guest GPRs. The remaining slots never alias them. */
enum { PRED = 128, BR = 192, ZERO = 200, TMP, ADDR, RESULT, TAKEN, TARGET, PFS, FRAME, SIGN, REG_COUNT };
#define IMPORT_BASE 0x60000000ULL
#define IMPORT_SIZE 0x10000
enum { TB_COUNT = 256, TB_BYTES = 16384, STACK_SIZE = 0x100000, MAX_OPS = 64 };
typedef enum { ContinueBlock, Branch, Load, Store, CompareLoad, Syscall, Call, Return } EXIT_KIND;
typedef struct _BLOCK
{
    uint64_t Pc, Next, Taken, CompareValue;
    EXIT_KIND Kind;
    unsigned Reg, Reg2, Size, Predicate;
    BOOLEAN Indirect, Conditional, Pair;
    PUCHAR Code;
    ULONG Length;
    struct _BLOCK *Link[2];
} BLOCK;

typedef struct
{
    TCGOp Ops[MAX_OPS];
    unsigned Count;
    PUCHAR Cursor;
    BLOCK *Block;
} TCGContext;

typedef struct
{
    uint64_t Base, Size;
    PUCHAR Data;
    ULONG Flags;
} REGION;

typedef struct
{
    uint64_t R[REG_COUNT];
    uint64_t Frames[32][96];
    unsigned Depth;
    uint64_t Descriptors[64][2];
    PVOID WowMemory, WowService, WowSimulate, WowWin;
    ULONG Gates[64];
    ULONG Context[10];
    BOOLEAN Native32, PrivateImage;
    PNT_EMULATOR_INFO Info;
    USHORT Machine;
    uint64_t Pc, ImageBase, Stack, Teb, Heap, Brk, MapEnd;
    PUCHAR Image, StackData, Code;
    SIZE_T ImageSize;
    REGION Regions[64];
    unsigned RegionCount;
    BLOCK Blocks[TB_COUNT];
    TCGContext Tcg;
} CPU;

PVOID GuestPointer(CPU *Cpu, uint64_t Address, SIZE_T Size, ULONG Flags);
BOOLEAN AddRegion(CPU *Cpu, uint64_t Base, uint64_t Size, PUCHAR Data, ULONG Flags);
BOOLEAN ReadAt(CPU *Cpu, uint64_t Offset, PVOID Buffer, ULONG Size);
NTSTATUS LoadElf(CPU *Cpu);
NTSTATUS LoadPe(CPU *Cpu);
NTSTATUS RunPe(CPU *Cpu);
NTSTATUS LinuxCall(CPU *Cpu, PBOOLEAN Done);
NTSTATUS PeCall(CPU *Cpu, PBOOLEAN Done);
NTSTATUS Translate(CPU *Cpu, BLOCK *Block);
NTSTATUS Compile(CPU *Cpu, BLOCK *Block);
NTSTATUS Execute(CPU *Cpu);
NTSTATUS GuestIo(HANDLE File, BOOLEAN Read, PVOID Buffer, ULONG Length, PIO_STATUS_BLOCK Io);
