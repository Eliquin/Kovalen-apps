/*
 * game.c - Tank Fort: the rules.
 *
 * Fixed steps of STEP_S. The field is CELLS x CELLS cells of CELL
 * pixels; tanks are TANK pixels square and line up on the 8-pixel grid
 * when they turn a corner, so they fit the gaps between walls.
 *
 *   brick   stops tanks and shells; a shell breaks the cells it hits
 *   steel   stops both; only a fully upgraded player's shell breaks it
 *   water   stops tanks; shells fly over
 *   forest  hides what is under it; stops nothing
 *   ice     a tank that stops on it slides on a little
 *
 * The player has 2 spare lives (and one more at every 20000 points), up
 * to two shells in the air once upgraded, and a shield for a moment
 * after appearing. Twenty enemies come each stage, at most four at once,
 * from the three gates at the top: scouts (slow), runners (fast),
 * gunners (fast shells) and heavies (four hits). The 4th, 11th and 18th
 * flash: hitting one puts a power-up on the field. If a shell reaches
 * the beacon, or the last life goes, the game is over.
 */
#include "tankfort.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define PLAYER_SPEED   48.0f
#define SHELL_SLOW    150.0f
#define SHELL_FAST    240.0f
#define SPAWN_S         1.0f            /* the twinkle before a tank appears */
#define RESPAWN_S       1.0f
#define SPAWN_SHIELD_S  3.0f
#define SHIELD_S       10.0f
#define FREEZE_S        8.0f
#define FORTIFY_S      15.0f
#define PICKUP_S       20.0f
#define ICE_SLIDE_S     0.30f
#define INTRO_S         1.6f
#define CLEAR_WAIT_S    2.0f
#define OVER_WAIT_S     3.0f
#define TALLY_S         4.0f
#define LIFE_EVERY  20000L

static const float enemy_speed[5] = { 0, 30, 62, 36, 30 };
static const int   enemy_points[5] = { 0, 100, 200, 300, 400 };

static void sound(struct game *g, enum sfx s)
{
    g->sounds |= 1u << s;
}

static unsigned rnd(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 8;
}

static float rnd01(struct game *g)
{
    return (float)(rnd(g) % 10000) / 10000.0f;
}

static void toast(struct game *g, const char *text)
{
    snprintf(g->toast, sizeof g->toast, "%s", text);
    g->toast_t = 2.0f;
}

/* ------------------------------------------------------------ the field -- */

enum cell game_cell(const struct game *g, int cx, int cy)
{
    if (cx < 0 || cy < 0 || cx >= CELLS || cy >= CELLS)
        return C_STEEL;
    return (enum cell)g->cell[cy][cx];
}

static bool blocks_tank(enum cell c)
{
    return c == C_BRICK || c == C_STEEL || c == C_WATER;
}

