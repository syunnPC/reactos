/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding Linux futex and shared mapping tests
 */

#include <asm/unistd.h>
#include <linux/futex.h>
#include <linux/mman.h>
#include <linux/fcntl.h>

typedef __INTPTR_TYPE__ word;

static word __attribute__((noinline))
Call(word Number, word A, word B, word C, word D, word E, word F)
{
#ifdef __x86_64__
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

#define Sys(Name, A, B, C, D, E, F) \
    Call(__NR_##Name, (word)(A), (word)(B), (word)(C), (word)(D), (word)(E), (word)(F))
#define Stringify_(x) #x
#define Stringify(x) Stringify_(x)
#define Print(Fd, S) Sys(write, Fd, S, sizeof(S) - 1, 0, 0, 0)
#define Exit(Code) Sys(exit_group, Code, 0, 0, 0, 0, 0)
#define Check(Test) do { if (!(Test)) { \
    Print(2, "futex failure at " Stringify(__LINE__) "\n"); Exit(1); } } while (0)
#define Futex(A, B, C, D, E, F) Sys(futex, A, B, C, D, E, F)
#define Wake(A, Count) Futex(A, FUTEX_WAKE, Count, 0, 0, 0)
#define Fork() Sys(fork, 0, 0, 0, 0, 0, 0)

static const word Timeout[] = {5, 0};

static void
Join(word Child)
{
    int Status;
    Check(Sys(wait4, Child, &Status, 0, 0, 0, 0) == Child && !Status);
}

