/*
 * snake - a small snake game for Kovalen's terminal.
 *
 *   snake              play: arrows or WASD steer, P pauses, Q quits;
 *                      after a crash R plays again
 *   snake --selftest   the game's rules, played through without a screen
 *                      (app.conf's selftest line: Kovalen's app test runner
 *                      runs it installed); exit 0 when all pass
 *   snake --help       this
 *
 * Eat the stars to grow; each one is a point and the snake gets a little
 * faster. Hitting a wall or yourself ends the game.
 *
 * HOW: a plain C program with Kovalen's musl. The terminal is put in raw
 * mode (termios: no line editing, no echo) and read without waiting; the
 * screen is drawn with the escape sequences Kovalen's terminal knows
 * (cursor to row/column, clear, colours) - only the cells that change,
 * so nothing flickers. The game itself (struct game, game_step) knows
 * nothing about the terminal, which is what the self-test checks.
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

#define W_MAX   60                      /* the field, at most (inside the walls) */
#define H_MAX   20
#define W_MIN   12
#define H_MIN   8
#define CELLS   (W_MAX * H_MAX)
#define START_LENGTH 4
#define TICK_START_MS 150
#define TICK_MIN_MS   60

/* ------------------------------------------------------------ the game -- */

enum dir { UP, RIGHT, DOWN, LEFT };
enum state { PLAYING, CRASHED };

struct point {
    int x, y;
};

struct game {
    int w, h;                           /* the field inside the walls */
    struct point body[CELLS];           /* body[0] is the head */
    int length;
    int grow;                           /* cells still to grow */
    enum dir dir, next;
    struct point food;
    int score;
    enum state state;
    unsigned seed;
};

static unsigned next_random(struct game *g)
{
    g->seed = g->seed * 1103515245u + 12345u;
    return (g->seed >> 16) & 0x7FFF;
}

static bool on_snake(const struct game *g, struct point p, int from)
{
    for (int i = from; i < g->length; i++)
        if (g->body[i].x == p.x && g->body[i].y == p.y)
            return true;
    return false;
}

/* Food on a free cell (there is always one: the field is never full
 * before a crash ends it, see game_step). */
static void place_food(struct game *g)
{
    int free_cells = g->w * g->h - g->length;
    if (free_cells <= 0) {
        g->food = (struct point){ -1, -1 };
        return;
    }
    int n = (int)(next_random(g) % (unsigned)free_cells);
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++) {
            struct point p = { x, y };
            if (on_snake(g, p, 0))
                continue;
            if (n-- == 0) {
                g->food = p;
                return;
            }
        }
}

static void game_start(struct game *g, int w, int h, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->w = w;
    g->h = h;
    g->seed = seed;
    g->length = START_LENGTH;
    for (int i = 0; i < g->length; i++)
        g->body[i] = (struct point){ w / 2 - i, h / 2 };   /* heading right */
    g->dir = g->next = RIGHT;
    g->state = PLAYING;
    place_food(g);
}

/* A turn takes effect at the next step; turning straight back is ignored
 * (the snake would bite its own neck). */
static void game_turn(struct game *g, enum dir d)
{
    if ((d + 2) % 4 != g->dir)
        g->next = d;
}

/* One step. Returns true if the snake ate. *vacated gets the tail cell it
 * left (x -1 if none: it grew). */
