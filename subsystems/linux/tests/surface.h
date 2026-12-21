/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../weston/ntsurface_abi.h"

static void
TestSurface(void)
{
    struct nts_create Create = {128, 96, 0, -1, "Linux surface test"};
    struct nts_buffer Layout = {128, 96, NTS_XRGB};
    struct nts_damage Damage = {1, {{0, 0, 128, 96}}};
    struct nts_event Event;
    struct nts_placement Place;
    int Window = Open("/dev/ntsurface", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    int Popup = Open("/dev/ntsurface", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    word Address;
    int Ep = Sys(epoll_create1, O_CLOEXEC, 0, 0, 0, 0, 0);
    struct { unsigned Events; u64 Data; }
#if defined(__i386__) || defined(__x86_64__)
    __attribute__((packed))
#endif
    Ready = {1, 123};

    Check(Window >= 0 && Popup >= 0 && Window != Popup);
    Check(Ioctl(Window, NTS_CREATE, 0) == -14);
    Check(!Ioctl(Window, NTS_CREATE, &Create));
    Check(Ioctl(Window, NTS_CREATE, &Create) == -16);
    Check(Ep >= 0 && !Sys(epoll_ctl, Ep, 1, Window, &Ready, 0, 0));
    {
        struct nts_clip Clip = {0};
        int Result = Ioctl(Window, NTS_CLIP_QUERY, &Clip);
        /* The native ntcomp backend has no Win32 clipboard. */
        Check(Result == -95 || (!Result && Clip.formats < (1u << NTS_CLIP_COUNT)));
        Clip.formats = 3;
        Check(Ioctl(Window, NTS_CLIP_GET, &Clip) == -22);
        Clip.length[0] = NTS_CLIP_LIMIT + 1;
        Check(Ioctl(Window, NTS_CLIP_SET, &Clip) == -22);
        Check(Ioctl(Window, NTS_CLIP_GET, 0) == -14);
    }
    Check(!Ioctl(Window, NTS_BUFFER, &Layout));
    Address = Map(Window, 128 * 96 * 4, MAP_SHARED);
    Check((unsigned long)Address < (unsigned long)-4095);
    ((unsigned *)Address)[0] = 0xff00ff;
    Check(!Ioctl(Window, NTS_PRESENT, &Damage));
    Damage.rects[0].width++;
    Check(Ioctl(Window, NTS_PRESENT, &Damage) == -22);
    Check(!Ioctl(Window, NTS_GET_PLACEMENT, &Place));
    Create.flags = NTS_POPUP;
    Create.owner = -1;
    Check(Ioctl(Popup, NTS_CREATE, &Create) == -9);
    Create.owner = Window;
    Check(!Ioctl(Popup, NTS_CREATE, &Create));
    Check(!Close(Popup));
    while (Sys(read, Window, &Event, sizeof(Event), 0, 0, 0) == sizeof(Event))
        Check(Event.type != NTS_CLOSE);
    Check(Sys(read, Window, &Event, sizeof(Event), 0, 0, 0) == -11);
    Place.width = 192;
    Place.height = 128;
    Check(!Ioctl(Window, NTS_MOVE_RESIZE, &Place));
    Check(Sys(epoll_pwait, Ep, &Ready, 1, 1000, 0, 8) == 1 && Ready.Data == 123 && (Ready.Events & 1));
    do
    {
        Check(Sys(read, Window, &Event, sizeof(Event), 0, 0, 0) == sizeof(Event));
    } while (Event.type != NTS_RESIZE);
    Check(Event.x == 192 && Event.y == 128);
    Check(!Close(Ep));
    Layout.width = 192;
    Check(!Ioctl(Window, NTS_BUFFER, &Layout));
    Check(((unsigned *)Address)[0] == 0xff00ff);
    Check(!Sys(munmap, Address, 128 * 96 * 4, 0, 0, 0, 0));
    Check(!Close(Window));
    Print("ntsurface passed\n");
}
