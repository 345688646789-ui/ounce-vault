#pragma once
// OunceVault touchscreen support (Switch / Switch 2 handheld).
// Immediate-mode hit-box registry: ov_ui2.c registers every clickable element with the
// exact rect it was drawn with, so hit-testing is pixel-accurate. Two tables are kept:
// the one being built by the current render, and the committed one from the last
// completed render, which is what touch samples (polled before rendering) are tested against.
#include <stdbool.h>
#include <stdint.h>

#define OV_TOUCH_W          1280
#define OV_TOUCH_H          720
#define OV_TOUCH_TAP_SLOP   16     // movement below this (px, euclidean) is a tap
#define OV_TOUCH_MAX_HITS   192

typedef enum {
    OV_HIT_NONE = 0,
    OV_HIT_TAB,        // top navigation tab, index = V2Tab
    OV_HIT_SUBTAB,     // sub-view pill, index = target view, arg = OvTouchSub
    OV_HIT_ROW,        // list row, index = absolute item index, arg = OvTouchList
    OV_HIT_SCROLL,     // scrollable list region, arg = OvTouchList, index = row height px
    OV_HIT_KEY,        // button / hint pill, buttons = OvTouchKey mask
    OV_HIT_OUTSIDE,    // dimmed backdrop of a modal -> B (close / cancel)
    OV_HIT_PANEL,      // modal panel body: absorbs taps, no action
    OV_HIT_TARGET,     // Games tab / preflight: toggle install target NAND <-> SD Card (HOME)
} OvHitKind;

typedef enum {
    OV_SUB_GAMES = 1,  // Games: Dumps / HOME / Incomplete
    OV_SUB_KAIHEN,     // kaiHEN: Plugins / Mods / Install Mods
    OV_SUB_FILES,      // Files: NAND USER / SD CARD
    OV_SUB_SAVES,      // Save Data Manager: 3 modes
    OV_SUB_EXTRAS,     // Extras Finder: All / Updates / DLC / Mods / Saves / Covers
} OvTouchSub;

typedef enum {
    OV_LIST_NONE = 0,
    OV_LIST_APPS,
    OV_LIST_NUP_DUMPS,
    OV_LIST_HOME,
    OV_LIST_INCOMPLETE,
    OV_LIST_FWD,
    OV_LIST_KH_PLUGINS,
    OV_LIST_KH_MODS,
    OV_LIST_MODINST,
    OV_LIST_FILES,
    OV_LIST_LOG,
    OV_LIST_SAVE_SLOTS,
    OV_LIST_SAVE_BACKUPS,
    OV_LIST_SAVE_FOUND,
    OV_LIST_COVER,
    OV_LIST_MOD_PICK,
    OV_LIST_THEMES,
    OV_LIST_LAYOUTS,
    OV_LIST_BGM,
    OV_LIST_EXTRAS,
} OvTouchList;

// Abstract keys (independent of libnx so the gesture engine is host-testable).
enum {
    OV_KEY_A     = 1u << 0,
    OV_KEY_B     = 1u << 1,
    OV_KEY_X     = 1u << 2,
    OV_KEY_Y     = 1u << 3,
    OV_KEY_L     = 1u << 4,
    OV_KEY_R     = 1u << 5,
    OV_KEY_ZL    = 1u << 6,
    OV_KEY_ZR    = 1u << 7,
    OV_KEY_PLUS  = 1u << 8,
    OV_KEY_MINUS = 1u << 9,
    OV_KEY_LEFT  = 1u << 10,  // D-pad Left (Files: cancel move)
    OV_KEY_RIGHT = 1u << 11,  // D-pad Right (Files: move / move here)
    OV_KEY_L3    = 1u << 12,  // Left Stick press (Arcade launch)
};

typedef struct {
    int16_t  x, y, w, h;
    uint8_t  kind;
    uint8_t  modal;    // registered while a modal layer was open
    int16_t  index;
    int16_t  arg;
    uint32_t buttons;
} OvHit;

typedef struct {
    uint32_t keys;         // keys injected by taps on buttons / backdrop
    bool     tap;          // a non-key tap happened (tab / subtab / row)
    uint8_t  tap_kind;     // OvHitKind of the tapped element (OV_HIT_NONE if empty space)
    int      tap_index;
    int      tap_arg;
    int      scroll_steps; // >0 = towards later items (finger dragged up), <0 = earlier
    int      scroll_list;  // OvTouchList
} OvTouchOut;

// Registry (called from the renderer)
void ov_touch_begin_frame(void);
void ov_touch_end_frame(void);
void ov_touch_set_modal_layer(bool on);
void ov_touch_add(int kind, int x, int y, int w, int h, int index, int arg, uint32_t buttons);
void ov_touch_add_key(int x, int y, int w, int h, uint32_t keys);

// Gesture engine. ov_touch_sample() is fed one touch-screen sample (primary finger).
// Results accumulate until ov_touch_take() returns and clears them.
void ov_touch_sample(int count, int x, int y, uint32_t finger_id);
void ov_touch_take(OvTouchOut *out);
void ov_touch_set_blocked(bool blocked);   // ignore touch (e.g. USB-C direct install busy)
void ov_touch_reset(void);
bool ov_touch_finger_down(uint32_t *finger_id);  // true while a finger gesture is tracked

// Hit test against the committed layout. Returns NULL when nothing matches.
const OvHit *ov_touch_hit(int x, int y);
bool ov_touch_layout_is_modal(void);
int  ov_touch_committed_count(void);

// List-row tap policy: false = first tap only selects, true = tap on the already-selected row activates (A).
bool ov_touch_row_activates(int selected_index, int tapped_index);
