/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "termsrv.h"
#include <bcrypt.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

typedef struct _IDENTITY
{
    DWORD KeyBytes, CertBytes;
    unsigned char Key[2048], Cert[2048];
} IDENTITY;
static IDENTITY Identity, Authority, Terminal;

typedef struct _TLS_STATE
{
    mbedtls_ssl_context Ssl;
    mbedtls_ssl_config Config;
    mbedtls_pk_context Key;
    mbedtls_x509_crt Cert;
} TLS_STATE;

static int
RandomBytes(void *Context, unsigned char *Output, size_t Size)
{
    return BCryptGenRandom(NULL, Output, (ULONG)Size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : -1;
}

static BOOL
GenerateIdentity(IDENTITY *target, BOOL authority, const IDENTITY *issuer)
{
    const char *root = "CN=ReactOS RDP Authority";
    const char *subject = authority ? root : "CN=ReactOS Terminal Server";
    mbedtls_pk_context key, signer;
    mbedtls_x509write_cert crt;
    mbedtls_mpi serial;
    SYSTEMTIME now;
    char before[20], after[20];
    int n;
    BOOL ok = FALSE;

    mbedtls_pk_init(&key);
    mbedtls_pk_init(&signer);
    mbedtls_mpi_init(&serial);
    mbedtls_x509write_crt_init(&crt);
    GetSystemTime(&now);
    sprintf(before, "%04u0101000000", now.wYear);
    sprintf(after, "%04u1231235959", now.wYear + 2);
    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) ||
        mbedtls_rsa_gen_key(mbedtls_pk_rsa(key), RandomBytes, NULL, 2048, 65537) ||
        mbedtls_mpi_fill_random(&serial, 16, RandomBytes, NULL))
        goto done;

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    if (issuer && mbedtls_pk_parse_key(&signer, issuer->Key, issuer->KeyBytes, NULL, 0))
        goto done;
    mbedtls_x509write_crt_set_issuer_key(&crt, issuer ? &signer : &key);
    if (mbedtls_x509write_crt_set_serial(&crt, &serial) ||
        mbedtls_x509write_crt_set_subject_name(&crt, subject) ||
        mbedtls_x509write_crt_set_issuer_name(&crt, issuer ? root : subject) ||
        mbedtls_x509write_crt_set_validity(&crt, before, after) ||
        mbedtls_x509write_crt_set_basic_constraints(&crt, authority, -1) ||
        mbedtls_x509write_crt_set_key_usage(&crt, authority ? MBEDTLS_X509_KU_KEY_CERT_SIGN :
                                                  MBEDTLS_X509_KU_DIGITAL_SIGNATURE |
                                                  MBEDTLS_X509_KU_KEY_ENCIPHERMENT))
        goto done;
    n = mbedtls_pk_write_key_der(&key, target->Key, sizeof(target->Key));
    if (n <= 0) goto done;
    target->KeyBytes = n;
    memmove(target->Key, target->Key + sizeof(target->Key) - n, n);
    SecureZeroMemory(target->Key + n, sizeof(target->Key) - n);
    n = mbedtls_x509write_crt_der(&crt, target->Cert, sizeof(target->Cert), RandomBytes, NULL);
    if (n <= 0) goto done;
    target->CertBytes = n;
    memmove(target->Cert, target->Cert + sizeof(target->Cert) - n, n);
    ok = TRUE;
done:
    mbedtls_mpi_free(&serial);
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&signer);
    mbedtls_pk_free(&key);
    return ok;
}

BOOL InitIdentity(void)
{
    SECURITY security;
    HKEY key = NULL;
    DWORD type, size = sizeof(Identity);
    BOOL ok;

    /* The persistent MinWin SYSTEM hive carries the private, SYSTEM-only key. */
    if (GetEnvironmentVariableW(L"REACTOS_PERSIST_ROOT", NULL, 0))
    {
        if (!SecurityFor(&security, NULL, 0, 0) ||
            RegCreateKeyExW(HKEY_LOCAL_MACHINE, TS_KEY_PATH L"\\Identity", 0, NULL, 0,
                            KEY_READ | KEY_WRITE, &security.Attributes, &key, NULL))
            return FALSE;
        if (!RegQueryValueExW(key, L"TLS", NULL, &type, (BYTE *)&Identity, &size) &&
            type == REG_BINARY && size == sizeof(Identity) && Identity.KeyBytes &&
            Identity.KeyBytes <= sizeof(Identity.Key) && Identity.CertBytes &&
            Identity.CertBytes <= sizeof(Identity.Cert))
        {
            RegCloseKey(key);
            return TRUE;
        }
    }
    ok = GenerateIdentity(&Identity, FALSE, NULL);
    if (key)
    {
        if (ok && RegSetValueExW(key, L"TLS", 0, REG_BINARY, (BYTE *)&Identity, sizeof(Identity)))
            ok = FALSE;
        RegCloseKey(key);
    }
    return ok;
}

static int Send(void *Context, const unsigned char *Data, size_t Size)
{
    CONNECTION *connection = Context;
    DWORD started = GetTickCount();
    int result;
    do
    {
        result = send(connection->Socket, (const char *)Data, (int)Size, 0);
        if (result != SOCKET_ERROR || WSAGetLastError() != WSAEWOULDBLOCK)
            return result;
        Sleep(5);
    } while (GetTickCount() - started < 20000);
    return SOCKET_ERROR;
}

static int Receive(void *Context, unsigned char *Data, size_t Size)
{
    CONNECTION *connection = Context;
    DWORD started = GetTickCount();
    int result;
    do
    {
        result = recv(connection->Socket, (char *)Data, (int)Size, 0);
        if (result != SOCKET_ERROR || WSAGetLastError() != WSAEWOULDBLOCK)
            return result;
        Sleep(5);
    } while (GetTickCount() - started < 20000);
    return SOCKET_ERROR;
}

