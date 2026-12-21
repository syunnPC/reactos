/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding Linux thread, IPC and readiness tests
 */

#include <asm/unistd.h>
#include <linux/futex.h>
#include <linux/mman.h>
#include <linux/fcntl.h>
#include <linux/sched.h>

typedef __INTPTR_TYPE__ word;

#ifdef __ia64__
word Call(word Number, word A, word B, word C, word D, word E, word F);
#define AsmNumber_(n) #n
#define AsmNumber(n) AsmNumber_(n)

__asm__(".text\n.global Call\n.proc Call\nCall:\n"
        "alloc r2=ar.pfs,7,0,6,0\n"
        "mov r15=in0\nmov out0=in1\nmov out1=in2\nmov out2=in3\n"
        "mov out3=in4\nmov out4=in5\nmov out5=in6;;\n"
        "break.i " AsmNumber(__BREAK_SYSCALL) ";;\n"
        "cmp.ne p6,p0=r0,r10;;\n(p6) sub r8=r0,r8\n"
        /* A clone2 child has no caller frame on its new register stack. */
        "mov r14=" AsmNumber(__NR_clone2) ";;\n"
        "cmp.eq p6,p0=r14,r15;;\n(p6) cmp.eq p6,p0=r0,r8;;\n"
        "(p6) br.call.sptk.many b0=Worker\n"
        "mov ar.pfs=r2\nbr.ret.sptk.many b0\n.endp Call");
#else
static word __attribute__((noinline))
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

#define Sys(Name, A, B, C, D, E, F) \
    Call(__NR_##Name, (word)(A), (word)(B), (word)(C), (word)(D), (word)(E), (word)(F))
#define Stringify_(x) #x
#define Stringify(x) Stringify_(x)
#define Print(Fd, S) Sys(write, Fd, S, sizeof(S) - 1, 0, 0, 0)
#define Exit(Code) Sys(exit_group, Code, 0, 0, 0, 0, 0)
#define Check(Test) do { if (!(Test)) { \
    Print(2, "IPC failure at " Stringify(__LINE__) "\n"); Exit(1); } } while (0)
#define Futex(A, B, C, D, E, F) Sys(futex, A, B, C, D, E, F)
#define Wake(A, Count) Futex(A, FUTEX_WAKE, Count, 0, 0, 0)
#define Fork() Sys(clone, 17, 0, 0, 0, 0, 0)

static const word Timeout[] = {5, 0};

static void
Join(word Child)
{
    int Status;
    Check(Sys(wait4, Child, &Status, 0, 0, 0, 0) == Child && !Status);
}

static int *
Map(word Fd, unsigned int Size, unsigned int Offset, int Prot, int Flags)
{
    word Address;
#ifdef __NR_mmap2
    Address = Sys(mmap2, 0, Size, Prot, Flags, Fd, Offset / 4096);
#else
    Address = Sys(mmap, 0, Size, Prot, Flags, Fd, Offset);
#endif
    Check((__UINTPTR_TYPE__)Address < (__UINTPTR_TYPE__)-4095);
    return (int *)Address;
}

static char Stack[256 * 1024] __attribute__((aligned(16)));
static volatile int ChildTid = -1, Gate;
static int ParentTid, Pid, Tls = 12345, OriginalTls = 24680;
static struct
{
    word Next;
    int Owner;
} Node;
static word Head[3];

void
Worker(void)
{
    word Tid = Sys(gettid, 0, 0, 0, 0, 0, 0);
    int Value;
    word Ptr, Length;

#ifdef __ia64__
    __asm__ volatile("mov %0=r13" : "=r"(Ptr));
    Value = *(int *)Ptr;
#elif defined(__aarch64__)
    __asm__ volatile("mrs %0,tpidr_el0" : "=r"(Ptr));
    Value = *(int *)Ptr;
#elif defined(__x86_64__)
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Value));
    Check(Value == OriginalTls);
    Check(!Sys(arch_prctl, 0x1001, &Tls, 0, 0, 0, 0));
    __asm__ volatile("mov %%fs:0,%0" : "=r"(Value));
#else
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Value));
#endif
    Check(Value == Tls && Tid == ChildTid && Tid != Pid);
    Check(Pid == Sys(getpid, 0, 0, 0, 0, 0, 0));
    Node.Owner = Tid;
    Node.Next = (word)Head;
    Head[0] = (word)&Node;
    Head[1] = sizeof(word);
    Check(!Sys(set_robust_list, Head, sizeof(Head), 0, 0, 0, 0));
    Check(!Sys(get_robust_list, 0, &Ptr, &Length, 0, 0, 0));
    Check(Ptr == (word)Head && Length == sizeof(Head));
    Gate = 1;
    Wake(&Gate, 1);
    while (Gate == 1)
        Futex(&Gate, FUTEX_WAIT, 1, Timeout, 0, 0);
    Sys(exit, 7, 0, 0, 0, 0, 0);
    __builtin_unreachable();
}

