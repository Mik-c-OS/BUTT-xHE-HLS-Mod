// portaudio functions for butt
//
// Copyright 2007-2018 by Daniel Noethen.
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2, or (at your option)
// any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <math.h>

#include <string.h>
#include <time.h>
#include <pthread.h>
#include <samplerate.h>

#ifdef WIN32
#include <windows.h>
#define COBJMACROS
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#endif

#if !defined(__APPLE__) && !defined(WIN32)
#include <pa_jack.h>
#endif

#include "gettext.h"
#include "config.h"

#include "butt.h"
#include "cfg.h"
#include "port_audio.h"
#include "parseconfig.h"
#include "lame_encode.h"
#include "aac_encode.h"
#include "shoutcast.h"
#include "icecast.h"
#include "webrtc.h"
#include "strfuncs.h"
#include "wav_header.h"
#include "wav_mux.h"
#include "fmp4_mux.h"
#include "webm_mux.h"
#include "ringbuffer.h"
#include "vu_meter.h"
#include "flgui.h"
#include "fl_funcs.h"
#include "Fl_LED.h"
#include "dsp.hpp"
#include "util.h"
#include "atom.h"

#define TEST_RESAMPLING 0

/* Thread-exit completions.  stop_* waits for the worker before destroying the
   condition variable and before the UI unlocks, so a late worker can never
   race with encoder reinitialisation or config changes. */
ATOM_NEW_INT(g_stream_thread_exited, 1);
ATOM_NEW_INT(g_rec_thread_exited, 1);

int pa_frames;

/* Per-direction output resampler: the audio device runs at
   cfg.audio.samplerate, streaming and recording encoders consume their own
   effective (resampled) rate.  Opus always needs 48 kHz.  Any invalid stored
   rate falls back to 48 kHz instead of crashing the audio path. */
static int snd_effective_for(int is_rec)
{
    int active = is_rec ? cfg.audio.resampler_active_rec : cfg.audio.resampler_active;
    int freq = is_rec ? cfg.audio.resampler_freq_rec : cfg.audio.resampler_freq;
    int device_sr = cfg.audio.samplerate;

    if (active) {
        if (freq > 0 && freq <= 384000) {
            return freq;
        }
        return 48000;
    }
    if (device_sr <= 0 || device_sr > 384000) {
        return 48000;
    }
    return device_sr;
}

int snd_effective_samplerate(void)
{
    return snd_effective_for(0);
}

int snd_get_stream_samplerate(void)
{
    if (!strcmp(cfg.audio.codec, "opus")) {
        return 48000;
    }
    return snd_effective_for(0);
}

int snd_get_rec_samplerate(void)
{
    if (!strcmp(cfg.rec.codec, "opus")) {
        return 48000;
    }
    return snd_effective_for(1);
}

char *encode_buf;
float *pa_pcm_buf;
float *pa_pcm_buf2;
float *pa_mixer_buf;
float *pa_mixer_buf2;
float *stream_buf;
float *record_buf;
int framepacket_size;
int framepacket_size2;
int samplerate_dev2;

bool pa_new_frames;
bool reconnect;
bool silence_detected;
bool signal_detected;
bool reset_streaming_compressor = false;
bool reset_recording_compressor = false;

int num_of_input_channels;
int num_of_input_channels2;

int vu_level_type = 0; // 0 = Streaming, 1 = Recording

bool next_file;
FILE *next_fd;

ringbuf_t rec_rb;
ringbuf_t stream_rb;
ringbuf_t pa_pcm_rb;
ringbuf_t pa_pcm2_rb;

SRC_STATE *srconv_state_opus_stream = NULL;
SRC_STATE *srconv_state_opus_record = NULL;
SRC_STATE *srconv_state_dev2 = NULL;
SRC_DATA srconv_opus_stream;
SRC_DATA srconv_opus_record;
SRC_DATA srconv_dev2;

ATOM_NEW_COND(stream_cond);
ATOM_NEW_COND(rec_cond);

ATOM_NEW_INT(close_mixer_thread, 0);

pthread_t rec_thread_detached;
pthread_t stream_thread_detached;
pthread_t mixer_thread_joinable;

PaStream *stream;
PaStream *stream2;

DSPEffects *streaming_dsp = NULL;
DSPEffects *recording_dsp = NULL;

// Built-in synthetic stereo input device. It is always the first entry of
// the device list (device 1 / index 0) and only produces audio while it is
// the selected input device, so normal operation is not affected.
//
// Pattern selection via BUTT_TEST_PATTERN:
//   "dup" (default) - duplicate-detection test signal (accepted anchor #4
//       with the #5 AM cleanup): 12.6 s logarithmic sweep 80 Hz -> 24 kHz
//       per 14 s cycle (frayed), 9 transposed copies of the 10-note anchor
//       wave (5.625 s from 10.5 s every 14 s, 35 ms tones / 27.5 ms gaps),
//       brown-noise carpet and 10 s channel gate; on odd 10 s cycles the
//       signals pass through the gate, on even cycles everything is gated
//       to exact digital silence.
//   "sine" - legacy constant tones on left/right (BUTT_TEST_TONE_L /
//       BUTT_TEST_TONE_R, default 440 / 660 Hz).
// Amplitude via BUTT_TEST_AMP (default 0.25).
#define TEST_INPUT_DEV_ID (-1000)
#define AMBIENT_INPUT_DEV_ID (-1001)
#define SPECTRUM_INPUT_DEV_ID (-1002)
static int test_input_active = 0;
/* Which virtual generator feeds the test input thread. */
enum { TEST_GEN_TONE = 0, TEST_GEN_AMBIENT = 1, TEST_GEN_SPECTRUM = 2 };
static int test_gen_mode = TEST_GEN_TONE;
static int test_input_started = 0;
static volatile int test_input_stop = 0;
static pthread_t test_input_thread_handle;

// WASAPI loopback capture: every active render endpoint is offered as an
// input device as well. The endpoint ids are cached here while the device
// list is built; the capture thread re-opens the endpoint by id.
#define LOOPBACK_DEV_ID_BASE (-2000)
#define MAX_LOOPBACK_DEVS 16
static wchar_t *loopback_endpoint_ids[MAX_LOOPBACK_DEVS];
static char *loopback_endpoint_names[MAX_LOOPBACK_DEVS];
static int loopback_endpoint_count = 0;
static int loopback_input_active = 0;
static int loopback_started = 0;
static volatile int loopback_stop = 0;
static volatile int loopback_open_result = 1;
static pthread_t loopback_thread_handle;

static long long test_input_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + (long long)ts.tv_nsec;
}

