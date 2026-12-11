/*
 * chomp.c - Chomp, a maze chase for Kovalen's Terminal.
 *
 *   chomp              play: arrows or WASD steer, P pauses, Q quits,
 *                      R plays again after game over
 *   chomp --selftest   check the game's rules without a terminal
 *   chomp --help       show this help
 *
 * Eat every dot and power pellet to clear the level. Four ghosts (red,
 * pink, cyan, orange) chase you, each its own way; a power pellet
 * frightens them for a while (they slow down) and lets you eat them.
 * Three lives. Clearing a level starts the next one, a little faster.
 * The wrap tunnel on the middle row takes you from one side to the other.
 *
 * The game (struct game, game_*) knows nothing about the terminal; the
 * self-test drives it directly. The screen is a double-buffered grid of
 * coloured characters, diffed against what is already shown and written
 * in one go, so nothing flickers. ASCII only.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ maze -- */

#define MAZE_W 21
#define MAZE_H 15

/* '#' wall, '.' dot, 'o' power pellet, ' ' empty path, 'T' tunnel ends
 * (drawn as empty, but the wrap applies on this row). */
static const char maze_template[MAZE_H][MAZE_W + 1] = {
    "#####################",
    "#.........#.........#",
    "#o##.####.#.####.##o#",
    "#.##.####.#.####.##.#",
    "#...................#",
    "#.##.#.#######.#.##.#",
    "#....#....#....#....#",
    "####.#### # ####.####",
    "T....#         #....T",
    "####.#.## # ##.#.####",
    "#........#........#.#",
    "#.##.###.#.###.##.#.#",
    "#o.#...........#..o.#",
    "##.#.#.#######.#.#.##",
    "#####################",
};

/* The middle row is the wrap row: stepping off one side comes back on the
 * other. We treat it as open at both ends (the 'T' cells). */
#define WRAP_ROW 8

/* ------------------------------------------------------------------ game -- */

#define START_LIVES 3
#define GHOSTS 4
#define FRIGHT_TICKS_START 55
#define FRIGHT_TICKS_MIN 20
#define GHOST_RESPAWN_TICKS 12
#define EATEN_POINTS { 200, 400, 800, 1600 }
#define TICK_START_MS 150
#define TICK_MIN_MS 90

enum state { PLAYING, DYING, GAME_OVER, WON, PAUSED_STATE };

/* Direction deltas: UP, LEFT, DOWN, RIGHT. */
static const int DX[4] = { 0, -1, 0, 1 };
static const int DY[4] = { -1, 0, 1, 0 };

enum dir { UP, LEFT, DOWN, RIGHT, NO_DIR = -1 };

struct actor {
    int x, y;
    enum dir dir;
};

struct game {
    char maze[MAZE_H][MAZE_W];      /* mutable: '.' and 'o' get eaten */
    int dots_left;
    struct actor pac;
    enum dir pac_next;              /* queued turn */
    struct actor ghost[GHOSTS];
    int ghost_eaten_timer[GHOSTS];  /* >0: eaten, respawning */
    int ghost_wait[GHOSTS];         /* >0: still in the den, ticks to go */
    int fright_ticks;               /* >0: ghosts frightened */
    int eaten_chain;                /* 0..4 for 200/400/800/1600 */
    int lives, level, score;
    int death_timer;                /* >0: pausing before respawn */
    int tick_phase;                 /* frightened ghosts move every other tick */
    enum state state;
    unsigned rng;
};

static unsigned rng_next(struct game *g)
{
    g->rng = g->rng * 1664525u + 1013904223u;
    return g->rng >> 16;
}

/* ------------------------------------------------------------------ maze -- */

static bool is_wall(const struct game *g, int x, int y)
{
    if (x < 0 || x >= MAZE_W || y < 0 || y >= MAZE_H)
        return true;
    return g->maze[y][x] == '#';
}

/* Stepping in from x, on row y, wraps on the tunnel row. Returns the
 * (possibly wrapped) cell, or (-1,-1) if it would be a wall. */
static bool step_ok(const struct game *g, int x, int y, int dx, int dy, int *ox, int *oy)
{
    int nx = x + dx, ny = y + dy;
    if (y == WRAP_ROW) {
        if (nx < 0)
            nx = MAZE_W - 1;
        else if (nx >= MAZE_W)
            nx = 0;
    }
    if (is_wall(g, nx, ny))
        return false;
    *ox = nx;
    *oy = ny;
    return true;
}

/* ------------------------------------------------------------------ init -- */

static void build_level(struct game *g)
{
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++) {
            char c = maze_template[y][x];
            if (c == 'T')
                c = ' ';            /* tunnel ends are walkable, drawn empty */
            g->maze[y][x] = c;
        }
    /* Count the dots and power pellets. */
    int dots = 0;
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++)
            if (g->maze[y][x] == '.' || g->maze[y][x] == 'o')
                dots++;
    g->dots_left = dots;
}

