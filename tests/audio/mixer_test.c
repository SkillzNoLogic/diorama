/* Host tests of the WiniOS audio mixer (vendor/wine-audio/dlls/winecoreaudio.drv/ios_mixer.c):
 * conversion, downmix, volume, resampling and the measurement used in the device log.
 * Built and run by tests/audio/run.sh. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "ios_mixer.h"

static int failures, checks;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) <= (tol))

static const double PI = 3.14159265358979323846;

static void test_meter(void)
{
    static float buf[96000 * 2];
    struct mix_meter m;
    char line[256];
    int i;

    for (i = 0; i < 96000; i++)
        buf[2 * i] = buf[2 * i + 1] = 0.5f * (float)sin(2 * PI * 440.0 * i / 48000.0);
    mix_meter_reset(&m);
    mix_meter_add(&m, buf, 40000);
    mix_meter_add(&m, buf + 80000, 56000);
    mix_meter_format(&m, 48000, line, sizeof(line));
    printf("  meter, 440 Hz at half scale: %s\n", line);
    CHECK(m.frames == 96000, "frames %llu", (unsigned long long)m.frames);
    CHECK(NEAR(mix_meter_peak_db(&m), -6.02, 0.05), "peak %.2f", mix_meter_peak_db(&m));
    CHECK(NEAR(mix_meter_rms_db(&m), -9.03, 0.05), "rms %.2f", mix_meter_rms_db(&m));
    CHECK(NEAR(mix_meter_freq(&m, 48000), 440.0, 0.5), "freq %.2f", mix_meter_freq(&m, 48000));

    memset(buf, 0, sizeof(buf));
    mix_meter_reset(&m);
    mix_meter_add(&m, buf, 1000);
    mix_meter_format(&m, 48000, line, sizeof(line));
    CHECK(strstr(line, "silent") != NULL, "silence: %s", line);
    CHECK(mix_meter_freq(&m, 48000) == 0.0, "silence has no frequency");
}

static void test_convert(void)
{
    struct mix_format f;
    struct mix_matrix m;
    float out[16];
    int16_t s16[4] = { 16384, -32768, -16384, 32767 };
    uint8_t u8[2] = { 192, 64 };
    uint8_t s24[6] = { 0x00, 0x00, 0x40, 0x00, 0x00, 0xc0 };   /* +0.5, -0.5 */
    float f32m[2] = { 0.25f, -1.0f };
    double f64[2] = { 0.125, -0.125 };
    int32_t s32[2] = { 1 << 30, -(1 << 30) };
    float f51[6] = { 1.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };   /* FL FR FC LFE BL BR */
    float vols[2] = { 0.5f, 0.25f };

    f = (struct mix_format){ MIX_SAMPLE_S16, 2, 4, 44100, 0 };
    mix_matrix_init(&m, 2, 0, NULL);
    mix_to_stereo(&f, &m, s16, 2, out);
    CHECK(NEAR(out[0], 0.5, 1e-6) && NEAR(out[1], -1.0, 1e-6) && NEAR(out[2], -0.5, 1e-6) && NEAR(out[3], 32767.0 / 32768, 1e-6),
          "s16 stereo: %f %f %f %f", out[0], out[1], out[2], out[3]);

    mix_matrix_init(&m, 2, 0, vols);
    mix_to_stereo(&f, &m, s16, 1, out);
    CHECK(NEAR(out[0], 0.25, 1e-6) && NEAR(out[1], -0.25, 1e-6), "s16 volumes: %f %f", out[0], out[1]);

    f = (struct mix_format){ MIX_SAMPLE_U8, 1, 1, 8000, 0 };
    mix_matrix_init(&m, 1, 0, NULL);
    mix_to_stereo(&f, &m, u8, 2, out);
    CHECK(NEAR(out[0], 0.5, 1e-6) && NEAR(out[1], 0.5, 1e-6) && NEAR(out[2], -0.5, 1e-6) && NEAR(out[3], -0.5, 1e-6),
          "u8 mono to both sides: %f %f %f %f", out[0], out[1], out[2], out[3]);

    f = (struct mix_format){ MIX_SAMPLE_S24, 2, 6, 48000, 0 };
    mix_matrix_init(&m, 2, 0, NULL);
    mix_to_stereo(&f, &m, s24, 1, out);
    CHECK(NEAR(out[0], 0.5, 1e-6) && NEAR(out[1], -0.5, 1e-6), "s24: %f %f", out[0], out[1]);

    f = (struct mix_format){ MIX_SAMPLE_S32, 1, 4, 48000, 0 };
    mix_matrix_init(&m, 1, 0, NULL);
    mix_to_stereo(&f, &m, s32, 2, out);
    CHECK(NEAR(out[0], 0.5, 1e-6) && NEAR(out[2], -0.5, 1e-6), "s32: %f %f", out[0], out[2]);

    f = (struct mix_format){ MIX_SAMPLE_F32, 1, 4, 48000, 0 };
    mix_to_stereo(&f, &m, f32m, 2, out);
    CHECK(NEAR(out[0], 0.25, 1e-6) && NEAR(out[3], -1.0, 1e-6), "f32 mono: %f %f", out[0], out[3]);

    f = (struct mix_format){ MIX_SAMPLE_F64, 1, 8, 48000, 0 };
    mix_to_stereo(&f, &m, f64, 2, out);
    CHECK(NEAR(out[0], 0.125, 1e-6) && NEAR(out[3], -0.125, 1e-6), "f64: %f %f", out[0], out[3]);

    f = (struct mix_format){ MIX_SAMPLE_F32, 6, 24, 48000, 0 };
    mix_matrix_init(&m, 6, 0, NULL);
    mix_to_stereo(&f, &m, f51, 1, out);
    /* L = FL + 0.707 FC + 0.707 BL = 1.707; R = 0.707 FC + 0.707 BR = 1.414; LFE dropped */
    CHECK(NEAR(out[0], 1.7071, 1e-3) && NEAR(out[1], 1.4142, 1e-3), "5.1 downmix: %f %f", out[0], out[1]);
    CHECK(mix_clamp(out, 1) == 2 && out[0] == 1.0f && out[1] == 1.0f, "clamp");

    CHECK(mix_sample_from_wave(1, 0, 0, 16, 0) == MIX_SAMPLE_S16, "PCM 16");
    CHECK(mix_sample_from_wave(3, 0, 0, 32, 0) == MIX_SAMPLE_F32, "float 32");
    CHECK(mix_sample_from_wave(0xfffe, 0, 1, 32, 32) == MIX_SAMPLE_F32, "extensible float");
    CHECK(mix_sample_from_wave(0xfffe, 1, 0, 32, 24) == MIX_SAMPLE_S24_32, "extensible 24 in 32");
    CHECK(mix_sample_from_wave(0x55, 0, 0, 16, 0) == MIX_SAMPLE_INVALID, "MP3 tag refused");
    CHECK(mix_sample_from_wave(1, 0, 0, 12, 0) == MIX_SAMPLE_INVALID, "12-bit refused");

    {
        uint8_t sil[4] = { 1, 2, 3, 4 };
        f = (struct mix_format){ MIX_SAMPLE_U8, 2, 2, 8000, 0 };
        mix_silence(&f, sil, 2);
        CHECK(sil[0] == 128 && sil[3] == 128, "u8 silence is 128");
    }
}

