/* WiniOS root-store test (docs/m5/root-certificates.md).
 *
 *   tls.exe [--net] [--expect-empty]
 *
 * 1. ROOT store: CertOpenSystemStoreW(L"ROOT") must hold certificates (Wine fills it from the
 *    host, on WiniOS from the CA bundle the app ships).
 * 2. Real server chains captured on 2026-12-22 (chains.h, from chains/NAME.pem): leaf + the
 *    intermediates the server sent, verified with CertGetCertificateChain at a fixed time
 *    (leaf notBefore + 1 day, so the test does not expire with the leaf) and
 *    CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, server name).
 * 3. A self-signed certificate must be rejected with CERT_E_UNTRUSTEDROOT, a leaf without its
 *    intermediate (partial chain) with CERT_E_CHAINING, a wrong server name with CERT_E_CN_NO_MATCH.
 * 4. --net: WinHTTP GET https://example.com/ (needs a TLS provider in schannel: the Mac host
 *    Wine and the iOS Wine are built without GnuTLS, so this is reported, not counted).
 *
 * --expect-empty inverts 1 and 2 (control run with no root certificates).
 * Prints one PASS/FAIL line per check and "RESULT: PASS" or "RESULT: FAIL"; exit code 0/1.
 */
#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <stdio.h>
#include "chains.h"

static int failures;
static int expect_empty;

static void report(int ok, const char *what, const char *detail)
{
    printf("%s %s%s%s\n", ok ? "PASS" : "FAIL", what, detail ? ": " : "", detail ? detail : "");
    if (!ok) failures++;
    fflush(stdout);
}

/* Adds every certificate of a PEM text to store; returns the first one (the leaf). */
static PCCERT_CONTEXT add_pem(HCERTSTORE store, const char *pem)
{
    PCCERT_CONTEXT first = NULL;
    const char *p = pem;

    while ((p = strstr(p, "-----BEGIN CERTIFICATE-----")))
    {
        const char *end = strstr(p, "-----END CERTIFICATE-----");
        BYTE der[8192];
        DWORD len = sizeof(der);
        PCCERT_CONTEXT ctx = NULL;

        if (!end) break;
        end += strlen("-----END CERTIFICATE-----");
        if (CryptStringToBinaryA(p, (DWORD)(end - p), CRYPT_STRING_BASE64HEADER, der, &len, NULL, NULL) &&
            CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, der, len, CERT_STORE_ADD_ALWAYS, &ctx))
        {
            if (!first) first = CertDuplicateCertificateContext(ctx);
            CertFreeCertificateContext(ctx);
        }
        else printf("  cannot decode a certificate: %lu\n", GetLastError());
        p = end;
    }
    return first;
}

static void name_of(PCCERT_CONTEXT c, char *buf, DWORD size)
{
    if (!CertGetNameStringA(c, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, buf, size)) strcpy(buf, "?");
}

/* Returns the CertVerifyCertificateChainPolicy error (0 = trusted). */
static DWORD verify(const char *pem, const WCHAR *server, const char *label, DWORD *trust_error, DWORD flags)
{
    HCERTSTORE extra = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    PCCERT_CONTEXT leaf = add_pem(extra, pem);
    CERT_CHAIN_PARA para = { sizeof(para) };
    PCCERT_CHAIN_CONTEXT chain = NULL;
    LPSTR usage[] = { (LPSTR)szOID_PKIX_KP_SERVER_AUTH };
    SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl = { { sizeof(ssl) } };
    CERT_CHAIN_POLICY_PARA policy = { sizeof(policy) };
    CERT_CHAIN_POLICY_STATUS status = { sizeof(status) };
    FILETIME when;
    ULARGE_INTEGER t;
    char root[256] = "-";
    DWORD i;

    *trust_error = ~0u;
    if (!leaf) { printf("  %s: no certificate\n", label); return ~0u; }
    /* leaf notBefore + 1 day */
    t.LowPart = leaf->pCertInfo->NotBefore.dwLowDateTime;
    t.HighPart = leaf->pCertInfo->NotBefore.dwHighDateTime;
    t.QuadPart += 864000000000ull;
    when.dwLowDateTime = t.LowPart;
    when.dwHighDateTime = t.HighPart;

    para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    para.RequestedUsage.Usage.cUsageIdentifier = 1;
    para.RequestedUsage.Usage.rgpszUsageIdentifier = usage;
    if (!CertGetCertificateChain(NULL, leaf, &when, extra, &para, flags, NULL, &chain))
    {
        printf("  %s: CertGetCertificateChain failed, %lu\n", label, GetLastError());
        CertFreeCertificateContext(leaf);
        CertCloseStore(extra, 0);
        return ~0u;
    }
    *trust_error = chain->TrustStatus.dwErrorStatus;
    printf("  %s: chain trust error 0x%08lx info 0x%08lx, %lu element(s):", label,
           chain->TrustStatus.dwErrorStatus, chain->TrustStatus.dwInfoStatus,
           chain->rgpChain[0]->cElement);
    for (i = 0; i < chain->rgpChain[0]->cElement; i++)
    {
        name_of(chain->rgpChain[0]->rgpElement[i]->pCertContext, root, sizeof(root));
        printf(" [%s]", root);
    }
    printf("\n");

    ssl.dwAuthType = AUTHTYPE_SERVER;
    ssl.pwszServerName = (WCHAR *)server;
    policy.pvExtraPolicyPara = server ? &ssl : NULL;
    if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status))
        status.dwError = GetLastError();
    printf("  %s: SSL policy error 0x%08lx\n", label, status.dwError);
    CertFreeCertificateChain(chain);
    CertFreeCertificateContext(leaf);
    CertCloseStore(extra, 0);
    return status.dwError;
}