static bool game_step(struct game *g, struct point *vacated)
{
    vacated->x = -1;
    if (g->state != PLAYING)
        return false;
    g->dir = g->next;
    struct point head = g->body[0];
    head.x += g->dir == RIGHT ? 1 : g->dir == LEFT ? -1 : 0;
    head.y += g->dir == DOWN ? 1 : g->dir == UP ? -1 : 0;
    if (head.x < 0 || head.y < 0 || head.x >= g->w || head.y >= g->h) {
        g->state = CRASHED;
        return false;
    }
    /* Moving into the cell the tail leaves this step is allowed. */
    bool tail_moves = g->grow == 0;
    if (on_snake(g, head, 0) &&
        !(tail_moves && head.x == g->body[g->length - 1].x &&
          head.y == g->body[g->length - 1].y)) {
        g->state = CRASHED;
        return false;
    }
    if (tail_moves)
        *vacated = g->body[g->length - 1];
    else {
        g->grow--;
        g->length++;
    }
    memmove(&g->body[1], &g->body[0], (size_t)(g->length - 1) * sizeof g->body[0]);
    g->body[0] = head;
    bool ate = head.x == g->food.x && head.y == g->food.y;
    if (ate) {
        g->score++;
        g->grow += 1;
        if (g->length + g->grow >= g->w * g->h)
            g->state = CRASHED;         /* the field is full: the game is won, and over */
        else
            place_food(g);
    }
    return ate;
}

static int tick_ms(const struct game *g)
{
    int t = TICK_START_MS - g->score * 4;
    return t < TICK_MIN_MS ? TICK_MIN_MS : t;
}

/* ---------------------------------------------------------- the screen -- */

#define GREEN   "\x1b[32m"
#define BGREEN  "\x1b[92m"
#define BRED    "\x1b[91m"
#define GREY    "\x1b[90m"
#define BOLD    "\x1b[1m"
#define RESET   "\x1b[0m"

static struct termios saved;
static bool raw;

static void restore_terminal(void)
{
    if (raw) {
        tcsetattr(0, TCSAFLUSH, &saved);
        raw = false;
        /* Only once: atexit calls this again after the goodbye line. */
        printf(RESET "\x1b[2J\x1b[1;1H");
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
    t.c_cc[VMIN] = 0;                           /* reads never wait */
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSAFLUSH, &t) != 0)
        return false;
    raw = true;
    atexit(restore_terminal);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    return true;
}

/* Screen row/column of field cell (x, y): the walls at row 2 and column 1. */
static void cell(int x, int y, const char *style, const char *text)
{
    printf("\x1b[%d;%dH%s%s" RESET, y + 3, x * 2 + 2, style, text);
}

static void draw_status(const struct game *g, int best, bool paused)
{
    printf("\x1b[1;1H\x1b[2K" BOLD "SNAKE" RESET "   Score: " BGREEN "%d" RESET
           "   Best: %d   %s", g->score, best,
           paused ? BRED "PAUSED" RESET " (P goes on)" : GREY "arrows/WASD, P pause, Q quit" RESET);
}

static void draw_all(const struct game *g, int best)
{
    printf(RESET "\x1b[2J");
    draw_status(g, best, false);
    for (int x = -1; x <= g->w; x++) {
        cell(x, -1, GREY, "##");
        cell(x, g->h, GREY, "##");
    }
    for (int y = 0; y < g->h; y++) {
        cell(-1, y, GREY, "##");
        cell(g->w, y, GREY, "##");
    }
    for (int i = g->length - 1; i >= 0; i--)
        cell(g->body[i].x, g->body[i].y, i == 0 ? BGREEN : GREEN, i == 0 ? "@@" : "oo");
    if (g->food.x >= 0)
        cell(g->food.x, g->food.y, BRED, "<>");
    fflush(stdout);
}

static void draw_crash(const struct game *g, bool new_best)
{
    int row = g->h / 2 + 2;
    const char *a = "  GAME OVER  ";
    const char *b = new_best ? "  A new best!  " : "";
    const char *c = "  R plays again, Q quits  ";
    int col = g->w + 2 - (int)strlen(c) / 2;
    if (col < 2)
        col = 2;
    printf("\x1b[%d;%dH" BOLD BRED "%s" RESET, row, col, a);
    if (*b)
        printf("\x1b[%d;%dH" BGREEN "%s" RESET, row + 1, col, b);
    printf("\x1b[%d;%dH%s", row + 2, col, c);
    printf("\x1b[%d;1H", g->h + 4);
    fflush(stdout);
}

/* ------------------------------------------------------------ the keys -- */

enum key { K_NONE, K_UP, K_RIGHT, K_DOWN, K_LEFT, K_PAUSE, K_QUIT, K_AGAIN };

