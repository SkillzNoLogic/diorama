/* DirectSound: a 22050 Hz 16-bit mono secondary buffer holding 2 s of 440 Hz, buffer volume
 * -6 dB (DSBVOLUME -600), played once. dsound mixes it into its own WASAPI stream: the driver
 * should measure about -12 dBFS. Final line: [dsound] ok ... or the failing call. */
#include "common.h"
#include <mmsystem.h>
#include <dsound.h>

static const GUID my_IID_IDirectSound8 = {0xc50a7e93, 0xf395, 0x4834, {0x9e,0xf6,0x7f,0xa9,0x9d,0xe5,0x09,0x66}};

#define RATE 22050

typedef HRESULT (WINAPI *create8_fn)(const GUID *, IDirectSound8 **, IUnknown *);

int main(void)
{
    IDirectSound8 *ds;
    IDirectSoundBuffer *buf;
    DSBUFFERDESC desc = {0};
    WAVEFORMATEX fmt = {0};
    DSCAPS caps = {0};
    HMODULE mod;
    create8_fn create8;
    void *p1, *p2;
    DWORD n1, n2, status, play = 0, write = 0, frames = (DWORD)(TONE_SECONDS * RATE);
    struct tone t;
    double start, elapsed;
    LONG vol;

    test_name = "dsound";
    (void)my_IID_IDirectSound8;
    if (!(mod = LoadLibraryA("dsound.dll"))) return fail("LoadLibrary(dsound.dll)", HRESULT_FROM_WIN32(GetLastError()));
    if (!(create8 = (create8_fn)GetProcAddress(mod, "DirectSoundCreate8"))) return fail("GetProcAddress(DirectSoundCreate8)", E_FAIL);
    CHECK_HR(create8(NULL, &ds, NULL));
    CHECK_HR(IDirectSound8_SetCooperativeLevel(ds, GetDesktopWindow(), DSSCL_PRIORITY));
    caps.dwSize = sizeof(caps);
    CHECK_HR(IDirectSound8_GetCaps(ds, &caps));
    note("device: secondary rates %lu..%lu Hz, %lu free hw buffers", caps.dwMinSecondarySampleRate,
         caps.dwMaxSecondarySampleRate, caps.dwFreeHwMixingAllBuffers);

    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 1;
    fmt.nSamplesPerSec = RATE;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 2;
    fmt.nAvgBytesPerSec = RATE * 2;
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DSBCAPS_GETCURRENTPOSITION2 | DSBCAPS_CTRLVOLUME | DSBCAPS_GLOBALFOCUS;
    desc.dwBufferBytes = frames * 2;
    desc.lpwfxFormat = &fmt;
    CHECK_HR(IDirectSound8_CreateSoundBuffer(ds, &desc, &buf, NULL));

    tone_init(&t, RATE);
    CHECK_HR(IDirectSoundBuffer_Lock(buf, 0, 0, &p1, &n1, &p2, &n2, DSBLOCK_ENTIREBUFFER));
    tone_fill_s16(&t, p1, n1 / 2, 1);
    if (p2) tone_fill_s16(&t, p2, n2 / 2, 1);
    CHECK_HR(IDirectSoundBuffer_Unlock(buf, p1, n1, p2, n2));
    CHECK_HR(IDirectSoundBuffer_SetVolume(buf, -600));
    CHECK_HR(IDirectSoundBuffer_GetVolume(buf, &vol));

    CHECK_HR(IDirectSoundBuffer_Play(buf, 0, 0, 0));
    start = now_s();
    for (;;)
    {
        Sleep(20);
        CHECK_HR(IDirectSoundBuffer_GetStatus(buf, &status));
        if (!(status & DSBSTATUS_PLAYING)) break;
        CHECK_HR(IDirectSoundBuffer_GetCurrentPosition(buf, &play, &write));
        if (now_s() - start > TONE_SECONDS + 2.0) return fail("buffer still playing 2 s after its end", E_FAIL);
    }
    elapsed = now_s() - start;
    if (elapsed < TONE_SECONDS * 0.9) return fail("buffer stopped too early", E_FAIL);
    Sleep(200);   /* let dsound's mixer push the tail to the device */

    printf("[dsound] ok %u Hz 1 ch s16 secondary buffer, %lu frames played in %.2f s, last play cursor %lu bytes, "
           "volume %ld (expect peak about -12 dBFS)\n", RATE, frames, elapsed, play, vol);
    fflush(stdout);
    IDirectSoundBuffer_Release(buf);
    IDirectSound8_Release(ds);
    return 0;
}