static bool overlap(float ax, float ay, float aw, float ah, float bx, float by, float bw, float bh)
{
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

static bool on_base(float x, float y, float w, float h)
{
    return overlap(x, y, w, h, BASE_CX * CELL, BASE_CY * CELL, TANK, TANK);
}

/* Could tank `self` stand at (x,y)? Walls, water, the field's edge, the
 * beacon, and other tanks - except one it already overlaps (two tanks
 * that met may always move apart). */
bool game_tank_fits(const struct game *g, int self, float x, float y)
{
    if (x < 0 || y < 0 || x > FIELD - TANK || y > FIELD - TANK)
        return false;
    int x0 = (int)floorf(x / CELL), x1 = (int)floorf((x + TANK - 0.01f) / CELL);
    int y0 = (int)floorf(y / CELL), y1 = (int)floorf((y + TANK - 0.01f) / CELL);
    for (int cy = y0; cy <= y1; cy++)
        for (int cx = x0; cx <= x1; cx++)
            if (blocks_tank(game_cell(g, cx, cy)))
                return false;
    if (on_base(x, y, TANK, TANK))
        return false;
    const struct tank *me = &g->tank[self];
    for (int j = 0; j < TANKS; j++) {
        const struct tank *o = &g->tank[j];
        if (j == self || !o->alive)
            continue;
        if (overlap(x, y, TANK, TANK, o->x, o->y, TANK, TANK) &&
            !overlap(me->x, me->y, TANK, TANK, o->x, o->y, TANK, TANK))
            return false;
    }
    return true;
}

static void set_tile(struct game *g, int tx, int ty, char ch)
{
    /* Which of the tile's four cells, and what they become. */
    enum cell c = C_EMPTY;
    bool q[4] = { true, true, true, true };         /* TL TR BL BR */
    switch (ch) {
    case '#': c = C_BRICK; break;
    case '@': c = C_STEEL; break;
    case '~': c = C_WATER; break;
    case '%': c = C_FOREST; break;
    case '-': c = C_ICE; break;
    case 'l': case 'L': c = ch == 'l' ? C_BRICK : C_STEEL; q[1] = q[3] = false; break;
    case 'r': case 'R': c = ch == 'r' ? C_BRICK : C_STEEL; q[0] = q[2] = false; break;
    case 't': case 'T': c = ch == 't' ? C_BRICK : C_STEEL; q[2] = q[3] = false; break;
    case 'b': case 'B': c = ch == 'b' ? C_BRICK : C_STEEL; q[0] = q[1] = false; break;
    default: break;
    }
    for (int i = 0; i < 4; i++)
        g->cell[ty * 2 + i / 2][tx * 2 + i % 2] = (unsigned char)(q[i] ? c : C_EMPTY);
}

/* The ring of cells round the beacon. */
static bool ring_cell(int cx, int cy)
{
    bool in_box = cx >= BASE_CX - 1 && cx <= BASE_CX + 2 && cy >= BASE_CY - 1 && cy <= BASE_CY + 1;
    bool base = cx >= BASE_CX && cx <= BASE_CX + 1 && cy >= BASE_CY;
    return in_box && !base;
}

void game_fortify(struct game *g, bool steel)
{
    for (int cy = BASE_CY - 1; cy < CELLS; cy++)
        for (int cx = BASE_CX - 1; cx <= BASE_CX + 2; cx++)
            if (ring_cell(cx, cy))
                g->cell[cy][cx] = steel ? C_STEEL : C_BRICK;
}

/* ---------------------------------------------------------------- tanks -- */

static void boom(struct game *g, float x, float y, bool big)
{
    int pick = 0;
    for (int i = 0; i < BOOMS; i++)
        if (g->boom[i].t < 0) {
            pick = i;
            break;
        }
    g->boom[pick] = (struct boom){ x, y, 0, big };
}

static void spawn_player(struct game *g)
{
    struct tank *t = &g->tank[0];
    int level = t->level;
    *t = (struct tank){ 0 };
    t->alive = true;
    t->kind = K_PLAYER;
    t->x = 4 * TANK;
    t->y = 12 * TANK;
    t->dir = UP;
    t->level = level;
    t->spawn_t = SPAWN_S;
    t->shield_t = SPAWN_S + SPAWN_SHIELD_S;
}

/* Turn to `dir` (lining up with the grid on a corner) and move `dist`
 * pixels. Returns true if it moved. */
static bool drive(struct game *g, int i, enum dir dir, float dist)
{
    struct tank *t = &g->tank[i];
    if (dir != t->dir) {
        bool was_vertical = t->dir == UP || t->dir == DOWN;
        bool vertical = dir == UP || dir == DOWN;
        if (was_vertical != vertical) {
            float sx = t->x, sy = t->y;
            if (vertical)
                sx = roundf(t->x / CELL) * CELL;
            else
                sy = roundf(t->y / CELL) * CELL;
            if (game_tank_fits(g, i, sx, sy)) {
                t->x = sx;
                t->y = sy;
            }
        }
        t->dir = dir;
    }
    static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
    float nx = t->x + DX[dir] * dist, ny = t->y + DY[dir] * dist;
    if (!game_tank_fits(g, i, nx, ny)) {
        /* Up against something: close the gap to a whole pixel. */
        float fx = DX[dir] > 0 ? floorf(nx) : DX[dir] < 0 ? ceilf(nx) : nx;
        float fy = DY[dir] > 0 ? floorf(ny) : DY[dir] < 0 ? ceilf(ny) : ny;
        if ((fx != t->x || fy != t->y) && game_tank_fits(g, i, fx, fy)) {
            t->x = fx;
            t->y = fy;
        }
        return false;
    }
    t->x = nx;
    t->y = ny;
    t->anim += dist;
    return true;
}

static bool on_ice(const struct game *g, const struct tank *t)
{
    return game_cell(g, (int)((t->x + TANK / 2) / CELL), (int)((t->y + TANK / 2) / CELL)) == C_ICE;
}

int game_fire(struct game *g, int i)
{
    struct tank *t = &g->tank[i];
    if (!t->alive || t->spawn_t > 0)
        return -1;
    int limit = i == 0 && t->level >= 2 ? 2 : 1, mine = 0, free_slot = -1;
    for (int s = 0; s < SHELLS; s++) {
        if (g->shell[s].alive && g->shell[s].owner == i)
            mine++;
        else if (!g->shell[s].alive && free_slot < 0)
            free_slot = s;
    }
    if (mine >= limit || free_slot < 0)
        return -1;
    static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
    struct shell *s = &g->shell[free_slot];
    s->alive = true;
    s->dir = t->dir;
    s->x = t->x + TANK / 2 + DX[t->dir] * 6;
    s->y = t->y + TANK / 2 + DY[t->dir] * 6;
    s->owner = i;
    bool fast = i == 0 ? t->level >= 1 : t->kind == K_GUNNER;
    s->speed = fast ? SHELL_FAST : SHELL_SLOW;
    s->strong = i == 0 && t->level >= 3;
    if (i == 0)
        sound(g, SFX_FIRE);
    return free_slot;
}

int game_alive_enemies(const struct game *g)
{
    int n = 0;
    for (int i = 1; i < TANKS; i++)
        n += g->tank[i].alive;
    return n;
}

static void place_pickup(struct game *g)
{
    /* Somewhere a tank could drive to: not on the beacon, not in water. */
    for (int tries = 0; tries < 200; tries++) {
        int tx = (int)(rnd(g) % TILES), ty = (int)(rnd(g) % (TILES - 1));
        float x = (float)tx * TANK, y = (float)ty * TANK;
        if (on_base(x - 8, y - 8, TANK + 16, TANK + 16))
            continue;
        bool water = false;
        for (int c = 0; c < 4; c++)
            water |= game_cell(g, tx * 2 + c % 2, ty * 2 + c / 2) == C_WATER;
        if (water)
            continue;
        g->pickup = (struct pickup){ true, (enum pickup_kind)(rnd(g) % P_COUNT), x, y, 0 };
        sound(g, SFX_PICKUP_APPEARS);
        return;
    }
}

static void lose_game(struct game *g)
{
    if (g->over_t <= 0)
        g->over_t = 0.001f;
}

void game_hit_tank(struct game *g, int i, int by)
{
    struct tank *t = &g->tank[i];
    (void)by;
    if (!t->alive || t->spawn_t > 0)
        return;
    if (i == 0) {
        if (t->shield_t > 0 || CHEAT_ON(g, CHEAT_GOD))
            return;
        boom(g, t->x + TANK / 2, t->y + TANK / 2, true);
        sound(g, SFX_PLAYER_DIE);
        t->alive = false;
        t->level = 0;
        if (g->lives > 0) {
            g->lives--;
            g->respawn_t = RESPAWN_S;
        } else {
            lose_game(g);
        }
        return;
    }
    if (t->carrier) {
        t->carrier = false;
        place_pickup(g);
    }
    if (--t->hp > 0) {
        sound(g, SFX_ENEMY_HIT);
        return;
    }
    boom(g, t->x + TANK / 2, t->y + TANK / 2, true);
    sound(g, SFX_ENEMY_DIE);
    t->alive = false;
    g->kills[t->kind - K_SCOUT]++;
    g->score += enemy_points[t->kind];
}

void game_take_pickup(struct game *g, enum pickup_kind kind)
{
    struct tank *p = &g->tank[0];
    g->score += 500;
    sound(g, kind == P_LIFE ? SFX_LIFE : SFX_PICKUP);
    switch (kind) {
    case P_SHIELD:
        p->shield_t = SHIELD_S;
        break;
    case P_FREEZE:
        g->freeze_t = FREEZE_S;
        break;
    case P_FORTIFY:
        g->fortify_t = FORTIFY_S;
        game_fortify(g, true);
        break;
    case P_UPGRADE:
        if (p->level < 3)
            p->level++;
        break;
    case P_BLAST:
        for (int i = 1; i < TANKS; i++) {
            struct tank *t = &g->tank[i];
            if (!t->alive || t->spawn_t > 0)
                continue;
            boom(g, t->x + TANK / 2, t->y + TANK / 2, true);
            t->alive = false;
            g->kills[t->kind - K_SCOUT]++;
        }
        sound(g, SFX_ENEMY_DIE);
        break;
    case P_LIFE:
        g->lives++;
        break;
    case P_COUNT:
        break;
    }
}

/* ---------------------------------------------------------------- stage -- */

void game_load_stage(struct game *g, int stage)
{
    const struct stage_def *def = &tankfort_stages[stage];
    g->stage = stage;
    memset(g->cell, 0, sizeof g->cell);
    for (int ty = 0; ty < TILES; ty++)
        for (int tx = 0; tx < TILES; tx++)
            set_tile(g, tx, ty, def->rows[ty][tx]);
    for (int cy = BASE_CY; cy < BASE_CY + 2; cy++)
        for (int cx = BASE_CX; cx < BASE_CX + 2; cx++)
            g->cell[cy][cx] = C_EMPTY;
    game_fortify(g, CHEAT_ON(g, CHEAT_FORT));
    memset(g->tank, 0, sizeof g->tank);
    memset(g->shell, 0, sizeof g->shell);
    for (int i = 0; i < BOOMS; i++)
        g->boom[i].t = -1;
    g->pickup.alive = false;
    memset(g->kills, 0, sizeof g->kills);
    /* The enemies, shuffled, heavier ones a little later on average. */
    int n = 0;
    for (int k = 0; k < 4; k++)
        for (int c = 0; c < def->count[k] && n < STAGE_ENEMIES; c++)
            g->order[n++] = K_SCOUT + k;
    while (n < STAGE_ENEMIES)
        g->order[n++] = K_SCOUT;
    for (int i = STAGE_ENEMIES - 1; i > 0; i--) {
        int j = (int)(rnd(g) % (unsigned)(i + 1));
        if (j < i / 2 && g->order[j] > g->order[i])
            j = i;                      /* keep a heavy late now and then */
        int tmp = g->order[i];
        g->order[i] = g->order[j];
        g->order[j] = tmp;
    }
    g->reserve = STAGE_ENEMIES;
    g->spawned = 0;
    g->spawn_cd = 0.5f;
    g->spawn_at = 1;
    g->base_alive = true;
    g->freeze_t = g->fortify_t = 0;
    g->respawn_t = 0;
    g->over_t = 0;
    g->clear_t = 0;
    g->state = S_INTRO;
    g->state_t = 0;
    g->paused = false;
    spawn_player(g);
}

void game_init(struct game *g)
{
    unsigned cheats = g->cheats, rng = g->rng ? g->rng : 12345u;
    memset(g, 0, sizeof *g);
    g->rng = rng;
    g->cheats = cheats;
    for (int i = 0; i < BOOMS; i++)
        g->boom[i].t = -1;
    g->state = S_TITLE;
}

void game_new(struct game *g)
{
    g->score = 0;
    g->lives = 2;
    g->next_life = LIFE_EVERY;
    g->tank[0].level = 0;
    game_load_stage(g, 0);
    if (CHEAT_ON(g, CHEAT_POWER))
        g->tank[0].level = 3;
}

static void next_stage(struct game *g)
{
    int level = g->tank[0].alive ? g->tank[0].level : 0;
    if (g->stage + 1 >= STAGE_COUNT) {
        g->state = S_WON;
        g->state_t = 0;
        sound(g, SFX_TALLY);
        return;
    }
    game_load_stage(g, g->stage + 1);
    g->tank[0].level = level;
}

/* ---------------------------------------------------------------- cheats -- */

void game_cheat(struct game *g, enum cheat c)
{
    switch (c) {
    case CHEAT_GOD:
        g->cheats ^= 1u << c;
        toast(g, CHEAT_ON(g, c) ? "GOD ON" : "GOD OFF");
        break;
    case CHEAT_POWER:
        g->cheats |= 1u << c;
        g->tank[0].level = 3;
        toast(g, "FULL POWER");
        break;
    case CHEAT_LIVES:
        g->lives += 10;
        toast(g, "LIVES +10");
        break;
    case CHEAT_SKIP:
        if (g->state == S_PLAY || g->state == S_INTRO || g->state == S_TALLY) {
            next_stage(g);
            toast(g, "NEXT STAGE");
        }
        break;
    case CHEAT_FREEZE:
        g->cheats ^= 1u << c;
        toast(g, CHEAT_ON(g, c) ? "FREEZE ON" : "FREEZE OFF");
        break;
    case CHEAT_FORT:
        g->cheats ^= 1u << c;
        if (g->state != S_TITLE)
            game_fortify(g, CHEAT_ON(g, c) || g->fortify_t > 0);
        toast(g, CHEAT_ON(g, c) ? "FORT ON" : "FORT OFF");
        break;
    }
    sound(g, SFX_CHEAT);
}

/* ---------------------------------------------------------------- shells -- */

/* Does the shell hit a wall at (x,y)? Breaks what it can. */
static bool shell_hits_wall(struct game *g, struct shell *s)
{
    int cells[2][2];
    bool vertical = s->dir == UP || s->dir == DOWN;
    if (vertical) {
        int cy = (int)floorf(s->y / CELL);
        cells[0][0] = (int)floorf((s->x - 4) / CELL); cells[0][1] = cy;
        cells[1][0] = (int)floorf((s->x + 3) / CELL); cells[1][1] = cy;
    } else {
        int cx = (int)floorf(s->x / CELL);
        cells[0][0] = cx; cells[0][1] = (int)floorf((s->y - 4) / CELL);
        cells[1][0] = cx; cells[1][1] = (int)floorf((s->y + 3) / CELL);
    }
    bool hit = false, steel = false;
    for (int k = 0; k < 2; k++) {
        enum cell c = game_cell(g, cells[k][0], cells[k][1]);
        if (c == C_BRICK || c == C_STEEL)
            hit = true;
        if (c == C_STEEL)
            steel = true;
    }
    if (!hit)
        return false;
    for (int k = 0; k < 2; k++) {
        int cx = cells[k][0], cy = cells[k][1];
        if (cx < 0 || cy < 0 || cx >= CELLS || cy >= CELLS)
            continue;
        if (g->cell[cy][cx] == C_BRICK || (g->cell[cy][cx] == C_STEEL && s->strong))
            g->cell[cy][cx] = C_EMPTY;
    }
    if (s->owner == 0)
        sound(g, steel && !s->strong ? SFX_STEEL : SFX_BRICK);
    return true;
}

static void update_shells(struct game *g, float dt)
{
    static const float DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 };
    for (int i = 0; i < SHELLS; i++) {
        struct shell *s = &g->shell[i];
        if (!s->alive)
            continue;
        float left = s->speed * dt;
        while (left > 0 && s->alive) {
            float step = left > 2.0f ? 2.0f : left;
            left -= step;
            s->x += DX[s->dir] * step;
            s->y += DY[s->dir] * step;
            if (s->x < 0 || s->y < 0 || s->x >= FIELD || s->y >= FIELD) {
                s->alive = false;
                boom(g, s->x < 0 ? 0 : s->x >= FIELD ? FIELD - 1 : s->x,
                     s->y < 0 ? 0 : s->y >= FIELD ? FIELD - 1 : s->y, false);
                if (s->owner == 0)
                    sound(g, SFX_STEEL);
                break;
            }
            if (shell_hits_wall(g, s)) {
                s->alive = false;
                boom(g, s->x, s->y, false);
                break;
            }
            if (on_base(s->x - 1, s->y - 1, 2, 2)) {
                s->alive = false;
                if (g->base_alive) {
                    g->base_alive = false;
                    boom(g, BASE_CX * CELL + 8, BASE_CY * CELL + 8, true);
                    sound(g, SFX_BASE_DIE);
                    lose_game(g);
                }
                break;
            }
            /* Shells of the two sides cancel out. */
            for (int j = 0; j < SHELLS; j++) {
                struct shell *o = &g->shell[j];
                if (j == i || !o->alive || (o->owner == 0) == (s->owner == 0))
                    continue;
                if (fabsf(o->x - s->x) < 4 && fabsf(o->y - s->y) < 4) {
                    o->alive = s->alive = false;
                    break;
                }
            }
            if (!s->alive)
                break;
            for (int j = 0; j < TANKS; j++) {
                struct tank *t = &g->tank[j];
                if (j == s->owner || !t->alive || t->spawn_t > 0)
                    continue;
                if (!overlap(s->x - 1, s->y - 1, 2, 2, t->x, t->y, TANK, TANK))
                    continue;
                s->alive = false;
                if (s->owner == 0 && j != 0)
                    game_hit_tank(g, j, s->owner);
                else if (s->owner != 0 && j == 0)
                    game_hit_tank(g, 0, s->owner);
                break;                  /* an enemy's shell stops at an enemy */
            }
        }
    }
}

