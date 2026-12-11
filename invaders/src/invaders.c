/*
 * invaders.c - Space Invaders in the Terminal.
 *
 *   invaders              play: arrows or A/D (H/L) move, Space (or W, Up)
 *                         fires, P pauses, Q quits, R plays again
 *   invaders --selftest   check the game's rules (the app test runs this)
 *
 * Four rows of eight aliens march side to side, drop a line at each edge
 * and get faster as they thin out; they drop bombs. Three lives; a cleared
 * wave brings the next one, starting lower. Rows are worth 30, 20, 20, 10.
 *
 * The game (struct game, game_*) knows nothing about the terminal, so the
 * self-test drives it directly. The screen is a grid of cells; each frame
 * is built into it and only the cells that changed are sent, so a frame is
 * a few dozen bytes, not the whole board. The field fits the terminal
 * (TIOCGWINSZ); ASCII only.
 */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define ALIEN_ROWS   4
#define ALIEN_COLS   8
#define ALIEN_W      3          /* an alien is 3 cells wide ...            */
#define ALIEN_STEP_X 5          /* ... and the next one starts 5 cells on  */
#define ALIEN_STEP_Y 2          /* rows of aliens are 2 lines apart        */
#define FORMATION_W  ((ALIEN_COLS - 1) * ALIEN_STEP_X + ALIEN_W)
#define PLAYER_W     3
#define MAX_BOMBS    5
#define START_LIVES  3
#define HIT_TICKS    40         /* the pause after the player is hit       */
#define TICK_MS      20
#define BOMB_TICKS   4          /* a bomb falls one line every 4 ticks     */

#define W_MIN  (FORMATION_W + 6)
#define W_MAX  60
#define H_MIN  16
#define H_MAX  22

enum state { PLAYING, OVER };

struct shot {
    int x, y;
    bool on;
};

struct game {
    int w, h;                           /* the field, in cells */
    bool alien[ALIEN_ROWS][ALIEN_COLS];
    int alive;
    int ax, ay;                         /* the formation's top left */
    int adir;                           /* +1 right, -1 left */
    int px;                             /* the player's left cell; row h - 1 */
    struct shot shot;                   /* the player's one shot */
    struct shot bomb[MAX_BOMBS];
    int score, lives, wave;
    int hit;                            /* ticks left of the "hit" pause */
    unsigned tick;
    unsigned rng;
    enum state state;
};

static unsigned next_random(struct game *g)
{
    unsigned x = g->rng;                /* xorshift32 */
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return g->rng = x;
}

static int row_points(int row)
{
    return row == 0 ? 30 : row == ALIEN_ROWS - 1 ? 10 : 20;
}

static void new_wave(struct game *g)
{
    for (int r = 0; r < ALIEN_ROWS; r++)
        for (int c = 0; c < ALIEN_COLS; c++)
            g->alien[r][c] = true;
    g->alive = ALIEN_ROWS * ALIEN_COLS;
    g->ax = (g->w - FORMATION_W) / 2;
    g->ay = 1 + (g->wave - 1 < 4 ? g->wave - 1 : 4);   /* later waves start lower */
    g->adir = 1;
    g->shot.on = false;
    for (int i = 0; i < MAX_BOMBS; i++)
        g->bomb[i].on = false;
}

static void game_start(struct game *g, int w, int h, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->w = w;
    g->h = h;
    g->rng = seed ? seed : 0x9e3779b9u;
    g->lives = START_LIVES;
    g->wave = 1;
    g->px = (w - PLAYER_W) / 2;
    g->state = PLAYING;
    new_wave(g);
}

/* Ticks between two steps of the formation: slower when full, faster as
 * it thins out and in later waves. */
static int alien_period(const struct game *g)
{
    int p = 3 + g->alive * 22 / (ALIEN_ROWS * ALIEN_COLS) - (g->wave - 1) * 2;
    return p < 2 ? 2 : p;
}

/* The alien at cell (x, y), as row * ALIEN_COLS + col, or -1. */
static int alien_at(const struct game *g, int x, int y)
{
    int dy = y - g->ay, dx = x - g->ax;
    if (dy < 0 || dx < 0 || dy % ALIEN_STEP_Y != 0 || dx % ALIEN_STEP_X >= ALIEN_W)
        return -1;
    int r = dy / ALIEN_STEP_Y, c = dx / ALIEN_STEP_X;
    if (r >= ALIEN_ROWS || c >= ALIEN_COLS || !g->alien[r][c])
        return -1;
    return r * ALIEN_COLS + c;
}

