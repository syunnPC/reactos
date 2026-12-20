/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding evdev, sysfs and kobject monitor tests
 */

typedef struct
{
    word Seconds, Microseconds;
    unsigned short Type, Code;
    int Value;
} InputEvent;

_Static_assert(sizeof(InputEvent) == (sizeof(word) == 4 ? 16 : 24), "input_event");

typedef struct
{
    unsigned Events;
    u64 Data;
}
#if defined(__x86_64__) || defined(__i386__)
__attribute__((packed))
#endif
InputInterest;

typedef struct
{
    unsigned short Family, Pad;
    unsigned Port, Groups;
} NetlinkAddress;

static int
Contains(int Size, const char *Text)
{
    for (int i = 0; i < Size; ++i)
    {
        int j = 0;
        while (i + j < Size && Text[j] && Buffer[i + j] == Text[j])
            ++j;
        if (!Text[j])
            return 1;
    }
    return 0;
}

static void
Attribute(const char *Path, const char *Text)
{
    int Fd = Open(Path, O_PATH);
    Check(Fd >= 0);
    Close(Fd);
    Fd = Open(Path, 0);
    Check(Fd >= 0);
    Check(Contains(Read(Fd, sizeof(Buffer)), Text));
    Close(Fd);
}

static int
Monitor(unsigned Group)
{
    int Fd = Sys(socket, 16, (Group == 1 ? 3 : 2) | O_NONBLOCK | O_CLOEXEC, 15, 0, 0, 0);
    NetlinkAddress Address = {16, 0, 0, Group};
    int Length = sizeof(Address), Value = 1;
    Check(Fd >= 0 && !Sys(bind, Fd, &Address, Length, 0, 0, 0));
    Check(!Sys(getsockname, Fd, &Address, &Length, 0, 0, 0));
    Check(Length == 12 && Address.Family == 16 && Address.Port && Address.Groups == Group);
    Check(!Sys(setsockopt, Fd, 1, 16, &Value, sizeof(Value), 0));
    Length = sizeof(Value);
    Value = 0;
    Check(!Sys(getsockopt, Fd, 1, 16, &Value, &Length, 0) && Value == 1);
    Value = 8192;
    Check(!Sys(setsockopt, Fd, 1, 8, &Value, sizeof(Value), 0));
    Check(!Sys(getsockopt, Fd, 1, 8, &Value, &Length, 0) && Value == 16384);
    Check(Sys(recvfrom, Fd, Buffer, sizeof(Buffer), 0, 0, 0) == -11);
    return Fd;
}

static void
TestMonitors(int Ep)
{
    int Kernel = Monitor(1), Udev = Monitor(2), Size;
    int Fd = Open("/sys/class/input/event0/uevent", O_WRONLY);
    NetlinkAddress From;
    int Length = sizeof(From);
    InputInterest Event = {1, 42};
    struct { int Fd; short Events, Returned; } Poll = {Kernel, 1, 0};
    word Zero[2] = {0};

    struct { unsigned short Code; unsigned char Yes, No; unsigned Value; } Filter[] = {
        {0x20, 0, 0, 24}, {0x15, 0, 1, 0xc1a28470}, {6, 0, 0, ~0U}, {6, 0, 0, 0}
    };
    struct { unsigned short Count; void *Code; } Program = {4, Filter};
    Check(!Sys(setsockopt, Udev, 1, 26, &Program, sizeof(Program), 0));
    Check(!Sys(epoll_ctl, Ep, 1, Udev, &Event, 0, 0));
    Check(!Sys(ppoll, &Poll, 1, Zero, 0, 8, 0));
    Check(Fd >= 0 && Write(Fd, "add\n") == 4);
    Check(Sys(ppoll, &Poll, 1, Zero, 0, 8, 0) == 1 && Poll.Returned == 1);
    Check(Sys(epoll_pwait, Ep, &Event, 1, 500, 0, 8) == 1 && Event.Data == 42);
    Size = Sys(recvfrom, Kernel, Buffer, sizeof(Buffer), 0, &From, &Length);
    Check(Length == 12 && !From.Port && From.Groups == 1);
    Check(Contains(Size, "add@/devices/ntinput/input0/event0") && Contains(Size, "SEQNUM="));
    Check(Contains(Size, "SUBSYSTEM=input") && Contains(Size, "ID_SEAT=seat0"));
    struct { void *Base; word Length; } Vector = {Buffer, sizeof(Buffer)};
    struct { word Length; int Level, Type, Pid, Uid, Gid, Pad; } Control;
    struct {
        void *Name;
        unsigned NameLength;
        void *Io;
        word Count;
        void *Data;
        word Length;
        unsigned Flags;
    } Message = {&From, sizeof(From), &Vector, 1, &Control, sizeof(Control), 0};
    Size = Sys(recvmsg, Udev, &Message, 0, 0, 0, 0);
    Check(From.Groups == 2 && Control.Level == 1 && Control.Type == 2 && !Control.Uid);
    Check(Control.Length == sizeof(word) + 20 && !Message.Flags);
    Check(Size > 40 && Contains(8, "libudev") && Contains(Size, "DEVNAME=input/event0"));
    Check(Contains(Size, "ACTION=add") && Contains(Size, "ID_INPUT=1"));
    Check(Write(Fd, "remove\n") == 7 && Contains(Read(Kernel, sizeof(Buffer)), "remove@"));
    Close(Fd);
    Close(Kernel);
    Close(Udev);
}

