/*
 * WiniOS font check (docs/m3/fonts.md). Console program, GDI only, no window.
 *
 *   fonttest.exe [--list] [--no-check] [--bmp C:\\path\\sample.bmp]
 *
 * Prints how many font families Wine enumerates, then for each Windows font name that
 * WiniOS promises: whether it is enumerated, which face GDI really selects (GetTextFace),
 * its metrics, whether text drawn with it produces pixels, and which scripts have glyphs.
 * --list also prints every family; --bmp writes a line of text per font to look at.
 * Exit code 0 when all required names work.
 *
 * Runs on the Mac (tests/fonts/run-host.sh) and on the device, e.g.
 *   -wine-exe=fonttest-aarch64.exe -wine-env=WINIOS_FONT_DIAG=1 [-wine-env=FONTTEST_LIST=1]
 * (FONTTEST_LIST=1 in the environment is the same as --list.)
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define MAX_FAMILIES 4096
static WCHAR families[MAX_FAMILIES][LF_FACESIZE];
static BYTE family_type[MAX_FAMILIES]; /* 1 = TrueType outlines, 0 = bitmap or CFF */
static int nfamilies;

static int CALLBACK enum_proc( const LOGFONTW *lf, const TEXTMETRICW *tm, DWORD type, LPARAM lp )
{
    int i;
    if (lf->lfFaceName[0] == '@') return 1; /* vertical variants */
    for (i = 0; i < nfamilies; i++) if (!lstrcmpiW( families[i], lf->lfFaceName )) return 1;
    if (nfamilies < MAX_FAMILIES)
    {
        lstrcpynW( families[nfamilies], lf->lfFaceName, LF_FACESIZE );
        family_type[nfamilies++] = (type & TRUETYPE_FONTTYPE) != 0;
    }
    return 1;
}

static int is_enumerated( const WCHAR *name )
{
    int i;
    for (i = 0; i < nfamilies; i++) if (!lstrcmpiW( families[i], name )) return 1;
    return 0;
}

/* Draw text into a 24-bit DIB and return the number of non-white pixels; a simple hash of
 * the bitmap goes to *hash so two renderings can be compared. */
static int render( HDC ref, HFONT font, const WCHAR *text, DWORD *hash )
{
    BITMAPINFO bi;
    BYTE *bits;
    HBITMAP bmp, old_bmp;
    HFONT old_font;
    RECT rc = { 0, 0, 256, 48 };
    HDC dc = CreateCompatibleDC( ref );
    int x, y, count = 0;
    DWORD h = 2166136261u;

    memset( &bi, 0, sizeof(bi) );
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = rc.right;
    bi.bmiHeader.biHeight = -rc.bottom;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bmp = CreateDIBSection( dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0 );
    if (!bmp) { DeleteDC( dc ); if (hash) *hash = 0; return -1; }
    old_bmp = SelectObject( dc, bmp );
    old_font = SelectObject( dc, font );
    FillRect( dc, &rc, GetStockObject( WHITE_BRUSH ) );
    SetTextColor( dc, RGB(0, 0, 0) );
    SetBkMode( dc, TRANSPARENT );
    TextOutW( dc, 4, 4, text, lstrlenW( text ) );
    GdiFlush();
    for (y = 0; y < rc.bottom; y++)
    {
        const BYTE *row = bits + y * ((rc.right * 3 + 3) & ~3);
        for (x = 0; x < rc.right; x++)
        {
            const BYTE *p = row + x * 3;
            if (p[0] != 0xff || p[1] != 0xff || p[2] != 0xff) count++;
            h = (h ^ p[1]) * 16777619u;
        }
    }
    SelectObject( dc, old_font );
    SelectObject( dc, old_bmp );
    DeleteObject( bmp );
    DeleteDC( dc );
    if (hash) *hash = h;
    return count;
}