static uint32_t test_input_rng_next(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static float test_input_rng_f(uint32_t *s)
{
    return ((float)(test_input_rng_next(s) & 0xffffu) / 32767.5f) - 1.0f;
}

static double test_input_clamp01(double v)
{
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

/* ---- Virtual ambient generator: Ambiente 9.0 (2026-12-29). C port of the
 * ---- reference synthesis behind Testsignal-Ambiente9.0-84s.wav. One cycle
 * ---- = 42 s = 10 blocks x 4 s. The left channel is synthesized once into
 * ---- a cycle buffer (built lazily per sample rate, ~8 MB at 48 kHz); the
 * ---- right channel is the time-mirrored cycle (R[i] = L[cycle-1-i]),
 * ---- exactly like the WAV file. The asymmetric junction silence
 * ---- (cycle-end 4/3 s digital silence > cycle-start 2/3 s) makes the
 * ---- silence travel through the stereo image at every cycle boundary:
 * ---- 2/3 s L-mute only -> 4/3 s both mute -> 2/3 s R-mute only -> both
 * ---- fade back in. Block 0 (tone 1): 2/3 s digital silence, 2/3 s carpet
 * ---- fade-in (tone off), 2 s cosine tone fade-in, rest full. Blocks 1-8:
 * ---- normal. Block 9 (last tone): 2 s cosine tone fade-out, 2/3 s carpet
 * ---- fade-out, 4/3 s digital silence. Layers: 8-voice chord pad (10
 * ---- chords), 20-note melody, rank ladder + window groups per block
 * ---- boundary (3900..23800 Hz chain), 3-band warble ramp (1 kHz -> 15.3
 * ---- kHz per cycle, pendel 66.667 Hz +-600 Hz, -42 -> -52 dB), pink-noise
 * ---- carpet. Normalized to 0.95. The carpet RNG is an internal xorshift
 * ---- (statistically equivalent to the reference noise bed; all tonal
 * ---- layers are exact). */
#define AMB90_CYCLE_SECS 42
static float *amb90_buf = NULL;
static uint64_t amb90_cycle_len = 0;
static int amb90_buf_sr = 0;
static int amb90_build_failed = 0;
static uint64_t amb90_pos = 0;

static void amb90_build(int sample_rate)
{
    const double sr = (double)sample_rate;
    const double two_pi = 2.0 * 3.141592653589793;
    const double pi = 3.141592653589793;
    const uint64_t cycle_len = (uint64_t)sample_rate * AMB90_CYCLE_SECS;
    float *buf = (float *)malloc((size_t)cycle_len * sizeof(float));
    static const double chords[10][8] = {
        {110.00, 220.00, 261.63, 329.63, 440.00, 523.25, 659.26, 880.00},
        { 87.31, 174.61, 220.00, 261.63, 349.23, 440.00, 523.25, 698.46},
        {130.81, 196.00, 261.63, 293.66, 329.63, 392.00, 523.25, 587.33},
        { 98.00, 146.83, 196.00, 220.00, 246.94, 392.00, 493.88, 783.99},
        {146.83, 220.00, 261.63, 349.23, 440.00, 523.25, 587.33, 698.46},
        {164.81, 196.00, 246.94, 293.66, 329.63, 392.00, 493.88, 659.26},
        { 87.31, 174.61, 220.00, 261.63, 349.23, 440.00, 523.25, 698.46},
        {130.81, 196.00, 261.63, 293.66, 329.63, 392.00, 523.25, 587.33},
        { 98.00, 146.83, 196.00, 220.00, 246.94, 392.00, 493.88, 783.99},
        {164.81, 196.00, 246.94, 293.66, 329.63, 392.00, 493.88, 659.26},
    };
    static const double melody_up[12] = {
        220.00, 246.94, 261.63, 293.66, 329.63, 349.23,
        392.00, 440.00, 493.88, 523.25, 587.33, 659.26
    };
    double melody[20];
    for (int k = 0; k < 12; k++) melody[k] = melody_up[k];
    for (int k = 0; k < 8; k++) melody[12 + k] = melody_up[11 - k];
    double bounds[10];
    bounds[0] = 3900.0;
    bounds[1] = 2.0 * bounds[0];
    for (int k = 2; k < 10; k++) bounds[k] = bounds[k - 1] + 2000.0;
    static const double ranks[13] = {1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0, 12.0, 16.0, 24.0, 32.0, 48.0, 64.0};
    const double ev_atk = 0.5, ev_rel = 0.5;
    const double step_falloff = 0.85, voice_falloff = 0.85;
    const double st_offsets[3] = {0.0, 4000.0, 8000.0};
    const double st_f0 = 1000.0, st_f1 = 15300.0;
    const double st_dev = 600.0, st_rate = 200.0 / 3.0;
    const double st_db0 = -42.0, st_db1 = -52.0;
    double st_phi[3] = {0.0, 0.0, 0.0};
    const double st_k = (st_f1 - st_f0) / (double)AMB90_CYCLE_SECS;
    const double nyq_guard = sr / 2.0 - 100.0;
    const uint64_t block = (uint64_t)sample_rate * 4;
    const uint64_t start_silence = (uint64_t)(sr * 2.0 / 3.0 + 0.5);
    const uint64_t carpet_fade_len = (uint64_t)(sr * 2.0 / 3.0 + 0.5);
    const uint64_t tone_fade_len = (uint64_t)(sr * 2.0 + 0.5);
    const uint64_t fade = (uint64_t)sample_rate * 8 / 10;
    const uint64_t m_step = (uint64_t)sample_rate * 2;
    const uint64_t m_fade = (uint64_t)sample_rate * 2 / 10;
    const uint64_t fade_end = (uint64_t)(sr * 2.0 + 0.5);
    const uint64_t silence_start_last = (uint64_t)(sr * 8.0 / 3.0 + 0.5);
    uint32_t rng = 20261229u;
    double b0 = 0.0, b1 = 0.0, b2 = 0.0, b3 = 0.0, b4 = 0.0, b5 = 0.0, b6 = 0.0;
    double peak = 1e-12;

    if (buf == NULL) {
        return;
    }
    for (uint64_t pos = 0; pos < cycle_len; pos++) {
        double t = (double)pos / sr;
        int c;
        uint64_t off;
        int digital_silence = 0;
        double carpet_level = 1.0, tone_level = 1.0;
        if (pos < block) {
            /* Block 0 (tone 1): 2/3 s digital silence, 2/3 s carpet fade-in
             * (tone off), 2 s cosine tone fade-in, rest full. */
            c = 0;
            off = pos;
            if (off < start_silence) {
                digital_silence = 1;
                off = 0;
            }
            else if (off < start_silence + carpet_fade_len) {
                double frac = (double)(off - start_silence) / (double)carpet_fade_len;
                carpet_level = 0.5 - 0.5 * cos(pi * frac);
                tone_level = 0.0;
                off = off - start_silence;
            }
            else {
                carpet_level = 1.0;
                uint64_t tf = off - (start_silence + carpet_fade_len);
                double frac = (double)tf / (double)tone_fade_len;
                tone_level = frac < 1.0 ? 0.5 - 0.5 * cos(pi * frac) : 1.0;
                off = tf;
            }
        }
        else if (pos < 9 * block) {
            /* Blocks 1-8: normal. */
            c = (int)(pos / block);
            off = pos % block;
        }
        else {
            /* Block 9 (last tone): 2 s tone fade-out, 2/3 s carpet fade-out,
             * 4/3 s digital silence. */
            uint64_t off_l = pos - 9 * block;
            c = 9;
            off = off_l;
            if (off_l < fade_end) {
                carpet_level = 1.0;
                double frac = (double)off_l / (double)fade_end;
                tone_level = frac < 1.0 ? 0.5 + 0.5 * cos(pi * frac) : 0.0;
                off = off_l;
            }
            else if (off_l < silence_start_last) {
                uint64_t c_off = off_l - fade_end;
                double frac = (double)c_off / (double)(silence_start_last - fade_end);
                carpet_level = frac < 1.0 ? 0.5 + 0.5 * cos(pi * frac) : 0.0;
                tone_level = 0.0;
                off = 0;
            }
            else {
                digital_silence = 1;
                off = 0;
            }
        }
        if (digital_silence) {
            /* Global digital zero: every layer off, carpet included. */
            buf[pos] = 0.0f;
            continue;
        }
        double l = 0.0;
        if (tone_level > 0.0) {
            double block_t = (double)off / (double)block;
            double env = 1.0;
            if (off < fade) {
                env = (double)off / (double)fade;
            }
            else if (off > block - fade) {
                env = (double)(block - off) / (double)fade;
            }
            env *= tone_level;
            const double *ch = chords[c];
            double am_pos = (double)off / (double)block;
            for (int k = 0; k < 8; k++) {
                double voice = sin(two_pi * ch[k] * t);
                double pan_l = 1.0 - (double)k / 8.0 * 0.6;
                double v_am = 0.725 + 0.275 * sin(two_pi * (2.0 * am_pos - 0.25 - 0.04 * k));
                l += voice * pan_l * v_am;
            }
            l = 0.5 * env * l / 8.0;
            int m_idx = (int)(pos / m_step);
            if (m_idx >= 20) m_idx = 19;
            double m_pos_s = (double)(pos % m_step) / sr;
            double m_env;
            if (m_pos_s < (double)m_fade / sr) {
                m_env = m_pos_s / ((double)m_fade / sr);
            }
            else if (m_pos_s > 2.0 - (double)m_fade / sr) {
                m_env = (2.0 - m_pos_s) / ((double)m_fade / sr);
            }
            else {
                m_env = 1.0;
            }
            if (m_env < 0.0) m_env = 0.0;
            m_env *= tone_level;
            double m_am = 0.725 + 0.275 * sin(two_pi * (2.0 * (double)(pos % m_step) / (double)m_step - 0.25));
            l += 0.16 * m_env * sin(two_pi * melody[m_idx] * t) * m_am;
            double top = bounds[c];
            double tau = block_t * 4.0;
            double e_env = 0.0;
            if (tau < ev_atk) {
                e_env = 0.5 - 0.5 * cos(pi * tau / ev_atk);
            }
            else if (tau > 4.0 - ev_rel) {
                e_env = 0.5 - 0.5 * cos(pi * (4.0 - tau) / ev_rel);
            }
            else {
                e_env = 1.0;
            }
            e_env *= tone_level;
            if (e_env > 0.0) {
                double ev = 0.0;
                double top_voice = ch[7];
                int rank = 0;
                for (int rk = 0; rk < 13; rk++) {
                    if (top_voice * ranks[rk] >= top) break;
                    double amp = 0.012 * pow(step_falloff, (double)rank);
                    for (int k = 0; k < 8; k++) {
                        double fc = ch[k] * ranks[rk];
                        if (fc > nyq_guard) fc = nyq_guard;
                        ev += sin(two_pi * fc * t) * amp;
                    }
                    rank++;
                }
                double s_amp = 0.012 * pow(step_falloff, (double)rank);
                for (int j = 0; j < 8; j++) {
                    int b_hi = (c + j) % 10;
                    int b_lo = (b_hi + 9) % 10;
                    double hi = bounds[b_hi];
                    double lo = bounds[b_lo];
                    double j_amp = s_amp * pow(voice_falloff, (double)j);
                    for (int k = 0; k < 8; k++) {
                        double frac2 = (double)k / 7.0;
                        double fc = lo * pow(hi / lo, frac2);
                        if (fc > nyq_guard) fc = nyq_guard;
                        ev += sin(two_pi * fc * t) * j_amp;
                    }
                }
                l += e_env * ev * 0.5;
            }
            /* 3-band warble ramp (base +4/+8 kHz copies). */
            {
                double t_cyc = (double)pos / sr;
                double st_center = st_f0 + st_k * t_cyc;
                double st_mod = st_dev * sin(two_pi * st_rate * t);
                double st_db = st_db0 + (st_db1 - st_db0) * (t_cyc / (double)AMB90_CYCLE_SECS);
                double st_amp = pow(10.0, st_db / 20.0);
                double v = 0.0;
                for (int ci = 0; ci < 3; ci++) {
                    double f = st_center + st_offsets[ci] + st_mod;
                    st_phi[ci] += two_pi * f / sr;
                    v += sin(st_phi[ci]);
                }
                v = v / 3.0 * st_amp * 3.0 * tone_level;
                l += v;
            }
        }
        /* Pink-noise carpet (runs except during digital silence). */
        float white = test_input_rng_f(&rng);
        b0 = 0.99886 * b0 + white * 0.0555179;
        b1 = 0.99332 * b1 + white * 0.0750759;
        b2 = 0.96900 * b2 + white * 0.1538520;
        b3 = 0.86650 * b3 + white * 0.3104856;
        b4 = 0.55000 * b4 + white * 0.5329522;
        b5 = -0.7616 * b5 - white * 0.0168980;
        double pink = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362) * 0.11;
        b6 = white * 0.115926;
        l += pink * 0.032 * carpet_level;
        buf[pos] = (float)l;
        double am = fabs(l);
        if (am > peak) peak = am;
    }
    double norm = 0.95 / peak;
    for (uint64_t p = 0; p < cycle_len; p++) {
        buf[p] = (float)((double)buf[p] * norm);
    }
    amb90_buf = buf;
    amb90_cycle_len = cycle_len;
    amb90_buf_sr = sample_rate;
}

static void test_ambient_fill(float *in, int frames, int sample_rate)
{
    if (!amb90_build_failed && (amb90_buf == NULL || amb90_buf_sr != sample_rate)) {
        if (amb90_buf != NULL) {
            free(amb90_buf);
            amb90_buf = NULL;
        }
        amb90_build(sample_rate);
        if (amb90_buf == NULL) {
            amb90_build_failed = 1;
        }
        amb90_pos = 0;
    }
    if (amb90_buf == NULL) {
        for (int i = 0; i < frames; i++) {
            in[2 * i] = 0.0f;
            in[2 * i + 1] = 0.0f;
        }
        return;
    }
    for (int i = 0; i < frames; i++) {
        in[2 * i] = amb90_buf[amb90_pos];
        in[2 * i + 1] = amb90_buf[amb90_cycle_len - 1 - amb90_pos];
        amb90_pos++;
        if (amb90_pos >= amb90_cycle_len) {
            amb90_pos = 0;
        }
    }
}

/* ---- Virtual full-spectrum generator (structure of signal-600s.wav):
 * ---- gentle pink-noise bed (Paul Kellet filter, ~-27 dBFS), phase-continuous
 * ---- logarithmic sweep 40 Hz..16 kHz cycling every 60 s (~-34 dBFS) and the
 * ---- ambient chord pad underneath (~-36 dBFS). Mono noise, clamped at 0.95. */
static void test_spectrum_fill(float *in, int frames, int sample_rate)
{
    static const double chords[4][3] = {
        {220.00, 261.63, 329.63},
        {174.61, 220.00, 261.63},
        {261.63, 329.63, 392.00},
        {196.00, 246.94, 293.66},
    };
    static uint64_t n = 0;
    static double b0 = 0.0, b1 = 0.0, b2 = 0.0, b3 = 0.0, b4 = 0.0, b5 = 0.0, b6 = 0.0;
    static double sweep_phase = 0.0;
    static uint32_t rng = 20261229u;
    const double sr = (double)sample_rate;
    const uint64_t block = (uint64_t)sample_rate * 15;
    const uint64_t fade = (uint64_t)sample_rate;
    const uint64_t cycle = (uint64_t)sample_rate * 60;
    const double two_pi = 2.0 * 3.141592653589793;
    for (int i = 0; i < frames; i++, n++) {
        uint64_t pos = n % cycle;
        int c = (int)(pos / block);
        uint64_t off = pos % block;
        double env = 1.0;
        if (off < fade) {
            env = (double)off / (double)fade;
        }
        else if (off > block - fade) {
            env = (double)(block - off) / (double)fade;
        }
        float white = test_input_rng_f(&rng);
        b0 = 0.99886 * b0 + white * 0.0555179;
        b1 = 0.99332 * b1 + white * 0.0750759;
        b2 = 0.96900 * b2 + white * 0.1538520;
        b3 = 0.86650 * b3 + white * 0.3104856;
        b4 = 0.55000 * b4 + white * 0.5329522;
        b5 = -0.7616 * b5 - white * 0.0168980;
        double pink = (b0 + b1 + b2 + b3 + b4 + b5 + b6 + white * 0.5362) * 0.11;
        b6 = white * 0.115926;
        double f = 40.0 * pow(16000.0 / 40.0, (double)pos / (double)cycle);
        sweep_phase += two_pi * f / sr;
        double sweep = 0.02 * sin(sweep_phase);
        double t = (double)n / sr;
        double pad_l = (sin(two_pi * chords[c][0] * t) + sin(two_pi * (chords[c][0] + 0.7) * t)) * 0.5
                     + (sin(two_pi * chords[c][2] * t) + sin(two_pi * (chords[c][2] + 0.7) * t)) * 0.35;
        double pad_r = (sin(two_pi * chords[c][1] * t) + sin(two_pi * (chords[c][1] + 0.7) * t)) * 0.5
                     + (sin(two_pi * chords[c][2] * t + 0.3) + sin(two_pi * (chords[c][2] + 0.7) * t + 0.3)) * 0.35;
        double l = 0.045 * pink * env + 0.015 * pad_l * env + sweep;
        double r = 0.045 * pink * env + 0.015 * pad_r * env + sweep;
        if (l > 0.95) l = 0.95; else if (l < -0.95) l = -0.95;
        if (r > 0.95) r = 0.95; else if (r < -0.95) r = -0.95;
        in[2 * i] = (float)l;
        in[2 * i + 1] = (float)r;
    }
}

static void *test_input_thread(void *arg)
{
    int dev_channels = 2;
    int frames = pa_frames;
    float *in = (float *)malloc((size_t)frames * dev_channels * sizeof(float));
    float tone_l = 440.0f, tone_r = 660.0f, amp = 0.25f;
    float phase_l = 0.0f, phase_r = 0.0f;
    const char *v;
    double step_l = 0.0, step_r = 0.0;
    long long next_ns, now_ns, period_ns;
    int sample_rate = cfg.audio.samplerate > 0 ? cfg.audio.samplerate : 48000;
    const char *pattern_env;
    int use_dup_pattern;

    if (in == NULL) {
        return NULL;
    }
    if ((v = getenv("BUTT_TEST_TONE_L")) != NULL && atof(v) > 0) {
        tone_l = (float)atof(v);
    }
    if ((v = getenv("BUTT_TEST_TONE_R")) != NULL && atof(v) > 0) {
        tone_r = (float)atof(v);
    }
    if ((v = getenv("BUTT_TEST_AMP")) != NULL && atof(v) > 0) {
        amp = (float)atof(v);
    }
    pattern_env = getenv("BUTT_TEST_PATTERN");
    use_dup_pattern = (pattern_env == NULL || strcmp(pattern_env, "sine") != 0);
    step_l = 2.0 * 3.141592653589793 * tone_l / (double)sample_rate;
    step_r = 2.0 * 3.141592653589793 * tone_r / (double)sample_rate;
    period_ns = (long long)(((double)frames * 1e9) / (double)sample_rate + 0.5);

    // Duplicate-detection test signal (accepted anchors #4 + #5):
    // 14 s cycle: 0..12.6 s logarithmic sweep 80 Hz -> 24 kHz at 0.6531
    // octave/s (25 ms fades), slightly frayed by FM/AM flutter; 12.6..14 s
    // without sweep. The burst block starts at 10.5 s every 14 s and lasts
    // 5.625 s: 9 transposed copies of the 10-note anchor wave (35 ms tones,
    // 27.5 ms gaps, 5 ms fades, 625 ms per wave; base frequencies 80 Hz ...
    // 8 kHz, highest notes up to ~24 kHz); it may cross into the next sweep
    // cycle.
    // 10 s noise/gate cycle: 7 s stereo, 1 s first channel off, 1 s both
    // off, 1 s first channel on (3 ms fades). Brown-noise carpet follows
    // this gate; the first channel that turns off is random per cycle
    // (cycle 0 = L first). On odd 10 s cycles sweep and tone waves pass
    // through the gate (only brown noise is gated); on even cycles
    // everything is gated, giving exact digital silence.
    const double dup_cycle_len = 14.0;
    const double dup_sweep_len = 0.90 * dup_cycle_len; /* 12.6 s = 90 % of cycle */
    const double dup_f0 = 80.0;
    const double dup_f_end = 24000.0;
    const double dup_oct_per_s = log(dup_f_end / dup_f0) / log(2.0) / dup_sweep_len;
    const double dup_fade = 0.025;
    const double dup_burst_start = 10.5;
    const double dup_wave_len = 0.625;
    const double dup_burst_len = 9.0 * dup_wave_len; /* 5.625 s */
    const double dup_tone_period = 0.0625;
    const double dup_tone_len = 0.035;
    const double dup_tone_fade = 0.005;
    const double dup_noise_cycle = 10.0;
    const double dup_stereo_len = 7.0;
    const double dup_gate1 = 8.0;
    const double dup_gate2 = 9.0;
    const double dup_gate_fade = 0.003;
    const float dup_fm_depth = 0.012f;
    const float dup_am_depth = 0.14f;
    static const double dup_anchor_notes[10] = {
        523.2511, 659.2551, 783.9909, 1046.5023, 1318.5102,
        1567.9817, 1318.5102, 1046.5023, 783.9909, 659.2551
    };
    static const double dup_wave_base[9] = {
        80.0, 142.262, 252.982, 449.850, 800.0, 1422.62, 2529.82, 4498.50, 8000.0
    };
    double dup_tfreq[90];
    double dup_tstart[90];
    for (int w = 0; w < 9; w++) {
        double factor = dup_wave_base[w] / dup_anchor_notes[0];
        for (int j = 0; j < 10; j++) {
            int idx = w * 10 + j;
            dup_tfreq[idx] = dup_anchor_notes[j] * factor;
            dup_tstart[idx] = w * dup_wave_len + j * dup_tone_period;
        }
    }

    const double sr = (double)sample_rate;
    const uint64_t dup_cycle_frames = (uint64_t)(dup_cycle_len * sr + 0.5);
    const uint64_t dup_ncyc_frames = (uint64_t)(dup_noise_cycle * sr + 0.5);
    uint64_t sample_pos = 0;
    uint64_t last_ncyc = ~0ull;
    int first_off = 0;
    double sweep_ph = 0.0;
    uint32_t rng_l = 0x9e3779b9u, rng_r = 0x243f6a88u, rng_j = 0x7f4a7c15u;
    uint32_t rng_gate = 0xdeadbeefu;
    float brown_l = 0.0f, brown_r = 0.0f;
    float jl = 0.0f, ja = 0.0f, ja1 = 0.0f;

    next_ns = test_input_now_ns();

    while (!test_input_stop) {
        if (test_gen_mode == TEST_GEN_AMBIENT) {
            test_ambient_fill(in, frames, sample_rate);
        }
        else if (test_gen_mode == TEST_GEN_SPECTRUM) {
            test_spectrum_fill(in, frames, sample_rate);
        }
        else if (use_dup_pattern) {
            for (int i = 0; i < frames; i++) {
                uint64_t n = sample_pos;
                if ((n % dup_cycle_frames) == 0) {
                    sweep_ph = 0.0;
                }
                uint64_t ncyc = n / dup_ncyc_frames;
                int signal_passthrough = (int)(ncyc & 1u);
                if (ncyc != last_ncyc) {
                    last_ncyc = ncyc;
                    if (ncyc == 0) {
                        first_off = 0;
                    }
                    else {
                        first_off = (int)(test_input_rng_next(&rng_gate) & 1u);
                    }
                }
                double t = (double)(n % dup_cycle_frames) / sr;
                double sweep = 0.0, burst_sig = 0.0;
                float wj = test_input_rng_f(&rng_j);
                jl = jl * 0.997f + wj * 0.047f;
                /* AM flutter: two cascaded 0.998 one-poles (~10 Hz, same RMS
                 * ~4.9 %); removes broadband AM sidebands from the frayed
                 * sweep so the signal-only gate phase stays near digital
                 * silence. */
                ja1 = ja1 * 0.998f + wj * 0.0383f;
                ja = ja * 0.998f + ja1 * 0.0632f;
                if (t < dup_sweep_len) {
                    double env = 1.0;
                    if (t < dup_fade) {
                        env = t / dup_fade;
                    }
                    else if (t > dup_sweep_len - dup_fade) {
                        env = (dup_sweep_len - t) / dup_fade;
                    }
                    if (env < 0.0) {
                        env = 0.0;
                    }
                    double f_base = dup_f0 * pow(2.0, dup_oct_per_s * t);
                    double f_cur = f_base * (1.0 + (double)dup_fm_depth * (double)jl);
                    double half = 0.4995 * sr;
                    if (f_cur > half) {
                        f_cur = half;
                    }
                    if (f_cur < 1.0) {
                        f_cur = 1.0;
                    }
                    sweep_ph += 2.0 * 3.141592653589793 * f_cur / sr;
                    if (sweep_ph > 2.0 * 3.141592653589793) {
                        sweep_ph -= 2.0 * 3.141592653589793;
                    }
                    double amt = 1.0 + (double)dup_am_depth * (double)ja;
                    if (amt < 0.4) {
                        amt = 0.4;
                    }
                    if (amt > 1.6) {
                        amt = 1.6;
                    }
                    double hfade = 1.0 - (f_base - 8000.0) / 8000.0;
                    if (hfade < 0.0) {
                        hfade = 0.0;
                    }
                    else if (hfade > 1.0) {
                        hfade = 1.0;
                    }
                    double wave = sin(sweep_ph) +
                                  hfade * (0.10 * sin(2.0 * sweep_ph + 0.4) + 0.05 * sin(3.0 * sweep_ph + 1.1));
                    sweep = (double)amp * env * amt * wave;
                }
                {
                    double tw = fmod((double)n / sr - dup_burst_start, dup_cycle_len);
                    if (tw < 0.0) {
                        tw += dup_cycle_len;
                    }
                    if (tw < dup_burst_len) {
                        for (int k = 0; k < 90; k++) {
                            double tau = tw - dup_tstart[k];
                            if (tau < 0.0) {
                                break;
                            }
                            if (tau < dup_tone_len) {
                                double env = 1.0;
                                if (tau < dup_tone_fade) {
                                    env = tau / dup_tone_fade;
                                }
                                else if (tau > dup_tone_len - dup_tone_fade) {
                                    env = (dup_tone_len - tau) / dup_tone_fade;
                                }
                                if (env < 0.0) {
                                    env = 0.0;
                                }
                                burst_sig = (double)amp * env *
                                            sin(2.0 * 3.141592653589793 * dup_tfreq[k] * tau);
                                break;
                            }
                        }
                    }
                }

                // Brown noise: leaky integrator of white noise (1/f^2 spectrum).
                brown_l = brown_l * 0.995f + test_input_rng_f(&rng_l) * 0.02f;
                brown_r = brown_r * 0.995f + test_input_rng_f(&rng_r) * 0.02f;
                if (brown_l > 1.0f) brown_l = 1.0f; else if (brown_l < -1.0f) brown_l = -1.0f;
                if (brown_r > 1.0f) brown_r = 1.0f; else if (brown_r < -1.0f) brown_r = -1.0f;

                double tn = (double)(n % dup_ncyc_frames) / sr;
                double gl = 1.0, gr = 1.0;
                int a_is_l = (first_off == 0);
                if (tn < dup_stereo_len) {
                    if (tn < dup_gate_fade) {
                        double ff = test_input_clamp01(tn / dup_gate_fade);
                        if (a_is_l) gr = ff; else gl = ff;
                    }
                }
                else if (tn < dup_gate1) {
                    double ff = test_input_clamp01((tn - dup_stereo_len) / dup_gate_fade);
                    if (a_is_l) gl = 1.0 - ff; else gr = 1.0 - ff;
                }
                else if (tn < dup_gate2) {
                    double ff = test_input_clamp01((tn - dup_gate1) / dup_gate_fade);
                    gl = 0.0; gr = 0.0;
                    if (a_is_l) gr = 1.0 - ff; else gl = 1.0 - ff;
                }
                else {
                    double ff = test_input_clamp01((tn - dup_gate2) / dup_gate_fade);
                    gl = 0.0; gr = 0.0;
                    if (a_is_l) gl = ff; else gr = ff;
                }

                double l, r;
                if (signal_passthrough) {
                    l = sweep + burst_sig + (double)brown_l * (double)amp * gl;
                    r = sweep + burst_sig + (double)brown_r * (double)amp * gr;
                }
                else {
                    l = (sweep + burst_sig + (double)brown_l * (double)amp) * gl;
                    r = (sweep + burst_sig + (double)brown_r * (double)amp) * gr;
                }
                if (l > 1.0) l = 1.0; else if (l < -1.0) l = -1.0;
                if (r > 1.0) r = 1.0; else if (r < -1.0) r = -1.0;
                in[2 * i] = (float)l;
                in[2 * i + 1] = (float)r;
                sample_pos++;
            }
        }
        else {
            for (int i = 0; i < frames; i++) {
                in[2 * i] = amp * (float)sin(phase_l);
                in[2 * i + 1] = amp * (float)sin(phase_r);
                phase_l += (float)step_l;
                phase_r += (float)step_r;
                if (phase_l > 6.2831853f) {
                    phase_l -= 6.2831853f;
                }
                if (phase_r > 6.2831853f) {
                    phase_r -= 6.2831853f;
                }
            }
        }
        snd_callback(in, NULL, (unsigned long)frames, NULL, 0, NULL);

        next_ns += period_ns;
        now_ns = test_input_now_ns();
        if (now_ns > next_ns) {
            // fell behind (e.g. system load): restart pacing from now
            next_ns = now_ns;
        }
        else {
            long long diff = next_ns - now_ns;
            struct timespec req;
            req.tv_sec = (time_t)(diff / 1000000000LL);
            req.tv_nsec = (long)(diff % 1000000000LL);
            nanosleep(&req, NULL);
        }
    }

    free(in);
    return NULL;
}

static void test_input_start(void)
{
    test_input_stop = 0;
    if (pthread_create(&test_input_thread_handle, NULL, test_input_thread, NULL) == 0) {
        test_input_started = 1;
    }
}

static void test_input_terminate(void)
{
    if (test_input_started) {
        test_input_stop = 1;
        pthread_join(test_input_thread_handle, NULL);
        test_input_started = 0;
    }
}

#ifdef WIN32
static char *wide_to_utf8(const wchar_t *w)
{
    int len;
    char *out;

    if (w == NULL) {
        return NULL;
    }
    len = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (len <= 0) {
        return NULL;
    }
    out = (char *)malloc(len);
    if (out == NULL) {
        return NULL;
    }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, len, NULL, NULL);
    return out;
}

static void sanitize_device_name(char *name)
{
    strrpl(&name, (char *)"\\", (char *)" ", MODE_ALL); // Must come first
    strrpl(&name, (char *)"/", (char *)"\\/", MODE_ALL);
    strrpl(&name, (char *)"|", (char *)" ", MODE_ALL);
    strrpl(&name, (char *)"\t", (char *)" ", MODE_ALL);
    strrpl(&name, (char *)"_", (char *)" ", MODE_ALL);
    strrpl(&name, (char *)"&", (char *)"+", MODE_ALL);
}

static void loopback_free_endpoints(void)
{
    for (int i = 0; i < loopback_endpoint_count; i++) {
        if (loopback_endpoint_ids[i] != NULL) {
            CoTaskMemFree(loopback_endpoint_ids[i]);
            loopback_endpoint_ids[i] = NULL;
        }
        free(loopback_endpoint_names[i]);
        loopback_endpoint_names[i] = NULL;
    }
    loopback_endpoint_count = 0;
}

// Enumerate all active WASAPI render endpoints. They are listed as input
// devices because they can be captured with WASAPI loopback.
static int loopback_collect_endpoints(void)
{
    HRESULT hr;
    int com_initialized = 0;
    IMMDeviceEnumerator *en = NULL;
    IMMDeviceCollection *coll = NULL;
    UINT count = 0;

    loopback_free_endpoints();

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        com_initialized = 1;
    }
    else if (hr != RPC_E_CHANGED_MODE) {
        return 0;
    }

    hr = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void **)&en);
    if (FAILED(hr)) {
        goto done;
    }
    hr = en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &coll);
    if (FAILED(hr)) {
        goto done;
    }
    if (FAILED(coll->GetCount(&count))) {
        goto done;
    }

    for (UINT i = 0; i < count && loopback_endpoint_count < MAX_LOOPBACK_DEVS; i++) {
        IMMDevice *dev = NULL;
        IPropertyStore *ps = NULL;
        LPWSTR id = NULL;
        char *name = NULL;

        if (FAILED(coll->Item(i, &dev))) {
            continue;
        }
        if (FAILED(dev->GetId(&id))) {
            dev->Release();
            continue;
        }
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) {
                name = wide_to_utf8(pv.pwszVal);
            }
            PropVariantClear(&pv);
            ps->Release();
        }
        if (name == NULL) {
            name = strdup("WASAPI render device");
        }
        loopback_endpoint_ids[loopback_endpoint_count] = id;
        loopback_endpoint_names[loopback_endpoint_count] = name;
        loopback_endpoint_count++;
        dev->Release();
    }

