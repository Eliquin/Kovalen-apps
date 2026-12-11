/*
 * lightsout.c - Lights Out for Kovalen.
 *
 *   lightsout              play: a menu first (the board's size), then
 *                          arrows/WASD move, Space/Enter press, N or R a
 *                          new puzzle, M or Esc the menu, Q quits
 *   lightsout --selftest   check the game's rules without a terminal
 *   lightsout --help       show this help
 *
 * A board of lights, W wide and H tall: 3x3, 3x4, 4x4 or 5x5 from the
 * menu, or any size from 2x2 to 10x10 typed in under "Custom". Pressing
 * a light flips it and its four orthogonal neighbours. Turn every light
 * off to win. Every puzzle is made by pressing random lights on an
 * all-off board, so it can always be solved.
 *
 * The lights are drawn as large as the terminal allows (5, 3 or 1
 * characters wide, 2 or 1 rows tall); a size that doesn't fit even
 * small is refused in the menu, saying how big the terminal must be.
 *
 * The game (struct game, game_*) and the menu (struct menu, menu_*)
 * know nothing about the terminal; the self-test drives them directly.
 * The board is a double-buffered grid of coloured characters, diffed
 * against what is already shown and written in one go, so nothing
 * flickers. ASCII only.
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

#define MIN_GRID      2
#define MAX_GRID      10
#define MAX_SCRAMBLE  (MAX_GRID * MAX_GRID + 1)

enum state { PLAYING, SOLVED };

struct game {
    int w, h;                                   /* the board: w wide, h tall */
    unsigned char light[MAX_GRID][MAX_GRID];    /* [y][x]: 0 off, 1 on */
    int cx, cy;                                 /* cursor */
    int presses, moves;                         /* to scramble; by the player */
    unsigned rng;
    enum state state;
    /* The scramble, so the self-test can check it can be undone. */
    int scramble_len;
    unsigned char press_x[MAX_SCRAMBLE], press_y[MAX_SCRAMBLE];
};

static unsigned rng_next(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 16;
}

/* ------------------------------------------------------------ the rules -- */

/* Pressing (x,y) flips it and its orthogonal neighbours inside the board. */
static void press(struct game *g, int x, int y)
{
    static const int DX[5] = { 0, -1, 1, 0, 0 };
    static const int DY[5] = { 0, 0, 0, -1, 1 };
    for (int i = 0; i < 5; i++) {
        int nx = x + DX[i], ny = y + DY[i];
        if (nx >= 0 && nx < g->w && ny >= 0 && ny < g->h)
            g->light[ny][nx] ^= 1;
    }
}

static bool all_off(const struct game *g)
{
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++)
            if (g->light[y][x])
                return false;
    return true;
}

static int lit_count(const struct game *g)
{
    int n = 0;
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++)
            n += g->light[y][x] != 0;
    return n;
}

/* A new w x h puzzle: about half to all as many random presses as there
 * are lights, on an all-off board. */
static void new_puzzle(struct game *g, int w, int h, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->w = w;
    g->h = h;
    g->rng = seed ? seed : 1;
    g->cx = w / 2;
    g->cy = h / 2;
    g->state = PLAYING;

    int cells = w * h;
    int n = cells / 2 + (int)(rng_next(g) % (unsigned)(cells - cells / 2 + 1));
    for (int i = 0; i < n; i++) {
        int x = (int)(rng_next(g) % (unsigned)w);
        int y = (int)(rng_next(g) % (unsigned)h);
        press(g, x, y);
        g->press_x[g->scramble_len] = (unsigned char)x;
        g->press_y[g->scramble_len] = (unsigned char)y;
        g->scramble_len++;
    }
    /* An unlucky scramble could land on all-off; press a corner so the
     * puzzle has something to solve. */
    if (all_off(g)) {
        press(g, 0, 0);
        g->press_x[g->scramble_len] = 0;
        g->press_y[g->scramble_len] = 0;
        g->scramble_len++;
    }
    g->presses = g->scramble_len;
    g->moves = 0;
}

/* The player presses the light under the cursor. */
static void game_press(struct game *g)
{
    if (g->state != PLAYING)
        return;
    press(g, g->cx, g->cy);
    g->moves++;
    if (all_off(g))
        g->state = SOLVED;
}

