// SPDX-License-Identifier: GPL-2.0-only
#include "ov_audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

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

/* Built-in synth state. */
static double g_phase[4];
static double g_mel_phase;
static double g_bass_phase;
static uint32_t g_sample;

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
    long off = g_wav_data + (long)frame * (long)fb;
    if (fseek(g_wav, off, SEEK_SET) != 0) return false;
    size_t got = fread(g_wav_chunk, fb, to_read, g_wav);
    if (!got) return false;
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

/* Warm neon ambient loop: Am9 / Fmaj7 / Cmaj7 / Em7 with gentle stereo arpeggio. */
static const float chords[4][4] = {
    {220.00f, 261.63f, 329.63f, 493.88f},
    {174.61f, 220.00f, 261.63f, 329.63f},
    {130.81f, 196.00f, 246.94f, 329.63f},
    {164.81f, 196.00f, 246.94f, 392.00f},
};
static const float bass_notes[4] = {110.00f, 87.31f, 130.81f, 82.41f};
static const float melody[8] = {523.25f, 659.25f, 587.33f, 493.88f, 440.00f, 523.25f, 392.00f, 493.88f};

static void fill_synth(int16_t *dst, int frames, u32 out_rate) {
    const double two_pi = 6.283185307179586;
    double rate = (double)(out_rate ? out_rate : AUDIO_RATE);
    for (int i = 0; i < frames; i++) {
        double t = (double)g_sample / rate;
        int chord = (int)(t / 6.0) & 3;
        double local = fmod(t, 6.0);
        double env = local < 0.9 ? local / 0.9 : (local > 5.0 ? (6.0 - local) / 1.0 : 1.0);
        if (env < 0.0) env = 0.0;

        double pad_l = 0.0, pad_r = 0.0;
        for (int v = 0; v < 4; v++) {
            double f = chords[chord][v];
            g_phase[v] += two_pi * f / rate;
            if (g_phase[v] > two_pi) g_phase[v] -= two_pi;
            double s = sin(g_phase[v]) * 0.22 + sin(g_phase[v] * 2.0) * 0.05;
            if (v & 1) { pad_l += s * 0.85; pad_r += s * 1.15; }
            else       { pad_l += s * 1.15; pad_r += s * 0.85; }
        }
        pad_l *= env;
        pad_r *= env;

        g_bass_phase += two_pi * bass_notes[chord] / rate;
        if (g_bass_phase > two_pi) g_bass_phase -= two_pi;
        double bass = sin(g_bass_phase) * 0.22 * env;

        int step = (int)(t / 0.5) & 7;
        double mel_t = fmod(t, 0.5);
        double mel_env = (mel_t < 0.015 ? mel_t / 0.015 : 1.0) * exp(-mel_t * 3.2);
        g_mel_phase += two_pi * melody[step] / rate;
        if (g_mel_phase > two_pi) g_mel_phase -= two_pi;
        double mel = (sin(g_mel_phase) * 0.20 + sin(g_mel_phase * 2.0) * 0.04) * mel_env;
        double pan = (step & 1) ? 0.65 : 0.35;

        double out_l = (pad_l + bass + mel * (1.0 - pan)) * 0.55;
        double out_r = (pad_r + bass + mel * pan) * 0.55;
        if (out_l > 0.90) out_l = 0.90;
        if (out_l < -0.90) out_l = -0.90;
        if (out_r > 0.90) out_r = 0.90;
        if (out_r < -0.90) out_r = -0.90;
        dst[i * 2]     = (int16_t)(out_l * 32767.0);
        dst[i * 2 + 1] = (int16_t)(out_r * 32767.0);
        g_sample++;
    }
}

static void fill_buffer(int16_t *dst, u32 out_rate) {
    if (g_muted) {
        memset(dst, 0, AUDIO_FRAMES * 4);
        return;
    }
    if (g_wav) fill_wav(dst, AUDIO_FRAMES, out_rate);
    else fill_synth(dst, AUDIO_FRAMES, out_rate);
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