done:
    if (coll != NULL) {
        coll->Release();
    }
    if (en != NULL) {
        en->Release();
    }
    if (com_initialized) {
        CoUninitialize();
    }
    return loopback_endpoint_count;
}

static void *loopback_capture_thread(void *arg)
{
    int index = (int)(intptr_t)arg;
    HRESULT hr;
    int com_initialized = 0;
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    IAudioClient *ac = NULL;
    IAudioCaptureClient *cc = NULL;
    WAVEFORMATEX *mix = NULL;
    SRC_STATE *src = NULL;
    float *stereo = NULL;
    float *out = NULL;
    int max_in_frames = 0;
    int out_cap = 0;
    int mix_channels = 2;
    int mix_sr = 48000;
    int target_sr = cfg.audio.samplerate;
    int is_float = 0;
    int is_pcm16 = 0;
    int chunk;
    ULONGLONG last_tick;
    double pending_silence = 0.0;

    loopback_open_result = 1;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        com_initialized = 1;
    }
    else if (hr != RPC_E_CHANGED_MODE) {
        goto failed;
    }

    if (index < 0 || index >= loopback_endpoint_count || loopback_endpoint_ids[index] == NULL) {
        goto failed;
    }
    if (FAILED(CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, IID_IMMDeviceEnumerator, (void **)&en))) {
        goto failed;
    }
    if (FAILED(en->GetDevice(loopback_endpoint_ids[index], &dev))) {
        goto failed;
    }
    if (FAILED(dev->Activate(IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&ac))) {
        goto failed;
    }
    if (FAILED(ac->GetMixFormat(&mix))) {
        goto failed;
    }

    if (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        is_float = 1;
    }
    else if (mix->wFormatTag == WAVE_FORMAT_PCM && mix->wBitsPerSample == 16) {
        is_pcm16 = 1;
    }
    else if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        WAVEFORMATEXTENSIBLE *ext = (WAVEFORMATEXTENSIBLE *)mix;
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            is_float = 1;
        }
        else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) && mix->wBitsPerSample == 16) {
            is_pcm16 = 1;
        }
    }
    if (!is_float && !is_pcm16) {
        print_info("WASAPI loopback: unsupported mix format", 1);
        goto failed;
    }

    mix_channels = mix->nChannels > 0 ? mix->nChannels : 1;
    mix_sr = (int)mix->nSamplesPerSec;
    if (mix_sr <= 0) {
        goto failed;
    }

    if (FAILED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 5000000, 0, mix, NULL))) {
        print_info("WASAPI loopback: could not initialize capture stream", 1);
        goto failed;
    }
    if (FAILED(ac->GetService(IID_IAudioCaptureClient, (void **)&cc))) {
        goto failed;
    }
    if (FAILED(ac->Start())) {
        goto failed;
    }

    if (mix_sr != target_sr) {
        int src_err = 0;
        src = src_new(cfg.audio.resample_mode, 2, &src_err);
        if (src == NULL) {
            print_info("WASAPI loopback: could not initialize samplerate converter", 1);
            goto failed;
        }
    }

    max_in_frames = mix_sr / 4 + 1024;
    out_cap = (int)(max_in_frames * 2 * ((double)target_sr / mix_sr + 0.1)) + 4096;
    stereo = (float *)malloc((size_t)max_in_frames * 2 * sizeof(float));
    out = (float *)malloc((size_t)out_cap * sizeof(float));
    if (stereo == NULL || out == NULL) {
        goto failed;
    }

    chunk = pa_frames > 0 ? pa_frames : 1024;
    last_tick = GetTickCount64();
    loopback_open_result = 0;

    while (!loopback_stop) {
        UINT32 packet = 0;

        if (FAILED(cc->GetNextPacketSize(&packet))) {
            break;
        }
        if (packet == 0) {
            ULONGLONG now = GetTickCount64();
            double elapsed = (double)(now - last_tick) / 1000.0;
            last_tick = now;
            pending_silence += elapsed * target_sr;
            if (pending_silence >= chunk) {
                memset(out, 0, (size_t)chunk * 2 * sizeof(float));
                snd_callback(out, NULL, chunk, NULL, 0, NULL);
                pending_silence -= chunk;
            }
            Sleep(5);
            continue;
        }

        while (packet > 0 && !loopback_stop) {
            BYTE *data = NULL;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 dev_pos = 0;
            UINT64 qpc = 0;
            int out_frames = 0;

            hr = cc->GetBuffer(&data, &frames, &flags, &dev_pos, &qpc);
            if (FAILED(hr)) {
                break;
            }

            if ((int)frames > max_in_frames) {
                int new_in = (int)frames + 1024;
                int new_cap = (int)(new_in * 2 * ((double)target_sr / mix_sr + 0.1)) + 4096;
                float *new_stereo = (float *)realloc(stereo, (size_t)new_in * 2 * sizeof(float));
                float *new_out = (float *)realloc(out, (size_t)new_cap * sizeof(float));
                if (new_stereo == NULL || new_out == NULL) {
                    if (new_stereo != NULL) {
                        stereo = new_stereo;
                    }
                    if (new_out != NULL) {
                        out = new_out;
                    }
                    cc->ReleaseBuffer(frames);
                    break;
                }
                stereo = new_stereo;
                out = new_out;
                max_in_frames = new_in;
                out_cap = new_cap;
            }

            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                memset(stereo, 0, (size_t)frames * 2 * sizeof(float));
            }
            else if (is_float) {
                float *samples = (float *)data;
                for (UINT32 i = 0; i < frames; i++) {
                    if (mix_channels == 1) {
                        stereo[2 * i] = samples[i];
                        stereo[2 * i + 1] = samples[i];
                    }
                    else {
                        stereo[2 * i] = samples[i * mix_channels];
                        stereo[2 * i + 1] = samples[i * mix_channels + 1];
                    }
                }
            }
            else {
                short *samples = (short *)data;
                for (UINT32 i = 0; i < frames; i++) {
                    if (mix_channels == 1) {
                        float v = samples[i] / 32768.0f;
                        stereo[2 * i] = v;
                        stereo[2 * i + 1] = v;
                    }
                    else {
                        stereo[2 * i] = samples[i * mix_channels] / 32768.0f;
                        stereo[2 * i + 1] = samples[i * mix_channels + 1] / 32768.0f;
                    }
                }
            }

            cc->ReleaseBuffer(frames);

            if (src != NULL) {
                SRC_DATA sd;
                memset(&sd, 0, sizeof(sd));
                sd.data_in = stereo;
                sd.input_frames = (long)frames;
                sd.data_out = out;
                sd.output_frames = out_cap / 2;
                sd.src_ratio = (double)target_sr / mix_sr;
                sd.end_of_input = 0;
                if (src_process(src, &sd) == 0) {
                    out_frames = (int)sd.output_frames_gen;
                }
            }
            else {
                memcpy(out, stereo, (size_t)frames * 2 * sizeof(float));
                out_frames = (int)frames;
            }

            for (int off = 0; off < out_frames;) {
                int n = out_frames - off;
                if (n > chunk) {
                    n = chunk;
                }
                snd_callback(out + (size_t)off * 2, NULL, n, NULL, 0, NULL);
                off += n;
            }

            last_tick = GetTickCount64();
            pending_silence = 0.0;

            if (FAILED(cc->GetNextPacketSize(&packet))) {
                break;
            }
        }
    }

    if (ac != NULL) {
        ac->Stop();
    }
    goto done;

failed:
    loopback_open_result = -1;

done:
    if (mix != NULL) {
        CoTaskMemFree(mix);
    }
    if (cc != NULL) {
        cc->Release();
    }
    if (ac != NULL) {
        ac->Release();
    }
    if (dev != NULL) {
        dev->Release();
    }
    if (en != NULL) {
        en->Release();
    }
    if (src != NULL) {
        src_delete(src);
    }
    free(stereo);
    free(out);
    if (com_initialized) {
        CoUninitialize();
    }
    return NULL;
}

static void loopback_terminate(void);

static int loopback_start(int index)
{
    loopback_stop = 0;
    loopback_open_result = 1;
    if (pthread_create(&loopback_thread_handle, NULL, loopback_capture_thread, (void *)(intptr_t)index) != 0) {
        print_info("ERROR: could not start WASAPI loopback capture thread", 1);
        return 1;
    }
    loopback_started = 1;

    for (int i = 0; i < 3000 && loopback_open_result == 1; i++) {
        Pa_Sleep(1);
    }
    if (loopback_open_result != 0) {
        loopback_terminate();
        print_info("ERROR: could not open WASAPI loopback capture", 1);
        return 1;
    }
    return 0;
}

static void loopback_terminate(void)
{
    if (loopback_started) {
        loopback_stop = 1;
        pthread_join(loopback_thread_handle, NULL);
        loopback_started = 0;
    }
}
#endif // WIN32

void snd_reset_streaming_compressor(void)
{
    reset_streaming_compressor = true;
}

void snd_reset_recording_compressor(void)
{
    reset_recording_compressor = true;
}

void snd_set_vu_level_type(int type)
{
    vu_level_type = type;
    vu_init(); // Reset peak indicators
}

int snd_init(void)
{
    char info_buf[256];

#if !defined(__APPLE__) && !defined(WIN32) // JACK: Set client name before Pa_Initialize
    if (jack_client_name != NULL && strlen(jack_client_name) > 0) {
        PaJack_SetClientName(jack_client_name);
    }
#endif

    PaError p_err;
    if ((p_err = Pa_Initialize()) != paNoError) {
        snprintf(info_buf, sizeof(info_buf), _("PortAudio init failed:\n%s\n"), Pa_GetErrorText(p_err));
        DEBUG_LOG(info_buf);
        fl_alert("%s", info_buf);
        return 1;
    }

    reconnect = false;
    silence_detected = false;
    return 0;
}

int snd_reopen_streams(void)
{
    snd_close_streams();
    if ((snd_open_streams() != 0)) {
        return 1;
    }
    return 0;
}

void snd_init_dsp(void)
{
    if (streaming_dsp != NULL) {
        delete streaming_dsp;
        streaming_dsp = NULL;
    }

    if (recording_dsp != NULL) {
        delete recording_dsp;
        recording_dsp = NULL;
    }

    streaming_dsp = new DSPEffects(pa_frames, cfg.audio.channel, cfg.audio.samplerate);
    recording_dsp = new DSPEffects(pa_frames, cfg.audio.channel, cfg.audio.samplerate);
}

