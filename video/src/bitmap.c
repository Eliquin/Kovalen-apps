/*
 * bitmap.c - picture subtitles (K340): PGS from Blu-ray discs and VobSub
 * from DVDs. FFmpeg's `pgssub` and `dvdsub` decoders hand each subtitle
 * over as paletted rectangles (AV_PIX_FMT_PAL8: one byte a pixel, and a
 * palette of 0xAARRGGBB) placed on a canvas - for PGS the film's frame
 * size, for a DVD usually 720 x 480 or 576. This file keeps them, finds
 * the one on screen at a time, and draws it scaled over the picture.
 *
 * WHAT IS KEPT. A subtitle is copied out of FFmpeg's AVSubtitle (its
 * pixels tightly packed, its palette whole) and checked like any input
 * from a file: a rectangle must lie on its canvas and be at most
 * 4096 x 4096, a subtitle at most VIDEO_BITMAP_PIXELS pixels, and the
 * list at most VIDEO_BITMAPS_MAX subtitles and VIDEO_BITMAP_BYTES bytes
 * (the oldest go first: they are long past). Indices past the palette's
 * colours are transparent.
 *
 * WHEN. PGS gives no end time: a subtitle lasts until the next display
 * set, often an empty one that clears the screen. A DVD subtitle may give
 * one, or not. So each new subtitle ends every earlier one at its own
 * start (both formats show one subtitle at a time), an empty one only
 * does that, and one without an end and without a successor stops after
 * BITMAP_OPEN_MAX_S.
 *
 * DRAWING. The canvas is mapped onto the picture as it is shown (scaled,
 * between its black bars). Each rectangle is scaled once per subtitle and
 * picture size into premultiplied colours, bilinear (a DVD's 720 pixels
 * become 1920 on the Legion: pixel doubling would look blocky), kept in a
 * cache, and blended over each frame - a few hundred thousand pixels at
 * most, only while one is shown.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "video.h"

#define BITMAP_OPEN_MAX_S   30.0        /* no end, no successor: this long  */
#define BITMAP_RECT_MAX     4096        /* a rectangle's width or height    */
#define BITMAP_CANVAS_MAX   8192
#define BITMAP_CACHE_MAX    (16u << 20) /* scaled pixels kept, at most      */

/* ------------------------------------------------------------ one subtitle */

void bitmap_sub_free(struct bitmap_sub *b)
{
    for (uint32_t i = 0; i < b->count && i < VIDEO_BITMAP_RECTS; i++)
        free(b->rects[i].pixels);
    memset(b, 0, sizeof *b);
}

static size_t sub_bytes(const struct bitmap_sub *b)
{
    size_t n = sizeof *b;
    for (uint32_t i = 0; i < b->count; i++)
        n += (size_t)b->rects[i].w * (size_t)b->rects[i].h;
    return n;
}

int bitmap_from_avsub(const AVSubtitle *s, int canvas_w, int canvas_h, int video_w, int video_h,
                      double start, double end, struct bitmap_sub *out)
{
    memset(out, 0, sizeof *out);
    out->start = start;
    out->end = end;
    /* The canvas: the decoder's, else the film's picture. */
    if (canvas_w <= 0 || canvas_h <= 0 || canvas_w > BITMAP_CANVAS_MAX ||
        canvas_h > BITMAP_CANVAS_MAX) {
        canvas_w = video_w;
        canvas_h = video_h;
    }
    if (canvas_w <= 0 || canvas_h <= 0 || canvas_w > BITMAP_CANVAS_MAX ||
        canvas_h > BITMAP_CANVAS_MAX)
        return -1;                                  /* nowhere to put it */
    out->canvas_w = canvas_w;
    out->canvas_h = canvas_h;
    size_t pixels = 0;
    for (unsigned i = 0; i < s->num_rects; i++) {
        const AVSubtitleRect *r = s->rects[i];
        if (r == NULL || r->type != SUBTITLE_BITMAP)
            continue;
        if (out->count == VIDEO_BITMAP_RECTS)
            break;                                  /* the rest are left out */
        if (r->w <= 0 || r->h <= 0 || r->w > BITMAP_RECT_MAX || r->h > BITMAP_RECT_MAX ||
            r->x < 0 || r->y < 0 || r->x > canvas_w - r->w || r->y > canvas_h - r->h ||
            r->data[0] == NULL || r->data[1] == NULL || r->linesize[0] < r->w ||
            r->nb_colors <= 0 || r->nb_colors > 256)
            continue;                               /* off its canvas, or nonsense */
        size_t n = (size_t)r->w * (size_t)r->h;
        if (pixels + n > VIDEO_BITMAP_PIXELS)
            break;
        struct bitmap_rect *d = &out->rects[out->count];
        d->pixels = malloc(n);
        if (d->pixels == NULL) {
            bitmap_sub_free(out);
            return -1;
        }
        d->x = r->x;
        d->y = r->y;
        d->w = r->w;
        d->h = r->h;
        for (int y = 0; y < r->h; y++)
            memcpy(d->pixels + (size_t)y * r->w, r->data[0] + (size_t)y * r->linesize[0],
                   (size_t)r->w);
        memset(d->palette, 0, sizeof d->palette);  /* past nb_colors: transparent */
        memcpy(d->palette, r->data[1], (size_t)r->nb_colors * 4);
        pixels += n;
        out->count++;
    }
    return (int)out->count;
}

