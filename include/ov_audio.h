#pragma once
#include <stdbool.h>

/* Background music for the menu.
   Five built-in procedural tracks, or sdmc:/switch/ouncevault/bgm.wav if present.
   Choosing a built-in track in Themes switches playback live and overrides bgm.wav
   for the rest of the session.
   Mute is toggled with R3 (right stick click) and saved in sdmc:/switch/ouncevault/audio.cfg.
   If audio cannot start, playback stays disabled and the app continues normally. */

#define OV_BGM_COUNT 5

void ov_audio_start(void);
void ov_audio_stop(void);
void ov_audio_toggle_mute(void);
bool ov_audio_muted(void);
bool ov_audio_available(void);

void ov_audio_set_track(int idx);
void ov_audio_select_saved_track(int idx);
int  ov_audio_get_track(void);
const char *ov_audio_track_name(int idx);
const char *ov_audio_track_tag(int idx);
bool ov_audio_custom_bgm_active(void);
