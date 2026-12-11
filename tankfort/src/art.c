/*
 * art.c - Tank Fort: drawing a frame.
 *
 * The game is drawn into a 256x224 picture, then scaled up by whole
 * multiples so every pixel stays sharp. Tanks are 16x16 rows of
 * characters drawn facing up and turned as they drive. Walls, water,
 * ice and forest are drawn per 8-pixel cell; the forest is drawn last, so
 * tanks hide under it. Two pixel fonts: 5x7 for text, 3x5 for the small
 * cheat note in the bottom right corner.
 */
#include "tankfort.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PICKUP_BLINK_S 16.0f

static uint32_t *fb;

static uint32_t rgb(int r, int g, int b)
{
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

static void pset(int x, int y, uint32_t c)
{
    if ((unsigned)x < VIEW_W && (unsigned)y < VIEW_H)
        fb[y * VIEW_W + x] = c;
}

/* Mix `c` over the pixel: alpha 0..255. */
static void blend(int x, int y, uint32_t c, int alpha)
{
    if ((unsigned)x >= VIEW_W || (unsigned)y >= VIEW_H)
        return;
    uint32_t d = fb[y * VIEW_W + x];
    int r = (int)((c >> 16 & 255) * alpha + (d >> 16 & 255) * (255 - alpha)) / 255;
    int g = (int)((c >> 8 & 255) * alpha + (d >> 8 & 255) * (255 - alpha)) / 255;
    int b = (int)((c & 255) * alpha + (d & 255) * (255 - alpha)) / 255;
    fb[y * VIEW_W + x] = rgb(r, g, b);
}

static void fill(int x, int y, int w, int h, uint32_t c)
{
    for (int j = y < 0 ? 0 : y; j < y + h && j < VIEW_H; j++)
        for (int i = x < 0 ? 0 : x; i < x + w && i < VIEW_W; i++)
            fb[j * VIEW_W + i] = c;
}

static void shade(int x, int y, int w, int h, uint32_t c, int alpha)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            blend(i, j, c, alpha);
}

static void disc(int cx, int cy, int r, uint32_t c)
{
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r + r / 2)
                pset(cx + i, cy + j, c);
}

/* -------------------------------------------------------------- sprites -- */

struct palette {
    uint32_t c[128];
};

static void pal_set(struct palette *p, char ch, uint32_t c)
{
    p->c[(unsigned char)ch & 127] = c;
}

/* ----------------------------------------------------------------- fonts -- */

struct glyph5 {
    char ch;
    const char *rows[7];
};

static const struct glyph5 font5[] = {
    { '0', { ".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###." } },
    { '1', { "..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###." } },
    { '2', { ".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####" } },
    { '3', { "####.", "....#", "....#", ".###.", "....#", "....#", "####." } },
    { '4', { "...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#." } },
    { '5', { "#####", "#....", "####.", "....#", "....#", "#...#", ".###." } },
    { '6', { "..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###." } },
    { '7', { "#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..." } },
    { '8', { ".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###." } },
    { '9', { ".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.." } },
    { 'A', { ".###.", "#...#", "#...#", "#####", "#...#", "#...#", "#...#" } },
    { 'B', { "####.", "#...#", "#...#", "####.", "#...#", "#...#", "####." } },
    { 'C', { ".###.", "#...#", "#....", "#....", "#....", "#...#", ".###." } },
    { 'D', { "###..", "#..#.", "#...#", "#...#", "#...#", "#..#.", "###.." } },
    { 'E', { "#####", "#....", "#....", "####.", "#....", "#....", "#####" } },
    { 'F', { "#####", "#....", "#....", "####.", "#....", "#....", "#...." } },
    { 'G', { ".###.", "#...#", "#....", "#.###", "#...#", "#...#", ".####" } },
    { 'H', { "#...#", "#...#", "#...#", "#####", "#...#", "#...#", "#...#" } },
    { 'I', { ".###.", "..#..", "..#..", "..#..", "..#..", "..#..", ".###." } },
    { 'J', { "..###", "...#.", "...#.", "...#.", "...#.", "#..#.", ".##.." } },
    { 'K', { "#...#", "#..#.", "#.#..", "##...", "#.#..", "#..#.", "#...#" } },
    { 'L', { "#....", "#....", "#....", "#....", "#....", "#....", "#####" } },
    { 'M', { "#...#", "##.##", "#.#.#", "#.#.#", "#...#", "#...#", "#...#" } },
    { 'N', { "#...#", "#...#", "##..#", "#.#.#", "#..##", "#...#", "#...#" } },
    { 'O', { ".###.", "#...#", "#...#", "#...#", "#...#", "#...#", ".###." } },
    { 'P', { "####.", "#...#", "#...#", "####.", "#....", "#....", "#...." } },
    { 'Q', { ".###.", "#...#", "#...#", "#...#", "#.#.#", "#..#.", ".##.#" } },
    { 'R', { "####.", "#...#", "#...#", "####.", "#.#..", "#..#.", "#...#" } },
    { 'S', { ".####", "#....", "#....", ".###.", "....#", "....#", "####." } },
    { 'T', { "#####", "..#..", "..#..", "..#..", "..#..", "..#..", "..#.." } },
    { 'U', { "#...#", "#...#", "#...#", "#...#", "#...#", "#...#", ".###." } },
    { 'V', { "#...#", "#...#", "#...#", "#...#", "#...#", ".#.#.", "..#.." } },
    { 'W', { "#...#", "#...#", "#...#", "#.#.#", "#.#.#", "#.#.#", ".#.#." } },
    { 'X', { "#...#", "#...#", ".#.#.", "..#..", ".#.#.", "#...#", "#...#" } },
    { 'Y', { "#...#", "#...#", ".#.#.", "..#..", "..#..", "..#..", "..#.." } },
    { 'Z', { "#####", "....#", "...#.", "..#..", ".#...", "#....", "#####" } },
    { '-', { ".....", ".....", ".....", ".###.", ".....", ".....", "....." } },
    { ':', { ".....", ".##..", ".##..", ".....", ".##..", ".##..", "....." } },
    { '!', { "..#..", "..#..", "..#..", "..#..", "..#..", ".....", "..#.." } },
    { '.', { ".....", ".....", ".....", ".....", ".....", ".##..", ".##.." } },
    { ',', { ".....", ".....", ".....", ".....", ".##..", "..#..", ".#..." } },
    { '\'', { "..#..", "..#..", ".#...", ".....", ".....", ".....", "....." } },
    { '+', { ".....", "..#..", "..#..", "#####", "..#..", "..#..", "....." } },
    { '/', { "....#", "....#", "...#.", "..#..", ".#...", "#....", "#...." } },
    { 'x', { ".....", ".....", "#...#", ".#.#.", "..#..", ".#.#.", "#...#" } },
    { '(', { "...#.", "..#..", ".#...", ".#...", ".#...", "..#..", "...#." } },
    { ')', { ".#...", "..#..", "...#.", "...#.", "...#.", "..#..", ".#..." } },
};

