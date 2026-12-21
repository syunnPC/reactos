/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "emu.h"

/* The imports below are the only addresses callable outside the guest image. */
static const struct
{
    PCSTR Module, Name;
    unsigned Count;
} Imports[] = {
    {"ntdll.dll", "NtTerminateProcess", 2},
    {"ntdll.dll", "RtlExitUserProcess", 1},
    {"kernel32.dll", "ExitProcess", 1},
    {"kernel32.dll", "GetCurrentProcessId", 0},
    {"kernel32.dll", "GetStdHandle", 1},
    {"kernel32.dll", "WriteFile", 5},
    {"ntdll.dll", "NtWriteFile", 9},
    {"ntdll.dll", "NtReadFile", 9},
    {"ntdll.dll", "NtClose", 1},
    {"ntdll.dll", "NtCreateFile", 11},
    {"ntdll.dll", "NtAllocateVirtualMemory", 6},
    {"ntdll.dll", "NtFreeVirtualMemory", 4},
    {"ntdll.dll", "NtQuerySystemInformation", 4},
    {"ntdll.dll", "NtQueryInformationProcess", 5},
    {"ntdll.dll", "NtOpenKey", 3},
    {"ntdll.dll", "NtQueryValueKey", 6},
    {"ntdll.dll", "NtDelayExecution", 2},
    {"ntdll.dll", "NtWaitForSingleObject", 3},
    {"user32.dll", "MessageBoxW", 4},
    {"user32.dll", "GetSystemMetrics", 1},
    {"gdi32.dll", "GetStockObject", 1},
    {"gdi32.dll", "DeleteObject", 1},
    {"user32.dll", "CreateWindowExW", 12},
    {"user32.dll", "DestroyWindow", 1},
    {"user32.dll", "GetClientRect", 2},
    {"user32.dll", "GetDC", 1},
    {"user32.dll", "ReleaseDC", 2},
    {"gdi32.dll", "TextOutW", 5}
};

typedef NTSTATUS (NTAPI *PREPARE)(PVOID, PULONG, ULONG);
typedef NTSTATUS (NTAPI *SIMULATE)(PULONG, NTSTATUS (*)(CPU *), CPU *);
typedef NTSTATUS (NTAPI *SERVICE)(PCSTR, PULONG);
typedef NTSTATUS (NTAPI *WINCALL)(PCSTR, PULONG, PULONG);

static NTSTATUS
Resolve(PCWSTR Dll, PCSTR Name, PVOID *Proc)
{
    UNICODE_STRING Module;
    ANSI_STRING Entry;
    PVOID Base;
    NTSTATUS Status;

    RtlInitUnicodeString(&Module, Dll);
    RtlInitAnsiString(&Entry, Name);
    Status = LdrGetDllHandle(NULL, NULL, &Module, &Base);
    if (!NT_SUCCESS(Status))
        Status = LdrLoadDll(NULL, NULL, &Module, &Base);
    if (!NT_SUCCESS(Status))
        return Status;
    return LdrGetProcedureAddress(Base, &Entry, 0, Proc);
}

#ifdef _WIN64
NTSTATUS NTAPI RtlWow64GetProcessMachines(HANDLE, PUSHORT, PUSHORT);
#endif

typedef struct
{
    ULONG MaximumLength, Length, Flags, DebugFlags, ConsoleHandle, ConsoleFlags;
    ULONG StandardInput, StandardOutput, StandardError;
} PARAMETERS32;