/* The shot against the aliens; called after the shot moves and after the
 * aliens move, so the two never pass through each other. */
static void shot_hits(struct game *g)
{
    if (!g->shot.on)
        return;
    int a = alien_at(g, g->shot.x, g->shot.y);
    if (a < 0)
        return;
    g->alien[a / ALIEN_COLS][a % ALIEN_COLS] = false;
    g->alive--;
    g->score += row_points(a / ALIEN_COLS);
    g->shot.on = false;
}

static void game_left(struct game *g)
{
    if (g->state == PLAYING && !g->hit && g->px > 0)
        g->px--;
}

static void game_right(struct game *g)
{
    if (g->state == PLAYING && !g->hit && g->px + PLAYER_W < g->w)
        g->px++;
}

static void game_fire(struct game *g)
{
    if (g->state != PLAYING || g->hit || g->shot.on)
        return;
    g->shot = (struct shot){ g->px + PLAYER_W / 2, g->h - 2, true };
    shot_hits(g);
}

static void drop_bomb(struct game *g)
{
    int slot = -1;
    for (int i = 0; i < MAX_BOMBS && slot < 0; i++)
        if (!g->bomb[i].on)
            slot = i;
    if (slot < 0)
        return;
    /* From the lowest alien of a random column that still has one. */
    int c = (int)(next_random(g) % ALIEN_COLS);
    for (int tries = 0; tries < ALIEN_COLS; tries++, c = (c + 1) % ALIEN_COLS)
        for (int r = ALIEN_ROWS - 1; r >= 0; r--)
            if (g->alien[r][c]) {
                g->bomb[slot] = (struct shot){ g->ax + c * ALIEN_STEP_X + ALIEN_W / 2,
                                               g->ay + r * ALIEN_STEP_Y + 1, true };
                return;
            }
}

static void move_aliens(struct game *g)
{
    int left = ALIEN_COLS, right = -1, bottom = -1;
    for (int r = 0; r < ALIEN_ROWS; r++)
        for (int c = 0; c < ALIEN_COLS; c++)
            if (g->alien[r][c]) {
                left = c < left ? c : left;
                right = c > right ? c : right;
                bottom = r > bottom ? r : bottom;
            }
    if (right < 0)
        return;
    int nx = g->ax + g->adir;
    if (nx + left * ALIEN_STEP_X < 0 || nx + right * ALIEN_STEP_X + ALIEN_W > g->w) {
        g->ay++;                        /* the edge: down a line, turn round */
        g->adir = -g->adir;
    } else {
        g->ax = nx;
    }
    if (g->ay + bottom * ALIEN_STEP_Y >= g->h - 1)
        g->state = OVER;                /* they have landed */
    shot_hits(g);
    if (g->state == PLAYING && next_random(g) % 3 == 0)
        drop_bomb(g);
}

static void player_hit(struct game *g)
{
    for (int i = 0; i < MAX_BOMBS; i++)
        g->bomb[i].on = false;
    g->shot.on = false;
    if (--g->lives <= 0)
        g->state = OVER;
    else
        g->hit = HIT_TICKS;
}

/* One tick (TICK_MS) of the game. */
static void game_tick(struct game *g)
{
    if (g->state != PLAYING)
        return;
    g->tick++;
    if (g->hit) {
        g->hit--;
        return;
    }
    if (g->shot.on) {
        if (--g->shot.y < 0)
            g->shot.on = false;
        shot_hits(g);
    }
    if (g->tick % BOMB_TICKS == 0)
        for (int i = 0; i < MAX_BOMBS; i++) {
            struct shot *b = &g->bomb[i];
            if (!b->on)
                continue;
            if (++b->y >= g->h) {
                b->on = false;
            } else if (b->y == g->h - 1 && b->x >= g->px && b->x < g->px + PLAYER_W) {
                player_hit(g);
                return;
            } else if (g->shot.on && g->shot.x == b->x &&
                       (g->shot.y == b->y || g->shot.y == b->y - 1)) {
                b->on = g->shot.on = false;     /* shot and bomb meet */
            }
        }
    if (g->tick % (unsigned)alien_period(g) == 0)
        move_aliens(g);
    if (g->alive == 0 && g->state == PLAYING) {
        g->wave++;
        new_wave(g);
    }
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_WALL, C_PLAYER, C_HIT, C_SHOT, C_BOMB, C_A0, C_A1, C_A2, C_TEXT,
              C_COUNT };

