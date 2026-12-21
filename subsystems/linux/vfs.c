/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux process, system and device namespaces
 */

#define _NTSYSTEM_
#include <stdio.h>
#include <wchar.h>
#include "lx.h"
#include <ndk/cmfuncs.h>
#include <winreg.h>
#include "fileabi.h"
#include "file.h"
#include "tmpfs.h"
#include "input.h"
#include "drm.h"

static const struct
{
    PCWSTR Path;
    UCHAR Type;
} Nodes[] = {
    {L"/proc", 4}, {L"/proc/self", 10}, {L"/proc/self/fd", 4}, {L"/proc/self/cwd", 10},
    {L"/proc/self/task", 4}, {L"/proc/self/exe", 10}, {L"/proc/self/maps", 8}, {L"/proc/self/cmdline", 8},
    {L"/proc/self/environ", 8}, {L"/proc/self/status", 8}, {L"/proc/self/stat", 8},
    {L"/proc/self/comm", 8}, {L"/proc/self/mounts", 8}, {L"/proc/self/mountinfo", 8}, {L"/proc/cpuinfo", 8},
    {L"/proc/meminfo", 8}, {L"/proc/uptime", 8}, {L"/proc/version", 8}, {L"/proc/stat", 8},
    {L"/proc/filesystems", 8}, {L"/proc/sys", 4}, {L"/proc/sys/kernel", 4},
    {L"/proc/sys/fs", 4}, {L"/proc/sys/fs/inotify", 4}, {L"/proc/sys/fs/inotify/max_user_watches", 8},
    {L"/proc/sys/kernel/pid_max", 8}, {L"/sys", 4}, {L"/sys/devices", 4},
    {L"/sys/devices/system", 4}, {L"/sys/devices/system/cpu", 4},
    {L"/sys/devices/system/cpu/possible", 8}, {L"/sys/devices/system/cpu/online", 8},
    {L"/sys/class", 4}, {L"/sys/class/input", 4}, {L"/sys/class/drm", 4},
    {L"/sys/bus", 4}, {L"/sys/dev", 4}, {L"/sys/dev/char", 4},
    {L"/sys/devices/ntinput", 4}, {L"/dev/input", 4},
    {L"/run/user", 4}, {L"/run", 4}, {L"/run/udev", 4}, {L"/run/udev/data", 4},
    {L"/dev/ntsurface", 2},
    {L"/dev", 4}, {L"/dev/null", 2}, {L"/dev/zero", 2}, {L"/dev/full", 2},
    {L"/dev/random", 2}, {L"/dev/urandom", 2}, {L"/dev/tty", 2}, {L"/dev/ptmx", 2},
    {L"/dev/pts", 4}, {L"/dev/shm", 4}, {L"/dev/fd", 10}, {L"/dev/stdin", 10},
    {L"/dev/stdout", 10}, {L"/dev/stderr", 10}
};

static WCHAR AppsRoot[MAX_PATH];
static BOOLEAN GenerateResolver;

VOID
LxInitializeApps(PCWSTR Root)
{
    UNICODE_STRING Key = RTL_CONSTANT_STRING(L"LX_APPS_ROOT"), Value;
    WCHAR Buffer[MAX_PATH];
    PWSTR Path;
    ULONG Length;

    if (wcslen(Root) + RTL_NUMBER_OF(L"\\etc\\resolv.conf") <= RTL_NUMBER_OF(Buffer))
    {
        wcscpy(Buffer, Root);
        wcscat(Buffer, L"\\etc\\resolv.conf");
        GenerateResolver = !RtlDoesFileExists_U(Buffer);
    }
    RtlInitEmptyUnicodeString(&Value, Buffer, sizeof(Buffer) - sizeof(WCHAR));
    if (!NT_SUCCESS(RtlQueryEnvironmentVariable_U(NULL, &Key, &Value)))
        return;
    Length = Value.Length / sizeof(WCHAR);
    Buffer[Length] = 0;
    Path = Buffer;
    if (Length >= 6 && !wcsncmp(Buffer, L"/mnt/", 5) && (!Buffer[6] || Buffer[6] == L'/'))
    {
        Path += 4;
        Path[0] = Path[1];
        Path[1] = L':';
    }
    if (RtlDowncaseUnicodeChar(Path[0]) < L'a' || RtlDowncaseUnicodeChar(Path[0]) > L'z' ||
        Path[1] != L':' || (Path[2] && Path[2] != L'/' && Path[2] != L'\\'))
        return;
    wcscpy(AppsRoot, Path);
    for (Path = AppsRoot; *Path; ++Path)
        if (*Path == L'/')
            *Path = L'\\';
    while (Path[-1] == L'\\')
        *--Path = 0;
}