static void
TestInput(void)
{
    char Path[] = "/dev/input/event0";
    int Ep = Sys(epoll_create1, O_CLOEXEC, 0, 0, 0, 0, 0);
    int Fd = Open("/dev/input", O_DIRECTORY), Value, Size, Keys = 0, Mouse = 0;
    unsigned Stat[64];
    unsigned char Bits[96];
    unsigned short Id[4];
    word Zero[2] = {0};
    InputEvent Events[32];
    InputInterest Event = {1, 1};
    struct { int Fd; short Events, Returned; } Poll = {0, 1, 0};

    Check(Fd >= 0 && Ep >= 0);
    Size = Sys(getdents64, Fd, Buffer, sizeof(Buffer), 0, 0, 0);
    Check(Contains(Size, "event0"));
    Close(Fd);
    Attribute("/sys/class/input/event0/dev", "13:64\n");
    Attribute("/sys/dev/char/13:64/uevent", "DEVNAME=input/event0\n");
    Attribute("/sys/class/input/event0/device/capabilities/ev", "\n");
    Attribute("/sys/devices/ntinput/input0/id/bustype", "\n");
    Attribute("/run/udev/data/c13:64", "E:ID_SEAT=seat0\n");
    Attribute("/run/udev/data/c13:64", "E:ID_INPUT_KEY=1\n");
    Check(Contains(Sys(readlinkat, -100, "/sys/dev/char/13:64", Buffer, 128, 0, 0), "input0/event0"));
    Check(Contains(Sys(readlinkat, -100, "/sys/class/input/event0/subsystem", Buffer, 128, 0, 0), "class/input"));
    TestMonitors(Ep);
    for (int i = 0; i < 10; ++i)
    {
        Path[sizeof(Path) - 2] = '0' + i;
        Fd = Open(Path, O_NONBLOCK | O_CLOEXEC);
        if (Fd == -2)
            continue;
        Check(Fd >= 0 && Sys(fcntl, Fd, 1, 0, 0, 0, 0) == 1);
        Check(!Sys(statx, -100, Path, 0, 0x7ff, Stat, 0));
        Check((Stat[7] & 0170000) == 0020000 && Stat[32] == 13 && Stat[33] == 64 + i);
        Check(!Ioctl(Fd, 0x80044501, &Value) && Value == 0x10001);
        Check(!Ioctl(Fd, 0x80084502, Id) && Id[0]);
        Check(Ioctl(Fd, 0x80604506, Bits) > 1 && Ioctl(Fd, 0x80604507, Bits) > 1);
        Check(Ioctl(Fd, 0x80604508, Bits) > 0);
        Check(Ioctl(Fd, 0x80604509, Bits) == sizeof(word));
        Check(Ioctl(Fd, 0x80604520, Bits) == sizeof(word) && (Bits[0] & 3) == 3);
        int Pointer = Bits[0] & 4, Absolute = Bits[0] & 8;
        Check(Ioctl(Fd, 0x80604521, Bits) == 96);
        if (Pointer)
        {
            Check(Bits[34] & 1);
            Check(Ioctl(Fd, 0x80604522, Bits) == sizeof(word));
            if (Absolute)
            {
                int Abs[6];
                Check(!Ioctl(Fd, 0x80184540, Abs) && Abs[2] > Abs[1]);
                Check(!Ioctl(Fd, 0x80184541, Abs) && Abs[2] > Abs[1]);
            }
            ++Mouse;
        }
        else
        {
            Check(Bits[3] & 64);
            Check(Ioctl(Fd, 0x80604524, Bits) == sizeof(word) && (Bits[0] & 16));
            ++Keys;
        }
        Check(Ioctl(Fd, 0x80604523, Bits) == 8);
        Check(Ioctl(Fd, 0x80604531, Bits) == sizeof(word));
        Check(Ioctl(Fd, 0x80604525, Bits) == sizeof(word));
        Check(Ioctl(Fd, 0x80604518, Bits) == 96);
        Check(Ioctl(Fd, 0x80604519, Bits) == sizeof(word));
        Check(Ioctl(Fd, 0x8060451b, Bits) == sizeof(word));
        Value = 1;
        Check(!Ioctl(Fd, 0x400445a0, &Value));
        Check(!Ioctl(Fd, 0x40044590, 1));
        Check(Ioctl(Fd, 0x40044590, 1) == -16 && !Ioctl(Fd, 0x40044590, 0));
        Check(Sys(read, Fd, Events, sizeof(InputEvent) - 1, 0, 0, 0) == -22);
        while ((Size = Sys(read, Fd, Events, sizeof(Events), 0, 0, 0)) > 0)
            Check(Size % sizeof(InputEvent) == 0);
        Check(Size == -11);
        word Set = (word)1 << Fd;
        Check(!Sys(pselect6, Fd + 1, &Set, 0, 0, Zero, 0) && !Set);
        Poll.Fd = Fd;
        Check(!Sys(ppoll, &Poll, 1, Zero, 0, 8, 0));
        Check(!Sys(epoll_ctl, Ep, 1, Fd, &Event, 0, 0));
        Check(!Sys(epoll_pwait, Ep, &Event, 1, 0, 0, 8));
        int Copy = Sys(dup, Fd, 0, 0, 0, 0, 0);
        Check(Copy >= 0 && Ioctl(Fd, 0x40044591, 1) == -22);
        Check(!Ioctl(Copy, 0x40044591, 0));
        Check(Ioctl(Fd, 0x80044501, &Value) == -19 && Read(Copy, sizeof(Buffer)) == -19);
        Check(Sys(epoll_pwait, Ep, &Event, 1, 0, 0, 8) == 1 && (Event.Events & 24) == 24);
        Event.Events = 1;
        Close(Copy);
        Close(Fd);
    }
    Check(Keys && Mouse);
    Close(Ep);
    Print("evdev sysfs netlink passed\n");
}

