// Host unit test for OunceVault touch gesture engine.
#include "ov_touch.h"
#include <stdio.h>
#include <string.h>

static int fails = 0, checks = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void commit_basic(void) {
    ov_touch_begin_frame();
    ov_touch_add(OV_HIT_TAB, 470, 14, 100, 42, 1, 0, 0);
    ov_touch_add(OV_HIT_SCROLL, 28, 154, 1224, 488, 70, OV_LIST_NUP_DUMPS, 0);
    ov_touch_add(OV_HIT_ROW, 40, 204, 1200, 62, 0, OV_LIST_NUP_DUMPS, 0);
    ov_touch_add(OV_HIT_ROW, 40, 274, 1200, 62, 1, OV_LIST_NUP_DUMPS, 0);
    ov_touch_add_key(28, 672, 80, 24, OV_KEY_A);
    ov_touch_end_frame();
}

static void commit_modal(void) {
    ov_touch_begin_frame();
    // background
    ov_touch_add(OV_HIT_TAB, 470, 14, 100, 42, 1, 0, 0);
    ov_touch_add(OV_HIT_ROW, 40, 204, 1200, 62, 3, OV_LIST_HOME, 0);
    // modal layer
    ov_touch_set_modal_layer(true);
    ov_touch_add(OV_HIT_OUTSIDE, 0, 0, 1280, 720, 0, 0, 0);
    ov_touch_add(OV_HIT_PANEL, 260, 235, 760, 250, 0, 0, 0);
    ov_touch_add_key(288, 437, 120, 24, OV_KEY_A);
    ov_touch_add_key(460, 437, 120, 24, OV_KEY_B);
    ov_touch_end_frame();
}

static OvTouchOut tap(int x, int y) {
    ov_touch_sample(1, x, y, 1);
    ov_touch_sample(0, x, y, 1);
    OvTouchOut o;
    ov_touch_take(&o);
    return o;
}

int main(void) {
    ov_touch_reset();
    commit_basic();

    // Tab tap
    OvTouchOut o = tap(500, 30);
    CHECK(o.tap && o.tap_kind == OV_HIT_TAB && o.tap_index == 1, "tab tap");

    // Row tap
    o = tap(100, 220);
    CHECK(o.tap && o.tap_kind == OV_HIT_ROW && o.tap_index == 0 && o.tap_arg == OV_LIST_NUP_DUMPS, "row tap");

    // Button tap injects key, not a semantic tap
    o = tap(40, 680);
    CHECK(!o.tap && (o.keys & OV_KEY_A), "button key");

    // Empty space: nothing
    o = tap(10, 10);
    CHECK(!o.tap && o.keys == 0, "empty tap");

    // Small jitter < 16 px is still a tap
    ov_touch_sample(1, 100, 220, 1);
    ov_touch_sample(1, 108, 226, 1);
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(o.tap && o.tap_kind == OV_HIT_ROW && o.tap_index == 0, "jitter tap");

    // Vertical drag >= 16 px scrolls and does not tap on release
    ov_touch_sample(1, 100, 300, 1);
    ov_touch_sample(1, 100, 280, 1);   // up 20 px -> start drag, 20 < 70 so no step yet
    ov_touch_take(&o);
    CHECK(o.scroll_steps == 0 && !o.tap, "drag start no step");
    ov_touch_sample(1, 102, 220, 1);   // total up 80 px -> 1 step of 70
    ov_touch_take(&o);
    CHECK(o.scroll_steps == 1 && o.scroll_list == OV_LIST_NUP_DUMPS, "drag step down list, got %d", o.scroll_steps);
    ov_touch_sample(1, 100, 360, 1);   // finger down 140 px from 220 -> earlier items
    ov_touch_take(&o);
    CHECK(o.scroll_steps == -1, "drag reverse steps, got %d", o.scroll_steps);
    ov_touch_sample(0, 100, 360, 1);
    ov_touch_take(&o);
    CHECK(!o.tap && o.keys == 0, "no tap after drag");

    // Horizontal drag is neither tap nor scroll
    ov_touch_sample(1, 100, 220, 1);
    ov_touch_sample(1, 160, 222, 1);
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(!o.tap && o.scroll_steps == 0, "horizontal drag ignored");

    // Modal priority
    commit_modal();
    CHECK(ov_touch_layout_is_modal(), "modal layout");
    const OvHit *h = ov_touch_hit(500, 30);
    CHECK(h && h->kind == OV_HIT_OUTSIDE, "background tab blocked by modal backdrop");
    h = ov_touch_hit(100, 220);
    CHECK(h && h->kind == OV_HIT_OUTSIDE, "background row blocked");
    o = tap(500, 30);
    CHECK(!o.tap && (o.keys & OV_KEY_B), "outside modal tap -> B");
    o = tap(300, 300);
    CHECK(!o.tap && o.keys == 0, "panel absorbs tap");
    o = tap(300, 445);
    CHECK(o.keys & OV_KEY_A, "modal A button");
    o = tap(480, 445);
    CHECK(o.keys & OV_KEY_B, "modal B button");

    // Coordinate clamping
    commit_basic();
    ov_touch_sample(1, -50, -20, 1);
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(!o.tap, "negative coords clamp to corner, no hit");
    // clamp to bottom-right inside? button is not there
    ov_touch_sample(1, 5000, 5000, 1);
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(!o.tap && o.keys == 0, "huge coords clamp");

    // Empty release with no finger down does nothing
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(!o.tap && o.keys == 0 && o.scroll_steps == 0, "spurious release");

    // Multi-finger: second finger does not steal or double-fire; primary lift cancels
    ov_touch_sample(1, 100, 220, 7);
    ov_touch_sample(2, 500, 30, 8);   // different finger reported first
    ov_touch_sample(0, 0, 0, 0);
    ov_touch_take(&o);
    CHECK(!o.tap, "primary lost cancels tap");

    // Blocked touch ignored until release
    ov_touch_set_blocked(true);
    o = tap(500, 30);
    CHECK(!o.tap, "blocked ignores tap");
    ov_touch_set_blocked(false);
    o = tap(500, 30);
    CHECK(o.tap && o.tap_kind == OV_HIT_TAB, "unblocked tap works");

    // Registry cleared each frame
    ov_touch_begin_frame();
    ov_touch_end_frame();
    CHECK(ov_touch_committed_count() == 0, "frame clear");
    o = tap(500, 30);
    CHECK(!o.tap, "no hits after clear");

    CHECK(!ov_touch_row_activates(2, 5), "first tap on unselected row selects");
    CHECK(ov_touch_row_activates(5, 5), "second tap on selected row activates");
    CHECK(!ov_touch_row_activates(5, 4), "tap on another row only selects");

    printf("%d/%d checks passed\n", checks - fails, checks);
    return fails ? 1 : 0;
}
