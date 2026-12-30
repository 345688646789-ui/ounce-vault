#include "ov_arcade.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// Minimal stubs for ov_gfx / ov_audio when running logic-only unit tests
bool ov_audio_muted(void) { return false; }
int  ov_theme_get(void) { return 0; }
const char *ov_theme_name(int idx) { (void)idx; return "Forest Damask"; }
void ov_theme_swatches(int idx, OvThemeSwatches *out) {
    (void)idx;
    memset(out, 0, sizeof(*out));
}
void ov_theme_set_remap(bool on) { (void)on; }
void ov_fill_rect(OvCanvas *c, int x, int y, int w, int h, uint32_t col) { (void)c;(void)x;(void)y;(void)w;(void)h;(void)col; }
void ov_fill_rrect(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t col) { (void)c;(void)x;(void)y;(void)w;(void)h;(void)r;(void)col; }
void ov_stroke_rrect(OvCanvas *c, int x, int y, int w, int h, float r, float t, uint32_t col) { (void)c;(void)x;(void)y;(void)w;(void)h;(void)r;(void)t;(void)col; }
void ov_fill_rrect_hgrad(OvCanvas *c, int x, int y, int w, int h, float r, uint32_t l, uint32_t ri) { (void)c;(void)x;(void)y;(void)w;(void)h;(void)r;(void)l;(void)ri; }
void ov_fill_circle(OvCanvas *c, float cx, float cy, float r, uint32_t col) { (void)c;(void)cx;(void)cy;(void)r;(void)col; }
void ov_draw_glow(OvCanvas *c, float cx, float cy, float rx, float ry, uint32_t col, float ma) { (void)c;(void)cx;(void)cy;(void)rx;(void)ry;(void)col;(void)ma; }
void ov_draw_text(OvCanvas *c, OvFontWeight w, float sz, int x, int y, uint32_t col, const char *u) { (void)c;(void)w;(void)sz;(void)x;(void)y;(void)col;(void)u; }
void ov_draw_text_right(OvCanvas *c, OvFontWeight w, float sz, int rx, int y, uint32_t col, const char *u) { (void)c;(void)w;(void)sz;(void)rx;(void)y;(void)col;(void)u; }
void ov_draw_text_center(OvCanvas *c, OvFontWeight w, float sz, int cx, int y, uint32_t col, const char *u) { (void)c;(void)w;(void)sz;(void)cx;(void)y;(void)col;(void)u; }
void ov_draw_text_ellipsis(OvCanvas *c, OvFontWeight w, float sz, int x, int y, int mw, uint32_t col, const char *u) { (void)c;(void)w;(void)sz;(void)x;(void)y;(void)mw;(void)col;(void)u; }

static int g_passed = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL at line %d: %s\n", __LINE__, #cond); return 1; } g_passed++; } while (0)