int snd_open_streams(void)
{
    int ret = 0;
    int flag;
    char info_buf[256];

    PaDeviceIndex pa_dev_id;
    PaStreamParameters pa_params;
    PaStreamParameters pa_params2;
    PaError pa_err;
    const PaDeviceInfo *pa_dev_info;

    if (cfg.audio.dev_count == 0) {
        print_info(_("ERROR: no sound device with input channels found"), 1);
        return 1;
    }

    pa_frames = round((cfg.audio.buffer_ms / 1000.0) * cfg.audio.samplerate);

    if (cfg.audio.dev_remember == REMEMBER_BY_NAME) {
        cfg.audio.dev_num = snd_get_dev_num_by_name(cfg.audio.dev_name);
    }

    if (cfg.audio.dev_num == -1) {
        cfg.audio.dev_num = 0;
    }

    pa_dev_id = cfg.audio.pcm_list[cfg.audio.dev_num]->dev_id;
    test_input_active = (pa_dev_id == TEST_INPUT_DEV_ID || pa_dev_id == AMBIENT_INPUT_DEV_ID ||
                         pa_dev_id == SPECTRUM_INPUT_DEV_ID) ? 1 : 0;
    test_gen_mode = (pa_dev_id == AMBIENT_INPUT_DEV_ID) ? TEST_GEN_AMBIENT
                 : (pa_dev_id == SPECTRUM_INPUT_DEV_ID) ? TEST_GEN_SPECTRUM : TEST_GEN_TONE;
#ifdef WIN32
    loopback_input_active = (pa_dev_id <= LOOPBACK_DEV_ID_BASE && pa_dev_id > LOOPBACK_DEV_ID_BASE - MAX_LOOPBACK_DEVS) ? 1 : 0;
#else
    loopback_input_active = 0;
#endif

    if (test_input_active) {
        // virtual test device: always two channels
        num_of_input_channels = 2;
        if (cfg.audio.left_ch < 1 || cfg.audio.left_ch > 2 || cfg.audio.right_ch < 1 || cfg.audio.right_ch > 2) {
            cfg.audio.left_ch = 1;
            cfg.audio.right_ch = 2;
        }
    }
#ifdef WIN32
    else if (loopback_input_active) {
        // WASAPI loopback is always captured as stereo float
        num_of_input_channels = 2;
        if (cfg.audio.left_ch < 1 || cfg.audio.left_ch > 2 || cfg.audio.right_ch < 1 || cfg.audio.right_ch > 2) {
            cfg.audio.left_ch = 1;
            cfg.audio.right_ch = 2;
        }
    }
#endif
    else {
        pa_dev_info = Pa_GetDeviceInfo(pa_dev_id);
        if (pa_dev_info == NULL) {
            snprintf(info_buf, sizeof(info_buf), _("Error getting device Info (%d)"), pa_dev_id);
            print_info(info_buf, 1);
            return 1;
        }

        num_of_input_channels = pa_dev_info->maxInputChannels;
        if (num_of_input_channels == 1) {
            cfg.audio.left_ch = 1;
            cfg.audio.right_ch = 1;
        }
        else if ((cfg.audio.left_ch > num_of_input_channels) || (cfg.audio.right_ch > num_of_input_channels)) {
            cfg.audio.left_ch = 1;
            cfg.audio.right_ch = 2;
        }
    }

    framepacket_size = pa_frames * cfg.audio.channel;

    pa_pcm_buf = (float *)malloc(2 * framepacket_size * sizeof(float));
    pa_mixer_buf = (float *)malloc(2 * framepacket_size * sizeof(float));
    stream_buf = (float *)malloc(2 * framepacket_size * sizeof(float));
    record_buf = (float *)malloc(2 * framepacket_size * sizeof(float));
    encode_buf = (char *)malloc(2 * framepacket_size * sizeof(char));

    srconv_opus_stream.data_in = stream_buf;
    srconv_opus_record.data_in = record_buf;
    srconv_opus_stream.data_out = (float *)malloc(32 * framepacket_size * sizeof(float));
    srconv_opus_record.data_out = (float *)malloc(32 * framepacket_size * sizeof(float));
    srconv_dev2.data_out = (float *)malloc(32 * framepacket_size * sizeof(float));

    rb_init(&rec_rb, 16 * framepacket_size * sizeof(float));
    rb_init(&stream_rb, 16 * framepacket_size * sizeof(float));
    rb_init(&pa_pcm_rb, 16 * framepacket_size * sizeof(float));

    flag = cfg.audio.disable_dithering == 0 ? paNoFlag : paDitherOff;
    if (!test_input_active && !loopback_input_active) {
        pa_params.device = pa_dev_id;
        pa_params.channelCount = pa_dev_info->maxInputChannels;
        pa_params.sampleFormat = paFloat32;
        pa_params.suggestedLatency = pa_dev_info->defaultHighInputLatency;
        pa_params.hostApiSpecificStreamInfo = NULL;

        pa_err = Pa_IsFormatSupported(&pa_params, NULL, cfg.audio.samplerate);
        if (pa_err != paFormatIsSupported) {
            if (pa_err == paInvalidSampleRate) {
                snprintf(info_buf, sizeof(info_buf),
                         _("Samplerate not supported: %dHz\n"
                           "Using default samplerate: %dHz"),
                         cfg.audio.samplerate, (int)pa_dev_info->defaultSampleRate);
                print_info(info_buf, 1);

                if (Pa_IsFormatSupported(&pa_params, NULL, pa_dev_info->defaultSampleRate) != paFormatIsSupported) {
                    print_info("FAILED", 1);
                    ret = 1;
                    goto cleanup1;
                }
                else {
                    cfg.audio.samplerate = (int)pa_dev_info->defaultSampleRate;
                    update_samplerates_list();
                    update_codec_samplerates();
                }
            }
            else {
                snprintf(info_buf, sizeof(info_buf), _("PA: Format not supported: %s\n"), Pa_GetErrorText(pa_err));
                print_info(info_buf, 1);
                ret = 1;
                goto cleanup1;
            }
        }

        pa_err = Pa_OpenStream(&stream, &pa_params, NULL, cfg.audio.samplerate, pa_frames, flag, snd_callback, NULL);
        if (pa_err != paNoError) {
            snprintf(info_buf, sizeof(info_buf), _("error opening sound device: %s"), Pa_GetErrorText(pa_err));
            print_info(info_buf, 1);
            ret = 1;
            goto cleanup1;
        }
    }

    // Secondary device
    if (!test_input_active && !loopback_input_active && cfg.audio.dev2_num >= 0) {
        int frames_in_dev2;
        if (cfg.audio.dev_remember == REMEMBER_BY_NAME) {
            cfg.audio.dev2_num = snd_get_dev_num_by_name(cfg.audio.dev2_name);
        }

        if (cfg.audio.dev2_num == -1) {
            cfg.audio.dev2_num = 0;
        }

        pa_dev_id = cfg.audio.pcm_list[cfg.audio.dev2_num]->dev_id;

        pa_dev_info = Pa_GetDeviceInfo(pa_dev_id);
        if (pa_dev_info == NULL) {
            snprintf(info_buf, sizeof(info_buf), _("Error getting device Info (%d)"), pa_dev_id);
            print_info(info_buf, 1);
            ret = 1;
            goto cleanup1;
        }

        num_of_input_channels2 = pa_dev_info->maxInputChannels;
        if (num_of_input_channels2 == 1) {
            cfg.audio.left_ch2 = 1;
            cfg.audio.right_ch2 = 1;
        }
        else if ((cfg.audio.left_ch2 > num_of_input_channels2) || (cfg.audio.right_ch2 > num_of_input_channels2)) {
            cfg.audio.left_ch2 = 1;
            cfg.audio.right_ch2 = 2;
        }

        pa_params2.device = pa_dev_id;
        pa_params2.channelCount = num_of_input_channels2;
        pa_params2.sampleFormat = paFloat32;
        pa_params2.suggestedLatency = pa_dev_info->defaultHighInputLatency;
        pa_params2.hostApiSpecificStreamInfo = NULL;

        pa_err = Pa_IsFormatSupported(&pa_params2, NULL, cfg.audio.samplerate);
#if TEST_RESAMPLING == 1
        if (pa_err == paFormatIsSupported) {
            if (pa_err != paInvalidSampleRate) {
#else
        if (pa_err != paFormatIsSupported) {
            if (pa_err == paInvalidSampleRate) {
#endif

#if TEST_RESAMPLING == 1
                if (Pa_IsFormatSupported(&pa_params2, NULL, 44100) != paFormatIsSupported) {
#else
                // Use default sample rate of secondary audio device and resample to cfg.audio.samplerate
                if (Pa_IsFormatSupported(&pa_params2, NULL, pa_dev_info->defaultSampleRate) != paFormatIsSupported) {
#endif
                    print_info(_("The selected secondary audio device can not be used"), 1);
                    ret = 1;
                    goto cleanup1;
                }
                else {
#if TEST_RESAMPLING == 1
                    samplerate_dev2 = 44100;
#else
                    samplerate_dev2 = (int)pa_dev_info->defaultSampleRate;
#endif
                    if (srconv_state_dev2 != NULL) {
                        src_delete(srconv_state_dev2);
                        srconv_state_dev2 = NULL;
                    }

                    srconv_state_dev2 = src_new(cfg.audio.resample_mode, cfg.audio.channel, &pa_err);
                    if (srconv_state_dev2 == NULL) {
                        print_info(_("ERROR: Could not initialize samplerate converter"), 0);
                        ret = 1;
                        goto cleanup1;
                    }

                    frames_in_dev2 = (cfg.audio.buffer_ms * samplerate_dev2) / 1000;
                    srconv_dev2.src_ratio = (float)cfg.audio.samplerate / samplerate_dev2;
                    srconv_dev2.input_frames = frames_in_dev2;
                    srconv_dev2.output_frames = pa_frames;
                    srconv_dev2.end_of_input = 0;

                    snprintf(info_buf, sizeof(info_buf), _("Samplerate of secondary device is resampled from %dHz to %dHz\n"), samplerate_dev2,
                             cfg.audio.samplerate);
                    print_info(info_buf, 1);
                }
            }
            else {
                snprintf(info_buf, sizeof(info_buf), _("PA: Format not supported: %s\n"), Pa_GetErrorText(pa_err));
                print_info(info_buf, 1);
                ret = 1;
                goto cleanup1;
            }
        }
        else {
            frames_in_dev2 = pa_frames;
            samplerate_dev2 = cfg.audio.samplerate;
        }

        framepacket_size2 = frames_in_dev2 * num_of_input_channels2;
        pa_pcm_buf2 = (float *)malloc(2 * framepacket_size2 * sizeof(float));
        pa_mixer_buf2 = (float *)malloc(2 * framepacket_size2 * sizeof(float));
        rb_init(&pa_pcm2_rb, 16 * framepacket_size2 * sizeof(float));
        srconv_dev2.data_in = pa_pcm_buf2;

        int flag = cfg.audio.disable_dithering == 0 ? paNoFlag : paDitherOff;
        pa_err = Pa_OpenStream(&stream2, &pa_params2, NULL, samplerate_dev2, frames_in_dev2, flag, snd_callback2, NULL);

        if (pa_err != paNoError) {
            snprintf(info_buf, sizeof(info_buf), _("error opening secondary sound device: %s"), Pa_GetErrorText(pa_err));
            print_info(info_buf, 1);
            ret = 1;
            goto cleanup2;
        }

        Pa_StartStream(stream2);
    }

    if (test_input_active) {
        test_input_start();
    }
#ifdef WIN32
    else if (loopback_input_active) {
        if (loopback_start(LOOPBACK_DEV_ID_BASE - pa_dev_id) != 0) {
            ret = 1;
            goto cleanup1;
        }
    }
#endif
    else {
        Pa_StartStream(stream);
    }

    snd_init_dsp();
    snd_start_mixer_thread();

    g_vu_meter_timer_is_active = 1;
    Fl::add_timeout(0.01, &vu_meter_timer);

    return 0;

cleanup2:
    free(pa_pcm_buf2);
    free(pa_mixer_buf2);
    rb_free(&pa_pcm2_rb);

cleanup1:
    if (!test_input_active && !loopback_input_active && Pa_IsStreamStopped(&stream)) { // Primary stream has been opened but not started yet
        Pa_CloseStream(&stream);
    }
    free(pa_pcm_buf);
    free(pa_mixer_buf);
    free(stream_buf);
    free(record_buf);
    free(encode_buf);
    free(srconv_opus_stream.data_out);
    free(srconv_opus_record.data_out);
    free(srconv_dev2.data_out);
    rb_free(&rec_rb);
    rb_free(&stream_rb);
    rb_free(&pa_pcm_rb);

    return ret;
}

// this function is called by PortAudio when new audio data arrived
int snd_callback(const void *input, void *output, unsigned long frameCount, const PaStreamCallbackTimeInfo *timeInfo, PaStreamCallbackFlags statusFlags,
                 void *userData)
{
    float *pcm_input = (float *)input;


    if (cfg.audio.channel == 1) { // User has selected mono
        for (uint32_t i = 0; i < frameCount; i++) {
            if (num_of_input_channels == 1) { // If the device has only one channel use that channel as mono input source
                pa_pcm_buf[i] = pcm_input[i];
            }
            else { // If the device has more than one channel, average the user selected left and right channel into a mono channel
                float left_sample, right_sample;
                float mono_sample;
                left_sample = pcm_input[num_of_input_channels * i + (cfg.audio.left_ch - 1)];
                right_sample = pcm_input[num_of_input_channels * i + (cfg.audio.right_ch - 1)];
                mono_sample = (left_sample + right_sample) / 2.0;
                pa_pcm_buf[i] = mono_sample;
            }
        }
        rb_write(&pa_pcm_rb, (char *)pa_pcm_buf, (int)(1 * frameCount * sizeof(float)));
    }
    else { // User has selected stereo
        for (uint32_t i = 0; i < frameCount; i++) {
            if (num_of_input_channels == 1) { // If the device has only one channel, use the same channel for left and right
                pa_pcm_buf[2 * i] = pcm_input[i];
                pa_pcm_buf[2 * i + 1] = pcm_input[i];
            }
            else { // If the device has more than one channel, use the selected left and right channel as input source
                pa_pcm_buf[2 * i] = pcm_input[num_of_input_channels * i + (cfg.audio.left_ch - 1)];
                pa_pcm_buf[2 * i + 1] = pcm_input[num_of_input_channels * i + (cfg.audio.right_ch - 1)];
            }
        }
        if (rb_write(&pa_pcm_rb, (char *)pa_pcm_buf, (int)(2 * frameCount * sizeof(float))) != 0) {
            printf("Write to pa_pcm_rb failed\n");
        }
    }

    /*
    samplerate_out = cfg.audio.samplerate;

    if (dsp->hasToProcessSamples()) {
        if (reset_compressor == true) {
            dsp->reset_compressor();
            reset_compressor = false;
        }

        dsp->processSamples(pa_pcm_buf);
    }

    if (streaming) {
        if ((!strcmp(cfg.audio.codec, "opus")) && (cfg.audio.samplerate != 48000)) {
            convert_stream = true;
            samplerate_out = 48000;
        }

        if (convert_stream == true) {
            srconv_stream.end_of_input = 0;
            srconv_stream.src_ratio = (float)samplerate_out / cfg.audio.samplerate;
            srconv_stream.input_frames = frameCount;
            srconv_stream.output_frames = frameCount * cfg.audio.channel * (srconv_stream.src_ratio + 1) * sizeof(float);

            memcpy((float *)srconv_stream.data_in, pa_pcm_buf, frameCount * cfg.audio.channel * sizeof(float));

            // The actual resample process
            src_process(srconv_state_stream, &srconv_stream);

            memcpy(stream_buf, srconv_stream.data_out, srconv_stream.output_frames_gen * cfg.audio.channel * sizeof(float));

            rb_write(&stream_rb, (char *)stream_buf, srconv_stream.output_frames_gen * cfg.audio.channel * sizeof(float));
        }
        else {
            rb_write(&stream_rb, (char *)pa_pcm_buf, frameCount * cfg.audio.channel * sizeof(float));
        }

        atom_cond_signal(&stream_cond);
    }

    if (recording) {
        if ((!strcmp(cfg.rec.codec, "opus")) && (cfg.audio.samplerate != 48000)) {
            convert_record = true;
            samplerate_out = 48000;
        }

        if (convert_record == true) {
            srconv_record.end_of_input = 0;
            srconv_record.src_ratio = (float)samplerate_out / cfg.audio.samplerate;
            srconv_record.input_frames = frameCount;
            srconv_record.output_frames = frameCount * cfg.audio.channel * (srconv_record.src_ratio + 1) * sizeof(float);

            memcpy((float *)srconv_record.data_in, pa_pcm_buf, frameCount * cfg.audio.channel * sizeof(float));

            // The actual resample process
            src_process(srconv_state_record, &srconv_record);

            memcpy(record_buf, srconv_record.data_out, srconv_record.output_frames_gen * cfg.audio.channel * sizeof(float));

            rb_write(&rec_rb, (char *)record_buf, srconv_record.output_frames_gen * cfg.audio.channel * sizeof(float));
        }
        else {
            rb_write(&rec_rb, (char *)pa_pcm_buf, frameCount * cfg.audio.channel * sizeof(float));
        }

        atom_cond_signal(&rec_cond);
    }

    // tell snd_update_vu() that there is new audio data
    pa_new_frames = 1;
*/

    return paContinue;
}

int snd_callback2(const void *input, void *output, unsigned long frameCount, const PaStreamCallbackTimeInfo *timeInfo, PaStreamCallbackFlags statusFlags,
                  void *userData)
{
    float *pcm_input = (float *)input;

    if (cfg.audio.channel == 1) { // User has selected mono
        for (uint32_t i = 0; i < frameCount; i++) {
            if (num_of_input_channels2 == 1) { // If the device has only one channel use that channel as mono input source
                pa_pcm_buf2[i] = pcm_input[i];
            }
            else { // If the device has more than one channel, average the user selected left and right channel into a mono channel
                float left_sample, right_sample;
                float mono_sample;
                left_sample = pcm_input[num_of_input_channels2 * i + (cfg.audio.left_ch2 - 1)];
                right_sample = pcm_input[num_of_input_channels2 * i + (cfg.audio.right_ch2 - 1)];
                mono_sample = (left_sample + right_sample) / 2.0;
                pa_pcm_buf2[i] = mono_sample;
            }
        }
    }
    else { // User has selected stereo
        for (uint32_t i = 0; i < frameCount; i++) {
            if (num_of_input_channels2 == 1) { // If the device has only one channel, use the same channel for left and right
                pa_pcm_buf2[2 * i] = pcm_input[i];
                pa_pcm_buf2[2 * i + 1] = pcm_input[i];
            }
            else { // If the device has more than one channel, use the selected left and right channel as input source
                pa_pcm_buf2[2 * i] = pcm_input[num_of_input_channels2 * i + (cfg.audio.left_ch2 - 1)];
                pa_pcm_buf2[2 * i + 1] = pcm_input[num_of_input_channels2 * i + (cfg.audio.right_ch2 - 1)];
            }
        }
    }

    if (samplerate_dev2 != cfg.audio.samplerate) {
        // srconv_dev2.input_frames is equal to frameCount
        // srconv_dev2.output_frames_gen is equal to pa_frames
        src_process(srconv_state_dev2, &srconv_dev2);
        memcpy(pa_pcm_buf2, srconv_dev2.data_out, srconv_dev2.output_frames_gen * cfg.audio.channel * sizeof(float));
    }

    if (rb_write(&pa_pcm2_rb, (char *)pa_pcm_buf2, pa_frames * cfg.audio.channel * sizeof(float)) != 0) {
        printf("Write to pa_pcm_rb2 failed\n");
    }

    return paContinue;
}

void snd_start_streaming_thread(void)
{
    atom_cond_init(&stream_cond);

    kbytes_sent = 0;
    atom_set_int(&g_stream_thread_exited, 0);
    streaming = 1;
    if (pthread_create(&stream_thread_detached, NULL, snd_stream_thread, NULL) != 0) {
        print_info("Fatal error: Could not launch streaming thread. Please restart BUTT", 1);
        streaming = 0;
        atom_set_int(&g_stream_thread_exited, 1);
        return;
    }
}

void snd_start_mixer_thread(void)
{
    atom_set_int(&close_mixer_thread, 0);
    rb_clear(&pa_pcm_rb);

    if (cfg.audio.dev2_num >= 0) {
        rb_clear(&pa_pcm2_rb);
    }

    snd_reset_samplerate_conv(SND_STREAM);
    snd_reset_samplerate_conv(SND_REC);

    if (pthread_create(&mixer_thread_joinable, NULL, snd_mixer_thread, NULL) != 0) {
        print_info("Fatal error: Could not launch mixer thread. Please restart BUTT", 1);
        return;
    }
}

void snd_stop_mixer_thread(void)
{
    atom_set_int(&close_mixer_thread, 1);
    pthread_join(mixer_thread_joinable, NULL);
}

void *snd_mixer_thread(void *data)
{
    int frame_size = pa_frames * cfg.audio.channel * sizeof(float);
    int frame_len = frame_size / sizeof(float);

    int filled1, filled2;

    for (;;) {
        if (cfg.audio.dev2_num < 0) { // Only primary audio device is active
            do {
                filled1 = rb_filled(&pa_pcm_rb);
                if (atom_get_int(&close_mixer_thread) == 1) {
                    break;
                }
                Pa_Sleep(1); // ms
            } while (filled1 < frame_size);

            if (atom_get_int(&close_mixer_thread) == 1) {
                break;
            }

            rb_read_len(&pa_pcm_rb, (char *)pa_mixer_buf, frame_size);

            // Apply gain to primary device
            for (int i = 0; i < frame_len; i++) {
                // Apply gain to primary device
                if (cfg.mixer.primary_device_muted == 1) {
                    pa_mixer_buf[i] = 0;
                }
                else if (cfg.mixer.primary_device_gain != 1) {
                    pa_mixer_buf[i] *= cfg.mixer.primary_device_gain;
                }

                if (cfg.mixer.cross_fader != 0) {
                    pa_mixer_buf[i] *= cfg.mixer.primary_X_fader;
                }
            }
        }
        else { // Secondary audio device is active as well
            do {
                filled1 = rb_filled(&pa_pcm_rb);
                filled2 = rb_filled(&pa_pcm2_rb);
                if (atom_get_int(&close_mixer_thread) == 1) {
                    break;
                }
                Pa_Sleep(1); // ms
            } while (filled1 < frame_size || filled2 < frame_size);

            if (atom_get_int(&close_mixer_thread) == 1) {
                break;
            }

            /* cnt++;
             if (cnt == 21) {
                 printf("filled1: %d\nfilled2: %d\n\n", filled1, filled2);
                 cnt = 0;
             }*/

            rb_read_len(&pa_pcm_rb, (char *)pa_mixer_buf, frame_size);
            rb_read_len(&pa_pcm2_rb, (char *)pa_mixer_buf2, frame_size);

            for (int i = 0; i < frame_len; i++) {
                // Apply gain to primary device
                if (cfg.mixer.primary_device_muted == 1) {
                    pa_mixer_buf[i] = 0;
                }
                else if (cfg.mixer.primary_device_gain != 1) {
                    pa_mixer_buf[i] *= cfg.mixer.primary_device_gain;
                }

                // Apply gain to secondary device
                if (cfg.mixer.secondary_device_muted == 1) {
                    pa_mixer_buf2[i] = 0;
                }
                else if (cfg.mixer.secondary_device_gain != 1) {
                    pa_mixer_buf2[i] *= cfg.mixer.secondary_device_gain;
                }

                if (cfg.mixer.cross_fader != 0) {
                    pa_mixer_buf[i] *= cfg.mixer.primary_X_fader;
                    pa_mixer_buf2[i] *= cfg.mixer.secondary_X_fader;
                }

                pa_mixer_buf[i] = (pa_mixer_buf[i] + pa_mixer_buf2[i]);
            }
        }

        // To my future self: Do not move this part into the "if (streaming)" block below
        // because the VU meter displays the contents of "stream_buf"
        memcpy(stream_buf, pa_mixer_buf, frame_size);
        if (cfg.mixer.streaming_gain != 1) {
            for (int i = 0; i < frame_len; i++) {
                stream_buf[i] *= cfg.mixer.streaming_gain;
            }
        }

        streaming_dsp->eq_active = cfg.dsp.equalizer_stream;
        streaming_dsp->drc_active = cfg.dsp.compressor_stream;
        if (streaming_dsp->hasToProcessSamples()) {
            // printf("stream: \n");
            if (reset_streaming_compressor == true) {
                streaming_dsp->reset_compressor();
                reset_streaming_compressor = false;
            }
            streaming_dsp->processSamples(stream_buf);
        }
        if (streaming) {
            if (snd_get_stream_samplerate() != cfg.audio.samplerate) {
                srconv_opus_stream.data_in = stream_buf;
                src_process(srconv_state_opus_stream, &srconv_opus_stream);
                rb_write(&stream_rb, (char *)srconv_opus_stream.data_out, (int)(srconv_opus_stream.output_frames_gen * cfg.audio.channel * sizeof(float)));
            }
            else {
                rb_write(&stream_rb, (char *)stream_buf, frame_size);
            }
            atom_cond_signal(&stream_cond);
        }

        memcpy(record_buf, pa_mixer_buf, frame_size);
        if (cfg.mixer.recording_gain != 1) {
            for (int i = 0; i < frame_len; i++) {
                record_buf[i] *= cfg.mixer.recording_gain;
            }
        }

        recording_dsp->eq_active = cfg.dsp.equalizer_rec;
        recording_dsp->drc_active = cfg.dsp.compressor_rec;
        if (recording_dsp->hasToProcessSamples()) {
            // printf("rec: \n");
            if (reset_recording_compressor == true) {
                recording_dsp->reset_compressor();
                reset_recording_compressor = false;
            }
            recording_dsp->processSamples(record_buf);
        }

        if (recording) {
            if (snd_get_rec_samplerate() != cfg.audio.samplerate) {
                srconv_opus_record.data_in = record_buf;
                src_process(srconv_state_opus_record, &srconv_opus_record);
                rb_write(&rec_rb, (char *)srconv_opus_record.data_out, (int)(srconv_opus_record.output_frames_gen * cfg.audio.channel * sizeof(float)));
            }
            else {
                rb_write(&rec_rb, (char *)record_buf, frame_size);
            }
            atom_cond_signal(&rec_cond);
        }

        pa_new_frames = 1;
    }

    return NULL;
}

static int rec_mp3_parse_frame(const unsigned char *p, int avail, int *flen, int *samples, int *sr)
{
    static const int br_mpeg1[16] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    static const int br_mpeg2[16] = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0};
    static const int sr_tab[3][3] = {{44100,48000,32000},{22050,24000,16000},{11025,12000,8000}};
    int b1, b2, ver, layer, bri, sri, pad, bitrate, samplerate, frame;
    if (p == NULL || avail < 4) return 0;
    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return 0;
    b1 = p[1]; b2 = p[2];
    ver = (b1 >> 3) & 3;          /* 3=MPEG1, 2=MPEG2, 0=MPEG2.5 */
    layer = (b1 >> 1) & 3;        /* 1 = Layer III */
    if (ver == 1 || layer != 1) return 0;
    bri = (b2 >> 4) & 0xF;
    sri = (b2 >> 2) & 3;
    if (bri == 0 || bri == 15 || sri == 3) return 0;
    pad = (b2 >> 1) & 1;
    if (ver == 3) {
        bitrate = br_mpeg1[bri] * 1000;
        samplerate = sr_tab[0][sri];
        frame = (144 * bitrate) / samplerate + pad;
        *samples = 1152;
    }
    else {
        bitrate = br_mpeg2[bri] * 1000;
        samplerate = sr_tab[ver == 2 ? 1 : 2][sri];
        frame = (72 * bitrate) / samplerate + pad;
        *samples = 576;
    }
    if (frame < 24) return 0;
    *flen = frame;
    *sr = samplerate;
    return 1;
}

typedef struct {
    unsigned char *buf;
    int len;
    int cap;
} rec_mp3_parser;

static void rec_mp3_parser_reset(rec_mp3_parser *p)
{
    if (p != NULL) p->len = 0;
}

static int rec_mp3_feed(rec_mp3_parser *p, const unsigned char *buf, int len, int mode,
                        struct fmp4_mux *fm, struct webm_mux *mk, uint64_t *samples)
{
    int pos = 0;
    int flen, samp, fsr;
    if (p == NULL || buf == NULL || len <= 0) return 0;
    if (p->len + len > p->cap) {
        int ncap = p->cap > 0 ? p->cap : 4096;
        unsigned char *nb;
        while (ncap < p->len + len) ncap *= 2;
        nb = (unsigned char *)realloc(p->buf, (size_t)ncap);
        if (nb == NULL) return -1;
        p->buf = nb;
        p->cap = ncap;
    }
    memcpy(p->buf + p->len, buf, (size_t)len);
    p->len += len;
    while (p->len - pos >= 4) {
        if (!rec_mp3_parse_frame(p->buf + pos, p->len - pos, &flen, &samp, &fsr)) {
            pos++;
            continue;
        }
        if (pos + flen > p->len) {
            break;
        }
        *samples += (uint64_t)samp;
        if (mode == 2 && fm != NULL) {
            if (fmp4_mux_add_frame(fm, p->buf + pos, flen, (uint32_t)samp, 1) != 0) return -1;
        }
        else if (mode == 3 && mk != NULL) {
            if (webm_mux_add_packet(mk, p->buf + pos, flen, (int64_t)*samples) != 0) return -1;
        }
        pos += flen;
    }
    if (pos > 0) {
        memmove(p->buf, p->buf + pos, (size_t)(p->len - pos));
        p->len -= pos;
    }
    if (p->len > 16384) {
        /* Defensive: never let non-frame garbage grow without bound. */
        p->len = 0;
    }
    return 0;
}

static void snd_mark_stream_connection_lost(void)
{
    if (!streaming) {
        /* The stream was explicitly stopped; a late send failure must not
           schedule a reconnect or keep the settings locked. */
        return;
    }
    connected = 0;
    if (!disconnect) reconnect_pending = 1;
}

void *snd_stream_thread(void *data)
{
    int sent;
    int rb_bytes_read;
    int encode_bytes_read = 0;
    int bytes_to_read;

    char *enc_buf = (char *)malloc(stream_rb.size * sizeof(char) * 10);
    char *audio_buf = (char *)malloc(stream_rb.size * sizeof(char) * 10);

    int (*xc_send)(char *buf, int buf_len) = NULL;
    int wav_header_sent = 0;
    int wav_stream_codec = cfg.wav_codec_stream.codec;
    wav_ima_t wav_stream_ima;
    int wav_stream_ima_active = 0;
    wav_acm_t wav_stream_acm;
    int wav_stream_acm_active = 0;
    int mp3_stream_fmp4 = (!strcmp(cfg.audio.codec, "mp3") && cfg.mp3_codec_stream.classic_fmp4) ? 1 : 0;
    struct fmp4_mux *mp3_stream_fm = NULL;
    rec_mp3_parser mp3_stream_parser;
    uint64_t mp3_stream_samples = 0;

    memset(&mp3_stream_parser, 0, sizeof(mp3_stream_parser));

    static int new_stream = 0;

    if (!strcmp(cfg.audio.codec, "wav")) {
        if (wav_stream_codec == WAV_CODEC_IMA_ADPCM) {
            wav_ima_init(&wav_stream_ima, cfg.audio.channel, snd_get_stream_samplerate());
            wav_stream_ima_active = 1;
        }
        else if (wav_stream_codec == WAV_CODEC_ALAW || wav_stream_codec == WAV_CODEC_ULAW ||
                 wav_stream_codec == WAV_CODEC_GSM610) {
            if (wav_acm_init(&wav_stream_acm, wav_stream_codec, cfg.audio.channel,
                             snd_get_stream_samplerate()) == 0) {
                wav_stream_acm_active = 1;
            }
            else {
                print_info(_("Warning: WAV payload codec is not available, falling back to PCM"), 1);
                wav_stream_codec = WAV_CODEC_PCM;
            }
        }
        else {
            wav_stream_codec = WAV_CODEC_PCM;
        }
    }

    if (cfg.srv[cfg.selected_srv]->type == ICECAST) {
        xc_send = &ic_send;
    }
#ifdef HAVE_LIBDATACHANNEL
    else if (cfg.srv[cfg.selected_srv]->type == WEBRTC) {
        xc_send = &webrtc_send;
    }
#endif
    else { // Shoutcast
        xc_send = &sc_send;
    }

    if (mp3_stream_fmp4) {
        /* Classic MP3 with fMP4 container: wrap the LAME frames into fMP4
           (mp4a with esds OTI 0x6B/0x69), like the other codecs do for their
           classic container. */
        int sr = lame_enc_get_samplerate(&lame_stream);
        int ch = cfg.audio.channel;
        int samp;
        if (sr <= 0) sr = snd_get_stream_samplerate();
        samp = (sr >= 32000) ? 1152 : 576;
        mp3_stream_fm = fmp4_mux_create_mp3((uint32_t)sr, ch, (uint32_t)samp);
        if (mp3_stream_fm == NULL) {
            mp3_stream_fmp4 = 0;
            print_info(_("Warning: unable to initialize the MP3 fMP4 muxer, using the raw MPEG audio stream"), 1);
        }
        else {
            int max_len = stream_rb.size * 10;
            int n;
            while ((n = fmp4_mux_drain(mp3_stream_fm, enc_buf, max_len)) > 0) {
                if (xc_send(enc_buf, n) == -1) {
                    snd_mark_stream_connection_lost();
                    break;
                }
                kbytes_sent += n / 1024.0;
            }
        }
    }

    set_max_thread_priority();
    while (connected) {
        atom_cond_wait(&stream_cond);
        if (!connected) {
            break;
        }

        if (!strcmp(cfg.audio.codec, "opus")) {
            // Read always chunks of OPUS_FRAME_SIZE frames from the audio ringbuffer to be
            // compatible with OPUS
            bytes_to_read = OPUS_FRAME_SIZE * cfg.audio.channel * sizeof(float);

            while ((rb_filled(&stream_rb)) >= bytes_to_read) {
                if (opus_stream.state == OPUS_STATE_NEW_SONG_AVAILABLE) {
                    opus_stream.state = OPUS_STATE_LAST_FRAME;
                }

                if (opus_stream.state == OPUS_STATE_NEW_STREAM) {
                    opus_enc_reinit(&opus_stream);
                    opus_enc_write_header(&opus_stream);
                    encode_bytes_read = opus_enc_encode(&opus_stream, opus_stream.last_pcm_packet, enc_buf);
                    if (xc_send(enc_buf, encode_bytes_read) == -1) {
                        snd_mark_stream_connection_lost();
                        break;
                    }
                }

                rb_read_len(&stream_rb, audio_buf, bytes_to_read);
                encode_bytes_read = opus_enc_encode(&opus_stream, (float *)audio_buf, enc_buf);

                if (xc_send(enc_buf, encode_bytes_read) == -1) {
                    snd_mark_stream_connection_lost();
                }
                else {
                    kbytes_sent += encode_bytes_read / 1024.0;
                }
            }
        }
#ifdef HAVE_LIBFDK_AAC
        else if (!strcmp(cfg.audio.codec, "aac")) {
            bytes_to_read = aac_stream.info.frameLength * cfg.audio.channel * sizeof(float);
            while ((rb_filled(&stream_rb)) >= bytes_to_read) {
                rb_read_len(&stream_rb, audio_buf, bytes_to_read);
                encode_bytes_read =
                    aac_enc_encode(&aac_stream, (float *)audio_buf, enc_buf, bytes_to_read / (cfg.audio.channel * sizeof(float)), stream_rb.size * 10);

                if (encode_bytes_read <= 0) {
                    continue;
                }
                if (xc_send(enc_buf, encode_bytes_read) == -1) {
                    snd_mark_stream_connection_lost();
                }
                else {
                    kbytes_sent += encode_bytes_read / 1024.0;
                }
            }
        }
#endif
        else // ogg, mp3 and flac need more data than opus in order to compress the audio data
        {
            if (rb_filled(&stream_rb) < (int)(framepacket_size * sizeof(float))) {
                continue;
            }

            rb_bytes_read = rb_read(&stream_rb, audio_buf);
            if (rb_bytes_read == 0) {
                continue;
            }

            if (!strcmp(cfg.audio.codec, "mp3")) {
                encode_bytes_read =
                    lame_enc_encode(&lame_stream, (float *)audio_buf, enc_buf, rb_bytes_read / (cfg.audio.channel * sizeof(float)), stream_rb.size * 10);
                if (mp3_stream_fmp4 && mp3_stream_fm != NULL) {
                    int max_len = stream_rb.size * 10;
                    int n;
                    if (encode_bytes_read > 0) {
                        rec_mp3_feed(&mp3_stream_parser, (unsigned char *)enc_buf, encode_bytes_read, 2,
                                     mp3_stream_fm, NULL, &mp3_stream_samples);
                    }
                    while ((n = fmp4_mux_drain(mp3_stream_fm, enc_buf, max_len)) > 0) {
                        if (xc_send(enc_buf, n) == -1) {
                            snd_mark_stream_connection_lost();
                            break;
                        }
                        kbytes_sent += n / 1024.0;
                    }
                    continue;
                }
            }

            if (!strcmp(cfg.audio.codec, "ogg")) {
                encode_bytes_read = vorbis_enc_encode(&vorbis_stream, (float *)audio_buf, enc_buf, rb_bytes_read / (cfg.audio.channel * sizeof(float)));
            }

            if (!strcmp(cfg.audio.codec, "flac")) {
                encode_bytes_read = flac_enc_encode_stream(&flac_stream, (float *)audio_buf, (uint8_t *)enc_buf,
                                                           rb_bytes_read / (cfg.audio.channel * sizeof(float)), cfg.audio.channel, new_stream);

                if (flac_stream.state == FLAC_STATE_UPDATE_META_DATA) {
                    flac_enc_init_ogg_stream(&flac_stream);
                }

                if (encode_bytes_read == 0) {
                    continue;
                }
            }

            if (!strcmp(cfg.audio.codec, "wav")) {
                /* Experimental live WAV stream: send a RIFF header with open
                   sizes once per connection, then PCM/float or compressed
                   payload blocks. */
                if (!wav_header_sent) {
                    int hdr_len = 0;
                    if (wav_stream_codec == WAV_CODEC_PCM) {
                        hdr_len = wav_mux_build_stream_header((uint8_t *)enc_buf, (int)(stream_rb.size * 10),
                                                              (short)cfg.audio.channel, snd_get_stream_samplerate(),
                                                              (short)cfg.wav_codec_stream.bit_depth, cfg.wav_codec_stream.float32);
                    }
                    else if (wav_stream_codec == WAV_CODEC_IMA_ADPCM) {
                        hdr_len = wav_ima_build_stream_header((uint8_t *)enc_buf, (int)(stream_rb.size * 10),
                                                              cfg.audio.channel, snd_get_stream_samplerate());
                    }
                    else if (wav_stream_acm_active) {
                        hdr_len = wav_acm_build_stream_header((uint8_t *)enc_buf, (int)(stream_rb.size * 10), &wav_stream_acm);
                    }
                    if (hdr_len <= 0) {
                        snd_mark_stream_connection_lost();
                        continue;
                    }
                    if (xc_send(enc_buf, hdr_len) == -1) {
                        snd_mark_stream_connection_lost();
                        continue;
                    }
                    kbytes_sent += hdr_len / 1024.0;
                    wav_header_sent = 1;
                }
                if (wav_stream_codec == WAV_CODEC_PCM) {
                    encode_bytes_read = (int)wav_mux_convert_samples((float *)audio_buf,
                                                                     rb_bytes_read / sizeof(float),
                                                                     (short)cfg.wav_codec_stream.bit_depth,
                                                                     cfg.wav_codec_stream.float32,
                                                                     (uint8_t *)enc_buf);
                }
                else if (wav_stream_codec == WAV_CODEC_IMA_ADPCM && wav_stream_ima_active) {
                    encode_bytes_read = (int)wav_ima_encode_frames(&wav_stream_ima, (float *)audio_buf,
                                                                    (uint32_t)(rb_bytes_read / (cfg.audio.channel * sizeof(float))),
                                                                    (uint8_t *)enc_buf, (size_t)(stream_rb.size * 10));
                }
                else if (wav_stream_acm_active) {
                    encode_bytes_read = (int)wav_acm_encode_frames(&wav_stream_acm, (float *)audio_buf,
                                                                    (uint32_t)(rb_bytes_read / (cfg.audio.channel * sizeof(float))),
                                                                    (uint8_t *)enc_buf, (size_t)(stream_rb.size * 10));
                }
                if (encode_bytes_read <= 0) {
                    continue;
                }
            }

            if (xc_send(enc_buf, encode_bytes_read) == -1) {
                snd_mark_stream_connection_lost();
            }
            else {
                kbytes_sent += encode_bytes_read / 1024.0;
            }
        }
    }

    if (wav_stream_ima_active) {
        wav_ima_free(&wav_stream_ima);
        wav_stream_ima_active = 0;
    }
    if (wav_stream_acm_active) {
        wav_acm_free(&wav_stream_acm);
        wav_stream_acm_active = 0;
    }
    if (mp3_stream_fm != NULL) {
        fmp4_mux_free(mp3_stream_fm);
        mp3_stream_fm = NULL;
    }
    free(mp3_stream_parser.buf);
    mp3_stream_parser.buf = NULL;
    free(enc_buf);
    free(audio_buf);

    // Detach thread (free ressources) because no one will call pthread_join() on it
    pthread_detach(pthread_self());
    atom_set_int(&g_stream_thread_exited, 1);

    return NULL;
}

void snd_stop_streaming_thread(void)
{
    int was_streaming = streaming ? 1 : 0;
    int guard = 0;

    connected = 0;
    streaming = 0;
    reconnect_pending = 0;

    if (was_streaming) {
        atom_cond_signal(&stream_cond);
        /* The caller closed the socket already; wait until the worker has
           really left its encode/send loop before releasing the UI and the
           condition variable. */
        while (atom_get_int(&g_stream_thread_exited) == 0 && guard < 15000) {
            usleep(1000);
            guard++;
        }
        if (atom_get_int(&g_stream_thread_exited) != 0) {
            atom_cond_destroy(&stream_cond);
        }
    }

    print_info(_("disconnected\n"), 0);
}

void snd_start_recording_thread(void)
{
    next_file = 0;
    kbytes_written = 0;
    atom_set_int(&g_rec_thread_exited, 0);
    recording = 1;

    atom_cond_init(&rec_cond);

    if (pthread_create(&rec_thread_detached, NULL, snd_rec_thread, NULL) != 0) {
        print_info("Fatal error: Could not launch recording thread. Please restart BUTT", 1);
        recording = 0;
        atom_set_int(&g_rec_thread_exited, 1);
        return;
    }

    print_recording_path(cfg.rec.path);
}

void snd_stop_recording_thread(void)
{
    int was_recording = recording ? 1 : 0;
    int guard = 0;

    recording = 0;

    if (was_recording) {
        atom_cond_signal(&rec_cond);
        while (atom_get_int(&g_rec_thread_exited) == 0 && guard < 15000) {
            usleep(1000);
            guard++;
        }
        if (atom_get_int(&g_rec_thread_exited) != 0) {
            atom_cond_destroy(&rec_cond);
        }
    }

    print_info(_("recording stopped"), 0);
}

/* ------------------------------------------------------------------ */
/* Recording container helpers (MP3/AAC/FLAC/Opus/Vorbis/WAV -> MKV/fMP4) */
/* ------------------------------------------------------------------ */
static int rec_drain_mkv(struct webm_mux *m, FILE *fd, char *buf, int buf_size)
{
    int n;
    int total = 0;
    while (m != NULL && (n = webm_mux_drain(m, buf, buf_size)) > 0) {
        if (fwrite(buf, 1, (size_t)n, fd) != (size_t)n) return -1;
        total += n;
    }
    if (total > 0) fflush(fd);
    return total;
}

static int rec_drain_fmp4(struct fmp4_mux *m, FILE *fd, char *buf, int buf_size)
{
    int n;
    int total = 0;
    while (m != NULL && (n = fmp4_mux_drain(m, buf, buf_size)) > 0) {
        if (fwrite(buf, 1, (size_t)n, fd) != (size_t)n) return -1;
        total += n;
    }
    if (total > 0) fflush(fd);
    return total;
}

static int rec_aac_feed_mkv(aac_enc *aac, struct webm_mux *mk, char *tmp, int tmp_size,
                            uint64_t *samples)
{
    int flen, sync;
    uint32_t dur;
    while (aac_enc_pop_frame(aac, tmp, tmp_size, &flen, &dur, &sync)) {
        *samples += (uint64_t)dur;
        if (webm_mux_add_packet(mk, (unsigned char *)tmp, flen, (int64_t)*samples) != 0) return -1;
    }
    return 0;
}

static void rec_wav_ima_build_fmt(unsigned char out[20], int channels, int samplerate)
{
    uint16_t block_align = (uint16_t)(256 * channels);
    uint32_t avg_bytes = (uint32_t)(((uint64_t)samplerate * (uint64_t)block_align) / 505ULL);
    memset(out, 0, 20);
    out[0] = 0x11; out[1] = 0x00;                    /* WAVE_FORMAT_IMA_ADPCM */
    out[2] = (unsigned char)(channels & 0xFF); out[3] = (unsigned char)(channels >> 8);
    out[4] = (unsigned char)(samplerate & 0xFF); out[5] = (unsigned char)((samplerate >> 8) & 0xFF);
    out[6] = (unsigned char)((samplerate >> 16) & 0xFF); out[7] = (unsigned char)((samplerate >> 24) & 0xFF);
    out[8] = (unsigned char)(avg_bytes & 0xFF); out[9] = (unsigned char)((avg_bytes >> 8) & 0xFF);
    out[10] = (unsigned char)((avg_bytes >> 16) & 0xFF); out[11] = (unsigned char)((avg_bytes >> 24) & 0xFF);
    out[12] = (unsigned char)(block_align & 0xFF); out[13] = (unsigned char)(block_align >> 8);
    out[14] = 4; out[15] = 0;                        /* bits per sample */
    out[16] = 2; out[17] = 0;                        /* cbSize */
    out[18] = 505 & 0xFF; out[19] = (505 >> 8) & 0xFF;
}

static struct webm_mux *rec_wav_create_mk(const wav_ima_t *ima, int ima_active,
                                          const wav_acm_t *acm, int acm_active,
                                          int pcm_channels, int pcm_sr,
                                          short pcm_bit_depth, int pcm_float)
{
    const char *codec_id;
    unsigned char ima_fmt[20];
    const unsigned char *priv = NULL;
    int priv_len = 0;
    int sr = pcm_sr, ch = pcm_channels, bd = 0;
    uint32_t dd = 0;

    if (ima_active && ima != NULL) {
        sr = ima->samplerate;
        ch = ima->channels;
        rec_wav_ima_build_fmt(ima_fmt, ch, sr);
        priv = ima_fmt;
        priv_len = 20;
        codec_id = "A_MS/ACM";
        bd = 4;
        dd = (uint32_t)(((uint64_t)ima->samples_per_block * 1000000000ULL) / (uint64_t)sr);
    }
    else if (acm_active && acm != NULL) {
        sr = acm->samplerate;
        ch = acm->channels;
        priv = acm->fmt;
        /* A_MS/ACM CodecPrivate is a complete WAVEFORMATEX, including cbSize. */
        priv_len = acm->fmt_len < 18 ? 18 : acm->fmt_len;
        codec_id = "A_MS/ACM";
        bd = acm->bits_per_sample;
        if (bd <= 0 && acm->codec == WAV_CODEC_GSM610) {
            bd = 16;
        }
        if (acm->frames_per_block > 1 && sr > 0) {
            dd = (uint32_t)(((uint64_t)acm->frames_per_block * 1000000000ULL) / (uint64_t)sr);
        }
    }
    else {
        if (pcm_float) {
            codec_id = "A_PCM/FLOAT/IEEE";
            bd = 32;
        }
        else {
            codec_id = "A_PCM/INT/LIT";
            bd = pcm_bit_depth;
        }
    }
    return webm_mux_create_generic_ex(sr, ch, codec_id, priv, priv_len, 0,
                                      0, 0, dd, bd);
}

static int rec_wav_ima_feed_mkv(struct webm_mux *mk, const unsigned char *data, int len,
                                int channels, uint64_t *samples)
{
    int ba = WAV_IMA_BLOCK_ALIGN_PER_CHANNEL * channels;
    int off = 0;
    if (mk == NULL || data == NULL || len <= 0 || ba <= 0) return 0;
    while (off + ba <= len) {
        *samples += WAV_IMA_SAMPLES_PER_BLOCK;
        if (webm_mux_add_packet(mk, data + off, ba, (int64_t)*samples) != 0) return -1;
        off += ba;
    }
    return 0;
}

static int rec_wav_acm_feed_mkv(struct webm_mux *mk, const unsigned char *data, int len,
                                const wav_acm_t *acm, uint64_t *samples)
{
    int ba, fpb, off = 0;
    if (mk == NULL || data == NULL || len <= 0 || acm == NULL) return 0;
    ba = acm->block_align > 0 ? acm->block_align : 1;
    fpb = acm->frames_per_block > 0 ? acm->frames_per_block : 1;
    if (fpb <= 1) {
        int frames = len / ba;
        if (frames > 0) {
            *samples += (uint64_t)frames;
            if (webm_mux_add_packet(mk, data, len, (int64_t)*samples) != 0) return -1;
        }
        return 0;
    }
    while (off + ba <= len) {
        *samples += (uint64_t)fpb;
        if (webm_mux_add_packet(mk, data + off, ba, (int64_t)*samples) != 0) return -1;
        off += ba;
    }
    return 0;
}

static int rec_wav_pcm_feed(int mode, struct fmp4_mux *fm, struct webm_mux *mk,
                            const unsigned char *data, int total_frames, int frame_bytes,
                            uint64_t *samples)
{
    int off = 0;
    const int maxf = 1024;
    if (data == NULL || total_frames <= 0 || frame_bytes <= 0) return 0;
    while (off < total_frames) {
        int f = total_frames - off;
        int bytes;
        if (f > maxf) f = maxf;
        bytes = f * frame_bytes;
        if (mode == 1 && fm != NULL) {
            if (fmp4_mux_add_frame(fm, data + (size_t)off * (size_t)frame_bytes,
                                   bytes, (uint32_t)f, 1) != 0) return -1;
        }
        else if (mode == 2 && mk != NULL) {
            *samples += (uint64_t)f;
            if (webm_mux_add_packet(mk, data + (size_t)off * (size_t)frame_bytes,
                                    bytes, (int64_t)*samples) != 0) return -1;
        }
        off += f;
    }
    return 0;
}

// The recording stuff runs in its own thread
// this prevents dropouts in the recording in case the
// bandwidth is smaller than the selected streaming bitrate
void *snd_rec_thread(void *data)
{
    size_t ret;
    int rb_bytes_read;
    int bytes_to_read;
    int opus_header_written;
    int enc_bytes_read;
    int buf_size = rec_rb.size * sizeof(char) * 10;
    char error_msg[1024];

    char *enc_buf = (char *)malloc(buf_size);
    char *audio_buf = (char *)malloc(buf_size);
    char *write_error_msg;

    wav_ima_t wav_ima;
    int wav_ima_active = 0;
    wav_acm_t wav_acm;
    int wav_acm_active = 0;
    int wav_rec_codec = cfg.wav_codec_rec.codec;
    int mp3_wav_active = (!strcmp(cfg.rec.codec, "mp3") && cfg.mp3_codec_rec.container == 1) ? 1 : 0;
    uint32_t mp3_wav_frames = 0;
    int rec_cont_mp3 = cfg.mp3_codec_rec.container;
    int rec_cont_aac = cfg.aac_codec_rec.container;
    int rec_cont_wav = cfg.wav_codec_rec.container;
    int mp3_cont_active = (!strcmp(cfg.rec.codec, "mp3") && rec_cont_mp3 >= 2) ? 1 : 0;
    struct fmp4_mux *mp3_fm = NULL;
    struct webm_mux *mp3_mk = NULL;
    uint64_t mp3_csamples = 0;
#ifdef HAVE_LIBFDK_AAC
    int aac_mkv_active = (!strcmp(cfg.rec.codec, "aac") && rec_cont_aac == 2) ? 1 : 0;
    struct webm_mux *aac_mk = NULL;
    uint64_t aac_samples = 0;
#endif
    int wav_cont_mode = (!strcmp(cfg.rec.codec, "wav")) ? rec_cont_wav : 0;
    int wav_fm_ok = (wav_rec_codec == WAV_CODEC_PCM &&
                     (cfg.wav_codec_rec.float32 || cfg.wav_codec_rec.bit_depth == 16 ||
                      cfg.wav_codec_rec.bit_depth == 24 || cfg.wav_codec_rec.bit_depth == 32)) ? 1 : 0;
    int wav_fm_active = (wav_cont_mode == 1 && wav_fm_ok) ? 1 : 0;
    int wav_mk_active = (wav_cont_mode == 2) ? 1 : 0;
    int wav_classic_active = (!wav_fm_active && !wav_mk_active) ? 1 : 0;
    struct webm_mux *wav_mk = NULL;
    struct fmp4_mux *wav_fm = NULL;
    uint64_t wav_csamples = 0;
    rec_mp3_parser mp3_parser;

    memset(&mp3_parser, 0, sizeof(mp3_parser));
    opus_header_written = 0;

    if (!strcmp(cfg.rec.codec, "wav")) {
        if (wav_rec_codec == WAV_CODEC_IMA_ADPCM) {
            wav_ima_init(&wav_ima, cfg.audio.channel, snd_get_rec_samplerate());
            wav_ima_active = 1;
            if (wav_classic_active) {
                wav_ima_write_header(cfg.rec.fd, &wav_ima);
            }
        }
        else if (wav_rec_codec >= WAV_CODEC_MS_ADPCM) {
            if (wav_acm_init(&wav_acm, wav_rec_codec, cfg.audio.channel, snd_get_rec_samplerate()) == 0) {
                if (wav_classic_active) {
                    wav_acm_write_header(cfg.rec.fd, &wav_acm, 0);
                }
                wav_acm_active = 1;
                if (wav_rec_codec == WAV_CODEC_GSM610 && cfg.audio.channel != 1) {
                    print_info(_("Info: GSM 6.10 is mono; stereo WAV recording is downmixed to mono"), 0);
                }
            }
            else {
                print_info(_("Warning: WAV payload codec is not available, falling back to PCM"), 1);
                wav_rec_codec = WAV_CODEC_PCM;
            }
        }
    }

    if (mp3_wav_active) {
        wav_mp3_write_header(cfg.rec.fd, cfg.audio.channel,
                             lame_enc_get_samplerate(&lame_rec), cfg.rec.bitrate,
                             cfg.mp3_codec_rec.bitrate_mode != 0,
                             lame_enc_get_framesize(&lame_rec), 0);
    }
    if (mp3_cont_active) {
        int sr = lame_enc_get_samplerate(&lame_rec);
        int channels = cfg.audio.channel;
        if (sr <= 0) sr = snd_get_rec_samplerate();
        int mp3_samp = (sr >= 32000) ? 1152 : 576;
        if (rec_cont_mp3 == 2) {
            mp3_fm = fmp4_mux_create_mp3((uint32_t)sr, channels, (uint32_t)mp3_samp);
            if (mp3_fm != NULL) rec_drain_fmp4(mp3_fm, cfg.rec.fd, enc_buf, buf_size);
        }
        else if (rec_cont_mp3 == 3) {
            uint32_t dd = (uint32_t)(((uint64_t)mp3_samp * 1000000000ULL) / (uint64_t)sr);
            mp3_mk = webm_mux_create_generic_ex(sr, channels, "A_MPEG/L3", NULL, 0, 0, 0, 0, dd, 0);
            if (mp3_mk != NULL) rec_drain_mkv(mp3_mk, cfg.rec.fd, enc_buf, buf_size);
        }
    }

    if (wav_fm_active) {
        uint32_t fsz = 1024;
        int sr = snd_get_rec_samplerate();
        wav_fm = fmp4_mux_create_pcm((uint32_t)sr, cfg.audio.channel, fsz,
                                     cfg.wav_codec_rec.float32 ? 32 : cfg.wav_codec_rec.bit_depth,
                                     cfg.wav_codec_rec.float32 ? 1 : 0);
        if (wav_fm != NULL) rec_drain_fmp4(wav_fm, cfg.rec.fd, enc_buf, buf_size);
    }
    else if (wav_mk_active) {
        wav_mk = rec_wav_create_mk(&wav_ima, wav_ima_active, &wav_acm, wav_acm_active,
                                   cfg.audio.channel, snd_get_rec_samplerate(),
                                   (short)cfg.wav_codec_rec.bit_depth,
                                   cfg.wav_codec_rec.float32);
        if (wav_mk != NULL) rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
    }

    set_max_thread_priority();

#ifdef HAVE_LIBFDK_AAC
    if (!strcmp(cfg.rec.codec, "aac")) {
        if (aac_enc_record_header(&aac_rec, cfg.rec.fd) != 0) {
            print_info("Error writing AAC/MP4 recording header", 1);
        }
        if (aac_mkv_active) {
            const unsigned char *asc = NULL;
            int asc_len = aac_enc_get_private(&aac_rec, &asc);
            int sr = aac_enc_get_output_samplerate(&aac_rec);
            if (sr <= 0) sr = snd_get_rec_samplerate();
            if (asc_len > 0 && sr > 0) {
                aac_mk = webm_mux_create_generic_ex(sr, cfg.audio.channel, "A_AAC",
                                                    asc, asc_len, 0, 0, 0, 0, 0);
                if (aac_mk != NULL) rec_drain_mkv(aac_mk, cfg.rec.fd, enc_buf, buf_size);
            }
        }
    }
#endif

    while (recording) {
        atom_cond_wait(&rec_cond);
        if (!recording) {
            break;
        }

        if (next_file == 1) {
#ifdef HAVE_LIBFDK_AAC
            if (!strcmp(cfg.rec.codec, "aac")) {
                if (aac_mkv_active) {
                    const unsigned char *asc = NULL;
                    int asc_len, sr;
                    aac_enc_flush_file(&aac_rec, cfg.rec.fd);
                    if (aac_mk != NULL) {
                        rec_aac_feed_mkv(&aac_rec, aac_mk, enc_buf, buf_size, &aac_samples);
                        rec_drain_mkv(aac_mk, cfg.rec.fd, enc_buf, buf_size);
                        webm_mux_write_duration(cfg.rec.fd, aac_mk);
                        webm_mux_free(aac_mk);
                        aac_mk = NULL;
                    }
                    aac_enc_reinit(&aac_rec);
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    aac_samples = 0;
                    asc_len = aac_enc_get_private(&aac_rec, &asc);
                    sr = aac_enc_get_output_samplerate(&aac_rec);
                    if (sr <= 0) sr = snd_get_rec_samplerate();
                    if (asc_len > 0 && sr > 0) {
                        aac_mk = webm_mux_create_generic_ex(sr, cfg.audio.channel, "A_AAC",
                                                            asc, asc_len, 0, 0, 0, 0, 0);
                        if (aac_mk != NULL) rec_drain_mkv(aac_mk, cfg.rec.fd, enc_buf, buf_size);
                    }
                }
                else {
                    aac_enc_flush_file(&aac_rec, cfg.rec.fd);
                    aac_enc_reinit(&aac_rec);

                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    if (aac_enc_record_header(&aac_rec, cfg.rec.fd) != 0) {
                        print_info("Error writing AAC/MP4 recording header", 1);
                    }
                }
            }
#endif
            if (!strcmp(cfg.rec.codec, "ogg")) {
                // Flush encoder
                enc_bytes_read = vorbis_enc_encode(&vorbis_rec, NULL, enc_buf, 0);
                ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                if (ret == -1) {
                    snprintf(error_msg, sizeof(error_msg), "Error writing OGG data: %s", write_error_msg);
                    print_info(error_msg, 1);
                    free(write_error_msg);
                }
                if (vorbis_rec.webm_mode && vorbis_rec.webm != NULL) {
                    webm_mux_write_duration(cfg.rec.fd, vorbis_rec.webm);
                }
                fclose(cfg.rec.fd);
                cfg.rec.fd = next_fd;
                next_file = 0;

                // Re-init encoder for new file
                vorbis_enc_reinit(&vorbis_rec);
            }
            if (!strcmp(cfg.rec.codec, "opus")) {
                opus_rec.state = OPUS_STATE_LAST_FRAME;
                next_file = 0;
            }
            if (!strcmp(cfg.rec.codec, "flac")) {
                if (flac_rec.fmp4 || flac_rec.mkv) {
                    flac_enc_finish_container(&flac_rec, cfg.rec.fd, enc_buf, buf_size);
                    flac_enc_close(&flac_rec);
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    flac_enc_reinit(&flac_rec);
                    if (flac_enc_start_container_file(&flac_rec, cfg.rec.fd, flac_rec.mkv) != 0) {
                        print_info(_("Error initializing FLAC container for new file"), 1);
                    }
                }
                else {
                    flac_enc_close_file(&flac_rec);
                    flac_enc_reinit(&flac_rec);
                    flac_enc_init_FILE(&flac_rec, next_fd);
                    cfg.rec.fd = next_fd;
                }
                next_file = 0;
            }
            if (!strcmp(cfg.rec.codec, "mp3")) {
                if (mp3_cont_active) {
                    int sr2, mp3_samp2;
                    enc_bytes_read = lame_enc_flush_buf(&lame_rec, enc_buf, buf_size);
                    if (enc_bytes_read > 0) {
                        rec_mp3_feed(&mp3_parser, (unsigned char *)enc_buf, enc_bytes_read,
                                     rec_cont_mp3, mp3_fm, mp3_mk, &mp3_csamples);
                    }
                    if (mp3_fm != NULL) {
                        fmp4_mux_flush(mp3_fm);
                        rec_drain_fmp4(mp3_fm, cfg.rec.fd, enc_buf, buf_size);
                        fmp4_mux_free(mp3_fm);
                        mp3_fm = NULL;
                    }
                    else if (mp3_mk != NULL) {
                        rec_drain_mkv(mp3_mk, cfg.rec.fd, enc_buf, buf_size);
                        webm_mux_write_duration(cfg.rec.fd, mp3_mk);
                        webm_mux_free(mp3_mk);
                        mp3_mk = NULL;
                    }
                    lame_enc_reinit(&lame_rec);
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    mp3_csamples = 0;
                    rec_mp3_parser_reset(&mp3_parser);
                    sr2 = lame_enc_get_samplerate(&lame_rec);
                    if (sr2 <= 0) sr2 = snd_get_rec_samplerate();
                    mp3_samp2 = (sr2 >= 32000) ? 1152 : 576;
                    if (rec_cont_mp3 == 2) {
                        mp3_fm = fmp4_mux_create_mp3((uint32_t)sr2, cfg.audio.channel, (uint32_t)mp3_samp2);
                        if (mp3_fm != NULL) rec_drain_fmp4(mp3_fm, cfg.rec.fd, enc_buf, buf_size);
                    }
                    else if (rec_cont_mp3 == 3) {
                        uint32_t dd = (uint32_t)(((uint64_t)mp3_samp2 * 1000000000ULL) / (uint64_t)sr2);
                        mp3_mk = webm_mux_create_generic_ex(sr2, cfg.audio.channel, "A_MPEG/L3",
                                                            NULL, 0, 0, 0, 0, dd, 0);
                        if (mp3_mk != NULL) rec_drain_mkv(mp3_mk, cfg.rec.fd, enc_buf, buf_size);
                    }
                }
                else {
                    lame_enc_flush_file(&lame_rec, cfg.rec.fd);
                    if (mp3_wav_active) {
                        wav_mp3_write_header(cfg.rec.fd, cfg.audio.channel,
                                             lame_enc_get_samplerate(&lame_rec), cfg.rec.bitrate,
                                             cfg.mp3_codec_rec.bitrate_mode != 0,
                                             lame_enc_get_framesize(&lame_rec), mp3_wav_frames);
                    }
                    lame_enc_reinit(&lame_rec);
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    if (mp3_wav_active) {
                        mp3_wav_frames = 0;
                        wav_mp3_write_header(cfg.rec.fd, cfg.audio.channel,
                                             lame_enc_get_samplerate(&lame_rec), cfg.rec.bitrate,
                                             cfg.mp3_codec_rec.bitrate_mode != 0,
                                             lame_enc_get_framesize(&lame_rec), 0);
                    }
                }
            }
            if (!strcmp(cfg.rec.codec, "wav")) {
                if (!wav_classic_active) {
                    if (wav_ima_active) {
                        size_t flush_bytes = wav_ima_flush(&wav_ima, (uint8_t *)enc_buf, buf_size);
                        if (flush_bytes > 0 && wav_mk_active && wav_mk != NULL) {
                            rec_wav_ima_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)flush_bytes,
                                                 wav_ima.channels, &wav_csamples);
                            rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                        }
                        memset(wav_ima.last, 0, sizeof(wav_ima.last));
                        wav_ima_reset_file(&wav_ima);
                    }
                    else if (wav_acm_active) {
                        size_t flush_bytes = wav_acm_flush(&wav_acm, (uint8_t *)enc_buf, buf_size);
                        if (flush_bytes > 0 && wav_mk_active && wav_mk != NULL) {
                            rec_wav_acm_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)flush_bytes,
                                                 &wav_acm, &wav_csamples);
                            rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                        }
                        wav_acm_reset_file(&wav_acm);
                    }
                    if (wav_fm_active && wav_fm != NULL) {
                        fmp4_mux_flush(wav_fm);
                        rec_drain_fmp4(wav_fm, cfg.rec.fd, enc_buf, buf_size);
                        fmp4_mux_free(wav_fm);
                        wav_fm = NULL;
                    }
                    else if (wav_mk_active && wav_mk != NULL) {
                        rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                        webm_mux_write_duration(cfg.rec.fd, wav_mk);
                        webm_mux_free(wav_mk);
                        wav_mk = NULL;
                    }
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    wav_csamples = 0;
                    if (wav_fm_active) {
                        wav_fm = fmp4_mux_create_pcm((uint32_t)snd_get_rec_samplerate(),
                                                     cfg.audio.channel, 1024,
                                                     cfg.wav_codec_rec.float32 ? 32 : cfg.wav_codec_rec.bit_depth,
                                                     cfg.wav_codec_rec.float32 ? 1 : 0);
                        if (wav_fm != NULL) rec_drain_fmp4(wav_fm, cfg.rec.fd, enc_buf, buf_size);
                    }
                    else if (wav_mk_active) {
                        wav_mk = rec_wav_create_mk(&wav_ima, wav_ima_active, &wav_acm, wav_acm_active,
                                                   cfg.audio.channel, snd_get_rec_samplerate(),
                                                   (short)cfg.wav_codec_rec.bit_depth,
                                                   cfg.wav_codec_rec.float32);
                        if (wav_mk != NULL) rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                    }
                }
                else {
                    if (wav_ima_active) {
                        size_t flush_bytes = wav_ima_flush(&wav_ima, (uint8_t *)enc_buf, buf_size);
                        if (flush_bytes > 0) {
                            ret = safe_fwrite(enc_buf, 1, flush_bytes, cfg.rec.fd, &write_error_msg);
                            if (ret == -1) {
                                snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                                print_info(error_msg, 1);
                                free(write_error_msg);
                            }
                            else {
                                kbytes_written += ret / 1024.0;
                            }
                        }
                        wav_ima_write_header(cfg.rec.fd, &wav_ima);
                        memset(wav_ima.last, 0, sizeof(wav_ima.last));
                        wav_ima_reset_file(&wav_ima);
                    }
                    else if (wav_acm_active) {
                        size_t flush_bytes = wav_acm_flush(&wav_acm, (uint8_t *)enc_buf, buf_size);
                        if (flush_bytes > 0) {
                            ret = safe_fwrite(enc_buf, 1, flush_bytes, cfg.rec.fd, &write_error_msg);
                            if (ret == -1) {
                                snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                                print_info(error_msg, 1);
                                free(write_error_msg);
                            }
                            else {
                                kbytes_written += ret / 1024.0;
                            }
                        }
                        wav_acm_write_header(cfg.rec.fd, &wav_acm, 0);
                        wav_acm_reset_file(&wav_acm);
                    }
                    else {
                        wav_write_header(cfg.rec.fd, cfg.audio.channel, snd_get_rec_samplerate(), cfg.wav_codec_rec.bit_depth, cfg.wav_codec_rec.float32);
                    }
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    next_file = 0;
                    if (wav_ima_active) {
                        wav_ima_write_header(cfg.rec.fd, &wav_ima);
                    }
                    else if (wav_acm_active) {
                        wav_acm_write_header(cfg.rec.fd, &wav_acm, 0);
                    }
                }
            }
        }

        // Opus and aac need  special treatments
        // The encoders need a predefined number of frames
        // Therefore we don't feed the encoder with all data we have in the
        // ringbuffer at once
        if (!strcmp(cfg.rec.codec, "opus")) {
            bytes_to_read = OPUS_FRAME_SIZE * cfg.audio.channel * sizeof(float);
            while ((rb_filled(&rec_rb)) >= bytes_to_read) {
                rb_read_len(&rec_rb, audio_buf, bytes_to_read);

                if (!opus_header_written) {
                    opus_enc_write_header(&opus_rec);
                    opus_header_written = 1;
                }

                enc_bytes_read = opus_enc_encode(&opus_rec, (float *)audio_buf, enc_buf);
                ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                if (ret == -1) {
                    snprintf(error_msg, sizeof(error_msg), "Error writing OPUS data: %s", write_error_msg);
                    print_info(error_msg, 1);
                    free(write_error_msg);
                }
                kbytes_written += ret / 1024.0;

                if (opus_rec.state == OPUS_STATE_NEW_STREAM) {
                    if (opus_rec.fmp4 || opus_rec.webm) {
                        int fb = opus_enc_flush_mux(&opus_rec, enc_buf, buf_size);
                        if (fb > 0) {
                            ret = safe_fwrite(enc_buf, 1, (size_t)fb, cfg.rec.fd, &write_error_msg);
                            if (ret == -1) {
                                snprintf(error_msg, sizeof(error_msg), "Error writing OPUS data: %s", write_error_msg);
                                print_info(error_msg, 1);
                                free(write_error_msg);
                            }
                        }
                        if (opus_rec.webm && opus_rec.webm_mux != NULL) {
                            webm_mux_write_duration(cfg.rec.fd, opus_rec.webm_mux);
                        }
                    }
                    fclose(cfg.rec.fd);
                    cfg.rec.fd = next_fd;
                    opus_enc_reinit(&opus_rec);
                    opus_enc_write_header(&opus_rec);
                    opus_header_written = 1;
                    enc_bytes_read = opus_enc_encode(&opus_rec, opus_rec.last_pcm_packet, enc_buf);
                    ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                    if (ret == -1) {
                        snprintf(error_msg, sizeof(error_msg), "Error writing OPUS data to new file: %s", write_error_msg);
                        print_info(error_msg, 1);
                        free(write_error_msg);
                    }
                    kbytes_written += ret / 1024.0;
                }
            }
        }