/* Only supply application files. Never redirect device, home or temporary paths. */
PCWSTR
LxApplicationRoot(PCWSTR Path)
{
    WCHAR Name[MAX_PATH + 4];
    PWSTR Cursor;
    if (!*AppsRoot || (wcsncmp(Path, L"/opt/", 5) && wcscmp(Path, L"/opt") &&
                       wcsncmp(Path, L"/usr/", 5) && wcsncmp(Path, L"/etc/", 5)))
        return NULL;
    if (wcslen(AppsRoot) + wcslen(Path) >= MAX_PATH)
        return NULL;
    wcscpy(Name, AppsRoot);
    Cursor = Name + wcslen(Name);
    while (*Path)
    {
        *Cursor++ = *Path == L'/' ? L'\\' : *Path;
        ++Path;
    }
    *Cursor = 0;
    return RtlDoesFileExists_U(Name) ? AppsRoot : NULL;
}

static PULONG_PTR Arguments, Environment;
CHAR LxName[16];

VOID
LxVirtualArgs(PULONG_PTR Args)
{
    PCSTR Name = (PCSTR)*Args, Last = strrchr(Name, '/');
    Arguments = Environment = Args;
    while (*Environment)
        ++Environment;
    ++Environment;
    strncpy(LxName, Last ? Last + 1 : Name, sizeof(LxName) - 1);
}

ULONG
LxVirtualFs(PCWSTR Path)
{
    if (!Path)
        return 0;
    if (!wcsncmp(Path, L"/proc", 5) && (!Path[5] || Path[5] == '/'))
        return 0x9fa0;
    if (!wcsncmp(Path, L"/sys", 4) && (!Path[4] || Path[4] == '/'))
        return 0x62656572;
    if (LxTmpMount(Path) || !wcscmp(Path, L"/run") || (!wcsncmp(Path, L"/run/udev", 9) && (!Path[9] || Path[9] == '/')))
        return 0x01021994;
    if (!wcsncmp(Path, L"/dev", 4) && (!Path[4] || Path[4] == '/'))
        return 0x01021994;
    return 0;
}

static BOOLEAN
ProcessDirectory(PCWSTR Path)
{
    return !wcsncmp(Path, L"/proc/", 6) && Path[6] && !Path[6 + wcsspn(Path + 6, L"0123456789")] &&
           _wtoi(Path + 6) == LxGetPid();
}

LX_TYPE
LxVirtualType(PCWSTR Path)
{
    ULONG i;
    LX_TYPE Type;
    if (GenerateResolver && !wcscmp(Path, L"/etc/resolv.conf"))
        return LxVirtualFile;
    if (!LxVirtualFs(Path))
        return LxRegular;
    if (!wcsncmp(Path, L"/proc/self/task/", 16) && Path[16] &&
        !Path[16 + wcsspn(Path + 16, L"0123456789")])
    {
        ULONG Tid;
        for (i = 0; (Tid = LxTaskId(i)); ++i)
            if (Tid == _wtoi(Path + 16))
                return LxDirectory;
    }
    if (LxVtNumber(Path) >= 0)
        return LxTerminal;
    if (!wcscmp(Path, L"/dev/ntsurface"))
        return LxSurface;
    if (!wcscmp(Path, L"/dev/full"))
        return LxFull;
    if (!wcscmp(Path, L"/dev/ptmx"))
        return LxPtyMaster;
    if (!wcsncmp(Path, L"/dev/pts/", 9) && Path[9] &&
        wcsspn(Path + 9, L"0123456789") == wcslen(Path + 9) && LxPtyExists(_wtoi(Path + 9)))
        return LxPtySlave;
    if (!wcscmp(Path, L"/dev/fd") || !wcscmp(Path, L"/proc/self") || ProcessDirectory(Path))
        return LxDirectory;
    if (!wcscmp(Path, L"/dev/shm"))
        return LxRegular;
    for (i = 0; i < RTL_NUMBER_OF(Nodes); ++i)
        if (!wcscmp(Path, Nodes[i].Path))
            return Nodes[i].Type == 4 ? LxDirectory : LxVirtualFile;
    Type = LxInputType(Path);
    return Type == LxRegular ? LxDrmType(Path) : Type;
}