static void
TestThreads(void)
{
    word Child = __NR_clone, Result;
    word Flags = CLONE_VM | CLONE_THREAD | CLONE_SIGHAND | CLONE_FILES | CLONE_FS | CLONE_SYSVSEM |
                 CLONE_PARENT_SETTID | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID | CLONE_SETTLS | CLONE_DETACHED;
    int Value;
    Pid = Sys(getpid, 0, 0, 0, 0, 0, 0);
#ifdef __ia64__
    __asm__ volatile("mov r13=%0" : : "r"(&OriginalTls) : "memory");
    Child = Sys(clone2, Flags, Stack, sizeof(Stack), &ParentTid, &ChildTid, &Tls);
    __asm__ volatile("mov %0=r13" : "=r"(Result));
    Value = *(int *)Result;
#elif defined(__aarch64__)
    register word X0 __asm__("x0") = Flags, X1 __asm__("x1") = (word)(Stack + sizeof(Stack));
    register word X2 __asm__("x2") = (word)&ParentTid, X3 __asm__("x3") = (word)&Tls;
    register word X4 __asm__("x4") = (word)&ChildTid, X8 __asm__("x8") = Child;
    __asm__ volatile("msr tpidr_el0,%0" : : "r"(&OriginalTls));
    __asm__ volatile("svc #0; cbnz x0,1f; bl Worker; 1:"
                     : "+r"(X0) : "r"(X1), "r"(X2), "r"(X3), "r"(X4), "r"(X8) : "memory", "cc");
    Child = X0;
    __asm__ volatile("mrs %0,tpidr_el0" : "=r"(Result));
    Value = *(int *)Result;
#elif defined(__x86_64__)
    Check(!Sys(arch_prctl, 0x1001, &OriginalTls, 0, 0, 0, 0));
    Check(!Sys(arch_prctl, 0x1002, &OriginalTls, 0, 0, 0, 0));
    register word R10 __asm__("r10") = (word)&ChildTid;
    register word R8 __asm__("r8") = (word)&Tls;
    __asm__ volatile("syscall; test %%rax,%%rax; jnz 1f; call Worker; 1:"
                     : "+a"(Child) : "D"(Flags), "S"(Stack + sizeof(Stack)), "d"(&ParentTid), "r"(R10), "r"(R8)
                     : "rcx", "r11", "memory", "cc");
    __asm__ volatile("mov %%fs:0,%0" : "=r"(Value));
#else
    word Desc[] = {-1, (word)&OriginalTls, 0xfffff, 0x51};
    Check(!Sys(set_thread_area, Desc, 0, 0, 0, 0, 0));
    __asm__ volatile("mov %0,%%gs" : : "r"((unsigned short)(Desc[0] * 8 + 3)));
    Desc[1] = (word)&Tls;
    __asm__ volatile("int $0x80; test %%eax,%%eax; jnz 1f; call Worker; 1:"
                     : "+a"(Child) : "b"(Flags), "c"(Stack + sizeof(Stack)), "d"(&ParentTid), "S"(Desc), "D"(&ChildTid)
                     : "memory", "cc");
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Value));
#endif
    Check(Value == OriginalTls && Child > 0 && Child == ParentTid);
    while (!Gate)
    {
        Result = Futex(&Gate, FUTEX_WAIT, 0, Timeout, 0, 0);
        Check(!Result || Result == -11);
    }
    Check(ChildTid == Child);
    Gate = 2;
    Wake(&Gate, 1);
    while (ChildTid)
    {
        Result = Futex(&ChildTid, FUTEX_WAIT, Child, Timeout, 0, 0);
        Check(!Result || Result == -11);
    }
    Check(Node.Owner == 0x40000000);
#ifdef __x86_64__
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Value));
    Check(Value == OriginalTls);
    Check(!Sys(arch_prctl, 0x1001, 0, 0, 0, 0, 0));
#endif
    Print(1, "thread ABI passed\n");
}

typedef unsigned long long u64;
typedef struct
{
    word Buffer, Size;
} Vector;

typedef struct
{
    word Name;
    unsigned NameSize;
    Vector *Io;
    word Count;
    void *Control;
    word Size;
    int Flags;
} Message;

typedef struct
{
    word Size;
    int Level, Type, Fd[5];
} Control;

typedef struct
{
    unsigned short Family;
    char Path[32];
} Address;

#define Close(Fd) Check(!Sys(close, Fd, 0, 0, 0, 0, 0))
#define Read(Fd, Data, Size) Sys(read, Fd, Data, Size, 0, 0, 0)
#define Write(Fd, Data, Size) Sys(write, Fd, Data, Size, 0, 0, 0)
#define Pair(Type, Fds) Check(!Sys(socketpair, 1, Type, 0, Fds, 0, 0))
#define Socket(Type) Sys(socket, 1, Type, 0, 0, 0, 0)