struct glyph3 {
    char ch;
    const char *rows[5];
};

static const struct glyph3 font3[] = {
    { 'A', { ".#.", "#.#", "###", "#.#", "#.#" } }, { 'B', { "##.", "#.#", "##.", "#.#", "##." } },
    { 'C', { ".##", "#..", "#..", "#..", ".##" } }, { 'D', { "##.", "#.#", "#.#", "#.#", "##." } },
    { 'E', { "###", "#..", "##.", "#..", "###" } }, { 'F', { "###", "#..", "##.", "#..", "#.." } },
    { 'G', { ".##", "#..", "#.#", "#.#", ".##" } }, { 'H', { "#.#", "#.#", "###", "#.#", "#.#" } },
    { 'I', { "###", ".#.", ".#.", ".#.", "###" } }, { 'J', { "..#", "..#", "..#", "#.#", ".#." } },
    { 'K', { "#.#", "#.#", "##.", "#.#", "#.#" } }, { 'L', { "#..", "#..", "#..", "#..", "###" } },
    { 'M', { "#.#", "###", "###", "#.#", "#.#" } }, { 'N', { "##.", "#.#", "#.#", "#.#", "#.#" } },
    { 'O', { ".#.", "#.#", "#.#", "#.#", ".#." } }, { 'P', { "##.", "#.#", "##.", "#..", "#.." } },
    { 'Q', { ".#.", "#.#", "#.#", "##.", ".##" } }, { 'R', { "##.", "#.#", "##.", "#.#", "#.#" } },
    { 'S', { ".##", "#..", ".#.", "..#", "##." } }, { 'T', { "###", ".#.", ".#.", ".#.", ".#." } },
    { 'U', { "#.#", "#.#", "#.#", "#.#", "###" } }, { 'V', { "#.#", "#.#", "#.#", "#.#", ".#." } },
    { 'W', { "#.#", "#.#", "###", "###", "#.#" } }, { 'X', { "#.#", "#.#", ".#.", "#.#", "#.#" } },
    { 'Y', { "#.#", "#.#", ".#.", ".#.", ".#." } }, { 'Z', { "###", "..#", ".#.", "#..", "###" } },
    { '0', { "###", "#.#", "#.#", "#.#", "###" } }, { '1', { ".#.", "##.", ".#.", ".#.", "###" } },
    { '2', { "##.", "..#", ".#.", "#..", "###" } }, { '3', { "##.", "..#", ".#.", "..#", "##." } },
    { '4', { "#.#", "#.#", "###", "..#", "..#" } }, { '5', { "###", "#..", "##.", "..#", "##." } },
    { '6', { ".##", "#..", "###", "#.#", "###" } }, { '7', { "###", "..#", ".#.", ".#.", ".#." } },
    { '8', { "###", "#.#", "###", "#.#", "###" } }, { '9', { "###", "#.#", "###", "..#", "##." } },
    { '+', { "...", ".#.", "###", ".#.", "..." } }, { '-', { "...", "...", "###", "...", "..." } },
};

/* Text in the 5x7 font, `scale` pixels a dot; returns the width. */
static int text5(const char *s, int x, int y, uint32_t c, int scale)
{
    int x0 = x;
    for (; *s; s++, x += 6 * scale) {
        for (size_t i = 0; i < sizeof font5 / sizeof font5[0]; i++) {
            if (font5[i].ch != *s)
                continue;
            for (int j = 0; j < 7; j++)
                for (int k = 0; k < 5; k++)
                    if (font5[i].rows[j][k] == '#')
                        fill(x + k * scale, y + j * scale, scale, scale, c);
            break;
        }
    }
    return x - x0 - scale;
}

static int text5_width(const char *s, int scale)
{
    int n = (int)strlen(s);
    return n ? n * 6 * scale - scale : 0;
}