int main(void) {
    OvArcadeState st;
    OvArcadeInput inp;

    // 1. Init & game names
    ov_arcade_init(&st);
    CHECK(st.game == OV_ARCADE_SHOOTER);
    CHECK(strcmp(ov_arcade_game_name(OV_ARCADE_SHOOTER), "Shooter") == 0);
    CHECK(strcmp(ov_arcade_game_name(OV_ARCADE_BREAKOUT), "Breakout") == 0);
    CHECK(strcmp(ov_arcade_game_name(OV_ARCADE_RUNNER), "Runner") == 0);
    CHECK(strcmp(ov_arcade_game_name(OV_ARCADE_SNAKE), "Snake") == 0);
    CHECK(strcmp(ov_arcade_game_name(OV_ARCADE_FRUIT), "Fruit Slice") == 0);

    // 2. Game switching via R / L / touch pill & exit via B / + / Back pill
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_R;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == true);
    CHECK(st.game == OV_ARCADE_BREAKOUT);

    inp.down = OV_ARC_L;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == true);
    CHECK(st.game == OV_ARCADE_SHOOTER);

    // Tap Fruit Slice pill (index 4: x=68 + 108+120+108+108 = 512, y=72..106)
    memset(&inp, 0, sizeof(inp));
    inp.touch_just_pressed = true;
    inp.touch_x = 540;
    inp.touch_y = 88;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == true);
    CHECK(st.game == OV_ARCADE_FRUIT);

    // Exit checks
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_B;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == false);
    inp.down = OV_ARC_PLUS;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == false);
    memset(&inp, 0, sizeof(inp));
    inp.touch_just_pressed = true;
    inp.touch_x = 1200;
    inp.touch_y = 88;
    CHECK(ov_arcade_step(&st, &inp, 1.0f / 60.0f) == false);

    // 3. Space Shooter: move, fire, kill enemy -> score increases
    ov_arcade_select_game(&st, OV_ARCADE_SHOOTER);
    float start_px = st.shooter.px;
    memset(&inp, 0, sizeof(inp));
    inp.held = OV_ARC_RIGHT;
    ov_arcade_step(&st, &inp, 0.05f);
    CHECK(st.shooter.px > start_px);

    // Place enemy directly ahead of player and fire burst
    st.shooter.enemies[0] = (OvShEnemy){ .active = true, .kind = 0, .hp = 1, .x = st.shooter.px, .y = st.shooter.py - 40.0f, .vy = 0.0f };
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_A;
    for (int f = 0; f < 10; f++) {
        ov_arcade_step(&st, &inp, 1.0f / 60.0f);
        inp.down = 0;
    }
    CHECK(st.score >= 10);
    CHECK(!st.shooter.enemies[0].active);

    // Shield absorbs hit
    st.shooter.shield = true;
    st.shooter.invuln_t = 0.0f;
    int lives_before = st.shooter.lives;
    st.shooter.ebullets[0] = (OvShBullet){ .active = true, .x = st.shooter.px, .y = st.shooter.py, .vy = 0.0f };
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(!st.shooter.shield);
    CHECK(st.shooter.lives == lives_before);

    // 4. Breakout: launch ball, hit brick -> score++ and bricks_left--
    ov_arcade_select_game(&st, OV_ARCADE_BREAKOUT);
    int bricks0 = st.breakout.bricks_left;
    CHECK(bricks0 == OV_BR_ROWS * OV_BR_COLS);
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_A;
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(!st.breakout.balls[0].stuck);
    // Position ball right below bottom-row brick moving upward
    st.breakout.balls[0].x = 200.0f;
    st.breakout.balls[0].y = 44.0f + 5 * 34.0f + 30.0f;
    st.breakout.balls[0].vx = 0.0f;
    st.breakout.balls[0].vy = -400.0f;
    inp.down = 0;
    for (int f = 0; f < 10; f++) ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.breakout.bricks_left < bricks0);
    CHECK(st.score > 0);

    // 5. Neon Runner: jump + double jump, orb pickup, obstacle collision -> game over
    ov_arcade_select_game(&st, OV_ARCADE_RUNNER);
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_A;
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.runner.jumps_left == 1);
    CHECK(st.runner.vy < 0.0f);
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.runner.jumps_left == 0);

    // Orb pickup
    int sc_before = st.score;
    st.runner.orbs[0] = (OvRnOrb){ .active = true, .x = 180.0f, .y = st.runner.py - 20.0f, .phase = 0.0f };
    inp.down = 0;
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.score >= sc_before + 25);

    // Obstacle collision -> game over
    st.runner.obs[0] = (OvRnObstacle){ .active = true, .kind = 0, .x = 170.0f, .y = st.runner.py - 40.0f, .w = 34.0f, .h = 46.0f };
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.game_over);

    // 6. Snake: 180-deg reversal blocked, eating food grows snake & adds +10, wall hit -> game over
    ov_arcade_select_game(&st, OV_ARCADE_SNAKE);
    int len0 = st.snake.len;
    memset(&inp, 0, sizeof(inp));
    inp.down = OV_ARC_LEFT; // moving right, must ignore left!
    ov_arcade_step(&st, &inp, 0.016f);
    CHECK(st.snake.next_dx == 1);

    // Place food directly in front of snake head
    st.snake.food_x = st.snake.x[0] + 1;
    st.snake.food_y = st.snake.y[0];
    inp.down = 0;
    for (int f = 0; f < 10; f++) ov_arcade_step(&st, &inp, 0.02f);
    CHECK(st.snake.len == len0 + 1);
    CHECK(st.score >= 10);

    // Wall collision
    st.snake.x[0] = OV_SN_GRID_W - 1;
    st.snake.dir_x = 1; st.snake.next_dx = 1; st.snake.next_dy = 0;
    for (int f = 0; f < 10 && !st.game_over; f++) ov_arcade_step(&st, &inp, 0.02f);
    CHECK(st.game_over);

    // 7. Fruit Slice: segment-circle geometry, touch swipe slice, combo, bomb, 3 misses, docked stick
    CHECK(ov_arcade_seg_circle_hit(0, 0, 100, 0, 50, 10, 15) == true);
    CHECK(ov_arcade_seg_circle_hit(0, 0, 100, 0, 50, 20, 15) == false);
    CHECK(ov_arcade_seg_circle_hit(0, 0, 20, 0, 50, 0, 15) == false);
    CHECK(ov_arcade_seg_circle_hit(45, 0, 55, 0, 50, 0, 15) == true);
    CHECK(ov_arcade_seg_circle_hit(50, 0, 50, 0, 50, 0, 10) == true);

    ov_arcade_select_game(&st, OV_ARCADE_FRUIT);
    // Place 2 fruits along horizontal swipe line (playfield local y=250 -> screen y=OV_ARC_PLAY_Y+250)
    st.fruit.fruits[0] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_WATERMELON, .x = 300.0f, .y = 250.0f, .r = 34.0f, .entered_view = true };
    st.fruit.fruits[1] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_ORANGE,     .x = 450.0f, .y = 250.0f, .r = 27.0f, .entered_view = true };
    memset(&inp, 0, sizeof(inp));
    inp.touch_down = true;
    inp.touch_sample_count = 3;
    inp.touch_sx[0] = OV_ARC_PLAY_X + 200; inp.touch_sy[0] = OV_ARC_PLAY_Y + 250;
    inp.touch_sx[1] = OV_ARC_PLAY_X + 360; inp.touch_sy[1] = OV_ARC_PLAY_Y + 250;
    inp.touch_sx[2] = OV_ARC_PLAY_X + 540; inp.touch_sy[2] = OV_ARC_PLAY_Y + 250;
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(!st.fruit.fruits[0].active);
    CHECK(!st.fruit.fruits[1].active);
    CHECK(st.fruit.combo_count == 2);
    CHECK(st.score == 40); // 10 + 10 + 20 combo bonus!
    // Verify 4 halves spawned
    int halves = 0;
    for (int i = 0; i < OV_FR_MAX_HALVES; i++) if (st.fruit.halves[i].active) halves++;
    CHECK(halves == 4);

    // Docked stick + A slices a fruit
    st.fruit.fruits[2] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_APPLE, .x = 640.0f, .y = 275.0f, .r = 26.0f, .entered_view = true };
    st.fruit.cursor_x = 600.0f; st.fruit.cursor_y = 275.0f;
    st.fruit.prev_blade_down = false;
    memset(&inp, 0, sizeof(inp));
    inp.held = OV_ARC_A;
    inp.stick_lx = 1.0f;
    for (int f = 0; f < 10; f++) ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(!st.fruit.fruits[2].active);

    // Slicing a bomb ends run
    st.fruit.fruits[3] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_BOMB, .x = 400.0f, .y = 200.0f, .r = 28.0f, .entered_view = true };
    st.fruit.prev_blade_down = false;
    memset(&inp, 0, sizeof(inp));
    inp.touch_down = true;
    inp.touch_sample_count = 2;
    inp.touch_sx[0] = OV_ARC_PLAY_X + 340; inp.touch_sy[0] = OV_ARC_PLAY_Y + 200;
    inp.touch_sx[1] = OV_ARC_PLAY_X + 460; inp.touch_sy[1] = OV_ARC_PLAY_Y + 200;
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.game_over);
    CHECK(st.fruit.hit_bomb);

    // Missing 3 fruits ends run
    ov_arcade_restart(&st);
    for (int k = 0; k < 3; k++) {
        st.fruit.fruits[k] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_LEMON, .x = 300.0f + k * 80.0f, .y = OV_ARC_PLAY_H + 50.0f, .vy = 100.0f, .r = 25.0f, .entered_view = true };
    }
    memset(&inp, 0, sizeof(inp));
    ov_arcade_step(&st, &inp, 1.0f / 60.0f);
    CHECK(st.fruit.misses == 3);
    CHECK(st.game_over);

    // 8. High-score save/load round-trip
    const char *tmp_cfg = "/tmp/ov_arcade_scores_test.cfg";
    st.best_score[OV_ARCADE_SHOOTER]  = 1234;
    st.best_score[OV_ARCADE_BREAKOUT] = 2345;
    st.best_score[OV_ARCADE_RUNNER]   = 3456;
    st.best_score[OV_ARCADE_SNAKE]    = 4567;
    st.best_score[OV_ARCADE_FRUIT]    = 5678;
    CHECK(ov_arcade_scores_save_path(&st, tmp_cfg) == true);

    OvArcadeState st2;
    ov_arcade_init(&st2);
    CHECK(ov_arcade_scores_load_path(&st2, tmp_cfg) == true);
    CHECK(st2.best_score[OV_ARCADE_SHOOTER]  == 1234);
    CHECK(st2.best_score[OV_ARCADE_BREAKOUT] == 2345);
    CHECK(st2.best_score[OV_ARCADE_RUNNER]   == 3456);
    CHECK(st2.best_score[OV_ARCADE_SNAKE]    == 4567);
    CHECK(st2.best_score[OV_ARCADE_FRUIT]    == 5678);
    remove(tmp_cfg);

    printf("ALL ARCADE TESTS PASSED (%d checks)!\n", g_passed);
    return 0;
}
