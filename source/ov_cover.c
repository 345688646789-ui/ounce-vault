// OunceVault — Custom Game Cover / HOME Icon Replacement
// Scans user:/project_spider/covers/ (MTP) and sdmc:/switch/ouncevault/covers/,
// decodes JPG/PNG on heap, center-crops & resizes to 256x256, encodes baseline
// 4:2:0 YCbCr JPEG (<= 100 KB), and updates the title's Control NCA(s) via SeedSwap.
#include "ov_cover.h"
#include "ov_fs.h"
#include "ov_gfx.h"
#include "ov_safety.h"
#include "stb_image.h"
#include "stb_image_write.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef __SWITCH__
#include "ov_keyscan.h"
#include "util.h"
#include "home.h"
#include "platform.h"
#endif

void app_log(const char *fmt, ...);

static bool is_cover_ext(const char *name) {
    if (!name || !name[0] || name[0] == '.') return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".jpg") == 0 ||
           strcasecmp(dot, ".jpeg") == 0 ||
           strcasecmp(dot, ".png") == 0;
}

static int cmp_cover_file(const void *a, const void *b) {
    const OvCoverFile *fa = (const OvCoverFile *)a;
    const OvCoverFile *fb = (const OvCoverFile *)b;
    if (fa->from_sd != fb->from_sd) return fa->from_sd ? 1 : -1; // NAND MTP folder first
    return strcasecmp(fa->name, fb->name);
}

static void scan_user_covers(OvCoverState *st) {
    // Auto-create user:/project_spider/covers so user can drop images via USB-C/OpenMTP.
    ov_fs_mkdir_p_safe(OV_COVERS_USER_DIR);

    DIR *d = opendir(OV_COVERS_USER_DIR);
    if (!d) return;

    int start_idx = st->count;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && st->count < OV_COVER_MAX_ITEMS) {
        if (!is_cover_ext(ent->d_name)) continue;
        OvCoverFile *f = &st->items[st->count++];
        memset(f, 0, sizeof(*f));
        snprintf(f->name, sizeof(f->name), "%.127s", ent->d_name);
        snprintf(f->path, sizeof(f->path), "%s/%.240s", OV_COVERS_USER_DIR, ent->d_name);
        f->from_sd = false;
    }
    // Close DIR before any stat/file calls (no concurrent FsDir + FsFile handles).
    closedir(d);

    // Filter to regular files and fetch sizes after directory handle is closed.
    int write_idx = start_idx;
    for (int i = start_idx; i < st->count; i++) {
        struct stat sb;
        if (stat(st->items[i].path, &sb) == 0 && S_ISREG(sb.st_mode) && sb.st_size > 0) {
            st->items[i].size = (uint64_t)sb.st_size;
            if (write_idx != i) st->items[write_idx] = st->items[i];
            write_idx++;
        }
    }
    st->count = write_idx;
}

static void scan_sd_covers(OvCoverState *st) {
#ifdef __SWITCH__
    VfsEntry *ents = NULL;
    int cnt = 0;
    if (vfs_list(VFS_SD, OV_COVERS_SD_DIR, &ents, &cnt) != 0 || !ents) return;
    for (int i = 0; i < cnt && st->count < OV_COVER_MAX_ITEMS; i++) {
        if (ents[i].is_dir || !is_cover_ext(ents[i].name) || ents[i].size <= 0) continue;
        OvCoverFile *f = &st->items[st->count++];
        memset(f, 0, sizeof(*f));
        snprintf(f->name, sizeof(f->name), "%.127s", ents[i].name);
        snprintf(f->path, sizeof(f->path), "%s/%.240s", OV_COVERS_SD_DIR, ents[i].name);
        f->size = (uint64_t)ents[i].size;
        f->from_sd = true;
    }
    free(ents);
#else
    (void)st;
#endif
}