/* Shadowed and centred. */
static void title5(const char *s, int y, uint32_t c, int scale)
{
    int x = (VIEW_W - text5_width(s, scale)) / 2;
    text5(s, x + scale, y + scale, rgb(0, 0, 0), scale);
    text5(s, x, y, c, scale);
}

static int text3_width(const char *s)
{
    int n = (int)strlen(s);
    return n ? n * 4 - 1 : 0;
}

static void text3(const char *s, int x, int y, uint32_t c)
{
    for (; *s; s++, x += 4)
        for (size_t i = 0; i < sizeof font3 / sizeof font3[0]; i++) {
            if (font3[i].ch != *s)
                continue;
            for (int j = 0; j < 5; j++)
                for (int k = 0; k < 3; k++)
                    if (font3[i].rows[j][k] == '#')
                        pset(x + k, y + j, c);
            break;
        }
}

static unsigned hash(int a, int b)
{
    unsigned h = (unsigned)a * 374761393u + (unsigned)b * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* -------------------------------------------------------------- sprites -- */

/* Tanks, drawn facing up; T is tread (striped as it rolls), B the gun. */
static const char *const tank_rows[5][16] = {
    [K_PLAYER] = {
        ".......BB.......", ".......BB.......", ".......BB.......", "TTTT...BB...TTTT",
        "TTTTHHHBBHHHTTTT", "TTTTHWWBBWWHTTTT", "TTTTHWDDDDhHTTTT", "TTTTHWDSSDhHTTTT",
        "TTTTHWDSSDhHTTTT", "TTTTHWDDDDhHTTTT", "TTTTHHhhhhhHTTTT", "TTTTHhhhhhhHTTTT",
        "TTTTHHHHHHHHTTTT", "TTTT.DDDDDD.TTTT", "TTTT........TTTT", "TTTT........TTTT",
    },
    [K_SCOUT] = {
        "................", ".......BB.......", ".......BB.......", "TTT....BB....TTT",
        "TTT.HHHBBHHH.TTT", "TTTHHWWDDWWHHTTT", "TTTHWDDDDDDhHTTT", "TTTHWDWWWWDhHTTT",
        "TTTHWDDDDDDhHTTT", "TTTHHhhhhhhhHTTT", "TTT.HhhhhhhH.TTT", "TTT..HHHHHH..TTT",
        "TTT..........TTT", "TTT..........TTT", "................", "................",
    },
    [K_RUNNER] = {
        ".......BB.......", ".......BB.......", "TT.....BB.....TT", "TT....HBBH....TT",
        "TT...HWBBWH...TT", "TT..HWWDDWWH..TT", "TT.HWWDDDDWhH.TT", "TTHHWDDWWDDhHHTT",
        "TTHHWDDDDDDhHHTT", "TTHHHhhhhhhhHHTT", "TT.HHhhhhhhHH.TT", "TT..HHHHHHHH..TT",
        "TT...DDDDDD...TT", "TT............TT", "TT............TT", "................",
    },
    [K_GUNNER] = {
        "......BBBB......", ".......BB.......", ".......BB.......", ".......BB.......",
        "TTTT.HHBBHH.TTTT", "TTTTHWWBBWWHTTTT", "TTTTHWDDDDhHTTTT", "TTTTHWDWWDhHTTTT",
        "TTTTHWDWWDhHTTTT", "TTTTHWDDDDhHTTTT", "TTTTHHhhhhHHTTTT", "TTTTHhhhhhhHTTTT",
        "TTTT.HHHHHH.TTTT", "TTTT........TTTT", "TTTT........TTTT", "................",
    },
    [K_HEAVY] = {
        ".......BB.......", ".......BB.......", "TTTTT..BB..TTTTT", "TTTTTHHBBHHTTTTT",
        "TTTTHWWBBWWHTTTT", "TTTTHWDDDDhHTTTT", "TTTTHWDWWDhHTTTT", "TTTTHWDWWDhHTTTT",
        "TTTTHWDDDDhHTTTT", "TTTTHHhhhhHHTTTT", "TTTTHHHHHHHHTTTT", "TTTTHAAAAAAHTTTT",
        "TTTTHAHAHAHHTTTT", "TTTTTHHHHHHTTTTT", "TTTTT......TTTTT", "................",
    },
};

/* The beacon: a crystal on a stand, and what is left of it. */
static const char *const beacon[16] = {
    ".......CC.......", "......CWCC......", ".....CWWCCc.....", "....CWWCCCcc....",
    "...CWCCCCCccc...", "...CCCCCCcccc...", "....CCCCcccc....", ".....CCCccc.....",
    "......Cccc......", ".......cc.......", "......PPPP......", ".....PppppP.....",
    "....PPPPPPPP....", "...PppppppppP...", "..PPPPPPPPPPPP..", "..pppppppppppp..",
};
static const char *const beacon_broken[16] = {
    "................", "................", "................", "................",
    "................", "................", "................", "................",
    "................", "....c.....C.....", "...cC..c.cCc....", "..CcPPccPPPc.c..",
    "....PpcpppPC....", "...PppppcppppP..", "..PPPPPPPPPPPP..", "..pppppppppppp..",
};

/* Power-up pictures, 12x12, drawn inside a frame. */
static const char *const pickup_rows[P_COUNT][12] = {
    [P_SHIELD] = {
        "....WWWW....", "..WW....WW..", ".W..CCCC..W.", ".W.CCCCCC..W", "W.CCCCCCCC.W", "W.CCCCCCCC.W",
        "W.CCCCCCCC.W", "W..CCCCCC..W", ".W..CCCC..W.", ".W........W.", "..WW....WW..", "....WWWW....",
    },
    [P_FREEZE] = {
        ".....CC.....", "..C..CC..C..", "...C.CC.C...", "....CCCC....", "CC..CWWC..CC", "CCCCCWWCCCCC",
        "CCCCCWWCCCCC", "CC..CWWC..CC", "....CCCC....", "...C.CC.C...", "..C..CC..C..", ".....CC.....",
    },
    [P_FORTIFY] = {
        "............", "..CC.CC.CC..", "..CC.CC.CC..", "..CCCCCCCC..", "..CCCWWCCC..", "..CCWWWWCC..",
        "..CCWWWWCC..", "..CCWWWWCC..", "..CCCCCCCC..", "..CCCCCCCC..", ".CCCCCCCCCC.", "............",
    },
    [P_UPGRADE] = {
        ".....WW.....", "....WCCW....", "...WCCCCW...", "..WCCCCCCW..", ".WCCCCCCCCW.", "WWWWCCCCWWWW",
        "...WCCCCW...", "...WCCCCW...", "...WCCCCW...", "...WCCCCW...", "...WCCCCW...", "...WWWWWW...",
    },
    [P_BLAST] = {
        "C....C....C.", ".C...C...C..", "..C.WWW.C...", "...WCCCW....", ".CWCWWWCWC..", "CCWCWWWCWCCC",
        ".CWCWWWCWC..", "...WCCCW....", "..C.WWW.C...", ".C...C...C..", "C....C....C.", "............",
    },
    [P_LIFE] = {
        ".....CC.....", ".....CC.....", "CCC..CC..CCC", "CCCWWCCWWCCC", "CCCWCCCCWCCC", "CCCWCWWCWCCC",
        "CCCWCWWCWCCC", "CCCWCCCCWCCC", "CCCWWWWWWCCC", "CCC......CCC", "CCC......CCC", "............",
    },
};

static const uint32_t pickup_colour[P_COUNT][3] = {
    /* frame, picture, highlight */
    [P_SHIELD] = { 0xFF2A6FD8, 0xFF7FD3FF, 0xFFFFFFFF },
    [P_FREEZE] = { 0xFF2AA6C8, 0xFFBFF4FF, 0xFFFFFFFF },
    [P_FORTIFY] = { 0xFF8A5A2A, 0xFFD8D8E0, 0xFF70A0FF },
    [P_UPGRADE] = { 0xFFC88A1A, 0xFFFFE060, 0xFFFFFFFF },
    [P_BLAST] = { 0xFFB02A2A, 0xFFFF8040, 0xFFFFF0A0 },
    [P_LIFE] = { 0xFF2A8A4A, 0xFF70E090, 0xFFFFFFFF },
};

/* Draw a 16x16 picture facing `dir`; tread rows stripe with `phase`. */
static void sprite16(const char *const *rows, const struct palette *p, int x, int y,
                     enum dir dir, int phase, uint32_t tread_a, uint32_t tread_b)
{
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++) {
            char ch = rows[j][i];
            uint32_t c;
            if (ch == 'T')
                c = (j + phase) % 3 == 0 ? tread_b : tread_a;
            else
                c = p->c[(unsigned char)ch & 127];
            if (!c)
                continue;
            int dx = i, dy = j;
            switch (dir) {
            case UP: break;
            case RIGHT: dx = 15 - j; dy = i; break;
            case DOWN: dx = 15 - i; dy = 15 - j; break;
            case LEFT: dx = j; dy = 15 - i; break;
            }
            pset(x + dx, y + dy, c);
        }
}