NTSTATUS
LxVirtualEntry(LX_FILE *File, PWSTR Name, PULONG Type)
{
    PCWSTR Path = ProcessDirectory(File->Path) ? L"/proc/self" : File->Path, Child;
    ULONG Length = wcslen(Path), i, Index = File->Position;
    BOOLEAN Fds = !wcscmp(Path, L"/proc/self/fd") || !wcscmp(Path, L"/dev/fd");

    *Type = 4;
    if (Index < 2)
    {
        wcscpy(Name, Index ? L".." : L".");
        return STATUS_SUCCESS;
    }
    Index -= 2;
    if (!wcscmp(Path, L"/proc") && !Index--)
    {
        _snwprintf(Name, 16, L"%lu", LxGetPid());
        return STATUS_SUCCESS;
    }
    if (!wcscmp(Path, L"/proc/self/task"))
    {
        ULONG Tid = LxTaskId(Index);
        if (!Tid)
            return STATUS_NO_MORE_FILES;
        _snwprintf(Name, 16, L"%lu", Tid);
        return STATUS_SUCCESS;
    }
    if (!wcscmp(Path, L"/dev"))
    {
        if (Index <= LX_VT_COUNT)
        {
            *Type = 2;
            _snwprintf(Name, 16, L"tty%lu", Index);
            return STATUS_SUCCESS;
        }
        Index -= LX_VT_COUNT + 1;
    }
    if (Fds || !wcscmp(Path, L"/dev/pts"))
    {
        ULONG Limit = Fds ? LxDescriptorCount() : LX_PTY_COUNT;
        for (i = 0; i < Limit; ++i)
        {
            LX_FILE *Entry = Fds ? LxLookup(i) : NULL;
            if (Fds ? !Entry : !LxPtyExists(i))
                continue;
            LxRelease(Entry);
            if (!Index--)
            {
                *Type = Fds ? 10 : 2;
                _snwprintf(Name, 16, L"%lu", i);
                return STATUS_SUCCESS;
            }
        }
    }
    for (i = 0; i < RTL_NUMBER_OF(Nodes); ++i)
    {
        Child = Nodes[i].Path;
        if (wcsncmp(Child, Path, Length) || Child[Length] != '/' || wcschr(Child + Length + 1, '/'))
            continue;
        if (!Index--)
        {
            *Type = Nodes[i].Type;
            wcscpy(Name, Child + Length + 1);
            return STATUS_SUCCESS;
        }
    }
    if (NT_SUCCESS(LxDrmEntry(Path, &Index, Name, Type)))
        return STATUS_SUCCESS;
    return LxInputEntry(Path, Index, Name, Type);
}

typedef struct
{
    PCHAR Data;
    ULONG Used, Capacity;
} LX_TEXT;

static BOOLEAN
Append(LX_TEXT *Text, PCSTR String, ULONG Size)
{
    if (Size > Text->Capacity - Text->Used)
    {
        ULONG Capacity = max(Text->Capacity * 2, Text->Used + Size);
        PCHAR New = RtlAllocateHeap(RtlGetProcessHeap(), 0, Capacity);
        if (!New)
            return FALSE;
        if (Text->Data)
        {
            RtlCopyMemory(New, Text->Data, Text->Used);
            RtlFreeHeap(RtlGetProcessHeap(), 0, Text->Data);
        }
        Text->Data = New;
        Text->Capacity = Capacity;
    }
    RtlCopyMemory(Text->Data + Text->Used, String, Size);
    Text->Used += Size;
    return TRUE;
}