static void game_move(struct game *g, int dx, int dy)
{
    int nx = g->cx + dx, ny = g->cy + dy;
    if (nx < 0 || nx >= g->w || ny < 0 || ny >= g->h)
        return;
    g->cx = nx;
    g->cy = ny;
}

/* ----------------------------------------------------------- the layout -- */

/* Row 0 the HUD, row 1 empty, then the board: each light cell_w
 * characters wide and cell_h rows tall, a gap of one column and one row
 * between lights; then the help line. */
#define GRID_X     2
#define GRID_Y     2
#define NEED_COLS  50           /* the HUD, the help and the menu fit */
#define NEED_ROWS  16           /* the menu fits */
#define SCR_W      (GRID_X + MAX_GRID * 6)
#define SCR_H      (GRID_Y + MAX_GRID * 3)
#define HELP_TEXT  "Arrows move  Space press  N new  M menu  Q quit"

struct layout {
    int cell_w, cell_h;
    int width;                  /* columns the board uses */
    int help_row;               /* 0-based row of the help line */
};

static int light_sx(const struct layout *l, int x) { return GRID_X + x * (l->cell_w + 1); }
static int light_sy(const struct layout *l, int y) { return GRID_Y + y * (l->cell_h + 1); }

/* The largest lights for a w x h board in a cols x rows terminal; false
 * if even the smallest don't fit. */
static bool layout_for(int w, int h, int cols, int rows, struct layout *out)
{
    static const int widths[] = { 5, 3, 1 }, heights[] = { 2, 1 };
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++) {
            struct layout l = { widths[i], heights[j], 0, 0 };
            l.width = GRID_X + w * (widths[i] + 1) - 1;
            l.help_row = GRID_Y + h * (heights[j] + 1);
            if (l.width <= cols && l.help_row + 1 <= rows) {
                *out = l;
                return true;
            }
        }
    return false;
}

/* The smallest terminal a w x h board needs. */
static void needed_terminal(int w, int h, int *cols, int *rows)
{
    int c = GRID_X + w * 2 - 1, r = GRID_Y + h * 2 + 1;
    *cols = c < NEED_COLS ? NEED_COLS : c;
    *rows = r < NEED_ROWS ? NEED_ROWS : r;
}

/* ------------------------------------------------------------- the menu -- */

#define PRESETS 4
static const int preset_w[PRESETS] = { 3, 3, 4, 5 };
static const int preset_h[PRESETS] = { 3, 4, 4, 5 };
#define MENU_ITEMS (PRESETS + 1)                /* the presets, then Custom */

enum menu_mode { MENU_LIST, MENU_WIDTH, MENU_HEIGHT };

struct menu {
    enum menu_mode mode;
    int sel;                    /* 0 .. MENU_ITEMS-1 */
    char input[4];              /* digits typed for the custom size */
    int custom_w;               /* the width, once typed */
    char message[80];           /* a refusal, shown under the menu */
};

enum key { K_NONE, K_UP, K_LEFT, K_DOWN, K_RIGHT, K_PRESS, K_NEW, K_MENU, K_ESC, K_QUIT,
           K_DIGIT, K_BACK };

struct keypress {
    enum key k;
    char ch;                    /* K_DIGIT: '0'..'9' */
};

static void menu_init(struct menu *m)
{
    memset(m, 0, sizeof *m);
    m->sel = PRESETS - 1;       /* 5x5, the classic */
}

/* The typed number, or -1. */
static int menu_number(const struct menu *m)
{
    if (m->input[0] == '\0')
        return -1;
    return atoi(m->input);
}

/* A key in the menu. Returns 1 when a size is chosen (*w, *h), -1 to
 * quit, 0 otherwise. `cols` and `rows`: the terminal, to refuse a size
 * that doesn't fit. */
