/* WASAPI shared mode, event-driven: 440 Hz for 2 s in the endpoint's mix format, stream volume
 * 0.5 and endpoint volume 0.5 (so the driver's measurement should say about -18 dBFS: tone
 * -6 dBFS, each volume -6 dB). The endpoint volume is set back to its old value at the end.
 * Final line: [wasapi] ok <mix format>, period, buffer, frames and buffers written, events,
 * late events, latency, position; or the failing call with its HRESULT. */
#include "common.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>

static const GUID my_CLSID_MMDeviceEnumerator = {0xbcde0395, 0xe52f, 0x467c, {0x8e,0x3d,0xc4,0x57,0x92,0x91,0x69,0x2e}};
static const GUID my_IID_IMMDeviceEnumerator = {0xa95664d2, 0x9614, 0x4f35, {0xa7,0x46,0xde,0x8d,0xb6,0x36,0x17,0xe6}};
static const GUID my_IID_IAudioClient = {0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1,0x78,0xc2,0xf5,0x68,0xa7,0x03,0xb2}};
static const GUID my_IID_IAudioRenderClient = {0xf294acfc, 0x3146, 0x4483, {0xa7,0xbf,0xad,0xdc,0xa7,0xc2,0x60,0xe2}};
static const GUID my_IID_IAudioClock = {0xcd63314f, 0x3fba, 0x4a1b, {0x81,0x2c,0xef,0x96,0x35,0x87,0x28,0xe7}};
static const GUID my_IID_IAudioStreamVolume = {0x93014887, 0x242d, 0x4068, {0x8a,0x15,0xcf,0x5e,0x93,0xb9,0x0f,0xe3}};
static const GUID my_IID_IAudioEndpointVolume = {0x5cdf2c82, 0x841e, 0x4546, {0x97,0x22,0x0c,0xf7,0x40,0x78,0x22,0x9a}};
static const GUID my_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = {0x00000003, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}};

static int write_frames(IAudioRenderClient *render, const WAVEFORMATEX *fmt, int is_float,
                        struct tone *t, UINT32 frames, HRESULT *hr_out)
{
    BYTE *data;
    HRESULT hr = IAudioRenderClient_GetBuffer(render, frames, &data);
    if (FAILED(hr)) { *hr_out = hr; return 0; }
    if (is_float) tone_fill_f32(t, (float *)data, frames, fmt->nChannels);
    else tone_fill_s16(t, (short *)data, frames, fmt->nChannels);
    hr = IAudioRenderClient_ReleaseBuffer(render, frames, 0);
    if (FAILED(hr)) { *hr_out = hr; return 0; }
    return 1;
}

