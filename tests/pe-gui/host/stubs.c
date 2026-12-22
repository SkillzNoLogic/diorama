/* Host-side check of wineuikit.drv's compositor and input path (tests/pe-gui/host/run.sh).
 *
 * The driver's Unix sources are compiled for macOS and linked with this file, which stands
 * in for win32u/ntdll: a table of fake windows, surfaces that are plain pixel buffers, and
 * a recorder for injected input. compositor_test() then plays what win32u does for a few
 * windows (create surface, WindowPosChanged, flush) and checks the image that the app
 * (App/Runtime/wi_display.c) composes, pixel by pixel. No Wine runs here.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wingdi.h"
#include "winuser.h"
#include "ntuser.h"
#include "wine/gdi_driver.h"
#include "wine/unixlib.h"
#include "wine/winios_display.h"
#include "unixlib.h"

#define EXPORT __attribute__((visibility("default")))

/* ---- ntdll ---- */
static struct __wine_debug_channel *dummy_channel;
const char * __cdecl __wine_dbg_strdup( const char *str )
{
    static __thread char buf[8][256];
    static __thread int pos;
    char *ret = buf[pos++ & 7];
    snprintf( ret, 256, "%s", str );
    return ret;
}
int __cdecl __wine_dbg_output( const char *str ) { return getenv( "TEST_TRACE" ) ? fputs( str, stderr ) : 0; }
int __cdecl __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel, const char *function )
{
    (void)dummy_channel;
    if (cls > __WINE_DBCL_FIXME && !getenv( "TEST_TRACE" )) return -1;
    if (getenv( "TEST_TRACE" )) fprintf( stderr, "%s:%s ", channel->name, function );
    return 0;
}
unsigned char __cdecl __wine_dbg_get_channel_flags( struct __wine_debug_channel *channel ) { return 0xff; }

HANDLE WINAPI PsGetCurrentThreadId(void) { return (HANDLE)0x24; }
NTSTATUS WINAPI NtClose( HANDLE handle ) { return 0; }
unsigned int CDECL wine_server_call( void *req ) { return 0; }
NTSTATUS CDECL wine_server_fd_to_handle( int fd, unsigned int access, unsigned int attributes, HANDLE *handle )
{
    *handle = (HANDLE)0x44;
    return 0;
}

/* ---- win32u: windows ---- */
#define DESKTOP ((HWND)0x10020)
#define MAX_WINDOWS 16
static struct { HWND hwnd, parent; UINT style; } windows[MAX_WINDOWS];
static HWND order[MAX_WINDOWS];   /* top-level Z order, topmost first */
static int order_count;

static int find_window( HWND hwnd )
{
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].hwnd == hwnd) return i;
    return -1;
}

HWND WINAPI NtUserGetAncestor( HWND hwnd, UINT type )
{
    int i = find_window( hwnd );
    return i < 0 ? 0 : windows[i].parent;
}

NTSTATUS WINAPI NtUserBuildHwndList( HDESK desktop, HWND hwnd, BOOL children, BOOL non_immersive,
                                     ULONG thread_id, ULONG count, HWND *buffer, ULONG *size )
{
    if (hwnd || children) abort();   /* as win32u's list_window_children( 0 ): top-level windows in Z order */
    *size = order_count + 1;
    if (count < order_count + 1) return STATUS_BUFFER_TOO_SMALL;
    memcpy( buffer, order, order_count * sizeof(*buffer) );
    buffer[order_count] = HWND_BOTTOM;
    return 0;
}

ULONG_PTR WINAPI NtUserCallNoParam( ULONG code )
{
    if (code == NtUserCallNoParam_GetDesktopWindow) return (ULONG_PTR)DESKTOP;
    abort();
}

#define MAX_INPUTS 64
static INPUT inputs[MAX_INPUTS];
static int input_count, flush_count;

ULONG_PTR WINAPI NtUserCallHwndParam( HWND hwnd, DWORD_PTR param, DWORD code )
{
    if (code == NtUserCallHwndParam_GetWindowLongW)
    {
        int i = find_window( hwnd );
        return (i >= 0 && (int)param == GWL_STYLE) ? windows[i].style : 0;
    }
    if (code == NtUserCallHwndParam_SendHardwareInput)
    {
        struct send_hardware_input_params *params = (void *)param;
        /* the "batch complete" marker that makes win32u send the motion it accumulated */
        if (params->input->type == INPUT_MOUSE && params->input->mi.dwFlags == MOUSEEVENTF_MOVE_NOCOALESCE)
        {
            flush_count++;
            return TRUE;
        }
        if (input_count < MAX_INPUTS) inputs[input_count++] = *params->input;
        return TRUE;
    }
    abort();
}

