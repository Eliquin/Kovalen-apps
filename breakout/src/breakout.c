/*
 * breakout.c - Breakout in the Terminal.
 *
 *   breakout              play: arrows or A/D (H/L) move the paddle, Space
 *                         launches the ball, P pauses, Q quits, R plays again
 *   breakout --selftest   check the game's rules (the app test runs this)
 *
 * Six rows of twelve bricks; on every third level the middle ones are
 * strong (magenta: 15 points for the first hit, 25 for the second), on
 * even levels the top row has gaps. Bricks are 25 points. Three lives;
 * clear ten levels to win. Where the ball meets the paddle sets its angle.
 *
 * The game (struct game, game_*) knows nothing about the terminal, so the
 * self-test drives it directly. One terminal column is one cell of the
 * field and what is drawn is exactly what the ball hits. The ball moves in
 * fixed 1/120 s steps, each less than a cell, one axis at a time, so it
 * never passes through a brick or bounces twice off the same one. A
 * character is about twice as tall as it is wide, so the ball moves half
 * as many rows as columns for the same distance. Only the cells that
 * change are sent to the terminal; ASCII only.
 */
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

#define FIELD_W     50
#define FIELD_H     20
#define BRICK_ROWS   6
#define BRICK_COLS  12
#define BRICK_W      4
#define BRICK_LEFT   1          /* the first brick's column */
#define BRICK_TOP    2          /* the first brick's row */
#define PADDLE_W     7
#define PADDLE_Y    (FIELD_H - 2)
#define PADDLE_STEP  2
#define START_LIVES  3
#define LAST_LEVEL  10
#define STEP_S      (1.0 / 120.0)
#define TICK_MS     16
#define ASPECT       0.5        /* rows per column for the same distance */
#define MIN_ANGLE    0.15       /* radians off vertical, at least */

enum state { SERVING, MOVING, OVER, WON };

struct game {
    unsigned char brick[BRICK_ROWS][BRICK_COLS];    /* hits left: 0, 1 or 2 */
    int remaining;
    double x, y, vx, vy;            /* the ball, in cells and cells a second */
    int paddle;                     /* the paddle's left column */
    int score, lives, level;
    enum state state;
};

static double level_speed(int level)
{
    return 13.0 + level * 0.7;
}

/* The brick at cell (x, y), or false; *row and *col say which. */
static bool brick_at(const struct game *g, int x, int y, int *row, int *col)
{
    int r = y - BRICK_TOP, dx = x - BRICK_LEFT;
    if (r < 0 || r >= BRICK_ROWS || dx < 0 || dx >= BRICK_COLS * BRICK_W)
        return false;
    int c = dx / BRICK_W;
    if (!g->brick[r][c])
        return false;
    *row = r;
    *col = c;
    return true;
}

static void serve(struct game *g)
{
    g->state = SERVING;
    g->x = g->paddle + PADDLE_W / 2 + 0.5;
    g->y = PADDLE_Y - 0.5;
    g->vx = g->vy = 0;
}

static void new_level(struct game *g)
{
    g->remaining = 0;
    for (int r = 0; r < BRICK_ROWS; r++)
        for (int c = 0; c < BRICK_COLS; c++) {
            int hits = 1;
            if (g->level % 2 == 0 && r == 0 && c % 2 == 1)
                hits = 0;                           /* gaps on even levels */
            else if (g->level % 3 == 0 && r >= 2 && c >= 3 && c <= 8)
                hits = 2;                           /* strong ones every third */
            g->brick[r][c] = (unsigned char)hits;
            g->remaining += hits > 0;
        }
    serve(g);
}

static void game_start(struct game *g)
{
    memset(g, 0, sizeof *g);
    g->lives = START_LIVES;
    g->level = 1;
    g->paddle = (FIELD_W - PADDLE_W) / 2;
    new_level(g);
}

static void game_move(struct game *g, int direction)
{
    if (g->state != SERVING && g->state != MOVING)
        return;
    g->paddle += direction * PADDLE_STEP;
    if (g->paddle < 0)
        g->paddle = 0;
    if (g->paddle > FIELD_W - PADDLE_W)
        g->paddle = FIELD_W - PADDLE_W;
    if (g->state == SERVING)
        g->x = g->paddle + PADDLE_W / 2 + 0.5;
}

/* Sets the velocity: `angle` radians off straight up, at the level's
 * speed (or `speed`, if it is larger: a long rally speeds up). */