/* ---------------------------------------------------------------- update -- */

static void update_player(struct game *g, struct input *in, float dt)
{
    struct tank *p = &g->tank[0];
    if (!p->alive) {
        if (g->respawn_t > 0 && (g->respawn_t -= dt) <= 0 && g->over_t <= 0)
            spawn_player(g);
        return;
    }
    if (p->shield_t > 0)
        p->shield_t -= dt;
    if (p->spawn_t > 0) {
        p->spawn_t -= dt;
        return;
    }
    if (g->over_t > 0)
        return;                         /* the beacon fell: the player stops */
    p->moving = false;
    if (in->dir >= 0) {
        p->moving = drive(g, 0, (enum dir)in->dir, PLAYER_SPEED * dt);
        p->slide_t = on_ice(g, p) ? ICE_SLIDE_S : 0;
    } else if (p->slide_t > 0) {
        p->slide_t -= dt;
        if (!drive(g, 0, p->dir, PLAYER_SPEED * dt))
            p->slide_t = 0;
        p->moving = p->slide_t > 0;
    }
    if (in->fire_pressed)
        game_fire(g, 0);
    /* Power-ups are taken by driving over them. */
    if (g->pickup.alive && overlap(p->x, p->y, TANK, TANK, g->pickup.x + 2, g->pickup.y + 2,
                                   TANK - 4, TANK - 4)) {
        g->pickup.alive = false;
        game_take_pickup(g, g->pickup.kind);
    }
}

