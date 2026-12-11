/*
 * tetris - a small console Tetris game for Kovalen.
 *
 *   tetris              play: arrows or WASD move/rotate, Space drops,
 *                       P pauses, Q quits; R restarts after game over
 *   tetris --selftest   test game rules without a terminal
 *   tetris --help       show this help
 *
 * Plain C with Kovalen's musl. The game rules are independent of the
 * terminal. The terminal uses termios raw mode and ANSI cursor sequences,
 * following the same approach as the Kovalen snake example.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define BOARD_W 10
#define BOARD_H 20
#define SHAPES 7
#define TICK_START_MS 550
#define TICK_MIN_MS 75

enum state { PLAYING, GAME_OVER };

struct piece {
    int type;
    int rotation;
    int x, y;
};

struct game {
    unsigned char board[BOARD_H][BOARD_W]; /* 0 empty, otherwise piece type + 1 */
    struct piece current;
    int next_type;
    int score, lines, level;
    enum state state;
    unsigned rng;
};

/* Four rotations, each represented as four rows of four bits. */
static const uint16_t shape[SHAPES][4] = {
    { 0x00F0, 0x4444, 0x0F00, 0x2222 }, /* I */
    { 0x0066, 0x0066, 0x0066, 0x0066 }, /* O */
    { 0x0072, 0x0262, 0x0270, 0x0232 }, /* T */
    { 0x0036, 0x0462, 0x0360, 0x0231 }, /* S */
    { 0x0063, 0x0264, 0x0630, 0x0132 }, /* Z */
    { 0x0071, 0x0226, 0x0470, 0x0322 }, /* J */
    { 0x0074, 0x0622, 0x0170, 0x0223 }  /* L */
};

static unsigned random_next(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng;
}

static bool occupied(int type, int rotation, int x, int y)
{
    uint16_t bits = shape[type][rotation & 3];
    return (bits & (uint16_t)(1u << (y * 4 + x))) != 0;
}

static bool fits(const struct game *g, struct piece p)
{
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            if (!occupied(p.type, p.rotation, x, y))
                continue;
            int bx = p.x + x, by = p.y + y;
            if (bx < 0 || bx >= BOARD_W || by >= BOARD_H)
                return false;
            if (by >= 0 && g->board[by][bx])
                return false;
        }
    return true;
}

static int random_type(struct game *g)
{
    return (int)(random_next(g) % SHAPES);
}

static void spawn(struct game *g)
{
    g->current = (struct piece){ g->next_type, 0, BOARD_W / 2 - 2, -1 };
    g->next_type = random_type(g);
    if (!fits(g, g->current))
        g->state = GAME_OVER;
}

static void game_start(struct game *g, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->rng = seed ? seed : 1;
    g->level = 1;
    g->state = PLAYING;
    g->next_type = random_type(g);
    spawn(g);
}

static void clear_lines(struct game *g)
{
    int cleared = 0;
    for (int y = BOARD_H - 1; y >= 0; y--) {
        bool full = true;
        for (int x = 0; x < BOARD_W; x++)
            if (!g->board[y][x]) {
                full = false;
                break;
            }
        if (!full)
            continue;
        cleared++;
        for (int row = y; row > 0; row--)
            memcpy(g->board[row], g->board[row - 1], BOARD_W);
        memset(g->board[0], 0, BOARD_W);
        y++; /* examine the row shifted down into this position */
    }
    if (cleared) {
        static const int points[] = { 0, 100, 300, 500, 800 };
        g->score += points[cleared] * g->level;
        g->lines += cleared;
        g->level = g->lines / 10 + 1;
    }
}

static void lock_piece(struct game *g)
{
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 4; x++) {
            if (!occupied(g->current.type, g->current.rotation, x, y))
                continue;
            int bx = g->current.x + x, by = g->current.y + y;
            if (by < 0) {
                g->state = GAME_OVER;
                return;
            }
            if (by >= 0 && by < BOARD_H && bx >= 0 && bx < BOARD_W)
                g->board[by][bx] = (unsigned char)(g->current.type + 1);
        }
    clear_lines(g);
    spawn(g);
}

