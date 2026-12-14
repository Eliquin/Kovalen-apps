/*
 * main.c - KovalenChess: chess with cards. The window, the person's
 * moves and cards, the computer's turn.
 *
 *   kovalenchess              play, in a window
 *   kovalenchess --selftest   the rules, the cards, the engines and the
 *                             picture; then, on the desktop, a card played
 *                             by clicks in a full screen window, the
 *                             computer's answer, a hint, a dragged move,
 *                             take back to the start, and the picture
 *                             checked on the screen; 0 if all pass
 *   kovalenchess --help       the keys
 *
 * The rules of the cards are in cards.h. On the screen: the opponent's
 * hand above the board, yours below (the side at the bottom of the
 * board), both face up; the last card played and the face-down deck in
 * the right-hand column, under and over the move list.
 *
 * Playing a card: click it (or Tab through the cards that can be played
 * now). A status card (Shield, Fortress, Thorns, Freeze, Disarm) then
 * asks for its piece, after which you make a normal move - the two are
 * one turn. A move card asks for its piece, then where it goes (Quick
 * Step: its first stop, then its second; Swap: the second piece; Revive:
 * only the square), and the choice of piece if a pawn promotes. Squares
 * that can be chosen are marked. Esc, or a click on the card again,
 * gives it back.
 *
 * Pieces move with the mouse (drag, or click and click) or the keys
 * (the arrows move a frame, Enter or Space picks up and puts down). Hint
 * asks the computer (at the Hard level, a second at most) for the
 * person's best turn, cards included, and outlines it.
 *
 * The window is an ordinary one (not WM_FLAG_FLIP): the picture changes
 * only when something happens, and the surface keeps the last picture,
 * which the self-test's screen probe reads back.
 *
 * The computer thinks on a thread of its own (kengine.c, with a 1 MB
 * stack: the search recurses) on a copy of the game, so the window
 * keeps answering; anything that changes the game meanwhile (new game,
 * take back, other side) stops that search and its answer is thrown
 * away (a generation number tells).
 *
 * Keys: N new game, U or Backspace or Ctrl+Z take back, H hint, Tab a
 * card, F flip the board, L or 1-5 the computer's level, S play the
 * other side, O computer or person, M sound on/off, F11 full screen,
 * Esc cancel, Ctrl+Q quit.
 */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "cards.h"
#include "art.h"
#include "sound.h"
#include "kovalen.h"
#include "wm/wm.h"
#include "gfx/system.h"

#define TITLE       "KovalenChess"
#define WINDOW_W    960
#define WINDOW_H    960
#define EXIT_NO_DESKTOP 3
#define SLIDE_NS    180000000ull        /* a move slides into place in 0.18 s */
#define DRAG_START  4                   /* pixels the mouse moves before a drag */
#define HINT_LEVEL  3                   /* the hint thinks like Hard ... */
#define HINT_MS     1000                /* ... for a second at most */
#define THINK_STACK (1024 * 1024)
#define PICK_NONE   (-2)                /* a card's square not chosen yet */

#define PROBE_DIR   "/tmp/selftest-screen"
#define PROBE_FILE  PROBE_DIR "/probe"
#define ANSWER_FILE PROBE_DIR "/answer"

static struct kgame kg;
static char names[MAX_PLIES][48];           /* the actions played, named */
static char hint_name[48];

/* The actions of the chosen move card (Swap: each pair both ways). */
static struct action cands[2 * MAX_ACTIONS];
static int cand_count;

static struct {
    struct wm_window *window;
    struct layout layout;
    bool quit, fullscreen, dirty, art_warned;
    int  level;                             /* 0..LEVELS-1 */
    int  human;                             /* WHITE or BLACK */
    bool computer;                          /* false: two people */
    bool flipped;
    int  selected, cursor;
    int  promo_from, promo_to;              /* a pawn's promotion choice, or -1 */
    bool promo_card;                        /* the choice is a card's (picks below) */
    int  hot, hot_row, hot_card;
    bool has_hint;
    struct action hint;
    int  press_square;                      /* the mouse went down on our piece here, or -1 */
    int32_t press_x, press_y, drag_x, drag_y;
    bool dragging, press_was_selected;
    int  slide_from, slide_to;              /* sliding into place, or -1 */
    uint64_t slide_start;
    /* the chosen card */
    int  card_slot, card;                   /* hand index and kind; -1, 0: none */
    int  pending_target;                    /* a status card's piece, chosen; or -1 */
    int  pick_from, pick_via, pick_to;      /* a move card's squares so far, or PICK_NONE */
    int  pick_field;                        /* which one is asked for: 0 from, 1 via, 2 to */
    uint64_t card_targets;                  /* the squares that can be chosen now */
    const char *notice;                     /* said once in the top bar, or NULL */
    char status[128], detail[128];
    /* the selftest's window part */
    bool test;
    int  test_stage, test_probe;
} app = { .level = 2, .human = WHITE, .computer = true, .selected = -1, .cursor = -1,
          .promo_from = -1, .promo_to = -1, .hot = -1, .hot_row = -1, .hot_card = -1,
          .press_square = -1, .slide_from = -1, .slide_to = -1, .card_slot = -1,
          .pending_target = -1 };

