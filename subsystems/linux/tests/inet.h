/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding IPv4 tests. Run lxruntime 4 for loopback.
 *              lxruntime g also expects TCP and UDP echo on the SLIRP
 *              host (127.0.0.1 port 45678 for both protocols).
 */

typedef struct
{
    unsigned short Family, Port;
    unsigned Address, Zero[2];
} InetAddress;

static void
InetReady(int Fd, int Events)
{
    struct { int Fd; short Events, Ready; } Watch = {Fd, Events};
    word Timeout[2] = {5, 0};
    Check(Sys(ppoll, &Watch, 1, Timeout, 0, 8, 0) == 1 && (Watch.Ready & Events));
}

static void
InetOption(int Fd, int Level, int Name, int Value)
{
    int Result = 0, Length = sizeof(Result);
    Check(!Sys(setsockopt, Fd, Level, Name, &Value, sizeof(Value), 0));
    Check(!Sys(getsockopt, Fd, Level, Name, &Result, &Length, 0));
    Check(Length == sizeof(Result) && Result >= Value);
}

static void
InetTcp(void)
{
    InetAddress Address = {2, 0, 0x0100007f}, Peer, Local;
    int Length = sizeof(Address), Size, Value = 1;
    int Server = Sys(socket, 2, 1 | O_NONBLOCK | O_CLOEXEC, 6, 0, 0, 0);
    int Client = Sys(socket, 2, 1 | O_NONBLOCK, 0, 0, 0, 0);
    int Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0), Child, Result;
    InputInterest Interest = {1, 42};

    Check(Server >= 0 && Client >= 0 && Ep >= 0);
    Check(Sys(fcntl, Server, F_GETFD, 0, 0, 0, 0) == 1);
    InetOption(Server, 1, 2, 1);
    InetOption(Client, 1, 9, 1);
    InetOption(Client, 6, 1, 1);
    InetOption(Client, 1, 7, 8192);
    InetOption(Client, 1, 8, 8192);
    Check(!Sys(bind, Server, &Address, Length, 0, 0, 0));
    Check(!Sys(getsockname, Server, &Address, &Length, 0, 0, 0) && Length == 16 && Address.Port);
    Check(!Sys(listen, Server, 4, 0, 0, 0, 0));
    Check(Sys(accept4, Server, 0, 0, 0, 0, 0) == -11);
    Check(!Sys(epoll_ctl, Ep, 1, Server, &Interest, 0, 0));
    Result = Sys(connect, Client, &Address, Length, 0, 0, 0);
    Check(!Result || Result == -115);
    InetReady(Client, 4);
    Size = sizeof(Value);
    Check(!Sys(getsockopt, Client, 1, 4, &Value, &Size, 0) && !Value);
    Check(Sys(epoll_pwait, Ep, &Interest, 1, 5000, 0, 8) == 1 && Interest.Data == 42 && (Interest.Events & 1));
    Child = Sys(accept4, Server, &Peer, &Length, O_CLOEXEC | O_NONBLOCK, 0, 0);
    Check(Child >= 0 && Peer.Port && Peer.Address == Address.Address);
    Check(Sys(fcntl, Child, F_GETFD, 0, 0, 0, 0) == 1);
    Check(!Sys(getsockname, Client, &Local, &Length, 0, 0, 0) && Peer.Port == Local.Port);
    Check(!Sys(getpeername, Client, &Peer, &Length, 0, 0, 0) && Peer.Port == Address.Port);
    Check(Read(Child, 1) == -11);
    Check(!Ioctl(Child, 0x5421, &Value));
    Check(!(Sys(fcntl, Child, F_GETFL, 0, 0, 0, 0) & O_NONBLOCK));
    Check(Write(Client, "TCP") == 3);
    InetReady(Child, 1);
    Check(!Ioctl(Child, 0x541b, &Size) && Size == 3);
    Check(Sys(recvfrom, Child, Buffer, 1, 2, 0, 0) == 1 && Buffer[0] == 'T');
    Check(Read(Child, 3) == 3 && Buffer[2] == 'P');
    Check(Write(Child, "ok") == 2);
    InetReady(Client, 1);
    Check(Read(Client, 2) == 2 && Buffer[1] == 'k');
    Check(!Sys(shutdown, Client, 1, 0, 0, 0, 0));
    InetReady(Child, 1);
    Check(!Read(Child, 1));
    Check(!Sys(shutdown, Child, 1, 0, 0, 0, 0));
    InetReady(Child, 16);
    Close(Child);
    Close(Client);
    Close(Server);
    Close(Ep);
    Print("IPv4 TCP and epoll passed\n");
}