/* --bmp: one line of text per font into a 24-bit BMP, to look at the rendering. */
static void write_sample_bmp( HDC ref, const WCHAR *path )
{
    static const WCHAR * const names[] = { L"Tahoma", L"MS Sans Serif", L"System", L"Arial", L"Times New Roman",
                                           L"Courier New", L"Segoe UI", L"Verdana", L"Consolas", L"Marlett", L"SimSun" };
    static const WCHAR text[] = L": The quick brown fox 0123 \x00e9\x00fc \x0416\x0434 \x03a9 \x0531 \x2603 \x4e2d\x6587 \x3042 \xd55c";
    const int width = 760, line = 30, count = sizeof(names) / sizeof(names[0]);
    BITMAPINFO bi;
    BITMAPFILEHEADER fh;
    BYTE *bits;
    HBITMAP bmp;
    HANDLE file;
    DWORD written, size;
    RECT rc = { 0, 0, width, line * count + 8 };
    HDC dc = CreateCompatibleDC( ref );
    int i;

    memset( &bi, 0, sizeof(bi) );
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = rc.right;
    bi.bmiHeader.biHeight = -rc.bottom;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    size = ((rc.right * 3 + 3) & ~3) * rc.bottom;
    if (!(bmp = CreateDIBSection( dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0 ))) return;
    SelectObject( dc, bmp );
    FillRect( dc, &rc, GetStockObject( WHITE_BRUSH ) );
    SetBkMode( dc, TRANSPARENT );
    for (i = 0; i < count; i++)
    {
        WCHAR buf[160];
        HFONT font = CreateFontW( -18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, names[i] );
        HFONT old = SelectObject( dc, font );
        lstrcpyW( buf, names[i] );
        lstrcatW( buf, text );
        TextOutW( dc, 6, 4 + i * line, buf, lstrlenW( buf ) );
        SelectObject( dc, old );
        DeleteObject( font );
    }
    GdiFlush();
    memset( &fh, 0, sizeof(fh) );
    fh.bfType = 0x4d42;
    fh.bfOffBits = sizeof(fh) + sizeof(bi.bmiHeader);
    fh.bfSize = fh.bfOffBits + size;
    file = CreateFileW( path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL );
    if (file != INVALID_HANDLE_VALUE)
    {
        WriteFile( file, &fh, sizeof(fh), &written, NULL );
        WriteFile( file, &bi.bmiHeader, sizeof(bi.bmiHeader), &written, NULL );
        WriteFile( file, bits, size, &written, NULL );
        CloseHandle( file );
        printf( "fonttest: wrote sample bitmap\n" );
    }
    else printf( "fonttest: cannot create the sample bitmap, error %lu\n", GetLastError() );
    DeleteObject( bmp );
    DeleteDC( dc );
}

static void print_w( const WCHAR *s )
{
    char buf[256];
    WideCharToMultiByte( CP_UTF8, 0, s, -1, buf, sizeof(buf), NULL, NULL );
    fputs( buf, stdout );
}

struct probe
{
    const WCHAR *name;
    int          required;   /* must select a real face and draw pixels */
    int          exact;      /* GetTextFace must return the requested name */
};

