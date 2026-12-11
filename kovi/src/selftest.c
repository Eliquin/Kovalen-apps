/*
 * selftest.c - kovi --selftest: the rules, the levels, the picture and
 * the sound, without a window. Kovalen's app test runner runs it after
 * installing the app.
 *
 * The levels are checked by a robot that plays each one through: once
 * with no enemies and no cheats (every gap and wall can be passed with
 * ordinary jumps), once with the enemies and God mode.
 */
#include "kovi.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("kovi selftest: FAILED: %s (%s, line %d)\n", what,            \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static struct game g;

/* A flat test field: ground on rows 10-11, Kovi standing at column 5. */
static void flat_world(enum form form)
{
    game_init(&g);
    game_new(&g);
    g.state = S_PLAY;
    memset(g.tile, 0, sizeof g.tile);
    memset(g.thing, 0, sizeof g.thing);
    g.cols = 80;
    g.goal_col = 79;
    for (int c = 0; c < g.cols; c++)
        g.tile[10][c] = g.tile[11][c] = T_GROUND;
    memset(&g.kovi, 0, sizeof g.kovi);
    g.kovi.form = form;
    g.kovi.facing = 1;
    g.kovi.x = 5 * TILE + 3;
    g.kovi.y = 10 * TILE - kovi_height(&g.kovi);
    g.camera = 0;
    g.cheats = 0;
}

/* Hold the keys for `seconds` (game_step clears the presses). */
static void run(struct input *in, float seconds)
{
    int steps = (int)(seconds / STEP_S + 0.5f);
    for (int i = 0; i < steps; i++)
        game_step(&g, in);
}

static bool is_enemy_kind(enum kind k)
{
    return k == E_GLOOP || k == E_SPIKESHELL || k == E_BUZZWING;
}

static void press(struct input *in, bool jump, bool fire)
{
    in->jump_pressed = jump;
    in->fire_pressed = fire;
    game_step(&g, in);
}

static struct thing *add(enum kind kind, float x, float y)
{
    for (int i = 0; i < MAX_THINGS; i++)
        if (g.thing[i].kind == E_NONE) {
            struct thing *t = &g.thing[i];
            memset(t, 0, sizeof *t);
            t->kind = kind;
            t->x = x;
            t->y = y;
            t->awake = true;
            t->w = 12;
            t->h = kind == E_SPIKESHELL || kind == E_BUZZWING ? 8 : kind == E_GLOOP ? 10 : 12;
            t->vx = is_enemy_kind(kind) ? -1 : 0;
            t->base_y = y;
            return t;
        }
    return NULL;
}

static int count(enum kind kind)
{
    int n = 0;
    for (int i = 0; i < MAX_THINGS; i++)
        n += g.thing[i].kind == kind && !g.thing[i].dead;
    return n;
}

/* ----------------------------------------------------------- the robot -- */

static bool solid_at(int col, int row)
{
    return tile_solid(game_tile(&g, col, row));
}

/* Nothing to land on in this column, below `feet`. */
static bool column_is_pit(int col, int feet)
{
    for (int r = feet + 1; r < LEVEL_ROWS; r++) {
        enum tile t = game_tile(&g, col, r);
        if (tile_solid(t) || t == T_PLATFORM)
            return false;
    }
    return true;
}

/* Plays the current level to its goal: runs right, jumps at walls, gaps
 * and spikes, holds the jump while rising. True when it clears it. */