void ov_cover_scan(OvCoverState *st, uint64_t app_id, const char *title_name, bool user_mounted) {
    if (!st) return;
    ov_cover_free_preview(st); // memset below would otherwise leak the preview buffer
    memset(st, 0, sizeof(*st));
    st->preview_idx = -1;
    st->app_id = app_id & ~0xFFFull;
    if (title_name && title_name[0]) {
        snprintf(st->title_name, sizeof(st->title_name), "%.127s", title_name);
    } else {
        snprintf(st->title_name, sizeof(st->title_name), "%016llX", (unsigned long long)st->app_id);
    }
#ifdef __SWITCH__
    st->has_backup = home_has_kept_icon(st->app_id);
#endif
    if (user_mounted) scan_user_covers(st);
    scan_sd_covers(st);
    if (st->count > 1) {
        qsort(st->items, (size_t)st->count, sizeof(st->items[0]), cmp_cover_file);
    }
}

static uint8_t *read_cover_bytes(const char *path, bool from_sd, size_t *out_len, char *err, size_t errn) {
    *out_len = 0;
#ifdef __SWITCH__
    if (from_sd) {
        int64_t sz = 0;
        bool is_dir = false;
        if (vfs_stat(VFS_SD, path, &is_dir, &sz) != 0 || is_dir || sz <= 0) {
            snprintf(err, errn, "Cannot stat SD cover file.");
            return NULL;
        }
        if ((uint64_t)sz > OV_COVER_MAX_SRC_BYTES) {
            snprintf(err, errn, "Image file is too large (max %u MB).",
                     (unsigned)(OV_COVER_MAX_SRC_BYTES / (1024 * 1024)));
            return NULL;
        }
        uint8_t *buf = (uint8_t *)malloc((size_t)sz);
        if (!buf) {
            snprintf(err, errn, "Out of memory reading cover image.");
            return NULL;
        }
        VfsFile *vf = vfs_open(VFS_SD, path, false);
        if (!vf) {
            free(buf);
            snprintf(err, errn, "Cannot open SD cover file.");
            return NULL;
        }
        size_t done = 0;
        while (done < (size_t)sz) {
            size_t chunk = (size_t)sz - done;
            if (chunk > (256 * 1024)) chunk = 256 * 1024;
            size_t got = 0;
            if (vfs_read(vf, (int64_t)done, buf + done, chunk, &got) != 0 || got == 0) {
                vfs_close(vf);
                free(buf);
                snprintf(err, errn, "Short read on SD cover file.");
                return NULL;
            }
            done += got;
        }
        vfs_close(vf);
        *out_len = (size_t)sz;
        return buf;
    }
#else
    (void)from_sd;
#endif
    struct stat sb;
    if (stat(path, &sb) != 0 || !S_ISREG(sb.st_mode) || sb.st_size <= 0) {
        snprintf(err, errn, "Cannot read cover file.");
        return NULL;
    }
    if ((uint64_t)sb.st_size > OV_COVER_MAX_SRC_BYTES) {
        snprintf(err, errn, "Image file is too large (max %u MB).",
                 (unsigned)(OV_COVER_MAX_SRC_BYTES / (1024 * 1024)));
        return NULL;
    }
    size_t sz = (size_t)sb.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        snprintf(err, errn, "Out of memory reading cover image.");
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        free(buf);
        snprintf(err, errn, "Cannot open cover file.");
        return NULL;
    }
    size_t rd = fread(buf, 1, sz, fp);
    fclose(fp);
    if (rd != sz) {
        free(buf);
        snprintf(err, errn, "Short read on cover file.");
        return NULL;
    }
    *out_len = sz;
    return buf;
}

