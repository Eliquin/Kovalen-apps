/*
 * main.c - Chess for Kovalen: the window, the player's moves, the
 * computer's turn.
 *
 *   chess              play, in a window
 *   chess --selftest   the rules, the engine and the picture; then, on the
 *                      desktop, a move played by clicks in a full screen
 *                      window, the computer's answer, a take back, and the
 *                      picture checked on the screen; 0 if all pass
 *   chess --help       the keys
 *
 * Play with the mouse (drag a piece, or click it and then where it
 * goes) or the keys (the arrows move a frame, Enter or Space picks up
 * and puts down). A pawn reaching the last rank asks which piece it
 * becomes. Clicked and computer moves slide into place; every move has
 * its sound (sound.c). Hint asks the engine (at the Hard level, for a
 * second) for the person's best move and outlines it.
 *
 * The window is an ordinary one (not WM_FLAG_FLIP): the picture changes
 * only when something happens, and the surface keeps the last picture,
 * which the self-test's screen probe reads back.
 *
 * The computer thinks on a thread of its own (engine.c) on a copy of the
 * game, so the window keeps answering; anything that changes the game
 * meanwhile (new game, take back, other side) stops that search and its
 * answer is thrown away (a generation number tells).
 *
 * Keys: N new game, U or Backspace or Ctrl+Z take back, H hint, F flip
 * the board, L or 1-5 the computer's level, S play the other side, O
 * computer or person, M sound on/off, F11 full screen, Esc cancel,
 * Ctrl+Q quit.
 */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "chess.h"
#include "art.h"
#include "sound.h"
#include "kovalen.h"
#include "wm/wm.h"
#include "gfx/system.h"

#define TITLE       "Chess"
#define WINDOW_W    900
#define WINDOW_H    720
#define EXIT_NO_DESKTOP 3
#define SLIDE_NS    180000000ull        /* a move slides into place in 0.18 s */
#define DRAG_START  4                   /* pixels the mouse moves before a drag */
#define HINT_LEVEL  3                   /* the hint thinks like Hard ... */
#define HINT_MS     1000                /* ... for a second at most */

#define PROBE_DIR   "/tmp/selftest-screen"
#define PROBE_FILE  PROBE_DIR "/probe"
#define ANSWER_FILE PROBE_DIR "/answer"

static struct game game;
static char san[MAX_PLIES][12];             /* the moves played, named */
static char hint_name[12];                  /* the hint, named */

static struct {
    struct wm_window *window;
    struct layout layout;
    bool quit, fullscreen, dirty, art_warned;
    int  level;                             /* 0..LEVELS-1 */
    int  human;                             /* WHITE or BLACK */
    bool computer;                          /* false: two people */
    bool flipped;
    int  selected, cursor;
    int  promo_from, promo_to;              /* the promotion choice, or -1 */
    int  hot;
    move_t hint;                            /* the hint shown, or MOVE_NONE */
    int  press_square;                      /* the mouse went down on our piece here, or -1 */
    int32_t press_x, press_y, drag_x, drag_y;
    bool dragging, press_was_selected;
    move_t slide;                           /* sliding into place, or MOVE_NONE */
    uint64_t slide_start;
    char status[96], detail[96];
    /* the selftest's window part */
    bool test;
    int  test_stage, test_probe;
    long test_loops;
} app = { .level = 2, .human = WHITE, .computer = true, .selected = -1, .cursor = -1,
          .promo_from = -1, .promo_to = -1, .hot = -1, .press_square = -1 };

/* -------------------------------------------------- the computer -- */

static struct {
    pthread_t thread;
    bool running;                   /* a thread to join */
    volatile int stop;
    int  done;                      /* set by the thread when the report is in */
    unsigned generation;            /* of the game it was asked about */
    bool for_hint;                  /* the person's hint, not the computer's move */
    struct game game;               /* its own copy */
    struct search_limits limits;
    struct search_report report;
} think;
static unsigned generation;         /* grows whenever the game changes under it */