int bitmap_sub_copy(struct bitmap_sub *dst, const struct bitmap_sub *src)
{
    bitmap_sub_free(dst);
    *dst = *src;
    for (uint32_t i = 0; i < src->count; i++) {
        size_t n = (size_t)src->rects[i].w * (size_t)src->rects[i].h;
        dst->rects[i].pixels = malloc(n);
        if (dst->rects[i].pixels == NULL) {
            dst->count = i;
            bitmap_sub_free(dst);
            return -1;
        }
        memcpy(dst->rects[i].pixels, src->rects[i].pixels, n);
    }
    return 0;
}

/* ---------------------------------------------------------------- the list */

void bitmap_list_clear(struct bitmap_list *l)
{
    for (size_t i = 0; i < l->count; i++)
        bitmap_sub_free(&l->items[i]);
    l->count = 0;
    l->bytes = 0;
}

void bitmap_list_free(struct bitmap_list *l)
{
    bitmap_list_clear(l);
    free(l->items);
    l->items = NULL;
    l->capacity = 0;
}

static void drop_oldest(struct bitmap_list *l)
{
    l->bytes -= sub_bytes(&l->items[0]);
    bitmap_sub_free(&l->items[0]);
    memmove(l->items, l->items + 1, (l->count - 1) * sizeof *l->items);
    l->count--;
}

bool bitmap_list_add(struct bitmap_list *l, struct bitmap_sub *b)
{
    /* One at a time: the new one ends every earlier one at its start. */
    for (size_t i = 0; i < l->count; i++) {
        struct bitmap_sub *o = &l->items[i];
        if (o->start < b->start && (isnan(o->end) || o->end > b->start))
            o->end = b->start;
    }
    if (b->count == 0) {                            /* a clearing one: that's all */
        bitmap_sub_free(b);
        return true;
    }
    size_t bytes = sub_bytes(b);
    while (l->count > 0 && (l->count >= VIDEO_BITMAPS_MAX || l->bytes + bytes > VIDEO_BITMAP_BYTES))
        drop_oldest(l);
    if (bytes > VIDEO_BITMAP_BYTES) {
        bitmap_sub_free(b);
        return false;
    }
    if (l->count == l->capacity) {
        size_t capacity = l->capacity == 0 ? 8 : l->capacity * 2;
        struct bitmap_sub *items = realloc(l->items, capacity * sizeof *items);
        if (items == NULL) {
            bitmap_sub_free(b);
            return false;
        }
        l->items = items;
        l->capacity = capacity;
    }
    b->id = ++l->next_id;
    l->items[l->count++] = *b;                      /* the list owns its pixels now */
    l->bytes += bytes;
    memset(b, 0, sizeof *b);
    return true;
}

const struct bitmap_sub *bitmap_list_at(const struct bitmap_list *l, double t)
{
    /* The latest that has begun and not ended. */
    for (size_t i = l->count; i-- > 0;) {
        const struct bitmap_sub *b = &l->items[i];
        double end = isnan(b->end) ? b->start + BITMAP_OPEN_MAX_S : b->end;
        if (b->start <= t && t < end)
            return b;
    }
    return NULL;
}

/* ------------------------------------------------------------------ drawing */

void bitmap_cache_free(struct bitmap_cache *c)
{
    for (int i = 0; i < VIDEO_BITMAP_RECTS; i++)
        free(c->scaled[i]);
    memset(c, 0, sizeof *c);
}

/* A palette entry premultiplied by its alpha: 0xAARRGGBB, the colours
 * already times alpha / 255. */
static uint32_t premultiply(uint32_t argb)
{
    uint32_t a = argb >> 24;
    uint32_t r = ((argb >> 16) & 0xFF) * a / 255, g = ((argb >> 8) & 0xFF) * a / 255,
             b = (argb & 0xFF) * a / 255;
    return a << 24 | r << 16 | g << 8 | b;
}

/* The source pixel (premultiplied), transparent outside the rectangle:
 * so its edges fade like the inside does when it is scaled. */
static uint32_t source_at(const struct bitmap_rect *r, const uint32_t *pal, int x, int y)
{
    if (x < 0 || y < 0 || x >= r->w || y >= r->h)
        return 0;
    return pal[r->pixels[(size_t)y * r->w + x]];
}

