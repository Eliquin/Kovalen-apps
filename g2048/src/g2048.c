/*
 * g2048.c - 2048 for Kovalen.
 *
 *   g2048              play: arrows or WASD slide tiles, R restarts,
 *                      Q quits
 *   g2048 --selftest   check the game's rules without a terminal
 *   g2048 --help       show this help
 *
 * Slide tiles around a 4x4 board; equal tiles that meet merge into one
 * tile of double the value. Every move that changes the board spawns a
 * new 2 (nine times in ten) or 4. Make a 2048 tile to win; keep going to
 * raise your score, until no move is possible.
 *
 * Each tile is drawn as a box in its value's colour, 8 characters wide
 * and 3 rows tall, its number in the middle (up to six digits). Only
 * foreground colours: Kovalen's Terminal draws no backgrounds.
 *
 * The game (struct game, game_*) knows nothing about the terminal; the
 * self-test drives it directly. The screen is a double-buffered grid of
 * coloured characters, diffed against what is already shown and written
 * in one go, so nothing flickers. ASCII only.
 */
#define _GNU_SOURCE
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

#define SIZE 4
#define WIN_VALUE 2048

enum dir { UP, LEFT, DOWN, RIGHT };
enum state { PLAYING, WON, GAME_OVER };

struct game {
    unsigned value[SIZE][SIZE];     /* 0 empty, else a power of two */
    int score, best;
    enum state state;
    unsigned rng;
};

static unsigned rng_next(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 16;
}

/* ------------------------------------------------------------ the rules -- */

static bool empty_cells(const struct game *g, int *xs, int *ys)
{
    int n = 0;
    for (int y = 0; y < SIZE; y++)
        for (int x = 0; x < SIZE; x++)
            if (g->value[y][x] == 0) {
                xs[n] = x;
                ys[n] = y;
                n++;
            }
    return n > 0;
}

/* Place a new tile (2 or 4) on a random empty cell. Returns false if the
 * board is full (which the caller should have checked). */
static bool spawn(struct game *g)
{
    int xs[SIZE * SIZE], ys[SIZE * SIZE];
    if (!empty_cells(g, xs, ys))
        return false;
    int n = 0;
    for (int y = 0; y < SIZE; y++)
        for (int x = 0; x < SIZE; x++)
            if (g->value[y][x] == 0)
                n++;
    int pick = (int)(rng_next(g) % (unsigned)n);
    g->value[ys[pick]][xs[pick]] = (rng_next(g) % 10 == 0) ? 4 : 2;
    return true;
}

static void new_game(struct game *g, unsigned seed, int best)
{
    memset(g, 0, sizeof *g);
    g->rng = seed ? seed : 1;
    g->best = best;
    g->state = PLAYING;
    spawn(g);
    spawn(g);
}

/* Slide one line of SIZE tiles toward the front (index 0). `line` is
 * overwritten in place. Returns the score gained. If `merged` is not
 * NULL, merged[i] is set to 1 for a tile that was merged. */
static int slide_line(unsigned *line, int *moved)
{
    unsigned tmp[SIZE];
    int count = 0, gained = 0;
    *moved = 0;
    /* Pull the non-zero tiles to the front. */
    for (int i = 0; i < SIZE; i++)
        if (line[i] != 0)
            tmp[count++] = line[i];
    /* Merge adjacent equal tiles, front to back, at most once. */
    for (int i = 0; i + 1 < count; ) {
        if (tmp[i] == tmp[i + 1]) {
            tmp[i] *= 2;
            gained += (int)tmp[i];
            memmove(&tmp[i + 1], &tmp[i + 2], (size_t)(count - i - 2) * sizeof tmp[0]);
            count--;
            i++;                    /* skip the merged tile's slot */
        } else {
            i++;
        }
    }
    for (int i = count; i < SIZE; i++)
        tmp[i] = 0;
    for (int i = 0; i < SIZE; i++)
        if (line[i] != tmp[i]) {
            *moved = 1;
            break;
        }
    memcpy(line, tmp, sizeof tmp);
    return gained;
}

/* Read a line of the board into `line` for the given direction, as seen
 * from the direction the tiles move toward. `row` is the fixed index. */
