/* Loads the runtime libraries every bottle carries (scripts/dll-sets/runtimes.txt) and calls one
 * function in each. Prints one line per library and "[rtcheck] N of M ok". */
#include <windows.h>
#include <stdio.h>

static const struct { const char *dll, *func; int kind; } libs[] =
{
    /* kind 0: size_t strlen(const char *) must return 5; 1: int f(void) must return > 0;
     * 2: the export must exist */
    { "msvcr100.dll", "strlen", 0 }, { "msvcp100.dll", "?_Xlength_error@std@@YAXPEBD@Z", 2 },
    { "msvcr110.dll", "strlen", 0 }, { "msvcp110.dll", "?_Xlength_error@std@@YAXPEBD@Z", 2 },
    { "msvcr120.dll", "strlen", 0 }, { "msvcp120.dll", "?_Xlength_error@std@@YAXPEBD@Z", 2 },
    { "vcruntime140.dll", "memcpy", 2 },
#ifndef __aarch64__
    /* x64 only, on Windows too (ARM64 code uses __CxxFrameHandler3 in vcruntime140.dll). Wine's file
     * is ARM64EC code without an ARM64 view; loading it into an ARM64 process should fail but runs
     * its x64 entry stub instead and crashes (HANDOFF.md, open issues). */
    { "vcruntime140_1.dll", "__CxxFrameHandler4", 2 },
#endif
    { "msvcp140.dll", "?_Xlength_error@std@@YAXPEBD@Z", 2 }, { "msvcp140_1.dll", NULL, 2 },
    { "msvcp140_2.dll", NULL, 2 }, { "msvcp140_atomic_wait.dll", "__std_atomic_notify_all_direct", 2 },
    { "msvcp140_codecvt_ids.dll", NULL, 2 }, { "concrt140.dll", NULL, 2 },
    { "vcomp100.dll", "omp_get_max_threads", 1 }, { "vcomp110.dll", "omp_get_max_threads", 1 },
    { "vcomp120.dll", "omp_get_max_threads", 1 }, { "vcomp140.dll", "omp_get_max_threads", 1 },
    { "atl100.dll", "AtlGetVersion", 2 }, { "atl110.dll", "AtlGetVersion", 2 },
};

int main(void)
{
    unsigned int i, ok = 0, count = sizeof(libs) / sizeof(libs[0]);

    for (i = 0; i < count; i++)
    {
        HMODULE mod = LoadLibraryA( libs[i].dll );
        FARPROC proc = mod && libs[i].func ? GetProcAddress( mod, libs[i].func ) : NULL;
        const char *result = "ok";

        if (!mod) result = "not found";
        else if (libs[i].func && !proc) result = "loaded, function missing";
        else if (libs[i].kind == 0 && ((size_t (__cdecl *)(const char *))proc)( "hello" ) != 5) result = "wrong result";
        else if (libs[i].kind == 1 && ((int (__cdecl *)(void))proc)() <= 0) result = "wrong result";
        if (!strcmp( result, "ok" )) ok++;
        printf( "[rtcheck] %-26s %s%s%s\n", libs[i].dll, result, libs[i].func ? "  " : "", libs[i].func ? libs[i].func : "" );
        fflush( stdout );
    }
    printf( "[rtcheck] %u of %u ok\n", ok, count );
    fflush( stdout );
    return ok != count;
}