/* ---- win32u: not reached here ---- */
ULONG_PTR WINAPI NtUserCallHwnd( HWND hwnd, DWORD code ) { abort(); }
BOOL WINAPI NtUserPostMessage( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp ) { abort(); }
void *client_surface_create( const struct client_surface_funcs *funcs, HWND hwnd, int format, BOOL raw ) { return NULL; }

LRESULT WINAPI NtUserMessageCall( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, void *info, DWORD type, BOOL ansi ) { return 0; }

/* ---- win32u: surfaces ---- */
struct test_surface
{
    struct window_surface base;
    BITMAPINFO info;
    UINT32 *bits;
    BYTE *shape;     /* 1bpp, or NULL */
};

struct window_surface *window_surface_create( const struct window_surface_funcs *funcs, HWND hwnd,
                                              const RECT *rect, BITMAPINFO *info, HBITMAP bitmap )
{
    struct test_surface *s = calloc( 1, sizeof(*s) );
    s->base.funcs = funcs;
    s->base.ref = 1;
    s->base.hwnd = hwnd;
    s->base.rect = *rect;
    s->base.color_key = CLR_INVALID;
    s->base.alpha_bits = -1;
    s->info = *info;
    s->bits = calloc( info->bmiHeader.biWidth * -info->bmiHeader.biHeight, 4 );
    return &s->base;
}

void window_surface_release( struct window_surface *surface )
{
    struct test_surface *s = (struct test_surface *)surface;
    if (--surface->ref) return;
    surface->funcs->destroy( surface );
    free( s->bits );
    free( s->shape );
    free( s );
}

static const struct user_driver_funcs *drv;
void __wine_set_user_driver( const struct user_driver_funcs *funcs, UINT version )
{
    if (version != WINE_GDI_DRIVER_VERSION) abort();
    drv = funcs;
}

/* ---- the test ---- */
extern const unixlib_entry_t __wine_unix_call_funcs[];

static int failures, checks;
static const UINT32 *(*get_pixels)(void);   /* host's copy of the desktop */
static int desk_w, desk_h;

static void check_pixel( const char *what, int x, int y, UINT32 expect, int tolerance )
{
    UINT32 got = get_pixels()[y * desk_w + x] & 0x00ffffff;
    int ok = 1;
    for (int shift = 0; shift < 24; shift += 8)
        if (abs( (int)((got >> shift) & 0xff) - (int)((expect >> shift) & 0xff) ) > tolerance) ok = 0;
    checks++;
    if (!ok)
    {
        failures++;
        printf( "FAIL %s: pixel %d,%d is %06x, expected %06x\n", what, x, y, (unsigned)got, (unsigned)(expect & 0xffffff) );
    }
}

/* what win32u's get_surface_rect() does */
static BOOL surface_rect_for( const RECT *visible, RECT *surface )
{
    RECT virt = { 0, 0, desk_w, desk_h };
    *surface = *visible;
    if (surface->right - surface->left > desk_w || surface->bottom - surface->top > desk_h)
    {
        surface->left = max( surface->left, virt.left );
        surface->top = max( surface->top, virt.top );
        surface->right = min( surface->right, virt.right );
        surface->bottom = min( surface->bottom, virt.bottom );
        if (surface->left >= surface->right || surface->top >= surface->bottom) return FALSE;
    }
    OffsetRect( surface, -visible->left, -visible->top );
    surface->left &= ~127;
    surface->top  &= ~127;
    surface->right  = max( surface->left + 128, (surface->right + 127) & ~127 );
    surface->bottom = max( surface->top + 128, (surface->bottom + 127) & ~127 );
    return TRUE;
}

struct test_window { HWND hwnd; RECT rect; struct window_surface *surface; };

static void raise_window( HWND hwnd )
{
    int i, j = 0;
    HWND tmp[MAX_WINDOWS];
    tmp[j++] = hwnd;
    for (i = 0; i < order_count; i++) if (order[i] != hwnd) tmp[j++] = order[i];
    memcpy( order, tmp, j * sizeof(*order) );
    order_count = j;
}

