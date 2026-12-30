// SPDX-License-Identifier: GPL-2.0-only
#include "ov_audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#define OV_BGM_DEFAULT 0

static const char *const k_track_names[OV_BGM_COUNT] = {
    "Classic Vault", "Neon Pulse", "Midnight Lofi", "Cyber Drift", "Sakura Breeze"
};
static const char *const k_track_tags[OV_BGM_COUNT] = {
    "Original calm ambient loop",
    "118 BPM lively synth-pop",
    "84 BPM warm Rhodes chill",
    "126 BPM synthwave outrun",
    "108 BPM bells & marimba"
};

/* Selected built-in track. Written by the UI thread, read by the audio thread. */
static volatile int g_track = OV_BGM_DEFAULT;
/* Set once the user picks a built-in track, so a custom bgm.wav stops overriding. */
static volatile bool g_builtin_forced = false;
static volatile bool g_wav_present = false;

const char *ov_audio_track_name(int idx) {
    if (idx < 0 || idx >= OV_BGM_COUNT) return "";
    return k_track_names[idx];
}

const char *ov_audio_track_tag(int idx) {
    if (idx < 0 || idx >= OV_BGM_COUNT) return "";
    return k_track_tags[idx];
}

int ov_audio_get_track(void) {
    int t = g_track;
    return (t >= 0 && t < OV_BGM_COUNT) ? t : OV_BGM_DEFAULT;
}

void ov_audio_set_track(int idx) {
    if (idx < 0 || idx >= OV_BGM_COUNT) return;
    g_track = idx;
    g_builtin_forced = true;
}

/* Restore a saved choice without treating it as a user override of bgm.wav. */
void ov_audio_select_saved_track(int idx) {
    if (idx < 0 || idx >= OV_BGM_COUNT) idx = OV_BGM_DEFAULT;
    g_track = idx;
}

bool ov_audio_custom_bgm_active(void) {
    return g_wav_present && !g_builtin_forced;
}

#ifndef __SWITCH__

void ov_audio_start(void) {}
void ov_audio_stop(void) {}
void ov_audio_toggle_mute(void) {}
bool ov_audio_muted(void) { return true; }
bool ov_audio_available(void) { return false; }

#else

#include <switch.h>

#define AUDIO_RATE 48000
#define AUDIO_FRAMES 2048
#define AUDIO_BUFS 3
#define BGM_PATH "sdmc:/switch/ouncevault/bgm.wav"
#define CFG_PATH "sdmc:/switch/ouncevault/audio.cfg"

static Thread g_thread;
static bool g_thread_ok;
static volatile bool g_run;
static volatile bool g_muted;
static volatile bool g_available;

static AudioOutBuffer g_out[AUDIO_BUFS];
static int16_t *g_pcm[AUDIO_BUFS];

static FILE *g_wav;
static uint32_t g_wav_rate = AUDIO_RATE;
static uint16_t g_wav_channels = 2;
static long g_wav_data;
static uint32_t g_wav_bytes;
static uint32_t g_wav_total_frames;
static double g_wav_cursor;
static uint8_t g_wav_chunk[16384];
static uint32_t g_wav_chunk_start;
static uint32_t g_wav_chunk_frames;

/* Built-in lively synth state. */
static double g_chord_phase[4];
static double g_bass_phase;
static double g_lead_phase;
static double g_arp_phase;
static double g_kick_phase;
static double g_snare_phase;
static double g_vib_phase;
static double g_hat_lp;
static double g_snare_lp;
static uint32_t g_rng = 0x13579BDFu;
static uint64_t g_sample;

static void load_mute(void) {
    FILE *f = fopen(CFG_PATH, "rb");
    if (!f) return;
    char buf[32] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n && strstr(buf, "mute=1")) g_muted = true;
}

static void save_mute(void) {
    FILE *f = fopen(CFG_PATH, "wb");
    if (!f) return;
    fputs(g_muted ? "mute=1\n" : "mute=0\n", f);
    fclose(f);
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool open_wav(void) {
    FILE *f = fopen(BGM_PATH, "rb");
    if (!f) return false;
    uint8_t hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        fclose(f);
        return false;
    }
    bool fmt_ok = false, data_ok = false;
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    while (!data_ok) {
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8) break;
        uint32_t sz = rd32(ch + 4);
        if (!memcmp(ch, "fmt ", 4)) {
            uint8_t fmt[16];
            if (sz < 16 || fread(fmt, 1, 16, f) != 16) break;
            format = rd16(fmt);
            channels = rd16(fmt + 2);
            rate = rd32(fmt + 4);
            bits = rd16(fmt + 14);
            if (sz > 16) fseek(f, (long)(sz - 16), SEEK_CUR);
            fmt_ok = true;
        } else if (!memcmp(ch, "data", 4)) {
            g_wav_data = ftell(f);
            g_wav_bytes = sz;
            data_ok = true;
        } else {
            fseek(f, (long)sz, SEEK_CUR);
        }
        if (sz & 1) fseek(f, 1, SEEK_CUR);
    }
    if (!fmt_ok || !data_ok || format != 1 || bits != 16 || (channels != 1 && channels != 2) || rate < 8000 || rate > 96000 || g_wav_bytes < 4) {
        fclose(f);
        return false;
    }
    g_wav = f;
    g_wav_rate = rate;
    g_wav_channels = channels;
    g_wav_total_frames = g_wav_bytes / ((uint32_t)channels * 2u);
    g_wav_cursor = 0;
    g_wav_chunk_start = 0;
    g_wav_chunk_frames = 0;
    return g_wav_total_frames > 0;
}

static bool wav_ensure_frame(uint32_t frame) {
    if (!g_wav || !g_wav_total_frames) return false;
    frame %= g_wav_total_frames;
    if (g_wav_chunk_frames > 0 && frame >= g_wav_chunk_start && frame < g_wav_chunk_start + g_wav_chunk_frames) {
        return true;
    }
    uint32_t fb = (uint32_t)g_wav_channels * 2u;
    uint32_t max_frames = (uint32_t)(sizeof(g_wav_chunk) / fb);
    uint32_t to_read = g_wav_total_frames - frame;
    if (to_read > max_frames) to_read = max_frames;
    if (fseek(g_wav, g_wav_data + (long)((uint64_t)frame * fb), SEEK_SET) != 0) return false;
    size_t got = fread(g_wav_chunk, fb, to_read, g_wav);
    if (got == 0) return false;
    g_wav_chunk_start = frame;
    g_wav_chunk_frames = (uint32_t)got;
    return true;
}

static int16_t wav_sample_at(uint32_t frame, int ch) {
    if (!g_wav_total_frames) return 0;
    frame %= g_wav_total_frames;
    if (!wav_ensure_frame(frame)) return 0;
    uint32_t fb = (uint32_t)g_wav_channels * 2u;
    uint32_t idx = frame - g_wav_chunk_start;
    const uint8_t *p = g_wav_chunk + idx * fb + ((g_wav_channels == 1 ? 0 : ch) * 2);
    return (int16_t)rd16(p);
}

