/*
 * art.c - Chess for Kovalen: the board, the pieces, the bars.
 *
 * The pieces are our own drawing: each is a few polygons and ellipses in
 * a 100x100 box (piece_shapes below), turned into anti-aliased coverage
 * masks at the size of a square (4x4 samples a pixel, scanline spans, so
 * it is quick even for big squares) and kept until the size changes.
 * A piece is painted as its mask in the outline colour shifted a little
 * in eight directions, then the mask in the fill colour on top, then its
 * detail lines. There are no image files and nothing to decode.
 *
 * Colours: the bars and buttons use Kovalen's look tokens
 * (user/look/look.h, repeated here as the bridge doesn't carry look.c);
 * the board is a warm wood pair chosen for this app.
 */
#include "art.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx/font.h"

/* Kovalen's look (user/look/look.h). */
#define C_WINDOW    gfx_rgb(0x2C, 0x2C, 0x2C)
#define C_TOOLBAR   gfx_rgb(0x26, 0x26, 0x26)
#define C_SIDEBAR   gfx_rgb(0x24, 0x24, 0x24)
#define C_SEPARATOR gfx_rgba(0x80, 0x80, 0x80, 0x50)
#define C_TEXT      gfx_rgb(0xFF, 0xFF, 0xFF)
#define C_TEXT_2    gfx_rgb(0xC5, 0xC5, 0xC5)
#define C_TEXT_3    gfx_rgb(0x9A, 0x9A, 0x9A)
#define C_HOVER     gfx_rgba(0xFF, 0xFF, 0xFF, 0x18)
#define C_BUTTON    gfx_rgba(0xFF, 0xFF, 0xFF, 0x0E)
#define C_ACCENT    gfx_rgb(0x2D, 0x7D, 0xD2)
#define C_DANGER    gfx_rgb(0xE5, 0x4B, 0x4B)
#define C_DIALOG    gfx_rgb(0x30, 0x30, 0x30)

/* The board. */
#define C_LIGHT     gfx_rgb(0xEC, 0xD9, 0xB6)
#define C_DARK      gfx_rgb(0xAE, 0x82, 0x5E)
#define C_LAST      gfx_rgba(0xF5, 0xD0, 0x2A, 0x70)
#define C_SELECTED  gfx_rgba(0x2D, 0x7D, 0xD2, 0x90)
#define C_TARGET    gfx_rgba(0x10, 0x10, 0x10, 0x48)
#define C_CHECK     gfx_rgba(0xE5, 0x4B, 0x4B, 0xB0)
#define C_HINT      gfx_rgb(0x4C, 0xC3, 0x6E)          /* the look's "good" */

/* The pieces. */
#define C_WHITE_FILL gfx_rgb(0xF6, 0xF3, 0xEA)
#define C_WHITE_LINE gfx_rgb(0x1E, 0x1E, 0x1E)
#define C_BLACK_FILL gfx_rgb(0x2F, 0x2F, 0x33)
#define C_BLACK_LINE gfx_rgb(0x08, 0x08, 0x08)
#define C_BLACK_MARK gfx_rgb(0xB8, 0xB8, 0xB8)

#define TOP_H     40
#define BOTTOM_H  52
#define MARGIN    16
#define PANEL_W   210

const int art_promo_kinds[4] = { QUEEN, ROOK, BISHOP, KNIGHT };

/* ------------------------------------------------------- the shapes -- */

enum { POLY, ELLIPSE };
struct shape {
    int type;
    int count;              /* POLY: points */
    float v[40];            /* POLY: x0 y0 x1 y1 ... (20 points at most); ELLIPSE: cx cy rx ry */
};

#define P(n, ...)    { POLY, n, { __VA_ARGS__ } }
#define E(x, y, w, h) { ELLIPSE, 0, { x, y, w, h } }
#define R(x0, y0, x1, y1) P(4, x0, y0, x1, y0, x1, y1, x0, y1)
#define BASE P(6, 18, 94, 82, 94, 82, 86, 76, 80, 24, 80, 18, 86)

struct piece_art {
    int fills, marks;
    struct shape fill[8], mark[4];
};

