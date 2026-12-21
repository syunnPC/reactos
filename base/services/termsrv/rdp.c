/* SPDX-License-Identifier: GPL-2.0-or-later
 * MS-RDPBCGR slow-path output, fast/slow input and MS-RDPECLIP.
 */
#include "rdp.h"
#include <string.h>

#define USER_ID 1002
#define IO_ID 1003
#define SHARE_ID 0x103ea
#define MCS_HEADER 15
#define DATA_HEADER 18
#define CF_UNICODE 13

static unsigned Get16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static uint32_t Get32(const uint8_t *p)
{
    return Get16(p) | ((uint32_t)Get16(p + 2) << 16);
}

static unsigned Network16(const uint8_t *p)
{
    return (p[0] << 8) | p[1];
}

static void Set16(uint8_t *p, unsigned n)
{
    p[0] = n;
    p[1] = n >> 8;
}

static void Set32(uint8_t *p, uint32_t n)
{
    Set16(p, n);
    Set16(p + 2, n >> 16);
}

static void Big16(uint8_t *p, unsigned n)
{
    p[0] = n >> 8;
    p[1] = n;
}

/* Read exactly one TPKT or fast-path input packet. */
static int Packet(RDP *c, unsigned *Fast, uint8_t **Data, unsigned *Size)
{
    uint8_t *p = c->Packet;
    unsigned n, header;
    if (!RdpTransfer(c, p, 2, 0))
        return 0;
    if (p[0] == 3)
    {
        if (p[1] || !RdpTransfer(c, p + 2, 2, 0))
            return 0;
        n = Network16(p + 2);
        header = 4;
        if (n < 7)
            return 0;
    }
    else
    {
        if (!Fast || (p[0] & (c->Standard ? 0x83 : 0xc3)) != (c->Standard ? 0x80 : 0))
            return 0;
        header = 2;
        n = p[1];
        if (n & 128)
        {
            if (!RdpTransfer(c, p + 2, 1, 0))
                return 0;
            n = ((n & 127) << 8) | p[2];
            header++;
        }
    }
    if (n <= header || !RdpTransfer(c, p + header, n - header, 0))
        return 0;
    if (Fast)
        *Fast = header != 4;
    *Data = p + header;
    *Size = n - header;
    return 1;
}

static int X224(RDP *c, uint8_t **p, unsigned *n)
{
    if (!Packet(c, NULL, p, n) || *n < 4 || memcmp(*p, "\x02\xf0\x80", 3))
        return 0;
    *p += 3;
    *n -= 3;
    return 1;
}

static int SendX224(RDP *c, unsigned count)
{
    memcpy(c->Output, "\x03\x00\x00\x00\x02\xf0\x80", 7);
    Big16(c->Output + 2, count + 7);
    return RdpTransfer(c, c->Output, count + 7, 1);
}

static int SendChannel(RDP *c, unsigned Channel, unsigned n, int protect)
{
    uint8_t *p = c->Output + 7;
    if (n > sizeof(c->Output) - MCS_HEADER)
        return 0;
    if (protect && c->Standard)
    {
        uint8_t *body = c->Output + MCS_HEADER;
        if (n > sizeof(c->Output) - MCS_HEADER - 12) return 0;
        memmove(body + 12, body, n);
        Set32(body, c->Salted ? 0x808 : 8);
        if (!StandardPacket(c, body + 4, body + 12, n, 1, c->Salted)) return 0;
        n += 12;
    }
    p[0] = 0x68;
    Big16(p + 1, USER_ID - 1001);
    Big16(p + 3, Channel);
    p[5] = 0x70;
    Big16(p + 6, 0x8000 | n);
    return SendX224(c, n + 8);
}

static int SendShare(RDP *c, unsigned Type, unsigned Size)
{
    uint8_t *p = c->Output + MCS_HEADER;
    Set16(p, Size);
    Set16(p + 2, Type | 0x10);
    Set16(p + 4, USER_ID);
    Set32(p + 6, SHARE_ID);
    return SendChannel(c, IO_ID, Size, 1);
}