static void respawn_actors(struct game *g)
{
    g->pac = (struct actor){ MAZE_W / 2, 12, LEFT };
    g->pac_next = NO_DIR;
    /* The four ghosts start in the middle row's den, spread out. */
    static const int gx[GHOSTS] = { 8, 9, 11, 12 };
    static const int gy[GHOSTS] = { 8, 8, 8, 8 };
    static const enum dir gd[GHOSTS] = { LEFT, UP, UP, RIGHT };
    /* They leave the den one by one: the player gets a moment first. */
    static const int wait[GHOSTS] = { 8, 20, 36, 52 };
    for (int i = 0; i < GHOSTS; i++) {
        g->ghost[i] = (struct actor){ gx[i], gy[i], gd[i] };
        g->ghost_eaten_timer[i] = 0;
        g->ghost_wait[i] = wait[i];
    }
}

static void new_game(struct game *g, unsigned seed)
{
    memset(g, 0, sizeof *g);
    g->rng = seed ? seed : 1;
    g->lives = START_LIVES;
    g->level = 1;
    g->state = PLAYING;
    build_level(g);
    respawn_actors(g);
    g->fright_ticks = 0;
    g->eaten_chain = 0;
}

static int tick_ms(const struct game *g)
{
    int ms = TICK_START_MS - (g->level - 1) * 8;
    return ms < TICK_MIN_MS ? TICK_MIN_MS : ms;
}

static int fright_ticks_for_level(const struct game *g)
{
    int t = FRIGHT_TICKS_START - (g->level - 1) * 5;
    return t < FRIGHT_TICKS_MIN ? FRIGHT_TICKS_MIN : t;
}

/* -------------------------------------------------------------- movement -- */

/* The cells the player would like to go: queued turn first, then current.
 * Returns true and fills nx,ny. */
static bool pac_try_move(const struct game *g, enum dir *out, int *nx, int *ny)
{
    enum dir tries[2];
    int n = 0;
    if (g->pac_next != NO_DIR) {
        tries[n++] = g->pac_next;
    }
    if (g->pac.dir != NO_DIR && (n == 0 || g->pac.dir != tries[0]))
        tries[n++] = g->pac.dir;
    for (int i = 0; i < n; i++) {
        int tx, ty;
        if (step_ok(g, g->pac.x, g->pac.y, DX[tries[i]], DY[tries[i]], &tx, &ty)) {
            *out = tries[i];
            *nx = tx;
            *ny = ty;
            return true;
        }
    }
    return false;
}

static bool ghost_can_go(const struct game *g, int x, int y, enum dir d, int *nx, int *ny)
{
    if (d == NO_DIR)
        return false;
    return step_ok(g, x, y, DX[d], DY[d], nx, ny);
}

/* BFS distance from (sx,sy) to (tx,ty) over walkable cells, so a ghost
 * choosing a direction avoids dead ends and walks purposefully. Returns a
 * large number if unreachable. */
static int bfs_distance(const struct game *g, int sx, int sy, int tx, int ty)
{
    if (sx == tx && sy == ty)
        return 0;
    static signed char dist[MAZE_H][MAZE_W];
    static int queue[MAZE_W * MAZE_H][2];
    memset(dist, -1, sizeof dist);
    int head = 0, tail = 0;
    queue[tail][0] = sx;
    queue[tail][1] = sy;
    dist[sy][sx] = 0;
    tail++;
    while (head < tail) {
        int x = queue[head][0], y = queue[head][1];
        head++;
        int d = dist[y][x];
        for (int i = 0; i < 4; i++) {
            int nx, ny;
            if (!step_ok(g, x, y, DX[i], DY[i], &nx, &ny))
                continue;
            if (dist[ny][nx] >= 0)
                continue;
            dist[ny][nx] = (signed char)(d + 1);
            if (nx == tx && ny == ty)
                return d + 1;
            queue[tail][0] = nx;
            queue[tail][1] = ny;
            tail++;
        }
    }
    return 1 << 20;
}

/* Each ghost's target cell, per its personality. */
static void ghost_target(const struct game *g, int i, int *tx, int *ty)
{
    struct actor red = g->ghost[0];
    switch (i) {
    case 0: /* red: straight at the player */
        *tx = g->pac.x;
        *ty = g->pac.y;
        break;
    case 1: /* pink: 4 cells ahead of the player */
        *tx = g->pac.x + DX[g->pac.dir == NO_DIR ? LEFT : g->pac.dir] * 4;
        *ty = g->pac.y + DY[g->pac.dir == NO_DIR ? LEFT : g->pac.dir] * 4;
        break;
    case 2: /* cyan: 2x (player + 2 ahead) - red */
        {
            enum dir pd = g->pac.dir == NO_DIR ? LEFT : g->pac.dir;
            int px = g->pac.x + DX[pd] * 2;
            int py = g->pac.y + DY[pd] * 2;
            *tx = 2 * px - red.x;
            *ty = 2 * py - red.y;
        }
        break;
    default: /* orange: chases when far, goes to its corner when close */
        if (abs(g->pac.x - g->ghost[i].x) + abs(g->pac.y - g->ghost[i].y) > 8) {
            *tx = g->pac.x;
            *ty = g->pac.y;
        } else {
            *tx = 1;
            *ty = MAZE_H - 2;
        }
        break;
    }
    if (*tx < 0) *tx = 0;
    if (*tx >= MAZE_W) *tx = MAZE_W - 1;
    if (*ty < 0) *ty = 0;
    if (*ty >= MAZE_H) *ty = MAZE_H - 1;
}