/* Which way to the player, along the longer gap. */
static enum dir toward(const struct tank *t, float x, float y)
{
    float dx = x - t->x, dy = y - t->y;
    if (fabsf(dx) > fabsf(dy))
        return dx > 0 ? RIGHT : LEFT;
    return dy > 0 ? DOWN : UP;
}

static void enemy_think(struct game *g, int i, bool blocked)
{
    struct tank *t = &g->tank[i];
    const struct tank *p = &g->tank[0];
    unsigned r = rnd(g) % 16;
    enum dir d;
    if (r < 6)
        d = DOWN;                                       /* toward the beacon */
    else if (r < 9 && p->alive)
        d = toward(t, p->x, p->y);
    else if (r < 11)
        d = toward(t, BASE_CX * CELL, BASE_CY * CELL);
    else
        d = (enum dir)(rnd(g) % 4);
    if (blocked && d == t->dir && rnd(g) % 2)
        d = (enum dir)((t->dir + 1 + rnd(g) % 3) % 4); /* try another way */
    t->want = d;                        /* drive() turns and lines up */
    t->think_t = 0.4f + rnd01(g) * 1.6f;
}

static void update_enemies(struct game *g, float dt)
{
    bool frozen = g->freeze_t > 0 || CHEAT_ON(g, CHEAT_FREEZE);
    for (int i = 1; i < TANKS; i++) {
        struct tank *t = &g->tank[i];
        if (!t->alive)
            continue;
        if (t->spawn_t > 0) {
            t->spawn_t -= dt;
            continue;
        }
        if (frozen || (g->over_t > 0 && !g->base_alive))
            continue;
        bool moved = drive(g, i, t->want, enemy_speed[t->kind] * dt);
        t->moving = moved;
        t->think_t -= dt;
        bool aligned = fmodf(t->x, CELL) < 0.6f && fmodf(t->y, CELL) < 0.6f;
        if (!moved || (t->think_t <= 0 && aligned)) {
            if (!moved && rnd(g) % 4 == 0)
                game_fire(g, i);                    /* shoot the wall away */
            enemy_think(g, i, !moved);
        }
        t->fire_cd -= dt;
        /* The player straight ahead: fire sooner. */
        const struct tank *p = &g->tank[0];
        bool lined_up = p->alive &&
            (((t->dir == UP || t->dir == DOWN) && fabsf(p->x - t->x) < 6 &&
              (t->dir == DOWN) == (p->y > t->y)) ||
             ((t->dir == LEFT || t->dir == RIGHT) && fabsf(p->y - t->y) < 6 &&
              (t->dir == RIGHT) == (p->x > t->x)));
        if (t->fire_cd <= 0 || (lined_up && t->fire_cd < 0.6f)) {
            if (game_fire(g, i) >= 0)
                t->fire_cd = (t->kind == K_GUNNER ? 0.7f : 1.1f) + rnd01(g) * 1.2f;
        }
    }
}

