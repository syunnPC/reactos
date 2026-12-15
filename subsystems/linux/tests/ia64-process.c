/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux IA-64 process, register stack and TLS regression test
 */

#define _GNU_SOURCE
#include <sched.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

extern int
__clone2(int (*)(void *), void *, size_t, int, void *, ...);

static unsigned char Stack[512 * 1024] __attribute__((aligned(8192)));
static __thread volatile int Local = 43;
static volatile int ChildTid;
static volatile sig_atomic_t Signal;

static void
ChildSignal(int Number)
{
    if (Local == 43 && getpid() > 0)
        Signal = Number;
}

static int __attribute__((noinline))
Recurse(int Depth)
{
    int Pid = getpid(), Result;

    if (!Depth)
    {
        int Child = fork(), Status;
        if (Child < 0)
            return 1;
        if (!Child)
            _exit(37);
        if (waitpid(Child, &Status, 0) != Child || Status != (37 << 8))
            return 2;
        return Signal == SIGCHLD ? 0 : 3;
    }
    Result = Recurse(Depth - 1);
    return getpid() == Pid ? Result : 4;
}

static int
ChildMain(void *Argument)
{
    unsigned char *Bsp, *Sp;

    __asm__ volatile("mov %0=ar.bsp;; mov %1=sp" : "=r"(Bsp), "=r"(Sp));
    if (Bsp < Stack || Sp <= Bsp || Sp >= Stack + sizeof(Stack))
        return 5;
    if (Argument != Stack || Local != 43 || ChildTid != getpid())
        return 6;
    return Recurse(1200);
}

int
main(void)
{
    struct sigaction Action = {.sa_handler = ChildSignal};
    int Child, Status, ParentTid = 0;
    void *Tls;

    if (sigaction(SIGCHLD, &Action, NULL))
        return 7;
    __asm__ volatile("mov %0=r13" : "=r"(Tls));
    /* Cross an RNAT collection immediately after the first stacked register. */
    Child = __clone2(
        ChildMain, Stack + 0x1f0, sizeof(Stack) - 0x1f0,
        SIGCHLD | CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_SETTID, Stack, &ParentTid, Tls, &ChildTid);
    if (Child < 0 || ParentTid != Child || ChildTid != 0)
        return 8;
    if (waitpid(Child, &Status, 0) != Child || !WIFEXITED(Status))
        return 9;
    if (Signal != SIGCHLD || Local != 43)
        return 10;
    return WEXITSTATUS(Status);
}