/* SetWindowPos: tells the driver, gets a surface the way win32u's get_window_surface() does */
static void set_window_pos( struct test_window *win, int x, int y, int w, int h, BOOL visible )
{
    struct window_rects rects;
    RECT surface_rect;
    int i = find_window( win->hwnd );

    if (i < 0)
    {
        i = find_window( 0 );
        windows[i].hwnd = win->hwnd;
        windows[i].parent = win->hwnd == DESKTOP ? 0 : DESKTOP;
        if (win->hwnd != DESKTOP) raise_window( win->hwnd );
    }
    windows[i].style = visible ? WS_VISIBLE : 0;
    SetRect( &win->rect, x, y, x + w, y + h );
    rects.window = rects.client = rects.visible = win->rect;

    if (!drv->pWindowPosChanging( win->hwnd, 0, FALSE, &rects )) abort();
    if (visible && surface_rect_for( &win->rect, &surface_rect ))
    {
        if (win->surface && !EqualRect( &win->surface->rect, &surface_rect ))
        {
            window_surface_release( win->surface );
            win->surface = NULL;
        }
        drv->pCreateWindowSurface( win->hwnd, FALSE, &surface_rect, &win->surface );
    }
    else if (win->surface)
    {
        window_surface_release( win->surface );
        win->surface = NULL;
    }
    drv->pWindowPosChanged( win->hwnd, 0, 0, 0, &rects, win->surface );
}

/* paints the whole window with color(x, y) (window coordinates) and flushes */
static void paint_window( struct test_window *win, UINT32 (*color)( int x, int y ) )
{
    struct test_surface *s = (struct test_surface *)win->surface;
    int w = s->info.bmiHeader.biWidth, h = -s->info.bmiHeader.biHeight;
    RECT dirty = { 0, 0, w, h };

    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            s->bits[y * w + x] = color( x + s->base.rect.left, y + s->base.rect.top );
    s->base.funcs->flush( &s->base, &s->base.rect, &dirty, &s->info, s->bits, s->shape != NULL, &s->info, s->shape );
}

#define TEAL   0x00008080
#define RED    0x00e02020
#define GREEN  0x0020c020
#define BLUE   0x002020e0
#define YELLOW 0x00f0e020
#define KEY    0x00ff00ff
static UINT32 teal( int x, int y ) { return TEAL; }
static UINT32 red( int x, int y ) { return RED; }
static UINT32 green( int x, int y ) { return GREEN; }
static UINT32 blue( int x, int y ) { return BLUE; }
static UINT32 yellow_keyed( int x, int y ) { return ((x / 20 + y / 20) & 1) ? YELLOW : KEY; }
static UINT32 premul_white( int x, int y ) { return x < 60 ? 0x80808080 : 0xffffffff; }   /* 50% white, then opaque */
static UINT32 position( int x, int y ) { return ((x & 0xff) << 16) | ((y & 0xff) << 8) | ((x >> 8) << 4) | 0x08; }

static UINT32 mix( UINT32 top, UINT32 under, int alpha )
{
    UINT32 ret = 0;
    for (int shift = 0; shift < 24; shift += 8)
        ret |= ((((top >> shift) & 0xff) * alpha + ((under >> shift) & 0xff) * (255 - alpha)) / 255) << shift;
    return ret;
}