static void net_test(void)
{
    HINTERNET s = NULL, c = NULL, r = NULL;
    DWORD code = 0, size = sizeof(code), got = 0, total = 0;
    char buf[4096];

    s = WinHttpOpen(L"WiniOS-tls-test/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (s) c = WinHttpConnect(s, L"example.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (c) r = WinHttpOpenRequest(c, L"GET", L"/", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    if (r && WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL) &&
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &size, NULL))
    {
        while (WinHttpReadData(r, buf, sizeof(buf), &got) && got) total += got;
        printf("%s winhttp GET https://example.com/: HTTP %lu, %lu bytes\n", code == 200 ? "PASS" : "INFO", code, total);
    }
    else
        printf("INFO winhttp GET https://example.com/: error %lu%s (not counted)\n", GetLastError(),
               GetLastError() == ERROR_WINHTTP_SECURE_FAILURE || GetLastError() == 12157
                   ? ", no working TLS provider in schannel" : "");
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
}

int main(int argc, char **argv)
{
    HCERTSTORE root;
    PCCERT_CONTEXT c = NULL;
    DWORD count = 0, err, trust, start = GetTickCount();
    int net = 0, i;
    char buf[128];

    for (i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--net")) net = 1;
        else if (!strcmp(argv[i], "--expect-empty")) expect_empty = 1;
    }

    root = CertOpenSystemStoreW(0, L"ROOT");
    if (root) while ((c = CertEnumCertificatesInStore(root, c))) count++;
    snprintf(buf, sizeof(buf), "%lu certificates, opened in %lu ms", count, GetTickCount() - start);
    /* Wine always adds 5 Microsoft roots (rootstore.c add_ms_root_certs). */
    report(expect_empty ? count <= 5 : count > 5, "ROOT store", buf);
    if (root) CertCloseStore(root, 0);

    err = verify(chain_example_com, L"example.com", "example.com", &trust, 0);
    snprintf(buf, sizeof(buf), "policy 0x%08lx", err);
    report(expect_empty ? err == (DWORD)CERT_E_UNTRUSTEDROOT || err == (DWORD)CERT_E_CHAINING : err == 0, "chain example.com", buf);

    err = verify(chain_client_update_steamstatic_com, L"client-update.fastly.steamstatic.com",
                 "client-update.steamstatic.com", &trust, 0);
    snprintf(buf, sizeof(buf), "policy 0x%08lx", err);
    report(expect_empty ? err == (DWORD)CERT_E_UNTRUSTEDROOT || err == (DWORD)CERT_E_CHAINING : err == 0, "chain client-update.steamstatic.com", buf);

    err = verify(chain_example_com, L"wrong.example.org", "example.com as wrong.example.org", &trust, 0);
    snprintf(buf, sizeof(buf), "policy 0x%08lx, want 0x%08lx (CERT_E_CN_NO_MATCH)", err, (DWORD)CERT_E_CN_NO_MATCH);
    if (!expect_empty) report(err == (DWORD)CERT_E_CN_NO_MATCH, "name mismatch rejected", buf);

    err = verify(chain_selfsigned, NULL, "self-signed", &trust, 0);
    snprintf(buf, sizeof(buf), "policy 0x%08lx, want 0x%08lx (CERT_E_UNTRUSTEDROOT)", err, (DWORD)CERT_E_UNTRUSTEDROOT);
    report(err == (DWORD)CERT_E_UNTRUSTEDROOT, "self-signed rejected", buf);

    /* Leaf without its intermediate, no AIA download: the chain reaches no root
     * (CERT_TRUST_IS_PARTIAL_CHAIN). Windows says CERT_E_CHAINING; Wine without
     * patches/wine/apps/0032 says 0 (trusted). */
    err = verify(chain_steam_leaf_only, L"client-update.fastly.steamstatic.com", "leaf without intermediate", &trust,
                 CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL);
    snprintf(buf, sizeof(buf), "policy 0x%08lx, want 0x%08lx (CERT_E_CHAINING)", err, (DWORD)CERT_E_CHAINING);
    report(err == (DWORD)CERT_E_CHAINING, "partial chain rejected", buf);

    if (net) net_test();

    printf("RESULT: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