static const struct probe probes[] =
{
    /* Wine's own fonts */
    { L"Tahoma", 1, 1 }, { L"MS Shell Dlg", 1, 0 }, { L"MS Shell Dlg 2", 1, 0 },
    { L"MS Sans Serif", 1, 1 }, { L"System", 1, 1 }, { L"Courier", 1, 1 }, { L"Fixedsys", 1, 1 },
    { L"Small Fonts", 1, 1 }, { L"Marlett", 1, 1 }, { L"Symbol", 1, 1 }, { L"Wingdings", 1, 1 },
    { L"Webdings", 1, 1 },
    /* bundled open fonts under their own names */
    { L"Liberation Sans", 1, 1 }, { L"Liberation Serif", 1, 1 }, { L"Liberation Mono", 1, 1 },
    { L"DejaVu Sans", 1, 1 }, { L"DejaVu Sans Mono", 1, 1 }, { L"Selawik", 1, 1 },
    /* Windows names provided through Replacements / FontSubstitutes */
    { L"Arial", 1, 1 }, { L"Times New Roman", 1, 1 }, { L"Courier New", 1, 1 },
    { L"Segoe UI", 1, 1 }, { L"Segoe UI Semibold", 1, 1 }, { L"Segoe UI Light", 1, 1 },
    { L"Microsoft Sans Serif", 1, 1 }, { L"Helvetica", 1, 0 }, { L"Helv", 1, 0 },
    { L"Tms Rmn", 1, 0 }, { L"Verdana", 1, 1 }, { L"Georgia", 1, 1 }, { L"Calibri", 1, 1 },
    { L"Cambria", 1, 1 }, { L"Trebuchet MS", 1, 1 }, { L"Consolas", 1, 1 },
    { L"Lucida Console", 1, 1 }, { L"Segoe UI Symbol", 1, 1 }, { L"Segoe UI Variable", 1, 0 },
    /* only there when the host's system fonts are readable (iOS / macOS) */
    { L"SimSun", 0, 1 }, { L"Microsoft YaHei", 0, 1 }, { L"PMingLiU", 0, 1 },
    { L"MS Gothic", 0, 1 }, { L"MS UI Gothic", 0, 1 }, { L"Meiryo", 0, 1 }, { L"MS Mincho", 0, 1 },
    { L"Malgun Gothic", 0, 1 }, { L"Gulim", 0, 1 },
    { L"PingFang SC", 0, 1 }, { L"Hiragino Sans", 0, 1 }, { L"Apple SD Gothic Neo", 0, 1 },
    { L"Helvetica Neue", 0, 1 }, { L"Menlo", 0, 1 },
    /* not provided: shows what an unknown name falls back to */
    { L"No Such Font 123", 0, 0 },
};

