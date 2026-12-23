/*
 * view.c - the picture's scaling and the subtitles' text (picture.c puts
 * them in the window).
 *
 * THE PICTURE: libswscale converts the decoded picture (yuv420p,
 * yuv420p10, nv12...) to the window's pixels (B, G, R, X: BGR0) and
 * scales it in one pass, into the buffer picture.c keeps for the picture
 * shown (made once per new picture; kui's redraws of the controls over it
 * copy from there and never scale again). Its shape is kept (the pixels' own shape too: DVDs and
 * some TV recordings have non-square pixels); what is left of the window
 * is black.
 *
 * The scaler is chosen by its SWS_* flag (settings: [video] scaler):
 * "bilinear" by default - at the screen's own size (1080p in full screen)
 * nothing is scaled and every filter costs the same; "fast" (libswscale's
 * fast bilinear) is cheaper when it does scale; video --bench measures
 * either.
 */
#include <math.h>
#include <string.h>

#include <libavutil/pixdesc.h>

#include "video.h"
#include "gfx/font.h"

int scaler_flags_for(const char *name)
{
    if (strcmp(name, "fast") == 0)
        return SWS_FAST_BILINEAR;
    if (strcmp(name, "bilinear") == 0)
        return SWS_BILINEAR;
    if (strcmp(name, "bicubic") == 0)
        return SWS_BICUBIC;
    if (strcmp(name, "point") == 0)
        return SWS_POINT;
    return -1;
}

void scaler_free(struct scaler *sc)
{
    sws_free_context(&sc->sws);
    av_frame_free(&sc->out);
}

void picture_fit(const AVFrame *f, AVRational stream_sar, int32_t w, int32_t h,
                 int32_t *x, int32_t *y, int32_t *pw, int32_t *ph)
{
    AVRational sar = f->sample_aspect_ratio.num > 0 ? f->sample_aspect_ratio : stream_sar;
    double aspect = f->height > 0 ? (double)f->width / f->height : 1.0;
    if (sar.num > 0 && sar.den > 0)
        aspect *= av_q2d(sar);
    if (aspect <= 0 || !isfinite(aspect))
        aspect = 1.0;
    int32_t fw = w, fh = (int32_t)lrint(w / aspect);
    if (fh > h) {
        fh = h;
        fw = (int32_t)lrint(h * aspect);
    }
    if (fw > w)
        fw = w;
    if (fw < 1)
        fw = 1;
    if (fh < 1)
        fh = 1;
    *pw = fw;
    *ph = fh;
    *x = (w - fw) / 2;
    *y = (h - fh) / 2;
}

int scale_into(struct scaler *sc, const AVFrame *src, uint32_t *dst, int32_t stride,
               int32_t pw, int32_t ph)
{
    if (sc->sws == NULL) {
        sc->sws = sws_alloc_context();
        if (sc->sws == NULL)
            return AVERROR(ENOMEM);
        sc->sws->flags = (unsigned)sc->flags;
        sc->sws->threads = 0;                   /* slices on every processor */
    }
    if (sc->out == NULL && (sc->out = av_frame_alloc()) == NULL)
        return AVERROR(ENOMEM);
    /* The window's pixels, described as a frame that owns nothing. */
    AVFrame *out = sc->out;
    out->format = AV_PIX_FMT_BGR0;
    out->width = pw;
    out->height = ph;
    out->data[0] = (uint8_t *)dst;
    out->linesize[0] = stride * 4;
    out->color_range = AVCOL_RANGE_JPEG;
    out->sample_aspect_ratio = (AVRational){ 1, 1 };
    return sws_scale_frame(sc->sws, out, src);
}

/* ------------------------------------------------------------ subtitles */

/* One line, outlined: the text in black at eight places around it, then
 * in white on top - it reads on any picture. */
static void outlined(struct gfx_surface *s, const struct gfx_font *font, int32_t x, int32_t y,
                     const char *text, size_t n, int32_t width)
{
    for (int dy = -width; dy <= width; dy += width)
        for (int dx = -width; dx <= width; dx += width)
            if (dx != 0 || dy != 0)
                gfx_draw_text_n(s, font, x + dx, y + dy, text, n, gfx_rgba(0, 0, 0, 0xE0));
    gfx_draw_text_n(s, font, x, y, text, n, gfx_rgb(0xFF, 0xFF, 0xFF));
}

/* Split `text` into the lines drawn: its own lines, each wrapped at word
 * edges to `width`. Returns the count. */
static int wrap_lines(const struct gfx_font *font, const char *text, int32_t width,
                      const char **starts, size_t *lengths, int max)
{
    int count = 0;
    const char *p = text;
    while (*p != '\0' && count < max) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && count < max) {
            size_t fit = len;
            if (gfx_text_width_n(font, p, len) > width) {
                /* The longest start that fits, cut at a space. */
                size_t lo = 1, hi = len;
                while (lo < hi) {
                    size_t mid = (lo + hi + 1) / 2;
                    if (gfx_text_width_n(font, p, mid) <= width)
                        lo = mid;
                    else
                        hi = mid - 1;
                }
                fit = lo;
                size_t space = fit;
                while (space > 0 && p[space] != ' ')
                    space--;
                if (space > 0)
                    fit = space;
                while (fit < len && (((unsigned char)p[fit] & 0xC0) == 0x80))
                    fit++;                          /* never inside a character */
            }
            starts[count] = p;
            lengths[count++] = fit;
            p += fit;
            len -= fit;
            while (len > 0 && *p == ' ') {
                p++;
                len--;
            }
        }
        p = eol ? eol + 1 : p + len;
    }
    return count;
}

void draw_subtitle(struct gfx_surface *s, struct gfx_rect area, int32_t bottom, const char *text,
                   int size_percent, bool box)
{
    /* Big enough to read from the sofa: 28 px from about 600 px high,
     * then the person's size (Settings: 75 % to 200 %). */
    int32_t base = area.h >= 600 ? 28 : 20;
    if (size_percent < 50 || size_percent > 300)
        size_percent = 100;
    int32_t px = base * size_percent / 100;
    if (px < 12)
        px = 12;
    if (px > 96)
        px = 96;
    const struct gfx_font *font = gfx_font_get(GFX_FONT_SANS_BOLD, px);
    int32_t outline = px >= 26 ? 2 : 1;
    const char *starts[8];
    size_t lengths[8];
    int lines = wrap_lines(font, text, area.w * 9 / 10, starts, lengths, 8);
    int32_t y = bottom - lines * font->line_height;
    for (int i = 0; i < lines; i++) {
        int32_t w = gfx_text_width_n(font, starts[i], lengths[i]);
        int32_t x = area.x + (area.w - w) / 2;
        if (box) {
            /* the line on a dark box (easier on a busy picture) */
            int32_t pad = font->line_height / 5 + 2;
            gfx_fill_rect(s, gfx_rect_make(x - pad, y, w + 2 * pad, font->line_height),
                          gfx_rgba(0, 0, 0, 0xB8));
            gfx_draw_text_n(s, font, x, y, starts[i], lengths[i], gfx_rgb(0xFF, 0xFF, 0xFF));
        } else {
            outlined(s, font, x, y, starts[i], lengths[i], outline);
        }
        y += font->line_height;
    }
}