/* The keys typed since the last look, in order, into keys[] (at most n). */
static int read_keys(enum key *keys, int n)
{
    unsigned char buf[64];
    ssize_t got = read(0, buf, sizeof buf);
    int count = 0;
    for (ssize_t i = 0; i < got && count < n; i++) {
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
            case 's': case 'S': k = K_DOWN; break;
            case 'd': case 'D': k = K_RIGHT; break;
            case 'a': case 'A': k = K_LEFT; break;
            case 'p': case 'P': case ' ': k = K_PAUSE; break;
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
    /* Two columns a cell (cells look square), the walls, the status line. */
    int w = (cols - 4) / 2, h = rows - 4;
    w = w > W_MAX ? W_MAX : w;
    h = h > H_MAX ? H_MAX : h;
    if (w < W_MIN || h < H_MIN) {
        fprintf(stderr, "snake: the terminal is too small (%dx%d; it needs %dx%d)\n", cols,
                rows, W_MIN * 2 + 4, H_MIN + 4);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "snake: it plays in a terminal (try: run snake)\n");
        return 1;
    }

    static struct game g;
    int best = 0;
    bool quit = false;
    while (!quit) {
        game_start(&g, w, h, (unsigned)time(NULL) ^ (unsigned)getpid());
        draw_all(&g, best);
        bool paused = false;
        while (!quit && g.state == PLAYING) {
            nap_ms(tick_ms(&g));
            enum key keys[16];
            int n = read_keys(keys, 16);
            for (int i = 0; i < n; i++) {
                switch (keys[i]) {
                case K_UP:    game_turn(&g, UP); break;
                case K_RIGHT: game_turn(&g, RIGHT); break;
                case K_DOWN:  game_turn(&g, DOWN); break;
                case K_LEFT:  game_turn(&g, LEFT); break;
                case K_PAUSE:
                    paused = !paused;
                    draw_status(&g, best, paused);
                    fflush(stdout);
                    break;
                case K_QUIT:  quit = true; break;
                default:      break;
                }
                /* Two turns in one tick: the first now, the next one next. */
                if (keys[i] >= K_UP && keys[i] <= K_LEFT && g.next != g.dir)
                    break;
            }
            if (paused || quit)
                continue;
            struct point old_head = g.body[0], vacated;
            bool ate = game_step(&g, &vacated);
            if (g.state != PLAYING)
                break;
            if (vacated.x >= 0)
                cell(vacated.x, vacated.y, "", "  ");
            cell(old_head.x, old_head.y, GREEN, "oo");
            cell(g.body[0].x, g.body[0].y, BGREEN, "@@");
            if (ate) {
                if (g.food.x >= 0)
                    cell(g.food.x, g.food.y, BRED, "<>");
                draw_status(&g, best, false);
            }
            printf("\x1b[%d;1H", g.h + 4);          /* the cursor out of the way */
            fflush(stdout);
        }
        if (quit)
            break;
        bool new_best = g.score > best;
        if (new_best)
            best = g.score;
        draw_status(&g, best, false);
        draw_crash(&g, new_best && g.score > 0);
        /* Play again or quit. */
        for (;;) {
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
            printf("snake selftest: FAILED: %s (%s, line %d)\n", what,           \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static int selftest(void)
{
    static struct game g;
    struct point v;

    game_start(&g, 20, 10, 1);
    CHECK(g.length == START_LENGTH && g.body[0].x == 10 && g.body[0].y == 5,
          "starts in the middle, heading right");
    CHECK(!on_snake(&g, g.food, 0) && g.food.x >= 0 && g.food.x < 20 && g.food.y >= 0 &&
              g.food.y < 10,
          "the food is on a free cell of the field");

    g.food = (struct point){ 0, 0 };    /* out of the way */
    game_step(&g, &v);
    CHECK(g.body[0].x == 11 && g.length == START_LENGTH && v.x == 7 && v.y == 5,
          "a step moves the head on and frees the tail");

    game_turn(&g, LEFT);
    game_step(&g, &v);
    CHECK(g.state == PLAYING && g.body[0].x == 12, "turning straight back is ignored");

    game_turn(&g, DOWN);
    game_step(&g, &v);
    CHECK(g.body[0].x == 12 && g.body[0].y == 6, "a turn takes effect at the next step");

    g.food = (struct point){ 12, 7 };
    bool ate = game_step(&g, &v);
    CHECK(ate && g.score == 1 && g.length == START_LENGTH && g.grow == 1,
          "eating scores a point; the snake grows from the next step");
    CHECK(!on_snake(&g, g.food, 0), "new food is not on the snake");
    g.food = (struct point){ 0, 0 };
    game_step(&g, &v);
    CHECK(g.length == START_LENGTH + 1 && v.x == -1, "then the snake is one longer");
    CHECK(tick_ms(&g) < TICK_START_MS, "and a little faster");

    /* Into the bottom wall. */
    for (int i = 0; i < 10 && g.state == PLAYING; i++)
        game_step(&g, &v);
    CHECK(g.state == CRASHED && g.body[0].y == 9, "the wall ends the game");
    CHECK(!game_step(&g, &v) && g.body[0].y == 9, "nothing moves after a crash");

    /* Into itself: a long snake turning back on its body. */
    game_start(&g, 20, 10, 2);
    g.food = (struct point){ 0, 0 };
    g.grow = 4;
    for (int i = 0; i < 4; i++)
        game_step(&g, &v);
    game_turn(&g, DOWN);
    game_step(&g, &v);
    game_turn(&g, LEFT);
    game_step(&g, &v);
    game_turn(&g, UP);
    game_step(&g, &v);
    CHECK(g.state == CRASHED, "biting itself ends the game");

    /* Chasing its own tail is allowed: the tail leaves that cell. */
    game_start(&g, 20, 10, 3);
    g.food = (struct point){ 0, 0 };
    g.length = 4;
    g.body[0] = (struct point){ 5, 5 };
    g.body[1] = (struct point){ 5, 6 };
    g.body[2] = (struct point){ 6, 6 };
    g.body[3] = (struct point){ 6, 5 };
    g.dir = g.next = UP;
    game_turn(&g, RIGHT);
    game_step(&g, &v);
    CHECK(g.state == PLAYING && g.body[0].x == 6 && g.body[0].y == 5,
          "moving into the cell the tail leaves is allowed");

    /* Food never lands on the snake, wherever it is. */
    bool food_ok = true;
    for (unsigned seed = 0; seed < 200; seed++) {
        game_start(&g, W_MIN, H_MIN, seed);
        g.grow = 30;
        for (int i = 0; i < 8; i++)
            game_step(&g, &v);
        place_food(&g);
        if (g.food.x < 0 || on_snake(&g, g.food, 0))
            food_ok = false;
    }
    CHECK(food_ok, "200 games: the food is never placed on the snake");

    /* The keys: arrows, WASD and the rest, from what a terminal sends. */
    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[A\x1b[C\x1b[B\x1b[Dwasdpqr";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == sizeof typed - 1;
        close(pipefd[1]);
        int saved_stdin = dup(0);
        dup2(pipefd[0], 0);
        enum key keys[16];
        int n = read_keys(keys, 16);
        dup2(saved_stdin, 0);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key want[] = { K_UP, K_RIGHT, K_DOWN, K_LEFT, K_UP, K_LEFT,
                                         K_DOWN, K_RIGHT, K_PAUSE, K_QUIT, K_AGAIN };
        CHECK(written && n == 11 && memcmp(keys, want, sizeof want) == 0,
              "arrows, WASD, P, Q and R are read as keys");
    } else {
        CHECK(false, "a pipe for the key check");
    }

    if (failures) {
        printf("snake selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("snake selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: snake              play (arrows or WASD, P pause, Q quit)\n"
               "       snake --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: snake [--selftest | --help]\n");
        return 2;
    }
    return play();
}