static void fill_wav(int16_t *dst, int frames, u32 out_rate) {
    double step = (double)g_wav_rate / (double)(out_rate ? out_rate : AUDIO_RATE);
    if (!g_wav_total_frames) {
        memset(dst, 0, (size_t)frames * 4);
        return;
    }
    for (int i = 0; i < frames; i++) {
        uint32_t idx = (uint32_t)g_wav_cursor;
        double frac = g_wav_cursor - idx;
        int16_t l0 = wav_sample_at(idx, 0);
        int16_t l1 = wav_sample_at(idx + 1, 0);
        int16_t r0 = wav_sample_at(idx, 1);
        int16_t r1 = wav_sample_at(idx + 1, 1);
        dst[i * 2] = (int16_t)(l0 + (l1 - l0) * frac);
        dst[i * 2 + 1] = (int16_t)(r0 + (r1 - r0) * frac);
        g_wav_cursor += step;
        if (g_wav_cursor >= g_wav_total_frames) g_wav_cursor -= g_wav_total_frames;
    }
}


/* Shared synth state for the selectable built-in tracks. */
static double g_cl_phase[4];
static double g_cl_mel_phase;
static double g_cl_bass_phase;
static uint32_t g_cl_sample;

static int g_np_last_step = -1;
static double g_np_cur_lead_hz = 659.25;
static double g_np_lead_age = 10.0;
static double g_np_cur_bass_hz = 110.0;
static double g_np_bass_age = 10.0;
static double g_np_chord_age = 10.0;
static double g_np_chord_vel = 0.0;
static double g_np_kick_age = 10.0;
static double g_np_snare_age = 10.0;
static double g_np_hat_age = 10.0;
static double g_np_hat_vel = 0.0;

static double g_lf_phase[4];
static double g_lf_bass_phase;
static double g_lf_lead_phase;
static double g_lf_kick_phase;
static double g_lf_lp;
static double g_lf_warm;
static uint64_t g_lf_sample;
static int g_lf_last = -1;
static double g_lf_lead_hz = 440.0;
static double g_lf_lead_age = 10.0;
static double g_lf_bass_hz = 73.42;
static double g_lf_bass_age = 10.0;
static double g_lf_kick_age = 10.0;
static double g_lf_snare_age = 10.0;
static double g_lf_hat_age = 10.0;

static double g_cd_bass_phase;
static double g_cd_lead_phase;
static double g_cd_pad_phase[3];
static double g_cd_kick_phase;
static double g_cd_lp;
static uint64_t g_cd_sample;
static int g_cd_last = -1;
static double g_cd_lead_hz = 440.0;
static double g_cd_lead_age = 10.0;
static double g_cd_bass_hz = 55.0;
static double g_cd_kick_age = 10.0;
static double g_cd_snare_age = 10.0;
static double g_cd_hat_age = 10.0;

static double g_sk_bell_phase;
static double g_sk_mar_phase;
static double g_sk_bass_phase;
static double g_sk_pad_phase[3];
static double g_sk_kick_phase;
static uint64_t g_sk_sample;
static int g_sk_last = -1;
static double g_sk_bell_hz = 880.0;
static double g_sk_bell_age = 10.0;
static double g_sk_mar_hz = 587.33;
static double g_sk_mar_age = 10.0;
static double g_sk_bass_hz = 146.83;
static double g_sk_bass_age = 10.0;
static double g_sk_kick_age = 10.0;
static double g_sk_snare_age = 10.0;
static double g_sk_hat_age = 10.0;

static void reset_track_state(int idx) {
    if (idx == 0) {
        memset(g_cl_phase, 0, sizeof(g_cl_phase));
        g_cl_mel_phase = 0;
        g_cl_bass_phase = 0;
        g_cl_sample = 0;
    } else if (idx == 1) {
        g_chord_phase[0] = g_chord_phase[1] = g_chord_phase[2] = g_chord_phase[3] = 0;
        g_bass_phase = g_lead_phase = g_arp_phase = 0;
        g_kick_phase = g_snare_phase = g_vib_phase = 0;
        g_hat_lp = g_snare_lp = 0;
        g_rng = 0x13579BDFu;
        g_sample = 0;
        g_np_last_step = -1;
        g_np_cur_lead_hz = 659.25;
        g_np_lead_age = 10.0;
        g_np_cur_bass_hz = 110.0;
        g_np_bass_age = 10.0;
        g_np_chord_age = 10.0;
        g_np_chord_vel = 0.0;
        g_np_kick_age = 10.0;
        g_np_snare_age = 10.0;
        g_np_hat_age = 10.0;
        g_np_hat_vel = 0.0;
    } else if (idx == 2) {
        memset(g_lf_phase, 0, sizeof(g_lf_phase));
        g_lf_bass_phase = g_lf_lead_phase = g_lf_kick_phase = 0;
        g_lf_lp = g_lf_warm = 0;
        g_lf_sample = 0;
        g_lf_last = -1;
        g_lf_lead_age = g_lf_bass_age = 10.0;
        g_lf_kick_age = g_lf_snare_age = g_lf_hat_age = 10.0;
    } else if (idx == 3) {
        g_cd_bass_phase = g_cd_lead_phase = g_cd_kick_phase = 0;
        memset(g_cd_pad_phase, 0, sizeof(g_cd_pad_phase));
        g_cd_lp = 0;
        g_cd_sample = 0;
        g_cd_last = -1;
        g_cd_lead_age = 10.0;
        g_cd_kick_age = g_cd_snare_age = g_cd_hat_age = 10.0;
    } else if (idx == 4) {
        g_sk_bell_phase = g_sk_mar_phase = g_sk_bass_phase = g_sk_kick_phase = 0;
        memset(g_sk_pad_phase, 0, sizeof(g_sk_pad_phase));
        g_sk_sample = 0;
        g_sk_last = -1;
        g_sk_bell_age = g_sk_mar_age = g_sk_bass_age = 10.0;
        g_sk_kick_age = g_sk_snare_age = g_sk_hat_age = 10.0;
    }
}

/* Warm neon ambient loop: Am9 / Fmaj7 / Cmaj7 / Em7 with gentle stereo arpeggio. */
static const float chords[4][4] = {
    {220.00f, 261.63f, 329.63f, 493.88f},
    {174.61f, 220.00f, 261.63f, 329.63f},
    {130.81f, 196.00f, 246.94f, 329.63f},
    {164.81f, 196.00f, 246.94f, 392.00f},
};
static const float bass_notes[4] = {110.00f, 87.31f, 130.81f, 82.41f};
static const float melody[8] = {523.25f, 659.25f, 587.33f, 493.88f, 440.00f, 523.25f, 392.00f, 493.88f};