static void
TestRights(int Type, const char *Self)
{
    int S[2], Fd, Child, Event, Pipe[2], Other[2], *Shared;
    u64 Count = 4, Stat[32];
    char Byte = 'X';
    Vector Io = {(word)&Byte, 1};
    Control Rights = {sizeof(word) + 28, 1, 1, {0}};
    Message Msg = {0, 0, &Io, 1, &Rights, sizeof(Rights), 0};

    Pair(Type, S);
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Close(S[0]);
        Byte = 0;
        Check(Sys(recvmsg, S[1], &Msg, 0x40000000, 0, 0, 0) == 1 && Byte == 'X');
        Check(Rights.Level == 1 && Rights.Type == 1 && Rights.Size == sizeof(word) + 28);
        Fd = Rights.Fd[0];
        Check(Sys(fcntl, Fd, 1, 0, 0, 0, 0) == 1);
        Shared = Map(Fd, 4096, 0, PROT_READ | PROT_WRITE, MAP_SHARED);
        Check(*Shared == 42);
        *Shared = 73;
        Check(Read(Rights.Fd[1], &Count, 8) == 8 && Count == 5);
        Check(Write(Rights.Fd[2], "p", 1) == 1);
        Check(Write(Rights.Fd[3], "s", 1) == 1);
        Check(Read(Rights.Fd[4], &Byte, 1) == 1 && Byte == 0x7f);
        Exit(0);
    }
    Close(S[1]);
    Fd = Sys(memfd_create, "wayland-shm", 3, 0, 0, 0, 0);
    Check(Fd >= 0 && !Sys(ftruncate, Fd, 4096, 0, 0, 0, 0));
    Check(!Sys(statx, Fd, "", 0x1000, 0x7ff, Stat, 0) && Stat[5] == 4096);
    Check(Sys(fcntl, Fd, 1033, 2, 0, 0, 0) == 0);
    Check(Sys(fcntl, Fd, 1034, 0, 0, 0, 0) == 2);
    Check(Sys(ftruncate, Fd, 0, 0, 0, 0, 0) == -1);
    Check(Write(Fd, &Count, 8) == 8);
    Count = 0;
    Check(Sys(pread64, Fd, &Count, 8, 0, 0, 0) == 8 && Count == 4);
    Shared = Map(Fd, 4096, 0, PROT_READ | PROT_WRITE, MAP_SHARED);
    Check(*Shared == 4);
    *Shared = 42;
    Check(Sys(fcntl, Fd, 1033, 8, 0, 0, 0) == -16);
    Event = Sys(eventfd2, 5, 0, 0, 0, 0, 0);
    Check(Event >= 0 && !Sys(pipe2, Pipe, 0, 0, 0, 0, 0));
    Pair(1, Other);
    Rights.Fd[0] = Fd;
    Rights.Fd[1] = Event;
    Rights.Fd[2] = Pipe[1];
    Rights.Fd[3] = Other[1];
    Rights.Fd[4] = Sys(openat, -100, Self, 0, 0, 0, 0);
    Check(Rights.Fd[4] >= 0);
    Check(Sys(sendmsg, S[0], &Msg, 0, 0, 0, 0) == 1);
    Close(Event);
    Close(Pipe[1]);
    Close(Other[1]);
    Close(Rights.Fd[4]);
    Join(Child);
    Check(*Shared == 73);
    Check(Read(Pipe[0], &Byte, 1) == 1 && Byte == 'p');
    Check(Read(Other[0], &Byte, 1) == 1 && Byte == 's');
    Check(!Sys(munmap, Shared, 4096, 0, 0, 0, 0));
    Check(!Sys(fcntl, Fd, 1033, 8, 0, 0, 0));
    Check(Write(Fd, &Count, 8) == -1);
    Shared = Map(Fd, 4096, 0, PROT_READ, MAP_SHARED);
    Check(Sys(mprotect, Shared, 4096, PROT_READ | PROT_WRITE, 0, 0, 0) == -13);
    Check(!Sys(munmap, Shared, 4096, 0, 0, 0, 0));
    Close(Fd);
    Close(Pipe[0]);
    Close(Other[0]);
    Close(S[0]);
}

static void
TestAddress(int Type, Address *Addr)
{
    int Listener = Socket(Type), Peer, Client, Child, Size, Cred[3];
    char Data[8];

    Check(Listener >= 0);
    Check(!Sys(bind, Listener, Addr, sizeof(*Addr), 0, 0, 0));
    if (Type != 2)
        Check(!Sys(listen, Listener, 3, 0, 0, 0, 0));
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Close(Listener);
        Client = Socket(Type);
        Check(Client >= 0 && !Sys(connect, Client, Addr, sizeof(*Addr), 0, 0, 0));
        Check(Write(Client, "abc", 3) == 3);
        if (Type != 2)
        {
            Check(!Sys(shutdown, Client, 1, 0, 0, 0, 0));
            Check(Read(Client, Data, 1) == 1 && *Data == 'd');
        }
        Exit(0);
    }
    Peer = Type == 2 ? Listener : Sys(accept4, Listener, 0, 0, O_CLOEXEC, 0, 0);
    Check(Peer >= 0 && Sys(recvfrom, Peer, Data, sizeof(Data), 2, 0, 0) == 3);
    Check(Read(Peer, Data, sizeof(Data)) == 3 && Data[2] == 'c');
    if (Type != 2)
    {
        Size = sizeof(Cred);
        Check(!Sys(getsockopt, Peer, 1, 17, Cred, &Size, 0) && Cred[0] == Child);
        Check(Read(Peer, Data, 1) == 0);
        Check(Write(Peer, "d", 1) == 1);
    }
    Join(Child);
    if (Type != 2)
    {
        Cred[0] = 0;
        Check(!Sys(getsockopt, Peer, 1, 17, Cred, &Size, 0) && Cred[0] == Child);
        Close(Peer);
    }
    Close(Listener);
    if (Addr->Path[0])
        Check(!Sys(unlinkat, -100, Addr->Path, 0, 0, 0, 0));
}

typedef struct
#if defined(__i386__) || defined(__x86_64__)
    __attribute__((packed))
#endif
{
    unsigned Events;
    u64 Data;
} Event;

#define Ctl(Op, Fd) Sys(epoll_ctl, Ep, Op, Fd, &Interest, 0, 0)
#define Wait(Ms) Sys(epoll_pwait, Ep, &Ready, 1, Ms, 0, 8)

static void
TestManyTimers(void)
{
    int Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0), Fds[96];
    Event Interest = {1, 0}, Ready;
    word Setting[4] = {0, 0, 5, 0};

    Check(Ep >= 0);
    for (int i = 0; i < 96; ++i)
    {
        Fds[i] = Sys(timerfd_create, 1, O_NONBLOCK, 0, 0, 0, 0);
        Interest.Data = i;
        Check(Fds[i] >= 0 && !Ctl(1, Fds[i]));
        Check(!Sys(timerfd_settime, Fds[i], 0, Setting, 0, 0, 0));
    }
    Setting[2] = 0;
    Setting[3] = 30000000;
    Check(!Sys(timerfd_settime, Fds[95], 0, Setting, 0, 0, 0));
    Check(Wait(2000) == 1 && Ready.Data == 95 && Ready.Events == 1);
    for (int i = 0; i < 96; ++i)
        Close(Fds[i]);
    Close(Ep);
    Print(1, "large epoll set passed\n");
}

