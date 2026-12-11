/*
 * rally.c - Paddle Rally for Kovalen: a two-paddle ball game in the Terminal.
 *
 *   rally              play: a menu first (one or two players, and for one
 *                      player a difficulty); then W/S (and, with one
 *                      player, the arrows) move the left paddle, Up/Down
 *                      the right one with two players; Space or Enter
 *                      serves, P pauses, M back to the menu, R plays again
 *                      after a game, Q quits
 *   rally --selftest   check the game's rules without a terminal
 *   rally --help       show this help
 *
 * First to eleven wins. Each side's paddle moves along its own edge of
 * the field; where the ball meets the paddle sets its angle, so the
 * middle sends it back nearly level and the ends send it steeply. It
 * speeds up a little on every return, up to a cap. With one player, the
 * right paddle is a computer opponent whose reaction time, speed and aim
 * follow the chosen difficulty.
 *
 * The game (struct game, game_*) and the menu (struct menu, menu_*) know
 * nothing about the terminal; the self-test drives them directly. The
 * field's size follows the terminal. The ball moves in fixed 1/120 s
 * steps, each less than a cell, one axis at a time, so it never passes
 * through a paddle. The screen is a grid of coloured characters, diffed
 * against what is already shown and written in one go. ASCII only, and
 * foreground colours only (Kovalen's Terminal draws no backgrounds).
 *
 * A terminal reports key presses, not releases, and Kovalen repeats a
 * held key after half a second, so a press moves a paddle two rows.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ----------------------------------------------------------------- the field -- */

#define FIELD_MIN_W   40
#define FIELD_MIN_H   14
#define FIELD_MAX_W   100
#define FIELD_MAX_H   30
#define WIN_SCORE     11
#define PADDLE_H      4          /* cells tall */
#define PADDLE_MARGIN 2          /* columns from the wall */
#define BALL_STEP_S   (1.0 / 120.0)
#define START_SPEED   15.0
#define SPEED_CAP     32.0
#define SPEEDUP       1.04       /* each paddle bounce */
#define PADDLE_STEP   2          /* rows a key press moves a paddle */
#define MAX_ANGLE     1.0        /* radians off level, at the paddle's ends */
/* A character is about twice as tall as it is wide: for the same
 * distance the ball moves half as many rows as columns. So stored vy is
 * in rows/second and cells/second = vy / ASPECT. */
#define ASPECT        0.5
#define MIN_ANGLE     0.12       /* radians off level, at least */
#define TICK_MS       16

/* ------------------------------------------------------------ the AI -- */

/* The three difficulties the one-player game offers. */
struct ai {
    double reaction_s;          /* between looks at the ball */
    int error;                  /* rows of aim error, either way */
    double speed;               /* rows per second the paddle moves */
    bool foresees;              /* aims where the ball will arrive */
};

static const struct ai ai_for[] = {
    [0] = { 0.30, 2, 9.0, false },  /* easy: follows the ball, late */
    [1] = { 0.15, 1, 13.0, true },  /* medium */
    [2] = { 0.10, 1, 18.0, true },  /* hard */
};
#define AI_LEVELS (int)(sizeof ai_for / sizeof ai_for[0])
#define AI_SERVE_S 0.8          /* the computer waits this long, then serves */

/* ------------------------------------------------------------ the game -- */

enum state { SERVING, MOVING, OVER, WON };

struct game {
    int w, h;
    int px[2], py[2];           /* paddle x (column), top y (row) */
    int score[2];               /* 0 = left, 1 = right */
    double x, y, vx, vy;
    int serve_to;               /* 0: ball goes right (left serves), 1: goes left */
    int rally;                  /* bounces since the serve */
    int ai_level;               /* -1: two players, else ai_for[ai_level] */
    int ai_target_row;
    double ai_timer;            /* seconds until the AI looks again */
    double ai_move;             /* rows of movement owed */
    enum state state;
    unsigned rng;
};

static unsigned rng_next(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 16;
}

static double level_speed(const struct game *g)
{
    double s = START_SPEED * pow(SPEEDUP, (double)g->rally);
    return s < SPEED_CAP ? s : SPEED_CAP;
}

static double speed_of(const struct game *g)
{
    return hypot(g->vx, g->vy / ASPECT);
}

static bool paddle_row_ok(const struct game *g, int i, int row)
{
    return row >= 0 && row < g->h && row >= g->py[i] && row < g->py[i] + PADDLE_H;
}

/* Serve: put the ball on the server's paddle, and set its direction. */
static void serve(struct game *g)
{
    g->state = SERVING;
    int side = g->serve_to == 0 ? 0 : 1;
    g->x = g->px[side] + (side == 0 ? 1.5 : -1.5);
    g->y = g->py[side] + PADDLE_H / 2.0;
    g->vx = g->vy = 0;
    g->rally = 0;
    g->ai_timer = AI_SERVE_S;
}

/* `w` and `h` must be the real field size; `ai_level` is -1 for two
 * players, else an index into ai_for. */
static void new_game(struct game *g, int w, int h, int ai_level, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->w = w;
    g->h = h;
    g->ai_level = ai_level;
    g->rng = seed ? seed : 1;
    g->px[0] = PADDLE_MARGIN;
    g->px[1] = g->w - PADDLE_MARGIN - 1;
    g->py[0] = (g->h - PADDLE_H) / 2;
    g->py[1] = (g->h - PADDLE_H) / 2;
    g->ai_target_row = g->h / 2;
    g->ai_timer = 0;
    g->ai_move = 0;
    g->serve_to = (int)(rng_next(g) % 2);
    serve(g);
}

/* Launch the ball on its way (Space, or the AI after a delay). Returns
 * false if not serving. */