LONG
LxSysInfo(PVOID Buffer)
{
    struct
    {
        LONG_PTR Uptime;
        ULONG_PTR Loads[3], Total, Free, Shared, Buffers, TotalSwap, FreeSwap;
        USHORT Processes, Pad;
        ULONG_PTR TotalHigh, FreeHigh;
        ULONG Unit;
#ifndef _WIN64
        UCHAR Reserved[8];
#endif
    } Info = {0};
    SYSTEM_BASIC_INFORMATION Basic;
    SYSTEM_PERFORMANCE_INFORMATION Perf;
    SYSTEM_PAGEFILE_INFORMATION Swap;
    PSYSTEM_PROCESS_INFORMATION Process;
    PUCHAR List;
    ULONG Size = 65536, Required, Count = 0;
    NTSTATUS Status;

    if (!NT_SUCCESS(NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL)) ||
        !NT_SUCCESS(NtQuerySystemInformation(SystemPerformanceInformation, &Perf, sizeof(Perf), NULL)))
        return -5;
    Info.Uptime = LxMonotonicTime() / 10000000;
    Info.Unit = Basic.PageSize;
    Info.Total = Basic.NumberOfPhysicalPages;
    Info.Free = Perf.AvailablePages;
    if (NT_SUCCESS(NtQuerySystemInformation(SystemPageFileInformation, &Swap, sizeof(Swap), NULL)))
    {
        Info.TotalSwap = Swap.TotalSize;
        Info.FreeSwap = Swap.TotalSize - Swap.TotalInUse;
    }
    for (;;)
    {
        List = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (!List)
            return -12;
        Status = NtQuerySystemInformation(SystemProcessInformation, List, Size, &Required);
        if (NT_SUCCESS(Status))
            break;
        RtlFreeHeap(RtlGetProcessHeap(), 0, List);
        if (Status != STATUS_INFO_LENGTH_MISMATCH || Required > MAXULONG - 65536 || Required < Size)
            return LxError(Status);
        Size = Required + 65536;
    }
    Process = (PSYSTEM_PROCESS_INFORMATION)List;
    for (;;)
    {
        Count += Process->NumberOfThreads;
        if (!Process->NextEntryOffset)
            break;
        Process = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)Process + Process->NextEntryOffset);
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, List);
    Info.Processes = min(Count, MAXUSHORT);
    return LxCopyOut(Buffer, &Info, sizeof(Info));
}

static LONG
CpuTimes(LX_TEXT *Text, ULONG Count, ULONG Switches)
{
    PSYSTEM_PROCESSOR_PERFORMANCE_INFORMATION Cpu;
    ULONG Size = Count * sizeof(*Cpu), i;
    ULONGLONG User = 0, Kernel = 0, Idle = 0;
    CHAR Line[160];
    LONG Result = 0;
    NTSTATUS Status;

    Cpu = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Cpu)
        return -12;
    Status = NtQuerySystemInformation(SystemProcessorPerformanceInformation, Cpu, Size, NULL);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Cpu);
        return LxError(Status);
    }
    for (i = 0; i < Count; ++i)
    {
        User += Cpu[i].UserTime.QuadPart;
        Kernel += max(0LL, Cpu[i].KernelTime.QuadPart - Cpu[i].IdleTime.QuadPart);
        Idle += Cpu[i].IdleTime.QuadPart;
    }
    _snprintf(Line, sizeof(Line), "cpu  %I64u 0 %I64u %I64u\n", User / 100000, Kernel / 100000, Idle / 100000);
    if (!Append(Text, Line, strlen(Line)))
        Result = -12;
    for (i = 0; !Result && i < Count; ++i)
    {
        _snprintf(Line, sizeof(Line), "cpu%lu %I64u 0 %I64u %I64u\n", i, Cpu[i].UserTime.QuadPart / 100000,
                  max(0LL, Cpu[i].KernelTime.QuadPart - Cpu[i].IdleTime.QuadPart) / 100000,
                  Cpu[i].IdleTime.QuadPart / 100000);
        if (!Append(Text, Line, strlen(Line)))
            Result = -12;
    }
    RtlFreeHeap(RtlGetProcessHeap(), 0, Cpu);
    _snprintf(Line, sizeof(Line), "ctxt %lu\n", Switches);
    return !Result && Append(Text, Line, strlen(Line)) ? 0 : -12;
}

static VOID
ReadServers(HANDLE Key, PCWSTR ValueName, PULONG Addresses, PULONG Count)
{
    ULONG Buffer[256], Length;
    PKEY_VALUE_PARTIAL_INFORMATION Value = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    UNICODE_STRING Name;
    PCWSTR End, Term, Cursor;

    RtlInitUnicodeString(&Name, ValueName);
    if (!NT_SUCCESS(NtQueryValueKey(Key, &Name, KeyValuePartialInformation, Buffer,
                                    sizeof(Buffer) - sizeof(WCHAR), &Length)) ||
        (Value->Type != REG_SZ && Value->Type != REG_MULTI_SZ))
        return;
    Cursor = (PCWSTR)Value->Data;
    End = Cursor + Value->DataLength / sizeof(WCHAR);
    *(PWSTR)End = 0;
    while (Cursor < End && *Count < 3)
    {
        ULONG Address, i;
        while (Cursor < End && (!*Cursor || wcschr(L" ,;\t", *Cursor)))
            ++Cursor;
        if (Cursor == End)
            break;
        if (NT_SUCCESS(RtlIpv4StringToAddressW(Cursor, TRUE, &Term, (struct in_addr *)&Address)) &&
            Address && (!*Term || wcschr(L" ,;\t", *Term)))
        {
            for (i = 0; i < *Count && Addresses[i] != Address; ++i)
                ;
            if (i == *Count)
                Addresses[(*Count)++] = Address;
        }
        while (Cursor < End && *Cursor && !wcschr(L" ,;\t", *Cursor))
            ++Cursor;
    }
}