static void
Clock(int Id, word *Time)
{
    Check(Sys(clock_gettime, Id, Time, 0, 0, 0, 0) == 0);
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

static void
TestWait(void)
{
    int Value = 42, Other = -5, Id;
    word Delay[] = {0, 30000000}, Now[2], End[2];
    int *ReadOnly;
    int Op;

    Check(Futex(&Value, FUTEX_WAIT_PRIVATE, 41, 0, 0, 0) == -11);
    Check(Futex(&Value, FUTEX_WAIT, 42, 1, 0, 0) == -14);
    Check(Futex(0, FUTEX_WAIT_PRIVATE, 0, 0, 0, 0) == -14);
    Check(Futex((char *)&Value + 1, FUTEX_WAKE, 1, 0, 0, 0) == -22);
    Check(Futex(&Value, FUTEX_WAIT_BITSET, 42, 0, 0, 0) == -22);
    Check(Futex(&Value, FUTEX_WAKE_BITSET_PRIVATE, 1, 0, 0, 0) == -22);
    Check(Futex(&Value, FUTEX_WAKE | FUTEX_CLOCK_REALTIME, 1, 0, 0, 0) == -38);
    Check(Futex(&Value, FUTEX_WAKE_PRIVATE, 1, 1, 1, 0) == 0);
    Check(Futex(&Value, FUTEX_CMP_REQUEUE, 1, 1, &Other, 41) == -11);
    Check(Futex(&Value, FUTEX_REQUEUE, 1, -1, &Other, 0) == -22);
    Check(
        Futex(&Value, FUTEX_WAKE_OP_PRIVATE, 1, 1, &Other, FUTEX_OP(FUTEX_OP_ADD, -3, FUTEX_OP_CMP_LT, 0)) == 0 &&
        Other == -8);
    /* An unknown comparison is rejected after the atomic operation. */
    Check(Futex(&Value, FUTEX_WAKE_OP_PRIVATE, 1, 1, &Other, FUTEX_OP(5, 1, FUTEX_OP_CMP_EQ, 0)) == -38 && Other == -8);
    Check(Futex(&Value, FUTEX_WAKE_OP_PRIVATE, 1, 1, &Other, FUTEX_OP(FUTEX_OP_ADD, 1, 6, 0)) == -38 && Other == -7);

    ReadOnly = Map(-1, 4096, 0, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS);
    Check(Futex(&Value, FUTEX_WAKE_OP_PRIVATE, 1, 1, ReadOnly, FUTEX_OP(FUTEX_OP_SET, 1, FUTEX_OP_CMP_EQ, 0)) == -14);
    Check(!Sys(munmap, ReadOnly, 4096, 0, 0, 0, 0));

    Clock(1, Now);
    Check(Futex(&Value, FUTEX_WAIT_PRIVATE, 42, Delay, 0, 0) == -110);
    Clock(1, End);
    Check((End[0] - Now[0]) * 1000000000 + End[1] - Now[1] >= Delay[1]);
    Delay[1] = 1000000000;
    Check(Futex(&Value, FUTEX_WAIT, 42, Delay, 0, 0) == -22);
    for (Id = 0; Id <= 1; ++Id)
    {
        Op = FUTEX_WAIT_BITSET_PRIVATE | (Id ? 0 : FUTEX_CLOCK_REALTIME);
        Clock(Id, End);
        End[1] += 30000000;
        if (End[1] >= 1000000000)
        {
            ++End[0];
            End[1] -= 1000000000;
        }
        Check(Futex(&Value, Op, 42, End, 0, 1) == -110);
        Clock(Id, Now);
        Check(Now[0] > End[0] || (Now[0] == End[0] && Now[1] >= End[1]));
    }
#ifdef __NR_futex_time64
    {
        long long Wide[] = {0, 20000000};
        Check(Sys(futex_time64, &Value, FUTEX_WAIT, 42, Wide, 0, 0) == -110);
        Wide[0] = 0x100000000LL;
        Check(Sys(futex_time64, &Value, FUTEX_WAIT_BITSET, 0, Wide, 0, 1) == -11);
    }
#endif
}

static void
WaitUntil(int *Value, int Expected)
{
    int Old;
    word Result;

    while ((Old = __atomic_load_n(Value, __ATOMIC_ACQUIRE)) != Expected)
    {
        Result = Futex(Value, FUTEX_WAIT, Old, Timeout, 0, 0);
        Check(!Result || Result == -11);
    }
}

static void
Post(int *Value, int New)
{
    __atomic_store_n(Value, New, __ATOMIC_RELEASE);
    Check(Wake(Value, 1) >= 0);
}

static void
TestShared(int *Reader, int *Writer)
{
    word Child, Result, End[2], Now[2];
    int i;

    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        for (i = 1; i <= 64; ++i)
        {
            WaitUntil(Reader, 2 * i - 1);
            Post(Reader, 2 * i);
        }
        Exit(0);
    }
    for (i = 1; i <= 64; ++i)
    {
        Post(Writer, 2 * i - 1);
        WaitUntil(Writer, 2 * i);
    }
    Join(Child);
    for (i = 1; i <= 2; ++i)
    {
        Child = Fork();
        Check(Child >= 0);
        if (!Child)
        {
            Clock(1, End);
            End[0] += 5;
            Check(!Futex(Reader, FUTEX_WAIT_BITSET, 128, End, 0, i));
            Exit(0);
        }
        Clock(1, End);
        End[0] += 5;
        do
        {
            Check(!Futex(Writer, FUTEX_WAKE_PRIVATE, 1, 0, 0, 0));
            Check(!Futex(Writer, FUTEX_WAKE_BITSET, 1, 0, 0, 4));
            Result = Futex(Writer, FUTEX_CMP_REQUEUE, 0, 1, Writer + 1, 128);
            Clock(1, Now);
            Check(Result >= 0 && Now[0] <= End[0]);
        } while (!Result);
        Check(Result == 1 && !Wake(Writer, 1));
        if (i == 1)
            Check(Futex(Writer + 1, FUTEX_WAKE_BITSET, 1, 0, 0, 1) == 1);
        else
        {
            Check(Futex(Writer, FUTEX_WAKE_OP, 1, 1, Writer + 1, FUTEX_OP(FUTEX_OP_SET, -1, FUTEX_OP_CMP_LT, 0)) == 0);
            Check(Futex(Writer, FUTEX_WAKE_OP, 1, 1, Writer + 1, FUTEX_OP(FUTEX_OP_SET, 3, FUTEX_OP_CMP_EQ, -1)) == 1);
        }
        Join(Child);
        Check(!Wake(Writer + 1, 1));
    }
}