static void spawn_enemies(struct game *g, float dt)
{
    if (g->reserve <= 0 || g->over_t > 0)
        return;
    g->spawn_cd -= dt;
    if (g->spawn_cd > 0 || game_alive_enemies(g) >= MAX_ON_FIELD)
        return;
    static const float gate_x[3] = { 0, 6 * TANK, 12 * TANK };
    for (int tries = 0; tries < 3; tries++) {
        float x = gate_x[g->spawn_at];
        g->spawn_at = (g->spawn_at + 1) % 3;
        bool free_gate = true;
        for (int j = 0; j < TANKS; j++)
            if (g->tank[j].alive && overlap(x, 0, TANK, TANK, g->tank[j].x, g->tank[j].y,
                                            TANK, TANK))
                free_gate = false;
        if (!free_gate)
            continue;
        int slot = -1;
        for (int i = 1; i < TANKS && slot < 0; i++)
            if (!g->tank[i].alive)
                slot = i;
        if (slot < 0)
            return;
        struct tank *t = &g->tank[slot];
        int n = g->spawned;
        *t = (struct tank){ 0 };
        t->alive = true;
        t->kind = (enum kind)g->order[n];
        t->x = x;
        t->y = 0;
        t->dir = DOWN;
        t->want = DOWN;
        t->hp = t->kind == K_HEAVY ? 4 : 1;
        t->carrier = n == 3 || n == 10 || n == 17;
        t->spawn_t = SPAWN_S;
        t->fire_cd = 0.8f + rnd01(g);
        t->think_t = 0.5f + rnd01(g);
        g->spawned++;
        g->reserve--;
        float gap = 2.6f - 0.15f * (float)g->stage;
        g->spawn_cd = gap < 1.4f ? 1.4f : gap;
        return;
    }
}

