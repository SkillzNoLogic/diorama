/* OpenAL (OpenAL Soft's OpenAL32.dll, scripts/build-openal-soft.sh, WASAPI backend): one source
 * plays a 44100 Hz 16-bit stereo buffer with 2 s of 440 Hz. Stereo buffers are not panned, so
 * the driver should measure about -6 dBFS. Final line: [openal] ok ... or the failing call. */
#include "common.h"

typedef struct ALCdevice ALCdevice;
typedef struct ALCcontext ALCcontext;
typedef ALCdevice *(__cdecl *alcOpenDevice_fn)(const char *);
typedef ALCcontext *(__cdecl *alcCreateContext_fn)(ALCdevice *, const int *);
typedef char (__cdecl *alcMakeContextCurrent_fn)(ALCcontext *);
typedef const char *(__cdecl *alcGetString_fn)(ALCdevice *, int);
typedef void (__cdecl *alcDestroyContext_fn)(ALCcontext *);
typedef char (__cdecl *alcCloseDevice_fn)(ALCdevice *);
typedef void (__cdecl *alGenX_fn)(int, unsigned int *);
typedef void (__cdecl *alBufferData_fn)(unsigned int, int, const void *, int, int);
typedef void (__cdecl *alSourcei_fn)(unsigned int, int, int);
typedef void (__cdecl *alSourcePlay_fn)(unsigned int);
typedef void (__cdecl *alGetSourcei_fn)(unsigned int, int, int *);
typedef int (__cdecl *alGetError_fn)(void);

#define AL_BUFFER 0x1009
#define AL_SOURCE_STATE 0x1010
#define AL_PLAYING 0x1012
#define AL_FORMAT_STEREO16 0x1103
#define AL_SAMPLE_OFFSET 0x1025
#define ALC_DEVICE_SPECIFIER 0x1005
#define RATE 44100

#define GET(name) name##_fn p_##name = (name##_fn)GetProcAddress(mod, #name); \
    if (!p_##name) return fail("GetProcAddress(" #name ")", E_FAIL)

int main(void)
{
    HMODULE mod;
    ALCdevice *dev;
    ALCcontext *ctx;
    unsigned int buf, src;
    int state = 0, offset = 0, last_offset = 0, err;
    short *data;
    struct tone t;
    double start, elapsed;
    int frames = (int)(TONE_SECONDS * RATE);

    test_name = "openal";
    if (!(mod = LoadLibraryA("OpenAL32.dll"))) return fail("LoadLibrary(OpenAL32.dll)", HRESULT_FROM_WIN32(GetLastError()));
    {
        GET(alcOpenDevice); GET(alcCreateContext); GET(alcMakeContextCurrent); GET(alcGetString);
        GET(alcDestroyContext); GET(alcCloseDevice);
        alGenX_fn p_alGenBuffers = (alGenX_fn)GetProcAddress(mod, "alGenBuffers");
        alGenX_fn p_alGenSources = (alGenX_fn)GetProcAddress(mod, "alGenSources");
        GET(alBufferData); GET(alSourcei); GET(alSourcePlay); GET(alGetSourcei); GET(alGetError);
        if (!p_alGenBuffers || !p_alGenSources) return fail("GetProcAddress(alGen*)", E_FAIL);

        if (!(dev = p_alcOpenDevice(NULL))) return fail("alcOpenDevice(NULL)", E_FAIL);
        note("device: %s", p_alcGetString(dev, ALC_DEVICE_SPECIFIER));
        if (!(ctx = p_alcCreateContext(dev, NULL))) return fail("alcCreateContext", E_FAIL);
        p_alcMakeContextCurrent(ctx);

        if (!(data = malloc(frames * 4))) return fail("malloc", E_OUTOFMEMORY);
        tone_init(&t, RATE);
        tone_fill_s16(&t, data, frames, 2);
        p_alGenBuffers(1, &buf);
        p_alBufferData(buf, AL_FORMAT_STEREO16, data, frames * 4, RATE);
        p_alGenSources(1, &src);
        p_alSourcei(src, AL_BUFFER, (int)buf);
        if ((err = p_alGetError())) return fail("alBufferData/alSourcei (AL error)", err);
        p_alSourcePlay(src);
        start = now_s();
        do
        {
            Sleep(20);
            p_alGetSourcei(src, AL_SOURCE_STATE, &state);
            p_alGetSourcei(src, AL_SAMPLE_OFFSET, &offset);
            if (offset > last_offset) last_offset = offset;
            if (now_s() - start > TONE_SECONDS + 2.0) return fail("source still playing 2 s after its end", E_FAIL);
        } while (state == AL_PLAYING);
        elapsed = now_s() - start;
        if (elapsed < TONE_SECONDS * 0.9) return fail("source stopped too early", E_FAIL);
        Sleep(200);

        printf("[openal] ok %u Hz 2 ch s16 buffer, %d frames played in %.2f s, last offset %d "
               "(expect peak about -6 dBFS)\n", RATE, frames, elapsed, last_offset);
        fflush(stdout);
        p_alcMakeContextCurrent(NULL);
        p_alcDestroyContext(ctx);
        p_alcCloseDevice(dev);
    }
    return 0;
}
