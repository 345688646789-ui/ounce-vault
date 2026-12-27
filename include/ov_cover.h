#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OV_COVERS_USER_DIR     "user:/project_spider/covers"
#define OV_COVERS_SD_DIR       "/switch/ouncevault/covers"
#define OV_COVER_MAX_ITEMS     96
#define OV_COVER_TARGET_DIM    256
#define OV_COVER_TARGET_DIM_SW2 384
#define OV_COVER_MAX_JPG_BYTES (100 * 1024)
#define OV_COVER_MAX_SRC_BYTES (16 * 1024 * 1024)
#define OV_COVER_PREVIEW_DIM   180

typedef struct {
    char     name[128];
    char     path[384];
    uint64_t size;
    bool     from_sd;
} OvCoverFile;

typedef struct {
    uint64_t    app_id;
    char        title_name[128];
    bool        has_backup;
    OvCoverFile items[OV_COVER_MAX_ITEMS];
    int         count;
    int         sel;
    int         scroll;
    char        last_msg[256];
    bool        last_ok;

    // Live picker preview: the selected image run through the same center-crop ->
    // 256x256 pipeline as ov_cover_apply(), then box-downscaled to
    // OV_COVER_PREVIEW_DIM square, packed RGBA8888 (ov_rgba layout). Heap only.
    uint32_t   *preview_rgba;
    int         preview_idx;   // item index the preview was built for, -1 = none
    int         preview_w;
    int         preview_h;
    int         src_w;         // original image dimensions (0 if unknown)
    int         src_h;
    bool        preview_ok;
    char        preview_err[96];
} OvCoverState;

#ifdef __cplusplus
extern "C" {
#endif

void ov_cover_scan(OvCoverState *st, uint64_t app_id, const char *title_name, bool user_mounted);
bool ov_cover_encode_file(const char *path, bool from_sd,
                          uint8_t **out_jpg, size_t *out_len,
                          char *err, size_t errn);
bool ov_cover_encode_file_dim(const char *path, bool from_sd, int target_dim,
                              uint8_t **out_jpg, size_t *out_len,
                              char *err, size_t errn);
bool ov_cover_apply(OvCoverState *st, int item_idx, const char *keys_path,
                    char *out_msg, size_t msgn);
bool ov_cover_restore(OvCoverState *st, const char *keys_path,
                      char *out_msg, size_t msgn);

// Builds/refreshes the preview for st->sel (no-op if already cached for that index).
void ov_cover_sync_preview(OvCoverState *st);
// Releases the preview buffer and resets preview fields (preview_idx = -1).
void ov_cover_free_preview(OvCoverState *st);

#ifdef __cplusplus
}
#endif