static bool launch(struct game *g)
{
    if (g->state != SERVING)
        return false;
    g->state = MOVING;
    double angle = (0.25 + 0.1 * (double)(rng_next(g) % 4)) * ((int)(rng_next(g) % 2) ? 1 : -1);
    g->vx = START_SPEED * cos(angle) * (g->serve_to == 0 ? 1 : -1);
    g->vy = START_SPEED * sin(angle) * ASPECT;
    return true;
}

/* Move a paddle by `direction` rows (negative: up); stops at the field. */
static void move_paddle(struct game *g, int side, int direction)
{
    if (g->state == OVER || g->state == WON)
        return;
    int ny = g->py[side] + direction;
    if (ny < 0)
        ny = 0;
    if (ny > g->h - PADDLE_H)
        ny = g->h - PADDLE_H;
    g->py[side] = ny;
    if (g->state == SERVING && g->serve_to == side) {
        g->y = g->py[side] + PADDLE_H / 2.0;
        g->x = g->px[side] + (side == 0 ? 1.5 : -1.5);
    }
}

/* The computer, run once per ball step. Serving, it waits a moment and
 * serves. In play it looks at the ball every reaction_s (missing by up to
 * `error` rows) while the ball comes its way, and drifts back to the
 * middle while it goes away; it moves at most `speed` rows a second. */
static void ai_tick(struct game *g)
{
    if (g->ai_level < 0 || g->state == OVER || g->state == WON)
        return;
    const struct ai *ai = &ai_for[g->ai_level];
    if (g->state == SERVING) {
        if (g->serve_to == 1 && (g->ai_timer -= BALL_STEP_S) <= 0)
            launch(g);
        return;
    }
    if ((g->ai_timer -= BALL_STEP_S) <= 0) {
        int target;
        if (g->vx > 0) {
            int err = ai->error ? (int)(rng_next(g) % (unsigned)(2 * ai->error + 1)) - ai->error
                                : 0;
            double at = g->y;
            if (ai->foresees) {
                /* Where it will be at the paddle, off the walls. */
                double t = (g->px[1] - g->x) / g->vx;
                double y = g->y + g->vy * (t > 10 ? 10 : t), span = 2.0 * g->h;
                y = fmod(y, span);
                if (y < 0)
                    y += span;
                at = y < g->h ? y : span - y;
            }
            target = (int)floor(at) + err - PADDLE_H / 2;
        } else {
            target = (g->h - PADDLE_H) / 2;
        }
        if (target < 0)
            target = 0;
        if (target > g->h - PADDLE_H)
            target = g->h - PADDLE_H;
        g->ai_target_row = target;
        g->ai_timer = ai->reaction_s;
    }
    if (g->py[1] == g->ai_target_row) {
        g->ai_move = 0;
        return;
    }
    g->ai_move += ai->speed * BALL_STEP_S;
    while (g->ai_move >= 1.0 && g->py[1] != g->ai_target_row) {
        g->ai_move -= 1.0;
        move_paddle(g, 1, g->py[1] < g->ai_target_row ? 1 : -1);
    }
}

/* The ball off a paddle: the hit's place along the paddle sets the angle
 * (level in the middle, steep at the ends); a little faster each time. */
static void bounce(struct game *g, int side)
{
    double centre = g->py[side] + PADDLE_H / 2.0;
    double offset = (g->y - centre) / (PADDLE_H / 2.0);
    offset = offset < -1 ? -1 : offset > 1 ? 1 : offset;
    double angle = offset * MAX_ANGLE;
    if (fabs(angle) < MIN_ANGLE)
        angle = g->vy < 0 ? -MIN_ANGLE : MIN_ANGLE;
    g->rally++;
    double speed = speed_of(g) * SPEEDUP, want = level_speed(g);
    if (speed < want)
        speed = want;
    if (speed > SPEED_CAP)
        speed = SPEED_CAP;
    g->vx = speed * cos(angle) * (side == 0 ? 1 : -1);
    g->vy = speed * sin(angle) * ASPECT;
}

/* One step of the ball. The x move, then the y move, each checked
 * against the cell it would enter. Sub-cell steps mean nothing is
 * skipped over, and the paddle's continuous collision is tested in the
 * x pass. */
static void game_step(struct game *g)
{
    if (g->state != MOVING)
        return;

    /* x */
    double nx = g->x + g->vx * BALL_STEP_S;
    int cy = (int)floor(g->y);
    if (nx < 0) {
        /* The left wall is a goal, not a wall. */
        g->score[1]++;
        g->serve_to = 1;
        if (g->score[1] >= WIN_SCORE)
            g->state = WON;
        else
            serve(g);
        return;
    } else if (nx >= g->w) {
        g->score[0]++;
        g->serve_to = 0;
        if (g->score[0] >= WIN_SCORE)
            g->state = WON;
        else
            serve(g);
        return;
    } else if (g->vx < 0 && (int)floor(nx) == g->px[0] && (int)floor(g->x) > g->px[0] &&
               paddle_row_ok(g, 0, cy)) {
        bounce(g, 0);
        nx = g->x;              /* stay in its cell this step */
    } else if (g->vx > 0 && (int)floor(nx) == g->px[1] && (int)floor(g->x) < g->px[1] &&
               paddle_row_ok(g, 1, cy)) {
        bounce(g, 1);
        nx = g->x;
    }
    g->x = nx;

    /* y */
    double ny = g->y + g->vy * BALL_STEP_S;
    if (ny < 0) {
        ny = -ny;
        g->vy = fabs(g->vy);
    } else if (ny >= g->h) {
        ny = 2 * g->h - ny - 1e-9;
        g->vy = -fabs(g->vy);
    }
    g->y = ny;

    /* Safety cap on the speed (level_speed caps the bounce-driven growth,
     * this catches a manual edit in the selftest). */
    double s = speed_of(g);
    if (s > SPEED_CAP) {
        g->vx *= SPEED_CAP / s;
        g->vy *= SPEED_CAP / s;
    }
}

