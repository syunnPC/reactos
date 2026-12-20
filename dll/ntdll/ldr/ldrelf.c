/*
 * PROJECT:     ReactOS NT User-Mode Library
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     System V ELF process entry
 */

#include <ntdll.h>
#include <ndk/sefuncs.h>
#include <reactos/unix.h>
#if defined(_M_IX86) || defined(_M_AMD64)
#include <ndk/arch/ketypes.h>
#endif
#include <winioctl.h>
#include <reactos/drivers/ksecdd/ksecioctl.h>
#include <reactos/elf/common.h>
#ifdef _WIN64
#include <reactos/elf/elf64.h>
#else
#include <reactos/elf/elf32.h>
#endif
#include "ldrelf.h"

enum
{
    AT_NULL = 0,
    AT_PHDR = 3,
    AT_PHENT = 4,
    AT_PHNUM = 5,
    AT_PAGESZ = 6,
    AT_BASE = 7,
    AT_FLAGS = 8,
    AT_ENTRY = 9,
    AT_UID = 11,
    AT_EUID = 12,
    AT_GID = 13,
    AT_EGID = 14,
    AT_PLATFORM = 15,
    AT_HWCAP = 16,
    AT_CLKTCK = 17,
    AT_SECURE = 23,
    AT_RANDOM = 25,
    AT_EXECFN = 31
};

typedef struct _ELF_AUXV
{
    ULONG_PTR Type;
    ULONG_PTR Value;
} ELF_AUXV;

#if defined(_M_AMD64)
static const CHAR ElfPlatform[] = "x86_64";
#elif defined(_M_IX86)
static const CHAR ElfPlatform[] = "i386";
#elif defined(_M_ARM64)
static const CHAR ElfPlatform[] = "aarch64";
#elif defined(_M_IA64)
static const CHAR ElfPlatform[] = "ia64";
#elif defined(_M_ARM)
static const CHAR ElfPlatform[] = "v7l";
#endif

NTSTATUS NTAPI
RtlUnicodeToUTF8N(PCHAR Destination, ULONG Capacity, PULONG Written, PCWSTR Source, ULONG Size);

static NTSTATUS
LdrpElfCredentials(PCWSTR Subsystem, PULONG Uid, PULONG Gid)
{
    union
    {
        TOKEN_USER User;
        TOKEN_PRIMARY_GROUP Group;
        UCHAR Buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    } Info;
    HANDLE Token;
    NTSTATUS Status;
    ULONG Size;

    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtQueryInformationToken(Token, TokenUser, &Info, sizeof(Info), &Size);
    if (NT_SUCCESS(Status))
        Status = RtlQueryUnixId(Subsystem, Info.User.User.Sid, FALSE, Uid);
    if (NT_SUCCESS(Status))
        Status = NtQueryInformationToken(Token, TokenPrimaryGroup, &Info, sizeof(Info), &Size);
    if (NT_SUCCESS(Status))
        Status = RtlQueryUnixId(Subsystem, Info.Group.PrimaryGroup, TRUE, Gid);
    NtClose(Token);
    return Status;
}