static void fill_classic(int16_t *dst, int frames, u32 out_rate) {
    const double two_pi = 6.283185307179586;
    double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    for (int i = 0; i < frames; i++) {
        double t = (double)g_cl_sample / rate;
        int chord = (int)(t / 6.0) & 3;
        double local = fmod(t, 6.0);
        double env = local < 0.9 ? local / 0.9 : (local > 5.0 ? (6.0 - local) / 1.0 : 1.0);
        if (env < 0.0) env = 0.0;

        double pad_l = 0.0, pad_r = 0.0;
        for (int v = 0; v < 4; v++) {
            double f = chords[chord][v];
            g_cl_phase[v] += two_pi * f / rate;
            if (g_cl_phase[v] > two_pi) g_cl_phase[v] -= two_pi;
            double s = sin(g_cl_phase[v]) * 0.22 + sin(g_cl_phase[v] * 2.0) * 0.05;
            if (v & 1) { pad_l += s * 0.85; pad_r += s * 1.15; }
            else       { pad_l += s * 1.15; pad_r += s * 0.85; }
        }
        pad_l *= env;
        pad_r *= env;

        g_cl_bass_phase += two_pi * bass_notes[chord] / rate;
        if (g_cl_bass_phase > two_pi) g_cl_bass_phase -= two_pi;
        double bass = sin(g_cl_bass_phase) * 0.22 * env;

        int step = (int)(t / 0.5) & 7;
        double mel_t = fmod(t, 0.5);
        double mel_env = (mel_t < 0.015 ? mel_t / 0.015 : 1.0) * exp(-mel_t * 3.2);
        g_cl_mel_phase += two_pi * melody[step] / rate;
        if (g_cl_mel_phase > two_pi) g_cl_mel_phase -= two_pi;
        double mel = (sin(g_cl_mel_phase) * 0.20 + sin(g_cl_mel_phase * 2.0) * 0.04) * mel_env;
        double pan = (step & 1) ? 0.65 : 0.35;

        double out_l = (pad_l + bass + mel * (1.0 - pan)) * 0.55;
        double out_r = (pad_r + bass + mel * pan) * 0.55;
        if (out_l > 0.90) out_l = 0.90;
        if (out_l < -0.90) out_l = -0.90;
        if (out_r > 0.90) out_r = 0.90;
        if (out_r < -0.90) out_r = -0.90;
        dst[i * 2]     = (int16_t)(out_l * 32767.0);
        dst[i * 2 + 1] = (int16_t)(out_r * 32767.0);
        g_cl_sample++;
    }
}


/*
 * Lively upbeat synth-pop / chiptune-lofi menu loop (118 BPM, 8 bars = 128 16th-note steps).
 * Progression: Fmaj7 -> G6 -> Em7 -> Am9 -> Dm7 -> G7 -> Cmaj9 -> G/B.
 * Layers: syncopated warm Rhodes-like chord stabs, bouncy octave bass, catchy A/B melody,
 * sparkling stereo 16th-note arpeggio, and soft kick / brushed snare / hi-hat pulse.
 */
static inline double midi_to_hz(int note) {
    return 440.0 * pow(2.0, ((double)note - 69.0) / 12.0);
}

static inline double soft_noise(void) {
    g_rng = g_rng * 1664525u + 1013904223u;
    return ((double)(int32_t)g_rng) * (1.0 / 2147483648.0);
}

/* 8 bars of 4-note chord voicings (MIDI notes). */
static const int8_t k_chords[8][4] = {
    { 53, 57, 60, 64 }, /* Fmaj7: F3 A3 C4 E4 */
    { 55, 59, 62, 64 }, /* G6:    G3 B3 D4 E4 */
    { 52, 55, 59, 62 }, /* Em7:   E3 G3 B3 D4 */
    { 57, 60, 64, 71 }, /* Am9:   A3 C4 E4 B4 */
    { 50, 53, 57, 60 }, /* Dm7:   D3 F3 A3 C4 */
    { 55, 59, 62, 65 }, /* G7:    G3 B3 D4 F4 */
    { 48, 55, 59, 62 }, /* Cmaj9: C3 G3 B3 D4 */
    { 47, 55, 59, 62 }, /* G/B:   B2 G3 B3 D4 */
};

/* Root MIDI notes for each bar's bassline. */
static const int8_t k_bass_root[8] = { 41, 43, 40, 45, 38, 43, 36, 35 };

/* 16-step bouncy bass offset pattern (-1 = rest, 0 = root, 7 = fifth, 12 = octave). */
static const int8_t k_bass_pat[16] = {
     0, -1,  0, 12,  -1,  7,  0, -1,
     0, -1, 12, -1,   7, -1, 12,  7
};

/* 16-step syncopated chord stab trigger pattern (velocity 0..10). */
static const uint8_t k_chord_pat[16] = {
    10,  0,  0,  6,   0,  0,  9,  0,
     0,  5,  0,  0,   8,  0,  5,  0
};

/* 128-step (8-bar) upbeat catchy lead melody (0 = rest, >0 = MIDI note, -1 = sustain). */
static const int8_t k_melody[128] = {
    /* Bar 0 (Fmaj7) */
    76, -1, 79, 76,   72, -1, 74, 76,   79, -1, 81, 79,   76, -1,  0,  0,
    /* Bar 1 (G6) */
    74, -1, 76, 79,   81, -1, 79, 76,   74, -1, 71, 74,   76, -1,  0,  0,
    /* Bar 2 (Em7) */
    79, -1, 83, 79,   76, -1, 74, 76,   79, -1, 76, 74,   71, -1, 74,  0,
    /* Bar 3 (Am9) */
    72, -1, 76, 79,   81, -1, 83, 81,   79, -1, 76, -1,   74, -1,  0,  0,
    /* Bar 4 (Dm7) — brighter B phrase */
    77, -1, 81, 77,   74, -1, 76, 77,   81, -1, 84, 81,   79, -1, 77,  0,
    /* Bar 5 (G7) */
    79, -1, 83, 79,   77, -1, 74, 77,   79, -1, 83, 86,   83, -1, 79,  0,
    /* Bar 6 (Cmaj9) */
    84, -1, 83, 79,   76, -1, 79, 83,   84, -1, 86, 84,   83, -1, 79,  0,
    /* Bar 7 (G/B) — playful turnaround */
    79, -1, 76, 74,   71, -1, 74, 76,   79, -1, 81, 79,   76, 74, 71,  0
};

/* 16-step percussion triggers: bit0 = kick, bit1 = snare, bit2 = soft hat, bit3 = accent hat */
static const uint8_t k_drums[16] = {
    0x05, 0x04, 0x08, 0x04,  0x06, 0x04, 0x08, 0x05,
    0x05, 0x04, 0x08, 0x04,  0x06, 0x04, 0x09, 0x04
};

