/*
 * game.c - Kovi's Quest: the rules.
 *
 * Everything moves in fixed steps of STEP_S (1/120 s), in pixels and
 * pixels a second, so a step never moves anything more than a few pixels
 * and collisions with the 16-pixel tiles are exact: a box moves along x,
 * is pushed out of what it hit, then along y, and the same again.
 *
 * Kovi starts small. A Sun Berry makes him big; big, he breaks bricks. An
 * Ember Fruit lets him throw embers, a Sky Feather gives a second jump in
 * the air, a Prism Shard makes him untouchable for ten seconds. A hit
 * takes away the powers, then the size, then a life. Stomp Gloops and
 * Buzzwings; Spikeshells must be burnt or avoided. 100 gems are a life.
 */
#include "kovi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define GRAVITY        1150.0f
#define GRAVITY_HELD    560.0f  /* rising with the jump key held: higher jumps */
#define MAX_FALL        420.0f
#define WALK_MAX         85.0f
#define RUN_MAX         145.0f
#define ACCEL           420.0f
#define RUN_ACCEL       520.0f
#define AIR_ACCEL       330.0f
#define FRICTION        520.0f
#define SKID           1000.0f
#define JUMP_V          285.0f
#define JUMP_RUN_BONUS    0.12f /* faster runs jump a little higher         */
#define DOUBLE_V        255.0f
#define STOMP_V         220.0f
#define STOMP_HELD_V    300.0f
#define SPRING_V        420.0f
#define GOD_PIT_V       520.0f
#define FLY_SPEED       160.0f
#define COYOTE_S          0.08f
#define BUFFER_S          0.10f
#define HURT_S            2.0f
#define SHARD_S          10.0f
#define MOON_JUMP         1.35f
#define MOON_GRAVITY      0.55f
#define GLOOP_SPEED      30.0f
#define SHELL_SPEED      24.0f
#define BUZZ_SPEED       35.0f
#define ITEM_SPEED       55.0f
#define EMBER_SPEED     230.0f
#define MAX_EMBERS        2
#define INTRO_S           2.0f
#define DYING_S           2.5f

static void sound(struct game *g, enum sfx s)
{
    g->sounds |= 1u << s;
}

static unsigned next_rand(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 8;
}

float kovi_height(const struct kovi *k)
{
    return k->form == BIG ? KOVI_H_BIG : KOVI_H_SMALL;
}

/* -------------------------------------------------------------- tiles -- */

enum tile game_tile(const struct game *g, int col, int row)
{
    if (row < 0 || row >= LEVEL_ROWS)
        return T_EMPTY;
    if (col < 0 || col >= g->cols)
        return T_STONE;                 /* the level's ends are walls */
    return (enum tile)g->tile[row][col];
}

bool tile_solid(enum tile t)
{
    switch (t) {
    case T_GROUND: case T_BRICK: case T_STONE: case T_GEM_BLOCK: case T_POWER_BLOCK:
    case T_FEATHER_BLOCK: case T_SHARD_BLOCK: case T_LIFE_BLOCK: case T_USED: case T_SPIKES:
    case T_SPRING:
        return true;
    default:
        return false;
    }
}

static int col_of(float x)
{
    return (int)floorf(x / TILE);
}

struct hit {
    bool hit;
    int  col, row;      /* the tile hit (the one nearest the box's middle) */
};

/* Move a box along x by dx: stops flush against a solid tile. */
static struct hit move_x(const struct game *g, float *x, float y, float w, float h, float dx)
{
    struct hit r = { false, 0, 0 };
    if (dx == 0)
        return r;
    float nx = *x + dx;
    int r0 = col_of(y), r1 = col_of(y + h - 0.01f);
    int c = dx > 0 ? col_of(nx + w - 0.01f) : col_of(nx);
    for (int row = r0; row <= r1; row++) {
        if (tile_solid(game_tile(g, c, row))) {
            r = (struct hit){ true, c, row };
            nx = dx > 0 ? c * TILE - w : (c + 1) * TILE;
            break;
        }
    }
    *x = nx;
    return r;
}

