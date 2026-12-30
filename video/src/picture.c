/*
 * picture.c - the picture element: the film's frame in the window, its
 * subtitles and the short messages over it.
 *
 * kui calls the painter for whatever part of the element it redraws:
 * every frame while a film plays (the version changes with each new
 * picture), and parts of it when something over it changes (a button
 * under the pointer, the controls fading in). So the expensive work is
 * done once per picture, not once per call: the frame is scaled by
 * libswscale - and turned, for a phone's upright video - into `shown`, a
 * buffer of exactly the size it is shown at; each call then copies the
 * rows kui asked for (its clip) and fills what is left of the asked part
 * black. Nothing is ever drawn outside the clip, so the controls kui has
 * already drawn over the picture stay as they are.
 *
 * On top, in this order: text subtitles (the person's size; outlined, or
 * on a dark box), picture subtitles (PGS, DVD: where the disc puts them,
 * scaled with the picture), the big play / pause sign for a moment after
 * Space or a double-click, a message at the top left (the volume, a seek, a
 * track...) and, when a film stopped before its end, why.
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "video.h"
#include "ui.h"
#include "gfx/system.h"
#include "gfx/font.h"
#include "kovalen.h"

static struct scaler scaler;
static struct gfx_surface shown;        /* the picture as shown: pw x ph   */
static struct gfx_surface turned;       /* scaled before turning (90, 270) */
static struct {
    const AVFrame *frame;
    double  pts;
    int     serial;
    int32_t pw, ph;
    int     rotation, flags;
    bool    valid;
} made;
static struct gfx_surface big[2];       /* the flash's play and pause signs */
static struct gfx_surface audio_sign;   /* the sound-only page's sign      */
/* The window test's probe: a pixel of the picture, as painted, in the
 * window's pixels (full screen: the screen's). */
static struct { bool wanted, done; int32_t x, y; uint32_t rgb; } probe;

void picture_probe_request(void)
{
    probe.wanted = true;
    probe.done = false;
    picture_changed();
}

bool picture_probe_result(int32_t *x, int32_t *y, uint32_t *rgb)
{
    if (!probe.done)
        return false;
    *x = probe.x;
    *y = probe.y;
    *rgb = probe.rgb;
    return true;
}

/* Right of the middle along the middle row: the first pixel not black
 * (rgb 0: none - the test fails). Only when the whole row was drawn. */
static void take_probe(const struct gfx_surface *s, struct gfx_rect r)
{
    int32_t y = r.y + r.h / 2;
    if (y < s->clip.y || y >= s->clip.y + s->clip.h || r.x + r.w / 2 < s->clip.x ||
        r.x + r.w > s->clip.x + s->clip.w)
        return;
    probe.wanted = false;
    probe.done = true;
    probe.rgb = 0;
    for (int32_t x = r.x + r.w / 2; x < r.x + r.w; x++) {
        uint32_t px = s->pixels[(size_t)y * s->stride + x] & 0xFFFFFFu;
        if (px != 0) {
            probe.x = x;
            probe.y = y;
            probe.rgb = px;
            return;
        }
    }
}
static struct bitmap_cache bitmap_cache;

static void paint(void *user, struct gfx_surface *s, struct gfx_rect r,
                  const struct kui_theme *theme, uint32_t scale);
static struct kui_painter painter = { .paint = paint };

const struct kui_painter *picture_painter(void)
{
    return &painter;
}

void picture_changed(void)
{
    painter.version++;                  /* kui paints the element again */
}

void picture_forget(void)
{
    made.valid = false;
    made.frame = NULL;
    bitmap_cache_free(&bitmap_cache);
    painter.version++;
}

void pictures_free(void)
{
    if (shown.pixels != NULL)
        gfx_surface_free(&shown);
    if (turned.pixels != NULL)
        gfx_surface_free(&turned);
    for (int i = 0; i < 2; i++)
        if (big[i].pixels != NULL)
            gfx_surface_free(&big[i]);
    if (audio_sign.pixels != NULL)
        gfx_surface_free(&audio_sign);
    scaler_free(&scaler);
    bitmap_cache_free(&bitmap_cache);
    made.valid = false;
}

/* The picture's shape on the screen (width / height), as the file and the
 * person's choices make it: its pixels' shape, a forced aspect, turned. */
