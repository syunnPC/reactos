/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding Linux process ABI regression test
 */

#include <asm/unistd.h>
#include <linux/sched.h>

typedef __INTPTR_TYPE__ word;

static inline __attribute__((always_inline)) word
Call(word Number, word A, word B, word C, word D, word E)
{
#ifdef __x86_64__
    register word R10 __asm__("r10") = D;
    register word R8 __asm__("r8") = E;
    __asm__ volatile("syscall" : "+a"(Number)
                     : "D"(A), "S"(B), "d"(C), "r"(R10), "r"(R8)
                     : "rcx", "r11", "memory", "cc");
#else
    __asm__ volatile("int $0x80" : "+a"(Number)
                     : "b"(A), "c"(B), "d"(C), "S"(D), "D"(E)
                     : "memory", "cc");
#endif
    return Number;
}

#define Sys(Name, A, B, C, D, E) Call(__NR_##Name, (word)(A), (word)(B), (word)(C), (word)(D), (word)(E))
#define Stringify_(x) #x
#define Stringify(x) Stringify_(x)
#define Check(Test) do { if (!(Test)) { \
    static const char Error[] = "process failure at " Stringify(__LINE__) "\n"; \
    Sys(write, 2, Error, sizeof(Error) - 1, 0, 0); \
    Sys(exit_group, 1, 0, 0, 0, 0); } } while (0)
#define Pid() Sys(getpid, 0, 0, 0, 0, 0)
#define Parent() Sys(getppid, 0, 0, 0, 0, 0)
#define Wait(Id, Code, Options) Sys(wait4, Id, Code, Options, 0, 0)

static int
Equal(const char *Left, const char *Right)
{
    while (*Left && *Left == *Right)
    {
        ++Left;
        ++Right;
    }
    return *Left == *Right;
}

static void
TestFork(void)
{
    word Child, Self = Pid(), Usage[18];
    int Fd[2], Code;
    char Byte;

    Check(Self > 0 && Sys(gettid, 0, 0, 0, 0, 0) == Self);
    Check(Wait(-1, &Code, 1) == -10);
    Check(Sys(pipe2, Fd, 0, 0, 0, 0) == 0);
    Child = Sys(fork, 0, 0, 0, 0, 0);
    if (!Child)
    {
        Check(Pid() != Self && Parent() == Self);
        Check(Sys(close, Fd[1], 0, 0, 0, 0) == 0);
        Check(Sys(read, Fd[0], &Byte, 1, 0, 0) == 1 && Byte == 'x');
        Sys(exit, 293, 0, 0, 0, 0);
    }
    Check(Child > 0 && Wait(Child, &Code, 1) == 0);
    Check(Sys(close, Fd[0], 0, 0, 0, 0) == 0);
    Check(Sys(write, Fd[1], "x", 1, 0, 0) == 1);
    Check(Sys(close, Fd[1], 0, 0, 0, 0) == 0);
    Check(Sys(wait4, -1, &Code, 0, Usage, 0) == Child && Code == (37 << 8));
    Check(Usage[1] >= 0 && Usage[1] < 1000000);
    Check(Wait(Child, &Code, 0) == -10);
}

