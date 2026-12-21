/* WiniOS HTTPS test (docs/m5/tls.md): does Wine's schannel have a TLS provider?
 *
 *   https.exe [--winhttp URL-HOST] [--wininet URL] [--sspi HOST PORT] [--no-net]
 *
 * Default: WinHTTP GET https://example.com/ and WinINet GET https://example.com/.
 * --sspi HOST PORT: a raw SSPI schannel client handshake over a TCP socket (as programs with
 *   their own HTTP code do), then the server certificate is checked with CertGetCertificateChain +
 *   CertVerifyCertificateChainPolicy(SSL, HOST), then "GET / HTTP/1.0" is sent encrypted and the
 *   decrypted reply must start with "HTTP/1." (openssl s_server -www answers that).
 * --no-net: skip the example.com tests (local server only).
 * --tls13 / --tls12: ask schannel for that protocol only (grbitEnabledProtocols).
 * --expect-untrusted: the server certificate must fail with CERT_E_UNTRUSTEDROOT.
 * Prints PASS/FAIL lines and RESULT: PASS|FAIL.
 */
#define SECURITY_WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <security.h>
#include <schannel.h>
#include <stdio.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

static int failures;
static DWORD want_protocols;   /* --tls13 / --tls12: SCHANNEL_CRED.grbitEnabledProtocols */
static int expect_untrusted;   /* --expect-untrusted: the server's CA is not in ROOT */

void result(int ok, const char *fmt, ...);
void result(int ok, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    printf("%s ", ok ? "PASS" : "FAIL");
    vprintf(fmt, args);
    printf("\n");
    va_end(args);
    if (!ok) failures++;
    fflush(stdout);
}

static void test_winhttp(const WCHAR *host)
{
    HINTERNET s = NULL, c = NULL, r = NULL;
    DWORD code = 0, size = sizeof(code), got = 0, total = 0, t0 = GetTickCount();
    char buf[4096];

    s = WinHttpOpen(L"WiniOS-https-test/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (s) c = WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", L"/", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (r && WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL) &&
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &size, NULL))
    {
        while (WinHttpReadData(r, buf, sizeof(buf), &got) && got) total += got;
        result(code == 200, "winhttp GET https://%ls/: HTTP %lu, %lu bytes, %lu ms", host, code, total, GetTickCount() - t0);
    }
    else
        result(0, "winhttp GET https://%ls/: error %lu (0x%08lx)", host, GetLastError(), GetLastError());
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
}

void test_wininet(const char *url); /* https-wininet.c (wininet.h and winhttp.h clash) */

/* ---- raw SSPI schannel client ---- */

static SOCKET sock = INVALID_SOCKET;
static char inbuf[65536];
static DWORD inlen;

static int send_all(const void *data, DWORD len)
{
    const char *p = data;
    while (len)
    {
        int n = send(sock, p, len, 0);
        if (n <= 0) return 0;
        p += n; len -= n;
    }
    return 1;
}

static int recv_more(void)
{
    int n;
    if (inlen == sizeof(inbuf)) return 0;
    n = recv(sock, inbuf + inlen, sizeof(inbuf) - inlen, 0);
    if (n <= 0) return 0;
    inlen += n;
    return 1;
}

static void keep_extra(SecBuffer *bufs, int count)
{
    int i;
    for (i = 0; i < count; i++)
        if (bufs[i].BufferType == SECBUFFER_EXTRA)
        {
            memmove(inbuf, inbuf + inlen - bufs[i].cbBuffer, bufs[i].cbBuffer);
            inlen = bufs[i].cbBuffer;
            return;
        }
    inlen = 0;
}

static const char *proto_name(DWORD p)
{
    if (p & SP_PROT_TLS1_3_CLIENT) return "TLS 1.3";
    if (p & SP_PROT_TLS1_2_CLIENT) return "TLS 1.2";
    if (p & SP_PROT_TLS1_1_CLIENT) return "TLS 1.1";
    if (p & SP_PROT_TLS1_0_CLIENT) return "TLS 1.0";
    return "?";
}