int wmain( int argc, WCHAR **argv )
{
    static const WCHAR latin[] = L"Hello, WiniOS 123";
    static const WCHAR scripts[][2] = { L"A", L"\x00e9", L"\x0416", L"\x03a9", L"\x05d0", L"\x0627",
                                        L"\x0e01", L"\x4e2d", L"\x3042", L"\xd55c" };
    static const char *script_names[] = { "Latin", "Latin1", "Cyrillic", "Greek", "Hebrew", "Arabic",
                                          "Thai", "Han", "Kana", "Hangul" };
    LOGFONTW lf;
    HDC dc;
    int i, j, list = 0, check = 1, failures = 0, scalable = 0;
    const WCHAR *bmp_path = NULL;
    DWORD start = GetTickCount();

    for (i = 1; i < argc; i++)
    {
        if (!lstrcmpW( argv[i], L"--list" )) list = 1;
        else if (!lstrcmpW( argv[i], L"--no-check" )) check = 0;
        else if (!lstrcmpW( argv[i], L"--bmp" ) && i + 1 < argc) bmp_path = argv[++i];
    }

    /* For launchers that can't pass arguments (the app's -wine-env=FONTTEST_LIST=1). */
    if (GetEnvironmentVariableW( L"FONTTEST_LIST", NULL, 0 )) list = 1;

    if (!(dc = CreateCompatibleDC( NULL )))
    {
        printf( "fonttest: CreateCompatibleDC failed, error %lu\n", GetLastError() );
        return 2;
    }
    memset( &lf, 0, sizeof(lf) );
    lf.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW( dc, &lf, enum_proc, 0, 0 );
    for (i = 0; i < nfamilies; i++) scalable += family_type[i];
    printf( "fonttest: %d families enumerated (%d TrueType, %d bitmap or CFF), %lu ms since start\n",
            nfamilies, scalable, nfamilies - scalable, GetTickCount() - start );
    if (list)
        for (i = 0; i < nfamilies; i++)
        {
            printf( "  family %s \"", family_type[i] ? "tt " : "oth" );
            print_w( families[i] );
            printf( "\"\n" );
        }
    if (!nfamilies)
    {
        printf( "fonttest: FAIL no fonts at all (win32u built without FreeType, or no font files)\n" );
        return 1;
    }

    printf( "%-22s %-4s %-26s %3s %3s %5s  %s\n", "requested", "enum", "selected face", "h", "avw", "px", "glyphs" );
    for (i = 0; i < (int)(sizeof(probes) / sizeof(probes[0])); i++)
    {
        const struct probe *p = &probes[i];
        WCHAR face[LF_FACESIZE] = L"";
        TEXTMETRICW tm;
        HFONT font, old;
        WORD gi;
        int px, enumerated = is_enumerated( p->name ), ok = 1;
        const WCHAR *sample = latin;
        static const WCHAR symbols[] = L"abcdefgh";

        font = CreateFontW( -16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, p->name );
        old = SelectObject( dc, font );
        GetTextFaceW( dc, LF_FACESIZE, face );
        memset( &tm, 0, sizeof(tm) );
        GetTextMetricsW( dc, &tm );
        if (tm.tmCharSet == SYMBOL_CHARSET) sample = symbols;
        px = render( dc, font, sample, NULL );

        print_w( p->name );
        printf( "%*s %-4s ", (int)(22 - lstrlenW( p->name )), "", enumerated ? "yes" : "no" );
        print_w( face );
        printf( "%*s %3ld %3ld %5d  ", (int)(26 - lstrlenW( face )), "", tm.tmHeight, tm.tmAveCharWidth, px );
        for (j = 0; j < (int)(sizeof(scripts) / sizeof(scripts[0])); j++)
        {
            gi = 0xffff;
            if (GetGlyphIndicesW( dc, scripts[j], 1, &gi, GGI_MARK_NONEXISTING_GLYPHS ) == 1 && gi != 0xffff)
                printf( "%s ", script_names[j] );
        }
        SelectObject( dc, old );
        DeleteObject( font );

        if (p->required)
        {
            if (px <= 0) ok = 0;
            if (p->exact && (!enumerated || lstrcmpiW( face, p->name ))) ok = 0;
            if (!ok) failures++;
            printf( "%s\n", ok ? "" : "<-- FAIL" );
        }
        else printf( "%s\n", enumerated ? "" : "(optional, absent)" );
    }

    /* Font linking: a Han character drawn with Tahoma (which has no Han glyphs) must differ
     * from the missing-glyph box when a linked CJK font is installed. */
    {
        HFONT font = CreateFontW( -24, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, 0, L"Tahoma" );
        DWORD h_han, h_kana, h_hangul, h_missing, h_fallback;
        /* Armenian + a snowman: in DejaVu Sans, not in Tahoma or Liberation Sans. This one
         * must work with the bundled fonts alone ("Segoe UI Symbol" -> DejaVu Sans). */
        render( dc, font, L"\x0531\x2603", &h_fallback );
        render( dc, font, L"\xffff\xffff", &h_missing );
        if (h_fallback == h_missing) failures++;
        printf( "fonttest: fallback glyphs from Tahoma through the bundled DejaVu Sans: %s\n",
                h_fallback != h_missing ? "yes" : "no  <-- FAIL" );
        render( dc, font, L"\x4e2d\x6587", &h_han );
        render( dc, font, L"\x3042\x3044", &h_kana );
        render( dc, font, L"\xd55c\xae00", &h_hangul );
        printf( "fonttest: font linking from Tahoma to system CJK fonts: Han %s, Kana %s, Hangul %s\n",
                h_han != h_missing ? "yes" : "no", h_kana != h_missing ? "yes" : "no",
                h_hangul != h_missing ? "yes" : "no" );
        DeleteObject( font );
    }

    if (bmp_path) write_sample_bmp( dc, bmp_path );
    DeleteDC( dc );
    printf( "fonttest: %s (%d required check(s) failed), %lu ms total\n",
            failures ? "FAIL" : "PASS", failures, GetTickCount() - start );
    return (check && failures) ? 1 : 0;
}