static void read_line(const struct game *g, enum dir d, int row, unsigned *line)
{
    for (int i = 0; i < SIZE; i++) {
        switch (d) {
        case LEFT:  line[i] = g->value[row][i]; break;
        case RIGHT: line[i] = g->value[row][SIZE - 1 - i]; break;
        case UP:    line[i] = g->value[i][row]; break;
        case DOWN:  line[i] = g->value[SIZE - 1 - i][row]; break;
        }
    }
}

static void write_line(struct game *g, enum dir d, int row, const unsigned *line)
{
    for (int i = 0; i < SIZE; i++) {
        switch (d) {
        case LEFT:  g->value[row][i] = line[i]; break;
        case RIGHT: g->value[row][SIZE - 1 - i] = line[i]; break;
        case UP:    g->value[i][row] = line[i]; break;
        case DOWN:  g->value[SIZE - 1 - i][row] = line[i]; break;
        }
    }
}

/* Apply a slide in direction d to the whole board. Returns the score
 * gained; sets *moved to 1 if anything changed. Does not spawn. */
static int slide(struct game *g, enum dir d, int *moved)
{
    int gained = 0, any = 0;
    for (int row = 0; row < SIZE; row++) {
        unsigned line[SIZE];
        int m = 0;
        read_line(g, d, row, line);
        int g2 = slide_line(line, &m);
        gained += g2;
        if (m) {
            any = 1;
            write_line(g, d, row, line);
        }
    }
    *moved = any;
    return gained;
}

/* True if any slide direction would change the board. */
static bool moves_possible(const struct game *g)
{
    for (int d = 0; d < 4; d++) {
        unsigned copy[SIZE][SIZE];
        memcpy(copy, g->value, sizeof copy);
        struct game tmp = *g;
        memcpy(tmp.value, copy, sizeof copy);
        int moved = 0;
        slide(&tmp, (enum dir)d, &moved);
        if (moved)
            return true;
    }
    return false;
}

/* Player input: try a slide. If the board changed, spawn a tile, update
 * score, and check for win/game-over. If nothing changed, do nothing. */
static void game_turn(struct game *g, enum dir d)
{
    if (g->state == GAME_OVER)
        return;
    int moved = 0;
    int gained = slide(g, d, &moved);
    if (!moved) {
        /* Nothing moved: say so if nothing can. */
        if (!moves_possible(g))
            g->state = GAME_OVER;
        return;
    }
    g->score += gained;
    if (g->score > g->best)
        g->best = g->score;
    spawn(g);
    for (int y = 0; y < SIZE; y++)
        for (int x = 0; x < SIZE; x++)
            if (g->value[y][x] >= WIN_VALUE && g->state == PLAYING)
                g->state = WON;
    if (!moves_possible(g))
        g->state = GAME_OVER;
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_TILE_0, C_TILE_2, C_TILE_4, C_TILE_8, C_TILE_16, C_TILE_32,
              C_TILE_64, C_TILE_128, C_TILE_256, C_TILE_512, C_TILE_1024, C_TILE_2048,
              C_TILE_BIG, C_COUNT };

/* Each value its own colour (foreground only). */
static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",
    [C_TILE_0] = "\x1b[0;90m",
    [C_TILE_2] = "\x1b[0;37m",
    [C_TILE_4] = "\x1b[0;97m",
    [C_TILE_8] = "\x1b[0;33m",
    [C_TILE_16] = "\x1b[0;93m",
    [C_TILE_32] = "\x1b[0;31m",
    [C_TILE_64] = "\x1b[0;91m",
    [C_TILE_128] = "\x1b[0;36m",
    [C_TILE_256] = "\x1b[0;96m",
    [C_TILE_512] = "\x1b[0;32m",
    [C_TILE_1024] = "\x1b[0;92m",
    [C_TILE_2048] = "\x1b[0;95m",
    [C_TILE_BIG] = "\x1b[0;94m",
};

static enum colour colour_for(unsigned v)
{
    switch (v) {
    case 0: return C_TILE_0;
    case 2: return C_TILE_2;
    case 4: return C_TILE_4;
    case 8: return C_TILE_8;
    case 16: return C_TILE_16;
    case 32: return C_TILE_32;
    case 64: return C_TILE_64;
    case 128: return C_TILE_128;
    case 256: return C_TILE_256;
    case 512: return C_TILE_512;
    case 1024: return C_TILE_1024;
    case 2048: return C_TILE_2048;
    default: return C_TILE_BIG;
    }
}

struct cell {
    char ch;
    unsigned char colour;
};