static NTSTATUS
PrepareWow(CPU *Cpu)
{
#ifdef _WIN64
    NTSTATUS Status;
    ULONG_PTR Peb;
    PTEB32 Teb;
    PARAMETERS32 *Params;
    PRTL_USER_PROCESS_PARAMETERS Native = Cpu->Info->Peb->ProcessParameters;
    USHORT Machine, Host;
#ifdef _M_AMD64
    PVOID Prepare;
#endif
    SIZE_T Size = STACK_SIZE + 0x10000;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessWow64Information, &Peb, sizeof(Peb), NULL);
    if (!NT_SUCCESS(Status) || !Peb || Peb > MAXULONG)
        return STATUS_INVALID_IMAGE_FORMAT;
    Teb = (PTEB32)NtCurrentTeb()->NtTib.ExceptionList;
    if (!Teb || Teb->NtTib.Self != PtrToUlong(Teb) || Teb->ProcessEnvironmentBlock != Peb)
        return STATUS_INVALID_PARAMETER;
    Cpu->Teb = PtrToUlong(Teb);
    Status = Resolve(L"wow64.dll", "Wow64SystemServiceEx", &Cpu->WowService);
    if (!NT_SUCCESS(Status)) return Status;
    Status = Resolve(L"wow64cpu.dll", "Wow64CpuSimulate", &Cpu->WowSimulate);
    if (!NT_SUCCESS(Status)) return Status;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Cpu->WowMemory, 32, &Size,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status)) return Status;
    Params = (PARAMETERS32 *)((PUCHAR)Cpu->WowMemory + 0x8000);
    Params->MaximumLength = Params->Length = sizeof(*Params);
    Params->Flags = RTL_USER_PROCESS_PARAMETERS_NORMALIZED;
    Params->ConsoleHandle = HandleToUlong(Native->ConsoleHandle);
    Params->ConsoleFlags = Native->ConsoleFlags;
    Params->StandardInput = HandleToUlong(Native->StandardInput);
    Params->StandardOutput = HandleToUlong(Native->StandardOutput);
    Params->StandardError = HandleToUlong(Native->StandardError);
    ((PEB32 *)Peb)->ProcessParameters = PtrToUlong(Params);
    if (!AddRegion(Cpu, PtrToUlong(Params), sizeof(*Params), (PUCHAR)Params, PF_R | PF_W))
        return STATUS_INVALID_IMAGE_FORMAT;
    Cpu->Stack = PtrToUlong(Cpu->WowMemory) + 0x10000;
    Cpu->Regions[0].Base = Cpu->Stack;
    Cpu->Regions[0].Data = UlongToPtr((ULONG)Cpu->Stack);
    Teb->NtTib.StackBase = (ULONG)Cpu->Stack + STACK_SIZE;
    Teb->NtTib.StackLimit = (ULONG)Cpu->Stack;
    Teb->DeallocationStack = (ULONG)Cpu->Stack;
    Cpu->R[4] = Teb->NtTib.StackBase - 8;
    *(PULONG)(ULONG_PTR)(Cpu->R[4] + 4) = (ULONG)Peb;
    if (!AddRegion(Cpu, Peb, sizeof(PEB32), (PUCHAR)Peb, PF_R | PF_W) ||
        !AddRegion(Cpu, PtrToUlong(Teb), sizeof(*Teb), (PUCHAR)Teb, PF_R | PF_W))
        return STATUS_INVALID_IMAGE_FORMAT;
    Status = RtlWow64GetProcessMachines(NtCurrentProcess(), &Machine, &Host);
    if (!NT_SUCCESS(Status) || Machine != IMAGE_FILE_MACHINE_I386 || Host != IMAGE_FILE_MACHINE_NATIVE)
        return STATUS_INVALID_IMAGE_FORMAT;
#if DBG
    DbgPrint("NTTCG: RtlWow64GetProcessMachines %04x on %04x\n", Machine, Host);
#endif
#ifdef _M_AMD64
    Status = Resolve(L"wow64cpu.dll", "Wow64CpuPrepare", &Prepare);
    if (!NT_SUCCESS(Status)) return Status;
    Status = ((PREPARE)Prepare)(Cpu->WowMemory, Cpu->Gates, RTL_NUMBER_OF(Imports));
    if (!NT_SUCCESS(Status)) return Status;
    Cpu->Native32 = TRUE;
