#include "ov_arcade.h"
#include "ov_audio.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const char *k_game_names[OV_ARCADE_GAME_COUNT] = {
    "Shooter", "Breakout", "Runner", "Snake", "Fruit Slice"
};

static const char *k_game_keys[OV_ARCADE_GAME_COUNT] = {
    "shooter", "breakout", "runner", "snake", "fruit"
};

const char *ov_arcade_game_name(OvArcadeGame game) {
    if ((int)game < 0 || game >= OV_ARCADE_GAME_COUNT) return "Arcade";
    return k_game_names[game];
}

// =========================================================================
// Deterministic PRNG & Math Helpers
// =========================================================================
static uint32_t rng_next(OvArcadeState *st) {
    uint32_t x = st->rng_state ? st->rng_state : 0xA511E9B3u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    st->rng_state = x;
    return x;
}

static float rng_f01(OvArcadeState *st) {
    return (float)(rng_next(st) & 0x00FFFFFFu) / (float)0x01000000u;
}

static float rng_rangef(OvArcadeState *st, float lo, float hi) {
    return lo + (hi - lo) * rng_f01(st);
}

static int rng_rangei(OvArcadeState *st, int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + (int)(rng_next(st) % (uint32_t)(hi - lo + 1));
}

static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t col_alpha(uint32_t c, uint8_t a) {
    return (c & 0x00FFFFFFu) | ((uint32_t)a << 24);
}

static uint32_t col_mix(uint32_t c1, uint32_t c2, float t) {
    t = clampf(t, 0.0f, 1.0f);
    uint8_t r1 = (uint8_t)(c1 & 255), g1 = (uint8_t)((c1 >> 8) & 255), b1 = (uint8_t)((c1 >> 16) & 255), a1 = (uint8_t)((c1 >> 24) & 255);
    uint8_t r2 = (uint8_t)(c2 & 255), g2 = (uint8_t)((c2 >> 8) & 255), b2 = (uint8_t)((c2 >> 16) & 255), a2 = (uint8_t)((c2 >> 24) & 255);
    return ov_rgba(
        (uint8_t)(r1 + (r2 - r1) * t),
        (uint8_t)(g1 + (g2 - g1) * t),
        (uint8_t)(b1 + (b2 - b1) * t),
        (uint8_t)(a1 + (a2 - a1) * t)
    );
}

bool ov_arcade_seg_circle_hit(float x1, float y1, float x2, float y2, float cx, float cy, float r) {
    float dx = x2 - x1;
    float dy = y2 - y1;
    float len2 = dx * dx + dy * dy;
    float t = 0.0f;
    if (len2 > 1e-6f) {
        t = ((cx - x1) * dx + (cy - y1) * dy) / len2;
        t = clampf(t, 0.0f, 1.0f);
    }
    float px = x1 + t * dx;
    float py = y1 + t * dy;
    float ddx = cx - px;
    float ddy = cy - py;
    return (ddx * ddx + ddy * ddy) <= (r * r);
}

// =========================================================================
// Shared Header Pill Layout (used by both hit-testing and rendering)
// =========================================================================
typedef struct { int x, y, w, h; } ArcRect;

static void arcade_header_rects(ArcRect pills[OV_ARCADE_GAME_COUNT], ArcRect *back_btn) {
    int y = 72;
    int h = 34;
    int x = 68; // after [L] badge
    for (int i = 0; i < OV_ARCADE_GAME_COUNT; i++) {
        int w = (i == OV_ARCADE_FRUIT) ? 126 : (i == OV_ARCADE_BREAKOUT ? 112 : 100);
        pills[i].x = x;
        pills[i].y = y;
        pills[i].w = w;
        pills[i].h = h;
        x += w + 8;
    }
    back_btn->w = 112;
    back_btn->h = 34;
    back_btn->x = 1256 - back_btn->w - 10;
    back_btn->y = y;
}

static bool rect_contains(ArcRect r, int px, int py) {
    return px >= r.x && px < r.x + r.w && py >= r.y && py < r.y + r.h;
}

// =========================================================================
// Score & Particle Helpers
// =========================================================================
static void arcade_add_score(OvArcadeState *st, int pts) {
    if (pts <= 0) return;
    st->score += pts;
    if (st->score > st->best_score[st->game]) {
        st->best_score[st->game] = st->score;
        st->new_record = true;
        st->scores_dirty = true;
    }
}

static void arcade_trigger_gameover(OvArcadeState *st, const char *reason) {
    st->game_over = true;
    snprintf(st->over_reason, sizeof(st->over_reason), "%s", reason ? reason : "Game Over");
    if (st->scores_dirty) {
        ov_arcade_scores_save(st);
        st->scores_dirty = false;
    }
}

static void clear_particles(OvArcadeState *st) {
    memset(st->particles, 0, sizeof(st->particles));
}

static void spawn_burst(OvArcadeState *st, float x, float y, uint32_t color, int count, float speed, bool grav) {
    int spawned = 0;
    for (int i = 0; i < OV_ARC_MAX_PARTICLES && spawned < count; i++) {
        if (st->particles[i].active) continue;
        float ang = rng_rangef(st, 0.0f, (float)(2.0 * M_PI));
        float spd = rng_rangef(st, speed * 0.35f, speed);
        st->particles[i].active = true;
        st->particles[i].x = x;
        st->particles[i].y = y;
        st->particles[i].vx = cosf(ang) * spd;
        st->particles[i].vy = sinf(ang) * spd - (grav ? 80.0f : 0.0f);
        st->particles[i].max_life = rng_rangef(st, 0.28f, 0.62f);
        st->particles[i].life = st->particles[i].max_life;
        st->particles[i].size = rng_rangef(st, 2.5f, 6.0f);
        st->particles[i].color = color;
        st->particles[i].gravity = grav;
        spawned++;
    }
}

static void step_particles(OvArcadeState *st, float dt) {
    for (int i = 0; i < OV_ARC_MAX_PARTICLES; i++) {
        OvArcParticle *p = &st->particles[i];
        if (!p->active) continue;
        p->life -= dt;
        if (p->life <= 0.0f) { p->active = false; continue; }
        p->x += p->vx * dt;
        p->y += p->vy * dt;
        if (p->gravity) p->vy += 520.0f * dt;
        else { p->vx *= 0.96f; p->vy *= 0.96f; }
    }
}

// =========================================================================
// High-Score Persistence
// =========================================================================
bool ov_arcade_scores_load_path(OvArcadeState *st, const char *path) {
    if (!st || !path) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        for (int i = 0; i < OV_ARCADE_GAME_COUNT; i++) {
            size_t kl = strlen(k_game_keys[i]);
            if (strncmp(line, k_game_keys[i], kl) == 0 && line[kl] == '=') {
                int val = 0;
                if (sscanf(line + kl + 1, "%d", &val) == 1 && val > 0) {
                    if (val > st->best_score[i]) st->best_score[i] = val;
                }
            }
        }
    }
    fclose(f);
    return true;
}

bool ov_arcade_scores_save_path(const OvArcadeState *st, const char *path) {
    if (!st || !path) return false;
    FILE *f = fopen(path, "w");
    if (!f) return false;
    for (int i = 0; i < OV_ARCADE_GAME_COUNT; i++) {
        fprintf(f, "%s=%d\n", k_game_keys[i], st->best_score[i]);
    }
    fclose(f);
    return true;
}

void ov_arcade_scores_load(OvArcadeState *st) {
    if (!st) return;
    if (!ov_arcade_scores_load_path(st, "sdmc:/switch/ouncevault/arcade_scores.cfg")) {
        ov_arcade_scores_load_path(st, "user:/project_spider/arcade_scores.cfg");
    }
}

bool ov_arcade_scores_save(const OvArcadeState *st) {
    if (!st) return false;
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/ouncevault", 0777);
    if (ov_arcade_scores_save_path(st, "sdmc:/switch/ouncevault/arcade_scores.cfg")) return true;
    mkdir("user:/project_spider", 0777);
    return ov_arcade_scores_save_path(st, "user:/project_spider/arcade_scores.cfg");
}

// =========================================================================
// Game 0: Space Shooter
// =========================================================================
static void shooter_reset(OvArcadeState *st) {
    OvShooterState *g = &st->shooter;
    memset(g, 0, sizeof(*g));
    g->px = OV_ARC_PLAY_W * 0.5f;
    g->py = OV_ARC_PLAY_H - 52.0f;
    g->lives = 3;
    g->wave = 1;
    g->spawn_cd = 0.55f;
}

static void shooter_fire_bullet(OvShooterState *g, float x, float y, float vx, float vy) {
    for (int i = 0; i < OV_SH_MAX_BULLETS; i++) {
        if (!g->bullets[i].active) {
            g->bullets[i] = (OvShBullet){ .active = true, .x = x, .y = y, .vx = vx, .vy = vy };
            return;
        }
    }
}