/* The serial console stays independent of the QEMU keyboard and mouse. */
static void
TestLiveInput(void)
{
    int Keyboard = Open("/dev/input/event0", O_NONBLOCK);
    int Pointer = Open("/dev/input/event1", O_NONBLOCK);
    int Ep = Sys(epoll_create1, O_CLOEXEC, 0, 0, 0, 0, 0);
    InputInterest Event = {1, 0};
    InputEvent Packet[32];
    int Scan = 0, Press = 0, Motion = 0, Frames = 0;

    Check(Keyboard >= 0 && Pointer >= 0 && Ep >= 0);
    Check(!Sys(epoll_ctl, Ep, 1, Keyboard, &Event, 0, 0));
    Event.Data = 1;
    Check(!Sys(epoll_ctl, Ep, 1, Pointer, &Event, 0, 0));
    Print("INJECT sendkey a, mouse_move 30 20, mouse_button 1, mouse_button 0\n");
    for (int i = 0; i < 64 && Frames != 3; ++i)
    {
        Check(Sys(epoll_pwait, Ep, &Event, 1, 10000, 0, 8) == 1);
        int Fd = Event.Data ? Pointer : Keyboard;
        int Size = Sys(read, Fd, Packet, sizeof(Packet), 0, 0, 0);
        Check(Size > 0 && !(Size % sizeof(*Packet)));
        for (int j = 0; j < Size / sizeof(*Packet); ++j)
        {
            InputEvent *Item = Packet + j;
            Check(Item->Seconds >= 0 && Item->Microseconds >= 0 && Item->Microseconds < 1000000);
            if (!Item->Type && !Item->Code)
            {
                if (Fd == Keyboard && Scan && Press)
                    Frames |= 1;
                if (Fd == Pointer && Motion == 7)
                    Frames |= 2;
            }
            if (Fd == Keyboard && Item->Type == 4 && Item->Code == 4 && Item->Value == 30)
                Scan = 1;
            if (Fd == Keyboard && Item->Type == 1 && Item->Code == 30 && Item->Value == 1)
                Press = 1;
            if (Fd == Pointer && Item->Type == 2 && Item->Code < 2 && Item->Value)
                Motion |= 1 << Item->Code;
            if (Fd == Pointer && Item->Type == 1 && Item->Code == 272 && Item->Value == 1)
                Motion |= 4;
        }
    }
    Check(Frames == 3);
    Close(Keyboard);
    Close(Pointer);
    Close(Ep);
    Print("live evdev frames passed\n");
}

