/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding runtime and signal frame tests
 */

#include <asm/unistd.h>
#include <linux/mman.h>
#include <linux/fcntl.h>
#include <linux/sched.h>
#include <linux/sysinfo.h>
#ifdef __x86_64__
#include <linux/elf.h>
#endif

typedef __INTPTR_TYPE__ word;
typedef unsigned long long u64;

#ifdef __ia64__
#ifndef __NR_clone3
#define __NR_clone3 1459
#endif
word Call(word Number, word A, word B, word C, word D, word E, word F);
#define AsmNumber_(n) #n
#define AsmNumber(n) AsmNumber_(n)

__asm__(".text\n.global Call\n.proc Call\nCall:\n"
        "alloc r2=ar.pfs,7,0,6,0\n"
        "mov r15=in0\nmov out0=in1\nmov out1=in2\nmov out2=in3\n"
        "mov out3=in4\nmov out4=in5\nmov out5=in6;;\n"
        "break.i " AsmNumber(__BREAK_SYSCALL) ";;\n"
        "cmp.ne p6,p0=r0,r10;;\n(p6) sub r8=r0,r8\n"
        /* A clone3 child has no caller frame on its new register stack. */
        "mov r14=" AsmNumber(__NR_clone3) ";;\n"
        "cmp.eq p6,p0=r14,r15;;\n(p6) cmp.eq p6,p0=r0,r8;;\n"
        "(p6) br.call.sptk.many b0=Worker\n"
        "mov ar.pfs=r2\nbr.ret.sptk.many b0\n.endp Call");
#else
static inline __attribute__((always_inline)) word
Call(word Number, word A, word B, word C, word D, word E, word F)
{
#ifdef __aarch64__
    register word X0 __asm__("x0") = A, X1 __asm__("x1") = B, X2 __asm__("x2") = C;
    register word X3 __asm__("x3") = D, X4 __asm__("x4") = E, X5 __asm__("x5") = F;
    register word X8 __asm__("x8") = Number;
    __asm__ volatile("svc #0" : "+r"(X0)
                     : "r"(X1), "r"(X2), "r"(X3), "r"(X4), "r"(X5), "r"(X8)
                     : "memory", "cc");
    return X0;
#elif defined(__x86_64__)
    register word R10 __asm__("r10") = D;
    register word R8 __asm__("r8") = E;
    register word R9 __asm__("r9") = F;
    __asm__ volatile("syscall" : "+a"(Number)
                     : "D"(A), "S"(B), "d"(C), "r"(R10), "r"(R8), "r"(R9)
                     : "rcx", "r11", "memory", "cc");
#else
    register word Ebp __asm__("ebp") = F;
    __asm__ volatile("int $0x80" : "+a"(Number)
                     : "b"(A), "c"(B), "d"(C), "S"(D), "D"(E), "r"(Ebp)
                     : "memory", "cc");
#endif
    return Number;
}
#endif

#define Sys(Name,A,B,C,D,E,F) Call(__NR_##Name,(word)(A),(word)(B),(word)(C),(word)(D),(word)(E),(word)(F))
#define Text_(x) #x
#define Text(x) Text_(x)
#define Print(S) Sys(write, 1, S, sizeof(S) - 1, 0, 0, 0)
#define Exit(Code) Sys(exit_group, Code, 0, 0, 0, 0, 0)
#define Check(X) do { if (!(X)) { Print("runtime failure at " Text(__LINE__) "\n"); Exit(1); } } while (0)
#define Open(Name, Flags) Sys(openat, -100, Name, Flags, 0700, 0, 0)
#define Close(Fd) Sys(close, Fd, 0, 0, 0, 0, 0)
#define Read(Fd,N) Sys(read, Fd, Buffer, N, 0, 0, 0)
#define Write(Fd,S) Sys(write, Fd, S, sizeof(S)-1, 0, 0, 0)
#define Ioctl(Fd,Cmd,P) Sys(ioctl, Fd, Cmd, P, 0, 0, 0)
#define Fork() Sys(clone, 17, 0, 0, 0, 0, 0)
#define Pid() Sys(getpid, 0, 0, 0, 0, 0, 0)
#ifdef __i386__
#define Map(Fd,N,Flags) Sys(mmap2, 0, N, 3, Flags, Fd, 0)
#else
#define Map(Fd,N,Flags) Sys(mmap, 0, N, 3, Flags, Fd, 0)
#endif

static char Buffer[8192], Alt[262144], Stack[65536] __attribute__((aligned(16)));
#include "input.h"
#include "seat.h"
#include "hosted.h"
#include "inet.h"
#include "surface.h"
#if defined(LX_TEST_DRM) || __has_include(<libdrm/drm.h>)
#include "drm.h"
#endif
static volatile int Received, Started;
#ifdef __ia64__
void
Worker(void)
{
    Started = 1;
    Sys(exit, 0, 0, 0, 0, 0, 0);
}
#endif

#if defined(__aarch64__) || defined(__ia64__)
#define Restore 0
#else
extern void Restore(void);
#ifdef __x86_64__
__asm__(".text\nRestore: mov $15,%eax; syscall");
#else
__asm__(".text\nRestore: mov $173,%eax; int $0x80");
#endif
#endif

