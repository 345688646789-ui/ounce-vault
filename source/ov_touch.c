// OunceVault touchscreen gesture engine + immediate-mode hit-box registry.
#include "ov_touch.h"
#include <string.h>

static OvHit g_build[OV_TOUCH_MAX_HITS];
static int   g_build_n;
static bool  g_build_modal_layer;
static bool  g_build_has_modal;

static OvHit g_live[OV_TOUCH_MAX_HITS];
static int   g_live_n;
static bool  g_live_modal;

typedef struct {
    bool     down;
    bool     dragging;
    bool     ignore;       // primary finger lost / gesture cancelled: wait for full release
    uint32_t finger_id;
    int      sx, sy;
    int      cx, cy;
    int      last_y;
    int      max_d2;       // max squared distance from start
    int      accum;
    bool     in_scroll;
    int      scroll_list;
    int      row_h;
} Gesture;

static Gesture g_g;
static OvTouchOut g_out;
static bool g_blocked;
static bool g_block_until_release;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

void ov_touch_begin_frame(void) {
    g_build_n = 0;
    g_build_modal_layer = false;
    g_build_has_modal = false;
}

void ov_touch_end_frame(void) {
    memcpy(g_live, g_build, sizeof(OvHit) * (size_t)g_build_n);
    g_live_n = g_build_n;
    g_live_modal = g_build_has_modal;
}

void ov_touch_set_modal_layer(bool on) {
    g_build_modal_layer = on;
    if (on) g_build_has_modal = true;
}

void ov_touch_add(int kind, int x, int y, int w, int h, int index, int arg, uint32_t buttons) {
    if (g_build_n >= OV_TOUCH_MAX_HITS || w <= 0 || h <= 0) return;
    OvHit *e = &g_build[g_build_n++];
    e->x = (int16_t)clampi(x, -32000, 32000);
    e->y = (int16_t)clampi(y, -32000, 32000);
    e->w = (int16_t)clampi(w, 0, 32000);
    e->h = (int16_t)clampi(h, 0, 32000);
    e->kind = (uint8_t)kind;
    e->modal = g_build_modal_layer ? 1 : 0;
    e->index = (int16_t)clampi(index, -32000, 32000);
    e->arg = (int16_t)arg;
    e->buttons = buttons;
}

void ov_touch_add_key(int x, int y, int w, int h, uint32_t keys) {
    ov_touch_add(OV_HIT_KEY, x, y, w, h, 0, 0, keys);
}

static bool contains(const OvHit *e, int x, int y) {
    return x >= e->x && y >= e->y && x < e->x + e->w && y < e->y + e->h;
}

static bool eligible(const OvHit *e) {
    return !g_live_modal || e->modal;
}

const OvHit *ov_touch_hit(int x, int y) {
    for (int i = g_live_n - 1; i >= 0; i--) {
        const OvHit *e = &g_live[i];
        if (e->kind == OV_HIT_SCROLL) continue;   // regions never win a tap over rows
        if (eligible(e) && contains(e, x, y)) return e;
    }
    return NULL;
}

static const OvHit *scroll_region_at(int x, int y) {
    for (int i = g_live_n - 1; i >= 0; i--) {
        const OvHit *e = &g_live[i];
        if (e->kind == OV_HIT_SCROLL && eligible(e) && contains(e, x, y)) return e;
    }
    return NULL;
}

bool ov_touch_layout_is_modal(void) { return g_live_modal; }
int  ov_touch_committed_count(void) { return g_live_n; }

static void clear_out(void) { memset(&g_out, 0, sizeof(g_out)); }

void ov_touch_reset(void) {
    memset(&g_g, 0, sizeof(g_g));
    clear_out();
    g_block_until_release = false;
}

void ov_touch_set_blocked(bool blocked) {
    if (blocked && !g_blocked) {
        // Drop any gesture in flight; require a fresh touch after unblocking.
        if (g_g.down) g_block_until_release = true;
        memset(&g_g, 0, sizeof(g_g));
        clear_out();
    }
    g_blocked = blocked;
}