static const struct piece_art piece_shapes[7] = {
    [PAWN] = { 4, 0, {
        P(6, 24, 94, 76, 94, 76, 87, 70, 82, 30, 82, 24, 87),
        P(4, 34, 83, 66, 83, 58, 60, 42, 60),
        E(50, 60, 16, 5),
        E(50, 42, 13, 13) }, { { 0 } } },
    [ROOK] = { 3, 2, {
        BASE,
        P(4, 30, 81, 70, 81, 66, 44, 34, 44),
        P(12, 26, 46, 74, 46, 74, 18, 64, 18, 64, 27, 56, 27, 56, 18, 44, 18, 44, 27, 36, 27, 36, 18, 26, 18) },
        { R(31, 45, 69, 48), R(30, 75, 70, 78) } },
    [BISHOP] = { 5, 2, {
        BASE,
        P(4, 34, 81, 66, 81, 58, 62, 42, 62),
        E(50, 62, 15, 4),
        E(50, 42, 15, 20),
        E(50, 17, 6, 6) },
        { P(4, 52, 29, 58, 33, 50, 46, 46, 43), R(30, 75, 70, 78) } },
    [KNIGHT] = { 2, 2, {
        BASE,
        P(18, 26, 81, 74, 81, 72, 62, 70, 44, 64, 30, 56, 22, 50, 10, 46, 21, 38, 25, 28, 35,
              18, 50, 18, 58, 24, 63, 32, 58, 40, 54, 46, 52, 36, 66, 28, 73) },
        { E(45, 35, 3.5f, 3.5f), E(23, 55, 2, 2) } },
    [QUEEN] = { 7, 1, {
        BASE,
        P(11, 28, 81, 72, 81, 82, 30, 66, 54, 65, 24, 56, 52, 50, 20, 44, 52, 35, 24, 34, 54, 18, 30),
        E(18, 28, 6, 6), E(35, 22, 6, 6), E(50, 17, 6, 6), E(65, 22, 6, 6), E(82, 28, 6, 6) },
        { R(30, 74, 70, 77) } },
    [KING] = { 5, 2, {
        BASE,
        P(4, 30, 81, 70, 81, 65, 50, 35, 50),
        E(50, 50, 21, 13),
        R(46, 8, 54, 38),
        R(38, 16, 62, 24) },
        { R(31, 74, 69, 77), R(32, 55, 68, 58) } },
};

/* ------------------------------------------------- rasterizing -- */

#define SS 4                        /* samples a pixel, each way */

/* Add the spans of `shape` on the sub-row at height y (box units) to
 * `row` (one byte per sample, size w*SS). */
static void shape_spans(const struct shape *sh, float y, float scale, uint8_t *row, int samples)
{
    float xs[20];               /* crossings: one per edge at most */
    int n = 0;
    if (sh->type == ELLIPSE) {
        float dy = (y - sh->v[1]) / sh->v[3];
        if (dy <= -1 || dy >= 1)
            return;
        float half = sh->v[2] * sqrtf(1 - dy * dy);
        xs[n++] = sh->v[0] - half;
        xs[n++] = sh->v[0] + half;
    } else {
        for (int i = 0; i < sh->count; i++) {
            int j = (i + 1) % sh->count;
            float x0 = sh->v[2 * i], y0 = sh->v[2 * i + 1];
            float x1 = sh->v[2 * j], y1 = sh->v[2 * j + 1];
            if ((y0 <= y && y < y1) || (y1 <= y && y < y0))
                xs[n++] = x0 + (y - y0) * (x1 - x0) / (y1 - y0);
        }
        /* Sort the crossings (insertion: there are few). */
        for (int i = 1; i < n; i++)
            for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                float t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t;
            }
    }
    for (int i = 0; i + 1 < n; i += 2) {
        /* Samples whose centres lie inside [a, b). */
        int a = (int)ceilf(xs[i] * scale - 0.5f), b = (int)ceilf(xs[i + 1] * scale - 0.5f);
        if (a < 0) a = 0;
        if (b > samples) b = samples;
        for (int x = a; x < b; x++)
            row[x] = 1;
    }
}