static LONG
Resolver(LX_TEXT *Text)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\Tcpip\\Parameters");
    OBJECT_ATTRIBUTES Attributes;
    ULONG Servers[3], Gateways[3], Count = 0, Fallback = 0, Index, Length;
    ULONG Buffer[160];
    PKEY_BASIC_INFORMATION Item = (PKEY_BASIC_INFORMATION)Buffer;
    HANDLE Parameters, Interfaces, Adapter;
    CHAR Line[32] = "nameserver ";

    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(NtOpenKey(&Parameters, KEY_READ, &Attributes)))
        return -2;
    ReadServers(Parameters, L"NameServer", Servers, &Count);
    if (!Count)
        ReadServers(Parameters, L"DhcpNameServer", Servers, &Count);
    RtlInitUnicodeString(&Name, L"Interfaces");
    Attributes.RootDirectory = Parameters;
    if (!Count && NT_SUCCESS(NtOpenKey(&Interfaces, KEY_ENUMERATE_SUB_KEYS, &Attributes)))
    {
        Attributes.RootDirectory = Interfaces;
        for (Index = 0; Count < 3 &&
             NT_SUCCESS(NtEnumerateKey(Interfaces, Index, KeyBasicInformation, Item, sizeof(Buffer), &Length)); ++Index)
        {
            ULONG Before = Count;
            Name.Buffer = Item->Name;
            Name.Length = Name.MaximumLength = Item->NameLength;
            if (!NT_SUCCESS(NtOpenKey(&Adapter, KEY_QUERY_VALUE, &Attributes)))
                continue;
            ReadServers(Adapter, L"NameServer", Servers, &Count);
            if (Before == Count)
                ReadServers(Adapter, L"DhcpNameServer", Servers, &Count);
            ReadServers(Adapter, L"DefaultGateway", Gateways, &Fallback);
            ReadServers(Adapter, L"DhcpDefaultGateway", Gateways, &Fallback);
            NtClose(Adapter);
        }
        NtClose(Interfaces);
    }
    NtClose(Parameters);
    for (Index = 0; Index < (Count ? Count : Fallback); ++Index)
    {
        PULONG Address = Count ? Servers + Index : Gateways + Index;
        PCHAR End = RtlIpv4AddressToStringA((struct in_addr *)Address, Line + 11);
        *End++ = '\n';
        if (!Append(Text, Line, End - Line))
            return -12;
    }
    return 0;
}