static void crop_and_resize_rgba_to_rgb(const uint8_t *src, int w, int h, uint8_t *dst_rgb, int dst_dim) {
    const int side = (w < h) ? w : h;
    const int x0 = (w - side) / 2;
    const int y0 = (h - side) / 2;

    if (side > dst_dim) {
        // Area-box downsampling for crisp, alias-free downscaling from large artwork
        const float scale = (float)side / (float)dst_dim;
        for (int dy = 0; dy < dst_dim; dy++) {
            float fy0 = (float)y0 + (float)dy * scale;
            float fy1 = (float)y0 + (float)(dy + 1) * scale;
            int sy0 = (int)floorf(fy0);
            int sy1 = (int)ceilf(fy1);
            if (sy0 < y0) sy0 = y0;
            if (sy1 > y0 + side) sy1 = y0 + side;
            if (sy1 <= sy0) sy1 = sy0 + 1;

            for (int dx = 0; dx < dst_dim; dx++) {
                float fx0 = (float)x0 + (float)dx * scale;
                float fx1 = (float)x0 + (float)(dx + 1) * scale;
                int sx0 = (int)floorf(fx0);
                int sx1 = (int)ceilf(fx1);
                if (sx0 < x0) sx0 = x0;
                if (sx1 > x0 + side) sx1 = x0 + side;
                if (sx1 <= sx0) sx1 = sx0 + 1;

                uint64_t sr = 0, sg = 0, sb = 0, cnt = 0;
                for (int sy = sy0; sy < sy1; sy++) {
                    const uint8_t *row = src + ((size_t)sy * (size_t)w + (size_t)sx0) * 4u;
                    for (int sx = sx0; sx < sx1; sx++) {
                        uint32_t a = row[3];
                        sr += (row[0] * a + 127u) / 255u;
                        sg += (row[1] * a + 127u) / 255u;
                        sb += (row[2] * a + 127u) / 255u;
                        cnt++;
                        row += 4;
                    }
                }
                uint8_t *out = dst_rgb + ((size_t)dy * (size_t)dst_dim + (size_t)dx) * 3u;
                out[0] = (uint8_t)(cnt ? (sr + cnt / 2) / cnt : 0);
                out[1] = (uint8_t)(cnt ? (sg + cnt / 2) / cnt : 0);
                out[2] = (uint8_t)(cnt ? (sb + cnt / 2) / cnt : 0);
            }
        }
    } else {
        // Bilinear interpolation for 1:1 or upscaling
        for (int dy = 0; dy < dst_dim; dy++) {
            float fy = ((float)dy + 0.5f) * (float)side / (float)dst_dim - 0.5f;
            if (fy < 0.0f) fy = 0.0f;
            int iy0 = (int)floorf(fy);
            int iy1 = iy0 + 1;
            float wy = fy - (float)iy0;
            if (iy0 >= side) iy0 = side - 1;
            if (iy1 >= side) iy1 = side - 1;
            int py0 = y0 + iy0, py1 = y0 + iy1;

            for (int dx = 0; dx < dst_dim; dx++) {
                float fx = ((float)dx + 0.5f) * (float)side / (float)dst_dim - 0.5f;
                if (fx < 0.0f) fx = 0.0f;
                int ix0 = (int)floorf(fx);
                int ix1 = ix0 + 1;
                float wx = fx - (float)ix0;
                if (ix0 >= side) ix0 = side - 1;
                if (ix1 >= side) ix1 = side - 1;
                int px0 = x0 + ix0, px1 = x0 + ix1;

                const uint8_t *p00 = src + ((size_t)py0 * (size_t)w + (size_t)px0) * 4u;
                const uint8_t *p10 = src + ((size_t)py0 * (size_t)w + (size_t)px1) * 4u;
                const uint8_t *p01 = src + ((size_t)py1 * (size_t)w + (size_t)px0) * 4u;
                const uint8_t *p11 = src + ((size_t)py1 * (size_t)w + (size_t)px1) * 4u;

                float w00 = (1.0f - wx) * (1.0f - wy);
                float w10 = wx * (1.0f - wy);
                float w01 = (1.0f - wx) * wy;
                float w11 = wx * wy;

                uint8_t *out = dst_rgb + ((size_t)dy * (size_t)dst_dim + (size_t)dx) * 3u;
                for (int ch = 0; ch < 3; ch++) {
                    float c00 = (float)p00[ch] * ((float)p00[3] / 255.0f);
                    float c10 = (float)p10[ch] * ((float)p10[3] / 255.0f);
                    float c01 = (float)p01[ch] * ((float)p01[3] / 255.0f);
                    float c11 = (float)p11[ch] * ((float)p11[3] / 255.0f);
                    float val = c00 * w00 + c10 * w10 + c01 * w01 + c11 * w11 + 0.5f;
                    if (val < 0.0f) val = 0.0f;
                    if (val > 255.0f) val = 255.0f;
                    out[ch] = (uint8_t)val;
                }
            }
        }
    }
}

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    bool     oom;
} JpgMemSink;

