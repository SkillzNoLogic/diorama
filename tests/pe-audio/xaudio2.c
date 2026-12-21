/* XAudio2 (xaudio2_9.dll, Wine's FAudio inside): a 32000 Hz 16-bit stereo source voice plays
 * 2 s of 440 Hz through a mastering voice on the default device. FAudio resamples to the
 * mastering rate and feeds one WASAPI stream: the driver should measure about -6 dBFS.
 * Final line: [xaudio2] ok ... or the failing call with its HRESULT. */
#include "common.h"
#include <mmsystem.h>
#include <xaudio2.h>

#define RATE 32000

typedef HRESULT (WINAPI *create_fn)(IXAudio2 **, UINT32, XAUDIO2_PROCESSOR);

int main(void)
{
    short *data;
    IXAudio2 *xa;
    IXAudio2MasteringVoice *master;
    IXAudio2SourceVoice *voice;
    XAUDIO2_VOICE_DETAILS details;
    XAUDIO2_VOICE_STATE state;
    XAUDIO2_BUFFER xb = {0};
    WAVEFORMATEX fmt = {0};
    HMODULE mod;
    create_fn create;
    struct tone t;
    double start, elapsed;
    UINT64 played = 0;
    UINT32 frames = (UINT32)(TONE_SECONDS * RATE);
    const char *dll = "xaudio2_9.dll";

    test_name = "xaudio2";
    CHECK_HR(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    if (!(mod = LoadLibraryA(dll))) return fail("LoadLibrary(xaudio2_9.dll)", HRESULT_FROM_WIN32(GetLastError()));
    if (!(create = (create_fn)GetProcAddress(mod, "XAudio2Create"))) return fail("GetProcAddress(XAudio2Create)", E_FAIL);
    CHECK_HR(create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR));
    CHECK_HR(IXAudio2_CreateMasteringVoice(xa, &master, XAUDIO2_DEFAULT_CHANNELS, XAUDIO2_DEFAULT_SAMPLERATE, 0,
                                           NULL, NULL, AudioCategory_GameEffects));
    IXAudio2MasteringVoice_GetVoiceDetails(master, &details);
    note("mastering voice %u ch %u Hz", details.InputChannels, details.InputSampleRate);

    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = RATE;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    fmt.nAvgBytesPerSec = RATE * 4;
    CHECK_HR(IXAudio2_CreateSourceVoice(xa, &voice, &fmt, 0, XAUDIO2_DEFAULT_FREQ_RATIO, NULL, NULL, NULL));

    if (!(data = malloc(frames * 4))) return fail("malloc", E_OUTOFMEMORY);
    tone_init(&t, RATE);
    tone_fill_s16(&t, data, frames, 2);
    xb.Flags = XAUDIO2_END_OF_STREAM;
    xb.AudioBytes = frames * 4;
    xb.pAudioData = (const BYTE *)data;
    CHECK_HR(IXAudio2SourceVoice_SubmitSourceBuffer(voice, &xb, NULL));
    CHECK_HR(IXAudio2SourceVoice_Start(voice, 0, XAUDIO2_COMMIT_NOW));
    start = now_s();
    for (;;)
    {
        Sleep(20);
        IXAudio2SourceVoice_GetState(voice, &state, 0);
        if (state.SamplesPlayed > played) played = state.SamplesPlayed;
        if (!state.BuffersQueued) break;
        if (now_s() - start > TONE_SECONDS + 2.0) return fail("source voice still playing 2 s after its end", E_FAIL);
    }
    elapsed = now_s() - start;
    if (elapsed < TONE_SECONDS * 0.9) return fail("source voice finished too early", E_FAIL);
    Sleep(200);

    printf("[xaudio2] ok %u Hz 2 ch s16 source voice, %llu samples played in %.2f s, mastering voice %u ch %u Hz "
           "(expect peak about -6 dBFS)\n", RATE, (unsigned long long)played, elapsed,
           details.InputChannels, details.InputSampleRate);
    fflush(stdout);
    IXAudio2SourceVoice_DestroyVoice(voice);
    IXAudio2MasteringVoice_DestroyVoice(master);
    IXAudio2_Release(xa);
    CoUninitialize();
    return 0;
}
