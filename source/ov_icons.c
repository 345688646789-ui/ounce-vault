// OunceVault — Bounded LRU Game Icon Cache (48x48 RGBA8888)
// Decodes JPEG/PNG icons ONCE via vendored stb_image and evicts LRU entries on scroll.
#include "ov_icons.h"
#include "ov_keyscan.h"
#include "stb_image.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef __SWITCH__
#include <switch.h>
#include "platform.h"
#include "util.h"
#include "nup.h"
#include "pkg.h"
#endif

typedef enum {
    ICON_KEY_EMPTY = 0,
    ICON_KEY_DUMP,
    ICON_KEY_HOME,
} IconKeyKind;

typedef struct {
    IconKeyKind kind;
    uint64_t    app_id;
    char        path[512];
    uint64_t    last_used;
    bool        valid; // false = negative-cached (no icon or decode failed)
    int         w, h;
    uint32_t   *rgba;  // OV_ICON_DIM * OV_ICON_DIM pixels when valid
} IconSlot;

static IconSlot g_slots[OV_ICON_CACHE_SLOTS];
static uint64_t g_lru_clock = 1;
static bool     g_inited = false;
#ifdef __SWITCH__
static bool     g_ns_ready = false;
#endif

void ov_icons_init(void) {
    if (g_inited) return;
    memset(g_slots, 0, sizeof(g_slots));
    g_lru_clock = 1;
#ifdef __SWITCH__
    g_ns_ready = R_SUCCEEDED(nsInitialize());
#endif
    g_inited = true;
}

void ov_icons_invalidate_all(void) {
    for (int i = 0; i < OV_ICON_CACHE_SLOTS; i++) {
        free(g_slots[i].rgba);
        memset(&g_slots[i], 0, sizeof(g_slots[i]));
    }
}

void ov_icons_shutdown(void) {
    if (!g_inited) return;
    ov_icons_invalidate_all();
#ifdef __SWITCH__
    if (g_ns_ready) {
        nsExit();
        g_ns_ready = false;
    }
#endif
    g_inited = false;
}

static IconSlot *find_dump_slot(const char *path) {
    if (!path || !path[0]) return NULL;
    for (int i = 0; i < OV_ICON_CACHE_SLOTS; i++) {
        if (g_slots[i].kind == ICON_KEY_DUMP && strcmp(g_slots[i].path, path) == 0)
            return &g_slots[i];
    }
    return NULL;
}

static IconSlot *find_home_slot(uint64_t app_id) {
    if (!app_id) return NULL;
    for (int i = 0; i < OV_ICON_CACHE_SLOTS; i++) {
        if (g_slots[i].kind == ICON_KEY_HOME && g_slots[i].app_id == app_id)
            return &g_slots[i];
    }
    return NULL;
}

static IconSlot *alloc_lru_slot(void) {
    int victim = 0;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < OV_ICON_CACHE_SLOTS; i++) {
        if (g_slots[i].kind == ICON_KEY_EMPTY) {
            victim = i;
            break;
        }
        if (g_slots[i].last_used < oldest) {
            oldest = g_slots[i].last_used;
            victim = i;
        }
    }
    free(g_slots[victim].rgba);
    memset(&g_slots[victim], 0, sizeof(g_slots[victim]));
    g_slots[victim].last_used = ++g_lru_clock;
    return &g_slots[victim];
}

const uint32_t *ov_icons_lookup_dump(const char *path, int *out_w, int *out_h) {
    IconSlot *s = find_dump_slot(path);
    if (!s) return NULL;
    s->last_used = ++g_lru_clock;
    if (!s->valid || !s->rgba) return NULL;
    if (out_w) *out_w = s->w;
    if (out_h) *out_h = s->h;
    return s->rgba;
}

const uint32_t *ov_icons_lookup_home(uint64_t app_id, int *out_w, int *out_h) {
    IconSlot *s = find_home_slot(app_id);
    if (!s) return NULL;
    s->last_used = ++g_lru_clock;
    if (!s->valid || !s->rgba) return NULL;
    if (out_w) *out_w = s->w;
    if (out_h) *out_h = s->h;
    return s->rgba;
}

bool ov_icons_has_dump(const char *path) {
    return find_dump_slot(path) != NULL;
}

bool ov_icons_has_home(uint64_t app_id) {
    return find_home_slot(app_id) != NULL;
}

static uint32_t *decode_and_downscale(const uint8_t *img_bytes, size_t img_size) {
    if (!img_bytes || img_size < 16 || img_size > (2u << 20)) return NULL;
    int sw = 0, sh = 0, comp = 0;
    unsigned char *pix = stbi_load_from_memory(img_bytes, (int)img_size, &sw, &sh, &comp, 4);
    if (!pix || sw <= 0 || sh <= 0) {
        if (pix) stbi_image_free(pix);
        return NULL;
    }

    uint32_t *dst = (uint32_t *)malloc((size_t)OV_ICON_DIM * (size_t)OV_ICON_DIM * sizeof(uint32_t));
    if (!dst) {
        stbi_image_free(pix);
        return NULL;
    }

    // Box/bilinear downscale into OV_ICON_DIM x OV_ICON_DIM RGBA8888
    float sx = (float)sw / (float)OV_ICON_DIM;
    float sy = (float)sh / (float)OV_ICON_DIM;
    for (int y = 0; y < OV_ICON_DIM; y++) {
        float y0f = y * sy;
        float y1f = (y + 1) * sy;
        int iy0 = (int)y0f;
        int iy1 = (int)ceilf(y1f);
        if (iy1 <= iy0) iy1 = iy0 + 1;
        if (iy1 > sh) iy1 = sh;
        for (int x = 0; x < OV_ICON_DIM; x++) {
            float x0f = x * sx;
            float x1f = (x + 1) * sx;
            int ix0 = (int)x0f;
            int ix1 = (int)ceilf(x1f);
            if (ix1 <= ix0) ix1 = ix0 + 1;
            if (ix1 > sw) ix1 = sw;
            uint32_t sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
            for (int py = iy0; py < iy1; py++) {
                const unsigned char *row = pix + ((size_t)py * (size_t)sw + (size_t)ix0) * 4u;
                for (int px = ix0; px < ix1; px++) {
                    sr += row[0];
                    sg += row[1];
                    sb += row[2];
                    sa += row[3];
                    row += 4;
                    cnt++;
                }
            }
            if (cnt == 0) cnt = 1;
            uint32_t r = (sr + cnt / 2) / cnt;
            uint32_t g = (sg + cnt / 2) / cnt;
            uint32_t b = (sb + cnt / 2) / cnt;
            uint32_t a = (sa + cnt / 2) / cnt;
            dst[y * OV_ICON_DIM + x] = r | (g << 8) | (b << 16) | (a << 24);
        }
    }

    stbi_image_free(pix);
    return dst;
}