static double shape_of(const AVFrame *f, AVRational sar, enum aspect forced, int rotation)
{
    double aspect;
    switch (forced) {
    case ASPECT_16_9: aspect = 16.0 / 9; break;
    case ASPECT_4_3:  aspect = 4.0 / 3; break;
    case ASPECT_21_9: aspect = 2.39; break;
    default: {
        AVRational s = f->sample_aspect_ratio.num > 0 ? f->sample_aspect_ratio : sar;
        aspect = f->height > 0 ? (double)f->width / f->height : 1.0;
        if (s.num > 0 && s.den > 0)
            aspect *= av_q2d(s);
        break;
    }
    }
    if (!(aspect > 0.05 && aspect < 20))
        aspect = 1.0;
    return rotation == 90 || rotation == 270 ? 1.0 / aspect : aspect;
}

/* Where the picture goes in an area of w x h (it may be larger: Fill
 * crops it, Original size can be). */
static void place(const AVFrame *f, AVRational sar, int32_t w, int32_t h, int32_t *x, int32_t *y,
                  int32_t *pw, int32_t *ph)
{
    int rotation = player_rotation();
    double aspect = shape_of(f, sar, player_aspect(), rotation);
    double fw, fh;
    switch (player_fit()) {
    case FIT_STRETCH:
        fw = w;
        fh = h;
        break;
    case FIT_FILL:
        fw = w;
        fh = w / aspect;
        if (fh < h) {
            fh = h;
            fw = h * aspect;
        }
        break;
    case FIT_ORIGINAL: {
        bool side = rotation == 90 || rotation == 270;
        fh = side ? f->width : f->height;
        fw = fh * aspect;
        break;
    }
    default:
        fw = w;
        fh = w / aspect;
        if (fh > h) {
            fh = h;
            fw = h * aspect;
        }
        break;
    }
    /* bounded: a buffer of at most 64 M pixels (8K by 8K), at least 1 */
    if (fw > 8192)
        fw = 8192;
    if (fh > 8192)
        fh = 8192;
    *pw = fw < 1 ? 1 : (int32_t)lrint(fw);
    *ph = fh < 1 ? 1 : (int32_t)lrint(fh);
    *x = (w - *pw) / 2;
    *y = (h - *ph) / 2;
}

/* src (w x h) turned by `rotation` into dst (h x w for 90 and 270). */
static void turn(const struct gfx_surface *src, struct gfx_surface *dst, int rotation)
{
    int32_t w = src->width, h = src->height;
    for (int32_t y = 0; y < h; y++) {
        const uint32_t *row = src->pixels + (size_t)y * src->stride;
        for (int32_t x = 0; x < w; x++) {
            int32_t dx, dy;
            if (rotation == 90) {
                dx = h - 1 - y;
                dy = x;
            } else if (rotation == 270) {
                dx = y;
                dy = w - 1 - x;
            } else {                    /* 180 */
                dx = w - 1 - x;
                dy = h - 1 - y;
            }
            dst->pixels[(size_t)dy * dst->stride + dx] = row[x];
        }
    }
}

static int surface_of(struct gfx_surface *s, int32_t w, int32_t h)
{
    if (s->pixels != NULL && s->width == w && s->height == h)
        return 0;
    if (s->pixels != NULL)
        gfx_surface_free(s);
    return gfx_surface_alloc(s, w, h);
}

/* `shown` holds picture p at pw x ph: made again only when something it
 * depends on changed. False when it can't be (no memory, the scaler). */
static bool make_shown(const struct picture *p, int32_t pw, int32_t ph)
{
    int rotation = player_rotation();
    int flags = scaler_flags_for(player_scaler());
    if (flags <= 0)
        flags = SWS_BILINEAR;
    /* Only what the scaled picture is made from counts: a message, the
     * flash or the controls coming and going (picture_changed) repaint
     * the element but copy from `shown` as it is (AUDIT.md, A3). */
    if (made.valid && made.frame == p->frame && made.pts == p->pts && made.serial == p->serial &&
        made.pw == pw && made.ph == ph && made.rotation == rotation && made.flags == flags)
        return true;
    made.valid = false;
    if (scaler.flags != flags) {
        scaler_free(&scaler);           /* a new filter: a new context */
        scaler.flags = flags;
    }
    if (surface_of(&shown, pw, ph) < 0)
        return false;
    int err;
    if (rotation == 0) {
        err = scale_into(&scaler, p->frame, shown.pixels, shown.stride, pw, ph);
    } else {
        bool side = rotation == 90 || rotation == 270;
        int32_t sw = side ? ph : pw, sh = side ? pw : ph;
        if (surface_of(&turned, sw, sh) < 0)
            return false;
        err = scale_into(&scaler, p->frame, turned.pixels, turned.stride, sw, sh);
        if (err >= 0)
            turn(&turned, &shown, rotation);
    }
    if (err < 0)
        return false;
    made.frame = p->frame;
    made.pts = p->pts;
    made.serial = p->serial;
    made.pw = pw;
    made.ph = ph;
    made.rotation = rotation;
    made.flags = flags;
    made.valid = true;
    return true;
}