static bool move_piece(struct game *g, int dx, int dy)
{
    struct piece p = g->current;
    p.x += dx;
    p.y += dy;
    if (!fits(g, p))
        return false;
    g->current = p;
    return true;
}

/* Simple wall kicks: try the requested rotation, then nearby horizontal
 * positions. This is deliberately smaller than the full SRS kick tables. */
static bool rotate_piece(struct game *g, int direction)
{
    struct piece p = g->current;
    p.rotation = (p.rotation + (direction > 0 ? 1 : 3)) & 3;
    if (fits(g, p)) {
        g->current = p;
        return true;
    }
    p.x--;
    if (fits(g, p)) {
        g->current = p;
        return true;
    }
    p.x += 2;
    if (fits(g, p)) {
        g->current = p;
        return true;
    }
    return false;
}

static void hard_drop(struct game *g)
{
    while (move_piece(g, 0, 1))
        ;
    lock_piece(g);
}

static void game_tick(struct game *g)
{
    if (g->state != PLAYING)
        return;
    if (!move_piece(g, 0, 1))
        lock_piece(g);
}

static int tick_ms(const struct game *g)
{
    int ms = TICK_START_MS - (g->level - 1) * 45;
    return ms < TICK_MIN_MS ? TICK_MIN_MS : ms;
}

/* ------------------------------- terminal and drawing ---------------- */

#define RESET  "\x1b[0m"
#define BOLD   "\x1b[1m"
#define GREY   "\x1b[90m"
#define CYAN   "\x1b[96m"
#define YELLOW "\x1b[93m"
#define PURPLE "\x1b[95m"
#define GREEN  "\x1b[92m"
#define RED    "\x1b[91m"
#define BLUE   "\x1b[94m"
#define ORANGE "\x1b[33m"

static const char *colours[SHAPES] = {
    CYAN, YELLOW, PURPLE, GREEN, RED, BLUE, ORANGE
};

static struct termios saved_termios;
static bool terminal_raw;

static void restore_terminal(void)
{
    if (terminal_raw) {
        (void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_termios);
        terminal_raw = false;
    /* Only once: atexit calls this again after play() said goodbye. */
        printf(RESET "\x1b[?25h\x1b[2J\x1b[H");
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
    if (tcgetattr(STDIN_FILENO, &saved_termios) != 0)
        return false;
    struct termios t = saved_termios;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &t) != 0)
        return false;
    terminal_raw = true;
    atexit(restore_terminal);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    return true;
}

enum key { K_NONE, K_LEFT, K_RIGHT, K_DOWN, K_ROTATE, K_DROP,
           K_PAUSE, K_QUIT, K_RESTART };