static void
TestClone(void)
{
    static char Stack[65536] __attribute__((aligned(16)));
    int ParentTid = 0, ChildTid = 0, Code;
    word Child;
    word Flags = CLONE_PARENT_SETTID | CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID | 17;

#ifdef __x86_64__
    Child = Sys(clone, Flags, 0, &ParentTid, &ChildTid, 0);
#else
    Child = Sys(clone, Flags, 0, &ParentTid, 0, &ChildTid);
#endif
    if (!Child)
    {
        Check(Pid() == ChildTid && !ParentTid);
        Sys(exit_group, 42, 0, 0, 0, 0);
    }
    Check(Child > 0 && ParentTid == Child && !ChildTid);
#ifdef __i386__
    Check(Sys(waitpid, Child, &Code, 0, 0, 0) == Child && Code == (42 << 8));
#else
    Check(Wait(Child, &Code, 0) == Child && Code == (42 << 8));
#endif

    Child = Sys(clone, 0, 0, 0, 0, 0);
    if (!Child)
        Sys(exit_group, 19, 0, 0, 0, 0);
    Check(Child > 0 && Wait(Child, &Code, 1) == -10);
    Check(Wait(Child, &Code, 0x80000000U) == Child && Code == (19 << 8));

    /* The child cannot return through the caller's C stack frame. */
    Child = __NR_clone;
#ifdef __x86_64__
    __asm__ volatile("syscall; test %%rax, %%rax; jnz 1f; "
                     "cmp %%rsi, %%rsp; sete %%dil; mov $60, %%eax; syscall; 1:"
                     : "+a"(Child) : "D"(17), "S"(Stack + sizeof(Stack))
                     : "rcx", "r11", "memory", "cc");
#else
    __asm__ volatile("int $0x80; test %%eax, %%eax; jnz 1f; "
                     "cmp %%ecx, %%esp; sete %%bl; mov $1, %%eax; int $0x80; 1:"
                     : "+a"(Child) : "b"(17), "c"(Stack + sizeof(Stack))
                     : "memory", "cc");
#endif
    Check(Child > 0 && Wait(Child, &Code, 0) == Child && Code == (1 << 8));
}

static void
TestExec(void)
{
    static const char *Args[] = {"after exec", "", "a \"b\"\\", 0, 0};
    static const char *Env[] = {"VAR=hello world", "EMPTY=", 0};
    int Fd[2], Code;
    word Child, Id[2], Length, i;
    static const char Suffix[] = "/lxproc";
    static char Name[4096], Previous[4096];

    Check(Sys(execve, "./missing", Args, Env, 0, 0) == -2);
    Check(Sys(execve, "./lxproc", 1, Env, 0, 0) == -14);
    Check(Sys(pipe2, Fd, 02000000, 0, 0, 0) == 0);
    Length = Sys(getcwd, Name, sizeof(Name), 0, 0, 0);
    Check(Length > 0 && Length + sizeof(Suffix) <= sizeof(Name));
    for (i = 0; i < (word)sizeof(Suffix); ++i)
        Name[Length - 1 + i] = Suffix[i];
    Check(Sys(chdir, "..", 0, 0, 0, 0) == 0);
    Check(Sys(getcwd, Previous, sizeof(Previous), 0, 0, 0) > 0);
    Args[3] = Previous;
    Child = Sys(vfork, 0, 0, 0, 0, 0);
    if (!Child)
    {
        Sys(dup2, Fd[0], 7, 0, 0, 0);
        Sys(dup3, Fd[1], 8, 02000000, 0, 0);
        Sys(execve, Name, Args, Env, 0, 0);
        Sys(exit, 127, 0, 0, 0, 0);
    }
    Check(Child > 0);
    Name[Length - 1] = 0;
    Check(Sys(chdir, Name, 0, 0, 0, 0) == 0);
    Id[0] = Child;
    Id[1] = Pid();
    Check(Sys(close, Fd[0], 0, 0, 0, 0) == 0);
    Check(Sys(write, Fd[1], Id, sizeof(Id), 0, 0) == sizeof(Id));
    Check(Sys(close, Fd[1], 0, 0, 0, 0) == 0);
    Check(Wait(Child, &Code, 0) == Child && Code == (73 << 8));
}

static volatile int Received;

static void
OnChild(int Signal)
{
    Received = Signal;
}

extern void
Restore(void);
#ifdef __x86_64__
__asm__(".text\nRestore: mov $" Stringify(__NR_rt_sigreturn) ", %eax; syscall");
#else
__asm__(".text\nRestore: pop %eax; mov $" Stringify(__NR_sigreturn) ", %eax; int $0x80");
#endif