/* ----------------------------------------------------------- the layout -- */

struct layout {
    int field_w, field_h;
};

static bool layout_for(int cols, int rows, struct layout *out)
{
    int w = cols;
    int h = rows - 4;               /* HUD, two walls, message */
    if (w > FIELD_MAX_W)
        w = FIELD_MAX_W;
    if (h > FIELD_MAX_H)
        h = FIELD_MAX_H;
    if (w < FIELD_MIN_W || h < FIELD_MIN_H)
        return false;
    out->field_w = w;
    out->field_h = h;
    return true;
}

/* ------------------------------------------------------------- the menu -- */

#define MENU_ITEMS 2            /* two players, one player */

enum menu_mode { MENU_PLAYERS, MENU_LEVEL };

struct menu {
    enum menu_mode mode;
    int sel;                    /* 0..MENU_ITEMS-1 */
    int level_sel;              /* 0..AI_LEVELS-1 */
    char message[80];
};

enum key { K_NONE, K_UP, K_LEFT, K_DOWN, K_RIGHT, K_PRESS, K_PAUSE, K_QUIT,
           K_AGAIN, K_P1_UP, K_P1_DOWN, K_ESC, K_DIGIT, K_MENU };

struct keypress {
    enum key k;
    char ch;
};

static void menu_init(struct menu *m)
{
    memset(m, 0, sizeof *m);
    m->mode = MENU_PLAYERS;
    m->sel = 1;                 /* one player */
    m->level_sel = 1;           /* medium */
}

/* Returns 1 when a game is chosen (*ai_level: -1 for two players, else
 * 0..AI_LEVELS-1), -1 to quit, 0 otherwise. */
static int menu_key(struct menu *m, struct keypress kp, int *ai_level)
{
    if (m->mode == MENU_PLAYERS) {
        switch (kp.k) {
        case K_UP:   m->sel = (m->sel + MENU_ITEMS - 1) % MENU_ITEMS; return 0;
        case K_DOWN: m->sel = (m->sel + 1) % MENU_ITEMS; return 0;
        case K_QUIT: case K_ESC: return -1;
        case K_PRESS: break;
        case K_DIGIT:
            if (kp.ch < '1' || kp.ch > '0' + MENU_ITEMS) {
                snprintf(m->message, sizeof m->message, "Press 1 or 2");
                return 0;
            }
            m->sel = kp.ch - '1';
            break;
        default: return 0;
        }
        m->message[0] = '\0';
        if (m->sel == 0) {
            *ai_level = -1;
            return 1;
        }
        m->mode = MENU_LEVEL;
        return 0;
    }
    switch (kp.k) {
    case K_UP:   m->level_sel = (m->level_sel + AI_LEVELS - 1) % AI_LEVELS; return 0;
    case K_DOWN: m->level_sel = (m->level_sel + 1) % AI_LEVELS; return 0;
    case K_ESC:  m->mode = MENU_PLAYERS; return 0;
    case K_QUIT: return -1;
    case K_DIGIT:
        if (kp.ch < '1' || kp.ch > '0' + AI_LEVELS) {
            snprintf(m->message, sizeof m->message, "Press 1, 2 or 3");
            return 0;
        }
        m->level_sel = kp.ch - '1';
        /* fall through */
    case K_PRESS:
        m->message[0] = '\0';
        *ai_level = m->level_sel;
        return 1;
    default:
        return 0;
    }
}

static int menu_lines(const struct menu *m, char lines[][96], int max)
{
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(lines[n++], 96, __VA_ARGS__); } while (0)
    LINE("\x1b[1;93mPADDLE RALLY\x1b[0m");
    LINE("%s", "");
    if (m->mode == MENU_PLAYERS) {
        LINE("How many players?");
        LINE("%s", "");
        static const char *const labels[MENU_ITEMS] = { "Two players (W/S and Up/Down)",
                                                        "One player (vs the computer)" };
        for (int i = 0; i < MENU_ITEMS; i++) {
            bool on = i == m->sel;
            LINE("  %s%d  %s%s", on ? "\x1b[1;96m> " : "  ", i + 1, labels[i],
                 on ? " \x1b[0m" : "");
        }
        LINE("%s", "");
        LINE("  \x1b[1;91m%s\x1b[0m", m->message);
        LINE("%s", "");
        LINE("\x1b[90mArrows choose  Enter start  Q quit\x1b[0m");
    } else {
        LINE("How hard should the computer be?");
        LINE("%s", "");
        static const char *const labels[AI_LEVELS] = { "Easy", "Medium", "Hard" };
        for (int i = 0; i < AI_LEVELS; i++) {
            bool on = i == m->level_sel;
            LINE("  %s%d  %s%s", on ? "\x1b[1;96m> " : "  ", i + 1, labels[i],
                 on ? " \x1b[0m" : "");
        }
        LINE("%s", "");
        LINE("  \x1b[1;91m%s\x1b[0m", m->message);
        LINE("%s", "");
        LINE("\x1b[90mArrows choose  Enter start  Esc back\x1b[0m");
    }
#undef LINE
    return n;
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_WALL, C_P1, C_P2, C_BALL, C_TEXT, C_HUD, C_COUNT };

static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",
    [C_WALL] = "\x1b[0;90m",
    [C_P1] = "\x1b[0;1;96m",
    [C_P2] = "\x1b[0;1;95m",
    [C_BALL] = "\x1b[0;1;93m",
    [C_TEXT] = "\x1b[0;1;97m",
    [C_HUD] = "\x1b[0;1;96m",
};

struct cell {
    char ch;
    unsigned char colour;
};