/* The direction a ghost should take from its current cell. When frightened,
 * it flees (maximizes distance to the player); otherwise it heads toward its
 * target via BFS distance. If its chosen direction is blocked it prefers
 * not to reverse, as in the original. */
static bool walkable(const struct game *g, int x, int y)
{
    return !is_wall(g, x, y);
}

static enum dir ghost_choose(struct game *g, int i)
{
    struct actor gh = g->ghost[i];
    bool frightened = g->fright_ticks > 0 && g->ghost_eaten_timer[i] == 0;
    int tx = g->pac.x, ty = g->pac.y;
    if (!frightened)
        ghost_target(g, i, &tx, &ty);
    enum dir rev = gh.dir == NO_DIR ? NO_DIR : (enum dir)((gh.dir + 2) % 4);
    enum dir best = NO_DIR;
    int best_score = INT_MIN;
    /* Shuffle the direction order with the rng so ties break differently
     * between ghosts and between calls; deterministic per seed. */
    unsigned start = rng_next(g) & 3;
    for (int k = 0; k < 4; k++) {
        enum dir d = (enum dir)((start + k) & 3);
        if (d == rev && !frightened)
            continue;               /* don't reverse unless fleeing */
        int nx, ny;
        if (!ghost_can_go(g, gh.x, gh.y, d, &nx, &ny))
            continue;
        int score;
        if (frightened) {
            score = abs(nx - g->pac.x) + abs(ny - g->pac.y);
        } else if (walkable(g, tx, ty)) {
            score = -bfs_distance(g, nx, ny, tx, ty);
        } else {
            /* A target inside a wall: head for it as the crow flies. */
            score = -((nx - tx) * (nx - tx) + (ny - ty) * (ny - ty));
        }
        if (score > best_score) {
            best_score = score;
            best = d;
        }
    }
    if (best == NO_DIR) {
        /* Only a reverse (or nothing at all) is available. */
        int rx, ry;
        if (ghost_can_go(g, gh.x, gh.y, rev, &rx, &ry))
            best = rev;
    }
    return best;
}

/* ------------------------------------------------------------------ game -- */

/* Place a ghost that was eaten back in the den. */
static void respawn_ghost(struct game *g, int i)
{
    g->ghost[i] = (struct actor){ 9 + 2 * (i % 2), 8, UP };
    g->ghost_eaten_timer[i] = 0;
}

/* The player meets ghost i: eats it when frightened, else loses a life.
 * Returns true if the player was caught. */
static bool meet_ghost(struct game *g, int i)
{
    if (g->fright_ticks > 0) {
        static const int points[] = EATEN_POINTS;
        int idx = g->eaten_chain < 4 ? g->eaten_chain : 3;
        g->score += points[idx];
        g->eaten_chain++;
        g->ghost_eaten_timer[i] = GHOST_RESPAWN_TICKS;
        return false;
    }
    return true;
}

/* One tick of the whole game. */
static void game_step(struct game *g)
{
    if (g->state != PLAYING)
        return;

    if (g->fright_ticks > 0) {
        g->fright_ticks--;
        if (g->fright_ticks == 0)
            g->eaten_chain = 0;
    }

    for (int i = 0; i < GHOSTS; i++)
        if (g->ghost_eaten_timer[i] > 0 && --g->ghost_eaten_timer[i] == 0)
            respawn_ghost(g, i);

    if (g->death_timer > 0) {
        g->death_timer--;
        if (g->death_timer == 0) {
            if (g->lives <= 0) {
                g->state = GAME_OVER;
            } else {
                respawn_actors(g);
                g->fright_ticks = 0;
                g->eaten_chain = 0;
            }
        }
        return;
    }

    /* The player: try to move. */
    int pac_from_x = g->pac.x, pac_from_y = g->pac.y;
    enum dir chosen;
    int nx, ny;
    if (pac_try_move(g, &chosen, &nx, &ny)) {
        g->pac.dir = chosen;
        g->pac.x = nx;
        g->pac.y = ny;
        char c = g->maze[ny][nx];
        if (c == '.') {
            g->maze[ny][nx] = ' ';
            g->score += 10;
            g->dots_left--;
        } else if (c == 'o') {
            g->maze[ny][nx] = ' ';
            g->score += 50;
            g->dots_left--;
            g->fright_ticks = fright_ticks_for_level(g);
            g->eaten_chain = 0;
        }
    }
    if (g->pac_next == g->pac.dir)
        g->pac_next = NO_DIR;

    if (g->dots_left == 0) {
        /* Level cleared. */
        g->level++;
        build_level(g);
        respawn_actors(g);
        g->fright_ticks = 0;
        g->eaten_chain = 0;
        return;
    }

    /* The player stepping onto a ghost. */
    bool pac_hit = false;
    for (int i = 0; i < GHOSTS; i++)
        if (g->ghost_eaten_timer[i] == 0 && g->ghost[i].x == g->pac.x &&
            g->ghost[i].y == g->pac.y)
            pac_hit |= meet_ghost(g, i);

    /* Ghosts: frightened ones move every other tick. */
    g->tick_phase ^= 1;
    for (int i = 0; i < GHOSTS && !pac_hit; i++) {
        if (g->ghost_eaten_timer[i] > 0)
            continue;
        if (g->ghost_wait[i] > 0) {
            g->ghost_wait[i]--;
            continue;
        }
        if (g->fright_ticks > 0 && g->tick_phase)
            continue;
        int ox = g->ghost[i].x, oy = g->ghost[i].y;
        enum dir d = ghost_choose(g, i);
        if (d == NO_DIR)
            continue;
        int gx, gy;
        if (!ghost_can_go(g, g->ghost[i].x, g->ghost[i].y, d, &gx, &gy))
            continue;
        g->ghost[i].dir = d;
        g->ghost[i].x = gx;
        g->ghost[i].y = gy;
        /* Onto the player, or through them (the two swapped cells). */
        bool onto = gx == g->pac.x && gy == g->pac.y;
        bool swapped = ox == g->pac.x && oy == g->pac.y && gx == pac_from_x &&
                       gy == pac_from_y;
        if (onto || swapped)
            pac_hit |= meet_ghost(g, i);
    }

    if (pac_hit) {
        g->lives--;
        g->death_timer = 8;
        if (g->lives <= 0)
            g->state = GAME_OVER;
    }
}