static void jpg_sink_write(void *ctx, void *data, int size) {
    JpgMemSink *s = (JpgMemSink *)ctx;
    if (!s || s->oom || size <= 0) return;
    size_t need = s->len + (size_t)size;
    if (need > s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 32768;
        while (ncap < need) ncap *= 2;
        uint8_t *nb = (uint8_t *)realloc(s->buf, ncap);
        if (!nb) {
            s->oom = true;
            return;
        }
        s->buf = nb;
        s->cap = ncap;
    }
    memcpy(s->buf + s->len, data, (size_t)size);
    s->len += (size_t)size;
}

bool ov_cover_encode_file_dim(const char *path, bool from_sd, int target_dim,
                              uint8_t **out_jpg, size_t *out_len,
                              char *err, size_t errn) {
    if (target_dim <= 0) target_dim = OV_COVER_TARGET_DIM;
    if (!path || !out_jpg || !out_len) return false;
    *out_jpg = NULL;
    *out_len = 0;

    size_t raw_len = 0;
    uint8_t *raw = read_cover_bytes(path, from_sd, &raw_len, err, errn);
    if (!raw) return false;

    int w = 0, h = 0, comp = 0;
    stbi_uc *rgba = stbi_load_from_memory(raw, (int)raw_len, &w, &h, &comp, 4);
    free(raw);
    if (!rgba || w <= 0 || h <= 0) {
        if (rgba) stbi_image_free(rgba);
        snprintf(err, errn, "Unsupported or corrupt image (need JPG or PNG).");
        return false;
    }
    if (w > 8192 || h > 8192) {
        stbi_image_free(rgba);
        snprintf(err, errn, "Image dimensions too large (%dx%d, max 8192x8192).", w, h);
        return false;
    }

    uint8_t *rgb = (uint8_t *)malloc((size_t)target_dim * (size_t)target_dim * 3u);
    if (!rgb) {
        stbi_image_free(rgba);
        snprintf(err, errn, "Out of memory resizing cover image.");
        return false;
    }
    crop_and_resize_rgba_to_rgb(rgba, w, h, rgb, target_dim);
    stbi_image_free(rgba);

    // Encode baseline non-progressive 4:2:0 YCbCr JFIF JPEG (stb_image_write uses 4:2:0 when quality <= 90).
    static const int qualities[] = { 90, 86, 82, 76, 70, 62, 54, 45, 38 };
    uint8_t *best = NULL;
    size_t best_len = 0;
    for (size_t qi = 0; qi < sizeof(qualities) / sizeof(qualities[0]); qi++) {
        JpgMemSink sink = {0};
        int ok = stbi_write_jpg_to_func(jpg_sink_write, &sink,
                                        target_dim, target_dim,
                                        3, rgb, qualities[qi]);
        if (ok && !sink.oom && sink.buf && sink.len > 0) {
            if (sink.len <= OV_COVER_MAX_JPG_BYTES) {
                best = sink.buf;
                best_len = sink.len;
                break;
            }
        }
        free(sink.buf);
    }
    free(rgb);

    if (!best || best_len == 0) {
        snprintf(err, errn, "Failed to encode %dx%d JPEG under %u KB.",
                 target_dim, target_dim, (unsigned)(OV_COVER_MAX_JPG_BYTES / 1024));
        return false;
    }

    *out_jpg = best;
    *out_len = best_len;
    return true;
}

bool ov_cover_encode_file(const char *path, bool from_sd,
                          uint8_t **out_jpg, size_t *out_len,
                          char *err, size_t errn) {
    return ov_cover_encode_file_dim(path, from_sd, OV_COVER_TARGET_DIM, out_jpg, out_len, err, errn);
}

