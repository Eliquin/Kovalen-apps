/*
 * kovi.h - Kovi's Quest: what the parts share.
 *
 *   game.c      the rules: levels, Kovi, enemies, blocks, power-ups,
 *               cheats. Knows nothing of windows or sound devices.
 *   levels.c    the levels, as rows of characters (legend there)
 *   art.c       drawing a frame into a 320x180 picture: tiles, sprites,
 *               backgrounds, the HUD, the two pixel fonts
 *   sound.c     the sound effects and the music, made from waves
 *   main.c      the window, the keys, scaling the picture, the sound stream
 *   selftest.c  kovi --selftest: the rules, the levels (a robot plays each
 *               one through), the picture and the sound
 */
#ifndef KOVI_H
#define KOVI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------ the world -- */

#define VIEW_W        320
#define VIEW_H        180
#define TILE           16
#define LEVEL_ROWS     12               /* 192 pixels: the top 12 are under the HUD */
#define LEVEL_MAX_COLS 256
#define VIEW_Y        (LEVEL_ROWS * TILE - VIEW_H)    /* rows drawn from pixel 12 */
#define STEP_S        (1.0f / 120.0f)   /* the rules run in fixed steps        */
#define LEVEL_TIME     300              /* seconds a level gives               */
#define LEVEL_COUNT      4

enum tile {
    T_EMPTY, T_GROUND, T_BRICK, T_STONE, T_GEM_BLOCK, T_POWER_BLOCK, T_FEATHER_BLOCK,
    T_SHARD_BLOCK, T_LIFE_BLOCK, T_USED, T_PLATFORM, T_SPIKES, T_SPRING, T_GEM,
    T_CHECKPOINT, T_GOAL, T_COUNT
};

enum theme { THEME_MEADOW, THEME_CAVE, THEME_SKY, THEME_CITADEL };

struct level_def {
    const char *name;                   /* "MEADOW 1-1" */
    enum theme theme;
    const char *rows[LEVEL_ROWS];
};

extern const struct level_def kovi_levels[LEVEL_COUNT];

/* -------------------------------------------------------------- things -- */

enum kind {
    E_NONE,
    E_GLOOP,            /* slime: walks, falls off edges; stomp it          */
    E_SPIKESHELL,       /* beetle: walks, turns at edges; don't stomp it    */
    E_BUZZWING,         /* flies in waves through everything; stomp it      */
    E_BERRY,            /* Sun Berry: grow big                              */
    E_EMBER,            /* Ember Fruit: throw embers                        */
    E_FEATHER,          /* Sky Feather: a second jump in the air            */
    E_SHARD,            /* Prism Shard: ten seconds nothing can hurt you    */
    E_HEART,            /* an extra life                                    */
    E_EMBERSHOT,        /* a thrown ember                                   */
    E_GEM_POP,          /* a gem jumping out of a block                     */
    E_DEBRIS,           /* a piece of a broken brick                        */
    E_POINTS,           /* a number floating up                             */
    E_FLAT,             /* a squashed Gloop, for a moment                   */
};

#define MAX_THINGS 160

struct thing {
    enum kind kind;
    bool  dead;         /* knocked out: falls off the screen upside down    */
    bool  awake;        /* has come near the screen                         */
    float x, y;         /* top left, pixels                                 */
    float vx, vy;
    float w, h;
    float t;            /* age, seconds                                     */
    float base_y;       /* Buzzwing: the middle of its wave                 */
    float rise;         /* power-ups: pixels still to rise out of the block */
    int   value;        /* E_POINTS: the number                             */
    bool  on_ground;
};

/* ---------------------------------------------------------------- Kovi -- */

enum form { SMALL, BIG };

struct kovi {
    float x, y, vx, vy;         /* top left of the hitbox                   */
    enum form form;
    bool  embers, feather;      /* powers (only when big)                   */
    bool  on_ground;
    bool  rising_held;          /* the jump key held since the jump         */
    bool  double_used;
    int   facing;               /* 1 right, -1 left                         */
    float hurt;                 /* seconds left blinking (can't be hurt)    */
    float shard;                /* seconds left of the Prism Shard          */
    float anim;                 /* walking animation clock                  */
    float throw_t;              /* the throwing pose                        */
    float grow_t;               /* growing or shrinking flicker             */
    float coyote;               /* a jump still allowed just off a ledge    */
    float buffer;               /* a jump pressed just before landing       */
};

