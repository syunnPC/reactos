/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Linux i386 and x86-64 system call ABI
 */

#ifdef __x86_64__
#include <asm/unistd_64.h>
#define MAP_CALL __NR_mmap
#define UID_CALL __NR_getuid
#define GROUPS_CALL __NR_getgroups
#define RESUID_CALL __NR_getresuid
#define RESGID_CALL __NR_getresgid
#else
#include <asm/unistd_32.h>
#define MAP_CALL __NR_mmap2
#define UID_CALL __NR_getuid32
#define GROUPS_CALL __NR_getgroups32
#define RESUID_CALL __NR_getresuid32
#define RESGID_CALL __NR_getresgid32
#endif

extern int
CheckRegisters(void);
extern long
Invoke(long, long, long, long, long, long, long);
#define Call(n, a, b, c) Invoke(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define CheckValue(test) do { if (!(test)) return __LINE__; } while (0)

static __attribute__((noinline)) int
CheckStack(void)
{
    volatile unsigned char Frame[64 * 1024];

    Frame[0] = 0x5a;
    Frame[sizeof(Frame) - 1] = 0xa5;
    return Call(__NR_getpid, 0, 0, 0) > 0 && Frame[0] == 0x5a && Frame[sizeof(Frame) - 1] == 0xa5;
}

int
Check(long *Stack)
{
    long *Aux = Stack + 2 + *Stack;
    char *Arg = (char *)Stack[1], *Exec = 0;
    unsigned int Id[3];
    long Gid = -1, Groups;
    long Fd;
    unsigned int Futex = 1;
    long Time[2], Base, Value, Uid = -1, Marker = 0x13579bdf;
    volatile long *Map;
    char Data[16];
    const char Text[] = "linuxabi passed\n";

    while (*Aux++)
    {
    }
    for (; *Aux; Aux += 2)
    {
        if (*Aux == 11)
            Uid = Aux[1];
        if (*Aux == 13)
            Gid = Aux[1];
        if (*Aux == 31)
            Exec = (char *)Aux[1];
    }
    CheckValue(Exec && *Exec);
    Fd = Call(__NR_open, Exec, 0, 0);
    CheckValue(Fd >= 0 && Call(__NR_close, Fd, 0, 0) == 0);
    if (*Stack == 2)
    {
        CheckValue(*Arg == '/' && ((char *)Stack[2])[1] == '\\');
        Fd = Call(__NR_open, Arg, 0, 0);
        CheckValue(Fd >= 0 && Call(__NR_close, Fd, 0, 0) == 0);
    }
    CheckValue(Uid >= 0 && Call(UID_CALL, 0, 0, 0) == Uid);
    CheckValue(Call(RESUID_CALL, Id, Id + 1, Id + 2) == 0);
    CheckValue(Id[0] == Uid && Id[1] == Uid && Id[2] == Uid);
    CheckValue(Call(RESGID_CALL, Id, Id + 1, Id + 2) == 0);
    CheckValue(Id[0] == Gid && Id[1] == Gid && Id[2] == Gid);
    CheckValue(Call(GROUPS_CALL, -1, 0, 0) == -22);
    Groups = Call(GROUPS_CALL, 0, 0, 0);
    CheckValue(Groups >= 0);
    if (Groups > 1)
        CheckValue(Call(GROUPS_CALL, Groups - 1, Id, 0) == -22);
    if (Groups > 0)
        CheckValue(Call(GROUPS_CALL, Groups, 1, 0) == -14);
    CheckValue(CheckRegisters());
    CheckValue(CheckStack());
    CheckValue(Call(__NR_getpid, 0, 0, 0) > 0);
    CheckValue(Call(__NR_gettid, 0, 0, 0) > 0);
    CheckValue(Call(-1, 0, 0, 0) == -38);
    CheckValue(Call(__NR_futex, &Futex, 128, 0) == -11); /* FUTEX_WAIT_PRIVATE */
    CheckValue(Call(__NR_futex, &Futex, 129, 1) == 0); /* FUTEX_WAKE_PRIVATE */
#ifdef __i386__
    CheckValue(Call(__NR_futex_time64, &Futex, 128, 0) == -11);
#endif
    CheckValue(Call(__NR_write, -1, Text, 1) == -9);
    CheckValue(Call(__NR_clock_gettime, 0, 1, 0) == -14);
    CheckValue(Call(__NR_clock_gettime, 1, Time, 0) == 0);
    CheckValue(Time[0] >= 0 && (unsigned long)Time[1] < 1000000000);
    CheckValue(Call(__NR_clock_gettime, 2, Time, 0) == 0 && Time[0] >= 0);
    CheckValue(Call(__NR_clock_gettime, 3, Time, 0) == 0 && Time[0] >= 0);
    CheckValue(Call(__NR_getrandom, Data, sizeof(Data), 0) == sizeof(Data));
    Map = (void *)Invoke(MAP_CALL, 0, 8192, 3, 0x22, -1, 0);
    CheckValue((unsigned long)Map < (unsigned long)-4095 && !((long)Map & 4095));
    CheckValue(!Map[0] && !Map[800]);
    Map[0] = Marker;
    CheckValue(Call(__NR_mprotect, Map, 4096, 1) == 0 && Map[0] == Marker);
    CheckValue(Call(__NR_munmap, Map, 8192, 0) == 0);
    Base = Call(__NR_brk, 0, 0, 0);
    CheckValue(Base > 0 && Call(__NR_brk, Base + 8193, 0, 0) == Base + 8193);
    *(volatile char *)(Base + 8192) = 3;
    CheckValue(Call(__NR_brk, Base, 0, 0) == Base);
#ifdef __x86_64__
    CheckValue(Call(__NR_arch_prctl, 0x1002, &Marker, 0) == 0);
    CheckValue(Call(__NR_arch_prctl, 0x1003, &Value, 0) == 0 && Value == (long)&Marker);
    __asm__ volatile("mov %%fs:0,%0" : "=r"(Value));
#else
    long Desc[] = {-1, (long)&Marker, 0xfffff, 0x51};
    CheckValue(Call(__NR_set_thread_area, Desc, 0, 0) == 0);
    __asm__ volatile("mov %w0,%%gs" :: "r"((Desc[0] << 3) | 3));
    CheckValue(Call(__NR_sched_yield, 0, 0, 0) == 0);
    __asm__ volatile("mov %%gs:0,%0" : "=r"(Value));
#endif
    CheckValue(Value == Marker);
    CheckValue(Call(__NR_write, 1, Text, sizeof(Text) - 1) == sizeof(Text) - 1);
    return 0;
}