/* -------------------------------------------------- the computer -- */

static struct {
    pthread_t thread;
    bool running;                   /* a thread to join */
    volatile int stop;
    int  done;                      /* set by the thread when the choice is in */
    unsigned generation;            /* of the game it was asked about */
    bool for_hint;                  /* the person's hint, not the computer's turn */
    struct kgame game;              /* its own copy */
    struct search_limits limits;
    struct kchoice choice;
} think;
static unsigned generation;         /* grows whenever the game changes under it */

static void *think_main(void *arg)
{
    (void)arg;
    kengine_choose(&think.game, &think.limits, &think.stop, &think.choice);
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
    return app.computer && kg.now.result == RESULT_NONE && kg.now.pos.turn != app.human;
}

static bool person_to_move(void)
{
    return kg.now.result == RESULT_NONE && (!app.computer || kg.now.pos.turn == app.human);
}

/* The computer's turn when it is its turn; or, asked, a hint for the person. */
static void think_start(bool hint)
{
    if (think.running || think.done || (hint ? !person_to_move() : !computer_to_move()))
        return;
    think.game = kg;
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
    pthread_attr_t attr;
    bool have_attr = pthread_attr_init(&attr) == 0;
    if (have_attr && pthread_attr_setstacksize(&attr, THINK_STACK) != 0) {
        pthread_attr_destroy(&attr);
        have_attr = false;
    }
    int made = pthread_create(&think.thread, have_attr ? &attr : NULL, think_main, NULL);
    if (have_attr)
        pthread_attr_destroy(&attr);
    if (made != 0) {
        /* No thread: think here (the window waits, but the game goes on). */
        kengine_choose(&think.game, &think.limits, NULL, &think.choice);
        think.done = 1;
        think.running = false;
        return;
    }
    think.running = true;
}

/* ------------------------------------------------------- the game -- */

static void card_cancel(void)
{
    app.card_slot = -1;
    app.card = CARD_NONE;
    app.pending_target = -1;
    app.pick_from = app.pick_via = app.pick_to = PICK_NONE;
    app.pick_field = 0;
    app.card_targets = 0;
    app.promo_card = false;
    cand_count = 0;
}

static void changed(void)
{
    generation++;
    app.has_hint = false;
    app.press_square = -1;
    app.dragging = false;
    app.selected = -1;
    app.promo_from = app.promo_to = -1;
    card_cancel();
    app.dirty = true;
}

static int pieces_on(const struct position *p)
{
    int n = 0;
    for (int sq = 0; sq < 64; sq++)
        n += p->sq[sq] != EMPTY;
    return n;
}

/* The squares an action moves a piece between, for the outline and the
 * slide: -1 where there is none. */
static void action_squares(const struct action *a, int *from, int *to)
{
    if (a->card == CARD_NONE || card_info[a->card].status) {
        *from = MOVE_FROM(a->move);
        *to = MOVE_TO(a->move);
    } else {
        *from = a->from;
        *to = a->to;
    }
}

/* Play a legal action: named, heard, and (unless dropped by the mouse,
 * already where it goes) slid into place. */
static bool play(const struct action *a, bool slide)
{
    char name[48];
    action_name(&kg.now, a, name, sizeof name);
    int ply = kg.plies;
    int before = pieces_on(&kg.now.pos);
    if (!kgame_play(&kg, a))
        return false;
    memcpy(names[ply], name, sizeof name);
    changed();
    int from, to;
    action_squares(a, &from, &to);
    bool slides = slide && from >= 0 && to >= 0 && from != to && a->card != CARD_SWAP;
    app.slide_from = slides ? from : -1;
    app.slide_to = slides ? to : -1;
    app.slide_start = uptime_ns();
    sound_play(kg.now.result != RESULT_NONE ? SOUND_END
               : in_check(&kg.now.pos) ? SOUND_CHECK
               : a->card != CARD_NONE ? SOUND_CARD
               : pieces_on(&kg.now.pos) < before ? SOUND_CAPTURE : SOUND_MOVE);
    return true;
}

static void new_game(void)
{
    think_cancel();
    think.done = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    kgame_new(&kg, (uint64_t)ts.tv_nsec * 0x9E3779B97F4A7C15ull ^ (uint64_t)ts.tv_sec);
    engine_new_game();
    changed();
}