static void
TestNotification(void)
{
    struct
    {
        void (*Handler)(int);
        word Flags;
        void (*Restorer)(void);
        unsigned Mask[2];
    } Action = {OnChild, 0x04000000, Restore, {0, 0}}, Previous;
    unsigned Block[2] = {1 << 16, 0}, Mask[2];
    int Code;
    word Child;

    Check(Sys(rt_sigaction, 17, &Action, &Previous, 8, 0) == 0);
    Check(Sys(rt_sigprocmask, 0, Block, Mask, 8, 0) == 0);
    Child = Sys(fork, 0, 0, 0, 0, 0);
    if (!Child)
        Sys(exit_group, 36, 0, 0, 0, 0);
    Check(Child > 0 && !Received);
    Check(Sys(rt_sigsuspend, Mask, 8, 0, 0, 0) == -4);
    Check(Received == 17 && Wait(Child, &Code, 0) == Child && Code == (36 << 8));
    Check(Sys(rt_sigprocmask, 2, Mask, 0, 8, 0) == 0);
    Received = 0;
    Child = Sys(fork, 0, 0, 0, 0, 0);
    if (!Child)
        Sys(exit_group, 38, 0, 0, 0, 0);
    Check(Child > 0 && Wait(Child, &Code, 0) == Child && Code == (38 << 8));
    Check(Received == 17);
    Action.Handler = (void (*)(int))1;
    Check(Sys(rt_sigaction, 17, &Action, 0, 8, 0) == 0);
    Child = Sys(fork, 0, 0, 0, 0, 0);
    if (!Child)
        Sys(exit_group, 41, 0, 0, 0, 0);
    Check(Child > 0 && Wait(Child, &Code, 0) == -10);
    Check(Sys(rt_sigaction, 17, &Previous, 0, 8, 0) == 0);
}

static void
TestChildOwnership(void)
{
    static const char *Args[] = {"reap", 0};
    word Child, Grandchild;
    int Code;

    Child = Sys(fork, 0, 0, 0, 0, 0);
    if (!Child)
    {
        Grandchild = Sys(fork, 0, 0, 0, 0, 0);
        if (!Grandchild)
        {
            Check(Wait(-1, &Code, 1) == -10);
            Sys(exit_group, 52, 0, 0, 0, 0);
        }
        Check(Grandchild > 0);
        Sys(execve, "./lxproc", Args, 0, 0, 0);
        Sys(exit_group, 127, 0, 0, 0, 0);
    }
    Check(Child > 0 && Wait(Child, &Code, 0) == Child && Code == (53 << 8));
    Check(Wait(-1, &Code, 1) == -10);
}

void
TestProcess(word *Stack)
{
    char **Args = (char **)(Stack + 1);
    char **Env = Args + Stack[0] + 1;

    if (Equal(Args[0], "after exec"))
    {
        word Id[2];

        static char Cwd[4096];

        Check(Stack[0] == 4 && !*Args[1] && Equal(Args[2], "a \"b\"\\"));
        Check(Env[0] && Equal(Env[0], "VAR=hello world"));
        Check(Env[1] && Equal(Env[1], "EMPTY=") && !Env[2]);
        Check(Sys(fcntl, 8, 1, 0, 0, 0) == -9);
        Check(Sys(read, 7, Id, sizeof(Id), 0, 0) == sizeof(Id));
        Check(Id[0] == Pid() && Id[1] == Parent());
        Check(Sys(read, 7, Id, 1, 0, 0) == 0);
        Check(Sys(getcwd, Cwd, sizeof(Cwd), 0, 0, 0) > 0 && Equal(Cwd, Args[3]));
        Sys(exit_group, 73, 0, 0, 0, 0);
    }
    if (Equal(Args[0], "reap"))
    {
        int Code;

        Check(!Env[0]);
        Check(Wait(-1, &Code, 0) > 0 && Code == (52 << 8));
        Sys(exit_group, 53, 0, 0, 0, 0);
    }
    TestFork();
    TestClone();
    TestExec();
    TestChildOwnership();
    TestNotification();
    Sys(write, 1, "process ABI passed\n", 19, 0, 0);
    Sys(exit_group, 0, 0, 0, 0, 0);
}

#ifdef __x86_64__
__asm__(".globl _start\n_start: mov %rsp, %rdi; call TestProcess");
#else
__asm__(".globl _start\n_start: mov %esp, %eax; sub $12, %esp; push %eax; call TestProcess");
#endif