static void
Handler(int Signal, int *Info, word *Context)
{
    if (Info[0] != Signal || (word)&Signal < (word)Alt || (word)&Signal >= (word)(Alt + sizeof(Alt)))
        Exit(2);
    if (Signal == 11)
    {
#ifdef __ia64__
        Context[5] = (Context[5] & ~15L) + 16;
#elif defined(__aarch64__)
        Context[55] += 4;
#elif defined(__x86_64__)
        Context[5 + 16] += 2;
#else
        Context[5 + 14] += 2;
#endif
    }
    Received = Signal;
}

static void
Catch(int Signal)
{
    word Action[] = {(word)Handler, 0x0c000004, (word)Restore, 0, 0};
    Check(!Sys(rt_sigaction, Signal, Action, 0, 8, 0, 0));
}

static void
TestWaitId(void)
{
    int Data[32], Code;
    word Child = Fork();

    if (!Child)
        Exit(43);
    Check(Child > 0);
    Check(!Sys(waitid, 1, Child, Data, 0x1000004, 0, 0));
    Check(Data[0] == 17 && Data[2] == 1);
    Check(Data[sizeof(word) == 8 ? 4 : 3] == Child && Data[sizeof(word) == 8 ? 6 : 5] == 43);
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && Code == (43 << 8));
    Check(Sys(waitid, 1, Child, Data, 5, 0, 0) == -10);
    Print("waitid passed\n");
}

static void
Signals(void)
{
    word AltStack[] = {(word)Alt, 0, sizeof(Alt)}, Time[] = {0, 0, 0, 50000}, Sleep[] = {2, 0};
    int Fd[2], Code;
    word Child;
    u64 Mask = 512, Pending;

#ifdef __x86_64__
    word Base, Sentinel = 0x55aa1234;
    Check(!Sys(arch_prctl, 0x1001, &Sentinel, 0, 0, 0, 0));
    Check(!Sys(arch_prctl, 0x1004, &Base, 0, 0, 0, 0) && Base == (word)&Sentinel);
    Check(Sys(arch_prctl, 0x1001, -1, 0, 0, 0, 0) < 0);
#endif
    Check(!Sys(sigaltstack, AltStack, 0, 0, 0, 0, 0));
    Catch(10);
    Catch(11);
    Catch(13);
    Catch(14);
    Check(!Sys(rt_sigprocmask, 0, &Mask, 0, 8, 0, 0));
    Check(!Sys(kill, Pid(), 10, 0, 0, 0, 0) && !Received);
    Check(!Sys(rt_sigpending, &Pending, 8, 0, 0, 0, 0) && (Pending & Mask));
    Check(Sys(rt_sigtimedwait, &Mask, Buffer, Sleep, 8, 0, 0) == 10);
    Check(!Sys(kill, Pid(), 10, 0, 0, 0, 0));
    Check(!Sys(rt_sigprocmask, 1, &Mask, 0, 8, 0, 0) && Received == 10);
#ifdef __ia64__
    __asm__ volatile(";; .align 16\nld8 r14 = [r0];;\n.align 16" ::: "r14", "memory");
#elif defined(__aarch64__)
    __asm__ volatile("mov x9, xzr; ldr w9, [x9]" ::: "x9", "memory");
#else
    __asm__ volatile("xor %%eax,%%eax; .byte 0x8b,0x00" ::: "eax", "cc", "memory");
#endif
    Check(Received == 11);
#ifdef __x86_64__
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Base) : : "memory");
    Check(Base == Sentinel);
#endif
    Check(!Sys(setitimer, 0, Time, 0, 0, 0, 0));
    Check(Sys(nanosleep, Sleep, 0, 0, 0, 0, 0) == -4 && Received == 14);
    Received = 0;
    Check(!Sys(setitimer, 0, Time, 0, 0, 0, 0));
    for (volatile unsigned i = 0; i < 1000000000 && !Received; ++i)
        ;
    Check(Received == 14);
#ifdef __x86_64__
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Base) : : "memory");
    Check(Base == Sentinel);
    Check(!Sys(arch_prctl, 0x1001, 0, 0, 0, 0, 0));
    Print("GS context passed\n");
#endif
#ifdef __NR_alarm
    Check(!Sys(alarm, 2, 0, 0, 0, 0, 0) && Sys(alarm, 0, 0, 0, 0, 0, 0) > 0);