static void take_back(void)
{
    think_cancel();
    think.done = 0;
    if (!kgame_take_back(&kg))
        return;
    /* Against the computer, back to the person's own turn. */
    while (app.computer && kg.now.pos.turn != app.human && kgame_take_back(&kg))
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
    const struct action *a = &think.choice.action;
    if (think.generation != generation || (a->card == CARD_NONE && a->move == MOVE_NONE))
        return;                             /* about a game that has changed since */
    if (think.for_hint) {
        if (person_to_move()) {
            app.hint = *a;
            app.has_hint = true;
            action_name(&kg.now, a, hint_name, sizeof hint_name);
            app.dirty = true;
        }
    } else if (computer_to_move()) {
        if (!play(a, true))
            fprintf(stderr, "kovalenchess: the computer chose a turn the rules refuse: %s\n",
                    think.choice.action.card ? card_info[think.choice.action.card].name : "a move");
    }
}

/* ------------------------------------------------- normal moves -- */

/* The state normal moves are made from: now, or with the chosen status
 * card already on its piece. */
static const struct bstate *move_state(struct bstate *buf)
{
    if (app.card_slot < 0 || app.pending_target < 0)
        return &kg.now;
    *buf = kg.now;
    if (!status_apply(buf, app.card, app.pending_target))
        return &kg.now;                     /* can't happen: it was offered */
    return buf;
}

static int allowed(move_t *out)
{
    struct bstate b;
    return moves_allowed(move_state(&b), out);
}

/* While a card is being aimed, the board answers the card, not moves. */
static bool aiming(void)
{
    return app.card_slot >= 0 && app.pending_target < 0;
}

static uint64_t targets_of(int from)
{
    if (from < 0 || aiming())
        return 0;
    uint64_t t = 0;
    move_t m[MAX_MOVES];
    int n = allowed(m);
    for (int i = 0; i < n; i++)
        if (MOVE_FROM(m[i]) == from)
            t |= 1ull << MOVE_TO(m[i]);
    return t;
}

/* The allowed move from -> to with this promotion (0: none). */
static move_t find_move(int from, int to, int promo)
{
    move_t m[MAX_MOVES];
    int n = allowed(m);
    for (int i = 0; i < n; i++)
        if (MOVE_FROM(m[i]) == from && MOVE_TO(m[i]) == to && MOVE_PROMO(m[i]) == promo)
            return m[i];
    return MOVE_NONE;
}

static bool play_move(move_t m, bool slide)
{
    struct action a = { .card = CARD_NONE, .target = -1, .from = (int8_t)MOVE_FROM(m),
                        .to = (int8_t)MOVE_TO(m), .via = -1, .promo = (uint8_t)MOVE_PROMO(m), .move = m };
    if (app.card_slot >= 0 && app.pending_target >= 0) {
        a.card = (uint8_t)app.card;
        a.target = (int8_t)app.pending_target;
    }
    return play(&a, slide);
}

/* ---------------------------------------------------------- cards -- */

static bool cand_fits(const struct action *c)
{
    return (app.pick_from == PICK_NONE || c->from == app.pick_from) &&
           (app.pick_via == PICK_NONE || c->via == app.pick_via) &&
           (app.pick_to == PICK_NONE || c->to == app.pick_to);
}

static int field_of(const struct action *c, int field)
{
    return field == 0 ? c->from : field == 1 ? c->via : c->to;
}

static void set_field(int field, int value)
{
    if (field == 0)
        app.pick_from = value;
    else if (field == 1)
        app.pick_via = value;
    else
        app.pick_to = value;
}

static bool play_card(const struct action *c)
{
    struct action a = *c;
    if (a.card == CARD_SWAP && a.from > a.to) {     /* the rules list each pair once */
        int8_t t = a.from;
        a.from = a.to;
        a.to = t;
    }
    if (play(&a, true))
        return true;
    card_cancel();
    app.notice = "That card can't be played like that";
    app.dirty = true;
    return false;
}

/* After each choice: fill in what has only one answer (no square at
 * all, or the piece's own square), play the card when all is chosen, or
 * open the promotion choice; else mark the squares for the next choice. */
