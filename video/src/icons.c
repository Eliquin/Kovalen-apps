/*
 * icons.c - the Video Player's icons, drawn from a few shapes.
 *
 * Each icon is a short list of shapes on a unit square (0..1 across and
 * down): convex polygons, discs, rounded rectangles and ring arcs, each
 * either adding to the icon or cutting out of what is there so far (so an
 * outline is a shape with a smaller one cut out). Coverage is sampled 4 x
 * 4 per pixel, which gives soft edges at any size.
 *
 * An icon is made once per size and kept (icon_picture): white, its
 * coverage as the alpha, PREMULTIPLIED (0xAAAAAAAA for coverage AA) as
 * every Kovalen surface is - gfx composites with px_over, src + dst x (1 -
 * a), so a straight-alpha white (0xAAFFFFFF) overflows into the next
 * channel at every soft edge and draws it dark (the bar's dim, fringed
 * icons on the dark theme, the stop square's dark ring on the light one:
 * fixed 29 December 2026). The bar draws these as shapes in the theme's
 * ink (ui.c's icon template: only the alpha is read there), at exactly
 * the size they are made at, so they follow dark, light, high contrast,
 * disabled and the accent's face (Music does the same, Kovalen's
 * user/programs/music/art.c).
 */
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "video.h"
#include "ui.h"
#include "gfx/system.h"

enum shape_kind { S_POLY, S_DISC, S_RRECT, S_ARC };

struct shape {
    uint8_t kind;
    bool    cut;                        /* takes away instead of adding      */
    uint8_t n;                          /* S_POLY: corners (3..6), clockwise  */
    float   v[12];                      /* POLY: x0 y0 x1 y1 ...; DISC: cx cy r;
                                           RRECT: x0 y0 x1 y1 radius;
                                           ARC: cx cy r0 r1 from to (degrees,
                                           0 = right, clockwise on screen)    */
};

#define SHAPES_MAX 8
struct icon_def {
    uint8_t      count;
    struct shape s[SHAPES_MAX];
};

#define POLY3(a, b, c, d, e, f)          { S_POLY, false, 3, { a, b, c, d, e, f } }
#define POLY4(a, b, c, d, e, f, g, h)    { S_POLY, false, 4, { a, b, c, d, e, f, g, h } }
#define CUT4(a, b, c, d, e, f, g, h)     { S_POLY, true, 4, { a, b, c, d, e, f, g, h } }
#define RECT(x0, y0, x1, y1, r)          { S_RRECT, false, 0, { x0, y0, x1, y1, r } }
#define CUTRECT(x0, y0, x1, y1, r)       { S_RRECT, true, 0, { x0, y0, x1, y1, r } }
#define DISC(x, y, r)                    { S_DISC, false, 0, { x, y, r } }
#define CUTDISC(x, y, r)                 { S_DISC, true, 0, { x, y, r } }
#define ARC(x, y, r0, r1, a, b)          { S_ARC, false, 0, { x, y, r0, r1, a, b } }

/* The speaker: a box and a cone. */
#define SPEAKER RECT(0.10f, 0.38f, 0.26f, 0.62f, 0.02f), \
                POLY4(0.24f, 0.38f, 0.48f, 0.18f, 0.48f, 0.82f, 0.24f, 0.62f)

