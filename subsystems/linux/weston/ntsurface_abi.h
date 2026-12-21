/* SPDX-License-Identifier: GPL-2.0-or-later
 * /dev/ntsurface. All integers are 32-bit, including on 64-bit hosts.
 * Titles are NUL-terminated UTF-8. One open description owns one window.
 */
#pragma once

#define NTS_CREATE        0x4e01
#define NTS_BUFFER        0x4e02
#define NTS_PRESENT       0x4e03
#define NTS_TITLE         0x4e04
#define NTS_GET_PLACEMENT 0x4e05
#define NTS_MOVE_RESIZE   0x4e06
#define NTS_ACTION        0x4e07
#define NTS_CLIP_QUERY    0x4e08
#define NTS_CLIP_GET      0x4e09
#define NTS_CLIP_SET      0x4e0a

#define NTS_CLIP_LIMIT (64u * 1024 * 1024)
enum nts_clip_format { NTS_TEXT_UTF8, NTS_HTML, NTS_PNG, NTS_URIS, NTS_CLIP_COUNT };

/* QUERY subscribes the fd to clipboard events, even without a window.
 * GET takes one bit and a capacity, returning the required length on ENOSPC.
 * SET replaces the whole selection. Bytes follow this header in bit order.
 * Both transfers require the generation from QUERY and return EAGAIN if stale. */
struct nts_clip
{
    unsigned generation, formats, length[NTS_CLIP_COUNT];
};

#define NTS_FRAMELESS 1
#define NTS_POPUP     2
#define NTS_XRGB      1
#define NTS_ARGB      3
#define NTS_MAX_RECTS 32
#define NTS_CAPTION   256

struct nts_create
{
    unsigned width, height, flags;
    int owner;
    char title[NTS_CAPTION];
};

struct nts_buffer
{
    unsigned width, height, format;
};

struct nts_rect
{
    unsigned x, y, width, height;
};

struct nts_damage
{
    unsigned count; /* Zero presents the full buffer. */
    struct nts_rect rects[NTS_MAX_RECTS];
};

struct nts_placement
{
    int x, y;
    unsigned width, height, state;
};

enum nts_action
{
    NTS_RESTORE = 1, NTS_MINIMIZE, NTS_MAXIMIZE, NTS_FULLSCREEN, NTS_ACTIVATE,
    NTS_RAISE, NTS_LOWER, NTS_HIDE_FRAME, NTS_SHOW_FRAME, NTS_FIT, NTS_STRETCH,
    NTS_GUEST_CURSOR, NTS_HOST_CURSOR, NTS_BEGIN_MOVE, NTS_SIZE_LEFT, NTS_SIZE_RIGHT,
    NTS_SIZE_TOP, NTS_SIZE_TOP_LEFT, NTS_SIZE_TOP_RIGHT, NTS_SIZE_BOTTOM,
    NTS_SIZE_BOTTOM_LEFT, NTS_SIZE_BOTTOM_RIGHT
};

enum nts_event_type
{
    NTS_CLOSE = 1, NTS_RESIZE, NTS_FOCUS, NTS_KEY, NTS_TEXT, NTS_MOTION,
    NTS_BUTTON, NTS_SCROLL, NTS_INPUT_LOST, NTS_OUTPUTS_CHANGED,
    NTS_BUFFER_RELEASED, NTS_CLIPBOARD_CHANGED
};

struct nts_event
{
    unsigned type;
    int x, y;
    unsigned code;
    int value;
};