#endif
#if DBG
    DbgPrint("NTTCG: WoW64 PEB32 %p TEB32 %p stack %p\n", (PVOID)Peb, Teb, (PVOID)Cpu->Stack);
#endif
    return STATUS_SUCCESS;
#else
    return STATUS_NOT_SUPPORTED;
#endif
}

static PVOID
ImagePointer(CPU *Cpu, uint64_t Rva, ULONG Size)
{
    if (Rva >= Cpu->ImageSize || Size > Cpu->ImageSize - Rva)
        return NULL;
    return Cpu->Image + Rva;
}

static PCSTR
ImageString(CPU *Cpu, uint64_t Rva)
{
    PCHAR Text = ImagePointer(Cpu, Rva, 1);
    ULONG i;
    if (!Text) return NULL;
    for (i = 0; i < 256 && i < Cpu->ImageSize - Rva; ++i)
        if (!Text[i]) return Text;
    return NULL;
}

static NTSTATUS
Bind(CPU *Cpu, IMAGE_DATA_DIRECTORY Dir)
{
    unsigned Width = Cpu->Machine == IMAGE_FILE_MACHINE_I386 ? 4 : 8;
    uint64_t Offset = Dir.VirtualAddress;
    ULONG Left = Dir.Size;

    if (!Left) return STATUS_SUCCESS;
    while (Left >= sizeof(IMAGE_IMPORT_DESCRIPTOR))
    {
        IMAGE_IMPORT_DESCRIPTOR Desc;
        PCSTR Module;
        uint64_t Source, Dest;
        PVOID P = ImagePointer(Cpu, Offset, sizeof(Desc));
        if (!P) return STATUS_INVALID_IMAGE_FORMAT;
        RtlCopyMemory(&Desc, P, sizeof(Desc));
        if (!Desc.Name) return STATUS_SUCCESS;
        Module = ImageString(Cpu, Desc.Name);
        if (!Module || !Desc.FirstThunk) return STATUS_INVALID_IMAGE_FORMAT;
        Dest = Desc.FirstThunk;
        Source = Desc.OriginalFirstThunk ? Desc.OriginalFirstThunk : Dest;
        for (;; Source += Width, Dest += Width)
        {
            unsigned i;
            PCSTR Name;
            uint64_t Value = 0;
            P = ImagePointer(Cpu, Source, Width);
            if (!P) return STATUS_INVALID_IMAGE_FORMAT;
            RtlCopyMemory(&Value, P, Width);
            if (!Value) break;
            if (Value > MAXLONG) return STATUS_ORDINAL_NOT_FOUND;
            Name = ImageString(Cpu, Value + 2);
            P = ImagePointer(Cpu, Dest, Width);
            if (!Name || !P) return STATUS_INVALID_IMAGE_FORMAT;
            for (i = 0; i < RTL_NUMBER_OF(Imports); ++i)
                if (!_stricmp(Module, Imports[i].Module) && !strcmp(Name, Imports[i].Name))
                    break;
            if (i == RTL_NUMBER_OF(Imports) || (Width == 8 && i > 6))
                return STATUS_ENTRYPOINT_NOT_FOUND;
            Value = IMPORT_BASE + 16 * i;
            if (Cpu->Machine == IMAGE_FILE_MACHINE_IA64)
            {
                Cpu->Descriptors[i][0] = Value;
                Value += IMPORT_SIZE;
            }
            if (Cpu->Native32) Value = Cpu->Gates[i];
            RtlCopyMemory(P, &Value, Width);
        }
        Offset += sizeof(Desc);
        Left -= sizeof(Desc);
    }
    return STATUS_INVALID_IMAGE_FORMAT;
}