static void fill_neon(int16_t *dst, int frames, u32 out_rate) {
    const double two_pi = 6.283185307179586;
    const double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    const double bpm = 118.0;
    const double step_sec = 60.0 / bpm / 4.0; /* 16th note (~0.1271s) */
    const double loop_sec = step_sec * 128.0;

    int *last_step = &g_np_last_step;
    double *cur_lead_hz = &g_np_cur_lead_hz;
    double *lead_age = &g_np_lead_age;
    double *cur_bass_hz = &g_np_cur_bass_hz;
    double *bass_age = &g_np_bass_age;
    double *chord_age = &g_np_chord_age;
    double *chord_vel = &g_np_chord_vel;
    double *kick_age = &g_np_kick_age;
    double *snare_age = &g_np_snare_age;
    double *hat_age = &g_np_hat_age;
    double *hat_vel = &g_np_hat_vel;

    for (int i = 0; i < frames; i++) {
        double t = fmod((double)g_sample / rate, loop_sec);
        int step = (int)(t / step_sec) & 127;
        int bar = (step >> 4) & 7;
        int beat_step = step & 15;
        double step_t = fmod(t, step_sec);

        if (step != (*last_step)) {
            (*last_step) = step;

            /* Lead melody trigger */
            int8_t mn = k_melody[step];
            if (mn > 0) {
                (*cur_lead_hz) = midi_to_hz(mn);
                (*lead_age) = 0.0;
            } else if (mn == 0) {
                /* Let previous note decay naturally */
            }

            /* Bass trigger */
            int8_t bo = k_bass_pat[beat_step];
            if (bo >= 0) {
                (*cur_bass_hz) = midi_to_hz(k_bass_root[bar] + bo);
                (*bass_age) = 0.0;
            }

            /* Chord stab trigger */
            uint8_t cv = k_chord_pat[beat_step];
            if (cv > 0) {
                (*chord_age) = 0.0;
                (*chord_vel) = (double)cv * 0.1;
            }

            /* Drums */
            uint8_t dr = k_drums[beat_step];
            if (dr & 0x01) { (*kick_age) = 0.0; g_kick_phase = 0.0; }
            if (dr & 0x02) { (*snare_age) = 0.0; g_snare_phase = 0.0; }
            if (dr & 0x0C) {
                (*hat_age) = 0.0;
                (*hat_vel) = (dr & 0x08) ? 1.0 : 0.48;
            }
        }

        double dt = 1.0 / rate;
        (*lead_age)  += dt;
        (*bass_age)  += dt;
        (*chord_age) += dt;
        (*kick_age)  += dt;
        (*snare_age) += dt;
        (*hat_age)   += dt;

        /* 1) Warm syncopated chord stabs (Rhodes/electric-piano character) */
        double chord_env = ((*chord_age) < 0.008 ? (*chord_age) / 0.008 : 1.0) * exp(-(*chord_age) * 4.2) * (*chord_vel);
        double pad_l = 0.0, pad_r = 0.0;
        for (int v = 0; v < 4; v++) {
            double f = midi_to_hz(k_chords[bar][v]);
            g_chord_phase[v] += two_pi * f / rate;
            if (g_chord_phase[v] > two_pi) g_chord_phase[v] -= two_pi;
            double s = sin(g_chord_phase[v]) * 0.24
                     + sin(g_chord_phase[v] * 2.0) * 0.07 * exp(-(*chord_age) * 7.0)
                     + sin(g_chord_phase[v] * 3.0) * 0.025 * exp(-(*chord_age) * 10.0);
            if (v & 1) { pad_l += s * 0.78; pad_r += s * 1.22; }
            else       { pad_l += s * 1.22; pad_r += s * 0.78; }
        }
        pad_l *= chord_env;
        pad_r *= chord_env;

        /* 2) Bouncy octave synth bass */
        double bass_env = ((*bass_age) < 0.004 ? (*bass_age) / 0.004 : 1.0) * exp(-(*bass_age) * 8.5);
        g_bass_phase += two_pi * (*cur_bass_hz) / rate;
        if (g_bass_phase > two_pi) g_bass_phase -= two_pi;
        double bass = (sin(g_bass_phase) * 0.34
                     + sin(g_bass_phase * 2.0) * 0.13 * exp(-(*bass_age) * 10.0)
                     + sin(g_bass_phase * 3.0) * 0.04 * exp(-(*bass_age) * 14.0)) * bass_env;

        /* 3) Bright catchy lead melody with gentle vibrato */
        g_vib_phase += two_pi * 5.2 / rate;
        if (g_vib_phase > two_pi) g_vib_phase -= two_pi;
        double vib = 1.0 + 0.0035 * sin(g_vib_phase) * ((*lead_age) > 0.08 ? 1.0 : (*lead_age) / 0.08);
        g_lead_phase += two_pi * ((*cur_lead_hz) * vib) / rate;
        if (g_lead_phase > two_pi) g_lead_phase -= two_pi;
        double lead_env = ((*lead_age) < 0.006 ? (*lead_age) / 0.006 : 1.0) * exp(-(*lead_age) * 4.0);
        double lead = (sin(g_lead_phase) * 0.25
                     + sin(g_lead_phase * 2.0) * 0.09
                     + sin(g_lead_phase * 3.0) * 0.035 * exp(-(*lead_age) * 8.0)) * lead_env;
        double lead_pan = 0.5 + 0.18 * sin(two_pi * ((double)step / 16.0));

        /* 4) Sparkling light 16th-note stereo arpeggio */
        int arp_voice = (beat_step + (bar & 1)) & 3;
        double arp_hz = midi_to_hz(k_chords[bar][arp_voice] + 12);
        g_arp_phase += two_pi * arp_hz / rate;
        if (g_arp_phase > two_pi) g_arp_phase -= two_pi;
        double arp_env = (step_t < 0.004 ? step_t / 0.004 : 1.0) * exp(-step_t * 14.0);
        double arp = (sin(g_arp_phase) * 0.10 + sin(g_arp_phase * 2.0) * 0.025) * arp_env;
        double arp_pan = (beat_step & 1) ? 0.72 : 0.28;

        /* 5) Soft warm percussion pulse (kick + brushed snare + crisp hi-hat) */
        double kick = 0.0;
        if ((*kick_age) < 0.16) {
            double k_hz = 46.0 + 92.0 * exp(-(*kick_age) * 36.0);
            g_kick_phase += two_pi * k_hz / rate;
            if (g_kick_phase > two_pi) g_kick_phase -= two_pi;
            kick = sin(g_kick_phase) * exp(-(*kick_age) * 20.0) * 0.28;
        }

        double n_raw = soft_noise();
        g_snare_lp += 0.22 * (n_raw - g_snare_lp);
        double snare = 0.0;
        if ((*snare_age) < 0.13) {
            g_snare_phase += two_pi * 205.0 / rate;
            if (g_snare_phase > two_pi) g_snare_phase -= two_pi;
            double body = sin(g_snare_phase) * exp(-(*snare_age) * 28.0) * 0.08;
            double brush = g_snare_lp * exp(-(*snare_age) * 24.0) * 0.14;
            snare = body + brush;
        }

        g_hat_lp += 0.35 * (n_raw - g_hat_lp);
        double hat = 0.0;
        if ((*hat_age) < 0.055) {
            double hp = n_raw - g_hat_lp;
            hat = hp * exp(-(*hat_age) * 68.0) * 0.075 * (*hat_vel);
        }

        double mix_l = pad_l + bass + kick + snare * 0.95 + hat * 0.65
                     + lead * (1.0 - lead_pan) * 1.15 + arp * (1.0 - arp_pan);
        double mix_r = pad_r + bass + kick + snare * 1.05 + hat * 1.15
                     + lead * lead_pan * 1.15 + arp * arp_pan;

        /* Gentle soft-clipping and comfortable menu volume */
        double out_l = tanh(mix_l * 0.95) * 0.56;
        double out_r = tanh(mix_r * 0.95) * 0.56;

        dst[i * 2]     = (int16_t)(out_l * 32767.0);
        dst[i * 2 + 1] = (int16_t)(out_r * 32767.0);
        g_sample++;
    }
}