static void card_advance(void)
{
    app.dirty = true;
    for (;;) {
        int field = app.pick_from == PICK_NONE ? 0 : app.pick_via == PICK_NONE ? 1
                  : app.pick_to == PICK_NONE ? 2 : 3;
        if (field == 3) {
            const struct action *one = NULL;
            int kinds = 0;
            uint8_t seen = 0;
            for (int i = 0; i < cand_count; i++)
                if (cand_fits(&cands[i]) && !(seen & (1u << (cands[i].promo & 7)))) {
                    seen |= (uint8_t)(1u << (cands[i].promo & 7));
                    kinds++;
                    one = &cands[i];
                }
            if (kinds == 0) {
                card_cancel();
            } else if (kinds == 1) {
                play_card(one);
            } else {
                app.promo_card = true;
                app.promo_from = app.pick_from;
                app.promo_to = app.pick_to;
            }
            return;
        }
        uint64_t mask = 0;
        bool none = false;
        for (int i = 0; i < cand_count; i++)
            if (cand_fits(&cands[i])) {
                int v = field_of(&cands[i], field);
                if (v < 0)
                    none = true;
                else
                    mask |= 1ull << v;
            }
        if (mask == 0 && !none) {
            card_cancel();
            return;
        }
        if (mask == 0) {
            set_field(field, -1);
            continue;
        }
        if (!none && field > 0 && app.pick_from >= 0 && mask == 1ull << app.pick_from) {
            set_field(field, app.pick_from);
            continue;
        }
        app.pick_field = field;
        app.card_targets = mask;
        return;
    }
}

/* The hand index of each card the side to move can play now: a bit each. */
static uint8_t playable_cards(void)
{
    static struct action all[MAX_ACTIONS];
    const struct bstate *st = &kg.now;
    int side = st->pos.turn;
    uint8_t bits = 0;
    if (st->result != RESULT_NONE)
        return 0;
    int n = -1;
    for (int i = 0; i < st->hand_count[side]; i++) {
        int k = st->hand[side][i];
        if (card_info[k].status) {
            if (status_targets(st, k) != 0)
                bits |= (uint8_t)(1u << i);
            continue;
        }
        if (n < 0)
            n = actions_legal(st, all, MAX_ACTIONS);
        for (int j = 0; j < n; j++)
            if (all[j].card == k) {
                bits |= (uint8_t)(1u << i);
                break;
            }
    }
    return bits;
}

static void card_choose(int slot)
{
    if (!person_to_move() || slot < 0 || slot >= kg.now.hand_count[kg.now.pos.turn])
        return;
    app.dirty = true;
    if (slot == app.card_slot) {            /* the same card again: given back */
        card_cancel();
        return;
    }
    card_cancel();
    app.selected = -1;
    app.has_hint = false;
    if (!(playable_cards() & (1u << slot))) {
        app.notice = "That card can't be played now";
        return;
    }
    app.card_slot = slot;
    app.card = kg.now.hand[kg.now.pos.turn][slot];
    if (card_info[app.card].status) {
        app.card_targets = status_targets(&kg.now, app.card);
        return;
    }
    static struct action all[MAX_ACTIONS];
    int n = actions_legal(&kg.now, all, MAX_ACTIONS);
    for (int i = 0; i < n; i++) {
        if (all[i].card != app.card)
            continue;
        cands[cand_count++] = all[i];
        if (all[i].card == CARD_SWAP) {
            struct action b = all[i];
            b.from = all[i].to;
            b.to = all[i].from;
            cands[cand_count++] = b;
        }
    }
    card_advance();
}

/* A square chosen while a card is aimed: true if the card took it. */
static bool card_square(int sq)
{
    if (!aiming() || sq < 0 || !(app.card_targets & (1ull << sq)))
        return false;
    if (card_info[app.card].status) {
        app.pending_target = sq;
        app.card_targets = 0;
        app.dirty = true;
        return true;
    }
    set_field(app.pick_field, sq);
    card_advance();
    return true;
}

/* Tab: the next card that can be played, after the chosen one; none
 * after the last. */
static void card_next(void)
{
    if (!person_to_move())
        return;
    uint8_t bits = playable_cards();
    int count = kg.now.hand_count[kg.now.pos.turn];
    for (int i = app.card_slot + 1; i < count; i++)
        if (bits & (1u << i)) {
            card_choose(i);
            return;
        }
    card_cancel();
    app.dirty = true;
}

/* ----------------------------------------------------- the person -- */

/* A square chosen, by click, by drop or by Enter. `slide`: show the
 * move sliding (not after a drop). */
static void choose_square(int sq, bool slide)
{
    if (sq < 0 || !person_to_move())
        return;
    if (aiming()) {
        if (card_square(sq))
            return;
        card_cancel();                      /* elsewhere: the card goes back */
    }
    uint8_t pc = kg.now.pos.sq[sq];
    if (app.selected >= 0 && (targets_of(app.selected) & (1ull << sq))) {
        if (find_move(app.selected, sq, QUEEN) != MOVE_NONE) {
            app.promo_from = app.selected;  /* ask which piece */
            app.promo_to = sq;
            app.dirty = true;
            return;
        }
        play_move(find_move(app.selected, sq, 0), slide);
        return;
    }
    if (pc != EMPTY && COLOUR_OF(pc) == kg.now.pos.turn && sq != app.selected)
        app.selected = sq;
    else
        app.selected = -1;
    app.dirty = true;
}