static NTSTATUS
Relocate(CPU *Cpu, IMAGE_DATA_DIRECTORY Dir, uint64_t Delta)
{
    ULONG Left = Dir.Size;
    uint64_t Offset = Dir.VirtualAddress;

    if (!Delta) return STATUS_SUCCESS;
    if (!Left) return STATUS_CONFLICTING_ADDRESSES;
    while (Left)
    {
        IMAGE_BASE_RELOCATION Header;
        PUCHAR P;
        ULONG i;
        P = ImagePointer(Cpu, Offset, sizeof(Header));
        if (!P || Left < sizeof(Header)) return STATUS_INVALID_IMAGE_FORMAT;
        RtlCopyMemory(&Header, P, sizeof(Header));
        if (Header.SizeOfBlock < sizeof(Header) || Header.SizeOfBlock > Left ||
            (Header.SizeOfBlock & 1) || !ImagePointer(Cpu, Offset, Header.SizeOfBlock))
            return STATUS_INVALID_IMAGE_FORMAT;
        for (i = sizeof(Header); i < Header.SizeOfBlock; i += 2)
        {
            USHORT Item;
            unsigned Width;
            uint64_t Value = 0;
            PVOID Fix;
            RtlCopyMemory(&Item, P + i, 2);
            if (!(Item >> 12)) continue;
            if ((Item >> 12) == IMAGE_REL_BASED_HIGHLOW) Width = 4;
            else if ((Item >> 12) == IMAGE_REL_BASED_DIR64) Width = 8;
            else return STATUS_NOT_SUPPORTED;
            Fix = ImagePointer(Cpu, (uint64_t)Header.VirtualAddress + (Item & 4095), Width);
            if (!Fix) return STATUS_INVALID_IMAGE_FORMAT;
            RtlCopyMemory(&Value, Fix, Width);
            Value += Delta;
            RtlCopyMemory(Fix, &Value, Width);
        }
        Offset += Header.SizeOfBlock;
        Left -= Header.SizeOfBlock;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
LoadPe(CPU *Cpu)
{
    IMAGE_DOS_HEADER Dos;
    IMAGE_NT_HEADERS64 Nt;
    IMAGE_NT_HEADERS32 Small;
    IMAGE_SECTION_HEADER Sections[48];
    IMAGE_DATA_DIRECTORY *Dirs;
    ULONG Headers, Entry, i;
    uint64_t Preferred, Stack = Cpu->Stack + STACK_SIZE - 64;
    NTSTATUS Status;
    BOOLEAN Is32;
    PVOID Heap = Cpu->Info->Peb->ProcessHeap;

    Cpu->Machine = Cpu->Info->GuestMachine;
    Is32 = Cpu->Machine == IMAGE_FILE_MACHINE_I386;
    if ((!Is32 && Cpu->Machine != IMAGE_FILE_MACHINE_ARM64 && Cpu->Machine != IMAGE_FILE_MACHINE_AMD64 &&
         Cpu->Machine != IMAGE_FILE_MACHINE_IA64) ||
        !ReadAt(Cpu, 0, &Dos, sizeof(Dos)) || Dos.e_magic != IMAGE_DOS_SIGNATURE || Dos.e_lfanew < 0 ||
        !ReadAt(Cpu, Dos.e_lfanew, &Nt, sizeof(Nt)) || Nt.Signature != IMAGE_NT_SIGNATURE ||
        Nt.FileHeader.Machine != Cpu->Machine || !Nt.FileHeader.NumberOfSections ||
        Nt.FileHeader.NumberOfSections > RTL_NUMBER_OF(Sections) ||
        Nt.FileHeader.SizeOfOptionalHeader != (Is32 ? sizeof(Small.OptionalHeader) : sizeof(Nt.OptionalHeader)) ||
        Nt.OptionalHeader.Magic != (Is32 ? IMAGE_NT_OPTIONAL_HDR32_MAGIC : IMAGE_NT_OPTIONAL_HDR64_MAGIC))
        return STATUS_INVALID_IMAGE_FORMAT;
    RtlCopyMemory(&Small, &Nt, sizeof(Small));
    Preferred = Is32 ? Small.OptionalHeader.ImageBase : Nt.OptionalHeader.ImageBase;
    Dirs = Is32 ? Small.OptionalHeader.DataDirectory : Nt.OptionalHeader.DataDirectory;
    Entry = Nt.OptionalHeader.AddressOfEntryPoint;
    Headers = Nt.OptionalHeader.SizeOfHeaders;
    Cpu->ImageSize = Nt.OptionalHeader.SizeOfImage;
    if (!Headers || Headers > Cpu->ImageSize || Entry >= Cpu->ImageSize ||
        Cpu->ImageSize > 128 * 1024 * 1024 || Dirs[IMAGE_DIRECTORY_ENTRY_TLS].Size ||
        !ReadAt(Cpu, (uint64_t)Dos.e_lfanew + (Is32 ? sizeof(Small) : sizeof(Nt)), Sections,
                Nt.FileHeader.NumberOfSections * sizeof(Sections[0])))
        return STATUS_INVALID_IMAGE_FORMAT;
    Cpu->ImageBase = Preferred;
    if (Is32)
    {
        Status = PrepareWow(Cpu);
        if (!NT_SUCCESS(Status)) return Status;
        if ((ULONG_PTR)Cpu->Info->GuestImageBase > MAXULONG)
            return STATUS_CONFLICTING_ADDRESSES;
        if (Cpu->Info->GuestImageBase)
            Cpu->ImageBase = PtrToUlong(Cpu->Info->GuestImageBase);
#ifdef _WIN64
        else
        {
            /* A 4 KiB section alignment may preclude SEC_IMAGE on IA-64.
             * Keep guest pointers directly usable by the 32-bit NT thunks. */
            PTEB32 Teb = (PTEB32)NtCurrentTeb()->NtTib.ExceptionList;
            PVOID Base = UlongToPtr((ULONG)Preferred);
            SIZE_T Size = Cpu->ImageSize;

            if (Cpu->Native32)
                return STATUS_INVALID_IMAGE_FORMAT;
            Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 32, &Size,
                                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (Status == STATUS_CONFLICTING_ADDRESSES)
            {
                Base = NULL;
                Size = Cpu->ImageSize;
                Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 32, &Size,
                                                 MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            }
            if (!NT_SUCCESS(Status))
                return Status;
            Cpu->PrivateImage = TRUE;
            Cpu->Image = Base;
            Cpu->ImageBase = PtrToUlong(Base);
            ((PEB32 *)UlongToPtr(Teb->ProcessEnvironmentBlock))->ImageBaseAddress = PtrToUlong(Base);
        }
#endif
    }
    if (!Cpu->PrivateImage)
        Cpu->Image = RtlAllocateHeap(Heap, HEAP_ZERO_MEMORY, Cpu->ImageSize);
    if (!Cpu->Image) return STATUS_NO_MEMORY;
    if (!ReadAt(Cpu, 0, Cpu->Image, Headers) ||
        !AddRegion(Cpu, Cpu->ImageBase, Headers, Cpu->Image, PF_R))
        return STATUS_INVALID_IMAGE_FORMAT;
    for (i = 0; i < Nt.FileHeader.NumberOfSections; ++i)
    {
        IMAGE_SECTION_HEADER *S = &Sections[i];
        ULONG Size = max(S->Misc.VirtualSize, S->SizeOfRawData);
        PUCHAR Data = ImagePointer(Cpu, S->VirtualAddress, Size);
        ULONG Flags = PF_R;
        if (!Size) continue;
        if (S->Characteristics & IMAGE_SCN_MEM_EXECUTE) Flags |= PF_X;
        if (S->Characteristics & IMAGE_SCN_MEM_WRITE) Flags |= PF_W;
        if (!Data || (Flags & (PF_X | PF_W)) == (PF_X | PF_W) ||
            (S->SizeOfRawData && !ReadAt(Cpu, S->PointerToRawData, Data, S->SizeOfRawData)) ||
            !AddRegion(Cpu, Cpu->ImageBase + S->VirtualAddress, Size, Data, Flags))
            return STATUS_INVALID_IMAGE_FORMAT;
    }
    Status = Relocate(Cpu, Dirs[IMAGE_DIRECTORY_ENTRY_BASERELOC], Cpu->ImageBase - Preferred);
    if (!NT_SUCCESS(Status)) return Status;
    Status = Bind(Cpu, Dirs[IMAGE_DIRECTORY_ENTRY_IMPORT]);
    if (!NT_SUCCESS(Status)) return Status;
    Cpu->Pc = Cpu->ImageBase + Entry;
    if (Is32 && !Cpu->PrivateImage)
    {
        /* The kernel owns the SEC_IMAGE mapping. Only copy the bound IAT. */
        IMAGE_DATA_DIRECTORY Iat = Dirs[IMAGE_DIRECTORY_ENTRY_IAT];
        PVOID Source = ImagePointer(Cpu, Iat.VirtualAddress, Iat.Size);
        PVOID Dest = (PUCHAR)Cpu->Info->GuestImageBase + Iat.VirtualAddress;
        PVOID Base = Dest;
        SIZE_T Size = Iat.Size;
        ULONG Old;
        if (!Source || !Size || Iat.VirtualAddress + Size > Cpu->Info->GuestImageSize)
            return STATUS_INVALID_IMAGE_FORMAT;
        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READWRITE, &Old);
        if (!NT_SUCCESS(Status)) return Status;
        RtlCopyMemory(Dest, Source, Iat.Size);
        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, Old, &Old);
        if (!NT_SUCCESS(Status)) return Status;
    }
    else if (!Is32)
    {
        uint64_t Peb = Cpu->Stack + 0x1000;
        uint64_t Params = Cpu->Stack + 0x5000;
        uint64_t Tls = Cpu->Stack + 0x6000;
        uint64_t StackBase = Cpu->Stack + STACK_SIZE;
        uint64_t StackLimit = Cpu->Stack + 0x10000;
        PRTL_USER_PROCESS_PARAMETERS Native = Cpu->Info->Peb->ProcessParameters;
        uint64_t Handles[] = {(ULONG_PTR)Native->StandardInput, (ULONG_PTR)Native->StandardOutput,
                              (ULONG_PTR)Native->StandardError};
        RtlCopyMemory(Cpu->StackData + 0x1010, &Cpu->ImageBase, 8);
        RtlCopyMemory(Cpu->StackData + 0x1020, &Params, 8);
        /* NT_TIB, TLS array and PEB use the 64-bit guest layout on every host. */
        Cpu->Teb = Cpu->Stack + 0x3000;
        RtlCopyMemory(Cpu->StackData + 0x3008, &StackBase, 8);
        RtlCopyMemory(Cpu->StackData + 0x3010, &StackLimit, 8);
        RtlCopyMemory(Cpu->StackData + 0x3030, &Cpu->Teb, 8);
        RtlCopyMemory(Cpu->StackData + 0x3058, &Tls, 8);
        RtlCopyMemory(Cpu->StackData + 0x3060, &Peb, 8);
        RtlCopyMemory(Cpu->StackData + 0x5020, Handles, sizeof(Handles));
        if (Cpu->Machine == IMAGE_FILE_MACHINE_ARM64)
        {
            Cpu->R[0] = Peb;
            Cpu->R[31] = Stack;
            Cpu->R[18] = Cpu->Teb;
        }
        else if (Cpu->Machine == IMAGE_FILE_MACHINE_AMD64)
        {
            Cpu->R[1] = Peb;
            Cpu->R[4] = Stack - 8;
        }
        else
        {
            PVOID Descriptor = ImagePointer(Cpu, Entry, 16);
            if (!Descriptor || !AddRegion(Cpu, IMPORT_BASE + IMPORT_SIZE, sizeof(Cpu->Descriptors),
                                          (PUCHAR)Cpu->Descriptors, PF_R))
                return STATUS_INVALID_IMAGE_FORMAT;
            RtlCopyMemory(&Cpu->Pc, Descriptor, 8);
            RtlCopyMemory(&Cpu->R[1], (PUCHAR)Descriptor + 8, 8);
            Cpu->R[12] = Stack;
            Cpu->R[13] = Cpu->Teb;
            Cpu->R[32] = Peb;
            Cpu->R[PRED] = 1;
        }
    }
    return GuestPointer(Cpu, Cpu->Pc, 1, PF_X) ? STATUS_SUCCESS : STATUS_INVALID_IMAGE_FORMAT;
}