/* HUD row 0, wall row 1, field rows 2..h+1, wall row h+2, message row
 * h+3. */
#define SCREEN_W FIELD_MAX_W
#define SCREEN_H (FIELD_MAX_H + 4)

static struct cell screen[SCREEN_H][SCREEN_W];
static struct cell shown[SCREEN_H][SCREEN_W];
static char hud_shown[160], message_shown[160];

static void put_field(int x, int y, char ch, enum colour colour)
{
    if (x >= 0 && y >= 0 && x < FIELD_MAX_W && y < FIELD_MAX_H)
        screen[y + 2][x] = (struct cell){ ch, (unsigned char)colour };
}

static void build_frame(const struct game *g, bool paused)
{
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
            screen[y][x] = (struct cell){ ' ', C_NONE };
    for (int x = 0; x < g->w; x++) {
        screen[1][x] = (struct cell){ '=', C_WALL };
        screen[g->h + 2][x] = (struct cell){ '=', C_WALL };
    }
    int mid = g->w / 2;
    for (int y = 0; y < g->h; y++)
        put_field(mid, y, y % 2 == 0 ? ':' : ' ', C_WALL);
    for (int i = 0; i < PADDLE_H; i++) {
        put_field(g->px[0], g->py[0] + i, '|', C_P1);
        put_field(g->px[1], g->py[1] + i, '|', C_P2);
    }
    if (g->state == SERVING || g->state == MOVING)
        put_field((int)floor(g->x), (int)floor(g->y), 'O', C_BALL);
    (void)paused;
}

static void hud_line(const struct game *g, char *out, size_t size)
{
    if (g->ai_level >= 0)
        snprintf(out, size, "YOU %2d - %-2d COMPUTER   (to %d)", g->score[0], g->score[1],
                 WIN_SCORE);
    else
        snprintf(out, size, "LEFT %2d - %-2d RIGHT   (to %d)", g->score[0], g->score[1],
                 WIN_SCORE);
}

/* Each fits the narrowest field (FIELD_MIN_W) once its colour codes are
 * left out. */
static void message_line(const struct game *g, bool paused, char *out, size_t size)
{
    if (g->state == WON) {
        const char *who = g->ai_level >= 0 ? (g->score[0] >= WIN_SCORE ? "YOU WIN!" : "COMPUTER WINS")
                                           : (g->score[0] >= WIN_SCORE ? "LEFT WINS!" : "RIGHT WINS!");
        snprintf(out, size, "\x1b[1;92m%s\x1b[0m  R again  M menu  Q quit", who);
    } else if (paused) {
        snprintf(out, size, "\x1b[1;93mPAUSED\x1b[0m  P carry on  M menu  Q quit");
    } else if (g->state == SERVING && (g->ai_level < 0 || g->serve_to == 0)) {
        snprintf(out, size, "Space: serve   P pause   Q quit");
    } else if (g->ai_level >= 0) {
        snprintf(out, size, "W/S or arrows move  P pause  Q quit");
    } else {
        snprintf(out, size, "W/S and Up/Down move  P pause  Q quit");
    }
}

/* What a line takes on the screen: its colour codes take none. */
static size_t visible_length(const char *s)
{
    size_t n = 0;
    for (; *s; s++) {
        if (*s == '\x1b') {
            while (*s && *s != 'm')
                s++;
            if (!*s)
                break;
            continue;
        }
        n++;
    }
    return n;
}

static void show_frame(const struct game *g, bool paused)
{
    static char out[SCREEN_W * SCREEN_H * 24 + 512];
    size_t n = 0;

    char line[sizeof message_shown];
    hud_line(g, line, sizeof line);
    if (strcmp(line, hud_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n,
                              "\x1b[1;1H\x1b[0;1;96m%s\x1b[0m\x1b[K", line);
        strcpy(hud_shown, line);
    }
    message_line(g, paused, line, sizeof line);
    if (strcmp(line, message_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n,
                              "\x1b[%d;1H\x1b[0m%s\x1b[K", g->h + 4, line);
        strcpy(message_shown, line);
    }

    int last = -1, cx = -1, cy = -1;
    for (int y = 1; y <= g->h + 2; y++)
        for (int x = 0; x < g->w; x++) {
            struct cell c = screen[y][x];
            if (c.ch == shown[y][x].ch && c.colour == shown[y][x].colour)
                continue;
            shown[y][x] = c;
            if (x != cx || y != cy)
                n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[%d;%dH", y + 1, x + 1);
            if (c.colour != last) {
                n += (size_t)snprintf(out + n, sizeof out - n, "%s", colour_code[c.colour]);
                last = c.colour;
            }
            out[n++] = c.ch;
            cx = x + 1;
            cy = y;
        }
    if (n) {
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[0m");
        fwrite(out, 1, n, stdout);
        fflush(stdout);
    }
}

static void clear_screen(void)
{
    memset(shown, 0, sizeof shown);
    hud_shown[0] = message_shown[0] = '\0';
    printf("\x1b[0m\x1b[2J");
    fflush(stdout);
}

static void show_menu(const struct menu *m)
{
    char lines[20][96];
    int n = menu_lines(m, lines, 20);
    for (int i = 0; i < n; i++)
        printf("\x1b[%d;1H%s\x1b[0m\x1b[K", i + 1, lines[i]);
    printf("\x1b[%d;1H\x1b[J", n + 1);
    fflush(stdout);
}

/* -------------------------------------------------------- terminal I/O -- */

static struct termios saved;
static bool raw;

static void restore_terminal(void)
{
    if (raw) {
        tcsetattr(0, TCSAFLUSH, &saved);
        raw = false;
        printf("\x1b[0m\x1b[2J\x1b[1;1H\x1b[?25h");
        fflush(stdout);
    }
}

static void on_signal(int sig)
{
    restore_terminal();
    signal(sig, SIG_DFL);
    raise(sig);
}

static bool raw_terminal(void)
{
    if (tcgetattr(0, &saved) != 0)
        return false;
    struct termios t = saved;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t) != 0)
        return false;
    raw = true;
    atexit(restore_terminal);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("\x1b[?25l");
    return true;
}