#endif
    Child = Fork();
    if (!Child)
    {
        Sys(nanosleep, Sleep, 0, 0, 0, 0, 0);
        Exit(1);
    }
    Check(Child > 0 && !Sys(kill, Child, 0, 0, 0, 0, 0));
    Check(!Sys(setpgid, Child, Child, 0, 0, 0, 0));
    Check(!Sys(kill, -Child, 19, 0, 0, 0, 0));
    Check(Sys(wait4, Child, &Code, 2, 0, 0, 0) == Child && Code == (19 << 8 | 127));
    Check(!Sys(kill, Child, 18, 0, 0, 0, 0));
    Check(Sys(wait4, Child, &Code, 8, 0, 0, 0) == Child && Code == 0xffff);
    Check(!Sys(kill, Child, 15, 0, 0, 0, 0));
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && Code == 15);
    Check(!Sys(pipe2, Fd, 0, 0, 0, 0, 0));
    Received = 0;
    Check(!Sys(setitimer, 0, Time, 0, 0, 0, 0));
    Check(Read(Fd[0], 1) == -4 && Received == 14);
    Close(Fd[0]);
    Check(Write(Fd[1], "x") == -32 && Received == 13);
    Close(Fd[1]);
    Received = 0;
    Check(!Sys(socketpair, 1, 1, 0, Fd, 0, 0));
    Close(Fd[1]);
    Check(Sys(sendto, Fd[0], "x", 1, 0x4000, 0, 0) == -32 && !Received);
    Check(Write(Fd[0], "x") == -32 && Received == 13);
    Close(Fd[0]);
    Check(!Sys(pipe2, Fd, 0, 0, 0, 0, 0));
    {
        word Action[] = {(word)Handler, 0x1c000004, (word)Restore, 0, 0};
        Check(!Sys(rt_sigaction, 10, Action, 0, 8, 0, 0));
    }
    Child = Fork();
    if (!Child)
    {
        word Short[] = {0, 100000000};
        Close(Fd[0]);
        Sys(nanosleep, Short, 0, 0, 0, 0, 0);
        Check(!Sys(kill, Sys(getppid, 0, 0, 0, 0, 0, 0), 10, 0, 0, 0, 0));
        Sys(nanosleep, Short, 0, 0, 0, 0, 0);
        Check(Write(Fd[1], "r") == 1);
        Exit(0);
    }
    Close(Fd[1]);
    Check(Read(Fd[0], 1) == 1 && Buffer[0] == 'r' && Received == 10);
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && !Code);
    Close(Fd[0]);
    Print("signals passed\n");
}

static void
Terminal(void)
{
    int Master, Slave, Index, Unlock = 0, Group, Ep;
    char Path[32] = "/dev/pts/";
    unsigned short Size[] = {37, 92, 0, 0};
    unsigned Settings[11];
    struct { int Fd; short Events, Result; } Poll;
    struct { unsigned Events; u64 Data; }
#if defined(__i386__) || defined(__x86_64__)
    __attribute__((packed))
#endif
    Event = {1, 123};
    int i = 9;
    word Zero[] = {0, 0};

    word AltStack[] = {(word)Alt, 0, sizeof(Alt)};
#ifdef __x86_64__
    word Base, Sentinel = 0x55aa1234;
    Check(!Sys(arch_prctl, 0x1001, &Sentinel, 0, 0, 0, 0));
    Check(!Sys(arch_prctl, 0x1004, &Base, 0, 0, 0, 0) && Base == (word)&Sentinel);
    Check(Sys(arch_prctl, 0x1001, -1, 0, 0, 0, 0) < 0);
#endif
    Check(!Sys(sigaltstack, AltStack, 0, 0, 0, 0, 0));
    Catch(1);
    Catch(2);
    Catch(28);
    Check(Sys(setsid, 0, 0, 0, 0, 0, 0) == Pid());
    Check(Sys(setpgid, 0, 0, 0, 0, 0, 0) == -1);
    Master = Open("/dev/ptmx", 2);
    Check(Master >= 0 && !Ioctl(Master, 0x80045430, &Index));
    Check(!Ioctl(Master, 0x40045431, &Unlock));
    if (Index >= 100) Path[i++] = '0' + Index / 100;
    if (Index >= 10) Path[i++] = '0' + Index / 10 % 10;
    Path[i] = '0' + Index % 10;
    Slave = Open(Path, 2);
    Check(Slave >= 0 && !Ioctl(Slave, 0x540e, 0));
    Check(!Ioctl(Slave, 0x802c542a, Settings) && Settings[9] && Settings[10]);
    Settings[2] = (Settings[2] & ~0x100f) | 0x1000;
    Settings[10] = 125000;
    Check(!Ioctl(Slave, 0x402c542b, Settings));
    Settings[10] = 0;
    Check(!Ioctl(Master, 0x802c542a, Settings) && Settings[10] == 125000);
    i = Open("/dev/tty", 2);
    Check(i >= 0 && !Ioctl(i, 0x540f, &Group) && Group == Pid());
    Close(i);
    Group = Pid();
    Check(!Ioctl(Slave, 0x5410, &Group));
    Check(!Ioctl(Master, 0x5414, Size) && Received == 28);
    Poll.Fd = Slave;
    Poll.Events = 1;
    Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
    Check(Ep >= 0 && !Sys(epoll_ctl, Ep, 1, Slave, &Event, 0, 0));
    Check(Write(Master, "a") == 1 && !Sys(ppoll, &Poll, 1, Zero, 0, 8, 0));
    Check(Write(Master, "\r") == 1 && Sys(epoll_pwait, Ep, &Event, 1, 100, 0, 8) == 1);
    Check(Read(Slave, 10) == 2 && Buffer[1] == '\n');
    Check(Read(Master, 10) == 3 && Buffer[1] == '\r');
    Check(!Ioctl(Slave, 0x5401, Settings));
    Settings[3] &= ~8U;
    Check(!Ioctl(Slave, 0x5403, Settings));
    Check(Write(Master, "a\177b\025c\004") == 6 && Read(Slave, 8) == 1 && Buffer[0] == 'c');
    Check(Write(Master, "\004") == 1 && Read(Slave, 8) == 0);
    Check(Write(Master, "\003") == 1 && Received == 2);
    Settings[3] = 0;
    ((unsigned char *)Settings)[17 + 5] = 1;
    ((unsigned char *)Settings)[17 + 6] = 0;
    Check(!Ioctl(Slave, 0x5404, Settings));
    Check(Read(Slave, 1) == 0);
    ((unsigned char *)Settings)[17 + 5] = 0;
    ((unsigned char *)Settings)[17 + 6] = 1;
    Check(!Ioctl(Slave, 0x5402, Settings));
    Check(Write(Master, "z") == 1 && Read(Slave, 1) == 1 && Buffer[0] == 'z');
    Close(Ep);
    {
        int Code;
        word Child = Fork();
        if (!Child)
        {
            const char *Args[] = {"runtime", "w", 0};
            Close(Master);
            Check(Sys(dup3, Slave, 1, 0, 0, 0, 0) == 1);
            Sys(execve, "/proc/self/exe", Args, 0, 0, 0, 0);
            Exit(1);
        }
        Close(Slave);
        Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && !Code);
        Check(Read(Master, 16) == 3 && Buffer[0] == 'p' && Buffer[1] == '\r');
        Poll.Fd = Master;
        Check(Sys(ppoll, &Poll, 1, Zero, 0, 8, 0) == 1 && (Poll.Result & 16));
    }
    Close(Master);
    Print("pty passed\n");
}