#ifdef HAVE_LIBFDK_AAC
        else if (!strcmp(cfg.rec.codec, "aac")) {
            bytes_to_read = aac_rec.info.frameLength * cfg.audio.channel * sizeof(float);
            while ((rb_filled(&rec_rb)) >= bytes_to_read) {
                rb_read_len(&rec_rb, audio_buf, bytes_to_read);

                enc_bytes_read = aac_enc_encode(&aac_rec, (float *)audio_buf, enc_buf, bytes_to_read / (cfg.audio.channel * sizeof(float)), buf_size);
                if (aac_mkv_active) {
                    if (aac_mk != NULL) {
                        int nb;
                        rec_aac_feed_mkv(&aac_rec, aac_mk, enc_buf, buf_size, &aac_samples);
                        nb = rec_drain_mkv(aac_mk, cfg.rec.fd, enc_buf, buf_size);
                        if (nb > 0) kbytes_written += nb / 1024.0;
                    }
                    continue;
                }
                if (enc_bytes_read <= 0) {
                    continue;
                }
                ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                if (ret == -1) {
                    snprintf(error_msg, sizeof(error_msg), "Error writing AAC data: %s", write_error_msg);
                    print_info(error_msg, 1);
                    free(write_error_msg);
                }
                else {
                    kbytes_written += ret / 1024.0;
                    fflush(cfg.rec.fd);
                }
            }
        }