static const struct icon_def defs[ICON_COUNT] = {
    [ICON_PLAY]  = { 1, { POLY3(0.28f, 0.16f, 0.84f, 0.50f, 0.28f, 0.84f) } },
    [ICON_PAUSE] = { 2, { RECT(0.24f, 0.18f, 0.42f, 0.82f, 0.04f),
                          RECT(0.58f, 0.18f, 0.76f, 0.82f, 0.04f) } },
    [ICON_PREVIOUS] = { 2, { RECT(0.18f, 0.20f, 0.30f, 0.80f, 0.03f),
                             POLY3(0.82f, 0.20f, 0.82f, 0.80f, 0.32f, 0.50f) } },
    [ICON_NEXT]  = { 2, { POLY3(0.18f, 0.20f, 0.68f, 0.50f, 0.18f, 0.80f),
                          RECT(0.70f, 0.20f, 0.82f, 0.80f, 0.03f) } },
    [ICON_VOLUME] = { 4, { SPEAKER, ARC(0.48f, 0.50f, 0.14f, 0.21f, -50, 50),
                           ARC(0.48f, 0.50f, 0.29f, 0.36f, -55, 55) } },
    [ICON_VOLUME_LOW] = { 3, { SPEAKER, ARC(0.48f, 0.50f, 0.14f, 0.21f, -50, 50) } },
    [ICON_MUTED] = { 4, { SPEAKER,
                          POLY4(0.58f, 0.36f, 0.63f, 0.31f, 0.90f, 0.64f, 0.85f, 0.69f),
                          POLY4(0.58f, 0.64f, 0.85f, 0.31f, 0.90f, 0.36f, 0.63f, 0.69f) } },
    /* a caption box: an outline with two lines of text in it */
    [ICON_SUBTITLES] = { 4, { RECT(0.08f, 0.20f, 0.92f, 0.80f, 0.12f),
                              CUTRECT(0.15f, 0.27f, 0.85f, 0.73f, 0.07f),
                              RECT(0.24f, 0.46f, 0.64f, 0.54f, 0.03f),
                              RECT(0.24f, 0.60f, 0.76f, 0.68f, 0.03f) } },
    /* sound tracks: five bars of a level meter */
    [ICON_AUDIO] = { 5, { RECT(0.14f, 0.42f, 0.22f, 0.58f, 0.03f),
                          RECT(0.30f, 0.28f, 0.38f, 0.72f, 0.03f),
                          RECT(0.46f, 0.14f, 0.54f, 0.86f, 0.03f),
                          RECT(0.62f, 0.32f, 0.70f, 0.68f, 0.03f),
                          RECT(0.78f, 0.44f, 0.86f, 0.56f, 0.03f) } },
    /* full screen: four corners pointing out */
    [ICON_FULL_SCREEN] = { 8, { RECT(0.12f, 0.12f, 0.40f, 0.20f, 0.02f),
                                RECT(0.12f, 0.12f, 0.20f, 0.40f, 0.02f),
                                RECT(0.60f, 0.12f, 0.88f, 0.20f, 0.02f),
                                RECT(0.80f, 0.12f, 0.88f, 0.40f, 0.02f),
                                RECT(0.12f, 0.80f, 0.40f, 0.88f, 0.02f),
                                RECT(0.12f, 0.60f, 0.20f, 0.88f, 0.02f),
                                RECT(0.60f, 0.80f, 0.88f, 0.88f, 0.02f),
                                RECT(0.80f, 0.60f, 0.88f, 0.88f, 0.02f) } },
    /* back to the window: the corners pointing in */
    [ICON_WINDOWED] = { 8, { RECT(0.14f, 0.32f, 0.40f, 0.40f, 0.02f),
                             RECT(0.32f, 0.14f, 0.40f, 0.40f, 0.02f),
                             RECT(0.60f, 0.32f, 0.86f, 0.40f, 0.02f),
                             RECT(0.60f, 0.14f, 0.68f, 0.40f, 0.02f),
                             RECT(0.14f, 0.60f, 0.40f, 0.68f, 0.02f),
                             RECT(0.32f, 0.60f, 0.40f, 0.86f, 0.02f),
                             RECT(0.60f, 0.60f, 0.86f, 0.68f, 0.02f),
                             RECT(0.60f, 0.60f, 0.68f, 0.86f, 0.02f) } },
    [ICON_MORE]  = { 3, { DISC(0.22f, 0.50f, 0.075f), DISC(0.50f, 0.50f, 0.075f),
                          DISC(0.78f, 0.50f, 0.075f) } },
    /* the folder's videos: three lines and a small play mark */
    [ICON_PLAYLIST] = { 4, { RECT(0.12f, 0.22f, 0.70f, 0.30f, 0.03f),
                             RECT(0.12f, 0.42f, 0.70f, 0.50f, 0.03f),
                             RECT(0.12f, 0.62f, 0.46f, 0.70f, 0.03f),
                             POLY3(0.58f, 0.58f, 0.88f, 0.71f, 0.58f, 0.84f) } },
    /* a strip of film: a frame with holes along both edges */
    [ICON_FILM]  = { 8, { RECT(0.14f, 0.10f, 0.86f, 0.90f, 0.08f),
                          CUTRECT(0.30f, 0.18f, 0.70f, 0.82f, 0.03f),
                          CUTRECT(0.19f, 0.20f, 0.25f, 0.30f, 0.01f),
                          CUTRECT(0.19f, 0.45f, 0.25f, 0.55f, 0.01f),
                          CUTRECT(0.19f, 0.70f, 0.25f, 0.80f, 0.01f),
                          CUTRECT(0.75f, 0.20f, 0.81f, 0.30f, 0.01f),
                          CUTRECT(0.75f, 0.45f, 0.81f, 0.55f, 0.01f),
                          CUTRECT(0.75f, 0.70f, 0.81f, 0.80f, 0.01f) } },
    [ICON_STOP]  = { 1, { RECT(0.24f, 0.24f, 0.76f, 0.76f, 0.06f) } },
    /* open: a folder outline with an arrow coming up out of it */
    [ICON_OPEN]  = { 5, { RECT(0.08f, 0.30f, 0.92f, 0.82f, 0.06f),
                          CUTRECT(0.15f, 0.37f, 0.85f, 0.75f, 0.03f),
                          RECT(0.08f, 0.20f, 0.42f, 0.34f, 0.04f),
                          POLY3(0.50f, 0.42f, 0.64f, 0.58f, 0.36f, 0.58f),
                          RECT(0.45f, 0.56f, 0.55f, 0.68f, 0.01f) } },
    /* save the picture: a camera, its body, the bump and the lens */
    [ICON_SNAPSHOT] = { 5, { RECT(0.08f, 0.28f, 0.92f, 0.82f, 0.10f),
                             CUTRECT(0.15f, 0.35f, 0.85f, 0.75f, 0.06f),
                             POLY4(0.33f, 0.29f, 0.40f, 0.17f, 0.60f, 0.17f, 0.67f, 0.29f),
                             DISC(0.50f, 0.55f, 0.18f), CUTDISC(0.50f, 0.55f, 0.11f) } },
    /* the equaliser: three sliders, each a line with its knob */
    [ICON_EQUALIZER] = { 6, { RECT(0.18f, 0.12f, 0.26f, 0.88f, 0.03f),
                              RECT(0.46f, 0.12f, 0.54f, 0.88f, 0.03f),
                              RECT(0.74f, 0.12f, 0.82f, 0.88f, 0.03f),
                              RECT(0.10f, 0.56f, 0.34f, 0.70f, 0.04f),
                              RECT(0.38f, 0.28f, 0.62f, 0.42f, 0.04f),
                              RECT(0.66f, 0.62f, 0.90f, 0.76f, 0.04f) } },
    /* a loop: most of a ring with an arrow head */
    [ICON_REPEAT] = { 2, { ARC(0.50f, 0.50f, 0.24f, 0.32f, -60, 220),
                           POLY3(0.62f, 0.10f, 0.86f, 0.24f, 0.60f, 0.38f) } },
};

