// SPDX-License-Identifier: GPL-3.0-or-later
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../firmware/main/pcm.h"

static int16_t played[6];
static size_t used;

static void output(const int16_t *samples, size_t count) {
    assert(count <= sizeof played / sizeof *played - used);
    memcpy(played + used, samples, count * sizeof *samples);
    used += count;
}

// how loud a tone comes out of the treble correction for a 4.4 kHz fault at this sample rate (left channel), in dB
static double corrected(double hz, unsigned rate) {
    enum { N = 4800 };
    static int16_t in[2 * N];
    static int32_t out[2 * N];
    treble_t state = {0};
    treble_at(&state, 4400, rate);
    for (int i = 0; i < N; i++) {
        in[2 * i] = (int16_t)lround(8000 * sin(2 * 3.14159265358979 * hz * i / rate));
        in[2 * i + 1] = 0;
    }
    treble_pcm(in, out, 2 * N, 32768, &state);
    double sum = 0;
    for (int i = N / 2; i < N; i++) {
        sum += (double)out[2 * i] * out[2 * i];
        assert(out[2 * i + 1] == 0);  // the silent right channel hears nothing of the left
    }
    return 10 * log10(sum);
}

int main(void) {
    const int16_t mono[] = {-1200, 0, 17000};
    const int16_t both_channels[] = {-1200, -1200, 0, 0, 17000, 17000};
    send_pcm(mono, 3, true, output);
    assert(used == 6 && memcmp(played, both_channels, sizeof played) == 0);

    const int16_t stereo[] = {300, -200, -120, 400};
    used = 0;
    send_pcm(stereo, 4, false, output);
    assert(used == 4 && memcmp(played, stereo, sizeof stereo) == 0);

    // The volume, applied on the way to a 32-bit DAC: at full volume the samples arrive as they came, and turned
    // down they keep what 16 bits would have rounded away.
    const int16_t in[] = {3, -3, 32767, -32768, 1000};
    int32_t out[5];
    scale_pcm(in, out, 5, 32768);
    for (int i = 0; i < 5; i++) assert(out[i] == in[i] * 65536);
    scale_pcm(in, out, 5, 16384);  // half: 3 becomes one and a half
    assert(out[0] == 98304 && out[1] == -98304 && out[2] == 32767 * 32768 && out[3] == INT32_MIN / 2 && out[4] == 500 * 65536);
    scale_pcm(in, out, 5, 0);
    for (int i = 0; i < 5; i++) assert(out[i] == 0);

    // The treble correction undoes a DAC board's output filter that starts too low (first order, here at 4.4 kHz):
    // it raises a tone by what that filter takes, 10 log(1 + (f / 4400)^2) dB, at each sample rate a phone sends.
    for (unsigned rate = 44100; rate <= 48000; rate += 3900) {
        double bass = corrected(100, rate);
        assert(fabs(corrected(1000, rate) - bass - 0.22) < 0.6);
        assert(fabs(corrected(4400, rate) - bass - 3.01) < 0.6);
        assert(fabs(corrected(10000, rate) - bass - 7.90) < 0.6);
        assert(fabs(corrected(15000, rate) - bass - 11.01) < 0.6);
    }
    // What is too loud for the DAC after the correction is cut off at full scale: the loudest jump a recording can
    // hold comes out as a jump, not wrapped around.
    int16_t jump[64];
    int32_t jumped[64];
    for (int i = 0; i < 64; i++) jump[i] = i < 62 ? -32768 : 32767;
    treble_t state = {0};
    treble_at(&state, 4400, 44100);
    treble_pcm(jump, jumped, 64, 32768, &state);
    assert(jumped[60] < 0 && jumped[61] < 0 && jumped[62] > 2147483000 && jumped[63] > 0);  // (cut off at the top)
    for (int i = 0; i < 64; i++) jump[i] = i < 62 ? 32767 : -32768;  // and the other way, at the bottom
    treble_at(&state, 4400, 44100);
    treble_pcm(jump, jumped, 64, 32768, &state);
    assert(jumped[61] > 0 && jumped[62] < -2147483000 && jumped[63] < 0);
    // The volume still applies: half is half.
    int32_t full[2], half[2];
    const int16_t one[] = {12000, -12000};
    treble_t a = {0}, b = {0};
    treble_at(&a, 4400, 44100);
    treble_at(&b, 4400, 44100);
    treble_pcm(one, full, 2, 32768, &a);
    treble_pcm(one, half, 2, 16384, &b);
    assert(full[0] > 0 && abs(full[0] - 2 * half[0]) <= 2 && abs(full[1] - 2 * half[1]) <= 2);

    // Switched on again later, or at a new sample rate, it starts afresh: silence in is silence out, whatever it
    // played last.
    const int16_t loud[] = {32767, -32768}, quiet[] = {0, 0};
    int32_t after[2];
    treble_pcm(loud, after, 2, 32768, &a);
    treble_at(&a, 4400, 48000);
    treble_pcm(quiet, after, 2, 32768, &a);
    assert(after[0] == 0 && after[1] == 0);

    // What a sender's SBC settings amount to, in kbit/s (the A2DP specification's own figures, and SBC-XQ's 452).
    assert(sbc_kbps(44100, 2, true, 16, 8, 53, false) == 328);   // joint stereo, the usual best
    assert(sbc_kbps(48000, 2, true, 16, 8, 51, false) == 345);
    assert(sbc_kbps(44100, 1, false, 16, 8, 31, false) == 193);  // mono
    assert(sbc_kbps(44100, 2, false, 16, 8, 38, true) == 452);  // dual channel: each channel has the bitpool to itself
}
