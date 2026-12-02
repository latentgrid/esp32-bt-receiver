// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Send decoded PCM to a stereo output. The input and output lengths count 16-bit samples.
static inline void send_pcm(const int16_t *samples, size_t count, bool mono,
                            void (*output)(const int16_t *, size_t)) {
    if (!mono) {
        output(samples, count);
        return;
    }
    while (count) {
        int16_t stereo[256];
        size_t frames = count < 128 ? count : 128;
        for (size_t i = 0; i < frames; i++) {
            stereo[2 * i] = stereo[2 * i + 1] = samples[i];
        }
        output(stereo, 2 * frames);
        samples += frames;
        count -= frames;
    }
}

// The volume on the way to a 32-bit DAC: 16-bit samples times a gain of 0..32768 (full), as left-justified 32-bit
// words. At full gain a sample arrives as it came, and turned down it keeps the bits 16 would have rounded away.
static inline void scale_pcm(const int16_t *in, int32_t *out, size_t count, int32_t gain) {
    for (size_t i = 0; i < count; i++) out[i] = in[i] * gain * 2;
}

// The same with the treble raised, for a DAC board whose output filter starts too low (first order, as a wrong
// capacitor after the output resistor makes it): the inverse of that filter, a first-order filter per channel,
// within 0.5 dB up to 18 kHz. The output is quieter than scale_pcm's by TREBLE_ROOM, the room left for the raised
// treble; what still goes over full scale is cut off there. `count` is in samples of interleaved stereo.
typedef struct {
    float zero;           // set by treble_at
    float in[2], out[2];  // each channel's last sample in and out
} treble_t;

#define TREBLE_POLE -0.15f  // (bends the filter's top end to the analog curve)
// 6 dB. For a fault at 4.4 kHz the loudest possible signal would need 13.4 dB, music needs far less: a track with
// strong highs, taken as mastered to full scale, peaked 6.5 dB over it after the correction, 2 samples in 90 s over 6 dB.
#define TREBLE_ROOM 2.0f

// for a fault whose corner (-3 dB) is at `hz`, at this sample rate; the filter starts afresh
static inline void treble_at(treble_t *t, float hz, unsigned rate) {
    *t = (treble_t){.zero = expf(-6.2831853f * hz / rate)};
}

static inline void treble_pcm(const int16_t *in, int32_t *out, size_t count, int32_t gain, treble_t *t) {
    const float zero = t->zero, lift = (1 - TREBLE_POLE) / (1 - zero);  // (unity at 0 Hz)
    const float level = gain * 2 / TREBLE_ROOM, full = 2147483520.f;  // (the largest float an int32_t holds)
    for (size_t i = 0; i < count; i++) {
        float x = in[i], y = lift * (x - zero * t->in[i & 1]) + TREBLE_POLE * t->out[i & 1];
        t->in[i & 1] = x;
        t->out[i & 1] = y;
        out[i] = (int32_t)fmaxf(-full, fminf(full, y * level));
    }
}

// The bit rate a sender's SBC settings come to, in kbit/s: `joint` for joint stereo; in dual channel (two channels,
// not joint, see the caller) each channel has the bitpool to itself. (A2DP specification, 12.9)
static inline unsigned sbc_kbps(unsigned rate, unsigned channels, bool joint, unsigned blocks, unsigned subbands,
                                unsigned bitpool, bool dual) {
    unsigned bits = dual || channels == 1 ? blocks * channels * bitpool : (joint ? subbands : 0) + blocks * bitpool;
    unsigned frame = 4 + 4 * subbands * channels / 8 + (bits + 7) / 8;
    return (8 * frame * rate / (subbands * blocks) + 500) / 1000;
}