/* Pull a 440 Hz sine at in_rate through the resampler the way the driver does (pieces of
 * 'piece' outputs, input taken exactly as mix_resampler_input_for() says), and compare. */
static void test_resample(double in_rate, unsigned int piece)
{
    struct mix_resampler r;
    struct mix_meter m;
    static float in[200000 * 2], out[96000 * 2];
    uint64_t in_pos = 0, out_pos = 0, total_in = 200000;
    unsigned int i;
    double max_err = 0.0;
    char line[256];

    for (i = 0; i < total_in; i++)
        in[2 * i] = in[2 * i + 1] = 0.5f * (float)sin(2 * PI * 440.0 * i / in_rate);
    mix_resampler_init(&r, in_rate, 48000);
    while (out_pos < 96000)
    {
        unsigned int n = piece, used;
        uint64_t need;
        if (out_pos + n > 96000) n = 96000 - out_pos;
        need = mix_resampler_input_for(&r, n);
        CHECK(mix_resampler_output_for(&r, need) >= n, "output_for(input_for(n)) >= n");
        CHECK(need == 0 || mix_resampler_output_for(&r, need - 1) < n, "input_for is minimal");
        used = mix_resampler_run(&r, in + 2 * in_pos, need, out + 2 * out_pos, n);
        CHECK(used == need, "used %u need %llu", used, (unsigned long long)need);
        in_pos += used;
        out_pos += n;
    }
    /* output frame k corresponds to input time k*step - 3 (three frames of history delay) */
    for (i = 100; i < 96000; i++)
    {
        double t = (double)i * in_rate / 48000.0 - 3.0;
        double ideal = 0.5 * sin(2 * PI * 440.0 * t / in_rate);
        double e = fabs(out[2 * i] - ideal);
        if (e > max_err) max_err = e;
    }
    mix_meter_reset(&m);
    mix_meter_add(&m, out, 96000);
    mix_meter_format(&m, 48000, line, sizeof(line));
    printf("  resample %6.0f -> 48000 (pieces of %u): %llu inputs used, max error %.1e; %s\n",
           in_rate, piece, (unsigned long long)in_pos, max_err, line);
    CHECK(llabs((long long)in_pos - (long long)(96000 * in_rate / 48000)) <= 2,
          "inputs used %llu, expected %.0f", (unsigned long long)in_pos, 96000 * in_rate / 48000);
    CHECK(max_err < 2e-3, "max error %g", max_err);
    CHECK(NEAR(mix_meter_freq(&m, 48000), 440.0, 0.5), "freq %.2f", mix_meter_freq(&m, 48000));
}

int main(void)
{
    printf("mixer tests\n");
    test_meter();
    test_convert();
    test_resample(44100, 256);
    test_resample(44100, 471);
    test_resample(22050, 512);
    test_resample(8000, 333);
    test_resample(96000, 256);
    test_resample(48000.5, 512);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