static bool robot_plays(int max_seconds, char *why, size_t why_size)
{
    struct input in = { 0 };
    float best_x = 0, stuck = 0, back = 0;
    int steps = (int)((float)max_seconds / STEP_S);
    for (int i = 0; i < steps; i++) {
        if (g.state == S_INTRO) {
            game_step(&g, &in);
            continue;
        }
        if (g.state == S_CLEAR)
            return true;
        if (g.state != S_PLAY) {
            snprintf(why, why_size, "died near column %d", (int)(g.kovi.x / TILE));
            return false;
        }
        struct kovi *k = &g.kovi;
        float h = kovi_height(k);
        int feet = (int)floorf((k->y + h - 1) / TILE);
        int head = (int)floorf(k->y / TILE);
        int front = (int)floorf((k->x + KOVI_W + 4) / TILE);
        int under = (int)floorf((k->x + KOVI_W - 2) / TILE);
        bool wall = false;
        for (int r = head; r <= feet; r++)
            wall |= solid_at(front, r);
        /* A pit: nothing at all below the front foot. A ledge with ground
         * further down is just walked off. Spikes are jumped over. Like a
         * player, it walks to short gaps and runs at wide ones: a running
         * jump would sail past a short island. */
        bool pit = column_is_pit(under, feet);
        bool gap = pit || game_tile(&g, under, feet + 1) == T_SPIKES ||
                   game_tile(&g, front, feet + 1) == T_SPIKES;
        int pit_start = -1, pit_width = 0;
        for (int c = under; c <= under + 4 && pit_start < 0; c++)
            if (column_is_pit(c, feet))
                pit_start = c;
        for (int c = pit_start; pit_start >= 0 && c < pit_start + 10 && column_is_pit(c, feet);
             c++)
            pit_width++;
        bool spring_ahead = game_tile(&g, front, feet) == T_SPRING &&
                            !solid_at(front, feet - 1);
        bool want_jump = k->on_ground && (wall || gap);
        if (back > 0) {
            back -= STEP_S;
            in.right = false;
            in.left = true;
            want_jump = false;
        } else {
            in.left = false;
            in.right = true;
        }
        in.run = pit_width == 0 || pit_width >= 4;
        if (want_jump && spring_ahead) {
            in.jump_pressed = true;     /* a hop onto it */
            in.jump = false;
        } else if (want_jump) {
            in.jump_pressed = true;
            in.jump = true;
        } else if (k->vy >= 0 && !k->on_ground) {
            in.jump = false;
        } else if (k->on_ground) {
            in.jump = false;
        }
        game_step(&g, &in);
        if (k->x > best_x + 8) {
            best_x = k->x;
            stuck = 0;
        } else if ((stuck += STEP_S) > 2.0f) {
            back = 0.35f;               /* back off for a run-up */
            stuck = 0;
        }
    }
    snprintf(why, why_size, "stuck near column %d", (int)(g.kovi.x / TILE));
    return false;
}

/* -------------------------------------------------------------- checks -- */

static void check_levels(void)
{
    bool ok = true;
    char what[160];
    for (int l = 0; l < LEVEL_COUNT; l++) {
        const struct level_def *def = &kovi_levels[l];
        size_t w = strlen(def->rows[0]);
        int starts = 0, goals = 0;
        for (int r = 0; r < LEVEL_ROWS; r++) {
            if (strlen(def->rows[r]) != w)
                ok = false;
            for (size_t c = 0; c < w; c++) {
                char ch = def->rows[r][c];
                if (!strchr(".#BX?PFSL-^joCZ@gkb", ch))
                    ok = false;
                starts += ch == '@';
                goals += ch == 'Z' && (r == 0 || def->rows[r - 1][c] != 'Z');
            }
        }
        if (w < VIEW_W / TILE || w > LEVEL_MAX_COLS || starts != 1 || goals != 1)
            ok = false;
    }
    CHECK(ok, "the levels: equal rows, known tiles, one start and one goal each");

    ok = true;
    for (int l = 0; l < LEVEL_COUNT; l++) {
        game_init(&g);
        game_new(&g);
        game_load_level(&g, l);
        int c = g.start_col, r = g.start_row;
        if (!tile_solid(game_tile(&g, c, r + 1)) || g.goal_col <= c + 20)
            ok = false;
    }
    CHECK(ok, "every level starts on solid ground, well before its goal");

    for (int l = 0; l < LEVEL_COUNT; l++) {
        char why[64] = "";
        game_init(&g);
        g.no_enemies = true;
        game_new(&g);
        game_load_level(&g, l);
        g.cheats = 0;
        bool done = robot_plays(LEVEL_TIME - 10, why, sizeof why);
        snprintf(what, sizeof what, "%s: the robot clears it with plain jumps (%s)",
                 kovi_levels[l].name, done ? "no enemies" : why);
        CHECK(done, what);
    }
    for (int l = 0; l < LEVEL_COUNT; l++) {
        char why[64] = "";
        game_init(&g);
        g.no_enemies = false;
        game_new(&g);
        game_load_level(&g, l);
        g.cheats = 1u << CHEAT_GOD;
        bool done = robot_plays(LEVEL_TIME - 10, why, sizeof why);
        snprintf(what, sizeof what, "%s: with its enemies, in God mode, too%s%s",
                 kovi_levels[l].name, done ? "" : ": ", done ? "" : why);
        CHECK(done, what);
    }
    g.no_enemies = false;
    g.cheats = 0;
}