static uint32_t mix(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t fx, uint32_t fy)
{
    /* fx, fy in 1/256; four channels at once is not worth the risk here. */
    uint32_t out = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        uint32_t ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF, cc = (c >> sh) & 0xFF,
                 cd = (d >> sh) & 0xFF;
        uint32_t top = ca * (256 - fx) + cb * fx, bottom = cc * (256 - fx) + cd * fx;
        uint32_t v = (top * (256 - fy) + bottom * fy + 32768) >> 16;
        out |= (v > 255 ? 255 : v) << sh;
    }
    return out;
}

/* Scale every rectangle of `b` for a picture of pw x ph into the cache. */
static bool cache_build(struct bitmap_cache *c, const struct bitmap_sub *b, int32_t pw,
                        int32_t ph)
{
    bitmap_cache_free(c);
    double sx = (double)pw / b->canvas_w, sy = (double)ph / b->canvas_h;
    size_t total = 0;
    for (uint32_t i = 0; i < b->count; i++) {
        const struct bitmap_rect *r = &b->rects[i];
        int32_t x0 = (int32_t)floor(r->x * sx), y0 = (int32_t)floor(r->y * sy);
        int32_t x1 = (int32_t)ceil((r->x + r->w) * sx), y1 = (int32_t)ceil((r->y + r->h) * sy);
        if (x1 > pw)
            x1 = pw;
        if (y1 > ph)
            y1 = ph;
        int32_t w = x1 - x0, h = y1 - y0;
        if (w <= 0 || h <= 0)
            continue;
        total += (size_t)w * (size_t)h;
        if (total > BITMAP_CACHE_MAX)
            break;                                  /* absurdly large: not drawn */
        uint32_t *out = malloc((size_t)w * (size_t)h * 4);
        if (out == NULL) {
            bitmap_cache_free(c);
            return false;
        }
        uint32_t pal[256];
        for (int k = 0; k < 256; k++)
            pal[k] = premultiply(r->palette[k]);
        for (int32_t y = 0; y < h; y++) {
            /* The source point under this pixel's centre, in the rectangle. */
            double v = (y0 + y + 0.5) / sy - 0.5 - r->y;
            int iy = (int)floor(v);
            uint32_t fy = (uint32_t)lrint((v - iy) * 256);
            for (int32_t x = 0; x < w; x++) {
                double u = (x0 + x + 0.5) / sx - 0.5 - r->x;
                int ix = (int)floor(u);
                uint32_t fx = (uint32_t)lrint((u - ix) * 256);
                out[(size_t)y * w + x] = mix(source_at(r, pal, ix, iy),
                                             source_at(r, pal, ix + 1, iy),
                                             source_at(r, pal, ix, iy + 1),
                                             source_at(r, pal, ix + 1, iy + 1), fx, fy);
            }
        }
        c->scaled[c->count] = out;
        c->place[c->count] = gfx_rect_make(x0, y0, w, h);
        c->count++;
    }
    c->id = b->id;
    c->pw = pw;
    c->ph = ph;
    c->valid = true;
    return true;
}

void draw_bitmap_subtitle(struct gfx_surface *s, int32_t px, int32_t py, int32_t pw, int32_t ph,
                          const struct bitmap_sub *b, struct bitmap_cache *c)
{
    if (b == NULL || b->count == 0 || pw <= 0 || ph <= 0 || b->canvas_w <= 0 ||
        b->canvas_h <= 0)
        return;
    if (!c->valid || c->id != b->id || c->pw != pw || c->ph != ph)
        if (!cache_build(c, b, pw, ph))
            return;
    for (uint32_t i = 0; i < c->count; i++) {
        struct gfx_rect r = c->place[i];
        for (int32_t y = 0; y < r.h; y++) {
            int32_t dy = py + r.y + y;
            if (dy < s->clip.y || dy >= s->clip.y + s->clip.h)
                continue;               /* the surface's clip: kui's area */
            const uint32_t *src = c->scaled[i] + (size_t)y * r.w;
            uint32_t *dst = s->pixels + (size_t)dy * s->stride;
            for (int32_t x = 0; x < r.w; x++) {
                int32_t dx = px + r.x + x;
                uint32_t p = src[x], a = p >> 24;
                if (a == 0 || dx < s->clip.x || dx >= s->clip.x + s->clip.w)
                    continue;
                if (a == 255) {
                    dst[dx] = p & 0xFFFFFF;
                    continue;
                }
                uint32_t d = dst[dx], keep = 255 - a;
                uint32_t rr = ((p >> 16) & 0xFF) + ((d >> 16) & 0xFF) * keep / 255;
                uint32_t gg = ((p >> 8) & 0xFF) + ((d >> 8) & 0xFF) * keep / 255;
                uint32_t bb = (p & 0xFF) + (d & 0xFF) * keep / 255;
                dst[dx] = (rr > 255 ? 255 : rr) << 16 | (gg > 255 ? 255 : gg) << 8 |
                          (bb > 255 ? 255 : bb);
            }
        }
    }
}