static void shooter_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    OvShooterState *g = &st->shooter;
    float mx = in->stick_lx;
    float my = in->stick_ly;
    if (in->held & OV_ARC_LEFT)  mx -= 1.0f;
    if (in->held & OV_ARC_RIGHT) mx += 1.0f;
    if (in->held & OV_ARC_UP)    my -= 1.0f;
    if (in->held & OV_ARC_DOWN)  my += 1.0f;
    mx = clampf(mx, -1.0f, 1.0f);
    my = clampf(my, -1.0f, 1.0f);

    if (in->touch_down && in->touch_y >= OV_ARC_PLAY_Y) {
        float tx = (float)(in->touch_x - OV_ARC_PLAY_X);
        float ty = (float)(in->touch_y - OV_ARC_PLAY_Y);
        g->px += clampf(tx - g->px, -680.0f * dt, 680.0f * dt);
        g->py += clampf(ty - g->py, -480.0f * dt, 480.0f * dt);
    } else {
        g->px += mx * 520.0f * dt;
        g->py += my * 360.0f * dt;
    }
    g->px = clampf(g->px, 34.0f, OV_ARC_PLAY_W - 34.0f);
    g->py = clampf(g->py, OV_ARC_PLAY_H - 170.0f, OV_ARC_PLAY_H - 34.0f);

    if (g->invuln_t > 0.0f) g->invuln_t -= dt;
    if (g->triple_t > 0.0f) g->triple_t -= dt;
    if (g->rapid_t  > 0.0f) g->rapid_t  -= dt;
    if (g->burst_cd > 0.0f) g->burst_cd -= dt;

    // Auto-fire
    g->fire_cd -= dt;
    float fire_int = (g->rapid_t > 0.0f) ? 0.09f : 0.165f;
    if (g->fire_cd <= 0.0f) {
        g->fire_cd = fire_int;
        shooter_fire_bullet(g, g->px, g->py - 22.0f, 0.0f, -660.0f);
        if (g->triple_t > 0.0f) {
            shooter_fire_bullet(g, g->px - 12.0f, g->py - 14.0f, -150.0f, -640.0f);
            shooter_fire_bullet(g, g->px + 12.0f, g->py - 14.0f,  150.0f, -640.0f);
        }
    }
    // A burst
    if ((in->down & (OV_ARC_A | OV_ARC_ZR)) && g->burst_cd <= 0.0f) {
        g->burst_cd = 0.45f;
        shooter_fire_bullet(g, g->px, g->py - 24.0f, 0.0f, -720.0f);
        shooter_fire_bullet(g, g->px - 14.0f, g->py - 16.0f, -210.0f, -680.0f);
        shooter_fire_bullet(g, g->px + 14.0f, g->py - 16.0f,  210.0f, -680.0f);
    }

    // Spawn enemies
    g->spawn_cd -= dt;
    if (g->spawn_cd <= 0.0f) {
        float base_cd = clampf(0.88f - (g->wave - 1) * 0.06f, 0.30f, 0.88f);
        g->spawn_cd = base_cd;
        for (int i = 0; i < OV_SH_MAX_ENEMIES; i++) {
            if (g->enemies[i].active) continue;
            int r = rng_rangei(st, 0, 99);
            uint8_t kind = (r < 52) ? 0 : (r < 82 ? 1 : 2);
            OvShEnemy *e = &g->enemies[i];
            e->active = true;
            e->kind = kind;
            e->hp = (kind == 2) ? (2 + g->wave / 3) : 1;
            e->x = rng_rangef(st, 48.0f, OV_ARC_PLAY_W - 48.0f);
            e->y = -24.0f;
            e->vx = (kind == 1) ? rng_rangef(st, -90.0f, 90.0f) : 0.0f;
            e->vy = (kind == 0 ? 150.0f : (kind == 1 ? 120.0f : 82.0f)) + g->wave * 11.0f;
            e->phase = rng_rangef(st, 0.0f, 6.28f);
            e->shoot_cd = rng_rangef(st, 1.0f, 2.2f);
            break;
        }
    }

    // Move bullets
    for (int i = 0; i < OV_SH_MAX_BULLETS; i++) {
        OvShBullet *b = &g->bullets[i];
        if (!b->active) continue;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        if (b->y < -20.0f || b->x < -20.0f || b->x > OV_ARC_PLAY_W + 20.0f) b->active = false;
    }

    // Move enemy bullets
    for (int i = 0; i < OV_SH_MAX_EBULLETS; i++) {
        OvShBullet *b = &g->ebullets[i];
        if (!b->active) continue;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        if (b->y > OV_ARC_PLAY_H + 20.0f) { b->active = false; continue; }
        float dx = b->x - g->px, dy = b->y - g->py;
        if (g->invuln_t <= 0.0f && dx * dx + dy * dy < 24.0f * 24.0f) {
            b->active = false;
            if (g->shield) {
                g->shield = false;
                g->invuln_t = 0.8f;
                spawn_burst(st, g->px, g->py, ov_rgb(0x66, 0xDF, 0xFF), 14, 240.0f, false);
            } else {
                g->lives--;
                g->invuln_t = 1.4f;
                spawn_burst(st, g->px, g->py, ov_rgb(0xFF, 0x6B, 0x6B), 20, 280.0f, false);
                if (g->lives <= 0) { arcade_trigger_gameover(st, "Ship Destroyed"); return; }
            }
        }
    }

    // Move enemies & collisions
    for (int i = 0; i < OV_SH_MAX_ENEMIES; i++) {
        OvShEnemy *e = &g->enemies[i];
        if (!e->active) continue;
        e->phase += dt * 3.8f;
        if (e->kind == 1) e->x += sinf(e->phase) * 190.0f * dt;
        else e->x += e->vx * dt;
        e->y += e->vy * dt;
        e->x = clampf(e->x, 26.0f, OV_ARC_PLAY_W - 26.0f);

        if (e->kind == 2) {
            e->shoot_cd -= dt;
            if (e->shoot_cd <= 0.0f && e->y > 20.0f && e->y < OV_ARC_PLAY_H - 160.0f) {
                e->shoot_cd = 1.7f;
                for (int k = 0; k < OV_SH_MAX_EBULLETS; k++) {
                    if (!g->ebullets[k].active) {
                        g->ebullets[k] = (OvShBullet){ .active = true, .x = e->x, .y = e->y + 18.0f, .vx = 0.0f, .vy = 290.0f };
                        break;
                    }
                }
            }
        }

        if (e->y > OV_ARC_PLAY_H + 30.0f) { e->active = false; continue; }

        float er = (e->kind == 2) ? 24.0f : 18.0f;
        for (int b = 0; b < OV_SH_MAX_BULLETS; b++) {
            if (!g->bullets[b].active) continue;
            float dx = g->bullets[b].x - e->x;
            float dy = g->bullets[b].y - e->y;
            if (dx * dx + dy * dy <= (er + 7.0f) * (er + 7.0f)) {
                g->bullets[b].active = false;
                e->hp--;
                if (e->hp <= 0) {
                    e->active = false;
                    int pts = (e->kind == 0) ? 10 : (e->kind == 1 ? 20 : 40);
                    arcade_add_score(st, pts);
                    g->kills_in_wave++;
                    if (g->kills_in_wave >= 12 + g->wave * 3) {
                        g->kills_in_wave = 0;
                        g->wave++;
                        arcade_add_score(st, 50);
                    }
                    uint32_t ecol = (e->kind == 0) ? ov_rgb(0xFF, 0x9F, 0x43) : (e->kind == 1 ? ov_rgb(0xC5, 0x7B, 0xFF) : ov_rgb(0xFF, 0x5E, 0x78));
                    spawn_burst(st, e->x, e->y, ecol, 12, 230.0f, false);
                    // Power-up drop chance
                    if (rng_rangei(st, 0, 99) < 16) {
                        for (int p = 0; p < OV_SH_MAX_PUPS; p++) {
                            if (!g->pups[p].active) {
                                g->pups[p] = (OvShPowerup){ .active = true, .kind = (uint8_t)rng_rangei(st, 0, 2), .x = e->x, .y = e->y, .vy = 135.0f };
                                break;
                            }
                        }
                    }
                } else {
                    spawn_burst(st, g->bullets[b].x, g->bullets[b].y, ov_rgb(0xFF, 0xEA, 0xA7), 4, 140.0f, false);
                }
                break;
            }
        }
        if (!e->active) continue;

        // Player collision
        float pdx = e->x - g->px, pdy = e->y - g->py;
        if (g->invuln_t <= 0.0f && pdx * pdx + pdy * pdy < (er + 18.0f) * (er + 18.0f)) {
            e->active = false;
            if (g->shield) {
                g->shield = false;
                g->invuln_t = 0.8f;
                spawn_burst(st, g->px, g->py, ov_rgb(0x66, 0xDF, 0xFF), 14, 240.0f, false);
            } else {
                g->lives--;
                g->invuln_t = 1.4f;
                spawn_burst(st, g->px, g->py, ov_rgb(0xFF, 0x6B, 0x6B), 22, 280.0f, false);
                if (g->lives <= 0) { arcade_trigger_gameover(st, "Ship Destroyed"); return; }
            }
        }
    }

    // Power-ups
    for (int i = 0; i < OV_SH_MAX_PUPS; i++) {
        OvShPowerup *p = &g->pups[i];
        if (!p->active) continue;
        p->y += p->vy * dt;
        if (p->y > OV_ARC_PLAY_H + 20.0f) { p->active = false; continue; }
        float dx = p->x - g->px, dy = p->y - g->py;
        if (dx * dx + dy * dy < 32.0f * 32.0f) {
            p->active = false;
            if (p->kind == 0) g->triple_t = 8.0f;
            else if (p->kind == 1) g->rapid_t = 8.0f;
            else g->shield = true;
            arcade_add_score(st, 25);
            spawn_burst(st, p->x, p->y, ov_rgb(0x7A, 0xFF, 0xA8), 10, 180.0f, false);
        }
    }
}

// =========================================================================
// Game 1: Breakout
// =========================================================================
static void breakout_setup_level(OvBreakoutState *g) {
    g->bricks_left = 0;
    for (int r = 0; r < OV_BR_ROWS; r++) {
        for (int c = 0; c < OV_BR_COLS; c++) {
            uint8_t hp = (r < 2) ? 2 : 1;
            if (g->level > 1 && ((r + c) % 5 == 0) && r >= 2) hp = 2;
            g->bricks[r][c] = hp;
            g->bricks_left++;
        }
    }
    memset(g->balls, 0, sizeof(g->balls));
    g->balls[0] = (OvBrBall){
        .active = true, .stuck = true,
        .x = g->pad_x, .y = OV_ARC_PLAY_H - 52.0f,
        .vx = 240.0f, .vy = -340.0f - (g->level - 1) * 28.0f,
        .r = 9.0f
    };
}

static void breakout_reset(OvArcadeState *st) {
    OvBreakoutState *g = &st->breakout;
    memset(g, 0, sizeof(*g));
    g->pad_x = OV_ARC_PLAY_W * 0.5f;
    g->pad_w = 148.0f;
    g->lives = 3;
    g->level = 1;
    breakout_setup_level(g);
}