static int read_keys(struct keypress *keys, int max)
{
    unsigned char buf[64];
    ssize_t got = read(0, buf, sizeof buf);
    int count = 0;
    for (ssize_t i = 0; i < got && count < max; i++) {
        struct keypress kp = { K_NONE, 0 };
        if (buf[i] == 0x1b && i + 2 < got && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            switch (buf[i + 2]) {
            case 'A': kp.k = K_UP; break;
            case 'B': kp.k = K_DOWN; break;
            case 'C': kp.k = K_RIGHT; break;
            case 'D': kp.k = K_LEFT; break;
            }
            i += 2;
        } else {
            switch (buf[i]) {
            case 'w': case 'W': kp.k = K_P1_UP; break;
            case 's': case 'S': kp.k = K_P1_DOWN; break;
            case 'a': case 'A': kp.k = K_LEFT; break;
            case 'd': case 'D': kp.k = K_RIGHT; break;
            case ' ': case '\r': case '\n': kp.k = K_PRESS; break;
            case 'm': case 'M': kp.k = K_MENU; break;
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                kp.k = K_DIGIT;
                kp.ch = (char)buf[i];
                break;
            case 'p': case 'P': kp.k = K_PAUSE; break;
            case 'q': case 'Q': kp.k = K_QUIT; break;
            case 'r': case 'R': kp.k = K_AGAIN; break;
            case 0x1b: kp.k = K_ESC; break;
            }
        }
        if (kp.k != K_NONE)
            keys[count++] = kp;
    }
    return count;
}

static void nap_ms(int ms)
{
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&t, &t) != 0 && errno == EINTR)
        ;
}

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static unsigned fresh_seed(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    unsigned s = (unsigned)time(NULL) ^ (unsigned)getpid() ^ (unsigned)t.tv_nsec;
    return s ? s : 1;
}

/* ------------------------------------------------------------- playing -- */

static int play(void)
{
    struct winsize ws = { 0 };
    int cols = 80, rows = 25;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    struct layout l;
    if (!layout_for(cols, rows, &l)) {
        fprintf(stderr,
                "rally: the terminal is too small (%dx%d; a field of %dx%d plus four rows "
                "is needed)\n",
                cols, rows, FIELD_MIN_W, FIELD_MIN_H);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "rally: it plays in a terminal (try: run rally)\n");
        return 1;
    }

    static struct game g;
    static struct menu m;
    bool quit = false, in_menu = true, paused = false;
    menu_init(&m);
    clear_screen();
    show_menu(&m);

    unsigned seed = fresh_seed();
    double then = now_s(), owed = 0;
    while (!quit) {
        struct keypress keys[32];
        int n = read_keys(keys, 32);
        for (int i = 0; i < n && !quit; i++) {
            if (in_menu) {
                int level = 0;
                int r = menu_key(&m, keys[i], &level);
                if (r == 0)
                    show_menu(&m);
                if (r < 0) {
                    quit = true;
                } else if (r > 0) {
                    new_game(&g, l.field_w, l.field_h, level, seed);
                    in_menu = false;
                    paused = false;
                    clear_screen();
                }
                continue;
            }
            switch (keys[i].k) {
            case K_QUIT:    quit = true; break;
            case K_PAUSE:
                if (g.state == SERVING || g.state == MOVING)
                    paused = !paused;
                break;
            case K_MENU:
                in_menu = true;
                menu_init(&m);
                clear_screen();
                show_menu(&m);
                break;
            case K_AGAIN:
                if (g.state == OVER || g.state == WON) {
                    new_game(&g, g.w, g.h, g.ai_level, fresh_seed());
                    paused = false;
                }
                break;
            case K_P1_UP:   if (!paused) move_paddle(&g, 0, -PADDLE_STEP); break;
            case K_P1_DOWN: if (!paused) move_paddle(&g, 0, PADDLE_STEP); break;
            case K_UP:
            case K_DOWN:
                /* Two players: the right paddle. One: the player's. */
                if (!paused)
                    move_paddle(&g, g.ai_level < 0 ? 1 : 0,
                                keys[i].k == K_UP ? -PADDLE_STEP : PADDLE_STEP);
                break;
            case K_PRESS:
                /* The computer serves its own. */
                if (!paused && (g.ai_level < 0 || g.serve_to == 0))
                    launch(&g);
                break;
            default: break;
            }
        }

        double now = now_s(), dt = now - then;
        then = now;
        if (dt > 0.1)
            dt = 0.1;
        if (in_menu || paused) {
            owed = 0;
        } else {
            for (owed += dt; owed >= BALL_STEP_S; owed -= BALL_STEP_S) {
                ai_tick(&g);
                game_step(&g);
            }
        }

        if (!in_menu) {
            build_frame(&g, paused);
            show_frame(&g, paused);
        }
        nap_ms(TICK_MS);
    }

    restore_terminal();
    printf("Thanks for playing Paddle Rally.\n");
    return 0;
}