static int SendData(RDP *c, unsigned Type, const void *Data, unsigned Size)
{
    uint8_t *p = c->Output + MCS_HEADER;
    if (Size > sizeof(c->Output) - MCS_HEADER - DATA_HEADER)
        return 0;
    p[10] = 0;
    p[11] = 1;
    Set16(p + 12, Size + DATA_HEADER);
    p[14] = Type;
    memset(p + 15, 0, 3);
    if (Data != p + DATA_HEADER)
        memcpy(p + DATA_HEADER, Data, Size);
    return SendShare(c, 7, Size + DATA_HEADER);
}

static int Negotiate(RDP *c, uint32_t *Protocols)
{
    uint8_t *p, *answer = c->Output;
    unsigned n, offset = 7;

    if (!Packet(c, NULL, &p, &n) || n < 7 || p[0] + 1u != n || p[1] != 0xe0)
        return 0;
    if (n >= 14 && !memcmp(p + 7, "Cookie:", 7))
    {
        while (offset + 1 < n && Network16(p + offset) != 0x0d0a)
            ++offset;
        offset += 2;
    }
    *Protocols = 0;
    if (offset < n)
    {
        if (n - offset < 8 || p[offset] != 1 || Get16(p + offset + 2) != 8)
            return 0;
        *Protocols = Get32(p + offset + 4);
    }
    memcpy(answer, "\x03\x00\x00\x13\x0e\xd0\x00\x00\x12\x34\x00\x02\x00\x08\x00\x01\x00\x00\x00", 19);
    memcpy(answer + 6, p + 4, 2);
    if (!*Protocols && c->AllowLegacy)
    {
        c->Legacy = 1;
        Set32(answer + 15, 0);
        if (offset == n)
        {
            answer[3] = 11;
            answer[4] = 6;
        }
        return RdpTransfer(c, answer, answer[3], 1);
    }
    if (!(*Protocols & 1))
        answer[11] = 3; /* SSL_REQUIRED_BY_SERVER */
    return RdpTransfer(c, answer, 19, 1) && (*Protocols & 1) && RdpSecure(c);
}

/* Decode a definite-length BER value inside its parent. */
static int Ber(uint8_t **pos, uint8_t *end, unsigned tag, uint8_t **value, unsigned *length)
{
    uint8_t *p = *pos;
    unsigned n;
    if (end - p < 2 || *p++ != tag)
        return 0;
    n = *p++;
    if (n == 0x81 && p < end)
        n = *p++;
    else if (n == 0x82 && end - p >= 2)
    {
        n = Network16(p);
        p += 2;
    }
    else if (n & 128)
        return 0;
    if (n > (unsigned)(end - p))
        return 0;
    *value = p;
    *length = n;
    *pos = p + n;
    return 1;
}

static int ReadSettings(RDP *c)
{
    static const uint8_t fields[] = {4, 4, 1, 0x30, 0x30, 0x30, 4};
    uint8_t *p, *end, *value;
    unsigned n, i, length, type, core = 0, network = 0;

    if (!X224(c, &p, &n) || n < 3 || p[0] != 0x7f)
        return 0;
    end = p + n;
    ++p;
    if (!Ber(&p, end, 0x65, &value, &length) || p != end)
        return 0;
    p = value;
    for (i = 0; i < sizeof(fields); ++i)
        if (!Ber(&p, end, fields[i], &value, &length))
            return 0;
    if (p != end || length < 20)
        return 0;

    /* T.124 ConferenceCreateRequest, non-standard H.221 key. */
    p = value;
    while (end - p >= 5 && memcmp(p, "Duca", 4))
        ++p;
    if (end - p < 5)
        return 0;
    p += 4;
    n = *p++;
    if (n & 128)
    {
        if (p == end) return 0;
        n = ((n & 127) << 8) | *p++;
    }
    if (n != (unsigned)(end - p))
        return 0;
    while (end - p >= 4)
    {
        type = Get16(p);
        length = Get16(p + 2);
        if (length < 4 || length > (unsigned)(end - p))
            return 0;
        if (type == 0xc001)
        {
            if (core++ || length < 132)
                return 0;
            c->Width = Get16(p + 8);
            c->Height = Get16(p + 10);
            if (c->Width < 320 || c->Width > 4096 || c->Height < 200 || c->Height > 2160)
                return 0;
            for (i = 0; i < 16; ++i)
                c->Client[i] = Get16(p + 24 + 2 * i);
            c->Client[16] = 0;
            c->Bpp = length >= 142 && Get16(p + 140) >= 24 ? 24 : 16;
            if (length >= 146 && (Get16(p + 144) & 2) && (Get16(p + 142) & 8))
                c->Bpp = 32;
        }
        else if (type == 0xc002 && length >= 12)
            c->Methods = Get32(p + 4) | Get32(p + 8);
        else if (type == 0xc003)
        {
            if (network++ || length < 8)
                return 0;
            c->Channels = Get32(p + 4);
            if (c->Channels > 31 || length != 8 + 12 * c->Channels)
                return 0;
            for (i = 0; i < c->Channels; ++i)
                if (!memcmp(p + 8 + 12 * i, "cliprdr", 8))
                    c->Clipboard = IO_ID + 1 + i;
        }
        p += length;
    }
    return core && p == end && (!c->Legacy || (c->Methods & 2));
}