static void rasterize(const struct shape *shapes, int count, int size, uint8_t *mask)
{
    int samples = size * SS;
    float scale = (float)samples / 100.0f;
    uint8_t row[2048];
    uint16_t sum[512];
    for (int py = 0; py < size; py++) {
        memset(sum, 0, sizeof sum[0] * (size_t)size);
        for (int sy = 0; sy < SS; sy++) {
            float y = ((float)(py * SS + sy) + 0.5f) / scale;
            memset(row, 0, (size_t)samples);
            for (int i = 0; i < count; i++)
                shape_spans(&shapes[i], y, scale, row, samples);
            for (int x = 0; x < samples; x++)
                sum[x / SS] = (uint16_t)(sum[x / SS] + row[x]);
        }
        for (int px = 0; px < size; px++)
            mask[(size_t)py * (size_t)size + (size_t)px] = (uint8_t)(sum[px] * 255 / (SS * SS));
    }
}

/* The masks for one size: [kind][0 fill, 1 marks]. */
static struct {
    int size;
    uint8_t *mask[7][2];
} cache;

void art_free(void)
{
    for (int k = 0; k < 7; k++)
        for (int i = 0; i < 2; i++) {
            free(cache.mask[k][i]);
            cache.mask[k][i] = NULL;
        }
    cache.size = 0;
}

static bool masks_for(int size)
{
    if (size == cache.size)
        return true;
    art_free();
    if (size < 4 || size > 500)
        return false;
    for (int k = PAWN; k <= KING; k++) {
        const struct piece_art *a = &piece_shapes[k];
        for (int i = 0; i < 2; i++) {
            uint8_t *m = malloc((size_t)size * (size_t)size);
            if (m == NULL) {
                art_free();
                return false;
            }
            rasterize(i == 0 ? a->fill : a->mark, i == 0 ? a->fills : a->marks, size, m);
            cache.mask[k][i] = m;
        }
    }
    cache.size = size;
    return true;
}

static void draw_piece(struct gfx_surface *s, uint8_t pc, struct gfx_rect sq, bool have_masks)
{
    int k = KIND_OF(pc), white = COLOUR_OF(pc) == WHITE;
    if (!have_masks) {
        static const char letters[] = " PNBRQK";
        char t[2] = { white ? letters[k] : (char)(letters[k] + 32), 0 };
        const struct gfx_font *f = gfx_font_get(GFX_FONT_SANS_BOLD, sq.h / 2);
        gfx_draw_text_in(s, f, sq, t, GFX_ALIGN_CENTER, white ? C_WHITE_FILL : C_BLACK_FILL);
        return;
    }
    int size = cache.size;
    int x = sq.x + (sq.w - size) / 2, y = sq.y + (sq.h - size) / 2;
    int t = size / 34 > 0 ? size / 34 : 1;      /* the outline's width */
    uint32_t line = white ? C_WHITE_LINE : C_BLACK_LINE;
    static const int dir[8][2] = { {1,0},{-1,0},{0,1},{0,-1},{1,1},{-1,1},{1,-1},{-1,-1} };
    for (int i = 0; i < 8; i++)
        gfx_fill_mask(s, x + dir[i][0] * t, y + dir[i][1] * t, cache.mask[k][0], size, size, size, line);
    gfx_fill_mask(s, x, y, cache.mask[k][0], size, size, size, white ? C_WHITE_FILL : C_BLACK_FILL);
    gfx_fill_mask(s, x, y, cache.mask[k][1], size, size, size, white ? C_WHITE_LINE : C_BLACK_MARK);
}

/* --------------------------------------------------------- layout -- */

