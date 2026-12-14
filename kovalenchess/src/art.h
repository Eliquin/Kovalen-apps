/*
 * art.h - KovalenChess: drawing the window (art.c).
 *
 * main.c fills a struct scene with what is to be shown; art_layout()
 * places the bars, the two hands of cards, the board, the move list,
 * the last card played and the deck for a window size, and art_draw()
 * paints it all. The hit tests answer "what is under the pointer" from
 * the same layout, so drawing and clicking never disagree.
 *
 * The rows of cards span the board and the panel beside it (the cards'
 * rules need the width); the panel holds the last card played and the
 * deck, side by side, over the move list.
 *
 * The hand of the side at the bottom of the board is the bottom row of
 * cards, the other side's is the top row.
 */
#ifndef KCHESS_ART_H
#define KCHESS_ART_H

#include "cards.h"
#include "gfx/gfx.h"

enum button { BTN_NEW, BTN_UNDO, BTN_HINT, BTN_FLIP, BTN_LEVEL, BTN_SIDE, BTN_OPPONENT, BUTTONS };

struct layout {
    int32_t width, height;
    struct gfx_rect top, bottom, board, panel;  /* panel: empty if no room */
    int32_t square;                             /* one square, in pixels */
    struct gfx_rect card[2][HAND_MAX];          /* [0] the top row, [1] the bottom row */
    struct gfx_rect last, deck;                 /* at the panel's top; empty if no room */
    struct gfx_rect moves;                      /* the move list, under them */
    struct gfx_rect button[BUTTONS];
};

struct scene {
    const struct bstate *state;
    bool flipped;                   /* Black at the bottom */
    int  selected;                  /* a square, or -1 */
    int  cursor;                    /* the keyboard's square, or -1: not shown */
    uint64_t targets;               /* bit per square: where a click can go */
    int  promo_square, promo_colour;/* promo_square >= 0: the promotion choice is open there */
    const char *status, *detail;    /* the top bar */
    const char *button_text[BUTTONS];
    int  hot_button;                /* under the pointer, or -1 */
    const char (*names)[48];        /* the actions played, named; even ones White's */
    int  name_count;
    int  last_from, last_to;        /* the last move's squares, or -1 */
    int  hint_from, hint_to;        /* a suggestion to outline, or -1 */
    int  drag_square;               /* a piece picked up by the mouse, or -1 */
    int32_t drag_x, drag_y;         /* ... drawn centred here */
    int  slide_from, slide_to;      /* a piece being shown sliding, or -1 */
    float slide_t;                  /* ... how far: 0 at its start, 1 there */
    int  card_selected;             /* the side to move's chosen card (hand index), or -1 */
    uint8_t playable;               /* bit per hand index of the side to move: it can be played */
    int  hot_card_row, hot_card;    /* under the pointer, or -1 */
    int  last_card, last_card_side; /* the last card played (CARD_NONE: none yet) */
};

void art_layout(struct layout *l, int32_t width, int32_t height);
/* False if the pieces' pictures couldn't be made (no memory): the
 * board is drawn with letters instead, and the caller says so once. */
bool art_draw(struct gfx_surface *s, const struct layout *l, const struct scene *sc);
/* The square under (x, y), or -1. */
int  art_square_at(const struct layout *l, bool flipped, int32_t x, int32_t y);
/* Where a square is drawn. */
struct gfx_rect art_square_rect(const struct layout *l, bool flipped, int sq);
/* A button under (x, y), or -1. */
int  art_button_at(const struct layout *l, int32_t x, int32_t y);
/* A card under (x, y): its hand index, the row (0 top, 1 bottom) in
 * *row; or -1. Only cards that are there (count per row) count. */
int  art_card_at(const struct layout *l, const int count[2], int32_t x, int32_t y, int *row);
/* In the open promotion choice: the kind under (x, y) (QUEEN, ROOK,
 * BISHOP, KNIGHT), or EMPTY. */
int  art_promo_at(const struct layout *l, const struct scene *sc, int32_t x, int32_t y);
/* The kinds the promotion choice shows, from the promotion square in. */
extern const int art_promo_kinds[4];
void art_free(void);

#endif