/* ------------------------------------------------------------- terrain -- */

static void cell_brick(int cx, int cy, int x, int y)
{
    uint32_t brick = rgb(176, 82, 46), dark = rgb(120, 50, 30), mortar = rgb(196, 180, 160);
    for (int j = 0; j < 8; j++) {
        int row = (cy * 8 + j) / 4;                 /* courses of 4 pixels */
        int off = (row & 1) ? 4 : 0;
        for (int i = 0; i < 8; i++) {
            int gx = cx * 8 + i + off;
            uint32_t c = brick;
            if ((cy * 8 + j) % 4 == 3)
                c = mortar;
            else if (gx % 8 == 0)
                c = mortar;
            else if ((cy * 8 + j) % 4 == 2 || gx % 8 == 7)
                c = dark;
            pset(x + i, y + j, c);
        }
    }
}

static void cell_steel(int x, int y)
{
    fill(x, y, 8, 8, rgb(150, 156, 170));
    fill(x, y, 8, 1, rgb(230, 234, 244));
    fill(x, y, 1, 8, rgb(230, 234, 244));
    fill(x, y + 7, 8, 1, rgb(80, 84, 100));
    fill(x + 7, y, 1, 8, rgb(80, 84, 100));
    fill(x + 2, y + 2, 4, 4, rgb(200, 204, 216));
    pset(x + 5, y + 5, rgb(110, 114, 130));
}

static void cell_water(int cx, int cy, int x, int y, double seconds)
{
    int frame = (int)(seconds * 2.0) & 1;
    fill(x, y, 8, 8, rgb(30, 70, 170));
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++) {
            int gx = cx * 8 + i, gy = cy * 8 + j;
            if (((gx + gy * 2 + frame * 3) % 9) == 0 && (gy % 3) == frame)
                pset(x + i, y + j, rgb(140, 190, 255));
            else if (((gx * 3 + gy + frame * 5) % 11) == 0)
                pset(x + i, y + j, rgb(60, 110, 210));
        }
}