static void test_sspi(const char *host, const char *port)
{
    WCHAR whost[256];
    CredHandle cred;
    CtxtHandle ctx;
    SCHANNEL_CRED sc = {0};
    TimeStamp ts;
    SECURITY_STATUS st;
    SecBuffer in[2], out[1], msg[4];
    SecBufferDesc indesc = {SECBUFFER_VERSION, 2, in}, outdesc = {SECBUFFER_VERSION, 1, out},
                  msgdesc = {SECBUFFER_VERSION, 4, msg};
    ULONG attrs, flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                         ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM | ISC_REQ_EXTENDED_ERROR |
                         ISC_REQ_MANUAL_CRED_VALIDATION;
    SecPkgContext_ConnectionInfo info;
    SecPkgContext_StreamSizes sizes;
    PCCERT_CONTEXT cert = NULL;
    struct addrinfo hints = {0}, *ai = NULL;
    WSADATA wsa;
    int have_ctx = 0, i, steps = 0;
    char reply[8192];
    DWORD replylen = 0, t0 = GetTickCount();

    MultiByteToWideChar(CP_ACP, 0, host, -1, whost, ARRAY_SIZE(whost));
    WSAStartup(MAKEWORD(2, 2), &wsa);
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &ai) || (sock = socket(ai->ai_family, SOCK_STREAM, 0)) == INVALID_SOCKET ||
        connect(sock, ai->ai_addr, ai->ai_addrlen))
    {
        result(0, "sspi connect %s:%s: error %d", host, port, WSAGetLastError());
        goto done;
    }

    {
        DWORD tmo = 10000; /* never hang on a server that keeps the connection open */
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));
    }
    sc.dwVersion = SCHANNEL_CRED_VERSION;
    sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    sc.grbitEnabledProtocols = want_protocols;
    st = AcquireCredentialsHandleW(NULL, (WCHAR *)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL, &sc, NULL, NULL, &cred, &ts);
    result(st == SEC_E_OK, "sspi AcquireCredentialsHandle(schannel): 0x%08lx", st);
    if (st != SEC_E_OK) goto done;

    out[0].BufferType = SECBUFFER_TOKEN; out[0].cbBuffer = 0; out[0].pvBuffer = NULL;
    st = InitializeSecurityContextW(&cred, NULL, whost, flags, 0, 0, NULL, 0, &ctx, &outdesc, &attrs, &ts);
    if (st != SEC_I_CONTINUE_NEEDED)
    {
        result(0, "sspi InitializeSecurityContext (ClientHello): 0x%08lx", st);
        goto free_cred;
    }
    have_ctx = 1;
    if (out[0].cbBuffer) send_all(out[0].pvBuffer, out[0].cbBuffer);
    FreeContextBuffer(out[0].pvBuffer);

    while (st == SEC_I_CONTINUE_NEEDED || st == SEC_E_INCOMPLETE_MESSAGE)
    {
        if ((st == SEC_E_INCOMPLETE_MESSAGE || !inlen) && !recv_more())
        {
            st = SEC_E_INTERNAL_ERROR;
            printf("INFO connection closed during the handshake\n");
            break;
        }
        in[0].BufferType = SECBUFFER_TOKEN; in[0].cbBuffer = inlen; in[0].pvBuffer = inbuf;
        in[1].BufferType = SECBUFFER_EMPTY; in[1].cbBuffer = 0; in[1].pvBuffer = NULL;
        out[0].BufferType = SECBUFFER_TOKEN; out[0].cbBuffer = 0; out[0].pvBuffer = NULL;
        st = InitializeSecurityContextW(&cred, &ctx, whost, flags, 0, 0, &indesc, 0, NULL, &outdesc, &attrs, &ts);
        steps++;
        if (st == SEC_E_INCOMPLETE_MESSAGE) continue;
        if (out[0].cbBuffer && out[0].pvBuffer) send_all(out[0].pvBuffer, out[0].cbBuffer);
        if (out[0].pvBuffer) FreeContextBuffer(out[0].pvBuffer);
        if (FAILED(st)) break;
        keep_extra(in, 2);
    }
    result(st == SEC_E_OK, "sspi handshake with %s:%s: 0x%08lx after %d steps, %lu ms", host, port, st, steps,
           GetTickCount() - t0);
    if (st != SEC_E_OK) goto free_ctx;

    if (!QueryContextAttributesW(&ctx, SECPKG_ATTR_CONNECTION_INFO, &info))
        printf("INFO protocol %s (0x%lx), cipher alg 0x%x/%lu bits, hash 0x%x, exchange 0x%x\n",
               proto_name(info.dwProtocol), info.dwProtocol, info.aiCipher, info.dwCipherStrength,
               info.aiHash, info.aiExch);

    st = QueryContextAttributesW(&ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert);
    if (st == SEC_E_OK && cert)
    {
        CERT_CHAIN_PARA para = {sizeof(para)};
        PCCERT_CHAIN_CONTEXT chain = NULL;
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = {{sizeof(ssl)}};
        CERT_CHAIN_POLICY_PARA ppara = {sizeof(ppara)};
        CERT_CHAIN_POLICY_STATUS pstat = {sizeof(pstat)};
        char name[256] = "";

        CertGetNameStringA(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, name, sizeof(name));
        ssl.dwAuthType = AUTHTYPE_SERVER; ssl.pwszServerName = whost;
        ppara.pvExtraPolicyPara = &ssl;
        if (CertGetCertificateChain(NULL, cert, NULL, cert->hCertStore, &para, 0, NULL, &chain) &&
            CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &ppara, &pstat))
            result(expect_untrusted ? pstat.dwError == CERT_E_UNTRUSTEDROOT : pstat.dwError == 0,
                   "sspi server certificate \"%s\" verified for %s: 0x%08lx", name, host, pstat.dwError);
        else
            result(0, "sspi chain build for \"%s\": error %lu", name, GetLastError());
        if (chain) CertFreeCertificateChain(chain);
        CertFreeCertificateContext(cert);
    }
    else
        result(0, "sspi SECPKG_ATTR_REMOTE_CERT_CONTEXT: 0x%08lx", st);

    /* one request, encrypted */
    if ((st = QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes)))
    {
        result(0, "sspi SECPKG_ATTR_STREAM_SIZES: 0x%08lx", st);
        goto free_ctx;
    }
    {
        static const char req[] = "GET / HTTP/1.0\r\n\r\n";
        char *p = HeapAlloc(GetProcessHeap(), 0, sizes.cbHeader + sizeof(req) + sizes.cbTrailer);
        memcpy(p + sizes.cbHeader, req, sizeof(req) - 1);
        msg[0].BufferType = SECBUFFER_STREAM_HEADER; msg[0].cbBuffer = sizes.cbHeader; msg[0].pvBuffer = p;
        msg[1].BufferType = SECBUFFER_DATA; msg[1].cbBuffer = sizeof(req) - 1; msg[1].pvBuffer = p + sizes.cbHeader;
        msg[2].BufferType = SECBUFFER_STREAM_TRAILER; msg[2].cbBuffer = sizes.cbTrailer;
        msg[2].pvBuffer = p + sizes.cbHeader + sizeof(req) - 1;
        msg[3].BufferType = SECBUFFER_EMPTY; msg[3].cbBuffer = 0; msg[3].pvBuffer = NULL;
        st = EncryptMessage(&ctx, 0, &msgdesc, 0);
        if (st == SEC_E_OK) send_all(p, msg[0].cbBuffer + msg[1].cbBuffer + msg[2].cbBuffer);
        HeapFree(GetProcessHeap(), 0, p);
        if (st) { result(0, "sspi EncryptMessage: 0x%08lx", st); goto free_ctx; }
    }
    for (;;)
    {
        if (!inlen && !recv_more()) break;
        msg[0].BufferType = SECBUFFER_DATA; msg[0].cbBuffer = inlen; msg[0].pvBuffer = inbuf;
        for (i = 1; i < 4; i++) { msg[i].BufferType = SECBUFFER_EMPTY; msg[i].cbBuffer = 0; msg[i].pvBuffer = NULL; }
        st = DecryptMessage(&ctx, &msgdesc, 0, NULL);
        if (st == SEC_E_INCOMPLETE_MESSAGE) { if (!recv_more()) break; continue; }
        if (st == SEC_I_CONTEXT_EXPIRED) break;
        if (st != SEC_E_OK && st != SEC_I_RENEGOTIATE) { printf("INFO DecryptMessage: 0x%08lx\n", st); break; }
        for (i = 0; i < 4; i++)
            if (msg[i].BufferType == SECBUFFER_DATA && msg[i].cbBuffer && replylen < sizeof(reply) - 1)
            {
                DWORD n = min(msg[i].cbBuffer, sizeof(reply) - 1 - replylen);
                memcpy(reply + replylen, msg[i].pvBuffer, n);
                replylen += n;
            }
        keep_extra(msg, 4);
        reply[replylen] = 0;
        if (strstr(reply, "</HTML>") || strstr(reply, "</html>")) break;
        if (st == SEC_I_RENEGOTIATE) printf("INFO DecryptMessage: SEC_I_RENEGOTIATE (TLS 1.3 post-handshake message)\n");
    }
    reply[replylen] = 0;
    result(replylen > 8 && !strncmp(reply, "HTTP/1.", 7), "sspi encrypted GET / over schannel: %lu bytes back, \"%.*s\"",
           replylen, (int)min(strcspn(reply, "\r\n"), 40), reply);