#endif
        else {
            if (rb_filled(&rec_rb) < (int)(framepacket_size * sizeof(float))) {
                continue;
            }

            rb_bytes_read = rb_read(&rec_rb, audio_buf);
            if (rb_bytes_read == 0) {
                continue;
            }

            if (!strcmp(cfg.rec.codec, "mp3")) {
                enc_bytes_read = lame_enc_encode(&lame_rec, (float *)audio_buf, enc_buf, rb_bytes_read / (cfg.audio.channel * sizeof(float)), buf_size);
                if (mp3_cont_active) {
                    if (enc_bytes_read > 0) {
                        rec_mp3_feed(&mp3_parser, (unsigned char *)enc_buf, enc_bytes_read,
                                     rec_cont_mp3, mp3_fm, mp3_mk, &mp3_csamples);
                    }
                    if (mp3_fm != NULL) {
                        int nb = rec_drain_fmp4(mp3_fm, cfg.rec.fd, enc_buf, buf_size);
                        if (nb > 0) kbytes_written += nb / 1024.0;
                    }
                    else if (mp3_mk != NULL) {
                        int nb = rec_drain_mkv(mp3_mk, cfg.rec.fd, enc_buf, buf_size);
                        if (nb > 0) kbytes_written += nb / 1024.0;
                    }
                }
                else {
                    ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                    if (ret == -1) {
                        snprintf(error_msg, sizeof(error_msg), "Error writing MP3 data: %s", write_error_msg);
                        print_info(error_msg, 1);
                        free(write_error_msg);
                    }
                    kbytes_written += ret / 1024.0;
                    if (mp3_wav_active) {
                        mp3_wav_frames += (uint32_t)(rb_bytes_read / (cfg.audio.channel * sizeof(float)));
                        wav_mp3_write_header(cfg.rec.fd, cfg.audio.channel,
                                             lame_enc_get_samplerate(&lame_rec), cfg.rec.bitrate,
                                             cfg.mp3_codec_rec.bitrate_mode != 0,
                                             lame_enc_get_framesize(&lame_rec), mp3_wav_frames);
                    }
                }
            }

            if (!strcmp(cfg.rec.codec, "ogg")) {
                if (vorbis_rec.header_written == 0) {
                    vorbis_enc_write_header(&vorbis_rec);
                }

                enc_bytes_read = vorbis_enc_encode(&vorbis_rec, (float *)audio_buf, enc_buf, rb_bytes_read / (cfg.audio.channel * sizeof(float)));
                ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                if (ret == -1) {
                    snprintf(error_msg, sizeof(error_msg), "Error writing OGG data: %s", write_error_msg);
                    print_info(error_msg, 1);
                    free(write_error_msg);
                }
                kbytes_written += ret / 1024.0;
            }

            if (!strcmp(cfg.rec.codec, "flac")) {
                flac_enc_encode(&flac_rec, (float *)audio_buf, rb_bytes_read / (cfg.audio.channel * sizeof(float)), cfg.audio.channel);
                if (flac_rec.fmp4 || flac_rec.mkv) {
                    flac_enc_drain_container(&flac_rec, cfg.rec.fd, enc_buf, buf_size);
                }
                kbytes_written = flac_enc_get_bytes_written() / 1024.0;
            }

            if (!strcmp(cfg.rec.codec, "wav")) {
                uint32_t wav_frames = rb_bytes_read / (cfg.audio.channel * sizeof(float));
                if (wav_ima_active) {
                    /* IMA-ADPCM (WAVE tag 0x0011 only) records in 505-frame
                       blocks; partial blocks stay buffered until flush. */
                    size_t ima_bytes = wav_ima_encode_frames(&wav_ima, (float *)audio_buf, wav_frames,
                                                             (uint8_t *)enc_buf, buf_size);
                    if (wav_mk_active) {
                        if (ima_bytes > 0 && wav_mk != NULL) {
                            rec_wav_ima_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)ima_bytes,
                                                 wav_ima.channels, &wav_csamples);
                        }
                        if (wav_mk != NULL) {
                            int nb = rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                            if (nb > 0) kbytes_written += nb / 1024.0;
                        }
                    }
                    else {
                        if (ima_bytes > 0) {
                            ret = safe_fwrite(enc_buf, 1, ima_bytes, cfg.rec.fd, &write_error_msg);
                            if (ret == -1) {
                                snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                                print_info(error_msg, 1);
                                free(write_error_msg);
                            }
                            else {
                                kbytes_written += ret / 1024.0;
                            }
                        }
                        // Keep the header current so a crash leaves a valid file
                        wav_ima_write_header(cfg.rec.fd, &wav_ima);
                    }
                }
                else if (wav_acm_active) {
                    size_t acm_bytes = wav_acm_encode_frames(&wav_acm, (float *)audio_buf, wav_frames,
                                                             (uint8_t *)enc_buf, buf_size);
                    if (wav_mk_active) {
                        if (acm_bytes > 0 && wav_mk != NULL) {
                            rec_wav_acm_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)acm_bytes,
                                                 &wav_acm, &wav_csamples);
                        }
                        if (wav_mk != NULL) {
                            int nb = rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                            if (nb > 0) kbytes_written += nb / 1024.0;
                        }
                    }
                    else {
                        if (acm_bytes > 0) {
                            ret = safe_fwrite(enc_buf, 1, acm_bytes, cfg.rec.fd, &write_error_msg);
                            if (ret == -1) {
                                snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                                print_info(error_msg, 1);
                                free(write_error_msg);
                            }
                            else {
                                kbytes_written += ret / 1024.0;
                            }
                        }
                        wav_acm_write_header(cfg.rec.fd, &wav_acm, 0);
                    }
                }
                else {
                    // Convert float samples to the selected WAV sample format:
                    // u8 (unsigned 8 bit), s16, s24, s32 (signed PCM) or f32 (IEEE float)
                    size_t wav_bytes = wav_mux_convert_samples((float *)audio_buf, rb_bytes_read / sizeof(float),
                                                               (short)cfg.wav_codec_rec.bit_depth,
                                                               cfg.wav_codec_rec.float32, (uint8_t *)enc_buf);
                    if (!wav_classic_active) {
                        int frame_bytes = (int)(cfg.wav_codec_rec.float32 ? 4 : (cfg.wav_codec_rec.bit_depth / 8));
                        frame_bytes *= cfg.audio.channel;
                        if (frame_bytes > 0) {
                            rec_wav_pcm_feed(wav_cont_mode, wav_fm, wav_mk,
                                             (unsigned char *)enc_buf, (int)wav_frames,
                                             frame_bytes, &wav_csamples);
                        }
                        if (wav_fm != NULL) {
                            int nb = rec_drain_fmp4(wav_fm, cfg.rec.fd, enc_buf, buf_size);
                            if (nb > 0) kbytes_written += nb / 1024.0;
                        }
                        else if (wav_mk != NULL) {
                            int nb = rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                            if (nb > 0) kbytes_written += nb / 1024.0;
                        }
                    }
                    else {
                        // Permanently update the WAV header
                        // so in case of a crash we still have a valid WAV file
                        wav_write_header(cfg.rec.fd, cfg.audio.channel, snd_get_rec_samplerate(), cfg.wav_codec_rec.bit_depth, cfg.wav_codec_rec.float32);
                        ret = safe_fwrite(enc_buf, 1, wav_bytes, cfg.rec.fd, &write_error_msg);
                        if (ret == -1) {
                            snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                            print_info(error_msg, 1);
                            free(write_error_msg);
                        }
                        else {
                            kbytes_written += ret / 1024.0;
                        }
                    }
                }
            }
        }
    }

    if (!strcmp(cfg.rec.codec, "wav")) {
        if (!wav_classic_active) {
            if (wav_ima_active) {
                size_t flush_bytes = wav_ima_flush(&wav_ima, (uint8_t *)enc_buf, buf_size);
                if (flush_bytes > 0 && wav_mk_active && wav_mk != NULL) {
                    rec_wav_ima_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)flush_bytes,
                                         wav_ima.channels, &wav_csamples);
                }
                wav_ima_free(&wav_ima);
                wav_ima_active = 0;
            }
            else if (wav_acm_active) {
                size_t flush_bytes = wav_acm_flush(&wav_acm, (uint8_t *)enc_buf, buf_size);
                if (flush_bytes > 0 && wav_mk_active && wav_mk != NULL) {
                    rec_wav_acm_feed_mkv(wav_mk, (unsigned char *)enc_buf, (int)flush_bytes,
                                         &wav_acm, &wav_csamples);
                }
                wav_acm_free(&wav_acm);
                wav_acm_active = 0;
            }
            if (wav_fm_active && wav_fm != NULL) {
                fmp4_mux_flush(wav_fm);
                rec_drain_fmp4(wav_fm, cfg.rec.fd, enc_buf, buf_size);
                fmp4_mux_free(wav_fm);
                wav_fm = NULL;
            }
            else if (wav_mk_active && wav_mk != NULL) {
                rec_drain_mkv(wav_mk, cfg.rec.fd, enc_buf, buf_size);
                webm_mux_write_duration(cfg.rec.fd, wav_mk);
                webm_mux_free(wav_mk);
                wav_mk = NULL;
            }
            fclose(cfg.rec.fd);
        }
        else {
            if (wav_ima_active) {
                size_t flush_bytes = wav_ima_flush(&wav_ima, (uint8_t *)enc_buf, buf_size);
                if (flush_bytes > 0) {
                    ret = safe_fwrite(enc_buf, 1, flush_bytes, cfg.rec.fd, &write_error_msg);
                    if (ret == -1) {
                        snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                        print_info(error_msg, 1);
                        free(write_error_msg);
                    }
                    else {
                        kbytes_written += ret / 1024.0;
                    }
                }
                wav_ima_write_header(cfg.rec.fd, &wav_ima);
                wav_ima_free(&wav_ima);
                wav_ima_active = 0;
            }
            else if (wav_acm_active) {
                size_t flush_bytes = wav_acm_flush(&wav_acm, (uint8_t *)enc_buf, buf_size);
                if (flush_bytes > 0) {
                    ret = safe_fwrite(enc_buf, 1, flush_bytes, cfg.rec.fd, &write_error_msg);
                    if (ret == -1) {
                        snprintf(error_msg, sizeof(error_msg), "Error writing WAV data: %s", write_error_msg);
                        print_info(error_msg, 1);
                        free(write_error_msg);
                    }
                    else {
                        kbytes_written += ret / 1024.0;
                    }
                }
                wav_acm_write_header(cfg.rec.fd, &wav_acm, 0);
                wav_acm_free(&wav_acm);
                wav_acm_active = 0;
            }
            else {
                wav_write_header(cfg.rec.fd, cfg.audio.channel, snd_get_rec_samplerate(), cfg.wav_codec_rec.bit_depth, cfg.wav_codec_rec.float32);
            }
            fclose(cfg.rec.fd);
        }
    }
    else if (!strcmp(cfg.rec.codec, "flac")) { // The flac encoder closes the file
        if (flac_rec.fmp4 || flac_rec.mkv) {
            flac_enc_finish_container(&flac_rec, cfg.rec.fd, enc_buf, buf_size);
            flac_enc_close(&flac_rec);
            fclose(cfg.rec.fd);
        }
        else {
            flac_enc_close_file(&flac_rec);
        }
    }
    else if (!strcmp(cfg.rec.codec, "mp3")) {
        if (mp3_cont_active) {
            enc_bytes_read = lame_enc_flush_buf(&lame_rec, enc_buf, buf_size);
            if (enc_bytes_read > 0) {
                rec_mp3_feed(&mp3_parser, (unsigned char *)enc_buf, enc_bytes_read,
                             rec_cont_mp3, mp3_fm, mp3_mk, &mp3_csamples);
            }
            if (mp3_fm != NULL) {
                fmp4_mux_flush(mp3_fm);
                rec_drain_fmp4(mp3_fm, cfg.rec.fd, enc_buf, buf_size);
                fmp4_mux_free(mp3_fm);
                mp3_fm = NULL;
            }
            else if (mp3_mk != NULL) {
                rec_drain_mkv(mp3_mk, cfg.rec.fd, enc_buf, buf_size);
                webm_mux_write_duration(cfg.rec.fd, mp3_mk);
                webm_mux_free(mp3_mk);
                mp3_mk = NULL;
            }
            lame_enc_reinit(&lame_rec);
            fclose(cfg.rec.fd);
        }
        else {
            lame_enc_flush_file(&lame_rec, cfg.rec.fd);
            if (mp3_wav_active) {
                wav_mp3_write_header(cfg.rec.fd, cfg.audio.channel,
                                     lame_enc_get_samplerate(&lame_rec), cfg.rec.bitrate,
                                     cfg.mp3_codec_rec.bitrate_mode != 0,
                                     lame_enc_get_framesize(&lame_rec), mp3_wav_frames);
            }
            lame_enc_reinit(&lame_rec); // Prepare for next recording
            fclose(cfg.rec.fd);
        }
    }
    else if (!strcmp(cfg.rec.codec, "ogg")) {
        enc_bytes_read = vorbis_enc_encode(&vorbis_rec, NULL, enc_buf, 0);
        if (enc_bytes_read > 0) {
            ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
            if (ret == -1) {
                snprintf(error_msg, sizeof(error_msg), "Error flushing OGG data: %s", write_error_msg);
                print_info(error_msg, 1);
                free(write_error_msg);
            }
        }
        if (vorbis_rec.webm_mode && vorbis_rec.webm != NULL) {
            webm_mux_write_duration(cfg.rec.fd, vorbis_rec.webm);
        }
        vorbis_enc_reinit(&vorbis_rec);
        fclose(cfg.rec.fd);
    }