static void cell_forest(int cx, int cy, int x, int y)
{
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++) {
            unsigned h = hash(cx * 8 + i, cy * 8 + j) & 15;
            if (h < 2)
                continue;                           /* small gaps in the leaves */
            uint32_t c = h < 7 ? rgb(30, 110, 40) : h < 12 ? rgb(60, 150, 50) : rgb(120, 200, 80);
            pset(x + i, y + j, c);
        }
}

static void cell_ice(int cx, int cy, int x, int y)
{
    fill(x, y, 8, 8, rgb(196, 214, 230));
    for (int j = 0; j < 8; j++)
        for (int i = 0; i < 8; i++)
            if (((cx * 8 + i) - (cy * 8 + j) + 64) % 7 == 0)
                pset(x + i, y + j, rgb(244, 250, 255));
}

static void draw_terrain(const struct game *g, bool forest, double seconds)
{
    for (int cy = 0; cy < CELLS; cy++)
        for (int cx = 0; cx < CELLS; cx++) {
            int x = FIELD_X + cx * CELL, y = FIELD_Y + cy * CELL;
            enum cell c = (enum cell)g->cell[cy][cx];
            if (forest) {
                if (c == C_FOREST)
                    cell_forest(cx, cy, x, y);
                continue;
            }
            switch (c) {
            case C_BRICK: cell_brick(cx, cy, x, y); break;
            case C_STEEL: cell_steel(x, y); break;
            case C_WATER: cell_water(cx, cy, x, y, seconds); break;
            case C_ICE: cell_ice(cx, cy, x, y); break;
            default: break;
            }
        }
}

/* -------------------------------------------------------------- things -- */

static void tank_palette(const struct game *g, const struct tank *t, struct palette *p,
                         uint32_t *ta, uint32_t *tb, double seconds)
{
    memset(p, 0, sizeof *p);
    int r, gr, b;                       /* the hull's main colour */
    if (t->kind == K_PLAYER) {
        r = 70; gr = 190; b = 120;
    } else if (t->carrier && fmod(seconds, 0.3) < 0.15) {
        r = 220; gr = 60; b = 60;
    } else if (t->kind == K_HEAVY) {
        static const int hp_col[5][3] = {
            { 200, 200, 210 }, { 200, 200, 210 }, { 120, 200, 130 }, { 220, 190, 110 },
            { 170, 170, 200 },
        };
        int hp = t->hp < 0 ? 0 : t->hp > 4 ? 4 : t->hp;
        r = hp_col[hp][0]; gr = hp_col[hp][1]; b = hp_col[hp][2];
    } else {
        r = 196; gr = 198; b = 210;
    }
    pal_set(p, 'H', rgb(r, gr, b));
    pal_set(p, 'W', rgb(r + 70, gr + 60, b + 60));
    pal_set(p, 'h', rgb(r * 2 / 3, gr * 2 / 3, b * 2 / 3));
    pal_set(p, 'D', rgb(r * 2 / 5, gr * 2 / 5, b * 2 / 5));
    pal_set(p, 'A', rgb(r * 3 / 4, gr * 3 / 4, b * 3 / 4 + 20));
    pal_set(p, 'B', rgb(r + 40, gr + 40, b + 40));
    if (t->kind == K_PLAYER) {
        static const uint32_t emblem[4] = { 0xFF2A7A50, 0xFFFFE060, 0xFFFF9A30, 0xFFFF4040 };
        pal_set(p, 'S', emblem[t->level & 3]);
    }
    (void)g;
    *ta = rgb(r / 3, gr / 3, b / 3);
    *tb = rgb(r * 3 / 4, gr * 3 / 4, b * 3 / 4);
}

static void draw_twinkle(int cx, int cy, double t)
{
    int r = 2 + (int)(fmod(t * 12.0, 4.0));
    if (r > 4)
        r = 8 - r;
    uint32_t c = rgb(255, 255, 255), c2 = rgb(150, 200, 255);
    for (int k = -r * 2; k <= r * 2; k++) {
        pset(cx + k, cy, abs(k) > r ? c2 : c);
        pset(cx, cy + k, abs(k) > r ? c2 : c);
    }
    for (int k = -r; k <= r; k++) {
        pset(cx + k, cy + k, c2);
        pset(cx + k, cy - k, c2);
    }
}

static void draw_shield(int x, int y, double seconds)
{
    int frame = (int)(seconds * 20.0) & 1;
    uint32_t c = frame ? rgb(255, 255, 255) : rgb(120, 220, 255);
    for (int k = 0; k < 18; k++) {
        if ((k + frame) % 3 == 0)
            continue;
        pset(x - 1 + k, y - 1, c);
        pset(x - 1 + k, y + 16, c);
        pset(x - 1, y - 1 + k, c);
        pset(x + 16, y - 1 + k, c);
    }
}

static void draw_tanks(const struct game *g, double seconds)
{
    for (int i = 0; i < TANKS; i++) {
        const struct tank *t = &g->tank[i];
        if (!t->alive)
            continue;
        int x = FIELD_X + (int)lroundf(t->x), y = FIELD_Y + (int)lroundf(t->y);
        if (t->spawn_t > 0) {
            draw_twinkle(x + 8, y + 8, t->spawn_t);
            continue;
        }
        struct palette p;
        uint32_t ta, tb;
        tank_palette(g, t, &p, &ta, &tb, seconds);
        int phase = (int)(t->anim / 2.0f) % 3;
        sprite16(tank_rows[t->kind], &p, x, y, t->dir, 3 - phase, ta, tb);
        if (i == 0 && (t->shield_t > 0 || CHEAT_ON(g, CHEAT_GOD)))
            draw_shield(x, y, seconds);
    }
}