static void aim(struct game *g, double angle, double speed)
{
    g->vx = speed * sin(angle);
    g->vy = -speed * cos(angle) * ASPECT;
}

static double speed_of(const struct game *g)
{
    return hypot(g->vx, g->vy / ASPECT);
}

static void game_launch(struct game *g)
{
    if (g->state != SERVING)
        return;
    g->state = MOVING;
    aim(g, 0.45, level_speed(g->level));
}

static void hit_brick(struct game *g, int row, int col)
{
    if (g->brick[row][col] == 2) {
        g->brick[row][col] = 1;
        g->score += 15;
    } else {
        g->brick[row][col] = 0;
        g->score += 25;
        g->remaining--;
    }
}

static void lose_ball(struct game *g)
{
    if (--g->lives <= 0)
        g->state = OVER;
    else
        serve(g);
}

/* One fixed step of the ball: the x move, then the y move, each checked
 * against the cell it would enter. A step is under a cell, so nothing is
 * skipped over. */
static void game_step(struct game *g)
{
    if (g->state != MOVING)
        return;
    int row, col;

    double nx = g->x + g->vx * STEP_S;
    int cy = (int)floor(g->y);
    if (nx < 0) {
        nx = -nx;
        g->vx = fabs(g->vx);
    } else if (nx >= FIELD_W) {
        nx = 2 * FIELD_W - nx - 1e-9;
        g->vx = -fabs(g->vx);
    } else if ((int)floor(nx) != (int)floor(g->x) &&
               brick_at(g, (int)floor(nx), cy, &row, &col)) {
        hit_brick(g, row, col);
        g->vx = -g->vx;
        nx = g->x;                                  /* stays in its cell */
    }
    g->x = nx;

    double ny = g->y + g->vy * STEP_S;
    int cx = (int)floor(g->x);
    if (ny < 0) {
        ny = -ny;
        g->vy = fabs(g->vy);
    } else if ((int)floor(ny) != (int)floor(g->y) &&
               brick_at(g, cx, (int)floor(ny), &row, &col)) {
        hit_brick(g, row, col);
        g->vy = -g->vy;
        ny = g->y;
    } else if (g->vy > 0 && (int)floor(ny) == PADDLE_Y && (int)floor(g->y) < PADDLE_Y &&
               cx >= g->paddle && cx < g->paddle + PADDLE_W) {
        /* The paddle: the further from its middle, the wider the angle. */
        double offset = (g->x - (g->paddle + PADDLE_W / 2.0)) / (PADDLE_W / 2.0);
        offset = offset < -1 ? -1 : offset > 1 ? 1 : offset;
        double angle = offset * 1.05;
        if (fabs(angle) < MIN_ANGLE)
            angle = g->vx < 0 ? -MIN_ANGLE : MIN_ANGLE;
        double speed = speed_of(g);
        aim(g, angle, speed > level_speed(g->level) ? speed : level_speed(g->level));
        ny = g->y;
    }
    g->y = ny;

    if (g->y >= FIELD_H) {
        lose_ball(g);
        return;
    }
    /* A long rally gets a little faster, up to a limit. */
    if (speed_of(g) < 19.0 + g->level) {
        g->vx *= 1.0003;
        g->vy *= 1.0003;
    }
    if (g->remaining == 0) {
        if (g->level == LAST_LEVEL) {
            g->state = WON;
        } else {
            g->level++;
            new_level(g);
        }
    }
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_WALL, C_BRICK, C_STRONG, C_PADDLE, C_BALL, C_TEXT, C_COUNT };