static void check_moving(void)
{
    struct input in = { 0 };
    flat_world(SMALL);
    float y0 = g.kovi.y;
    run(&in, 1.0f);
    CHECK(g.kovi.on_ground && fabsf(g.kovi.y - y0) < 0.01f, "Kovi stands still on the ground");

    in.right = true;
    run(&in, 1.5f);
    float walk = g.kovi.vx;
    in.run = true;
    run(&in, 1.5f);
    float runv = g.kovi.vx;
    CHECK(walk > 80 && walk < 90 && runv > 140 && runv < 150, "walking and running speeds");
    in = (struct input){ 0 };
    run(&in, 1.0f);
    CHECK(g.kovi.vx == 0, "he slows to a stop when the keys are let go");

    /* Jump height, held and tapped. */
    flat_world(SMALL);
    in = (struct input){ 0 };
    float ground_y = g.kovi.y, top = ground_y;
    in.jump = true;
    press(&in, true, false);
    for (int i = 0; i < 240; i++) {
        game_step(&g, &in);
        top = g.kovi.y < top ? g.kovi.y : top;
    }
    float held = ground_y - top;
    flat_world(SMALL);
    in = (struct input){ 0 };
    top = g.kovi.y;
    in.jump = true;
    press(&in, true, false);
    in.jump = false;
    for (int i = 0; i < 240; i++) {
        game_step(&g, &in);
        top = g.kovi.y < top ? g.kovi.y : top;
    }
    float tapped = ground_y - top;
    CHECK(held > 4 * TILE && held < 5 * TILE, "a held jump clears four tiles, not five");
    CHECK(tapped < held * 0.6f && tapped > TILE, "a tapped jump is a short hop");
    CHECK(g.kovi.on_ground && fabsf(g.kovi.y - ground_y) < 0.01f, "and he lands where he was");

    /* Running jumps go further. */
    float dist[2];
    for (int r = 0; r < 2; r++) {
        flat_world(SMALL);
        in = (struct input){ .right = true, .run = r == 1 };
        run(&in, 1.5f);
        float x0 = g.kovi.x;
        in.jump = true;
        press(&in, true, false);
        for (int i = 0; i < 400 && !(g.kovi.on_ground && i > 5); i++)
            game_step(&g, &in);
        dist[r] = g.kovi.x - x0;
    }
    CHECK(dist[1] > dist[0] * 1.4f && dist[0] > 4 * TILE,
          "a running jump goes much further than a walking one");

    /* Walls stop him. */
    flat_world(SMALL);
    g.tile[9][8] = g.tile[8][8] = T_STONE;
    in = (struct input){ .right = true };
    run(&in, 2.0f);
    CHECK(g.kovi.x + KOVI_W <= 8 * TILE + 0.01f && g.kovi.x + KOVI_W > 8 * TILE - 1,
          "a wall stops him flush against it");

    /* Platforms hold him from above only. */
    flat_world(SMALL);
    g.tile[7][5] = g.tile[7][6] = T_PLATFORM;
    in = (struct input){ .jump = true };
    press(&in, true, false);
    run(&in, 1.2f);
    CHECK(g.kovi.on_ground && fabsf(g.kovi.y + kovi_height(&g.kovi) - 7 * TILE) < 0.01f,
          "he jumps up through a platform and lands on it");

    /* Springs. */
    flat_world(SMALL);
    g.tile[9][6] = T_SPRING;
    g.kovi.x = 6 * TILE + 3;
    g.kovi.y = 9 * TILE - kovi_height(&g.kovi) - 20;
    in = (struct input){ .jump = true };
    float lowest = 999;
    for (int i = 0; i < 240; i++) {
        game_step(&g, &in);
        lowest = g.kovi.y < lowest ? g.kovi.y : lowest;
    }
    CHECK(9 * TILE - lowest > 7 * TILE, "a spring throws him over seven tiles up");
}