static void
TestLinks(const char *Data, const char *Link)
{
    int Fd = Open(Data, 01102);
    word Result;
    u64 Stat[32];

    Check(Fd >= 0);
    Check(Write(Fd, "abc") == 3);
    Check(!Sys(fchmod, Fd, 0600, 0, 0, 0, 0));
    Close(Fd);
    Result = Sys(symlinkat, "runtime-data", -100, Link, 0, 0, 0);
    if (Result != -95)
    {
        Check(!Result);
        Check(Sys(symlinkat, "duplicate", -100, Link, 0, 0, 0) == -17);
        Check(Sys(readlinkat, -100, Link, Buffer, sizeof(Buffer), 0, 0) == 12);
        Check(!Sys(statx, -100, Link, 0x100, 0x7ff, Stat, 0));
        Check((*(unsigned short *)((char *)Stat + 28) & 0170000) == 0120000);
        Fd = Open(Link, 0);
        Check(Fd >= 0 && Read(Fd, 3) == 3 && Buffer[0] == 'a');
        Close(Fd);
        Check(!Sys(unlinkat, -100, Link, 0, 0, 0, 0));
    }
    Check(!Sys(unlinkat, -100, Data, 0, 0, 0, 0));
    if (Result == -95)
        Print("shared directory passed, filesystem has no symlink support\n");
    else
        Print("shared directory and links passed\n");
}

static void
Files(void)
{
    const char *Dirs[] = {"/proc", "/proc/self/fd", "/dev", "/sys/devices/system/cpu"};
    const char *Files[] = {"/proc/self/maps", "/proc/self/status", "/proc/self/cmdline",
                           "/sys/devices/system/cpu/online", "/proc/meminfo", "/proc/uptime",
                           "/proc/stat", "/proc/self/stat", "/proc/self/comm", "/proc/self/mounts",
                           "/proc/version", "/proc/filesystems", "/proc/sys/kernel/pid_max", "/proc/cpuinfo"};
    int Fd, i;
    u64 Stat[32];
    for (i = 0; i < 4; i++)
    {
        Fd = Open(Dirs[i], O_DIRECTORY);
        Check(Fd >= 0 && Sys(getdents64, Fd, Buffer, sizeof(Buffer), 0, 0, 0) > 0);
        Check(!Sys(fstatfs, Fd, Stat, 0, 0, 0, 0));
        Close(Fd);
    }
    for (i = 0; i < (int)(sizeof(Files) / sizeof(Files[0])); i++)
    {
        Fd = Open(Files[i], 0);
        Check(Fd >= 0 && Read(Fd, sizeof(Buffer)) > 0);
        Check(!Sys(lseek, Fd, 0, 0, 0, 0, 0));
        Check(Sys(pread64, Fd, Buffer, 1, 0, 0, 0) == 1);
        Close(Fd);
    }
    Check(Sys(readlinkat, -100, "/proc/self/fd/1", Buffer, sizeof(Buffer), 0, 0) > 0);
    Fd = Open("/dev/full", 2);
    Check(Read(Fd, 1) == 1 && !Buffer[0] && Write(Fd, "x") == -28);
    Close(Fd);
    Print("virtual files passed\n");
}

#ifdef __ia64__
#define PageSize 8192
#else
#define PageSize 4096
#endif