static int menu_key(struct menu *m, struct keypress kp, int cols, int rows, int *w, int *h)
{
    int cw = 0, ch = 0;
    struct layout l;
    if (m->mode == MENU_LIST) {
        int pick = -1;
        switch (kp.k) {
        case K_UP:   m->sel = (m->sel + MENU_ITEMS - 1) % MENU_ITEMS; m->message[0] = '\0'; break;
        case K_DOWN: m->sel = (m->sel + 1) % MENU_ITEMS; m->message[0] = '\0'; break;
        case K_PRESS: pick = m->sel; break;
        case K_DIGIT:
            if (kp.ch >= '1' && kp.ch < '1' + MENU_ITEMS)
                pick = m->sel = kp.ch - '1';
            break;
        case K_QUIT: case K_ESC: return -1;
        default: break;
        }
        if (pick < 0)
            return 0;
        m->message[0] = '\0';
        if (pick == PRESETS) {
            m->mode = MENU_WIDTH;
            m->input[0] = '\0';
            return 0;
        }
        cw = preset_w[pick];
        ch = preset_h[pick];
    } else {
        size_t len = strlen(m->input);
        switch (kp.k) {
        case K_DIGIT:
            if (len < 2) {
                m->input[len] = kp.ch;
                m->input[len + 1] = '\0';
            }
            m->message[0] = '\0';
            return 0;
        case K_BACK:
            if (len > 0)
                m->input[len - 1] = '\0';
            return 0;
        case K_ESC:
            m->mode = MENU_LIST;
            m->message[0] = '\0';
            return 0;
        case K_QUIT:
            return -1;
        case K_PRESS:
            break;
        default:
            return 0;
        }
        int v = menu_number(m);
        if (v < MIN_GRID || v > MAX_GRID) {
            snprintf(m->message, sizeof m->message, "Type a number from %d to %d", MIN_GRID,
                     MAX_GRID);
            m->input[0] = '\0';
            return 0;
        }
        if (m->mode == MENU_WIDTH) {
            m->custom_w = v;
            m->mode = MENU_HEIGHT;
            m->input[0] = '\0';
            return 0;
        }
        cw = m->custom_w;
        ch = v;
        m->input[0] = '\0';
        m->mode = MENU_LIST;
    }
    if (!layout_for(cw, ch, cols, rows, &l)) {
        int nc, nr;
        needed_terminal(cw, ch, &nc, &nr);
        snprintf(m->message, sizeof m->message, "%dx%d needs a terminal of %dx%d", cw, ch, nc,
                 nr);
        return 0;
    }
    *w = cw;
    *h = ch;
    return 1;
}

/* The menu as lines of text (with colours), up to `max` of them. */
static int menu_lines(const struct menu *m, char lines[][96], int max)
{
    int n = 0;
#define LINE(...) do { if (n < max) snprintf(lines[n++], 96, __VA_ARGS__); } while (0)
    LINE("\x1b[1;93mLIGHTS OUT\x1b[0m");
    LINE("%s", "");
    LINE("Choose the board (wide x tall):");
    LINE("%s", "");
    for (int i = 0; i < MENU_ITEMS; i++) {
        bool on = i == m->sel;
        char label[40];
        if (i < PRESETS)
            snprintf(label, sizeof label, "%d x %d", preset_w[i], preset_h[i]);
        else
            snprintf(label, sizeof label, "Custom...");
        LINE("  %s%d  %s%s", on ? "\x1b[1;96m> " : "  ", i + 1, label, on ? " \x1b[0m" : "");
    }
    LINE("%s", "");
    if (m->mode == MENU_WIDTH)
        LINE("  Width  (%d-%d): \x1b[1m%s_\x1b[0m", MIN_GRID, MAX_GRID, m->input);
    else if (m->mode == MENU_HEIGHT)
        LINE("  Width %d, height (%d-%d): \x1b[1m%s_\x1b[0m", m->custom_w, MIN_GRID, MAX_GRID,
             m->input);
    else
        LINE("%s", "");
    LINE("  \x1b[1;91m%s\x1b[0m", m->message);
    LINE("%s", "");
    if (m->mode == MENU_LIST)
        LINE("\x1b[90mUp/Down choose  Enter start  1-5 pick  Q quit\x1b[0m");
    else
        LINE("\x1b[90mType the number, Enter  Backspace fix  Esc back\x1b[0m");
#undef LINE
    return n;
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_OFF, C_ON, C_CURSOR_OFF, C_CURSOR_ON, C_COUNT };

