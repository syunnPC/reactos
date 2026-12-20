/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Freestanding KMS and cross-process dma-buf tests
 */

#include <libdrm/drm.h>
#include <libdrm/drm_fourcc.h>

#define Kms(Fd, Command, Data) Ioctl(Fd, DRM_IOCTL_##Command, Data)
#define UserAddress(P) ((__UINTPTR_TYPE__)(P))

static unsigned *
MapDumb(int Card, unsigned Handle, unsigned Size)
{
    struct drm_mode_map_dumb Mapping = {.handle = Handle};
    word Address;
    Check(!Kms(Card, MODE_MAP_DUMB, &Mapping));
#ifdef __i386__
    Address = Sys(mmap2, 0, Size, 3, MAP_SHARED, Card, Mapping.offset / 4096);
#else
    Address = Sys(mmap, 0, Size, 3, MAP_SHARED, Card, Mapping.offset);
#endif
    Check(UserAddress(Address) < UserAddress(-4095));
    return (unsigned *)Address;
}

static void
TestPrime(void)
{
    int Pair[2], Child, Status, Card;
    unsigned *Pixels;
    char Byte = 'D';
    word Io[] = {(word)&Byte, 1};
    struct { word Length; int Level, Type, Fd; } Rights = {sizeof(word) + 12, 1, 1, -1};
    word Msg[] = {0, 0, (word)Io, 1, (word)&Rights, sizeof(Rights), 0};
    struct drm_prime_handle Prime = {0};
    static struct drm_mode_fb_cmd2 Fb;
    struct drm_gem_close Gem = {0};
    struct drm_mode_create_dumb Dumb = {.width = 31, .height = 32, .bpp = 32};

    Check(!Sys(socketpair, 1, 1, 0, Pair, 0, 0));
    Child = Fork();
    Check(Child >= 0);
    if (!Child)
    {
        Close(Pair[0]);
        Check(Sys(recvmsg, Pair[1], Msg, 0, 0, 0, 0) == 1 && Rights.Fd >= 0);
        Check(Read(Pair[1], 1) == 1 && Buffer[0] == 'C');
        Card = Open("/dev/dri/card0", O_RDWR);
        Check(Card >= 0 && !Kms(Card, SET_MASTER, 0));
        Prime.fd = Rights.Fd;
        Pixels = (unsigned *)Map(Prime.fd, 4096, MAP_SHARED);
        Check(UserAddress(Pixels) < UserAddress(-4095) && Pixels[17] == 0xabcdef);
        Check(!Kms(Card, PRIME_FD_TO_HANDLE, &Prime));
        Close(Prime.fd);
        Pixels[17] = 0xff112233;
        Check(!Sys(munmap, Pixels, 4096, 0, 0, 0, 0));
        Pixels = MapDumb(Card, Prime.handle, 4096);
        Check(Pixels[17] == 0xff112233);
        Fb.width = 31;
        Fb.height = 32;
        Fb.pixel_format = DRM_FORMAT_XRGB8888;
        Fb.pitches[0] = 128;
        Fb.handles[0] = Prime.handle;
        Check(!Kms(Card, MODE_ADDFB2, &Fb));
        Gem.handle = Prime.handle;
        Check(!Kms(Card, GEM_CLOSE, &Gem));
        Check(!Kms(Card, MODE_GETFB2, &Fb) && Fb.handles[0]);
        Check(MapDumb(Card, Fb.handles[0], 4096)[17] == 0xff112233);
        Check(!Kms(Card, MODE_RMFB, &Fb.fb_id));
        Check(!Kms(Card, MODE_DESTROY_DUMB, &Fb.handles[0]));
        Close(Card);
        Exit(0);
    }
    Close(Pair[1]);
    Card = Open("/dev/dri/card0", O_RDWR);
    Check(Card >= 0 && !Kms(Card, MODE_CREATE_DUMB, &Dumb));
    Check(Dumb.pitch == 128 && Dumb.size >= 4096);
    Pixels = MapDumb(Card, Dumb.handle, Dumb.size);
    Pixels[17] = 0xabcdef;
    Prime.handle = Dumb.handle;
    Prime.flags = O_RDWR | O_CLOEXEC;
    Check(!Kms(Card, PRIME_HANDLE_TO_FD, &Prime));
    Check(Sys(fcntl, Prime.fd, 1, 0, 0, 0, 0) == 1);
    Rights.Fd = Prime.fd;
    Check(Sys(sendmsg, Pair[0], Msg, 0, 0, 0, 0) == 1);
    Close(Prime.fd);
    Check(!Sys(munmap, Pixels, Dumb.size, 0, 0, 0, 0));
    Check(!Kms(Card, MODE_DESTROY_DUMB, &Dumb.handle));
    Close(Card);
    Check(Write(Pair[0], "C") == 1);
    Check(Sys(wait4, Child, &Status, 0, 0, 0, 0) == Child && !Status);
    Close(Pair[0]);
    Print("DRM PRIME passed\n");
}

