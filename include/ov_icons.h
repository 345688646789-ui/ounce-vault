#pragma once
#include <stdbool.h>
#include <stdint.h>

#define OV_ICON_DIM         48
#define OV_ICON_CACHE_SLOTS 24

void ov_icons_init(void);
void ov_icons_shutdown(void);
void ov_icons_invalidate_all(void);

// Pure O(N) RAM lookup for render loop (NEVER does I/O or JPEG decoding).
// Returns RGBA8888 pixel buffer (OV_ICON_DIM x OV_ICON_DIM) or NULL if not cached/unavailable.
const uint32_t *ov_icons_lookup_dump(const char *path, int *out_w, int *out_h);
const uint32_t *ov_icons_lookup_home(uint64_t app_id, int *out_w, int *out_h);

// True if the key is already cached (either valid icon or negative-cached miss).
bool ov_icons_has_dump(const char *path);
bool ov_icons_has_home(uint64_t app_id);

// Incremental loaders — call OUTSIDE render_frame() (e.g. at most 1 per main-loop frame).
// Returns true if an icon load attempt was performed (whether it succeeded or negative-cached).
bool ov_icons_load_dump(const char *path, const char *keys_path);
bool ov_icons_load_home(uint64_t app_id);
