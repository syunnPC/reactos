/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Present Weston headless Pixman views in native windows
 */

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <libweston/libweston.h>
#include <libweston/desktop.h>
#include <libweston/version.h>
#include <libweston/shell-utils.h>
#include "ntsurface_abi.h"

#if WESTON_VERSION_MAJOR != 14 || WESTON_VERSION_MINOR != 0 || WESTON_VERSION_MICRO != 2
#error This shell requires the Weston 14.0.2 backend ABI
#endif

/* Exported backend entry points and the first renderer method are private
 * to this version. Ubuntu ships the desktop API in libweston-14 itself. */
void weston_seat_init(struct weston_seat *, struct weston_compositor *, const char *);
int weston_seat_init_pointer(struct weston_seat *);
int weston_seat_init_keyboard(struct weston_seat *, struct xkb_keymap *);
void weston_seat_release(struct weston_seat *);
void notify_motion_absolute(struct weston_seat *, const struct timespec *, struct weston_coord_global);
void notify_pointer_frame(struct weston_seat *);
void notify_button(struct weston_seat *, const struct timespec *, int32_t, enum wl_pointer_button_state);
void notify_axis_source(struct weston_seat *, uint32_t);
void notify_axis(struct weston_seat *, const struct timespec *, struct weston_pointer_axis_event *);
void notify_key(struct weston_seat *, const struct timespec *, uint32_t, enum wl_keyboard_key_state,
                enum weston_key_state_update);
void notify_keyboard_focus_in(struct weston_seat *, struct wl_array *, enum weston_key_state_update);
void notify_keyboard_focus_out(struct weston_seat *);

typedef int (*READ_PIXELS)(struct weston_output *, const struct pixel_format_info *, void *,
                           uint32_t, uint32_t, uint32_t, uint32_t);

typedef struct _WINDOW WINDOW;
typedef struct
{
    struct weston_compositor *Compositor;
    struct weston_desktop *Desktop;
    struct weston_layer Layer, Background;
    struct weston_curtain *Matte;
    struct weston_seat Seat;
    struct weston_output *Output;
    struct wl_listener Frame, Destroy;
    struct wl_list Windows;
    READ_PIXELS Read;
    WINDOW *Focus;
    unsigned Next, Buttons;
} SHELL;

struct _WINDOW
{
    struct wl_list Link;
    SHELL *Shell;
    struct weston_desktop_surface *Desktop;
    struct weston_view *View;
    struct wl_listener Metadata;
    struct wl_event_source *Input;
    WINDOW *Owner;
    int Fd, X, Y, Width, Height;
    uint32_t *Pixels;
    bool FullDamage, Seen, Frameless;
};

static void
Action(WINDOW *Window, unsigned Code)
{
    if (Window && Window->Fd >= 0)
        ioctl(Window->Fd, NTS_ACTION, &Code);
}

static void
Focus(SHELL *Shell, WINDOW *Window)
{
    struct wl_array Empty = {0};

    if (Shell->Focus == Window)
        return;
    if (Shell->Focus)
    {
        weston_desktop_surface_set_activated(Shell->Focus->Desktop, false);
        notify_keyboard_focus_out(&Shell->Seat);
    }
    Shell->Focus = Window;
    if (Window)
    {
        notify_keyboard_focus_in(&Shell->Seat, &Empty, STATE_UPDATE_AUTOMATIC);
        weston_view_activate_input(Window->View, &Shell->Seat, WESTON_ACTIVATE_FLAG_NONE);
        weston_desktop_surface_set_activated(Window->Desktop, true);
    }
}

static unsigned
Key(unsigned Code)
{
    static const unsigned Extended[128] = {
        [0x1c] = KEY_KPENTER, [0x1d] = KEY_RIGHTCTRL, [0x35] = KEY_KPSLASH, [0x37] = KEY_SYSRQ,
        [0x38] = KEY_RIGHTALT, [0x47] = KEY_HOME, [0x48] = KEY_UP, [0x49] = KEY_PAGEUP,
        [0x4b] = KEY_LEFT, [0x4d] = KEY_RIGHT, [0x4f] = KEY_END, [0x50] = KEY_DOWN,
        [0x51] = KEY_PAGEDOWN, [0x52] = KEY_INSERT, [0x53] = KEY_DELETE, [0x5b] = KEY_LEFTMETA,
        [0x5c] = KEY_RIGHTMETA, [0x5d] = KEY_COMPOSE
    };
    return Code & 256 ? Extended[Code & 127] : Code;
}