static void
TestEvents(void)
{
    int Ep = Sys(epoll_create1, O_CLOEXEC, 0, 0, 0, 0, 0);
    int Counter = Sys(eventfd2, 0, O_NONBLOCK, 0, 0, 0, 0);
    int Sem = Sys(eventfd2, 2, O_NONBLOCK | 1, 0, 0, 0, 0);
    int Timer = Sys(timerfd_create, 1, O_NONBLOCK, 0, 0, 0, 0);
    int S[2], Pipe[2], Child;
    Event Interest = {0x80000001, 0x12345678abcdefULL}, Ready;
    word Setting[4] = {0, 0, 0, 30000000}, Get[4];
    u64 Value = 0;
    struct
    {
        int Fd;
        short Events, Ready;
    } Watch = {Timer, 1, 0};
    word Limit[2] = {2, 0}, Bits = 1UL << Timer;
    u64 Mask = 0;
    word MaskArgs[] = {(word)&Mask, sizeof(Mask)};
    char Byte;

    Check(Ep >= 0 && Timer >= 0 && Counter >= 0 && Sem >= 0);
    Check(Read(Sem, &Value, 8) == 8 && Value == 1);
    Check(Read(Sem, &Value, 8) == 8 && Value == 1);
    Check(Read(Sem, &Value, 8) == -11);
    Check(!Ctl(1, Counter) && !Wait(0));
    Value = 3;
    Check(Write(Counter, &Value, 8) == 8);
    Check(Wait(1000) == 1 && Ready.Data == Interest.Data && Ready.Events == 1);
    Check(!Wait(0));
    Check(Read(Counter, &Value, 8) == 8 && Value == 3);
    Check(Write(Counter, &Value, 8) == 8 && Wait(1000) == 1);
    Interest.Events = 0x40000001;
    Check(!Ctl(3, Counter) && Wait(0) == 1 && !Wait(0));
    Check(!Ctl(3, Counter) && Wait(0) == 1);
    Check(!Ctl(2, Counter));
    Interest.Events = 1;
    Check(!Ctl(1, Timer));
    Check(!Sys(timerfd_settime, Timer, 0, Setting, 0, 0, 0));
    Check(!Sys(timerfd_gettime, Timer, Get, 0, 0, 0, 0));
    Check(Sys(ppoll, &Watch, 1, Limit, &Mask, sizeof(Mask), 0) == 1 && Watch.Ready == 1);
    Check(Wait(2000) == 1 && Read(Timer, &Value, 8) == 8 && Value == 1);
    Check(Read(Timer, &Value, 8) == -11);
    Setting[1] = Setting[3];
    Check(!Sys(timerfd_settime, Timer, 0, Setting, 0, 0, 0));
    Check(Wait(2000) == 1 && Read(Timer, &Value, 8) == 8 && Value >= 1);
    Check(Wait(2000) == 1 && Read(Timer, &Value, 8) == 8 && Value >= 1);
    Limit[0] = 2;
    Check(Sys(pselect6, Timer + 1, &Bits, 0, 0, Limit, MaskArgs) == 1 && Bits);
    Check(!Ctl(2, Timer));
    Close(Timer);
    Pair(1 | O_NONBLOCK, S);
    Check(!Sys(pipe2, Pipe, 0, 0, 0, 0, 0));
    Check(!Ctl(1, S[0]));
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Sys(nanosleep, Setting, 0, 0, 0, 0, 0);
        Check(Write(S[1], "z", 1) == 1);
        Check(Write(Pipe[1], "x", 1) == 1);
        Exit(0);
    }
    Check(Wait(2000) == 1 && Read(S[0], &Byte, 1) == 1 && Byte == 'z');
    Check(!Ctl(2, S[0]) && !Ctl(1, Pipe[0]));
    Check(Wait(2000) == 1 && Read(Pipe[0], &Byte, 1) == 1 && Byte == 'x');
    Join(Child);
    Close(S[0]);
    Close(S[1]);
    Close(Pipe[0]);
    Close(Pipe[1]);
    Close(Sem);
    Check(!Ctl(1, Counter));
    Sem = Sys(dup, Counter, 0, 0, 0, 0, 0);
    Check(Sem >= 0);
    Close(Counter);
    Check(Wait(0) == 1 && Ready.Events == 1);
    Close(Sem);
    Close(Ep);
    Print(1, "event ABI passed\n");
}

static void
AfterExec(void)
{
    char Byte;
    u64 Counter;
    int *Data;

    Check(Sys(fcntl, 93, 1, 0, 0, 0, 0) == -9);
    Check(Read(91, &Counter, 8) == 8 && Counter == 12);
    Data = Map(92, 4096, 0, PROT_READ | PROT_WRITE, MAP_SHARED);
    Check(*Data == 17);
    *Data = 31;
    Check(Read(90, &Byte, 1) == 1 && Byte == 'x');
    Check(Write(90, "y", 1) == 1);
    Exit(0);
}

static void
TestExec(const char *Self)
{
    int S[2], Fd, Counter, Child, *Data;
    const char *Args[] = {Self, "inherited", 0};
    char Byte;

    Pair(1 | O_CLOEXEC, S);
    Fd = Sys(memfd_create, "inherit", 1, 0, 0, 0, 0);
    Counter = Sys(eventfd2, 12, O_CLOEXEC, 0, 0, 0, 0);
    Check(Fd >= 0 && Counter >= 0);
    Check(!Sys(ftruncate, Fd, 4096, 0, 0, 0, 0));
    Data = Map(Fd, 4096, 0, PROT_READ | PROT_WRITE, MAP_SHARED);
    *Data = 17;
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Check(Sys(dup3, S[1], 90, 0, 0, 0, 0) == 90);
        Check(Sys(dup3, Counter, 91, 0, 0, 0, 0) == 91);
        Check(Sys(dup3, Fd, 92, 0, 0, 0, 0) == 92);
        Check(Sys(dup3, S[0], 93, O_CLOEXEC, 0, 0, 0) == 93);
        Sys(execve, Self, Args, 0, 0, 0, 0);
        Exit(99);
    }
    Close(S[1]);
    Check(Write(S[0], "x", 1) == 1);
    Join(Child);
    Check(Read(S[0], &Byte, 1) == 1 && Byte == 'y' && *Data == 31);
    Check(Read(S[0], &Byte, 1) == 0);
    Close(S[0]);
    Close(Counter);
    Close(Fd);
    Check(!Sys(munmap, Data, 4096, 0, 0, 0, 0));
    Print(1, "IPC exec passed\n");
}