void art_layout(struct layout *l, int32_t width, int32_t height)
{
    memset(l, 0, sizeof *l);
    l->width = width;
    l->height = height;
    l->top = gfx_rect_make(0, 0, width, TOP_H);
    l->bottom = gfx_rect_make(0, height - BOTTOM_H, width, BOTTOM_H);
    int32_t avail_h = height - TOP_H - BOTTOM_H - 2 * MARGIN;
    int32_t avail_w = width - 2 * MARGIN;
    bool panel = width >= 2 * MARGIN + 8 * 40 + MARGIN + PANEL_W;
    if (panel)
        avail_w -= PANEL_W + MARGIN;
    int32_t side = avail_w < avail_h ? avail_w : avail_h;
    l->square = side > 0 ? side / 8 : 0;
    side = l->square * 8;
    int32_t used_w = side + (panel ? MARGIN + PANEL_W : 0);
    int32_t x0 = (width - used_w) / 2;
    l->board = gfx_rect_make(x0, TOP_H + MARGIN + (avail_h - side) / 2, side, side);
    if (panel)
        l->panel = gfx_rect_make(x0 + side + MARGIN, l->board.y, PANEL_W, side);

    /* Buttons: equal room each, centred in the bottom bar. */
    int32_t bw = (width - 2 * MARGIN - (BUTTONS - 1) * 8) / BUTTONS;
    if (bw > 150)
        bw = 150;
    int32_t total = bw * BUTTONS + (BUTTONS - 1) * 8;
    int32_t bx = (width - total) / 2;
    for (int i = 0; i < BUTTONS; i++)
        l->button[i] = gfx_rect_make(bx + i * (bw + 8), l->bottom.y + 10, bw, BOTTOM_H - 20);
}

struct gfx_rect art_square_rect(const struct layout *l, bool flipped, int sq)
{
    int f = FILE_OF(sq), r = RANK_OF(sq);
    int col = flipped ? 7 - f : f, row = flipped ? r : 7 - r;
    return gfx_rect_make(l->board.x + col * l->square, l->board.y + row * l->square, l->square,
                         l->square);
}

int art_square_at(const struct layout *l, bool flipped, int32_t x, int32_t y)
{
    if (l->square <= 0 || !gfx_rect_contains(l->board, x, y))
        return -1;
    int col = (x - l->board.x) / l->square, row = (y - l->board.y) / l->square;
    if (col > 7 || row > 7)
        return -1;
    int f = flipped ? 7 - col : col, r = flipped ? row : 7 - row;
    return SQ(f, r);
}

int art_button_at(const struct layout *l, int32_t x, int32_t y)
{
    for (int i = 0; i < BUTTONS; i++)
        if (gfx_rect_contains(l->button[i], x, y))
            return i;
    return -1;
}

/* The promotion choice: four squares from the promotion square toward
 * the middle of the board. */
static struct gfx_rect promo_rect(const struct layout *l, const struct scene *sc, int i)
{
    struct gfx_rect r = art_square_rect(l, sc->flipped, sc->promo_square);
    bool down = r.y < l->board.y + 4 * l->square;
    r.y += (down ? i : -i) * l->square;
    return r;
}

int art_promo_at(const struct layout *l, const struct scene *sc, int32_t x, int32_t y)
{
    if (sc->promo_square < 0)
        return EMPTY;
    for (int i = 0; i < 4; i++)
        if (gfx_rect_contains(promo_rect(l, sc, i), x, y))
            return art_promo_kinds[i];
    return EMPTY;
}

/* ---------------------------------------------------------- drawing -- */