static void breakout_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    OvBreakoutState *g = &st->breakout;
    if (g->wide_t > 0.0f) {
        g->wide_t -= dt;
        g->pad_w = (g->wide_t > 0.0f) ? 210.0f : 148.0f;
    }

    float mx = in->stick_lx;
    if (in->held & OV_ARC_LEFT)  mx -= 1.0f;
    if (in->held & OV_ARC_RIGHT) mx += 1.0f;
    mx = clampf(mx, -1.0f, 1.0f);

    if (in->touch_down && in->touch_y >= OV_ARC_PLAY_Y) {
        float tx = (float)(in->touch_x - OV_ARC_PLAY_X);
        g->pad_x += clampf(tx - g->pad_x, -950.0f * dt, 950.0f * dt);
    } else {
        g->pad_x += mx * 640.0f * dt;
    }
    g->pad_x = clampf(g->pad_x, g->pad_w * 0.5f + 12.0f, OV_ARC_PLAY_W - g->pad_w * 0.5f - 12.0f);

    bool launch = (in->down & (OV_ARC_A | OV_ARC_UP | OV_ARC_ZR)) ||
                  (in->touch_just_pressed && in->touch_y >= OV_ARC_PLAY_Y);

    float pad_y = OV_ARC_PLAY_H - 36.0f;
    int bw = (OV_ARC_PLAY_W - 64 - (OV_BR_COLS - 1) * 8) / OV_BR_COLS;
    int bh = 26;
    int bx0 = (OV_ARC_PLAY_W - (OV_BR_COLS * bw + (OV_BR_COLS - 1) * 8)) / 2;
    int by0 = 44;

    int active_balls = 0;
    for (int bi = 0; bi < OV_BR_MAX_BALLS; bi++) {
        OvBrBall *b = &g->balls[bi];
        if (!b->active) continue;
        active_balls++;

        if (b->stuck) {
            b->x = g->pad_x;
            b->y = pad_y - b->r - 7.0f;
            if (launch) {
                b->stuck = false;
                b->vx = rng_rangef(st, -180.0f, 180.0f);
                if (fabsf(b->vx) < 70.0f) b->vx = (b->vx < 0) ? -120.0f : 120.0f;
                b->vy = -370.0f - (g->level - 1) * 26.0f;
            }
            continue;
        }

        b->x += b->vx * dt;
        b->y += b->vy * dt;

        // Walls
        if (b->x - b->r < 8.0f) { b->x = 8.0f + b->r; b->vx = fabsf(b->vx); }
        if (b->x + b->r > OV_ARC_PLAY_W - 8.0f) { b->x = OV_ARC_PLAY_W - 8.0f - b->r; b->vx = -fabsf(b->vx); }
        if (b->y - b->r < 8.0f) { b->y = 8.0f + b->r; b->vy = fabsf(b->vy); }

        // Paddle bounce with angle control
        if (b->vy > 0.0f &&
            b->y + b->r >= pad_y - 7.0f && b->y - b->r <= pad_y + 10.0f &&
            b->x >= g->pad_x - g->pad_w * 0.5f - b->r && b->x <= g->pad_x + g->pad_w * 0.5f + b->r) {
            float rel = clampf((b->x - g->pad_x) / (g->pad_w * 0.5f), -1.0f, 1.0f);
            float spd = sqrtf(b->vx * b->vx + b->vy * b->vy);
            if (spd < 380.0f) spd = 380.0f;
            if (spd > 680.0f) spd = 680.0f;
            float ang = rel * 1.12f; // up to ~64 deg
            b->vx = sinf(ang) * spd;
            b->vy = -cosf(ang) * spd;
            b->y = pad_y - 7.0f - b->r;
        }

        // Bricks
        bool hit_brick = false;
        for (int r = 0; r < OV_BR_ROWS && !hit_brick; r++) {
            for (int c = 0; c < OV_BR_COLS && !hit_brick; c++) {
                if (g->bricks[r][c] == 0) continue;
                float rx = (float)(bx0 + c * (bw + 8));
                float ry = (float)(by0 + r * (bh + 8));
                float cx = clampf(b->x, rx, rx + bw);
                float cy = clampf(b->y, ry, ry + bh);
                float dx = b->x - cx, dy = b->y - cy;
                if (dx * dx + dy * dy <= b->r * b->r) {
                    hit_brick = true;
                    if (fabsf(dx) > fabsf(dy)) b->vx = -b->vx;
                    else b->vy = -b->vy;
                    g->bricks[r][c]--;
                    if (g->bricks[r][c] == 0) {
                        g->bricks_left--;
                        arcade_add_score(st, (r < 2) ? 20 : 10);
                        spawn_burst(st, rx + bw * 0.5f, ry + bh * 0.5f, ov_rgb(0xFF, 0xD1, 0x66), 8, 190.0f, true);
                        if (rng_rangei(st, 0, 99) < 16) {
                            for (int p = 0; p < OV_BR_MAX_PUPS; p++) {
                                if (!g->pups[p].active) {
                                    g->pups[p] = (OvBrPowerup){ .active = true, .kind = (uint8_t)rng_rangei(st, 0, 2), .x = rx + bw * 0.5f, .y = ry + bh * 0.5f, .vy = 165.0f };
                                    break;
                                }
                            }
                        }
                    } else {
                        arcade_add_score(st, 5);
                        spawn_burst(st, cx, cy, ov_rgb(0xFF, 0xFF, 0xFF), 4, 120.0f, false);
                    }
                }
            }
        }

        if (b->y - b->r > OV_ARC_PLAY_H + 10.0f) {
            b->active = false;
            active_balls--;
        }
    }

    if (active_balls <= 0) {
        g->lives--;
        if (g->lives <= 0) { arcade_trigger_gameover(st, "Out of Balls"); return; }
        g->balls[0] = (OvBrBall){ .active = true, .stuck = true, .x = g->pad_x, .y = pad_y - 16.0f, .vx = 220.0f, .vy = -370.0f, .r = 9.0f };
    }

    if (g->bricks_left <= 0) {
        g->level++;
        arcade_add_score(st, 100);
        breakout_setup_level(g);
    }

    // Power-ups
    for (int i = 0; i < OV_BR_MAX_PUPS; i++) {
        OvBrPowerup *p = &g->pups[i];
        if (!p->active) continue;
        p->y += p->vy * dt;
        if (p->y > OV_ARC_PLAY_H + 20.0f) { p->active = false; continue; }
        if (p->y >= pad_y - 16.0f && p->y <= pad_y + 16.0f &&
            fabsf(p->x - g->pad_x) <= g->pad_w * 0.5f + 14.0f) {
            p->active = false;
            arcade_add_score(st, 25);
            if (p->kind == 0) {
                g->wide_t = 10.0f;
                g->pad_w = 210.0f;
            } else if (p->kind == 1) {
                // Spawn extra ball
                for (int bi = 0; bi < OV_BR_MAX_BALLS; bi++) {
                    if (!g->balls[bi].active) {
                        g->balls[bi] = (OvBrBall){ .active = true, .stuck = false, .x = g->pad_x, .y = pad_y - 20.0f, .vx = rng_rangef(st, -240.0f, 240.0f), .vy = -390.0f, .r = 9.0f };
                        break;
                    }
                }
            } else if (g->lives < 5) {
                g->lives++;
            }
            spawn_burst(st, p->x, p->y, ov_rgb(0x7A, 0xFF, 0xA8), 10, 180.0f, false);
        }
    }
}

// =========================================================================
// Game 2: Neon Runner
// =========================================================================
#define RN_GROUND_Y (OV_ARC_PLAY_H - 84.0f)
#define RN_PLAYER_X 180.0f

static void runner_reset(OvArcadeState *st) {
    OvRunnerState *g = &st->runner;
    memset(g, 0, sizeof(*g));
    g->py = RN_GROUND_Y;
    g->jumps_left = 2;
    g->speed = 380.0f;
    g->spawn_cd = 1.1f;
    g->orb_cd = 0.7f;
}

static void runner_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    OvRunnerState *g = &st->runner;
    g->speed = clampf(380.0f + g->dist * 0.018f, 380.0f, 760.0f);
    float prev_dist = g->dist;
    g->dist += g->speed * dt;
    g->scroll_x = fmodf(g->scroll_x + g->speed * dt, 64.0f);
    g->run_anim += dt * (g->speed * 0.032f);
    int dist_pts = (int)(g->dist / 35.0f) - (int)(prev_dist / 35.0f);
    if (dist_pts > 0) arcade_add_score(st, dist_pts);

    bool tap_upper = in->touch_just_pressed && in->touch_y >= OV_ARC_PLAY_Y &&
                     in->touch_y < OV_ARC_PLAY_Y + (OV_ARC_PLAY_H * 65 / 100);
    bool hold_lower = in->touch_down && in->touch_y >= OV_ARC_PLAY_Y + (OV_ARC_PLAY_H * 65 / 100);

    bool want_jump = (in->down & (OV_ARC_A | OV_ARC_UP)) || tap_upper;
    bool want_duck = (in->held & (OV_ARC_DOWN | OV_ARC_ZR | OV_ARC_X)) || (in->stick_ly > 0.45f) || hold_lower;

    if (want_jump && g->jumps_left > 0) {
        g->vy = (g->jumps_left == 2) ? -630.0f : -560.0f;
        g->jumps_left--;
        spawn_burst(st, RN_PLAYER_X, g->py, ov_rgb(0x66, 0xDF, 0xFF), 8, 170.0f, false);
    }

    g->ducking = want_duck && (g->py >= RN_GROUND_Y - 1.0f);
    float grav = want_duck && g->py < RN_GROUND_Y ? 2800.0f : 1680.0f;
    g->vy += grav * dt;
    g->py += g->vy * dt;
    if (g->py >= RN_GROUND_Y) {
        g->py = RN_GROUND_Y;
        g->vy = 0.0f;
        g->jumps_left = 2;
    }

    // Spawn obstacles
    g->spawn_cd -= dt;
    if (g->spawn_cd <= 0.0f) {
        g->spawn_cd = rng_rangef(st, 0.85f, 1.55f) * (420.0f / g->speed);
        for (int i = 0; i < OV_RN_MAX_OBS; i++) {
            if (g->obs[i].active) continue;
            uint8_t kind = (uint8_t)rng_rangei(st, 0, 2);
            OvRnObstacle *o = &g->obs[i];
            o->active = true;
            o->kind = kind;
            o->x = OV_ARC_PLAY_W + 40.0f;
            if (kind == 0) { o->w = 34.0f; o->h = 46.0f; o->y = RN_GROUND_Y - o->h; }
            else if (kind == 1) { o->w = 38.0f; o->h = 88.0f; o->y = RN_GROUND_Y - o->h; }
            else { o->w = 54.0f; o->h = 30.0f; o->y = RN_GROUND_Y - 68.0f; } // duck under!
            break;
        }
    }

    // Spawn energy orbs
    g->orb_cd -= dt;
    if (g->orb_cd <= 0.0f) {
        g->orb_cd = rng_rangef(st, 0.9f, 1.6f);
        float base_y = RN_GROUND_Y - rng_rangef(st, 45.0f, 155.0f);
        for (int k = 0; k < 3; k++) {
            for (int i = 0; i < OV_RN_MAX_ORBS; i++) {
                if (!g->orbs[i].active) {
                    g->orbs[i] = (OvRnOrb){ .active = true, .x = OV_ARC_PLAY_W + 60.0f + k * 42.0f, .y = base_y - (k == 1 ? 18.0f : 0.0f), .phase = k * 0.8f };
                    break;
                }
            }
        }
    }

    // Player hitbox
    float ph = g->ducking ? 26.0f : 52.0f;
    float pw = 26.0f;
    float px1 = RN_PLAYER_X - pw * 0.5f;
    float py1 = g->py - ph;

    // Obstacles
    for (int i = 0; i < OV_RN_MAX_OBS; i++) {
        OvRnObstacle *o = &g->obs[i];
        if (!o->active) continue;
        o->x -= g->speed * dt;
        if (o->x + o->w < -30.0f) { o->active = false; continue; }
        if (px1 + pw > o->x + 4.0f && px1 < o->x + o->w - 4.0f &&
            py1 + ph > o->y + 4.0f && py1 < o->y + o->h - 4.0f) {
            spawn_burst(st, RN_PLAYER_X, g->py - ph * 0.5f, ov_rgb(0xFF, 0x6B, 0x6B), 24, 300.0f, true);
            arcade_trigger_gameover(st, "Hit Obstacle");
            return;
        }
    }

    // Orbs
    for (int i = 0; i < OV_RN_MAX_ORBS; i++) {
        OvRnOrb *ob = &g->orbs[i];
        if (!ob->active) continue;
        ob->x -= g->speed * dt;
        ob->phase += dt * 5.0f;
        if (ob->x < -30.0f) { ob->active = false; continue; }
        float dx = ob->x - RN_PLAYER_X;
        float dy = ob->y - (g->py - ph * 0.5f);
        if (dx * dx + dy * dy < 32.0f * 32.0f) {
            ob->active = false;
            arcade_add_score(st, 25);
            spawn_burst(st, ob->x, ob->y, ov_rgb(0xFF, 0xE0, 0x66), 8, 170.0f, false);
        }
    }
}

// =========================================================================
// Game 3: Snake
// =========================================================================
static void snake_place_food(OvArcadeState *st, int *ox, int *oy) {
    OvSnakeState *g = &st->snake;
    for (int tries = 0; tries < 200; tries++) {
        int fx = rng_rangei(st, 0, OV_SN_GRID_W - 1);
        int fy = rng_rangei(st, 0, OV_SN_GRID_H - 1);
        bool occ = false;
        for (int i = 0; i < g->len; i++) {
            if (g->x[i] == fx && g->y[i] == fy) { occ = true; break; }
        }
        if (!occ) { *ox = fx; *oy = fy; return; }
    }
    *ox = 2; *oy = 2;
}

static void snake_reset(OvArcadeState *st) {
    OvSnakeState *g = &st->snake;
    memset(g, 0, sizeof(*g));
    g->len = 4;
    for (int i = 0; i < g->len; i++) {
        g->x[i] = (int16_t)(12 - i);
        g->y[i] = (int16_t)(OV_SN_GRID_H / 2);
    }
    g->dir_x = 1; g->dir_y = 0;
    g->next_dx = 1; g->next_dy = 0;
    g->step_interval = 0.132f;
    snake_place_food(st, &g->food_x, &g->food_y);
}

static void snake_try_dir(OvSnakeState *g, int dx, int dy) {
    if (dx == -g->dir_x && dy == -g->dir_y) return; // block 180 reversal
    g->next_dx = dx;
    g->next_dy = dy;
}