static void
TestCredentials(void)
{
    int S[2], Enabled = 1, Size[2] = {0, 123};
    char Buffer[8];
    Control Credentials = {sizeof(word) + 20, 1, 2, {0}};
    Vector Io[2] = {{(word)"ab", 2}, {(word)"cd", 2}};
    Message Msg = {0, 0, Io, 2, &Credentials, Credentials.Size, 0};

    Pair(2, S);
    Check(!Sys(setsockopt, S[1], 1, 16, &Enabled, 4, 0));
    Credentials.Fd[0] = Sys(getpid, 0, 0, 0, 0, 0, 0);
#ifdef __i386__
    Credentials.Fd[1] = Sys(getuid32, 0, 0, 0, 0, 0, 0);
    Credentials.Fd[2] = Sys(getgid32, 0, 0, 0, 0, 0, 0);
#else
    Credentials.Fd[1] = Sys(getuid, 0, 0, 0, 0, 0, 0);
    Credentials.Fd[2] = Sys(getgid, 0, 0, 0, 0, 0, 0);
#endif
    Check(Sys(sendmsg, S[0], &Msg, 0, 0, 0, 0) == 4);
    Check(!Sys(ioctl, S[1], 0x541b, Size, 0, 0, 0) && Size[0] == 4 && Size[1] == 123);
    Io[0].Buffer = (word)Buffer;
    Io[1].Buffer = (word)Buffer + 4;
    Credentials.Fd[0] = 0;
    Check(Sys(recvmsg, S[1], &Msg, 0, 0, 0, 0) == 4);
    Check(Buffer[0] == 'a' && Buffer[5] == 'd');
    Check(Credentials.Type == 2 && Credentials.Fd[0] == Sys(getpid, 0, 0, 0, 0, 0, 0));
    Check(!Sys(ioctl, S[1], 0x5421, &Enabled, 0, 0, 0));
    Check(Read(S[1], Buffer, sizeof(Buffer)) == -11);
    Close(S[0]);
    Close(S[1]);
}

static void
TestRuntimeFiles(void)
{
    const char *Dir = "lx-runtime", *Name = "lx-runtime/wayland-0.lock";
    unsigned Stat[64], Uid;
    int Fd, Other, Copy, Child, Mask, Sync[2];
    char Byte;

#ifdef __i386__
    Uid = Sys(getuid32, 0, 0, 0, 0, 0, 0);
#else
    Uid = Sys(getuid, 0, 0, 0, 0, 0, 0);
#endif
    Mask = Sys(umask, 0077, 0, 0, 0, 0, 0);
    Check(!Sys(mkdirat, -100, Dir, 0700, 0, 0, 0));
    Fd = Sys(openat, -100, Name, O_RDWR | O_CREAT, 0666, 0, 0);
    Other = Sys(openat, -100, Name, O_RDWR | O_CREAT, 0777, 0, 0);
    Copy = Sys(dup, Fd, 0, 0, 0, 0, 0);
    Check(Fd >= 0 && Other >= 0 && Copy >= 0);
    Check(!Sys(statx, Fd, "", 0x1000, 0x7ff, Stat, 0) && (Stat[7] & 07777) == 0600);
    Check(!Sys(fchmod, Fd, 0640, 0, 0, 0, 0));
    Check(!Sys(flock, Fd, LOCK_SH, 0, 0, 0, 0));
    Check(!Sys(flock, Other, LOCK_SH | LOCK_NB, 0, 0, 0, 0));
    Check(!Sys(flock, Other, LOCK_UN, 0, 0, 0, 0));
    Check(!Sys(flock, Copy, LOCK_EX, 0, 0, 0, 0));
    Close(Fd);
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Check(!Sys(statx, -100, Dir, 0, 0x7ff, Stat, 0));
        Check((Stat[7] & 07777) == 0700 && Stat[5] == Uid);
        Check(!Sys(statx, -100, Name, 0, 0x7ff, Stat, 0) && (Stat[7] & 07777) == 0640);
        Check(!Sys(fchmodat, -100, Name, 0600, 0, 0, 0));
        Check(!Sys(flock, Copy, LOCK_EX | LOCK_NB, 0, 0, 0, 0));
        Check(Sys(flock, Other, LOCK_SH | LOCK_NB, 0, 0, 0, 0) == -11);
        Exit(0);
    }
    Join(Child);
    Check(Sys(flock, Other, LOCK_EX | LOCK_NB, 0, 0, 0, 0) == -11);
    Close(Copy);
    Check(!Sys(flock, Other, LOCK_EX | LOCK_NB, 0, 0, 0, 0));
    Check(!Sys(pipe2, Sync, 0, 0, 0, 0, 0));
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Close(Other);
        Fd = Sys(openat, -100, Name, O_RDONLY, 0, 0, 0);
        Check(Fd >= 0 && Sys(flock, Fd, LOCK_SH | LOCK_NB, 0, 0, 0, 0) == -11);
        Check(Write(Sync[1], "x", 1) == 1);
        Check(!Sys(flock, Fd, LOCK_SH, 0, 0, 0, 0));
        Exit(0);
    }
    Close(Sync[1]);
    Check(Read(Sync[0], &Byte, 1) == 1);
    Close(Sync[0]);
    Close(Other);
    Join(Child);
    Check(!Sys(unlinkat, -100, Name, 0, 0, 0, 0));
    Check(!Sys(unlinkat, -100, Dir, 0x200, 0, 0, 0));
    Sys(umask, Mask, 0, 0, 0, 0, 0);
    Print(1, "runtime file ABI passed\n");
}