/* Move a box along y by dy. One-way platforms hold it from above. */
static struct hit move_y(const struct game *g, float x, float *y, float w, float h, float dy)
{
    struct hit r = { false, 0, 0 };
    if (dy == 0)
        return r;
    float ny = *y + dy;
    int c0 = col_of(x), c1 = col_of(x + w - 0.01f);
    int row = dy > 0 ? col_of(ny + h - 0.01f) : col_of(ny);
    float middle = x + w / 2;
    float best = 1e9f;
    for (int c = c0; c <= c1; c++) {
        enum tile t = game_tile(g, c, row);
        bool solid = tile_solid(t);
        if (t == T_PLATFORM && dy > 0 && *y + h <= row * TILE + 0.01f)
            solid = true;
        if (!solid)
            continue;
        float d = fabsf((c + 0.5f) * TILE - middle);
        if (d < best) {
            best = d;
            r = (struct hit){ true, c, row };
        }
    }
    if (r.hit)
        ny = dy > 0 ? row * TILE - h : (row + 1) * TILE;
    *y = ny;
    return r;
}

static bool box_in_solid(const struct game *g, float x, float y, float w, float h)
{
    for (int row = col_of(y); row <= col_of(y + h - 0.01f); row++)
        for (int c = col_of(x); c <= col_of(x + w - 0.01f); c++)
            if (tile_solid(game_tile(g, c, row)))
                return true;
    return false;
}