static void draw_board(struct gfx_surface *s, const struct layout *l, const struct scene *sc,
                       bool have_masks)
{
    const struct game *g = sc->game;
    const struct position *p = &g->pos;
    const struct gfx_font *coord = gfx_font_get(GFX_FONT_SANS_BOLD, l->square >= 64 ? 13 : 11);
    move_t last = g->plies > 0 ? g->move[g->plies - 1] : MOVE_NONE;
    int checked = in_check(p) ? p->king[p->turn] : -1;

    gfx_draw_shadow(s, l->board, 2, 12, gfx_rgba(0, 0, 0, 0x90));
    for (int sq = 0; sq < 64; sq++) {
        struct gfx_rect r = art_square_rect(l, sc->flipped, sq);
        bool light = (FILE_OF(sq) + RANK_OF(sq)) & 1;
        gfx_fill_rect(s, r, light ? C_LIGHT : C_DARK);
        if (last != MOVE_NONE && (sq == MOVE_FROM(last) || sq == MOVE_TO(last)))
            gfx_fill_rect(s, r, C_LAST);
        if (sq == sc->selected)
            gfx_fill_rect(s, r, C_SELECTED);
        if (sq == checked)
            gfx_fill_circle(s, (float)r.x + r.w / 2.0f, (float)r.y + r.h / 2.0f, r.w * 0.48f, C_CHECK);
        /* The coordinates, in the corners of the edge squares. */
        int col = (r.x - l->board.x) / l->square, row = (r.y - l->board.y) / l->square;
        uint32_t ink = light ? C_DARK : C_LIGHT;
        if (col == 0) {
            char t[2] = { (char)('1' + RANK_OF(sq)), 0 };
            gfx_draw_text(s, coord, r.x + 3, r.y + 2, t, ink);
        }
        if (row == 7) {
            char t[2] = { (char)('a' + FILE_OF(sq)), 0 };
            gfx_draw_text(s, coord, r.x + r.w - gfx_text_width(coord, t) - 3,
                          r.y + r.h - coord->line_height - 1, t, ink);
        }
        /* A piece in the mouse's hand, or sliding in, is drawn last. */
        bool moving = sq == sc->drag_square || (sc->slide != MOVE_NONE && sq == MOVE_TO(sc->slide));
        if (p->sq[sq] != EMPTY && !moving)
            draw_piece(s, p->sq[sq], r, have_masks);
        if (sc->hint != MOVE_NONE && (sq == MOVE_FROM(sc->hint) || sq == MOVE_TO(sc->hint)))
            gfx_draw_rect(s, gfx_rect_inset(r, 2), l->square >= 48 ? 4 : 2, C_HINT);
        if (sc->targets & (1ull << sq)) {
            float cx = (float)r.x + r.w / 2.0f, cy = (float)r.y + r.h / 2.0f;
            if (p->sq[sq] != EMPTY)
                gfx_draw_circle(s, cx, cy, r.w * 0.46f, r.w * 0.07f, C_TARGET);
            else
                gfx_fill_circle(s, cx, cy, r.w * 0.15f, C_TARGET);
        }
        if (sq == sc->cursor)
            gfx_draw_rect(s, gfx_rect_inset(r, 1), l->square >= 48 ? 3 : 2, C_ACCENT);
    }
    if (sc->slide != MOVE_NONE && p->sq[MOVE_TO(sc->slide)] != EMPTY) {
        struct gfx_rect a = art_square_rect(l, sc->flipped, MOVE_FROM(sc->slide));
        struct gfx_rect b = art_square_rect(l, sc->flipped, MOVE_TO(sc->slide));
        float t = sc->slide_t < 0 ? 0 : sc->slide_t > 1 ? 1 : sc->slide_t;
        t = t * t * (3 - 2 * t);                /* ease in and out */
        struct gfx_rect m = a;
        m.x = a.x + (int32_t)((float)(b.x - a.x) * t);
        m.y = a.y + (int32_t)((float)(b.y - a.y) * t);
        draw_piece(s, p->sq[MOVE_TO(sc->slide)], m, have_masks);
    }
    if (sc->drag_square >= 0 && p->sq[sc->drag_square] != EMPTY) {
        struct gfx_rect m = gfx_rect_make(sc->drag_x - l->square / 2, sc->drag_y - l->square / 2,
                                          l->square, l->square);
        draw_piece(s, p->sq[sc->drag_square], m, have_masks);
    }
    if (sc->promo_square >= 0) {
        int colour = RANK_OF(sc->promo_square) == 7 ? WHITE : BLACK;
        for (int i = 0; i < 4; i++) {
            struct gfx_rect r = promo_rect(l, sc, i);
            gfx_fill_rect(s, r, C_DIALOG);
            gfx_draw_rect(s, r, 1, C_SEPARATOR);
            draw_piece(s, PIECE(colour, art_promo_kinds[i]), r, have_masks);
        }
        gfx_draw_rect(s, gfx_rect_make(promo_rect(l, sc, 0).x, promo_rect(l, sc, 0).y < promo_rect(l, sc, 3).y
                                           ? promo_rect(l, sc, 0).y : promo_rect(l, sc, 3).y,
                                       l->square, 4 * l->square), 2, C_ACCENT);
    }
}

