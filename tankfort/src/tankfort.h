/*
 * tankfort.h - Tank Fort: what the parts share.
 *
 *   game.c      the rules: the field, tanks, shells, power-ups, stages,
 *               cheats. Knows nothing of windows or sound devices.
 *   stages.c    the stages, as rows of characters (legend there)
 *   art.c       drawing a frame into a 256x224 picture
 *   sound.c     the sound effects, made from waves
 *   main.c      the window, the keys, scaling the picture, the sound stream
 *   selftest.c  tankfort --selftest
 *
 * The field is 13x13 tiles of 16 pixels, kept as 26x26 cells of 8: a
 * brick wall breaks away a cell at a time. Tanks are 16x16 and move on
 * an 8-pixel grid when they turn. The player defends the beacon at the
 * bottom of the field against 20 enemy tanks a stage.
 */
#ifndef TANKFORT_H
#define TANKFORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------ the field -- */

#define VIEW_W      256
#define VIEW_H      224
#define CELL          8
#define CELLS        26                 /* 26 x 26 cells: 208 x 208 pixels */
#define FIELD      (CELLS * CELL)
#define FIELD_X      16                 /* where the field sits in the picture */
#define FIELD_Y       8
#define TILES        13
#define TANK         16
#define STEP_S      (1.0f / 120.0f)     /* the rules run in fixed steps */
#define STAGE_COUNT   8
#define STAGE_ENEMIES 20
#define MAX_ON_FIELD  4

enum cell { C_EMPTY, C_BRICK, C_STEEL, C_WATER, C_FOREST, C_ICE };

/* A stage: 13 rows of 13 tiles (legend in stages.c) and its enemies. */
struct stage_def {
    const char *name;
    const char *rows[TILES];
    int count[4];                       /* scouts, runners, gunners, heavies */
};
extern const struct stage_def tankfort_stages[STAGE_COUNT];

/* The beacon: a 16x16 square at the bottom middle, and the ring of cells
 * round it (brick, or steel while fortified). */
#define BASE_CX      12                 /* its top-left cell */
#define BASE_CY      24

/* -------------------------------------------------------------- objects -- */

enum dir { UP, RIGHT, DOWN, LEFT };

enum kind { K_PLAYER, K_SCOUT, K_RUNNER, K_GUNNER, K_HEAVY };

#define TANKS        (1 + MAX_ON_FIELD) /* [0] is the player */

struct tank {
    bool  alive;
    enum kind kind;
    float x, y;                         /* top-left, field pixels */
    enum dir dir;
    int   hp;                           /* heavies: 4 */
    int   level;                        /* the player's upgrades, 0..3 */
    bool  carrier;                      /* flashes; drops a power-up when hit */
    bool  moving;
    float spawn_t;                      /* > 0: still appearing */
    float shield_t;                     /* > 0: shots bounce off */
    float fire_cd;                      /* enemies: until the next shot */
    float think_t;                      /* enemies: until it may turn */
    float slide_t;                      /* on ice: still sliding */
    float anim;                         /* tread animation */
    enum dir want;                      /* enemies: the way it means to go */
};

#define SHELLS       16

struct shell {
    bool  alive;
    float x, y;                         /* centre, field pixels */
    enum dir dir;
    float speed;
    int   owner;                        /* index into tank[] */
    bool  strong;                       /* breaks steel */
};

enum pickup_kind { P_SHIELD, P_FREEZE, P_FORTIFY, P_UPGRADE, P_BLAST, P_LIFE, P_COUNT };

struct pickup {
    bool  alive;
    enum pickup_kind kind;
    float x, y;                         /* top-left, 16x16 */
    float t;                            /* seconds shown */
};

#define BOOMS        16

struct boom {
    float x, y;                         /* centre */
    float t;                            /* < 0: none */
    bool  big;
};

/* ---------------------------------------------------------------- input -- */

/* Held keys, plus presses since the last step (cleared by game_step).
 * `dir` is the direction last pressed and still held, or -1. */