static bool in_poly(const struct shape *s, float x, float y)
{
    for (int i = 0; i < s->n; i++) {
        int j = (i + 1) % s->n;
        float ax = s->v[2 * i], ay = s->v[2 * i + 1], bx = s->v[2 * j], by = s->v[2 * j + 1];
        if ((bx - ax) * (y - ay) - (by - ay) * (x - ax) < 0)
            return false;
    }
    return true;
}

static bool in_rrect(const struct shape *s, float x, float y)
{
    float x0 = s->v[0], y0 = s->v[1], x1 = s->v[2], y1 = s->v[3], r = s->v[4];
    if (x < x0 || x > x1 || y < y0 || y > y1)
        return false;
    float cx = x < x0 + r ? x0 + r : x > x1 - r ? x1 - r : x;
    float cy = y < y0 + r ? y0 + r : y > y1 - r ? y1 - r : y;
    float dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

static bool in_arc(const struct shape *s, float x, float y)
{
    float dx = x - s->v[0], dy = y - s->v[1];
    float d2 = dx * dx + dy * dy;
    if (d2 < s->v[2] * s->v[2] || d2 > s->v[3] * s->v[3])
        return false;
    float a = atan2f(dy, dx) * 57.29578f;          /* -180..180, clockwise */
    float from = s->v[4], to = s->v[5];
    while (a < from)
        a += 360;
    return a <= to;
}

static bool inside(const struct icon_def *d, float x, float y)
{
    bool in = false;
    for (int i = 0; i < d->count; i++) {
        const struct shape *s = &d->s[i];
        bool hit = false;
        switch (s->kind) {
        case S_POLY:  hit = in_poly(s, x, y); break;
        case S_DISC: {
            float dx = x - s->v[0], dy = y - s->v[1];
            hit = dx * dx + dy * dy <= s->v[2] * s->v[2];
            break;
        }
        case S_RRECT: hit = in_rrect(s, x, y); break;
        case S_ARC:   hit = in_arc(s, x, y); break;
        default:      break;
        }
        if (hit)
            in = !s->cut;
    }
    return in;
}

/* Hinting: a rectangle's edges moved to whole pixels at `size`, at least
 * one pixel wide, so a bar or an outline's stroke is solid ink instead of
 * two half-covered grey columns (a 0.08-wide bar is 1.44 pixels at 18:
 * never one full pixel unhinted). Rounded corners, discs, arcs and
 * slanted edges stay soft. */
static void hint(const struct icon_def *from, struct icon_def *to, int32_t size)
{
    *to = *from;
    for (int i = 0; i < to->count; i++) {
        struct shape *s = &to->s[i];
        if (s->kind != S_RRECT)
            continue;
        for (int axis = 0; axis < 2; axis++) {
            float a = s->v[axis] * (float)size, b = s->v[axis + 2] * (float)size;
            float ra = floorf(a + 0.5f), rb = floorf(b + 0.5f);
            if (rb - ra < 1.0f) {           /* thinner than a pixel: one, centred */
                ra = floorf((a + b) / 2);
                rb = ra + 1.0f;
            }
            s->v[axis] = ra / (float)size;
            s->v[axis + 2] = rb / (float)size;
        }
    }
}

int icon_render(enum icon which, int32_t size, struct gfx_surface *out)
{
    if ((unsigned)which >= ICON_COUNT || size < 1 || size > ICON_SIZE_MAX)
        return -EINVAL;
    if (out->pixels != NULL && (out->width != size || out->height != size))
        gfx_surface_free(out);
    if (out->pixels == NULL && gfx_surface_alloc(out, size, size) < 0)
        return -ENOMEM;
    struct icon_def hinted;
    hint(&defs[which], &hinted, size);
    const struct icon_def *d = &hinted;
    for (int32_t py = 0; py < size; py++)
        for (int32_t px = 0; px < size; px++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    hits += inside(d, (px + (sx + 0.5f) / 4) / size, (py + (sy + 0.5f) / 4) / size);
            uint32_t a = (uint32_t)(hits * 255 / 16);
            out->pixels[py * out->stride + px] = a << 24 | a << 16 | a << 8 | a;
        }
    return 0;
}

/* Made once per icon and size; a new size (the person's scale changed)
 * makes it again. */
static struct gfx_surface kept[ICON_COUNT];
static uint64_t kept_version;

const struct gfx_surface *icon_picture(enum icon which, int32_t pixels)
{
    if ((unsigned)which >= ICON_COUNT)
        return NULL;
    if (pixels < 8)
        pixels = 8;
    if (pixels > ICON_SIZE_MAX)
        pixels = ICON_SIZE_MAX;
    struct gfx_surface *s = &kept[which];
    if (s->pixels == NULL || s->width != pixels) {
        if (icon_render(which, pixels, s) < 0)
            return NULL;                /* without memory: no icon, the name stays */
        kept_version++;
    }
    return s;
}

uint64_t icons_version(void)
{
    return kept_version;
}

void icons_free(void)
{
    for (int i = 0; i < ICON_COUNT; i++)
        if (kept[i].pixels != NULL)
            gfx_surface_free(&kept[i]);
}