static void check_blocks(void)
{
    struct input in = { .jump = true };
    /* Small: a brick only bumps. */
    flat_world(SMALL);
    g.tile[6][5] = T_BRICK;
    press(&in, true, false);
    run(&in, 1.0f);
    CHECK(g.tile[6][5] == T_BRICK, "small Kovi bumps a brick");
    flat_world(BIG);
    g.tile[5][5] = T_BRICK;
    long score = g.score;
    press(&in, true, false);
    run(&in, 0.3f);
    CHECK(g.tile[5][5] == T_EMPTY && g.score == score + 50 && count(E_DEBRIS) > 0,
          "big Kovi breaks it for 50");

    flat_world(SMALL);
    g.tile[6][5] = T_GEM_BLOCK;
    press(&in, true, false);
    run(&in, 1.0f);
    CHECK(g.tile[6][5] == T_USED && g.gems == 1, "a gem block gives a gem, then is used up");

    flat_world(SMALL);
    g.tile[6][5] = T_POWER_BLOCK;
    press(&in, true, false);
    run(&in, 0.2f);
    CHECK(count(E_BERRY) == 1, "a power block gives small Kovi a Sun Berry");
    flat_world(BIG);
    g.tile[5][5] = T_POWER_BLOCK;
    press(&in, true, false);
    run(&in, 0.2f);
    CHECK(count(E_EMBER) == 1, "and big Kovi an Ember Fruit");

    flat_world(SMALL);
    g.tile[6][5] = T_GEM_BLOCK;
    struct thing *e = add(E_GLOOP, 5 * TILE + 2, 6 * TILE - 10);
    press(&in, true, false);
    run(&in, 0.3f);
    CHECK(e->dead, "bumping a block knocks out the enemy on it");
}