static void snake_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    OvSnakeState *g = &st->snake;

    if ((in->down & OV_ARC_LEFT)  || in->stick_lx < -0.55f) snake_try_dir(g, -1, 0);
    else if ((in->down & OV_ARC_RIGHT) || in->stick_lx >  0.55f) snake_try_dir(g,  1, 0);
    else if ((in->down & OV_ARC_UP)    || in->stick_ly < -0.55f) snake_try_dir(g,  0, -1);
    else if ((in->down & OV_ARC_DOWN)  || in->stick_ly >  0.55f) snake_try_dir(g,  0,  1);

    // Touch swipe or directional tap
    if (in->touch_just_pressed && in->touch_y >= OV_ARC_PLAY_Y) {
        g->swipe_start_x = in->touch_x;
        g->swipe_start_y = in->touch_y;
        g->swipe_armed = true;
    } else if (in->touch_down && g->swipe_armed) {
        int dx = in->touch_x - g->swipe_start_x;
        int dy = in->touch_y - g->swipe_start_y;
        if (dx * dx + dy * dy >= 22 * 22) {
            if (abs(dx) > abs(dy)) snake_try_dir(g, dx > 0 ? 1 : -1, 0);
            else snake_try_dir(g, 0, dy > 0 ? 1 : -1);
            g->swipe_start_x = in->touch_x;
            g->swipe_start_y = in->touch_y;
        }
    } else if (in->touch_just_released && g->swipe_armed) {
        // Short tap: steer toward tapped side of snake head
        int cell = 28;
        int ox = (OV_ARC_PLAY_W - OV_SN_GRID_W * cell) / 2;
        int oy = (OV_ARC_PLAY_H - OV_SN_GRID_H * cell) / 2;
        int hx = OV_ARC_PLAY_X + ox + g->x[0] * cell + cell / 2;
        int hy = OV_ARC_PLAY_Y + oy + g->y[0] * cell + cell / 2;
        int dx = in->touch_x - hx;
        int dy = in->touch_y - hy;
        if (g->dir_x != 0) snake_try_dir(g, 0, dy > 0 ? 1 : -1);
        else snake_try_dir(g, dx > 0 ? 1 : -1, 0);
        g->swipe_armed = false;
    }

    if (g->bonus_active) {
        g->bonus_t -= dt;
        if (g->bonus_t <= 0.0f) g->bonus_active = false;
    }

    g->step_accum += dt;
    while (g->step_accum >= g->step_interval) {
        g->step_accum -= g->step_interval;
        g->dir_x = g->next_dx;
        g->dir_y = g->next_dy;
        int nx = g->x[0] + g->dir_x;
        int ny = g->y[0] + g->dir_y;

        if (nx < 0 || nx >= OV_SN_GRID_W || ny < 0 || ny >= OV_SN_GRID_H) {
            arcade_trigger_gameover(st, "Hit Wall");
            return;
        }
        bool ate = (nx == g->food_x && ny == g->food_y);
        bool ate_bonus = (g->bonus_active && nx == g->bonus_x && ny == g->bonus_y);
        int check_len = ate ? g->len : (g->len - 1);
        for (int i = 0; i < check_len; i++) {
            if (g->x[i] == nx && g->y[i] == ny) {
                arcade_trigger_gameover(st, "Bit Yourself");
                return;
            }
        }

        if (ate && g->len < OV_SN_MAX_LEN) g->len++;
        for (int i = g->len - 1; i > 0; i--) {
            g->x[i] = g->x[i - 1];
            g->y[i] = g->y[i - 1];
        }
        g->x[0] = (int16_t)nx;
        g->y[0] = (int16_t)ny;

        int cell = 28;
        int ox = (OV_ARC_PLAY_W - OV_SN_GRID_W * cell) / 2;
        int oy = (OV_ARC_PLAY_H - OV_SN_GRID_H * cell) / 2;

        if (ate) {
            arcade_add_score(st, 10);
            g->step_interval = clampf(0.132f - (g->len - 4) * 0.0022f, 0.062f, 0.132f);
            spawn_burst(st, (float)(ox + nx * cell + cell / 2), (float)(oy + ny * cell + cell / 2),
                        ov_rgb(0x7A, 0xFF, 0xA8), 10, 170.0f, false);
            snake_place_food(st, &g->food_x, &g->food_y);
            if (!g->bonus_active && (g->len % 5 == 0)) {
                snake_place_food(st, &g->bonus_x, &g->bonus_y);
                g->bonus_active = true;
                g->bonus_t = 7.5f;
            }
        }
        if (ate_bonus) {
            g->bonus_active = false;
            arcade_add_score(st, 50);
            spawn_burst(st, (float)(ox + nx * cell + cell / 2), (float)(oy + ny * cell + cell / 2),
                        ov_rgb(0xFF, 0xE0, 0x66), 16, 220.0f, false);
        }
    }
}

// =========================================================================
// Game 4: Fruit Slice (Fruit Ninja analog!)
// =========================================================================
static uint32_t fruit_outer_color(OvFruitKind k) {
    switch (k) {
    case OV_FRUIT_WATERMELON: return ov_rgb(0x2E, 0xB8, 0x5C);
    case OV_FRUIT_ORANGE:     return ov_rgb(0xFF, 0x8C, 0x24);
    case OV_FRUIT_APPLE:      return ov_rgb(0xE8, 0x35, 0x45);
    case OV_FRUIT_LEMON:      return ov_rgb(0xFF, 0xDF, 0x36);
    case OV_FRUIT_PLUM:       return ov_rgb(0x9C, 0x4D, 0xE8);
    default:                  return ov_rgb(0x24, 0x26, 0x2D);
    }
}

static uint32_t fruit_inner_color(OvFruitKind k) {
    switch (k) {
    case OV_FRUIT_WATERMELON: return ov_rgb(0xFF, 0x4D, 0x63);
    case OV_FRUIT_ORANGE:     return ov_rgb(0xFF, 0xB8, 0x4D);
    case OV_FRUIT_APPLE:      return ov_rgb(0xFF, 0xF1, 0xD6);
    case OV_FRUIT_LEMON:      return ov_rgb(0xFF, 0xF6, 0x99);
    case OV_FRUIT_PLUM:       return ov_rgb(0xD8, 0xA8, 0xFF);
    default:                  return ov_rgb(0xFF, 0x40, 0x40);
    }
}

static float fruit_radius(OvFruitKind k) {
    switch (k) {
    case OV_FRUIT_WATERMELON: return 34.0f;
    case OV_FRUIT_ORANGE:     return 27.0f;
    case OV_FRUIT_APPLE:      return 26.0f;
    case OV_FRUIT_LEMON:      return 25.0f;
    case OV_FRUIT_PLUM:       return 26.0f;
    default:                  return 28.0f; // bomb
    }
}

static void fruit_reset(OvArcadeState *st) {
    OvFruitState *g = &st->fruit;
    memset(g, 0, sizeof(*g));
    g->spawn_cd = 0.55f;
    g->cursor_x = OV_ARC_PLAY_W * 0.5f;
    g->cursor_y = OV_ARC_PLAY_H * 0.5f;
}

static void fruit_add_trail(OvFruitState *g, float x, float y) {
    g->trail[g->trail_head] = (OvFrTrailPt){ .active = true, .x = x, .y = y, .life = 0.22f, .max_life = 0.22f };
    g->trail_head = (g->trail_head + 1) % OV_FR_MAX_TRAIL;
}

static void fruit_add_popup(OvFruitState *g, float x, float y, uint32_t col, const char *txt) {
    for (int i = 0; i < OV_FR_MAX_POPUPS; i++) {
        if (!g->popups[i].active) {
            g->popups[i].active = true;
            g->popups[i].x = clampf(x, 80.0f, OV_ARC_PLAY_W - 80.0f);
            g->popups[i].y = clampf(y, 50.0f, OV_ARC_PLAY_H - 50.0f);
            g->popups[i].vy = -65.0f;
            g->popups[i].life = 0.95f;
            g->popups[i].color = col;
            snprintf(g->popups[i].text, sizeof(g->popups[i].text), "%s", txt);
            return;
        }
    }
}

static void fruit_spawn_halves(OvFruitState *g, const OvFrFruit *f, float cut_dx, float cut_dy) {
    float len = sqrtf(cut_dx * cut_dx + cut_dy * cut_dy);
    float nx = (len > 1e-3f) ? (-cut_dy / len) : 1.0f;
    float ny = (len > 1e-3f) ? ( cut_dx / len) : 0.0f;
    float cut_ang = atan2f(cut_dy, cut_dx);

    for (int s = -1; s <= 1; s += 2) {
        for (int i = 0; i < OV_FR_MAX_HALVES; i++) {
            if (!g->halves[i].active) {
                g->halves[i] = (OvFrHalf){
                    .active = true, .kind = f->kind,
                    .x = f->x + nx * (float)s * 8.0f,
                    .y = f->y + ny * (float)s * 8.0f,
                    .vx = f->vx + nx * (float)s * 125.0f,
                    .vy = f->vy + ny * (float)s * 70.0f - 45.0f,
                    .r = f->r,
                    .angle = cut_ang,
                    .spin = (float)s * 4.2f,
                    .life = 1.4f,
                    .side = (int8_t)s
                };
                break;
            }
        }
    }
}

static void fruit_slice_segment(OvArcadeState *st, float x1, float y1, float x2, float y2) {
    OvFruitState *g = &st->fruit;
    float dx = x2 - x1, dy = y2 - y1;
    if (dx * dx + dy * dy < 4.0f) return;

    for (int i = 0; i < OV_FR_MAX_FRUITS; i++) {
        OvFrFruit *f = &g->fruits[i];
        if (!f->active) continue;
        if (!ov_arcade_seg_circle_hit(x1, y1, x2, y2, f->x, f->y, f->r + 6.0f)) continue;

        f->active = false;
        if (f->kind == OV_FRUIT_BOMB) {
            g->hit_bomb = true;
            g->flash_t = 0.45f;
            g->flash_color = ov_rgb(0xFF, 0x3B, 0x3B);
            spawn_burst(st, f->x, f->y, ov_rgb(0xFF, 0x6B, 0x2B), 30, 360.0f, true);
            arcade_trigger_gameover(st, "BOOM! Sliced a Bomb");
            return;
        }

        // Fruit sliced!
        arcade_add_score(st, 10);
        fruit_spawn_halves(g, f, dx, dy);
        spawn_burst(st, f->x, f->y, fruit_inner_color(f->kind), 14, 240.0f, true);

        // Combo tracking
        if (g->combo_timer > 0.0f) {
            g->combo_count++;
        } else {
            g->combo_count = 1;
        }
        g->combo_timer = 0.24f;
        g->combo_x = f->x;
        g->combo_y = f->y;

        if (g->combo_count >= 2) {
            int bonus = 10 * g->combo_count;
            arcade_add_score(st, bonus);
            char msg[32];
            snprintf(msg, sizeof(msg), "x%d COMBO +%d!", g->combo_count, bonus);
            fruit_add_popup(g, f->x, f->y - 24.0f, ov_rgb(0xFF, 0xE0, 0x66), msg);
            g->flash_t = 0.14f;
            g->flash_color = ov_rgb(0xFF, 0xE0, 0x66);
        }
    }
}