EXPORT int compositor_test( const UINT32 *(*pixels)(void), int width, int height,
                            int (*pointer)( int, int, unsigned int, int ), int (*key)( unsigned int, unsigned int ),
                            void (*snapshot)( const char *name ) )
{
    struct test_window desktop = { DESKTOP }, a = { (HWND)0x10030 }, b = { (HWND)0x10040 }, c = { (HWND)0x10050 },
                       d = { (HWND)0x10060 }, big = { (HWND)0x10070 }, e = { (HWND)0x10080 };
    struct init_params start = {0};
    struct input_init_params init = { .created_desktop = TRUE };
    NTSTATUS status;

    get_pixels = pixels;
    desk_w = width;
    desk_h = height;

    if ((status = __wine_unix_call_funcs[uikitdrv_unix_func_init]( &start ))) { printf( "FAIL init %#x\n", (int)status ); return 1; }
    if (!drv) { printf( "FAIL no driver registered\n" ); return 1; }
    if (!start.create_desktop) { failures++; printf( "FAIL the first process must create the desktop\n" ); }
    check_pixel( "initial fill", 5, 5, 0x3a6ea5, 0 );

    /* desktop window */
    set_window_pos( &desktop, 0, 0, width, height, TRUE );
    paint_window( &desktop, teal );
    check_pixel( "desktop", 5, 5, TEAL, 0 );
    check_pixel( "desktop corner", width - 1, height - 1, TEAL, 0 );

    /* opaque window */
    set_window_pos( &a, 20, 40, 300, 200, TRUE );
    check_pixel( "unpainted window shows nothing yet", 30, 50, TEAL, 0 );
    paint_window( &a, red );
    check_pixel( "a", 20, 40, RED, 0 );
    check_pixel( "a last pixel", 319, 239, RED, 0 );
    check_pixel( "a right edge (surface is rounded up to 384)", 320, 100, TEAL, 0 );
    check_pixel( "a bottom edge", 100, 240, TEAL, 0 );

    /* layered window with constant alpha on top of it */
    set_window_pos( &b, 200, 150, 150, 200, TRUE );
    b.surface->alpha_bits = 128u << 24;
    paint_window( &b, green );
    check_pixel( "b over a", 250, 200, mix( GREEN, RED, 128 ), 2 );
    check_pixel( "b over desktop", 340, 300, mix( GREEN, TEAL, 128 ), 2 );

    /* colour-keyed window */
    set_window_pos( &c, 40, 300, 120, 120, TRUE );
    c.surface->color_key = KEY;
    paint_window( &c, yellow_keyed );
    check_pixel( "c keyed out", 45, 305, TEAL, 0 );
    check_pixel( "c solid", 65, 305, YELLOW, 0 );

    /* per-pixel alpha window (premultiplied) */
    set_window_pos( &d, 200, 400, 120, 60, TRUE );
    d.surface->alpha_mask = 0xff000000;
    paint_window( &d, premul_white );
    check_pixel( "d half white", 210, 410, mix( 0xffffff, TEAL, 128 ), 2 );
    check_pixel( "d opaque white", 300, 410, 0xffffff, 0 );

    /* shaped window: a 1bpp mask with the left half visible */
    set_window_pos( &e, 40, 460, 100, 60, TRUE );
    {
        struct test_surface *s = (struct test_surface *)e.surface;
        int w = s->info.bmiHeader.biWidth, h = -s->info.bmiHeader.biHeight, stride = ((w + 31) >> 3) & ~3;
        s->shape = calloc( stride, h );
        for (int y = 0; y < h; y++) for (int x = 0; x < 50; x++) s->shape[y * stride + x / 8] |= 0x80 >> (x & 7);
    }
    paint_window( &e, blue );
    check_pixel( "e inside shape", 60, 480, BLUE, 0 );
    check_pixel( "e outside shape", 120, 480, TEAL, 0 );
    snapshot( "1-windows" );

    /* Z order: a to the top */
    raise_window( a.hwnd );
    set_window_pos( &a, 20, 40, 300, 200, TRUE );
    check_pixel( "a raised over b", 250, 200, RED, 0 );
    check_pixel( "b still over desktop", 340, 300, mix( GREEN, TEAL, 128 ), 2 );

    /* move without repaint: content follows, old place is repaired */
    set_window_pos( &a, 60, 80, 300, 200, TRUE );
    check_pixel( "a moved, new place", 359, 279, RED, 0 );
    check_pixel( "a moved, old place", 25, 45, TEAL, 0 );

    /* resize: the surface changes size (384 -> 512 wide), old content stays until the repaint */
    set_window_pos( &a, 60, 80, 330, 200, TRUE );
    check_pixel( "a resized, old content kept", 100, 100, RED, 0 );
    paint_window( &a, red );
    check_pixel( "a resized, new part", 385, 100, RED, 0 );

    /* window larger than the desktop, far off to the left: cropped surface whose origin isn't 0,0 */
    set_window_pos( &big, -300, 560, 1000, 100, TRUE );
    if (big.surface->rect.left != 256) { failures++; printf( "FAIL test setup: cropped surface at %d\n", (int)big.surface->rect.left ); }
    paint_window( &big, position );
    check_pixel( "big, window x 300", 0, 560, position( 300, 0 ), 0 );
    check_pixel( "big, window x 500 y 50", 200, 610, position( 500, 50 ), 0 );
    check_pixel( "big, last column", width - 1, 659, position( 300 + width - 1, 99 ), 0 );
    check_pixel( "below big", 100, 660, TEAL, 0 );
    snapshot( "2-moved" );

    /* hide and show again: nothing stale */
    set_window_pos( &b, 200, 150, 150, 200, FALSE );
    check_pixel( "b hidden", 340, 340, TEAL, 0 );
    raise_window( b.hwnd );
    set_window_pos( &b, 200, 150, 150, 200, TRUE );
    check_pixel( "b shown but not painted", 340, 340, TEAL, 0 );
    paint_window( &b, green );
    check_pixel( "b repainted (opaque now)", 340, 340, GREEN, 0 );
    check_pixel( "b over a", 250, 200, GREEN, 0 );

    /* destroy */
    drv->pDestroyWindow( a.hwnd );
    windows[find_window( a.hwnd )].hwnd = 0;
    check_pixel( "a destroyed", 70, 90, TEAL, 0 );
    check_pixel( "b remains", 250, 200, GREEN, 0 );
    snapshot( "3-final" );

    /* input: refused before the desktop thread is up, then delivered in order */
    if (pointer( 10, 10, WINIOS_POINTER_MOVE, 0 ) != -1) { failures++; printf( "FAIL pointer event accepted before input_init\n" ); }
    if ((status = __wine_unix_call_funcs[uikitdrv_unix_func_input_init]( &init )) || init.width != width || init.height != height)
    {
        failures++;
        printf( "FAIL input_init %#x %ux%u\n", (int)status, init.width, init.height );
    }
    if (pointer( 100, 200, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_DOWN, 0 )) { failures++; printf( "FAIL pointer event refused\n" ); }
    pointer( 5000, -3, WINIOS_POINTER_MOVE | WINIOS_POINTER_LEFT_UP, 0 );
    pointer( 50, 60, WINIOS_POINTER_MOVE | WINIOS_POINTER_WHEEL, -120 );
    key( 0x1c, 0 );
    key( 0x4b, WINIOS_KEY_UP | WINIOS_KEY_EXTENDED );
    if (!drv->pProcessEvents( QS_ALLINPUT )) { failures++; printf( "FAIL ProcessEvents didn't drain\n" ); }
    checks += 7;
    if (flush_count != 1) { failures++; printf( "FAIL %d motion flushes after one batch of events, expected 1\n", flush_count ); }
    if (input_count != 5) { failures++; printf( "FAIL %d inputs injected, expected 5\n", input_count ); }
    else
    {
        if (inputs[0].type != INPUT_MOUSE || inputs[0].mi.dx != 100 || inputs[0].mi.dy != 200 ||
            inputs[0].mi.dwFlags != (MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTDOWN))
        { failures++; printf( "FAIL input 0: %d,%d %#x\n", (int)inputs[0].mi.dx, (int)inputs[0].mi.dy, (int)inputs[0].mi.dwFlags ); }
        if (inputs[1].mi.dx != width - 1 || inputs[1].mi.dy != 0 ||
            inputs[1].mi.dwFlags != (MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE | MOUSEEVENTF_LEFTUP))
        { failures++; printf( "FAIL input 1 (clamping): %d,%d %#x\n", (int)inputs[1].mi.dx, (int)inputs[1].mi.dy, (int)inputs[1].mi.dwFlags ); }
        if (!(inputs[2].mi.dwFlags & MOUSEEVENTF_WHEEL) || (int)inputs[2].mi.mouseData != -120)
        { failures++; printf( "FAIL input 2 (wheel): %#x %d\n", (int)inputs[2].mi.dwFlags, (int)inputs[2].mi.mouseData ); }
        if (inputs[3].type != INPUT_KEYBOARD || inputs[3].ki.wScan != 0x1c || inputs[3].ki.dwFlags != KEYEVENTF_SCANCODE)
        { failures++; printf( "FAIL input 3 (key): %#x %#x\n", inputs[3].ki.wScan, (int)inputs[3].ki.dwFlags ); }
        if (inputs[4].ki.wScan != 0x4b || inputs[4].ki.dwFlags != (KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP | KEYEVENTF_EXTENDEDKEY))
        { failures++; printf( "FAIL input 4 (key up): %#x %#x\n", inputs[4].ki.wScan, (int)inputs[4].ki.dwFlags ); }
    }

    printf( "%s: %d checks, %d failures\n", failures ? "FAILED" : "ok", checks, failures );
    return failures != 0;
}
