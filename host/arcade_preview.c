#include "ov_arcade.h"
#include "ov_gfx.h"
#include "ov_types.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ov_audio_muted(void) { return false; }

static void save_ppm(const uint32_t *fb, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); exit(1); }
    fprintf(f, "P6\n%d %d\n255\n", OV_SCREEN_W, OV_SCREEN_H);
    for (int i = 0; i < OV_SCREEN_W * OV_SCREEN_H; i++) {
        uint32_t c = fb[i];
        fputc(c & 255, f);
        fputc((c >> 8) & 255, f);
        fputc((c >> 16) & 255, f);
    }
    fclose(f);
}

int main(void) {
    ov_gfx_init();
    uint32_t *fb = (uint32_t *)calloc(OV_SCREEN_W * OV_SCREEN_H, 4);
    OvCanvas c = { .pixels = fb, .width = OV_SCREEN_W, .height = OV_SCREEN_H, .stride_px = OV_SCREEN_W };

    // Preview 1: Fruit Slice in Cobalt Damask (PlayStation) with active USB-C stream progress bar
    ov_theme_set(7);
    ov_draw_damask_bg(&c);

    OvArcadeState st;
    ov_arcade_init(&st);
    st.best_score[OV_ARCADE_FRUIT] = 420;
    st.best_score[OV_ARCADE_SHOOTER] = 890;
    ov_arcade_select_game(&st, OV_ARCADE_FRUIT);
    st.score = 170;
    st.fruit.misses = 1;
    st.fruit.fruits[0] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_WATERMELON, .x = 290, .y = 195, .r = 34, .angle = 0.4f, .entered_view = true };
    st.fruit.fruits[1] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_ORANGE,     .x = 560, .y = 160, .r = 27, .angle = 1.1f, .entered_view = true };
    st.fruit.fruits[2] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_APPLE,      .x = 890, .y = 240, .r = 26, .angle = 2.0f, .entered_view = true };
    st.fruit.fruits[3] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_PLUM,       .x = 1020,.y = 330, .r = 26, .angle = 0.8f, .entered_view = true };
    st.fruit.fruits[4] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_BOMB,       .x = 760, .y = 390, .r = 28, .angle = 0.9f, .entered_view = true };

    // Perform a live diagonal swipe across two fruits to generate real blade trail, halves, juice particles, and combo popup!
    st.fruit.fruits[5] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_WATERMELON, .x = 420, .y = 320, .r = 34, .entered_view = true };
    st.fruit.fruits[6] = (OvFrFruit){ .active = true, .kind = OV_FRUIT_LEMON,      .x = 540, .y = 260, .r = 25, .entered_view = true };
    OvArcadeInput inp;
    memset(&inp, 0, sizeof(inp));
    inp.touch_down = true;
    inp.touch_sample_count = 7;
    int sx[7] = { 260, 330, 410, 480, 550, 630, 700 };
    int sy[7] = { 410, 370, 325, 290, 255, 225, 200 };
    for (int i = 0; i < 7; i++) {
        inp.touch_sx[i] = (int16_t)(OV_ARC_PLAY_X + sx[i]);
        inp.touch_sy[i] = (int16_t)(OV_ARC_PLAY_Y + sy[i]);
    }
    ov_arcade_step(&st, &inp, 0.016f);
    memset(&inp, 0, sizeof(inp));
    ov_arcade_step(&st, &inp, 0.05f); // let halves separate nicely!

    OvArcadeProgress prog;
    memset(&prog, 0, sizeof(prog));
    prog.active = true;
    prog.frac = 0.64f;
    prog.speed_mbps = 48.2;
    snprintf(prog.title, sizeof(prog.title), "Lies_of_P_v1.5.0.nsp");
    snprintf(prog.stage, sizeof(prog.stage), "USB-C Direct Stream -> HOME");

    ov_arcade_render(&c, &st, &prog);
    save_ppm(fb, "/workspace/ounce-vault-nsp/host/previews_b4/prev_arcade_fruit.ppm");

    // Preview 2: Space Shooter in Emerald Velvet (Xbox) with Install Complete! banner
    ov_theme_set(8);
    ov_draw_damask_bg(&c);
    ov_arcade_select_game(&st, OV_ARCADE_SHOOTER);
    st.score = 340;
    st.shooter.wave = 3;
    st.shooter.shield = true;
    st.shooter.triple_t = 5.0f;
    st.shooter.px = 580.0f;
    st.shooter.py = OV_ARC_PLAY_H - 60.0f;
    st.shooter.enemies[0] = (OvShEnemy){ .active = true, .kind = 0, .hp = 1, .x = 260, .y = 110, .vy = 40 };
    st.shooter.enemies[1] = (OvShEnemy){ .active = true, .kind = 1, .hp = 1, .x = 580, .y = 150, .vy = 40 };
    st.shooter.enemies[2] = (OvShEnemy){ .active = true, .kind = 2, .hp = 3, .x = 840, .y = 120, .vy = 30 };
    st.shooter.enemies[3] = (OvShEnemy){ .active = true, .kind = 0, .hp = 1, .x = 1020,.y = 190, .vy = 40 };
    st.shooter.bullets[0] = (OvShBullet){ .active = true, .x = 580, .y = 320, .vy = -660 };
    st.shooter.bullets[1] = (OvShBullet){ .active = true, .x = 540, .y = 340, .vx = -150, .vy = -640 };
    st.shooter.bullets[2] = (OvShBullet){ .active = true, .x = 620, .y = 340, .vx = 150, .vy = -640 };
    st.shooter.pups[0] = (OvShPowerup){ .active = true, .kind = 1, .x = 410, .y = 260, .vy = 120 };

    memset(&prog, 0, sizeof(prog));
    prog.complete = true;
    snprintf(prog.title, sizeof(prog.title), "Lies of P — Installed to HOME!");

    ov_arcade_render(&c, &st, &prog);
    save_ppm(fb, "/workspace/ounce-vault-nsp/host/previews_b4/prev_arcade_shooter.ppm");

    free(fb);
    ov_gfx_shutdown();
    printf("Rendered 2 arcade previews!\n");
    return 0;
}