static int SendSettings(RDP *c, uint32_t Protocols)
{
    static const uint8_t parameters[] = {
        10,1,0, 2,1,0, 0x30,26, 2,1,34, 2,1,3, 2,1,0, 2,1,1,
        2,1,0, 2,1,1, 2,3,0,255,248, 2,1,2
    };
    static const uint8_t gcc[] = {
        0,5,0,20,124,0,1,42,20,118,10,1,1,0,1,192,0,'M','c','D','n'
    };
    uint8_t *start = c->Output + 7, *p = start + 5, *octets, *blocks;
    unsigned i, netSize = 8 + 2 * (c->Channels + (c->Channels & 1));

    memcpy(p, parameters, sizeof(parameters));
    p += sizeof(parameters);
    octets = p;
    p += 4;
    memcpy(p, gcc, sizeof(gcc));
    p += sizeof(gcc);
    blocks = p;
    p += 2;
    Set16(p, 0xc01);
    Set16(p + 2, 12);
    Set32(p + 4, 0x80004);
    Set32(p + 8, Protocols);
    p += 12;
    memset(p, 0, netSize);
    Set16(p, 0xc03);
    Set16(p + 2, netSize);
    Set16(p + 4, IO_ID);
    Set16(p + 6, c->Channels);
    for (i = 0; i < c->Channels; ++i)
        Set16(p + 8 + 2 * i, IO_ID + 1 + i);
    p += netSize;
    Set16(p, 0xc02);
    if (c->Legacy)
    {
        unsigned security = StandardSettings(c, p + 4, c->Output + sizeof(c->Output) - p - 4);
        if (!security) return 0;
        Set16(p + 2, 4 + security);
        p += security + 4;
    }
    else
    {
        Set16(p + 2, 12);
        memset(p + 4, 0, 8);
        p += 12;
    }
    Big16(blocks, 0x8000 | (p - blocks - 2));
    octets[0] = 4;
    octets[1] = 0x82;
    Big16(octets + 2, p - octets - 4);
    start[0] = 0x7f;
    start[1] = 0x66;
    start[2] = 0x82;
    Big16(start + 3, p - start - 5);
    return SendX224(c, p - start);
}

static int Join(RDP *c)
{
    uint8_t *p, *out = c->Output + 7;
    unsigned i, n, id;
    uint8_t joined[33] = {0};

    if (!X224(c, &p, &n) || *p != 4 || !X224(c, &p, &n) || *p != 0x28)
        return 0;
    memcpy(out, "\x2e\x00\x00\x01", 4);
    if (!SendX224(c, 4)) return 0;
    for (i = 0; i < c->Channels + 2; ++i)
    {
        if (!X224(c, &p, &n) || n != 5 || *p != 0x38 || Network16(p + 1) != 1)
            return 0;
        id = Network16(p + 3);
        if (id < USER_ID || id > IO_ID + c->Channels || joined[id - USER_ID]++)
            return 0;
        out[0] = 0x3e;
        out[1] = 0;
        memcpy(out + 2, p + 1, 4);
        Big16(out + 6, id);
        if (!SendX224(c, 8)) return 0;
    }
    return 1;
}