static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",       [C_WALL] = "\x1b[0;90m",   [C_BRICK] = "\x1b[0;92m",
    [C_STRONG] = "\x1b[0;1;95m", [C_PADDLE] = "\x1b[0;1;96m", [C_BALL] = "\x1b[0;1;93m",
    [C_TEXT] = "\x1b[0;1;97m",
};

struct cell {
    char ch;
    unsigned char colour;
};

/* Row 0 the status line, row 1 the top wall, then the field, the bottom
 * wall and a line for messages. */
#define SCREEN_W (FIELD_W + 2)
#define SCREEN_H (FIELD_H + 3)

static struct cell screen[SCREEN_H][SCREEN_W], shown[SCREEN_H][SCREEN_W];
static char status_shown[128], message_shown[128];

static void put_field(int x, int y, char ch, enum colour colour)
{
    if (x >= 0 && y >= 0 && x < FIELD_W && y < FIELD_H)
        screen[y + 2][x + 1] = (struct cell){ ch, (unsigned char)colour };
}

static void build_frame(const struct game *g, bool paused)
{
    for (int y = 1; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
            bool edge = y == 1 || y == SCREEN_H - 1, side = x == 0 || x == SCREEN_W - 1;
            screen[y][x] = edge ? (struct cell){ side ? '+' : '-', C_WALL }
                                : (struct cell){ side ? '|' : ' ', side ? C_WALL : C_NONE };
        }
    for (int r = 0; r < BRICK_ROWS; r++)
        for (int c = 0; c < BRICK_COLS; c++) {
            if (!g->brick[r][c])
                continue;
            const char *s = g->brick[r][c] == 2 ? "[##]" : "[==]";
            for (int i = 0; i < BRICK_W; i++)
                put_field(BRICK_LEFT + c * BRICK_W + i, BRICK_TOP + r, s[i],
                          g->brick[r][c] == 2 ? C_STRONG : C_BRICK);
        }
    for (int i = 0; i < PADDLE_W; i++)
        put_field(g->paddle + i, PADDLE_Y, '=', C_PADDLE);
    if (g->state == SERVING || g->state == MOVING)
        put_field((int)floor(g->x), (int)floor(g->y), 'O', C_BALL);
    (void)paused;
}

static void message_for(const struct game *g, bool paused, char *out, size_t size)
{
    if (g->state == OVER)
        snprintf(out, size, "\x1b[1;91mGAME OVER\x1b[0m   R: play again   Q: quit");
    else if (g->state == WON)
        snprintf(out, size, "\x1b[1;92mYOU WIN! All %d levels cleared.\x1b[0m   R: again   Q: quit",
                 LAST_LEVEL);
    else if (paused)
        snprintf(out, size, "\x1b[1;93mPAUSED\x1b[0m   P: carry on   Q: quit");
    else if (g->state == SERVING)
        snprintf(out, size, "Arrows or A/D: move   Space: launch the ball");
    else
        snprintf(out, size, "Arrows or A/D: move   P: pause   Q: quit");
}

/* Sends the two text lines if they changed, then every cell that did. */
static void show_frame(const struct game *g, bool paused)
{
    static char out[SCREEN_W * SCREEN_H * 24 + 512];
    size_t n = 0;

    char line[sizeof status_shown];
    snprintf(line, sizeof line, "BREAKOUT   Score %d   Level %d/%d   Lives %d", g->score,
             g->level, LAST_LEVEL, g->lives);
    if (strcmp(line, status_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[1;1H\x1b[0;1;96m%s\x1b[0m\x1b[K",
                              line);
        strcpy(status_shown, line);
    }
    message_for(g, paused, line, sizeof line);
    if (strcmp(line, message_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[%d;1H\x1b[0m%s\x1b[K",
                              SCREEN_H + 1, line);
        strcpy(message_shown, line);
    }
    int last = -1, cx = -1, cy = -1;
    for (int y = 1; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++) {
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
    status_shown[0] = message_shown[0] = '\0';
    printf("\x1b[0m\x1b[2J");
}

static struct termios saved;
static bool raw;

static void restore_terminal(void)
{
    if (raw) {
        tcsetattr(0, TCSAFLUSH, &saved);
        raw = false;
        /* Only once: atexit calls this again after the goodbye line. */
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
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);    /* ISIG kept: Ctrl+C still stops it */
    t.c_iflag &= ~(tcflag_t)(IXON | ICRNL);
    t.c_cc[VMIN] = 0;                           /* reads never wait */
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t) != 0)
        return false;
    raw = true;
    atexit(restore_terminal);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("\x1b[?25l");                        /* hide the cursor */
    return true;
}

enum key { K_NONE, K_LEFT, K_RIGHT, K_LAUNCH, K_PAUSE, K_QUIT, K_AGAIN };

static int read_keys(enum key *keys, int max)
{
    unsigned char buf[64];
    ssize_t got = read(0, buf, sizeof buf);
    int count = 0;
    for (ssize_t i = 0; i < got && count < max; i++) {
        enum key k = K_NONE;
        if (buf[i] == 0x1b && i + 2 < got && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            switch (buf[i + 2]) {
            case 'A': k = K_LAUNCH; break;
            case 'C': k = K_RIGHT; break;
            case 'D': k = K_LEFT; break;
            }
            i += 2;
        } else {
            switch (buf[i]) {
            case 'a': case 'A': case 'h': case 'H': k = K_LEFT; break;
            case 'd': case 'D': case 'l': case 'L': k = K_RIGHT; break;
            case ' ': case 'w': case 'W': k = K_LAUNCH; break;
            case 'p': case 'P': k = K_PAUSE; break;
            case 'q': case 'Q': case 0x1b: k = K_QUIT; break;
            case 'r': case 'R': case '\n': case '\r': k = K_AGAIN; break;
            }
        }
        if (k != K_NONE)
            keys[count++] = k;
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

/* ------------------------------------------------------------- playing -- */

static int play(void)
{
    struct winsize ws = { 0 };
    int cols = 80, rows = 25;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    if (cols < SCREEN_W || rows < SCREEN_H + 1) {
        fprintf(stderr, "breakout: the terminal is too small (%dx%d; it needs %dx%d)\n", cols,
                rows, SCREEN_W, SCREEN_H + 1);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "breakout: it plays in a terminal (try: run breakout)\n");
        return 1;
    }

    static struct game g;
    int best = 0;
    bool quit = false, paused = false;
    game_start(&g);
    clear_screen();
    double then = now_s(), owed = 0;
    while (!quit) {
        enum key keys[32];
        int n = read_keys(keys, 32);
        for (int i = 0; i < n; i++) {
            if (keys[i] == K_QUIT) {
                quit = true;
            } else if (g.state == OVER || g.state == WON) {
                if (keys[i] == K_AGAIN) {
                    game_start(&g);
                    paused = false;
                }
            } else if (keys[i] == K_PAUSE) {
                paused = !paused;
            } else if (!paused) {
                switch (keys[i]) {
                case K_LEFT:   game_move(&g, -1); break;
                case K_RIGHT:  game_move(&g, 1); break;
                case K_LAUNCH: game_launch(&g); break;
                default:       break;
                }
            }
        }
        double now = now_s(), dt = now - then;
        then = now;
        if (dt > 0.1)
            dt = 0.1;               /* after a stall, don't race to catch up */
        if (paused || g.state != MOVING) {
            owed = 0;
        } else {
            for (owed += dt; owed >= STEP_S && g.state == MOVING; owed -= STEP_S)
                game_step(&g);
        }
        if (g.score > best)
            best = g.score;
        build_frame(&g, paused);
        show_frame(&g, paused);
        nap_ms(TICK_MS);
    }
    restore_terminal();
    printf("Thanks for playing. Best score: %d\n", best);
    return 0;
}

/* ------------------------------------------------------------ selftest -- */

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("breakout selftest: FAILED: %s (%s, line %d)\n", what,        \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

/* Runs steps until `done` or `max` steps. */
#define RUN_UNTIL(g, done, max)                                                  \
    for (int _i = 0; _i < (max) && !(done) && (g)->state == MOVING; _i++)        \
        game_step(g)

static void empty_field(struct game *g)
{
    memset(g->brick, 0, sizeof g->brick);
    g->remaining = 1000;            /* no level change while testing */
}

static int selftest(void)
{
    static struct game g;
    int row, col;

    game_start(&g);
    CHECK(g.remaining == 72 && g.lives == 3 && g.level == 1 && g.state == SERVING,
          "a game starts with 72 bricks, 3 lives, the ball on the paddle");
    CHECK(BRICK_LEFT + BRICK_COLS * BRICK_W <= FIELD_W && BRICK_TOP + BRICK_ROWS < PADDLE_Y,
          "the bricks fit the field, above the paddle");
    CHECK(brick_at(&g, BRICK_LEFT, BRICK_TOP, &row, &col) && row == 0 && col == 0 &&
              brick_at(&g, BRICK_LEFT + BRICK_W, BRICK_TOP, &row, &col) && col == 1 &&
              !brick_at(&g, BRICK_LEFT - 1, BRICK_TOP, &row, &col),
          "bricks are 4 cells wide, side by side");

    for (int i = 0; i < 100; i++)
        game_move(&g, -1);
    CHECK(g.paddle == 0 && (int)g.x == PADDLE_W / 2, "the paddle stops at the wall, the ball on it");
    for (int i = 0; i < 100; i++)
        game_move(&g, 1);
    CHECK(g.paddle == FIELD_W - PADDLE_W, "and at the other wall");

    game_launch(&g);
    CHECK(g.state == MOVING && g.vy < 0 && fabs(speed_of(&g) - level_speed(1)) < 1e-9,
          "Space launches the ball upwards at the level's speed");

    /* Walls and ceiling. */
    game_start(&g);
    empty_field(&g);
    game_launch(&g);
    g.x = 1.0;
    g.y = 10.0;
    g.vx = -10.0;
    g.vy = 0.0;
    RUN_UNTIL(&g, g.vx > 0, 100);
    CHECK(g.vx > 0 && g.x >= 0, "the left wall turns the ball back");
    g.x = FIELD_W - 1.0;
    RUN_UNTIL(&g, g.vx < 0, 100);
    CHECK(g.vx < 0 && g.x < FIELD_W, "and the right wall");
    g.x = 25.0;
    g.y = 1.0;
    g.vx = 0.0;
    g.vy = -5.0;
    RUN_UNTIL(&g, g.vy > 0, 100);
    CHECK(g.vy > 0 && g.y >= 0, "and the ceiling");

    /* A brick from below. */
    game_start(&g);
    game_launch(&g);
    int bottom = BRICK_TOP + BRICK_ROWS - 1;
    g.x = BRICK_LEFT + 2 * BRICK_W + 1.5;
    g.y = bottom + 3.5;
    g.vx = 0.0;
    g.vy = -6.0;
    RUN_UNTIL(&g, g.vy > 0, 500);
    CHECK(g.vy > 0 && g.brick[BRICK_ROWS - 1][2] == 0 && g.brick[BRICK_ROWS - 2][2] == 1 &&
              g.score == 25 && g.remaining == 71,
          "the ball breaks the brick it meets for 25, and bounces back");
    CHECK(floor(g.y) == bottom + 1, "it bounces from the cell below the brick");

    /* A brick from the side. */
    game_start(&g);
    empty_field(&g);
    g.brick[0][5] = 1;
    game_launch(&g);
    g.x = BRICK_LEFT + 5 * BRICK_W - 2.5;
    g.y = BRICK_TOP + 0.5;
    g.vx = 8.0;
    g.vy = 0.0;
    RUN_UNTIL(&g, g.vx < 0, 500);
    CHECK(g.vx < 0 && g.brick[0][5] == 0, "a brick hit from the side turns the ball sideways");

    /* Strong bricks. */
    game_start(&g);
    g.level = 3;
    new_level(&g);
    CHECK(g.brick[2][3] == 2 && g.brick[5][8] == 2 && g.brick[2][2] == 1 && g.remaining == 72,
          "level 3 has strong bricks in the middle");
    hit_brick(&g, 2, 3);
    CHECK(g.brick[2][3] == 1 && g.score == 15 && g.remaining == 72,
          "a strong brick takes a hit for 15 points");
    hit_brick(&g, 2, 3);
    CHECK(g.brick[2][3] == 0 && g.score == 40 && g.remaining == 71, "and breaks on the second");
    g.level = 2;
    new_level(&g);
    CHECK(g.remaining == 66 && g.brick[0][1] == 0 && g.brick[0][0] == 1,
          "even levels have gaps in the top row");

    /* The paddle sets the angle. */
    bool left_goes_left = true, right_goes_right = true, never_flat = true;
    for (int at = 0; at < PADDLE_W; at++) {
        game_start(&g);
        empty_field(&g);
        game_launch(&g);
        g.x = g.paddle + at + 0.5;
        g.y = PADDLE_Y - 1.5;
        g.vx = 0.0;
        g.vy = 4.0;
        RUN_UNTIL(&g, g.vy < 0, 200);
        if (at < PADDLE_W / 2 && g.vx >= 0)
            left_goes_left = false;
        if (at > PADDLE_W / 2 && g.vx <= 0)
            right_goes_right = false;
        if (g.vy >= 0 || fabs(atan2(g.vx, -g.vy / ASPECT)) < MIN_ANGLE - 1e-9)
            never_flat = false;
    }
    CHECK(left_goes_left && right_goes_right,
          "the paddle's left sends the ball left, its right sends it right");
    CHECK(never_flat, "the paddle never sends it straight up");

    /* Missing it. */
    game_start(&g);
    empty_field(&g);
    game_launch(&g);
    g.x = 1.5;
    g.paddle = FIELD_W - PADDLE_W;
    g.y = PADDLE_Y - 1.5;
    g.vx = 0.0;
    g.vy = 6.0;
    RUN_UNTIL(&g, false, 1000);
    CHECK(g.lives == 2 && g.state == SERVING, "a missed ball costs a life, then serves again");
    g.lives = 1;
    game_launch(&g);
    g.x = 1.5;
    g.y = PADDLE_Y - 1.5;
    g.vx = 0.0;
    g.vy = 6.0;
    RUN_UNTIL(&g, false, 1000);
    CHECK(g.state == OVER && g.lives == 0, "the last one ends the game");
    game_move(&g, -1);
    game_launch(&g);
    CHECK(g.state == OVER, "nothing moves after the end");

    /* Levels. */
    game_start(&g);
    memset(g.brick, 0, sizeof g.brick);
    g.brick[5][0] = 1;
    g.remaining = 1;
    game_launch(&g);
    g.x = BRICK_LEFT + 1.5;
    g.y = BRICK_TOP + 5 + 1.5;
    g.vx = 0.0;
    g.vy = -6.0;
    RUN_UNTIL(&g, g.level == 2, 500);
    CHECK(g.level == 2 && g.state == SERVING && g.remaining == 66,
          "the last brick brings the next level, the ball back on the paddle");
    g.level = LAST_LEVEL;
    memset(g.brick, 0, sizeof g.brick);
    g.brick[5][0] = 1;
    g.remaining = 1;
    game_launch(&g);
    g.x = BRICK_LEFT + 1.5;
    g.y = BRICK_TOP + 5 + 1.5;
    g.vx = 0.0;
    g.vy = -6.0;
    RUN_UNTIL(&g, false, 500);
    CHECK(g.state == WON, "clearing level 10 wins");

    /* Long rallies with an unbeatable paddle: the ball never sits in a
     * brick or leaves the field, the counts add up, levels get cleared. */
    bool sane = true;
    int top_level = 0;
    for (int run = 0; run < 6 && sane; run++) {
        game_start(&g);
        for (int i = 0; i < 400000 && g.state != OVER && g.state != WON && sane; i++) {
            if (g.state == SERVING) {
                for (int k = 0; k < run; k++)
                    game_move(&g, k % 2 ? 1 : -1);
                game_launch(&g);
            }
            /* Follow the ball, slightly off centre so angles vary. */
            int want = (int)floor(g.x) - PADDLE_W / 2 + (i / 3000 + run) % 5 - 2;
            g.paddle = want < 0 ? 0 : want > FIELD_W - PADDLE_W ? FIELD_W - PADDLE_W : want;
            game_step(&g);
            int count = 0;
            for (int r = 0; r < BRICK_ROWS; r++)
                for (int c = 0; c < BRICK_COLS; c++)
                    count += g.brick[r][c] > 0;
            if (count != g.remaining || g.x < 0 || g.x >= FIELD_W || g.y < 0 ||
                (g.state == MOVING && g.y >= FIELD_H) ||
                brick_at(&g, (int)floor(g.x), (int)floor(g.y), &row, &col))
                sane = false;
        }
        if (g.level > top_level)
            top_level = g.level;
    }
    CHECK(sane, "long games: the ball never enters a brick or leaves the field");
    CHECK(top_level >= 3, "and levels get cleared");

    /* The screen: what is drawn is where the bricks are. */
    game_start(&g);
    build_frame(&g, false);
    CHECK(screen[2 + BRICK_TOP][1 + BRICK_LEFT].ch == '[' &&
              screen[2 + BRICK_TOP][1 + BRICK_LEFT + BRICK_W - 1].ch == ']' &&
              screen[2 + PADDLE_Y][1 + g.paddle].ch == '=' &&
              screen[2 + (int)g.y][1 + (int)g.x].ch == 'O' && screen[1][0].ch == '+',
          "bricks, paddle, ball and walls are drawn where they are");

    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[D\x1b[C\x1bOA adhl pqr";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == sizeof typed - 1;
        close(pipefd[1]);
        int saved_stdin = dup(0);
        dup2(pipefd[0], 0);
        enum key keys[16];
        int n = read_keys(keys, 16);
        dup2(saved_stdin, 0);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key want[] = { K_LEFT,  K_RIGHT, K_LAUNCH, K_LAUNCH, K_LEFT, K_RIGHT,
                                         K_LEFT,  K_RIGHT, K_LAUNCH, K_PAUSE,  K_QUIT, K_AGAIN };
        CHECK(written && n == 12 && memcmp(keys, want, sizeof want) == 0,
              "arrows, A/D, H/L, Space, P, Q and R are read as keys");
    } else {
        CHECK(false, "a pipe for the key check");
    }

    if (failures) {
        printf("breakout selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("breakout selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: breakout              play (arrows or A/D move, Space launches,\n"
               "                             P pause, Q quit, R play again)\n"
               "       breakout --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: breakout [--selftest | --help]\n");
        return 2;
    }
    return play();
}
