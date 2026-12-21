/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define TS_CLIP_LIMIT 65536
#define TS_KEY 4
#define TS_MOUSE 0x8001
#define TS_UNICODE 5
#define TS_REFRESH 33

typedef struct _RDP
{
    void *Context;
    void *Standard;
    unsigned Legacy, AllowLegacy, Methods, Salted;
    uint8_t ServerRandom[32];
    unsigned Width, Height, Bpp, Channels, Clipboard, Active, Compression;
    unsigned ClipBytes, ClipTotal, ClipReady, ClipRequested, ClipLongNames;
    unsigned ColorPointer, MouseX, MouseY;
    uint16_t Client[17];
    uint8_t Packet[65536], Output[16384];
    uint8_t Clip[TS_CLIP_LIMIT + 8], Local[TS_CLIP_LIMIT];
    size_t LocalBytes;
} RDP;

int RdpTransfer(RDP *Client, void *Data, size_t Size, int Write);
int RdpSecure(RDP *Client);
int RdpInput(RDP *Client, unsigned Type, unsigned Flags, unsigned X, unsigned Y);
int RdpClipboard(RDP *Client, const uint8_t *Text, size_t Bytes);
int RdpConnect(RDP *Client);
int RdpReceive(RDP *Client);
int RdpBitmap(RDP *Client, unsigned X, unsigned Y, unsigned Width, unsigned Height, const uint32_t *Pixels);
int RdpPointer(RDP *Client, unsigned X, unsigned Y);
int RdpShape(RDP *Client, unsigned HotX, unsigned HotY, const uint8_t *Masks, int Visible);
int RdpAnnounce(RDP *Client);
unsigned StandardSettings(RDP *c, uint8_t *p, unsigned capacity);
int StandardExchange(RDP *c, const uint8_t *encrypted, unsigned size);
int StandardPacket(RDP *c, uint8_t *signature, uint8_t *data, unsigned size, int outgoing, int salted);
void StandardClose(RDP *c);