static void
TestNested(void)
{
    int Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
    int Inner = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
    Event Interest = {1, 123}, Ready;
    u64 Mask = 512, Old, Ticks;
    unsigned Info[64], Queue[32] = {35, 0, -1};
    int Chain[6], i;
    struct { int Fd; short Events, Ready; } Watch;
    word Bits, Zero[2] = {0};
    word Time[4] = {0, 10000000}, Get[4];
    int Signal, Timer, Clock, Self = Sys(getpid, 0, 0, 0, 0, 0, 0);

    for (i = 0; i < 6; ++i)
    {
        Chain[i] = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
        Check(Chain[i] >= 0);
        if (i)
        {
            word Result = Sys(epoll_ctl, Chain[i - 1], 1, Chain[i], &Interest, 0, 0);
            Check(i < 5 ? !Result : Result == -22 || Result == -40);
        }
    }
    for (i = 0; i < 6; ++i)
        Close(Chain[i]);
    Check(Ep >= 0 && Inner >= 0 && !Ctl(1, Inner));
    Check(Ctl(1, Ep) == -22);
    Check(Sys(epoll_ctl, Inner, 1, Ep, &Interest, 0, 0) == -40);
    Check(!Sys(rt_sigprocmask, 0, &Mask, &Old, 8, 0, 0));
    Signal = Sys(signalfd4, -1, &Mask, 8, O_NONBLOCK | O_CLOEXEC, 0, 0);
    Check(Signal >= 0 && Sys(fcntl, Signal, 1, 0, 0, 0, 0) == 1);
    Check((Sys(fcntl, Signal, 3, 0, 0, 0, 0) & (O_NONBLOCK | O_ACCMODE)) == (O_NONBLOCK | O_RDWR));
    Check(Write(Signal, "x", 1) == -22);
    Check(!Sys(epoll_ctl, Inner, 1, Signal, &Interest, 0, 0));
    Check(Read(Signal, Info, 128) == -11 && !Wait(0));
    Mask = 0;
    Check(Sys(signalfd4, Signal, &Mask, 8, 0, 0, 0) == Signal);
    Check(!Sys(kill, Self, 10, 0, 0, 0, 0) && !Wait(0));
    Mask = 512;
    Check(Sys(signalfd4, Signal, &Mask, 8, 0, 0, 0) == Signal);
    Check(Wait(1000) == 1 && Ready.Data == 123);
    Check(Sys(epoll_pwait, Inner, &Ready, 1, 0, 0, 8) == 1);
    Watch.Fd = Signal;
    Watch.Events = 1;
    Bits = 1UL << Signal;
    Check(Sys(ppoll, &Watch, 1, Zero, 0, 8, 0) == 1 && Watch.Ready == 1);
    Check(Sys(pselect6, Signal + 1, &Bits, 0, 0, Zero, 0) == 1 && Bits);
    Check(Read(Signal, Info, 127) == -22);
    Check(Read(Signal, Info, 128) == 128 && Info[0] == 10 && Info[3] == Self);
#ifdef __NR_signalfd
    Check(Sys(signalfd, Signal, &Mask, 8, 0, 0, 0) == Signal);
#endif
    Mask = 1ULL << 34;
    Check(!Sys(rt_sigprocmask, 0, &Mask, 0, 8, 0, 0));
    Check(Sys(signalfd4, Signal, &Mask, 8, 0, 0, 0) == Signal);
    for (i = 0; i < 2; ++i)
    {
        unsigned Sender = sizeof(word) == 8 ? 4 : 3;
        Queue[Sender] = Self;
        Queue[Sender + 2] = 42 + i;
        Check(!Sys(rt_sigqueueinfo, Self, 35, Queue, 0, 0, 0));
    }
    Check(Wait(1000) == 1 && Read(Signal, Info, sizeof(Info)) == sizeof(Info));
    Check(Info[0] == 35 && Info[11] == 42 && Info[32] == 35 && Info[43] == 43);
    Check(!Wait(0) && !Sys(rt_sigprocmask, 2, &Old, 0, 8, 0, 0));
    Close(Signal);
    for (Clock = 0; Clock <= 7; Clock += Clock ? 6 : 1)
    {
        Timer = Sys(timerfd_create, Clock, O_NONBLOCK, 0, 0, 0, 0);
        Check(Timer >= 0 && !Sys(epoll_ctl, Inner, 1, Timer, &Interest, 0, 0));
        Check(!Sys(clock_gettime, Clock, Time + 2, 0, 0, 0, 0));
        if ((Time[3] += 30000000) >= 1000000000)
        {
            ++Time[2];
            Time[3] -= 1000000000;
        }
        Check(!Sys(timerfd_settime, Timer, 1, Time, 0, 0, 0));
        Check(!Sys(timerfd_gettime, Timer, Get, 0, 0, 0, 0) && !Get[0] && Get[1] == Time[1]);
#ifdef __i386__
        {
            u64 Wide[5] = {0, 0, 0, 0, 123};
            Check(!Sys(timerfd_gettime64, Timer, Wide, 0, 0, 0, 0));
            Check(!Wide[0] && Wide[1] == Time[1] && Wide[4] == 123);
        }
#endif
        Check(Wait(2000) == 1 && Read(Timer, &Ticks, 8) == 8 && Ticks);
        Close(Timer);
    }
    Close(Inner);
    Close(Ep);
    Print(1, "nested event ABI passed\n");
}