/* ---------------------------------------------------------- the screen -- */

enum colour { C_NONE, C_WALL, C_DOT, C_POWER, C_PAC, C_RED, C_PINK, C_CYAN, C_ORANGE,
              C_FRIGHT, C_EATEN, C_TEXT, C_HUD, C_COUNT };

static const char *const colour_code[C_COUNT] = {
    [C_NONE] = "\x1b[0m",
    [C_WALL] = "\x1b[0;94m",
    [C_DOT] = "\x1b[0;37m",
    [C_POWER] = "\x1b[0;1;95m",
    [C_PAC] = "\x1b[0;1;92m",
    [C_RED] = "\x1b[0;1;91m",
    [C_PINK] = "\x1b[0;1;95m",
    [C_CYAN] = "\x1b[0;1;96m",
    [C_ORANGE] = "\x1b[0;33m",
    [C_FRIGHT] = "\x1b[0;1;94m",
    [C_EATEN] = "\x1b[0;90m",
    [C_TEXT] = "\x1b[0;1;97m",
    [C_HUD] = "\x1b[0;1;96m",
};

struct cell {
    char ch;
    unsigned char colour;
};

/* Row 0: HUD; rows 1..MAZE_H: maze; row MAZE_H+1: message. Each maze
 * cell is two characters wide, so the maze looks square. */
#define SCREEN_W (MAZE_W * 2)
#define SCREEN_H (MAZE_H + 2)
#define NEED_COLS 44            /* the HUD and the messages fit */

static struct cell screen[SCREEN_H][SCREEN_W];
static struct cell shown[SCREEN_H][SCREEN_W];
static char hud_shown[128], message_shown[160];

/* A maze cell: walls fill both characters, everything else sits in the
 * right-hand one. */
static void put_field(int x, int y, char ch, enum colour colour)
{
    if (x < 0 || y < 0 || x >= MAZE_W || y >= MAZE_H)
        return;
    struct cell c = { ch, (unsigned char)colour };
    screen[y + 1][2 * x] = ch == '#' ? c : (struct cell){ ' ', C_NONE };
    screen[y + 1][2 * x + 1] = c;
}

static enum colour ghost_colour(int i)
{
    static const enum colour colours[GHOSTS] = { C_RED, C_PINK, C_CYAN, C_ORANGE };
    return colours[i];
}

/* The player's mouth opens the way they go. */
static char pac_glyph(enum dir d)
{
    switch (d) {
    case UP:    return 'V';
    case DOWN:  return '^';
    case LEFT:  return '>';
    default:    return '<';
    }
}

static void build_frame(const struct game *g)
{
    for (int y = 0; y < SCREEN_H; y++)
        for (int x = 0; x < SCREEN_W; x++)
            screen[y][x] = (struct cell){ ' ', C_NONE };
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++) {
            char c = g->maze[y][x];
            enum colour col = C_NONE;
            if (c == '#')
                col = C_WALL;
            else if (c == '.')
                col = C_DOT;
            else if (c == 'o')
                col = C_POWER;
            else
                c = ' ';
            put_field(x, y, c, col);
        }
    for (int i = 0; i < GHOSTS; i++) {
        if (g->ghost_eaten_timer[i] > 0) {
            continue;                   /* gone until it comes back */
        } else if (g->fright_ticks > 0) {
            put_field(g->ghost[i].x, g->ghost[i].y, 'w', C_FRIGHT);
        } else {
            put_field(g->ghost[i].x, g->ghost[i].y, 'M', ghost_colour(i));
        }
    }
    if (g->death_timer == 0 && g->state == PLAYING)
        put_field(g->pac.x, g->pac.y, pac_glyph(g->pac.dir), C_PAC);
}

