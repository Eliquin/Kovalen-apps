/*
 * art.c - Kovi's Quest: drawing a frame.
 *
 * The game is drawn into a 320x180 picture, like an old console's screen,
 * then scaled up by whole multiples so every pixel stays sharp. Sprites
 * are rows of characters with a palette; tiles and backgrounds are drawn
 * from shapes and a little noise, in four looks (meadow, cave, sky,
 * citadel). Two pixel fonts: 5x7 for the HUD and titles, 3x5 for the
 * small cheat note in the bottom right corner.
 */
#include "kovi.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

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

static unsigned hash(int a, int b)
{
    unsigned h = (unsigned)a * 374761393u + (unsigned)b * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Smooth noise along x: 0..1. */
static float noise1(float x, int seed)
{
    int i = (int)floorf(x);
    float f = x - (float)i;
    float a = (float)(hash(i, seed) & 1023) / 1023.0f;
    float b = (float)(hash(i + 1, seed) & 1023) / 1023.0f;
    f = f * f * (3 - 2 * f);
    return a + (b - a) * f;
}

/* -------------------------------------------------------------- sprites -- */

struct palette {
    uint32_t c[128];
};

static void pal_set(struct palette *p, char ch, uint32_t c)
{
    p->c[(unsigned char)ch & 127] = c;
}

/* Draw `rows` (n of them) with palette p; '.' and unknown are clear. */
static void sprite(const char *const *rows, int n, const struct palette *p, int x, int y,
                   bool flip_x, bool flip_y)
{
    for (int j = 0; j < n; j++) {
        const char *row = rows[flip_y ? n - 1 - j : j];
        int w = (int)strlen(row);
        for (int i = 0; i < w; i++) {
            uint32_t c = p->c[(unsigned char)row[i] & 127];
            if (c)
                pset(x + (flip_x ? w - 1 - i : i), y + j, c);
        }
    }
}

/* Kovi: a small explorer in a fox-eared hood, goggles and a scarf. */
static const char *const kovi_big_top[18] = {
    "..O......O..",
    ".OOO....OOO.",
    ".OOOOOOOOOO.",
    "OOOOOOOOOOOO",
    "OOSSSSSSSSOO",
    "OSGGSSSSGGSO",
    "OSGWSSSSGWSO",
    "OSSSSSSSSSSO",
    ".OSSSMMSSSO.",
    "..TTTTTTTT..",
    ".TTTTTTTTTTT",
    ".BBBBBBBBTT.",
    "SBBBBBBBBBS.",
    "SBBBBBBBBBS.",
    "SBBBYYBBBBS.",
    ".BBBBBBBBB..",
    ".bbbbbbbbb..",
    ".bbbbbbbbb..",
};
static const char *const kovi_small_top[10] = {
    "..O......O..",
    ".OOOOOOOOOO.",
    "OOOOOOOOOOOO",
    "OSGGSSSSGGSO",
    "OSGWSSSSGWSO",
    ".OSSSMMSSSO.",
    "..TTTTTTTTT.",
    ".SBBBBBBBBS.",
    ".SBBBYYBBBS.",
    "..bbbbbbbb..",
};
static const char *const legs[4][4] = {
    { ".NNN...NNN..", ".NNN...NNN..", ".KKK...KKK..", "KKKK...KKKK." },   /* standing */
    { "NNN.....NNN.", "NN.......NN.", "KKK.....KKK.", "KK.......KKK" },   /* striding */
    { "..NNN.NNN...", "..NNN.NNN...", "..KKK.KKK...", ".KKKK.KKKK.." },   /* passing  */
    { ".NNN..NNN...", "NNN.....NN..", "KKK......KK.", "KK.........." },   /* jumping  */
};

static const char *const gloop[2][10] = {
    { "....PPPP....", "..PPPPPPPP..", ".PPPPPPPPPP.", ".PWWPPPPWWP.", "PPWKPPPPWKPP",
      "PPPPPPPPPPPP", "PPPPMMMMPPPP", "PPPPPPPPPPPP", ".PPPPPPPPPP.", "P.PP.PP.PP.P" },
    { "............", "....PPPP....", "..PPPPPPPP..", ".PWWPPPPWWP.", "PPWKPPPPWKPP",
      "PPPPPPPPPPPP", "PPPPMMMMPPPP", "PPPPPPPPPPPP", "PPPPPPPPPPPP", ".PP.PP.PP.PP" },
};
static const char *const gloop_flat[3] = { ".PPPPPPPPPP.", "PPWKPPPPKWPP", "PPPPPPPPPPPP" };
static const char *const shell[2][8] = {
    { "...R.R.R....", "..RRRRRRR...", ".RRYRRRYRRR.", "RRRRRRRRRRRR", "RRRRRRRRRRSS",
      "DDDDDDDDDSWK", ".D.D.D.D.SSS", "D.D.D.D....." },
    { "...R.R.R....", "..RRRRRRR...", ".RRYRRRYRRR.", "RRRRRRRRRRRR", "RRRRRRRRRRSS",
      "DDDDDDDDDSWK", "D.D.D.D..SSS", ".D.D.D.D...." },
};
static const char *const buzz[2][8] = {
    { "WW......WW..", "WWW....WWW..", ".WWGGGGWW...", "..GGGGGGGG..", ".GGKGGGGGGG.",
      ".GGGGYYGGGG.", "..GGYYYYGG..", "...G....G..." },
    { "............", "............", "..GGGGGGGG..", "WWGGGGGGGGWW", "WGGKGGGGGGGW",
      ".GGGGYYGGGG.", "..GGYYYYGG..", "...G....G..." },
};
static const char *const gem_rows[10] = {
    "...C...", "..CCC..", ".CCWCC.", "CCCWCCC", "CCCWCCC", "CCCWCCC", "CCCCCCC", ".CCCCC.",
    "..CCC..", "...C...",
};
static const char *const berry[12] = {
    ".....GG.....", "....GG......", "...YYYYY....", "..YYYYYYYY..", ".YYWWYYYYYY.",
    ".YYWYYYYYYO.", ".YYYYYYYYYO.", ".YYYYYYYYOO.", "..YYYYYYOO..", "..OYYYYOOO..",
    "...OOOOOO...", "............",
};
static const char *const ember_fruit[12] = {
    ".....YY.....", "....YOOY....", "....OOOO....", "...RRRRRR...", "..RRRRRRRR..",
    ".RRWWRRRRRR.", ".RRWRRRRRRD.", ".RRRRRRRRRD.", ".RRRRRRRRDD.", "..RRRRRRDD..",
    "...DDDDDD...", "............",
};
static const char *const feather[12] = {
    "..........WW", ".........WBB", "........WBBB", ".......WBBBB", "......WBBBB.",
    ".....WBBBB..", "....WBBBB...", "...WBBBB....", "..WBBB......", ".WBB........",
    "WW..........", "W...........",
};
static const char *const shard[12] = {
    ".....AA.....", "....AABB....", "...AABBCC...", "..AABBCCDD..", ".AABBCCDDEE.",
    "AABBCCDDEEFF", ".BBCCDDEEFF.", "..CCDDEEFF..", "...DDEEFF...", "....EEFF....",
    ".....FF.....", "............",
};
static const char *const heart[11] = {
    "............", "..HHH..HHH..", ".HWWHHHHHHH.", ".HWHHHHHHHH.", ".HHHHHHHHHH.",
    ".HHHHHHHHHH.", "..HHHHHHHH..", "...HHHHHH...", "....HHHH....", ".....HH.....",
    "............",
};
static const char *const heart_small[6] = {
    ".HH.HH.", "HHHHHHH", "HHHHHHH", ".HHHHH.", "..HHH..", "...H...",
};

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

/* ---------------------------------------------------------------- tiles -- */

struct look {
    uint32_t sky_top, sky_bottom;
    uint32_t ground, ground_dark, grass, grass_dark;
    uint32_t brick, brick_dark, mortar;
};

static struct look look_of(enum theme t)
{
    switch (t) {
    case THEME_CAVE:
        return (struct look){ rgb(18, 14, 32), rgb(52, 40, 70), rgb(92, 82, 110),
                              rgb(62, 54, 80), rgb(120, 110, 140), rgb(80, 72, 100),
                              rgb(70, 110, 150), rgb(45, 75, 110), rgb(30, 40, 60) };
    case THEME_SKY:
        return (struct look){ rgb(110, 190, 255), rgb(235, 245, 255), rgb(230, 200, 150),
                              rgb(200, 165, 120), rgb(120, 220, 110), rgb(70, 170, 80),
                              rgb(220, 170, 90), rgb(180, 130, 60), rgb(120, 80, 40) };
    case THEME_CITADEL:
        return (struct look){ rgb(50, 24, 56), rgb(225, 112, 82), rgb(96, 70, 80),
                              rgb(66, 46, 58), rgb(130, 100, 110), rgb(90, 66, 80),
                              rgb(130, 60, 60), rgb(90, 36, 42), rgb(50, 24, 30) };
    default:
        return (struct look){ rgb(80, 165, 225), rgb(205, 232, 230), rgb(150, 96, 60),
                              rgb(118, 74, 48), rgb(92, 190, 80), rgb(60, 140, 60),
                              rgb(200, 100, 60), rgb(150, 66, 40), rgb(90, 40, 30) };
    }
}

static void tile_ground(const struct game *g, const struct look *lk, int col, int row, int x,
                        int y)
{
    fill(x, y, TILE, TILE, lk->ground);
    for (int i = 0; i < 4; i++) {
        unsigned h = hash(col * 7 + i, row * 13);
        fill(x + (int)(h % 13), y + 3 + (int)(h >> 8) % 12, 2 + (int)(h >> 4) % 2, 1,
             lk->ground_dark);
    }
    enum tile above = game_tile(g, col, row - 1);
    if (above != T_GROUND && above != T_SPIKES) {
        fill(x, y, TILE, 4, lk->grass);
        fill(x, y + 4, TILE, 1, lk->grass_dark);
        for (int i = 0; i < TILE; i += 3)
            pset(x + i + (int)(hash(col, i) % 2), y - 1, lk->grass);
    }
}

static void tile_brick(const struct look *lk, int x, int y)
{
    fill(x, y, TILE, TILE, lk->mortar);
    for (int r = 0; r < 4; r++) {
        int off = r % 2 ? 4 : 0;
        for (int b = -1; b < 2; b++) {
            int bx = x + off + b * 8, by = y + r * 4;
            int x0 = bx < x ? x : bx, x1 = bx + 7 > x + TILE ? x + TILE : bx + 7;
            if (x1 > x0) {
                fill(x0, by, x1 - x0, 3, lk->brick);
                fill(x0, by + 2, x1 - x0, 1, lk->brick_dark);
            }
        }
    }
}

static void tile_stone(int x, int y)
{
    uint32_t face = rgb(120, 110, 150), light = rgb(170, 160, 200), dark = rgb(70, 60, 100),
             line = rgb(90, 80, 120);
    fill(x, y, TILE, TILE, face);
    fill(x, y, TILE, 1, light);
    fill(x, y, 1, TILE, light);
    fill(x + TILE - 1, y, 1, TILE, dark);
    fill(x, y + TILE - 1, TILE, 1, dark);
    fill(x + 1, y + 7, 14, 1, line);
    fill(x + 7, y + 1, 1, 6, line);
    fill(x + 4, y + 8, 1, 7, line);
    fill(x + 11, y + 8, 1, 7, line);
}

static void tile_block(int x, int y, bool used, double seconds)
{
    if (used) {
        fill(x, y, TILE, TILE, rgb(110, 90, 70));
        fill(x, y, TILE, 1, rgb(150, 125, 100));
        fill(x, y + TILE - 1, TILE, 1, rgb(70, 55, 40));
        fill(x + TILE - 1, y, 1, TILE, rgb(70, 55, 40));
        return;
    }
    fill(x, y, TILE, TILE, rgb(240, 180, 50));
    fill(x, y, TILE, 1, rgb(255, 230, 140));
    fill(x, y, 1, TILE, rgb(255, 230, 140));
    fill(x, y + TILE - 1, TILE, 1, rgb(120, 70, 20));
    fill(x + TILE - 1, y, 1, TILE, rgb(120, 70, 20));
    int corners[4][2] = { { 2, 2 }, { 13, 2 }, { 2, 13 }, { 13, 13 } };
    for (int i = 0; i < 4; i++)
        pset(x + corners[i][0], y + corners[i][1], rgb(140, 80, 20));
    /* A crystal in the middle, catching the light now and then. */
    bool shine = fmod(seconds + x * 0.002, 1.6) < 0.25;
    uint32_t cry = shine ? rgb(230, 255, 255) : rgb(90, 230, 240);
    for (int j = 0; j < 11; j++) {
        int half = j < 5 ? j : 10 - j;
        for (int i = -half; i <= half; i++)
            pset(x + 8 + i, y + 3 + j, (i == -half || i == half) ? rgb(30, 110, 140) : cry);
    }
    fill(x + 8, y + 4, 1, 9, rgb(220, 255, 255));
}

static void tile_spikes(const struct look *lk, int x, int y)
{
    fill(x, y + 10, TILE, 6, lk->ground_dark);
    for (int s = 0; s < 4; s++)
        for (int j = 0; j < 10; j++) {
            int half = j / 3;
            for (int i = -half; i <= half; i++)
                pset(x + 2 + s * 4 + i, y + 1 + j, i == -half ? rgb(230, 230, 240)
                                                              : rgb(150, 150, 170));
        }
}

static void tile_spring(int x, int y)
{
    fill(x + 1, y + 12, 14, 4, rgb(220, 70, 70));
    fill(x + 1, y + 12, 14, 1, rgb(255, 140, 140));
    for (int i = 0; i < 6; i++) {
        pset(x + 3 + i * 2, y + 7 + (i % 2) * 3, rgb(220, 220, 230));
        pset(x + 4 + i * 2, y + 8 + (i % 2) * 2, rgb(170, 170, 190));
    }
    fill(x + 4, y + 6, 8, 2, rgb(220, 220, 230));
    fill(x + 1, y + 3, 14, 3, rgb(220, 70, 70));
    fill(x + 1, y + 3, 14, 1, rgb(255, 140, 140));
}

static void tile_platform(int x, int y)
{
    fill(x, y, TILE, 5, rgb(170, 110, 60));
    fill(x, y, TILE, 1, rgb(220, 160, 100));
    fill(x, y + 4, TILE, 1, rgb(110, 66, 36));
    pset(x + 3, y + 2, rgb(110, 66, 36));
    pset(x + 12, y + 2, rgb(110, 66, 36));
}

static void tile_checkpoint(int x, int y, bool lit, double seconds)
{
    fill(x + 7, y + 6, 2, 10, rgb(120, 100, 80));
    uint32_t c = lit ? rgb(120, 250, 255) : rgb(150, 160, 170);
    for (int j = 0; j < 7; j++) {
        int half = j < 3 ? j : 6 - j;
        fill(x + 8 - half, y + j, half * 2 + 1, 1, c);
    }
    if (lit && fmod(seconds, 0.6) < 0.3)
        pset(x + 8, y + 2, rgb(255, 255, 255));
}

static void tile_goal(const struct game *g, int col, int row, int x, int y, double seconds)
{
    bool top = game_tile(g, col, row - 1) != T_GOAL;
    bool bottom = game_tile(g, col, row + 1) != T_GOAL;
    if (bottom) {
        fill(x + 2, y + 8, 12, 8, rgb(120, 110, 150));
        fill(x + 2, y + 8, 12, 1, rgb(170, 160, 200));
    }
    fill(x + 7, y, 2, bottom ? 8 : TILE, rgb(220, 220, 230));
    if (top) {
        disc(x + 8, y + 2, 4, rgb(120, 250, 255));
        pset(x + 7, y, rgb(255, 255, 255));
        /* the flag, waving */
        for (int j = 0; j < 9; j++) {
            int len = 12 - j;
            for (int i = 0; i < len; i++) {
                int wave = (int)(sinf((float)(seconds * 6 + i * 0.6)) * 1.2f);
                pset(x + 9 + i, y + 7 + j + wave, j % 4 == 1 ? rgb(255, 230, 120)
                                                             : rgb(240, 120, 40));
            }
        }
    }
}

static void draw_tiles(const struct game *g, const struct look *lk, int cam, double seconds)
{
    int c0 = cam / TILE, c1 = (cam + VIEW_W) / TILE;
    for (int row = 0; row < LEVEL_ROWS; row++)
        for (int col = c0; col <= c1 && col < g->cols; col++) {
            enum tile t = (enum tile)g->tile[row][col];
            if (t == T_EMPTY)
                continue;
            int x = col * TILE - cam, y = row * TILE - VIEW_Y;
            if (g->bump_t > 0 && col == g->bump_col && row == g->bump_row)
                y -= (int)(sinf(g->bump_t / 0.15f * 3.14159f) * 5);
            switch (t) {
            case T_GROUND:  tile_ground(g, lk, col, row, x, y); break;
            case T_BRICK:   tile_brick(lk, x, y); break;
            case T_STONE:   tile_stone(x, y); break;
            case T_GEM_BLOCK: case T_POWER_BLOCK: case T_FEATHER_BLOCK: case T_SHARD_BLOCK:
            case T_LIFE_BLOCK:
                tile_block(x, y, false, seconds);
                break;
            case T_USED:     tile_block(x, y, true, seconds); break;
            case T_PLATFORM: tile_platform(x, y); break;
            case T_SPIKES:   tile_spikes(lk, x, y); break;
            case T_SPRING:   tile_spring(x, y); break;
            case T_GEM: {
                struct palette p = { { 0 } };
                bool shine = fmod(seconds + col * 0.13, 1.2) < 0.2;
                pal_set(&p, 'C', rgb(80, 220, 240));
                pal_set(&p, 'W', shine ? rgb(255, 255, 255) : rgb(200, 250, 255));
                sprite(gem_rows, 10, &p, x + 4, y + 3, false, false);
                break;
            }
            case T_CHECKPOINT: tile_checkpoint(x, y, g->checkpoint_col == col, seconds); break;
            case T_GOAL:       tile_goal(g, col, row, x, y, seconds); break;
            default: break;
            }
        }
}

/* ----------------------------------------------------------- backgrounds -- */

static void cloud(int x, int y, int size, uint32_t c)
{
    disc(x, y + size / 2, size, c);
    disc(x + size, y, size + size / 3, c);
    disc(x + size * 2 + 2, y + size / 3, size, c);
    fill(x - size / 2, y + size / 2, size * 3 + 2, size, c);
}

static void sky_gradient(const struct look *lk)
{
    for (int y = 0; y < VIEW_H; y++) {
        int t = y * 255 / VIEW_H;
        uint32_t a = lk->sky_top, b = lk->sky_bottom;
        int r = (int)((a >> 16 & 255) * (255 - t) + (b >> 16 & 255) * t) / 255;
        int gg = (int)((a >> 8 & 255) * (255 - t) + (b >> 8 & 255) * t) / 255;
        int bb = (int)((a & 255) * (255 - t) + (b & 255) * t) / 255;
        fill(0, y, VIEW_W, 1, rgb(r, gg, bb));
    }
}

/* A ridge across the screen: height from noise, scrolled at `speed`. */
static void ridge(int cam, float speed, int base, int amp, float scale, int seed, uint32_t c)
{
    for (int x = 0; x < VIEW_W; x++) {
        float wx = (x + cam * speed) / scale;
        int top = base - (int)(noise1(wx, seed) * amp + noise1(wx * 3.1f, seed + 7) * amp / 4);
        fill(x, top, 1, VIEW_H - top, c);
    }
}

static void draw_background(const struct game *g, const struct look *lk, int cam,
                            double seconds)
{
    enum theme theme = kovi_levels[g->level < 0 ? 0 : g->level].theme;
    sky_gradient(lk);
    switch (theme) {
    case THEME_MEADOW:
        disc(262, 30, 13, rgb(255, 240, 200));
        for (int i = -1; i < 8; i++) {
            int wx = i * 90 + (int)(hash(i + cam * 3 / 10 / 90, 3) % 40);
            int base = (cam * 3 / 10) / 90 * 90;
            cloud(wx + base - cam * 3 / 10, 20 + (int)(hash(i + base / 90, 5) % 50), 6,
                  rgb(250, 250, 255));
        }
        ridge(cam, 0.2f, 112, 44, 40, 1, rgb(126, 156, 196));
        ridge(cam, 0.35f, 132, 26, 30, 2, rgb(96, 138, 156));
        for (int i = -1; i < 8; i++) {
            int step = 70, scroll = cam / 2;
            int k = scroll / step + i;
            int x = k * step - scroll + (int)(hash(k, 9) % 30);
            int r = 9 + (int)(hash(k, 10) % 6);
            disc(x, 138 - r / 2, r, rgb(56, 120, 90));
            disc(x - 3, 132 - r / 2, r * 2 / 3, rgb(70, 140, 100));
        }
        break;
    case THEME_CAVE:
        ridge(cam, 0.25f, 150, 70, 24, 4, rgb(36, 28, 54));
        for (int i = 0; i < 40; i++) {
            int scroll = cam / 3;
            int x = (int)(hash(i, 11) % 640) - scroll % 640;
            if (x < -10)
                x += 640;
            int y = 30 + (int)(hash(i, 12) % 110);
            if (fmod(seconds + i * 0.37, 2.0) < 1.6)
                pset(x, y, i % 3 ? rgb(120, 220, 240) : rgb(220, 140, 255));
        }
        for (int x = 0; x < VIEW_W; x++) {
            int wx = x + cam / 2;
            int len = (int)(noise1(wx / 6.0f, 13) * 30) - 8;
            if (len > 0)
                fill(x, 0, 1, len, rgb(30, 24, 46));
        }
        break;
    case THEME_SKY:
        disc(60, 34, 16, rgb(255, 250, 220));
        ridge(cam, 0.1f, 170, 20, 50, 6, rgb(200, 225, 255));
        for (int i = -1; i < 7; i++) {
            int step = 80, scroll = cam * 3 / 10;
            int k = scroll / step + i;
            int x = k * step - scroll;
            cloud(x, 120 + (int)(hash(k, 14) % 40), 8 + (int)(hash(k, 15) % 5),
                  rgb(255, 255, 255));
        }
        for (int i = -1; i < 5; i++) {
            int step = 130, scroll = cam / 6;
            int k = scroll / step + i;
            int x = k * step - scroll + (int)(hash(k, 16) % 40);
            int y = 50 + (int)(hash(k, 17) % 40);
            fill(x, y, 30, 5, rgb(150, 200, 140));
            for (int j = 0; j < 8; j++)
                fill(x + 4 + j, y + 5 + j, 22 - j * 2, 1, rgb(190, 170, 140));
        }
        break;
    case THEME_CITADEL:
        disc(70, 36, 12, rgb(255, 230, 210));
        ridge(cam, 0.15f, 120, 30, 50, 18, rgb(90, 40, 70));
        for (int i = -1; i < 7; i++) {
            int step = 60, scroll = cam / 4;
            int k = scroll / step + i;
            int x = k * step - scroll;
            int h = 40 + (int)(hash(k, 19) % 50), w = 14 + (int)(hash(k, 20) % 10);
            fill(x, 150 - h, w, h + 30, rgb(60, 26, 50));
            for (int b = 0; b < w; b += 4)
                fill(x + b, 146 - h, 2, 4, rgb(60, 26, 50));
            if (hash(k, 21) % 2)
                fill(x + w / 2 - 1, 160 - h, 2, 3, rgb(255, 190, 90));
        }
        for (int i = 0; i < 18; i++) {
            float t = (float)fmod(seconds * 0.3 + i * 0.13, 1.0);
            int x = (int)(hash(i, 22) % VIEW_W);
            pset(x + (int)(sinf(t * 9 + i) * 4), VIEW_H - (int)(t * VIEW_H),
                 rgb(255, 160, 80));
        }
        break;
    }
}

/* --------------------------------------------------------------- things -- */

static void kovi_palette(const struct game *g, struct palette *p, double seconds)
{
    const struct kovi *k = &g->kovi;
    uint32_t hood = rgb(240, 120, 40), scarf = rgb(40, 200, 190), tunic = rgb(60, 90, 170),
             tunic_dark = rgb(40, 62, 130);
    if (k->embers && k->feather) {
        hood = rgb(250, 200, 60); scarf = rgb(230, 60, 40); tunic = rgb(120, 70, 170);
        tunic_dark = rgb(84, 46, 124);
    } else if (k->embers) {
        hood = rgb(250, 248, 240); scarf = rgb(230, 60, 40); tunic = rgb(200, 60, 40);
        tunic_dark = rgb(150, 40, 30);
    } else if (k->feather) {
        hood = rgb(120, 190, 250); scarf = rgb(255, 255, 255); tunic = rgb(50, 120, 190);
        tunic_dark = rgb(34, 86, 140);
    }
    if (k->shard > 0) {
        float h = (float)fmod(seconds * 4, 3.0);
        hood = h < 1 ? rgb(255, 120, 200) : h < 2 ? rgb(120, 255, 200) : rgb(140, 180, 255);
        tunic = h < 1 ? rgb(140, 220, 255) : h < 2 ? rgb(255, 210, 90) : rgb(220, 120, 255);
    }
    pal_set(p, 'O', hood);
    pal_set(p, 'S', rgb(250, 210, 170));
    pal_set(p, 'G', rgb(60, 60, 80));
    pal_set(p, 'W', rgb(255, 255, 255));
    pal_set(p, 'M', rgb(200, 90, 90));
    pal_set(p, 'T', scarf);
    pal_set(p, 'B', tunic);
    pal_set(p, 'b', tunic_dark);
    pal_set(p, 'Y', rgb(250, 210, 60));
    pal_set(p, 'N', rgb(70, 60, 90));
    pal_set(p, 'K', rgb(110, 60, 40));
}

static void draw_kovi(const struct game *g, int cam, double seconds)
{
    const struct kovi *k = &g->kovi;
    if (k->hurt > 0 && fmodf(k->hurt, 0.16f) < 0.08f && g->state == S_PLAY)
        return;
    struct palette p = { { 0 } };
    kovi_palette(g, &p, seconds);
    bool big = k->form == BIG;
    if (k->grow_t > 0 && fmodf(k->grow_t, 0.12f) < 0.06f)
        big = !big;                     /* flicker between sizes */
    int legs_i = 0;
    if (g->state == S_DYING)
        legs_i = 3;
    else if (!k->on_ground && g->state == S_PLAY && !CHEAT_ON(g, CHEAT_FLY))
        legs_i = 3;
    else if (fabsf(k->vx) > 1 || g->state == S_CLEAR)
        legs_i = 1 + ((int)k->anim % 2);
    int h = big ? KOVI_H_BIG : KOVI_H_SMALL;
    int x = (int)floorf(k->x) - cam - 1;
    int y = (int)floorf(k->y + kovi_height(k)) - h - VIEW_Y;
    bool flip = k->facing < 0;
    if (big)
        sprite(kovi_big_top, 18, &p, x, y, flip, false);
    else
        sprite(kovi_small_top, 10, &p, x, y, flip, false);
    sprite(legs[legs_i], 4, &p, x, y + (big ? 18 : 10), flip, false);
    if (k->throw_t > 0)                 /* the throwing hand */
        fill(flip ? x - 2 : x + 12, y + (big ? 11 : 7), 2, 2, rgb(250, 210, 170));
    if (CHEAT_ON(g, CHEAT_GOD) && g->state == S_PLAY) {
        /* a soft glow and a few sparkles */
        int cx = x + 6, cy = y + h / 2;
        for (int j = -h / 2 - 4; j <= h / 2 + 4; j++)
            for (int i = -11; i <= 11; i++) {
                float d = (float)(i * i) / 121.0f + (float)(j * j) / (float)((h / 2 + 4) *
                                                                              (h / 2 + 4));
                if (d <= 1.0f && d > 0.55f)
                    blend(cx + i, cy + j, rgb(255, 240, 120), 60);
            }
        for (int s = 0; s < 4; s++) {
            float a = (float)seconds * 3 + s * 1.57f;
            int sx = cx + (int)(cosf(a) * 11), sy = cy + (int)(sinf(a) * (h / 2 + 3));
            pset(sx, sy, rgb(255, 255, 255));
            pset(sx - 1, sy, rgb(255, 250, 180));
            pset(sx + 1, sy, rgb(255, 250, 180));
        }
    }
}

static void draw_things(const struct game *g, int cam, double seconds)
{
    for (int i = 0; i < MAX_THINGS; i++) {
        const struct thing *t = &g->thing[i];
        if (t->kind == E_NONE || !t->awake)
            continue;
        int x = (int)floorf(t->x) - cam, y = (int)floorf(t->y) - VIEW_Y;
        if (x < -24 || x > VIEW_W + 24)
            continue;
        struct palette p = { { 0 } };
        bool flip = t->vx > 0;
        int frame = (int)(t->t * 6) % 2;
        switch (t->kind) {
        case E_GLOOP:
            pal_set(&p, 'P', rgb(150, 80, 200));
            pal_set(&p, 'W', rgb(255, 255, 255));
            pal_set(&p, 'K', rgb(30, 20, 40));
            pal_set(&p, 'M', rgb(90, 40, 120));
            sprite(gloop[frame], 10, &p, x, y, flip, t->dead);
            break;
        case E_FLAT:
            pal_set(&p, 'P', rgb(150, 80, 200));
            pal_set(&p, 'W', rgb(255, 255, 255));
            pal_set(&p, 'K', rgb(30, 20, 40));
            sprite(gloop_flat, 3, &p, x, y, false, false);
            break;
        case E_SPIKESHELL:
            pal_set(&p, 'R', rgb(210, 60, 60));
            pal_set(&p, 'Y', rgb(255, 200, 80));
            pal_set(&p, 'D', rgb(60, 40, 40));
            pal_set(&p, 'S', rgb(240, 200, 160));
            pal_set(&p, 'W', rgb(255, 255, 255));
            pal_set(&p, 'K', rgb(10, 10, 10));
            sprite(shell[frame], 8, &p, x, y, flip, t->dead);
            break;
        case E_BUZZWING:
            pal_set(&p, 'W', rgb(220, 240, 255));
            pal_set(&p, 'G', rgb(60, 160, 90));
            pal_set(&p, 'K', rgb(10, 10, 10));
            pal_set(&p, 'Y', rgb(250, 220, 60));
            sprite(buzz[(int)(t->t * 12) % 2], 8, &p, x, y, flip, t->dead);
            break;
        case E_BERRY:
            pal_set(&p, 'G', rgb(80, 190, 80));
            pal_set(&p, 'Y', rgb(255, 200, 60));
            pal_set(&p, 'O', rgb(230, 130, 30));
            pal_set(&p, 'W', rgb(255, 250, 220));
            sprite(berry, 12, &p, x, y, false, false);
            break;
        case E_EMBER:
            pal_set(&p, 'Y', rgb(255, 230, 90));
            pal_set(&p, 'O', fmod(seconds, 0.3) < 0.15 ? rgb(255, 150, 40) : rgb(255, 200, 60));
            pal_set(&p, 'R', rgb(230, 60, 40));
            pal_set(&p, 'D', rgb(150, 30, 30));
            pal_set(&p, 'W', rgb(255, 200, 190));
            sprite(ember_fruit, 12, &p, x, y, false, false);
            break;
        case E_FEATHER:
            pal_set(&p, 'W', rgb(255, 255, 255));
            pal_set(&p, 'B', rgb(140, 210, 255));
            sprite(feather, 12, &p, x, y, false, false);
            break;
        case E_SHARD: {
            static const uint32_t rainbow[6] = { 0xFFFF6B9Bu, 0xFFFFB45Au, 0xFFFFF06Au,
                                                 0xFF7CF08Cu, 0xFF6CC8FFu, 0xFFB48CFFu };
            int o = (int)(seconds * 10);
            for (int c = 0; c < 6; c++)
                pal_set(&p, (char)('A' + c), rainbow[(c + o) % 6]);
            sprite(shard, 12, &p, x, y, false, false);
            break;
        }
        case E_HEART:
            pal_set(&p, 'H', rgb(240, 70, 90));
            pal_set(&p, 'W', rgb(255, 200, 210));
            sprite(heart, 11, &p, x, y, false, false);
            break;
        case E_EMBERSHOT: {
            bool a = fmod(seconds, 0.1) < 0.05;
            disc(x + 3, y + 3, 3, a ? rgb(255, 150, 40) : rgb(255, 210, 80));
            disc(x + 3, y + 3, 1, rgb(255, 250, 200));
            break;
        }
        case E_GEM_POP:
            pal_set(&p, 'C', rgb(80, 220, 240));
            pal_set(&p, 'W', rgb(255, 255, 255));
            sprite(gem_rows, 10, &p, x, y, false, false);
            break;
        case E_DEBRIS: {
            const struct look lk = look_of(kovi_levels[g->level].theme);
            fill(x, y, 4, 4, lk.brick);
            fill(x, y + 3, 4, 1, lk.brick_dark);
            break;
        }
        case E_POINTS: {
            char s[12];
            if (t->value == 0)
                break;
            if (t->value < 0)
                snprintf(s, sizeof s, "1UP");
            else
                snprintf(s, sizeof s, "%d", t->value);
            text3(s, x + 1, y + 1, rgb(0, 0, 0));
            text3(s, x, y, t->value < 0 ? rgb(120, 255, 140) : rgb(255, 255, 255));
            break;
        }
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------ HUD -- */

void art_toast_box(const char *text, int *x, int *y, int *w, int *h)
{
    *w = text3_width(text) + 4;
    *h = 9;
    *x = VIEW_W - *w - 2;
    *y = VIEW_H - *h - 2;
}

static void draw_hud(const struct game *g)
{
    char s[32];
    shade(0, 0, VIEW_W, 12, rgb(20, 20, 40), 150);
    snprintf(s, sizeof s, "KOVI %06ld", g->score % 1000000);
    text5(s, 4, 3, rgb(255, 255, 255), 1);
    struct palette p = { { 0 } };
    pal_set(&p, 'C', rgb(80, 220, 240));
    pal_set(&p, 'W', rgb(255, 255, 255));
    sprite(gem_rows, 10, &p, 80, 1, false, false);
    snprintf(s, sizeof s, "x%02d", g->gems);
    text5(s, 89, 3, rgb(255, 255, 255), 1);
    struct palette hp = { { 0 } };
    pal_set(&hp, 'H', rgb(240, 70, 90));
    sprite(heart_small, 6, &hp, 122, 3, false, false);
    snprintf(s, sizeof s, "x%02d", g->lives);
    text5(s, 131, 3, rgb(255, 255, 255), 1);
    text5(kovi_levels[g->level].name, 186, 3, rgb(255, 255, 255), 1);
    snprintf(s, sizeof s, "TIME %03d", (int)ceilf(g->time_left));
    text5(s, VIEW_W - 4 - text5_width(s, 1), 3,
          g->time_left < 50 && !CHEAT_ON(g, CHEAT_TIME) ? rgb(255, 120, 120)
                                                        : rgb(255, 255, 255), 1);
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

/* -------------------------------------------------------------- screens -- */

static void draw_world(const struct game *g, double seconds)
{
    int cam = (int)floorf(g->camera);
    struct look lk = look_of(kovi_levels[g->level].theme);
    draw_background(g, &lk, cam, seconds);
    draw_tiles(g, &lk, cam, seconds);
    draw_things(g, cam, seconds);
    draw_kovi(g, cam, seconds);
}

static void draw_title(const struct game *g, double seconds)
{
    draw_world(g, seconds);
    shade(0, 0, VIEW_W, VIEW_H, rgb(10, 10, 30), 110);
    title5("KOVI'S QUEST", 30, rgb(255, 200, 70), 3);
    title5("AN ADVENTURE FOR KOVALEN", 60, rgb(200, 230, 255), 1);
    struct game shown = *g;
    shown.kovi.form = BIG;
    shown.kovi.facing = 1;
    shown.kovi.on_ground = true;
    shown.kovi.vx = 0;
    struct palette p = { { 0 } };
    kovi_palette(&shown, &p, seconds);
    for (int j = 0; j < 18; j++)
        for (int i = 0; i < 12; i++) {
            uint32_t c = p.c[(unsigned char)kovi_big_top[j][i] & 127];
            if (c)
                fill(148 + i * 2, 76 + j * 2, 2, 2, c);
        }
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 12; i++) {
            uint32_t c = p.c[(unsigned char)legs[0][j][i] & 127];
            if (c)
                fill(148 + i * 2, 112 + j * 2, 2, 2, c);
        }
    if (fmod(seconds, 1.0) < 0.65)
        title5("PRESS ENTER TO START", 130, rgb(255, 255, 255), 1);
    title5("ARROWS MOVE   Z OR SPACE JUMP   X RUN AND FIRE", 150, rgb(220, 220, 240), 1);
    title5("P PAUSE   F11 FULL SCREEN   M SOUND   ESC QUIT", 162, rgb(220, 220, 240), 1);
}

static void draw_intro(const struct game *g)
{
    fill(0, 0, VIEW_W, VIEW_H, rgb(8, 8, 18));
    draw_hud(g);
    title5(kovi_levels[g->level].name, 62, rgb(255, 255, 255), 2);
    struct palette p = { { 0 } };
    kovi_palette(g, &p, 0);
    sprite(kovi_small_top, 10, &p, 136, 96, false, false);
    sprite(legs[0], 4, &p, 136, 106, false, false);
    char s[16];
    snprintf(s, sizeof s, "x %d", g->lives);
    text5(s, 156, 101, rgb(255, 255, 255), 1);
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
    case S_GAME_OVER:
        fill(0, 0, VIEW_W, VIEW_H, rgb(8, 8, 18));
        draw_hud(g);
        title5("GAME OVER", 70, rgb(255, 110, 110), 2);
        if (g->state_t > 1.0f && fmod(seconds, 1.0) < 0.65)
            title5("PRESS ENTER", 110, rgb(255, 255, 255), 1);
        break;
    case S_WON: {
        struct look lk = look_of(THEME_SKY);
        sky_gradient(&lk);
        title5("YOU WIN!", 40, rgb(255, 200, 70), 3);
        char s[32];
        snprintf(s, sizeof s, "SCORE %06ld", g->score);
        title5(s, 84, rgb(255, 255, 255), 2);
        title5("KOVI MADE IT THROUGH ALL FOUR LANDS.", 116, rgb(40, 60, 100), 1);
        title5("THANKS FOR PLAYING!", 130, rgb(40, 60, 100), 1);
        if (g->state_t > 1.0f && fmod(seconds, 1.0) < 0.65)
            title5("PRESS ENTER", 156, rgb(40, 60, 100), 1);
        break;
    }
    default:
        draw_world(g, seconds);
        draw_hud(g);
        if (g->state == S_CLEAR)
            title5("LEVEL CLEAR!", 60, rgb(255, 230, 120), 2);
        if (g->paused) {
            shade(0, 70, VIEW_W, 36, rgb(0, 0, 0), 150);
            title5("PAUSED", 76, rgb(255, 255, 255), 2);
            title5("P CARRY ON   ESC QUIT", 94, rgb(220, 220, 240), 1);
        }
        break;
    }
    draw_toast(g);
}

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