static void
TestRouteDump(unsigned short Type)
{
    struct { unsigned short Family, Padding; unsigned Port, Groups; } Address = {16};
    struct Header { unsigned Length; unsigned short Type, Flags; unsigned Sequence, Port; };
    struct { struct Header Header; unsigned Family; } Request = {{20, Type, 0x301, 41, 0}, 0};
    unsigned Data[2048], Size = sizeof(Address);
    int Fd = Sys(socket, 16, 3, 0, 0, 0, 0), Done = 0, Count = 0;

    Check(Fd >= 0 && !Sys(bind, Fd, &Address, sizeof(Address), 0, 0, 0));
    Check(!Sys(getsockname, Fd, &Address, &Size, 0, 0, 0) && Address.Port);
    Check(Sys(write, Fd, &Request, sizeof(Request), 0, 0, 0) == sizeof(Request));
    while (!Done)
    {
        word Bytes = Sys(read, Fd, Data, sizeof(Data), 0, 0, 0);
        Check(Bytes > 0);
        for (word Offset = 0; Offset < Bytes;)
        {
            struct Header *Header = (struct Header *)((char *)Data + Offset);
            Check(Bytes - Offset >= 16 && Header->Length >= 16 && Header->Length <= Bytes - Offset);
            Check(Header->Sequence == 41 && Header->Port == Address.Port);
            Check(Header->Type == 3 || Header->Type == Type - 2);
            if (Header->Type == 3)
                Done = 1;
            else
                ++Count;
            Offset += (Header->Length + 3) & ~3;
        }
    }
    Check(Count > 0);
    Close(Fd);
}

static void
TestRoutes(void)
{
    unsigned Request[] = {36, 26 | (1 << 16), 42, 0, 2 | (32 << 8), 0, 0, 8 | (1 << 16), 0x0100007f};
    unsigned Reply[64];
    int Fd = Sys(socket, 16, 3, 0, 0, 0, 0);
    Check(Fd >= 0 && Sys(write, Fd, Request, sizeof(Request), 0, 0, 0) == sizeof(Request));
    Check(Sys(read, Fd, Reply, sizeof(Reply), 0, 0, 0) >= 28);
    Check((Reply[1] & 0xffff) == 24 && Reply[2] == 42 && (Reply[4] & 0xffff) == 0x2002);
    Close(Fd);
    TestRouteDump(18);
    TestRouteDump(22);
    TestRouteDump(26);
    Print("netlink links, addresses and routes passed\n");
}

static void
RecordLocks(void)
{
    int First, Second, Alias, Code;
    word Child;
    struct flock Lock = {F_WRLCK, 0, 100, 40, 0};

    First = Open("/dev/shm/lx-lock", O_CREAT | O_RDWR);
    Second = Open("/dev/shm/lx-lock", O_RDWR);
    Check(First >= 0 && Second >= 0);
    Check(!Sys(unlinkat, -100, "/dev/shm/lx-lock", 0, 0, 0, 0));
    Check(!Sys(fcntl, First, F_SETLK, &Lock, 0, 0, 0));
    Lock.l_start = 110;
    Lock.l_len = 10;
    Lock.l_type = F_UNLCK;
    Check(!Sys(fcntl, Second, F_SETLK, &Lock, 0, 0, 0));
    Lock.l_type = F_WRLCK;
    Check(!Sys(fcntl, Second, F_OFD_SETLK, &Lock, 0, 0, 0));
    Lock.l_start = 120;
    Check(Sys(fcntl, Second, F_OFD_SETLK, &Lock, 0, 0, 0) == -11);
    Check(!Sys(fcntl, Second, F_OFD_GETLK, &Lock, 0, 0, 0));
    Check(Lock.l_type == F_WRLCK && Lock.l_pid == Pid() && Lock.l_start == 120 && Lock.l_len == 20);
    Alias = Sys(fcntl, Second, F_DUPFD, 0, 0, 0, 0);
    Check(Alias >= 0 && !Close(Second));
    Lock.l_pid = 0;
    Check(!Sys(fcntl, First, F_OFD_SETLK, &Lock, 0, 0, 0));
    Lock.l_start = 110;
    Lock.l_len = 1;
    Check(!Sys(fcntl, First, F_GETLK, &Lock, 0, 0, 0) && Lock.l_pid == -1);
    Check(!Close(Alias));
    Check(!Sys(fcntl, First, F_SETLKW, &Lock, 0, 0, 0));
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Check(Sys(fcntl, First, F_SETLK, &Lock, 0, 0, 0) == -11);
        Exit(0);
    }
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && !Code);
    Close(First);
    Print("record locks passed\n");
}