static void
Dispatch(WINDOW *Window, const struct nts_event *Event)
{
    SHELL *Shell = Window->Shell;
    struct weston_seat *Seat = &Shell->Seat;
    WINDOW *Top = Window->Owner ? Window->Owner : Window;
    struct timespec Time;
    struct weston_pointer_axis_event Axis = {0};
    struct weston_coord_global Point = {{Window->X + Event->x, Window->Y + Event->y}};
    unsigned Button, Code = Event->code;

    clock_gettime(CLOCK_MONOTONIC, &Time);
    switch (Event->type)
    {
        case NTS_CLOSE:
            if (Window->Owner)
                weston_seat_break_desktop_grabs(Seat);
            else
                weston_desktop_surface_close(Window->Desktop);
            break;
        case NTS_RESIZE:
            if (!Window->Owner && Event->x > 0 && Event->y > 0 &&
                (Window->Width != Event->x || Window->Height != Event->y))
            {
                weston_desktop_surface_set_size(Window->Desktop, Event->x, Event->y);
            }
            break;
        case NTS_FOCUS:
            if (Event->value || Shell->Focus == Top)
                Focus(Shell, Event->value ? Top : NULL);
            break;
        case NTS_KEY:
            if (Shell->Focus == Top && Key(Code))
                notify_key(Seat, &Time, Key(Code), Event->value, STATE_UPDATE_AUTOMATIC);
            break;
        case NTS_MOTION:
        case NTS_BUTTON:
        case NTS_SCROLL:
            if (Event->type == NTS_BUTTON && Event->value)
                Focus(Shell, Top);
            notify_motion_absolute(Seat, &Time, Point);
            if (Event->type == NTS_BUTTON)
            {
                Button = Code == 1 ? BTN_LEFT : Code == 2 ? BTN_MIDDLE : BTN_RIGHT;
                unsigned Bit = 1u << (Button - BTN_LEFT);
                if (!!(Shell->Buttons & Bit) != !!Event->value)
                {
                    Shell->Buttons ^= Bit;
                    notify_button(Seat, &Time, Button, Event->value);
                }
            }
            if (Event->type == NTS_SCROLL)
            {
                Axis.axis = WL_POINTER_AXIS_VERTICAL_SCROLL;
                Axis.value = -Event->value / 12.0;
                Axis.has_discrete = true;
                Axis.discrete = -Event->value / 120;
                notify_axis_source(Seat, WL_POINTER_AXIS_SOURCE_WHEEL);
                notify_axis(Seat, &Time, &Axis);
            }
            notify_pointer_frame(Seat);
            break;
        case NTS_INPUT_LOST:
            for (Button = BTN_LEFT; Button <= BTN_MIDDLE; ++Button)
                if (Shell->Buttons & (1u << (Button - BTN_LEFT)))
                    notify_button(Seat, &Time, Button, WL_POINTER_BUTTON_STATE_RELEASED);
            Shell->Buttons = 0;
            notify_pointer_frame(Seat);
            if (Shell->Focus == Top)
            {
                Focus(Shell, NULL);
                Focus(Shell, Top);
            }
            break;
    }
}