NTSTATUS
PeCall(CPU *Cpu, PBOOLEAN Done)
{
    unsigned Id = (Cpu->Pc - IMPORT_BASE) / 16, i, Count;
    uint64_t *R = Cpu->R, A[12] = {0}, Result = 0;
    PRTL_USER_PROCESS_PARAMETERS Params = Cpu->Info->Peb->ProcessParameters;
    PCSTR Name;
    PVOID P;
    ULONG Args[12], Code = 0;
    NTSTATUS Status;
    IO_STATUS_BLOCK Io = {0};
    BOOLEAN Small = Cpu->Machine == IMAGE_FILE_MACHINE_I386;

    if (Id >= RTL_NUMBER_OF(Imports) || (Cpu->Pc & 15))
        return STATUS_ENTRYPOINT_NOT_FOUND;
    Name = Imports[Id].Name;
    Count = Imports[Id].Count;
    if (Small)
    {
        P = GuestPointer(Cpu, R[4], (Count + 1) * 4, PF_R);
        if (!P) return STATUS_BAD_STACK;
        RtlCopyMemory(Args, (PUCHAR)P + 4, Count * 4);
        for (i = 0; i < Count; ++i) A[i] = Args[i];
        Cpu->Pc = 0;
        RtlCopyMemory(&Cpu->Pc, P, 4);
        R[4] += (Count + 1) * 4;
    }
    else if (Cpu->Machine == IMAGE_FILE_MACHINE_AMD64)
    {
        A[0] = R[1]; A[1] = R[2]; A[2] = R[8]; A[3] = R[9];
        P = GuestPointer(Cpu, R[4], 8 + Count * 8, PF_R);
        if (!P) return STATUS_BAD_STACK;
        RtlCopyMemory(&Cpu->Pc, P, 8);
        if (Count > 4) RtlCopyMemory(A + 4, (PUCHAR)P + 40, (Count - 4) * 8);
        R[4] += 8;
    }
    else if (Cpu->Machine == IMAGE_FILE_MACHINE_ARM64)
    {
        RtlCopyMemory(A, R, 64);
        if (Count > 8)
        {
            P = GuestPointer(Cpu, R[31], 8, PF_R);
            if (!P) return STATUS_BAD_STACK;
            RtlCopyMemory(A + 8, P, 8);
        }
        Cpu->Pc = R[30];
    }
    else
    {
        RtlCopyMemory(A, R + 32, min(Count, 8) * 8);
        if (Count > 8)
        {
            P = GuestPointer(Cpu, R[12] + 16, (Count - 8) * 8, PF_R);
            if (!P) return STATUS_BAD_STACK;
            RtlCopyMemory(A + 8, P, (Count - 8) * 8);
        }
        Cpu->Pc = R[BR];
        if (Cpu->Depth)
        {
            R[FRAME] = R[PFS];
            RtlCopyMemory(R + 32, Cpu->Frames[--Cpu->Depth], 96 * 8);
        }
    }
    if (Id < 3)
    {
        if (!Id && A[0] != (Small ? MAXULONG : UINT64_MAX) && A[0])
            return STATUS_INVALID_HANDLE;
        *Done = TRUE;
        return (NTSTATUS)A[!Id];
    }
    if (Id == 3)
        Result = HandleToUlong(NtCurrentTeb()->ClientId.UniqueProcess);
    else if (Id == 4)
        Result = (ULONG_PTR)((ULONG)A[0] == STD_OUTPUT_HANDLE ? Params->StandardOutput :
                             (ULONG)A[0] == STD_ERROR_HANDLE ? Params->StandardError :
                             (ULONG)A[0] == STD_INPUT_HANDLE ? Params->StandardInput : INVALID_HANDLE_VALUE);
    else if (Id == 5 || (Id == 6 && !Small))
    {
        uint64_t Address = Id == 5 ? A[1] : A[5];
        uint64_t Length = Id == 5 ? A[2] : A[6];
        HANDLE Output = (HANDLE)(ULONG_PTR)A[0];
        PVOID Buffer = GuestPointer(Cpu, Address, Length, PF_R);
        if (!Buffer || Length > MAXLONG || (Id == 5 && A[4]) ||
            (Id == 6 && (A[1] || A[2] || A[3] || A[7] || A[8])))
            return STATUS_INVALID_PARAMETER;
        P = GuestPointer(Cpu, Id == 5 ? A[3] : A[4], Id == 5 ? 4 : 16, PF_W);
        if (!P) return STATUS_ACCESS_VIOLATION;
        Status = GuestIo(Output, FALSE, Buffer, (ULONG)Length, &Io);
        if (Id == 5)
        {
            RtlCopyMemory(P, &Io.Information, 4);
            Result = NT_SUCCESS(Status);
        }
        else
        {
            uint64_t GuestIoStatus[2] = {(ULONG)Io.Status, Io.Information};
            RtlCopyMemory(P, GuestIoStatus, sizeof(GuestIoStatus));
            Result = Status;
        }
    }
    else if (Small && Id < 18)
        Result = ((SERVICE)Cpu->WowService)(Name, Args);
    else if (Small)
    {
        if (!Cpu->WowWin)
        {
            Status = Resolve(L"wow64win.dll", "Wow64WinCall", &Cpu->WowWin);
            if (!NT_SUCCESS(Status)) return Status;
        }
        Status = ((WINCALL)Cpu->WowWin)(Name, Args, &Code);
        if (!NT_SUCCESS(Status)) return Status;
        Result = Code;
    }
    else
        return STATUS_NOT_SUPPORTED;
    R[Cpu->Machine == IMAGE_FILE_MACHINE_IA64 ? 8 : 0] = Small ? (ULONG)Result : Result;
    return STATUS_SUCCESS;
}