#define KOVI_W        10
#define KOVI_H_SMALL  14
#define KOVI_H_BIG    22

/* ---------------------------------------------------------------- input -- */

/* Held keys, plus presses since the last step (cleared by game_step). */
struct input {
    bool left, right, up, down, jump, run;
    bool jump_pressed, fire_pressed, start_pressed;
};

/* -------------------------------------------------------------- cheats -- */

enum cheat {
    CHEAT_GOD = 1,      /* Ctrl+1: nothing hurts, pits throw you back up     */
    CHEAT_MOON,         /* Ctrl+2: very high jumps                           */
    CHEAT_POWER,        /* Ctrl+3: big, embers and the feather               */
    CHEAT_LIVES,        /* Ctrl+4: ten more lives                            */
    CHEAT_SKIP,         /* Ctrl+5: the next level                            */
    CHEAT_TIME,         /* Ctrl+6: the timer stops                           */
    CHEAT_FLY,          /* Ctrl+7: fly anywhere, through walls               */
    CHEAT_LAST = CHEAT_FLY
};

/* ---------------------------------------------------------------- game -- */

enum state { S_TITLE, S_INTRO, S_PLAY, S_DYING, S_CLEAR, S_GAME_OVER, S_WON };

/* Sound effects the rules ask for; main.c plays them. */
enum sfx {
    SFX_JUMP, SFX_GEM, SFX_STOMP, SFX_BUMP, SFX_BREAK, SFX_POWER_APPEARS, SFX_POWER_UP,
    SFX_EMBER, SFX_HURT, SFX_DIE, SFX_LIFE, SFX_CLEAR, SFX_SPRING, SFX_KICK, SFX_CHEAT,
    SFX_CHECKPOINT, SFX_GAME_OVER, SFX_COUNT
};

struct game {
    enum state state;
    float state_t;                      /* seconds in this state            */
    int   level;                        /* 0 .. LEVEL_COUNT-1               */
    int   cols;
    unsigned char tile[LEVEL_ROWS][LEVEL_MAX_COLS];
    int   start_col, start_row;
    int   checkpoint_col;               /* -1: none reached                 */
    int   checkpoint_row;
    int   goal_col;
    struct kovi kovi;
    struct thing thing[MAX_THINGS];
    float camera;                       /* left edge, pixels                */
    long  score;
    int   gems, lives;
    float time_left;
    float clear_bonus_t;
    unsigned cheats;                    /* 1u << enum cheat                 */
    char  toast[24];
    float toast_t;
    /* the block being bumped: drawn raised for a moment */
    int   bump_col, bump_row;
    float bump_t;
    unsigned rng;
    bool  paused;
    bool  no_enemies;                   /* the self-test's robot            */
    uint32_t sounds;                    /* 1u << enum sfx, taken by main.c  */
    bool  music_change;                 /* the music should (re)start       */
};

#define CHEAT_ON(g, c) (((g)->cheats >> (c)) & 1u)

void game_init(struct game *g);                 /* the title screen          */
void game_new(struct game *g);                  /* a new game: level 1        */
void game_load_level(struct game *g, int level);/* (re)start the level        */
void game_step(struct game *g, struct input *in);
void game_cheat(struct game *g, enum cheat c);
float kovi_height(const struct kovi *k);

/* Tiles: what is where (outside the level: empty above, empty below). */
enum tile game_tile(const struct game *g, int col, int row);
bool tile_solid(enum tile t);

/* ----------------------------------------------------------------- art -- */

/* Draw the frame into `fb` (VIEW_W x VIEW_H, 0xAARRGGBB). */
void art_draw(const struct game *g, uint32_t *fb, double seconds);
/* The cheat note's box (bottom right), for the self-test. */
void art_toast_box(const char *text, int *x, int *y, int *w, int *h);
/* Scale `fb` into a window's pixels: whole multiples, centred, black around. */
void art_scale(const uint32_t *fb, uint32_t *out, int width, int height, int stride);
int  art_scale_factor(int width, int height);

/* --------------------------------------------------------------- sound -- */

#define SOUND_RATE 22050

void sound_init(void);
void sound_play(enum sfx s);
void sound_music(int theme, bool on);   /* theme: enum theme, or -1 for none */
void sound_mix(int16_t *out, size_t frames);    /* mono */

/* ------------------------------------------------------------ selftest -- */

int kovi_selftest(void);

#endif