static void check_enemies(void)
{
    struct input in = { 0 };
    /* Stomp a Gloop. */
    flat_world(SMALL);
    struct thing *e = add(E_GLOOP, 5 * TILE + 2, 10 * TILE - 10);
    g.kovi.y = 6 * TILE;
    run(&in, 0.6f);
    CHECK(e->kind == E_FLAT && g.state == S_PLAY && g.score >= 200,
          "landing on a Gloop squashes it for 200");
    CHECK(g.kovi.vy < 0 || g.kovi.y < 10 * TILE - KOVI_H_SMALL - 4, "and Kovi bounces off it");

    /* Walking into one: big shrinks, small dies. */
    flat_world(BIG);
    add(E_GLOOP, 7 * TILE, 10 * TILE - 10);
    in = (struct input){ .right = true };
    run(&in, 1.0f);
    CHECK(g.kovi.form == SMALL && g.kovi.hurt > 0 && g.state == S_PLAY,
          "a Gloop from the side makes big Kovi small, and he blinks");
    in = (struct input){ 0 };
    run(&in, 2.5f);
    flat_world(SMALL);
    add(E_GLOOP, 7 * TILE, 10 * TILE - 10);
    in = (struct input){ .right = true };
    run(&in, 1.0f);
    CHECK(g.state == S_DYING, "and small Kovi loses a life");
    int lives = g.lives;
    in = (struct input){ 0 };
    run(&in, 3.0f);
    CHECK(g.lives == lives - 1 && (g.state == S_INTRO || g.state == S_PLAY),
          "then the level starts again");

    /* Spikeshells hurt from above. */
    flat_world(BIG);
    e = add(E_SPIKESHELL, 5 * TILE + 2, 10 * TILE - 8);
    g.kovi.y = 6 * TILE;
    in = (struct input){ 0 };
    run(&in, 0.6f);
    CHECK(!e->dead && g.kovi.form == SMALL, "landing on a Spikeshell hurts");

    /* Embers burn them. */
    flat_world(BIG);
    g.kovi.embers = true;
    e = add(E_SPIKESHELL, 11 * TILE, 10 * TILE - 8);
    press(&in, false, true);
    press(&in, false, true);
    press(&in, false, true);
    CHECK(count(E_EMBERSHOT) == 2, "embers fly, two at a time");
    run(&in, 1.0f);
    CHECK(e->dead, "an ember knocks out a Spikeshell");

    /* Buzzwings fly in waves. */
    flat_world(SMALL);
    e = add(E_BUZZWING, 20 * TILE, 5 * TILE);
    e->vx = -35;
    float ys[2];
    run(&in, 0.3f);
    ys[0] = e->y;
    run(&in, 0.9f);
    ys[1] = e->y;
    CHECK(fabsf(ys[0] - ys[1]) > 3 && e->x < 20 * TILE, "a Buzzwing flies left in waves");

    /* Gloops turn at walls; Spikeshells at edges too. */
    flat_world(SMALL);
    g.tile[9][20] = T_STONE;
    e = add(E_GLOOP, 22 * TILE, 10 * TILE - 10);
    e->vx = -30;
    run(&in, 2.0f);
    CHECK(e->vx > 0, "a Gloop turns round at a wall");
    flat_world(SMALL);
    for (int c = 25; c < 30; c++)
        g.tile[10][c] = g.tile[11][c] = T_EMPTY;
    e = add(E_SPIKESHELL, 31 * TILE, 10 * TILE - 8);
    e->vx = -24;
    run(&in, 3.0f);
    CHECK(e->kind == E_SPIKESHELL && e->y < 10 * TILE && e->vx > 0,
          "a Spikeshell turns round at an edge");
}

static void check_powers(void)
{
    struct input in = { 0 };
    flat_world(SMALL);
    add(E_BERRY, 5 * TILE, 10 * TILE - 12);
    run(&in, 0.1f);
    CHECK(g.kovi.form == BIG && g.score >= 1000, "a Sun Berry makes Kovi big");
    CHECK(fabsf(g.kovi.y + kovi_height(&g.kovi) - 10 * TILE) < 1, "standing on the same spot");

    flat_world(BIG);
    add(E_FEATHER, 5 * TILE, 10 * TILE - 12);
    run(&in, 0.1f);
    CHECK(g.kovi.feather, "a Sky Feather gives the second jump");
    in.jump = true;
    press(&in, true, false);
    run(&in, 0.3f);
    float vy_before = g.kovi.vy;
    press(&in, true, false);
    CHECK(g.kovi.vy < vy_before - 100 && g.kovi.double_used, "a second jump in the air");
    float vy2 = g.kovi.vy;
    run(&in, 0.1f);
    press(&in, true, false);
    CHECK(g.kovi.vy > vy2, "only one");

    flat_world(SMALL);
    g.kovi.shard = 10;
    struct thing *e = add(E_SPIKESHELL, 7 * TILE, 10 * TILE - 8);
    in = (struct input){ .right = true };
    run(&in, 1.0f);
    CHECK(e->dead && g.state == S_PLAY, "with a Prism Shard, enemies just fall away");

    flat_world(SMALL);
    g.gems = 99;
    int lives = g.lives;
    g.tile[9][6] = T_GEM;
    in = (struct input){ .right = true };
    run(&in, 0.5f);
    CHECK(g.gems == 0 && g.lives == lives + 1, "100 gems are an extra life");

    flat_world(BIG);
    g.kovi.embers = true;
    add(E_GLOOP, 7 * TILE, 10 * TILE - 10);
    in = (struct input){ .right = true };
    run(&in, 1.0f);
    CHECK(g.kovi.form == BIG && !g.kovi.embers, "a hit takes the powers first, not the size");
}