NTSTATUS
RunPe(CPU *Cpu)
{
    BOOLEAN Done = FALSE;
    NTSTATUS Status;
    unsigned i;

    if (Cpu->Machine != IMAGE_FILE_MACHINE_I386) return Execute(Cpu);
    if (!Cpu->Native32) return ((SIMULATE)Cpu->WowSimulate)(NULL, Execute, Cpu);
    do
    {
        if (!GuestPointer(Cpu, Cpu->Pc, 1, PF_X) ||
            !GuestPointer(Cpu, Cpu->R[4] - 16, 16, PF_W))
            return STATUS_ACCESS_VIOLATION;
        for (i = 0; i < 8; ++i) Cpu->Context[i] = (ULONG)Cpu->R[i];
        Cpu->Context[8] = (ULONG)Cpu->Pc;
        Status = ((SIMULATE)Cpu->WowSimulate)(Cpu->Context, NULL, NULL);
        if (!NT_SUCCESS(Status)) return Status;
        for (i = 0; i < 8; ++i) Cpu->R[i] = Cpu->Context[i];
        Cpu->Pc = IMPORT_BASE + 16ULL * Cpu->Context[9];
        Status = PeCall(Cpu, &Done);
    } while (!Done && NT_SUCCESS(Status));
    return Status;
}