static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",
    [C_OFF] = "\x1b[0;90m",             /* dim dots for off */
    [C_ON] = "\x1b[0;1;93m",            /* bright yellow for on */
    /* The cursor: a colour of its own and brackets, not reverse video
     * (Kovalen's Terminal draws foreground colours only). */
    [C_CURSOR_OFF] = "\x1b[0;36m",      /* cyan */
    [C_CURSOR_ON] = "\x1b[0;1;96m",     /* bright cyan */
};

struct cell {
    char ch;
    unsigned char colour;
};

static struct cell screen[SCR_H][SCR_W];
static struct cell shown[SCR_H][SCR_W];
static char hud_shown[128];
static bool help_shown;

static void build_frame(const struct game *g, const struct layout *l)
{
    for (int y = 0; y < SCR_H; y++)
        for (int x = 0; x < SCR_W; x++)
            screen[y][x] = (struct cell){ ' ', C_NONE };
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++) {
            bool cur = (x == g->cx && y == g->cy);
            bool on = g->light[y][x] != 0;
            struct cell c = {
                on ? '#' : '.',
                (unsigned char)(cur ? (on ? C_CURSOR_ON : C_CURSOR_OFF)
                                    : (on ? C_ON : C_OFF))
            };
            for (int dy = 0; dy < l->cell_h; dy++)
                for (int dx = 0; dx < l->cell_w; dx++)
                    screen[light_sy(l, y) + dy][light_sx(l, x) + dx] = c;
            if (cur) {
                /* Brackets round the cursor's light: in the gaps beside
                 * it when the light is one character wide. */
                int left = light_sx(l, x), right = left + l->cell_w - 1;
                if (l->cell_w == 1) {
                    left--;
                    right++;
                }
                for (int dy = 0; dy < l->cell_h; dy++) {
                    screen[light_sy(l, y) + dy][left] = (struct cell){ '[', c.colour };
                    screen[light_sy(l, y) + dy][right] = (struct cell){ ']', c.colour };
                }
            }
        }
}

static void hud_line(const struct game *g, char *out, size_t size)
{
    if (g->state == SOLVED)
        snprintf(out, size, "LIGHTS OUT %dx%d  SOLVED in %d moves!", g->w, g->h, g->moves);
    else
        snprintf(out, size, "LIGHTS OUT %dx%d  Lit %d  Moves %d", g->w, g->h, lit_count(g),
                 g->moves);
}