static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",          [C_WALL] = "\x1b[0;90m",  [C_PLAYER] = "\x1b[0;1;92m",
    [C_HIT] = "\x1b[0;1;91m",      [C_SHOT] = "\x1b[0;1;97m", [C_BOMB] = "\x1b[0;93m",
    [C_A0] = "\x1b[0;95m",         [C_A1] = "\x1b[0;96m",    [C_A2] = "\x1b[0;92m",
    [C_TEXT] = "\x1b[0;1;97m",
};

struct cell {
    char ch;
    unsigned char colour;
};

#define SCREEN_W (W_MAX + 2)
#define SCREEN_H (H_MAX + 3)

static struct cell screen[SCREEN_H][SCREEN_W], shown[SCREEN_H][SCREEN_W];
static int screen_w, screen_h;
static char status_shown[128];

static void put(int x, int y, char ch, enum colour colour)
{
    if (x >= 0 && y >= 0 && x < screen_w && y < screen_h)
        screen[y][x] = (struct cell){ ch, (unsigned char)colour };
}

static void put_text(int x, int y, const char *text, enum colour colour)
{
    for (; *text; text++, x++)
        put(x, y, *text, colour);
}

/* The field (x, y) is screen (x + 1, y + 2): row 0 is the status line,
 * row 1 the top wall. */
static void put_field(const struct game *g, int x, int y, char ch, enum colour colour)
{
    if (x >= 0 && y >= 0 && x < g->w && y < g->h)
        put(x + 1, y + 2, ch, colour);
}

static void put_sprite(const struct game *g, int x, int y, const char *s, enum colour colour)
{
    for (int i = 0; s[i]; i++)
        put_field(g, x + i, y, s[i], colour);
}

static void build_frame(const struct game *g, bool paused)
{
    static const char *const sprite[ALIEN_ROWS] = { "<o>", "/M\\", "/M\\", "dWb" };
    static const enum colour tint[ALIEN_ROWS] = { C_A0, C_A1, C_A1, C_A2 };

    screen_w = g->w + 2;
    screen_h = g->h + 3;
    for (int y = 1; y < screen_h; y++)
        for (int x = 0; x < screen_w; x++) {
            bool top = y == 1, bottom = y == screen_h - 1, side = x == 0 || x == screen_w - 1;
            screen[y][x] = (top || bottom)
                               ? (struct cell){ side ? '+' : '-', C_WALL }
                               : (struct cell){ side ? '|' : ' ', side ? C_WALL : C_NONE };
        }
    for (int r = 0; r < ALIEN_ROWS; r++)
        for (int c = 0; c < ALIEN_COLS; c++)
            if (g->alien[r][c])
                put_sprite(g, g->ax + c * ALIEN_STEP_X, g->ay + r * ALIEN_STEP_Y, sprite[r],
                           tint[r]);
    for (int i = 0; i < MAX_BOMBS; i++)
        if (g->bomb[i].on)
            put_field(g, g->bomb[i].x, g->bomb[i].y, '*', C_BOMB);
    if (g->shot.on)
        put_field(g, g->shot.x, g->shot.y, '|', C_SHOT);
    if (g->hit)
        put_sprite(g, g->px, g->h - 1, (g->hit / 4) % 2 ? "xXx" : "XxX", C_HIT);
    else if (g->state == PLAYING || g->lives > 0)
        put_sprite(g, g->px, g->h - 1, "/A\\", C_PLAYER);

    const char *message = NULL, *hint = NULL;
    if (g->state == OVER) {
        message = "  G A M E   O V E R  ";
        hint = "  R: play again   Q: quit  ";
    } else if (paused) {
        message = "  PAUSED  ";
        hint = "  P: carry on  ";
    }
    if (message) {
        int y = g->h / 2;
        put_text(1 + (g->w - (int)strlen(message)) / 2, y + 2, message, C_TEXT);
        put_text(1 + (g->w - (int)strlen(hint)) / 2, y + 4, hint, C_TEXT);
    }
}

/* Sends the status line if it changed, then every cell that changed. */
static void show_frame(const struct game *g, int best)
{
    static char out[SCREEN_W * SCREEN_H * 24];
    size_t n = 0;

    char status[sizeof status_shown];
    snprintf(status, sizeof status, "SPACE INVADERS   Score %d   Best %d   Wave %d   Lives %d",
             g->score, best, g->wave, g->lives);
    if (strcmp(status, status_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[1;1H\x1b[2K\x1b[0;1m%s\x1b[0m",
                              status);
        strcpy(status_shown, status);
    }
    int last = -1, cx = -1, cy = -1;
    for (int y = 1; y < screen_h; y++)
        for (int x = 0; x < screen_w; x++) {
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
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[0m\x1b[%d;1H", screen_h + 1);
        fwrite(out, 1, n, stdout);
        fflush(stdout);
    }
}

/* Forget what is on the terminal: the next show_frame sends everything. */
static void clear_screen(void)
{
    memset(shown, 0, sizeof shown);
    status_shown[0] = '\0';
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

enum key { K_NONE, K_LEFT, K_RIGHT, K_FIRE, K_PAUSE, K_QUIT, K_AGAIN };

/* The keys typed since the last call (stdin never blocks: VMIN 0). */
static int read_keys(enum key *keys, int max)
{
    unsigned char buf[64];
    ssize_t got = read(0, buf, sizeof buf);
    int count = 0;
    for (ssize_t i = 0; i < got && count < max; i++) {
        enum key k = K_NONE;
        if (buf[i] == 0x1b && i + 2 < got && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            switch (buf[i + 2]) {
            case 'A': k = K_FIRE; break;
            case 'C': k = K_RIGHT; break;
            case 'D': k = K_LEFT; break;
            }
            i += 2;
        } else {
            switch (buf[i]) {
            case 'a': case 'A': case 'h': case 'H': k = K_LEFT; break;
            case 'd': case 'D': case 'l': case 'L': k = K_RIGHT; break;
            case ' ': case 'w': case 'W': case 'k': case 'K': k = K_FIRE; break;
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

/* ------------------------------------------------------------- playing -- */

static int play(void)
{
    struct winsize ws = { 0 };
    int cols = 80, rows = 25;
    if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    /* The walls take 2 columns; the status line and the walls 3 rows (and
     * one more for the cursor, so the terminal never scrolls). */
    int w = cols - 2, h = rows - 4;
    w = w > W_MAX ? W_MAX : w;
    h = h > H_MAX ? H_MAX : h;
    if (w < W_MIN || h < H_MIN) {
        fprintf(stderr, "invaders: the terminal is too small (%dx%d; it needs %dx%d)\n", cols,
                rows, W_MIN + 2, H_MIN + 4);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "invaders: it plays in a terminal (try: run invaders)\n");
        return 1;
    }

    static struct game g;
    int best = 0;
    bool quit = false;
    while (!quit) {
        game_start(&g, w, h, (unsigned)time(NULL) ^ ((unsigned)getpid() << 16));
        clear_screen();
        bool paused = false;
        while (!quit && g.state == PLAYING) {
            enum key keys[32];
            int n = read_keys(keys, 32);
            for (int i = 0; i < n; i++) {
                switch (keys[i]) {
                case K_LEFT:  if (!paused) game_left(&g); break;
                case K_RIGHT: if (!paused) game_right(&g); break;
                case K_FIRE:  if (!paused) game_fire(&g); break;
                case K_PAUSE: paused = !paused; break;
                case K_QUIT:  quit = true; break;
                default:      break;
                }
            }
            if (!paused)
                game_tick(&g);
            if (g.score > best)
                best = g.score;
            build_frame(&g, paused);
            show_frame(&g, best);
            nap_ms(TICK_MS);
        }
        if (quit)
            break;
        build_frame(&g, false);
        show_frame(&g, best);
        for (;;) {                      /* play again or quit */
            nap_ms(50);
            enum key keys[16];
            int n = read_keys(keys, 16), i = 0;
            for (; i < n && keys[i] != K_AGAIN && keys[i] != K_QUIT; i++)
                ;
            if (i < n) {
                quit = keys[i] == K_QUIT;
                break;
            }
        }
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
            printf("invaders selftest: FAILED: %s (%s, line %d)\n", what,        \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static void quiet_bombs(struct game *g)
{
    for (int i = 0; i < MAX_BOMBS; i++)
        g->bomb[i].on = false;
}

static int selftest(void)
{
    static struct game g;

    game_start(&g, 50, 20, 1);
    CHECK(g.alive == 32 && g.lives == 3 && g.wave == 1 && g.score == 0,
          "a game starts with 32 aliens, 3 lives, wave 1");
    CHECK(g.ax >= 0 && g.ax + FORMATION_W <= g.w && g.ay == 1,
          "the formation starts inside the field, at the top");
    CHECK(g.px >= 0 && g.px + PLAYER_W <= g.w, "the player starts inside the field");

    CHECK(alien_at(&g, g.ax, g.ay) == 0 && alien_at(&g, g.ax + 2, g.ay) == 0 &&
              alien_at(&g, g.ax + 3, g.ay) == -1 && alien_at(&g, g.ax, g.ay + 1) == -1 &&
              alien_at(&g, g.ax + ALIEN_STEP_X, g.ay + ALIEN_STEP_Y) == ALIEN_COLS + 1,
          "aliens are 3 cells wide, with gaps between them and their rows");

    /* Moving: g.px to the wall and no further. */
    for (int i = 0; i < 100; i++)
        game_left(&g);
    CHECK(g.px == 0, "the player stops at the left wall");
    for (int i = 0; i < 100; i++)
        game_right(&g);
    CHECK(g.px == g.w - PLAYER_W, "and at the right wall");

    /* The formation walks right, then drops and turns at the edge. */
    int ax = g.ax, ay = g.ay;
    move_aliens(&g);
    CHECK(g.ax == ax + 1 && g.ay == ay, "the aliens step sideways");
    for (int i = 0; i < 100 && g.adir > 0; i++)
        move_aliens(&g);
    CHECK(g.adir < 0 && g.ay == ay + 1 && g.ax + FORMATION_W == g.w,
          "at the edge they drop a line and turn round");

    /* Shooting: straight up into the alien above, which scores. */
    game_start(&g, 50, 20, 2);
    g.px = g.ax + 7 * ALIEN_STEP_X + 1 - PLAYER_W / 2;    /* under column 7 */
    game_fire(&g);
    CHECK(g.shot.on && g.shot.x == g.ax + 7 * ALIEN_STEP_X + 1, "firing starts a shot");
    int shot_y = g.shot.y;
    g.shot.y--;
    game_fire(&g);
    CHECK(g.shot.y == shot_y - 1, "only one shot at a time");
    int alive = g.alive;
    for (int i = 0; i < 40 && g.shot.on; i++) {
        g.tick = 1;                     /* no alien steps or bombs meanwhile */
        quiet_bombs(&g);
        game_tick(&g);
    }
    CHECK(!g.shot.on && g.alive == alive - 1 && !g.alien[3][7] && g.score == 10,
          "the shot kills the lowest alien of its column for 10 points");

    /* No passing through: an alien stepping onto the shot is hit. */
    game_start(&g, 50, 20, 3);
    g.shot = (struct shot){ g.ax + FORMATION_W, g.ay + 3 * ALIEN_STEP_Y, true };
    g.adir = 1;
    g.rng = 3;
    move_aliens(&g);
    CHECK(!g.shot.on && !g.alien[3][7], "an alien that steps onto the shot is hit too");

    /* The row scores. */
    CHECK(row_points(0) == 30 && row_points(1) == 20 && row_points(2) == 20 &&
              row_points(3) == 10,
          "rows are worth 30, 20, 20 and 10");

    /* A bomb on the player takes a life and pauses the game. */
    game_start(&g, 50, 20, 4);
    g.bomb[0] = (struct shot){ g.px + 1, g.h - 2, true };
    g.tick = BOMB_TICKS - 1;
    game_tick(&g);
    CHECK(g.lives == 2 && g.hit == HIT_TICKS && !g.bomb[0].on, "a bomb takes a life");
    int px = g.px;
    game_left(&g);
    game_fire(&g);
    CHECK(g.px == px && !g.shot.on, "the player can't move or fire while hit");
    for (int i = 0; i < HIT_TICKS; i++)
        game_tick(&g);
    CHECK(g.hit == 0 && g.state == PLAYING, "then the game goes on");
    g.bomb[0] = (struct shot){ g.px + 5, g.h - 2, true };
    g.tick = BOMB_TICKS - 1;
    game_tick(&g);
    CHECK(g.lives == 2, "a bomb beside the player misses");

    g.lives = 1;
    g.bomb[1] = (struct shot){ g.px, g.h - 2, true };
    g.tick = BOMB_TICKS - 1;
    game_tick(&g);
    CHECK(g.state == OVER && g.lives == 0, "losing the last life ends the game");
    unsigned t = g.tick;
    game_tick(&g);
    CHECK(g.tick == t, "nothing happens after the end");

    /* Landing ends it. */
    game_start(&g, 50, 20, 5);
    g.ay = g.h - 2 - 3 * ALIEN_STEP_Y;
    g.ax = g.w - FORMATION_W;           /* the next step drops a line */
    move_aliens(&g);
    CHECK(g.state == OVER, "aliens reaching the bottom end the game");

    /* A cleared wave brings a faster one, lower down. */
    game_start(&g, 50, 20, 6);
    int full = alien_period(&g);
    memset(g.alien, 0, sizeof g.alien);
    g.alien[0][0] = true;
    g.alive = 1;
    CHECK(alien_period(&g) < full, "fewer aliens move faster");
    g.shot = (struct shot){ g.ax + 1, g.ay + 1, true };
    g.tick = 0;
    game_tick(&g);
    CHECK(g.wave == 2 && g.alive == 32 && g.ay == 2 && g.score == 30,
          "clearing a wave brings the next, a line lower");
    CHECK(alien_period(&g) < full, "and it is faster");

    /* Bombs come from the lowest alien of a column. */
    game_start(&g, 50, 20, 7);
    quiet_bombs(&g);
    drop_bomb(&g);
    int found = -1;
    for (int i = 0; i < MAX_BOMBS; i++)
        if (g.bomb[i].on)
            found = i;
    CHECK(found >= 0 && g.bomb[found].y == g.ay + 3 * ALIEN_STEP_Y + 1 &&
              (g.bomb[found].x - g.ax - 1) % ALIEN_STEP_X == 0,
          "a bomb drops from under the lowest alien of a column");

    /* A long game never leaves the field or breaks the counts. */
    bool sane = true;
    for (unsigned seed = 1; seed <= 20 && sane; seed++) {
        game_start(&g, W_MIN, H_MIN, seed);
        for (int i = 0; i < 20000 && g.state == PLAYING; i++) {
            if (i % 7 == 0)
                game_fire(&g);
            if (i % 50 < 25)
                game_left(&g);
            else
                game_right(&g);
            game_tick(&g);
            int count = 0;
            for (int r = 0; r < ALIEN_ROWS; r++)
                for (int c = 0; c < ALIEN_COLS; c++)
                    count += g.alien[r][c];
            if (count != g.alive || g.px < 0 || g.px + PLAYER_W > g.w || g.lives < 0)
                sane = false;
            for (int b = 0; b < MAX_BOMBS; b++)
                if (g.bomb[b].on && (g.bomb[b].x < 0 || g.bomb[b].x >= g.w ||
                                     g.bomb[b].y < 0 || g.bomb[b].y >= g.h))
                    sane = false;
        }
    }
    CHECK(sane, "20 long games: everything stays on the field and adds up");

    /* The screen fits the smallest field, walls and all. */
    game_start(&g, W_MIN, H_MIN, 8);
    build_frame(&g, true);
    CHECK(screen_w == W_MIN + 2 && screen_h == H_MIN + 3 && screen[1][0].ch == '+' &&
              screen[screen_h - 1][screen_w - 1].ch == '+' &&
              screen[2 + g.h - 1][1 + g.px + 1].ch == 'A',
          "the screen has the walls, the player and fits the field");

    /* The keys, from what a terminal sends. */
    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[D\x1b[C\x1b[A\x1bOD ahdlpqr";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == sizeof typed - 1;
        close(pipefd[1]);
        int saved_stdin = dup(0);
        dup2(pipefd[0], 0);
        enum key keys[16];
        int n = read_keys(keys, 16);
        dup2(saved_stdin, 0);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key want[] = { K_LEFT,  K_RIGHT, K_FIRE,  K_LEFT,  K_FIRE, K_LEFT,
                                         K_LEFT,  K_RIGHT, K_RIGHT, K_PAUSE, K_QUIT, K_AGAIN };
        CHECK(written && n == 12 && memcmp(keys, want, sizeof want) == 0,
              "arrows, A/D, H/L, Space, P, Q and R are read as keys");
    } else {
        CHECK(false, "a pipe for the key check");
    }

    if (failures) {
        printf("invaders selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("invaders selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: invaders              play (arrows or A/D move, Space fires,\n"
               "                             P pause, Q quit)\n"
               "       invaders --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: invaders [--selftest | --help]\n");
        return 2;
    }
    return play();
}