#ifdef __SWITCH__
static int icon_vfs_read(void *user, uint64_t off, void *buf, size_t n) {
    VfsFile *f = (VfsFile *)user;
    size_t got = 0;
    if (vfs_read(f, (int64_t)off, buf, n, &got) != 0 || got != n) return -1;
    return 0;
}

bool ov_icons_load_dump(const char *path, const char *keys_path) {
    if (!g_inited || !path || !path[0]) return false;
    if (find_dump_slot(path)) return false;

    IconSlot *slot = alloc_lru_slot();
    slot->kind = ICON_KEY_DUMP;
    snprintf(slot->path, sizeof(slot->path), "%.511s", path);
    slot->valid = false;

    VfsFile *f = vfs_open(VFS_SD, path, false);
    if (!f) return true;
    int64_t sz = vfs_size(f);
    if (sz <= 0) {
        vfs_close(f);
        return true;
    }

    uint8_t *jpg = NULL;
    size_t jpg_sz = 0;
    char err[160] = "";

    if (nup_is_name(path)) {
        Nup *nup = nup_open(icon_vfs_read, f, (uint64_t)sz, err, sizeof(err));
        if (nup) {
            if (!nup_icon(nup, &jpg, &jpg_sz)) {
                jpg = NULL;
                jpg_sz = 0;
            }
            nup_close(nup);
        }
    } else {
        char live_keys[OV_KEYSCAN_PATH_MAX];
        ov_keyscan_find_passive(live_keys, sizeof(live_keys), SS_ROOT);
        char *keys = live_keys[0] ? keys_read(live_keys) : NULL;
        if (keys) {
            Pkg *pkg = pkg_open(icon_vfs_read, f, (uint64_t)sz, keys, err, sizeof(err));
            memset(keys, 0, strlen(keys));
            free(keys);
            if (pkg) {
                PkgControl ctl;
                memset(&ctl, 0, sizeof(ctl));
                if (pkg_control(pkg, NULL, 0, &ctl) && ctl.icon && ctl.icon_size > 0) {
                    jpg = ctl.icon;
                    jpg_sz = ctl.icon_size;
                    ctl.icon = NULL; // transfer ownership
                }
                pkg_control_free(&ctl);
                pkg_close(pkg);
            }
        }
    }
    vfs_close(f);

    if (jpg && jpg_sz > 0) {
        uint32_t *rgba = decode_and_downscale(jpg, jpg_sz);
        free(jpg);
        if (rgba) {
            slot->rgba = rgba;
            slot->w = OV_ICON_DIM;
            slot->h = OV_ICON_DIM;
            slot->valid = true;
        }
    }
    return true;
}

bool ov_icons_load_home(uint64_t app_id) {
    if (!g_inited || !app_id) return false;
    if (find_home_slot(app_id)) return false;

    IconSlot *slot = alloc_lru_slot();
    slot->kind = ICON_KEY_HOME;
    slot->app_id = app_id;
    slot->valid = false;

    if (!g_ns_ready) return true;

    NsApplicationControlData *acd = (NsApplicationControlData *)calloc(1, sizeof(NsApplicationControlData));
    if (!acd) return true;

    u64 actual = 0;
    Result rc = nsGetApplicationControlData(NsApplicationControlSource_Storage, app_id, acd, sizeof(*acd), &actual);
    if (R_SUCCEEDED(rc) && actual > sizeof(NacpStruct)) {
        size_t icon_sz = (size_t)(actual - sizeof(NacpStruct));
        if (icon_sz > sizeof(acd->icon)) icon_sz = sizeof(acd->icon);
        uint32_t *rgba = decode_and_downscale(acd->icon, icon_sz);
        if (rgba) {
            slot->rgba = rgba;
            slot->w = OV_ICON_DIM;
            slot->h = OV_ICON_DIM;
            slot->valid = true;
        }
    }
    free(acd);
    return true;
}

#else
// Host PC preview stubs
bool ov_icons_load_dump(const char *path, const char *keys_path) {
    (void)keys_path;
    if (!g_inited || !path || !path[0] || find_dump_slot(path)) return false;
    IconSlot *slot = alloc_lru_slot();
    slot->kind = ICON_KEY_DUMP;
    snprintf(slot->path, sizeof(slot->path), "%.511s", path);
    slot->valid = false;
    return true;
}

bool ov_icons_load_home(uint64_t app_id) {
    if (!g_inited || !app_id || find_home_slot(app_id)) return false;
    IconSlot *slot = alloc_lru_slot();
    slot->kind = ICON_KEY_HOME;
    slot->app_id = app_id;
    slot->valid = false;
    return true;
}
#endif