#ifdef __x86_64__
static void
PrivateFile(void)
{
    static const struct
    {
        Elf64_Ehdr Header;
        Elf64_Phdr Load[3];
    } Image = {
        { .e_ident = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT},
          .e_type = ET_DYN, .e_machine = EM_X86_64, .e_version = EV_CURRENT, .e_ehsize = sizeof(Elf64_Ehdr),
          .e_phoff = sizeof(Elf64_Ehdr), .e_phentsize = sizeof(Elf64_Phdr), .e_phnum = 3 },
        {
            {PT_LOAD, PF_R, 0, 0, 0, PageSize, PageSize, PageSize},
            {PT_LOAD, PF_R | PF_X, 2 * PageSize, PageSize, 0, 2 * PageSize, 2 * PageSize, PageSize},
            {PT_LOAD, PF_R | PF_W, 4 * PageSize, 3 * PageSize, 0, PageSize, 3 * PageSize, PageSize}
        }
    };
    const char *Path = "lx-private.tmp";
    int Fd = Open(Path, O_CREAT | O_EXCL | O_RDWR);
    word Flags = MAP_PRIVATE | MAP_FIXED;
    char *Base;

    Check(Fd >= 0);
    Check(Sys(write, Fd, &Image, sizeof(Image), 0, 0, 0) == sizeof(Image));
    Check(Sys(lseek, Fd, PageSize, 0, 0, 0, 0) == PageSize);
    for (int i = 1; i < 5; ++i)
    {
        Buffer[0] = 'a' + i;
        Check(Sys(write, Fd, Buffer, PageSize, 0, 0, 0) == PageSize);
    }
    /* The first mapping exposes raw file offsets until the linker replaces
     * the individual loads at their virtual addresses. */
    Base = (char *)Sys(mmap, 0, 6 * PageSize, PROT_READ, MAP_PRIVATE | MAP_DENYWRITE, Fd, 0);
    Check((__UINTPTR_TYPE__)Base < (__UINTPTR_TYPE__)-4095);
    Check(Base[0] == ELFMAG0 && Base[PageSize] == 'b' && Base[4 * PageSize] == 'e');
    Check(Sys(mmap, Base + PageSize, 2 * PageSize, PROT_READ | PROT_EXEC, Flags, Fd, 2 * PageSize) ==
          (word)(Base + PageSize));
    Check(Base[PageSize] == 'c' && Base[2 * PageSize] == 'd' && Base[3 * PageSize] == 'd');
    Check(Sys(mmap, Base + PageSize, 2 * PageSize, 3, Flags, Fd, 2 * PageSize) == (word)(Base + PageSize));
    Check(Base[PageSize] == 'c' && Base[2 * PageSize] == 'd');
    Base[PageSize] = 'x';
    Check(Sys(mmap, Base + 2 * PageSize, PageSize, 3, Flags | MAP_ANONYMOUS, -1, 0) == (word)(Base + 2 * PageSize));
    Check(Base[PageSize] == 'x' && !Base[2 * PageSize] && Base[3 * PageSize] == 'd');
    Check(Sys(lseek, Fd, 0, 1, 0, 0, 0) == 5 * PageSize);
    Check(Sys(pread64, Fd, Buffer, 1, 2 * PageSize, 0, 0) == 1 && Buffer[0] == 'c');
    Check(!Sys(munmap, Base, 6 * PageSize, 0, 0, 0, 0));

    Base = (char *)Sys(mmap, 0, 3 * PageSize, PROT_READ, MAP_PRIVATE, Fd, PageSize);
    Check((__UINTPTR_TYPE__)Base < (__UINTPTR_TYPE__)-4095);
    Check(Base[0] == 'b' && Base[2 * PageSize] == 'd');
    Check(!Sys(munmap, Base + PageSize, PageSize, 0, 0, 0, 0));
    Check(Sys(mmap, Base + PageSize, PageSize, PROT_READ, Flags, Fd, 4 * PageSize) == (word)(Base + PageSize));
    Check(Base[0] == 'b' && Base[PageSize] == 'e' && Base[2 * PageSize] == 'd');
    Check(Sys(mmap, Base + PageSize, PageSize, 3, Flags | MAP_ANONYMOUS, -1, 0) == (word)(Base + PageSize));
    Check(Base[0] == 'b' && !Base[PageSize] && Base[2 * PageSize] == 'd');
    Close(Fd);
    Check(!Sys(munmap, Base, 3 * PageSize, 0, 0, 0, 0));
    Check(!Sys(unlinkat, -100, Path, 0, 0, 0, 0));
    Print("private file mappings passed\n");
}