/* ------------------------------------------------------------ selftest -- */

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("rally selftest: FAILED: %s (%s, line %d)\n", what,              \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

#define RUN_UNTIL(g, done, max)                                                  \
    for (int _i = 0; _i < (max) && !(done) && (g)->state == MOVING; _i++)        \
        game_step(g)

static struct keypress key(enum key k)
{
    return (struct keypress){ k, 0 };
}

static void standard_game(struct game *g, int ai_level, unsigned seed)
{
    new_game(g, 40, 16, ai_level, seed);
}

/* A perfect paddle: put it where the ball will be. */
static void perfect_paddle(struct game *g, int side)
{
    int want = (int)floor(g->y) - PADDLE_H / 2;
    g->py[side] = want < 0 ? 0 : want > g->h - PADDLE_H ? g->h - PADDLE_H : want;
}

static int selftest(void)
{
    static struct game g;

    /* the field negotiates with the terminal */
    {
        struct layout l;
        CHECK(layout_for(50, 20, &l) && l.field_w == 50 && l.field_h == 16,
              "a 50x20 terminal gives a 50x16 field (and the score, walls and message)");
        CHECK(!layout_for(20, 10, &l), "a 20x10 terminal is too small");
        CHECK(layout_for(200, 100, &l) && l.field_w == FIELD_MAX_W && l.field_h == FIELD_MAX_H,
              "a huge terminal is capped at the maximum field");
    }

    /* new game */
    {
        standard_game(&g, -1, 1);
        CHECK(g.state == SERVING && g.score[0] == 0 && g.score[1] == 0,
              "a new game starts at 0-0, serving");
        CHECK(g.py[0] == (g.h - PADDLE_H) / 2 && g.py[1] == (g.h - PADDLE_H) / 2,
              "both paddles start centred");
        CHECK(g.px[0] == PADDLE_MARGIN && g.px[1] == g.w - PADDLE_MARGIN - 1,
              "the paddles are PADDLE_MARGIN columns from their walls");
        CHECK(g.serve_to == 0 || g.serve_to == 1, "the serve goes to one side");
    }

    /* paddles stop at the field's edges */
    {
        standard_game(&g, -1, 2);
        for (int i = 0; i < 100; i++)
            move_paddle(&g, 0, -1);
        CHECK(g.py[0] == 0, "a paddle stops at the top of the field");
        for (int i = 0; i < 100; i++)
            move_paddle(&g, 0, 1);
        CHECK(g.py[0] == g.h - PADDLE_H, "and at the bottom");
    }

    /* launch sends the ball toward the server's opponent */
    {
        standard_game(&g, -1, 3);
        g.serve_to = 0;
        CHECK(launch(&g) && g.state == MOVING && g.vx > 0,
              "when the left serves, the ball goes right");
        standard_game(&g, -1, 4);
        g.serve_to = 1;
        CHECK(launch(&g) && g.vx < 0, "and when the right serves, it goes left");
    }

    /* the ball reflects off the top and bottom walls */
    {
        standard_game(&g, -1, 5);
        g.state = MOVING;
        g.x = g.w / 2;
        g.y = 0.2;
        g.vx = 0;
        g.vy = -10;
        RUN_UNTIL(&g, g.vy > 0, 100);
        CHECK(g.vy > 0 && g.y >= 0, "the top wall turns the ball back");
        g.y = g.h - 0.2;
        g.vx = 0;
        g.vy = 10;
        RUN_UNTIL(&g, g.vy < 0, 100);
        CHECK(g.vy < 0 && g.y < g.h, "and so does the bottom");
    }

    /* the paddle maps hit position to outgoing direction */
    {
        bool upper_up = true, lower_down = true, never_flat = true, middle_level = false;
        double middle_slope = 9, end_slope = 0;
        for (int at = 0; at < PADDLE_H; at++) {
            standard_game(&g, -1, 6);
            g.state = MOVING;
            g.px[0] = 2;
            g.py[0] = 6;
            g.x = g.px[0] + 1.5;
            g.y = g.py[0] + at + 0.5;
            g.vx = -10;
            g.vy = 0;
            RUN_UNTIL(&g, g.vx > 0, 500);
            if (at < PADDLE_H / 2 && g.vy >= 0)
                upper_up = false;           /* upper half should send it up */
            if (at >= PADDLE_H / 2 && g.vy <= 0)
                lower_down = false;         /* lower half should send it down */
            double slope = fabs(g.vy / ASPECT / g.vx);
            if (g.vx <= 0 || slope < tan(MIN_ANGLE) - 1e-9)
                never_flat = false;
            if (at == PADDLE_H / 2 - 1 || at == PADDLE_H / 2)
                middle_slope = slope < middle_slope ? slope : middle_slope;
            if (at == 0)
                end_slope = slope;
        }
        middle_level = middle_slope < 0.6 && end_slope > middle_slope * 2;
        CHECK(upper_up && lower_down,
              "the paddle's upper half sends the ball up, the lower half down");
        CHECK(middle_level, "the middle sends it back nearly level, the ends steeply");
        CHECK(never_flat, "and never perfectly level");

        standard_game(&g, -1, 6);
        g.state = MOVING;
        g.py[0] = 6;
        g.x = g.px[0] + 1.5;
        g.y = 7.5;
        g.vx = -START_SPEED;
        g.vy = 0;
        RUN_UNTIL(&g, g.vx > 0, 500);
        CHECK(speed_of(&g) > START_SPEED * 1.03, "each return is a little faster");
        g.vx = SPEED_CAP * 2;
        g.vy = 0;
        game_step(&g);
        CHECK(speed_of(&g) <= SPEED_CAP + 1e-9, "up to a cap");
    }

    /* the ball never sits in a paddle, nor leaves the field, in a normal rally */
    {
        bool sane = true;
        standard_game(&g, -1, 7);
        g.state = MOVING;
        g.x = 10;
        g.y = 5;
        g.vx = 3;
        g.vy = 1;
        for (int i = 0; i < 200000 && sane; i++) {
            game_step(&g);
            int bx = (int)floor(g.x), by = (int)floor(g.y);
            if (g.state != MOVING)
                break;
            if (bx == g.px[0] && by >= g.py[0] && by < g.py[0] + PADDLE_H)
                sane = false;
            if (bx == g.px[1] && by >= g.py[1] && by < g.py[1] + PADDLE_H)
                sane = false;
            if (bx < 0 || bx >= g.w || by < 0 || by >= g.h)
                sane = false;
        }
        CHECK(sane, "the ball never sits in a paddle, nor leaves the field");
    }

    /* a point goes to the right player and the game ends at WIN_SCORE */
    {
        standard_game(&g, -1, 8);
        g.state = MOVING;
        g.x = 0.5;
        g.y = g.h / 2.0;
        g.vx = -10;
        g.vy = 0;
        RUN_UNTIL(&g, false, 200);
        CHECK(g.score[1] == 1 && g.state == SERVING,
              "the ball off the left wall gives the right player a point");
        standard_game(&g, -1, 9);
        g.score[0] = WIN_SCORE - 1;
        g.state = MOVING;
        g.x = g.w - 0.5;
        g.y = g.h / 2.0;
        g.vx = 10;
        g.vy = 0;
        RUN_UNTIL(&g, false, 200);
        CHECK(g.score[0] == WIN_SCORE && g.state == WON, "the eleventh point wins");
    }

    /* the computer */
    {
        standard_game(&g, 2, 11);   /* hard */
        g.state = MOVING;
        g.x = g.w - 10;
        g.y = 3.4;
        g.vx = 1e-9;                /* coming its way, barely moving */
        g.vy = 0;
        g.py[1] = g.h - PADDLE_H;
        g.ai_timer = 0;
        int before = g.py[1];
        for (int i = 0; i < 6; i++)
            ai_tick(&g);
        CHECK(before - g.py[1] <= 2, "the computer's paddle moves at its own speed, not at once");
        for (int i = 0; i < 240; i++)
            ai_tick(&g);
        int want = (int)floor(3.4) - PADDLE_H / 2;
        want = want < 0 ? 0 : want;
        CHECK(abs(g.py[1] - want) <= ai_for[2].error, "the hard computer meets the ball");

        standard_game(&g, 1, 12);
        g.state = MOVING;
        g.vx = -10;                 /* going away */
        g.vy = 0;
        g.py[1] = 0;
        g.ai_timer = 0;
        for (int i = 0; i < 240; i++) {
            g.x = g.w / 2.0;
            ai_tick(&g);
        }
        CHECK(g.py[1] == (g.h - PADDLE_H) / 2, "while the ball goes away, it drifts to the middle");

        standard_game(&g, 0, 12);
        g.state = MOVING;
        g.y = 6.5;
        g.vx = 1e-9;
        g.vy = 0;
        bool ever_off = false;
        for (int i = 0; i < 2000; i++) {
            g.x = g.w - 10;
            ai_tick(&g);
            if (g.py[1] != (int)floor(g.y) - PADDLE_H / 2 && g.py[1] != 0 &&
                g.py[1] != g.h - PADDLE_H)
                ever_off = true;
        }
        CHECK(ever_off, "the easy computer's aim sometimes misses");

        standard_game(&g, 1, 13);
        g.serve_to = 1;
        serve(&g);
        for (int i = 0; i < (int)(0.5 / BALL_STEP_S); i++)
            ai_tick(&g);
        bool waited = g.state == SERVING;
        for (int i = 0; i < (int)(0.5 / BALL_STEP_S); i++)
            ai_tick(&g);
        CHECK(waited && g.state == MOVING && g.vx < 0, "the computer serves after a moment");

        /* Who wins over many points, by difficulty, against a slow
         * player that only follows the ball at 6 rows a second. */
        int points_won[AI_LEVELS];
        for (int level = 0; level < AI_LEVELS; level++) {
            standard_game(&g, level, 100 + (unsigned)level);
            points_won[level] = 0;
            double owed = 0;
            for (long i = 0; i < 120L * 60 * 6 && g.state != WON; i++) {
                if (g.state == SERVING && g.serve_to == 0)
                    launch(&g);
                ai_tick(&g);
                owed += 6.0 * BALL_STEP_S;
                if (owed >= 1) {
                    owed -= 1;
                    int target = (int)floor(g.y) - PADDLE_H / 2;
                    if (g.py[0] != target)
                        move_paddle(&g, 0, g.py[0] < target ? 1 : -1);
                }
                game_step(&g);
            }
            points_won[level] = g.score[0];
            printf("     (a slow player against level %d: %d - %d)\n", level + 1, g.score[0],
                   g.score[1]);
        }
        CHECK(points_won[0] >= points_won[2], "the easy computer gives away more points than the hard");
        CHECK(points_won[0] > 0, "the easy computer can be beaten at times");
    }

    /* two perfect paddles: neither side can score, so the game never ends */
    {
        standard_game(&g, -1, 13);
        for (int i = 0; i < 200000 && g.state != WON; i++) {
            if (g.state == SERVING) {
                perfect_paddle(&g, 0);
                perfect_paddle(&g, 1);
                launch(&g);
                continue;
            }
            perfect_paddle(&g, 0);
            perfect_paddle(&g, 1);
            game_step(&g);
        }
        CHECK(g.state != WON, "200000 steps with two perfect paddles: nobody scores");
    }

    /* menu */
    {
        struct menu m;
        int level = -1;
        menu_init(&m);
        CHECK(m.mode == MENU_PLAYERS && m.sel == 1, "the menu starts on one player");
        menu_key(&m, key(K_UP), &level);
        CHECK(m.sel == 0, "Up picks two players");
        CHECK(menu_key(&m, key(K_PRESS), &level) == 1 && level == -1,
              "Enter on two players starts a two-player game");
        menu_init(&m);
        menu_key(&m, key(K_DOWN), &level);      /* sel = 0, wrap */
        CHECK(m.sel == 0, "Down wraps from one player to two players");
        menu_key(&m, key(K_DOWN), &level);      /* sel = 1, one player */
        CHECK(menu_key(&m, key(K_PRESS), &level) == 0 && m.mode == MENU_LEVEL,
              "Enter on one player asks for a difficulty");
        CHECK(menu_key(&m, key(K_UP), &level) == 0 && m.level_sel == 0,
              "Up in the difficulty list picks easy");
        CHECK(menu_key(&m, key(K_PRESS), &level) == 1 && level == 0,
              "Enter starts an easy game");
        menu_init(&m);
        CHECK(menu_key(&m, key(K_QUIT), &level) == -1, "Q in the menu quits");
        menu_init(&m);
        struct keypress two = { K_DIGIT, '1' };
        CHECK(menu_key(&m, two, &level) == 1 && level == -1, "1 picks two players at once");
        menu_init(&m);
        struct keypress bad = { K_DIGIT, '7' };
        CHECK(menu_key(&m, bad, &level) == 0 && m.message[0] != '\0',
              "a wrong number is refused, with a note");
        struct keypress one = { K_DIGIT, '2' }, hard = { K_DIGIT, '3' };
        CHECK(menu_key(&m, one, &level) == 0 && m.mode == MENU_LEVEL && m.message[0] == '\0',
              "2 picks one player, and asks how hard");
        CHECK(menu_key(&m, key(K_ESC), &level) == 0 && m.mode == MENU_PLAYERS, "Esc goes back");
        menu_key(&m, one, &level);
        CHECK(menu_key(&m, hard, &level) == 1 && level == 2, "3 starts a hard game");
    }

    /* renderer */
    {
        standard_game(&g, -1, 14);
        g.py[0] = 4;
        g.py[1] = 6;
        g.x = 20.5;
        g.y = 8.5;
        g.state = MOVING;
        build_frame(&g, false);
        CHECK(screen[2 + 4][g.px[0]].ch == '|' && screen[2 + 8][g.px[0]].ch == ' ',
              "the left paddle is drawn where it is");
        CHECK(screen[2 + 6][g.px[1]].ch == '|', "the right paddle is drawn where it is");
        CHECK(screen[2 + 8][20].ch == 'O', "the ball is drawn where it is");
        CHECK(screen[2 + 0][g.w / 2].ch == ':' && screen[2 + 1][g.w / 2].ch == ' ',
              "the centre line is drawn");
        CHECK(screen[1][0].ch == '=' && screen[g.h + 2][g.w - 1].ch == '=',
              "the top and bottom walls are drawn");
    }

    /* visible lines fit */
    {
        bool fit = true;
        char line[sizeof hud_shown];
        for (int players = 0; players < 2; players++)
            for (int state = 0; state < 4; state++)
                for (int paused = 0; paused < 2; paused++)
                    for (int serve_to = 0; serve_to < 2; serve_to++) {
                        standard_game(&g, players ? 1 : -1, 15);
                        g.state = (enum state)state;
                        g.serve_to = serve_to;
                        g.score[0] = WIN_SCORE;
                        g.score[1] = 10;
                        hud_line(&g, line, sizeof line);
                        if (visible_length(line) > FIELD_MIN_W)
                            fit = false;
                        message_line(&g, paused, line, sizeof line);
                        if (visible_length(line) > FIELD_MIN_W) {
                            printf("     too long: %s\n", line);
                            fit = false;
                        }
                    }
        CHECK(fit, "every score and message line fits the narrowest field");
        struct menu m;
        menu_init(&m);
        char lines[20][96];
        bool menu_fits = true;
        for (int mode = 0; mode < 2; mode++) {
            m.mode = (enum menu_mode)mode;
            snprintf(m.message, sizeof m.message, "Press 1, 2 or 3");
            int n = menu_lines(&m, lines, 20);
            for (int i = 0; i < n; i++)
                if (visible_length(lines[i]) > FIELD_MIN_W) {
                    printf("     too long: %s\n", lines[i]);
                    menu_fits = false;
                }
            if (n + 1 > FIELD_MIN_H + 4)
                menu_fits = false;
        }
        CHECK(menu_fits, "the menu fits the smallest terminal");
    }

    /* keys */
    {
        int pipefd[2];
        if (pipe(pipefd) == 0) {
            static const char typed[] = "\x1b[A\x1b[Bwasd prq\r2m";
            bool written = write(pipefd[1], typed, sizeof typed - 1) == (ssize_t)(sizeof typed - 1);
            close(pipefd[1]);
            int saved_stdin = dup(0);
            dup2(pipefd[0], 0);
            struct keypress keys[16];
            int n = read_keys(keys, 16);
            dup2(saved_stdin, 0);
            close(saved_stdin);
            close(pipefd[0]);
            static const enum key want[] = { K_UP, K_DOWN, K_P1_UP, K_LEFT, K_P1_DOWN, K_RIGHT,
                                             K_PRESS, K_PAUSE, K_AGAIN, K_QUIT, K_PRESS,
                                             K_DIGIT, K_MENU };
            bool same = written && n == (int)(sizeof want / sizeof want[0]);
            for (int i = 0; same && i < n; i++)
                same = keys[i].k == want[i];
            CHECK(same && keys[11].ch == '2',
                  "arrows, W/S, A/D, Space, P, R, Q, Enter, digits and M are read as keys");
        } else {
            CHECK(false, "a pipe for the key check");
        }
    }

    if (failures) {
        printf("rally selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("rally selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: rally              play (a menu first; then W/S, or the arrows\n"
               "                          with one player, move your paddle; with two,\n"
               "                          Up/Down move the right one. Space or Enter\n"
               "                          serves, P pauses, M menu, R again, Q quits)\n"
               "       rally --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: rally [--selftest | --help]\n");
        return 2;
    }
    return play();
}
