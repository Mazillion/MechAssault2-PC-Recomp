#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "samplerate.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int convert_tone(int converter, const float *in, int in_frames,
                        float *out, int out_cap, int *out_frames)
{
    int error = 0;
    SRC_STATE *st = src_new(converter, 1, &error);
    SRC_DATA data;

    if (!st) {
        fprintf(stderr, "src_new(%d) failed: %s\n", converter, src_strerror(error));
        return 0;
    }
    data.data_in = in;
    data.data_out = out;
    data.input_frames = in_frames;
    data.output_frames = out_cap;
    data.input_frames_used = 0;
    data.output_frames_gen = 0;
    data.end_of_input = 1;
    data.src_ratio = 48000.0 / 22050.0;
    error = src_process(st, &data);
    src_delete(st);
    if (error) {
        fprintf(stderr, "src_process(%d) failed: %s\n", converter, src_strerror(error));
        return 0;
    }
    *out_frames = (int)data.output_frames_gen;
    return 1;
}

static double tone_rms(const float *x, int frames, int skip, double fs, double freq)
{
    double re = 0.0, im = 0.0;
    int i, n = 0;
    for (i = skip; i < frames - skip; i++) {
        double t = (double)i / fs;
        re += (double)x[i] * cos(2.0 * M_PI * freq * t);
        im += (double)x[i] * sin(2.0 * M_PI * freq * t);
        n++;
    }
    if (n <= 0) return 0.0;
    return (sqrt(re * re + im * im) * 2.0 / (double)n) / sqrt(2.0);
}

int main(void)
{
    const int in_rate = 22050;
    const int out_rate = 48000;
    const int in_frames = in_rate / 2;
    const int out_cap = (int)((double)in_frames * (double)out_rate / (double)in_rate) + 256;
    const float amp = 0.5f;
    float *in, *fast, *medium;
    int fast_n = 0, medium_n = 0, i, error = 0;
    SRC_STATE *probe;
    double unity, rms_fast, rms_medium, db_vs_fast, db_vs_unity;

    probe = src_new(SRC_SINC_MEDIUM_QUALITY, 1, &error);
    if (!probe) {
        fprintf(stderr, "FAIL: src_new(SRC_SINC_MEDIUM_QUALITY) : %s\n", src_strerror(error));
        return 1;
    }
    src_delete(probe);

    in = (float *)malloc((size_t)in_frames * sizeof(float));
    fast = (float *)malloc((size_t)out_cap * sizeof(float));
    medium = (float *)malloc((size_t)out_cap * sizeof(float));
    if (!in || !fast || !medium) {
        fprintf(stderr, "FAIL: allocation\n");
        return 1;
    }
    for (i = 0; i < in_frames; i++)
        in[i] = amp * (float)sin(2.0 * M_PI * 10000.0 * (double)i / (double)in_rate);

    if (!convert_tone(SRC_SINC_FASTEST, in, in_frames, fast, out_cap, &fast_n) ||
        !convert_tone(SRC_SINC_MEDIUM_QUALITY, in, in_frames, medium, out_cap, &medium_n))
        return 1;

    unity = (double)amp / sqrt(2.0);
    rms_fast = tone_rms(fast, fast_n, 256, (double)out_rate, 10000.0);
    rms_medium = tone_rms(medium, medium_n, 256, (double)out_rate, 10000.0);
    db_vs_fast = 20.0 * log10(rms_medium / fmax(rms_fast, 1e-20));
    db_vs_unity = 20.0 * log10(rms_medium / unity);

    free(in);
    free(fast);
    free(medium);

    if (db_vs_fast < 10.0) {
        fprintf(stderr, "FAIL: medium 10 kHz is only %.2f dB above fastest\n", db_vs_fast);
        return 1;
    }
    if (db_vs_unity < -3.5) {
        fprintf(stderr, "FAIL: medium 10 kHz is %.2f dB vs unity\n", db_vs_unity);
        return 1;
    }
    printf("apu_src_quality_test: pass (medium %.2f dB vs fastest, %.2f dB vs unity)\n",
           db_vs_fast, db_vs_unity);
    return 0;
}