static NTSTATUS
LdrpElfRandom(PVOID Buffer, ULONG Size)
{
    UNICODE_STRING Device = RTL_CONSTANT_STRING(L"\\Device\\KsecDD");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File;
    NTSTATUS Status;

    InitializeObjectAttributes(&Attributes, &Device, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(
        &File, SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtDeviceIoControlFile(File, NULL, NULL, NULL, &Io, IOCTL_KSEC_RANDOM_FILL_BUFFER, NULL, 0, Buffer, Size);
    NtClose(File);
    return Status;
}

static NTSTATUS
LdrpElfInterpreterPath(PCWSTR Subsystem, PWSTR Path, PUNICODE_STRING Name)
{
    UNICODE_STRING Root = {0};
    NTSTATUS Status;
    PWSTR p;
    SIZE_T Size;

    for (p = Path; *p; ++p)
    {
        if (*p == L'/')
            *p = L'\\';
    }

    if (!_wcsnicmp(Path, L"\\SystemRoot\\", 12) || !_wcsnicmp(Path, L"\\Device\\", 8) || !_wcsnicmp(Path, L"\\??\\", 4))
    {
        return RtlCreateUnicodeString(Name, Path) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
    }

    if (*Path != L'\\')
    {
        return RtlDosPathNameToNtPathName_U(Path, Name, NULL, NULL) ? STATUS_SUCCESS : STATUS_OBJECT_PATH_SYNTAX_BAD;
    }

    Status = RtlQueryUnixRoot(Subsystem, &Root);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Root.Buffer[Root.Length / sizeof(WCHAR) - 1] == L'\\')
        Root.Length -= sizeof(WCHAR);
    Size = sizeof(L"\\??\\") + Root.Length + (p - Path) * sizeof(WCHAR);
    Status = STATUS_NAME_TOO_LONG;
    if (Size <= UNICODE_STRING_MAX_BYTES)
    {
        Name->Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (Name->Buffer)
        {
            Name->Length = 0;
            Name->MaximumLength = (USHORT)Size;
            RtlAppendUnicodeToString(Name, L"\\??\\");
            RtlAppendUnicodeStringToString(Name, &Root);
            Status = RtlAppendUnicodeToString(Name, Path);
        }
        else
            Status = STATUS_NO_MEMORY;
    }
    RtlFreeUnicodeString(&Root);
    return Status;
}

static NTSTATUS
LdrpOpenElfInterpreter(PELF_IMAGE_INFORMATION Elf, PBOOLEAN Linux, PHANDLE Section)
{
    ULONG Size = (ULONG)Elf->InterpSize;
    PCHAR Bytes;
    PWSTR Path;
    ULONG Length;
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File;
    NTSTATUS Status;

    Bytes = RtlAllocateHeap(LdrpHeap, 0, Size);
    if (!Bytes)
        return STATUS_NO_MEMORY;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessElfInterpreter, Bytes, Size, NULL);
    if (NT_SUCCESS(Status))
    {
#if defined(_M_AMD64) || defined(_M_IX86) || defined(_M_ARM64) || defined(_M_IA64)
        if (!Elf->OsAbi && LdrpLinuxInterpreter(Bytes))
            *Linux = TRUE;
#endif
        Status = RtlUTF8ToUnicodeN(NULL, 0, &Length, Bytes, Size);
    }
    if (Status == STATUS_SUCCESS && Length > UNICODE_STRING_MAX_BYTES)
        Status = STATUS_NAME_TOO_LONG;
    if (Status == STATUS_SUCCESS)
    {
        Path = RtlAllocateHeap(LdrpHeap, 0, Length);
        if (!Path)
            Status = STATUS_NO_MEMORY;
        else
        {
            Status = RtlUTF8ToUnicodeN(Path, Length, &Length, Bytes, Size);
            if (Status == STATUS_SUCCESS)
                Status = LdrpElfInterpreterPath(*Linux ? L"Linux" : L"ELF", Path, &Name);
            RtlFreeHeap(LdrpHeap, 0, Path);
        }
    }
    RtlFreeHeap(LdrpHeap, 0, Bytes);
    if (Status == STATUS_SOME_NOT_MAPPED)
        return STATUS_ILLEGAL_CHARACTER;
    if (!NT_SUCCESS(Status))
        return Status;

    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(
        &File, FILE_READ_DATA | FILE_EXECUTE | SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_DELETE,
        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    RtlFreeUnicodeString(&Name);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtCreateSection(
        Section, SECTION_QUERY | SECTION_MAP_READ | SECTION_MAP_EXECUTE, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File);
    NtClose(File);
    return Status;
}

static NTSTATUS
LdrpMapElfInterpreter(PELF_IMAGE_INFORMATION Elf, PBOOLEAN Linux, PULONG_PTR Bias, PULONG_PTR Entry)
{
    ELF_IMAGE_INFORMATION Interpreter;
    HANDLE Section;
    PVOID Base = NULL;
    SIZE_T Size = 0;
    NTSTATUS Status;

    Status = LdrpOpenElfInterpreter(Elf, Linux, &Section);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtQuerySection(Section, SectionElfImageInformation, &Interpreter, sizeof(Interpreter), NULL);
    if (NT_SUCCESS(Status))
    {
        if (Interpreter.Class != Elf->Class || Interpreter.Machine != Elf->Machine || Interpreter.Data != Elf->Data ||
            !Interpreter.EntryPoint)
            Status = STATUS_INVALID_IMAGE_FORMAT;
        else
            Status =
                NtMapViewOfSection(Section, NtCurrentProcess(), &Base, 0, 0, NULL, &Size, ViewShare, 0, PAGE_READONLY);
    }
    NtClose(Section);
    if (!NT_SUCCESS(Status))
        return Status;

    *Bias = (ULONG_PTR)Base - (ULONG_PTR)Interpreter.ImageBase;
    *Entry = *Bias + (ULONG_PTR)Interpreter.EntryPoint;
    return STATUS_SUCCESS;
}

/* The NT command line uses backslashes to escape quotes. Splitting the UTF-8
 * text in place preserves non-ASCII characters and empty quoted arguments. */
static PCHAR
LdrpSplitElfArguments(PCHAR Line, PULONG Count)
{
    PCHAR Read = Line, Write = Line;
    ULONG Slashes;
    BOOLEAN Quoted;

    *Count = 0;
    while (*Read == ' ' || *Read == '\t')
        ++Read;
    while (*Read)
    {
        ++*Count;
        Quoted = FALSE;
        while (*Read && (Quoted || (*Read != ' ' && *Read != '\t')))
        {
            Slashes = 0;
            while (*Read == '\\')
            {
                ++Slashes;
                ++Read;
            }
            if (*Read != '"')
            {
                RtlFillMemory(Write, Slashes, '\\');
                Write += Slashes;
                if (Slashes)
                    continue;
                *Write++ = *Read++;
                continue;
            }

            RtlFillMemory(Write, Slashes / 2, '\\');
            Write += Slashes / 2;
            ++Read;
            if (Slashes & 1)
                *Write++ = '"';
            else if (Quoted && *Read == '"')
                *Write++ = *Read++;
            else
                Quoted = !Quoted;
        }
        while (*Read == ' ' || *Read == '\t')
            ++Read;
        *Write++ = '\0';
    }
    return Write;
}

typedef struct _ELF_STACK_DATA
{
    ELF_AUXV Aux[19];
    UCHAR Random[16];
    CHAR Platform[sizeof(ElfPlatform)];
} ELF_STACK_DATA;

NTSTATUS
LdrpPrepareElfStack(PRTL_USER_PROCESS_PARAMETERS Params, PLDRP_ELF_STARTUP Startup)
{
    PUNICODE_STRING Image = &Params->ImagePathName;
    PUNICODE_STRING Line = &Params->CommandLine;
    PWSTR Env = Params->Environment;
    SIZE_T EnvSize = 0;
    ULONGLONG Capacity;
    PCHAR Next;
    ULONG Written;
    NTSTATUS Status;

    Startup->EnvCount = 0;
    if (Env)
    {
        SIZE_T Remaining = Params->EnvironmentSize ? Params->EnvironmentSize / sizeof(WCHAR) : MAXULONG;
        while (Remaining && *Env)
        {
            SIZE_T Length = wcsnlen(Env, Remaining);
            if (Length == Remaining)
                return STATUS_INVALID_PARAMETER;
            ++Startup->EnvCount;
            Env += Length + 1;
            Remaining -= Length + 1;
        }
        EnvSize = (Env - Params->Environment) * sizeof(WCHAR);
    }

    /* Each UTF-16 code unit needs at most three UTF-8 bytes. */
    Capacity = 3ULL * (EnvSize + (ULONGLONG)Line->Length + 2 * Image->Length) / sizeof(WCHAR) + 2;
    if (Capacity > MAXULONG)
        return STATUS_INTEGER_OVERFLOW;
    Startup->Strings = RtlAllocateHeap(LdrpHeap, 0, (ULONG)Capacity);
    if (!Startup->Strings)
        return STATUS_NO_MEMORY;

    Next = Startup->Strings;
    Startup->ArgCount = 0;
    if (Line->Length && !RtlEqualUnicodeString(Line, Image, FALSE))
    {
        Status = RtlUnicodeToUTF8N(Next, (ULONG)Capacity, &Written, Line->Buffer, Line->Length);
        if (!NT_SUCCESS(Status))
            goto Failure;
        Next[Written] = '\0';
        Next = LdrpSplitElfArguments(Next, &Startup->ArgCount);
    }
    if (!Startup->ArgCount)
    {
        Status = RtlUnicodeToUTF8N(Next, (ULONG)Capacity, &Written, Image->Buffer, Image->Length);
        if (!NT_SUCCESS(Status))
            goto Failure;
        Next[Written] = '\0';
        Next += Written + 1;
        Startup->ArgCount = 1;
    }

    if (EnvSize)
    {
        Status = RtlUnicodeToUTF8N(
            Next, (ULONG)Capacity - (Next - Startup->Strings), &Written, Params->Environment, (ULONG)EnvSize);
        if (!NT_SUCCESS(Status))
            goto Failure;
        Next += Written;
    }
    Status =
        RtlUnicodeToUTF8N(Next, (ULONG)Capacity - (Next - Startup->Strings), &Written, Image->Buffer, Image->Length);
    if (!NT_SUCCESS(Status))
        goto Failure;
    Next[Written] = '\0';
    Startup->StringSize = (ULONG)(Next - Startup->Strings) + Written + 1;

    Capacity = (3ULL + Startup->ArgCount + Startup->EnvCount) * sizeof(ULONG_PTR) + sizeof(ELF_STACK_DATA) +
               Startup->StringSize + 15;
    if (Capacity > (ULONG_PTR)&Capacity - (ULONG_PTR)NtCurrentTeb()->DeallocationStack)
    {
        Status = STATUS_STACK_OVERFLOW;
        goto Failure;
    }
    Startup->StackSize = (SIZE_T)Capacity;
    return STATUS_SUCCESS;

Failure:
    RtlFreeHeap(LdrpHeap, 0, Startup->Strings);
    return Status;
}

static ULONG
LdrpElfHwCap(PCHAR Platform)
{
    RtlCopyMemory(Platform, ElfPlatform, sizeof(ElfPlatform));
#if defined(_M_IX86) || defined(_M_AMD64)
    {
        int Registers[4];
#ifdef _M_IX86
        ULONG Family;
        if (!SharedUserData->ProcessorFeatures[PF_RDTSC_INSTRUCTION_AVAILABLE])
            return 0;
#endif
        __cpuid(Registers, 1);
#ifdef _M_IX86
        Family = (Registers[0] >> 8) & 15;
        Platform[1] = '0' + min(Family, 6);
#endif
        return Registers[3];
    }
#elif defined(_M_ARM64)
    {
        ULONG Features = 0;
        if (SharedUserData->ProcessorFeatures[PF_ARM_NEON_INSTRUCTIONS_AVAILABLE])
            Features |= (1 << 0) | (1 << 1); /* FP, ASIMD */
        if (SharedUserData->ProcessorFeatures[PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE])
            Features |= (1 << 3) | (1 << 4) | (1 << 5) | (1 << 6); /* AES, PMULL, SHA1, SHA2 */
        if (SharedUserData->ProcessorFeatures[PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE])
            Features |= 1 << 7;
        if (SharedUserData->ProcessorFeatures[PF_ARM_V81_ATOMIC_INSTRUCTIONS_AVAILABLE])
            Features |= 1 << 8;
        return Features;
    }
#else
    return 0;
#endif
}

#ifdef _M_IA64
static NTSTATUS
LdrpPrepareElfBackingStore(VOID)
{
    PTEB Teb = NtCurrentTeb();
    PUCHAR Base = Teb->DeallocationBStore;
    SIZE_T Span = (PUCHAR)Teb->NtTib.StackBase - Base;
    PUCHAR Limit = Base + (Span - PAGE_SIZE) / 2;
    PVOID Address = Teb->BStoreLimit;
    volatile UCHAR *Page;
    SIZE_T Size;
    NTSTATUS Status;

    /* The RSE can spill during trap entry, before a page fault can be
     * dispatched. Populate the register stack up to the separator. */
    if ((PUCHAR)Address >= Limit)
        return STATUS_SUCCESS;
    Size = Limit - (PUCHAR)Address;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Address, 0, &Size, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

    for (Page = Address; Page < Limit; Page += PAGE_SIZE)
        *Page = 0;
    Teb->BStoreLimit = Limit;
    return STATUS_SUCCESS;
}
#endif

#ifdef _WIN64
typedef Elf64_Dyn ELF_DYN;
typedef Elf64_Rel ELF_REL;
typedef Elf64_Rela ELF_RELA;
#define ELF_R_TYPE(Info) ((ULONG)(Info))
#else
typedef Elf32_Dyn ELF_DYN;
typedef Elf32_Rel ELF_REL;
typedef Elf32_Rela ELF_RELA;
#define ELF_R_TYPE ELF32_R_TYPE
#endif

#if defined(_M_IX86) || defined(_M_AMD64)
#define ELF_RELATIVE 8 /* R_386_RELATIVE, R_X86_64_RELATIVE */
#elif defined(_M_ARM64)
#define ELF_RELATIVE 1027 /* R_AARCH64_RELATIVE */
#elif defined(_M_IA64)
#define ELF_RELATIVE 0x6f /* R_IA64_REL64LSB */
#elif defined(_M_ARM)
#define ELF_RELATIVE 23 /* R_ARM_RELATIVE */
#endif

typedef struct _ELF_RELOC_TABLE
{
    ULONG_PTR Address;
    SIZE_T Size;
    SIZE_T EntrySize;
} ELF_RELOC_TABLE;

static BOOLEAN
LdrpElfRange(PELF_IMAGE_INFORMATION Elf, ULONGLONG Address, ULONGLONG Length)
{
    return Length <= Elf->ImageSize && Address - Elf->ImageBase <= Elf->ImageSize - Length;
}

static NTSTATUS
LdrpElfFixup(
    PELF_IMAGE_INFORMATION Elf,
    ULONG_PTR Bias,
    ULONG_PTR Offset,
    const ULONG_PTR *Addend,
    PMEMORY_BASIC_INFORMATION Region)
{
    PUCHAR Target = (PUCHAR)(Bias + Offset);
    ULONG_PTR Value;
    SIZE_T Part, Done = 0;
    NTSTATUS Status;

    if (!LdrpElfRange(Elf, Offset, sizeof(Value)))
        return STATUS_INVALID_IMAGE_FORMAT;

    if (Addend)
        Value = *Addend;
    else
        RtlCopyMemory(&Value, Target, sizeof(Value));
    Value += Bias;

    /* An unaligned word can straddle two differently protected image pages. */
    do
    {
        PVOID Page = Target + Done;
        SIZE_T Size = PAGE_SIZE;
        ULONG OldProtect, Ignored;
        BOOLEAN Writable;

        if ((ULONG_PTR)Page - (ULONG_PTR)Region->BaseAddress >= Region->RegionSize)
        {
            Status =
                NtQueryVirtualMemory(NtCurrentProcess(), Page, MemoryBasicInformation, Region, sizeof(*Region), NULL);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        if (Region->Protect == PAGE_NOACCESS)
            return STATUS_INVALID_IMAGE_FORMAT;
        Writable = !!(Region->Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY |
                                        PAGE_EXECUTE_WRITECOPY));
        Part = min(sizeof(Value) - Done, PAGE_SIZE - ((ULONG_PTR)Page & (PAGE_SIZE - 1)));
        Page = ALIGN_DOWN_POINTER_BY(Page, PAGE_SIZE);
        if (!Writable)
        {
            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Page, &Size, PAGE_READWRITE, &OldProtect);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        RtlCopyMemory(Target + Done, (PUCHAR)&Value + Done, Part);
        if (!Writable)
        {
            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Page, &Size, OldProtect, &Ignored);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        if (Region->Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))
            NtFlushInstructionCache(NtCurrentProcess(), Target + Done, Part);
        Done += Part;
    } while (Done < sizeof(Value));
    return STATUS_SUCCESS;
}