/*
 * Midnight Lofi: warm dreamy 84 BPM Rhodes/lofi chord loop, soft boom-bap kick/snare,
 * gentle low-passed warmth. 8 bars.
 * Progression: Dm9 -> Gm9 -> Bbmaj7 -> A7 -> Dm9 -> Fmaj7 -> Em7b5 -> A7.
 */
static const int8_t lf_chords[8][4] = {
    { 50, 53, 57, 64 }, /* Dm9  */
    { 55, 58, 62, 69 }, /* Gm9  */
    { 58, 62, 65, 69 }, /* Bbmaj7 */
    { 57, 61, 64, 67 }, /* A7   */
    { 50, 53, 57, 64 }, /* Dm9  */
    { 53, 57, 60, 64 }, /* Fmaj7 */
    { 52, 55, 58, 62 }, /* Em7b5 */
    { 57, 61, 64, 70 }, /* A7#9 */
};
static const int8_t lf_bass[8] = { 38, 43, 46, 45, 38, 41, 40, 45 };
/* melody on 8th notes, 8 bars * 8 = 64 steps. 0 = rest */
static const int8_t lf_mel[64] = {
    69,  0, 72,  0,  74,  0, 72,  0,
    70,  0, 74,  0,  77,  0, 74,  0,
    77,  0, 74,  0,  72,  0, 70,  0,
    69,  0, 67,  0,  64,  0,  0,  0,
    74,  0, 77,  0,  76,  0, 74,  0,
    72,  0, 69,  0,  72,  0, 76,  0,
    74,  0, 70,  0,  67,  0, 70,  0,
    73,  0, 69,  0,  67,  0,  0,  0
};
/* 16th drums: bit0 kick, bit1 snare, bit2 hat */
static const uint8_t lf_drums[16] = {
    0x05, 0x00, 0x04, 0x01,  0x06, 0x00, 0x04, 0x00,
    0x05, 0x01, 0x04, 0x00,  0x06, 0x00, 0x04, 0x02
};

static void fill_lofi(int16_t *dst, int frames, uint32_t out_rate) {
    const double two_pi = 6.283185307179586;
    const double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    const double bpm = 84.0;
    const double step_sec = 60.0 / bpm / 4.0;
    const double loop_sec = step_sec * 128.0;

    for (int i = 0; i < frames; i++) {
        double t = fmod((double)g_lf_sample / rate, loop_sec);
        int step = (int)(t / step_sec) & 127;
        int bar = (step >> 4) & 7;
        int bs = step & 15;
        double step_t = fmod(t, step_sec);
        double dt = 1.0 / rate;

        if (step != g_lf_last) {
            g_lf_last = step;
            if ((bs & 1) == 0) {
                int8_t mn = lf_mel[step >> 1];
                if (mn > 0) {
                    g_lf_lead_hz = midi_to_hz(mn);
                    g_lf_lead_age = 0.0;
                }
            }
            if (bs == 0 || bs == 6 || bs == 10) {
                g_lf_bass_hz = midi_to_hz(lf_bass[bar] + (bs == 6 ? 7 : 0));
                g_lf_bass_age = 0.0;
            }
            uint8_t dr = lf_drums[bs];
            if (dr & 1) { g_lf_kick_age = 0.0; g_lf_kick_phase = 0.0; }
            if (dr & 2) g_lf_snare_age = 0.0;
            if (dr & 4) g_lf_hat_age = 0.0;
        }
        g_lf_lead_age += dt;
        g_lf_bass_age += dt;
        g_lf_kick_age += dt;
        g_lf_snare_age += dt;
        g_lf_hat_age += dt;

        /* sustained warm Rhodes pad */
        double bar_t = fmod(t, step_sec * 16.0);
        double bar_len = step_sec * 16.0;
        double penv = bar_t < 0.18 ? bar_t / 0.18 : (bar_t > bar_len - 0.25 ? (bar_len - bar_t) / 0.25 : 1.0);
        if (penv < 0) penv = 0;
        double pad_l = 0, pad_r = 0;
        for (int v = 0; v < 4; v++) {
            double f = midi_to_hz(lf_chords[bar][v]);
            double trem = 1.0 + 0.06 * sin(two_pi * 4.6 * t + v);
            g_lf_phase[v] += two_pi * f / rate;
            if (g_lf_phase[v] > two_pi) g_lf_phase[v] -= two_pi;
            double s = (sin(g_lf_phase[v]) * 0.20 + sin(g_lf_phase[v] * 2.0) * 0.035) * trem;
            if (v & 1) { pad_l += s * 0.8; pad_r += s * 1.2; }
            else       { pad_l += s * 1.2; pad_r += s * 0.8; }
        }
        pad_l *= penv;
        pad_r *= penv;

        double benv = (g_lf_bass_age < 0.01 ? g_lf_bass_age / 0.01 : 1.0) * exp(-g_lf_bass_age * 2.4);
        g_lf_bass_phase += two_pi * g_lf_bass_hz / rate;
        if (g_lf_bass_phase > two_pi) g_lf_bass_phase -= two_pi;
        double bass = (sin(g_lf_bass_phase) * 0.30 + sin(g_lf_bass_phase * 2.0) * 0.05) * benv;

        double lenv = (g_lf_lead_age < 0.012 ? g_lf_lead_age / 0.012 : 1.0) * exp(-g_lf_lead_age * 2.6);
        g_lf_lead_phase += two_pi * g_lf_lead_hz / rate;
        if (g_lf_lead_phase > two_pi) g_lf_lead_phase -= two_pi;
        double lead = (sin(g_lf_lead_phase) * 0.18 + sin(g_lf_lead_phase * 2.0) * 0.03) * lenv;

        double kick = 0;
        if (g_lf_kick_age < 0.22) {
            double khz = 42.0 + 70.0 * exp(-g_lf_kick_age * 28.0);
            g_lf_kick_phase += two_pi * khz / rate;
            if (g_lf_kick_phase > two_pi) g_lf_kick_phase -= two_pi;
            kick = sin(g_lf_kick_phase) * exp(-g_lf_kick_age * 14.0) * 0.30;
        }
        double n = soft_noise();
        g_lf_lp += 0.18 * (n - g_lf_lp);
        double snare = 0;
        if (g_lf_snare_age < 0.16) {
            snare = g_lf_lp * exp(-g_lf_snare_age * 18.0) * 0.22;
        }
        double hat = 0;
        if (g_lf_hat_age < 0.04) {
            hat = (n - g_lf_lp) * exp(-g_lf_hat_age * 70.0) * 0.035;
        }
        /* vinyl-like gentle warmth */
        g_lf_warm += 0.04 * (n - g_lf_warm);
        double warmth = g_lf_warm * 0.012;

        double mix_l = pad_l + bass + kick + snare + hat * 0.7 + lead * 0.85 + warmth;
        double mix_r = pad_r + bass + kick + snare + hat * 1.1 + lead * 1.05 + warmth;
        double out_l = tanh(mix_l * 0.9) * 0.55;
        double out_r = tanh(mix_r * 0.9) * 0.55;
        dst[i * 2] = (int16_t)(out_l * 32767.0);
        dst[i * 2 + 1] = (int16_t)(out_r * 32767.0);
        g_lf_sample++;
        (void)step_t;
    }
}

