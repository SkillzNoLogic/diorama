/* Shared helpers of the tests/pe-audio programs: a 440 Hz tone, timing, the result line.
 * Every program prints progress lines and ends with exactly one line
 *   [name] ok <numbers>          or
 *   [name] FAIL <call> hr=0x...  */
#ifndef PE_AUDIO_COMMON_H
#define PE_AUDIO_COMMON_H

#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <stdlib.h>

#define TONE_HZ 440.0
#define TONE_AMP 0.5          /* -6 dBFS */
/* length of the tone: 2 s, or PE_AUDIO_SECONDS (1..600) from the environment, e.g. the app's
 * -wine-env=PE_AUDIO_SECONDS=60 for tests by hand (a call, Siri, headphones in and out) */
static inline double tone_seconds(void)
{
    char buf[16];
    DWORD n = GetEnvironmentVariableA("PE_AUDIO_SECONDS", buf, sizeof(buf));
    double v = n && n < sizeof(buf) ? atof(buf) : 2.0;
    return v >= 1.0 && v <= 600.0 ? v : 2.0;
}
#define TONE_SECONDS tone_seconds()

static const char *test_name = "audio";
static LARGE_INTEGER qpc_freq;

static double now_s(void)
{
    LARGE_INTEGER t;
    if (!qpc_freq.QuadPart) QueryPerformanceFrequency(&qpc_freq);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)qpc_freq.QuadPart;
}

static inline void note(const char *fmt, ...)
{
    va_list ap;
    printf("[%s] ", test_name);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static inline int fail(const char *call, HRESULT hr)
{
    printf("[%s] FAIL %s hr=0x%08lx\n", test_name, call, (unsigned long)hr);
    fflush(stdout);
    return 1;
}

#define CHECK_HR(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) return fail(#call, hr_); } while (0)

/* phase-continuous tone generator */
struct tone { double phase, step; };

static void tone_init(struct tone *t, double rate)
{
    t->phase = 0.0;
    t->step = 2.0 * 3.14159265358979323846 * TONE_HZ / rate;
}

static double tone_next(struct tone *t)
{
    double v = TONE_AMP * sin(t->phase);
    t->phase += t->step;
    if (t->phase > 2.0 * 3.14159265358979323846) t->phase -= 2.0 * 3.14159265358979323846;
    return v;
}

/* Fill 'frames' interleaved frames of 'channels' channels, 16-bit or float. */
static inline void tone_fill_s16(struct tone *t, short *dst, unsigned int frames, unsigned int channels)
{
    unsigned int i, c;
    for (i = 0; i < frames; i++)
    {
        short v = (short)lrint(tone_next(t) * 32767.0);
        for (c = 0; c < channels; c++) *dst++ = v;
    }
}

static inline void tone_fill_f32(struct tone *t, float *dst, unsigned int frames, unsigned int channels)
{
    unsigned int i, c;
    for (i = 0; i < frames; i++)
    {
        float v = (float)tone_next(t);
        for (c = 0; c < channels; c++) *dst++ = v;
    }
}

#endif