bool ov_cover_apply(OvCoverState *st, int item_idx, const char *keys_path,
                    char *out_msg, size_t msgn) {
    if (!st || item_idx < 0 || item_idx >= st->count) {
        snprintf(out_msg, msgn, "No cover image selected.");
        return false;
    }
#ifndef __SWITCH__
    (void)keys_path;
    snprintf(out_msg, msgn, "Host preview: applied %s", st->items[item_idx].name);
    snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
    st->last_ok = true;
    return true;
#else
    const OvCoverFile *cf = &st->items[item_idx];
    uint8_t *jpg = NULL;
    size_t jpg_len = 0;
    char err[240] = "";

    int target_dim = ((st->app_id >> 56) == 0x04) ? OV_COVER_TARGET_DIM_SW2 : OV_COVER_TARGET_DIM;
    app_log("COVER: encoding %s -> %dx%d for %016llx (%s)", cf->path, target_dim, target_dim,
            (unsigned long long)st->app_id, st->title_name);
    if (!ov_cover_encode_file_dim(cf->path, cf->from_sd, target_dim, &jpg, &jpg_len, err, sizeof(err))) {
        snprintf(out_msg, msgn, "%.235s", err[0] ? err : "Image conversion failed.");
        snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
        st->last_ok = false;
        app_log("COVER: encode failed: %s", out_msg);
        return false;
    }

    app_log("COVER: encoded %dx%d baseline 4:2:0 JPEG (%zu bytes), updating Control NCA...",
            target_dim, target_dim, jpg_len);
    char live_keys[OV_KEYSCAN_PATH_MAX];
    ov_keyscan_find(live_keys, sizeof(live_keys), SS_ROOT);
    int r = home_set_icon(st->app_id, live_keys, jpg, jpg_len, err, sizeof(err));
    free(jpg);

    st->has_backup = home_has_kept_icon(st->app_id);
    if (r < 0) {
        snprintf(out_msg, msgn, "%.235s", err[0] ? err : "Failed to update Control NCA.");
        snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
        st->last_ok = false;
        app_log("COVER: home_set_icon(%016llx) failed: %s", (unsigned long long)st->app_id, out_msg);
        return false;
    }

    snprintf(out_msg, msgn, "Cover updated for %.64s (%zu KB) — HOME refreshed!",
             st->title_name, (jpg_len + 1023) / 1024);
    snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
    st->last_ok = true;
    app_log("COVER: %s", out_msg);
    return true;
#endif
}

bool ov_cover_restore(OvCoverState *st, const char *keys_path,
                      char *out_msg, size_t msgn) {
    if (!st) return false;
#ifndef __SWITCH__
    (void)keys_path;
    snprintf(out_msg, msgn, "Host preview: restored original cover");
    snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
    st->last_ok = true;
    return true;
#else
    char err[240] = "";
    char live_keys[OV_KEYSCAN_PATH_MAX];
    ov_keyscan_find(live_keys, sizeof(live_keys), SS_ROOT);
    int r = home_set_icon(st->app_id, live_keys, NULL, 0, err, sizeof(err));
    st->has_backup = home_has_kept_icon(st->app_id);
    if (r < 0) {
        snprintf(out_msg, msgn, "%.235s", err[0] ? err : "Failed to restore original cover.");
        snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
        st->last_ok = false;
        app_log("COVER: restore(%016llx) failed: %s", (unsigned long long)st->app_id, out_msg);
        return false;
    }
    snprintf(out_msg, msgn, "Original cover restored for %.64s — HOME refreshed!", st->title_name);
    snprintf(st->last_msg, sizeof(st->last_msg), "%.255s", out_msg);
    st->last_ok = true;
    app_log("COVER: %s", out_msg);
    return true;
#endif
}

// ---------------------------------------------------------------------------
// Live cover preview for the V2_MODAL_COVER picker.
// ---------------------------------------------------------------------------

void ov_cover_free_preview(OvCoverState *st) {
    if (!st) return;
    free(st->preview_rgba);
    st->preview_rgba = NULL;
    st->preview_idx = -1;
    st->preview_w = 0;
    st->preview_h = 0;
    st->src_w = 0;
    st->src_h = 0;
    st->preview_ok = false;
    st->preview_err[0] = '\0';
}

