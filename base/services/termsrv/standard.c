/* SPDX-License-Identifier: GPL-2.0-or-later
 * Standard RDP Security, MS-RDPBCGR 5.3.5 through 5.3.7.
 * This legacy mode is separate from TLS and only supports 128-bit High.
 */
#include "termsrv.h"
#include <mbedtls/arc4.h>
#include <mbedtls/md5.h>
#include <mbedtls/sha1.h>
#include <mbedtls/ssl_internal.h>

typedef struct _STREAM
{
    mbedtls_arc4_context Cipher;
    BYTE Initial[16], Current[16];
    ULONG Packets, Total;
} STREAM;

typedef struct _STANDARD
{
    BYTE Mac[16];
    STREAM Receive, Send;
} STANDARD;

static int
Derive(BYTE output[48], const BYTE secret[48], const BYTE random[64], BYTE label)
{
    BYTE input[3 + 48 + 64], digest[68];
    unsigned i;
    int ok = 1;

    memcpy(digest, secret, 48);
    for (i = 0; i < 3 && ok; ++i)
    {
        memset(input, label + i, i + 1);
        memcpy(input + i + 1, secret, 48);
        memcpy(input + i + 49, random, 64);
        ok = !mbedtls_sha1_ret(input, i + 113, digest + 48) &&
             !mbedtls_md5_ret(digest, sizeof(digest), output + 16 * i);
    }
    SecureZeroMemory(input, sizeof(input));
    SecureZeroMemory(digest, sizeof(digest));
    return ok;
}

static int
StartStream(STREAM *stream, const BYTE key[16], const BYTE random[64])
{
    BYTE input[80];
    int result;

    memcpy(input, key, 16);
    memcpy(input + 16, random, 64);
    result = mbedtls_md5_ret(input, sizeof(input), stream->Initial);
    SecureZeroMemory(input, sizeof(input));
    if (result) return 0;
    memcpy(stream->Current, stream->Initial, 16);
    mbedtls_arc4_init(&stream->Cipher);
    mbedtls_arc4_setup(&stream->Cipher, stream->Current, 16);
    return 1;
}

int StandardExchange(RDP *c, const BYTE *encrypted, unsigned size)
{
    BYTE random[64], premaster[48], master[48], keys[48];
    STANDARD *state = LocalAlloc(LPTR, sizeof(*state));
    int ok = 0;

    if (!state) return 0;
    c->Standard = state;
    if (ReadClientRandom(encrypted, size, random))
    {
        memcpy(random + 32, c->ServerRandom, 32);
        memcpy(premaster, random, 24);
        memcpy(premaster + 24, random + 32, 24);
        ok = Derive(master, premaster, random, 'A') &&
             Derive(keys, master, random, 'X') &&
             StartStream(&state->Send, keys + 16, random) &&
             StartStream(&state->Receive, keys + 32, random);
        if (ok) memcpy(state->Mac, keys, 16);
    }
    SecureZeroMemory(random, sizeof(random));
    SecureZeroMemory(premaster, sizeof(premaster));
    SecureZeroMemory(master, sizeof(master));
    SecureZeroMemory(keys, sizeof(keys));
    return ok;
}

/* The key update uses the same padded hashes as the message authenticator,
 * without a length field and with the stream's initial key. */
static int
Signature(const BYTE key[16], const BYTE *data, unsigned size, BOOL packet,
          const ULONG *count, BYTE digest[16])
{
    BYTE input[84], length[4];
    mbedtls_sha1_context sha;
    int result;

    memcpy(input, key, 16);
    memset(input + 16, 0x36, 40);
    memcpy(length, &size, sizeof(length));
    mbedtls_sha1_init(&sha);
    result = mbedtls_sha1_starts_ret(&sha) || mbedtls_sha1_update_ret(&sha, input, 56) ||
             (packet && mbedtls_sha1_update_ret(&sha, length, sizeof(length))) ||
             mbedtls_sha1_update_ret(&sha, data, size) ||
             (count && mbedtls_sha1_update_ret(&sha, (const BYTE *)count, sizeof(*count))) ||
             mbedtls_sha1_finish_ret(&sha, input + 64);
    mbedtls_sha1_free(&sha);
    memset(input + 16, 0x5c, 48);
    if (!result) result = mbedtls_md5_ret(input, sizeof(input), digest);
    SecureZeroMemory(input, sizeof(input));
    return !result;
}

int StandardPacket(RDP *c, BYTE *signature, BYTE *data, unsigned size, int outgoing, int salted)
{
    STANDARD *state = c->Standard;
    STREAM *stream = outgoing ? &state->Send : &state->Receive;
    BYTE digest[16];
    int ok = 0;

    if (stream->Packets == 4096)
    {
        if (!Signature(stream->Initial, stream->Current, 16, FALSE, NULL, digest))
            goto done;
        mbedtls_arc4_setup(&stream->Cipher, digest, 16);
        if (mbedtls_arc4_crypt(&stream->Cipher, 16, digest, stream->Current))
            goto done;
        mbedtls_arc4_setup(&stream->Cipher, stream->Current, 16);
        stream->Packets = 0;
    }
    if (!outgoing && mbedtls_arc4_crypt(&stream->Cipher, size, data, data))
        goto done;
    if (!Signature(state->Mac, data, size, TRUE, salted ? &stream->Total : NULL, digest))
        goto done;
    if (outgoing)
    {
        memcpy(signature, digest, 8);
        ok = !mbedtls_arc4_crypt(&stream->Cipher, size, data, data);
    }
    else
        ok = !mbedtls_ssl_safer_memcmp(signature, digest, 8);
    ++stream->Packets;
    ++stream->Total;
done:
    SecureZeroMemory(digest, sizeof(digest));
    return ok;
}

void StandardClose(RDP *c)
{
    if (c->Standard)
    {
        SecureZeroMemory(c->Standard, sizeof(STANDARD));
        LocalFree(c->Standard);
        c->Standard = NULL;
    }
}
