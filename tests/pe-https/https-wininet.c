/* WinINet part of https.exe (wininet.h and winhttp.h can't be included together). */
#include <windows.h>
#include <wininet.h>
#include <stdio.h>

void result(int ok, const char *fmt, ...);

void test_wininet(const char *url)
{
    HINTERNET s, u = NULL;
    DWORD code = 0, size = sizeof(code), got = 0, total = 0, t0 = GetTickCount();
    char buf[4096];

    s = InternetOpenA("WiniOS-https-test/1.0", INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    if (s) u = InternetOpenUrlA(s, url, NULL, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
    if (u && HttpQueryInfoA(u, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &size, NULL))
    {
        while (InternetReadFile(u, buf, sizeof(buf), &got) && got) total += got;
        result(code == 200, "wininet GET %s: HTTP %lu, %lu bytes, %lu ms", url, code, total, GetTickCount() - t0);
    }
    else
        result(0, "wininet GET %s: error %lu", url, GetLastError());
    if (u) InternetCloseHandle(u);
    if (s) InternetCloseHandle(s);
}