/*
 * Cyber Drift: energetic 126 BPM synthwave / outrun.
 * Arpeggiated 16th bass + bright lead. Progression: Am -> F -> C -> G, 8 bars.
 */
static const int8_t cd_root[8] = { 33, 29, 36, 31, 33, 29, 36, 31 };
static const int8_t cd_chord[8][3] = {
    { 57, 60, 64 }, { 53, 57, 60 }, { 55, 60, 64 }, { 55, 59, 62 },
    { 57, 60, 64 }, { 53, 57, 60 }, { 55, 60, 64 }, { 55, 59, 62 }
};
static const int8_t cd_arp[8] = { 0, 12, 7, 12, 0, 12, 7, 15 };
static const int8_t cd_mel[128] = {
    76, -1,  0, 72,  76, -1, 79,  0,  76, -1, 72,  0,  71, -1,  0,  0,
    72, -1,  0, 69,  72, -1, 77,  0,  76, -1, 72,  0,  69, -1,  0,  0,
    76, -1, 79,  0,  84, -1, 79,  0,  76, -1, 79, 76,  72, -1,  0,  0,
    74, -1, 71,  0,  74, -1, 79,  0,  83, -1, 79,  0,  74, -1, 71,  0,
    81, -1, 79, 76,  72, -1, 76,  0,  79, -1, 81,  0,  84, -1,  0,  0,
    81, -1, 77,  0,  72, -1, 77, 81,  84, -1, 81,  0,  77, -1,  0,  0,
    79, -1, 84,  0,  83, -1, 79,  0,  76, -1, 79,  0,  84, -1, 86,  0,
    83, -1, 79, 74,  71, -1, 74,  0,  79, -1, 83,  0,  86, 83, 79,  0
};

static double saw_approx(double ph) {
    /* band-limited-ish bright saw from a few harmonics */
    return sin(ph) * 0.55 + sin(ph * 2.0) * 0.28 + sin(ph * 3.0) * 0.16 + sin(ph * 4.0) * 0.09;
}

static void fill_cyber(int16_t *dst, int frames, uint32_t out_rate) {
    const double two_pi = 6.283185307179586;
    const double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    const double bpm = 126.0;
    const double step_sec = 60.0 / bpm / 4.0;
    const double loop_sec = step_sec * 128.0;

    for (int i = 0; i < frames; i++) {
        double t = fmod((double)g_cd_sample / rate, loop_sec);
        int step = (int)(t / step_sec) & 127;
        int bar = (step >> 4) & 7;
        int bs = step & 15;
        double step_t = fmod(t, step_sec);
        double dt = 1.0 / rate;

        if (step != g_cd_last) {
            g_cd_last = step;
            int8_t mn = cd_mel[step];
            if (mn > 0) {
                g_cd_lead_hz = midi_to_hz(mn);
                g_cd_lead_age = 0.0;
            }
            g_cd_bass_hz = midi_to_hz(cd_root[bar] + cd_arp[bs & 7]);
            if ((bs & 3) == 0) { g_cd_kick_age = 0.0; g_cd_kick_phase = 0.0; }
            if (bs == 4 || bs == 12) g_cd_snare_age = 0.0;
            if (bs & 1) g_cd_hat_age = 0.0;
        }
        g_cd_lead_age += dt;
        g_cd_kick_age += dt;
        g_cd_snare_age += dt;
        g_cd_hat_age += dt;

        double bass_env = (step_t < 0.003 ? step_t / 0.003 : 1.0) * exp(-step_t * 9.0);
        g_cd_bass_phase += two_pi * g_cd_bass_hz / rate;
        if (g_cd_bass_phase > two_pi) g_cd_bass_phase -= two_pi;
        double bass = saw_approx(g_cd_bass_phase) * 0.28 * bass_env;

        double pad_l = 0, pad_r = 0;
        for (int v = 0; v < 3; v++) {
            double f = midi_to_hz(cd_chord[bar][v]);
            g_cd_pad_phase[v] += two_pi * f / rate;
            if (g_cd_pad_phase[v] > two_pi) g_cd_pad_phase[v] -= two_pi;
            double s = saw_approx(g_cd_pad_phase[v]) * 0.07;
            if (v == 1) { pad_l += s * 0.7; pad_r += s * 1.2; }
            else        { pad_l += s * 1.15; pad_r += s * 0.75; }
        }

        double lenv = (g_cd_lead_age < 0.004 ? g_cd_lead_age / 0.004 : 1.0) * exp(-g_cd_lead_age * 3.2);
        g_cd_lead_phase += two_pi * g_cd_lead_hz / rate;
        if (g_cd_lead_phase > two_pi) g_cd_lead_phase -= two_pi;
        double lead = (sin(g_cd_lead_phase) * 0.16 + sin(g_cd_lead_phase * 2.0) * 0.10 + sin(g_cd_lead_phase * 3.0) * 0.06) * lenv;

        double kick = 0;
        if (g_cd_kick_age < 0.14) {
            double khz = 48.0 + 110.0 * exp(-g_cd_kick_age * 40.0);
            g_cd_kick_phase += two_pi * khz / rate;
            if (g_cd_kick_phase > two_pi) g_cd_kick_phase -= two_pi;
            kick = sin(g_cd_kick_phase) * exp(-g_cd_kick_age * 22.0) * 0.32;
        }
        double n = soft_noise();
        g_cd_lp += 0.4 * (n - g_cd_lp);
        double snare = 0;
        if (g_cd_snare_age < 0.12) snare = (n * 0.6 + g_cd_lp * 0.4) * exp(-g_cd_snare_age * 22.0) * 0.18;
        double hat = 0;
        if (g_cd_hat_age < 0.035) hat = (n - g_cd_lp) * exp(-g_cd_hat_age * 80.0) * 0.06;

        double mix_l = pad_l + bass + kick + snare + hat * 0.7 + lead * 0.9;
        double mix_r = pad_r + bass + kick + snare + hat * 1.15 + lead * 1.05;
        dst[i * 2] = (int16_t)(tanh(mix_l * 0.95) * 0.56 * 32767.0);
        dst[i * 2 + 1] = (int16_t)(tanh(mix_r * 0.95) * 0.56 * 32767.0);
        g_cd_sample++;
    }
}