static int Channel(uint8_t **Data, unsigned *Size, unsigned *Id)
{
    uint8_t *p = *Data;
    unsigned n, header = 7;
    if (*Size < 7 || p[0] != 0x64 || Network16(p + 1) != 1)
        return 0;
    *Id = Network16(p + 3);
    n = p[6];
    if (n & 128)
    {
        if (*Size < 8) return 0;
        n = ((n & 127) << 8) | p[7];
        ++header;
    }
    if (n != *Size - header)
        return 0;
    *Data += header;
    *Size = n;
    return 1;
}

static uint8_t *Capability(uint8_t *p, unsigned type, unsigned size)
{
    memset(p, 0, size);
    Set16(p, type);
    Set16(p + 2, size);
    return p + 4;
}

static int DemandActive(RDP *c)
{
    uint8_t *start = c->Output + MCS_HEADER, *p;
    Set16(start + 10, 4);
    memcpy(start + 14, "ROS", 4);
    Set16(start + 18, 7);
    Set16(start + 20, 0);
    p = Capability(start + 22, 1, 24);
    Set16(p, 1);
    Set16(p + 2, 3);
    Set16(p + 4, 0x200);
    Set16(p + 10, c->Legacy ? 0xc00 : 0x400);
    p[18] = 1;
    p = Capability(p + 20, 2, 28);
    Set16(p, c->Bpp);
    Set16(p + 2, 1);
    Set16(p + 4, 1);
    Set16(p + 6, 1);
    Set16(p + 8, c->Width);
    Set16(p + 10, c->Height);
    Set16(p + 14, 1);
    Set16(p + 16, 1);
    Set16(p + 20, 1);
    p = Capability(p + 24, 3, 88);
    Set16(p + 20, 1);
    Set16(p + 22, 20);
    Set16(p + 26, 1);
    Set16(p + 30, 2);
    p = Capability(p + 84, 8, 10);
    Set16(p, 1);
    Set16(p + 2, 20);
    Set16(p + 4, 20);
    p = Capability(p + 6, 13, 88);
    Set16(p, 0x39);
    p = Capability(p + 84, 20, 12);
    Set32(p + 4, 1600);
    p = Capability(p + 8, 9, 8);
    Set16(p, USER_ID);
    p += 4;
    Set16(start + 12, p - start - 18);
    Set32(p, 0);
    return SendShare(c, 1, p + 4 - start);
}

static int Confirm(RDP *c, uint8_t *p, unsigned n)
{
    unsigned i, count, length, offset;
    if (n < 20 || Get32(p + 6) != SHARE_ID) return 0;
    offset = 16 + Get16(p + 12);
    if (offset + 4 > n || Get16(p + 14) != n - offset) return 0;
    count = Get16(p + offset);
    offset += 4;
    for (i = 0; i < count; ++i)
    {
        if (offset + 4 > n) return 0;
        length = Get16(p + offset + 2);
        if (length < 4 || length > n - offset) return 0;
        if (Get16(p + offset) == 1 && length >= 16)
        {
            c->Compression = (Get16(p + offset + 14) & 0x400) != 0;
            c->Salted = c->Legacy && (Get16(p + offset + 14) & 0x800);
        }
        if (Get16(p + offset) == 8 && length >= 8)
            c->ColorPointer = Get16(p + offset + 4) && Get16(p + offset + 6);
        if (Get16(p + offset) == 2 && length >= 22)
        {
            unsigned depth = Get16(p + offset + 4);
            if (depth == 16 || depth == 24 || depth == 32)
                c->Bpp = depth;
            if (!Get16(p + offset + 20))
                c->Compression = 0;
        }
        offset += length;
    }
    return offset == n;
}

static int ClipSend(RDP *c, unsigned Type, unsigned Flags, const void *Data, unsigned Size)
{
    uint8_t *p = c->Output + MCS_HEADER;
    unsigned total = Size + 8, remain = total, part, header = 8;
    const uint8_t *bytes = Data;
    if (!c->Clipboard)
        return 1;
    Set16(p + 8, Type);
    Set16(p + 10, Flags);
    Set32(p + 12, Size);
    while (remain)
    {
        part = remain > 1600 ? 1600 : remain;
        Set32(p, total);
        Set32(p + 4, (header ? 1 : 0) | (remain == part ? 2 : 0));
        if (part > header)
        {
            memcpy(p + 8 + header, bytes, part - header);
            bytes += part - header;
        }
        if (!SendChannel(c, c->Clipboard, part + 8, 1))
            return 0;
        remain -= part;
        header = 0;
    }
    return 1;
}