void game_step(struct game *g, struct input *in)
{
    float dt = STEP_S;
    if (g->toast_t > 0)
        g->toast_t -= dt;
    for (int i = 0; i < BOOMS; i++)
        if (g->boom[i].t >= 0 && (g->boom[i].t += dt) > (g->boom[i].big ? 0.5f : 0.2f))
            g->boom[i].t = -1;
    g->state_t += dt;
    switch (g->state) {
    case S_TITLE:
        if (in->start_pressed || in->fire_pressed)
            game_new(g);
        break;
    case S_INTRO:
        if (g->state_t >= INTRO_S) {
            g->state = S_PLAY;
            g->state_t = 0;
            sound(g, SFX_START);
        }
        break;
    case S_PLAY:
        if (g->paused)
            break;
        if (g->freeze_t > 0)
            g->freeze_t -= dt;
        if (g->fortify_t > 0 && (g->fortify_t -= dt) <= 0)
            game_fortify(g, CHEAT_ON(g, CHEAT_FORT));
        if (g->pickup.alive && (g->pickup.t += dt) > PICKUP_S)
            g->pickup.alive = false;
        update_player(g, in, dt);
        spawn_enemies(g, dt);
        update_enemies(g, dt);
        update_shells(g, dt);
        if (g->score >= g->next_life) {
            g->lives++;
            g->next_life += LIFE_EVERY;
            sound(g, SFX_LIFE);
        }
        if (g->over_t > 0) {
            if ((g->over_t += dt) > OVER_WAIT_S) {
                g->state = S_GAME_OVER;
                g->state_t = 0;
                sound(g, SFX_GAME_OVER);
            }
        } else if (g->reserve == 0 && game_alive_enemies(g) == 0) {
            if ((g->clear_t += dt) > CLEAR_WAIT_S) {
                g->state = S_TALLY;
                g->state_t = 0;
                sound(g, SFX_TALLY);
            }
        }
        break;
    case S_TALLY:
        if (g->state_t > TALLY_S || (g->state_t > 1.0f && (in->start_pressed || in->fire_pressed)))
            next_stage(g);
        break;
    case S_GAME_OVER:
    case S_WON:
        if (g->state_t > 1.5f && (in->start_pressed || in->fire_pressed))
            game_init(g);
        break;
    }
    in->fire_pressed = in->start_pressed = false;
}
