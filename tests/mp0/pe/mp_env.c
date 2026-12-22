/* Mac test: settings for one program from WINIOS_APP_ENV (kernelbase, get_app_environment), and network
 * details that differ on Apple systems. mp_env.exe env | net */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int fails;
static void check( int ok, const char *what ) { printf( "%s: %s\n", ok ? "ok" : "FAIL", what ); fflush( stdout ); if (!ok) fails++; }

static DWORD child( const char *image, void *env, DWORD flags )
{
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    char cmd[MAX_PATH + 16];
    DWORD code = 99;
    snprintf( cmd, sizeof(cmd), "\"%s\" child", image );
    if (!CreateProcessA( image, cmd, NULL, NULL, FALSE, flags, env, NULL, &si, &pi )) return 98;
    if (WaitForSingleObject( pi.hProcess, 20000 )) TerminateProcess( pi.hProcess, 97 );
    GetExitCodeProcess( pi.hProcess, &code );
    CloseHandle( pi.hProcess ); CloseHandle( pi.hThread );
    return code;
}

/* bits: 1 MP_A=1, 2 MP_B="two", 4 MP_KEEP is there, 8 MP_OLD=new */
static int see(void)
{
    char v[64]; int r = 0;
    if (GetEnvironmentVariableA( "MP_A", v, sizeof(v) ) && !strcmp( v, "1" )) r |= 1;
    if (GetEnvironmentVariableA( "MP_B", v, sizeof(v) ) && !strcmp( v, "two" )) r |= 2;
    if (GetEnvironmentVariableA( "MP_KEEP", v, sizeof(v) ) && !strcmp( v, "kept" )) r |= 4;
    if (GetEnvironmentVariableA( "MP_OLD", v, sizeof(v) ) && !strcmp( v, "new" )) r |= 8;
    return r;
}

static int test_env( const char *self )
{
    char copy[MAX_PATH], *p;
    lstrcpynA( copy, self, sizeof(copy) );
    if ((p = strrchr( copy, '\\' ))) strcpy( p + 1, "Mp Other.exe" );
    check( CopyFileA( self, copy, FALSE ), "copy of the program under a name with a space" );
    SetEnvironmentVariableA( "MP_KEEP", "kept" );
    SetEnvironmentVariableA( "MP_OLD", "old" );
    check( child( copy, NULL, 0 ) == 4, "nothing is changed without WINIOS_APP_ENV" );
    SetEnvironmentVariableA( "WINIOS_APP_ENV", "first.exe|MP_A=7|mp other.exe|MP_A=1 junk MP_B=two  MP_OLD=new|last.exe|MP_B=x" );
    check( child( copy, NULL, 0 ) == 15, "inherited environment: set, replaced, the rest kept" );
    check( child( copy, "MP_KEEP=kept\0MP_OLD=old\0", 0 ) == 15, "ANSI environment of the caller" );
    check( child( copy, L"MP_KEEP=kept\0MP_OLD=old\0", CREATE_UNICODE_ENVIRONMENT ) == 15, "Unicode environment of the caller" );
    check( child( self, NULL, 0 ) == 4, "another program: nothing is changed" );
    check( see() == 4, "the caller's own environment is as before" );
    SetEnvironmentVariableA( "WINIOS_APP_ENV", "mp other.exe" );
    check( child( copy, NULL, 0 ) == 4, "a list without settings" );
    DeleteFileA( copy );
    return fails;
}

static int test_net(void)
{
    static GUID guid = WSAID_WSARECVMSG;
    WSADATA wsa; SOCKET s, c; struct sockaddr_in a = { AF_INET }, from; int len = sizeof(a), on = 1, ttl = -1, tos = -1;
    LPFN_WSARECVMSG recvmsg_ptr = NULL; DWORD n = 0, size = 0, tv = 3000; char data[16], ctl[256];
    WSABUF buf = { sizeof(data), data }; WSAMSG msg = { 0 }; WSACMSGHDR *h;
    IP_ADAPTER_ADDRESSES *aa; MIB_IPFORWARDTABLE *t; ULONG r, i, def = 0, bad = 0;

    WSAStartup( 0x202, &wsa );
    s = socket( AF_INET, SOCK_DGRAM, 0 ); c = socket( AF_INET, SOCK_DGRAM, 0 );
    a.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
    bind( s, (struct sockaddr *)&a, sizeof(a) ); getsockname( s, (struct sockaddr *)&a, &len );
    setsockopt( s, SOL_SOCKET, SO_RCVTIMEO, (char *)&tv, sizeof(tv) );
    check( !setsockopt( s, IPPROTO_IP, 40 /* IP_RECVTOS */, (char *)&on, sizeof(on) ), "IP_RECVTOS can be set" );
    check( !setsockopt( s, IPPROTO_IP, 21 /* IP_RECVTTL */, (char *)&on, sizeof(on) ), "IP_RECVTTL can be set" );
    WSAIoctl( s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &recvmsg_ptr, sizeof(recvmsg_ptr), &n, NULL, NULL );
    sendto( c, "x", 1, 0, (struct sockaddr *)&a, sizeof(a) );
    msg.name = (struct sockaddr *)&from; msg.namelen = sizeof(from); msg.lpBuffers = &buf; msg.dwBufferCount = 1;
    msg.Control.buf = ctl; msg.Control.len = sizeof(ctl);
    if (recvmsg_ptr && !recvmsg_ptr( s, &msg, &n, NULL, NULL ))
        for (h = WSA_CMSG_FIRSTHDR( &msg ); h; h = WSA_CMSG_NXTHDR( &msg, h ))
        {
            if (h->cmsg_level != IPPROTO_IP) continue;
            if (h->cmsg_type == 3 /* IP_TOS */) tos = *(int *)WSA_CMSG_DATA( h );
            if (h->cmsg_type == 4 /* IP_TTL */ || h->cmsg_type == 21) ttl = *(int *)WSA_CMSG_DATA( h );
        }
    printf( "received: tos %d ttl %d\n", tos, ttl );
    check( tos == 0, "the TOS of a received message" );
    check( ttl > 0 && ttl <= 255, "the TTL of a received message" );

    size = 65536; aa = malloc( size );
    r = GetAdaptersAddresses( AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS, NULL, aa, &size );
    printf( "GetAdaptersAddresses: %lu\n", r );
    check( !r, "GetAdaptersAddresses" );
    size = 0; r = GetIpForwardTable( NULL, &size, FALSE ); size += 65536; t = malloc( size );
    r = GetIpForwardTable( t, &size, FALSE );
    for (i = 0; !r && i < t->dwNumEntries; i++)
    {
        if (!t->table[i].dwForwardDest && !t->table[i].dwForwardMask) def++;
        if (t->table[i].dwForwardDest & ~t->table[i].dwForwardMask) bad++;
    }
    printf( "GetIpForwardTable: %lu, %lu routes, %lu default, %lu with bits outside the mask\n", r, r ? 0 : t->dwNumEntries, def, bad );
    check( !r && !bad, "GetIpForwardTable" );
    return fails;
}

int main( int argc, char **argv )
{
    char self[MAX_PATH];
    if (argc > 1 && !strcmp( argv[1], "child" )) return see();
    GetModuleFileNameA( NULL, self, sizeof(self) );
    if (argc > 1 && !strcmp( argv[1], "net" )) test_net(); else test_env( self );
    printf( "mp_env: %s\n", fails ? "FAILED" : "PASS" );
    return fails != 0;
}
