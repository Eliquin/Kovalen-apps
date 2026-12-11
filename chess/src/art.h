/*
 * art.h - Chess for Kovalen: drawing the window (art.c).
 *
 * main.c fills a struct scene with what is to be shown; art_layout()
 * places the bars, the board and the move list for a window size, and
 * art_draw() paints it all. The hit tests answer "what is under the
 * pointer" from the same layout, so drawing and clicking never disagree.
 */
#ifndef CHESS_ART_H
#define CHESS_ART_H

#include "chess.h"
#include "gfx/gfx.h"

enum button { BTN_NEW, BTN_UNDO, BTN_HINT, BTN_FLIP, BTN_LEVEL, BTN_SIDE, BTN_OPPONENT, BUTTONS };

struct layout {
    int32_t width, height;
    struct gfx_rect top, bottom, board, panel;  /* panel: empty if no room */
    int32_t square;                             /* one square, in pixels */
    struct gfx_rect button[BUTTONS];
};

struct scene {
    const struct game *game;
    bool flipped;                   /* Black at the bottom */
    int  selected;                  /* a square, or -1 */
    int  cursor;                    /* the keyboard's square, or -1: not shown */
    uint64_t targets;               /* bit per square: where `selected` can go */
    int  promo_square;              /* >= 0: the promotion choice is open there */
    const char *status, *detail;    /* the top bar */
    const char *button_text[BUTTONS];
    int  hot_button;                /* under the pointer, or -1 */
    const char (*san)[12];          /* the moves played, named */
    int  san_count;
    move_t hint;                    /* a suggested move to outline, or MOVE_NONE */
    int  drag_square;               /* a piece picked up by the mouse, or -1 */
    int32_t drag_x, drag_y;         /* ... drawn centred here */
    move_t slide;                   /* a move being shown sliding, or MOVE_NONE */
    float  slide_t;                 /* ... how far: 0 at its start, 1 there */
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
/* In the open promotion choice: the kind under (x, y) (QUEEN, ROOK,
 * BISHOP, KNIGHT), or EMPTY. */
int  art_promo_at(const struct layout *l, const struct scene *sc, int32_t x, int32_t y);
/* The kinds the promotion choice shows, from the promotion square in. */
extern const int art_promo_kinds[4];
void art_free(void);

#endif