static void check_dangers(void)
{
    struct input in = { .right = true };
    flat_world(SMALL);
    for (int c = 8; c < 12; c++)
        g.tile[10][c] = g.tile[11][c] = T_EMPTY;
    run(&in, 2.0f);
    CHECK(g.state == S_DYING, "falling into a pit costs a life");

    flat_world(SMALL);
    g.tile[10][8] = T_SPIKES;
    run(&in, 1.5f);
    CHECK(g.state == S_DYING, "spikes too");

    flat_world(SMALL);
    g.time_left = 0.5f;
    in = (struct input){ 0 };
    run(&in, 1.0f);
    CHECK(g.state == S_DYING, "and running out of time");

    flat_world(SMALL);
    g.tile[9][9] = T_CHECKPOINT;
    in = (struct input){ .right = true };
    run(&in, 2.0f);
    CHECK(g.checkpoint_col == 9, "passing a checkpoint marks it");
}

static void check_cheats(void)
{
    struct input in = { .right = true };
    flat_world(SMALL);
    game_cheat(&g, CHEAT_GOD);
    CHECK(CHEAT_ON(&g, CHEAT_GOD) && strcmp(g.toast, "GOD ON") == 0 && g.toast_t > 0,
          "Ctrl+1: God mode on, with a note");
    for (int c = 8; c < 12; c++)
        g.tile[10][c] = g.tile[11][c] = T_EMPTY;
    g.tile[10][14] = T_SPIKES;
    add(E_GLOOP, 18 * TILE, 10 * TILE - 10);
    add(E_SPIKESHELL, 22 * TILE, 10 * TILE - 8);
    run(&in, 6.0f);
    CHECK(g.state == S_PLAY && g.kovi.x > 24 * TILE,
          "in God mode, pits, spikes and enemies don't stop him");
    g.time_left = 0.2f;
    run(&in, 1.0f);
    CHECK(g.state == S_PLAY, "nor does the clock");
    game_cheat(&g, CHEAT_GOD);
    CHECK(!CHEAT_ON(&g, CHEAT_GOD) && strcmp(g.toast, "GOD OFF") == 0, "Ctrl+1 again: off");

    flat_world(SMALL);
    struct input j = { .jump = true };
    game_cheat(&g, CHEAT_MOON);
    float ground_y = g.kovi.y, top = ground_y;
    press(&j, true, false);
    for (int i = 0; i < 300; i++) {
        game_step(&g, &j);
        top = g.kovi.y < top ? g.kovi.y : top;
    }
    CHECK(ground_y - top > 8 * TILE, "Ctrl+2: moon jumps go over eight tiles up");

    flat_world(SMALL);
    game_cheat(&g, CHEAT_POWER);
    CHECK(g.kovi.form == BIG && g.kovi.embers && g.kovi.feather, "Ctrl+3: full power");
    int lives = g.lives;
    game_cheat(&g, CHEAT_LIVES);
    CHECK(g.lives == lives + 10, "Ctrl+4: ten more lives");
    game_cheat(&g, CHEAT_TIME);
    float t = g.time_left;
    in = (struct input){ 0 };
    run(&in, 1.0f);
    CHECK(g.time_left == t && strcmp(g.toast, "TIME STOP") == 0, "Ctrl+6: the timer stops");

    flat_world(SMALL);
    g.tile[9][8] = g.tile[8][8] = g.tile[7][8] = T_STONE;
    game_cheat(&g, CHEAT_FLY);
    in = (struct input){ .right = true, .up = true };
    run(&in, 0.5f);
    in = (struct input){ .right = true };
    run(&in, 1.0f);
    CHECK(g.kovi.x > 9 * TILE, "Ctrl+7: flying goes through walls");
    game_cheat(&g, CHEAT_FLY);
    run(&in, 2.0f);
    CHECK(g.state == S_PLAY && g.kovi.on_ground, "and he lands when it is switched off");

    game_init(&g);
    game_new(&g);
    g.state = S_PLAY;
    game_cheat(&g, CHEAT_SKIP);
    CHECK(g.level == 1 && strcmp(g.toast, "NEXT LEVEL") == 0, "Ctrl+5: the next level");

    /* The note: small, in the bottom right corner. The first picture had
     * a 140x14 banner at the top; this is to be about a seventh of it. */
    int x, y, w, h;
    bool small = true;
    const char *notes[] = { "GOD ON", "GOD OFF", "MOON ON", "FULL POWER", "LIVES +10",
                            "NEXT LEVEL", "TIME STOP", "FLY ON" };
    int area = 0;
    for (size_t i = 0; i < sizeof notes / sizeof notes[0]; i++) {
        art_toast_box(notes[i], &x, &y, &w, &h);
        if (x + w > VIEW_W || y + h > VIEW_H || x < VIEW_W / 2 || y < VIEW_H - 20)
            small = false;
        area += w * h;
    }
    area /= (int)(sizeof notes / sizeof notes[0]);
    CHECK(small && area < 140 * 14 / 7 + 80, "the cheat note sits small in the bottom right");
}

