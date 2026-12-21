/*
 * stretch.c - playing sound faster or slower without changing its pitch
 * (the [ and ] keys: 0.5x to 2.0x), for the sound thread (engine.c).
 *
 * WSOLA, "waveform similarity overlap-add" (Verhelst and Roelands, 1993):
 * the output is built from overlapping windows of the input, STRETCH_N
 * frames long, laid STRETCH_HOP apart (half a window: Hann windows at 50%
 * overlap sum to exactly 1). To play at speed s, the windows are taken
 * from the input STRETCH_HOP * s apart instead - but each one is moved by
 * up to STRETCH_SEEK frames to where the input looks most like the
 * natural continuation of the window before (the frames that followed it
 * in the input), by normalised cross-correlation of the mono sum. So the
 * waves line up where windows overlap, voices keep their pitch, and no
 * phase clicks are heard. FFmpeg's atempo filter does the same; Kovalen's
 * FFmpeg is built without libavfilter (docs/MUSL.md 8.5 there), and this
 * is about 200 lines.
 *
 * Window 1024 frames (21 ms at 48 kHz), search +-192 (4 ms: covers voices'
 * pitch periods down to about 125 Hz at full strength; lower ones still
 * line up within a period). The cost is about 200 thousand multiply-adds
 * per 512 frames of output: measured on the build machine, 12 ms of one
 * core per second of sound at 2.0x (about 1%).
 *
 * Where the stretch starts, the output carries on from the input exactly
 * (the first window is primed with the input's own start, so there is no
 * fade-in: that first half window plays at the input's own pace), and
 * stretch_pull says which media time each block of output starts at; the
 * clock (engine.c) takes the speed from there, within half a window
 * (at most 11 ms at 2.0x) of the sound - far inside what a person can
 * see between picture and sound. The last fraction of a
 * window (about 25 ms) of a file's sound is not played at its very end
 * while stretching.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "video.h"

static float window_of[STRETCH_N];

static void make_window(void)
{
    if (window_of[STRETCH_N / 2] != 0)
        return;
    /* periodic Hann: w[i] + w[i + N/2] == 1 */
    for (int i = 0; i < STRETCH_N; i++)
        window_of[i] = (float)(0.5 - 0.5 * cos(2 * M_PI * i / STRETCH_N));
}

void stretch_reset(struct stretch *s)
{
    s->in_len = 0;
    s->pos = 0;
    s->prev = -1;
    s->in_pts = 0;
    memset(s->ola, 0, sizeof s->ola);
}

void stretch_free(struct stretch *s)
{
    free(s->in);
    s->in = NULL;
    s->in_cap = 0;
    stretch_reset(s);
}

int stretch_push(struct stretch *s, const int16_t *samples, int frames, double pts)
{
    if (frames <= 0)
        return 0;
    if (s->in_len == 0)
        s->in_pts = pts;                    /* the media time of in[0] */
    if (s->in_len + (size_t)frames > s->in_cap) {
        size_t cap = s->in_cap ? s->in_cap : 8192;
        while (cap < s->in_len + (size_t)frames)
            cap *= 2;
        if (cap > STRETCH_IN_MAX)
            return -1;                      /* pulled too slowly: a bug, not input */
        float *grown = realloc(s->in, cap * 2 * sizeof *grown);
        if (grown == NULL)
            return -1;
        s->in = grown;
        s->in_cap = cap;
    }
    float *to = s->in + s->in_len * 2;
    for (int i = 0; i < frames * 2; i++)
        to[i] = samples[i];
    s->in_len += (size_t)frames;
    return 0;
}

/* Normalised cross-correlation of the mono sums of the input at a and at
 * b over the half window that overlaps (every second frame: plenty for
 * lining up waves, half the cost). */
static double similarity(const struct stretch *s, long a, long b)
{
    const float *x = s->in + a * 2, *y = s->in + b * 2;
    double xy = 0, xx = 1e-9;
    for (int i = 0; i < STRETCH_HOP; i += 2) {
        double m = (double)x[2 * i] + x[2 * i + 1];
        double n = (double)y[2 * i] + y[2 * i + 1];
        xy += m * n;
        xx += m * m;
    }
    return xy / sqrt(xx);
}

/* Forget input no later window can use, so the buffer stays small. */
static void drop_used(struct stretch *s)
{
    /* (up to the last window's start, not past it: prev stays >= 0, and
     * prev < 0 means "no window yet") */
    long keep = (long)s->pos - STRETCH_SEEK;
    if (s->prev >= 0 && s->prev < keep)
        keep = s->prev;
    if (keep < 8192)
        return;
    memmove(s->in, s->in + keep * 2, (s->in_len - (size_t)keep) * 2 * sizeof *s->in);
    s->in_len -= (size_t)keep;
    s->pos -= keep;
    if (s->prev >= 0)
        s->prev -= keep;
    s->in_pts += (double)keep / VIDEO_RATE;
}

int stretch_pull(struct stretch *s, double speed, int16_t *out, int max_frames, double *pts)
{
    make_window();
    if (speed < STRETCH_SPEED_MIN)
        speed = STRETCH_SPEED_MIN;
    if (speed > STRETCH_SPEED_MAX)
        speed = STRETCH_SPEED_MAX;
    int made = 0;
    while (made + STRETCH_HOP <= max_frames) {
        long at = lround(s->pos);
        if ((size_t)(at + STRETCH_SEEK + STRETCH_N) > s->in_len)
            break;                          /* needs more input */
        long best = at;
        if (s->prev < 0) {
            /* The first window: the output so far is the input itself. */
            for (int i = 0; i < STRETCH_HOP; i++)
                for (int c = 0; c < 2; c++)
                    s->ola[i * 2 + c] = s->in[(at + i) * 2 + c] * window_of[i + STRETCH_HOP];
        } else {
            long natural = s->prev + STRETCH_HOP;
            long from = at - STRETCH_SEEK < 0 ? 0 : at - STRETCH_SEEK;
            double top = -INFINITY;
            for (long c = from; c <= at + STRETCH_SEEK; c++) {
                double v = similarity(s, c, natural);
                if (v > top) {
                    top = v;
                    best = c;
                }
            }
        }
        if (made == 0 && pts != NULL)       /* this block starts where the last left off */
            *pts = s->in_pts + (double)(s->prev < 0 ? best : s->prev + STRETCH_HOP) / VIDEO_RATE;
        for (int i = 0; i < STRETCH_N; i++)
            for (int c = 0; c < 2; c++)
                s->ola[i * 2 + c] += s->in[(best + i) * 2 + c] * window_of[i];
        for (int i = 0; i < STRETCH_HOP * 2; i++) {
            float v = s->ola[i];
            out[made * 2 + i] = (int16_t)(v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : lrintf(v));
        }
        memmove(s->ola, s->ola + STRETCH_HOP * 2, (STRETCH_N - STRETCH_HOP) * 2 * sizeof *s->ola);
        memset(s->ola + (STRETCH_N - STRETCH_HOP) * 2, 0, STRETCH_HOP * 2 * sizeof *s->ola);
        made += STRETCH_HOP;
        s->prev = best;
        s->pos += STRETCH_HOP * speed;
        drop_used(s);
    }
    return made;
}

double speed_map(const struct speed_anchor *a, int count, uint64_t frames)
{
    if (count <= 0)
        return 0;
    int i = count - 1;
    while (i > 0 && a[i].frame > frames)
        i--;
    double since = (double)frames - (double)a[i].frame;
    if (since < 0)
        since = 0;                          /* before the first anchor: its time */
    return a[i].pts + since * a[i].speed / VIDEO_RATE;
}