static void
InetUdp(void)
{
    InetAddress Address = {2, 0, 0x0100007f}, Peer;
    int Length = sizeof(Address), Bytes, Other;
    struct { int Fd; short Events, Ready; } Watch;
    word Timeout[2] = {0, 30000000};
    int Server = Sys(socket, 2, 2 | O_NONBLOCK, 17, 0, 0, 0);
    int Client = Sys(socket, 2, 2, 0, 0, 0, 0);
    struct { char *Base; word Size; } Io[2] = {{"U", 1}, {"DP", 2}};
    struct { InetAddress *Name; unsigned Length; void *Io; word Count, Control, Size; unsigned Flags; }
        Msg = {&Address, sizeof(Address), Io, 2};

    Check(Server >= 0 && Client >= 0);
    Check(!Sys(bind, Server, &Address, Length, 0, 0, 0));
    Check(!Sys(getsockname, Server, &Address, &Length, 0, 0, 0) && Address.Port);
    Check(Read(Server, 1) == -11);
    Check(Sys(sendmsg, Client, &Msg, 0, 0, 0, 0) == 3);
    InetReady(Server, 1);
    Check(Sys(sendto, Client, "more", 4, 0, &Address, Length) == 4);
    Check(!Ioctl(Server, 0x541b, &Bytes) && Bytes == 3);
    Msg.Name = &Peer;
    Io[0].Base = Buffer;
    Io[1].Base = Buffer + 1;
    Check(Sys(recvmsg, Server, &Msg, 0, 0, 0, 0) == 3 && Peer.Port && Msg.Length == 16);
    Check(Buffer[0] == 'U' && Buffer[2] == 'P' && !Msg.Flags);
    InetReady(Server, 1);
    Check(Read(Server, 16) == 4 && Buffer[0] == 'm');
    Check(Sys(sendto, Server, "test", 4, 0, &Peer, Length) == 4);
    InetReady(Client, 1);
    Check(Sys(recvfrom, Client, Buffer, 2, 32, &Peer, &Length) == 4 && Peer.Port == Address.Port);
    Check(!Sys(connect, Client, &Address, Length, 0, 0, 0));
    Check(Write(Client, "connected") == 9);
    InetReady(Server, 1);
    Check(Sys(recvfrom, Server, Buffer, 16, 0, &Peer, &Length) == 9 && Buffer[8] == 'd');
    Other = Sys(socket, 2, 2, 0, 0, 0, 0);
    Check(Other >= 0 && Sys(sendto, Other, "no", 2, 0, &Peer, Length) == 2);
    Watch.Fd = Client;
    Watch.Events = 1;
    Check(!Sys(ppoll, &Watch, 1, Timeout, 0, 8, 0));
    Check(!Ioctl(Client, 0x541b, &Bytes) && !Bytes);
    Check(Sys(sendto, Server, "yes", 3, 0, &Peer, Length) == 3);
    InetReady(Client, 1);
    Check(Read(Client, 16) == 3 && Buffer[0] == 'y');
    Close(Other);
    Close(Server);
    Close(Client);
    Print("IPv4 UDP passed\n");
}

static void
InetRefused(void)
{
    InetAddress Address = {2, 0, 0x0100007f};
    int Length = sizeof(Address), Value, Size = sizeof(Value), Result;
    int Bound = Sys(socket, 2, 1, 0, 0, 0, 0);
    int Client = Sys(socket, 2, 1 | O_NONBLOCK, 0, 0, 0, 0);
    InputInterest Event = {4, 17};
    int Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);

    /* Reserve an ephemeral port without listening on it. */
    Check(Bound >= 0 && Client >= 0 && Ep >= 0);
    Check(!Sys(bind, Bound, &Address, Length, 0, 0, 0));
    Check(!Sys(getsockname, Bound, &Address, &Length, 0, 0, 0));
    Result = Sys(connect, Client, &Address, Length, 0, 0, 0);
    Check(Result == -115 || Result == -111);
    if (Result == -115)
    {
        Check(!Sys(epoll_ctl, Ep, 1, Client, &Event, 0, 0));
        Check(Sys(epoll_pwait, Ep, &Event, 1, 5000, 0, 8) == 1 && (Event.Events & 8));
        Check(!Sys(getsockopt, Client, 1, 4, &Value, &Size, 0) && Value == 111);
        Check(!Sys(getsockopt, Client, 1, 4, &Value, &Size, 0) && !Value);
    }
    Close(Client);
    Close(Bound);
    Close(Ep);
    Print("IPv4 connection refusal passed\n");
}

static void
TestInet(int Gateway)
{
    InetAddress Echo = {2, __builtin_bswap16(45678), 0x0202000a};
    Check(Sys(socket, 2, 1, 17, 0, 0, 0) == -93);
    InetTcp();
    InetUdp();
    InetRefused();
    if (!Gateway)
        return;
    for (int Type = 1; Type <= 2; ++Type)
    {
        int Fd = Sys(socket, 2, Type, 0, 0, 0, 0);
        Check(Fd >= 0 && !Sys(connect, Fd, &Echo, sizeof(Echo), 0, 0, 0));
        Check(Write(Fd, "echo") == 4);
        InetReady(Fd, 1);
        Check(Read(Fd, 4) == 4 && Buffer[0] == 'e' && Buffer[3] == 'o');
        Close(Fd);
    }
    Print("IPv4 gateway TCP and UDP passed\n");
}
