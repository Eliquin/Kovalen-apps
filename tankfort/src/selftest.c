/*
 * selftest.c - tankfort --selftest: the rules, the stages, the picture and
 * the sound, without a window. Kovalen's app test runner runs it after
 * installing the app.
 *
 * Every stage is checked for a way from each enemy gate down to the
 * beacon (through brick, which shells clear, but not steel or water), and
 * a long game is played by random keys with the invariants checked at
 * every step.
 */
#include "tankfort.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SPAWN_TWINKLE_S 1.0f              /* as in game.c */

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("tankfort selftest: FAILED: %s (%s, line %d)\n", what,        \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static struct game g;

/* Hold the keys for `seconds` (game_step clears the presses). */
static void run(struct input *in, float seconds)
{
    int steps = (int)(seconds / STEP_S + 0.5f);
    for (int i = 0; i < steps; i++)
        game_step(&g, in);
}

static struct input no_keys(void)
{
    struct input in = { 0 };
    in.dir = -1;
    return in;
}

/* Stage 1 in play, the player ready (no spawn twinkle, no shield), no
 * enemies coming unless asked for (one is kept "to come", so the stage
 * never counts as cleared). */
static void playing(int stage)
{
    game_init(&g);
    g.cheats = 0;
    game_new(&g);
    game_load_stage(&g, stage);
    g.state = S_PLAY;
    g.tank[0].spawn_t = 0;
    g.tank[0].shield_t = 0;
    g.reserve = 1;
    g.spawn_cd = 1e9f;
}

/* An open field: no walls at all. */
static void open_field(void)
{
    playing(0);
    memset(g.cell, 0, sizeof g.cell);
}

static int put_enemy(enum kind kind, float x, float y, enum dir dir)
{
    for (int i = 1; i < TANKS; i++)
        if (!g.tank[i].alive) {
            g.tank[i] = (struct tank){ 0 };
            g.tank[i].alive = true;
            g.tank[i].kind = kind;
            g.tank[i].x = x;
            g.tank[i].y = y;
            g.tank[i].dir = dir;
            g.tank[i].want = dir;
            g.tank[i].hp = kind == K_HEAVY ? 4 : 1;
            g.tank[i].fire_cd = 1e9f;
            g.tank[i].think_t = 1e9f;
            return i;
        }
    return -1;
}

static int live_shells(void)
{
    int n = 0;
    for (int i = 0; i < SHELLS; i++)
        n += g.shell[i].alive;
    return n;
}

/* ---------------------------------------------------------------- stages -- */

static void check_stages(void)
{
    bool shapes = true, counts = true, open = true;
    for (int s = 0; s < STAGE_COUNT; s++) {
        const struct stage_def *d = &tankfort_stages[s];
        for (int r = 0; r < TILES; r++)
            if (d->rows[r] == NULL || strlen(d->rows[r]) != TILES)
                shapes = false;
        if (d->count[0] + d->count[1] + d->count[2] + d->count[3] != STAGE_ENEMIES)
            counts = false;
        if (!shapes)
            continue;
        if (d->rows[0][0] != '.' || d->rows[0][6] != '.' || d->rows[0][12] != '.' ||
            d->rows[12][4] != '.')
            open = false;
    }
    CHECK(shapes, "every stage is 13 rows of 13 tiles");
    CHECK(counts, "every stage sends 20 enemies");
    CHECK(open, "the three gates and the player's start are open");

    /* From each gate to the spot just above the beacon, on the 8-pixel
     * grid. Brick is passable here (shells break it); steel and water
     * are not. */
    bool reach = true;
    for (int s = 0; s < STAGE_COUNT; s++) {
        playing(s);
        g.tank[0].alive = false;
        unsigned char saved[CELLS][CELLS];
        memcpy(saved, g.cell, sizeof saved);
        for (int y = 0; y < CELLS; y++)
            for (int x = 0; x < CELLS; x++)
                if (g.cell[y][x] == C_BRICK)
                    g.cell[y][x] = C_EMPTY;
        enum { N = CELLS - 1 };
        static bool seen[N][N];
        static int queue[N * N];
        for (int gate = 0; gate < 3; gate++) {
            memset(seen, 0, sizeof seen);
            int head = 0, tail = 0, sx = gate * 12, sy = 0;
            seen[sy][sx] = true;
            queue[tail++] = sy * N + sx;
            while (head < tail) {
                int p = queue[head++], px = p % N, py = p / N;
                static const int DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
                for (int d = 0; d < 4; d++) {
                    int nx = px + DX[d], ny = py + DY[d];
                    if (nx < 0 || ny < 0 || nx >= N || ny >= N || seen[ny][nx])
                        continue;
                    if (!game_tank_fits(&g, 1, (float)nx * CELL, (float)ny * CELL))
                        continue;
                    seen[ny][nx] = true;
                    queue[tail++] = ny * N + nx;
                }
            }
            if (!seen[BASE_CY - 2][BASE_CX]) {
                printf("tankfort selftest: stage %d: gate %d cannot reach the beacon\n", s + 1,
                       gate);
                reach = false;
            }
        }
        memcpy(g.cell, saved, sizeof saved);
    }
    CHECK(reach, "on every stage, every gate has a way to the beacon");

    playing(0);
    bool ring = true;
    for (int y = BASE_CY - 1; y < CELLS; y++)
        for (int x = BASE_CX - 1; x <= BASE_CX + 2; x++) {
            bool base = x >= BASE_CX && x <= BASE_CX + 1 && y >= BASE_CY;
            if (!base && g.cell[y][x] != C_BRICK)
                ring = false;
            if (base && g.cell[y][x] != C_EMPTY)
                ring = false;
        }
    CHECK(ring, "the beacon starts ringed by brick");
}

/* --------------------------------------------------------------- driving -- */

static void check_driving(void)
{
    open_field();
    struct input in = no_keys();
    float y0 = g.tank[0].y;
    in.dir = UP;
    run(&in, 1.0f);
    CHECK(fabsf((y0 - g.tank[0].y) - 48.0f) < 1.0f, "the player drives 48 pixels a second");
    CHECK(g.tank[0].dir == UP, "the tank faces where it drives");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 100;
    g.cell[11][8] = g.cell[11][9] = C_STEEL;    /* just above: y 88..95 */
    in.dir = UP;
    run(&in, 1.0f);
    CHECK(g.tank[0].y == 96.0f, "steel stops a tank, flush against it");
    g.cell[11][8] = g.cell[11][9] = C_WATER;
    g.tank[0].y = 100;
    run(&in, 1.0f);
    CHECK(g.tank[0].y == 96.0f, "water stops a tank");
    g.cell[11][8] = g.cell[11][9] = C_FOREST;
    run(&in, 0.5f);
    CHECK(g.tank[0].y < 90.0f, "a tank drives into the forest");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 101.5f;
    in.dir = RIGHT;
    run(&in, STEP_S);
    CHECK(g.tank[0].y == 104.0f, "turning a corner lines the tank up with the grid");

    open_field();
    g.tank[0].x = 0;
    g.tank[0].y = 0;
    in.dir = LEFT;
    run(&in, 0.5f);
    in.dir = UP;
    run(&in, 0.5f);
    CHECK(g.tank[0].x == 0 && g.tank[0].y == 0, "the field's edge stops a tank");

    open_field();
    g.tank[0].x = BASE_CX * CELL;
    g.tank[0].y = BASE_CY * CELL - 40;
    for (int y = BASE_CY - 1; y < CELLS; y++)
        for (int x = BASE_CX - 1; x <= BASE_CX + 2; x++)
            g.cell[y][x] = C_EMPTY;
    in.dir = DOWN;
    run(&in, 2.0f);
    CHECK(g.tank[0].y == BASE_CY * CELL - TANK, "the beacon stops a tank");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 120;
    int e = put_enemy(K_SCOUT, 64, 96, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    in.dir = UP;
    run(&in, 1.0f);
    CHECK(g.tank[0].y == 112.0f && g.tank[e].y == 96.0f, "tanks stop against each other");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 120;
    for (int y = 0; y < CELLS; y++)
        for (int x = 0; x < CELLS; x++)
            g.cell[y][x] = C_ICE;
    in.dir = UP;
    run(&in, 0.5f);
    float stopped_at = g.tank[0].y;
    in.dir = -1;
    run(&in, 1.0f);
    CHECK(stopped_at - g.tank[0].y > 10.0f && stopped_at - g.tank[0].y < 20.0f,
          "on ice a tank slides on a little after the key is let go");
    open_field();
    in.dir = UP;
    run(&in, 0.5f);
    stopped_at = g.tank[0].y;
    in.dir = -1;
    run(&in, 1.0f);
    CHECK(g.tank[0].y == stopped_at, "off ice it stops at once");
}

/* ----------------------------------------------------------------- shells -- */

static void check_shells(void)
{
    open_field();
    struct input in = no_keys();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    in.fire_pressed = true;
    run(&in, STEP_S);
    CHECK(live_shells() == 1, "Space fires a shell");
    in.fire_pressed = true;
    run(&in, STEP_S);
    CHECK(live_shells() == 1, "one shell in the air at a time, unupgraded");
    run(&in, 2.0f);
    CHECK(live_shells() == 0, "a shell leaves the field");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    g.cell[10][8] = g.cell[10][9] = C_BRICK;
    g.cell[9][8] = g.cell[9][9] = C_BRICK;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(g.cell[10][8] == C_EMPTY && g.cell[10][9] == C_EMPTY && g.cell[9][8] == C_BRICK,
          "a shell breaks the brick it hits, a row at a time");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    g.cell[10][8] = g.cell[10][9] = C_STEEL;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(g.cell[10][8] == C_STEEL && live_shells() == 0, "steel stops a shell and stays");
    g.tank[0].level = 3;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(g.cell[10][8] == C_EMPTY && g.cell[10][9] == C_EMPTY,
          "a fully upgraded shell breaks steel");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    for (int x = 0; x < CELLS; x++)
        g.cell[10][x] = C_WATER;
    g.cell[4][8] = g.cell[4][9] = C_BRICK;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(g.cell[4][8] == C_EMPTY, "shells fly over water");

    open_field();
    g.tank[0].level = 2;
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    in.fire_pressed = true;
    run(&in, STEP_S);
    in.fire_pressed = true;
    run(&in, STEP_S);
    CHECK(live_shells() == 2, "upgraded twice: two shells in the air");
    float fast = g.shell[0].speed;
    CHECK(fast > 200.0f, "upgraded shells are faster");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    int e = put_enemy(K_SCOUT, 64, 20, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    game_fire(&g, e);
    in.fire_pressed = true;
    run(&in, 0.5f);
    CHECK(live_shells() == 0 && g.tank[e].alive && g.tank[0].alive,
          "the player's and an enemy's shells cancel out");

    open_field();
    for (int y = BASE_CY - 1; y < CELLS; y++)
        for (int x = BASE_CX - 1; x <= BASE_CX + 2; x++)
            g.cell[y][x] = C_EMPTY;
    g.tank[0].x = 0;
    g.tank[0].y = 0;
    e = put_enemy(K_SCOUT, BASE_CX * CELL, 100, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    game_fire(&g, e);
    run(&in, 1.0f);
    CHECK(!g.base_alive && g.over_t > 0, "a shell on the beacon ends the game");
    run(&in, 3.5f);
    CHECK(g.state == S_GAME_OVER, "then GAME OVER");
    in.start_pressed = true;
    run(&in, 2.0f);
    in.start_pressed = true;
    run(&in, STEP_S);
    CHECK(g.state == S_TITLE, "Enter goes back to the title");

    open_field();
    g.tank[0].x = 0;
    g.tank[0].y = 0;
    e = put_enemy(K_SCOUT, 64, 20, DOWN);
    int f = put_enemy(K_SCOUT, 64, 100, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    game_fire(&g, e);
    run(&in, 1.0f);
    CHECK(g.tank[f].alive, "an enemy's shell does not hurt another enemy");
}

/* ------------------------------------------------------------------ hits -- */

static void check_hits(void)
{
    open_field();
    struct input in = no_keys();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    int e = put_enemy(K_SCOUT, 64, 40, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(!g.tank[e].alive && g.score == 100 && g.kills[0] == 1,
          "a scout falls to one shell: 100 points");

    open_field();
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    e = put_enemy(K_HEAVY, 64, 40, DOWN);
    g.cheats |= 1u << CHEAT_FREEZE;
    for (int k = 0; k < 3; k++) {
        in.fire_pressed = true;
        run(&in, 1.0f);
    }
    CHECK(g.tank[e].alive && g.tank[e].hp == 1, "a heavy takes three shells");
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(!g.tank[e].alive && g.score == 400, "and falls to the fourth: 400 points");

    open_field();
    e = put_enemy(K_RUNNER, 64, 40, DOWN);
    g.tank[e].carrier = true;
    game_hit_tank(&g, e, 0);
    CHECK(g.pickup.alive, "a flashing tank drops a power-up when hit");

    open_field();
    int lives = g.lives;
    g.tank[0].level = 2;
    game_hit_tank(&g, 0, 1);
    CHECK(!g.tank[0].alive && g.lives == lives - 1, "a hit player loses a life");
    run(&in, 1.2f);
    CHECK(g.tank[0].alive && g.tank[0].x == 64 && g.tank[0].y == 192 && g.tank[0].level == 0,
          "and comes back at the start, unupgraded");
    CHECK(g.tank[0].shield_t > 0, "shielded for a moment after coming back");
    game_hit_tank(&g, 0, 1);
    CHECK(g.tank[0].alive, "the shield stops shells");

    open_field();
    g.lives = 0;
    game_hit_tank(&g, 0, 1);
    run(&in, 3.5f);
    CHECK(g.state == S_GAME_OVER, "the last life gone: GAME OVER");

    open_field();
    g.cheats |= 1u << CHEAT_GOD;
    game_hit_tank(&g, 0, 1);
    CHECK(g.tank[0].alive, "God mode: shells do not hurt");

    /* Enemies come from the gates, at most four at once. */
    playing(0);
    g.reserve = STAGE_ENEMIES;
    g.spawn_cd = 0;
    g.cheats |= 1u << CHEAT_GOD | 1u << CHEAT_FORT;
    game_fortify(&g, true);
    bool at_gates = true;
    int carriers = 0, most = 0;
    for (int n = 0; n < (int)(20.0f / STEP_S); n++) {
        int before = g.spawned;
        game_step(&g, &in);
        if (g.spawned != before) {
            for (int i = 1; i < TANKS; i++) {
                const struct tank *t = &g.tank[i];
                if (t->alive && t->spawn_t > SPAWN_TWINKLE_S - 0.02f) {
                    if (t->y != 0 || ((int)t->x != 0 && (int)t->x != 96 && (int)t->x != 192))
                        at_gates = false;
                    carriers += t->carrier;
                }
            }
        }
        if (game_alive_enemies(&g) > most)
            most = game_alive_enemies(&g);
    }
    CHECK(most == MAX_ON_FIELD && g.reserve == STAGE_ENEMIES - MAX_ON_FIELD,
          "four enemies on the field, and no more");
    CHECK(at_gates, "they come in at the three gates");
    CHECK(carriers == 1, "the fourth one flashes");
    g.cheats |= 1u << CHEAT_FREEZE;
    run(&in, 0.1f);
    g.cheats &= ~(1u << CHEAT_FREEZE);
    float y_before = g.tank[1].y + g.tank[2].y + g.tank[3].y + g.tank[4].y;
    run(&in, 3.0f);
    CHECK(g.tank[1].y + g.tank[2].y + g.tank[3].y + g.tank[4].y != y_before,
          "unfrozen, they drive");
}

/* -------------------------------------------------------------- power-ups -- */

static void check_pickups(void)
{
    struct input in = no_keys();
    open_field();
    g.pickup = (struct pickup){ true, P_UPGRADE, 64, 160, 0 };
    g.tank[0].x = 64;
    g.tank[0].y = 192;
    in.dir = UP;
    run(&in, 0.5f);
    CHECK(!g.pickup.alive && g.tank[0].level == 1 && g.score == 500,
          "driving over a power-up takes it: 500 points");

    open_field();
    game_take_pickup(&g, P_SHIELD);
    game_hit_tank(&g, 0, 1);
    CHECK(g.tank[0].alive, "shield: shells bounce off");

    open_field();
    int e = put_enemy(K_RUNNER, 64, 40, DOWN);
    g.tank[e].think_t = 0.5f;
    game_take_pickup(&g, P_FREEZE);
    float y = g.tank[e].y;
    run(&in, 4.0f);
    CHECK(g.tank[e].y == y, "freeze: the enemies stand still");
    run(&in, 5.0f);
    CHECK(g.tank[e].y != y || g.tank[e].dir != DOWN, "and move again after a while");

    playing(0);
    game_take_pickup(&g, P_FORTIFY);
    CHECK(g.cell[BASE_CY - 1][BASE_CX] == C_STEEL && g.cell[BASE_CY][BASE_CX - 1] == C_STEEL,
          "fortify: the beacon's wall turns to steel");
    run(&in, 16.0f);
    CHECK(g.cell[BASE_CY - 1][BASE_CX] == C_BRICK, "and back to brick later");

    open_field();
    put_enemy(K_SCOUT, 0, 0, DOWN);
    put_enemy(K_HEAVY, 100, 0, DOWN);
    game_take_pickup(&g, P_BLAST);
    CHECK(game_alive_enemies(&g) == 0, "blast: every enemy on the field falls");

    open_field();
    int lives = g.lives;
    game_take_pickup(&g, P_LIFE);
    CHECK(g.lives == lives + 1, "a tank: one more life");

    open_field();
    g.pickup = (struct pickup){ true, P_LIFE, 64, 40, 0 };
    run(&in, 21.0f);
    CHECK(!g.pickup.alive, "an untaken power-up goes after 20 seconds");

    open_field();
    lives = g.lives;
    g.score = 19900;
    e = put_enemy(K_SCOUT, 64, 40, DOWN);
    g.tank[0].x = 64;
    g.tank[0].y = 160;
    g.cheats |= 1u << CHEAT_FREEZE;
    in.fire_pressed = true;
    run(&in, 1.0f);
    CHECK(g.lives == lives + 1, "20000 points: an extra life");
}

/* ---------------------------------------------------------------- stages -- */

static void check_flow(void)
{
    struct input in = no_keys();
    game_init(&g);
    g.cheats = 0;
    CHECK(g.state == S_TITLE, "it starts on the title");
    in.start_pressed = true;
    run(&in, STEP_S);
    CHECK(g.state == S_INTRO && g.stage == 0 && g.lives == 2, "Enter: stage 1, two spare lives");
    run(&in, 2.0f);
    CHECK(g.state == S_PLAY, "the stage begins after its name");
    CHECK(g.sounds & (1u << SFX_START), "with its jingle");

    /* Clear a stage: blast them as they come. */
    g.cheats |= 1u << CHEAT_GOD;
    for (int k = 0; k < 400 && g.state == S_PLAY; k++) {
        run(&in, 0.5f);
        game_take_pickup(&g, P_BLAST);
    }
    CHECK(g.state == S_TALLY, "the last enemy down: the tally");
    run(&in, 5.0f);
    CHECK(g.state == S_INTRO && g.stage == 1, "then the next stage");

    for (int s = 1; s < STAGE_COUNT; s++)
        game_cheat(&g, CHEAT_SKIP);
    CHECK(g.state == S_WON, "after the eighth stage: the end");
    run(&in, 2.0f);
    in.start_pressed = true;
    run(&in, STEP_S);
    CHECK(g.state == S_TITLE, "Enter goes back to the title");
}

/* A long game by random keys, God mode on; the rules hold all along. */
static void check_long_game(void)
{
    struct input in = no_keys();
    game_init(&g);
    g.rng = 777;
    g.cheats = 1u << CHEAT_GOD | 1u << CHEAT_FORT;
    game_new(&g);
    unsigned r = 99;
    bool fits = true, cap = true, count = true, field = true, shells_in = true;
    long steps = (long)(180.0f / STEP_S);
    int stages_seen = 0, last_stage = -1;
    for (long n = 0; n < steps; n++) {
        if (n % 30 == 0) {
            r = r * 1103515245u + 12345u;
            in.dir = (int)((r >> 16) % 6) - 1;
            if (in.dir > 3)
                in.dir = UP;
        }
        if (n % 20 == 0)
            in.fire_pressed = true;
        if (g.state != S_PLAY)
            in.start_pressed = true;
        game_step(&g, &in);
        if (g.stage != last_stage) {
            last_stage = g.stage;
            stages_seen++;
        }
        if (g.state != S_PLAY)
            continue;
        if (game_alive_enemies(&g) > MAX_ON_FIELD)
            cap = false;
        int alive = game_alive_enemies(&g), gone = 0;
        for (int k = 0; k < 4; k++)
            gone += g.kills[k];
        if (g.reserve + alive + gone != STAGE_ENEMIES || g.spawned + g.reserve != STAGE_ENEMIES)
            count = false;
        for (int i = 0; i < TANKS; i++) {
            const struct tank *t = &g.tank[i];
            if (!t->alive)
                continue;
            if (t->x < 0 || t->y < 0 || t->x > FIELD - TANK || t->y > FIELD - TANK)
                field = false;
            /* Nothing solid under a tank (others may overlap at a gate). */
            struct game solo = g;
            for (int j = 0; j < TANKS; j++)
                if (j != i)
                    solo.tank[j].alive = false;
            if (!game_tank_fits(&solo, i, t->x, t->y))
                fits = false;
        }
        for (int i = 0; i < SHELLS; i++)
            if (g.shell[i].alive && (g.shell[i].x < -4 || g.shell[i].y < -4 ||
                                     g.shell[i].x > FIELD + 4 || g.shell[i].y > FIELD + 4))
                shells_in = false;
    }
    CHECK(fits, "three minutes of play: no tank ever inside a wall, water or the beacon");
    CHECK(field, "no tank ever leaves the field");
    CHECK(shells_in, "no shell ever flies off the field");
    CHECK(cap, "never more than four enemies at once");
    CHECK(count, "every enemy is counted: to come, on the field, or down");
    CHECK(g.base_alive || g.state != S_PLAY || g.over_t > 0, "the beacon's fall is noticed");
    printf("     (%d stage(s) seen, score %ld)\n", stages_seen, g.score);
}

/* ---------------------------------------------------------------- cheats -- */

static void check_cheats(void)
{
    playing(0);
    game_cheat(&g, CHEAT_GOD);
    CHECK(CHEAT_ON(&g, CHEAT_GOD) && strcmp(g.toast, "GOD ON") == 0, "Ctrl+1: god mode, noted");
    game_cheat(&g, CHEAT_GOD);
    CHECK(!CHEAT_ON(&g, CHEAT_GOD) && strcmp(g.toast, "GOD OFF") == 0, "Ctrl+1 again: off");
    game_cheat(&g, CHEAT_POWER);
    CHECK(g.tank[0].level == 3, "Ctrl+2: full power");
    int lives = g.lives;
    game_cheat(&g, CHEAT_LIVES);
    CHECK(g.lives == lives + 10, "Ctrl+3: ten more lives");
    game_cheat(&g, CHEAT_SKIP);
    CHECK(g.stage == 1 && g.state == S_INTRO, "Ctrl+4: the next stage");
    CHECK(g.tank[0].level == 3, "keeping the upgrades");
    game_cheat(&g, CHEAT_FREEZE);
    CHECK(CHEAT_ON(&g, CHEAT_FREEZE), "Ctrl+5: the enemies freeze");
    game_cheat(&g, CHEAT_FORT);
    CHECK(g.cell[BASE_CY - 1][BASE_CX] == C_STEEL, "Ctrl+6: a steel fort");
    game_cheat(&g, CHEAT_FORT);
    CHECK(g.cell[BASE_CY - 1][BASE_CX] == C_BRICK, "Ctrl+6 again: brick");
    CHECK(g.sounds & (1u << SFX_CHEAT), "cheats chirp");
}

/* ---------------------------------------------------------------- picture -- */

static uint32_t pic[VIEW_W * VIEW_H];

static unsigned colours(void)
{
    /* How many different colours, roughly (up to 64). */
    uint32_t seen[64];
    unsigned n = 0;
    for (int i = 0; i < VIEW_W * VIEW_H && n < 64; i += 7) {
        bool known = false;
        for (unsigned k = 0; k < n; k++)
            if (seen[k] == pic[i])
                known = true;
        if (!known)
            seen[n++] = pic[i];
    }
    return n;
}

static void check_picture(void)
{
    game_init(&g);
    art_draw(&g, pic, 0.1);
    CHECK(colours() > 8, "the title screen is drawn");

    for (int s = 0; s < STAGE_COUNT; s++) {
        playing(s);
        art_draw(&g, pic, 0.5);
        if (colours() < 6) {
            printf("tankfort selftest: stage %d draws only %u colours\n", s + 1, colours());
            failures++;
        }
    }
    printf("ok   every stage is drawn\n");

    playing(0);
    memset(pic, 0, sizeof pic);
    art_draw(&g, pic, 0.5);
    bool opaque = true;
    for (int i = 0; i < VIEW_W * VIEW_H; i++)
        if ((pic[i] >> 24) != 0xFF)
            opaque = false;
    CHECK(opaque, "every pixel of the picture is drawn");
    uint32_t inside = pic[(FIELD_Y + 2) * VIEW_W + FIELD_X + 2];
    CHECK((inside & 0xFFFFFF) == 0, "the field is black where nothing is");
    /* The player's tank, at its start. */
    int px = FIELD_X + 64, py = FIELD_Y + 192;
    bool drawn = false;
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++)
            if ((pic[(py + j) * VIEW_W + px + i] & 0xFFFFFF) != 0)
                drawn = true;
    CHECK(drawn, "the player's tank is drawn");

    /* The cheat note: small, bottom right. */
    game_cheat(&g, CHEAT_GOD);
    int x, y, w, h;
    art_toast_box(g.toast, &x, &y, &w, &h);
    CHECK(x + w <= VIEW_W && y + h <= VIEW_H && x > VIEW_W / 2 && y > VIEW_H / 2 && h < 12,
          "the cheat note sits small in the bottom right corner");
    art_draw(&g, pic, 0.5);
    CHECK(pic[y * VIEW_W + x] == 0xFFFFD23Cu, "the cheat note is drawn");

    static uint32_t big[VIEW_W * 3 * VIEW_H * 3];
    art_scale(pic, big, VIEW_W * 3, VIEW_H * 3, VIEW_W * 3);
    CHECK(art_scale_factor(VIEW_W * 3, VIEW_H * 3) == 3 &&
              big[(100 * 3 + 1) * VIEW_W * 3 + 50 * 3 + 2] == pic[100 * VIEW_W + 50],
          "the picture scales by whole steps");

    g.state = S_TALLY;
    g.state_t = 3;
    art_draw(&g, pic, 0.5);
    CHECK(colours() > 3, "the tally is drawn");
    g.state = S_GAME_OVER;
    art_draw(&g, pic, 0.5);
    CHECK(colours() > 2, "GAME OVER is drawn");
    g.state = S_WON;
    art_draw(&g, pic, 0.5);
    CHECK(colours() > 2, "the end is drawn");
}

/* ------------------------------------------------------------------ sound -- */

static void check_sound(void)
{
    static int16_t buf[SOUND_RATE];
    sound_init();
    sound_mix(buf, 1000);
    bool quiet = true;
    for (int i = 0; i < 1000; i++)
        if (buf[i] != 0)
            quiet = false;
    CHECK(quiet, "silence when nothing plays");
    bool all = true;
    for (int s = 0; s < SFX_COUNT; s++) {
        sound_init();
        sound_play((enum sfx)s);
        sound_mix(buf, 2000);
        bool heard = false;
        for (int i = 0; i < 2000; i++)
            if (buf[i] != 0)
                heard = true;
        if (!heard) {
            printf("tankfort selftest: sound %d is silent\n", s);
            all = false;
        }
    }
    CHECK(all, "every sound effect makes a sound");
    sound_init();
    sound_play(SFX_BASE_DIE);
    sound_mix(buf, SOUND_RATE * 2 > (int)(sizeof buf / sizeof buf[0]) ? SOUND_RATE : SOUND_RATE);
    sound_mix(buf, SOUND_RATE);
    quiet = true;
    for (int i = 0; i < 1000; i++)
        if (buf[SOUND_RATE - 1000 + i] != 0)
            quiet = false;
    CHECK(quiet, "and then stops");
}

int tankfort_selftest(void)
{
    check_stages();
    check_driving();
    check_shells();
    check_hits();
    check_pickups();
    check_flow();
    check_cheats();
    check_long_game();
    check_picture();
    check_sound();
    if (failures) {
        printf("tankfort selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("tankfort selftest: all checks passed\n");
    return 0;
}