static void fruit_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    OvFruitState *g = &st->fruit;

    // Fade trail
    for (int i = 0; i < OV_FR_MAX_TRAIL; i++) {
        if (!g->trail[i].active) continue;
        g->trail[i].life -= dt;
        if (g->trail[i].life <= 0.0f) g->trail[i].active = false;
    }
    if (g->flash_t > 0.0f) g->flash_t -= dt;
    if (g->combo_timer > 0.0f) {
        g->combo_timer -= dt;
        if (g->combo_timer <= 0.0f) g->combo_count = 0;
    }

    // ---- Blade input: Touchscreen OR Docked Stick ----
    bool touch_active_in_play = false;
    if (in->touch_sample_count > 0) {
        for (int s = 0; s < in->touch_sample_count; s++) {
            float tx = (float)(in->touch_sx[s] - OV_ARC_PLAY_X);
            float ty = (float)(in->touch_sy[s] - OV_ARC_PLAY_Y);
            if (in->touch_sy[s] < OV_ARC_PLAY_Y) continue;
            touch_active_in_play = true;
            g->cursor_visible = false;
            if (g->prev_blade_down) {
                fruit_slice_segment(st, g->prev_blade_x, g->prev_blade_y, tx, ty);
                if (st->game_over) return;
            }
            fruit_add_trail(g, tx, ty);
            g->prev_blade_down = true;
            g->prev_blade_x = tx;
            g->prev_blade_y = ty;
        }
    } else if (in->touch_down && in->touch_y >= OV_ARC_PLAY_Y) {
        float tx = (float)(in->touch_x - OV_ARC_PLAY_X);
        float ty = (float)(in->touch_y - OV_ARC_PLAY_Y);
        touch_active_in_play = true;
        g->cursor_visible = false;
        if (g->prev_blade_down) {
            fruit_slice_segment(st, g->prev_blade_x, g->prev_blade_y, tx, ty);
            if (st->game_over) return;
        }
        fruit_add_trail(g, tx, ty);
        g->prev_blade_down = true;
        g->prev_blade_x = tx;
        g->prev_blade_y = ty;
    }

    if (!touch_active_in_play) {
        // Docked controller fallback: L-stick or R-stick or D-pad moves cursor; hold A/ZR slices
        float sx = (fabsf(in->stick_rx) > fabsf(in->stick_lx)) ? in->stick_rx : in->stick_lx;
        float sy = (fabsf(in->stick_ry) > fabsf(in->stick_ly)) ? in->stick_ry : in->stick_ly;
        if (in->held & OV_ARC_LEFT)  sx = -1.0f;
        if (in->held & OV_ARC_RIGHT) sx =  1.0f;
        if (in->held & OV_ARC_UP)    sy = -1.0f;
        if (in->held & OV_ARC_DOWN)  sy =  1.0f;
        if (fabsf(sx) > 0.12f || fabsf(sy) > 0.12f || (in->held & (OV_ARC_A | OV_ARC_ZR))) {
            g->cursor_visible = true;
            g->cursor_x = clampf(g->cursor_x + sx * 720.0f * dt, 16.0f, OV_ARC_PLAY_W - 16.0f);
            g->cursor_y = clampf(g->cursor_y + sy * 620.0f * dt, 16.0f, OV_ARC_PLAY_H - 16.0f);
        }
        if (g->cursor_visible && (in->held & (OV_ARC_A | OV_ARC_ZR))) {
            if (g->prev_blade_down) {
                fruit_slice_segment(st, g->prev_blade_x, g->prev_blade_y, g->cursor_x, g->cursor_y);
                if (st->game_over) return;
            }
            fruit_add_trail(g, g->cursor_x, g->cursor_y);
            g->prev_blade_down = true;
            g->prev_blade_x = g->cursor_x;
            g->prev_blade_y = g->cursor_y;
        } else {
            g->prev_blade_down = false;
        }
    }

    // Spawn waves of fruits + occasional bombs
    g->spawn_cd -= dt;
    if (g->spawn_cd <= 0.0f) {
        g->wave_num++;
        int count = rng_rangei(st, 2, 3 + (g->wave_num / 5 > 2 ? 2 : g->wave_num / 5));
        g->spawn_cd = clampf(1.65f - g->wave_num * 0.03f, 0.85f, 1.65f);
        bool spawned_bomb = false;
        for (int k = 0; k < count; k++) {
            for (int i = 0; i < OV_FR_MAX_FRUITS; i++) {
                if (g->fruits[i].active) continue;
                OvFruitKind kind;
                if (!spawned_bomb && g->wave_num >= 2 && rng_rangei(st, 0, 99) < 18) {
                    kind = OV_FRUIT_BOMB;
                    spawned_bomb = true;
                } else {
                    kind = (OvFruitKind)rng_rangei(st, 0, 4);
                }
                float sx = rng_rangef(st, 140.0f, OV_ARC_PLAY_W - 140.0f);
                float center_bias = (OV_ARC_PLAY_W * 0.5f - sx) * rng_rangef(st, 0.18f, 0.42f);
                g->fruits[i] = (OvFrFruit){
                    .active = true, .kind = kind,
                    .x = sx, .y = OV_ARC_PLAY_H + 30.0f + k * 24.0f,
                    .vx = center_bias + rng_rangef(st, -65.0f, 65.0f),
                    .vy = -rng_rangef(st, 590.0f, 710.0f),
                    .r = fruit_radius(kind),
                    .angle = rng_rangef(st, 0.0f, 6.28f),
                    .spin = rng_rangef(st, -3.5f, 3.5f),
                    .entered_view = false
                };
                break;
            }
        }
    }

    // Step fruits (parabolic gravity)
    for (int i = 0; i < OV_FR_MAX_FRUITS; i++) {
        OvFrFruit *f = &g->fruits[i];
        if (!f->active) continue;
        f->x += f->vx * dt;
        f->y += f->vy * dt;
        f->vy += 520.0f * dt;
        f->angle += f->spin * dt;
        if (f->y < OV_ARC_PLAY_H - 20.0f) f->entered_view = true;
        if (f->x < f->r + 8.0f) { f->x = f->r + 8.0f; f->vx = fabsf(f->vx) * 0.8f; }
        if (f->x > OV_ARC_PLAY_W - f->r - 8.0f) { f->x = OV_ARC_PLAY_W - f->r - 8.0f; f->vx = -fabsf(f->vx) * 0.8f; }

        if (f->entered_view && f->y - f->r > OV_ARC_PLAY_H + 18.0f) {
            f->active = false;
            if (f->kind != OV_FRUIT_BOMB) {
                g->misses++;
                if (g->misses >= 3) {
                    arcade_trigger_gameover(st, "Missed 3 Fruits");
                    return;
                }
            }
        }
    }

    // Step sliced halves
    for (int i = 0; i < OV_FR_MAX_HALVES; i++) {
        OvFrHalf *h = &g->halves[i];
        if (!h->active) continue;
        h->life -= dt;
        h->x += h->vx * dt;
        h->y += h->vy * dt;
        h->vy += 600.0f * dt;
        h->angle += h->spin * dt;
        if (h->life <= 0.0f || h->y > OV_ARC_PLAY_H + 60.0f) h->active = false;
    }

    // Step popups
    for (int i = 0; i < OV_FR_MAX_POPUPS; i++) {
        OvFrPopup *p = &g->popups[i];
        if (!p->active) continue;
        p->life -= dt;
        p->y += p->vy * dt;
        if (p->life <= 0.0f) p->active = false;
    }
}

// =========================================================================
// Public Lifecycle & Step
// =========================================================================
void ov_arcade_restart(OvArcadeState *st) {
    if (!st) return;
    st->score = 0;
    st->game_over = false;
    st->new_record = false;
    st->over_reason[0] = 0;
    clear_particles(st);
    switch (st->game) {
    case OV_ARCADE_SHOOTER:  shooter_reset(st); break;
    case OV_ARCADE_BREAKOUT: breakout_reset(st); break;
    case OV_ARCADE_RUNNER:   runner_reset(st); break;
    case OV_ARCADE_SNAKE:    snake_reset(st); break;
    case OV_ARCADE_FRUIT:    fruit_reset(st); break;
    default: break;
    }
}

void ov_arcade_select_game(OvArcadeState *st, OvArcadeGame game) {
    if (!st) return;
    if ((int)game < 0) game = (OvArcadeGame)(OV_ARCADE_GAME_COUNT - 1);
    if (game >= OV_ARCADE_GAME_COUNT) game = OV_ARCADE_SHOOTER;
    if (st->scores_dirty) {
        ov_arcade_scores_save(st);
        st->scores_dirty = false;
    }
    st->game = game;
    ov_arcade_restart(st);
}

void ov_arcade_init(OvArcadeState *st) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->rng_state = 0x5EED2026u;
    st->game = OV_ARCADE_FRUIT; // showcase touch-ready Fruit Slice or Shooter
    st->game = OV_ARCADE_SHOOTER;
    ov_arcade_restart(st);
}

bool ov_arcade_step(OvArcadeState *st, const OvArcadeInput *in, float dt) {
    if (!st || !in) return true;
    dt = clampf(dt, 0.001f, 0.05f);
    st->elapsed += dt;

    // Exit check: B, +, or tapping Back pill
    if (in->down & (OV_ARC_B | OV_ARC_PLUS)) {
        if (st->scores_dirty) { ov_arcade_scores_save(st); st->scores_dirty = false; }
        return false;
    }

    ArcRect pills[OV_ARCADE_GAME_COUNT], back_btn;
    arcade_header_rects(pills, &back_btn);

    if (in->touch_just_pressed) {
        if (rect_contains(back_btn, in->touch_x, in->touch_y)) {
            if (st->scores_dirty) { ov_arcade_scores_save(st); st->scores_dirty = false; }
            return false;
        }
        for (int i = 0; i < OV_ARCADE_GAME_COUNT; i++) {
            if (rect_contains(pills[i], in->touch_x, in->touch_y)) {
                ov_arcade_select_game(st, (OvArcadeGame)i);
                return true;
            }
        }
    }

    // Instant game switch with L / R
    if (in->down & OV_ARC_L) {
        ov_arcade_select_game(st, (OvArcadeGame)((st->game + OV_ARCADE_GAME_COUNT - 1) % OV_ARCADE_GAME_COUNT));
        return true;
    }
    if (in->down & OV_ARC_R) {
        ov_arcade_select_game(st, (OvArcadeGame)((st->game + 1) % OV_ARCADE_GAME_COUNT));
        return true;
    }

    step_particles(st, dt);

    if (st->game_over) {
        if ((in->down & OV_ARC_A) || (in->touch_just_pressed && in->touch_y >= OV_ARC_PLAY_Y)) {
            ov_arcade_restart(st);
        }
        return true;
    }

    switch (st->game) {
    case OV_ARCADE_SHOOTER:  shooter_step(st, in, dt); break;
    case OV_ARCADE_BREAKOUT: breakout_step(st, in, dt); break;
    case OV_ARCADE_RUNNER:   runner_step(st, in, dt); break;
    case OV_ARCADE_SNAKE:    snake_step(st, in, dt); break;
    case OV_ARCADE_FRUIT:    fruit_step(st, in, dt); break;
    default: break;
    }
    return true;
}

// =========================================================================
// Rendering Helpers (1280x720, zero heap allocations, theme-aware)
// =========================================================================
static void draw_thick_seg(OvCanvas *c, float x1, float y1, float x2, float y2, float r1, float r2, uint32_t col) {
    float dx = x2 - x1, dy = y2 - y1;
    float dist = sqrtf(dx * dx + dy * dy);
    int steps = (int)(dist / 3.0f) + 1;
    if (steps > 48) steps = 48;
    for (int i = 0; i <= steps; i++) {
        float t = (steps > 0) ? ((float)i / (float)steps) : 0.0f;
        float x = x1 + dx * t;
        float y = y1 + dy * t;
        float r = r1 + (r2 - r1) * t;
        if (r >= 0.8f) ov_fill_circle(c, x, y, r, col);
    }
}

static void draw_fruit_half(OvCanvas *c, float cx, float cy, float r, float angle, int8_t side, uint32_t outer, uint32_t inner) {
    // Render a crisp half-disc directly into c->pixels clipped to playfield
    int x0 = (int)floorf(cx - r - 1.0f);
    int y0 = (int)floorf(cy - r - 1.0f);
    int x1 = (int)ceilf(cx + r + 1.0f);
    int y1 = (int)ceilf(cy + r + 1.0f);
    if (x0 < OV_ARC_PLAY_X) x0 = OV_ARC_PLAY_X;
    if (y0 < OV_ARC_PLAY_Y) y0 = OV_ARC_PLAY_Y;
    if (x1 > OV_ARC_PLAY_X + OV_ARC_PLAY_W) x1 = OV_ARC_PLAY_X + OV_ARC_PLAY_W;
    if (y1 > OV_ARC_PLAY_Y + OV_ARC_PLAY_H) y1 = OV_ARC_PLAY_Y + OV_ARC_PLAY_H;

    float nx = -sinf(angle) * (float)side;
    float ny =  cosf(angle) * (float)side;
    float r2 = r * r;
    float ir2 = (r * 0.76f) * (r * 0.76f);

    for (int py = y0; py < y1; py++) {
        uint32_t *row = c->pixels + py * c->stride_px;
        float dy = (float)py + 0.5f - cy;
        for (int px = x0; px < x1; px++) {
            float dx = (float)px + 0.5f - cx;
            float d2 = dx * dx + dy * dy;
            if (d2 > r2) continue;
            if (dx * nx + dy * ny < 0.0f) continue;
            row[px] = (d2 <= ir2) ? inner : outer;
        }
    }
}