free_ctx:
    if (have_ctx) DeleteSecurityContext(&ctx);
free_cred:
    FreeCredentialsHandle(&cred);
done:
    if (sock != INVALID_SOCKET) closesocket(sock);
    if (ai) freeaddrinfo(ai);
}

int main(int argc, char **argv)
{
    const char *sspi_host = NULL, *sspi_port = NULL, *inet_url = "https://example.com/";
    WCHAR http_host[256] = L"example.com";
    int i, net = 1;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--sspi") && i + 2 < argc) { sspi_host = argv[++i]; sspi_port = argv[++i]; }
        else if (!strcmp(argv[i], "--winhttp") && i + 1 < argc)
            MultiByteToWideChar(CP_ACP, 0, argv[++i], -1, http_host, ARRAY_SIZE(http_host));
        else if (!strcmp(argv[i], "--wininet") && i + 1 < argc) inet_url = argv[++i];
        else if (!strcmp(argv[i], "--no-net")) net = 0;
        else if (!strcmp(argv[i], "--tls13")) want_protocols = SP_PROT_TLS1_3_CLIENT;
        else if (!strcmp(argv[i], "--tls12")) want_protocols = SP_PROT_TLS1_2_CLIENT;
        else if (!strcmp(argv[i], "--expect-untrusted")) expect_untrusted = 1;
    }
    if (net)
    {
        test_winhttp(http_host);
        test_wininet(inet_url);
    }
    if (sspi_host) test_sspi(sspi_host, sspi_port);
    printf("RESULT: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