static void draw_base(const struct game *g)
{
    struct palette p = { { 0 } };
    pal_set(&p, 'C', g->base_alive ? rgb(110, 220, 255) : rgb(90, 100, 120));
    pal_set(&p, 'c', g->base_alive ? rgb(40, 120, 220) : rgb(60, 64, 80));
    pal_set(&p, 'W', rgb(240, 255, 255));
    pal_set(&p, 'P', rgb(150, 140, 130));
    pal_set(&p, 'p', rgb(100, 92, 86));
    int x = FIELD_X + BASE_CX * CELL, y = FIELD_Y + BASE_CY * CELL;
    const char *const *rows = g->base_alive ? beacon : beacon_broken;
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++) {
            uint32_t c = p.c[(unsigned char)rows[j][i] & 127];
            if (c)
                pset(x + i, y + j, c);
        }
}

static void draw_pickup_icon(enum pickup_kind k, int x, int y)
{
    fill(x, y, 16, 16, pickup_colour[k][0]);
    fill(x, y, 16, 1, rgb(255, 255, 255));
    fill(x, y, 1, 16, rgb(255, 255, 255));
    fill(x, y + 15, 16, 1, rgb(20, 20, 30));
    fill(x + 15, y, 1, 16, rgb(20, 20, 30));
    for (int j = 0; j < 12; j++)
        for (int i = 0; i < 12; i++) {
            char ch = pickup_rows[k][j][i];
            if (ch == 'C')
                pset(x + 2 + i, y + 2 + j, pickup_colour[k][1]);
            else if (ch == 'W')
                pset(x + 2 + i, y + 2 + j, pickup_colour[k][2]);
        }
}

static void draw_pickup(const struct game *g, double seconds)
{
    if (!g->pickup.alive)
        return;
    if (g->pickup.t > PICKUP_BLINK_S && fmod(seconds, 0.25) < 0.1)
        return;                                     /* about to go */
    draw_pickup_icon(g->pickup.kind, FIELD_X + (int)g->pickup.x, FIELD_Y + (int)g->pickup.y);
}

static void draw_shells(const struct game *g)
{
    for (int i = 0; i < SHELLS; i++) {
        const struct shell *s = &g->shell[i];
        if (!s->alive)
            continue;
        int x = FIELD_X + (int)lroundf(s->x), y = FIELD_Y + (int)lroundf(s->y);
        uint32_t c = s->owner == 0 ? rgb(255, 250, 200) : rgb(255, 200, 200);
        fill(x - 1, y - 1, 3, 3, c);
        pset(x, y, rgb(255, 255, 255));
    }
}

static void draw_booms(const struct game *g)
{
    for (int i = 0; i < BOOMS; i++) {
        const struct boom *b = &g->boom[i];
        if (b->t < 0)
            continue;
        float life = b->big ? 0.5f : 0.2f, f = b->t / life;
        int r = b->big ? 3 + (int)(f * 12) : 2 + (int)(f * 5);
        int x = FIELD_X + (int)b->x, y = FIELD_Y + (int)b->y;
        disc(x, y, r, rgb(200, 60, 20));
        disc(x, y, r * 2 / 3, rgb(255, 160, 40));
        disc(x, y, r / 3, rgb(255, 250, 200));
        for (int k = 0; k < 8 && b->big; k++) {
            unsigned h = hash(i, k);
            int dx = (int)(h % 7) - 3, dy = (int)(h / 7 % 7) - 3;
            pset(x + dx * r / 3 * 2, y + dy * r / 3 * 2, rgb(255, 230, 120));
        }
    }
}

/* ---------------------------------------------------------------- panel -- */

#define PANEL_X (FIELD_X + FIELD + 6)

static const char *const mini_tank[7] = {
    "#.#.#", "#####", "##.##", "#####", "#####", "#.#.#", "#...#",
};

static void draw_panel(const struct game *g)
{
    /* The enemies still to come, two to a row. */
    uint32_t dark = rgb(30, 30, 46);
    for (int n = 0; n < g->reserve && n < STAGE_ENEMIES; n++) {
        int x = PANEL_X + (n % 2) * 8, y = FIELD_Y + 8 + (n / 2) * 8;
        for (int j = 0; j < 7; j++)
            for (int i = 0; i < 5; i++)
                if (mini_tank[j][i] == '#')
                    pset(x + i, y + j, dark);
    }
    char s[16];
    /* Lives. */
    text3("P1", PANEL_X, 120, dark);
    struct palette p = { { 0 } };
    pal_set(&p, '#', rgb(40, 140, 80));
    for (int j = 0; j < 7; j++)
        for (int i = 0; i < 5; i++)
            if (mini_tank[j][i] == '#')
                pset(PANEL_X + i, 127 + j, rgb(40, 140, 80));
    snprintf(s, sizeof s, "%d", g->lives > 99 ? 99 : g->lives);
    text5(s, PANEL_X + 8, 127, dark, 1);
    /* The stage flag. */
    int fx = PANEL_X, fy = 160;
    fill(fx, fy, 1, 14, dark);
    for (int j = 0; j < 7; j++)
        fill(fx + 1, fy + j, 8 - j, 1, rgb(230, 120, 40));
    snprintf(s, sizeof s, "%d", g->stage + 1);
    text5(s, fx + 4, fy + 16, dark, 1);
}