static void render_shooter(OvCanvas *c, const OvArcadeState *st, const OvThemeSwatches *sw) {
    const OvShooterState *g = &st->shooter;
    // Starfield
    for (int i = 0; i < 42; i++) {
        int sx = OV_ARC_PLAY_X + ((i * 373 + i * i * 53 + 41) % OV_ARC_PLAY_W);
        int sy = OV_ARC_PLAY_Y + (((int)(st->elapsed * (30.0f + (i % 3) * 28.0f)) + i * 89) % OV_ARC_PLAY_H);
        ov_fill_circle(c, (float)sx, (float)sy, (i % 4 == 0) ? 2.0f : 1.3f, col_alpha(sw->text, (i % 2) ? 90 : 50));
    }

    // Power-ups
    for (int i = 0; i < OV_SH_MAX_PUPS; i++) {
        const OvShPowerup *p = &g->pups[i];
        if (!p->active) continue;
        float px = OV_ARC_PLAY_X + p->x, py = OV_ARC_PLAY_Y + p->y;
        uint32_t pc = (p->kind == 0) ? ov_rgb(0xFF, 0xD1, 0x66) : (p->kind == 1 ? ov_rgb(0x66, 0xDF, 0xFF) : ov_rgb(0x7A, 0xFF, 0xA8));
        ov_fill_circle(c, px, py, 13.0f, col_alpha(pc, 65));
        ov_fill_circle(c, px, py, 9.0f, pc);
        ov_draw_text_center(c, OV_FONT_BOLD, 11.0f, (int)px, (int)py - 6, ov_rgb(0x10, 0x14, 0x18),
                            p->kind == 0 ? "3" : (p->kind == 1 ? "R" : "S"));
    }

    // Bullets
    for (int i = 0; i < OV_SH_MAX_BULLETS; i++) {
        if (!g->bullets[i].active) continue;
        ov_fill_rrect(c, (int)(OV_ARC_PLAY_X + g->bullets[i].x - 3), (int)(OV_ARC_PLAY_Y + g->bullets[i].y - 9), 6, 18, 3.0f, sw->highlight);
    }
    for (int i = 0; i < OV_SH_MAX_EBULLETS; i++) {
        if (!g->ebullets[i].active) continue;
        ov_fill_circle(c, OV_ARC_PLAY_X + g->ebullets[i].x, OV_ARC_PLAY_Y + g->ebullets[i].y, 5.5f, ov_rgb(0xFF, 0x5E, 0x78));
    }

    // Enemies
    for (int i = 0; i < OV_SH_MAX_ENEMIES; i++) {
        const OvShEnemy *e = &g->enemies[i];
        if (!e->active) continue;
        float ex = OV_ARC_PLAY_X + e->x, ey = OV_ARC_PLAY_Y + e->y;
        uint32_t ec = (e->kind == 0) ? ov_rgb(0xFF, 0x9F, 0x43) : (e->kind == 1 ? ov_rgb(0xC5, 0x7B, 0xFF) : ov_rgb(0xFF, 0x5E, 0x78));
        float r = (e->kind == 2) ? 22.0f : 16.0f;
        ov_fill_circle(c, ex, ey, r + 5.0f, col_alpha(ec, 48));
        ov_fill_rrect(c, (int)(ex - r), (int)(ey - r * 0.65f), (int)(r * 2.0f), (int)(r * 1.3f), 7.0f, ec);
        ov_fill_circle(c, ex - r * 0.35f, ey - 1.0f, 3.2f, ov_rgb(0x16, 0x18, 0x20));
        ov_fill_circle(c, ex + r * 0.35f, ey - 1.0f, 3.2f, ov_rgb(0x16, 0x18, 0x20));
    }

    // Player ship
    if (g->invuln_t <= 0.0f || ((int)(st->elapsed * 16.0f) % 2 == 0)) {
        float px = OV_ARC_PLAY_X + g->px, py = OV_ARC_PLAY_Y + g->py;
        ov_draw_glow(c, px, py + 12.0f, 32.0f, 20.0f, sw->accent, 0.35f);
        if (g->shield) {
            ov_fill_circle(c, px, py, 30.0f, ov_rgba(0x66, 0xDF, 0xFF, 52));
            ov_stroke_rrect(c, (int)(px - 29), (int)(py - 29), 58, 58, 29.0f, 2.0f, ov_rgb(0x66, 0xDF, 0xFF));
        }
        ov_fill_rrect(c, (int)(px - 22), (int)(py - 4), 44, 16, 6.0f, sw->accent);
        ov_fill_rrect(c, (int)(px - 8), (int)(py - 22), 16, 30, 7.0f, sw->highlight);
        ov_fill_circle(c, px, py - 8.0f, 5.0f, sw->text);
    }

    // Status badges
    char buf[96];
    snprintf(buf, sizeof(buf), "WAVE %d%s%s%s", g->wave,
             g->triple_t > 0 ? "  •  TRIPLE" : "",
             g->rapid_t  > 0 ? "  •  RAPID" : "",
             g->shield       ? "  •  SHIELD" : "");
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, OV_ARC_PLAY_X + 14, OV_ARC_PLAY_Y + 10, sw->highlight, buf);
}

static void render_breakout(OvCanvas *c, const OvArcadeState *st, const OvThemeSwatches *sw) {
    const OvBreakoutState *g = &st->breakout;
    int bw = (OV_ARC_PLAY_W - 64 - (OV_BR_COLS - 1) * 8) / OV_BR_COLS;
    int bh = 26;
    int bx0 = OV_ARC_PLAY_X + (OV_ARC_PLAY_W - (OV_BR_COLS * bw + (OV_BR_COLS - 1) * 8)) / 2;
    int by0 = OV_ARC_PLAY_Y + 44;

    uint32_t row_cols[OV_BR_ROWS] = {
        sw->highlight,
        col_mix(sw->highlight, sw->accent, 0.35f),
        sw->accent,
        col_mix(sw->accent, ov_rgb(0x66, 0xDF, 0xFF), 0.35f),
        col_mix(sw->accent, ov_rgb(0xFF, 0xB8, 0x4D), 0.45f),
        col_mix(sw->card, sw->highlight, 0.55f),
    };

    for (int r = 0; r < OV_BR_ROWS; r++) {
        for (int col = 0; col < OV_BR_COLS; col++) {
            uint8_t hp = g->bricks[r][col];
            if (!hp) continue;
            int x = bx0 + col * (bw + 8);
            int y = by0 + r * (bh + 8);
            ov_fill_rrect(c, x, y, bw, bh, 6.0f, row_cols[r]);
            if (hp >= 2) ov_stroke_rrect(c, x, y, bw, bh, 6.0f, 2.0f, col_alpha(sw->text, 210));
        }
    }

    // Power-ups
    for (int i = 0; i < OV_BR_MAX_PUPS; i++) {
        const OvBrPowerup *p = &g->pups[i];
        if (!p->active) continue;
        float px = OV_ARC_PLAY_X + p->x, py = OV_ARC_PLAY_Y + p->y;
        uint32_t pc = (p->kind == 0) ? ov_rgb(0x66, 0xDF, 0xFF) : (p->kind == 1 ? ov_rgb(0xFF, 0xD1, 0x66) : ov_rgb(0x7A, 0xFF, 0xA8));
        ov_fill_rrect(c, (int)(px - 22), (int)(py - 10), 44, 20, 10.0f, pc);
        ov_draw_text_center(c, OV_FONT_BOLD, 11.0f, (int)px, (int)py - 6, ov_rgb(0x10, 0x14, 0x18),
                            p->kind == 0 ? "WIDE" : (p->kind == 1 ? "+BALL" : "+1UP"));
    }

    // Paddle
    int px = (int)(OV_ARC_PLAY_X + g->pad_x - g->pad_w * 0.5f);
    int py = (int)(OV_ARC_PLAY_Y + OV_ARC_PLAY_H - 43.0f);
    ov_fill_rrect_hgrad(c, px, py, (int)g->pad_w, 15, 7.5f, sw->accent, sw->highlight);
    ov_stroke_rrect(c, px, py, (int)g->pad_w, 15, 7.5f, 1.2f, col_alpha(sw->text, 160));

    // Balls
    for (int i = 0; i < OV_BR_MAX_BALLS; i++) {
        if (!g->balls[i].active) continue;
        float bx = OV_ARC_PLAY_X + g->balls[i].x;
        float by = OV_ARC_PLAY_Y + g->balls[i].y;
        ov_fill_circle(c, bx, by, g->balls[i].r + 4.0f, col_alpha(sw->highlight, 70));
        ov_fill_circle(c, bx, by, g->balls[i].r, sw->text);
    }

    char buf[64];
    snprintf(buf, sizeof(buf), "LEVEL %d%s", g->level, g->wide_t > 0 ? "  •  WIDE PADDLE" : "");
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, OV_ARC_PLAY_X + 14, OV_ARC_PLAY_Y + 10, sw->highlight, buf);
}

static void render_runner(OvCanvas *c, const OvArcadeState *st, const OvThemeSwatches *sw) {
    const OvRunnerState *g = &st->runner;
    int gy = (int)(OV_ARC_PLAY_Y + RN_GROUND_Y);

    // Horizon glow & scrolling ground grid
    ov_draw_glow(c, OV_ARC_PLAY_X + OV_ARC_PLAY_W * 0.5f, (float)gy, 520.0f, 90.0f, sw->accent, 0.16f);
    ov_fill_rect(c, OV_ARC_PLAY_X + 4, gy, OV_ARC_PLAY_W - 8, 3, sw->highlight);
    for (int gx = (int)(-g->scroll_x); gx < OV_ARC_PLAY_W; gx += 64) {
        if (gx >= 4 && gx < OV_ARC_PLAY_W - 4) {
            ov_fill_rect(c, OV_ARC_PLAY_X + gx, gy + 3, 2, OV_ARC_PLAY_H - (int)RN_GROUND_Y - 8, col_alpha(sw->accent, 55));
        }
    }

    // Orbs
    for (int i = 0; i < OV_RN_MAX_ORBS; i++) {
        const OvRnOrb *ob = &g->orbs[i];
        if (!ob->active) continue;
        float ox = OV_ARC_PLAY_X + ob->x;
        float oy = OV_ARC_PLAY_Y + ob->y + sinf(ob->phase) * 5.0f;
        ov_fill_circle(c, ox, oy, 13.0f, ov_rgba(0xFF, 0xE0, 0x66, 65));
        ov_fill_circle(c, ox, oy, 8.0f, ov_rgb(0xFF, 0xE0, 0x66));
    }

    // Obstacles
    for (int i = 0; i < OV_RN_MAX_OBS; i++) {
        const OvRnObstacle *o = &g->obs[i];
        if (!o->active) continue;
        uint32_t oc = (o->kind == 2) ? ov_rgb(0xC5, 0x7B, 0xFF) : ov_rgb(0xFF, 0x5E, 0x78);
        ov_fill_rrect(c, (int)(OV_ARC_PLAY_X + o->x), (int)(OV_ARC_PLAY_Y + o->y), (int)o->w, (int)o->h, 6.0f, oc);
        ov_stroke_rrect(c, (int)(OV_ARC_PLAY_X + o->x), (int)(OV_ARC_PLAY_Y + o->y), (int)o->w, (int)o->h, 6.0f, 1.5f, col_alpha(sw->text, 160));
    }

    // Runner character
    float ph = g->ducking ? 26.0f : 52.0f;
    float pw = 28.0f;
    int px = (int)(OV_ARC_PLAY_X + RN_PLAYER_X - pw * 0.5f);
    int py = (int)(OV_ARC_PLAY_Y + g->py - ph);
    ov_draw_glow(c, OV_ARC_PLAY_X + RN_PLAYER_X, OV_ARC_PLAY_Y + g->py - ph * 0.5f, 32.0f, 32.0f, sw->highlight, 0.28f);
    ov_fill_rrect(c, px, py, (int)pw, (int)ph, 8.0f, sw->highlight);
    ov_fill_rrect(c, px + 14, py + 6, 10, 8, 3.0f, sw->text); // visor

    char buf[64];
    snprintf(buf, sizeof(buf), "SPEED %.0f  •  DIST %dm", g->speed, (int)(g->dist / 20.0f));
    ov_draw_text(c, OV_FONT_BOLD, 13.0f, OV_ARC_PLAY_X + 14, OV_ARC_PLAY_Y + 10, sw->highlight, buf);
}

