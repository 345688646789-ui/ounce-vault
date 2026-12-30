#pragma once
#include "ov_gfx.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    OV_ARCADE_SHOOTER  = 0,
    OV_ARCADE_BREAKOUT = 1,
    OV_ARCADE_RUNNER   = 2,
    OV_ARCADE_SNAKE    = 3,
    OV_ARCADE_FRUIT    = 4,
    OV_ARCADE_GAME_COUNT = 5,
} OvArcadeGame;

enum {
    OV_ARC_LEFT  = 1u << 0,
    OV_ARC_RIGHT = 1u << 1,
    OV_ARC_UP    = 1u << 2,
    OV_ARC_DOWN  = 1u << 3,
    OV_ARC_A     = 1u << 4,
    OV_ARC_B     = 1u << 5,
    OV_ARC_X     = 1u << 6,
    OV_ARC_Y     = 1u << 7,
    OV_ARC_L     = 1u << 8,
    OV_ARC_R     = 1u << 9,
    OV_ARC_ZR    = 1u << 10,
    OV_ARC_PLUS  = 1u << 11,
};

#define OV_ARCADE_MAX_TOUCH_SAMPLES 16

// Overlay layout constants (1280x720)
#define OV_ARC_PLAY_X 24
#define OV_ARC_PLAY_Y 118
#define OV_ARC_PLAY_W 1232
#define OV_ARC_PLAY_H 550

typedef struct {
    uint32_t held;
    uint32_t down;
    float    stick_lx; // [-1..1], +right
    float    stick_ly; // [-1..1], +down
    float    stick_rx; // [-1..1], +right
    float    stick_ry; // [-1..1], +down

    bool     touch_down;
    bool     touch_just_pressed;
    bool     touch_just_released;
    int      touch_x;
    int      touch_y;
    int      touch_sample_count;
    int16_t  touch_sx[OV_ARCADE_MAX_TOUCH_SAMPLES];
    int16_t  touch_sy[OV_ARCADE_MAX_TOUCH_SAMPLES];
} OvArcadeInput;

typedef struct {
    bool   active;
    bool   complete;
    bool   finalizing;
    bool   error;
    float  frac;       // 0.0 .. 1.0
    double speed_mbps;
    char   title[128];
    char   stage[160];
} OvArcadeProgress;

// ---- Shared lightweight particle pool (zero heap allocations) ----
#define OV_ARC_MAX_PARTICLES 96
typedef struct {
    bool     active;
    float    x, y, vx, vy;
    float    life, max_life;
    float    size;
    uint32_t color;
    bool     gravity;
} OvArcParticle;

// ---- Game 0: Space Shooter ----
#define OV_SH_MAX_BULLETS 48
#define OV_SH_MAX_ENEMIES 24
#define OV_SH_MAX_EBULLETS 24
#define OV_SH_MAX_PUPS 6

typedef struct {
    bool  active;
    float x, y, vx, vy;
} OvShBullet;

typedef struct {
    bool  active;
    uint8_t kind; // 0 = scout, 1 = weaver, 2 = heavy
    int   hp;
    float x, y, vx, vy, phase, shoot_cd;
} OvShEnemy;

typedef struct {
    bool    active;
    uint8_t kind; // 0 = triple, 1 = rapid, 2 = shield
    float   x, y, vy;
} OvShPowerup;

typedef struct {
    float       px, py;
    int         lives;
    int         wave;
    int         kills_in_wave;
    float       fire_cd;
    float       burst_cd;
    float       spawn_cd;
    float       invuln_t;
    float       triple_t;
    float       rapid_t;
    bool        shield;
    OvShBullet  bullets[OV_SH_MAX_BULLETS];
    OvShBullet  ebullets[OV_SH_MAX_EBULLETS];
    OvShEnemy   enemies[OV_SH_MAX_ENEMIES];
    OvShPowerup pups[OV_SH_MAX_PUPS];
} OvShooterState;

// ---- Game 1: Breakout ----
#define OV_BR_COLS 12
#define OV_BR_ROWS 6
#define OV_BR_MAX_BALLS 4
#define OV_BR_MAX_PUPS 6

typedef struct {
    bool  active;
    bool  stuck;
    float x, y, vx, vy, r;
} OvBrBall;

typedef struct {
    bool    active;
    uint8_t kind; // 0 = wide, 1 = multiball, 2 = extra life
    float   x, y, vy;
} OvBrPowerup;

typedef struct {
    float       pad_x, pad_w;
    float       wide_t;
    int         lives;
    int         level;
    int         bricks_left;
    uint8_t     bricks[OV_BR_ROWS][OV_BR_COLS]; // 0 = empty, 1 = 1hp, 2 = 2hp
    OvBrBall    balls[OV_BR_MAX_BALLS];
    OvBrPowerup pups[OV_BR_MAX_PUPS];
} OvBreakoutState;

// ---- Game 2: Neon Runner ----
#define OV_RN_MAX_OBS 12
#define OV_RN_MAX_ORBS 16