/* ------------------------------------------------------------------ HUD -- */

void art_toast_box(const char *text, int *x, int *y, int *w, int *h)
{
    *w = text3_width(text) + 4;
    *h = 9;
    *x = VIEW_W - *w - 2;
    *y = VIEW_H - *h - 2;
}

static void draw_toast(const struct game *g)
{
    if (g->toast_t <= 0 || !g->toast[0])
        return;
    int x, y, w, h;
    art_toast_box(g->toast, &x, &y, &w, &h);
    fill(x, y, w, h, rgb(40, 30, 10));
    fill(x, y, w, 1, rgb(255, 210, 60));
    fill(x, y + h - 1, w, 1, rgb(255, 210, 60));
    fill(x, y, 1, h, rgb(255, 210, 60));
    fill(x + w - 1, y, 1, h, rgb(255, 210, 60));
    text3(g->toast, x + 2, y + 2, rgb(255, 220, 80));
}

/* --------------------------------------------------------------- world -- */

#define PANEL_BG rgb(112, 118, 132)

static void draw_world(const struct game *g, double seconds)
{
    fill(0, 0, VIEW_W, VIEW_H, PANEL_BG);
    fill(FIELD_X, FIELD_Y, FIELD, FIELD, rgb(0, 0, 0));
    draw_terrain(g, false, seconds);
    draw_base(g);
    draw_tanks(g, seconds);
    draw_shells(g);
    draw_terrain(g, true, seconds);
    draw_pickup(g, seconds);
    draw_booms(g);
    draw_panel(g);
}

/* A big word with a dark edge, in the middle of the field. */
static void field_word(const char *s, int y, uint32_t c, int scale)
{
    int x = FIELD_X + (FIELD - text5_width(s, scale)) / 2;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            text5(s, x + dx, y + dy, rgb(0, 0, 0), scale);
    text5(s, x, y, c, scale);
}

/* -------------------------------------------------------------- screens -- */

static void draw_title(const struct game *g, double seconds)
{
    fill(0, 0, VIEW_W, VIEW_H, rgb(0, 0, 0));
    /* The name, built of bricks. */
    const char *name = "TANK FORT";
    int scale = 4, w = text5_width(name, scale), x0 = (VIEW_W - w) / 2, y0 = 26;
    for (const char *s = name; *s; s++) {
        int x = x0 + (int)(s - name) * 6 * scale;
        for (size_t i = 0; i < sizeof font5 / sizeof font5[0]; i++) {
            if (font5[i].ch != *s)
                continue;
            for (int j = 0; j < 7; j++)
                for (int k = 0; k < 5; k++)
                    if (font5[i].rows[j][k] == '#')
                        for (int b = 0; b < scale * scale; b += 1) {
                            int px = x + k * scale + b % scale, py = y0 + j * scale + b / scale;
                            uint32_t c = rgb(190, 90, 50);
                            if (py % 4 == 3 || (px + (py / 4 % 2) * 4) % 8 == 0)
                                c = rgb(210, 196, 176);
                            pset(px, py, c);
                        }
            break;
        }
    }
    title5("HOLD THE FORT. GUARD THE BEACON.", 66, rgb(140, 210, 255), 1);
    /* A little scene: the player's tank and the beacon. */
    struct tank t = { 0 };
    t.alive = true;
    t.kind = K_PLAYER;
    t.dir = RIGHT;
    struct palette p;
    uint32_t ta, tb;
    tank_palette(g, &t, &p, &ta, &tb, seconds);
    sprite16(tank_rows[K_PLAYER], &p, 104, 86, RIGHT, (int)(seconds * 8) % 3, ta, tb);
    struct palette bp = { { 0 } };
    pal_set(&bp, 'C', rgb(110, 220, 255));
    pal_set(&bp, 'c', rgb(40, 120, 220));
    pal_set(&bp, 'W', rgb(240, 255, 255));
    pal_set(&bp, 'P', rgb(150, 140, 130));
    pal_set(&bp, 'p', rgb(100, 92, 86));
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 16; i++) {
            uint32_t c = bp.c[(unsigned char)beacon[j][i] & 127];
            if (c)
                pset(136 + i, 86 + j, c);
        }
    if (fmod(seconds, 1.0) < 0.65)
        title5("PRESS ENTER TO START", 116, rgb(255, 255, 255), 1);
    title5("ARROWS MOVE   SPACE OR Z FIRE", 140, rgb(200, 200, 220), 1);
    title5("P PAUSE   M SOUND   F11 FULL SCREEN", 152, rgb(200, 200, 220), 1);
    title5("ESC QUIT", 164, rgb(200, 200, 220), 1);
    /* What the power-ups do. */
    static const char *const what[P_COUNT] = { "SHIELD", "FREEZE", "FORT", "POWER", "BLAST", "LIFE" };
    for (int k = 0; k < P_COUNT; k++) {
        int x = 22 + k * 36;
        draw_pickup_icon((enum pickup_kind)k, x + 2, 184);
        text3(what[k], x + 10 - text3_width(what[k]) / 2, 203, rgb(180, 180, 200));
    }
}