static void hud_line(const struct game *g, char *out, size_t size)
{
    snprintf(out, size, "CHOMP  Score %d  Lives %d  Level %d", g->score, g->lives,
             g->level);
}

static void message_line(const struct game *g, bool paused, char *out, size_t size)
{
    if (paused && g->state == PLAYING)
        snprintf(out, size, "\x1b[1;93mPAUSED\x1b[0m   P: carry on   Q: quit");
    else if (g->state == GAME_OVER)
        snprintf(out, size, "\x1b[1;91mGAME OVER\x1b[0m   R: play again   Q: quit");
    else if (g->state == WON)
        snprintf(out, size, "\x1b[1;92mALL LEVELS CLEARED!\x1b[0m   R: again   Q: quit");
    else if (g->death_timer > 0)
        snprintf(out, size, "\x1b[1;91mOuch!\x1b[0m   A life gone, hold on...");
    else if (g->fright_ticks > 0)
        snprintf(out, size, "\x1b[1;94mPOWER!\x1b[0m   Eat the ghosts for points");
    else
        snprintf(out, size, "\x1b[0;90mArrows/WASD steer   P pause   Q quit\x1b[0m");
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
                              "\x1b[%d;1H\x1b[0m%s\x1b[K", SCREEN_H, line);
        strcpy(message_shown, line);
    }

    /* Only the maze rows: the first and last belong to the lines above. */
    int last = -1, cx = -1, cy = -1;
    for (int y = 1; y <= MAZE_H; y++)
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

enum key { K_NONE, K_UP, K_LEFT, K_DOWN, K_RIGHT, K_PAUSE, K_QUIT, K_AGAIN };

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

static double now_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ------------------------------------------------------------ the keys -- */

static enum dir dir_for_key(enum key k)
{
    switch (k) {
    case K_UP:    return UP;
    case K_LEFT:  return LEFT;
    case K_DOWN:  return DOWN;
    case K_RIGHT: return RIGHT;
    default:      return NO_DIR;
    }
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
        fprintf(stderr, "chomp: the terminal is too small (%dx%d; it needs %dx%d)\n",
                cols, rows, NEED_COLS, SCREEN_H);
        return 1;
    }
    if (!isatty(0) || !raw_terminal()) {
        fprintf(stderr, "chomp: it plays in a terminal (try: run chomp)\n");
        return 1;
    }

    static struct game g;
    int best = 0;
    bool quit = false, paused = false;
    unsigned seed = (unsigned)time(NULL) ^ (unsigned)getpid();
    new_game(&g, seed);
    clear_screen();

    double then = now_s(), owed = 0;
    while (!quit) {
        enum key keys[32];
        int n = read_keys(keys, 32);
        for (int i = 0; i < n; i++) {
            if (keys[i] == K_QUIT) {
                quit = true;
                continue;
            }
            if (g.state == GAME_OVER) {
                if (keys[i] == K_AGAIN) {
                    seed = (unsigned)time(NULL) ^ (unsigned)getpid() ^ (unsigned)best;
                    new_game(&g, seed ? seed : 1);
                    paused = false;
                }
                continue;
            }
            if (keys[i] == K_PAUSE) {
                paused = !paused;
                continue;
            }
            enum dir d = dir_for_key(keys[i]);
            if (d != NO_DIR && !paused && g.death_timer == 0)
                g.pac_next = d;     /* queued; game_step decides if it's legal */
        }

        double now = now_s(), dt = now - then;
        then = now;
        if (dt > 0.1)
            dt = 0.1;
        if (paused) {
            owed = 0;
        } else {
            double tick_s = tick_ms(&g) / 1000.0;
            for (owed += dt; owed >= tick_s && g.state == PLAYING; owed -= tick_s)
                game_step(&g);
        }

        if (g.score > best)
            best = g.score;
        build_frame(&g);
        show_frame(&g, paused);
        nap_ms(16);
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
            printf("chomp selftest: FAILED: %s (%s, line %d)\n", what,            \
                   #condition, __LINE__);                                        \
            failures++;                                                          \
        } else {                                                                 \
            printf("ok   %s\n", what);                                           \
        }                                                                        \
    } while (0)

/* The maze as it is after build_level(): tunnel ends are spaces. */
static void quiet_ghosts(struct game *g)
{
    /* Put every ghost in a corner and stop it from chasing, so movement
     * tests only see the player. The ghost logic is exercised separately. */
    for (int i = 0; i < GHOSTS; i++) {
        g->ghost[i] = (struct actor){ 1, 1, UP };
        g->ghost_eaten_timer[i] = 1000000;
        g->ghost_wait[i] = 0;
    }
}

static int count_dots(const struct game *g)
{
    int n = 0;
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++)
            if (g->maze[y][x] == '.' || g->maze[y][x] == 'o')
                n++;
    return n;
}