/*
 * Sakura Breeze: bright cozy 108 BPM Japanese console-menu / eShop-style
 * bell + marimba plucked melody with a light bouncy groove.
 * Pentatonic colour: D major pentatonic over D, G, A, Bm.
 */
static const int8_t sk_chord[8][3] = {
    { 62, 66, 69 }, { 59, 62, 67 }, { 57, 62, 66 }, { 61, 64, 69 },
    { 62, 66, 69 }, { 59, 64, 67 }, { 57, 61, 66 }, { 61, 66, 69 }
};
static const int8_t sk_bass[8] = { 38, 43, 45, 35, 38, 43, 45, 33 };
static const int8_t sk_mel[128] = {
    78,  0, 81,  0,  83,  0, 81, 78,   76,  0, 78,  0,  74,  0,  0,  0,
    76,  0, 78,  0,  81,  0, 78,  0,   76,  0, 74,  0,  71,  0, 74,  0,
    78,  0, 81,  0,  86,  0, 83, 81,   78,  0, 76,  0,  74,  0,  0,  0,
    73,  0, 76,  0,  78,  0, 81,  0,   78,  0, 76, 73,  71,  0,  0,  0,
    81,  0, 83,  0,  86,  0, 83,  0,   81,  0, 78,  0,  76,  0, 78,  0,
    79,  0, 83,  0,  86,  0, 83, 79,   78,  0, 76,  0,  74,  0,  0,  0,
    78,  0, 81, 83,  86,  0, 88,  0,   86,  0, 83,  0,  81,  0, 78,  0,
    76,  0, 73,  0,  76,  0, 78,  0,   81,  0, 78, 76,  74,  0,  0,  0
};
static const uint8_t sk_drums[16] = {
    0x05, 0x00, 0x04, 0x00,  0x02, 0x00, 0x04, 0x01,
    0x05, 0x00, 0x04, 0x00,  0x02, 0x00, 0x04, 0x00
};

static void fill_sakura(int16_t *dst, int frames, uint32_t out_rate) {
    const double two_pi = 6.283185307179586;
    const double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    const double bpm = 108.0;
    const double step_sec = 60.0 / bpm / 4.0;
    const double loop_sec = step_sec * 128.0;

    for (int i = 0; i < frames; i++) {
        double t = fmod((double)g_sk_sample / rate, loop_sec);
        int step = (int)(t / step_sec) & 127;
        int bar = (step >> 4) & 7;
        int bs = step & 15;
        double dt = 1.0 / rate;

        if (step != g_sk_last) {
            g_sk_last = step;
            int8_t mn = sk_mel[step];
            if (mn > 0) {
                if ((step & 2) == 0) {
                    g_sk_bell_hz = midi_to_hz(mn);
                    g_sk_bell_age = 0.0;
                } else {
                    g_sk_mar_hz = midi_to_hz(mn);
                    g_sk_mar_age = 0.0;
                }
            }
            if (bs == 0 || bs == 3 || bs == 6 || bs == 8 || bs == 11 || bs == 14) {
                int off = (bs == 6 || bs == 14) ? 12 : ((bs == 3 || bs == 11) ? 7 : 0);
                g_sk_bass_hz = midi_to_hz(sk_bass[bar] + off);
                g_sk_bass_age = 0.0;
            }
            uint8_t dr = sk_drums[bs];
            if (dr & 1) { g_sk_kick_age = 0.0; g_sk_kick_phase = 0.0; }
            if (dr & 2) g_sk_snare_age = 0.0;
            if (dr & 4) g_sk_hat_age = 0.0;
        }
        g_sk_bell_age += dt;
        g_sk_mar_age += dt;
        g_sk_bass_age += dt;
        g_sk_kick_age += dt;
        g_sk_snare_age += dt;
        g_sk_hat_age += dt;

        double pad_l = 0, pad_r = 0;
        double bar_t = fmod(t, step_sec * 16.0);
        double blen = step_sec * 16.0;
        double penv = bar_t < 0.08 ? bar_t / 0.08 : (bar_t > blen - 0.12 ? (blen - bar_t) / 0.12 : 1.0);
        if (penv < 0) penv = 0;
        for (int v = 0; v < 3; v++) {
            double f = midi_to_hz(sk_chord[bar][v]);
            g_sk_pad_phase[v] += two_pi * f / rate;
            if (g_sk_pad_phase[v] > two_pi) g_sk_pad_phase[v] -= two_pi;
            double s = sin(g_sk_pad_phase[v]) * 0.10;
            if (v & 1) { pad_l += s * 0.75; pad_r += s * 1.2; }
            else       { pad_l += s * 1.2; pad_r += s * 0.75; }
        }
        pad_l *= penv;
        pad_r *= penv;

        /* bell: inharmonic partials */
        g_sk_bell_phase += two_pi * g_sk_bell_hz / rate;
        if (g_sk_bell_phase > two_pi) g_sk_bell_phase -= two_pi;
        double bell_env = (g_sk_bell_age < 0.003 ? g_sk_bell_age / 0.003 : 1.0) * exp(-g_sk_bell_age * 3.4);
        double bell = (sin(g_sk_bell_phase) * 0.20
                     + sin(g_sk_bell_phase * 2.76) * 0.07 * exp(-g_sk_bell_age * 5.0)
                     + sin(g_sk_bell_phase * 5.40) * 0.03 * exp(-g_sk_bell_age * 8.0)) * bell_env;

        /* marimba: strong fundamental, quick decay, 4th harmonic */
        g_sk_mar_phase += two_pi * g_sk_mar_hz / rate;
        if (g_sk_mar_phase > two_pi) g_sk_mar_phase -= two_pi;
        double mar_env = (g_sk_mar_age < 0.002 ? g_sk_mar_age / 0.002 : 1.0) * exp(-g_sk_mar_age * 9.0);
        double mar = (sin(g_sk_mar_phase) * 0.22 + sin(g_sk_mar_phase * 4.0) * 0.06 * exp(-g_sk_mar_age * 16.0)) * mar_env;

        double benv = (g_sk_bass_age < 0.004 ? g_sk_bass_age / 0.004 : 1.0) * exp(-g_sk_bass_age * 6.5);
        g_sk_bass_phase += two_pi * g_sk_bass_hz / rate;
        if (g_sk_bass_phase > two_pi) g_sk_bass_phase -= two_pi;
        double bass = (sin(g_sk_bass_phase) * 0.26 + sin(g_sk_bass_phase * 2.0) * 0.04) * benv;

        double kick = 0;
        if (g_sk_kick_age < 0.12) {
            double khz = 50.0 + 80.0 * exp(-g_sk_kick_age * 34.0);
            g_sk_kick_phase += two_pi * khz / rate;
            if (g_sk_kick_phase > two_pi) g_sk_kick_phase -= two_pi;
            kick = sin(g_sk_kick_phase) * exp(-g_sk_kick_age * 24.0) * 0.20;
        }
        double n = soft_noise();
        double snare = 0;
        if (g_sk_snare_age < 0.08) snare = n * exp(-g_sk_snare_age * 36.0) * 0.07;
        double hat = 0;
        if (g_sk_hat_age < 0.03) hat = n * exp(-g_sk_hat_age * 90.0) * 0.035;

        double mix_l = pad_l + bass + kick + snare + hat * 0.7 + bell * 1.05 + mar * 0.7;
        double mix_r = pad_r + bass + kick + snare + hat * 1.1 + bell * 0.75 + mar * 1.15;
        dst[i * 2] = (int16_t)(tanh(mix_l * 0.95) * 0.56 * 32767.0);
        dst[i * 2 + 1] = (int16_t)(tanh(mix_r * 0.95) * 0.56 * 32767.0);
        g_sk_sample++;
    }
}