int RdpAnnounce(RDP *c)
{
    uint8_t format[36] = {CF_UNICODE};
    if (!c->ClipReady) return 1;
    return ClipSend(c, 2, 0, format, c->LocalBytes ? (c->ClipLongNames ? 6 : 36) : 0);
}

static int ClipRead(RDP *c, uint8_t *p, unsigned n)
{
    unsigned total, flags, type, size, i, text = 0;
    if (n < 8) return 0;
    total = Get32(p);
    flags = Get32(p + 4);
    if (total > sizeof(c->Clip) || total < 8 || (flags & ~0x13u))
        return 0;
    if (flags & 1)
    {
        c->ClipBytes = 0;
        c->ClipTotal = total;
    }
    if (c->ClipTotal != total || n - 8 > total - c->ClipBytes) return 0;
    memcpy(c->Clip + c->ClipBytes, p + 8, n - 8);
    c->ClipBytes += n - 8;
    if (!(flags & 2)) return 1;
    c->ClipTotal = 0;
    if (c->ClipBytes != total || Get32(c->Clip + 4) != total - 8) return 0;
    type = Get16(c->Clip);
    flags = Get16(c->Clip + 2);
    p = c->Clip + 8;
    size = total - 8;
    switch (type)
    {
        case 7:
            if (size >= 16 && Get16(p + 4) == 1)
                c->ClipLongNames = !!(Get32(p + 12) & 2);
            return 1;
        case 2:
            for (i = 0; i < size;)
            {
                if (size - i < 4) return 0;
                if (Get32(p + i) == CF_UNICODE) text = 1;
                i += 4;
                if (c->ClipLongNames)
                {
                    do
                    {
                        if (size - i < 2) return 0;
                        i += 2;
                    } while (Get16(p + i - 2));
                }
                else
                {
                    if (size - i < 32) return 0;
                    i += 32;
                }
            }
            c->ClipReady = 1;
            if (!ClipSend(c, 3, 1, NULL, 0)) return 0;
            if (!text || c->ClipRequested) return 1;
            c->ClipRequested = 1;
            return ClipSend(c, 4, 0, "\x0d\0\0\0", 4);
        case 4:
            if (size == 4 && Get32(p) == CF_UNICODE && c->LocalBytes)
                return ClipSend(c, 5, 1, c->Local, c->LocalBytes);
            return ClipSend(c, 5, 2, NULL, 0);
        case 5:
            if (!c->ClipRequested) return 1;
            c->ClipRequested = 0;
            if (flags != 1 || size < 2 || (size & 1) || Get16(p + size - 2))
                return 1;
            return RdpClipboard(c, p, size);
        default:
            return 1;
    }
}

static int FastInput(RDP *c, uint8_t *p, unsigned n)
{
    unsigned count = (c->Packet[0] >> 2) & 15, code, flags, size;
    if (!count)
    {
        if (!n) return 0;
        count = *p++;
        --n;
    }
    while (count--)
    {
        if (!n) return 0;
        code = *p >> 5;
        flags = *p++ & 31;
        --n;
        switch (code)
        {
            case 0: size = 1; break;
            case 1: case 2: size = 6; break;
            case 3: size = 0; break;
            case 4: size = 2; break;
            default: return 0;
        }
        if (size > n) return 0;
        if (code == 0 || code == 4)
        {
            if (!RdpInput(c, code ? TS_UNICODE : TS_KEY, ((flags & 1) ? 0x8000 : 0) |
                          ((flags & 2) ? 0x100 : 0), code ? Get16(p) : *p, 0))
                return 0;
        }
        if (code == 1 && !RdpInput(c, TS_MOUSE, Get16(p), Get16(p + 2), Get16(p + 4)))
            return 0;
        p += size;
        n -= size;
    }
    return !n;
}

