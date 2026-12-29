#pragma once
#include <stdbool.h>

/* Background music for the menu.
   Built-in procedural ambient loop, or sdmc:/switch/ouncevault/bgm.wav if present.
   Mute is toggled with R3 (right stick click) and saved in sdmc:/switch/ouncevault/audio.cfg.
   If audio cannot start, playback stays disabled and the app continues normally. */
void ov_audio_start(void);
void ov_audio_stop(void);
void ov_audio_toggle_mute(void);
bool ov_audio_muted(void);
bool ov_audio_available(void);
