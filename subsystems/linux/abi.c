/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux system calls on native NT
 */

#include <stdio.h>
#include "lx.h"
#include <ndk/kefuncs.h>
#include <reactos/unix.h>
#include <pseh/pseh2.h>
#include <winioctl.h>
#include <reactos/drivers/ksecdd/ksecioctl.h>

#ifdef _M_ARM64
static VOID
LxEntry(PCONTEXT Context);
#else
extern VOID __cdecl
LxEntry(VOID);
#endif

static ULONG UserId, GroupId;
static PULONG ClearTid;
#ifdef _M_AMD64
static PVOID FsBase;
#elif defined(_M_IX86)
static ELF_TLS_DESCRIPTOR Tls[ELF_TLS_COUNT];
#endif

LONG_PTR
LxError(NTSTATUS Status)
{
    if (NT_SUCCESS(Status))
        return 0;
    switch (Status)
    {
        case STATUS_PRIVILEGE_NOT_HELD:
            return -1;
        case STATUS_OBJECT_NAME_NOT_FOUND:
        case STATUS_OBJECT_PATH_NOT_FOUND:
        case STATUS_NO_SUCH_FILE:
            return -2;
        case STATUS_ACCESS_DENIED:
            return -13;
        case STATUS_INVALID_HANDLE:
            return -9;
        case STATUS_NO_MEMORY:
        case STATUS_COMMITMENT_LIMIT:
        case STATUS_INSUFFICIENT_RESOURCES:
        case STATUS_CONFLICTING_ADDRESSES:
            return -12;
        case STATUS_ACCESS_VIOLATION:
        case STATUS_IN_PAGE_ERROR:
            return -14;
        case STATUS_OBJECT_NAME_COLLISION:
            return -17;
        case STATUS_NO_SUCH_DEVICE:
        case STATUS_INVALID_DEVICE_REQUEST:
            return -19;
        case STATUS_NOT_A_DIRECTORY:
            return -20;
        case STATUS_FILE_IS_A_DIRECTORY:
            return -21;
        case STATUS_INVALID_PARAMETER:
        case STATUS_OBJECT_NAME_INVALID:
        case STATUS_OBJECT_PATH_SYNTAX_BAD:
            return -22;
        case STATUS_TOO_MANY_OPENED_FILES:
            return -24;
        case STATUS_DISK_FULL:
            return -28;
        case STATUS_MEDIA_WRITE_PROTECTED:
            return -30;
        case STATUS_NAME_TOO_LONG:
            return -36;
        case STATUS_NOT_IMPLEMENTED:
            return -38;
        case STATUS_INTEGER_OVERFLOW:
            return -75;
        case STATUS_NOT_SUPPORTED:
            return -95;
        default:
            return -5;
    }
}

NTSTATUS
LxInitializeThread(PULONG ChildClearTid)
{
    PVOID Entry = LxEntry;
    NTSTATUS Status;
#ifdef _M_IX86
    ULONG i;
#endif

    ClearTid = ChildClearTid;
    Status = NtSetInformationThread(NtCurrentThread(), ThreadElfDispatcher, &Entry, sizeof(Entry));
    if (!NT_SUCCESS(Status))
        return Status;
#ifdef _M_AMD64
    if (FsBase)
        Status = NtSetInformationThread(NtCurrentThread(), ThreadElfTls, &FsBase, sizeof(FsBase));
#elif defined(_M_IX86)
    for (i = 0; i < ELF_TLS_COUNT; ++i)
    {
        if (!(Tls[i].Flags & 1))
            continue;
        Status = NtSetInformationThread(NtCurrentThread(), ThreadElfTls, &Tls[i], sizeof(Tls[i]));
        if (!NT_SUCCESS(Status))
            return Status;
    }
#endif
    return Status;
}

/* Linux code may allocate a frame without probing each intervening page.
 * Leave the lowest page reserved for NT stack overflow handling. */