static void
TestDrm(void)
{
    static struct drm_mode_modeinfo Modes[128];
    static struct drm_mode_fb_cmd2 Fb[2];
    static struct drm_mode_create_dumb Dumb[2];
    static unsigned Stat[64];
    unsigned Connector, Crtc, Plane, Ids[16], Formats[8], *Pixels;
    u64 Values[16];
    int Card, Second, Ep;
    struct drm_get_cap Cap = {DRM_CAP_PRIME};
    struct drm_set_client_cap Client = {DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1};
    struct drm_mode_card_res Res = {0};
    struct drm_mode_get_connector Conn = {0};
    struct drm_mode_get_plane_res Planes = {0};
    struct drm_mode_get_plane Info = {0};
    struct drm_mode_obj_get_properties Props = {0};
    struct drm_mode_crtc Set = {0};
    struct drm_mode_crtc_page_flip Flip = {.flags = DRM_MODE_PAGE_FLIP_EVENT, .user_data = 0x123456789abcdef0ULL};
    struct drm_event_vblank Event;
    union drm_wait_vblank Vblank = {0};
    InputInterest Watch = {1, 7}, Ready;
    struct drm_auth Auth;
    struct drm_mode_get_encoder Encoder = {0};
    struct drm_mode_obj_set_property Power = {0};
    struct drm_mode_fb_dirty_cmd Dirty = {0};
    struct drm_mode_fb_cmd Legacy = {0};
    struct drm_gem_close Gem = {0};
    struct drm_mode_crtc Current = {0};
    struct { int Fd; short Events, Ready; } Poll = {0, 1, 0};
    word Before[2], After[2], SetBits, Zero[2] = {0};

    Check(!Sys(statx, -100, "/dev/dri/card0", 0, 0x7ff, Stat, 0));
    Check((Stat[7] & 0170000) == 0020000 && Stat[32] == 226 && !Stat[33]);
    Check(Sys(readlinkat, -100, "/dev/dri", Buffer, 128, 0, 0) == -22);
    Check(Sys(readlinkat, -100, "/dev/dri/card0", Buffer, 128, 0, 0) == -22);
    Attribute("/sys/class/drm/card0/dev", "226:0\n");
    Attribute("/sys/dev/char/226:0/uevent", "DEVNAME=dri/card0");
    Check(Contains(Sys(readlinkat, -100, "/sys/dev/char/226:0/device/subsystem", Buffer, 128, 0, 0), "/platform"));
    Attribute("/sys/dev/char/226:0/device/uevent", "MODALIAS=platform:ntdrm\n");
    Attribute("/sys/bus/platform/devices/ntdrm/drm/card0/dev", "226:0\n");
    Attribute("/run/udev/data/c226:0", "ID_SEAT=seat0");
    Card = Open("/dev/dri/card0", O_RDWR | O_NONBLOCK);
    Check(Card >= 0 && !Kms(Card, SET_MASTER, 0));
    Second = Open("/dev/dri/card0", O_RDWR);
    Check(Second >= 0 && Kms(Second, SET_MASTER, 0) == -16);
    Check(!Kms(Second, GET_MAGIC, &Auth) && Auth.magic);
    Check(!Kms(Card, AUTH_MAGIC, &Auth) && Kms(Card, AUTH_MAGIC, &Auth) == -22);
    Check(!Kms(Card, DROP_MASTER, 0) && !Kms(Second, SET_MASTER, 0));
    Close(Second);
    Check(!Kms(Card, SET_MASTER, 0));
    Check(!Kms(Card, GET_CAP, &Cap) && Cap.value == 3);
    Cap.capability = DRM_CAP_DUMB_BUFFER;
    Check(!Kms(Card, GET_CAP, &Cap) && Cap.value == 1);
    Cap.capability = DRM_CAP_TIMESTAMP_MONOTONIC;
    Check(!Kms(Card, GET_CAP, &Cap) && Cap.value == 1);
    Check(!Kms(Card, MODE_GETPLANERESOURCES, &Planes) && !Planes.count_planes);
    Check(!Kms(Card, SET_CLIENT_CAP, &Client));
    Second = Open("/dev/dri/card0", O_RDWR);
    Check(Second >= 0 && !Kms(Second, MODE_GETPLANERESOURCES, &Planes) && !Planes.count_planes);
    Check(Kms(Second, MODE_SETCRTC, &Set) == -13);
    Close(Second);
    Client.capability = DRM_CLIENT_CAP_ATOMIC;
    Check(Kms(Card, SET_CLIENT_CAP, &Client) == -22);
    Res.crtc_id_ptr = UserAddress(&Crtc);
    Res.connector_id_ptr = UserAddress(&Connector);
    Res.count_crtcs = Res.count_connectors = 1;
    Check(!Kms(Card, MODE_GETRESOURCES, &Res) && Res.count_crtcs == 1 && Res.count_connectors == 1);
    Conn.connector_id = Connector;
    Conn.count_modes = 128;
    Conn.modes_ptr = UserAddress(Modes);
    Check(!Kms(Card, MODE_GETCONNECTOR, &Conn) && Conn.connection == 1 && Conn.count_modes);
    Check(Modes[0].clock && Modes[0].vrefresh && (Modes[0].type & DRM_MODE_TYPE_PREFERRED));
    Encoder.encoder_id = Conn.encoder_id;
    Check(!Kms(Card, MODE_GETENCODER, &Encoder) && Encoder.possible_crtcs == 1);
    Check(Encoder.crtc_id == Crtc);
    Current.crtc_id = Crtc;
    Check(!Kms(Card, MODE_GETCRTC, &Current) && Current.mode_valid);
    Check(Current.mode.hdisplay && Current.mode.vdisplay);
    Planes.count_planes = 1;
    Planes.plane_id_ptr = UserAddress(&Plane);
    Check(!Kms(Card, MODE_GETPLANERESOURCES, &Planes) && Planes.count_planes == 1);
    Info.plane_id = Plane;
    Info.count_format_types = 8;
    Info.format_type_ptr = UserAddress(Formats);
    Check(!Kms(Card, MODE_GETPLANE, &Info) && Info.possible_crtcs == 1 && Info.count_format_types == 2);
    Props.obj_id = Plane;
    Props.obj_type = DRM_MODE_OBJECT_PLANE;
    Props.count_props = 16;
    Props.props_ptr = UserAddress(Ids);
    Props.prop_values_ptr = UserAddress(Values);
    Check(!Kms(Card, MODE_OBJ_GETPROPERTIES, &Props) && Props.count_props >= 11);
    unsigned Primary = 0;
    for (unsigned i = 0; i < Props.count_props; ++i)
    {
        struct drm_mode_get_property Property = {.prop_id = Ids[i]};
        Check(!Kms(Card, MODE_GETPROPERTY, &Property));
        if (Property.name[0] == 't' && Property.name[1] == 'y' && Property.name[2] == 'p' &&
            Property.name[3] == 'e' && !Property.name[4])
            Primary = Values[i] == 1;
    }
    Check(Primary);
    Props.obj_id = Power.obj_id = Connector;
    Props.obj_type = Power.obj_type = DRM_MODE_OBJECT_CONNECTOR;
    Props.count_props = 16;
    Check(!Kms(Card, MODE_OBJ_GETPROPERTIES, &Props));
    for (unsigned i = 0; i < Props.count_props; ++i)
    {
        struct drm_mode_get_property Property = {.prop_id = Ids[i]};
        Check(!Kms(Card, MODE_GETPROPERTY, &Property));
        if (Property.name[0] == 'D' && Property.name[1] == 'P')
            Power.prop_id = Ids[i];
    }
    Check(Power.prop_id);
    for (unsigned i = 0; i < 2; ++i)
    {
        Fb[i].width = Dumb[i].width = Modes[0].hdisplay;
        Fb[i].height = Dumb[i].height = Modes[0].vdisplay;
        Dumb[i].bpp = 32;
        Check(!Kms(Card, MODE_CREATE_DUMB, &Dumb[i]) && !(Dumb[i].pitch & 63));
        Pixels = MapDumb(Card, Dumb[i].handle, Dumb[i].size);
        for (unsigned j = 0; j < Dumb[i].size / 4; ++j)
            Pixels[j] = i ? 0x225588 : 0x883322;
        Check(!Sys(munmap, Pixels, Dumb[i].size, 0, 0, 0, 0));
        Fb[i].handles[0] = Dumb[i].handle;
        Fb[i].pitches[0] = Dumb[i].pitch;
        Fb[i].pixel_format = i ? DRM_FORMAT_ARGB8888 : DRM_FORMAT_XRGB8888;
        Fb[i].offsets[0] = Dumb[i].size;
        Check(Kms(Card, MODE_ADDFB2, &Fb[i]) == -22);
        Fb[i].offsets[0] = 0;
        Check(!Kms(Card, MODE_ADDFB2, &Fb[i]));
    }
    Legacy.width = Dumb[0].width;
    Legacy.height = Dumb[0].height;
    Legacy.pitch = Dumb[0].pitch;
    Legacy.bpp = 32;
    Legacy.depth = 24;
    Legacy.handle = Dumb[0].handle;
    Check(!Kms(Card, MODE_ADDFB, &Legacy));
    Check(!Kms(Card, MODE_GETFB, &Legacy) && Legacy.handle && Legacy.handle != Dumb[0].handle);
    Gem.handle = Legacy.handle;
    Check(!Kms(Card, GEM_CLOSE, &Gem));
    Check(!Kms(Card, MODE_RMFB, &Legacy.fb_id));
    Set.crtc_id = Flip.crtc_id = Crtc;
    Set.set_connectors_ptr = UserAddress(&Connector);
    Set.count_connectors = Set.mode_valid = 1;
    Set.fb_id = Fb[0].fb_id;
    for (unsigned i = 0; i < sizeof(Set.mode); ++i)
        ((volatile char *)&Set.mode)[i] = ((char *)Modes)[i];
    Check(!Kms(Card, MODE_SETCRTC, &Set));
    Dirty.fb_id = Set.fb_id;
    Check(!Kms(Card, MODE_DIRTYFB, &Dirty));
    Power.value = DRM_MODE_DPMS_OFF;
    Check(!Kms(Card, MODE_OBJ_SETPROPERTY, &Power));
    Power.value = DRM_MODE_DPMS_ON;
    Check(!Kms(Card, MODE_OBJ_SETPROPERTY, &Power));
    Current.crtc_id = Crtc;
    Check(!Kms(Card, MODE_GETCRTC, &Current) && Current.mode_valid && Current.fb_id == Set.fb_id);
    Ep = Sys(epoll_create1, 0, 0, 0, 0, 0, 0);
    Check(Ep >= 0 && !Sys(epoll_ctl, Ep, 1, Card, &Watch, 0, 0));
    Check(Read(Card, 32) == -11);
    Check(!Sys(clock_gettime, 1, Before, 0, 0, 0, 0));
    Flip.fb_id = Fb[1].fb_id;
    Check(!Kms(Card, MODE_PAGE_FLIP, &Flip));
    Poll.Fd = Card;
    SetBits = (word)1 << Card;
    Check(Sys(ppoll, &Poll, 1, Zero, 0, 8, 0) == 1 && Poll.Ready == 1);
    Check(Sys(pselect6, Card + 1, &SetBits, 0, 0, Zero, 0) == 1 && SetBits);
    Check(Sys(epoll_pwait, Ep, &Ready, 1, 1000, 0, 8) == 1 && Ready.Data == 7);
    Check(Sys(read, Card, &Event, sizeof(Event), 0, 0, 0) == sizeof(Event));
    Check(!Sys(clock_gettime, 1, After, 0, 0, 0, 0));
    Check(Event.base.type == DRM_EVENT_FLIP_COMPLETE && Event.base.length == sizeof(Event));
    Check(Event.crtc_id == Crtc && Event.user_data == Flip.user_data && Event.tv_usec < 1000000);
    Check(Event.tv_sec >= Before[0] && Event.tv_sec <= After[0]);
    Check(Event.tv_sec != Before[0] || Event.tv_usec >= Before[1] / 1000);
    Check(Event.tv_sec != After[0] || Event.tv_usec <= After[1] / 1000);
    Check(!Kms(Card, WAIT_VBLANK, &Vblank) && (int)(Vblank.reply.sequence - Event.sequence) >= 0);
    /* Legacy KMS clients can request completion for the active framebuffer. */
    ++Flip.user_data;
    Check(!Kms(Card, MODE_PAGE_FLIP, &Flip));
    Check(Sys(read, Card, &Event, sizeof(Event), 0, 0, 0) == sizeof(Event));
    Check(Event.base.type == DRM_EVENT_FLIP_COMPLETE && Event.user_data == Flip.user_data);
    Check(!Sys(epoll_pwait, Ep, &Ready, 1, 0, 0, 8));
    Close(Ep);
    for (unsigned i = 0; i < 2; ++i)
    {
        Check(!Kms(Card, MODE_RMFB, &Fb[i].fb_id));
        Check(!Kms(Card, MODE_DESTROY_DUMB, &Dumb[i].handle));
    }
    Close(Card);
    Print("DRM KMS passed\n");
    TestPrime();
}