/* Row 0 the HUD, row 1 empty, then the board: tiles TILE_W wide and
 * TILE_H tall with a gap of one column and one row; then an empty row
 * and the message line. Only the board's rows are diffed cell by cell;
 * the HUD and message lines are written whole. */
#define TILE_W 8
#define TILE_H 3
#define GAP 1
#define MARGIN 2
#define BOARD_Y 2
#define SCREEN_W (MARGIN + SIZE * TILE_W + (SIZE - 1) * GAP)
#define BOARD_END (BOARD_Y + SIZE * TILE_H + (SIZE - 1) * GAP)     /* first row after */
#define MESSAGE_ROW (BOARD_END + 1)                                  /* 0-based */
#define SCREEN_H (MESSAGE_ROW + 1)
#define NEED_COLS 46                /* the HUD and messages fit */

static struct cell screen[SCREEN_H][SCREEN_W];
static struct cell shown[SCREEN_H][SCREEN_W];
static char hud_shown[128], message_shown[160];

static int tile_sx(int x) { return MARGIN + x * (TILE_W + GAP); }
static int tile_sy(int y) { return BOARD_Y + y * (TILE_H + GAP); }

/* A tile: a box in its colour, the number centred on the middle row.
 *   +------+
 *   |  16  |
 *   +------+                                                            */
static void put_tile(int sy, int sx, unsigned v, enum colour colour)
{
    for (int dy = 0; dy < TILE_H; dy++)
        for (int dx = 0; dx < TILE_W; dx++) {
            bool edge_y = dy == 0 || dy == TILE_H - 1, edge_x = dx == 0 || dx == TILE_W - 1;
            char ch = edge_y ? (edge_x ? '+' : '-') : (edge_x ? '|' : ' ');
            screen[sy + dy][sx + dx] = (struct cell){ ch, (unsigned char)colour };
        }
    char text[16];
    int len = v == 0 ? 0 : snprintf(text, sizeof text, "%u", v);
    if (len > TILE_W - 2)
        len = TILE_W - 2;
    int at = 1 + (TILE_W - 2 - len) / 2;
    for (int i = 0; i < len; i++)
        screen[sy + TILE_H / 2][sx + at + i].ch = text[i];
}

static void build_frame(const struct game *g)
{
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
            screen[y][x] = (struct cell){ ' ', C_NONE };
    for (int y = 0; y < SIZE; y++)
        for (int x = 0; x < SIZE; x++)
            put_tile(tile_sy(y), tile_sx(x), g->value[y][x], colour_for(g->value[y][x]));
}

static void hud_line(const struct game *g, char *out, size_t size)
{
    snprintf(out, size, "2048   Score %d   Best %d", g->score, g->best);
}

static void message_line(const struct game *g, char *out, size_t size)
{
    if (g->state == GAME_OVER)
        snprintf(out, size, "\x1b[1;91mGAME OVER\x1b[0m  R restart  Q quit");
    else if (g->state == WON)
        snprintf(out, size, "\x1b[1;92mYOU MADE 2048!\x1b[0m  Keep going  R restart  Q quit");
    else
        snprintf(out, size, "\x1b[0;90mArrows/WASD slide  R restart  Q quit\x1b[0m");
}