static void
TestAllocate(void)
{
    int Fd = Sys(memfd_create, "allocation", 11, 0, 0, 0, 0);
    unsigned Stat[64];
    char Byte;

    Check(Fd >= 0 && Sys(fcntl, Fd, 1034, 0, 0, 0, 0) == 32);
    Check(Write(Fd, "a", 1) == 1);
#ifdef __i386__
#define AllocateRange(Mode, Start, Length) Sys(fallocate, Fd, Mode, Start, 0, Length, 0)
#else
#define AllocateRange(Mode, Start, Length) Sys(fallocate, Fd, Mode, Start, Length, 0, 0)
#endif
    Check(!AllocateRange(0, 4096, 4096));
    Check(!AllocateRange(0, 0, 4096));
    Check(!AllocateRange(1, 8192, 4096));
    Check(AllocateRange(0, 0, 0) == -22);
    Check(!Sys(statx, Fd, "", 0x1000, 0x7ff, Stat, 0) && Stat[10] == 8192 && !(Stat[7] & 0111));
    Check(Sys(pread64, Fd, &Byte, 1, 0, 0, 0) == 1 && Byte == 'a');
    Check(!Sys(fcntl, Fd, 1033, 4, 0, 0, 0));
    Check(AllocateRange(0, 8192, 1) == -1);
#undef AllocateRange
    Close(Fd);
    Fd = Sys(memfd_create, "executable", 18, 0, 0, 0, 0);
    Check(Fd >= 0 && !Sys(fcntl, Fd, 1033, 32, 0, 0, 0));
    Check(Sys(fcntl, Fd, 1034, 0, 0, 0, 0) == 62);
    Close(Fd);
    Print(1, "file allocation passed\n");
}

static void
TestSealedBuffers(void)
{
    int Fd[192], i, Value;
    for (i = 0; i < 192; ++i)
    {
        Fd[i] = Sys(memfd_create, "sealed", 3, 0, 0, 0, 0);
        Check(Fd[i] >= 0 && !Sys(ftruncate, Fd[i], 4096, 0, 0, 0, 0));
        Check(!Sys(fcntl, Fd[i], 1033, 6, 0, 0, 0));
        Check(Write(Fd[i], &i, sizeof(i)) == sizeof(i));
    }
    while (i--)
    {
        Check(Sys(pread64, Fd[i], &Value, sizeof(Value), 0, 0, 0) == sizeof(Value) && Value == i);
        Close(Fd[i]);
    }
    Print(1, "sealed buffers passed\n");
}

static void
TestReopen(void)
{
    char Path[32] = "/proc/self/fd/", Digits[12], Byte;
    int Fd = Sys(memfd_create, "region", 2, 0, 0, 0, 0), Other, Index = 14, Count = 0;

    Check(Fd >= 0 && Write(Fd, "ab", 2) == 2);
    Other = Fd;
    do
    {
        Digits[Count++] = '0' + Other % 10;
        Other /= 10;
    } while (Other);
    while (Count)
        Path[Index++] = Digits[--Count];
    Other = Sys(openat, -100, Path, O_RDONLY | O_CLOEXEC, 0, 0, 0);
    Check(Other >= 0 && !(Sys(fcntl, Other, F_GETFL, 0, 0, 0, 0) & O_ACCMODE));
    Check(Write(Other, "x", 1) == -9 && Read(Other, &Byte, 1) == 1 && Byte == 'a');
    Check(Write(Fd, "c", 1) == 1 && !Sys(fcntl, Fd, 1033, 4, 0, 0, 0));
    Close(Fd);
    Check(Sys(fcntl, Other, 1034, 0, 0, 0, 0) == 4);
    Check(Read(Other, &Byte, 1) == 1 && Byte == 'b');
    Check(Read(Other, &Byte, 1) == 1 && Byte == 'c');
    Close(Other);
    Print(1, "memfd reopen passed\n");
}

static void
TestResize(void)
{
    int Fd = Sys(memfd_create, "pool", 2, 0, 0, 0, 0);
    int *Data, *Alias, *Target, Child;
    unsigned Size = 16 << 20;

    Check(Fd >= 0 && !Sys(ftruncate, Fd, 4096, 0, 0, 0, 0));
    Data = Map(Fd, 4096, 0, 3, MAP_SHARED);
    Data[0] = 123;
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Check(!Sys(ftruncate, Fd, Size, 0, 0, 0, 0));
        Alias = Map(Fd, Size, 0, 3, MAP_SHARED);
        Alias[Size / 4 - 1] = 456;
        Exit(0);
    }
    Join(Child);
    Data = (int *)Sys(mremap, Data, 4096, Size, 1, 0, 0);
    Check((__UINTPTR_TYPE__)Data < (__UINTPTR_TYPE__)-4095 && Data[0] == 123 && Data[Size / 4 - 1] == 456);
    Target = Map(-1, Size, 0, 3, MAP_PRIVATE | MAP_ANONYMOUS);
    Check(Sys(mremap, Data, Size, Size, 3, Target, 0) == (word)Target);
    Alias = Map(Fd, Size, 0, 3, MAP_SHARED);
    Target[1] = 789;
    Check(Alias[1] == 789 && Target[0] == 123);
    Check(!Sys(munmap, Alias, Size, 0, 0, 0, 0));
    Check(!Sys(munmap, Target, Size, 0, 0, 0, 0));
    Check(!Sys(ftruncate, Fd, 4096, 0, 0, 0, 0) && !Sys(ftruncate, Fd, Size, 0, 0, 0, 0));
    Alias = Map(Fd, Size, 0, 3, MAP_SHARED);
    Check(!Alias[Size / 4 - 1] && Alias[1] == 789);
    Check(!Sys(munmap, Alias, Size, 0, 0, 0, 0));
    Check(!Sys(fcntl, Fd, 1033, 15, 0, 0, 0));
    Check(Sys(ftruncate, Fd, Size + 4096, 0, 0, 0, 0) == -1);
    Check(Sys(ftruncate, Fd, 0, 0, 0, 0, 0) == -1);
    Check(Sys(fcntl, Fd, 1033, 8, 0, 0, 0) == -1);
    Close(Fd);

    Fd = Sys(openat, -100, "lx-pool", O_CREAT | O_EXCL | O_RDWR, 0600, 0, 0);
    Check(Fd >= 0 && !Sys(ftruncate, Fd, 131072, 0, 0, 0, 0));
    Data = Map(Fd, 65536, 0, 3, MAP_SHARED);
    Alias = Map(Fd, 131072, 0, 3, MAP_SHARED);
    Close(Fd);
    Data[0] = 11;
    Alias[20000] = 22;
    Data = (int *)Sys(mremap, Data, 65536, 131072, 1, 0, 0);
    Check((__UINTPTR_TYPE__)Data < (__UINTPTR_TYPE__)-4095 && Data[0] == 11 && Data[20000] == 22);
    Data[20000] = 33;
    Check(Alias[20000] == 33);
    Check(!Sys(munmap, Data, 131072, 0, 0, 0, 0));
    Check(!Sys(munmap, Alias, 131072, 0, 0, 0, 0));
    Check(!Sys(unlinkat, -100, "lx-pool", 0, 0, 0, 0));
    Print(1, "shared resize ABI passed\n");
}