static void draw_intro(const struct game *g)
{
    fill(0, 0, VIEW_W, VIEW_H, PANEL_BG);
    char s[24];
    snprintf(s, sizeof s, "STAGE %d", g->stage + 1);
    title5(s, 90, rgb(20, 20, 30), 2);
    title5(tankfort_stages[g->stage].name, 116, rgb(40, 40, 60), 1);
}

static void draw_tally(const struct game *g)
{
    fill(0, 0, VIEW_W, VIEW_H, rgb(0, 0, 0));
    char s[40];
    snprintf(s, sizeof s, "STAGE %d CLEAR", g->stage + 1);
    title5(s, 24, rgb(255, 255, 255), 2);
    snprintf(s, sizeof s, "SCORE %ld", g->score);
    title5(s, 50, rgb(255, 200, 80), 1);
    int shown = (int)(g->state_t / 0.5f);              /* the rows come in one by one */
    int total = 0;
    for (int k = 0; k < 4; k++) {
        total += g->kills[k];
        if (k >= shown)
            continue;
        int y = 74 + k * 24;
        struct tank t = { 0 };
        t.alive = true;
        t.kind = (enum kind)(K_SCOUT + k);
        t.hp = 4;
        struct palette p;
        uint32_t ta, tb;
        tank_palette(g, &t, &p, &ta, &tb, 0);
        sprite16(tank_rows[t.kind], &p, 150, y - 4, UP, 0, ta, tb);
        snprintf(s, sizeof s, "%5d PTS %2d x", g->kills[k] * 100 * (k + 1), g->kills[k]);
        text5(s, 50, y, rgb(255, 255, 255), 1);
    }
    if (shown >= 4) {
        fill(60, 170, 136, 1, rgb(255, 255, 255));
        snprintf(s, sizeof s, "TOTAL %2d", total);
        title5(s, 178, rgb(255, 255, 255), 1);
    }
}

void art_draw(const struct game *g, uint32_t *out, double seconds)
{
    fb = out;
    switch (g->state) {
    case S_TITLE:
        draw_title(g, seconds);
        break;
    case S_INTRO:
        draw_intro(g);
        break;
    case S_TALLY:
        draw_tally(g);
        break;
    case S_GAME_OVER:
        fill(0, 0, VIEW_W, VIEW_H, rgb(0, 0, 0));
        title5("GAME OVER", 80, rgb(230, 60, 40), 3);
        {
            char s[32];
            snprintf(s, sizeof s, "SCORE %ld   STAGE %d", g->score, g->stage + 1);
            title5(s, 120, rgb(255, 255, 255), 1);
        }
        if (g->state_t > 1.5f && fmod(seconds, 1.0) < 0.65)
            title5("PRESS ENTER", 150, rgb(200, 200, 220), 1);
        break;
    case S_WON: {
        fill(0, 0, VIEW_W, VIEW_H, rgb(0, 0, 0));
        title5("THE FORT HOLDS!", 50, rgb(255, 200, 70), 2);
        char s[32];
        snprintf(s, sizeof s, "SCORE %ld", g->score);
        title5(s, 90, rgb(255, 255, 255), 2);
        title5("ALL EIGHT STAGES DEFENDED.", 122, rgb(140, 210, 255), 1);
        title5("THANKS FOR PLAYING!", 136, rgb(140, 210, 255), 1);
        if (g->state_t > 1.5f && fmod(seconds, 1.0) < 0.65)
            title5("PRESS ENTER", 166, rgb(200, 200, 220), 1);
        break;
    }
    default:
        draw_world(g, seconds);
        if (g->over_t > 0) {
            /* GAME OVER rises from the bottom of the field. */
            float f = g->over_t / 1.5f;
            if (f > 1)
                f = 1;
            int y = FIELD_Y + FIELD - (int)(f * (FIELD / 2 + 10));
            field_word("GAME", y, rgb(230, 60, 40), 2);
            field_word("OVER", y + 18, rgb(230, 60, 40), 2);
        }
        if (g->paused)
            shade(FIELD_X, FIELD_Y, FIELD, FIELD, rgb(0, 0, 0), 90);
        if (g->paused && fmod(seconds, 1.0) < 0.7)
            field_word("PAUSE", FIELD_Y + FIELD / 2 - 7, rgb(255, 255, 255), 2);
        break;
    }
    draw_toast(g);
}

/* -------------------------------------------------------------- scaling -- */

/* -------------------------------------------------------------- scaling -- */

int art_scale_factor(int width, int height)
{
    int s = width / VIEW_W < height / VIEW_H ? width / VIEW_W : height / VIEW_H;
    return s < 1 ? 1 : s;
}

void art_scale(const uint32_t *src, uint32_t *out, int width, int height, int stride)
{
    int s = art_scale_factor(width, height);
    int w = VIEW_W * s, h = VIEW_H * s;
    int ox = (width - w) / 2, oy = (height - h) / 2;
    for (int y = 0; y < height; y++) {
        uint32_t *row = out + (size_t)y * stride;
        int sy = y - oy;
        if (sy < 0 || sy >= h) {
            for (int x = 0; x < width; x++)
                row[x] = 0xFF000000u;
            continue;
        }
        if (sy % s != 0 && y > 0 && y - 1 >= oy) {
            /* the same picture row as the line above */
            memcpy(row, row - stride, (size_t)width * sizeof *row);
            continue;
        }
        const uint32_t *in = src + (size_t)(sy / s) * VIEW_W;
        for (int x = 0; x < width; x++) {
            int sx = x - ox;
            row[x] = sx < 0 || sx >= w ? 0xFF000000u : in[sx / s];
        }
    }
}