static void choose_promotion(int kind)
{
    if (app.promo_from < 0)
        return;
    app.dirty = true;
    if (app.promo_card) {
        app.promo_from = app.promo_to = -1;
        app.promo_card = false;
        for (int i = 0; kind != EMPTY && i < cand_count; i++)
            if (cand_fits(&cands[i]) && cands[i].promo == kind) {
                play_card(&cands[i]);
                return;
            }
        card_cancel();
        return;
    }
    move_t m = kind != EMPTY ? find_move(app.promo_from, app.promo_to, kind) : MOVE_NONE;
    app.promo_from = app.promo_to = -1;
    if (m != MOVE_NONE)
        play_move(m, false);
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
    app.notice = NULL;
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
        if (app.card_slot >= 0) {
            card_cancel();
        } else {
            if (app.fullscreen)
                set_fullscreen(false);
            app.selected = app.cursor = -1;
        }
        app.dirty = true;
        break;
    case KEY_TAB: if (!repeat) card_next(); break;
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

static int bottom_side(void)
{
    return app.flipped ? BLACK : WHITE;
}

static int card_under(int32_t x, int32_t y, int *row)
{
    int b = bottom_side();
    int count[2] = { kg.now.hand_count[b ^ 1], kg.now.hand_count[b] };
    return art_card_at(&app.layout, count, x, y, row);
}

/* The mouse: a press on one of our pieces picks it up (selected); moved
 * a few pixels with the button held it is dragged, and dropped where the
 * button comes up - a legal square plays the move, anywhere else puts
 * it back. A press and release without moving is a click: on a target
 * it plays the selected piece's move, on the selected piece again it
 * puts it down. A click on a card of the side to move chooses it; while
 * a card is aimed, a click on a marked square is the card's. */
static void on_pointer(const struct input_event *ev)
{
    int hot = art_button_at(&app.layout, ev->x, ev->y);
    int row = -1, card = card_under(ev->x, ev->y, &row);
    if (hot != app.hot || card != app.hot_card || row != app.hot_row) {
        app.hot = hot;
        app.hot_card = card;
        app.hot_row = row;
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
    app.notice = NULL;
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
    if (card >= 0) {
        int side = row == 1 ? bottom_side() : bottom_side() ^ 1;
        if (side == kg.now.pos.turn)
            card_choose(card);
        return;
    }
    int sq = art_square_at(&app.layout, app.flipped, ev->x, ev->y);
    if (aiming()) {
        choose_square(sq, true);
        return;
    }
    uint8_t pc = sq >= 0 ? kg.now.pos.sq[sq] : EMPTY;
    if (sq >= 0 && person_to_move() && pc != EMPTY && COLOUR_OF(pc) == kg.now.pos.turn) {
        app.press_was_selected = app.selected == sq;
        app.selected = sq;
        app.press_square = sq;
        app.press_x = app.drag_x = ev->x;
        app.press_y = app.drag_y = ev->y;
        app.slide_from = app.slide_to = -1;
        return;
    }
    choose_square(sq, true);
}

/* ------------------------------------------------------ the picture -- */

static void square_name(int sq, char out[3])
{
    out[0] = (char)('a' + FILE_OF(sq));
    out[1] = (char)('1' + RANK_OF(sq));
    out[2] = 0;
}

static void describe(void)
{
    const struct bstate *st = &kg.now;
    const char *side = st->pos.turn == WHITE ? "White" : "Black";
    const char *check = in_check(&st->pos) ? ": check!" : "";
    const char *name = app.card > CARD_NONE ? card_info[app.card].name : "";
    if (st->result != RESULT_NONE) {
        snprintf(app.status, sizeof app.status, "%s", result_text(st->result));
    } else if (app.notice != NULL) {
        snprintf(app.status, sizeof app.status, "%s", app.notice);
    } else if (app.has_hint) {
        snprintf(app.status, sizeof app.status, "Hint: %s", hint_name);
    } else if (think.running && think.for_hint) {
        snprintf(app.status, sizeof app.status, "Looking for a good turn...");
    } else if (app.promo_from >= 0) {
        snprintf(app.status, sizeof app.status, "Promote to: Queen, Rook, Bishop or Knight (Q R B N)");
    } else if (think.running || computer_to_move()) {
        snprintf(app.status, sizeof app.status, "The computer is thinking...");
    } else if (app.card_slot >= 0 && card_info[app.card].status) {
        if (app.pending_target < 0) {
            snprintf(app.status, sizeof app.status, "%s: choose %s (Esc gives it back)", name,
                     card_info[app.card].family == FAMILY_HEX ? "an enemy piece" : "one of your pieces");
        } else {
            char sq[3];
            square_name(app.pending_target, sq);
            snprintf(app.status, sizeof app.status, "%s on %s: now make your move%s", name, sq, check);
        }
    } else if (app.card_slot >= 0) {
        const char *ask = app.pick_field == 0 ? (app.card == CARD_SWAP ? "choose the first piece" : "choose the piece")
                        : app.pick_field == 1 ? "choose its first stop"
                        : app.card == CARD_SWAP ? "choose the piece to trade places with"
                        : app.card == CARD_REVIVE ? "choose the square" : "choose where it goes";
        snprintf(app.status, sizeof app.status, "%s: %s (Esc gives it back)", name, ask);
    } else if (app.computer) {
        snprintf(app.status, sizeof app.status, "Your move%s", check);
    } else {
        snprintf(app.status, sizeof app.status, "%s to move%s", side, check);
    }
    const char *quiet = sound_muted() ? " - sound off" : "";
    if (app.computer)
        snprintf(app.detail, sizeof app.detail, "You play %s against the computer (%s)%s",
                 app.human == WHITE ? "White" : "Black", level_names[app.level], quiet);
    else
        snprintf(app.detail, sizeof app.detail, "Two players%s", quiet);
}

/* What the scene shows of the game: the last move, the last card. */
static void fill_scene(struct scene *sc)
{
    sc->state = &kg.now;
    sc->names = (const char (*)[48])names;
    sc->name_count = kg.plies;
    sc->last_from = sc->last_to = -1;
    if (kg.plies > 0)
        action_squares(&kg.played[kg.plies - 1], &sc->last_from, &sc->last_to);
    sc->last_card = CARD_NONE;
    for (int i = kg.plies - 1; i >= 0; i--)
        if (kg.played[i].card != CARD_NONE) {
            sc->last_card = kg.played[i].card;
            sc->last_card_side = kg.before[i].pos.turn;
            break;
        }
}

static void present(void)
{
    struct gfx_surface *s = wm_window_surface(app.window);
    if (s == NULL || s->width <= 0 || s->height <= 0)
        return;
    if (s->width != app.layout.width || s->height != app.layout.height)
        art_layout(&app.layout, s->width, s->height);
    describe();
    static char level_text[32], side_text[32];
    snprintf(level_text, sizeof level_text, "Level: %s", level_names[app.level]);
    snprintf(side_text, sizeof side_text, "Play %s", app.human == WHITE ? "Black" : "White");
    uint64_t targets = 0;
    if (app.promo_from < 0)
        targets = aiming() ? app.card_targets : targets_of(app.selected);
    int hint_from = -1, hint_to = -1;
    if (app.has_hint)
        action_squares(&app.hint, &hint_from, &hint_to);
    struct scene sc = {
        .flipped = app.flipped, .cursor = app.cursor, .targets = targets,
        .selected = app.selected >= 0 ? app.selected
                  : app.pending_target >= 0 ? app.pending_target
                  : app.pick_from >= 0 ? app.pick_from : -1,
        .promo_square = app.promo_to, .promo_colour = kg.now.pos.turn,
        .status = app.status, .detail = app.detail,
        .button_text = { "New game", "Take back", "Hint", "Flip board", level_text, side_text,
                         app.computer ? "Two players" : "Play computer" },
        .hot_button = app.hot, .hint_from = hint_from, .hint_to = hint_to,
        .drag_square = app.dragging ? app.press_square : -1,
        .drag_x = app.drag_x, .drag_y = app.drag_y,
        .slide_from = app.slide_from, .slide_to = app.slide_to,
        .slide_t = app.slide_from >= 0 ? (float)(uptime_ns() - app.slide_start) / (float)SLIDE_NS : 1.0f,
        .card_selected = app.card_slot,
        .playable = person_to_move() ? playable_cards() : 0xFF,
        .hot_card_row = app.hot_row, .hot_card = app.hot_card,
    };
    fill_scene(&sc);
    if (!art_draw(s, &app.layout, &sc) && !app.art_warned) {
        fprintf(stderr, "kovalenchess: not enough memory for the pieces' pictures: letters instead\n");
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

static void test_click_rect(struct gfx_rect r)
{
    test_click(r.x + r.w / 2, r.y + r.h / 2);
}

static void test_click_square(int sq)
{
    test_click_rect(art_square_rect(&app.layout, app.flipped, sq));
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
        printf("kovalenchess --selftest window: drew %s", lines[i]);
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

/* stage 0: full screen; White's Charge card played by clicks: e2-e5;
 * stage 1: the computer answers; then the Hint button;
 * stage 2: the hint is a legal turn; a normal move dragged;
 * stage 3: the computer answers; Take back twice: the very start, hands
 *          and deck included; a card chosen; the picture probed;
 * stage 4: the runner's answer read. */
static bool test_ok_card, test_ok_reply, test_ok_hint, test_ok_drag, test_ok_undo;
static struct bstate test_start;
static struct kgame test_scratch;

static void test_setup(void)
{
    /* White's hand: Charge alone, so the clicks below are known. */
    kg.now.hand[WHITE][0] = CARD_CHARGE;
    kg.now.hand_count[WHITE] = 1;
    test_start = kg.now;
}

static void test_step(void)
{
    if (!app.test)
        return;
    int32_t sw = 0, sh = 0, work = 0;
    wm_screen_size(&sw, &sh, &work);
    struct gfx_surface *s = wm_window_surface(app.window);
    switch (app.test_stage) {
    case 0:
        if (s == NULL || s->width != sw || s->height != sh || app.layout.width != sw)
            return;                         /* not full screen yet */
        test_click_rect(app.layout.card[1][0]);
        test_click_square(SQ(4, 1));
        test_click_square(SQ(4, 4));
        test_ok_card = kg.plies == 1 && kg.played[0].card == CARD_CHARGE &&
                       kg.now.pos.sq[SQ(4, 4)] == PIECE(WHITE, PAWN) && kg.now.pos.sq[SQ(4, 1)] == EMPTY &&
                       kg.now.hand_count[WHITE] == 0;
        printf("kovalenchess --selftest window: White played %s\n", kg.plies > 0 ? names[0] : "NOTHING");
        app.test_stage = 1;
        break;
    case 1:
        if (kg.plies < 2 || app.slide_from >= 0)
            return;                         /* thinking, or still sliding */
        test_ok_reply = kg.plies == 2 && kg.now.pos.turn == WHITE && kg.now.hand_count[WHITE] == 1;
        printf("kovalenchess --selftest window: the computer answered %s; each drew a card\n", names[1]);
        test_click_rect(app.layout.button[BTN_HINT]);
        app.test_stage = 2;
        break;
    case 2: {
        if (think.running || think.done)
            return;                         /* the hint is being worked out */
        test_scratch = kg;
        test_ok_hint = app.has_hint && kgame_play(&test_scratch, &app.hint);
        printf("kovalenchess --selftest window: Hint suggests %s\n", test_ok_hint ? hint_name : "NOTHING");
        move_t m[MAX_MOVES];
        int n = moves_allowed(&kg.now, m), pick = -1;
        for (int i = 0; i < n && pick < 0; i++)
            if (MOVE_PROMO(m[i]) == 0)
                pick = i;
        if (pick >= 0)
            test_drag(MOVE_FROM(m[pick]), MOVE_TO(m[pick]));
        test_ok_drag = pick >= 0 && kg.plies == 3 && app.slide_from < 0;
        app.test_stage = 3;
        break;
    }
    case 3: {
        if (kg.now.result == RESULT_NONE && (kg.plies < 4 || app.slide_from >= 0))
            return;
        test_click_rect(app.layout.button[BTN_UNDO]);
        test_click_rect(app.layout.button[BTN_UNDO]);
        test_ok_undo = kg.plies == 0 && memcmp(&kg.now, &test_start, sizeof test_start) == 0;
        test_click_rect(app.layout.card[1][0]);   /* Charge chosen: its squares marked */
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
                printf("kovalenchess --selftest window: the screen probe says: %s", line);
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
        fprintf(stderr, "kovalenchess: no window (error %d): it runs on the desktop\n", err);
        return app.test ? EXIT_NO_DESKTOP : 1;
    }
    struct sigaction sa = { 0 };
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);
    if (app.test) {
        printf("kovalenchess --selftest window: opened\n");
        app.level = 0;                      /* a quick answer */
        set_fullscreen(true);
    }
    if (!sound_open() && !app.test)
        fprintf(stderr, "kovalenchess: no sound stream: playing silently\n");
    if (app.test)
        sound_set_muted(true);
    new_game();
    if (app.test)
        test_setup();
    present();

    uint64_t deadline = uptime_ns() + 90ull * 1000000000ull;
    while (!app.quit && !terminated) {
        if (app.test && uptime_ns() > deadline)
            break;
        think_start(false);
        struct wm_event ev;
        bool busy = think.running || app.test || app.slide_from >= 0;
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
        if (app.slide_from >= 0) {
            if (uptime_ns() - app.slide_start >= SLIDE_NS)
                app.slide_from = app.slide_to = -1;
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
    bool ok = test_ok_card && test_ok_reply && test_ok_hint && test_ok_drag && test_ok_undo &&
              (app.test_probe == 1 || app.test_probe == 2);
    printf("%s: kovalenchess --selftest window: Charge e2-e5 %s, the computer %s, Hint %s, "
           "a dragged move %s, Take back %s, the picture %s\n", ok ? "ok" : "FAILED",
           test_ok_card ? "played by clicks" : "NOT PLAYED",
           test_ok_reply ? "answered" : "DID NOT ANSWER", test_ok_hint ? "gave a legal turn" : "FAILED",
           test_ok_drag ? "played" : "NOT PLAYED",
           test_ok_undo ? "went back to the very start" : "FAILED", probe);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------ selftest -- */

/* The start drawn off screen: a piece on e1, nothing on e4, the pieces
 * as pictures (not letters), White's card face up below the board and
 * the deck face down. */
static int picture_selftest(void)
{
    struct gfx_surface s;
    if (gfx_surface_alloc(&s, WINDOW_W, WINDOW_H) != 0) {
        printf("FAILED: a %dx%d picture to draw into\n", WINDOW_W, WINDOW_H);
        return 1;
    }
    kgame_new(&kg, 1);
    struct layout l;
    art_layout(&l, s.width, s.height);
    struct scene sc = { .selected = -1, .cursor = -1, .promo_square = -1, .hot_button = -1,
                        .hint_from = -1, .hint_to = -1, .drag_square = -1, .slide_from = -1,
                        .slide_to = -1, .card_selected = -1, .playable = 0xFF,
                        .hot_card_row = -1, .hot_card = -1 };
    fill_scene(&sc);
    bool pictures = art_draw(&s, &l, &sc);
    struct gfx_rect e1 = art_square_rect(&l, false, SQ(4, 0)), e4 = art_square_rect(&l, false, SQ(4, 3));
    struct gfx_rect card = l.card[1][0], deck = l.deck;
    uint32_t piece = gfx_get_pixel(&s, e1.x + e1.w / 2, e1.y + e1.h * 2 / 3) & 0xFFFFFF;
    uint32_t empty = gfx_get_pixel(&s, e4.x + e4.w / 2, e4.y + e4.h / 2) & 0xFFFFFF;
    uint32_t board_e1 = gfx_get_pixel(&s, e1.x + 1, e1.y + e1.h / 2) & 0xFFFFFF;
    uint32_t face = gfx_get_pixel(&s, card.x + card.w / 2, card.y + card.h - 3) & 0xFFFFFF;
    uint32_t back = gfx_get_pixel(&s, deck.x + 3, deck.y + deck.h / 2) & 0xFFFFFF;
    bool ok = pictures && l.square >= 40 && piece != board_e1 && empty == 0xECD9B6 &&
              card.w >= 60 && face == 0xF3EDE0 && !gfx_rect_empty(deck) && back == 0x1F3558;
    printf("%s: the start drawn (squares %d px, cards %dx%d, pieces as pictures: %s, e1 %06x on %06x, "
           "e4 %06x, a card's face %06x, the deck's back %06x)\n", ok ? "ok" : "FAILED", (int)l.square,
           (int)card.w, (int)card.h, pictures ? "yes" : "NO", (unsigned)piece, (unsigned)board_e1,
           (unsigned)empty, (unsigned)face, (unsigned)back);
    gfx_surface_free(&s);
    art_free();
    return ok ? 0 : 1;
}

static int selftest(void)
{
    int failed = chess_selftest();
    failed += kchess_selftest();
    failed += picture_selftest();
    /* Streams open without a sound device, so this holds everywhere. */
    bool heard = sound_open() && sound_check();
    printf("%s: a sound stream opens and takes a move's sound\n", heard ? "ok" : "FAILED");
    failed += !heard;
    sound_close();
    app.test = true;
    int window = run_window();
    if (window == EXIT_NO_DESKTOP)
        printf("kovalenchess selftest: no desktop here: the window part skipped\n");
    else if (window != 0)
        failed++;
    printf("kovalenchess selftest: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}

static void usage(FILE *out)
{
    fprintf(out,
            "KovalenChess - chess with cards, against the computer (five levels) or a friend.\n"
            "  kovalenchess              play, in a window\n"
            "  kovalenchess --selftest   check the game; 0 if all is well\n"
            "Each player draws a card every full turn and may play one a turn: click it\n"
            "(or Tab), then its piece and squares. Mouse: drag a piece, or click it and\n"
            "then where it goes. Keys: arrows and Enter or Space move a frame and pick\n"
            "up/put down; N new game; U, Backspace or Ctrl+Z take back; H hint; F flip\n"
            "the board; L or 1-5 the level; S play the other side; O computer or two\n"
            "players; M sound; F11 full screen; Esc cancel; Ctrl+Q quit.\n");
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