static void *think_main(void *arg)
{
    (void)arg;
    engine_search(&think.game, &think.limits, &think.stop, &think.report);
    __atomic_store_n(&think.done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void think_cancel(void)
{
    if (!think.running)
        return;
    think.stop = 1;
    pthread_join(think.thread, NULL);       /* quick: the search looks at stop often */
    think.running = false;
}

static bool computer_to_move(void)
{
    return app.computer && game.result == RESULT_NONE && game.pos.turn != app.human;
}

static bool person_to_move(void);

/* The computer's move when it is its turn; or, asked, a hint for the person. */
static void think_start(bool hint)
{
    if (think.running || think.done || (hint ? !person_to_move() : !computer_to_move()))
        return;
    think.game = game;
    think.for_hint = hint;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    search_limits_for(hint ? HINT_LEVEL : app.level,
                      (uint64_t)ts.tv_nsec ^ ((uint64_t)ts.tv_sec << 20), &think.limits);
    if (hint && think.limits.time_ms > HINT_MS)
        think.limits.time_ms = HINT_MS;
    think.stop = 0;
    think.done = 0;
    think.generation = generation;
    if (pthread_create(&think.thread, NULL, think_main, NULL) != 0) {
        /* No thread: think here (the window waits, but the game goes on). */
        engine_search(&think.game, &think.limits, NULL, &think.report);
        think.done = 1;
        think.running = false;
        return;
    }
    think.running = true;
}

/* ------------------------------------------------------- the game -- */

static void changed(void)
{
    generation++;
    app.hint = MOVE_NONE;
    app.press_square = -1;
    app.dragging = false;
    app.selected = -1;
    app.promo_from = app.promo_to = -1;
    app.dirty = true;
}

/* Play a legal move: named, heard, and (unless it was dropped by the
 * mouse, already where it goes) slid into place. */
static bool play(move_t m, bool slide)
{
    char name[12];
    move_san(&game.pos, m, name);
    int ply = game.plies;
    if (!game_play(&game, m))
        return false;
    memcpy(san[ply], name, sizeof name);
    changed();
    app.slide = slide ? m : MOVE_NONE;
    app.slide_start = uptime_ns();
    sound_play(game.result != RESULT_NONE ? SOUND_END : in_check(&game.pos) ? SOUND_CHECK
               : (MOVE_FLAGS(m) & FLAG_CAPTURE) ? SOUND_CAPTURE : SOUND_MOVE);
    return true;
}

static void new_game(void)
{
    think_cancel();
    think.done = 0;
    game_new(&game);
    engine_new_game();
    changed();
}

static void take_back(void)
{
    think_cancel();
    think.done = 0;
    if (!game_take_back(&game))
        return;
    /* Against the computer, back to the person's own turn. */
    while (app.computer && game.pos.turn != app.human && game_take_back(&game))
        ;
    changed();
}

static void set_human(int colour)
{
    think_cancel();
    think.done = 0;
    app.human = colour;
    app.flipped = colour == BLACK;
    changed();
}

/* The computer's answer, when it is in and still about this game. */
static void think_collect(void)
{
    if (!__atomic_load_n(&think.done, __ATOMIC_ACQUIRE))
        return;
    if (think.running) {
        pthread_join(think.thread, NULL);
        think.running = false;
    }
    think.done = 0;
    if (think.generation != generation || think.report.best == MOVE_NONE)
        return;                             /* about a game that has changed since */
    if (think.for_hint) {
        if (person_to_move()) {
            app.hint = think.report.best;
            app.dirty = true;
        }
    } else if (computer_to_move()) {
        play(think.report.best, true);
    }
}

/* ----------------------------------------------------- the person -- */

static bool person_to_move(void)
{
    return game.result == RESULT_NONE && (!app.computer || game.pos.turn == app.human);
}

static uint64_t targets_of(int from)
{
    uint64_t t = 0;
    if (from < 0)
        return 0;
    move_t legal[MAX_MOVES];
    int n = moves_legal(&game.pos, legal);
    for (int i = 0; i < n; i++)
        if (MOVE_FROM(legal[i]) == from)
            t |= 1ull << MOVE_TO(legal[i]);
    return t;
}

/* The legal move from -> to with this promotion (0: none). */
static move_t find_move(int from, int to, int promo)
{
    move_t legal[MAX_MOVES];
    int n = moves_legal(&game.pos, legal);
    for (int i = 0; i < n; i++)
        if (MOVE_FROM(legal[i]) == from && MOVE_TO(legal[i]) == to && MOVE_PROMO(legal[i]) == promo)
            return legal[i];
    return MOVE_NONE;
}

/* A square chosen, by click, by drop or by Enter. `slide`: show the
 * move sliding (not after a drop). */
static void choose_square(int sq, bool slide)
{
    if (sq < 0 || !person_to_move())
        return;
    uint8_t pc = game.pos.sq[sq];
    if (app.selected >= 0 && (targets_of(app.selected) & (1ull << sq))) {
        if (find_move(app.selected, sq, QUEEN) != MOVE_NONE) {
            app.promo_from = app.selected;  /* ask which piece */
            app.promo_to = sq;
            app.dirty = true;
            return;
        }
        play(find_move(app.selected, sq, 0), slide);
        return;
    }
    if (pc != EMPTY && COLOUR_OF(pc) == game.pos.turn && sq != app.selected)
        app.selected = sq;
    else
        app.selected = -1;
    app.dirty = true;
}

static void choose_promotion(int kind)
{
    if (app.promo_from < 0)
        return;
    move_t m = kind != EMPTY ? find_move(app.promo_from, app.promo_to, kind) : MOVE_NONE;
    app.promo_from = app.promo_to = -1;
    app.dirty = true;
    if (m != MOVE_NONE)
        play(m, false);
}

static void set_fullscreen(bool on)
{
    if (wm_window_set_fullscreen(app.window, on) == 0)
        app.fullscreen = on;
}

static void press_button(int b)
{
    switch (b) {
    case BTN_NEW:      new_game(); break;
    case BTN_UNDO:     take_back(); break;
    case BTN_HINT:     think_start(true); app.dirty = true; break;
    case BTN_FLIP:     app.flipped = !app.flipped; app.dirty = true; break;
    case BTN_LEVEL:    app.level = (app.level + 1) % LEVELS; app.dirty = true; break;
    case BTN_SIDE:     set_human(app.human ^ 1); break;
    case BTN_OPPONENT:
        think_cancel();
        think.done = 0;
        app.computer = !app.computer;
        changed();
        break;
    default: break;
    }
}

static void move_cursor(int df, int dr)
{
    if (app.cursor < 0) {
        app.cursor = app.selected >= 0 ? app.selected : (app.human == WHITE ? SQ(4, 1) : SQ(4, 6));
    } else {
        if (app.flipped) {
            df = -df;
            dr = -dr;
        }
        int f = FILE_OF(app.cursor) + df, r = RANK_OF(app.cursor) + dr;
        if (f >= 0 && f < 8 && r >= 0 && r < 8)
            app.cursor = SQ(f, r);
    }
    app.dirty = true;
}

static void on_key(const struct input_event *ev)
{
    if (ev->action == KEY_ACTION_RELEASE)
        return;
    bool ctrl = (ev->modifiers & MOD_CTRL) != 0;
    bool repeat = ev->action == KEY_ACTION_REPEAT;
    if (app.promo_from >= 0) {
        switch (ev->key) {
        case KEY_Q: choose_promotion(QUEEN); break;
        case KEY_R: choose_promotion(ROOK); break;
        case KEY_B: choose_promotion(BISHOP); break;
        case KEY_N: choose_promotion(KNIGHT); break;
        case KEY_ENTER: case KEY_SPACE: choose_promotion(QUEEN); break;
        case KEY_ESCAPE: choose_promotion(EMPTY); break;
        default: break;
        }
        return;
    }
    if (ctrl) {
        if (ev->key == KEY_Q)
            app.quit = true;
        else if (ev->key == KEY_Z && !repeat)
            take_back();
        return;
    }
    switch (ev->key) {
    case KEY_LEFT:  move_cursor(-1, 0); break;
    case KEY_RIGHT: move_cursor(1, 0); break;
    case KEY_UP:    move_cursor(0, 1); break;
    case KEY_DOWN:  move_cursor(0, -1); break;
    case KEY_ENTER: case KEY_SPACE:
        if (app.cursor < 0)
            move_cursor(0, 0);
        else if (!repeat)
            choose_square(app.cursor, true);
        break;
    case KEY_ESCAPE:
        if (app.fullscreen)
            set_fullscreen(false);
        app.selected = app.cursor = -1;
        app.dirty = true;
        break;
    case KEY_F11: if (!repeat) set_fullscreen(!app.fullscreen); break;
    case KEY_N: if (!repeat) new_game(); break;
    case KEY_U: case KEY_BACKSPACE: if (!repeat) take_back(); break;
    case KEY_F: if (!repeat) press_button(BTN_FLIP); break;
    case KEY_H: if (!repeat) press_button(BTN_HINT); break;
    case KEY_M: if (!repeat) { sound_set_muted(!sound_muted()); app.dirty = true; } break;
    case KEY_L: if (!repeat) press_button(BTN_LEVEL); break;
    case KEY_S: if (!repeat) press_button(BTN_SIDE); break;
    case KEY_O: if (!repeat) press_button(BTN_OPPONENT); break;
    case KEY_1: case KEY_2: case KEY_3: case KEY_4: case KEY_5:
        app.level = ev->key - KEY_1;
        app.dirty = true;
        break;
    default: break;
    }
}

/* The mouse: a press on one of our pieces picks it up (selected); moved
 * a few pixels with the button held it is dragged, and dropped where the
 * button comes up - a legal square plays the move, anywhere else puts
 * it back. A press and release without moving is a click: on a target
 * it plays the selected piece's move, on the selected piece again it
 * puts it down. */
static void on_pointer(const struct input_event *ev)
{
    int hot = art_button_at(&app.layout, ev->x, ev->y);
    if (hot != app.hot) {
        app.hot = hot;
        app.dirty = true;
    }
    bool down = (ev->changed & BUTTON_LEFT) && (ev->buttons & BUTTON_LEFT);
    bool up = (ev->changed & BUTTON_LEFT) && !(ev->buttons & BUTTON_LEFT);

    if (app.press_square >= 0 && (ev->buttons & BUTTON_LEFT) && !down) {
        int dx = ev->x - app.press_x, dy = ev->y - app.press_y;
        if (!app.dragging && dx * dx + dy * dy >= DRAG_START * DRAG_START)
            app.dragging = true;
        if (app.dragging) {
            app.drag_x = ev->x;
            app.drag_y = ev->y;
            app.dirty = true;
        }
        return;
    }
    if (up) {
        int from = app.press_square;
        if (from < 0)
            return;
        bool dragged = app.dragging;
        app.press_square = -1;
        app.dragging = false;
        app.dirty = true;
        int sq = art_square_at(&app.layout, app.flipped, ev->x, ev->y);
        if (dragged) {
            if (sq >= 0 && sq != from && (targets_of(from) & (1ull << sq)))
                choose_square(sq, false);   /* it is where it goes already */
        } else if (app.press_was_selected && sq == from) {
            app.selected = -1;              /* clicked again: put down */
        }
        return;
    }
    if (!down)
        return;
    app.cursor = -1;                        /* the mouse is in use: no frame */
    app.dirty = true;
    if (app.promo_from >= 0) {
        struct scene sc = { .promo_square = app.promo_to, .flipped = app.flipped };
        choose_promotion(art_promo_at(&app.layout, &sc, ev->x, ev->y));
        return;
    }
    if (hot >= 0) {
        press_button(hot);
        return;
    }
    int sq = art_square_at(&app.layout, app.flipped, ev->x, ev->y);
    uint8_t pc = sq >= 0 ? game.pos.sq[sq] : EMPTY;
    if (sq >= 0 && person_to_move() && pc != EMPTY && COLOUR_OF(pc) == game.pos.turn) {
        app.press_was_selected = app.selected == sq;
        app.selected = sq;
        app.press_square = sq;
        app.press_x = app.drag_x = ev->x;
        app.press_y = app.drag_y = ev->y;
        app.slide = MOVE_NONE;
        return;
    }
    choose_square(sq, true);
}

/* ------------------------------------------------------ the picture -- */

static void describe(void)
{
    const char *side = game.pos.turn == WHITE ? "White" : "Black";
    if (game.result != RESULT_NONE)
        snprintf(app.status, sizeof app.status, "%s", result_text(game.result));
    else if (app.hint != MOVE_NONE)
        snprintf(app.status, sizeof app.status, "Hint: %s", hint_name);
    else if (think.running && think.for_hint)
        snprintf(app.status, sizeof app.status, "Looking for a good move...");
    else if (app.promo_from >= 0)
        snprintf(app.status, sizeof app.status, "Promote to: Queen, Rook, Bishop or Knight (Q R B N)");
    else if (think.running || computer_to_move())
        snprintf(app.status, sizeof app.status, "The computer is thinking...");
    else if (app.computer)
        snprintf(app.status, sizeof app.status, "Your move%s", in_check(&game.pos) ? ": check!" : "");
    else
        snprintf(app.status, sizeof app.status, "%s to move%s", side, in_check(&game.pos) ? ": check!" : "");
    const char *quiet = sound_muted() ? " - sound off" : "";
    if (app.computer)
        snprintf(app.detail, sizeof app.detail, "You play %s against the computer (%s)%s",
                 app.human == WHITE ? "White" : "Black", level_names[app.level], quiet);
    else
        snprintf(app.detail, sizeof app.detail, "Two players%s", quiet);
}

static void present(void)
{
    struct gfx_surface *s = wm_window_surface(app.window);
    if (s == NULL || s->width <= 0 || s->height <= 0)
        return;
    if (s->width != app.layout.width || s->height != app.layout.height)
        art_layout(&app.layout, s->width, s->height);
    if (app.hint != MOVE_NONE)
        move_san(&game.pos, app.hint, hint_name);
    describe();
    static char level_text[32], side_text[32];
    snprintf(level_text, sizeof level_text, "Level: %s", level_names[app.level]);
    snprintf(side_text, sizeof side_text, "Play %s", app.human == WHITE ? "Black" : "White");
    struct scene sc = {
        .game = &game, .flipped = app.flipped, .selected = app.selected, .cursor = app.cursor,
        .targets = app.promo_from < 0 ? targets_of(app.selected) : 0,
        .promo_square = app.promo_to, .status = app.status, .detail = app.detail,
        .button_text = { "New game", "Take back", "Hint", "Flip board", level_text, side_text,
                         app.computer ? "Two players" : "Play computer" },
        .hot_button = app.hot, .san = (const char (*)[12])san, .san_count = game.plies,
        .hint = app.hint, .drag_square = app.dragging ? app.press_square : -1,
        .drag_x = app.drag_x, .drag_y = app.drag_y, .slide = app.slide,
        .slide_t = app.slide != MOVE_NONE ? (float)(uptime_ns() - app.slide_start) / (float)SLIDE_NS : 1.0f,
    };
    if (!art_draw(s, &app.layout, &sc) && !app.art_warned) {
        fprintf(stderr, "chess: not enough memory for the pieces' pictures: letters instead\n");
        app.art_warned = true;
    }
    wm_window_present(app.window, NULL, 0);
    app.dirty = false;
}

/* --------------------------------------------- the selftest's window -- */

static void test_click(int32_t x, int32_t y)
{
    struct input_event ev = { 0 };
    ev.type = INPUT_EVENT_POINTER;
    ev.x = x;
    ev.y = y;
    ev.changed = BUTTON_LEFT;
    ev.buttons = BUTTON_LEFT;
    on_pointer(&ev);
    ev.buttons = 0;
    on_pointer(&ev);
}

/* Drag the piece on `from` to `to` as a hand would: press, three moves
 * on the way, release. */
static void test_drag(int from, int to)
{
    struct gfx_rect a = art_square_rect(&app.layout, app.flipped, from);
    struct gfx_rect b = art_square_rect(&app.layout, app.flipped, to);
    struct input_event ev = { 0 };
    ev.type = INPUT_EVENT_POINTER;
    for (int i = 0; i <= 4; i++) {
        ev.x = a.x + a.w / 2 + (b.x - a.x) * i / 4;
        ev.y = a.y + a.h / 2 + (b.y - a.y) * i / 4;
        ev.changed = (i == 0 || i == 4) ? BUTTON_LEFT : 0;
        ev.buttons = i < 4 ? BUTTON_LEFT : 0;
        on_pointer(&ev);
    }
}

static void test_click_button(int b)
{
    struct gfx_rect r = app.layout.button[b];
    test_click(r.x + r.w / 2, r.y + r.h / 2);
}

/* Write three pixels of what was drawn for the runner to compare with
 * the screen; 0 asked, 2 no runner here. */
static int test_probe(void)
{
    struct gfx_surface *s = wm_window_surface(app.window);
    if (s == NULL)
        return -1;
    static const int at[3][2] = { { 1, 1 }, { 2, 3 }, { 3, 2 } };
    char lines[3][40];
    for (int i = 0; i < 3; i++) {
        int32_t x = s->width * at[i][0] / 4, y = s->height * at[i][1] / 4;
        snprintf(lines[i], sizeof lines[i], "%d %d %06x\n", (int)x, (int)y,
                 (unsigned)(s->pixels[(size_t)y * (size_t)s->stride + (size_t)x] & 0xFFFFFF));
        printf("chess --selftest window: drew %s", lines[i]);
    }
    struct stat st;
    if (stat(PROBE_DIR, &st) != 0)
        return 2;
    remove(ANSWER_FILE);
    FILE *f = fopen(PROBE_FILE ".new", "w");
    if (f == NULL)
        return -1;
    for (int i = 0; i < 3; i++)
        fputs(lines[i], f);
    if (fclose(f) != 0 || rename(PROBE_FILE ".new", PROBE_FILE) != 0)
        return -1;
    return 0;
}

/* stage 0: full screen; e2-e4 by dragging the pawn;
 * stage 1: the computer answers, its move slides in;
 * stage 2: the Hint button: a legal move outlined;
 * stage 3: the Take back button: back to the start; the picture probed;
 * stage 4: the runner's answer read. */
static bool test_ok_drag, test_ok_reply, test_ok_hint, test_ok_undo;

static bool test_legal(move_t m)
{
    move_t legal[MAX_MOVES];
    int n = moves_legal(&game.pos, legal);
    for (int i = 0; i < n; i++)
        if (legal[i] == m)
            return true;
    return false;
}

static void test_step(void)
{
    if (!app.test)
        return;
    app.test_loops++;
    int32_t sw = 0, sh = 0, work = 0;
    wm_screen_size(&sw, &sh, &work);
    struct gfx_surface *s = wm_window_surface(app.window);
    switch (app.test_stage) {
    case 0:
        if (s == NULL || s->width != sw || s->height != sh || app.layout.width != sw)
            return;                         /* not full screen yet */
        test_drag(SQ(4, 1), SQ(4, 3));
        test_ok_drag = game.plies == 1 && game.pos.sq[SQ(4, 3)] == PIECE(WHITE, PAWN) &&
                       app.slide == MOVE_NONE;
        app.test_stage = 1;
        break;
    case 1:
        if (game.plies < 2 || app.slide != MOVE_NONE)
            return;                         /* thinking, or still sliding */
        test_ok_reply = game.plies == 2 && game.pos.turn == WHITE;
        printf("chess --selftest window: White e4 (dragged), the computer answered %s\n", san[1]);
        test_click_button(BTN_HINT);
        app.test_stage = 2;
        break;
    case 2:
        if (think.running || think.done)
            return;                         /* the hint is being worked out */
        test_ok_hint = app.hint != MOVE_NONE && test_legal(app.hint);
        printf("chess --selftest window: Hint suggests %s\n", test_ok_hint ? hint_name : "NOTHING");
        app.test_stage = 3;
        break;
    case 3: {
        test_click_button(BTN_UNDO);
        struct position start;
        position_start(&start);
        test_ok_undo = game.plies == 0 && memcmp(&game.pos, &start, sizeof start) == 0;
        app.selected = SQ(6, 0);            /* show the knight's moves too */
        present();
        app.test_probe = test_probe();
        app.test_stage = 4;
        break;
    }
    case 4: {
        FILE *f = app.test_probe == 0 ? fopen(ANSWER_FILE, "r") : NULL;
        if (f != NULL) {
            char line[200] = "";
            if (fgets(line, sizeof line, f) != NULL) {
                app.test_probe = strncmp(line, "ok", 2) == 0 ? 1 : -1;
                printf("chess --selftest window: the screen probe says: %s", line);
            }
            fclose(f);
        }
        if (app.test_probe != 0)
            app.quit = true;
        break;
    }
    default:
        break;
    }
}

/* ---------------------------------------------------------- the loop -- */

static volatile sig_atomic_t terminated;

static void on_sigterm(int sig)
{
    (void)sig;
    terminated = 1;
}

static int run_window(void)
{
    int err = 0;
    app.window = wm_window_open(TITLE, WINDOW_W, WINDOW_H, WM_FLAG_RESIZABLE, NULL, &err);
    if (app.window == NULL) {
        fprintf(stderr, "chess: no window (error %d): it runs on the desktop\n", err);
        return app.test ? EXIT_NO_DESKTOP : 1;
    }
    struct sigaction sa = { 0 };
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);
    if (app.test) {
        printf("chess --selftest window: opened\n");
        app.level = 0;                      /* a quick answer */
        set_fullscreen(true);
    }
    if (!sound_open() && !app.test)
        fprintf(stderr, "chess: no sound stream: playing silently\n");
    if (app.test)
        sound_set_muted(true);
    new_game();
    present();

    uint64_t deadline = uptime_ns() + 60ull * 1000000000ull;
    while (!app.quit && !terminated) {
        if (app.test && uptime_ns() > deadline)
            break;
        think_start(false);
        struct wm_event ev;
        bool busy = think.running || app.test || app.slide != MOVE_NONE;
        int got = wm_wait_event(&ev, busy ? 10 : 500);
        if (got < 0)
            break;
        if (got > 0) {
            switch (ev.type) {
            case WM_EVENT_CLOSE:
            case WM_EVENT_GONE:
                app.quit = true;
                break;
            case WM_EVENT_KEY:
                on_key(&ev.input);
                break;
            case WM_EVENT_POINTER:
                on_pointer(&ev.input);
                break;
            case WM_EVENT_FOCUS:
                if (!ev.on) {                   /* the button's release may never come */
                    app.press_square = -1;
                    app.dragging = false;
                }
                app.dirty = true;
                break;
            case WM_EVENT_RESIZE:
            case WM_EVENT_VISIBLE:
                app.dirty = true;
                break;
            default:
                break;
            }
        }
        think_collect();
        if (app.slide != MOVE_NONE) {
            if (uptime_ns() - app.slide_start >= SLIDE_NS)
                app.slide = MOVE_NONE;
            app.dirty = true;               /* the next step, or the last */
        }
        if (app.dirty)
            present();
        test_step();
    }
    think_cancel();
    sound_close();
    wm_window_close(app.window);
    art_free();
    if (!app.test)
        return 0;
    const char *probe = app.test_probe == 1 ? "on the screen"
                      : app.test_probe == 2 ? "not checked on the screen (no runner)"
                      : app.test_probe == -1 ? "NOT ON THE SCREEN" : "NO ANSWER";
    bool ok = test_ok_drag && test_ok_reply && test_ok_hint && test_ok_undo &&
              (app.test_probe == 1 || app.test_probe == 2);
    printf("%s: chess --selftest window: e2-e4 dragged %s, the computer %s, Hint %s, Take back %s, "
           "the picture %s\n", ok ? "ok" : "FAILED", test_ok_drag ? "and played" : "NOT PLAYED",
           test_ok_reply ? "answered" : "DID NOT ANSWER", test_ok_hint ? "gave a legal move" : "FAILED",
           test_ok_undo ? "went back to the start" : "FAILED", probe);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------ selftest -- */

/* The start position drawn off screen: a piece on e1, nothing on e4, the
 * pieces as pictures (not letters). */
static int picture_selftest(void)
{
    struct gfx_surface s;
    if (gfx_surface_alloc(&s, 900, 720) != 0) {
        printf("FAILED: a 900x720 picture to draw into\n");
        return 1;
    }
    game_new(&game);
    struct layout l;
    art_layout(&l, s.width, s.height);
    struct scene sc = { .game = &game, .selected = -1, .cursor = -1, .promo_square = -1,
                        .hot_button = -1, .san = (const char (*)[12])san, .drag_square = -1 };
    bool pictures = art_draw(&s, &l, &sc);
    struct gfx_rect e1 = art_square_rect(&l, false, SQ(4, 0)), e4 = art_square_rect(&l, false, SQ(4, 3));
    uint32_t piece = gfx_get_pixel(&s, e1.x + e1.w / 2, e1.y + e1.h * 2 / 3) & 0xFFFFFF;
    uint32_t empty = gfx_get_pixel(&s, e4.x + e4.w / 2, e4.y + e4.h / 2) & 0xFFFFFF;
    uint32_t board_e1 = gfx_get_pixel(&s, e1.x + 1, e1.y + e1.h / 2) & 0xFFFFFF;
    bool ok = pictures && l.square >= 40 && piece != board_e1 && empty == 0xECD9B6;
    printf("%s: the start position drawn (squares %d px, pieces as pictures: %s, e1 %06x on %06x, e4 %06x)\n",
           ok ? "ok" : "FAILED", (int)l.square, pictures ? "yes" : "NO", (unsigned)piece,
           (unsigned)board_e1, (unsigned)empty);
    gfx_surface_free(&s);
    art_free();
    return ok ? 0 : 1;
}

static int selftest(void)
{
    int failed = chess_selftest();
    failed += picture_selftest();
    /* Streams open without a sound device, so this holds everywhere. */
    bool heard = sound_open() && sound_check();
    printf("%s: a sound stream opens and takes a move's sound\n", heard ? "ok" : "FAILED");
    failed += !heard;
    sound_close();
    app.test = true;
    int window = run_window();
    if (window == EXIT_NO_DESKTOP)
        printf("chess selftest: no desktop here: the window part skipped\n");
    else if (window != 0)
        failed++;
    printf("chess selftest: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}

static void usage(FILE *out)
{
    fprintf(out,
            "Chess - play the computer (five levels) or a friend.\n"
            "  chess              play, in a window\n"
            "  chess --selftest   check the game; 0 if all is well\n"
            "Mouse: drag a piece, or click it and then where it goes. Keys: arrows and\n"
            "Enter or Space move a frame and pick up/put down; N new game; U, Backspace\n"
            "or Ctrl+Z take back; H hint; F flip the board; L or 1-5 the level; S play\n"
            "the other side; O computer or two players; M sound; F11 full screen;\n"
            "Esc cancel; Ctrl+Q quit.\n");
}

int main(int argc, char **argv)
{
    rules_init();
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        usage(stdout);
        return 0;
    }
    if (argc > 1) {
        usage(stderr);
        return 2;
    }
    return run_window();
}