static void render_source(int src, int16_t *dst, int frames, uint32_t out_rate) {
    switch (src) {
    case 5: fill_wav(dst, frames, out_rate); break;
    case 0: fill_classic(dst, frames, out_rate); break;
    case 1: fill_neon(dst, frames, (u32)out_rate); break;
    case 2: fill_lofi(dst, frames, out_rate); break;
    case 3: fill_cyber(dst, frames, out_rate); break;
    case 4: fill_sakura(dst, frames, out_rate); break;
    default: memset(dst, 0, (size_t)frames * 4); break;
    }
}

/* Playback source ids: 0..4 built-in tracks, 5 = custom bgm.wav. */
#define SRC_WAV 5
static int g_play_src = -1;
static int g_fade_from = -1;
static int g_fade_pos = 0;
static int g_fade_len = 0;
static int16_t g_fade_old[AUDIO_FRAMES * 2];

static int desired_source(void) {
    if (g_wav && !g_builtin_forced) return SRC_WAV;
    return ov_audio_get_track();
}

static void fill_buffer(int16_t *dst, u32 out_rate) {
    if (g_muted) {
        memset(dst, 0, AUDIO_FRAMES * 4);
        return;
    }
    int want = desired_source();
    if (g_play_src < 0) {
        g_play_src = want;
    } else if (want != g_play_src && g_fade_len == 0) {
        g_fade_from = g_play_src;
        g_play_src = want;
        if (want != SRC_WAV) reset_track_state(want);
        else g_wav_cursor = 0.0;
        g_fade_len = (int)((out_rate ? out_rate : AUDIO_RATE) * 0.035);
        if (g_fade_len < 64) g_fade_len = 64;
        g_fade_pos = 0;
    }

    if (g_fade_len > 0) {
        render_source(g_fade_from, g_fade_old, AUDIO_FRAMES, out_rate);
        render_source(g_play_src, dst, AUDIO_FRAMES, out_rate);
        for (int i = 0; i < AUDIO_FRAMES; i++) {
            double a = (double)g_fade_pos / (double)g_fade_len;
            if (a > 1.0) a = 1.0;
            double go = cos(a * 1.5707963267948966);
            double gn = sin(a * 1.5707963267948966);
            for (int ch = 0; ch < 2; ch++) {
                double s = g_fade_old[i * 2 + ch] * go + dst[i * 2 + ch] * gn;
                if (s > 32767.0) s = 32767.0;
                if (s < -32768.0) s = -32768.0;
                dst[i * 2 + ch] = (int16_t)s;
            }
            if (g_fade_pos < g_fade_len) g_fade_pos++;
        }
        if (g_fade_pos >= g_fade_len) {
            g_fade_len = 0;
            g_fade_from = -1;
        }
        return;
    }
    render_source(g_play_src, dst, AUDIO_FRAMES, out_rate);
}

static void audio_thread(void *arg) {
    (void)arg;
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) return;

    u32 out_rate = audoutGetSampleRate();
    if (!out_rate) out_rate = AUDIO_RATE;

    for (int i = 0; i < AUDIO_BUFS; i++) {
        g_pcm[i] = aligned_alloc(0x1000, 0x3000);
        if (!g_pcm[i]) {
            for (int j = 0; j < i; j++) free(g_pcm[j]);
            audoutExit();
            return;
        }
        memset(g_pcm[i], 0, 0x3000);
        memset(&g_out[i], 0, sizeof(g_out[i]));
        g_out[i].buffer = g_pcm[i];
        g_out[i].buffer_size = 0x3000;
        g_out[i].data_size = AUDIO_FRAMES * 4;
    }

    open_wav();
    g_wav_present = (g_wav != NULL);
    audoutSetAudioOutVolume(1.0f);

    for (int i = 0; i < AUDIO_BUFS; i++) {
        fill_buffer(g_pcm[i], out_rate);
        audoutAppendAudioOutBuffer(&g_out[i]);
    }

    rc = audoutStartAudioOut();
    if (R_FAILED(rc)) {
        if (g_wav) fclose(g_wav);
        g_wav = NULL;
        for (int i = 0; i < AUDIO_BUFS; i++) free(g_pcm[i]);
        audoutExit();
        return;
    }

    g_available = true;

    while (g_run) {
        AudioOutBuffer *released = NULL;
        u32 count = 0;
        rc = audoutWaitPlayFinish(&released, &count, 100000000ULL);
        if (!g_run) break;
        if (R_FAILED(rc) && !released) continue;

        /* Refill every buffer that is no longer queued in audout (handles count > 1 safely). */
        for (int i = 0; i < AUDIO_BUFS; i++) {
            bool queued = false;
            if (R_SUCCEEDED(audoutContainsAudioOutBuffer(&g_out[i], &queued)) && !queued) {
                fill_buffer(g_pcm[i], out_rate);
                audoutAppendAudioOutBuffer(&g_out[i]);
            }
        }
    }

    audoutStopAudioOut();
    bool flushed = false;
    audoutFlushAudioOutBuffers(&flushed);
    if (g_wav) fclose(g_wav);
    g_wav = NULL;
    for (int i = 0; i < AUDIO_BUFS; i++) free(g_pcm[i]);
    audoutExit();
    g_available = false;
}

void ov_audio_start(void) {
    if (g_thread_ok) return;
    load_mute();
    g_run = true;
    Result rc = threadCreate(&g_thread, audio_thread, NULL, NULL, 0x10000, 0x2C, -2);
    if (R_FAILED(rc)) { g_run = false; return; }
    rc = threadStart(&g_thread);
    if (R_FAILED(rc)) {
        threadClose(&g_thread);
        g_run = false;
        return;
    }
    g_thread_ok = true;
}

void ov_audio_stop(void) {
    if (!g_thread_ok) return;
    g_run = false;
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    g_thread_ok = false;
}

void ov_audio_toggle_mute(void) {
    g_muted = !g_muted;
    save_mute();
}

bool ov_audio_muted(void) { return g_muted; }
bool ov_audio_available(void) { return g_available; }

#endif
