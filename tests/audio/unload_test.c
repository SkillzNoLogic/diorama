/* Plays through ios_output.c in a library, tears it down as __wine_unix_lib_mp_teardown does and
 * unloads it, three times: dyld must really let it go. One file for the library (UNLOAD_LIB: the
 * parts of ios_audio.c that ios_output.c calls) and the program. See run.sh. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef UNLOAD_LIB
#include <stdarg.h>
#include "ios_audio.h"

struct audio_settings audio_settings = { .io_frames = 256, .hw_rate = 48000 };
static _Atomic int callbacks;

void audio_render(float *out, unsigned int frames)
{
    unsigned int i;
    for (i = 0; i < frames * 2; i++) out[i] = (i / 100) & 1 ? 0.0005f : -0.0005f;
    atomic_fetch_add(&callbacks, 1);
}
void audio_event(enum audio_event ev, const char *detail) { }
void audio_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("   ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
static void at_exit(void) { }

__attribute__((visibility("default"))) int play(void)
{
    char desc[512];
    int i;
    atexit(at_exit);    /* ios_audio.c has one too */
    if (output_open() || output_start()) return -1;
    for (i = 0; i < 200 && atomic_load(&callbacks) < 20; i++) usleep(10000);
    output_describe(desc, sizeof(desc));
    audio_log("%s", desc);
    output_stop();
    output_close();
    output_unregister();
    return atomic_load(&callbacks);
}
#else
#include <dlfcn.h>
#include <mach-o/dyld.h>

static int loaded(const char *path)
{
    uint32_t i;
    for (i = 0; i < _dyld_image_count(); i++) if (strstr(_dyld_get_image_name(i), strrchr(path, '/'))) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    int i, n;
    for (i = 1; i <= 3; i++)
    {
        void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        if (!lib) { printf("FAIL %s\n", dlerror()); return 1; }
        if (!loaded(argv[1])) { printf("FAIL the loaded library isn't found\n"); return 1; }
        n = ((int (*)(void))dlsym(lib, "play"))();
        dlclose(lib);
        if (n <= 0) { printf("FAIL no sound output on this Mac (%d callbacks)\n", n); return 1; }
        if (loaded(argv[1])) { printf("FAIL still loaded after playing (%d callbacks)\n", n); return 1; }
    }
    printf("ok, 3 times played and unloaded\n");
    return 0;
}
#endif