static void show_frame(const struct game *g, const struct layout *l)
{
    static char out[SCR_W * SCR_H * 24 + 512];
    size_t n = 0;

    char line[sizeof hud_shown];
    hud_line(g, line, sizeof line);
    if (strcmp(line, hud_shown) != 0) {
        n += (size_t)snprintf(out + n, sizeof out - n,
                              "\x1b[1;1H\x1b[0;1;96m%s\x1b[0m\x1b[K", line);
        strcpy(hud_shown, line);
    }
    if (!help_shown) {
        n += (size_t)snprintf(out + n, sizeof out - n, "\x1b[%d;1H\x1b[0;90m%s\x1b[0m\x1b[K",
                              l->help_row + 1, HELP_TEXT);
        help_shown = true;
    }

    /* The board's rows only: the HUD and help lines are written above. */
    int last = -1, cx = -1, cy = -1;
    for (int y = GRID_Y; y < l->help_row; y++)
        for (int x = 0; x < SCR_W; x++) {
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

/* Everything off the screen, and forget what was shown. */
static void clear_screen(void)
{
    memset(shown, 0, sizeof shown);
    hud_shown[0] = '\0';
    help_shown = false;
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
        } else if (buf[i] >= '0' && buf[i] <= '9') {
            kp.k = K_DIGIT;
            kp.ch = (char)buf[i];
        } else {
            switch (buf[i]) {
            case 'w': case 'W': kp.k = K_UP; break;
            case 'a': case 'A': kp.k = K_LEFT; break;
            case 's': case 'S': kp.k = K_DOWN; break;
            case 'd': case 'D': kp.k = K_RIGHT; break;
            case ' ': case '\n': case '\r': kp.k = K_PRESS; break;
            case 'n': case 'N': case 'r': case 'R': kp.k = K_NEW; break;
            case 'm': case 'M': kp.k = K_MENU; break;
            case 0x7f: case 0x08: kp.k = K_BACK; break;
            case 0x1b: kp.k = K_ESC; break;
            case 'q': case 'Q': kp.k = K_QUIT; break;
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
    if (cols < NEED_COLS || rows < NEED_ROWS) {
        fprintf(stderr, "lightsout: the terminal is too small (%dx%d; it needs %dx%d)\n",
                cols, rows, NEED_COLS, NEED_ROWS);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "lightsout: it plays in a terminal (try: run lightsout)\n");
        return 1;
    }

    static struct game g;
    static struct menu m;
    struct layout l = { 0 };
    bool quit = false, in_menu = true;
    menu_init(&m);
    clear_screen();
    show_menu(&m);

    while (!quit) {
        nap_ms(30);
        struct keypress keys[16];
        int n = read_keys(keys, 16);
        bool changed = false;
        for (int i = 0; i < n && !quit; i++) {
            if (in_menu) {
                int w, h;
                int r = menu_key(&m, keys[i], cols, rows, &w, &h);
                if (r < 0) {
                    quit = true;
                } else if (r > 0) {
                    layout_for(w, h, cols, rows, &l);
                    new_puzzle(&g, w, h, fresh_seed());
                    in_menu = false;
                    clear_screen();
                }
                changed = true;
                continue;
            }
            switch (keys[i].k) {
            case K_QUIT:
                quit = true;
                break;
            case K_MENU: case K_ESC:
                in_menu = true;
                clear_screen();
                break;
            case K_NEW:
                new_puzzle(&g, g.w, g.h, fresh_seed());
                break;
            case K_UP:    game_move(&g, 0, -1); break;
            case K_DOWN:  game_move(&g, 0, 1);  break;
            case K_LEFT:  game_move(&g, -1, 0); break;
            case K_RIGHT: game_move(&g, 1, 0);  break;
            case K_PRESS: game_press(&g);       break;
            default: break;
            }
            changed = true;
        }
        if (changed && !quit) {
            if (in_menu) {
                show_menu(&m);
            } else {
                build_frame(&g, &l);
                show_frame(&g, &l);
            }
        }
    }

    restore_terminal();
    printf("Thanks for playing Lights Out.\n");
    return 0;
}

/* ------------------------------------------------------------ selftest -- */

static int failures;

#define CHECK(condition, what)                                                   \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("lightsout selftest: FAILED: %s (%s, line %d)\n", what,        \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

static struct keypress key(enum key k)
{
    return (struct keypress){ k, 0 };
}

static struct keypress digit(char c)
{
    return (struct keypress){ K_DIGIT, c };
}

/* Visible width of a line: less its colour codes. */
static size_t visible_len(const char *s)
{
    size_t n = 0;
    while (*s) {
        if (*s == 0x1b) {
            while (*s && *s != 'm')
                s++;
            if (*s)
                s++;
            continue;
        }
        n++;
        s++;
    }
    return n;
}

static int selftest(void)
{
    static struct game g;

    /* pressing flips exactly the five relevant cells */
    new_puzzle(&g, 5, 5, 1);
    memset(g.light, 0, sizeof g.light);
    press(&g, 2, 2);
    CHECK(lit_count(&g) == 5, "pressing the centre turns on five lights (self plus four neighbours)");
    CHECK(g.light[2][2] && g.light[1][2] && g.light[3][2] && g.light[2][1] && g.light[2][3],
          "and they are the expected cells");
    CHECK(!g.light[0][0] && !g.light[2][0] && !g.light[4][4], "and no others");

    /* pressing a corner touches only three cells */
    memset(g.light, 0, sizeof g.light);
    press(&g, 0, 0);
    CHECK(lit_count(&g) == 3 && g.light[0][0] && g.light[0][1] && g.light[1][0] &&
              !g.light[1][1] && !g.light[0][2],
          "pressing a corner turns on three lights: the corner and its two neighbours");

    /* a board that is wider than tall: the edges are its own */
    new_puzzle(&g, 3, 4, 1);
    memset(g.light, 0, sizeof g.light);
    press(&g, 2, 3);
    CHECK(lit_count(&g) == 3 && g.light[3][2] && g.light[2][2] && g.light[3][1] &&
              !g.light[3][3] && !g.light[4][2],
          "on a 3x4 board the bottom-right corner is (2,3), with nothing past it");

    /* pressing the same cell twice restores the board exactly */
    new_puzzle(&g, 5, 5, 2);
    struct game copy = g;
    press(&g, 3, 1);
    press(&g, 3, 1);
    CHECK(memcmp(copy.light, g.light, sizeof g.light) == 0,
          "pressing the same cell twice restores the board");

    /* every generated puzzle, of every size, is solvable and not solved */
    bool all_solvable = true, all_inside = true;
    for (int w = MIN_GRID; w <= MAX_GRID; w++)
        for (int h = MIN_GRID; h <= MAX_GRID; h++)
            for (unsigned seed = 1; seed <= 20; seed++) {
                static struct game p;
                new_puzzle(&p, w, h, seed * 7919u + (unsigned)(w * 31 + h));
                if (all_off(&p))
                    all_solvable = false;
                for (int y = 0; y < MAX_GRID; y++)
                    for (int x = 0; x < MAX_GRID; x++)
                        if (p.light[y][x] && (x >= w || y >= h))
                            all_inside = false;
                for (int i = p.scramble_len - 1; i >= 0; i--)
                    press(&p, p.press_x[i], p.press_y[i]);
                if (!all_off(&p))
                    all_solvable = false;
            }
    CHECK(all_solvable, "every size from 2x2 to 10x10, 20 puzzles each: lit, and solvable");
    CHECK(all_inside, "and no light is ever lit outside the board");

    /* solving is detected exactly when all lights are off */
    new_puzzle(&g, 5, 5, 3);
    memset(g.light, 0, sizeof g.light);
    g.light[0][0] = g.light[0][1] = g.light[1][0] = 1;  /* what pressing (0,0) flips */
    g.cx = g.cy = 0;
    g.state = PLAYING;
    g.moves = 0;
    game_press(&g);
    CHECK(g.state == SOLVED && all_off(&g) && g.moves == 1,
          "pressing the last lit lights solves the puzzle");

    /* cursor movement stops at the edges of the board's own size */
    new_puzzle(&g, 3, 4, 4);
    g.cx = 0;
    g.cy = 0;
    game_move(&g, -1, 0);
    game_move(&g, 0, -1);
    CHECK(g.cx == 0 && g.cy == 0, "the cursor does not leave the top-left corner");
    g.cx = 2;
    g.cy = 3;
    game_move(&g, 1, 0);
    game_move(&g, 0, 1);
    CHECK(g.cx == 2 && g.cy == 3, "nor the bottom-right corner of a 3x4 board");

    /* pressing does nothing once solved */
    new_puzzle(&g, 5, 5, 5);
    memset(g.light, 0, sizeof g.light);
    g.state = SOLVED;
    g.moves = 0;
    game_press(&g);
    CHECK(g.moves == 0 && all_off(&g), "pressing after solving changes nothing");

    /* the menu: presets */
    struct menu m;
    int w = 0, h = 0;
    menu_init(&m);
    CHECK(m.sel == PRESETS - 1, "the menu starts on 5 x 5");
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 1 && w == 5 && h == 5,
          "Enter starts a 5x5 board");
    menu_init(&m);
    menu_key(&m, key(K_UP), 80, 25, &w, &h);
    menu_key(&m, key(K_UP), 80, 25, &w, &h);
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 1 && w == 3 && h == 4,
          "Up twice, Enter: 3 wide, 4 tall");
    menu_init(&m);
    CHECK(menu_key(&m, digit('1'), 80, 25, &w, &h) == 1 && w == 3 && h == 3,
          "the digit 1 picks 3x3 at once");
    CHECK(menu_key(&m, digit('3'), 80, 25, &w, &h) == 1 && w == 4 && h == 4,
          "and 3 picks 4x4");
    menu_init(&m);
    menu_key(&m, key(K_DOWN), 80, 25, &w, &h);
    CHECK(m.sel == PRESETS, "Down from 5x5 is Custom");
    menu_key(&m, key(K_DOWN), 80, 25, &w, &h);
    CHECK(m.sel == 0, "and Down again comes round to 3x3");
    CHECK(menu_key(&m, key(K_QUIT), 80, 25, &w, &h) == -1, "Q in the menu quits");

    /* the menu: a custom size */
    menu_init(&m);
    w = h = 0;
    CHECK(menu_key(&m, digit('5'), 80, 25, &w, &h) == 0 && m.mode == MENU_WIDTH,
          "Custom (5) asks for the width");
    menu_key(&m, digit('7'), 80, 25, &w, &h);
    menu_key(&m, key(K_PRESS), 80, 25, &w, &h);
    CHECK(m.mode == MENU_HEIGHT && m.custom_w == 7, "7, Enter: then the height");
    menu_key(&m, digit('9'), 80, 25, &w, &h);
    menu_key(&m, key(K_BACK), 80, 25, &w, &h);
    menu_key(&m, digit('2'), 80, 25, &w, &h);
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 1 && w == 7 && h == 2,
          "9, Backspace, 2, Enter: a 7x2 board");
    menu_init(&m);
    menu_key(&m, digit('5'), 80, 25, &w, &h);
    menu_key(&m, digit('1'), 80, 25, &w, &h);
    menu_key(&m, digit('1'), 80, 25, &w, &h);
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 0 && m.mode == MENU_WIDTH &&
              m.message[0] != '\0',
          "a width of 11 is refused, with a message, and asked again");
    menu_key(&m, digit('1'), 80, 25, &w, &h);
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 0 && m.mode == MENU_WIDTH,
          "and so is 1");
    CHECK(menu_key(&m, key(K_PRESS), 80, 25, &w, &h) == 0 && m.mode == MENU_WIDTH,
          "and nothing typed at all");
    menu_key(&m, key(K_ESC), 80, 25, &w, &h);
    CHECK(m.mode == MENU_LIST, "Esc goes back to the list");
    menu_init(&m);
    w = h = 0;
    menu_key(&m, digit('5'), 80, 25, &w, &h);
    menu_key(&m, digit('1'), 80, 25, &w, &h);
    menu_key(&m, digit('0'), 80, 25, &w, &h);
    menu_key(&m, key(K_PRESS), 80, 25, &w, &h);
    menu_key(&m, digit('1'), 80, 25, &w, &h);
    menu_key(&m, digit('0'), 80, 25, &w, &h);
    CHECK(menu_key(&m, key(K_PRESS), 50, 16, &w, &h) == 0 && strstr(m.message, "needs") &&
              w == 0,
          "10x10 in a 50x16 terminal is refused, saying what it needs");

    /* layouts */
    struct layout l;
    bool fits = true;
    for (int a = MIN_GRID; a <= MAX_GRID; a++)
        for (int b = MIN_GRID; b <= MAX_GRID; b++) {
            int nc, nr;
            needed_terminal(a, b, &nc, &nr);
            fits &= layout_for(a, b, nc, nr, &l) && l.width <= nc && l.help_row < nr;
            fits &= layout_for(a, b, 80, 25, &l);
        }
    CHECK(fits, "every size fits the terminal it says it needs, and an 80x25 one");
    CHECK(layout_for(5, 5, 80, 25, &l) && l.cell_w == 5 && l.cell_h == 2,
          "5x5 in 80x25 gets the big lights");
    CHECK(layout_for(10, 10, 80, 25, &l) && l.cell_w == 5 && l.cell_h == 1,
          "10x10 in 80x25 gets wide, one-row lights");
    CHECK(layout_for(10, 10, 50, 25, &l) && l.cell_w == 3, "and narrower ones in 50 columns");

    /* the renderer draws what the model holds */
    new_puzzle(&g, 5, 5, 6);
    layout_for(5, 5, 80, 25, &l);
    memset(g.light, 0, sizeof g.light);
    g.light[1][3] = 1;
    g.cx = 3;
    g.cy = 1;
    build_frame(&g, &l);
    {
        bool whole;
        struct cell first = screen[light_sy(&l, 1)][light_sx(&l, 3)];
        struct cell last = screen[light_sy(&l, 1)][light_sx(&l, 3) + l.cell_w - 1];
        whole = true;
        for (int dy = 0; dy < l.cell_h; dy++)
            for (int dx = 1; dx < l.cell_w - 1; dx++) {
                struct cell c = screen[light_sy(&l, 1) + dy][light_sx(&l, 3) + dx];
                whole &= c.ch == '#' && c.colour == C_CURSOR_ON;
            }
        CHECK(whole && first.ch == '[' && last.ch == ']',
              "a lit cell under the cursor is drawn [###] in the cursor colour");
    }
    g.cx = 0;
    g.cy = 0;
    build_frame(&g, &l);
    CHECK(screen[light_sy(&l, 1)][light_sx(&l, 3)].colour == C_ON,
          "and '#' with the plain on colour when not under the cursor");
    CHECK(screen[light_sy(&l, 0)][light_sx(&l, 1)].ch == '.' &&
              screen[light_sy(&l, 0)][light_sx(&l, 1) + l.cell_w].ch == ' ' &&
              screen[light_sy(&l, 0)][light_sx(&l, 0)].ch == '[',
          "an off cell is drawn '.', with a gap beside it (and the cursor's at 0,0)");

    /* one-character lights: the brackets sit in the gaps beside */
    {
        struct layout small = { 1, 1, 0, 0 };
        new_puzzle(&g, 5, 5, 6);
        memset(g.light, 0, sizeof g.light);
        g.cx = 2;
        g.cy = 2;
        build_frame(&g, &small);
        int sx = light_sx(&small, 2), sy = light_sy(&small, 2);
        CHECK(screen[sy][sx - 1].ch == '[' && screen[sy][sx].ch == '.' &&
                  screen[sy][sx + 1].ch == ']' && screen[sy][sx].colour == C_CURSOR_OFF,
              "with one-character lights the cursor is [.] using the gaps");
    }

    /* every line fits */
    {
        char line[sizeof hud_shown];
        bool ok = strlen(HELP_TEXT) <= NEED_COLS;
        new_puzzle(&g, 10, 10, 7);
        g.moves = 9999;
        hud_line(&g, line, sizeof line);
        ok &= strlen(line) <= NEED_COLS;
        g.state = SOLVED;
        hud_line(&g, line, sizeof line);
        ok &= strlen(line) <= NEED_COLS;
        char lines[20][96];
        struct menu mm;
        menu_init(&mm);
        int n = menu_lines(&mm, lines, 20);
        for (int i = 0; i < n; i++)
            ok &= strstr(lines[i], "[7m") == NULL;  /* no reverse video: Kovalen ignores it */
        ok &= n <= NEED_ROWS;
        for (int i = 0; i < n; i++)
            ok &= visible_len(lines[i]) <= NEED_COLS;
        mm.mode = MENU_HEIGHT;
        mm.custom_w = 10;
        strcpy(mm.input, "10");
        snprintf(mm.message, sizeof mm.message, "10x10 needs a terminal of 50x23");
        n = menu_lines(&mm, lines, 20);
        ok &= n <= NEED_ROWS;
        for (int i = 0; i < n; i++)
            ok &= visible_len(lines[i]) <= NEED_COLS;
        CHECK(ok, "the score line, the help and the menu fit the size checked");
    }

    /* keys */
    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[A\x1b[B\x1b[C\x1b[Dwasd nrmq7\x7f\x1b";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == (ssize_t)(sizeof typed - 1);
        close(pipefd[1]);
        int saved_stdin = dup(0);
        dup2(pipefd[0], 0);
        struct keypress keys[24];
        int n = read_keys(keys, 24);
        dup2(saved_stdin, 0);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key want[] = { K_UP, K_DOWN, K_RIGHT, K_LEFT,
                                         K_UP, K_LEFT, K_DOWN, K_RIGHT,
                                         K_PRESS, K_NEW, K_NEW, K_MENU, K_QUIT,
                                         K_DIGIT, K_BACK, K_ESC };
        bool same = written && n == (int)(sizeof want / sizeof want[0]);
        for (int i = 0; same && i < n; i++)
            same = keys[i].k == want[i];
        CHECK(same && keys[13].ch == '7',
              "arrows, WASD, Space, N, R, M, Q, digits, Backspace and Esc are read as keys");
    } else {
        CHECK(false, "a pipe for the key check");
    }

    if (failures) {
        printf("lightsout selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("lightsout selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: lightsout              play: choose the board's size (3x3, 3x4,\n"
               "                              4x4, 5x5 or your own, 2x2 to 10x10), then\n"
               "                              arrows/WASD move, Space press, N new puzzle,\n"
               "                              M menu, Q quit\n"
               "       lightsout --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: lightsout [--selftest | --help]\n");
        return 2;
    }
    return play();
}