static NTSTATUS
LxCommitStack(VOID)
{
    PTEB Teb = NtCurrentTeb();
#ifdef _M_IA64
    /* The backing store grows up to the uncommitted separator. */
    PVOID Base = (PUCHAR)Teb->BStoreLimit + 2 * PAGE_SIZE;
#else
    PVOID Base = (PUCHAR)Teb->DeallocationStack + PAGE_SIZE;
#endif
    SIZE_T Size;
    ULONG OldProtect;
    NTSTATUS Status;

    if ((PUCHAR)Base + PAGE_SIZE >= (PUCHAR)Teb->NtTib.StackLimit)
        return STATUS_SUCCESS;

    Size = (PUCHAR)Teb->NtTib.StackLimit - (PUCHAR)Base;
    Status = NtAllocateVirtualMemory(NtCurrentProcess(), &Base, 0, &Size, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

    Size = PAGE_SIZE;
    Status = NtProtectVirtualMemory(NtCurrentProcess(), &Base, &Size, PAGE_READWRITE | PAGE_GUARD, &OldProtect);
    if (NT_SUCCESS(Status))
        Teb->NtTib.StackLimit = (PUCHAR)Base + PAGE_SIZE;
    return Status;
}

NTSTATUS NTAPI
LxInitialize(ULONG Uid, ULONG Gid, PULONG_PTR Argv0, PCHAR *ExecName)
{
    NTSTATUS Status;

    Status = LxCommitStack();
    if (!NT_SUCCESS(Status))
        return Status;

    UserId = Uid;
    GroupId = Gid;
    Status = LxInitializeFiles();
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LxInitializePaths(Argv0, ExecName);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = LxInitializeProcess();
    if (!NT_SUCCESS(Status))
        return Status;
    return LxInitializeThread(NULL);
}

#ifdef _M_AMD64
static LONG_PTR
ArchControl(ULONG Code, PVOID Address)
{
    NTSTATUS Status;

    switch (Code)
    {
        case 0x1002: /* ARCH_SET_FS */
            Status = NtSetInformationThread(NtCurrentThread(), ThreadElfTls, &Address, sizeof(Address));
            if (NT_SUCCESS(Status))
                FsBase = Address;
            return LxError(Status);
        case 0x1003: /* ARCH_GET_FS */
            return LxCopyOut(Address, &FsBase, sizeof(FsBase));
        default:
            return -22;
    }
}
#elif defined(_M_IX86)
static LONG_PTR
ThreadArea(ELF_TLS_DESCRIPTOR *Buffer, BOOLEAN Set)
{
    ELF_TLS_DESCRIPTOR Desc;
    ULONG Index;
    NTSTATUS Status;

    if (LxCopyIn(&Desc, Buffer, sizeof(Desc)))
        return -14;
    Index = Desc.Index - ELF_TLS_FIRST;
    if (Set && Desc.Index == MAXULONG)
    {
        for (Index = 0; Index < ELF_TLS_COUNT; ++Index)
            if (!(Tls[Index].Flags & 1))
                break;
        if (Index == ELF_TLS_COUNT)
            return -3;
        Desc.Index = ELF_TLS_FIRST + Index;
        if (LxCopyOut(Buffer, &Desc.Index, sizeof(Desc.Index)))
            return -14;
    }
    if (Index >= ELF_TLS_COUNT)
        return -22;
    if (!Set)
    {
        Desc = Tls[Index];
        Desc.Index = Index + ELF_TLS_FIRST;
        if (!(Desc.Flags & 1))
            Desc.Flags = 0x28;
        return LxCopyOut(Buffer, &Desc, sizeof(Desc));
    }
    Status = NtSetInformationThread(NtCurrentThread(), ThreadElfTls, &Desc, sizeof(Desc));
    if (NT_SUCCESS(Status))
        Tls[Index] = Desc;
    return LxError(Status);
}
#endif

static LONG_PTR
RandomBytes(PVOID Buffer, SIZE_T Count, ULONG Flags)
{
    UNICODE_STRING Device = RTL_CONSTANT_STRING(L"\\Device\\KsecDD");
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File;
    NTSTATUS Status;

    if ((Flags & ~7UL) || (Flags & 6) == 6)
        return -22;
    if (!Count)
        return 0;
    Count = min(Count, MAXLONG);
    if (!LxAccessible(Buffer, Count, TRUE))
        return -14;
    InitializeObjectAttributes(&Attributes, &Device, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(
        &File, SYNCHRONIZE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    Status = NtDeviceIoControlFile(
        File, NULL, NULL, NULL, &Io, IOCTL_KSEC_RANDOM_FILL_BUFFER, NULL, 0, Buffer, (ULONG)Count);
    NtClose(File);
    return NT_SUCCESS(Status) ? (LONG_PTR)Io.Information : LxError(Status);
}

static LONG_PTR
Uname(PCHAR Buffer)
{
    CHAR Data[65 * 6];
    RTL_OSVERSIONINFOW Version = {sizeof(Version)};
    NTSTATUS Status = RtlGetVersion(&Version);
    if (!NT_SUCCESS(Status))
        return LxError(Status);

    RtlZeroMemory(Data, 65 * 6);
    strcpy(Data, "Linux");
    strcpy(Data + 65, "localhost");
    _snprintf(
        Data + 130, 65, "%lu.%lu.%lu-ReactOS", Version.dwMajorVersion, Version.dwMinorVersion, Version.dwBuildNumber);
    strcpy(Data + 195, "ReactOS");
#ifdef _M_AMD64
    strcpy(Data + 260, "x86_64");
#elif defined(_M_ARM64)
    strcpy(Data + 260, "aarch64");
#elif defined(_M_IA64)
    strcpy(Data + 260, "ia64");
#else
    strcpy(Data + 260, "i686");
#endif
    strcpy(Data + 325, "(none)");
    return LxCopyOut(Buffer, Data, sizeof(Data));
}

static LONG_PTR
GetIds(ULONG Id, PVOID Real, PVOID Effective, PVOID Saved, BOOLEAN Legacy)
{
    SIZE_T Size = Legacy ? sizeof(USHORT) : sizeof(ULONG);

    if (Legacy && Id > MAXUSHORT)
        Id = RTL_UNIX_UNMAPPED_ID;
    if (LxCopyOut(Real, &Id, Size) || LxCopyOut(Effective, &Id, Size) || LxCopyOut(Saved, &Id, Size))
        return -14;
    return 0;
}

static LONG_PTR
GetGroups(LONG Capacity, PVOID List, BOOLEAN Legacy)
{
    HANDLE Token;
    PTOKEN_GROUPS Groups;
    ULONG Size, Id, Count = 0, i, j;
    PULONG Ids;
    NTSTATUS Status;
    LONG_PTR Result;

    if (Capacity < 0)
        return -22;
    Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, &Token);
    if (!NT_SUCCESS(Status))
        return LxError(Status);

    Status = NtQueryInformationToken(Token, TokenGroups, NULL, 0, &Size);
    if (Status != STATUS_BUFFER_TOO_SMALL)
    {
        NtClose(Token);
        return LxError(Status);
    }
    Groups = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (Groups)
        Status = NtQueryInformationToken(Token, TokenGroups, Groups, Size, &Size);
    else
        Status = STATUS_NO_MEMORY;
    NtClose(Token);
    if (!Groups)
        return -12;

    /* Compact the enabled SIDs in place. Several SIDs can map to one GID. */
    Ids = (PULONG)Groups->Groups;
    if (NT_SUCCESS(Status))
    {
        for (i = 0; i < Groups->GroupCount; ++i)
        {
            if (!(Groups->Groups[i].Attributes & SE_GROUP_ENABLED))
                continue;
            Status = RtlQueryUnixId(L"Linux", Groups->Groups[i].Sid, TRUE, &Id);
            if (!NT_SUCCESS(Status))
                break;
            for (j = 0; j < Count && Ids[j] != Id; ++j)
            {
            }
            if (j == Count)
                Ids[Count++] = Id;
        }
    }

    if (!NT_SUCCESS(Status))
        Result = LxError(Status);
    else if (!Capacity)
        Result = Count;
    else if ((ULONG)Capacity < Count)
        Result = -22;
    else
    {
        if (Legacy)
        {
            for (i = 0; i < Count; ++i)
                ((PUSHORT)Ids)[i] = Ids[i] <= MAXUSHORT ? Ids[i] : RTL_UNIX_UNMAPPED_ID;
        }
        Size = Count * (Legacy ? sizeof(USHORT) : sizeof(ULONG));
        Result = LxCopyOut(List, Ids, Size);
        if (!Result)
            Result = Count;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Groups);
    return Result;
}

static LONG_PTR
GetAffinity(ULONG_PTR Pid, SIZE_T Size, PULONG_PTR Mask)
{
    PROCESS_BASIC_INFORMATION Basic;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    if (Pid && Pid != LxGetPid())
        return -3;
    if (Size < sizeof(*Mask) || Size % sizeof(*Mask))
        return -22;
    if (LxCopyOut(Mask, &Basic.AffinityMask, sizeof(*Mask)))
        return -14;
    return sizeof(*Mask);
}

static LONG_PTR
SystemCall(PULONG_PTR Frame)
{
    ULONG Number = (ULONG)Frame[0];
    ULONG_PTR A = Frame[1], B = Frame[2], C = Frame[3];
    ULONG_PTR D = Frame[4], E = Frame[5], F = Frame[6];
    NTSTATUS Status;
    LONG_PTR Result;
    switch (Number)
    {
        case LX_NR(1, 60, 93, 1025): /* exit */
        case LX_NR(252, 231, 94, 1236): /* exit_group */
            if (ClearTid)
            {
                ULONG Zero = 0;
                if (!LxCopyOut(ClearTid, &Zero, sizeof(Zero)))
                    LxFutex(ClearTid, 1, 1, 0, NULL, 0, FALSE);
            }
            if (Number == LX_NR(1, 60, 93, 1025))
                Status = NtTerminateThread(NtCurrentThread(), A & 255);
            else
                Status = NtTerminateProcess(NtCurrentProcess(), A & 255);
            return LxError(Status);
        case LX_NR(240, 202, 98, 1230):
            return LxFutex((PULONG)A, (ULONG)B, (ULONG)C, D, (PULONG)E, (ULONG)F, sizeof(A) == 8);
        case LX_NR(20, 39, 172, 1041):
            return LxGetPid();
        case LX_NR(242, 204, 123, 1232): /* sched_getaffinity */
            return GetAffinity(A, B, (PULONG_PTR)C);
        case LX_NR(258, 218, 96, 1233): /* set_tid_address */
            ClearTid = (PULONG)A;
            /* fall through */
        case LX_NR(224, 186, 178, 1105):
            return LxGetPid();
        case LX_NR(199, 102, 174, 1046):
        case LX_NR(201, 107, 175, 1047):
            return UserId;
        case LX_NR(200, 104, 176, 1062):
        case LX_NR(202, 108, 177, 1063):
            return GroupId;
        case LX_NR(205, 115, 158, 1077):
            return GetGroups((LONG)A, (PVOID)B, FALSE);
        case LX_NR(209, 118, 148, 1073):
            return GetIds(UserId, (PVOID)A, (PVOID)B, (PVOID)C, FALSE);
        case LX_NR(211, 120, 150, 1075):
            return GetIds(GroupId, (PVOID)A, (PVOID)B, (PVOID)C, FALSE);
        case LX_NR(158, 24, 124, 1164):
            Status = NtYieldExecution();
            return Status == STATUS_NO_YIELD_PERFORMED ? 0 : LxError(Status);
        case LX_NR(122, 63, 160, 1130):
            return Uname((PCHAR)A);
        case LX_NR(355, 318, 278, 1339):
            return RandomBytes((PVOID)A, B, (ULONG)C);
        case LX_NR(192, 9, 222, 1151):
            return LxMap((PVOID)A, B, (ULONG)C, (ULONG)D, (LONG)E, sizeof(F) == 8 ? F : (ULONGLONG)F << 12);
        case LX_NR(45, 12, 214, 1060):
            return LxBreak(A);
        case LX_NR(91, 11, 215, 1152):
            return LxUnmap((PVOID)A, B);
        case LX_NR(125, 10, 226, 1155):
            return LxProtect((PVOID)A, B, (ULONG)C);
#ifdef _M_AMD64
        case 158:
            return ArchControl((ULONG)A, (PVOID)B);
#elif defined(_M_IA64)
        case 1172: /* mmap2 */
            if (F > (MAXULONG_PTR >> PAGE_SHIFT))
                return -75;
            return LxMap((PVOID)A, B, (ULONG)C, (ULONG)D, (LONG)E, F << PAGE_SHIFT);
        case 1058: /* pipe returns the second descriptor in r9. */
        {
            PCONTEXT Context = (PCONTEXT)Frame[8];
            LONG Pair[2];
            Result = LxFileSystemCall(1317, (ULONG_PTR)Pair, 0, 0, 0, 0, 0);
            if (Result)
                return Result;
            Context->IntT2 = Pair[1];
            Context->IntNats &= ~(1ULL << 9);
            return Pair[0];
        }
#elif defined(_M_IX86)
        case 24:
        case 49:
            return UserId > MAXUSHORT ? RTL_UNIX_UNMAPPED_ID : UserId;
        case 47:
        case 50:
            return GroupId > MAXUSHORT ? RTL_UNIX_UNMAPPED_ID : GroupId;
        case 80:
            return GetGroups(A, (PVOID)B, TRUE);
        case 165:
            return GetIds(UserId, (PVOID)A, (PVOID)B, (PVOID)C, TRUE);
        case 171:
            return GetIds(GroupId, (PVOID)A, (PVOID)B, (PVOID)C, TRUE);
        case 243:
        case 244:
            return ThreadArea((ELF_TLS_DESCRIPTOR *)A, Number == 243);
        case 90:
        {
            ULONG Args[6];
            if (LxCopyIn(Args, (PVOID)A, sizeof(Args)))
                return -14;
            return LxMap((PVOID)Args[0], Args[1], Args[2], Args[3], Args[4], Args[5]);
        }
        case 422:
            return LxFutex((PULONG)A, B, C, D, (PULONG)E, F, TRUE);
        case 403:
        case 406:
            return LxClock(A, (PVOID)B, TRUE, Number == 406);
        case 407:
            return LxSleep(A, B, (PVOID)C, (PVOID)D, TRUE);
#endif
#if defined(_M_IX86) || defined(_M_AMD64)
        case LX_X86_NR(13, 201):
            return LxTime((LONG_PTR *)A);
#endif
        case LX_NR(78, 96, 169, 1087):
            return LxGetTime((PVOID)A, (PVOID)B);
        case LX_NR(265, 228, 113, 1254):
        case LX_NR(266, 229, 114, 1255):
            return LxClock((ULONG)A, (PVOID)B, sizeof(A) == 8, Number == LX_NR(266, 229, 114, 1255));
        case LX_NR(162, 35, 101, 1168):
            return LxSleep(1, 0, (PVOID)A, (PVOID)B, sizeof(A) == 8);
        case LX_NR(267, 230, 115, 1256):
            return LxSleep((ULONG)A, (ULONG)B, (PVOID)C, (PVOID)D, sizeof(A) == 8);
        default:
            Result = LxProcessSystemCall(Number, A, B, C, D, E, F, Frame);
            if (Result != -38)
                return Result;
            return LxFileSystemCall(Number, A, B, C, D, E, F);
    }
}

LONG_PTR __cdecl
LxDispatch(PULONG_PTR Args)
{
    LONG_PTR Result;

    _SEH2_TRY
    {
        Result = SystemCall(Args);
    }
    _SEH2_EXCEPT(
        _SEH2_GetExceptionCode() == STATUS_ACCESS_VIOLATION || _SEH2_GetExceptionCode() == STATUS_IN_PAGE_ERROR
            ? EXCEPTION_EXECUTE_HANDLER
            : EXCEPTION_CONTINUE_SEARCH)
    {
        Result = -14;
    }
    _SEH2_END;
    Args[0] = LxTakeChildStack();
    return Result;
}

#ifdef _M_ARM64
static VOID
LxEntry(PCONTEXT Context)
{
    ULONG_PTR Args[] = {Context->X8, Context->X0, Context->X1, Context->X2,
                        Context->X3, Context->X4, Context->X5, Context->X18};
    NTSTATUS Status;

    Context->X0 = LxDispatch(Args);
    if (Args[0])
        Context->Sp = Args[0];
    Status = NtContinue(Context, FALSE);
    NtTerminateProcess(NtCurrentProcess(), Status);
}
#elif defined(_M_IA64)
static VOID
LxIa64MoveFrame(PCONTEXT Context, ULONG_PTR Base)
{
    ULONG Count = Context->StIFS & 0x7f;
    PULONG_PTR End = LxIa64Register(Context->RsBSP, Count);
    ULONG_PTR Nat = 0;
    ULONG i;

    /* clone2 resumes at the next instruction with the caller's live frame.
     * The new backing store can have a different RNAT alignment. */
    for (i = 0; i < Count; ++i)
    {
        PULONG_PTR Source = LxIa64Register(Context->RsBSP, i);
        PULONG_PTR Target = LxIa64Register(Base, i);
        PULONG_PTR Rnat = (PULONG_PTR)((ULONG_PTR)Source | 0x1f8);
        ULONG_PTR Bits = Rnat < End ? *Rnat : Context->RsRNAT;
        ULONG Slot = ((ULONG_PTR)Target >> 3) & 63;

        *Target = *Source;
        if (Bits & (1ULL << (((ULONG_PTR)Source >> 3) & 63)))
            Nat |= 1ULL << Slot;
        if (Slot == 62)
        {
            Target[1] = Nat;
            Nat = 0;
        }
    }
    Context->RsRNAT = Nat;
    Context->RsBSP = Context->RsBSPSTORE = Base;
}

VOID
LxIa64Dispatch(PCONTEXT Context)
{
    ULONG_PTR Args[9] = {Context->IntT6};
    ULONG Locals = (Context->StIFS >> 7) & 0x7f;
    ULONG Outputs = (Context->StIFS & 0x7f) - Locals;
    ULONG i;
    LONG_PTR Result;
    NTSTATUS Status;

    /* break.i shares the caller's frame. Skip its locals and RNAT words. */
    for (i = 0; i < min(Outputs, 6); i++)
        Args[i + 1] = *LxIa64Register(Context->RsBSP, Locals + i);
    Args[7] = Context->IntTeb;
    Args[8] = (ULONG_PTR)Context;
    Result = LxDispatch(Args);
    Context->IntT3 = Result < 0 ? -1 : 0;
    Context->IntV0 = Result < 0 ? -Result : Result;
    Context->IntNats &= ~((1ULL << 8) | (1ULL << 10));
    if (Args[0])
    {
        Context->IntSp = Args[0];
        LxIa64MoveFrame(Context, Args[2]);
    }
    Status = NtContinue(Context, FALSE);
    NtTerminateProcess(NtCurrentProcess(), Status);
}
#endif