static int Share(RDP *c, uint8_t *p, unsigned n)
{
    static const uint8_t sync[] = {1,0,0xea,3};
    static const uint8_t cooperate[] = {4,0,0,0,0,0,0,0};
    static const uint8_t granted[] = {2,0,0xea,3,0xea,3,0,0};
    static const uint8_t fontMap[] = {0,0,0,0,3,0,4,0};
    static const uint8_t caps[] = {1,0,0,0,1,0,12,0,2,0,0,0,2,0,0,0};
    unsigned type, count;

    if (n < 6 || Get16(p) != n) return 0;
    type = Get16(p + 2) & 15;
    if (type == 3 && !c->Active)
    {
        if (!Confirm(c, p, n)) return 0;
        c->Active = 1;
        return SendData(c, 31, sync, sizeof(sync)) && SendData(c, 20, cooperate, sizeof(cooperate));
    }
    if (type != 7 || n < DATA_HEADER || !c->Active || p[15]) return 0;
    type = p[14];
    p += DATA_HEADER;
    n -= DATA_HEADER;
    if (type == 20 && n >= 8 && Get16(p) == 1)
        return SendData(c, 20, granted, sizeof(granted));
    if (type == 39 && n >= 8 && (Get16(p + 4) & 2))
    {
        c->Active = 2;
        return SendData(c, 40, fontMap, sizeof(fontMap)) &&
               ClipSend(c, 7, 0, caps, sizeof(caps)) && ClipSend(c, 1, 0, NULL, 0);
    }
    if (type == TS_REFRESH)
        return RdpInput(c, TS_REFRESH, 0, 0, 0);
    if (type != 28 || n < 4) return 1;
    count = Get16(p);
    if (count * 12 != n - 4) return 0;
    for (p += 4; count; --count, p += 12)
    {
        type = Get16(p + 4);
        if ((type == TS_KEY || type == TS_MOUSE || type == TS_UNICODE) &&
            !RdpInput(c, type, Get16(p + 6), Get16(p + 8), Get16(p + 10)))
            return 0;
    }
    return 1;
}

int RdpReceive(RDP *c)
{
    uint8_t *p;
    unsigned fast, n, id;
    if (!Packet(c, &fast, &p, &n)) return 0;
    if (fast)
    {
        if (c->Standard)
        {
            if (n <= 8 || !StandardPacket(c, p, p + 8, n - 8, 0, c->Packet[0] & 0x40)) return 0;
            p += 8;
            n -= 8;
        }
        return c->Active && FastInput(c, p, n);
    }
    if (n < 4 || memcmp(p, "\x02\xf0\x80", 3)) return 0;
    p += 3;
    n -= 3;
    if (!Channel(&p, &n, &id)) return 0;
    if (c->Standard)
    {
        if (n < 12 || !(Get16(p) & 8) ||
            !StandardPacket(c, p + 4, p + 12, n - 12, 0, Get16(p) & 0x800))
            return 0;
        p += 12;
        n -= 12;
    }
    if (id == IO_ID) return Share(c, p, n);
    if (id && id == c->Clipboard) return ClipRead(c, p, n);
    return 1;
}

int RdpConnect(RDP *c)
{
    static const uint8_t validClient[] = {
        0x80,0,0,0, 0xff,3,16,0, 7,0,0,0, 2,0,0,0, 4,0,0,0
    };
    uint8_t *p;
    uint32_t protocols;
    unsigned n, id;
    if (!Negotiate(c, &protocols) || !ReadSettings(c) || !SendSettings(c, protocols) ||
        !Join(c) || !X224(c, &p, &n) || !Channel(&p, &n, &id) ||
        id != IO_ID)
        return 0;
    if (c->Legacy)
    {
        if (n < 8 || !(Get16(p) & 1) || Get32(p + 4) != n - 8 ||
            !StandardExchange(c, p + 8, n - 8) || !X224(c, &p, &n) ||
            !Channel(&p, &n, &id) || id != IO_ID || n < 30 ||
            (Get16(p) & 0x48) != 0x48 ||
            !StandardPacket(c, p + 4, p + 12, n - 12, 0, Get16(p) & 0x800))
            return 0;
    }
    else if (n < 22 || !(Get16(p) & 0x40))
        return 0;
    /* Client Info credentials are never used to select an existing session. */
    memset(p, 0, n);
    /* License Error Alert is explicitly unencrypted, even in Standard mode. */
    memcpy(c->Output + MCS_HEADER, validClient, sizeof(validClient));
    if (!SendChannel(c, IO_ID, sizeof(validClient), 0) || !DemandActive(c))
        return 0;
    while (c->Active != 2)
        if (!RdpReceive(c)) return 0;
    return 1;
}