/* A BFS from the player's start; every dot and pellet must be reachable. */
static bool all_dots_reachable(struct game *g)
{
    static bool seen[MAZE_H][MAZE_W];
    static int q[MAZE_W * MAZE_H][2];
    memset(seen, 0, sizeof seen);
    int head = 0, tail = 0;
    q[tail][0] = g->pac.x;
    q[tail][1] = g->pac.y;
    seen[g->pac.y][g->pac.x] = true;
    tail++;
    while (head < tail) {
        int x = q[head][0], y = q[head][1];
        head++;
        for (int i = 0; i < 4; i++) {
            int nx, ny;
            if (!step_ok(g, x, y, DX[i], DY[i], &nx, &ny))
                continue;
            if (seen[ny][nx])
                continue;
            seen[ny][nx] = true;
            q[tail][0] = nx;
            q[tail][1] = ny;
            tail++;
        }
    }
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++)
            if ((g->maze[y][x] == '.' || g->maze[y][x] == 'o') && !seen[y][x])
                return false;
    return true;
}

static int selftest(void)
{
    static struct game g;

    /* Maze integrity. */
    new_game(&g, 1);
    CHECK(g.dots_left == count_dots(&g) && g.dots_left > 50,
          "the maze has dots and pellets, counted correctly");
    CHECK(all_dots_reachable(&g), "every dot and pellet is reachable from the start");
    CHECK(is_wall(&g, 0, 0) && !is_wall(&g, 1, 1) && is_wall(&g, 0, WRAP_ROW) == false,
          "walls and paths are where the maze says");

    /* Tunnel wrap on the middle row. */
    int nx, ny;
    g.pac.x = 1;
    g.pac.y = WRAP_ROW;
    g.pac.dir = LEFT;
    g.pac_next = LEFT;
    CHECK(step_ok(&g, 0, WRAP_ROW, -1, 0, &nx, &ny) && nx == MAZE_W - 1 && ny == WRAP_ROW,
          "stepping off the left of the tunnel row wraps to the right");
    CHECK(step_ok(&g, MAZE_W - 1, WRAP_ROW, 1, 0, &nx, &ny) && nx == 0 && ny == WRAP_ROW,
          "and the other way");

    /* The player: a legal move advances; a wall stops them; a queued turn takes
     * effect when legal, and is remembered when not. */
    new_game(&g, 2);
    quiet_ghosts(&g);
    g.pac = (struct actor){ 1, 1, RIGHT };
    g.pac_next = NO_DIR;
    game_step(&g);
    CHECK(g.pac.x == 2 && g.pac.y == 1, "the player moves in their direction");
    g.pac = (struct actor){ 1, 1, UP };
    g.pac_next = NO_DIR;
    game_step(&g);
    CHECK(g.pac.x == 1 && g.pac.y == 1 && g.pac.dir == UP,
          "a wall ahead stops them but keeps their facing");
    g.pac = (struct actor){ 3, 1, RIGHT };
    g.pac_next = DOWN;          /* a wall below (3,1): the turn can't be taken yet */
    game_step(&g);
    CHECK(g.pac.x == 4 && g.pac.y == 1 && g.pac_next == DOWN,
          "an impossible queued turn is remembered, not taken");
    game_step(&g);
    CHECK(g.pac.x == 4 && g.pac.y == 2 && g.pac.dir == DOWN,
          "the queued turn fires as soon as it is legal");

    /* Dot and pellet eating and score. */
    new_game(&g, 3);
    quiet_ghosts(&g);
    g.pac = (struct actor){ 1, 1, RIGHT };
    g.pac_next = NO_DIR;
    int before = g.dots_left, score_before = g.score;
    game_step(&g);
    CHECK(g.dots_left == before - 1 && g.score == score_before + 10,
          "a dot scores 10 and is removed");
    /* Find a pellet and step into it. */
    int px = -1, py = -1;
    for (int y = 0; y < MAZE_H && px < 0; y++)
        for (int x = 0; x < MAZE_W; x++)
            if (g.maze[y][x] == 'o') { px = x; py = y; break; }
    CHECK(px >= 0, "the maze has power pellets");
    g.pac = (struct actor){ px - 1, py, RIGHT };
    g.pac_next = NO_DIR;
    g.maze[py][px - 1] = ' ';   /* clear whatever is beside it for the step */
    before = g.dots_left;
    score_before = g.score;
    game_step(&g);
    CHECK(g.pac.x == px && g.dots_left == before - 1 && g.score == score_before + 50,
          "a pellet scores 50 and is removed");
    CHECK(g.fright_ticks > 0, "a pellet frightens the ghosts");

    /* Clearing the dots starts the next level. */
    new_game(&g, 4);
    quiet_ghosts(&g);
    for (int y = 0; y < MAZE_H; y++)
        for (int x = 0; x < MAZE_W; x++)
            if (g.maze[y][x] == '.' || g.maze[y][x] == 'o')
                g.maze[y][x] = ' ';
    g.maze[1][2] = '.';
    g.dots_left = 1;
    g.pac = (struct actor){ 1, 1, RIGHT };
    g.pac_next = NO_DIR;
    int level = g.level;
    game_step(&g);
    CHECK(g.level == level + 1 && g.dots_left == count_dots(&g) && g.dots_left > 50,
          "eating the last dot clears the level and rebuilds the maze");
    CHECK(tick_ms(&g) < TICK_START_MS, "later levels tick a little faster");

    /* Ghosts: each personality points where it should. */
    new_game(&g, 5);
    g.pac = (struct actor){ 10, 5, RIGHT };
    g.ghost[0] = (struct actor){ 5, 5, RIGHT };
    int tx, ty;
    ghost_target(&g, 0, &tx, &ty);
    CHECK(tx == 10 && ty == 5, "the red ghost aims at the player");
    ghost_target(&g, 1, &tx, &ty);
    CHECK(tx == 14 && ty == 5, "the pink one four cells ahead");
    ghost_target(&g, 2, &tx, &ty);
    CHECK(tx == 19 && ty == 5, "the cyan one at twice two ahead, less the red one");
    g.ghost[3] = (struct actor){ 10, 6, LEFT };
    ghost_target(&g, 3, &tx, &ty);
    CHECK(tx == 1 && ty == MAZE_H - 2, "the orange one goes to its corner when close");
    g.ghost[3] = (struct actor){ 1, 1, LEFT };
    ghost_target(&g, 3, &tx, &ty);
    CHECK(tx == 10 && ty == 5, "and chases when far");

    /* Frightened ghosts flee: from a corridor they run away from the player. */
    new_game(&g, 6);
    quiet_ghosts(&g);
    g.fright_ticks = 20;
    /* Put the player right of a ghost in an open corridor. */
    g.pac = (struct actor){ 10, 4, LEFT };
    g.ghost[0] = (struct actor){ 4, 4, LEFT };
    g.ghost_eaten_timer[0] = 0;
    enum dir d = ghost_choose(&g, 0);
    CHECK(d == LEFT || d == UP || d == DOWN,
          "a frightened ghost does not move toward the player");
    int fx, fy;
    bool away = true;
    if (d != NO_DIR && step_ok(&g, 4, 4, DX[d], DY[d], &fx, &fy)) {
        int old_d = abs(4 - 10);
        int new_d = abs(fx - 10);
        if (new_d < old_d)
            away = false;
    }
    CHECK(away, "the frightened ghost steps away from the player");

    /* Eating a frightened ghost scores and schedules a respawn. */
    new_game(&g, 7);
    g.fright_ticks = 30;
    g.eaten_chain = 0;
    g.pac = (struct actor){ 1, 1, RIGHT };
    g.ghost[0] = (struct actor){ 2, 1, LEFT };
    g.maze[1][2] = ' ';         /* no dot there: only the ghost's points */
    int sc = g.score;
    game_step(&g);
    CHECK(g.ghost_eaten_timer[0] > 0 && g.score == sc + 200,
          "a frightened ghost is eaten for 200 and returns later");

    /* The last life ends the game. */
    new_game(&g, 8);
    g.lives = 1;
    g.pac = (struct actor){ 1, 1, RIGHT };
    g.ghost[0] = (struct actor){ 2, 1, LEFT };
    g.pac_next = NO_DIR;
    g.fright_ticks = 0;
    game_step(&g);
    CHECK(g.state == GAME_OVER && g.lives == 0, "a ghost catching the last life ends the game");

    /* Fuzz: run many games with a simple auto-pilot and check invariants. */
    bool sane = true;
    int max_level = 1;
    for (int run = 0; run < 8 && sane; run++) {
        new_game(&g, (unsigned)(run + 1));
        for (int i = 0; i < 8000 && g.state == PLAYING && sane; i++) {
            static const enum dir order[4] = { UP, LEFT, DOWN, RIGHT };
            if (i % 3 == 0)
                g.pac_next = order[(rng_next(&g) & 3)];
            game_step(&g);
            /* No actor may stand in a wall, ever. */
            if (is_wall(&g, g.pac.x, g.pac.y))
                sane = false;
            for (int k = 0; k < GHOSTS; k++)
                if (is_wall(&g, g.ghost[k].x, g.ghost[k].y))
                    sane = false;
            /* Dots only ever go down by eating one. */
            if (g.dots_left < 0)
                sane = false;
            if (g.level > max_level)
                max_level = g.level;
        }
    }
    CHECK(sane, "eight games: no actor ever stands in a wall, dot count stays sane");
    (void)max_level;

    /* The ghosts really chase: the red one closes in on a player who
     * stands still, and catches them. */
    new_game(&g, 10);
    g.pac = (struct actor){ 1, 12, NO_DIR };
    g.pac_next = NO_DIR;
    int lives = g.lives;
    for (int i = 0; i < 200 && g.lives == lives; i++)
        game_step(&g);
    CHECK(g.lives == lives - 1, "the ghosts hunt down a player who stands still");

    /* A ghost and the player crossing paths meet; they can't pass through. */
    new_game(&g, 11);
    quiet_ghosts(&g);
    g.pac = (struct actor){ 5, 4, RIGHT };
    g.pac_next = NO_DIR;
    g.ghost[0] = (struct actor){ 6, 4, LEFT };
    g.ghost_eaten_timer[0] = 0;
    g.fright_ticks = 0;
    lives = g.lives;
    game_step(&g);
    CHECK(g.lives == lives - 1, "walking into a ghost costs a life");
    new_game(&g, 12);
    quiet_ghosts(&g);
    g.pac = (struct actor){ 5, 4, RIGHT };
    g.pac_next = NO_DIR;
    g.ghost[0] = (struct actor){ 7, 4, LEFT };     /* it steps onto the player */
    g.ghost_eaten_timer[0] = 0;
    g.fright_ticks = 0;
    lives = g.lives;
    for (int i = 0; i < 2; i++)
        game_step(&g);
    CHECK(g.lives == lives - 1, "and so does a ghost walking into the player");

    /* Frightened ghosts are slower: in 10 ticks one moves 5 cells. */
    new_game(&g, 13);
    quiet_ghosts(&g);
    g.pac = (struct actor){ 1, 12, NO_DIR };
    g.pac_next = NO_DIR;
    g.fright_ticks = 40;
    g.ghost[0] = (struct actor){ 10, 4, LEFT };
    g.ghost_eaten_timer[0] = 0;
    int moves = 0;
    for (int i = 0; i < 10; i++) {
        int ox = g.ghost[0].x, oy = g.ghost[0].y;
        game_step(&g);
        moves += g.ghost[0].x != ox || g.ghost[0].y != oy;
    }
    CHECK(moves == 5, "frightened ghosts move at half speed");

    /* A new life starts with the ghosts in the den: for the first ticks
     * nothing moves but the player, who starts in an open corridor. */
    new_game(&g, 15);
    struct actor first[GHOSTS];
    memcpy(first, g.ghost, sizeof first);
    for (int i = 0; i < 8; i++)
        game_step(&g);
    CHECK(memcmp(first, g.ghost, sizeof first) == 0 && g.pac.x != MAZE_W / 2 &&
              g.lives == START_LIVES,
          "a new life: the player moves off while the ghosts wait in the den");

    /* Every ghost starts on an open cell, and comes back on one. */
    new_game(&g, 14);
    bool open = true;
    for (int i = 0; i < GHOSTS; i++) {
        open &= !is_wall(&g, g.ghost[i].x, g.ghost[i].y);
        respawn_ghost(&g, i);
        open &= !is_wall(&g, g.ghost[i].x, g.ghost[i].y);
    }
    CHECK(open, "the ghosts start and come back on open cells");

    /* The renderer draws what the model holds. */
    new_game(&g, 9);
    build_frame(&g);
    CHECK(screen[1 + g.pac.y][2 * g.pac.x + 1].ch == pac_glyph(g.pac.dir),
          "the player is drawn where they are");
    int wx = -1, wy = -1;
    for (int y = 0; y < MAZE_H && wx < 0; y++)
        for (int x = 0; x < MAZE_W; x++)
            if (g.maze[y][x] == '#') { wx = x; wy = y; break; }
    CHECK(wx >= 0 && screen[1 + wy][2 * wx].ch == '#' && screen[1 + wy][2 * wx + 1].ch == '#',
          "a wall is drawn where the wall is");
    {
        char line[160];
        hud_line(&g, line, sizeof line);
        bool fits = strlen(line) <= NEED_COLS && SCREEN_W <= NEED_COLS;
        static const struct game ended = { .state = GAME_OVER };
        message_line(&ended, false, line, sizeof line);
        fits &= strlen(line) - 11 <= NEED_COLS;     /* less the colour codes */
        CHECK(fits, "the maze, the score line and the messages fit the width checked");
    }

    /* Keys. */
    int pipefd[2];
    if (pipe(pipefd) == 0) {
        static const char typed[] = "\x1b[A\x1b[B\x1b[C\x1b[Dwasdpqr";
        bool written = write(pipefd[1], typed, sizeof typed - 1) == (ssize_t)(sizeof typed - 1);
        close(pipefd[1]);
        int saved_stdin = dup(0);
        dup2(pipefd[0], 0);
        enum key keys[16];
        int n = read_keys(keys, 16);
        dup2(saved_stdin, 0);
        close(saved_stdin);
        close(pipefd[0]);
        static const enum key want[] = { K_UP, K_DOWN, K_RIGHT, K_LEFT, K_UP, K_LEFT,
                                         K_DOWN, K_RIGHT, K_PAUSE, K_QUIT, K_AGAIN };
        CHECK(written && n == 11 && memcmp(keys, want, sizeof want) == 0,
              "arrows, WASD, P, Q and R are read as keys");
    } else {
        CHECK(false, "a pipe for the key check");
    }

    if (failures) {
        printf("chomp selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("chomp selftest: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        printf("usage: chomp              play (arrows or WASD steer, P pause, Q quit)\n"
               "       chomp --selftest   check the game's rules\n");
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: chomp [--selftest | --help]\n");
        return 2;
    }
    return play();
}