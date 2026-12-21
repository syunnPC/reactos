/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Virtual console and filesystem notification tests
 */

#include <linux/kd.h>
#include <linux/vt.h>
#include <linux/inotify.h>

static void
TestConsole(void)
{
    struct vt_stat State;
    struct vt_mode Mode = {VT_PROCESS, 0, 10, 12, 0}, Current;
    int Fd = Open("/dev/tty0", O_RDWR | O_NOCTTY);
    int Other, Next, Original, Value;
    unsigned Stat[64];

    Check(Fd >= 0 && !Ioctl(Fd, VT_GETSTATE, &State));
    Check(State.v_active == 1 && (State.v_state & 3) == 3);
    Check(!Ioctl(Fd, VT_OPENQRY, &Next) && Next == 2);
    Other = Open("/dev/tty2", O_RDWR | O_NOCTTY);
    Check(Other >= 0 && !Sys(statx, Other, "", AT_EMPTY_PATH, 0x7ff, Stat, 0));
    Check(Stat[32] == 4 && Stat[33] == 2);
    Check(Ioctl(Fd, VT_ACTIVATE, 0) == -22 && Ioctl(Fd, VT_WAITACTIVE, 64) == -22);
    Check(!Ioctl(Fd, VT_ACTIVATE, Next) && !Ioctl(Fd, VT_WAITACTIVE, Next));
    Check(!Ioctl(Fd, VT_GETSTATE, &State) && State.v_active == 2);
    Check(!Ioctl(Other, VT_SETMODE, &Mode) && !Ioctl(Other, VT_GETMODE, &Current));
    Check(Current.mode == VT_PROCESS && Current.relsig == 10 && Current.acqsig == 12);
    Check(!Ioctl(Other, VT_RELDISP, VT_ACKACQ));
    Check(!Ioctl(Other, KDSETMODE, KD_GRAPHICS));
    Check(!Ioctl(Other, KDGETMODE, &Value) && Value == KD_GRAPHICS);
    Check(!Ioctl(Other, KDGKBMODE, &Original) && !Ioctl(Other, KDSKBMODE, K_OFF));
    Check(!Ioctl(Other, KDGKBMODE, &Value) && Value == K_OFF);
    Check(!Ioctl(Other, KDSKBMODE, Original) && Ioctl(Other, KDSKBMODE, 5) == -22);
    Check(!Ioctl(Other, KDGKBMETA, &Original) && !Ioctl(Other, KDSKBMETA, K_METABIT));
    Check(!Ioctl(Other, KDGKBMETA, &Value) && Value == K_METABIT);
    Check(!Ioctl(Other, KDSKBMETA, Original));
    Mode.mode = VT_AUTO;
    Check(!Ioctl(Other, KDSETMODE, KD_TEXT) && !Ioctl(Other, VT_SETMODE, &Mode));
    Check(!Ioctl(Fd, VT_ACTIVATE, 1) && !Ioctl(Fd, VT_WAITACTIVE, 1));
    Close(Other);
    Close(Fd);
    Print("virtual console passed\n");
}

static void
TestInotify(void)
{
    int Fd = Sys(inotify_init1, O_NONBLOCK | O_CLOEXEC, 0, 0, 0, 0, 0);
    int Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
    int Watch, File, Bytes;
    InputInterest Interest = {1, 42};
    struct inotify_event *Event = (void *)Buffer;
    struct { int Fd; short Events, Ready; } Poll = {Fd, 1, 0};
    word Zero[2] = {0};
    const char *Path = "/dev/shm/lx-notify";

    Check(Fd >= 0 && Ep >= 0 && Sys(fcntl, Fd, 1, 0, 0, 0, 0) == 1);
    Check(Read(Fd, 256) == -11);
    Check(!Sys(epoll_ctl, Ep, 1, Fd, &Interest, 0, 0));
    Sys(unlinkat, -100, Path, 0, 0, 0, 0);
    Watch = Sys(inotify_add_watch, Fd, "/dev/shm", IN_CREATE | IN_ONLYDIR | IN_UNMOUNT, 0, 0, 0);
    Check(Watch > 0);
    Check(Sys(inotify_add_watch, Fd, "/dev/shm", IN_DELETE | IN_MASK_ADD, 0, 0, 0) == Watch);
    File = Open(Path, O_CREAT | O_RDWR | O_EXCL);
    Check(File >= 0);
    Close(File);
    Check(Sys(epoll_pwait, Ep, &Interest, 1, 500, 0, 8) == 1 && Interest.Data == 42);
    Check(!Ioctl(Fd, 0x541b, &Bytes) && Bytes == 32);
    Check(Read(Fd, 16) == -22 && Read(Fd, 256) == 32);
    Check(Event->wd == Watch && Event->mask == IN_CREATE && Event->len == 16);
    Check(Contains(32, "lx-notify"));
    Check(!Sys(unlinkat, -100, Path, 0, 0, 0, 0));
    Check(Sys(ppoll, &Poll, 1, Zero, 0, 8, 0) == 1 && Poll.Ready == 1);
    Check(Read(Fd, 256) == 32 && Event->mask == IN_DELETE);
    Check(!Sys(inotify_rm_watch, Fd, Watch, 0, 0, 0, 0));
    Check(Read(Fd, 256) == 16 && Event->mask == IN_IGNORED && Event->wd == Watch);
    Check(Sys(inotify_rm_watch, Fd, Watch, 0, 0, 0, 0) == -22);
    Watch = Sys(inotify_add_watch, Fd, "/dev/shm", IN_CREATE | IN_ONESHOT, 0, 0, 0);
    Check(Watch > 0);
    File = Open(Path, O_CREAT | O_RDWR | O_EXCL);
    Check(File >= 0);
    Close(File);
    Check(Read(Fd, 32) == 32 && Event->mask == IN_CREATE && Event->wd == Watch);
    Check(Read(Fd, 16) == 16 && Event->mask == IN_IGNORED && Event->wd == Watch);
    Check(!Sys(unlinkat, -100, Path, 0, 0, 0, 0));
    Check(Read(Fd, 256) == -11);
    Close(Fd);
    Close(Ep);
    Print("inotify passed\n");
}
