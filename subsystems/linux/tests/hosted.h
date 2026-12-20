/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Runtime filesystem and hosted seat tests
 */

static void
TestTmpfs(void)
{
    const char *Path = "/tmp/lx-runtime/lock";
    struct { unsigned short Family; char Path[28]; } Address = {1, "/tmp/lx-runtime/socket"};
    unsigned Stat[64];
    int Dir, Fd, Other, Child, Status, Server, Client;
    char *Shared, *Private;

    Check(!Sys(mkdirat, -100, "/tmp/lx-runtime", 0755, 0, 0, 0));
    Dir = Open("/tmp/lx-runtime", O_DIRECTORY);
    Check(Dir >= 0 && !Sys(fchmod, Dir, 0700, 0, 0, 0, 0));
    Check(!Sys(statx, Dir, "", AT_EMPTY_PATH, 0x7ff, Stat, 0) && (Stat[7] & 0177777) == 0040700);
    Fd = Open(Path, O_CREAT | O_EXCL | O_RDWR);
    Check(Fd >= 0 && Open(Path, O_CREAT | O_EXCL | O_RDWR) == -17);
    Check(!Sys(flock, Fd, 6, 0, 0, 0, 0));
    Check(!Sys(ftruncate, Fd, 4096, 0, 0, 0, 0));
    Shared = (char *)Map(Fd, 4096, MAP_SHARED);
    Check((__UINTPTR_TYPE__)Shared < (__UINTPTR_TYPE__)-4095);
    Shared[0] = 'X';
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Other = Open(Path, O_RDWR);
        Check(Other >= 0 && Sys(flock, Other, 6, 0, 0, 0, 0) == -11);
        Check(Read(Other, 1) == 1 && Buffer[0] == 'X');
        Check(Write(Other, "Y") == 1);
        Exit(0);
    }
    Check(Sys(wait4, Child, &Status, 0, 0, 0, 0) == Child && !Status && Shared[1] == 'Y');
    Check(Sys(pwrite64, Fd, "W", 1, 3, 0, 0) == 1);
    Check(Sys(pread64, Fd, Buffer, 2, 2, 0, 0) == 2 && !Buffer[0] && Buffer[1] == 'W');
    Check(!Sys(ftruncate, Fd, 2, 0, 0, 0, 0));
    Shared[3] = 'Z';
    Check(!Sys(ftruncate, Fd, 4096, 0, 0, 0, 0) && !Shared[3]);
    Private = (char *)Map(Fd, 4096, MAP_PRIVATE);
    Check((__UINTPTR_TYPE__)Private < (__UINTPTR_TYPE__)-4095 && Private[0] == 'X');
    Private[0] = 'Z';
    Check(Shared[0] == 'X');
    Check(!Sys(renameat2, Dir, "lock", Dir, "moved", 0, 0));
    Check(Contains(Sys(getdents64, Dir, Buffer, sizeof(Buffer), 0, 0, 0), "moved"));
    Check(!Sys(unlinkat, Dir, "moved", 0, 0, 0, 0));
    Check(Read(Fd, 2) == 2 && Buffer[1] == 'Y');
    Close(Fd);
    Check(Shared[1] == 'Y');
    Check(!Sys(munmap, Shared, 4096, 0, 0, 0, 0));
    Check(!Sys(munmap, Private, 4096, 0, 0, 0, 0));
    Server = Sys(socket, 1, 1, 0, 0, 0, 0);
    Client = Sys(socket, 1, 1, 0, 0, 0, 0);
    Check(!Sys(bind, Server, &Address, sizeof(Address), 0, 0, 0));
    Check(Sys(bind, Client, &Address, sizeof(Address), 0, 0, 0) == -98);
    Check(!Sys(statx, Dir, "socket", 0, 0x7ff, Stat, 0) && (Stat[7] & 0170000) == 0140000);
    Check(!Sys(listen, Server, 1, 0, 0, 0, 0));
    Check(!Sys(connect, Client, &Address, sizeof(Address), 0, 0, 0));
    Close(Client);
    Close(Server);
    Client = Sys(socket, 1, 1, 0, 0, 0, 0);
    Check(Sys(connect, Client, &Address, sizeof(Address), 0, 0, 0) == -111);
    Close(Client);
    Check(!Sys(unlinkat, Dir, "socket", 0, 0, 0, 0));
    Close(Dir);
    Check(!Sys(unlinkat, -100, "/tmp/lx-runtime", AT_REMOVEDIR, 0, 0, 0));
    Check(!Sys(setresuid, -1, Sys(getuid, 0, 0, 0, 0, 0, 0), -1, 0, 0, 0));
    Check(Sys(setresgid, -1, 123456, -1, 0, 0, 0) == -1);
    Print("tmpfs passed\n");
}

static void
TestHostedSeat(void)
{
    int Fd, Abs[6];
    unsigned Bits[2] = {0};

    Attribute("/run/udev/data/c13:64", "ID_INPUT_KEYBOARD=1");
    Attribute("/run/udev/data/c13:65", "ID_INPUT_MOUSE=1");
    Fd = Open("/dev/input/event1", O_NONBLOCK);
    Check(Fd >= 0 && !Ioctl(Fd, 0x80184540, Abs) && !Abs[1] && Abs[2] == 65535);
    Check(!Ioctl(Fd, 0x80184541, Abs) && !Abs[1] && Abs[2] == 65535);
    Check(Ioctl(Fd, 0x80084522, Bits) > 0 && !(Bits[0] & 3) && (Bits[0] & 256));
    Close(Fd);
    Print("hosted seat passed\n");
}
