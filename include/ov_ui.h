#pragma once
#include "ov_types.h"
#include <stdint.h>

extern const char * const OV_FOLDER_PRESETS[];
extern const int OV_FOLDER_PRESET_COUNT;

void ov_format_bytes(uint64_t bytes, char *out, size_t out_sz);
void ov_ui_render(uint32_t *fb_pixels, int stride_px, const AppState *st);