static NTSTATUS
LdrpRelocateElf(PELF_IMAGE_INFORMATION Elf, ULONG_PTR Bias)
{
    ELF_RELOC_TABLE Rel = {0, 0, sizeof(ELF_REL)};
    ELF_RELOC_TABLE Rela = {0, 0, sizeof(ELF_RELA)};
    ELF_RELOC_TABLE Relr = {0, 0, sizeof(ULONG_PTR)};
    MEMORY_BASIC_INFORMATION Region = {0};
    const ELF_DYN *Dynamic;
    SIZE_T i, Count;
    ULONG_PTR Offset = 0;
    NTSTATUS Status;

    if (!LdrpElfRange(Elf, Elf->DynamicAddress, Elf->DynamicSize))
        return STATUS_INVALID_IMAGE_FORMAT;
    Dynamic = (const ELF_DYN *)(Bias + (ULONG_PTR)Elf->DynamicAddress);
    Count = (SIZE_T)Elf->DynamicSize / sizeof(*Dynamic);
    for (i = 0; i < Count && Dynamic[i].d_tag != DT_NULL; ++i)
    {
        ULONG_PTR Value = Dynamic[i].d_un.d_val;
        switch (Dynamic[i].d_tag)
        {
            case DT_REL: Rel.Address = Value; break;
            case DT_RELSZ: Rel.Size = Value; break;
            case DT_RELENT: Rel.EntrySize = Value; break;
            case DT_RELA: Rela.Address = Value; break;
            case DT_RELASZ: Rela.Size = Value; break;
            case DT_RELAENT: Rela.EntrySize = Value; break;
            case DT_RELR: Relr.Address = Value; break;
            case DT_RELRSZ: Relr.Size = Value; break;
            case DT_RELRENT: Relr.EntrySize = Value; break;
        }
    }
    if (i == Count ||
        (Rel.Size && (Rel.EntrySize != sizeof(ELF_REL) || Rel.Size % sizeof(ELF_REL) ||
                      !LdrpElfRange(Elf, Rel.Address, Rel.Size))) ||
        (Rela.Size && (Rela.EntrySize != sizeof(ELF_RELA) || Rela.Size % sizeof(ELF_RELA) ||
                       !LdrpElfRange(Elf, Rela.Address, Rela.Size))) ||
        (Relr.Size && (Relr.EntrySize != sizeof(ULONG_PTR) || Relr.Size % sizeof(ULONG_PTR) ||
                       !LdrpElfRange(Elf, Relr.Address, Relr.Size))))
        return STATUS_INVALID_IMAGE_FORMAT;

    for (i = 0; i < Rela.Size / sizeof(ELF_RELA); ++i)
    {
        const ELF_RELA *Entry = (const ELF_RELA *)(Bias + Rela.Address) + i;
        ULONG_PTR Addend = Entry->r_addend;
        if (ELF_R_TYPE(Entry->r_info) == ELF_RELATIVE)
        {
            Status = LdrpElfFixup(Elf, Bias, Entry->r_offset, &Addend, &Region);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }
    if (!Bias)
        return STATUS_SUCCESS;

    for (i = 0; i < Rel.Size / sizeof(ELF_REL); ++i)
    {
        const ELF_REL *Entry = (const ELF_REL *)(Bias + Rel.Address) + i;
        if (ELF_R_TYPE(Entry->r_info) == ELF_RELATIVE)
        {
            Status = LdrpElfFixup(Elf, Bias, Entry->r_offset, NULL, &Region);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }

    /* Even entries relocate one word and establish the bitmap cursor. */
    for (i = 0; i < Relr.Size / sizeof(ULONG_PTR); ++i)
    {
        ULONG_PTR Entry = ((PULONG_PTR)(Bias + Relr.Address))[i];
        if (!(Entry & 1))
        {
            Status = LdrpElfFixup(Elf, Bias, Entry, NULL, &Region);
            if (!NT_SUCCESS(Status))
                return Status;
            Offset = Entry + sizeof(ULONG_PTR);
        }
        else
        {
            ULONG Bit;
            if (!i)
                return STATUS_INVALID_IMAGE_FORMAT;
            for (Bit = 1; Bit < sizeof(Entry) * 8; ++Bit, Offset += sizeof(ULONG_PTR))
            {
                if (Entry & ((ULONG_PTR)1 << Bit))
                {
                    Status = LdrpElfFixup(Elf, Bias, Offset, NULL, &Region);
                    if (!NT_SUCCESS(Status))
                        return Status;
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LdrpInitializeStaticElf(PELF_IMAGE_INFORMATION Elf, ULONG_PTR Bias, PULONG_PTR Tls)
{
    NTSTATUS Status;

    if (Elf->DynamicSize)
    {
        Status = LdrpRelocateElf(Elf, Bias);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (Elf->RelroSize)
    {
        ULONG_PTR Address = Bias + (ULONG_PTR)Elf->RelroAddress;
        ULONG_PTR End = ALIGN_DOWN_BY(Address + (SIZE_T)Elf->RelroSize, PAGE_SIZE);

        if (!LdrpElfRange(Elf, Elf->RelroAddress, Elf->RelroSize))
            return STATUS_INVALID_IMAGE_FORMAT;

        /* A trailing partial page may contain writable data. Each section
         * segment has its own memory area and must be protected separately. */
        for (Address = ALIGN_DOWN_BY(Address, PAGE_SIZE); Address < End; Address += PAGE_SIZE)
        {
            PVOID Page = (PVOID)Address;
            SIZE_T Size = PAGE_SIZE;
            ULONG OldProtect;

            Status = NtProtectVirtualMemory(NtCurrentProcess(), &Page, &Size, PAGE_READONLY, &OldProtect);
            if (!NT_SUCCESS(Status))
                return Status;
        }
    }

    if (Elf->TlsMemorySize)
    {
        SIZE_T Alignment = max((SIZE_T)Elf->TlsAlignment, 1);
        PVOID Allocation;

        if (Elf->TlsMemorySize > MAXULONG_PTR - (Alignment - 1) ||
            (Elf->TlsFileSize && !LdrpElfRange(Elf, Elf->TlsAddress, Elf->TlsFileSize)))
            return STATUS_INVALID_IMAGE_FORMAT;
        Allocation = RtlAllocateHeap(LdrpHeap, HEAP_ZERO_MEMORY, (SIZE_T)Elf->TlsMemorySize + Alignment - 1);
        if (!Allocation)
            return STATUS_NO_MEMORY;

        /* Preserve the template's alignment residue. Native startup code
         * owns the thread pointer and can obtain this block from auxv. */
        *Tls = (ULONG_PTR)Allocation + (((ULONG_PTR)Elf->TlsAddress - (ULONG_PTR)Allocation) & (Alignment - 1));
        if (Elf->TlsFileSize)
            RtlCopyMemory((PVOID)*Tls, (PVOID)(Bias + (ULONG_PTR)Elf->TlsAddress), (SIZE_T)Elf->TlsFileSize);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
LdrpMakeElfStackExecutable(VOID)
{
    PTEB Teb = NtCurrentTeb();
#ifdef _M_IA64
    PUCHAR Limit = (PUCHAR)Teb->BStoreLimit + 2 * PAGE_SIZE;
#else
    PUCHAR Limit = (PUCHAR)Teb->DeallocationStack + PAGE_SIZE;
#endif
    PVOID Base = Limit;
    SIZE_T Size;
    ULONG OldProtect;
    NTSTATUS Status;

    /* Normal guard faults grow the stack with PAGE_READWRITE. Commit the
     * usable range now so later frames retain the requested protection. */
    if (Limit + PAGE_SIZE < (PUCHAR)Teb->NtTib.StackLimit)
    {
        Size = (PUCHAR)Teb->NtTib.StackLimit - Limit;
        Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_COMMIT, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
        Size = PAGE_SIZE;
        Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READWRITE | PAGE_GUARD, &OldProtect);
        if (!NT_SUCCESS(Status))
            return Status;
        Teb->NtTib.StackLimit = Limit + PAGE_SIZE;
    }

    Base = Teb->NtTib.StackLimit;
    Size = (PUCHAR)Teb->NtTib.StackBase - (PUCHAR)Base;
    return NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_EXECUTE_READWRITE, &OldProtect);
}

static NTSTATUS
LdrpSetElfContext(PCONTEXT Context, ULONG_PTR Stack, ULONG_PTR Entry)
{
#if defined(_M_AMD64)
    Context->Rip = Entry;
    Context->Rsp = Stack;
    Context->Rax = Context->Rbx = Context->Rcx = Context->Rdx = 0;
    Context->Rsi = Context->Rdi = Context->Rbp = 0;
    Context->R8 = Context->R9 = Context->R10 = Context->R11 = 0;
    Context->R12 = Context->R13 = Context->R14 = Context->R15 = 0;
    Context->EFlags &= ~EFLAGS_DF;
#elif defined(_M_IX86)
    Context->Eip = Entry;
    Context->Esp = Stack;
    Context->Eax = Context->Ebx = Context->Ecx = Context->Edx = 0;
    Context->Esi = Context->Edi = Context->Ebp = 0;
    Context->EFlags &= ~EFLAGS_DF;
#elif defined(_M_ARM64)
    Context->Pc = Entry;
    Context->Sp = Stack;
    Context->X0 = Context->Fp = Context->Lr = 0;
#elif defined(_M_IA64)
    Context->StIIP = Entry;
    Context->StIPSR &= ~(3ULL << 41); /* Start at the first slot of the bundle. */
    Context->IntSp = Stack - 16;
    Context->IntV0 = Context->BrRp = 0;
    /* ELF e_entry is a code address. Startup code computes its own GP. */
    Context->IntGp = Context->RsPFS = Context->RsRNAT = 0;
    Context->StIFS = 1ULL << 63;
    Context->RsBSP = Context->RsBSPSTORE = (ULONG_PTR)NtCurrentTeb()->DeallocationBStore;
    Context->IntNats = 0;
#elif defined(_M_ARM)
    Context->Pc = Entry & ~1u;
    Context->Cpsr = (Context->Cpsr & ~0x20u) | ((Entry & 1) << 5);
    Context->Sp = Stack;
    Context->R0 = Context->Lr = 0;
#else
    return STATUS_INVALID_IMAGE_FORMAT;
#endif
    return STATUS_SUCCESS;
}

NTSTATUS
LdrpInitializeElf(PELF_IMAGE_INFORMATION Elf, PLDRP_ELF_STARTUP Startup, PULONG_PTR Stack, PCONTEXT Context)
{
    ULONG_PTR Bias = (ULONG_PTR)NtCurrentPeb()->ImageBaseAddress - (ULONG_PTR)Elf->ImageBase;
    ULONG_PTR Entry = Bias + (ULONG_PTR)Elf->EntryPoint;
    ULONG_PTR Start = Entry, Interpreter = 0, Tls = 0;
    PULONG_PTR Vector = Stack;
    ELF_STACK_DATA *Data = (ELF_STACK_DATA *)(Stack + 3 + Startup->ArgCount + Startup->EnvCount);
    PCHAR String = (PCHAR)(Data + 1);
    PVOID Headers;
    BOOLEAN Linux = FALSE;
    ULONG i, Size, Uid, Gid;
    NTSTATUS Status;

    RtlCopyMemory(String, Startup->Strings, Startup->StringSize);
    RtlFreeHeap(LdrpHeap, 0, Startup->Strings);
    *Vector++ = Startup->ArgCount;
    for (i = 0; i < Startup->ArgCount; ++i)
    {
        *Vector++ = (ULONG_PTR)String;
        String += strlen(String) + 1;
    }
    *Vector++ = 0;
    for (i = 0; i < Startup->EnvCount; ++i)
    {
        *Vector++ = (ULONG_PTR)String;
        String += strlen(String) + 1;
    }
    *Vector = 0;

    if (Elf->PhAddress != ELF_ADDRESS_UNMAPPED)
    {
        Headers = (PVOID)(Bias + (ULONG_PTR)Elf->PhAddress);
    }
    else
    {
        /* A header table outside PT_LOAD must live for the entire process. */
        Size = Elf->PhEntSize * Elf->PhNum;
        Headers = RtlAllocateHeap(LdrpHeap, 0, Size);
        if (!Headers)
            return STATUS_NO_MEMORY;
        Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessElfProgramHeaders, Headers, Size, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }

#if defined(_M_AMD64) || defined(_M_IX86) || defined(_M_ARM64) || defined(_M_IA64)
    Linux = LdrpLinuxImage(Elf, Headers);
#endif
    if (Elf->InterpSize)
    {
        Status = LdrpMapElfInterpreter(Elf, &Linux, &Interpreter, &Start);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    else if (!Linux)
    {
        /* Static Linux libc performs its own relocation, RELRO and TLS setup. */
        Status = LdrpInitializeStaticElf(Elf, Bias, &Tls);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Status = LdrpElfCredentials(Linux ? L"Linux" : L"ELF", &Uid, &Gid);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LdrpElfRandom(Data->Random, sizeof(Data->Random));
    if (!NT_SUCCESS(Status))
        return Status;

#ifdef _M_IA64
    Status = LdrpPrepareElfBackingStore();
    if (!NT_SUCCESS(Status))
        return Status;
#endif

#if defined(_M_AMD64) || defined(_M_IX86) || defined(_M_ARM64) || defined(_M_IA64)
    if (Linux)
    {
        Status = LdrpInitializeLinux(Uid, Gid, &Stack[1], &String);
        if (!NT_SUCCESS(Status))
            return Status;
#ifdef _M_ARM64
        RtlZeroMemory(Context->X, sizeof(Context->X));
        Context->ContextFlags |= CONTEXT_X18;
#elif defined(_M_IA64)
        Context->IntTeb = 0;
#endif
    }
#endif

    if (Elf->StackFlags & PF_X)
    {
        Status = LdrpMakeElfStackExecutable();
        if (!NT_SUCCESS(Status))
            return Status;
    }

    {
        const ELF_AUXV Aux[] = {
            {AT_PHDR, (ULONG_PTR)Headers},
            {AT_PHENT, Elf->PhEntSize},
            {AT_PHNUM, Elf->PhNum},
            {AT_PAGESZ, PAGE_SIZE},
            {AT_BASE, Interpreter},
            {AT_FLAGS, 0},
            {AT_ENTRY, Entry},
            {AT_UID, Uid},
            {AT_EUID, Uid},
            {AT_GID, Gid},
            {AT_EGID, Gid},
            {AT_PLATFORM, (ULONG_PTR)Data->Platform},
            {AT_HWCAP, LdrpElfHwCap(Data->Platform)},
            {AT_CLKTCK, 100},
            {AT_SECURE, 0},
            {AT_RANDOM, (ULONG_PTR)Data->Random},
            {AT_EXECFN, (ULONG_PTR)String},
            {Tls ? AT_REACTOS_TLS : AT_NULL, Tls},
            {AT_NULL, 0}};
        C_ASSERT(sizeof(Aux) == sizeof(Data->Aux));
        RtlCopyMemory(Data->Aux, Aux, sizeof(Aux));
    }
    return LdrpSetElfContext(Context, (ULONG_PTR)Stack, Start);
}