static void draw_panel(struct gfx_surface *s, const struct layout *l, const struct scene *sc)
{
    if (gfx_rect_empty(l->panel))
        return;
    gfx_fill_round_rect(s, l->panel, 6, C_SIDEBAR);
    const struct gfx_font *title = gfx_font_get(GFX_FONT_SANS_BOLD, 15);
    const struct gfx_font *mono = gfx_font_get(GFX_FONT_MONO, 14);
    int32_t x = l->panel.x + 12, y = l->panel.y + 10;
    gfx_draw_text(s, title, x, y, "Moves", C_TEXT);
    y += title->line_height + 8;
    int32_t line = mono->line_height + 3;
    int rows = (l->panel.y + l->panel.h - 10 - y) / line;
    int pairs = (sc->san_count + 1) / 2;
    int first = pairs > rows ? pairs - rows : 0;   /* the latest moves stay in view */
    /* Who moved first: a game set up with Black to move starts "1... e5". */
    for (int i = first; i < pairs && rows > 0; i++) {
        char text[40];
        snprintf(text, sizeof text, "%3d.", i + 1);
        gfx_draw_text(s, mono, x, y, text, C_TEXT_3);
        if (2 * i < sc->san_count)
            gfx_draw_text(s, mono, x + 44, y, sc->san[2 * i], C_TEXT);
        if (2 * i + 1 < sc->san_count)
            gfx_draw_text(s, mono, x + 118, y, sc->san[2 * i + 1], C_TEXT);
        y += line;
    }
    if (sc->san_count == 0)
        gfx_draw_text(s, gfx_font_get(GFX_FONT_SANS, 14), x, y, "None yet", C_TEXT_3);
}

static void draw_bars(struct gfx_surface *s, const struct layout *l, const struct scene *sc)
{
    gfx_fill_rect(s, l->top, C_TOOLBAR);
    gfx_draw_hline(s, 0, l->top.h - 1, l->width, C_SEPARATOR);
    const struct gfx_font *bold = gfx_font_get(GFX_FONT_SANS_BOLD, 16);
    const struct gfx_font *small = gfx_font_get(GFX_FONT_SANS, 14);
    int32_t ty = (l->top.h - bold->line_height) / 2;
    int32_t detail_w = sc->detail ? gfx_text_width(small, sc->detail) : 0;
    gfx_draw_text_fit(s, bold, MARGIN, ty, sc->status ? sc->status : "",
                      l->width - 3 * MARGIN - detail_w, C_TEXT);
    if (sc->detail)
        gfx_draw_text(s, small, l->width - MARGIN - detail_w, (l->top.h - small->line_height) / 2,
                      sc->detail, C_TEXT_2);

    gfx_fill_rect(s, l->bottom, C_TOOLBAR);
    gfx_draw_hline(s, 0, l->bottom.y, l->width, C_SEPARATOR);
    const struct gfx_font *bf = gfx_font_get(GFX_FONT_SANS, 14);
    for (int i = 0; i < BUTTONS; i++) {
        struct gfx_rect r = l->button[i];
        gfx_fill_round_rect(s, r, 4, i == sc->hot_button ? C_HOVER : C_BUTTON);
        gfx_draw_text_in(s, bf, r, sc->button_text[i] ? sc->button_text[i] : "",
                         GFX_ALIGN_CENTER, C_TEXT);
    }
}

bool art_draw(struct gfx_surface *s, const struct layout *l, const struct scene *sc)
{
    gfx_reset_clip(s);
    gfx_clear(s, C_WINDOW);
    bool have = l->square > 0 && masks_for(l->square * 86 / 100);
    if (l->square > 0)
        draw_board(s, l, sc, have);
    draw_panel(s, l, sc);
    draw_bars(s, l, sc);
    return have || l->square <= 0;
}