static void render_snake(OvCanvas *c, const OvArcadeState *st, const OvThemeSwatches *sw) {
    const OvSnakeState *g = &st->snake;
    int cell = 28;
    int gw = OV_SN_GRID_W * cell;
    int gh = OV_SN_GRID_H * cell;
    int ox = OV_ARC_PLAY_X + (OV_ARC_PLAY_W - gw) / 2;
    int oy = OV_ARC_PLAY_Y + (OV_ARC_PLAY_H - gh) / 2;

    ov_fill_rrect(c, ox - 4, oy - 4, gw + 8, gh + 8, 10.0f, col_mix(sw->bg, ov_rgb(0, 0, 0), 0.25f));
    ov_stroke_rrect(c, ox - 4, oy - 4, gw + 8, gh + 8, 10.0f, 1.5f, col_alpha(sw->accent, 140));

    // Subtle grid lines
    uint32_t gcol = col_alpha(sw->text, 16);
    for (int x = 1; x < OV_SN_GRID_W; x++) ov_fill_rect(c, ox + x * cell, oy, 1, gh, gcol);
    for (int y = 1; y < OV_SN_GRID_H; y++) ov_fill_rect(c, ox, oy + y * cell, gw, 1, gcol);

    // Food
    float fx = ox + g->food_x * cell + cell * 0.5f;
    float fy = oy + g->food_y * cell + cell * 0.5f;
    ov_fill_circle(c, fx, fy, 13.0f, ov_rgba(0xFF, 0x5E, 0x78, 65));
    ov_fill_circle(c, fx, fy, 9.0f, ov_rgb(0xFF, 0x5E, 0x78));

    // Bonus orb
    if (g->bonus_active) {
        float bx = ox + g->bonus_x * cell + cell * 0.5f;
        float by = oy + g->bonus_y * cell + cell * 0.5f;
        float pulse = 9.0f + sinf(st->elapsed * 10.0f) * 2.5f;
        ov_fill_circle(c, bx, by, pulse + 5.0f, ov_rgba(0xFF, 0xE0, 0x66, 75));
        ov_fill_circle(c, bx, by, pulse, ov_rgb(0xFF, 0xE0, 0x66));
    }

    // Snake segments
    for (int i = g->len - 1; i >= 0; i--) {
        int sx = ox + g->x[i] * cell + 2;
        int sy = oy + g->y[i] * cell + 2;
        float t = (g->len > 1) ? ((float)i / (float)(g->len - 1)) : 0.0f;
        uint32_t sc = (i == 0) ? sw->highlight : col_mix(sw->accent, sw->card, t * 0.55f);
        ov_fill_rrect(c, sx, sy, cell - 4, cell - 4, (i == 0) ? 8.0f : 6.0f, sc);
        if (i == 0) {
            ov_fill_circle(c, (float)(sx + cell / 2 - 4), (float)(sy + cell / 2 - 3), 2.5f, ov_rgb(0x10, 0x14, 0x18));
            ov_fill_circle(c, (float)(sx + cell / 2 + 4), (float)(sy + cell / 2 - 3), 2.5f, ov_rgb(0x10, 0x14, 0x18));
        }
    }
}

static void render_fruit(OvCanvas *c, const OvArcadeState *st, const OvThemeSwatches *sw) {
    const OvFruitState *g = &st->fruit;

    // Subtle dojo horizon lines
    ov_draw_glow(c, OV_ARC_PLAY_X + OV_ARC_PLAY_W * 0.5f, OV_ARC_PLAY_Y + OV_ARC_PLAY_H, 560.0f, 180.0f, sw->accent, 0.14f);

    // Sliced halves
    for (int i = 0; i < OV_FR_MAX_HALVES; i++) {
        const OvFrHalf *h = &g->halves[i];
        if (!h->active) continue;
        draw_fruit_half(c, OV_ARC_PLAY_X + h->x, OV_ARC_PLAY_Y + h->y, h->r, h->angle, h->side,
                        fruit_outer_color(h->kind), fruit_inner_color(h->kind));
    }

    // Active fruits & bombs
    for (int i = 0; i < OV_FR_MAX_FRUITS; i++) {
        const OvFrFruit *f = &g->fruits[i];
        if (!f->active) continue;
        float fx = OV_ARC_PLAY_X + f->x;
        float fy = OV_ARC_PLAY_Y + f->y;
        if (fy - f->r > OV_ARC_PLAY_Y + OV_ARC_PLAY_H + 10.0f) continue;

        if (f->kind == OV_FRUIT_BOMB) {
            ov_fill_circle(c, fx, fy, f->r + 7.0f, ov_rgba(0xFF, 0x3B, 0x3B, 70));
            ov_fill_circle(c, fx, fy, f->r, ov_rgb(0x22, 0x24, 0x2C));
            ov_stroke_rrect(c, (int)(fx - f->r), (int)(fy - f->r), (int)(f->r * 2), (int)(f->r * 2), f->r, 2.2f, ov_rgb(0xFF, 0x45, 0x45));
            ov_draw_text_center(c, OV_FONT_BOLD, 18.0f, (int)fx, (int)fy - 10, ov_rgb(0xFF, 0x4D, 0x4D), "X");
            // Sparking fuse
            float spark_x = fx + cosf(f->angle) * (f->r + 6.0f);
            float spark_y = fy - sinf(f->angle) * (f->r + 6.0f);
            ov_fill_circle(c, spark_x, spark_y, 5.5f, ov_rgb(0xFF, 0xD1, 0x47));
            ov_fill_circle(c, spark_x, spark_y, 2.8f, ov_rgb(0xFF, 0xFF, 0xFF));
        } else {
            uint32_t oc = fruit_outer_color(f->kind);
            uint32_t ic = fruit_inner_color(f->kind);
            ov_fill_circle(c, fx, fy, f->r + 5.0f, col_alpha(oc, 50));
            ov_fill_circle(c, fx, fy, f->r, oc);
            ov_fill_circle(c, fx, fy, f->r * 0.78f, ic);
            // Gloss highlight
            ov_fill_circle(c, fx - f->r * 0.30f, fy - f->r * 0.30f, f->r * 0.22f, ov_rgba(0xFF, 0xFF, 0xFF, 110));
        }
    }

    // Glowing fading blade trail
    for (int i = 1; i < OV_FR_MAX_TRAIL; i++) {
        int idx0 = (g->trail_head + i - 1) % OV_FR_MAX_TRAIL;
        int idx1 = (g->trail_head + i) % OV_FR_MAX_TRAIL;
        const OvFrTrailPt *p0 = &g->trail[idx0];
        const OvFrTrailPt *p1 = &g->trail[idx1];
        if (!p0->active || !p1->active) continue;
        float dx = p1->x - p0->x, dy = p1->y - p0->y;
        if (dx * dx + dy * dy > 240.0f * 240.0f) continue; // separate swipes
        float a0 = clampf(p0->life / p0->max_life, 0.0f, 1.0f);
        float a1 = clampf(p1->life / p1->max_life, 0.0f, 1.0f);
        draw_thick_seg(c, OV_ARC_PLAY_X + p0->x, OV_ARC_PLAY_Y + p0->y,
                       OV_ARC_PLAY_X + p1->x, OV_ARC_PLAY_Y + p1->y,
                       a0 * 9.0f, a1 * 9.0f, col_alpha(sw->highlight, (uint8_t)(a1 * 135.0f)));
        draw_thick_seg(c, OV_ARC_PLAY_X + p0->x, OV_ARC_PLAY_Y + p0->y,
                       OV_ARC_PLAY_X + p1->x, OV_ARC_PLAY_Y + p1->y,
                       a0 * 4.0f, a1 * 4.0f, col_alpha(ov_rgb(0xFF, 0xFF, 0xFF), (uint8_t)(a1 * 245.0f)));
    }

    // Docked cursor
    if (g->cursor_visible) {
        float cx = OV_ARC_PLAY_X + g->cursor_x;
        float cy = OV_ARC_PLAY_Y + g->cursor_y;
        ov_fill_circle(c, cx, cy, 13.0f, col_alpha(sw->highlight, 75));
        ov_fill_circle(c, cx, cy, 5.5f, ov_rgb(0xFF, 0xFF, 0xFF));
    }

    // Combo popups
    for (int i = 0; i < OV_FR_MAX_POPUPS; i++) {
        const OvFrPopup *p = &g->popups[i];
        if (!p->active) continue;
        uint8_t al = (uint8_t)(clampf(p->life / 0.95f, 0.0f, 1.0f) * 255.0f);
        ov_draw_text_center(c, OV_FONT_BOLD, 21.0f, (int)(OV_ARC_PLAY_X + p->x), (int)(OV_ARC_PLAY_Y + p->y),
                            col_alpha(p->color, al), p->text);
    }

    // Flash overlay on combo / bomb
    if (g->flash_t > 0.0f) {
        ov_fill_rrect(c, OV_ARC_PLAY_X, OV_ARC_PLAY_Y, OV_ARC_PLAY_W, OV_ARC_PLAY_H, 14.0f,
                      col_alpha(g->flash_color, (uint8_t)(clampf(g->flash_t * 2.0f, 0.0f, 1.0f) * 60.0f)));
    }

    // 3 Miss X indicators top-right of playfield
    for (int i = 0; i < 3; i++) {
        bool missed = (i < g->misses);
        int mx = OV_ARC_PLAY_X + OV_ARC_PLAY_W - 104 + i * 32;
        int my = OV_ARC_PLAY_Y + 12;
        ov_fill_rrect(c, mx, my, 26, 26, 6.0f, missed ? ov_rgba(0xFF, 0x45, 0x45, 70) : col_alpha(sw->card, 180));
        ov_stroke_rrect(c, mx, my, 26, 26, 6.0f, 1.3f, missed ? ov_rgb(0xFF, 0x55, 0x55) : col_alpha(sw->text, 60));
        ov_draw_text_center(c, OV_FONT_BOLD, 15.0f, mx + 13, my + 4, missed ? ov_rgb(0xFF, 0x60, 0x60) : col_alpha(sw->text, 75), "X");
    }
}

