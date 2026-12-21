/* winmm waveOut: 440 Hz for 2 s, 44100 Hz 16-bit stereo (resampled to 48 kHz in the driver),
 * 20 buffers of 100 ms, at most 4 queued. Expected level in the driver's line: about -6 dBFS.
 * Final line: [waveout] ok ... or the failing call with its MMRESULT. */
#include "common.h"
#include <mmsystem.h>

#define RATE 44100
#define CHANNELS 2
#define BUF_FRAMES (RATE / 10)
#define NBUF 4

static int mmfail(const char *call, MMRESULT r)
{
    printf("[waveout] FAIL %s mmresult=%u\n", call, r);
    fflush(stdout);
    return 1;
}

int main(void)
{
    static short data[NBUF][BUF_FRAMES * CHANNELS];
    WAVEHDR hdr[NBUF];
    WAVEFORMATEX fmt = {0};
    HWAVEOUT wo;
    HANDLE done;
    MMRESULT r;
    MMTIME mt;
    struct tone t;
    unsigned int queued = 0, played = 0, total = (unsigned int)(TONE_SECONDS * 10), i;
    double start, elapsed;
    UINT ndev = waveOutGetNumDevs();

    test_name = "waveout";
    note("%u waveOut devices", ndev);
    if (!ndev) return mmfail("waveOutGetNumDevs (no device)", 0);

    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = CHANNELS;
    fmt.nSamplesPerSec = RATE;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = CHANNELS * 2;
    fmt.nAvgBytesPerSec = RATE * fmt.nBlockAlign;
    done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if ((r = waveOutOpen(&wo, WAVE_MAPPER, &fmt, (DWORD_PTR)done, 0, CALLBACK_EVENT)))
        return mmfail("waveOutOpen", r);

    tone_init(&t, RATE);
    memset(hdr, 0, sizeof(hdr));
    start = now_s();
    for (i = 0; i < NBUF && queued < total; i++)
    {
        tone_fill_s16(&t, data[i], BUF_FRAMES, CHANNELS);
        hdr[i].lpData = (char *)data[i];
        hdr[i].dwBufferLength = sizeof(data[i]);
        if ((r = waveOutPrepareHeader(wo, &hdr[i], sizeof(hdr[i])))) return mmfail("waveOutPrepareHeader", r);
        if ((r = waveOutWrite(wo, &hdr[i], sizeof(hdr[i])))) return mmfail("waveOutWrite", r);
        queued++;
    }
    while (played < total)
    {
        if (WaitForSingleObject(done, 1000) != WAIT_OBJECT_0)
            return mmfail("WaitForSingleObject (no WOM_DONE for 1 s)", 0);
        for (i = 0; i < NBUF; i++)
        {
            if (!(hdr[i].dwFlags & WHDR_DONE) || !hdr[i].lpData) continue;
            played++;
            hdr[i].dwFlags &= ~WHDR_DONE;
            if (queued < total)
            {
                tone_fill_s16(&t, data[i], BUF_FRAMES, CHANNELS);
                if ((r = waveOutWrite(wo, &hdr[i], sizeof(hdr[i])))) return mmfail("waveOutWrite (refill)", r);
                queued++;
            }
            else
            {
                waveOutUnprepareHeader(wo, &hdr[i], sizeof(hdr[i]));
                hdr[i].lpData = NULL;
            }
        }
    }
    elapsed = now_s() - start;
    mt.wType = TIME_SAMPLES;
    if ((r = waveOutGetPosition(wo, &mt, sizeof(mt)))) return mmfail("waveOutGetPosition", r);
    if ((r = waveOutReset(wo))) return mmfail("waveOutReset", r);
    if ((r = waveOutClose(wo))) return mmfail("waveOutClose", r);

    printf("[waveout] ok %u Hz %u ch s16, %u buffers of %u frames, played in %.2f s, position %lu samples "
           "(expect peak about -6 dBFS)\n", RATE, CHANNELS, total, BUF_FRAMES, elapsed,
           (unsigned long)(mt.wType == TIME_SAMPLES ? mt.u.sample : 0));
    fflush(stdout);
    return 0;
}
