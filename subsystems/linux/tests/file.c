/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding Linux file ABI regression test
 */

#include <asm/unistd.h>

typedef __INTPTR_TYPE__ word;
typedef unsigned long long uint64;

static word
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
    static const char Error[] = "file failure at " Stringify(__LINE__) "\n"; \
    Sys(write, 2, Error, sizeof(Error) - 1, 0, 0); return 1; } } while (0)

static int
TestFiles(void)
{
    static const char Name[] = "\xe6\x97\xa5\xe6\x9c\xac.txt";
    struct
    {
        word Address, Length;
    } Vector[] = {{(word) "ab", 2}, {(word) "cde", 3}};
    struct
    {
        int Fd;
        short Events, Returned;
    } Poll;
    int Pipe[2], Available, Found = 0;
    char Buffer[64], Cwd[4096];
    uint64 Stat[32], Inode;
    word Dir, File, Copy, N, I, J, Length, Set;
    word Times[4] = {1700000000, 0, 1700000002, 0};
    word Timeout[2] = {0, 0};

    Check(Sys(getcwd, Cwd, sizeof(Cwd), 0, 0, 0) > 0);
    Check(Sys(mkdirat, -100, "lx-dir", 0755, 0, 0) == 0);
    Dir = Sys(openat, -100, "lx-dir", 0200000, 0, 0);
    Check(Dir >= 0);
    File = Sys(openat, Dir, Name, 0302 | 02000000, 0644, 0);
    Check(File >= 0);
    Check(Sys(openat, Dir, Name, 0302, 0644, 0) == -17);
    Check(Sys(fcntl, File, 1, 0, 0, 0) == 1);
    Copy = Sys(dup, File, 0, 0, 0, 0);
    Check(Copy >= 0 && Sys(fcntl, Copy, 1, 0, 0, 0) == 0);
    Check(Sys(writev, File, Vector, 2, 0, 0) == 5);
    Check(Sys(pread64, Copy, 1, 1, 0, 0) == -14);
    Check(Sys(pwrite64, Copy, 1, 1, 0, 0) == -14);
    Check(Sys(writev, File, 1, 1, 0, 0) == -14);
    Check(Sys(statx, Copy, "", 0x1000, 0x7ff, 1) == -14);
    Check(Sys(pread64, Copy, Buffer, 2, 1, 0) == 2 && Buffer[0] == 'b' && Buffer[1] == 'c');
    Check(Sys(lseek, File, 0, 1, 0, 0) == 5);
    Check(Sys(pwrite64, Copy, "A", 1, 0, 0) == 1);
    Check(Sys(lseek, Copy, 0, 0, 0, 0) == 0);
    Check(Sys(read, File, Buffer, sizeof(Buffer), 0, 0) == 5 && Buffer[0] == 'A');
    Check(Sys(close, File, 0, 0, 0, 0) == 0);
    Check(Sys(close, File, 0, 0, 0, 0) == -9);
    Check(Sys(ftruncate, Copy, 3, 0, 0, 0) == 0);
    Check(Sys(statx, Copy, "", 0x1000, 0x7ff, Stat) == 0 && Stat[5] == 3);
#ifdef __x86_64__
    Check(Sys(fstat, Copy, Stat, 0, 0, 0) == 0 && Stat[6] == 3);
#else
    Check(Sys(fstat64, Copy, Stat, 0, 0, 0) == 0 && *(unsigned int *)((char *)Stat + 44) == 3);
#endif
    Check(Sys(fcntl, Copy, 4, 02000, 0, 0) == 0);
    Check(Sys(lseek, Copy, 0, 0, 0, 0) == 0);
    Check(Sys(write, Copy, "d", 1, 0, 0) == 1);
    Check(Sys(lseek, Copy, 0, 2, 0, 0) == 4);
    Check(Sys(fstatfs, Copy, Stat, 0, 0, 0) == 0 && ((word *)Stat)[1] > 0);
    Check(Sys(utimensat, Dir, Name, Times, 0, 0) == 0);
    Check(Sys(statx, Dir, Name, 0, 0x7ff, Stat) == 0 && Stat[14] == 1700000002);
    Inode = Stat[4];
    Check(Sys(close, Copy, 0, 0, 0, 0) == 0);
    Check(Sys(openat, Dir, "missing", 0, 0, 0) == -2);
    Check(Sys(openat, -1, Name, 0, 0, 0) == -9);
    Check(Sys(openat, -1, "/dev/null", 1, 0, 0) == File);
    Check(Sys(write, File, "a", 1, 0, 0) == 1);
    Check(Sys(close, File, 0, 0, 0, 0) == 0);
    Check(Sys(getdents64, Dir, Buffer, 1, 0, 0) == -22);
    while ((N = Sys(getdents64, Dir, Buffer, 40, 0, 0)) > 0)
    {
        for (I = 0; I < N; I += Length)
        {
            Length = *(unsigned short *)(Buffer + I + 16);
            Check(Length >= 24 && I + Length <= N);
            for (J = 0; J < (word)sizeof(Name) && Buffer[I + 19 + J] == Name[J]; ++J)
                ;
            if (J == sizeof(Name))
            {
                Check(*(uint64 *)(Buffer + I) == Inode);
                ++Found;
            }
        }
    }
    Check(N == 0 && Found == 1);
    Check(Sys(lseek, Dir, 0, 0, 0, 0) == 0);
    Check(Sys(getdents64, Dir, Buffer, sizeof(Buffer), 0, 0) > 0);
    Check(Sys(fchdir, Dir, 0, 0, 0, 0) == 0);
    Check(Sys(renameat, Dir, Name, -100, "./new", 0) == 0);
    Check(Sys(chdir, Cwd, 0, 0, 0, 0) == 0);
    Check(Sys(unlinkat, Dir, "new", 0, 0, 0) == 0);
    Copy = Sys(fcntl, Dir, 1030, 80, 0, 0);
    Check(Copy >= 80 && Sys(fcntl, Copy, 1, 0, 0, 0) == 1);
    Check(Sys(close_range, Copy, Copy, 0, 0, 0) == 0);
    Check(Sys(close, Copy, 0, 0, 0, 0) == -9);
    Check(Sys(close, Dir, 0, 0, 0, 0) == 0);
    Check(Sys(unlinkat, -100, "lx-dir", 0x200, 0, 0) == 0);

    /* A mounted drive has a parent even when its DOS path is a volume root. */
    if (Sys(access, "/mnt/c", 0, 0, 0, 0) == 0)
    {
        Check(Sys(chdir, "/mnt/c", 0, 0, 0, 0) == 0);
        Check(Sys(chdir, "..", 0, 0, 0, 0) == 0);
        Check(Sys(getcwd, Buffer, sizeof(Buffer), 0, 0, 0) == 5);
        Check(Buffer[1] == 'm' && Buffer[2] == 'n' && Buffer[3] == 't');
        Dir = Sys(openat, -100, ".", 0200000, 0, 0);
        Check(Dir >= 0);
        Found = 0;
        while ((N = Sys(getdents64, Dir, Buffer, sizeof(Buffer), 0, 0)) > 0)
        {
            for (I = 0; I < N; I += Length)
            {
                Length = *(unsigned short *)(Buffer + I + 16);
                Check(Length >= 24 && I + Length <= N);
                if (Buffer[I + 19] == 'c' && !Buffer[I + 20])
                    ++Found;
            }
        }
        Check(N == 0 && Found == 1);
        File = Sys(openat, Dir, "c", 0200000, 0, 0);
        Check(File >= 0 && Sys(fchdir, File, 0, 0, 0, 0) == 0);
        Check(Sys(getcwd, Buffer, sizeof(Buffer), 0, 0, 0) == 7 && Buffer[5] == 'c');
        Check(Sys(fchdir, Dir, 0, 0, 0, 0) == 0);
        Check(Sys(chdir, "..", 0, 0, 0, 0) == 0);
        Check(Sys(getcwd, Buffer, sizeof(Buffer), 0, 0, 0) == 2);
        Check(Sys(chdir, Cwd, 0, 0, 0, 0) == 0);
        Check(Sys(close, File, 0, 0, 0, 0) == 0);
        Check(Sys(close, Dir, 0, 0, 0, 0) == 0);
    }

    Check(Sys(pipe2, Pipe, 04000 | 02000000, 0, 0, 0) == 0);
    Poll.Fd = Pipe[0];
    Poll.Events = 1;
    Check(Sys(poll, &Poll, 1, 0, 0, 0) == 0);
    Check(Sys(read, Pipe[0], Buffer, 1, 0, 0) == -11);
    Check(Sys(writev, Pipe[1], Vector, 2, 0, 0) == 5);
    Vector[0].Address = (word)Buffer;
    Vector[1].Address = (word)(Buffer + 8);
    Check(Sys(readv, Pipe[0], Vector, 2, 0, 0) == 5 && Buffer[1] == 'b' && Buffer[10] == 'e');
    Check(Sys(write, Pipe[1], "xyz", 3, 0, 0) == 3);
    Check(Sys(ioctl, Pipe[0], 0x541B, &Available, 0, 0) == 0 && Available == 3);
    Check(Sys(poll, &Poll, 1, 0, 0, 0) == 1 && Poll.Returned == 1);
    Set = (word)1 << Pipe[0];
#ifdef __x86_64__
    Check(Sys(select, Pipe[0] + 1, &Set, 0, 0, Timeout) == 1);
#else
    Check(Sys(_newselect, Pipe[0] + 1, &Set, 0, 0, Timeout) == 1);
#endif
    Check(Set == ((word)1 << Pipe[0]));
    Check(Sys(close, Pipe[1], 0, 0, 0, 0) == 0);
    Check(Sys(read, Pipe[0], Buffer, sizeof(Buffer), 0, 0) == 3 && Buffer[2] == 'z');
    Check(Sys(poll, &Poll, 1, 0, 0, 0) == 1 && (Poll.Returned & 16));
    Check(Sys(read, Pipe[0], Buffer, 1, 0, 0) == 0);
    Check(Sys(close, Pipe[0], 0, 0, 0, 0) == 0);
    Check(Sys(poll, &Poll, 1, 0, 0, 0) == 1 && Poll.Returned == 32);
    File = Sys(openat, -100, "/dev/zero", 0, 0, 0);
    Check(File >= 0 && Sys(read, File, Buffer, 6, 0, 0) == 6 && !Buffer[0] && !Buffer[5]);
    Check(Sys(close, File, 0, 0, 0, 0) == 0);
    File = Sys(openat, -100, "/dev/urandom", 0, 0, 0);
    Check(File >= 0 && Sys(read, File, Buffer, 6, 0, 0) == 6);
    Check(Sys(close, File, 0, 0, 0, 0) == 0);
    Check(Sys(openat, -100, 1, 0, 0, 0) == -14);
    Check(Sys(getcwd, 1, sizeof(Cwd), 0, 0, 0) == -14);
    Check(Sys(write, 1, "file ABI passed\n", 16, 0, 0) == 16);
    return 0;
}

void
_start(void)
{
    Sys(exit, TestFiles(), 0, 0, 0, 0);
}