/* Black over `a` except where the picture is (both in the surface). */
static void black_around(struct gfx_surface *s, struct gfx_rect a, struct gfx_rect pic)
{
    uint32_t black = gfx_rgb(0, 0, 0);
    struct gfx_rect in = gfx_rect_intersect(a, pic);
    if (gfx_rect_empty(in)) {
        gfx_fill_rect(s, a, black);
        return;
    }
    gfx_fill_rect(s, gfx_rect_make(a.x, a.y, a.w, in.y - a.y), black);
    gfx_fill_rect(s, gfx_rect_make(a.x, in.y + in.h, a.w, a.y + a.h - in.y - in.h), black);
    gfx_fill_rect(s, gfx_rect_make(a.x, in.y, in.x - a.x, in.h), black);
    gfx_fill_rect(s, gfx_rect_make(in.x + in.w, in.y, a.x + a.w - in.x - in.w, in.h), black);
}

/* A rounded dark pill with a line or two of text, at (x, y). */
static void message(struct gfx_surface *s, const struct gfx_font *f, int32_t x, int32_t y,
                    int32_t room, const char *line1, uint32_t color1, const char *line2,
                    uint32_t color2, uint32_t scale)
{
    int32_t pad = kui_scaled(12, scale);
    int32_t tw = gfx_text_width(f, line1);
    if (line2 != NULL && gfx_text_width(f, line2) > tw)
        tw = gfx_text_width(f, line2);
    if (tw > room - 2 * pad)
        tw = room - 2 * pad;
    if (tw <= 0)
        return;
    int32_t lines = line2 != NULL ? 2 : 1;
    int32_t h = lines * f->line_height + kui_scaled(8, scale) * (lines + 1);
    struct gfx_rect r = gfx_rect_make(x, y, tw + 2 * pad, h);
    gfx_fill_round_rect(s, r, kui_scaled(8, scale), gfx_rgba(0x10, 0x10, 0x10, 0xD8));
    int32_t ty = y + kui_scaled(8, scale);
    gfx_draw_text_fit(s, f, x + pad, ty, line1, tw, color1);
    if (line2 != NULL)
        gfx_draw_text_fit(s, f, x + pad, ty + f->line_height + kui_scaled(8, scale), line2, tw,
                          color2);
}

/* The big sign in the middle for a moment after play / pause. */
static void flash(struct gfx_surface *s, struct gfx_rect r, uint32_t scale)
{
    int32_t d = kui_scaled(84, scale);
    int32_t cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    gfx_fill_circle(s, (float)cx, (float)cy, d / 2.0f, gfx_rgba(0x10, 0x10, 0x10, 0xB0));
    /* Its own copy at its own size: the controls' icons (icon_picture)
     * are held by kui until their frame is painted, so this one must not
     * make them again at another size. */
    struct gfx_surface *icon = &big[ui_s.flash_paused];
    int32_t size = d / 2 > ICON_SIZE_MAX ? ICON_SIZE_MAX : d / 2;
    if ((icon->pixels == NULL || icon->width != size) &&
        icon_render(ui_s.flash_paused ? ICON_PAUSE : ICON_PLAY, size, icon) < 0)
        return;                         /* without memory: the circle alone */
    /* the icon's coverage as a mask, in white */
    static uint8_t mask[ICON_SIZE_MAX * ICON_SIZE_MAX];
    for (int32_t y = 0; y < icon->height; y++)
        for (int32_t x = 0; x < icon->width; x++)
            mask[y * icon->width + x] = (uint8_t)(icon->pixels[y * icon->stride + x] >> 24);
    gfx_fill_mask(s, cx - icon->width / 2, cy - icon->height / 2, mask, icon->width,
                  icon->height, icon->width, gfx_rgb(0xFF, 0xFF, 0xFF));
}