int RdpSecure(RDP *Client)
{
    CONNECTION *connection = Client->Context;
    TLS_STATE *tls = LocalAlloc(LPTR, sizeof(*tls));
    if (!tls) return 0;
    connection->Tls = tls;
    mbedtls_ssl_init(&tls->Ssl);
    mbedtls_ssl_config_init(&tls->Config);
    mbedtls_pk_init(&tls->Key);
    mbedtls_x509_crt_init(&tls->Cert);
    if (mbedtls_pk_parse_key(&tls->Key, Identity.Key, Identity.KeyBytes, NULL, 0) ||
        mbedtls_x509_crt_parse_der(&tls->Cert, Identity.Cert, Identity.CertBytes) ||
        mbedtls_ssl_config_defaults(&tls->Config, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) ||
        mbedtls_ssl_conf_own_cert(&tls->Config, &tls->Cert, &tls->Key))
        return 0;
    mbedtls_ssl_conf_min_version(&tls->Config, 3, 3);
    mbedtls_ssl_conf_max_version(&tls->Config, 3, 3);
    mbedtls_ssl_conf_rng(&tls->Config, RandomBytes, NULL);
    if (mbedtls_ssl_setup(&tls->Ssl, &tls->Config))
        return 0;
    mbedtls_ssl_set_bio(&tls->Ssl, connection, Send, Receive, NULL);
    return mbedtls_ssl_handshake(&tls->Ssl) == 0;
}

int RdpTransfer(RDP *Client, void *Data, size_t Size, int Write)
{
    CONNECTION *connection = Client->Context;
    TLS_STATE *tls = connection->Tls;
    unsigned char *bytes = Data;
    int n;

    while (Size)
    {
        if (tls)
            n = Write ? mbedtls_ssl_write(&tls->Ssl, bytes, Size) : mbedtls_ssl_read(&tls->Ssl, bytes, Size);
        else
            n = Write ? Send(connection, bytes, Size) : Receive(connection, bytes, Size);
        if (n <= 0)
            return 0;
        Size -= n;
        bytes += n;
    }
    return 1;
}

int TransportReady(CONNECTION *Connection)
{
    TLS_STATE *tls = Connection->Tls;
    char byte;
    int result;
    if (tls && mbedtls_ssl_get_bytes_avail(&tls->Ssl))
        return 1;
    /* Peek on a nonblocking socket so an orderly close is observable even
     * while a disconnected desktop has no dirty rectangles. */
    result = recv(Connection->Socket, &byte, 1, MSG_PEEK);
    if (result == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
        return 0;
    return result > 0 ? 1 : -1;
}

void CloseTransport(CONNECTION *Connection)
{
    TLS_STATE *tls = Connection->Tls;
    StandardClose(&Connection->Protocol);
    closesocket(Connection->Socket);
    if (tls)
    {
        mbedtls_ssl_free(&tls->Ssl);
        mbedtls_ssl_config_free(&tls->Config);
        mbedtls_x509_crt_free(&tls->Cert);
        mbedtls_pk_free(&tls->Key);
        LocalFree(tls);
    }
}

/* Keep the standard-security RSA key separate from the TLS identity. */
BOOL InitStandardIdentity(void)
{
    BOOL result = GenerateIdentity(&Authority, TRUE, NULL) &&
                  GenerateIdentity(&Terminal, FALSE, &Authority);
    SecureZeroMemory(Authority.Key, sizeof(Authority.Key));
    return result;
}

unsigned StandardSettings(RDP *c, BYTE *p, unsigned capacity)
{
    DWORD chainSize = 32 + Authority.CertBytes + Terminal.CertBytes;
    DWORD header[] = {2, 3, 32, chainSize};
    DWORD chain[] = {0x80000002, 2, Authority.CertBytes};
    if (capacity < 48 + chainSize || RandomBytes(NULL, c->ServerRandom, 32))
        return 0;
    memcpy(p, header, sizeof(header));
    memcpy(p + 16, c->ServerRandom, 32);
    p += 48;
    memcpy(p, chain, sizeof(chain));
    p += sizeof(chain);
    memcpy(p, Authority.Cert, Authority.CertBytes);
    p += Authority.CertBytes;
    memcpy(p, &Terminal.CertBytes, 4);
    memcpy(p + 4, Terminal.Cert, Terminal.CertBytes);
    memset(p + 4 + Terminal.CertBytes, 0, 16);
    return 48 + chainSize;
}

int ReadClientRandom(const BYTE *encrypted, unsigned size, BYTE random[32])
{
    mbedtls_pk_context key;
    BYTE input[256], output[256];
    unsigned i;
    int ok = 0;

    if (size != sizeof(input) + 8) return 0;
    /* MS-RDPBCGR 5.3.4 uses a little-endian RSA integer followed by eight
     * reserved bytes. Let mbedTLS perform the blinded private operation. */
    for (i = 0; i < sizeof(input); ++i)
        input[sizeof(input) - 1 - i] = encrypted[i];
    mbedtls_pk_init(&key);
    if (!mbedtls_pk_parse_key(&key, Terminal.Key, Terminal.KeyBytes, NULL, 0) &&
        mbedtls_pk_get_len(&key) == sizeof(input) &&
        !mbedtls_rsa_private(mbedtls_pk_rsa(key), RandomBytes, NULL, input, output))
    {
        for (i = 0; i < 32; ++i)
            random[i] = output[sizeof(output) - 1 - i];
        ok = 1;
    }
    mbedtls_pk_free(&key);
    SecureZeroMemory(output, sizeof(output));
    return ok;
}