static bool overlap(float ax, float ay, float aw, float ah, float bx, float by, float bw,
                    float bh)
{
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

/* ------------------------------------------------------------- things -- */

static struct thing *spawn(struct game *g, enum kind kind, float x, float y)
{
    for (int i = 0; i < MAX_THINGS; i++) {
        struct thing *t = &g->thing[i];
        if (t->kind != E_NONE)
            continue;
        memset(t, 0, sizeof *t);
        t->kind = kind;
        t->x = x;
        t->y = y;
        t->awake = true;
        switch (kind) {
        case E_GLOOP:      t->w = 12; t->h = 10; t->vx = -GLOOP_SPEED; t->awake = false; break;
        case E_SPIKESHELL: t->w = 12; t->h = 8;  t->vx = -SHELL_SPEED; t->awake = false; break;
        case E_BUZZWING:   t->w = 12; t->h = 8;  t->vx = -BUZZ_SPEED; t->base_y = y;
                           t->awake = false; break;
        case E_BERRY: case E_EMBER: case E_FEATHER: case E_SHARD: case E_HEART:
            t->w = 12; t->h = 12; t->rise = 14; break;
        case E_EMBERSHOT:  t->w = 6;  t->h = 6;  break;
        case E_GEM_POP:    t->w = 7;  t->h = 10; t->vy = -260; break;
        case E_DEBRIS:     t->w = 4;  t->h = 4;  break;
        case E_POINTS:     t->w = 1;  t->h = 1;  break;
        case E_FLAT:       t->w = 12; t->h = 3;  break;
        default: break;
        }
        return t;
    }
    return NULL;
}

static void points(struct game *g, float x, float y, int value)
{
    if (value > 0)
        g->score += value;
    struct thing *t = spawn(g, E_POINTS, x, y);
    if (t)
        t->value = value;           /* -1: "1UP" */
}

static void add_life(struct game *g, float x, float y)
{
    if (g->lives < 99)
        g->lives++;
    sound(g, SFX_LIFE);
    points(g, x, y, -1);
}

static void add_gem(struct game *g)
{
    g->score += 100;
    sound(g, SFX_GEM);
    if (++g->gems >= 100) {
        g->gems = 0;
        add_life(g, g->kovi.x, g->kovi.y - 8);
    }
}

static bool is_enemy(enum kind k)
{
    return k == E_GLOOP || k == E_SPIKESHELL || k == E_BUZZWING;
}

static void knock_out(struct game *g, struct thing *t, int value)
{
    t->dead = true;
    t->vy = -200;
    sound(g, SFX_KICK);
    points(g, t->x, t->y - 6, value);
}

static int enemy_value(enum kind k)
{
    return k == E_GLOOP ? 200 : 300;
}

/* ---------------------------------------------------------------- Kovi -- */

static void place_kovi(struct game *g, enum form form)
{
    struct kovi *k = &g->kovi;
    bool embers = k->embers, feather = k->feather;
    memset(k, 0, sizeof *k);
    k->form = form;
    if (form == BIG) {
        k->embers = embers;
        k->feather = feather;
    }
    int col = g->start_col, row = g->start_row;
    if (g->checkpoint_col >= 0) {
        col = g->checkpoint_col;
        row = g->checkpoint_row;
    }
    k->x = col * TILE + (TILE - KOVI_W) / 2.0f;
    k->y = (row + 1) * TILE - kovi_height(k);
    k->facing = 1;
}

static void die(struct game *g)
{
    if (g->state != S_PLAY)
        return;
    g->state = S_DYING;
    g->state_t = 0;
    g->kovi.vy = -300;
    g->kovi.vx = 0;
    sound(g, SFX_DIE);
    g->music_change = true;
}

static void set_form(struct game *g, enum form form)
{
    struct kovi *k = &g->kovi;
    if (k->form == form)
        return;
    float feet = k->y + kovi_height(k);
    k->form = form;
    k->y = feet - kovi_height(k);
    k->grow_t = 0.6f;
    if (form == SMALL)
        k->embers = k->feather = false;
}

static void hurt(struct game *g)
{
    struct kovi *k = &g->kovi;
    if (CHEAT_ON(g, CHEAT_GOD) || CHEAT_ON(g, CHEAT_FLY) || k->hurt > 0 || k->shard > 0)
        return;
    if (k->form == SMALL) {
        die(g);
        return;
    }
    if (k->embers || k->feather) {
        k->embers = k->feather = false;
        k->grow_t = 0.6f;
    } else {
        set_form(g, SMALL);
    }
    k->hurt = HURT_S;
    sound(g, SFX_HURT);
}

static void power_up(struct game *g, struct thing *t)
{
    struct kovi *k = &g->kovi;
    switch (t->kind) {
    case E_BERRY:   set_form(g, BIG); break;
    case E_EMBER:   set_form(g, BIG); k->embers = true; k->grow_t = 0.6f; break;
    case E_FEATHER: set_form(g, BIG); k->feather = true; k->grow_t = 0.6f; break;
    case E_SHARD:   k->shard = SHARD_S; break;
    case E_HEART:   add_life(g, t->x, t->y); t->kind = E_NONE; return;
    default: return;
    }
    sound(g, SFX_POWER_UP);
    points(g, t->x, t->y, 1000);
    t->kind = E_NONE;
}

/* The block at (col, row) was hit from below. */
static void bump_block(struct game *g, int col, int row)
{
    enum tile t = game_tile(g, col, row);
    float bx = col * TILE, by = row * TILE;
    bool bumped = true;
    switch (t) {
    case T_BRICK:
        if (g->kovi.form == BIG) {
            g->tile[row][col] = T_EMPTY;
            for (int i = 0; i < 4; i++) {
                struct thing *d = spawn(g, E_DEBRIS, bx + (i % 2) * 8 + 2, by + (i / 2) * 8);
                if (d) {
                    d->vx = (i % 2 ? 60.0f : -60.0f) + (float)(next_rand(g) % 20);
                    d->vy = i / 2 ? -180.0f : -280.0f;
                }
            }
            g->score += 50;
            sound(g, SFX_BREAK);
        } else {
            sound(g, SFX_BUMP);
        }
        break;
    case T_GEM_BLOCK:
        g->tile[row][col] = T_USED;
        add_gem(g);
        spawn(g, E_GEM_POP, bx + 4, by - 10);
        break;
    case T_POWER_BLOCK: case T_FEATHER_BLOCK: case T_SHARD_BLOCK: case T_LIFE_BLOCK: {
        enum kind k = t == T_FEATHER_BLOCK ? E_FEATHER : t == T_SHARD_BLOCK ? E_SHARD
                    : t == T_LIFE_BLOCK ? E_HEART : g->kovi.form == SMALL ? E_BERRY : E_EMBER;
        g->tile[row][col] = T_USED;
        struct thing *p = spawn(g, k, bx + 2, by + 2);
        if (p)
            p->vx = ITEM_SPEED;
        sound(g, SFX_POWER_APPEARS);
        break;
    }
    default:
        bumped = false;
        sound(g, SFX_BUMP);
        break;
    }
    if (!bumped && t != T_BRICK)
        return;
    g->bump_col = col;
    g->bump_row = row;
    g->bump_t = 0.15f;
    /* Whatever stands on the block is knocked out (enemies) or hops. */
    for (int i = 0; i < MAX_THINGS; i++) {
        struct thing *e = &g->thing[i];
        if (e->kind == E_NONE || e->dead)
            continue;
        if (!overlap(e->x, e->y, e->w, e->h, bx, by - 4, TILE, 4))
            continue;
        if (is_enemy(e->kind))
            knock_out(g, e, enemy_value(e->kind));
        else if (e->kind == E_BERRY || e->kind == E_SHARD || e->kind == E_HEART)
            e->vy = -200;
    }
}

static int embers_out(const struct game *g)
{
    int n = 0;
    for (int i = 0; i < MAX_THINGS; i++)
        n += g->thing[i].kind == E_EMBERSHOT;
    return n;
}

static void touch_tiles(struct game *g)
{
    struct kovi *k = &g->kovi;
    float h = kovi_height(k);
    for (int row = col_of(k->y); row <= col_of(k->y + h - 0.01f); row++)
        for (int c = col_of(k->x); c <= col_of(k->x + KOVI_W - 0.01f); c++) {
            enum tile t = game_tile(g, c, row);
            if (t == T_GEM) {
                g->tile[row][c] = T_EMPTY;
                add_gem(g);
            } else if (t == T_CHECKPOINT && g->checkpoint_col != c) {
                g->checkpoint_col = c;
                g->checkpoint_row = row;
                sound(g, SFX_CHECKPOINT);
            }
        }
    if (g->state == S_PLAY && k->x + KOVI_W >= g->goal_col * TILE + 6) {
        g->state = S_CLEAR;
        g->state_t = 0;
        /* Higher on the goal pole, more points. */
        int up = LEVEL_ROWS - 1 - col_of(k->y + h - 1);
        points(g, k->x, k->y - 8, up >= 8 ? 5000 : up >= 6 ? 2000 : up >= 4 ? 800 : 400);
        k->vx = 0;
        sound(g, SFX_CLEAR);
            g->music_change = true;
    }
}

static void update_kovi(struct game *g, struct input *in)
{
    struct kovi *k = &g->kovi;
    float dt = STEP_S, h = kovi_height(k);
    bool moon = CHEAT_ON(g, CHEAT_MOON);

    if (k->hurt > 0) k->hurt -= dt;
    if (k->shard > 0) k->shard -= dt;
    if (k->throw_t > 0) k->throw_t -= dt;
    if (k->grow_t > 0) k->grow_t -= dt;

    if (CHEAT_ON(g, CHEAT_FLY)) {
        float speed = in->run ? FLY_SPEED * 2 : FLY_SPEED;
        k->vx = (float)(in->right - in->left) * speed;
        k->vy = (float)(in->down - (in->up || in->jump)) * speed;
        if (k->vx)
            k->facing = k->vx > 0 ? 1 : -1;
        k->x += k->vx * dt;
        k->y += k->vy * dt;
        float maxx = g->cols * TILE - KOVI_W;
        k->x = k->x < 0 ? 0 : k->x > maxx ? maxx : k->x;
        k->y = k->y < -TILE ? -TILE : k->y > LEVEL_ROWS * TILE - h ? LEVEL_ROWS * TILE - h : k->y;
        k->on_ground = false;
        k->anim += dt * 8;
        touch_tiles(g);
        return;
    }

    /* Across. */
    int dir = (int)in->right - (int)in->left;
    float max = in->run ? RUN_MAX : WALK_MAX;
    if (dir != 0) {
        k->facing = dir;
        if (!k->on_ground)
            k->vx += dir * AIR_ACCEL * dt;
        else if (k->vx * dir < 0)
            k->vx += dir * SKID * dt;
        else
            k->vx += dir * (in->run ? RUN_ACCEL : ACCEL) * dt;
    }
    if (fabsf(k->vx) > max || (dir == 0 && k->on_ground)) {
        float slow = FRICTION * dt;
        float target = dir == 0 ? 0 : (k->vx > 0 ? max : -max);
        if (k->vx > target)
            k->vx = k->vx - slow < target ? target : k->vx - slow;
        else
            k->vx = k->vx + slow > target ? target : k->vx + slow;
    }

    /* Up. */
    k->coyote = k->on_ground ? COYOTE_S : k->coyote - dt;
    k->buffer = in->jump_pressed ? BUFFER_S : k->buffer - dt;
    if (k->buffer > 0 && k->coyote > 0) {
        k->vy = -(JUMP_V + fabsf(k->vx) * JUMP_RUN_BONUS) * (moon ? MOON_JUMP : 1);
        k->on_ground = false;
        k->coyote = k->buffer = 0;
        k->rising_held = true;
        sound(g, SFX_JUMP);
    } else if (in->jump_pressed && !k->on_ground && k->feather && !k->double_used) {
        k->vy = -DOUBLE_V * (moon ? MOON_JUMP : 1);
        k->double_used = true;
        k->rising_held = true;
        k->buffer = 0;
        sound(g, SFX_JUMP);
    }
    if (!in->jump)
        k->rising_held = false;
    float gravity = k->vy < 0 && k->rising_held ? GRAVITY_HELD : GRAVITY;
    if (moon)
        gravity *= MOON_GRAVITY;
    k->vy += gravity * dt;
    if (k->vy > MAX_FALL)
        k->vy = MAX_FALL;

    /* Embers. */
    if (in->fire_pressed && k->embers && k->form == BIG && embers_out(g) < MAX_EMBERS) {
        struct thing *e = spawn(g, E_EMBERSHOT, k->facing > 0 ? k->x + KOVI_W : k->x - 6,
                                k->y + 6);
        if (e) {
            e->vx = k->facing * EMBER_SPEED;
            e->vy = 80;
            k->throw_t = 0.2f;
            sound(g, SFX_EMBER);
        }
    }

    /* Move: across, then up or down. */
    struct hit hx = move_x(g, &k->x, k->y, KOVI_W, h, k->vx * dt);
    if (hx.hit)
        k->vx = 0;
    if (k->x < 0) {
        k->x = 0;
        k->vx = 0;
    }
    float before = k->y;
    struct hit hy = move_y(g, k->x, &k->y, KOVI_W, h, k->vy * dt);
    k->on_ground = false;
    if (hy.hit && k->vy > 0) {
        k->vy = 0;
        k->on_ground = true;
        k->double_used = false;
        enum tile under = game_tile(g, hy.col, hy.row);
        if (under == T_SPRING) {
            k->vy = -SPRING_V * (moon ? MOON_JUMP : 1);
            k->on_ground = false;
            k->rising_held = in->jump;
            sound(g, SFX_SPRING);
        } else if (under == T_SPIKES) {
            hurt(g);
        }
    } else if (hy.hit && k->vy < 0) {
        k->vy = 0;
        k->rising_held = false;
        bump_block(g, hy.col, hy.row);
    }
    (void)before;
    k->anim = k->on_ground && k->vx != 0 ? k->anim + fabsf(k->vx) * dt / 9 : 0;

    /* Into a pit. */
    if (k->y > LEVEL_ROWS * TILE + 8) {
        if (CHEAT_ON(g, CHEAT_GOD)) {
            k->y = LEVEL_ROWS * TILE - h;
            k->vy = -GOD_PIT_V;
            k->rising_held = false;
            sound(g, SFX_SPRING);
        } else {
            die(g);
            return;
        }
    }
    touch_tiles(g);
}

/* Kovi against the things he touches. */
static void kovi_meets_things(struct game *g, struct input *in)
{
    struct kovi *k = &g->kovi;
    float h = kovi_height(k);
    for (int i = 0; i < MAX_THINGS && g->state == S_PLAY; i++) {
        struct thing *t = &g->thing[i];
        if (t->kind == E_NONE || t->dead || !t->awake)
            continue;
        if (!overlap(k->x, k->y, KOVI_W, h, t->x, t->y, t->w, t->h))
            continue;
        if (is_enemy(t->kind)) {
            if (k->shard > 0) {
                knock_out(g, t, enemy_value(t->kind));
                continue;
            }
            bool stomp = k->vy > 0 && k->y + h - t->y < 8 && !CHEAT_ON(g, CHEAT_FLY);
            if (stomp && (t->kind != E_SPIKESHELL || CHEAT_ON(g, CHEAT_GOD))) {
                if (t->kind == E_GLOOP) {
                    t->kind = E_FLAT;
                    t->y += t->h - 3;
                    t->h = 3;
                    t->t = 0;
                    t->vx = 0;
                    points(g, t->x, t->y - 10, 200);
                } else {
                    knock_out(g, t, enemy_value(t->kind));
                }
                k->vy = in->jump ? -STOMP_HELD_V : -STOMP_V;
                k->rising_held = in->jump;
                k->double_used = false;
                sound(g, SFX_STOMP);
            } else if (stomp) {
                k->vy = -STOMP_V;           /* off the spikes, but hurt */
                hurt(g);
            } else {
                hurt(g);
            }
        } else if (t->rise <= 0 && (t->kind == E_BERRY || t->kind == E_EMBER ||
                                    t->kind == E_FEATHER || t->kind == E_SHARD ||
                                    t->kind == E_HEART)) {
            power_up(g, t);
        }
    }
}

static void walk_thing(struct game *g, struct thing *t, bool turn_at_edges)
{
    float dt = STEP_S;
    t->vy += GRAVITY * dt;
    if (t->vy > MAX_FALL)
        t->vy = MAX_FALL;
    if (move_x(g, &t->x, t->y, t->w, t->h, t->vx * dt).hit)
        t->vx = -t->vx;
    struct hit hy = move_y(g, t->x, &t->y, t->w, t->h, t->vy * dt);
    t->on_ground = hy.hit && t->vy > 0;
    if (hy.hit)
        t->vy = 0;
    if (turn_at_edges && t->on_ground) {
        float front = t->vx > 0 ? t->x + t->w + 1 : t->x - 1;
        int row = col_of(t->y + t->h + 1);
        enum tile below = game_tile(g, col_of(front), row);
        if (!tile_solid(below) && below != T_PLATFORM)
            t->vx = -t->vx;
    }
}

static void update_things(struct game *g)
{
    float dt = STEP_S;
    float bottom = LEVEL_ROWS * TILE + 32;
    for (int i = 0; i < MAX_THINGS; i++) {
        struct thing *t = &g->thing[i];
        if (t->kind == E_NONE)
            continue;
        if (!t->awake) {
            if (t->x < g->camera + VIEW_W + 24)
                t->awake = true;
            else
                continue;
        }
        if (is_enemy(t->kind) && t->x + t->w < g->camera - 160) {
            t->kind = E_NONE;               /* left far behind */
            continue;
        }
        t->t += dt;
        if (t->dead) {
            t->vy += GRAVITY * dt;
            t->y += t->vy * dt;
            t->x += t->vx * dt * 0.3f;
            if (t->y > bottom)
                t->kind = E_NONE;
            continue;
        }
        if (t->rise > 0) {                  /* coming out of its block */
            float d = 24 * dt;
            if (d > t->rise)
                d = t->rise;
            t->y -= d;
            t->rise -= d;
            continue;
        }
        switch (t->kind) {
        case E_GLOOP:
            walk_thing(g, t, false);
            break;
        case E_SPIKESHELL:
            walk_thing(g, t, true);
            break;
        case E_BUZZWING:
            t->x += t->vx * dt;
            t->y = t->base_y + sinf(t->t * 2.5f) * 18;
            break;
        case E_BERRY: case E_HEART:
            walk_thing(g, t, false);
            break;
        case E_EMBER:
            break;
        case E_FEATHER:
            t->x += sinf(t->t * 2) * 30 * dt;
            if (!move_y(g, t->x, &t->y, t->w, t->h, 20 * dt).hit && t->y > bottom)
                t->kind = E_NONE;
            break;
        case E_SHARD:
            walk_thing(g, t, false);
            if (t->on_ground)
                t->vy = -260;
            break;
        case E_EMBERSHOT: {
            t->vy += 900 * dt;
            if (move_x(g, &t->x, t->y, t->w, t->h, t->vx * dt).hit || t->t > 2.5f ||
                t->x < g->camera - 16 || t->x > g->camera + VIEW_W + 16) {
                t->kind = E_NONE;
                break;
            }
            struct hit hy = move_y(g, t->x, &t->y, t->w, t->h, t->vy * dt);
            if (hy.hit)
                t->vy = t->vy > 0 ? -170 : 0;
            for (int j = 0; j < MAX_THINGS; j++) {
                struct thing *e = &g->thing[j];
                if (e->kind == E_NONE || e->dead || !e->awake || !is_enemy(e->kind))
                    continue;
                if (overlap(t->x, t->y, t->w, t->h, e->x, e->y, e->w, e->h)) {
                    knock_out(g, e, enemy_value(e->kind));
                    t->kind = E_NONE;
                    break;
                }
            }
            break;
        }
        case E_GEM_POP:
            t->vy += GRAVITY * dt;
            t->y += t->vy * dt;
            if (t->t > 0.45f) {
                points(g, t->x, t->y, 0);
                t->kind = E_NONE;
            }
            break;
        case E_DEBRIS:
            t->vy += GRAVITY * dt;
            t->x += t->vx * dt;
            t->y += t->vy * dt;
            break;
        case E_POINTS:
            t->y -= 30 * dt;
            if (t->t > 0.8f)
                t->kind = E_NONE;
            break;
        case E_FLAT:
            if (t->t > 0.5f)
                t->kind = E_NONE;
            break;
        default:
            break;
        }
        if (t->kind != E_NONE && t->y > bottom)
            t->kind = E_NONE;
    }
}

static void update_camera(struct game *g)
{
    float middle = g->kovi.x + KOVI_W / 2.0f;
    if (middle > g->camera + VIEW_W * 0.45f)
        g->camera = middle - VIEW_W * 0.45f;
    if (middle < g->camera + VIEW_W * 0.3f)
        g->camera = middle - VIEW_W * 0.3f;
    float max = (float)(g->cols * TILE - VIEW_W);
    if (g->camera > max)
        g->camera = max;
    if (g->camera < 0)
        g->camera = 0;
}

/* -------------------------------------------------------------- levels -- */

static enum tile tile_of_char(char c)
{
    switch (c) {
    case '#': return T_GROUND;
    case 'B': return T_BRICK;
    case 'X': return T_STONE;
    case '?': return T_GEM_BLOCK;
    case 'P': return T_POWER_BLOCK;
    case 'F': return T_FEATHER_BLOCK;
    case 'S': return T_SHARD_BLOCK;
    case 'L': return T_LIFE_BLOCK;
    case '-': return T_PLATFORM;
    case '^': return T_SPIKES;
    case 'j': return T_SPRING;
    case 'o': return T_GEM;
    case 'C': return T_CHECKPOINT;
    case 'Z': return T_GOAL;
    default:  return T_EMPTY;
    }
}

void game_load_level(struct game *g, int level)
{
    const struct level_def *def = &kovi_levels[level];
    if (g->level != level)
        g->checkpoint_col = -1;
    g->level = level;
    memset(g->tile, 0, sizeof g->tile);
    memset(g->thing, 0, sizeof g->thing);
    g->cols = (int)strlen(def->rows[0]);
    if (g->cols > LEVEL_MAX_COLS)
        g->cols = LEVEL_MAX_COLS;
    g->goal_col = g->cols - 1;
    bool goal_found = false;
    for (int row = 0; row < LEVEL_ROWS; row++)
        for (int c = 0; c < g->cols && def->rows[row][c]; c++) {
            char ch = def->rows[row][c];
            g->tile[row][c] = (unsigned char)tile_of_char(ch);
            float x = c * TILE, y = row * TILE;
            switch (ch) {
            case '@': g->start_col = c; g->start_row = row; break;
            case 'g': spawn(g, E_GLOOP, x + 2, y + TILE - 10); break;
            case 'k': spawn(g, E_SPIKESHELL, x + 2, y + TILE - 8); break;
            case 'b': spawn(g, E_BUZZWING, x + 2, y + 4); break;
            case 'Z':
                if (!goal_found)
                    g->goal_col = c;
                goal_found = true;
                break;
            default: break;
            }
        }
    if (g->no_enemies)
        for (int i = 0; i < MAX_THINGS; i++)
            if (is_enemy(g->thing[i].kind))
                g->thing[i].kind = E_NONE;
    place_kovi(g, g->kovi.form);
    g->camera = 0;
    update_camera(g);
    g->time_left = LEVEL_TIME;
    g->bump_t = 0;
    g->state = S_INTRO;
    g->state_t = 0;
    g->paused = false;
    g->music_change = true;
}

void game_new(struct game *g)
{
    g->score = 0;
    g->gems = 0;
    g->lives = 3;
    g->checkpoint_col = -1;
    g->kovi.form = SMALL;
    g->kovi.embers = g->kovi.feather = false;
    g->level = -1;
    game_load_level(g, 0);
}

void game_init(struct game *g)
{
    unsigned cheats = g->cheats;
    bool no_enemies = g->no_enemies;
    memset(g, 0, sizeof *g);
    g->cheats = cheats;
    g->no_enemies = no_enemies;
    g->rng = 12345;
    g->checkpoint_col = -1;
    g->lives = 3;
    g->level = -1;
    game_load_level(g, 0);
    g->state = S_TITLE;
}

static void next_level(struct game *g)
{
    if (g->level + 1 >= LEVEL_COUNT) {
        g->state = S_WON;
        g->state_t = 0;
        g->music_change = true;
        return;
    }
    game_load_level(g, g->level + 1);
}

/* --------------------------------------------------------------- cheats -- */

void game_cheat(struct game *g, enum cheat c)
{
    if (c < CHEAT_GOD || c > CHEAT_LAST || g->state == S_TITLE || g->state == S_GAME_OVER ||
        g->state == S_WON)
        return;
    struct kovi *k = &g->kovi;
    const char *text = "";
    switch (c) {
    case CHEAT_GOD:
    case CHEAT_MOON:
    case CHEAT_TIME:
    case CHEAT_FLY: {
        g->cheats ^= 1u << c;
        bool on = CHEAT_ON(g, c);
        text = c == CHEAT_GOD  ? (on ? "GOD ON" : "GOD OFF")
             : c == CHEAT_MOON ? (on ? "MOON ON" : "MOON OFF")
             : c == CHEAT_TIME ? (on ? "TIME STOP" : "TIME GO")
             :                   (on ? "FLY ON" : "FLY OFF");
        if (c == CHEAT_FLY && !on) {
            /* Landing inside a wall: up until free. */
            for (int i = 0; i < LEVEL_ROWS * TILE && box_in_solid(g, k->x, k->y, KOVI_W,
                                                                  kovi_height(k)); i++)
                k->y -= 1;
            k->vy = 0;
        }
        break;
    }
    case CHEAT_POWER:
        set_form(g, BIG);
        k->embers = k->feather = true;
        k->grow_t = 0.6f;
        text = "FULL POWER";
        break;
    case CHEAT_LIVES:
        g->lives = g->lives + 10 > 99 ? 99 : g->lives + 10;
        text = "LIVES +10";
        break;
    case CHEAT_SKIP:
        text = "NEXT LEVEL";
        next_level(g);
        break;
    }
    snprintf(g->toast, sizeof g->toast, "%s", text);
    g->toast_t = 2.0f;
    sound(g, SFX_CHEAT);
}

/* ----------------------------------------------------------------- step -- */

void game_step(struct game *g, struct input *in)
{
    float dt = STEP_S;
    if (g->toast_t > 0)
        g->toast_t -= dt;
    g->state_t += dt;
    switch (g->state) {
    case S_TITLE:
        if (in->start_pressed || in->jump_pressed)
            game_new(g);
        break;
    case S_INTRO:
        if (g->state_t >= INTRO_S) {
            g->state = S_PLAY;
            g->state_t = 0;
            g->music_change = true;
        }
        break;
    case S_PLAY:
        if (g->paused)
            break;
        if (g->bump_t > 0)
            g->bump_t -= dt;
        update_kovi(g, in);
        if (g->state == S_PLAY) {
            update_things(g);
            kovi_meets_things(g, in);
        }
        if (g->state == S_PLAY && !CHEAT_ON(g, CHEAT_TIME)) {
            g->time_left -= dt;
            if (g->time_left <= 0) {
                g->time_left = 0;
                if (!CHEAT_ON(g, CHEAT_GOD))
                    die(g);
            }
        }
        update_camera(g);
        break;
    case S_DYING:
        if (g->state_t > 0.4f) {
            g->kovi.vy += GRAVITY * dt;
            g->kovi.y += g->kovi.vy * dt;
        }
        if (g->state_t >= DYING_S) {
            if (--g->lives <= 0) {
                g->state = S_GAME_OVER;
                g->state_t = 0;
                sound(g, SFX_GAME_OVER);
            } else {
                g->kovi.form = SMALL;
                g->kovi.embers = g->kovi.feather = false;
                game_load_level(g, g->level);
            }
        }
        break;
    case S_CLEAR: {
        struct kovi *k = &g->kovi;
        /* Kovi walks off to the right; the time left becomes points. */
        k->vx = 50;
        k->vy += GRAVITY * dt;
        if (k->vy > MAX_FALL)
            k->vy = MAX_FALL;
        move_x(g, &k->x, k->y, KOVI_W, kovi_height(k), k->vx * dt);
        if (move_y(g, k->x, &k->y, KOVI_W, kovi_height(k), k->vy * dt).hit)
            k->vy = 0;
        k->anim += dt * 6;
        update_things(g);
        update_camera(g);
        if (g->state_t > 1.0f && g->time_left > 0) {
            float take = 150 * dt;
            if (take > g->time_left)
                take = g->time_left;
            int before = (int)ceilf(g->time_left);
            g->time_left -= take;
            g->score += 10L * (before - (int)ceilf(g->time_left));
        }
        if (g->state_t > 3.5f && g->time_left <= 0)
            next_level(g);
        break;
    }
    case S_GAME_OVER:
    case S_WON:
        if (g->state_t > 1.0f && (in->start_pressed || in->jump_pressed))
            game_init(g);
        break;
    }
    in->jump_pressed = in->fire_pressed = in->start_pressed = false;
}