static void
TestOverflow(void)
{
    int Fd = Open("/dev/input/event0", O_NONBLOCK);
    int Other = Open("/dev/input/event0", O_NONBLOCK);
    InputEvent Events[2];
    unsigned char Keys[96];
    word Delay[2] = {6, 0};

    Check(Fd >= 0 && Other >= 0);
    Check(!Ioctl(Fd, 0x40044590, 1));
    Check(Ioctl(Other, 0x40044590, 1) == -16);
    Check(!Ioctl(Fd, 0x40044590, 0));
    Print("INJECT 64 presses and releases of A within six seconds\n");
    Check(!Sys(nanosleep, Delay, 0, 0, 0, 0, 0));
    for (int i = 0; i < 2; ++i)
    {
        int Reader = i ? Other : Fd;
        Check(Sys(read, Reader, Events, sizeof(Events), 0, 0, 0) == sizeof(Events));
        Check(!Events[0].Type && Events[0].Code == 3 && !Events[1].Type && !Events[1].Code);
        Check(Ioctl(Reader, 0x80604518, Keys) == 96 && !(Keys[3] & 64));
        Close(Reader);
    }
    Print("evdev overflow recovery passed\n");
}

static void
TestTablet(void)
{
    int Fd = Open("/dev/input/event1", O_NONBLOCK);
    int Ep = Sys(epoll_create1, O_CLOEXEC, 0, 0, 0, 0, 0);
    InputInterest Event = {1, 0};
    InputEvent Packet[32];
    int Seen = 0, Axis[2] = {0}, Abs[6];
    unsigned char Bits[8];

    Check(Fd >= 0 && Ep >= 0 && !Sys(epoll_ctl, Ep, 1, Fd, &Event, 0, 0));
    Print("INJECT absolute tablet motion\n");
    for (int n = 0; n < 64 && Seen != 7; ++n)
    {
        Check(Sys(epoll_pwait, Ep, &Event, 1, 10000, 0, 8) == 1);
        int Size = Sys(read, Fd, Packet, sizeof(Packet), 0, 0, 0);
        Check(Size > 0 && !(Size % sizeof(*Packet)));
        for (int i = 0; i < Size / sizeof(*Packet); ++i)
        {
            if (Packet[i].Type == 3 && Packet[i].Code < 2)
            {
                Axis[Packet[i].Code] = Packet[i].Value;
                Seen |= 1 << Packet[i].Code;
            }
            if (!Packet[i].Type && !Packet[i].Code && Seen == 3)
                Seen |= 4;
        }
    }
    Check(Seen == 7);
    Check(Ioctl(Fd, 0x80084523, Bits) == 8 && (Bits[0] & 3) == 3);
    for (int i = 0; i < 2; ++i)
    {
        Check(!Ioctl(Fd, 0x80184540 + i, Abs));
        Check(Abs[0] == Axis[i] && Abs[1] <= Abs[0] && Abs[0] <= Abs[2]);
    }
    Attribute("/run/udev/data/c13:65", "E:ID_INPUT_TABLET=1\n");
    Close(Fd);
    Close(Ep);
    Print("evdev tablet passed\n");
}