int RdpPointer(RDP *c, unsigned x, unsigned y)
{
    uint8_t position[8] = {3,0,0,0};
    Set16(position + 4, x);
    Set16(position + 6, y);
    return SendData(c, 27, position, sizeof(position));
}

int RdpShape(RDP *c, unsigned hotX, unsigned hotY, const uint8_t *masks, int visible)
{
    uint8_t *p = c->Output + MCS_HEADER + DATA_HEADER;
    if (!visible || !masks || !c->ColorPointer)
    {
        Set32(p, 1);
        Set32(p + 4, visible ? 0x7f00 : 0);
        return SendData(c, 27, p, 8);
    }
    Set32(p, 6);
    Set16(p + 4, 0);
    Set16(p + 6, hotX);
    Set16(p + 8, hotY);
    Set16(p + 10, 32);
    Set16(p + 12, 32);
    Set16(p + 14, 128);
    Set16(p + 16, 3072);
    memcpy(p + 18, masks, 3200);
    return SendData(c, 27, p, 3218);
}

/* Interleaved RLE color runs and color images. Use raw data on expansion. */
static unsigned Encode(uint8_t *out, const uint8_t *pixels, unsigned count, unsigned bytes)
{
    unsigned i = 0, pos = 0, run, first, size;
    while (i < count)
    {
        first = i;
        do
        {
            run = 1;
            while (i + run < count && run < 31 &&
                   !memcmp(pixels + i * bytes, pixels + (i + run) * bytes, bytes))
                ++run;
            if (run >= 3) break;
            ++i;
        } while (i < count && i - first < 31);
        if (i > first)
        {
            size = (i - first) * bytes;
            out[pos++] = 0x80 | (i - first);
            memcpy(out + pos, pixels + first * bytes, size);
            pos += size;
        }
        if (run >= 3)
        {
            out[pos++] = 0x60 | run;
            memcpy(out + pos, pixels + i * bytes, bytes);
            pos += bytes;
            i += run;
        }
    }
    return pos;
}

int RdpBitmap(RDP *c, unsigned x, unsigned y, unsigned w, unsigned h, const uint32_t *pixels)
{
    uint8_t raw[8192], *p = c->Output + MCS_HEADER + DATA_HEADER;
    unsigned i, j, pos = 0, compressed = 0, bytes = c->Bpp / 8;
    if (!w || !h || w > 64 || h > 32 || x + w > c->Width || y + h > c->Height ||
        bytes < 2 || bytes > 4)
        return 0;
    for (j = h; j; --j)
    {
        for (i = 0; i < w; ++i)
        {
            uint32_t rgb = pixels[(j - 1) * w + i];
            if (bytes == 2)
                Set16(raw + pos, ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x7e0) | ((rgb >> 3) & 31));
            else
            {
                raw[pos] = rgb;
                raw[pos + 1] = rgb >> 8;
                raw[pos + 2] = rgb >> 16;
                if (bytes == 4) raw[pos + 3] = 0;
            }
            pos += bytes;
        }
        while (pos & 3) raw[pos++] = 0;
    }
    if (c->Compression && bytes < 4 && !(w * bytes & 3))
        compressed = Encode(p + 22, raw, w * h, bytes);
    Set16(p, 1);
    Set16(p + 2, 1);
    Set16(p + 4, x);
    Set16(p + 6, y);
    Set16(p + 8, x + w - 1);
    Set16(p + 10, y + h - 1);
    Set16(p + 12, w);
    Set16(p + 14, h);
    Set16(p + 16, c->Bpp);
    if (compressed && compressed < pos)
    {
        Set16(p + 18, 0x401);
        pos = compressed;
    }
    else
    {
        Set16(p + 18, 0);
        memcpy(p + 22, raw, pos);
    }
    Set16(p + 20, pos);
    return SendData(c, 2, p, 22 + pos);
}