static int
Input(int Fd, uint32_t Mask, void *Data)
{
    struct nts_event Events[32];
    ssize_t Length;
    WINDOW *Window = Data;

    while ((Length = read(Fd, Events, sizeof(Events))) > 0)
        for (size_t i = 0; i < (size_t)Length / sizeof(*Events); ++i)
            Dispatch(Window, &Events[i]);
    if (!Length || (errno != EAGAIN && errno != EINTR) || (Mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
    {
        wl_event_source_remove(Window->Input);
        Window->Input = NULL;
        if (!Window->Owner)
            weston_desktop_surface_close(Window->Desktop);
    }
    return 0;
}

static void
Title(WINDOW *Window, char *Text)
{
    const char *Name = weston_desktop_surface_get_title(Window->Desktop);
    if (!Name || !*Name)
        Name = weston_desktop_surface_get_app_id(Window->Desktop);
    int Length = snprintf(Text, NTS_CAPTION, "%s", Name && *Name ? Name : "Linux");
    if (Length >= NTS_CAPTION)
    {
        int End = NTS_CAPTION - 1;
        while ((Name[End] & 0xc0) == 0x80)
            --End;
        Text[End] = 0;
    }
}

static void
Metadata(struct wl_listener *Listener, void *Data)
{
    WINDOW *Window = wl_container_of(Listener, Window, Metadata);
    char Text[NTS_CAPTION] = {0};
    Title(Window, Text);
    if (Window->Fd >= 0)
        ioctl(Window->Fd, NTS_TITLE, Text);
}

static void
Release(WINDOW *Window)
{
    if (Window->Input)
        wl_event_source_remove(Window->Input);
    if (Window->Pixels)
        munmap(Window->Pixels, Window->Width * Window->Height * 4);
    if (Window->Fd >= 0)
        close(Window->Fd);
    Window->Fd = -1;
    Window->Input = NULL;
    Window->Pixels = NULL;
    Window->Width = Window->Height = 0;
}

static bool
Configure(WINDOW *Window, int Width, int Height)
{
    SHELL *Shell = Window->Shell;
    struct nts_buffer Buffer = {Width, Height, NTS_XRGB};
    struct nts_placement Place;
    void *Pixels;

    if (Width <= 0 || Height <= 0 || Width > Shell->Output->width || Height > Shell->Output->height)
        return false;
    if (Window->Fd < 0)
    {
        struct nts_create Create = {Width, Height, 0, -1, ""};
        struct wl_event_loop *Loop = wl_display_get_event_loop(Shell->Compositor->wl_display);
        if (Window->Owner)
        {
            Create.flags = NTS_POPUP;
            Create.owner = Window->Owner->Fd;
        }
        else
        {
            if (Window->Frameless)
                Create.flags = NTS_FRAMELESS;
            Title(Window, Create.title);
        }
        Window->Fd = open("/dev/ntsurface", O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (Window->Fd < 0 || ioctl(Window->Fd, NTS_CREATE, &Create) < 0)
            goto Failure;
        Window->Input = wl_event_loop_add_fd(Loop, Window->Fd, WL_EVENT_READABLE, Input, Window);
        if (!Window->Input)
            goto Failure;
        if (!Window->Owner)
        {
            unsigned Index = Shell->Next++ % 8;
            Place = (struct nts_placement){32 + 92 * Index, 56 + 48 * Index, Width, Height, 0};
            ioctl(Window->Fd, NTS_MOVE_RESIZE, &Place);
        }
    }
    if (Width == Window->Width && Height == Window->Height)
        return true;
    if (ioctl(Window->Fd, NTS_BUFFER, &Buffer) < 0)
        goto Failure;
    Pixels = mmap(NULL, Width * Height * 4, PROT_READ | PROT_WRITE, MAP_SHARED, Window->Fd, 0);
    if (Pixels == MAP_FAILED)
        goto Failure;
    if (Window->Pixels)
        munmap(Window->Pixels, Window->Width * Window->Height * 4);
    Window->Pixels = Pixels;
    Window->Width = Width;
    Window->Height = Height;
    Window->FullDamage = true;
    return true;

Failure:
    weston_log("ntseamless: native surface failed: %s\n", strerror(errno));
    Release(Window);
    return false;
}

/* Keep top-level trees disjoint so Pixman can paint obscured native windows.
 * Leave space around each view for xdg_popup children. */
static bool
Place(WINDOW *Window, int Width, int Height)
{
    SHELL *Shell = Window->Shell;
    WINDOW *Other;
    int Right = Shell->Output->width, Bottom = Shell->Output->height;
    int Margin = Width + 256 <= Right && Height + 256 <= Bottom ? 128 : 0;

    for (int Y = Margin; Y <= Bottom - Height; Y += 64)
    {
        int X = Margin;
        while (X <= Right - Width)
        {
            int Next = X;
            wl_list_for_each(Other, &Shell->Windows, Link)
            {
                if (Other == Window || Other->Owner || !Other->Pixels)
                    continue;
                if (X < Other->X + Other->Width + Margin && X + Width + Margin > Other->X &&
                    Y < Other->Y + Other->Height + Margin && Y + Height + Margin > Other->Y)
                    Next = Other->X + Other->Width + Margin;
            }
            if (Next == X)
            {
                Window->X = X;
                Window->Y = Y;
                return true;
            }
            X = Next;
        }
    }
    return false;
}

static void
Added(struct weston_desktop_surface *Desktop, void *Data)
{
    SHELL *Shell = Data;
    WINDOW *Window = calloc(1, sizeof(*Window));

    if (!Window || !(Window->View = weston_desktop_surface_create_view(Desktop)))
    {
        free(Window);
        weston_desktop_surface_close(Desktop);
        return;
    }
    Window->Fd = -1;
    Window->Shell = Shell;
    Window->Desktop = Desktop;
    Window->Metadata.notify = Metadata;
    weston_desktop_surface_add_metadata_listener(Desktop, &Window->Metadata);
    weston_desktop_surface_set_user_data(Desktop, Window);
    wl_list_insert(Shell->Windows.prev, &Window->Link);
}

static void
Drop(WINDOW *Window)
{
    Release(Window);
    wl_list_remove(&Window->Link);
    free(Window);
}

static void
Removed(struct weston_desktop_surface *Desktop, void *Data)
{
    SHELL *Shell = Data;
    WINDOW *Window = weston_desktop_surface_get_user_data(Desktop), *Child, *Next;

    if (!Window)
        return;
    wl_list_for_each_safe(Child, Next, &Shell->Windows, Link)
        if (Child->Owner == Window)
            Drop(Child);
    if (Shell->Focus == Window)
        Focus(Shell, NULL);
    wl_list_remove(&Window->Metadata.link);
    weston_desktop_surface_set_user_data(Desktop, NULL);
    weston_desktop_surface_unlink_view(Window->View);
    weston_view_destroy(Window->View);
    Drop(Window);
}

static void
Committed(struct weston_desktop_surface *Desktop, struct weston_coord_surface Offset, void *Data)
{
    WINDOW *Window = weston_desktop_surface_get_user_data(Desktop);
    struct weston_surface *Surface = weston_desktop_surface_get_surface(Desktop);
    SHELL *Shell = Data;

    if (!Window || !Surface->width || !Surface->height)
        return;
    /* Exclude client-side shadow margins from the host client area. */
    struct weston_geometry Geometry = weston_desktop_surface_get_geometry(Desktop);
    if (Geometry.width <= 0 || Geometry.height <= 0 || Geometry.x < 0 || Geometry.y < 0 ||
        Geometry.x > Surface->width - Geometry.width || Geometry.y > Surface->height - Geometry.height)
        Geometry = (struct weston_geometry){0, 0, Surface->width, Surface->height};
    if (Window->Fd < 0)
        Window->Frameless = Geometry.x > 0 || Geometry.y > 0;
    if (Window->Width != Geometry.width || Window->Height != Geometry.height)
    {
        if (!Place(Window, Geometry.width, Geometry.height) || !Configure(Window, Geometry.width, Geometry.height))
        {
            weston_desktop_surface_close(Desktop);
            return;
        }
        struct weston_coord_global Position = {{Window->X - Geometry.x, Window->Y - Geometry.y}};
        weston_view_set_position(Window->View, Position);
        weston_view_update_transform(Window->View);
    }
    if (!weston_surface_is_mapped(Surface))
    {
        weston_surface_map(Surface);
        weston_view_move_to_layer(Window->View, &Shell->Layer.view_list);
        weston_desktop_surface_propagate_layer(Desktop);
        Focus(Shell, Window);
    }
}

static void
Present(WINDOW *Window, pixman_region32_t *Damage)
{
    SHELL *Shell = Window->Shell;
    struct nts_damage Submit = {0};
    pixman_region32_t Region;
    pixman_box32_t *Boxes;
    int Count;

    pixman_region32_init_rect(&Region, Window->X, Window->Y, Window->Width, Window->Height);
    if (!Window->FullDamage)
        pixman_region32_intersect(&Region, &Region, Damage);
    Boxes = pixman_region32_rectangles(&Region, &Count);
    if (Count > NTS_MAX_RECTS)
    {
        Boxes = pixman_region32_extents(&Region);
        Count = 1;
    }
    for (int i = 0; i < Count; ++i)
    {
        int X = Boxes[i].x1, Y = Boxes[i].y1;
        int Width = Boxes[i].x2 - X, Height = Boxes[i].y2 - Y;
        int Left = X - Window->X, Top = Y - Window->Y;
        uint32_t *Dest = Window->Pixels + Top * Window->Width + Left;
        /* read_pixels produces packed rows. Full-width bands can be read
         * straight into the shared section in a single call. */
        int Rows = Width == Window->Width ? Height : 1;
        for (int Row = 0; Row < Height; Row += Rows)
        {
            if (Shell->Read(Shell->Output, Shell->Compositor->read_format, Dest, X, Y + Row, Width, Rows) < 0)
                goto Done;
            Dest += Window->Width;
        }
        Submit.rects[Submit.count++] = (struct nts_rect){Left, Top, Width, Height};
    }
    if (Submit.count && ioctl(Window->Fd, NTS_PRESENT, &Submit) == 0)
        Window->FullDamage = false;
Done:
    pixman_region32_fini(&Region);
}

/* libweston-desktop owns xdg_popup views, including their transforms and
 * grabs. Mirror their rendered rectangles in owned, non-activating HWNDs. */
static void
Popup(SHELL *Shell, struct weston_view *View)
{
    struct weston_view *Root = View;
    struct weston_surface *Surface = View->surface;
    struct weston_coord_global Point;
    WINDOW *Owner, *Window;
    struct nts_placement Place;
    int X, Y;

    while (Root->geometry.parent)
        Root = Root->geometry.parent;
    if (Root == View || !weston_surface_is_desktop_surface(Surface) ||
        !weston_surface_is_desktop_surface(Root->surface) || !weston_view_is_mapped(View))
        return;
    Owner = weston_desktop_surface_get_user_data(weston_surface_get_desktop_surface(Root->surface));
    if (!Owner || !Owner->Pixels)
        return;
    Point = weston_coord_surface_to_global(View, weston_coord_surface(0, 0, Surface));
    X = Point.c.x;
    Y = Point.c.y;
    if (X < 0 || Y < 0 || X + Surface->width > Shell->Output->width ||
        Y + Surface->height > Shell->Output->height)
        return;
    wl_list_for_each(Window, &Shell->Windows, Link)
        if (Window->Owner == Owner && Window->View == View)
            goto Found;
    Window = calloc(1, sizeof(*Window));
    if (!Window)
        return;
    Window->Shell = Shell;
    Window->Owner = Owner;
    Window->View = View;
    Window->Fd = -1;
    wl_list_insert(&Shell->Windows, &Window->Link);
Found:
    Window->Seen = true;
    if (Window->X == X && Window->Y == Y && Window->Width == Surface->width && Window->Height == Surface->height)
        return;
    if (!Configure(Window, Surface->width, Surface->height))
        return;
    Window->X = X;
    Window->Y = Y;
    Window->FullDamage = true;
    if (ioctl(Owner->Fd, NTS_GET_PLACEMENT, &Place) == 0)
    {
        Place.x += X - Owner->X;
        Place.y += Y - Owner->Y;
        Place.width = Window->Width;
        Place.height = Window->Height;
        ioctl(Window->Fd, NTS_MOVE_RESIZE, &Place);
    }
}

static void
Frame(struct wl_listener *Listener, void *Damage)
{
    SHELL *Shell = wl_container_of(Listener, Shell, Frame);
    struct weston_view *View;
    WINDOW *Window, *Next;

    wl_list_for_each(View, &Shell->Layer.view_list.link, layer_link.link)
        if (View->geometry.parent)
            Popup(Shell, View);
    wl_list_for_each_safe(Window, Next, &Shell->Windows, Link)
    {
        if (Window->Owner && !Window->Seen)
        {
            Drop(Window);
            continue;
        }
        Window->Seen = false;
        if (Window->Pixels)
            Present(Window, Damage);
    }
}

static void
BeginDrag(struct weston_desktop_surface *Desktop, struct weston_seat *Seat, uint32_t Serial, unsigned Code)
{
    struct weston_pointer *Pointer = weston_seat_get_pointer(Seat);
    WINDOW *Window = weston_desktop_surface_get_user_data(Desktop);
    if (Window && Pointer && Pointer->button_count && Pointer->grab_serial == Serial &&
        Window->Shell->Focus == Window)
        Action(Window, Code);
}

static void
Move(struct weston_desktop_surface *Desktop, struct weston_seat *Seat, uint32_t Serial, void *Data)
{
    BeginDrag(Desktop, Seat, Serial, NTS_BEGIN_MOVE);
}

static void
Resize(struct weston_desktop_surface *Desktop, struct weston_seat *Seat, uint32_t Serial,
       enum weston_desktop_surface_edge Edge, void *Data)
{
    static const unsigned Actions[] = {0, NTS_SIZE_TOP, NTS_SIZE_BOTTOM, 0, NTS_SIZE_LEFT,
        NTS_SIZE_TOP_LEFT, NTS_SIZE_BOTTOM_LEFT, 0, NTS_SIZE_RIGHT, NTS_SIZE_TOP_RIGHT, NTS_SIZE_BOTTOM_RIGHT};
    if ((unsigned)Edge < sizeof(Actions) / sizeof(Actions[0]) && Actions[Edge])
        BeginDrag(Desktop, Seat, Serial, Actions[Edge]);
}

static void
Maximize(struct weston_desktop_surface *Desktop, bool Set, void *Data)
{
    Action(weston_desktop_surface_get_user_data(Desktop), Set ? NTS_MAXIMIZE : NTS_RESTORE);
    weston_desktop_surface_set_maximized(Desktop, Set);
}

static void
Fullscreen(struct weston_desktop_surface *Desktop, bool Set, struct weston_output *Output, void *Data)
{
    Action(weston_desktop_surface_get_user_data(Desktop), Set ? NTS_FULLSCREEN : NTS_RESTORE);
    weston_desktop_surface_set_fullscreen(Desktop, Set);
}

static void
Minimize(struct weston_desktop_surface *Desktop, void *Data)
{
    Action(weston_desktop_surface_get_user_data(Desktop), NTS_MINIMIZE);
}

static const struct weston_desktop_api DesktopApi = {
    .struct_size = sizeof(DesktopApi),
    .surface_added = Added,
    .surface_removed = Removed,
    .committed = Committed,
    .move = Move,
    .resize = Resize,
    .maximized_requested = Maximize,
    .fullscreen_requested = Fullscreen,
    .minimized_requested = Minimize
};

static void
Destroy(struct wl_listener *Listener, void *Data)
{
    SHELL *Shell = wl_container_of(Listener, Shell, Destroy);
    WINDOW *Window;

    wl_list_remove(&Shell->Destroy.link);
    wl_list_remove(&Shell->Frame.link);
    while (!wl_list_empty(&Shell->Windows))
    {
        Window = wl_container_of(Shell->Windows.next, Window, Link);
        if (Window->Owner)
            Drop(Window);
        else
            Removed(Window->Desktop, Shell);
    }
    weston_desktop_destroy(Shell->Desktop);
    weston_seat_release(&Shell->Seat);
    if (Shell->Matte)
        weston_shell_utils_curtain_destroy(Shell->Matte);
    weston_layer_fini(&Shell->Background);
    weston_layer_fini(&Shell->Layer);
    free(Shell);
}

WL_EXPORT int
wet_shell_init(struct weston_compositor *Compositor, int *Argc, char *Argv[])
{
    int Major, Minor, Micro;
    SHELL *Shell;

    weston_version(&Major, &Minor, &Micro);
    if (Major != 14 || Minor != 0 || Micro != 2 || wl_list_empty(&Compositor->output_list))
        return -1;
    Shell = calloc(1, sizeof(*Shell));
    if (!Shell)
        return -1;
    Shell->Compositor = Compositor;
    Shell->Output = wl_container_of(Compositor->output_list.next, Shell->Output, link);
    memcpy(&Shell->Read, Compositor->renderer, sizeof(Shell->Read));
    wl_list_init(&Shell->Windows);
    weston_layer_init(&Shell->Background, Compositor);
    weston_layer_set_position(&Shell->Background, WESTON_LAYER_POSITION_BACKGROUND);
    weston_layer_init(&Shell->Layer, Compositor);
    weston_layer_set_position(&Shell->Layer, WESTON_LAYER_POSITION_NORMAL);
    weston_seat_init(&Shell->Seat, Compositor, "ntsurface");
    Shell->Frame.notify = Frame;
    wl_signal_add(&Shell->Output->frame_signal, &Shell->Frame);
    Shell->Destroy.notify = Destroy;
    wl_signal_add(&Compositor->destroy_signal, &Shell->Destroy);
    /* XRGB targets need an opaque base for repeatable alpha blending.
     * The native manager supplies the pointer independently of the pixels. */
    struct weston_curtain_params Params = {
        .width = Shell->Output->width, .height = Shell->Output->height,
        .r = 0.23f, .g = 0.43f, .b = 0.65f, .a = 1.0f
    };
    Shell->Matte = weston_shell_utils_curtain_create(Compositor, &Params);
    if (!Shell->Matte)
        return -1;
    weston_view_move_to_layer(Shell->Matte->view, &Shell->Background.view_list);
    weston_layer_unset_position(&Compositor->cursor_layer);
    if (weston_seat_init_pointer(&Shell->Seat) < 0 || weston_seat_init_keyboard(&Shell->Seat, NULL) < 0)
        return -1;
    Shell->Desktop = weston_desktop_create(Compositor, &DesktopApi, Shell);
    return Shell->Desktop ? 0 : -1;
}