static LONG
Generate(PCWSTR Path, LX_TEXT *Text)
{
    ULONG Cpus = NtCurrentPeb()->NumberOfProcessors, Pid = LxGetPid(), i;
    CHAR Line[LX_DRM_MODES * 16];
    SYSTEM_BASIC_INFORMATION Basic;
    SYSTEM_PERFORMANCE_INFORMATION Perf;
    VM_COUNTERS Vm = {0};
    ULONGLONG Ticks = LxMonotonicTime() / 100000;
    ULONG_PTR Base = 0;
    MEMORY_BASIC_INFORMATION Info;
    PULONG_PTR Vector;

    if (!wcscmp(Path, L"/etc/resolv.conf"))
        return Resolver(Text);
    if (!wcscmp(Path, L"/proc/self/maps"))
    {
        while (NT_SUCCESS(NtQueryVirtualMemory(NtCurrentProcess(), (PVOID)Base, MemoryBasicInformation,
                                               &Info, sizeof(Info), NULL)))
        {
            ULONG_PTR End = (ULONG_PTR)Info.BaseAddress + Info.RegionSize;
            ULONG P = Info.Protect & 255;
            if (End <= Base)
                break;
            if (Info.State == MEM_COMMIT)
            {
                _snprintf(Line, sizeof(Line), "%p-%p %c%c%c%c %08Ix 00:00 0\n", (PVOID)Base, (PVOID)End,
                          P & 0xee ? 'r' : '-', P & 0xcc ? 'w' : '-', P & 0xf0 ? 'x' : '-',
                          Info.Type == MEM_MAPPED && !(P & 0x88) ? 's' : 'p', Base - (ULONG_PTR)Info.AllocationBase);
                if (!Append(Text, Line, strlen(Line)))
                    return -12;
            }
            Base = End;
        }
        return 0;
    }
    if (!wcscmp(Path, L"/proc/self/cmdline") || !wcscmp(Path, L"/proc/self/environ"))
    {
        Vector = !wcscmp(Path, L"/proc/self/cmdline") ? Arguments : Environment;
        for (; *Vector; ++Vector)
            if (!Append(Text, (PCSTR)*Vector, strlen((PCSTR)*Vector) + 1))
                return -12;
        return 0;
    }
    if (!wcscmp(Path, L"/proc/cpuinfo"))
    {
        for (i = 0; i < Cpus; ++i)
        {
            _snprintf(Line, sizeof(Line), "processor\t: %lu\nmodel name\t: %s\n\n", i,
                      LX_NR("i386", "x86_64", "aarch64", "ia64"));
            if (!Append(Text, Line, strlen(Line)))
                return -12;
        }
        return 0;
    }
    if (!wcsncmp(Path, L"/sys/devices/ntdrm/", 19) || !wcscmp(Path, L"/run/udev/data/c226:0"))
    {
        LONG Size = LxDrmText(Path, Line, sizeof(Line));
        return Size < 0 ? Size : Append(Text, Line, Size) ? 0 : -12;
    }
    if (!wcsncmp(Path, L"/sys/devices/ntinput/", 21) || !wcsncmp(Path, L"/run/udev/", 10))
    {
        LONG Size = LxInputText(Path, Line, sizeof(Line));
        return Size < 0 ? Size : Append(Text, Line, Size) ? 0 : -12;
    }
    if (!wcsncmp(Path, L"/sys/", 5))
        _snprintf(Line, sizeof(Line), Cpus > 1 ? "0-%lu\n" : "0\n", Cpus - 1);
    else if (!wcscmp(Path, L"/proc/uptime"))
    {
        ULONGLONG Idle;
        if (!NT_SUCCESS(NtQuerySystemInformation(SystemPerformanceInformation, &Perf, sizeof(Perf), NULL)))
            return -5;
        Idle = Perf.IdleProcessTime.QuadPart / 100000;
        _snprintf(Line, sizeof(Line), "%I64u.%02I64u %I64u.%02I64u\n", Ticks / 100, Ticks % 100,
                  Idle / 100, Idle % 100);
    }
    else if (!wcscmp(Path, L"/proc/self/comm"))
        _snprintf(Line, sizeof(Line), "%s\n", LxName);
    else if (!wcscmp(Path, L"/proc/self/status"))
    {
        NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters, &Vm, sizeof(Vm), NULL);
        _snprintf(Line, sizeof(Line), "Name:\t%s\nState:\tR (running)\nTgid:\t%lu\nPid:\t%lu\nPPid:\t%lu\n"
                  "Uid:\t%lu\t%lu\t%lu\t%lu\nGid:\t%lu\t%lu\t%lu\t%lu\nVmSize:\t%Iu kB\nVmRSS:\t%Iu kB\n",
                  LxName, Pid, Pid, LxParent(), LxUserId, LxUserId, LxUserId, LxUserId,
                  LxGroupId, LxGroupId, LxGroupId, LxGroupId, Vm.VirtualSize / 1024, Vm.WorkingSetSize / 1024);
    }
    else if (!wcscmp(Path, L"/proc/self/stat"))
    {
        KERNEL_USER_TIMES Times;
        SYSTEM_TIMEOFDAY_INFORMATION Clock;
        if (!NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessTimes, &Times, sizeof(Times), NULL)) ||
            !NT_SUCCESS(NtQueryInformationProcess(NtCurrentProcess(), ProcessVmCounters, &Vm, sizeof(Vm), NULL)) ||
            !NT_SUCCESS(NtQuerySystemInformation(SystemTimeOfDayInformation, &Clock, sizeof(Clock), NULL)))
            return -5;
        _snprintf(Line, sizeof(Line), "%lu (%s) R %lu %lu %lu 0 -1 0 %lu 0 0 0 %I64u %I64u 0 0 20 0 %lu 0 "
                  "%I64u %Iu %Iu\n", Pid, LxName, LxParent(), LxGroup(), LxSession(), Vm.PageFaultCount,
                  Times.UserTime.QuadPart / 100000, Times.KernelTime.QuadPart / 100000, LxThreadCount(),
                  (Times.CreateTime.QuadPart - Clock.BootTime.QuadPart) / 100000,
                  Vm.VirtualSize, Vm.WorkingSetSize / PAGE_SIZE);
    }
    else if (!wcscmp(Path, L"/proc/meminfo") || !wcscmp(Path, L"/proc/stat"))
    {
        if (!NT_SUCCESS(NtQuerySystemInformation(SystemBasicInformation, &Basic, sizeof(Basic), NULL)) ||
            !NT_SUCCESS(NtQuerySystemInformation(SystemPerformanceInformation, &Perf, sizeof(Perf), NULL)))
            return -5;
        if (!wcscmp(Path, L"/proc/stat"))
            return CpuTimes(Text, Cpus, Perf.ContextSwitches);
        else
            _snprintf(Line, sizeof(Line), "MemTotal: %I64u kB\nMemFree: %I64u kB\nMemAvailable: %I64u kB\n",
                      (ULONGLONG)Basic.NumberOfPhysicalPages * (PAGE_SIZE / 1024),
                      (ULONGLONG)Perf.AvailablePages * (PAGE_SIZE / 1024),
                      (ULONGLONG)Perf.AvailablePages * (PAGE_SIZE / 1024));
    }
    else if (!wcscmp(Path, L"/proc/self/mountinfo"))
        strcpy(Line, "5 5 0:0 / / rw - rootfs rootfs rw\n"
                     "1 5 0:1 / /sys ro - sysfs sysfs ro\n"
                     "2 5 0:2 / /proc ro - proc proc ro\n"
                     "3 5 0:3 / /run rw - tmpfs tmpfs rw\n"
                     "6 5 0:6 / /tmp rw - tmpfs tmpfs rw\n"
                     "7 3 0:7 / /run/user rw - tmpfs tmpfs rw\n"
                     "8 4 0:8 / /dev/shm rw - tmpfs tmpfs rw\n"
                     "4 5 0:4 / /dev rw - devtmpfs devtmpfs rw\n");
    else if (!wcscmp(Path, L"/proc/self/mounts"))
        strcpy(Line, "rootfs / rootfs rw 0 0\nproc /proc proc ro 0 0\nsysfs /sys sysfs ro 0 0\n"
                     "tmpfs /tmp tmpfs rw 0 0\ntmpfs /run/user tmpfs rw 0 0\ntmpfs /dev/shm tmpfs rw 0 0\n"
                     "tmpfs /run tmpfs rw 0 0\ndev /dev devtmpfs rw 0 0\n");
    else if (!wcscmp(Path, L"/proc/filesystems"))
        strcpy(Line, "nodev\tproc\nnodev\tsysfs\nnodev\ttmpfs\nnodev\tdevtmpfs\n");
    else if (!wcscmp(Path, L"/proc/version"))
        strcpy(Line, "Linux version 6.1.0 (ReactOS)\n");
    else if (!wcscmp(Path, L"/proc/sys/fs/inotify/max_user_watches"))
        _snprintf(Line, sizeof(Line), "%lu\n", (ULONG)RTL_NUMBER_OF(LxSessionFiles->Watch));
    else if (!wcscmp(Path, L"/proc/sys/kernel/pid_max"))
        strcpy(Line, "4194304\n");
    else
        return -2;
    return Append(Text, Line, strlen(Line)) ? 0 : -12;
}

LONG
LxVirtualRead(LX_FILE *File, PVOID Buffer, ULONG Count, PLARGE_INTEGER Offset)
{
    LX_TEXT Text = {0};
    ULONGLONG Position = Offset ? Offset->QuadPart : File->Position;
    LONG Result = Generate(File->Path, &Text);

    if (!Result && Position < Text.Used)
    {
        Result = min(Count, Text.Used - Position);
        RtlCopyMemory(Buffer, Text.Data + Position, Result);
        if (!Offset)
            File->Position += Result;
    }
    if (Text.Data)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Text.Data);
    return Result;
}