static void paint_nothing(struct gfx_surface *s, struct gfx_rect r, const struct kui_theme *theme,
                          uint32_t scale)
{
    /* Sound alone (or no picture yet): the window's colour, the sound's
     * sign and the file's name. */
    gfx_fill_rect(s, r, kui_theme_color(theme, KUI_C_WINDOW));
    if (!player_loaded())
        return;
    int32_t d = kui_scaled(72, scale);
    /* its own copy (as flash's): icon_picture's is the bar's, at its size */
    struct gfx_surface *sign = &audio_sign;
    int32_t size = d > ICON_SIZE_MAX ? ICON_SIZE_MAX : d;
    const struct gfx_surface *icon = (sign->pixels != NULL && sign->width == size) ||
                                     icon_render(ICON_AUDIO, size, sign) == 0 ? sign : NULL;
    struct engine *e = player_engine();
    bool waiting = e != NULL && e->video_index >= 0;   /* a picture is coming */
    if (icon != NULL && !waiting) {
        static uint8_t mask[ICON_SIZE_MAX * ICON_SIZE_MAX];
        for (int32_t y = 0; y < icon->height; y++)
            for (int32_t x = 0; x < icon->width; x++)
                mask[y * icon->width + x] = (uint8_t)(icon->pixels[y * icon->stride + x] >> 24);
        gfx_fill_mask(s, r.x + (r.w - d) / 2, r.y + r.h / 2 - d, mask, icon->width, icon->height,
                      icon->width, kui_theme_color(theme, KUI_C_TEXT_3));
        const struct gfx_font *f = kui_theme_font(theme, KUI_F_SUBTITLE, scale);
        gfx_draw_text_in(s, f, gfx_rect_make(r.x + 20, r.y + r.h / 2 + kui_scaled(12, scale),
                                             r.w - 40, f->line_height),
                         base_name(player_path()), GFX_ALIGN_CENTER,
                         kui_theme_color(theme, KUI_C_TEXT_2));
    }
}

static void paint(void *user, struct gfx_surface *s, struct gfx_rect r,
                  const struct kui_theme *theme, uint32_t scale)
{
    (void)user;
    struct gfx_rect clip = s->clip;
    const struct picture *p = player_picture();
    struct engine *e = player_engine();
    int32_t x = 0, y = 0, pw = 0, ph = 0;
    if (p != NULL && p->frame != NULL && e != NULL) {
        place(p->frame, e->sar, r.w, r.h, &x, &y, &pw, &ph);
        x += r.x;
        y += r.y;
        struct gfx_rect pic = gfx_rect_make(x, y, pw, ph);
        if (make_shown(p, pw, ph)) {
            black_around(s, clip, pic);
            struct gfx_rect in = gfx_rect_intersect(clip, pic);
            for (int32_t row = 0; row < in.h; row++) {
                const uint32_t *from = shown.pixels + (size_t)(in.y - y + row) * shown.stride +
                                       (in.x - x);
                memcpy(s->pixels + (size_t)(in.y + row) * s->stride + in.x, from,
                       (size_t)in.w * 4);
            }
        } else {
            gfx_fill_rect(s, clip, gfx_rgb(0, 0, 0));   /* no memory: black, not old pixels */
        }
    } else {
        paint_nothing(s, r, theme, scale);
    }

    if (player_loaded()) {
        /* subtitles above the controls while they show over the picture
         * (full screen; in a window the bar is docked under it) */
        int32_t bottom = ui_s.full_screen && ui_bottom_bar_described()
                                             ? r.y + r.h - ui_controls_height(scale)
                                             - kui_scaled(16, scale)
                                             : r.y + r.h - r.h / 14;
        char text[VIDEO_TEXT_MAX];
        if (player_subtitle_text(text, sizeof text) > 0)
            draw_subtitle(s, r, bottom, text, player_subs_size(), player_subs_box());
        const struct bitmap_sub *b = player_bitmap_subtitle();
        if (b != NULL && pw > 0)
            draw_bitmap_subtitle(s, x, y, pw, ph, b, &bitmap_cache);
    }
    uint64_t now = uptime_ms();
    if (ui_s.flash_until > now)
        flash(s, r, scale);
    const struct gfx_font *f = kui_theme_font(theme, KUI_F_BODY, scale);
    int32_t m = kui_scaled(16, scale);
    if (ui_s.osd_until > now && ui_s.osd[0])
        message(s, f, r.x + m, r.y + m, r.w - 2 * m, ui_s.osd, gfx_rgb(0xF2, 0xF2, 0xF2), NULL, 0,
                scale);
    else if (player_loaded() && player_ended() && player_stopped()[0])
        message(s, f, r.x + m, r.y + m, r.w - 2 * m, player_stopped(), gfx_rgb(0xFF, 0x8A, 0x80),
                "Space: from the start; the arrows or the bar: try another place.",
                gfx_rgb(0xC8, 0xC8, 0xC8), scale);
    if (probe.wanted)
        take_probe(s, r);
}