static void check_goal(void)
{
    struct input in = { .right = true };
    game_init(&g);
    game_new(&g);
    g.state = S_PLAY;
    g.cheats = 1u << CHEAT_FLY;
    g.kovi.x = g.goal_col * TILE - 40;
    g.kovi.y = 3 * TILE;
    long score = g.score;
    run(&in, 1.0f);
    CHECK(g.state == S_CLEAR && g.score > score, "reaching the goal pole clears the level");
    g.cheats = 0;
    run(&in, 4.5f);
    CHECK(g.level == 1 && g.state == S_INTRO && g.score > score + 2000,
          "the time left becomes points, then the next level");

    game_init(&g);
    game_new(&g);
    g.state = S_PLAY;
    for (int i = 0; i < LEVEL_COUNT; i++)
        game_cheat(&g, CHEAT_SKIP);
    CHECK(g.state == S_WON, "after the last level, the game is won");
    struct input start = { .start_pressed = true };
    run(&start, 2.0f);
    start.start_pressed = true;
    game_step(&g, &start);
    CHECK(g.state == S_TITLE, "and Enter goes back to the title");
}

static uint32_t frame[VIEW_W * VIEW_H];

static bool varied(void)
{
    int colours = 0;
    uint32_t seen[8] = { 0 };
    for (int i = 0; i < VIEW_W * VIEW_H && colours < 8; i += 37) {
        bool known = false;
        for (int c = 0; c < colours; c++)
            known |= seen[c] == frame[i];
        if (!known)
            seen[colours++] = frame[i];
    }
    return colours >= 6;
}