#ifdef HAVE_LIBFDK_AAC
    else if (!strcmp(cfg.rec.codec, "aac")) {
        if (aac_mkv_active) {
            aac_enc_flush_file(&aac_rec, cfg.rec.fd);
            if (aac_mk != NULL) {
                rec_aac_feed_mkv(&aac_rec, aac_mk, enc_buf, buf_size, &aac_samples);
                rec_drain_mkv(aac_mk, cfg.rec.fd, enc_buf, buf_size);
                webm_mux_write_duration(cfg.rec.fd, aac_mk);
                webm_mux_free(aac_mk);
                aac_mk = NULL;
            }
            aac_enc_reinit(&aac_rec);
            fclose(cfg.rec.fd);
        }
        else {
            aac_enc_flush_file(&aac_rec, cfg.rec.fd);
            aac_enc_reinit(&aac_rec);
            fclose(cfg.rec.fd);
        }
    }
#endif
    else if (!strcmp(cfg.rec.codec, "opus")) {
        if (opus_rec.fmp4 || opus_rec.webm) {
            enc_bytes_read = opus_enc_flush_mux(&opus_rec, enc_buf, buf_size);
            if (enc_bytes_read > 0) {
                ret = safe_fwrite(enc_buf, 1, enc_bytes_read, cfg.rec.fd, &write_error_msg);
                if (ret == -1) {
                    snprintf(error_msg, sizeof(error_msg), "Error flushing Opus container data: %s", write_error_msg);
                    print_info(error_msg, 1);
                    free(write_error_msg);
                }
            }
            if (opus_rec.webm && opus_rec.webm_mux != NULL) {
                webm_mux_write_duration(cfg.rec.fd, opus_rec.webm_mux);
            }
        }
        opus_enc_reinit(&opus_rec);
        fclose(cfg.rec.fd);
    }
    else {
        fclose(cfg.rec.fd);
    }

    free(enc_buf);
    free(audio_buf);

    // Detach thread (free ressources) because no one will call pthread_join() on it
    pthread_detach(pthread_self());
    atom_set_int(&g_rec_thread_exited, 1);

    return NULL;
}