static void
TestContention(int *Words)
{
    word Child[3], End[2], Now[2], Result;
    int i, Moved = 0;

    for (i = 0; i < 3; ++i)
    {
        Child[i] = Fork();
        Check(Child[i] >= 0);
        if (!Child[i])
        {
#ifdef __NR_futex_time64
            long long Wide[] = {5, 0};
            Check(!Sys(futex_time64, Words, FUTEX_WAIT, 0, Wide, 0, 0));
#else
            Check(!Futex(Words, FUTEX_WAIT, 0, Timeout, 0, 0));
#endif
            Exit(0);
        }
    }

    Clock(1, End);
    End[0] += 5;
    while (Moved < 3)
    {
        Result = Futex(Words, FUTEX_REQUEUE, 0, 3, Words + 1, 0);
        Clock(1, Now);
        Check(Result >= 0 && Now[0] <= End[0]);
        Moved += Result;
    }
    Check(!Wake(Words, 3));
    Check(Futex(Words + 1, FUTEX_CMP_REQUEUE, 1, 2, Words, 0) == 3);
    Check(!Wake(Words + 1, 3));
    Check(Wake(Words, 1) == 1);
    Check(Wake(Words, 3) == 1);
    Check(!Wake(Words, 1));
    for (i = 0; i < 3; ++i)
        Join(Child[i]);
}

static void
TestTimeoutRace(int *Words)
{
    const word Delay[] = {0, 20000000};
    word Child, Result;
    int i;

    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        for (i = 1; i <= 8; ++i)
        {
            Post(Words + 1, i);
            Result = Futex(Words, FUTEX_WAIT, 0, Delay, 0, 0);
            Check(!Result || Result == -110);
            Post(Words + 2, Result ? -i : i);
            WaitUntil(Words + 3, i);
        }
        Exit(0);
    }
    for (i = 1; i <= 8; ++i)
    {
        WaitUntil(Words + 1, i);
        if (i & 1)
            Check(!Sys(nanosleep, Delay, 0, 0, 0, 0, 0));
        Result = Wake(Words, 1);
        Check(Result == 0 || Result == 1);
        WaitUntil(Words + 2, Result ? i : -i);
        Check(!Wake(Words, 1));
        Post(Words + 3, i);
    }
    Join(Child);
}

static void
TestFile(void)
{
    const char Name[] = "./lxftest.tmp";
    static char Data[8192];
    int *First, *Second;
    word Fd;

    Fd = Sys(openat, AT_FDCWD, Name, O_RDWR | O_CREAT | O_EXCL, 0600, 0, 0);
    Check(Fd >= 0);
    Check(Sys(write, Fd, Data, sizeof(Data), 0, 0, 0) == sizeof(Data));
    First = Map(Fd, 8192, 0, PROT_READ | PROT_WRITE, MAP_SHARED);
    Second = Map(Fd, 4096, 4096, PROT_READ | PROT_WRITE, MAP_SHARED);
    Check(!Sys(close, Fd, 0, 0, 0, 0, 0));
    TestShared(First + 1024, Second);
    Check(!Sys(munmap, First, 8192, 0, 0, 0, 0));
    Check(!Sys(munmap, Second, 4096, 0, 0, 0, 0));
    Check(!Sys(unlinkat, AT_FDCWD, Name, 0, 0, 0, 0));
}

void
TestFutex(void)
{
    int *Shared;

    TestWait();
    Shared = Map(-1, 4096, 0, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS);
    TestShared(Shared, Shared);
    TestContention(Shared + 2);
    TestTimeoutRace(Shared + 4);
    Check(!Sys(munmap, Shared, 4096, 0, 0, 0, 0));
    TestFile();
    Print(1, "futex ABI passed\n");
    Exit(0);
}

__asm__(".globl _start\n_start: call TestFutex");