static void check_picture(void)
{
    game_init(&g);
    art_draw(&g, frame, 0.5);
    CHECK(varied(), "the title screen is drawn");
    bool all = true;
    for (int l = 0; l < LEVEL_COUNT; l++) {
        game_load_level(&g, l);
        g.state = S_PLAY;
        for (float cam = 0; cam < g.cols * TILE - VIEW_W; cam += 97) {
            g.camera = cam;
            art_draw(&g, frame, cam / 50);
            all &= varied();
        }
    }
    CHECK(all, "every level draws all the way along");

    game_init(&g);
    game_new(&g);
    g.state = S_PLAY;
    art_draw(&g, frame, 0);
    /* The HUD: white letters in the top bar. */
    int white = 0;
    for (int y = 3; y < 10; y++)
        for (int x = 4; x < 70; x++)
            white += frame[y * VIEW_W + x] == 0xFFFFFFFFu;
    CHECK(white > 40, "the HUD shows the score");
    /* Kovi is where he is. */
    int kx = (int)g.kovi.x - (int)g.camera, ky = (int)(g.kovi.y + kovi_height(&g.kovi)) - VIEW_Y;
    bool found = false;
    for (int y = ky - 14; y < ky; y++)
        for (int x = kx - 1; x < kx + 11; x++)
            found |= frame[y * VIEW_W + x] == 0xFFF07828u;     /* his hood */
    CHECK(found, "Kovi is drawn where he stands");
    game_cheat(&g, CHEAT_GOD);
    art_draw(&g, frame, 0);
    int x, y, w, h;
    art_toast_box(g.toast, &x, &y, &w, &h);
    CHECK(frame[y * VIEW_W + x + 3] == 0xFFFFD23Cu && frame[(y + h - 1) * VIEW_W + x + w - 1] ==
                                                         0xFFFFD23Cu,
          "the cheat note is drawn in its corner");

    /* Scaling. */
    static uint32_t big[960 * 540];
    for (int i = 0; i < VIEW_W * VIEW_H; i++)
        frame[i] = 0xFF000000u | (uint32_t)i;
    art_scale(frame, big, 960, 540, 960);
    CHECK(art_scale_factor(960, 540) == 3 && big[0] == frame[0] && big[2 * 960 + 2] == frame[0] &&
              big[3 * 960 + 3] == frame[VIEW_W + 1] && big[539 * 960 + 959] == frame[VIEW_W * VIEW_H - 1],
          "the picture is scaled 3x into 960x540, sharp");
    static uint32_t odd[1000 * 600];
    art_scale(frame, odd, 1000, 600, 1000);
    CHECK(odd[0] == 0xFF000000u && odd[30 * 1000 + 20] == frame[0],
          "and centred with black around in other sizes");
}

static void check_sound(void)
{
    static int16_t buf[SOUND_RATE];
    sound_init();
    sound_mix(buf, 2000);
    bool quiet = true;
    for (int i = 0; i < 2000; i++)
        quiet &= buf[i] == 0;
    CHECK(quiet, "silence when nothing plays");
    bool all = true;
    for (int s = 0; s < SFX_COUNT; s++) {
        sound_init();
        sound_play((enum sfx)s);
        sound_mix(buf, 4000);
        int loud = 0;
        for (int i = 0; i < 4000; i++)
            loud += abs(buf[i]) > 1000;
        all &= loud > 200;
    }
    CHECK(all, "every sound effect makes a sound");
    sound_init();
    sound_music(THEME_MEADOW, true);
    for (int s = 0; s < SFX_COUNT; s++)
        sound_play((enum sfx)s);
    sound_mix(buf, SOUND_RATE);
    int changes = 0, clipped = 0;
    for (int i = 1; i < SOUND_RATE; i++) {
        changes += buf[i] != buf[i - 1];
        clipped += abs(buf[i]) >= 26000;
    }
    CHECK(changes > 1000 && clipped < SOUND_RATE / 4, "music and all effects at once mix sanely");
    sound_music(-1, false);
    sound_init();
}

int kovi_selftest(void)
{
    check_moving();
    check_blocks();
    check_enemies();
    check_powers();
    check_dangers();
    check_cheats();
    check_goal();
    check_levels();
    check_picture();
    check_sound();
    if (failures) {
        printf("kovi selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("kovi selftest: all checks passed\n");
    return 0;
}