void ov_arcade_render(OvCanvas *c, const OvArcadeState *st, const OvArcadeProgress *prog) {
    if (!c || !st) return;

    OvThemeSwatches sw;
    ov_theme_swatches(ov_theme_get(), &sw);
    ov_theme_set_remap(false);

    // Full-screen dim backdrop over underlying OunceVault UI
    ov_fill_rect(c, 0, 0, c->width, c->height, col_alpha(col_mix(sw.bg, ov_rgb(0, 0, 0), 0.35f), 238));

    // ---- 1. Top Live Install Progress Strip (y=14, h=44) ----
    int sx = 24, sy = 14, sw_w = 1232, sh = 44;
    ov_fill_rrect(c, sx, sy, sw_w, sh, 12.0f, sw.card);
    if (prog && prog->complete) {
        ov_stroke_rrect(c, sx, sy, sw_w, sh, 12.0f, 1.8f, ov_rgb(0x7A, 0xE2, 0x8A));
        ov_fill_rrect(c, sx + 12, sy + 9, 174, 26, 13.0f, ov_rgba(0x7A, 0xE2, 0x8A, 55));
        ov_draw_text_center(c, OV_FONT_BOLD, 13.5f, sx + 99, sy + 14, ov_rgb(0x7A, 0xE2, 0x8A), "INSTALL COMPLETE!");
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 15.0f, sx + 200, sy + 13, 760, sw.text,
                              prog->title[0] ? prog->title : "Game installed to HOME");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.5f, sx + sw_w - 16, sy + 14, col_alpha(sw.text, 190),
                           "Press [B] when ready");
    } else if (prog && prog->active) {
        uint32_t bar_col = prog->error ? ov_rgb(0xFF, 0x5E, 0x78) :
                           (prog->finalizing ? ov_rgb(0xFF, 0xC8, 0x57) : sw.highlight);
        ov_stroke_rrect(c, sx, sy, sw_w, sh, 12.0f, 1.5f, col_alpha(bar_col, 170));
        ov_fill_circle(c, (float)(sx + 22), (float)(sy + 22), 6.0f, bar_col);
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 14.5f, sx + 38, sy + 13, 360, sw.text,
                              prog->title[0] ? prog->title : "Installing...");
        // Progress bar
        int bx = sx + 412, by = sy + 14, bw = 420, bh = 16;
        ov_fill_rrect(c, bx, by, bw, bh, 8.0f, col_mix(sw.bg, ov_rgb(0, 0, 0), 0.3f));
        float f = clampf(prog->frac, 0.0f, 1.0f);
        int fw = (int)(bw * f);
        if (fw > 4) ov_fill_rrect_hgrad(c, bx, by, fw, bh, 8.0f, sw.accent, bar_col);
        char pbuf[192];
        if (prog->speed_mbps > 0.05) {
            snprintf(pbuf, sizeof(pbuf), "%3.0f%%  •  %.1f MB/s  •  %s", f * 100.0f, prog->speed_mbps, prog->stage);
        } else {
            snprintf(pbuf, sizeof(pbuf), "%3.0f%%  •  %s", f * 100.0f, prog->stage[0] ? prog->stage : "Working...");
        }
        ov_draw_text_ellipsis(c, OV_FONT_BOLD, 13.5f, bx + bw + 14, sy + 14, sw_w - (bx - sx) - bw - 26, sw.text, pbuf);
    } else {
        ov_stroke_rrect(c, sx, sy, sw_w, sh, 12.0f, 1.2f, col_alpha(sw.accent, 110));
        ov_draw_text(c, OV_FONT_BOLD, 15.0f, sx + 18, sy + 13, sw.highlight, "OUNCEVAULT MINI-ARCADE");
        ov_draw_text(c, OV_FONT_REGULAR, 13.5f, sx + 248, sy + 14, col_alpha(sw.text, 175),
                     "Free Play  •  Runs at 100% speed during USB-C streaming & local installs");
        char rbuf[96];
        snprintf(rbuf, sizeof(rbuf), "Theme: %s  •  BGM: %s [R3]",
                 ov_theme_name(ov_theme_get()), ov_audio_muted() ? "OFF" : "ON");
        ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, sx + sw_w - 18, sy + 14, col_alpha(sw.text, 170), rbuf);
    }

    // ---- 2. Game Switcher Bar (y=66, h=44) ----
    ov_fill_rrect(c, 24, 66, 1232, 46, 12.0f, sw.card);
    ov_stroke_rrect(c, 24, 66, 1232, 46, 12.0f, 1.0f, col_alpha(sw.accent, 100));

    // [L] badge
    ov_fill_rrect(c, 34, 76, 28, 26, 7.0f, col_alpha(sw.accent, 70));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, 48, 81, sw.text, "L");

    ArcRect pills[OV_ARCADE_GAME_COUNT], back_btn;
    arcade_header_rects(pills, &back_btn);
    for (int i = 0; i < OV_ARCADE_GAME_COUNT; i++) {
        bool act = ((int)st->game == i);
        ov_fill_rrect(c, pills[i].x, pills[i].y, pills[i].w, pills[i].h, 10.0f,
                      act ? sw.accent : col_mix(sw.bg, sw.card, 0.5f));
        ov_stroke_rrect(c, pills[i].x, pills[i].y, pills[i].w, pills[i].h, 10.0f,
                        act ? 1.8f : 1.0f, act ? sw.highlight : col_alpha(sw.text, 45));
        ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, pills[i].x + pills[i].w / 2, pills[i].y + 8,
                            act ? ov_rgb(0xFF, 0xFF, 0xFF) : col_alpha(sw.text, 195), k_game_names[i]);
    }

    // [R] badge
    int rx_badge = pills[OV_ARCADE_GAME_COUNT - 1].x + pills[OV_ARCADE_GAME_COUNT - 1].w + 8;
    ov_fill_rrect(c, rx_badge, 76, 28, 26, 7.0f, col_alpha(sw.accent, 70));
    ov_draw_text_center(c, OV_FONT_BOLD, 13.0f, rx_badge + 14, 81, sw.text, "R");

    // Score + Best + Lives HUD
    char hud[128];
    if (st->game == OV_ARCADE_SHOOTER) {
        snprintf(hud, sizeof(hud), "SCORE %d   •   BEST %d   •   LIVES %d", st->score, st->best_score[st->game], st->shooter.lives);
    } else if (st->game == OV_ARCADE_BREAKOUT) {
        snprintf(hud, sizeof(hud), "SCORE %d   •   BEST %d   •   LIVES %d", st->score, st->best_score[st->game], st->breakout.lives);
    } else {
        snprintf(hud, sizeof(hud), "SCORE %d   •   BEST %d", st->score, st->best_score[st->game]);
    }
    ov_draw_text_right(c, OV_FONT_BOLD, 15.0f, back_btn.x - 16, 80, sw.highlight, hud);

    // [B] Back button
    ov_fill_rrect(c, back_btn.x, back_btn.y, back_btn.w, back_btn.h, 10.0f, col_alpha(ov_rgb(0xE8, 0x5A, 0x6B), 55));
    ov_stroke_rrect(c, back_btn.x, back_btn.y, back_btn.w, back_btn.h, 10.0f, 1.3f, ov_rgb(0xFF, 0x7A, 0x8A));
    ov_draw_text_center(c, OV_FONT_BOLD, 14.0f, back_btn.x + back_btn.w / 2, back_btn.y + 8, sw.text, "[B] Back");

    // ---- 3. Playfield Frame (24, 118, 1232, 550) ----
    uint32_t play_bg = col_mix(sw.bg, ov_rgb(0x05, 0x07, 0x0A), 0.42f);
    ov_fill_rrect(c, OV_ARC_PLAY_X, OV_ARC_PLAY_Y, OV_ARC_PLAY_W, OV_ARC_PLAY_H, 14.0f, play_bg);
    ov_stroke_rrect(c, OV_ARC_PLAY_X, OV_ARC_PLAY_Y, OV_ARC_PLAY_W, OV_ARC_PLAY_H, 14.0f, 1.6f, col_alpha(sw.accent, 140));

    switch (st->game) {
    case OV_ARCADE_SHOOTER:  render_shooter(c, st, &sw); break;
    case OV_ARCADE_BREAKOUT: render_breakout(c, st, &sw); break;
    case OV_ARCADE_RUNNER:   render_runner(c, st, &sw); break;
    case OV_ARCADE_SNAKE:    render_snake(c, st, &sw); break;
    case OV_ARCADE_FRUIT:    render_fruit(c, st, &sw); break;
    default: break;
    }

    // Shared Particles
    for (int i = 0; i < OV_ARC_MAX_PARTICLES; i++) {
        const OvArcParticle *p = &st->particles[i];
        if (!p->active) continue;
        float al = clampf(p->life / p->max_life, 0.0f, 1.0f);
        float px = OV_ARC_PLAY_X + p->x, py = OV_ARC_PLAY_Y + p->y;
        if (px < OV_ARC_PLAY_X + 2 || px > OV_ARC_PLAY_X + OV_ARC_PLAY_W - 2 ||
            py < OV_ARC_PLAY_Y + 2 || py > OV_ARC_PLAY_Y + OV_ARC_PLAY_H - 2) continue;
        ov_fill_circle(c, px, py, p->size * al + 0.8f, col_alpha(p->color, (uint8_t)(al * 240.0f)));
    }

    // Game Over Overlay Card
    if (st->game_over) {
        int gw = 460, gh = 200;
        int gx = OV_ARC_PLAY_X + (OV_ARC_PLAY_W - gw) / 2;
        int gy = OV_ARC_PLAY_Y + (OV_ARC_PLAY_H - gh) / 2;
        ov_fill_rrect(c, gx, gy, gw, gh, 16.0f, col_alpha(sw.card, 242));
        ov_stroke_rrect(c, gx, gy, gw, gh, 16.0f, 2.0f, sw.highlight);
        ov_draw_text_center(c, OV_FONT_BOLD, 28.0f, gx + gw / 2, gy + 22, sw.highlight, "GAME OVER");
        ov_draw_text_center(c, OV_FONT_REGULAR, 15.0f, gx + gw / 2, gy + 60, col_alpha(sw.text, 200), st->over_reason);
        char sbuf[96];
        snprintf(sbuf, sizeof(sbuf), "Score: %d   •   Best: %d%s",
                 st->score, st->best_score[st->game], st->new_record ? "  (NEW RECORD!)" : "");
        ov_draw_text_center(c, OV_FONT_BOLD, 16.5f, gx + gw / 2, gy + 98,
                            st->new_record ? ov_rgb(0x7A, 0xFF, 0xA8) : sw.text, sbuf);
        ov_fill_rrect(c, gx + 100, gy + 140, gw - 200, 38, 10.0f, sw.accent);
        ov_draw_text_center(c, OV_FONT_BOLD, 15.0f, gx + gw / 2, gy + 150, ov_rgb(0xFF, 0xFF, 0xFF),
                            "[A] or Tap to Play Again");
    }

    // ---- 4. Bottom Controls Hint Bar (y=676, h=32) ----
    const char *hint = "";
    switch (st->game) {
    case OV_ARCADE_SHOOTER:  hint = "Move: Stick / D-Pad / Touch Drag   •   Auto-Fire + [A]/[ZR] 3-Way Burst"; break;
    case OV_ARCADE_BREAKOUT: hint = "Paddle: Stick / D-Pad / Touch Drag   •   Launch Ball: [A] / Tap"; break;
    case OV_ARCADE_RUNNER:   hint = "Jump / Double-Jump: [A] / Up / Tap Upper   •   Duck / Fast-Fall: Down / [ZR] / Hold Lower"; break;
    case OV_ARCADE_SNAKE:    hint = "Steer: D-Pad / Stick / Touch Swipe or Tap"; break;
    case OV_ARCADE_FRUIT:    hint = "Slice: Touch Swipe (Docked: Stick + Hold [A]/[ZR])   •   Avoid Bombs, Combos give bonus!"; break;
    default: break;
    }
    ov_draw_text(c, OV_FONT_REGULAR, 13.5f, 34, 682, col_alpha(sw.text, 195), hint);
    ov_draw_text_right(c, OV_FONT_REGULAR, 13.0f, 1246, 682, col_alpha(sw.text, 150),
                       "[L]/[R] Switch Game   •   [-] Cycle Theme   •   [B] Return to OunceVault");

    ov_theme_set_remap(true);
}