typedef struct {
    bool    active;
    uint8_t kind; // 0 = low barrier, 1 = tall pillar, 2 = overhead drone
    float   x, y, w, h;
} OvRnObstacle;

typedef struct {
    bool  active;
    float x, y, phase;
} OvRnOrb;

typedef struct {
    float        py, vy;
    int          jumps_left;
    bool         ducking;
    float        speed;
    float        dist;
    float        scroll_x;
    float        spawn_cd;
    float        orb_cd;
    float        run_anim;
    OvRnObstacle obs[OV_RN_MAX_OBS];
    OvRnOrb      orbs[OV_RN_MAX_ORBS];
} OvRunnerState;

// ---- Game 3: Snake ----
#define OV_SN_GRID_W 40
#define OV_SN_GRID_H 18
#define OV_SN_MAX_LEN (OV_SN_GRID_W * OV_SN_GRID_H)

typedef struct {
    int16_t x[OV_SN_MAX_LEN];
    int16_t y[OV_SN_MAX_LEN];
    int     len;
    int     dir_x, dir_y;
    int     next_dx, next_dy;
    float   step_accum;
    float   step_interval;
    int     food_x, food_y;
    bool    bonus_active;
    int     bonus_x, bonus_y;
    float   bonus_t;
    int     swipe_start_x, swipe_start_y;
    bool    swipe_armed;
} OvSnakeState;

// ---- Game 4: Fruit Slice (Fruit Ninja analog) ----
#define OV_FR_MAX_FRUITS 18
#define OV_FR_MAX_HALVES 24
#define OV_FR_MAX_TRAIL  28
#define OV_FR_MAX_POPUPS 8

typedef enum {
    OV_FRUIT_WATERMELON = 0,
    OV_FRUIT_ORANGE     = 1,
    OV_FRUIT_APPLE      = 2,
    OV_FRUIT_LEMON      = 3,
    OV_FRUIT_PLUM       = 4,
    OV_FRUIT_BOMB       = 5,
} OvFruitKind;

typedef struct {
    bool        active;
    OvFruitKind kind;
    float       x, y, vx, vy;
    float       r;
    float       angle, spin;
    bool        entered_view;
} OvFrFruit;

typedef struct {
    bool        active;
    OvFruitKind kind;
    float       x, y, vx, vy;
    float       r;
    float       angle, spin;
    float       life;
    int8_t      side; // -1 or +1
} OvFrHalf;

typedef struct {
    bool  active;
    float x, y;
    float life, max_life;
} OvFrTrailPt;

typedef struct {
    bool     active;
    float    x, y, vy, life;
    uint32_t color;
    char     text[32];
} OvFrPopup;

typedef struct {
    OvFrFruit   fruits[OV_FR_MAX_FRUITS];
    OvFrHalf    halves[OV_FR_MAX_HALVES];
    OvFrTrailPt trail[OV_FR_MAX_TRAIL];
    int         trail_head;
    OvFrPopup   popups[OV_FR_MAX_POPUPS];
    int         misses;
    int         wave_num;
    float       spawn_cd;
    float       combo_timer;
    int         combo_count;
    float       combo_x, combo_y;
    float       flash_t;
    uint32_t    flash_color;
    bool        hit_bomb;

    // Docked controller blade cursor
    bool        cursor_visible;
    float       cursor_x, cursor_y;
    bool        prev_blade_down;
    float       prev_blade_x, prev_blade_y;
} OvFruitState;

typedef struct {
    OvArcadeGame  game;
    int           score;
    int           best_score[OV_ARCADE_GAME_COUNT];
    bool          game_over;
    bool          new_record;
    char          over_reason[64];
    uint32_t      rng_state;
    float         elapsed;
    bool          scores_dirty;

    OvArcParticle particles[OV_ARC_MAX_PARTICLES];

    OvShooterState  shooter;
    OvBreakoutState breakout;
    OvRunnerState   runner;
    OvSnakeState    snake;
    OvFruitState    fruit;
} OvArcadeState;

// Lifecycle
void ov_arcade_init(OvArcadeState *st);
void ov_arcade_select_game(OvArcadeState *st, OvArcadeGame game);
void ov_arcade_restart(OvArcadeState *st);
const char *ov_arcade_game_name(OvArcadeGame game);

// Step one frame; returns false if user requested to close the arcade overlay (B / + / Back pill).
bool ov_arcade_step(OvArcadeState *st, const OvArcadeInput *in, float dt);

// Render full 1280x720 theme-aware arcade overlay with live install progress strip.
void ov_arcade_render(OvCanvas *c, const OvArcadeState *st, const OvArcadeProgress *prog);

// Geometry helper exposed for unit tests (line segment vs circle intersection)
bool ov_arcade_seg_circle_hit(float x1, float y1, float x2, float y2, float cx, float cy, float r);

// High-score persistence
void ov_arcade_scores_load(OvArcadeState *st);
bool ov_arcade_scores_save(const OvArcadeState *st);
bool ov_arcade_scores_load_path(OvArcadeState *st, const char *path);
bool ov_arcade_scores_save_path(const OvArcadeState *st, const char *path);