// Box-downscale the 256x256 RGB result (exactly what gets encoded for HOME) to
// dim x dim packed RGBA8888 for display.
static void rgb256_to_preview_rgba(const uint8_t *rgb, uint32_t *dst, int dim) {
    const int sd = OV_COVER_TARGET_DIM;
    for (int dy = 0; dy < dim; dy++) {
        int sy0 = dy * sd / dim;
        int sy1 = (dy + 1) * sd / dim;
        if (sy1 <= sy0) sy1 = sy0 + 1;
        if (sy1 > sd) sy1 = sd;
        for (int dx = 0; dx < dim; dx++) {
            int sx0 = dx * sd / dim;
            int sx1 = (dx + 1) * sd / dim;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            if (sx1 > sd) sx1 = sd;
            uint32_t sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                const uint8_t *p = rgb + ((size_t)sy * (size_t)sd + (size_t)sx0) * 3u;
                for (int sx = sx0; sx < sx1; sx++) {
                    sr += p[0];
                    sg += p[1];
                    sb += p[2];
                    cnt++;
                    p += 3;
                }
            }
            uint32_t half = cnt / 2u;
            dst[(size_t)dy * (size_t)dim + (size_t)dx] =
                ov_rgba((uint8_t)((sr + half) / cnt),
                        (uint8_t)((sg + half) / cnt),
                        (uint8_t)((sb + half) / cnt), 255);
        }
    }
}

static void preview_fail(OvCoverState *st, const char *why) {
    free(st->preview_rgba);
    st->preview_rgba = NULL;
    st->preview_ok = false;
    st->preview_w = 0;
    st->preview_h = 0;
    snprintf(st->preview_err, sizeof(st->preview_err), "%.95s",
             (why && why[0]) ? why : "Preview unavailable");
}

void ov_cover_sync_preview(OvCoverState *st) {
    if (!st) return;
    if (st->count <= 0 || st->sel < 0 || st->sel >= st->count) {
        if (st->preview_rgba || st->preview_idx != -1) ov_cover_free_preview(st);
        return;
    }
    if (st->preview_idx == st->sel) return; // cached (success or failure)

    ov_cover_free_preview(st);
    st->preview_idx = st->sel; // remember failures too, so we don't retry every frame

    const OvCoverFile *cf = &st->items[st->sel];
    char err[96] = "";
    size_t raw_len = 0;
    uint8_t *raw = read_cover_bytes(cf->path, cf->from_sd, &raw_len, err, sizeof(err));
    if (!raw) {
        preview_fail(st, err);
        return;
    }

    int w = 0, h = 0, comp = 0;
    // Header-only dimension check first so absurdly large images are rejected
    // before stb allocates w*h*4 bytes.
    if (!stbi_info_from_memory(raw, (int)raw_len, &w, &h, &comp) || w <= 0 || h <= 0) {
        free(raw);
        preview_fail(st, "Not a valid JPG or PNG image");
        return;
    }
    if (w > 8192 || h > 8192) {
        free(raw);
        st->src_w = w;
        st->src_h = h;
        preview_fail(st, "Image larger than 8192x8192");
        return;
    }
    st->src_w = w;
    st->src_h = h;

    stbi_uc *rgba = stbi_load_from_memory(raw, (int)raw_len, &w, &h, &comp, 4);
    free(raw);
    if (!rgba || w <= 0 || h <= 0) {
        if (rgba) stbi_image_free(rgba);
        preview_fail(st, "Not a valid JPG or PNG image");
        return;
    }
    st->src_w = w;
    st->src_h = h;

    const size_t dim = (size_t)OV_COVER_PREVIEW_DIM;
    uint8_t *rgb256 = (uint8_t *)malloc((size_t)OV_COVER_TARGET_DIM * (size_t)OV_COVER_TARGET_DIM * 3u);
    uint32_t *prev = (uint32_t *)malloc(dim * dim * sizeof(uint32_t));
    if (!rgb256 || !prev) {
        free(rgb256);
        free(prev);
        stbi_image_free(rgba);
        preview_fail(st, "Out of memory building preview.");
        return;
    }
    crop_and_resize_rgba_to_rgb(rgba, w, h, rgb256, OV_COVER_TARGET_DIM);
    stbi_image_free(rgba);
    rgb256_to_preview_rgba(rgb256, prev, OV_COVER_PREVIEW_DIM);
    free(rgb256);

    st->preview_rgba = prev;
    st->preview_w = OV_COVER_PREVIEW_DIM;
    st->preview_h = OV_COVER_PREVIEW_DIM;
    st->preview_ok = true;
    st->preview_err[0] = '\0';
}