int main(void)
{
    IMMDeviceEnumerator *enumerator;
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *render;
    IAudioClock *clock;
    IAudioStreamVolume *volume;
    IAudioEndpointVolume *endpoint;
    float old_endpoint = 1.0f, endpoint_now = 0.0f;
    WAVEFORMATEX *fmt;
    REFERENCE_TIME def_period, min_period, latency;
    UINT32 bufsize, padding, total = 0, target, buffers = 0, events = 0, late = 0, timeouts = 0;
    UINT64 pos = 0, freq = 1;
    HANDLE event;
    HRESULT hr, ev_hr;
    struct tone t;
    double start, last, max_gap = 0.0, period_s, elapsed;
    int is_float;
    float vols[8] = {0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f};

    test_name = "wasapi";
    CHECK_HR(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    CHECK_HR(CoCreateInstance(&my_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &my_IID_IMMDeviceEnumerator,
                              (void **)&enumerator));
    CHECK_HR(IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &device));
    CHECK_HR(IMMDevice_Activate(device, &my_IID_IAudioEndpointVolume, CLSCTX_ALL, NULL, (void **)&endpoint));
    CHECK_HR(IAudioEndpointVolume_GetMasterVolumeLevelScalar(endpoint, &old_endpoint));
    hr = ev_hr = IAudioEndpointVolume_SetMasterVolumeLevelScalar(endpoint, 0.5f, NULL);
    if (hr == E_NOTIMPL) note("endpoint volume not supported by this mmdevapi (E_NOTIMPL): expect -12 dBFS instead");
    else if (FAILED(hr)) return fail("IAudioEndpointVolume_SetMasterVolumeLevelScalar", hr);
    CHECK_HR(IAudioEndpointVolume_GetMasterVolumeLevelScalar(endpoint, &endpoint_now));
    CHECK_HR(IMMDevice_Activate(device, &my_IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&client));
    CHECK_HR(IAudioClient_GetMixFormat(client, &fmt));
    is_float = fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
               (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                IsEqualGUID(&((WAVEFORMATEXTENSIBLE *)fmt)->SubFormat, &my_KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
    if (!is_float && fmt->wBitsPerSample != 16) return fail("mix format neither float nor 16-bit", E_FAIL);
    CHECK_HR(IAudioClient_GetDevicePeriod(client, &def_period, &min_period));
    note("mix format %lu Hz %u ch %u-bit %s; device period %.2f ms, minimum %.2f ms",
         fmt->nSamplesPerSec, fmt->nChannels, fmt->wBitsPerSample, is_float ? "float" : "int",
         def_period / 1e4, min_period / 1e4);

    CHECK_HR(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     0, 0, fmt, NULL));
    event = CreateEventW(NULL, FALSE, FALSE, NULL);
    CHECK_HR(IAudioClient_SetEventHandle(client, event));
    CHECK_HR(IAudioClient_GetBufferSize(client, &bufsize));
    CHECK_HR(IAudioClient_GetService(client, &my_IID_IAudioRenderClient, (void **)&render));
    CHECK_HR(IAudioClient_GetService(client, &my_IID_IAudioClock, (void **)&clock));
    CHECK_HR(IAudioClient_GetService(client, &my_IID_IAudioStreamVolume, (void **)&volume));
    CHECK_HR(IAudioStreamVolume_SetAllVolumes(volume, fmt->nChannels, vols));
    CHECK_HR(IAudioClient_GetStreamLatency(client, &latency));
    CHECK_HR(IAudioClock_GetFrequency(clock, &freq));

    tone_init(&t, fmt->nSamplesPerSec);
    target = (UINT32)(TONE_SECONDS * fmt->nSamplesPerSec);
    period_s = def_period / 1e7;

    /* prefill the whole buffer, then start */
    if (!write_frames(render, fmt, is_float, &t, bufsize, &hr)) return fail("GetBuffer/ReleaseBuffer (prefill)", hr);
    total += bufsize;
    buffers++;
    CHECK_HR(IAudioClient_Start(client));
    start = last = now_s();

    while (total < target)
    {
        double now;
        DWORD w = WaitForSingleObject(event, 500);
        now = now_s();
        if (w != WAIT_OBJECT_0)
        {
            timeouts++;
            if (timeouts > 4) return fail("WaitForSingleObject(event): no events", E_FAIL);
            continue;
        }
        events++;
        if (now - last > max_gap) max_gap = now - last;
        if (now - last > 1.5 * period_s) late++;
        last = now;
        CHECK_HR(IAudioClient_GetCurrentPadding(client, &padding));
        if (bufsize - padding)
        {
            UINT32 n = bufsize - padding;
            if (n > target - total) n = target - total;
            if (!write_frames(render, fmt, is_float, &t, n, &hr)) return fail("GetBuffer/ReleaseBuffer", hr);
            total += n;
            buffers++;
        }
    }
    /* let it drain */
    for (;;)
    {
        CHECK_HR(IAudioClient_GetCurrentPadding(client, &padding));
        if (!padding || now_s() - start > TONE_SECONDS + 1.0) break;
        WaitForSingleObject(event, 50);
    }
    elapsed = now_s() - start;
    CHECK_HR(IAudioClock_GetPosition(clock, &pos, NULL));
    CHECK_HR(IAudioClient_Stop(client));
    if (ev_hr != E_NOTIMPL) CHECK_HR(IAudioEndpointVolume_SetMasterVolumeLevelScalar(endpoint, old_endpoint, NULL));
    if (pos * fmt->nSamplesPerSec / freq + 1 < total)
    {
        note("position %llu frames, but %u frames written: not consumed", (unsigned long long)(pos * fmt->nSamplesPerSec / freq), total);
        return fail("IAudioClock_GetPosition (stream did not play out)", E_FAIL);
    }

    printf("[wasapi] ok %lu Hz %u ch %s, period %.2f ms, buffer %u frames, %u frames in %u buffers, "
           "%u events (max gap %.1f ms, %u late), latency %.1f ms, position %llu frames, played in %.2f s, "
           "stream volume 0.5, endpoint volume %.2f (expect peak about %s dBFS)\n",
           fmt->nSamplesPerSec, fmt->nChannels, is_float ? "f32" : "s16", def_period / 1e4, bufsize, total,
           buffers, events, max_gap * 1000.0, late, latency / 1e4,
           (unsigned long long)(pos * fmt->nSamplesPerSec / freq), elapsed, endpoint_now,
           endpoint_now < 0.75f ? "-18" : "-12");
    fflush(stdout);
    IAudioStreamVolume_Release(volume);
    IAudioEndpointVolume_Release(endpoint);
    IAudioClock_Release(clock);
    IAudioRenderClient_Release(render);
    IAudioClient_Release(client);
    IMMDevice_Release(device);
    IMMDeviceEnumerator_Release(enumerator);
    CoTaskMemFree(fmt);
    CoUninitialize();
    return 0;
}