static void
Reserve(void)
{
    word Size = 8LL << 30;
    word Base = Sys(mmap, 0, Size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    volatile char *Page = (char *)(Base + Size - PageSize);

    Check((__UINTPTR_TYPE__)Base < (__UINTPTR_TYPE__)-4095);
    Check(!Sys(mprotect, Page, PageSize, 3, 0, 0, 0));
    *Page = 43;
    Check(!Sys(mprotect, Page, PageSize, 0, 0, 0, 0));
    Check(!Sys(mprotect, Page, PageSize, 3, 0, 0, 0) && *Page == 43);
    Check(!Sys(madvise, Page, PageSize, MADV_DONTNEED, 0, 0, 0) && !*Page);
    Check(!Sys(madvise, Page, PageSize, MADV_FREE, 0, 0, 0));
    Check(Sys(mmap, Base, PageSize, 3, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == Base);
    Check(!Sys(munmap, Base, Size, 0, 0, 0, 0));
    Print("sparse mappings passed\n");
}
#endif

static void
Memory(void)
{
    char *P, *Q;
    int Fd;
    u64 Limits[2];
    struct clone_args Clone = {0};
    word Id, Clock[2], Resolution[2], Previous[2];
    int i;

    struct sysinfo Info;
    unsigned long Mask = 0;

    Check(!Sys(sysinfo, &Info, 0, 0, 0, 0, 0));
    Check(Info.uptime >= 0 && Info.totalram && Info.freeram <= Info.totalram);
    Check(Info.procs && Info.mem_unit && Info.freeswap <= Info.totalswap);
    Id = Sys(gettid, 0, 0, 0, 0, 0, 0);
    Check(Sys(sched_getaffinity, Id, sizeof(Mask), &Mask, 0, 0, 0) > 0 && Mask);
    Check(!Sys(clock_gettime, 4, Clock, 0, 0, 0, 0));
    Check(Clock[0] >= 0 && (unsigned long)Clock[1] < 1000000000);
    for (i = 0; i < 128; ++i)
    {
        Previous[0] = Clock[0];
        Previous[1] = Clock[1];
        Check(!Sys(clock_gettime, 4, Clock, 0, 0, 0, 0));
        Check(Clock[0] > Previous[0] || (Clock[0] == Previous[0] && Clock[1] >= Previous[1]));
    }
    Check(!Sys(clock_getres, 4, Resolution, 0, 0, 0, 0));
    Check(!Resolution[0] && Resolution[1] > 0 && Resolution[1] < 1000000000);
    P = (char *)Map(-1, 3 * PageSize, 34);
    Check((__UINTPTR_TYPE__)P < (__UINTPTR_TYPE__)-4095);
    P[0] = 5;
    P[2 * PageSize] = 9;
    Check(!Sys(munmap, P + PageSize, PageSize, 0, 0, 0, 0));
    Check(P[0] == 5 && P[2 * PageSize] == 9);
    Q = (char *)Sys(mremap, P, PageSize, 4 * PageSize, 1, 0, 0);
    Check((__UINTPTR_TYPE__)Q < (__UINTPTR_TYPE__)-4095 && Q[0] == 5 && P[2 * PageSize] == 9);
    Check(!Sys(madvise, Q, PageSize, 4, 0, 0, 0) && !Q[0]);
    Fd = Open("/proc/self/exe", 0);
    Check(Fd >= 0);
    P = (char *)Map(Fd, 3 * PageSize, 2);
    Check((__UINTPTR_TYPE__)P < (__UINTPTR_TYPE__)-4095 && P[0] == 127);
    P[0] = 0;
    Check(Read(Fd, 1) == 1 && Buffer[0] == 127);
    P[2 * PageSize] = 31;
    Check(!Sys(munmap, P + PageSize, PageSize, 0, 0, 0, 0));
    Check(!P[0] && P[2 * PageSize] == 31);
    Check(!Sys(munmap, P, 3 * PageSize, 0, 0, 0, 0));
    Close(Fd);
    Check(!Sys(prlimit64, 0, 7, 0, Limits, 0, 0) && Limits[0] > 2);
    Check(Sys(prctl, 38, 0, 0, 0, 0, 0) == -22);
    Check(Sys(prctl, 38, 1, 1, 0, 0, 0) == -22);
    Check(!Sys(prctl, 38, 1, 0, 0, 0, 0));
    Check(Sys(prctl, 39, 0, 0, 0, 0, 0) == 1);
    Check(Sys(prctl, 39, 1, 0, 0, 0, 0) == -22);
    {
        unsigned Stat[64];
        Check(!Sys(statx, -100, "/proc/self/task", 0, 4, Stat, 0) && Stat[4] == 3);
    }
    Fd = Open("/proc/self/task", O_DIRECTORY);
    Check(Fd >= 0 && Sys(getdents64, Fd, Buffer, sizeof(Buffer), 0, 0, 0) > 48);
    Close(Fd);
    Check(!Sys(prctl, 15, "runtime", 0, 0, 0, 0));
    Check(!Sys(prctl, 16, Buffer, 0, 0, 0, 0) && Buffer[0] == 'r');
    Check(Sys(getrandom, Buffer, 16, 0, 0, 0, 0) == 16);
    Clone.flags = CLONE_THREAD | CLONE_VM | CLONE_SIGHAND | CLONE_FILES | CLONE_FS;
    Clone.stack = (__UINTPTR_TYPE__)Stack;
    Clone.stack_size = sizeof(Stack);
    Id = Sys(clone3, &Clone, sizeof(Clone), 0, 0, 0, 0);
    if (!Id)
    {
        Started = 1;
        Sys(exit, 0, 0, 0, 0, 0, 0);
    }
    Check(Id > 0);
    while (!Started)
        Sys(sched_yield, 0, 0, 0, 0, 0, 0);
    Print("memory and clone3 passed\n");
}

static const char ScriptPath[] = "runtime.sh";

static void
Images(void)
{
    const char *Args[] = {"ntsh.exe", "/c", "echo runtime", 0};
    const char *Script[] = {"test", 0};
    int Fd[2], Code;
    word Child;
    Fd[0] = Open(ScriptPath, O_CREAT | O_EXCL | O_WRONLY);
#ifdef __ia64__
    Check(Fd[0] >= 0 && Write(Fd[0], "#!/reactos/system32/lxruntime interpreter argument\n") > 0);
#else
    if (Sys(faccessat, -100, "/bin/busybox", 0, 0, 0, 0) == 0)
        Check(Fd[0] >= 0 && Write(Fd[0], "#!/bin/busybox sh\nexit 42\n") > 0);
    else
        Check(Fd[0] >= 0 && Write(Fd[0], "#!/reactos/system32/busybox sh\nexit 42\n") > 0);
#endif
    Close(Fd[0]);
    Child = Fork();
    if (!Child)
    {
        Sys(execveat, -100, ScriptPath, Script, 0, 0, 0);
        Exit(1);
    }
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && Code == 42 * 256);
    Check(!Sys(unlinkat, -100, ScriptPath, 0, 0, 0, 0));
    Check(!Sys(pipe2, Fd, 0, 0, 0, 0, 0));
    Child = Fork();
    if (!Child)
    {
        Close(Fd[0]);
        Sys(dup3, Fd[1], 1, 0, 0, 0, 0);
        Sys(execve, "/reactos/system32/ntsh.exe", Args, 0, 0, 0, 0);
        Exit(1);
    }
    Close(Fd[1]);
    Check(Read(Fd[0], 100) >= 7 && Buffer[0] == 'r');
    Check(Sys(wait4, Child, &Code, 0, 0, 0, 0) == Child && !Code);
    Print("exec passed\n");
}

void
Runtime(word *StackBase)
{
    char Test = StackBase[0] > 1 ? *(char *)StackBase[2] : 0;
#ifdef __ia64__
    if (Test == 'i')
    {
        const char *Expected[] = {"interpreter argument", Buffer};
        word Length = Sys(getcwd, Buffer, sizeof(Buffer) - sizeof(ScriptPath), 0, 0, 0, 0);
        Check(Length > 0);
        if (Length > 2)
            Buffer[Length - 1] = '/';
        else
            --Length;
        for (int i = 0; i < sizeof(ScriptPath); ++i)
            Buffer[Length + i] = ScriptPath[i];
        Check(StackBase[0] == 3);
        for (int i = 0; i < 2; ++i)
        {
            const char *Actual = (char *)StackBase[i + 2];
            for (int j = 0; ; ++j)
            {
                Check(Actual[j] == Expected[i][j]);
                if (!Actual[j])
                    break;
            }
        }
        Exit(42);
    }
#endif
    if (Test == 'w')
    {
        Check(Write(1, "p\n") == 2);
        Exit(0);
    }
    if (Test == 'k')
    {
#ifdef Kms
        TestDrm();
#else
        Print("DRM tests require the libdrm headers\n");
        Exit(77);
#endif
    }
    if (Test == 'r') TestRoutes();
    if (Test == '4' || Test == 'g') TestInet(Test == 'g');
    if (!Test || Test == 'b') RecordLocks();
#ifdef __x86_64__
    if (!Test || Test == 'b')
    {
        Reserve();
        PrivateFile();
    }
#endif
    if (Test == 'a') TestTmpfs();
    if (Test == 'h') TestHostedSeat();
    if (Test == 'u') TestSurface();
    if (Test == 'c') TestConsole();
    if (Test == 'n') TestInotify();
    if (Test == 'd') TestInput();
    if (Test == 'v') TestLiveInput();
    if (Test == 'o') TestOverflow();
    if (Test == 't') TestTablet();
    if (!Test || Test == 'l') TestLinks("/dev/shm/runtime-data", "/dev/shm/runtime-link");
    if (Test == 'y')
    {
        int Fd = Open(".", O_DIRECTORY);
        Check(Sys(mkdirat, -100, "/", 0700, 0, 0, 0) == -17);
        Check(Sys(mkdirat, -100, "/mnt", 0700, 0, 0, 0) == -17);
        Check(Fd >= 0 && !Sys(fsync, Fd, 0, 0, 0, 0, 0));
        Close(Fd);
        TestLinks("runtime-data", "runtime-link");
    }
    if (!Test || Test == 'f') Files();
    if (!Test || Test == 'm') Memory();
    if (!Test || Test == 's') TestWaitId();
    if (!Test || Test == 's') Signals();
    if (!Test || Test == 'p') Terminal();
    if (!Test || Test == 'e') Images();
    Exit(0);
}

#ifdef __ia64__
__asm__(".text\n.global _start\n.proc _start\n_start:\n"
        "alloc r2=ar.pfs,0,0,1,0\nmovl r3=@gprel(1f)\n.align 16\n"
        "1: mov r14=ip;;\nsub gp=r14,r3\nadds out0=16,sp\n"
        "br.call.sptk.many b0=Runtime\n.endp _start");
#elif defined(__aarch64__)
__asm__(".globl _start\n_start: mov x0,sp; bl Runtime");
#elif defined(__x86_64__)
__asm__(".globl _start\n_start: mov %rsp,%rdi; call Runtime");
#else
__asm__(".globl _start\n_start: mov %esp,%eax; sub $12,%esp; push %eax; call Runtime");
#endif