static void
TestSenderExit(int Type)
{
    int S[2], Pipe[2], Other[2], Child, Size, Cred[3], Self;
    char Byte = 'P';
    Vector Io = {(word)&Byte, 1};
    Control Rights = {sizeof(word) + 20, 1, 1, {0}};
    Message Msg = {0, 0, &Io, 1, &Rights, sizeof(Rights), 0};

    Pair(Type | O_NONBLOCK, S);
    Pair(1, Other);
    Check(!Sys(pipe2, Pipe, 0, 0, 0, 0, 0));
    Self = Sys(getpid, 0, 0, 0, 0, 0, 0);
    Check(Sys(recvmsg, S[0], &Msg, 64, 0, 0, 0) == -11);
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Close(S[0]);
        Rights.Fd[0] = Sys(memfd_create, "transfer", 0, 0, 0, 0, 0);
        Rights.Fd[1] = Pipe[1];
        Rights.Fd[2] = Other[1];
        Msg.Size = Rights.Size;
        Check(Write(Rights.Fd[0], "m", 1) == 1);
        Check(Sys(sendmsg, S[1], &Msg, 64, 0, 0, 0) == 1);
        Exit(0);
    }
    Close(S[1]);
    Close(Pipe[1]);
    Close(Other[1]);
    Join(Child);
    Size = sizeof(Cred);
    Check(!Sys(getsockopt, S[0], 1, 17, Cred, &Size, 0) && Cred[0] == Self && Size == sizeof(Cred));
#ifdef __i386__
    Check(Cred[1] == Sys(getuid32, 0, 0, 0, 0, 0, 0) && Cred[2] == Sys(getgid32, 0, 0, 0, 0, 0, 0));
#else
    Check(Cred[1] == Sys(getuid, 0, 0, 0, 0, 0, 0) && Cred[2] == Sys(getgid, 0, 0, 0, 0, 0, 0));
#endif
    Check(Sys(recvmsg, S[0], &Msg, 0x40000040, 0, 0, 0) == 1 && !(Msg.Flags & 8));
    Check(Sys(fcntl, Rights.Fd[0], 1, 0, 0, 0, 0) == 1);
    Check(Sys(pread64, Rights.Fd[0], &Byte, 1, 0, 0, 0) == 1 && Byte == 'm');
    Check(Write(Rights.Fd[1], "p", 1) == 1 && Read(Pipe[0], &Byte, 1) == 1 && Byte == 'p');
    Check(Write(Rights.Fd[2], "s", 1) == 1 && Read(Other[0], &Byte, 1) == 1 && Byte == 's');
    Close(Rights.Fd[0]);
    Close(Rights.Fd[1]);
    Close(Rights.Fd[2]);
    Close(S[0]);
    Close(Pipe[0]);
    Close(Other[0]);
}

void
TestIpc(word *StackBase)
{
    static Address Path = {1, "lx-test.sock"}, Abstract = {1, "\0lx-test"};

    if (StackBase[0] == 2)
        AfterExec();
    TestRuntimeFiles();
    TestNested();
    TestAllocate();
    TestSealedBuffers();
    TestReopen();
    TestResize();
    TestSenderExit(1);
    TestSenderExit(2);
    TestSenderExit(5);
    Print(1, "sender exit ABI passed\n");
    TestThreads();
    TestManyTimers();
    TestEvents();
    TestExec((const char *)StackBase[1]);
    TestCredentials();
    TestRights(1, (const char *)StackBase[1]);
    TestRights(2, (const char *)StackBase[1]);
    Print(1, "rights ABI passed\n");
    TestAddress(1, &Path);
    TestAddress(2, &Abstract);
    TestAddress(5, &Abstract);
    Print(1, "socket ABI passed\n");
    Exit(0);
}

#ifdef __ia64__
__asm__(".text\n.global _start\n.proc _start\n_start:\n"
        "alloc r2=ar.pfs,0,0,1,0\nmovl r3=@gprel(1f)\n.align 16\n"
        "1: mov r14=ip;;\nsub gp=r14,r3\nadds out0=16,sp\n"
        "br.call.sptk.many b0=TestIpc\n.endp _start");
#elif defined(__aarch64__)
__asm__(".globl _start\n_start: mov x0,sp; bl TestIpc");
#elif defined(__x86_64__)
__asm__(".globl _start\n_start: mov %rsp,%rdi; call TestIpc");
#else
__asm__(".globl _start\n_start: mov %esp,%eax; sub $12,%esp; push %eax; call TestIpc");
#endif