struct input {
    int  dir;
    bool fire;
    bool fire_pressed, start_pressed;
};

/* -------------------------------------------------------------- cheats -- */

enum cheat {
    CHEAT_GOD = 1,      /* Ctrl+1: nothing hurts the player              */
    CHEAT_POWER,        /* Ctrl+2: fully upgraded                        */
    CHEAT_LIVES,        /* Ctrl+3: ten more lives                        */
    CHEAT_SKIP,         /* Ctrl+4: the next stage                        */
    CHEAT_FREEZE,       /* Ctrl+5: the enemies stand still               */
    CHEAT_FORT,         /* Ctrl+6: the beacon's wall is steel            */
    CHEAT_LAST = CHEAT_FORT
};

#define CHEAT_ON(g, c) (((g)->cheats >> (c)) & 1u)

/* ---------------------------------------------------------------- game -- */

enum state { S_TITLE, S_INTRO, S_PLAY, S_TALLY, S_GAME_OVER, S_WON };

enum sfx {
    SFX_FIRE, SFX_BRICK, SFX_STEEL, SFX_ENEMY_HIT, SFX_ENEMY_DIE, SFX_PLAYER_DIE,
    SFX_BASE_DIE, SFX_PICKUP_APPEARS, SFX_PICKUP, SFX_LIFE, SFX_START, SFX_GAME_OVER,
    SFX_CHEAT, SFX_TALLY, SFX_COUNT
};

struct game {
    enum state state;
    float state_t;
    int   stage;                        /* 0-based; shown + 1 */
    unsigned char cell[CELLS][CELLS];   /* [y][x], enum cell */
    struct tank tank[TANKS];
    struct shell shell[SHELLS];
    struct pickup pickup;
    struct boom boom[BOOMS];
    int   reserve;                      /* enemies still to come */
    int   spawned;                      /* this stage, so far */
    int   order[STAGE_ENEMIES];         /* the kinds, in the order they come */
    int   kills[4];                     /* this stage, by kind */
    float spawn_cd;
    int   spawn_at;                     /* 0, 1, 2: left, middle, right */
    int   lives;
    long  score;
    bool  base_alive;
    float freeze_t, fortify_t;
    float respawn_t;                    /* > 0: the player comes back then */
    float over_t;                       /* the beacon fell: GAME OVER rises */
    float clear_t;                      /* the last enemy fell: the tally soon */
    long  next_life;                    /* the score that brings a life */
    unsigned rng;
    unsigned cheats;
    char  toast[24];
    float toast_t;
    bool  paused;
    uint32_t sounds;                    /* 1u << enum sfx, taken by main.c */
};

void game_init(struct game *g);                 /* the title screen          */
void game_new(struct game *g);                  /* a new game: stage 1       */
void game_load_stage(struct game *g, int stage);
void game_step(struct game *g, struct input *in);
void game_cheat(struct game *g, enum cheat c);
enum cell game_cell(const struct game *g, int cx, int cy);
bool game_tank_fits(const struct game *g, int self, float x, float y);
void game_fortify(struct game *g, bool steel);
void game_hit_tank(struct game *g, int i, int by);
void game_take_pickup(struct game *g, enum pickup_kind kind);
int  game_alive_enemies(const struct game *g);
int  game_fire(struct game *g, int i);          /* the shell's index, or -1 */

/* ------------------------------------------------------------------ art -- */

void art_draw(const struct game *g, uint32_t *fb, double seconds);
void art_toast_box(const char *text, int *x, int *y, int *w, int *h);
void art_scale(const uint32_t *fb, uint32_t *out, int width, int height, int stride);
int  art_scale_factor(int width, int height);

/* ---------------------------------------------------------------- sound -- */

#define SOUND_RATE 22050
void sound_init(void);
void sound_play(enum sfx s);
void sound_mix(int16_t *out, size_t frames);    /* mono */

/* ------------------------------------------------------------- selftest -- */

int tankfort_selftest(void);

#endif