static void show_frame(const struct game *g)
{
    static char out[(SCREEN_W * SCREEN_H + 16) * 24 + 256];
    size_t n = 0;

    char line[sizeof message_shown];
    hud_line(g, line, sizeof line);
    if (strcmp(line, hud_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n,
                              "\x1b[1;1H\x1b[0;1;96m%s\x1b[0m\x1b[K", line);
        strcpy(hud_shown, line);
    }
    message_line(g, line, sizeof line);
    if (strcmp(line, message_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n,
                              "\x1b[%d;1H\x1b[0m%s\x1b[K", MESSAGE_ROW + 1, line);
        strcpy(message_shown, line);
    }

    /* The board's rows only: the HUD and message lines are written above. */
    int last = -1, cx = -1, cy = -1;
    for (int y = BOARD_Y; y < BOARD_END; y++)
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
    hud_shown[0] = message_shown[0] = '\0';
    printf("\x1b[0m\x1b[2J");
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

enum key { K_NONE, K_UP, K_LEFT, K_DOWN, K_RIGHT, K_RESTART, K_QUIT };

static int read_keys(enum key *keys, int max)
{
    unsigned char buf[64];
    ssize_t got = read(0, buf, sizeof buf);
    int count = 0;
    for (ssize_t i = 0; i < got && count < max; i++) {
        enum key k = K_NONE;
        if (buf[i] == 0x1b && i + 2 < got && (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            switch (buf[i + 2]) {
            case 'A': k = K_UP; break;
            case 'B': k = K_DOWN; break;
            case 'C': k = K_RIGHT; break;
            case 'D': k = K_LEFT; break;
            }
            i += 2;
        } else {
            switch (buf[i]) {
            case 'w': case 'W': k = K_UP; break;
            case 'a': case 'A': k = K_LEFT; break;
            case 's': case 'S': k = K_DOWN; break;
            case 'd': case 'D': k = K_RIGHT; break;
            case 'r': case 'R': k = K_RESTART; break;
            case 'q': case 'Q': case 0x1b: k = K_QUIT; break;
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
    if (cols < NEED_COLS || rows < SCREEN_H) {
        fprintf(stderr, "g2048: the terminal is too small (%dx%d; it needs %dx%d)\n",
                cols, rows, NEED_COLS, SCREEN_H);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "g2048: it plays in a terminal (try: run g2048)\n");
        return 1;
    }

    static struct game g;
    bool quit = false;
    int session_best = 0;
    unsigned seed = (unsigned)time(NULL) ^ (unsigned)getpid();
    new_game(&g, seed, session_best);
    clear_screen();
    build_frame(&g);
    show_frame(&g);

    while (!quit) {
        nap_ms(20);
        enum key keys[16];
        int n = read_keys(keys, 16);
        bool changed = false;
        for (int i = 0; i < n; i++) {
            if (keys[i] == K_QUIT) {
                quit = true;
                break;
            }
            if (keys[i] == K_RESTART) {
                seed = (unsigned)time(NULL) ^ (unsigned)getpid();
                session_best = g.best;
                new_game(&g, seed ? seed : 1, session_best);
                changed = true;
                continue;
            }
            if (g.state == GAME_OVER)
                continue;
            enum dir d;
            switch (keys[i]) {
            case K_UP:    d = UP;    break;
            case K_DOWN:  d = DOWN;  break;
            case K_LEFT:  d = LEFT;  break;
            case K_RIGHT: d = RIGHT; break;
            default: continue;
            }
            game_turn(&g, d);
            changed = true;
        }
        if (changed) {
            build_frame(&g);
            show_frame(&g);
        }
    }

    restore_terminal();
    printf("Thanks for playing 2048. Best score: %d\n", g.best);
    return 0;
}

/* ------------------------------------------------------------ selftest -- */

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("g2048 selftest: FAILED: %s (%s, line %d)\n", what,            \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static void set_line(unsigned *dst, const unsigned *src)
{
    memcpy(dst, src, SIZE * sizeof *dst);
}

/* Drive a slide on a single row through the LEFT direction, comparing
 * the resulting row and score. */
static void check_row(const unsigned *before, const unsigned *after, int expected_gain,
                      const char *what)
{
    static struct game g;
    memset(&g, 0, sizeof g);
    for (int x = 0; x < SIZE; x++)
        g.value[0][x] = before[x];
    int moved = 0;
    int gained = slide(&g, LEFT, &moved);
    bool same = true;
    for (int x = 0; x < SIZE; x++)
        if (g.value[0][x] != after[x])
            same = false;
    CHECK(same && gained == expected_gain && moved == (memcmp(before, after, SIZE * sizeof *before) != 0),
          what);
}

static int selftest(void)
{
    /* slide_line on its own: pull, merge once, pull again. */
    {
        unsigned line[SIZE] = { 2, 0, 2, 0 };
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 4 && line[0] == 4 && line[1] == 0 && line[2] == 0 &&
                  line[3] == 0 && moved,
              "a basic slide-and-merge: [2 . 2 .] -> [4 . . .], +4");
    }
    {
        unsigned line[SIZE] = { 2, 2, 2, 2 };
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 8 && line[0] == 4 && line[1] == 4 && line[2] == 0 &&
                  line[3] == 0,
              "[2 2 2 2] -> [4 4 . .], +8 (each pair merges once)");
    }
    {
        /* The classic trap: [4 4 4 .] must not become [8 4 . .] via a
         * second merge; it becomes [8 4 . .] because the first two merge
         * and the third slides. The point: the far 4 does NOT merge. */
        unsigned line[SIZE] = { 4, 4, 4, 0 };
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 8 && line[0] == 8 && line[1] == 4 && line[2] == 0 &&
                  line[3] == 0,
              "[4 4 4 .] -> [8 4 . .], +8 (a merged tile does not merge again)");
    }
    {
        unsigned line[SIZE] = { 2, 0, 0, 2 };
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 4 && line[0] == 4 && line[1] == 0 && line[2] == 0 && line[3] == 0,
              "a merge at a distance: [2 . . 2] -> [4 . . .]");
    }
    {
        unsigned line[SIZE] = { 0, 0, 0, 0 };
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 0 && !moved, "an empty line stays put");
    }
    {
        unsigned line[SIZE] = { 2, 4, 8, 16 };
        unsigned before[SIZE];
        set_line(before, line);
        int moved = 0;
        int gained = slide_line(line, &moved);
        CHECK(gained == 0 && !moved && memcmp(before, line, sizeof line) == 0,
              "a full, all-distinct line does not move");
    }

    /* Slide in each direction on the same asymmetric board. */
    {
        static struct game g;
        memset(&g, 0, sizeof g);
        /* row 0: [2 2 . .], row 1: [. 4 4 .], row 2: [2 4 8 16] */
        g.value[0][0] = 2; g.value[0][1] = 2;
        g.value[1][1] = 4; g.value[1][2] = 4;
        g.value[2][0] = 2; g.value[2][1] = 4; g.value[2][2] = 8; g.value[2][3] = 16;
        int moved = 0;
        int gained = slide(&g, LEFT, &moved);
        CHECK(moved && gained == 12 && g.value[0][0] == 4 &&
                  g.value[1][0] == 8 && g.value[2][0] == 2 && g.value[2][3] == 16,
              "sliding left merges and packs every row toward the left");
    }
    {
        static struct game g;
        memset(&g, 0, sizeof g);
        g.value[0][0] = 2; g.value[0][1] = 2;
        g.value[1][1] = 4; g.value[1][2] = 4;
        int moved = 0;
        int gained = slide(&g, RIGHT, &moved);
        CHECK(moved && gained == 12 && g.value[0][3] == 4 &&
                  g.value[1][3] == 8,
              "sliding right merges and packs toward the right");
    }
    {
        static struct game g;
        memset(&g, 0, sizeof g);
        g.value[0][0] = 2; g.value[1][0] = 2;
        g.value[0][1] = 4; g.value[1][1] = 4;
        g.value[0][2] = 8; g.value[1][2] = 8;
        int moved = 0;
        int gained = slide(&g, UP, &moved);
        CHECK(moved && gained == 28 && g.value[0][0] == 4 && g.value[0][1] == 8 &&
                  g.value[0][2] == 16,
              "sliding up merges columns toward the top");
    }
    {
        static struct game g;
        memset(&g, 0, sizeof g);
        g.value[0][0] = 2; g.value[1][0] = 2;
        g.value[0][1] = 4; g.value[1][1] = 4;
        g.value[0][2] = 8; g.value[1][2] = 8;
        int moved = 0;
        int gained = slide(&g, DOWN, &moved);
        CHECK(moved && gained == 28 && g.value[3][0] == 4 && g.value[3][1] == 8 &&
                  g.value[3][2] == 16,
              "sliding down merges columns toward the bottom");
    }

    /* No-op detection and the "no spawn on no-op" rule. */
    {
        static struct game g;
        new_game(&g, 3, 0);
        memset(g.value, 0, sizeof g.value);
        g.value[0][0] = 2;
        g.value[0][1] = 4;
        g.value[0][2] = 8;
        g.value[0][3] = 16;
        int before = 0;
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                before += g.value[y][x] != 0;
        game_turn(&g, LEFT);           /* nothing moves */
        int after = 0;
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                after += g.value[y][x] != 0;
        CHECK(before == after && g.score == 0,
              "a move that changes nothing does not spawn or score");
    }

    /* Every productive move spawns exactly one tile. */
    {
        static struct game g;
        new_game(&g, 4, 0);
        memset(g.value, 0, sizeof g.value);
        g.value[0][0] = 2;
        g.value[0][1] = 2;
        int before = 0;
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                before += g.value[y][x] != 0;
        game_turn(&g, LEFT);
        int after = 0;
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                after += g.value[y][x] != 0;
        /* Two tiles merged into one, and one spawned: 2 - 1 + 1. */
        CHECK(before == 2 && after == 2 && g.value[0][0] == 4,
              "a productive move spawns exactly one new tile (2 merge into 1, 1 spawns)");
    }

    /* Winning is detected when 2048 appears. */
    {
        static struct game g;
        new_game(&g, 5, 0);
        memset(g.value, 0, sizeof g.value);
        g.value[0][0] = 1024;
        g.value[0][1] = 1024;
        g.state = PLAYING;
        game_turn(&g, LEFT);
        CHECK(g.state == WON && g.value[0][0] == 2048,
              "merging two 1024s into a 2048 wins");
    }

    /* Game over when the board is full and no merge is possible. */
    {
        static struct game g;
        new_game(&g, 6, 0);
        /* A checkerboard of 2 and 4 has no two adjacent equal tiles, and
         * the last move is a no-op, so the game must end. */
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                g.value[y][x] = ((x + y) % 2) ? 4 : 2;
        g.state = PLAYING;
        CHECK(!moves_possible(&g), "a full board with no equal neighbours allows no move");
        /* A move that changes nothing finds that nothing can. */
        game_turn(&g, LEFT);
        game_turn(&g, RIGHT);
        game_turn(&g, UP);
        game_turn(&g, DOWN);
        CHECK(g.state == GAME_OVER, "and the game ends");
    }

    /* A full board with one merge is not over. */
    {
        static struct game g;
        new_game(&g, 7, 0);
        for (int y = 0; y < SIZE; y++)
            for (int x = 0; x < SIZE; x++)
                g.value[y][x] = ((x + y) % 2) ? 4 : 2;
        g.value[2][2] = 2;
        g.value[2][3] = 2;
        CHECK(moves_possible(&g), "a full board with one equal pair still allows a move");
    }

    /* 200 random games: every value is a power of two (or zero), and the
     * score never decreases. */
    {
        bool sane = true;
        for (unsigned seed = 1; seed <= 200 && sane; seed++) {
            static struct game g;
            new_game(&g, seed, 0);
            int last_score = 0;
            for (int i = 0; i < 400 && g.state != GAME_OVER && sane; i++) {
                enum dir d = (enum dir)(rng_next(&g) & 3);
                game_turn(&g, d);
                if (g.score < last_score) {
                    sane = false;
                    break;
                }
                last_score = g.score;
                for (int y = 0; y < SIZE && sane; y++)
                    for (int x = 0; x < SIZE; x++) {
                        unsigned v = g.value[y][x];
                        if (v != 0 && (v & (v - 1)) != 0) {
                            sane = false;
                            break;
                        }
                    }
            }
        }
        CHECK(sane, "200 random games: every tile is a power of two, score never drops");
    }

    /* Rows through the whole board's slide (check_row: LEFT on row 0). */
    {
        static const unsigned b1[SIZE] = { 0, 2, 2, 4 }, a1[SIZE] = { 4, 4, 0, 0 };
        check_row(b1, a1, 4, "[. 2 2 4] -> [4 4 . .]: the new 4 does not merge with the old");
        static const unsigned b2[SIZE] = { 8, 8, 8, 8 }, a2[SIZE] = { 16, 16, 0, 0 };
        check_row(b2, a2, 32, "[8 8 8 8] -> [16 16 . .], +32");
        static const unsigned b3[SIZE] = { 2, 4, 2, 4 }, a3[SIZE] = { 2, 4, 2, 4 };
        check_row(b3, a3, 0, "[2 4 2 4] stays, and does not count as a move");
    }

    /* Renderer: the board on screen matches the board in memory. */
    {
        static struct game g;
        new_game(&g, 8, 0);
        g.value[0][0] = 2;
        g.value[1][1] = 16;
        g.value[2][2] = 128;
        g.value[3][3] = 2048;
        build_frame(&g);
        g.value[0][3] = 131072;
        build_frame(&g);
        /* The middle row of each tile holds its number, centred. */
        int mid0 = tile_sy(0) + TILE_H / 2;
        CHECK(screen[mid0][tile_sx(0) + 3].ch == '2' && screen[mid0][tile_sx(0) + 2].ch == ' ' &&
                  screen[mid0][tile_sx(0) + 4].ch == ' ' && screen[mid0][tile_sx(0)].ch == '|' &&
                  screen[mid0][tile_sx(0) + TILE_W - 1].ch == '|' &&
                  screen[tile_sy(0)][tile_sx(0)].ch == '+' &&
                  screen[tile_sy(0)][tile_sx(0) + 1].ch == '-' &&
                  screen[mid0][tile_sx(0) + 3].colour == C_TILE_2,
              "the tile 2 is a box in its colour, the number centred");
        int mid1 = tile_sy(1) + TILE_H / 2;
        CHECK(screen[mid1][tile_sx(1) + 3].ch == '1' && screen[mid1][tile_sx(1) + 4].ch == '6',
              "16 is centred too");
        int mid3 = tile_sy(3) + TILE_H / 2;
        CHECK(memcmp((char[]){ screen[mid3][tile_sx(3) + 2].ch, screen[mid3][tile_sx(3) + 3].ch,
                               screen[mid3][tile_sx(3) + 4].ch, screen[mid3][tile_sx(3) + 5].ch },
                     "2048", 4) == 0 &&
                  screen[mid3][tile_sx(3) + 1].ch == ' ' && screen[mid3][tile_sx(3) + 6].ch == ' ',
              "2048 fits whole, with room on both sides");
        char big[8];
        for (int i = 0; i < 6; i++)
            big[i] = screen[mid0][tile_sx(3) + 1 + i].ch;
        big[6] = '\0';
        CHECK(strcmp(big, "131072") == 0 && screen[mid0][tile_sx(3)].ch == '|' &&
                  screen[mid0][tile_sx(3) + 7].ch == '|',
              "and so does 131072, the largest tile possible, inside the box");
        bool fg_only = true;
        for (int c = 0; c < C_COUNT; c++)
            fg_only &= strstr(colour_code[c], ";4") == NULL && strstr(colour_code[c], ";10") == NULL &&
                       strstr(colour_code[c], ";7") == NULL;
        CHECK(fg_only, "the colours are foreground only (what Kovalen's Terminal draws)");
        CHECK(screen[tile_sy(0)][tile_sx(0) + TILE_W].colour == C_NONE &&
                  screen[tile_sy(0) + TILE_H][tile_sx(0)].colour == C_NONE,
              "a gap separates the tiles, across and down");
    }
    {
        static struct game g;
        char line[sizeof message_shown];
        bool fits = SCREEN_W <= NEED_COLS;
        new_game(&g, 9, 0);
        g.score = g.best = 9999999;
        hud_line(&g, line, sizeof line);
        fits &= strlen(line) <= NEED_COLS;
        for (int st = PLAYING; st <= GAME_OVER; st++) {
            g.state = (enum state)st;
            message_line(&g, line, sizeof line);
            size_t visible = 0;
            for (const char *p = line; *p; p++) {
                if (*p == 0x1b) {
                    while (*p && *p != 'm')
                        p++;
                    if (!*p)
                        break;
                    continue;
                }
                visible++;
            }
            fits &= visible <= NEED_COLS;
        }
        CHECK(fits, "the board, the score line and every message fit the width checked");
    }

    /* Keys. */
    {
        int pipefd[2];
        if (pipe(pipefd) == 0) {
            static const char typed[] = "\x1b[A\x1b[B\x1b[C\x1b[Dwasdrq";
            bool written = write(pipefd[1], typed, sizeof typed - 1) == (ssize_t)(sizeof typed - 1);
            close(pipefd[1]);
            int saved_stdin = dup(0);
            dup2(pipefd[0], 0);
            enum key keys[16];
            int n = read_keys(keys, 16);
            dup2(saved_stdin, 0);
            close(saved_stdin);
            close(pipefd[0]);
            static const enum key want[] = { K_UP, K_DOWN, K_RIGHT, K_LEFT,
                                             K_UP, K_LEFT, K_DOWN, K_RIGHT,
                                             K_RESTART, K_QUIT };
            CHECK(written && n == 10 && memcmp(keys, want, sizeof want) == 0,
                  "arrows, WASD, R and Q are read as keys");
        } else {
            CHECK(false, "a pipe for the key check");
        }
    }

    if (failures) {
        printf("g2048 selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("g2048 selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: g2048              play (arrows or WASD, R restart, Q quit)\n"
               "       g2048 --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: g2048 [--selftest | --help]\n");
        return 2;
    }
    return play();
}