static void fire_tap(int x, int y) {
    const OvHit *e = ov_touch_hit(x, y);
    if (!e) return;
    if (e->kind == OV_HIT_KEY) {
        g_out.keys |= e->buttons;
        return;
    }
    if (e->kind == OV_HIT_OUTSIDE) {
        g_out.keys |= OV_KEY_B;
        return;
    }
    if (e->kind == OV_HIT_PANEL) return;
    g_out.tap = true;
    g_out.tap_kind = e->kind;
    g_out.tap_index = e->index;
    g_out.tap_arg = e->arg;
}

static void begin_gesture(int x, int y, uint32_t fid) {
    memset(&g_g, 0, sizeof(g_g));
    g_g.down = true;
    g_g.finger_id = fid;
    g_g.sx = g_g.cx = x;
    g_g.sy = g_g.cy = g_g.last_y = y;
    const OvHit *sr = scroll_region_at(x, y);
    if (sr) {
        g_g.in_scroll = true;
        g_g.scroll_list = sr->arg;
        g_g.row_h = sr->index > 8 ? sr->index : 8;
    }
}

static void end_gesture(void) {
    if (g_g.down && !g_g.dragging && !g_g.ignore &&
        g_g.max_d2 < OV_TOUCH_TAP_SLOP * OV_TOUCH_TAP_SLOP) {
        fire_tap(g_g.cx, g_g.cy);
    }
    memset(&g_g, 0, sizeof(g_g));
}

void ov_touch_sample(int count, int x, int y, uint32_t finger_id) {
    x = clampi(x, 0, OV_TOUCH_W - 1);
    y = clampi(y, 0, OV_TOUCH_H - 1);

    if (count <= 0) {
        if (g_g.down && !g_blocked && !g_block_until_release) end_gesture();
        else memset(&g_g, 0, sizeof(g_g));
        g_block_until_release = false;
        return;
    }
    if (g_blocked || g_block_until_release) {
        g_block_until_release = true;
        return;
    }

    if (!g_g.down) {
        begin_gesture(x, y, finger_id);
        return;
    }
    if (g_g.ignore) return;
    if (finger_id != g_g.finger_id) {
        // Primary finger lifted while another finger stays down: cancel, no tap.
        g_g.ignore = true;
        return;
    }

    g_g.cx = x;
    g_g.cy = y;
    int dx = x - g_g.sx, dy = y - g_g.sy;
    int d2 = dx * dx + dy * dy;
    if (d2 > g_g.max_d2) g_g.max_d2 = d2;

    if (!g_g.dragging && g_g.in_scroll &&
        (dy >= OV_TOUCH_TAP_SLOP || dy <= -OV_TOUCH_TAP_SLOP) &&
        ((dy < 0 ? -dy : dy) >= (dx < 0 ? -dx : dx))) {
        g_g.dragging = true;
        g_g.accum = dy;          // include travel since touch-down
        g_g.last_y = y;
    } else if (g_g.dragging) {
        g_g.accum += y - g_g.last_y;
        g_g.last_y = y;
    }
    if (g_g.dragging) {
        // Finger moving up (negative dy) reveals later items -> positive steps.
        while (g_g.accum <= -g_g.row_h) { g_out.scroll_steps += 1; g_g.accum += g_g.row_h; }
        while (g_g.accum >= g_g.row_h)  { g_out.scroll_steps -= 1; g_g.accum -= g_g.row_h; }
        g_out.scroll_list = g_g.scroll_list;
    }
}

void ov_touch_take(OvTouchOut *out) {
    if (out) *out = g_out;
    clear_out();
}

bool ov_touch_finger_down(uint32_t *finger_id) {
    if (finger_id) *finger_id = g_g.finger_id;
    return g_g.down;
}

bool ov_touch_row_activates(int selected_index, int tapped_index) {
    return selected_index == tapped_index;
}