static int read_keys(enum key *keys, int capacity)
{
    unsigned char buf[64];
    ssize_t got = read(STDIN_FILENO, buf, sizeof buf);
    if (got <= 0)
        return 0;
    int count = 0;
    for (ssize_t i = 0; i < got && count < capacity; i++) {
        enum key k = K_NONE;
        if (buf[i] == 0x1b && i + 2 < got &&
            (buf[i + 1] == '[' || buf[i + 1] == 'O')) {
            switch (buf[i + 2]) {
            case 'A': k = K_ROTATE; break;
            case 'B': k = K_DOWN; break;
            case 'C': k = K_RIGHT; break;
            case 'D': k = K_LEFT; break;
            }
            i += 2;
        } else {
            switch (buf[i]) {
            case 'a': case 'A': k = K_LEFT; break;
            case 'd': case 'D': k = K_RIGHT; break;
            case 's': case 'S': k = K_DOWN; break;
            case 'w': case 'W': k = K_ROTATE; break;
            case ' ': k = K_DROP; break;
            case 'p': case 'P': k = K_PAUSE; break;
            case 'q': case 'Q': case 0x1b: k = K_QUIT; break;
            case 'r': case 'R': k = K_RESTART; break;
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

static bool cell_in_piece(struct piece p, int bx, int by)
{
    int x = bx - p.x, y = by - p.y;
    return x >= 0 && x < 4 && y >= 0 && y < 4 &&
           occupied(p.type, p.rotation, x, y);
}

static int ghost_y(const struct game *g)
{
    struct piece p = g->current;
    while (fits(g, (struct piece){ p.type, p.rotation, p.x, p.y + 1 }))
        p.y++;
    return p.y;
}

static void draw(const struct game *g, bool paused)
{
    printf("\x1b[H");
    printf(BOLD "KOVALEN TETRIS" RESET "   Score: %d   Lines: %d   Level: %d\x1b[K\n",
           g->score, g->lines, g->level);
    printf("  +");
    for (int x = 0; x < BOARD_W; x++) printf("--");
    printf("+       NEXT\n");

    int gy = ghost_y(g);
    for (int y = 0; y < BOARD_H; y++) {
        printf("  |");
        for (int x = 0; x < BOARD_W; x++) {
            int type = g->board[y][x] ? (int)g->board[y][x] - 1 : -1;
            bool active = cell_in_piece(g->current, x, y);
            bool ghost = !active && g->state == PLAYING &&
                         cell_in_piece((struct piece){ g->current.type,
                             g->current.rotation, g->current.x, gy }, x, y);
            if (active) {
                printf("%s[]" RESET, colours[g->current.type]);
            } else if (type >= 0) {
                printf("%s[]" RESET, colours[type]);
            } else if (ghost) {
                printf(GREY "::" RESET);
            } else {
                printf("  ");
            }
        }
        printf("|");
        if (y == 1) printf("       Controls");
        if (y == 2) printf("       Arrows / WASD: move");
        if (y == 3) printf("       Up / W: rotate");
        if (y == 4) printf("       Space: hard drop");
        if (y == 5) printf("       P: pause");
        if (y == 6) printf("       Q: quit");
        if (y == 8) printf("       Next piece:");
        if (y >= 9 && y < 13) {
            printf("       ");
            for (int x = 0; x < 4; x++) {
                if (occupied(g->next_type, 0, x, y - 9))
                    printf("%s[]" RESET, colours[g->next_type]);
                else
                    printf("  ");
            }
        }
        printf("\n");
    }
    printf("  +");
    for (int x = 0; x < BOARD_W; x++) printf("--");
    printf("+\n");
    if (g->state == GAME_OVER)
        printf(BOLD RED "  GAME OVER" RESET "   Press R to restart or Q to quit.\x1b[K\n");
    else if (paused)
        printf(BOLD YELLOW "  PAUSED" RESET "   Press P to continue or Q to quit.\x1b[K\n");
    else
        printf(GREY "  Clear lines to score. Four lines at once earns a Tetris!" RESET "\x1b[K\n");
    fflush(stdout);
}

/* ----------------------------------- self-test ------------------------ */

static int failures;
#define CHECK(c, msg) do { \
    if (!(c)) { printf("tetris selftest: FAILED: %s (line %d)\n", msg, __LINE__); failures++; } \
    else printf("ok   %s\n", msg); \
} while (0)

static int selftest(void)
{
    struct game g;
    game_start(&g, 12345);
    CHECK(g.state == PLAYING, "a new game starts");
    CHECK(g.current.type >= 0 && g.current.type < SHAPES, "first piece type is valid");
    CHECK(fits(&g, g.current), "first piece fits on an empty board");

    struct piece original = g.current;
    CHECK(move_piece(&g, -1, 0), "piece moves left");
    CHECK(g.current.x == original.x - 1, "left movement updates position");
    g.current = original;
    CHECK(rotate_piece(&g, 1), "piece can rotate in open space");
    CHECK(g.current.rotation == 1, "rotation advances one quarter turn");

    game_start(&g, 7);
    while (move_piece(&g, -1, 0))
        ;
    CHECK(!move_piece(&g, -1, 0), "piece cannot move through the left wall");
    /* Fill the bottom row except for the four cells of a horizontal I. */
    for (int x = 0; x < BOARD_W; x++)
        if (x < 3 || x > 6) g.board[BOARD_H - 1][x] = 1;
    g.current = (struct piece){ 0, 0, 3, BOARD_H - 2 };
    lock_piece(&g);
    bool bottom_empty = true;
    for (int x = 0; x < BOARD_W; x++)
        if (g.board[BOARD_H - 1][x]) bottom_empty = false;
    CHECK(bottom_empty, "a completed line is cleared");
    CHECK(g.lines == 1 && g.score == 100, "single-line score is awarded");

    game_start(&g, 9);
    for (int y = 0; y < BOARD_H; y++)
        for (int x = 0; x < BOARD_W; x++)
            g.board[y][x] = 1;
    g.board[0][4] = 0;
    g.current = (struct piece){ 0, 0, 3, -1 };
    CHECK(!fits(&g, g.current), "occupied spawn area rejects a piece");

    /* Every rotation of every piece is four cells, and turning stays
     * around the same middle (no drifting sideways as it turns). */
    bool four = true, steady = true;
    for (int t = 0; t < SHAPES; t++) {
        int sx[4] = { 0 }, sy[4] = { 0 };
        for (int r = 0; r < 4; r++) {
            int count = 0;
            for (int y = 0; y < 4; y++)
                for (int x = 0; x < 4; x++)
                    if (occupied(t, r, x, y)) {
                        count++;
                        sx[r] += x;
                        sy[r] += y;
                    }
            if (count != 4)
                four = false;
        }
        /* Opposite rotations of a piece are centred within a cell. */
        for (int r = 0; r < 2; r++)
            if (abs(sx[r] - sx[r + 2]) > 4 || abs(sy[r] - sy[r + 2]) > 4)
                steady = false;
    }
    CHECK(four, "every rotation of every piece has four cells");
    CHECK(steady, "pieces turn in place instead of drifting");

    game_start(&g, 11);
    g.current = (struct piece){ 1, 0, 0, 0 };   /* an O in the corner */
    hard_drop(&g);
    CHECK(g.board[BOARD_H - 1][1] && g.board[BOARD_H - 2][2] && !g.board[BOARD_H - 3][1],
          "a hard drop lands the piece on the floor and locks it");

    game_start(&g, 12);
    for (int y = BOARD_H - 4; y < BOARD_H; y++)
        for (int x = 0; x < BOARD_W; x++)
            g.board[y][x] = x == 0 ? 0 : 1;
    g.current = (struct piece){ 0, 1, -2, BOARD_H - 4 };   /* an upright I in column 0 */
    CHECK(fits(&g, g.current), "an upright I fits the gap");
    hard_drop(&g);
    CHECK(g.lines == 4 && g.score == 800, "four lines at once score a Tetris (800)");

    game_start(&g, 13);
    g.lines = 9;
    g.level = 1;
    for (int x = 0; x < BOARD_W; x++)
        g.board[BOARD_H - 1][x] = x < 4 ? 0 : 1;
    g.current = (struct piece){ 0, 0, 0, BOARD_H - 2 };
    hard_drop(&g);
    CHECK(g.lines == 10 && g.level == 2 && tick_ms(&g) < TICK_START_MS,
          "ten lines bring level 2, which is faster");

    game_start(&g, 14);
    for (int y = 2; y < BOARD_H; y++)
        for (int x = 0; x < BOARD_W; x++)
            g.board[y][x] = (x + y) % 3 ? 1 : 0;      /* no full lines */
    for (int i = 0; i < 20 && g.state == PLAYING; i++)
        hard_drop(&g);
    CHECK(g.state == GAME_OVER, "stacking to the top ends the game");

    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[A\x1b[B\x1b[C\x1b[Da dwspqr";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == (ssize_t)(sizeof typed - 1);
        close(pipefd[1]);
        int saved_stdin = dup(STDIN_FILENO);
        dup2(pipefd[0], STDIN_FILENO);
        enum key keys[16];
        int n = read_keys(keys, 16);
        dup2(saved_stdin, STDIN_FILENO);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key expected[] = {
            K_ROTATE, K_DOWN, K_RIGHT, K_LEFT, K_LEFT, K_DROP,
            K_RIGHT, K_ROTATE, K_DOWN, K_PAUSE, K_QUIT, K_RESTART
        };
        CHECK(written && n == (int)(sizeof expected / sizeof expected[0]) &&
              memcmp(keys, expected, sizeof expected) == 0,
              "arrow keys, WASD, Space, P, Q and R are parsed");
    } else {
        CHECK(false, "key parser pipe can be created");
    }

    if (failures) {
        printf("tetris selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("tetris selftest: all checks passed\n");
    return 0;
}

/* ------------------------------------- play --------------------------- */

static int play(void)
{
    struct winsize ws = { 0 };
    int cols = 80, rows = 25;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
        ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    if (cols < 50 || rows < 25) {   /* 2 + the board's 22 + 26 of help */
        fprintf(stderr, "tetris: terminal too small (%dx%d; needs at least 50x25)\n",
                cols, rows);
        return 1;
    }
    if (!isatty(STDIN_FILENO) || !raw_terminal()) {
        fprintf(stderr, "tetris: run this game inside a terminal\n");
        return 1;
    }

    printf("\x1b[2J\x1b[?25l");
    struct game g;
    game_start(&g, (unsigned)time(NULL) ^ (unsigned)getpid());
    bool paused = false, quit = false;
    int elapsed = 0;
    draw(&g, paused);

    while (!quit) {
        nap_ms(50);
        enum key keys[16];
        int n = read_keys(keys, 16);
        bool changed = n > 0;       /* redraw only when something happened */
        for (int i = 0; i < n; i++) {
            if (keys[i] == K_QUIT) {
                quit = true;
                break;
            }
            if (g.state == GAME_OVER) {
                if (keys[i] == K_RESTART) {
                    game_start(&g, (unsigned)time(NULL) ^ (unsigned)getpid());
                    paused = false;
                    elapsed = 0;
                }
                continue;
            }
            if (keys[i] == K_PAUSE) {
                paused = !paused;
                continue;
            }
            if (paused)
                continue;
            switch (keys[i]) {
            case K_LEFT:  (void)move_piece(&g, -1, 0); break;
            case K_RIGHT: (void)move_piece(&g, 1, 0); break;
            case K_DOWN:  if (!move_piece(&g, 0, 1)) lock_piece(&g); break;
            case K_ROTATE: (void)rotate_piece(&g, 1); break;
            case K_DROP: hard_drop(&g); break;
            default: break;
            }
        }

        if (!paused && g.state == PLAYING) {
            elapsed += 50;
            if (elapsed >= tick_ms(&g)) {
                elapsed = 0;
                game_tick(&g);
                changed = true;
            }
        } else {
            elapsed = 0;
        }
        if (changed)
            draw(&g, paused);
    }

    restore_terminal();
    printf("Thanks for playing Tetris. Final score: %d\n", g.score);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 ||
                      strcmp(argv[1], "-h") == 0)) {
        printf("usage: tetris              play\n"
               "       tetris --selftest   test game rules\n"
               "Controls: arrows/WASD move, Up/W rotate, Space hard drop,\n"
               "          P pause, Q quit, R restart after game over.\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: tetris [--selftest | --help]\n");
        return 2;
    }
    return play();
}