void snd_update_vu(int reset)
{
    int i;
    float decay = cfg.audio.samplerate < 88200 ? 0.5 : 0.7;
    static float stream_lpeak = 0;
    static float stream_rpeak = 0;
    static float rec_lpeak = 0;
    static float rec_rpeak = 0;
    static int call_cnt = 1;
    static double stream_lavg = 0;
    static double stream_ravg = 0;
    static double rec_lavg = 0;
    static double rec_ravg = 0;

    if (reset == 1) {
        memset(stream_buf, 0, framepacket_size * sizeof(float) * cfg.audio.channel);
        memset(record_buf, 0, framepacket_size * sizeof(float) * cfg.audio.channel);

        vu_init(); // Reset peak indicators
        call_cnt = 1;
        stream_lpeak = 0;
        stream_rpeak = 0;
        rec_lpeak = 0;
        rec_rpeak = 0;
        stream_lavg = 0;
        stream_ravg = 0;
        rec_lavg = 0;
        rec_ravg = 0;
    }

    for (i = 0; i < framepacket_size; i += cfg.audio.channel) {
        if (abs(stream_buf[i]) > stream_lpeak) {
            stream_lpeak = abs(stream_buf[i]);
        }
        if (abs(stream_buf[i + (cfg.audio.channel - 1)]) > stream_rpeak) {
            stream_rpeak = abs(stream_buf[i + (cfg.audio.channel - 1)]);
        }

        if (abs(record_buf[i]) > rec_lpeak) {
            rec_lpeak = abs(record_buf[i]);
        }
        if (abs(record_buf[i + (cfg.audio.channel - 1)]) > rec_rpeak) {
            rec_rpeak = abs(record_buf[i + (cfg.audio.channel - 1)]);
        }
    }

    float mean_stream_peak = stream_lpeak / 2 + stream_rpeak / 2;
    float mean_stream_peak_dB = 20 * log10(mean_stream_peak);

    if (cfg.audio.disable_signal_detection) {
        /* Detection switched off: behave as if a signal is always present. */
        silence_detected = false;
        signal_detected = true;
    }
    else {
        if (mean_stream_peak_dB < -cfg.audio.silence_level) {
            silence_detected = true;
        }
        else {
            silence_detected = false;
        }

        if (mean_stream_peak_dB > -cfg.audio.signal_level) {
            signal_detected = true;
        }
        else {
            signal_detected = false;
        }
    }

    stream_lavg = (decay * stream_lpeak) + (1.0 - decay) * stream_lavg;
    stream_ravg = (decay * stream_rpeak) + (1.0 - decay) * stream_ravg;
    rec_lavg = (decay * rec_lpeak) + (1.0 - decay) * rec_lavg;
    rec_ravg = (decay * rec_rpeak) + (1.0 - decay) * rec_ravg;

    // Update the vu meter UI only every second call of this function.
    // This reduces the CPU usage without not missing any samples
    if (call_cnt == 1) {
        if (vu_level_type == SND_STREAM) {
            vu_meter(stream_lavg, stream_ravg, stream_lpeak, stream_rpeak);
        }
        else {
            vu_meter(rec_lavg, rec_ravg, rec_lpeak, rec_rpeak);
        }

        if (cfg.dsp.compressor_stream == 1) {
            fl_g->LED_comp_threshold->set_state(streaming_dsp->is_compressing == true ? LED::LED_ON : LED::LED_OFF);
        }
        else if (cfg.dsp.compressor_rec == 1) {
            fl_g->LED_comp_threshold->set_state(recording_dsp->is_compressing == true ? LED::LED_ON : LED::LED_OFF);
        }

        call_cnt = 0;
    }
    else {
        call_cnt++;
        stream_lpeak = 0;
        stream_rpeak = 0;
        rec_lpeak = 0;
        rec_rpeak = 0;
    }

    pa_new_frames = 0;
}

void snd_free_device_list(snd_dev_t **dev_list, int dev_count)
{
    if (dev_count == 0) {
        return;
    }

    for (int i = 0; i < SND_MAX_DEVICES; i++) {
        if (i < dev_count) {
            free(dev_list[i]->name);
        }

        free(dev_list[i]);
    }
    free(dev_list);
}

snd_dev_t **snd_get_devices(int *dev_count)
{
    int available_devices, sr_count, dev_num;
    bool sr_supported = 0;
    bool has_default_input_devices = 0;
    const PaDeviceInfo *p_di;
    char info_buf[256];
    PaStreamParameters pa_params;

    int sr[] = {6000, 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000};

    snd_dev_t **dev_list;
    dev_list = (snd_dev_t **)malloc(SND_MAX_DEVICES * sizeof(snd_dev_t *));

    for (int i = 0; i < SND_MAX_DEVICES; i++) {
        dev_list[i] = (snd_dev_t *)malloc(sizeof(snd_dev_t));
    }

    dev_num = 0;
    /* Built-in test signal first: it is device 1 (index 0) and also the
     * fallback when a saved device name is not available. */
    {
        const char *test_name = "Internal Test Signal (stereo) [virtual]";
        dev_list[dev_num]->name = (char *)malloc(strlen(test_name) + 1);
        strcpy(dev_list[dev_num]->name, test_name);
        dev_list[dev_num]->dev_id = TEST_INPUT_DEV_ID;
        memcpy(dev_list[dev_num]->sr_list, sr, sizeof(sr));
        dev_list[dev_num]->num_of_sr = sizeof(sr) / sizeof(sr[0]);
        dev_list[dev_num]->sr_list[dev_list[dev_num]->num_of_sr] = 0;
        dev_list[dev_num]->num_of_channels = 2;
        dev_list[dev_num]->is_asio = 0;
        dev_num++;
    }
    /* Second and third built-in virtual generators: ambient music and the
     * gentle full-spectrum signal (test_ambient_fill/test_spectrum_fill). */
    {
        const char *amb_name = "Internal Ambient (stereo) [virtual]";
        dev_list[dev_num]->name = (char *)malloc(strlen(amb_name) + 1);
        strcpy(dev_list[dev_num]->name, amb_name);
        dev_list[dev_num]->dev_id = AMBIENT_INPUT_DEV_ID;
        memcpy(dev_list[dev_num]->sr_list, sr, sizeof(sr));
        dev_list[dev_num]->num_of_sr = sizeof(sr) / sizeof(sr[0]);
        dev_list[dev_num]->sr_list[dev_list[dev_num]->num_of_sr] = 0;
        dev_list[dev_num]->num_of_channels = 2;
        dev_list[dev_num]->is_asio = 0;
        dev_num++;
    }
    {
        const char *spec_name = "Internal Spectrum (stereo) [virtual]";
        dev_list[dev_num]->name = (char *)malloc(strlen(spec_name) + 1);
        strcpy(dev_list[dev_num]->name, spec_name);
        dev_list[dev_num]->dev_id = SPECTRUM_INPUT_DEV_ID;
        memcpy(dev_list[dev_num]->sr_list, sr, sizeof(sr));
        dev_list[dev_num]->num_of_sr = sizeof(sr) / sizeof(sr[0]);
        dev_list[dev_num]->sr_list[dev_list[dev_num]->num_of_sr] = 0;
        dev_list[dev_num]->num_of_channels = 2;
        dev_list[dev_num]->is_asio = 0;
        dev_num++;
    }

    int default_dev_idx = -1;
    if (Pa_GetDefaultInputDevice() != paNoDevice) {
        default_dev_idx = dev_num;
        dev_list[dev_num]->name = (char *)malloc(strlen(_("Default PCM device (default)")) + 1);
        strcpy(dev_list[dev_num]->name, _("Default PCM device (default)"));
        dev_list[dev_num]->dev_id = Pa_GetDefaultInputDevice();
        has_default_input_devices = 1;
        dev_num++;
    }

    available_devices = Pa_GetDeviceCount();
    if (available_devices < 0) {
        snprintf(info_buf, sizeof(info_buf), "PaError: %s", Pa_GetErrorText(available_devices));
        print_info(info_buf, 1);
    }

    for (int i = 0; i < available_devices && dev_num < SND_MAX_DEVICES; i++) {
        sr_count = 0;
        p_di = Pa_GetDeviceInfo(i);
        if (p_di == NULL) {
            snprintf(info_buf, sizeof(info_buf), _("Error getting device Info (%d)"), i);
            print_info(info_buf, 1);
            continue;
        }

        // Save only devices which have input Channels
        if (p_di->maxInputChannels <= 0) {
            continue;
        }

        const PaHostApiInfo *pa_hostapi = Pa_GetHostApiInfo(p_di->hostApi);
        pa_params.device = i;
        pa_params.channelCount = p_di->maxInputChannels;
        pa_params.sampleFormat = paFloat32;
        pa_params.suggestedLatency = p_di->defaultHighInputLatency;
        pa_params.hostApiSpecificStreamInfo = NULL;

        // add the supported samplerates to the device structure
        for (uint32_t j = 0; j < sizeof(sr) / sizeof(sr[0]); j++) {
            if (Pa_IsFormatSupported(&pa_params, NULL, sr[j]) == paFormatIsSupported) {
                dev_list[dev_num]->sr_list[sr_count] = sr[j];
                sr_count++;
                sr_supported = 1;
            }
        }
        // Go to the next device if this one doesn't support at least one of our samplerates
        if (!sr_supported) {
            /* Bluetooth hands-free microphones (HFP/HSP) usually work in mono
             * at 8/16 kHz while WDM-KS reports more channels, so the full-
             * channel probe above rejects every rate and the device never
             * shows up. Retry the probe in mono; if that works, list the
             * device with the mono channel count. */
            PaStreamParameters mono_params = pa_params;
            mono_params.channelCount = 1;
            for (uint32_t j = 0; j < sizeof(sr) / sizeof(sr[0]); j++) {
                if (Pa_IsFormatSupported(&mono_params, NULL, sr[j]) == paFormatIsSupported) {
                    dev_list[dev_num]->sr_list[sr_count] = sr[j];
                    sr_count++;
                    sr_supported = 1;
                }
            }
            if (sr_supported) {
                dev_list[dev_num]->num_of_channels = 1;
            }
        }
        if (!sr_supported) {
            continue;
        }

        dev_list[dev_num]->num_of_sr = sr_count;

        // Mark the end of the samplerate list for this device with a 0
        dev_list[dev_num]->sr_list[sr_count] = 0;

        dev_list[dev_num]->name = (char *)malloc(strlen(p_di->name) + strlen(pa_hostapi->name) + 10);
        dev_list[dev_num]->dev_id = i;
        dev_list[dev_num]->num_of_channels = p_di->maxInputChannels;
        dev_list[dev_num]->is_asio = pa_hostapi->type == paASIO;
        snprintf(dev_list[dev_num]->name, strlen(p_di->name) + strlen(pa_hostapi->name) + 10, "%s [%s]", p_di->name, pa_hostapi->name);

        // copy the sr_list from the device where the
        // virtual default device points to
        if (has_default_input_devices == 1) {
            if (default_dev_idx >= 0 && dev_list[default_dev_idx]->dev_id == dev_list[dev_num]->dev_id) {
                memcpy(dev_list[default_dev_idx]->sr_list, dev_list[dev_num]->sr_list, sizeof(dev_list[dev_num]->sr_list));
                dev_list[default_dev_idx]->num_of_sr = dev_list[dev_num]->num_of_sr;
                dev_list[default_dev_idx]->num_of_channels = dev_list[dev_num]->num_of_channels;
                dev_list[default_dev_idx]->is_asio = dev_list[dev_num]->is_asio;
            }
        }

        // Replace  characters from the device name that have a special meaning to FLTK
        strrpl(&dev_list[dev_num]->name, (char *)"\\", (char *)" ", MODE_ALL); // Must come first
        strrpl(&dev_list[dev_num]->name, (char *)"/", (char *)"\\/", MODE_ALL);
        strrpl(&dev_list[dev_num]->name, (char *)"|", (char *)" ", MODE_ALL);
        strrpl(&dev_list[dev_num]->name, (char *)"\t", (char *)" ", MODE_ALL);
        strrpl(&dev_list[dev_num]->name, (char *)"_", (char *)" ", MODE_ALL);
        strrpl(&dev_list[dev_num]->name, (char *)"&", (char *)"+", MODE_ALL);

        dev_num++;
    } // for(i = 0; i < devcount; i++)

#ifdef WIN32
    loopback_collect_endpoints();
    for (int i = 0; i < loopback_endpoint_count && dev_num < SND_MAX_DEVICES; i++) {
        const char *suffix = " (Loopback) [WASAPI]";
        size_t name_len = strlen(loopback_endpoint_names[i]) + strlen(suffix) + 1;

        dev_list[dev_num]->name = (char *)malloc(name_len);
        snprintf(dev_list[dev_num]->name, name_len, "%s%s", loopback_endpoint_names[i], suffix);
        sanitize_device_name(dev_list[dev_num]->name);
        dev_list[dev_num]->dev_id = LOOPBACK_DEV_ID_BASE - i;
        memcpy(dev_list[dev_num]->sr_list, sr, sizeof(sr));
        dev_list[dev_num]->num_of_sr = sizeof(sr) / sizeof(sr[0]);
        dev_list[dev_num]->sr_list[dev_list[dev_num]->num_of_sr] = 0;
        dev_list[dev_num]->num_of_channels = 2;
        dev_list[dev_num]->is_asio = 0;
        dev_num++;
    }
#endif

    *dev_count = dev_num;

    return dev_list;
}

void snd_print_devices(void)
{
    PaError err;
    const PaDeviceInfo *di;

    if ((err = Pa_Initialize()) != paNoError) {
        printf("PortAudio init failed:\n%s\n", Pa_GetErrorText(err));
        return;
    }

    int dev_count;
    snd_dev_t **dev_list;
    dev_list = snd_get_devices(&dev_count);

    if (dev_count == 0) {
        printf("No input audio device available\n");
        return;
    }

    for (int i = 0; i < dev_count; i++) {
        printf("Device ID: %d\n", i);
        printf("Device name: %s\n", dev_list[i]->name);
        printf("Number of channels: %d\n", dev_list[i]->num_of_channels);
        printf("Supported sample rates: ");
        for (int j = 0; j < dev_list[i]->num_of_sr; j++) {
            if (j < dev_list[i]->num_of_sr - 1) {
                printf("%d Hz, ", dev_list[i]->sr_list[j]);
            }
            else {
                printf("%d Hz", dev_list[i]->sr_list[j]);
            }
        }

        printf("\n\n");
    }

    snd_free_device_list(dev_list, dev_count);

    Pa_Terminate();
}

void snd_reset_samplerate_conv(int rec_or_stream)
{
    int error;

    if (rec_or_stream == SND_STREAM) {
        if (srconv_state_opus_stream != NULL) {
            src_delete(srconv_state_opus_stream);
            srconv_state_opus_stream = NULL;
        }

        srconv_state_opus_stream = src_new(cfg.audio.resample_mode, cfg.audio.channel, &error);
        if (srconv_state_opus_stream == NULL) {
            print_info(_("ERROR: Could not initialize samplerate converter"), 0);
        }

        srconv_opus_stream.end_of_input = 0;
        srconv_opus_stream.src_ratio = (float)snd_get_stream_samplerate() / cfg.audio.samplerate;
        srconv_opus_stream.input_frames = pa_frames;
        srconv_opus_stream.output_frames = (int)(pa_frames * (1 + srconv_opus_stream.src_ratio)) + 16;
    }

    if (rec_or_stream == SND_REC) {
        if (srconv_state_opus_record != NULL) {
            src_delete(srconv_state_opus_record);
            srconv_state_opus_record = NULL;
        }

        srconv_state_opus_record = src_new(cfg.audio.resample_mode, cfg.audio.channel, &error);
        if (srconv_state_opus_record == NULL) {
            print_info(_("ERROR: Could not initialize samplerate converter"), 0);
        }

        srconv_opus_record.end_of_input = 0;
        srconv_opus_record.src_ratio = (float)snd_get_rec_samplerate() / cfg.audio.samplerate;
        srconv_opus_record.input_frames = pa_frames;
        srconv_opus_record.output_frames = (int)(pa_frames * (1 + srconv_opus_record.src_ratio)) + 16;
    }
}

char *snd_get_device_name(int id)
{
    const PaDeviceInfo *pa_dev_info;

    if (id == TEST_INPUT_DEV_ID) {
        return strdup("Internal Test Signal (stereo) [virtual]");
    }
    if (id == AMBIENT_INPUT_DEV_ID) {
        return strdup("Internal Ambient (stereo) [virtual]");
    }
    if (id == SPECTRUM_INPUT_DEV_ID) {
        return strdup("Internal Spectrum (stereo) [virtual]");
    }
#ifdef WIN32
    if (id <= LOOPBACK_DEV_ID_BASE && id > LOOPBACK_DEV_ID_BASE - MAX_LOOPBACK_DEVS) {
        int idx = LOOPBACK_DEV_ID_BASE - id;
        if (idx >= 0 && idx < loopback_endpoint_count) {
            return strdup(loopback_endpoint_names[idx]);
        }
        return NULL;
    }
#endif
    pa_dev_info = Pa_GetDeviceInfo(id);
    if (pa_dev_info == NULL) {
        return NULL;
    }
    else {
        return strdup(pa_dev_info->name); // Note: Make sure it will be free'd on the caller side
    }
}

int snd_get_number_of_channels(int id)
{
    const PaDeviceInfo *pa_dev_info;

    if (id == TEST_INPUT_DEV_ID) {
        return 2;
    }
    if (id == AMBIENT_INPUT_DEV_ID || id == SPECTRUM_INPUT_DEV_ID) {
        return 2;
    }
#ifdef WIN32
    if (id <= LOOPBACK_DEV_ID_BASE && id > LOOPBACK_DEV_ID_BASE - MAX_LOOPBACK_DEVS) {
        return 2;
    }
#endif
    pa_dev_info = Pa_GetDeviceInfo(id);
    if (pa_dev_info == NULL) {
        return 0;
    }
    else {
        return pa_dev_info->maxInputChannels;
    }
}

int snd_get_dev_num_by_name(char *name)
{
    if (name != NULL) {
        for (int i = 0; i < cfg.audio.dev_count; i++) {
            if (!strcmp(name, cfg.audio.pcm_list[i]->name)) {
                return i;
            }
        }
    }

    return -1; // Device not found
}

void snd_close_streams(void)
{
    int stream_is_active = test_input_active ? test_input_started : (loopback_input_active ? loopback_started : Pa_IsStreamActive(stream));
    int stream2_is_active = (test_input_active || loopback_input_active) ? 0 : Pa_IsStreamActive(stream2);

    if (stream2_is_active == 1) {
        Pa_AbortStream(stream2);
        Pa_CloseStream(stream2);
    }

    if (stream_is_active == 1) {
        snd_stop_mixer_thread();
        if (test_input_active) {
            test_input_terminate();
        }
        else if (loopback_input_active) {
            loopback_terminate();
        }
        else {
            Pa_AbortStream(stream);
            Pa_CloseStream(stream);
        }
        g_stop_vu_meter_timer = 1;
        while (g_vu_meter_timer_is_active == 1) {
            Fl::check();
            Pa_Sleep(1);
        }
        g_stop_vu_meter_timer = 0;
        snd_update_vu(1);

        free(pa_pcm_buf);
        free(pa_mixer_buf);
        free(encode_buf);
        free(stream_buf);
        free(record_buf);
        free(srconv_opus_stream.data_out);
        free(srconv_opus_record.data_out);
        free(srconv_dev2.data_out);

        rb_free(&pa_pcm_rb);
        rb_free(&rec_rb);
        rb_free(&stream_rb);
    }

    if (stream2_is_active == 1) {
        free(pa_pcm_buf2);
        free(pa_mixer_buf2);
        rb_free(&pa_pcm2_rb);
    }
}

void snd_close_portaudio(void)
{
    Pa_Terminate();
}
