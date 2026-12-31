/*
 * selftest.c - video --selftest and video --bench.
 *
 * --selftest [AVDIR [BADDIR]] (default /disk/Kovalen/av and
 * /disk/Kovalen/avbad, the test disk's clips: tests/make-video-clips.py,
 * tests/run-tests.sh) checks the player's engine without a window: the
 * same threads, queues, clock and sound stream as when it plays (the
 * stream muted: no sound card is needed - without one the kernel's null
 * output keeps the clock), only nobody looks at the pictures.
 *   1. subtitles without files: SRT (UTF-8, a byte-order mark, Latin-1,
 *      tags), ASS lines' styling, the .srt beside a file, overlaps; the
 *      resume key (resume.c) of files it writes: kept over a rename,
 *      different for different content, none for a missing file; the
 *      file chooser's request as the desktop checks it, and its folder;
 *   2. every clip of AVDIR/list.txt: opens (or, for the subtitle-only
 *      files, is refused with a sentence), plays a second on the sound
 *      clock - pictures come in order, scaled to BGRX by libswscale (8-
 *      and 10-bit) and not all one colour; the clock reaches a second -
 *      seeks to 0.5 s and back to the start (the first picture after
 *      each is where it should be), and plays out its end;
 *   3. the subtitle tracks (mov_text, SRT and ASS in MKV, WebVTT): each
 *      chosen in turn shows "Hello from Kovalen." at 0.5 s; S goes
 *      through the tracks and off; picture subtitles (K340): a PGS
 *      display set built by hand, decoded, kept, cleared, drawn scaled
 *      and between black bars, hostile rectangles left out, the list
 *      bounded (no clips needed); with clips, PGS and DVD tracks shown
 *      at 0.5 s and gone at 1.2 s;
 *   4. an .srt beside a copy of a clip (in /tmp), UTF-8 and then Latin-1:
 *      found, chosen, its text shown;
 *   5. every damaged clip in BADDIR, played as fast as it decodes: it
 *      opens or is refused, and ends by itself; the files in the formats
 *      Kovalen removed on purpose (K1164: RealMedia, H.261, Cinepak,
 *      MS-MPEG-4 v2, Sorenson; /disk/Kovalen/avremoved): each refused
 *      with the sentence naming its format.
 *   6. the player as a whole, each a child process of this one (the
 *      installed program again, AT_EXECFN): its command line (--help,
 *      refusing a wrong one); with clips and a desktop, the window check
 *      (video --selftest window CLIP: full screen, a second played, paused,
 *      the pixel it drew confirmed by Kovalen's screen probe) and the
 *      benchmark once through (video --bench bench.mp4 0). Without a
 *      desktop those two are skipped and say so.
 *   7. (run before 6) stopping before the end: a WAV tone it writes
 *      itself, played to its end (no reason given), then with a read
 *      error, a failed allocation and a decoder failing on every packet
 *      made on purpose (engine_options.fault): each ends with its reason
 *      and the sentence for the window, and a seek clears it; with clips,
 *      the same on a clip with a picture.
 * Prints "video selftest: all checks passed", exit 0; else what failed,
 * exit 1. Without clips (no ffmpeg on the build machine) only 1, 7 (the
 * tone) and the command line run. This is app.conf's selftest line: Kovalen's app test
 * runner runs it installed, on its desktop (Kovalen's docs/APPS-SDK.md).
 *
 * --bench FILE [SECONDS] [--scaler NAME] [--window]: see main.c.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <spawn.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

#include <libavutil/cpu.h>
#include <libavutil/pixdesc.h>

/* video.h (pthread, FFmpeg) before kovalen.h: its lib/string.h makes
 * memcpy a macro, which would break the C library headers that follow. */
#include "video.h"
#include "kovalen.h"
#include "wm/wm.h"
#include "wm/choose.h"
#include "golden.h"
#include "gfx/system.h"
#include "ui.h"

#define AV_DIR_DEFAULT  "/disk/Kovalen/av"
#define BAD_DIR_DEFAULT "/disk/Kovalen/avbad"
#define REMOVED_DIR     "/disk/Kovalen/avremoved"
#define TMP_DIR         "/tmp/video-selftest"
#define HELLO           "Hello from Kovalen."
#define WAIT_LIMIT_MS   30000           /* any one step, at most (QEMU is slow) */
#define BAD_LIMIT_MS    60000

static int failures;

#define CHECK(condition, ...)                                                    \
    do {                                                                         \
        if (!(condition)) {                                                      \
            printf("video selftest: FAILED at selftest.c:%d: %s: ", __LINE__,    \
                   #condition);                                                  \
            printf(__VA_ARGS__);                                                 \
            printf("\n");                                                        \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static void nap_ms(unsigned ms)
{
    struct timespec ts = { 0, (long)ms * 1000000L };
    nanosleep(&ts, NULL);
}

static double seconds_now(void)
{
    return uptime_ns() / 1e9;
}

/* ------------------------------------------------------- 0. the speed */

/* A 440 Hz stereo tone at 48 kHz: frame i. */
static int16_t tone_at(long i)
{
    return (int16_t)lrint(8000 * sin(i * 2 * M_PI * 440 / VIDEO_RATE));
}

/* One speed through the stretch: the length scales, the pitch and the
 * loudness stay, nothing clicks, and the blocks' times follow the input. */
static void check_stretch_at(double speed)
{
    enum { SECONDS = 2, IN = VIDEO_RATE * SECONDS, CHUNK = 1000, OUT_MAX = IN * 2 + 8192 };
    static int16_t in[CHUNK * 2], out[OUT_MAX * 2];
    struct stretch st = { 0 };
    stretch_reset(&st);
    long made = 0;
    double first_pts = -1, last_pts = -1;
    bool pts_ok = true;
    for (long at = 0; at < IN; at += CHUNK) {
        for (int i = 0; i < CHUNK; i++)
            in[i * 2] = in[i * 2 + 1] = tone_at(at + i);
        CHECK(stretch_push(&st, in, CHUNK, 7.0 + (double)at / VIDEO_RATE) == 0, "%.1fx push", speed);
        for (;;) {
            double pts = -1;
            int n = stretch_pull(&st, speed, out + made * 2, (int)(OUT_MAX - made), &pts);
            if (n == 0)
                break;
            /* each block starts where the output so far has reached, in media
             * time: the first window's half at the input's own pace (the
             * stretch is primed with it), the rest at the speed */
            double expect = 7.0 + (made == 0 ? 0
                : (STRETCH_HOP + (double)(made - STRETCH_HOP) * speed) / VIDEO_RATE);
            if (fabs(pts - expect) > (STRETCH_SEEK + 8.0) / VIDEO_RATE)
                pts_ok = false;
            if (first_pts < 0)
                first_pts = pts;
            last_pts = pts;
            made += n;
        }
    }
    CHECK(fabs(first_pts - 7.0) < 1e-9, "%.1fx: the output starts at the input's time (%f)",
          speed, first_pts);
    CHECK(pts_ok, "%.1fx: the blocks' times follow the input (last %f)", speed, last_pts);
    long expect = lround(IN / speed);
    long slack = STRETCH_N + STRETCH_SEEK + STRETCH_HOP;
    CHECK(made <= expect && made >= expect - slack / speed - STRETCH_HOP,
          "%.1fx: %ld frames out of %d, about %ld wanted", speed, made, IN, expect);
    /* past the first window: zero crossings (the pitch), loudness, jumps */
    long crossings = 0, jumps = 0;
    double energy = 0, diff = 0;
    long from = STRETCH_N, to = made - STRETCH_N;
    for (long i = from; i < to; i++) {
        int16_t a = out[(i - 1) * 2], b = out[i * 2];
        crossings += (a < 0) != (b < 0);
        energy += (double)b * b;
        if (abs(b - a) > 8000 * 2 * M_PI * 440 / VIDEO_RATE * 1.6)
            jumps++;
        if (speed == 1.0)
            diff = fmax(diff, fabs((double)b - tone_at(i)));
        if (out[i * 2] != out[i * 2 + 1])
            jumps++;                                /* stereo stays together */
    }
    double hz = crossings / 2.0 / ((double)(to - from) / VIDEO_RATE);
    double rms = sqrt(energy / (double)(to - from));
    CHECK(fabs(hz - 440) < 440 * 0.02, "%.1fx: the pitch stays: %.1f Hz", speed, hz);
    CHECK(fabs(rms - 8000 / sqrt(2)) < 8000 / sqrt(2) * 0.08, "%.1fx: the loudness stays: %.0f",
          speed, rms);
    CHECK(jumps == 0, "%.1fx: %ld clicks", speed, jumps);
    if (speed == 1.0)
        CHECK(diff <= 2, "1.0x: the input itself (off by %.0f)", diff);
    stretch_free(&st);
}

static void check_speed_parts(void)
{
    static const double speeds[] = { 0.5, 0.7, 1.0, 1.3, 1.5, 2.0 };
    for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++)
        check_stretch_at(speeds[i]);

    /* too little room or input: nothing, and no harm */
    struct stretch st = { 0 };
    stretch_reset(&st);
    int16_t few[200 * 2] = { 0 }, out[STRETCH_HOP * 2];
    CHECK(stretch_push(&st, few, 200, 0) == 0, "a short push");
    CHECK(stretch_pull(&st, 1.5, out, STRETCH_HOP, NULL) == 0, "not enough input yet");
    CHECK(stretch_pull(&st, 1.5, out, STRETCH_HOP - 1, NULL) == 0, "no room for a block");
    stretch_free(&st);

    /* the clock's map: before, on, between and after the anchors */
    struct speed_anchor a[] = { { 1000, 10.0, 1.0 }, { 49000, 11.0, 2.0 }, { 97000, 13.0, 0.5 } };
    CHECK(fabs(speed_map(a, 3, 0) - 10.0) < 1e-9, "before the first anchor");
    CHECK(fabs(speed_map(a, 3, 25000) - 10.5) < 1e-9, "at 1.0x");
    CHECK(fabs(speed_map(a, 3, 49000) - 11.0) < 1e-9, "on an anchor");
    CHECK(fabs(speed_map(a, 3, 73000) - 12.0) < 1e-9, "at 2.0x");
    CHECK(fabs(speed_map(a, 3, 145000) - 13.5) < 1e-9, "at 0.5x");
    CHECK(speed_map(a, 0, 5) == 0, "no anchors");
}

/* A clip played at 2.0x, then 0.5x: its clock - the sound's, or the
 * monotonic one without a sound card - runs at that speed, and so do its
 * pictures. */
static void check_speed_playing(const char *dir)
{
    char path[1024], why[200];
    snprintf(path, sizeof path, "%s/h264-aac-movtext.mp4", dir);
    struct engine e;
    struct engine_options opt = { .volume = 0, .speed = 2.0 };
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "%s: %s", path, why);
        return;
    }
    struct picture cur = { 0 };
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    /* until it really plays (the first picture, the first sound) */
    while (seconds_now() < limit && (cur.frame == NULL || engine_waiting(&e))) {
        engine_pick(&e, engine_clock(&e, uptime_ns()), &cur);
        nap_ms(5);
    }
    double rate[2] = { 0, 0 };
    for (int step = 0; step < 2; step++) {
        if (step == 1)
            engine_speed(&e, 0.5);
        double wall0 = seconds_now(), media0 = engine_clock(&e, uptime_ns());
        if (step == 1) {
            /* the stream's buffer still holds sound made at 2.0x */
            nap_ms(VIDEO_STREAM_MS + 100);
            wall0 = seconds_now();
            media0 = engine_clock(&e, uptime_ns());
        }
        while (seconds_now() < wall0 + 0.4) {
            engine_pick(&e, engine_clock(&e, uptime_ns()), &cur);
            nap_ms(5);
        }
        double wall1 = seconds_now(), media1 = engine_clock(&e, uptime_ns());
        rate[step] = (media1 - media0) / (wall1 - wall0);
    }
    CHECK(fabs(rate[0] - 2.0) < 0.3, "at 2.0x the clock runs %.2f s a second", rate[0]);
    CHECK(fabs(rate[1] - 0.5) < 0.15, "at 0.5x the clock runs %.2f s a second", rate[1]);
    CHECK(cur.frame != NULL && cur.pts > 0.6, "the pictures went on with it (at %.2f s)", cur.pts);
    printf("video selftest: speed: the clock ran %.2fx and %.2fx (%s)\n", rate[0], rate[1],
           e.mono ? "no sound card: the monotonic clock" : "the sound's clock");
    picture_release(&cur);
    engine_close(&e);
}

/* --------------------------------------------------------- 1. subtitles */

static uint64_t now_ms_test(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void check_subtitle_parsing(void)
{
    struct sub_list l = { 0 };
    bool latin1 = true;
    static const char utf8[] =
        "\xEF\xBB\xBF" "1\r\n00:00:00,200 --> 00:00:00,900\r\n" HELLO "\r\n\r\n"
        "2\n00:00:01,000 --> 00:00:01,800\n<i>Second</i> line, with \xC3\xBCn\xC3\xAF.\n"
        "{\\an8}And a second row\n\n"
        "3\n00:00:01.500 --> 00:00:02.500\nOverlapping\n";
    CHECK(sub_parse_srt(&l, utf8, sizeof utf8 - 1, &latin1) == 3, "three cues");
    CHECK(!latin1, "UTF-8 seen as UTF-8");
    char text[256];
    CHECK(sub_list_text_at(&l, 0.5, text, sizeof text) > 0 && strcmp(text, HELLO) == 0,
          "at 0.5 s: \"%s\"", text);
    CHECK(sub_list_text_at(&l, 0.95, text, sizeof text) == 0, "nothing at 0.95 s");
    sub_list_text_at(&l, 1.2, text, sizeof text);
    CHECK(strcmp(text, "Second line, with \xC3\xBCn\xC3\xAF.\nAnd a second row") == 0,
          "tags out: \"%s\"", text);
    sub_list_text_at(&l, 1.6, text, sizeof text);
    CHECK(strstr(text, "Overlapping") != NULL && strstr(text, "Second") != NULL,
          "two at once: \"%s\"", text);
    sub_list_clear(&l);

    static const char west[] = "1\n00:00:01,000 --> 00:00:02,000\nGr\xFC\xDF" "e, \xE9t\xE9\n";
    CHECK(sub_parse_srt(&l, west, sizeof west - 1, &latin1) == 1 && latin1, "Latin-1 seen");
    sub_list_text_at(&l, 1.5, text, sizeof text);
    CHECK(strcmp(text, "Gr\xC3\xBC\xC3\x9F" "e, \xC3\xA9t\xC3\xA9") == 0, "Latin-1: \"%s\"", text);
    sub_list_clear(&l);
    CHECK(sub_parse_srt(&l, "nonsense\n\n", 10, NULL) == 0, "no cues");
    sub_list_clear(&l);
    /* an .ass file: its own Format (Text last, Start and End where it
     * says), the styling out, Comment lines and bad times passed over */
    static const char ass[] =
        "\xEF\xBB\xBF[Script Info]\r\nTitle: x\r\n\r\n[V4+ Styles]\r\nFormat: Name\r\n"
        "[Events]\r\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
        "Effect, Text\r\n"
        "Dialogue: 0,0:00:01.50,0:00:03.00,Default,,0,0,0,,{\\i1}Hello,{\\b1} you\\Nthere\r\n"
        "Comment: 0,0:00:04.00,0:00:05.00,Default,,0,0,0,,not shown\r\n"
        "Dialogue: 0,0:61:00.00,0:62:00.00,Default,,0,0,0,,bad minutes\r\n"
        "Dialogue: 0,1:00:00.25,1:00:02.00,Default,,0,0,0,,Later\r\n";
    CHECK(sub_is_ass(ass, sizeof ass - 1) && sub_parse_file(&l, ass, sizeof ass - 1, NULL) == 2,
          "an .ass file: two lines (%zu)", l.count);
    char shown[VIDEO_TEXT_MAX];
    CHECK(l.count == 2 && sub_list_text_at(&l, 2.0, shown, sizeof shown) > 0 &&
          strcmp(shown, "Hello, you\nthere") == 0 && fabs(l.items[1].start - 3600.25) < 1e-6,
          "its text without the styling: \"%s\"", l.count ? shown : "");
    sub_list_clear(&l);
    /* hours past six digits are no time (sscanf's %u was undefined past
     * UINT_MAX); six digits are */
    static const char huge[] = "1\n99999999999:00:00,000 --> 99999999999:00:01,000\nx\n\n"
                               "2\n999999:00:00,000 --> 999999:00:01,000\ny\n";
    CHECK(sub_parse_srt(&l, huge, sizeof huge - 1, NULL) == 1 && l.items[0].start == 999999 * 3600.0,
          "an absurd hour refused, six digits taken");
    sub_list_clear(&l);
    /* a large .srt in reverse order: sorted once (it was a move per cue,
     * O(n^2)), and the text at a time found by a binary search */
    {
        enum { CUES = 50000 };
        char *big = malloc((size_t)CUES * 48);
        size_t used = 0;
        for (int i = CUES - 1; big != NULL && i >= 0; i--)
            used += (size_t)snprintf(big + used, 48, "%d:%02d:%02d,000 --> %d:%02d:%02d,500\nc%d\n\n",
                                     i / 3600, i / 60 % 60, i % 60, i / 3600, i / 60 % 60, i % 60, i);
        uint64_t t0 = now_ms_test();
        long n = big != NULL ? sub_parse_srt(&l, big, used, NULL) : -1;
        uint64_t took = now_ms_test() - t0;
        bool ordered = n == CUES;
        for (size_t i = 1; ordered && i < l.count; i++)
            ordered = l.items[i - 1].start < l.items[i].start;
        CHECK(ordered && took < 5000, "50000 cues in reverse: sorted (%ld in %llu ms)", n,
              (unsigned long long)took);
        sub_list_text_at(&l, 40000.2, text, sizeof text);
        CHECK(strcmp(text, "c40000") == 0, "the text at 40000.2 s: \"%s\"", text);
        sub_list_clear(&l);
        free(big);
    }
    /* outside text fit to show */
    {
        char t[64] = "A\001B\177 caf\xC3\xA9 \xC0\xAF \xED\xA0\x80 cut\xE2\x82";
        video_text_fix(t, false);
        CHECK(strcmp(t, "A B  caf\xC3\xA9 ?? ??? cut") == 0, "text fixed: \"%s\"", t);
        CHECK(!sub_utf8_valid("\xF4\x90\x80\x80", 4) && !sub_utf8_valid("\xE0\x80\x80", 3) &&
              sub_utf8_valid("\xF0\x9F\x8E\xAC", 4), "UTF-8: strict (RFC 3629)");
    }
    CHECK(video_parse_time("1:05:30") == 3930 && video_parse_time(" 90s") == 90 &&
          video_parse_time("12:00") == 720, "typed times");
    CHECK(video_parse_time("1e308:0") == -1 && video_parse_time("1:2:3:4") == -1 &&
          video_parse_time("-5") == -1 && video_parse_time("nan") == -1 &&
          video_parse_time("") == -1, "typed nonsense refused");

    sub_plain_text("0,0,Default,,0,0,0,,{\\i1}Hello{\\i0}, you\\Nthere\\hnow", true, text,
                   sizeof text);
    CHECK(strcmp(text, "Hello, you\nthere now") == 0, "ASS: \"%s\"", text);
    sub_plain_text("Dialogue: 0,0:00:00.20,0:00:00.90,Default,,0,0,0,," HELLO, true, text,
                   sizeof text);
    CHECK(strcmp(text, HELLO) == 0, "old ASS: \"%s\"", text);
    sub_plain_text("<b>Bold</b> plain", false, text, sizeof text);
    CHECK(strcmp(text, "Bold plain") == 0, "plain: \"%s\"", text);
    CHECK(sub_sidecar_path("/disk/Films/A film.2024.mkv", text, sizeof text) &&
          strcmp(text, "/disk/Films/A film.2024.srt") == 0, "sidecar: %s", text);
    CHECK(sub_sidecar_path("/disk/.hidden/film", text, sizeof text) &&
          strcmp(text, "/disk/.hidden/film.srt") == 0, "sidecar without dot: %s", text);
    CHECK(!sub_sidecar_path("/disk/a.srt", text, sizeof text), "an .srt has none");
    CHECK(sub_utf8_valid("\xC3\xA9", 2) && !sub_utf8_valid("\xE9t", 2), "UTF-8 check");
    printf("ok   subtitle parsing: SRT (UTF-8, BOM, Latin-1, tags), ASS, sidecar names\n");
}

/* ------------------------------------------------------------- 2. clips */

/* A picture scaled to a small BGRX image: not all one colour? */
static bool picture_has_content(struct scaler *sc, const AVFrame *frame)
{
    enum { W = 96, H = 72 };
    static uint32_t pixels[W * H];
    memset(pixels, 0, sizeof pixels);
    if (scale_into(sc, frame, pixels, W, W, H) < 0)
        return false;
    for (int i = 1; i < W * H; i++)
        if ((pixels[i] & 0xFFFFFF) != (pixels[0] & 0xFFFFFF))
            return true;
    return false;
}

struct play_result {
    long   pictures;                   /* taken off the queue, in order */
    bool   in_order;
    bool   content;
    double first_pts, last_pts;
    double reached;                    /* the clock's last value - start */
};

/* Play on the clock until position `until` (or the end, or the limit),
 * the pictures picked as the window would. */
static void play_until(struct engine *e, struct scaler *sc, double until, struct play_result *r,
                       struct picture *cur)
{
    memset(r, 0, sizeof *r);
    r->in_order = true;
    r->first_pts = NAN;
    double prev = -INFINITY;
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    for (;;) {
        double clock = engine_clock(e, uptime_ns());
        if (engine_pick(e, clock, cur)) {
            if (cur->pts <= prev)
                r->in_order = false;
            if (isnan(r->first_pts))
                r->first_pts = cur->pts - e->start;
            prev = cur->pts;
            r->last_pts = cur->pts - e->start;
            if (r->pictures++ % 8 == 0 && !r->content)
                r->content = picture_has_content(sc, cur->frame);
            cur->shown = true;
        }
        r->reached = clock - e->start;
        if (r->reached >= until || engine_ended(e) || seconds_now() > limit)
            break;
        nap_ms(4);
    }
}

/* After a seek: the first picture of the new place, and the clock. */
static double first_picture_after_seek(struct engine *e, struct picture *cur)
{
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    while (seconds_now() < limit) {
        int serial;
        pthread_mutex_lock(&e->lock);
        serial = e->serial;
        bool pending = e->seek_pending;
        pthread_mutex_unlock(&e->lock);
        if (!pending && engine_pick(e, engine_clock(e, uptime_ns()), cur) && cur->serial == serial)
            return cur->pts - e->start;
        nap_ms(4);
    }
    return NAN;
}

static void check_clip(const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true };
    char why[256];
    const char *dot = strrchr(name, '.');
    bool subs_only = dot && (strcmp(dot, ".srt") == 0 || strcmp(dot, ".ass") == 0);
    int before = failures;
    int err = engine_open(&e, path, &opt, false, why, sizeof why);
    if (subs_only) {
        CHECK(err < 0 && why[0] != '\0', "%s: refused with a sentence", name);
        if (err >= 0)
            engine_close(&e);
        else
            printf("ok   %s: refused: %s\n", name, why);
        return;
    }
    CHECK(err == 0, "%s opens: %s", name, why);
    if (err < 0)
        return;
    struct scaler sc = { .flags = SWS_BILINEAR };
    struct picture cur = { 0 };
    bool video = e.video_index >= 0;
    CHECK(e.audio_index >= 0, "%s has its sound", name);
    CHECK(e.duration > 1.5 && e.duration < 2.5, "%s: duration %.2f", name, e.duration);
    if (video)
        CHECK(e.width == 320 && e.height == 240, "%s: %dx%d", name, e.width, e.height);

    /* A second, on the sound's clock. */
    double t0 = seconds_now();
    struct play_result r;
    play_until(&e, &sc, 1.0, &r, &cur);
    double took = seconds_now() - t0;
    CHECK(r.reached >= 1.0, "%s: the clock reached %.2f s", name, r.reached);
    if (video) {
        CHECK(r.pictures >= 3 && r.in_order, "%s: %ld pictures, %s", name, r.pictures,
              r.in_order ? "in order" : "OUT OF ORDER");
        CHECK(r.first_pts < 0.05, "%s: first picture at %.3f", name, r.first_pts);
        CHECK(r.content, "%s: the pictures have something in them", name);
    }

    /* Seek to 0.5 s, and back to the start. */
    double at_half = NAN, at_start = NAN, clock_half = NAN;
    engine_seek(&e, 0.5);
    if (video) {
        at_half = first_picture_after_seek(&e, &cur);
        CHECK(at_half > 0.4 && at_half < 0.62, "%s: after a seek to 0.5 s, picture at %.3f",
              name, at_half);
    }
    for (double limit = seconds_now() + 10; seconds_now() < limit && engine_waiting(&e);)
        nap_ms(4);
    clock_half = engine_position(&e);
    CHECK(clock_half >= 0.45 && clock_half < 0.9, "%s: the clock after the seek: %.3f", name,
          clock_half);
    engine_seek(&e, 0);
    if (video) {
        at_start = first_picture_after_seek(&e, &cur);
        CHECK(at_start < 0.05, "%s: after a seek to 0, picture at %.3f", name, at_start);
    }

    /* The end: from 1.5 s it plays out and says so. */
    engine_seek(&e, 1.5);
    double end_limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    bool ended = false;
    while (!ended && seconds_now() < end_limit) {
        engine_pick(&e, engine_clock(&e, uptime_ns()), &cur);
        ended = engine_ended(&e);
        nap_ms(5);
    }
    CHECK(ended, "%s: it ends", name);

    printf("%s %s: %s%s%s; %ld pictures in order in 1 s of clock (%.2f s, %ld dropped), "
               "seek 0.5 -> %.3f (clock %.3f), seek 0 -> %.3f, %s\n",
           failures == before ? "ok  " : "FAIL", name,
               video ? e.video_codec : "no video", e.audio_index >= 0 ? " + " : "",
               e.audio_index >= 0 ? e.audio_codec : "", r.pictures, took, e.dropped, at_half,
               clock_half, at_start, ended ? "ended" : "NOT ENDED");
    picture_release(&cur);
    scaler_free(&sc);
    engine_close(&e);
}

/* ------------------------------------------- 3b. the long clips: seek, sync */

/* Longer clips the app's own test brings (video/video.mk makes them with
 * the build machine's ffmpeg and hands them to Kovalen's test runner,
 * which puts them in Kovalen/extapps beside the package): 14 s of H.264
 * and AAC with a keyframe every second, as Matroska (indexed) and as an
 * MPEG transport stream (no index: the timestamps-only seek). */
#define LONG_DIR   "/disk/Kovalen/extapps"
#define LONG_SECONDS 14.0

/* Seek back again and again, to the start and past it (the owner, 28
 * December 2026: "I should be able to fast backwards until the start").
 * Each seek's first picture is at its target, give or take a picture. */
static void check_seek_back(const char *path, const char *name)
{
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true };
    char why[256];
    int before = failures;
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "%s opens: %s", name, why);
        return;
    }
    struct picture cur = { 0 };
    static const double steps[] = { 12, 9.5, 7, 4.5, 2, 0.4, -5, 0 };
    char seen[256] = "";
    size_t used = 0;
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        double want = steps[i] < 0 ? 0 : steps[i];
        engine_seek(&e, steps[i]);
        double at = first_picture_after_seek(&e, &cur);
        CHECK(at >= want - 0.05 && at <= want + 0.1, "%s: a seek back to %.1f s: the picture "
              "at %.3f", name, steps[i], at);
        if (used < sizeof seen)
            used += (size_t)snprintf(seen + used, sizeof seen - used, "%s%.2f",
                                     i ? " " : "", at);
    }
    /* and it plays on from the start */
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    while (seconds_now() < limit && engine_position(&e) < 0.6) {
        engine_pick(&e, engine_clock(&e, uptime_ns()), &cur);
        nap_ms(5);
    }
    CHECK(engine_position(&e) >= 0.6, "%s: plays on from the start (%.2f)", name,
          engine_position(&e));
    printf("%s %s: seeks back 12, 9.5, 7, 4.5, 2, 0.4, -5, 0: pictures at %s\n",
           failures == before ? "ok  " : "FAIL", name, seen);
    picture_release(&cur);
    engine_close(&e);
}

/* Play `seconds` as the player does (the clock, the picture due), and
 * return the largest lag of the picture shown behind the clock in the
 * last `window` seconds. */
static double play_lag(struct engine *e, struct picture *cur, double seconds, double window,
                       double *mean)
{
    double start = seconds_now(), worst = 0, sum = 0;
    long count = 0;
    while (seconds_now() - start < seconds && !engine_ended(e)) {
        double clock = engine_clock(e, uptime_ns());
        engine_pick(e, clock, cur);
        if (cur->frame != NULL && seconds_now() - start >= seconds - window &&
            !engine_waiting(e)) {
            double lag = clock - (cur->pts + cur->duration);
            if (lag < 0)
                lag = 0;
            if (lag > worst)
                worst = lag;
            sum += lag;
            count++;
        }
        nap_ms(8);
    }
    *mean = count > 0 ? sum / (double)count : NAN;
    return count > 0 ? worst : NAN;
}

/* A decoder that stalls 2.5 s and then only just keeps up: the pictures
 * must be back with the sound within seconds, not stay 2.5 s behind. */
static void check_late_pictures(const char *path)
{
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true, .fault = FAULT_SLOW_VIDEO,
                                  .fault_after = 50 };
    char why[256];
    int before = failures;
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "sync.mkv opens: %s", why);
        return;
    }
    struct picture cur = { 0 };
    double mean = NAN;
    /* the stall starts about 2 s in and lasts 2.5 s; measured from 8.5 s */
    double worst = play_lag(&e, &cur, 10.0, 1.5, &mean);
    CHECK(!isnan(worst) && worst < 0.6 && mean < 0.3, "after a decoder stall the pictures "
          "are with the sound again: %.3f s behind at worst, %.3f on average", worst, mean);
    CHECK(e.key_skips >= 1, "the late pictures were skipped to a keyframe (%ld)", e.key_skips);
    printf("%s late pictures: a 2.5 s decoder stall, then a decoder at %.0f%% of real time: "
           "%.3f s behind at worst (%.3f on average) in 8.5-10 s; %ld skips to a keyframe "
           "(%ld packets), %.2f s lightened, %ld dropped\n",
           failures == before ? "ok  " : "FAIL", 100 * SLOW_COST, worst, mean, e.key_skips,
           e.late_packets, e.lightened, e.dropped);
    picture_release(&cur);
    engine_close(&e);
}

/* The time heard at stream frame `frames`, from the self-test's own
 * record of what was written where (independent of the clock's anchors). */
static double heard_at(struct engine *e, uint64_t frames)
{
    double t = NAN;
    pthread_mutex_lock(&e->lock);
    unsigned long n = e->sound_log_at < SOUND_LOG_MAX ? e->sound_log_at : SOUND_LOG_MAX;
    uint64_t best = 0;
    for (unsigned long i = 0; i < n; i++) {
        const struct sound_mark *m = &e->sound_log[i];
        if (m->frame <= frames && (isnan(t) || m->frame >= best)) {
            best = m->frame;
            t = m->pts + (double)(frames - m->frame) * m->speed / VIDEO_RATE;
        }
    }
    pthread_mutex_unlock(&e->lock);
    return t;
}

/* 40 sound packets lost (0.85 s): the clock must tell the time of the
 * sound heard after the gap, not of the sound that was never there. */
static void check_sound_gap(const char *path)
{
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true, .fault = FAULT_SOUND_GAP,
                                  .fault_after = 100 };
    char why[256];
    int before = failures;
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "sync.mkv opens: %s", why);
        return;
    }
    if (e.stream < 0) {
        printf("not run: the sound gap (no sound device: the clock is the monotonic one)\n");
        engine_close(&e);
        return;
    }
    struct picture cur = { 0 };
    double worst = 0, start = seconds_now();
    long samples = 0;
    while (seconds_now() - start < 7.0) {
        uint64_t frames, at;
        struct audio_stream_status st;
        if (audio_stream_position(e.stream, &frames, &at, &st) == 0) {
            double heard = heard_at(&e, frames);
            double clock = engine_clock(&e, at);
            engine_pick(&e, clock, &cur);
            /* from 1 s after the gap (100 packets of 1024 at 48 kHz: 2.1 s) */
            if (!isnan(heard) && heard - e.start > 4.0 && !engine_waiting(&e)) {
                double off = fabs(clock - heard);
                if (off > worst)
                    worst = off;
                samples++;
            }
        }
        nap_ms(20);
    }
    CHECK(samples > 20 && worst < 0.06, "after 0.85 s of lost sound the clock tells the time "
          "heard: %.3f s off at worst (%ld samples)", worst, samples);
    CHECK(e.sound_jumps >= 1, "the clock followed the sound's jump (%ld)", e.sound_jumps);
    printf("%s sound gap: %d packets lost; the clock %.3f s off the sound heard at worst "
           "after it (%ld samples), %ld jumps followed\n",
           failures == before ? "ok  " : "FAIL", SOUND_GAP_PACKETS, worst, samples,
           e.sound_jumps);
    picture_release(&cur);
    engine_close(&e);
}

/* The process's processor time so far, s (Kovalen's CLOCK_ID_PROCESS_CPU:
 * every thread of this program). */
static double cpu_seconds(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
        return NAN;
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* What a seek to `at` costs, from the moment it is asked: the reader's
 * seek done, the first picture of the new place (and where it is), the
 * first sound (the clock running), the clock half a second past `at`,
 * and the processor time spent meanwhile. `fresh`: asked right after
 * opening, as the player's resume does; else after playing 1.5 s. */
struct seek_cost {
    double seek, picture, picture_at, sound, playing, cpu;
    long   decoded;                     /* pictures decoded only to be dropped */
};

static bool seek_cost(const char *path, double at, bool fresh, bool near, struct seek_cost *c)
{
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true };
    char why[256];
    *c = (struct seek_cost){ NAN, NAN, NAN, NAN, NAN, NAN, 0 };
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "%s opens: %s", path, why);
        return false;
    }
    struct picture cur = { 0 };
    if (!fresh) {
        struct scaler sc = { .flags = SWS_BILINEAR };
        struct play_result r;
        play_until(&e, &sc, 1.5, &r, &cur);
        scaler_free(&sc);
    }
    double cpu0 = cpu_seconds(), t0 = seconds_now();
    if (near)
        engine_seek_near(&e, at);
    else
        engine_seek(&e, at);
    while (seconds_now() - t0 < WAIT_LIMIT_MS / 1000.0) {
        pthread_mutex_lock(&e.lock);
        bool pending = e.seek_pending, sound = e.base_valid || e.mono;
        int serial = e.serial;
        pthread_mutex_unlock(&e.lock);
        double now = seconds_now() - t0;
        if (!pending && isnan(c->seek))
            c->seek = now;
        double clock = engine_clock(&e, uptime_ns());
        if (!pending && engine_pick(&e, clock, &cur) && cur.serial == serial && isnan(c->picture)) {
            c->picture = now;
            c->picture_at = cur.pts - e.start;
        }
        if (cur.frame != NULL)
            cur.shown = true;
        if (!pending && sound && isnan(c->sound))
            c->sound = now;
        if (!pending && !isnan(c->sound) && !isnan(c->picture) &&
            clock - e.start >= c->picture_at + 0.5 && isnan(c->playing))
            c->playing = now;
        if (!isnan(c->picture) && !isnan(c->playing))
            break;
        nap_ms(2);
    }
    c->cpu = cpu_seconds() - cpu0;
    pthread_mutex_lock(&e.lock);
    c->decoded = e.seek_decoded;
    pthread_mutex_unlock(&e.lock);
    picture_release(&cur);
    engine_close(&e);
    return true;
}

/* Going on where a film was stopped (the owner, 29 December 2026: black
 * and silent for about 10 s, the processors busy, then playing). The
 * clip: 150 s of H.264 with a keyframe every 10 s (x264's default group,
 * B pictures) and AAC. Opened and sent at once to 77.3 s, as the player's
 * resume does: near (engine_seek_near) the first picture is the keyframe
 * at 70 s, within RESUME_PICTURE_S, nothing decoded only to be dropped,
 * the sound and the clock running from there. An exact seek there (the
 * arrows, the bar) decodes the way from 70 s but not the pictures nothing
 * refers to (seek_skim): fewer than RESUME_SKIM of the stretch's 182. */
#define RESUME_AT         77.3
#define RESUME_KEY        70.0
#define RESUME_PICTURE_S  1.5          /* QEMU without KVM; the Legion: tens of ms */
#define RESUME_PLAYING_S  3.0
#define RESUME_SKIM       0.6

static void check_resume(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", LONG_DIR, name);
    int before = failures;
    struct seek_cost near, exact;
    if (!seek_cost(path, RESUME_AT, true, true, &near) ||
        !seek_cost(path, RESUME_AT, true, false, &exact))
        return;
    CHECK(near.picture < RESUME_PICTURE_S && fabs(near.picture_at - RESUME_KEY) < 0.05,
          "%s: going on at %.1f s: the keyframe's picture (%.3f s) after %.3f s", name,
          RESUME_AT, near.picture_at, near.picture);
    CHECK(near.decoded == 0, "%s: going on: nothing decoded only to be dropped (%ld)", name,
          near.decoded);
    CHECK(!isnan(near.playing) && near.playing < RESUME_PLAYING_S,
          "%s: going on: the sound and the clock half a second on after %.3f s", name,
          near.playing);
    double stretch = (RESUME_AT - RESUME_KEY) * 25;
    /* exact: the target's picture, not the keyframe's - or a few after it
     * when a loaded machine's sound clock ran on before the first picture
     * came (AUDIT.md, A6) */
    CHECK(exact.picture_at > RESUME_AT - 0.06 && exact.picture_at < RESUME_AT + 0.5,
          "%s: an exact seek: the picture at %.3f", name, exact.picture_at);
    CHECK(exact.decoded > 0 && exact.decoded < RESUME_SKIM * stretch,
          "%s: an exact seek decodes the reference pictures only: %ld of %.0f", name,
          exact.decoded, stretch);
    printf("%s resume %s at %.1f s: near: picture %.3f s (at %.3f), sound %.3f s, playing %.3f s, "
           "%ld dropped, cpu %.3f s; exact: picture %.3f s (at %.3f), playing %.3f s, %ld of %.0f "
           "decoded to be dropped, cpu %.3f s\n", failures == before ? "ok  " : "FAIL", name,
           RESUME_AT, near.picture, near.picture_at, near.sound, near.playing, near.decoded,
           near.cpu, exact.picture, exact.picture_at, exact.playing, exact.decoded, stretch,
           exact.cpu);
    fflush(stdout);
}

static void check_long_clips(bool clips)
{
    char mkv[256], ts[256];
    snprintf(mkv, sizeof mkv, "%s/sync.mkv", LONG_DIR);
    snprintf(ts, sizeof ts, "%s/sync.ts", LONG_DIR);
    struct stat st;
    bool have = stat(mkv, &st) == 0 && stat(ts, &st) == 0;
    if (!have) {
        /* With Kovalen's clips (its test run) the app's own are there too:
         * missing then is a failure, not a skip. */
        CHECK(!clips, "the long clips are in " LONG_DIR);
        if (!clips)
            printf("video selftest: no long clips in " LONG_DIR ": skipped\n");
        return;
    }
    check_seek_back(mkv, "sync.mkv");
    check_seek_back(ts, "sync.ts");
    char resume[256];
    snprintf(resume, sizeof resume, "%s/resume.mkv", LONG_DIR);
    CHECK(stat(resume, &st) == 0, "the resume clips are in " LONG_DIR);
    check_resume("resume.mkv");
    check_resume("resume.mp4");
    check_late_pictures(mkv);
    check_sound_gap(mkv);
}

/* ------------------------------------------------------- 3c. the playlist */

/* The person's list (playlist.c): adding, taking out, moving; an .m3u
 * read with its hostile lines counted and left out; written and read
 * back the same; the shuffled order a permutation with the video playing
 * first. */
static void check_playlist_parts(void)
{
    int before = failures;
    struct playlist l = { 0 };
    snprintf(l.folder, sizeof l.folder, "/disk/Videos");     /* a folder's list */
    CHECK(playlist_add(&l, "/disk/Videos/A.mkv") == 0 && playlist_own(&l),
          "adding makes the list the person's own");
    CHECK(playlist_add(&l, "/disk/Videos/B.mp4") == 0 && playlist_add(&l, "/x/C.avi") == 0,
          "three in the list");
    CHECK(playlist_add(&l, "relative.mkv") == -EINVAL && playlist_add(&l, "/bad\nname") == -EINVAL &&
          playlist_add(&l, "/dir/") == -EINVAL, "relative paths, control characters and folders "
          "are refused");
    CHECK(playlist_move(&l, 0, 2) == 0 && strcmp(playlist_name(&l, 2), "A.mkv") == 0 &&
          strcmp(playlist_name(&l, 0), "B.mp4") == 0, "A moved to the end");
    CHECK(playlist_remove(&l, 1) == 0 && l.count == 2 && strcmp(playlist_name(&l, 1), "A.mkv") == 0,
          "C taken out");
    CHECK(playlist_remove(&l, 2) == -EINVAL && playlist_move(&l, 0, 5) == -EINVAL,
          "out of range is refused");
    size_t size = 0;
    char *text = playlist_m3u(&l, &size);
    struct playlist back = { 0 };
    struct m3u_report r;
    CHECK(text != NULL && strncmp(text, "#EXTM3U\n", 8) == 0 &&
          playlist_parse_m3u(text, size, "/", &back, &r) == 0 && back.count == 2 &&
          strcmp(back.paths[0], l.paths[0]) == 0 && strcmp(back.paths[1], l.paths[1]) == 0,
          "written and read back the same");
    free(text);
    static const char m3u[] =
        "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:10,One\r\nSeason 1/E01.mkv\r\n"
        "file:///disk/My%20Films/Two.mp4\nfile://localhost/disk/Three.mkv\n"
        "http://example.com/stream.mkv\nrtsp://camera/live\nfile://otherhost/x.mkv\n"
        "file:///nul%00here.mkv\n  # a comment\n\n/disk/Four.webm\n";
    CHECK(playlist_parse_m3u(m3u, sizeof m3u - 1, "/disk/Shows", &back, &r) == 0 &&
          back.count == 4 && r.added == 4 && r.network == 2 && r.unusable == 2,
          "an .m3u: 4 videos, 2 on the network and 2 unusable left out (%zu, %zu, %zu, %zu)",
          back.count, r.added, r.network, r.unusable);
    if (back.count == 4)
        CHECK(strcmp(back.paths[0], "/disk/Shows/Season 1/E01.mkv") == 0 &&
              strcmp(back.paths[1], "/disk/My Films/Two.mp4") == 0 &&
              strcmp(back.paths[2], "/disk/Three.mkv") == 0 &&
              strcmp(back.paths[3], "/disk/Four.webm") == 0, "its paths: %s, %s, %s, %s",
              back.paths[0], back.paths[1], back.paths[2], back.paths[3]);
    static const char latin[] = "/disk/Caf\xe9.mkv\n";
    CHECK(playlist_parse_m3u(latin, sizeof latin - 1, "/", &back, &r) == 0 && back.count == 1 &&
          strcmp(back.paths[0], "/disk/Caf\xc3\xa9.mkv") == 0, "an old Latin-1 .m3u");
    CHECK(playlist_parse_m3u(m3u, M3U_MAX + 1, "/", &back, &r) == -E2BIG, "too big: refused");
    uint32_t order[10];
    playlist_shuffle(10, 4, 1234, order);
    unsigned seen = 0;
    for (int i = 0; i < 10; i++)
        seen |= 1u << order[i];
    CHECK(order[0] == 4 && seen == 0x3FF, "the shuffle: a permutation, the playing one first");
    playlist_free(&back);
    playlist_free(&l);
    printf("%s the playlist: add, take out, move, .m3u in and out, shuffle\n",
           failures == before ? "ok  " : "FAIL");
}

/* ----------------------------------------------------- 3. subtitle tracks */

/* The text shown at 0.5 s with subtitle choice `choice`. */
static void subtitle_at_half(struct engine *e, struct picture *cur, char *text, size_t size)
{
    text[0] = '\0';
    engine_seek(e, 0.3);
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    while (seconds_now() < limit) {
        double clock = engine_clock(e, uptime_ns());
        engine_pick(e, clock, cur);
        if (!engine_waiting(e) && clock - e->start >= 0.5) {
            engine_subtitle(e, clock, text, size);
            if (text[0] != '\0' || clock - e->start > 0.85)
                break;
        }
        nap_ms(4);
    }
}

static void check_subtitle_tracks(const char *dir, const char *name, int expect)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true };
    char why[256];
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "%s opens: %s", name, why);
        return;
    }
    struct picture cur = { 0 };
    CHECK(e.sub_count == expect, "%s: %d subtitle tracks", name, e.sub_count);
    for (int i = 0; i < e.sub_count; i++) {
        engine_choose_subtitle(&e, e.sub_tracks[i].index);
        char text[VIDEO_TEXT_MAX];
        subtitle_at_half(&e, &cur, text, sizeof text);
        CHECK(strcmp(text, HELLO) == 0, "%s, track %s: \"%s\"", name, e.sub_tracks[i].label,
              text);
        printf("%s %s: subtitles %s: \"%s\"\n", strcmp(text, HELLO) == 0 ? "ok  " : "FAIL", name, e.sub_tracks[i].label, text);
    }
    /* S: the tracks, then off, then the first again. */
    char said[160];
    int seen = 0;
    for (int i = 0; i <= e.sub_count; i++) {
        engine_next_subtitle(&e, said, sizeof said);
        seen += strstr(said, "off") != NULL;
    }
    CHECK(seen == 1, "%s: S comes to \"off\" once in a round", name);
    picture_release(&cur);
    engine_close(&e);
}

/* ------------------------------------------- 3b. picture subtitles (K340) */

/* A PGS display set built by hand (the HDMV segments as FFmpeg's pgssub
 * reads them, without a .sup file's "PG" headers, as Matroska keeps
 * them): on a 320 x 240 canvas, at (112, 190), a 96 x 24 white box with
 * a 2-pixel black frame; colour 3 is half-transparent. `objects` 0: the
 * empty set that clears the screen. */
static size_t put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; return 2; }

static size_t segment(uint8_t *out, uint8_t type, const uint8_t *payload, size_t n)
{
    out[0] = type;
    put16(out + 1, (unsigned)n);
    memcpy(out + 3, payload, n);
    return 3 + n;
}

/* One row of the box in PGS's run-length code. */
static size_t pgs_row(uint8_t *p, int y)
{
    size_t n = 0;
    bool edge = y < 2 || y >= 22;
    if (edge) {                                     /* 96 of colour 2 */
        p[n++] = 0; p[n++] = 0x80 | 0x40; p[n++] = 96; p[n++] = 2;
    } else {
        p[n++] = 2; p[n++] = 2;                     /* two single pixels */
        p[n++] = 0; p[n++] = 0x80 | 0x40; p[n++] = 92 - 8; p[n++] = 1;
        p[n++] = 0; p[n++] = 0x80 | 8; p[n++] = 3;  /* 8 of colour 3     */
        p[n++] = 2; p[n++] = 2;
    }
    p[n++] = 0; p[n++] = 0;                         /* the line's end    */
    return n;
}

static size_t pgs_display_set(uint8_t *out, int objects)
{
    uint8_t pl[1024];
    size_t n = 0, at = 0;
    /* Presentation: 320 x 240, epoch start (or normal for the clear). */
    at = 0;
    at += put16(pl + at, 320);
    at += put16(pl + at, 240);
    pl[at++] = 0x10;                                /* frame rate        */
    at += put16(pl + at, objects ? 1 : 2);          /* composition number */
    pl[at++] = objects ? 0x80 : 0x00;               /* epoch start       */
    pl[at++] = 0;                                   /* no palette update */
    pl[at++] = 0;                                   /* palette 0         */
    pl[at++] = (uint8_t)objects;
    if (objects) {
        at += put16(pl + at, 0);                    /* object 0          */
        pl[at++] = 0;                               /* window 0          */
        pl[at++] = 0;                               /* not cropped       */
        at += put16(pl + at, 112);
        at += put16(pl + at, 190);
    }
    n += segment(out + n, 0x16, pl, at);
    /* The window. */
    at = 0;
    pl[at++] = 1;
    pl[at++] = 0;
    at += put16(pl + at, 112);
    at += put16(pl + at, 190);
    at += put16(pl + at, 96);
    at += put16(pl + at, 24);
    n += segment(out + n, 0x17, pl, at);
    if (objects) {
        /* The palette: 1 white, 2 black, 3 white at half (Y, Cr, Cb, A). */
        at = 0;
        pl[at++] = 0;
        pl[at++] = 0;
        static const uint8_t colours[3][5] = { { 1, 235, 128, 128, 255 }, { 2, 16, 128, 128, 255 },
                                               { 3, 235, 128, 128, 128 } };
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 5; k++)
                pl[at++] = colours[i][k];
        n += segment(out + n, 0x14, pl, at);
        /* The object: its size and its rows. */
        uint8_t rle[24 * 16];
        size_t rn = 0;
        for (int y = 0; y < 24; y++)
            rn += pgs_row(rle + rn, y);
        at = 0;
        at += put16(pl + at, 0);                    /* object 0          */
        pl[at++] = 0;                               /* version           */
        pl[at++] = 0xC0;                            /* first and last    */
        size_t data = rn + 4;
        pl[at++] = (uint8_t)(data >> 16);
        pl[at++] = (uint8_t)(data >> 8);
        pl[at++] = (uint8_t)data;
        at += put16(pl + at, 96);
        at += put16(pl + at, 24);
        memcpy(pl + at, rle, rn);
        at += rn;
        n += segment(out + n, 0x15, pl, at);
    }
    n += segment(out + n, 0x80, pl, 0);             /* the end           */
    return n;
}

static int decode_pgs(AVCodecContext *c, const uint8_t *data, size_t size, int64_t pts,
                      AVSubtitle *sub)
{
    AVPacket *pkt = av_packet_alloc();
    if (pkt == NULL || av_new_packet(pkt, (int)size) < 0) {
        av_packet_free(&pkt);
        return -1;
    }
    memcpy(pkt->data, data, size);
    pkt->pts = pkt->dts = pts;
    int got = 0;
    int err = avcodec_decode_subtitle2(c, sub, &got, pkt);
    av_packet_free(&pkt);
    return err < 0 ? -1 : got;
}

static uint32_t pixel(const struct gfx_surface *s, int x, int y)
{
    return s->pixels[(size_t)y * s->stride + x] & 0xFFFFFF;
}

static bool light(uint32_t p) { return ((p >> 16) & 0xFF) > 0xF0 && ((p >> 8) & 0xFF) > 0xF0 && (p & 0xFF) > 0xF0; }
static bool dark(uint32_t p)  { return ((p >> 16) & 0xFF) < 0x18 && ((p >> 8) & 0xFF) < 0x18 && (p & 0xFF) < 0x18; }

static void check_bitmap_subtitles(void)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_HDMV_PGS_SUBTITLE);
    CHECK(codec != NULL, "the PGS decoder is built in");
    CHECK(avcodec_find_decoder(AV_CODEC_ID_DVD_SUBTITLE) != NULL, "the DVD decoder is built in");
    if (codec == NULL)
        return;
    AVCodecContext *c = avcodec_alloc_context3(codec);
    if (c == NULL || avcodec_open2(c, codec, NULL) < 0) {
        CHECK(false, "the PGS decoder opens");
        avcodec_free_context(&c);
        return;
    }
    c->pkt_timebase = (AVRational){ 1, 1000 };
    static uint8_t set[4096];
    size_t n = pgs_display_set(set, 1);
    AVSubtitle sub;
    memset(&sub, 0, sizeof sub);
    int got = decode_pgs(c, set, n, 1000, &sub);
    CHECK(got == 1 && sub.num_rects == 1, "PGS: one picture (%d, %u rects)", got, sub.num_rects);
    struct bitmap_sub b;
    memset(&b, 0, sizeof b);
    if (got == 1 && sub.num_rects == 1) {
        const AVSubtitleRect *r = sub.rects[0];
        CHECK(r->x == 112 && r->y == 190 && r->w == 96 && r->h == 24,
              "PGS: at %d,%d, %dx%d", r->x, r->y, r->w, r->h);
        CHECK(bitmap_from_avsub(&sub, c->width, c->height, 0, 0, 1.0, NAN, &b) == 1,
              "PGS: kept");
        CHECK(b.canvas_w == 320 && b.canvas_h == 240, "PGS: its canvas %dx%d", b.canvas_w,
              b.canvas_h);
    }
    avsubtitle_free(&sub);
    /* Cut short, then damaged: nothing breaks, nothing shown. */
    for (size_t cut = 1; cut < n; cut += 37) {
        memset(&sub, 0, sizeof sub);
        if (decode_pgs(c, set, cut, 1500, &sub) > 0)
            avsubtitle_free(&sub);
    }
    avcodec_flush_buffers(c);
    memset(&sub, 0, sizeof sub);
    n = pgs_display_set(set, 0);
    got = decode_pgs(c, set, n, 2500, &sub);
    struct bitmap_sub clear;
    CHECK(got == 1 && bitmap_from_avsub(&sub, c->width, c->height, 0, 0, 2.5, NAN, &clear) == 0,
          "PGS: the empty set clears (%d)", got);
    avsubtitle_free(&sub);
    avcodec_free_context(&c);

    /* The list: shown from its start until the next one. */
    struct bitmap_list l;
    memset(&l, 0, sizeof l);
    struct bitmap_sub copy;
    memset(&copy, 0, sizeof copy);
    CHECK(b.count == 0 || bitmap_sub_copy(&copy, &b) == 0, "a copy");
    CHECK(bitmap_list_add(&l, &b) && b.count == 0, "added (and taken)");
    const struct bitmap_sub *at = bitmap_list_at(&l, 1.5);
    CHECK(at != NULL && at->id != 0, "shown at 1.5 s");
    CHECK(bitmap_list_at(&l, 0.9) == NULL, "not before its start");
    CHECK(bitmap_list_at(&l, 20.0) != NULL && bitmap_list_at(&l, 40.0) == NULL,
          "no end and nothing after it: 30 s at most");
    CHECK(bitmap_list_add(&l, &clear), "the clear one");
    CHECK(bitmap_list_at(&l, 2.4) != NULL && bitmap_list_at(&l, 2.6) == NULL,
          "cleared at 2.5 s");
    CHECK(l.count == 1, "a clear one is not kept: %zu", l.count);

    /* Drawn over a blue picture twice its size (640 x 480): white inside,
     * the black frame, half white over blue, the rest untouched. */
    static uint32_t pixels[640 * 480];
    for (size_t i = 0; i < 640 * 480; i++)
        pixels[i] = 0x000080;
    struct gfx_surface s;
    gfx_surface_init(&s, pixels, 640, 480, 640);
    struct bitmap_cache cache;
    memset(&cache, 0, sizeof cache);
    draw_bitmap_subtitle(&s, 0, 0, 640, 480, &copy, &cache);
    CHECK(light(pixel(&s, 2 * 150, 2 * 202)), "white inside: %06x", pixel(&s, 300, 404));
    CHECK(dark(pixel(&s, 2 * 112 + 1, 2 * 202)), "the black frame: %06x", pixel(&s, 225, 404));
    uint32_t half = pixel(&s, 2 * (112 + 2 + 84 + 4), 2 * 202);
    CHECK(((half >> 16) & 0xFF) > 0x60 && ((half >> 16) & 0xFF) < 0xA0 && (half & 0xFF) > 0xA0,
          "half white over blue: %06x", half);
    CHECK(pixel(&s, 100, 100) == 0x000080 && pixel(&s, 2 * 112 - 3, 2 * 202) == 0x000080,
          "outside it: untouched");
    /* Between black bars (a 640 x 360 picture at y 60): it moves with it. */
    for (size_t i = 0; i < 640 * 480; i++)
        pixels[i] = 0x000080;
    draw_bitmap_subtitle(&s, 0, 60, 640, 360, &copy, &cache);
    CHECK(light(pixel(&s, 300, 60 + 202 * 360 / 240)), "on a letterboxed picture");
    CHECK(pixel(&s, 300, 2 * 202) == 0x000080, "not where the full-height one was");
    bitmap_cache_free(&cache);

    /* Hostile rectangles are left out: off the canvas, no colours, too big. */
    AVSubtitleRect bad = { 0 };
    AVSubtitleRect *rects[1] = { &bad };
    AVSubtitle hand = { .num_rects = 1, .rects = rects };
    static uint8_t idx[16 * 16];
    static uint32_t pal[4] = { 0, 0xFFFFFFFF, 0, 0 };
    bad.type = SUBTITLE_BITMAP;
    bad.data[0] = idx;
    bad.data[1] = (uint8_t *)pal;
    bad.linesize[0] = 16;
    bad.w = 16; bad.h = 16; bad.nb_colors = 4;
    bad.x = 310; bad.y = 0;
    struct bitmap_sub h;
    CHECK(bitmap_from_avsub(&hand, 320, 240, 0, 0, 0, NAN, &h) == 0, "off the canvas: out");
    bad.x = 0; bad.nb_colors = 0;
    CHECK(bitmap_from_avsub(&hand, 320, 240, 0, 0, 0, NAN, &h) == 0, "no colours: out");
    bad.nb_colors = 4; bad.linesize[0] = 8;
    CHECK(bitmap_from_avsub(&hand, 320, 240, 0, 0, 0, NAN, &h) == 0, "rows too short: out");
    bad.linesize[0] = 16;
    CHECK(bitmap_from_avsub(&hand, 0, 0, 0, 0, 0, NAN, &h) < 0, "no canvas at all: refused");
    CHECK(bitmap_from_avsub(&hand, 0, 0, 320, 240, 0, NAN, &h) == 1 && h.canvas_w == 320,
          "no canvas of its own: the film's");
    bitmap_sub_free(&h);
    /* Bounded: at most VIDEO_BITMAPS_MAX kept, the oldest going. */
    for (int i = 0; i < VIDEO_BITMAPS_MAX + 10; i++) {
        if (bitmap_from_avsub(&hand, 320, 240, 0, 0, 10.0 + i, NAN, &h) == 1)
            bitmap_list_add(&l, &h);
        bitmap_sub_free(&h);
    }
    CHECK(l.count == VIDEO_BITMAPS_MAX, "kept: %zu", l.count);
    CHECK(bitmap_list_at(&l, 10.0 + VIDEO_BITMAPS_MAX + 9.5) != NULL &&
          bitmap_list_at(&l, 10.5) == NULL, "the newest kept, the oldest gone");
    bitmap_list_free(&l);
    bitmap_sub_free(&copy);
}

/* A clip with a picture subtitle track (tests/make-video-clips.py: the
 * box above, from 0.2 s to 0.9 s): chosen, it is shown at 0.5 s and gone
 * at 1.2 s. */
static void check_bitmap_clip(const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st;
    if (stat(path, &st) != 0) {
        printf("video selftest: %s not made (the build machine's ffmpeg): skipped\n", name);
        return;
    }
    struct engine e;
    struct engine_options opt = { .volume = 0, .muted = true };
    char why[256];
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        CHECK(false, "%s opens: %s", name, why);
        return;
    }
    CHECK(e.sub_count == 1 && strstr(e.sub_tracks[0].label, "pictures") != NULL,
          "%s: one picture track (%d)", name, e.sub_count);
    if (e.sub_count >= 1)
        engine_choose_subtitle(&e, e.sub_tracks[0].index);
    struct picture cur = { 0 };
    struct bitmap_sub b;
    memset(&b, 0, sizeof b);
    uint64_t id = 0;
    bool shown = false, gone = false;
    engine_seek(&e, 0.0);
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    while (seconds_now() < limit && !gone) {
        double clock = engine_clock(&e, uptime_ns());
        engine_pick(&e, clock, &cur);
        if (!engine_waiting(&e)) {
            double t = clock - e.start;
            uint64_t now = engine_bitmap_subtitle(&e, clock, id, &b);
            if (now != 0) {
                id = now;
                if (t >= 0.4 && t <= 0.8 && b.count == 1 && b.rects[0].w >= 90 &&
                    b.rects[0].w <= 100 && b.rects[0].h >= 20 && b.rects[0].h <= 28)
                    shown = true;
            }
            if (t >= 1.2) {
                gone = now == 0;
                break;
            }
        }
        nap_ms(4);
    }
    CHECK(shown, "%s: the picture subtitle at 0.5 s (%u rects, %dx%d)", name, b.count,
          b.count ? b.rects[0].w : 0, b.count ? b.rects[0].h : 0);
    CHECK(gone, "%s: gone at 1.2 s", name);
    bitmap_sub_free(&b);
    picture_release(&cur);
    engine_close(&e);
}

/* ------------------------------------------------------- 4. the .srt file */

static bool copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    bool ok = in != NULL && out != NULL;
    char buffer[16384];
    size_t n;
    while (ok && (n = fread(buffer, 1, sizeof buffer, in)) > 0)
        ok = fwrite(buffer, 1, n, out) == n;
    if (in)
        fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    return ok;
}

static bool write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return false;
    bool ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok;
}

static void check_external_srt(const char *dir)
{
    char from[1024];
    snprintf(from, sizeof from, "%s/h264-aac.flv", dir);
    mkdir(TMP_DIR, 0755);
    bool ok = copy_file(from, TMP_DIR "/clip.flv");
    CHECK(ok, "copied h264-aac.flv to " TMP_DIR);
    if (!ok)
        return;
    static const char *const files[2] = {
        "1\n00:00:00,200 --> 00:00:00,900\nBeside the clip: \xC3\xBC\n",
        "1\n00:00:00,200 --> 00:00:00,900\nBeside the clip: \xFC\n",
    };
    for (int pass = 0; pass < 2; pass++) {
        CHECK(write_text(TMP_DIR "/clip.srt", files[pass]), "wrote clip.srt");
        struct engine e;
        struct engine_options opt = { .volume = 0, .muted = true };
        char why[256];
        if (engine_open(&e, TMP_DIR "/clip.flv", &opt, false, why, sizeof why) < 0) {
            CHECK(false, "clip.flv opens: %s", why);
            break;
        }
        struct picture cur = { 0 };
        CHECK(e.sub_choice == SUB_EXTERNAL, "the .srt is chosen by itself");
        CHECK(e.external_latin1 == (pass == 1), "its encoding: %s",
              e.external_latin1 ? "Latin-1" : "UTF-8");
        char text[VIDEO_TEXT_MAX];
        subtitle_at_half(&e, &cur, text, sizeof text);
        CHECK(strcmp(text, "Beside the clip: \xC3\xBC") == 0, "the .srt's text: \"%s\"", text);
        printf("ok   clip.flv with clip.srt (%s): \"%s\"\n", pass ? "Latin-1" : "UTF-8", text);
        picture_release(&cur);
        engine_close(&e);
    }
    remove(TMP_DIR "/clip.srt");
    remove(TMP_DIR "/clip.flv");
    rmdir(TMP_DIR);
}

/* ------------------------------------------------ 1b. the resume key */

/* resume.c (K346): a film's place is kept under a key of its size and
 * both ends, so a rename or move keeps it; a changed file does not match;
 * an old path entry still does. Files of its own, in /tmp. */
static bool write_pattern(const char *path, size_t size, unsigned seed)
{
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return false;
    bool ok = true;
    for (size_t i = 0; i < size && ok; i++)
        ok = fputc((int)((i * 131 + seed) & 0xFF), f) != EOF;
    return fclose(f) == 0 && ok;
}

/* ------------------------------------------------------------ equaliser */

/* A sine of `hz` at `amp` (of full scale), stereo, after `warm` frames
 * through f; its RMS over the next `frames` frames (left channel). */
static double eq_rms(struct eq_filter *f, double hz, double amp)
{
    enum { WARM = 4800, FRAMES = 9600 };
    static int16_t buf[2 * (WARM + FRAMES)];
    for (int i = 0; i < WARM + FRAMES; i++) {
        int16_t v = (int16_t)lrint(amp * 32767.0 * sin(2 * M_PI * hz * i / VIDEO_RATE));
        buf[2 * i] = buf[2 * i + 1] = v;
    }
    eq_process(f, buf, WARM + FRAMES);
    double sum = 0;
    for (int i = WARM; i < WARM + FRAMES; i++)
        sum += (double)buf[2 * i] * buf[2 * i];
    return sqrt(sum / FRAMES) / 32767.0;
}

static void check_equalizer(void)
{
    struct eq_settings s = { 0 };
    struct eq_filter f = { 0 };
    /* off, and on but flat: the samples are not touched at all */
    int16_t a[64], b[64];
    for (int i = 0; i < 64; i++)
        a[i] = b[i] = (int16_t)(i * 997 - 30000);
    eq_design(&f, &s, VIDEO_RATE);
    eq_process(&f, a, 32);
    s.on = true;
    eq_design(&f, &s, VIDEO_RATE);
    eq_process(&f, a, 32);
    CHECK(!f.active && memcmp(a, b, sizeof a) == 0, "a flat equaliser leaves the sound bit for bit");
    /* +12 dB at 1 kHz: a 1 kHz tone about 4x (12 dB) louder, 31 Hz and
     * 16 kHz tones about as they were */
    s.gain[5] = 12;
    eq_design(&f, &s, VIDEO_RATE);
    double at = eq_rms(&f, 1000, 0.05) / (0.05 / sqrt(2));
    eq_reset(&f);
    double low = eq_rms(&f, 40, 0.05) / (0.05 / sqrt(2));
    eq_reset(&f);
    double high = eq_rms(&f, 15000, 0.05) / (0.05 / sqrt(2));
    CHECK(at > 3.6 && at < 4.4, "+12 dB at 1 kHz: 1 kHz x%.2f (about 4)", at);
    CHECK(low > 0.9 && low < 1.15 && high > 0.9 && high < 1.15,
          "+12 dB at 1 kHz leaves 40 Hz (x%.2f) and 15 kHz (x%.2f)", low, high);
    /* -12 dB at 1 kHz: a quarter */
    s.gain[5] = -12;
    eq_design(&f, &s, VIDEO_RATE);
    eq_reset(&f);
    at = eq_rms(&f, 1000, 0.5) / (0.5 / sqrt(2));
    CHECK(at > 0.2 && at < 0.3, "-12 dB at 1 kHz: x%.2f (about 0.25)", at);
    /* past full scale: clipped, never wrapped round to the other sign */
    memset(s.gain, 0, sizeof s.gain);
    s.preamp = 12;
    eq_design(&f, &s, VIDEO_RATE);
    int16_t loud[4] = { 30000, -30000, 20000, -20000 };
    eq_process(&f, loud, 2);
    CHECK(loud[0] == 32767 && loud[1] == -32768 && loud[2] == 32767 && loud[3] == -32768,
          "the preamp clips at full scale (%d %d %d %d)", loud[0], loud[1], loud[2], loud[3]);
    /* presets, and nonsense put in range */
    struct eq_settings p;
    eq_preset(1, &p);
    CHECK(p.on && eq_preset_of(&p) == 1 && p.gain[0] == 6 && p.preamp == -3,
          "the Bass preset: its gains and a preamp of -3 dB");
    eq_preset(0, &p);
    CHECK(eq_preset_of(&p) == 0 && p.preamp == 0, "Flat is all 0 dB");
    eq_preset(99, &p);
    CHECK(eq_preset_of(&p) == 0, "an unknown preset is Flat");
    p.gain[3] = 1;
    CHECK(eq_preset_of(&p) == -1, "changed gains are Custom");
    p.gain[0] = 100;
    p.gain[1] = -100;
    p.preamp = 50;
    eq_clamp(&p);
    CHECK(p.gain[0] == EQ_GAIN_MAX && p.gain[1] == -EQ_GAIN_MAX && p.preamp == EQ_GAIN_MAX,
          "out of range is clamped");
    /* a band too near half the rate is left out, not made unstable */
    memset(&s, 0, sizeof s);
    s.on = true;
    s.gain[9] = 12;
    eq_design(&f, &s, 32000);
    CHECK(f.live == 0 && !f.active, "16 kHz at a 32 kHz rate: left out");
}

static void check_resume_key(void)
{
    mkdir(TMP_DIR, 0755);
    char a[RESUME_KEY_MAX], b[RESUME_KEY_MAX], c[RESUME_KEY_MAX];
    /* Over two 64 KiB parts (a middle that is not read), and a small one. */
    bool wrote = write_pattern(TMP_DIR "/film.mkv", 300000, 7) &&
                 write_pattern(TMP_DIR "/other.mkv", 300000, 8) &&
                 write_pattern(TMP_DIR "/small.ts", 1000, 7);
    CHECK(wrote, "resume key: wrote its files");
    if (!wrote)
        goto out;
    CHECK(resume_key(TMP_DIR "/film.mkv", a, sizeof a) && strncmp(a, "id:300000:", 10) == 0,
          "resume key: \"%s\"", a);
    CHECK(rename(TMP_DIR "/film.mkv", TMP_DIR "/Renamed film.mkv") == 0, "renamed");
    CHECK(resume_key(TMP_DIR "/Renamed film.mkv", b, sizeof b) && strcmp(a, b) == 0,
          "resume key: the same after a rename (%s, %s)", a, b);
    CHECK(resume_key(TMP_DIR "/other.mkv", c, sizeof c) && strcmp(a, c) != 0,
          "resume key: another file of the same size differs");
    CHECK(resume_key(TMP_DIR "/small.ts", c, sizeof c) && strncmp(c, "id:1000:", 8) == 0,
          "resume key of a small file: \"%s\"", c);
    CHECK(!resume_key(TMP_DIR "/missing.mkv", c, sizeof c) && c[0] == '\0',
          "resume key: none for a missing file");
    CHECK(!resume_key(TMP_DIR, c, sizeof c), "resume key: none for a folder");
    CHECK(!resume_key(TMP_DIR "/other.mkv", c, 10) && c[0] == '\0',
          "resume key: none when it does not fit");
    const char *entries[3] = { "/disk/Films/Old.mkv", b, "id:5:0000000000000005" };
    CHECK(resume_find(entries, 3, a, "/elsewhere/x.mkv") == 1, "found by key");
    CHECK(resume_find(entries, 3, "", "/disk/Films/Old.mkv") == 0, "an old path entry");
    CHECK(resume_find(entries, 3, "id:1:1", "/disk/Films/New.mkv") == -1, "not there");
    /* A key never matches as a path, nor a path as a key. */
    CHECK(resume_find(entries, 3, "/disk/Films/Old.mkv", "id:5:0000000000000005") == -1,
          "keys and paths kept apart");
out:
    remove(TMP_DIR "/film.mkv");
    remove(TMP_DIR "/Renamed film.mkv");
    remove(TMP_DIR "/other.mkv");
    remove(TMP_DIR "/small.ts");
    rmdir(TMP_DIR);
}

/* --------------------------------------------- 1c. the file chooser */

/* K341: "Open..." asks the system's chooser. The request itself is
 * checked by the same code the desktop checks it with (wm/choose.c), so
 * a name ending the desktop would refuse fails here, not on the Legion;
 * and the folder it starts in. (The chooser's window, driven with keys,
 * is Kovalen's desktop_chooser_test.c; the player's use of it is a check
 * on the desktop by hand: docs in the K341 row.) */
static void check_chooser_request(void)
{
    struct wm_choose m;
    memset(&m, 0, sizeof m);
    m.header.type = WM_CHOOSE;
    m.request = 1;
    m.mode = WM_CHOOSE_OPEN;
    size_t n = strlen(chooser_types());
    CHECK(n < sizeof m.types, "the chooser's types fit: %zu bytes", n);
    if (n < sizeof m.types)
        memcpy(m.types, chooser_types(), n + 1);
    CHECK(wm_choose_fields_ok(&m), "the desktop takes the chooser's request (\"%s\")",
          chooser_types());
    CHECK(strstr(chooser_types(), "mkv") != NULL && strstr(chooser_types(), "m2ts") != NULL,
          "it offers the films");
    char folder[64];
    chooser_start("/disk/Films/A film.mkv", folder, sizeof folder);
    CHECK(strcmp(folder, "/disk/Films") == 0, "starts in the film's folder: \"%s\"", folder);
    chooser_start("/a.mkv", folder, sizeof folder);
    CHECK(strcmp(folder, "/") == 0, "a film at the root: \"%s\"", folder);
    chooser_start("", folder, sizeof folder);
    CHECK(folder[0] == '\0', "no film: the chooser's own place");
    chooser_start("relative.mkv", folder, sizeof folder);
    CHECK(folder[0] == '\0', "a relative path: the chooser's own place");
    chooser_start("/disk/a-folder-name-longer-than-sixteen/x.mkv", folder, 16);
    CHECK(folder[0] == '\0', "a folder too long to hold: the chooser's own place");
}

/* --------------------------------------------------------- 5. damaged clips */

/* 5b. Files in the formats Kovalen's FFmpeg leaves out on purpose
 * (Kovalen's K1164, av_removed.h; the test disk's Kovalen/avremoved,
 * made by tests/make-video-clips.py): each is refused with the sentence
 * that names its format and the rule - the container FFmpeg can no
 * longer open (RealMedia, raw H.261) by its first bytes, a removed
 * picture decoder in a kept container (Cinepak, MS-MPEG-4 v2 in AVI) by
 * its stream, and a removed picture beside sound that still decodes
 * (SVQ1 with PCM in MOV) refused too, not played as sound alone. */
static void check_removed(void)
{
    static const struct { const char *name, *format; } cases[] = {
        { "rv20-ra144.rm", "RealMedia video" },
        { "h261.h261", "H.261 video" },
        { "cinepak.avi", "Cinepak video" },
        { "msmpeg4v2.avi", "MS-MPEG-4 v2 video" },
        { "svq1-pcm.mov", "Sorenson video" },
    };
    int present = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char path[512];
        struct stat st;
        snprintf(path, sizeof path, "%s/%s", REMOVED_DIR, cases[i].name);
        if (stat(path, &st) != 0) {
            printf("video selftest: no %s (the build machine's ffmpeg could not make it)\n",
                   path);
            continue;
        }
        present++;
        struct engine e;
        struct engine_options opt = { .fast = true };
        char why[256] = "";
        char want[160];
        snprintf(want, sizeof want, "%s is not supported: its decoders were removed for "
                 "security.", cases[i].format);
        int err = engine_open(&e, path, &opt, false, why, sizeof why);
        if (err == 0)
            engine_close(&e);
        CHECK(err < 0 && strcmp(why, want) == 0, "%s: wanted the refusal \"%s\", got \"%s\"",
              cases[i].name, want, err < 0 ? why : "(it opened)");
    }
    printf("video selftest: %d files in removed formats refused by name\n", present);
}

static void check_damaged(const char *dir)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        printf("video selftest: no %s: the damaged clips skipped\n", dir);
        return;
    }
    int files = 0, refused = 0;
    long pictures = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.')
            continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, ent->d_name);
        files++;
        struct engine e;
        struct engine_options opt = { .fast = true };
        char why[256];
        if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
            refused++;
            CHECK(why[0] != '\0', "%s: refused without a word", ent->d_name);
            continue;
        }
        struct scaler sc = { .flags = SWS_BILINEAR };
        struct picture cur = { 0 };
        double limit = seconds_now() + BAD_LIMIT_MS / 1000.0;
        long n = 0;
        bool ended = false;
        while (seconds_now() < limit) {
            if (engine_take(&e, &cur)) {
                if (n++ % 4 == 0)
                    picture_has_content(&sc, cur.frame);    /* the scaler survives it */
                continue;
            }
            if ((ended = engine_ended(&e)))
                break;
            nap_ms(2);
        }
        CHECK(ended, "%s: ends by itself", ent->d_name);
        pictures += n;
        picture_release(&cur);
        scaler_free(&sc);
        engine_close(&e);
    }
    closedir(d);
    CHECK(files > 0, "damaged clips in %s", dir);
    printf("ok   %d damaged clips each ended by itself (%d refused, %ld pictures decoded)\n",
           files, refused, pictures);
}

/* ------------------------------------------------ 7. stopping before the end */

#define TONE_PATH   TMP_DIR "/tone.wav"
#define TONE_RATE   8000
#define TONE_S      30
#define FAULT_AFTER 10                  /* packets read well before the fault */

static void put_le(uint8_t *p, uint32_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* TONE_S seconds of a quiet 8 kHz mono 16-bit tone as a WAV file: a file
 * to play without the test disk's clips (the wav reader and its PCM
 * decoder are always in the player). */
static bool write_tone(const char *path)
{
    uint32_t data = TONE_RATE * TONE_S * 2;
    uint8_t head[44] = "RIFF....WAVEfmt ";
    put_le(head + 4, 36 + data, 4);
    put_le(head + 16, 16, 4);                       /* the fmt chunk's size */
    put_le(head + 20, 1, 2);                        /* PCM */
    put_le(head + 22, 1, 2);                        /* one channel */
    put_le(head + 24, TONE_RATE, 4);
    put_le(head + 28, TONE_RATE * 2, 4);            /* bytes a second */
    put_le(head + 32, 2, 2);                        /* bytes a frame */
    put_le(head + 34, 16, 2);                       /* bits a sample */
    memcpy(head + 36, "data", 4);
    put_le(head + 40, data, 4);
    FILE *f = fopen(path, "wb");
    if (f == NULL)
        return false;
    bool ok = fwrite(head, 1, sizeof head, f) == sizeof head;
    for (uint32_t i = 0; ok && i < data / 2; i++) {
        uint8_t sample[2];
        put_le(sample, (uint16_t)(int16_t)(1000 * sin(i * 2 * M_PI * 440 / TONE_RATE)), 2);
        ok = fwrite(sample, 1, 2, f) == 2;
    }
    return fclose(f) == 0 && ok;
}

struct stop_result {
    bool             opened, ended, cleared;
    enum engine_stop stop;
    char             why[200];
};

/* `path` played as fast as it decodes, with `fault` made after `after`
 * packets, until all of it is read and decoded (or the limit). Then a
 * seek: does it clear the reason? */
static void play_with_fault(const char *path, enum engine_fault fault, long after,
                            struct stop_result *r)
{
    memset(r, 0, sizeof *r);
    struct engine e;
    struct engine_options opt = { .fast = true, .fault = fault, .fault_after = after };
    if (engine_open(&e, path, &opt, false, r->why, sizeof r->why) < 0)
        return;
    r->opened = true;
    struct picture cur = { 0 };
    double limit = seconds_now() + WAIT_LIMIT_MS / 1000.0;
    while (!r->ended && seconds_now() < limit) {
        if (engine_take(&e, &cur))
            continue;
        pthread_mutex_lock(&e.lock);
        r->ended = e.read_eof && (e.video_index < 0 || (e.video_eof && e.picture_count == 0)) &&
                   (e.audio_index < 0 || e.audio_eof);
        pthread_mutex_unlock(&e.lock);
        if (!r->ended)
            nap_ms(2);
    }
    r->ended = r->ended && engine_ended(&e);
    r->stop = engine_stopped(&e, r->why, sizeof r->why);
    engine_seek(&e, 0);
    r->cleared = engine_stopped(&e, NULL, 0) == STOP_NONE;
    picture_release(&cur);
    engine_close(&e);
}

/* One fault: it ends, stopped for `expect`, with a sentence saying so. */
static void check_fault(const char *path, const char *name, enum engine_fault fault, long after,
                        enum engine_stop expect, const char *words)
{
    static const char *const names[] = { "none", "memory", "read", "damaged", "decode" };
    struct stop_result r;
    play_with_fault(path, fault, after, &r);
    int before = failures;
    CHECK(r.opened, "%s opens: %s", name, r.why);
    if (!r.opened)
        return;
    CHECK(r.ended, "%s (fault %d): it ends", name, (int)fault);
    CHECK(r.stop == expect, "%s (fault %d): stopped for %s, not %s", name, (int)fault,
          names[r.stop], names[expect]);
    CHECK(strstr(r.why, words) != NULL, "%s (fault %d): \"%s\" says \"%s\"", name, (int)fault,
          r.why, words);
    CHECK(r.cleared, "%s (fault %d): a seek clears the reason", name, (int)fault);
    printf("%s %s, %s: %s\n", failures == before ? "ok  " : "FAIL", name,
           expect == STOP_NONE ? "played to its end" : names[expect],
           r.why[0] ? r.why : "(no reason: the real end)");
}

/* A read error, an allocation that fails and a decoder failing on every
 * packet each stop the film with the reason; the real end gives none. */
static void check_stops(const char *av, bool clips)
{
    mkdir(TMP_DIR, 0755);
    bool ok = write_tone(TONE_PATH);
    CHECK(ok, "wrote " TONE_PATH);
    if (ok) {
        check_fault(TONE_PATH, "tone.wav", FAULT_NONE, 0, STOP_NONE, "");
        check_fault(TONE_PATH, "tone.wav", FAULT_READ, FAULT_AFTER, STOP_READ,
                    "the disk could not be read");
        check_fault(TONE_PATH, "tone.wav", FAULT_MEMORY, FAULT_AFTER, STOP_MEMORY,
                    "ran out of memory");
        check_fault(TONE_PATH, "tone.wav", FAULT_DECODE, FAULT_AFTER, STOP_DECODE,
                    "the sound could not be decoded");
    }
    remove(TONE_PATH);
    rmdir(TMP_DIR);
    if (!clips)
        return;
    /* With a picture too: its reader and its decoder. */
    char clip[1024];
    snprintf(clip, sizeof clip, "%s/h264-aac-movtext.mp4", av);
    check_fault(clip, "h264-aac-movtext.mp4", FAULT_READ, FAULT_AFTER, STOP_READ,
                "the disk could not be read");
    check_fault(clip, "h264-aac-movtext.mp4", FAULT_MEMORY, FAULT_AFTER, STOP_MEMORY,
                "ran out of memory");
    check_fault(clip, "h264-aac-movtext.mp4", FAULT_DECODE, 0, STOP_DECODE,
                "could not be decoded");
}

/* ------------------------------------------------- the player as a whole */

/* argv run as a child (the program itself), at most ms; its exit code,
 * or -1 if it could not start, -2 if it hung and was stopped. */
static int run_self(const char *const *argv, long ms)
{
    const char *self = (const char *)getauxval(AT_EXECFN);
    if (self == NULL || self[0] == '\0')
        return -1;
    pid_t pid;
    if (posix_spawn(&pid, self, NULL, NULL, (char *const *)argv, NULL) != 0)
        return -1;
    for (long waited = 0;; waited += 50) {
        int status;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid)
            return WIFEXITED(status) ? WEXITSTATUS(status) : -2;
        if (got < 0)
            return -1;
        if (waited >= ms) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return -2;
        }
        struct timespec t = { 0, 50 * 1000 * 1000 };
        nanosleep(&t, NULL);
    }
}

static void check_as_a_whole(const char *av, bool clips)
{
    const char *help[] = { "video", "--help", NULL };
    CHECK(run_self(help, WAIT_LIMIT_MS) == 0, "video --help");
    const char *wrong[] = { "video", "--loud", NULL };
    CHECK(run_self(wrong, WAIT_LIMIT_MS) == 2, "video --loud is refused");
    const char *two[] = { "video", "a.mkv", "b.mkv", NULL };
    CHECK(run_self(two, WAIT_LIMIT_MS) == 2, "two files are refused");
    fflush(stdout);
    if (!clips)
        return;

    char clip[1024], bench[1024];
    snprintf(clip, sizeof clip, "%s/h264-aac-movtext.mp4", av);
    snprintf(bench, sizeof bench, "%s/bench.mp4", av);
    const char *window[] = { "video", "--selftest", "window", clip, NULL };
    int code = run_self(window, 180000);
    if (code == 3) {
        printf("video selftest: no desktop: the window check and the benchmark skipped\n");
        return;
    }
    CHECK(code == 0, "the window check (exit %d)", code);
    fflush(stdout);
    struct stat st;
    if (stat(bench, &st) == 0) {
        const char *run[] = { "video", "--bench", bench, "0", NULL };
        code = run_self(run, 600000);
        CHECK(code == 0, "the benchmark (exit %d)", code);
    }
}


/* ------------------------------------------------- 9. the window (kui) */

/*
 * THE WINDOW, headless: the same app kui_run shows (main.c's
 * video_app_def), driven the way a person and an agent drive it - kui's
 * key and text events, and kui_act from an agent - with the state and
 * the meaning tree checked, never the view's private parts. The film
 * plays for real (the engine's threads, no sound card); only the window
 * has no screen. Then its pictures, dark and light (golden.h).
 */
#define WIN_W 960
#define WIN_H 600
#define AGENT 7

static uint64_t win_time = 1000;

static void win_step(kui_app *a)
{
    win_time += 40;                     /* the player's tick each step */
    struct kui_event none = { .size = sizeof none, .time_ms = win_time };
    kui_app_tick(a, win_time);
    kui_app_event(a, &none);
    kui_app_frame(a, WIN_W, WIN_H);
}

/* Steps, napping between them, until `done` or `ms` of real time. */
static bool win_until(kui_app *a, bool (*done)(void), unsigned ms)
{
    double end = seconds_now() + ms / 1000.0;
    while (seconds_now() < end) {
        win_step(a);
        if (done())
            return true;
        nap_ms(10);
    }
    return done();
}

static void win_key(kui_app *a, uint32_t key, uint32_t mods)
{
    win_time += 5;
    struct kui_event e = { .size = sizeof e, .kind = KUI_EV_KEY_DOWN, .key = key,
                           .modifiers = mods, .time_ms = win_time };
    kui_app_event(a, &e);
    win_step(a);
}

static void win_text(kui_app *a, const char *text)
{
    win_time += 5;
    struct kui_event e = { .size = sizeof e, .kind = KUI_EV_TEXT, .text = text,
                           .text_len = (uint32_t)strlen(text), .time_ms = win_time };
    kui_app_event(a, &e);
    win_step(a);
}

static int win_act(kui_app *a, kui_id id, enum kui_source source)
{
    int r = kui_act(kui_app_ui(a), id, KUI_ACT_PRESS, source,
                    source == KUI_SOURCE_AGENT ? AGENT : 0);
    win_step(a);
    return r;
}

static bool win_meaning_has(kui_app *a, const char *what)
{
    static char meaning[256 * 1024];
    size_t n = kui_meaning(kui_app_ui(a), meaning, sizeof meaning);
    if (n == 0 || n >= sizeof meaning)
        return false;
    meaning[n] = '\0';
    return strstr(meaning, what) != NULL;
}

static bool have_picture(void) { return player_picture() != NULL; }
static double step_from;
static bool stepped_on(void)
{
    const struct picture *p = player_picture();
    return p != NULL && p->pts > step_from + 1e-6;
}

static bool near_start(void)
{
    const struct picture *p = player_picture();
    return p != NULL && p->pts - player_engine()->start < 0.5;
}

static bool stepped_back(void)
{
    const struct picture *p = player_picture();
    return p != NULL && p->pts <= step_from + 1e-6;
}

/* State a scene set from outside: a message, so the view is described
 * again (kui describes it only after one). */
static void win_poke(kui_app *a)
{
    struct kui_msg m = { .size = sizeof m, .msg = MSG_CHOICES, .source = KUI_SOURCE_PROGRAM };
    kui_app_deliver(a, &m);
    win_step(a);
}
static bool have_folder(void) { return player_playlist_at() >= 0; }
static bool moving_from_start(void) { return player_position() >= 0.4 && player_position() < 1.9; }
static bool near_end_playing(void) { return player_position() >= 1.7 && !player_ended(); }
static bool past_two(void) { return player_position() >= 1.5 && player_position() < 3.5; }
static bool near_one(void) { return player_position() >= 0.5 && player_position() < 2.0; }

static kui_app *win_open(const char *file, bool dark)
{
    player_reset();
    ui_s.headless = true;
    video_set_start_file(file);
    struct kui_app_def def = video_app_def(WIN_W, WIN_H);
    def.theme = kui_system_theme(dark);
    kui_app *a = NULL;
    int r = kui_app_create(&def, &a);
    CHECK(r == 0, "the window, headless: %s", error_name(r < 0 ? -r : 0));
    if (r < 0)
        return NULL;
    win_step(a);
    return a;
}

static void win_close(kui_app *a)
{
    kui_app_destroy(a);
    player_end();
    player_reset();
    video_set_start_file(NULL);
}

/* View: the menu bar and the bottom bar hidden and shown, from the
 * keys, the View menu and the right-click menu's View submenu; while the
 * menu bar is hidden, F10 and Alt+letter show it for a moment (the owner,
 * 29 December 2026). */
static void check_view_parts(kui_app *a)
{
    kui_ui *ui = kui_app_ui(a);
    struct gfx_rect r, before, after;
    CHECK(kui_rect_of(ui, ui_menu_title_id(MENU_FILE), &r) && kui_rect_of(ui, ui_seek_id(), &r),
          "the menu bar and the bottom bar show");
    CHECK(kui_rect_of(ui, ui_picture_id(), &before), "the picture is laid out");
    CHECK(win_act(a, ui_command_id(CMD_MENU_BAR), KUI_SOURCE_AGENT) == -EACCES &&
          win_act(a, ui_command_id(CMD_BOTTOM_BAR), KUI_SOURCE_AGENT) == -EACCES &&
          ui_s.menu_bar_shown && ui_s.bottom_bar_shown,
          "an agent can't hide the window's bars (the person's layout)");
    win_key(a, 'm', KUI_MOD_CTRL);
    win_step(a);
    CHECK(!ui_s.menu_bar_shown && !kui_rect_of(ui, ui_menu_title_id(MENU_FILE), &r) &&
          kui_rect_of(ui, ui_picture_id(), &after) && after.h > before.h,
          "Ctrl+M hides the menu bar; the picture takes its room (%d -> %d)", before.h, after.h);
    /* F10: the bar for a moment, the keyboard on File; Esc: gone again */
    win_key(a, KUI_KEY_F10, 0);
    win_step(a);
    win_step(a);
    CHECK(ui_s.menu_peek && kui_rect_of(ui, ui_menu_title_id(MENU_FILE), &r) &&
          kui_focused(ui) == ui_menu_title_id(MENU_FILE),
          "F10 shows the hidden menu bar for a moment, the keyboard on File");
    win_key(a, KUI_KEY_ESCAPE, 0);
    win_step(a);
    win_step(a);
    CHECK(!ui_s.menu_peek && !ui_s.menu_bar_shown &&
          !kui_rect_of(ui, ui_menu_title_id(MENU_FILE), &r), "Esc: hidden again");
    /* Alt+I: View opens on the peeking bar; its Menu bar brings it back */
    win_key(a, 'i', KUI_MOD_ALT);
    win_step(a);
    CHECK(ui_s.menu_peek && ui_s.menu_open == MENU_VIEW,
          "Alt+I opens View while the menu bar is hidden (%d)", ui_s.menu_open);
    CHECK(win_meaning_has(a, "Menu bar") && win_meaning_has(a, "Bottom bar"),
          "View lists the menu bar and the bottom bar");
    CHECK(win_act(a, ui_menu_item_id(CMD_MENU_BAR), KUI_SOURCE_PERSON) == 0 &&
          ui_s.menu_bar_shown && !ui_s.menu_peek && ui_s.menu_open == MENU_NONE,
          "View > Menu bar shows it again for good");
    /* the bottom bar: Ctrl+B, then back from the right-click View submenu */
    win_key(a, 'b', KUI_MOD_CTRL);
    win_step(a);
    CHECK(!ui_s.bottom_bar_shown && !kui_rect_of(ui, ui_seek_id(), &r) &&
          !win_meaning_has(a, "Controls"), "Ctrl+B hides the bottom bar");
    struct kui_msg menu = { .size = sizeof menu, .msg = MSG_PICTURE, .what = KUI_WHAT_MENU,
                            .x = 300, .y = 200, .source = KUI_SOURCE_PERSON };
    kui_app_deliver(a, &menu);
    win_step(a);
    CHECK(ui_s.menu_open == MENU_POPUP && kui_rect_of(ui, ui_popup_view_id(), &r),
          "the right-click menu has View");
    CHECK(win_act(a, ui_popup_view_id(), KUI_SOURCE_AGENT) == 0 && ui_s.popup_view_open,
          "View opens its submenu (an agent may look)");
    win_step(a);
    CHECK(kui_rect_of(ui, ui_popup_view_item_id(CMD_MENU_BAR), &r) &&
          kui_rect_of(ui, ui_popup_view_item_id(CMD_BOTTOM_BAR), &r) &&
          kui_rect_of(ui, ui_popup_view_item_id(CMD_PLAYLIST), &r),
          "the submenu: Menu bar, Bottom bar, Playlist");
    CHECK(win_act(a, ui_popup_view_item_id(CMD_BOTTOM_BAR), KUI_SOURCE_AGENT) == -EACCES &&
          !ui_s.bottom_bar_shown, "an agent can't show it from there either");
    CHECK(win_act(a, ui_popup_view_item_id(CMD_BOTTOM_BAR), KUI_SOURCE_PERSON) == 0 &&
          ui_s.bottom_bar_shown && ui_s.menu_open == MENU_NONE && !ui_s.popup_view_open,
          "the person's Bottom bar there shows it again; the menus close");
    win_step(a);
    CHECK(kui_rect_of(ui, ui_seek_id(), &r) && kui_rect_of(ui, ui_picture_id(), &after) &&
          after.h == before.h, "both bars back, the picture as it was (%d)", after.h);
    /* the playlist from the same submenu (an agent may: it shows the
     * folder's videos) */
    kui_app_deliver(a, &menu);
    win_step(a);
    win_act(a, ui_popup_view_id(), KUI_SOURCE_PERSON);
    bool list = ui_s.playlist_shown;
    CHECK(win_act(a, ui_popup_view_item_id(CMD_PLAYLIST), KUI_SOURCE_AGENT) == 0 &&
          ui_s.playlist_shown != list, "View > Playlist from the right-click menu");
    if (ui_s.playlist_shown != list)
        command_run(CMD_PLAYLIST, KUI_SOURCE_PERSON);
}

/* A click on the picture: nothing (the controls come back); a double-click
 * with the left button: play or pause - and the first click of it starts
 * nothing the second undoes (the owner, 29 December 2026). */
static bool paused_after;
static void picture_click(kui_app *a, int32_t x, int32_t y)
{
    struct kui_event down = { .size = sizeof down, .kind = KUI_EV_POINTER_DOWN, .x = x, .y = y,
                              .button = 1, .time_ms = (win_time += 5) };
    kui_app_event(a, &down);
    struct kui_event up = down;
    up.kind = KUI_EV_POINTER_UP;
    up.time_ms = (win_time += 5);
    kui_app_event(a, &up);
    win_step(a);
    paused_after = player_paused();
}

static void check_double_click(kui_app *a)
{
    struct gfx_rect r;
    if (!kui_rect_of(kui_app_ui(a), ui_picture_id(), &r)) {
        CHECK(false, "the picture is laid out");
        return;
    }
    int32_t x = r.x + r.w / 2, y = r.y + r.h / 2;
    win_time += 1000;                   /* no earlier click counts */
    bool was = player_paused(), full = ui_s.full_screen;
    picture_click(a, x, y);
    CHECK(paused_after == was && ui_s.full_screen == full,
          "a single click neither plays, pauses nor goes full screen");
    picture_click(a, x, y);
    CHECK(paused_after != was && ui_s.full_screen == full,
          "a double-click %s, and stays in the window", was ? "plays" : "pauses");
    win_time += 1000;
    picture_click(a, x, y);
    CHECK(paused_after != was, "a click a second later does nothing");
    picture_click(a, x, y);
    CHECK(paused_after == was, "another double-click %s again", was ? "pauses" : "plays");
}

/* The view checks in a window of their own, the clip paused at its start,
 * so the time they take doesn't run the main window's clip to its end. */
static void check_view_window(const char *av)
{
    char clip[512];
    snprintf(clip, sizeof clip, "%s/h264-aac-movtext.mp4", av);
    kui_app *a = win_open(clip, true);
    if (a == NULL)
        return;
    if (!win_until(a, have_picture, WAIT_LIMIT_MS)) {
        CHECK(false, "the view window's clip shows a picture");
        win_close(a);
        return;
    }
    player_pause(true);
    win_step(a);
    check_view_parts(a);
    check_double_click(a);
    win_close(a);
}

static void check_window(const char *av)
{
    char clip[1024];
    snprintf(clip, sizeof clip, "%s/h264-aac-movtext.mp4", av);
    struct stat st;
    bool clips = stat(clip, &st) == 0;

    /* The start page: no file, the person's commands for the person. */
    kui_app *a = win_open(NULL, true);
    if (a == NULL)
        return;
    CHECK(!player_loaded() && strcmp(kui_app_title(a), "Video Player") == 0,
          "the start page: %s", kui_app_title(a));
    CHECK(win_meaning_has(a, "No recent videos"), "the start page says so");
    CHECK(win_act(a, ui_command_id(CMD_OPEN), KUI_SOURCE_AGENT) == -EACCES,
          "an agent can't open files");
    CHECK(win_act(a, ui_command_id(CMD_EXIT), KUI_SOURCE_AGENT) == -EACCES &&
          !kui_app_done(a, NULL), "an agent can't close the window");
    /* Ctrl+O: headless there is no chooser, so the typed path */
    win_key(a, 'o', KUI_MOD_CTRL);
    CHECK(ui_s.dialog == DIALOG_TYPED_OPEN, "Ctrl+O without a chooser: the typed path (%d)",
          ui_s.dialog);
    CHECK(kui_act_text(kui_app_ui(a), ui_dialog_child_id("field"), "/x", 2, KUI_SOURCE_AGENT,
                       AGENT) == -EACCES, "an agent can't type a path to open");
    if (clips) {
        int r = kui_act_text(kui_app_ui(a), ui_dialog_child_id("field"), clip, strlen(clip),
                             KUI_SOURCE_PERSON, 0);
        win_step(a);
        CHECK(r == 0 && strcmp(ui_s.typed_path, clip) == 0, "typing the path (%d)", r);
        CHECK(win_act(a, ui_dialog_child_id("ok"), KUI_SOURCE_PERSON) == 0 && player_loaded(),
              "Open with a typed path: %s", player_error());
        win_key(a, 'w', KUI_MOD_CTRL);
        CHECK(!player_loaded(), "Ctrl+W closes it");
        CHECK(win_meaning_has(a, "h264-aac-movtext.mp4"), "the closed video is a recent one");
    } else {
        win_key(a, KUI_KEY_ESCAPE, 0);
        CHECK(ui_s.dialog == DIALOG_NONE, "Esc closes the dialog");
    }
    win_close(a);
    if (!clips) {
        printf("video selftest: no clips: the window checks with a film skipped\n");
        return;
    }

    /* A film: the person's keys and an agent's commands. */
    a = win_open(clip, true);
    if (a == NULL)
        return;
    CHECK(player_loaded() && win_until(a, have_picture, WAIT_LIMIT_MS), "the first picture");
    CHECK(strcmp(kui_app_title(a), "h264-aac-movtext.mp4") == 0, "the title: %s",
          kui_app_title(a));
    CHECK(win_meaning_has(a, "Playing: h264-aac-movtext.mp4"), "the picture says what plays");
    win_key(a, KUI_KEY_SPACE, 0);
    CHECK(player_paused(), "Space pauses");
    CHECK(win_act(a, ui_command_id(CMD_PLAY_PAUSE), KUI_SOURCE_AGENT) == 0 && !player_paused(),
          "an agent may play");
    CHECK(kui_act_value(kui_app_ui(a), ui_seek_id(), 25, KUI_SOURCE_AGENT, AGENT) == 0,
          "an agent may seek with the bar");
    win_step(a);
    CHECK(win_until(a, past_two, WAIT_LIMIT_MS), "the bar seeked to 2.5 s (%.2f)",
          player_position());
    CHECK(win_act(a, ui_command_id(CMD_FULL_SCREEN), KUI_SOURCE_AGENT) == -EACCES &&
          !ui_s.full_screen, "an agent can't take the screen");
    CHECK(win_act(a, ui_command_id(CMD_SNAPSHOT), KUI_SOURCE_AGENT) == -EACCES,
          "an agent can't save files");
    /* The pointer hides over a playing picture once the controls go
     * (the owner saw it stay in full screen): the person points at the
     * picture, then stops; the hide time is passed without waiting it. */
    {
        win_time += 5;
        struct kui_event mv = { .size = sizeof mv, .kind = KUI_EV_POINTER_MOVE,
                                .x = WIN_W / 2, .y = WIN_H / 3, .time_ms = win_time };
        kui_app_event(a, &mv);
        win_step(a);
        CHECK(ui_s.controls_shown, "a pointer move shows the controls");
        ui_s.motion_ms = uptime_ms() - CONTROLS_MS - 1;
        win_step(a);
        win_step(a);
        CHECK(!player_paused() && !ui_s.controls_shown, "the controls hide while it plays");
        CHECK(kui_cursor(kui_app_ui(a)) == KUI_CURSOR_NONE, "the pointer hides (cursor %d)",
              (int)kui_cursor(kui_app_ui(a)));
    }
    /* The docked bar: what plays as tags, the tools, and what a narrower
     * window gives up (the transport always stays) */
    int32_t wide = ui_s.picture_w;
    ui_s.picture_w = 1200;
    win_poke(a);
    win_step(a);
    CHECK(win_meaning_has(a, "Video, H.264") && win_meaning_has(a, "Sound, AAC 2.0") &&
          win_meaning_has(a, "Picture, 320 by 240"), "the bar's tags say what plays");
    CHECK(win_meaning_has(a, "Repeat this video, off") && win_meaning_has(a, "Equaliser, off") &&
          win_meaning_has(a, "Stop"), "the bar's tools");
    win_key(a, 'r', KUI_MOD_CTRL);
    CHECK(win_meaning_has(a, "Repeat this video, on"), "Ctrl+R: the Repeat tool shows it is on");
    win_key(a, 'r', KUI_MOD_CTRL);
    ui_s.picture_w = 960;
    win_poke(a);
    win_step(a);
    CHECK(win_meaning_has(a, "Video, H.264") && win_meaning_has(a, "Equaliser, off") &&
          !win_meaning_has(a, "Repeat this video, off"),
          "960 points: the tags and the Equaliser, not Open, Save and Repeat");
    ui_s.picture_w = 500;
    win_poke(a);
    win_step(a);
    CHECK(!win_meaning_has(a, "Video, H.264") && !win_meaning_has(a, "Equaliser, off") &&
          win_meaning_has(a, "Next video") && win_meaning_has(a, "Mute"),
          "a narrow window drops the tags and the tools, not the transport");
    ui_s.picture_w = wide;
    win_poke(a);
    win_step(a);
    /* The equaliser: an agent may open it and set it (the sound, as the
     * volume); Flat undoes it */
    CHECK(win_act(a, ui_command_id(CMD_EQUALIZER), KUI_SOURCE_AGENT) == 0 &&
          ui_s.dialog == DIALOG_EQUALIZER, "an agent opens the equaliser");
    win_step(a);
    /* kui_act_value queues the move: it arrives at the next step */
    CHECK(kui_act_value(kui_app_ui(a), ui_eq_slider_id(5), 6, KUI_SOURCE_AGENT, AGENT) == 0,
          "an agent moves the 1 kHz band");
    win_step(a);
    CHECK(player_eq()->gain[5] == 6 && player_eq()->on, "a band moved: +6 dB at 1 kHz, on");
    win_step(a);
    CHECK(win_meaning_has(a, "1 kHz, +6 decibels") && win_meaning_has(a, "Custom"),
          "the band says its value; the gains are Custom");
    CHECK(player_engine()->eq.gain[5] == 6, "the engine has it");
    CHECK(kui_act_value(kui_app_ui(a), ui_eq_slider_id(EQ_BANDS), -40, KUI_SOURCE_AGENT,
                        AGENT) == 0, "an agent moves the preamp past its end");
    win_step(a);
    CHECK(player_eq()->preamp == -EQ_GAIN_MAX, "the preamp stops at -12 dB (%d)",
          player_eq()->preamp);
    CHECK(win_act(a, ui_eq_preset_id(2), KUI_SOURCE_AGENT) == 0 && eq_preset_of(player_eq()) == 2,
          "the Treble preset");
    CHECK(win_act(a, ui_eq_preset_id(0), KUI_SOURCE_AGENT) == 0 && eq_preset_of(player_eq()) == 0 &&
          player_eq()->preamp == 0, "Flat undoes it");
    CHECK(win_act(a, ui_eq_switch_id(), KUI_SOURCE_AGENT) == 0 && !player_eq()->on,
          "the switch turns it off");
    win_step(a);
    CHECK(win_meaning_has(a, "Equaliser, off"), "the bar's tool says off");
    win_key(a, KUI_KEY_ESCAPE, 0);
    CHECK(ui_s.dialog == DIALOG_NONE, "Esc closes the equaliser");
    win_key(a, KUI_KEY_F11, 0);
    CHECK(ui_s.full_screen && kui_app_full_screen(a), "F11: full screen");
    win_key(a, KUI_KEY_ESCAPE, 0);
    CHECK(!ui_s.full_screen && !kui_app_full_screen(a), "Esc leaves it");
    /* typed letters */
    bool muted = player_muted();
    win_text(a, "m");
    CHECK(player_muted() != muted, "M: mute on and off");
    win_key(a, KUI_KEY_UP, 0);
    CHECK(player_volume() == 5 && !player_muted(), "Up: louder (%u)", player_volume());
    win_text(a, "]");
    CHECK(player_speed_tenths() == 11, "]: faster (%d)", player_speed_tenths());
    win_text(a, "\\");
    CHECK(player_speed_tenths() == 10, "\\: normal speed");
    win_text(a, "+");
    CHECK(fabs(player_audio_delay() - 0.05) < 1e-6, "+: the sound later (%.3f)",
          player_audio_delay());
    win_text(a, "z");
    CHECK(fabs(player_subs_delay() + 0.1) < 1e-6, "Z: the subtitles earlier");
    win_text(a, "l");
    CHECK(player_ab_a() >= 0, "L sets A");
    win_until(a, past_two, 300);
    nap_ms(400);
    win_step(a);
    win_text(a, "l");
    double ab_a, ab_b;
    CHECK(player_ab(&ab_a, &ab_b), "L again sets B (%.2f)", player_ab_a());
    win_text(a, "l");
    CHECK(!player_ab(NULL, NULL) && player_ab_a() < 0, "and again clears it");
    /* a picture at a time */
    win_key(a, KUI_KEY_SPACE, 0);
    CHECK(player_paused(), "paused again");
    win_key(a, KUI_KEY_HOME, 0);            /* steps from the start, not the clip's last picture */
    CHECK(win_until(a, near_start, WAIT_LIMIT_MS), "Home: the first picture");
    CHECK(player_paused(), "still paused at the start");
    const struct picture *pic = player_picture();
    double before = pic != NULL ? pic->pts : -1;
    step_from = before;
    win_text(a, ".");
    CHECK(win_until(a, stepped_on, WAIT_LIMIT_MS) && player_paused(),
          "'.': the next picture, still paused (%.3f after %.3f)",
          player_picture() != NULL ? player_picture()->pts : -1, before);
    double forward = player_picture() != NULL ? player_picture()->pts : -1;
    step_from = before;
    win_text(a, ",");
    CHECK(win_until(a, stepped_back, WAIT_LIMIT_MS) && player_paused(),
          "',': a picture back from %.3f to %.3f (a picture lasts %.3f; at %.3f)", forward, before,
          player_engine()->frame_duration,
          player_picture() != NULL ? player_picture()->pts : -1);
    /* the picture's shape, through the Video menu as an agent */
    int r = win_act(a, ui_menu_title_id(MENU_VIDEO), KUI_SOURCE_AGENT);
    CHECK(r == 0 && ui_s.menu_open == MENU_VIDEO, "an agent may open a menu (%d: %s; open %d)",
          r, kui_refusal(kui_app_ui(a)), ui_s.menu_open);
    r = win_act(a, ui_menu_item_id(CMD_FILL), KUI_SOURCE_AGENT);
    CHECK(r == 0 && player_fit() == FIT_FILL && ui_s.menu_open == MENU_NONE,
          "and fill the window (%d: %s)", r, kui_refusal(kui_app_ui(a)));
    win_key(a, 't', KUI_MOD_CTRL);
    CHECK(player_rotation() == 90, "Ctrl+T turns it (%d)", player_rotation());
    win_key(a, 't', KUI_MOD_CTRL | KUI_MOD_SHIFT);
    CHECK(player_rotation() == 0, "Ctrl+Shift+T back");
    /* Properties and Go to */
    win_key(a, 'i', KUI_MOD_CTRL);
    CHECK(ui_s.dialog == DIALOG_PROPERTIES && win_meaning_has(a, "h264"),
          "Ctrl+I: the properties");
    win_key(a, KUI_KEY_ESCAPE, 0);
    CHECK(ui_s.dialog == DIALOG_NONE, "Esc closes them");
    win_key(a, 'g', KUI_MOD_CTRL);
    CHECK(ui_s.dialog == DIALOG_GOTO, "Ctrl+G: Go to");
    CHECK(kui_act_text(kui_app_ui(a), ui_dialog_child_id("field"), "0:01", 4, KUI_SOURCE_AGENT,
                       AGENT) == 0, "an agent may type a time");
    win_step(a);
    CHECK(win_act(a, ui_dialog_child_id("ok"), KUI_SOURCE_AGENT) == 0 &&
          ui_s.dialog == DIALOG_NONE, "and go there");
    CHECK(win_until(a, near_one, WAIT_LIMIT_MS), "at 1 s (%.2f)", player_position());
    win_key(a, 'g', KUI_MOD_CTRL);
    kui_act_text(kui_app_ui(a), ui_dialog_child_id("field"), "9:99:99", 7, KUI_SOURCE_PERSON, 0);
    win_step(a);
    win_act(a, ui_dialog_child_id("ok"), KUI_SOURCE_PERSON);
    CHECK(ui_s.dialog == DIALOG_GOTO && ui_s.goto_problem[0], "a time past the end is refused");
    win_key(a, KUI_KEY_ESCAPE, 0);
    /* Back from the end, and back again and again to the start (the
     * owner, 28 December 2026: seeking back did not work properly). The
     * end paused the engine; a seek back used to leave it so - one still
     * picture, a clock that stood. */
    if (player_paused())
        win_key(a, KUI_KEY_SPACE, 0);
    kui_act_value(kui_app_ui(a), ui_seek_id(), 17, KUI_SOURCE_PERSON, 0);
    win_step(a);
    CHECK(win_until(a, player_ended, WAIT_LIMIT_MS), "played to the end (%.2f)",
          player_position());
    win_key(a, KUI_KEY_LEFT, 0);
    CHECK(!player_ended() && player_playing(), "Left at the end: playing again");
    CHECK(win_until(a, moving_from_start, WAIT_LIMIT_MS), "and it plays on from the start "
          "(%.2f s, %s)", player_position(), player_playing() ? "playing" : "not playing");
    struct kui_msg step1 = { .size = sizeof step1, .msg = MSG_SETTING + SET_SEEK_STEP,
                             .value = 1, .source = KUI_SOURCE_PERSON };
    player_update(a, NULL, &step1, NULL);
    kui_act_value(kui_app_ui(a), ui_seek_id(), 18, KUI_SOURCE_PERSON, 0);
    win_step(a);
    CHECK(win_until(a, near_end_playing, WAIT_LIMIT_MS), "at 1.8 s (%.2f)", player_position());
    win_key(a, KUI_KEY_LEFT, 0);
    win_key(a, KUI_KEY_LEFT, 0);            /* the second from where the first goes */
    win_key(a, KUI_KEY_LEFT, 0);            /* past the start: at the start */
    CHECK(win_until(a, near_start, WAIT_LIMIT_MS), "Left three times from 1.8 s: the start "
          "(%.2f)", player_position());
    CHECK(win_until(a, moving_from_start, WAIT_LIMIT_MS) && player_playing(),
          "and on from there (%.2f)", player_position());
    step1.value = 5;
    player_update(a, NULL, &step1, NULL);
    r = win_act(a, ui_command_id(CMD_SETTINGS), KUI_SOURCE_AGENT);
    CHECK(r == -EACCES && ui_s.dialog == DIALOG_NONE, "an agent can't change the settings (%d)",
          r);
    /* the folder: read on a task, Page Down plays the next video */
    CHECK(win_until(a, have_folder, WAIT_LIMIT_MS) && player_playlist()->count >= 2,
          "the folder's videos (%zu)", player_playlist()->count);
    long at = player_playlist_at();
    if (at >= 0 && (size_t)(at + 1) < player_playlist()->count) {
        char next[PLAYLIST_NAME_MAX];
        snprintf(next, sizeof next, "%s", playlist_name(player_playlist(), (size_t)at + 1));
        win_key(a, KUI_KEY_PAGE_DOWN, 0);
        CHECK(strcmp(base_name(player_path()), next) == 0, "Page Down: %s (not %s)",
              base_name(player_path()), next);
    }
    win_text(a, "p");
    CHECK(ui_s.playlist_shown && win_meaning_has(a, "Playlist"),
          "P: the folder's videos at the side");
    /* the person's own list: a row chosen (nothing plays), moved, taken
     * out; clearing it asks, and only the person can */
    const struct playlist *pl = player_playlist();
    size_t had = pl->count;
    if (had >= 2) {
        struct kui_msg row = { .size = sizeof row, .msg = MSG_PLAYLIST_ITEM, .value = 0,
                               .what = KUI_WHAT_PRESS, .source = KUI_SOURCE_PERSON };
        char playing[VIDEO_PATH_MAX], first[PLAYLIST_PATH_MAX];
        snprintf(playing, sizeof playing, "%s", player_path());
        snprintf(first, sizeof first, "%s", pl->paths[0]);
        player_update(a, NULL, &row, NULL);
        win_step(a);                        /* the view again: Move down is enabled now */
        CHECK(player_list_selected() == 0 && strcmp(player_path(), playing) == 0 &&
              !playlist_own(pl), "a click chooses a row; nothing else plays");
        win_key(a, KUI_KEY_DOWN, KUI_MOD_ALT);
        CHECK(strcmp(pl->paths[1], first) == 0 && player_list_selected() == 1 && playlist_own(pl),
              "Alt+Down moves it down, and the list is the person's own now");
        win_key(a, KUI_KEY_DELETE, 0);
        CHECK(pl->count == had - 1 && playlist_find(pl, first) < 0 &&
              strcmp(player_path(), playing) == 0, "Delete takes it out of the list (%zu)",
              pl->count);
        CHECK(win_act(a, ui_command_id(CMD_PLAYLIST_CLEAR), KUI_SOURCE_AGENT) == -EACCES &&
              ui_s.dialog == DIALOG_NONE, "an agent can't clear the list");
        command_run(CMD_PLAYLIST_CLEAR, KUI_SOURCE_PERSON);
        CHECK(ui_s.dialog == DIALOG_CLEAR_LIST && pl->count == had - 1, "Clear asks first");
        struct kui_msg yes = { .size = sizeof yes, .msg = MSG_LIST_CLEAR_CONFIRM,
                               .source = KUI_SOURCE_AGENT };
        player_update(a, NULL, &yes, NULL);
        CHECK(pl->count == had - 1, "an agent's yes is not the person's");
        yes.source = KUI_SOURCE_PERSON;
        player_update(a, NULL, &yes, NULL);
        CHECK(pl->count == 0 && ui_s.dialog == DIALOG_NONE && player_playlist_at() < 0,
              "the person's yes empties it");
        CHECK(win_act(a, ui_command_id(CMD_SHUFFLE), KUI_SOURCE_AGENT) == 0 && player_shuffle(),
              "an agent may shuffle");
        win_act(a, ui_command_id(CMD_SHUFFLE), KUI_SOURCE_AGENT);
        CHECK(!player_shuffle(), "and stop it");
    }
    win_close(a);
}

/* ------------------------------------------- the window's cost (AUDIT.md) */

static double thread_cpu_seconds(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0)
        return NAN;
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* The window's own work while a film plays, at a full screen's 1920x1080,
 * as the desktop drives it: a refresh message every 16.7 ms (60 Hz), the
 * view described again after it, what changed painted; the player's tick
 * on its timer. Then paused. Real time on the sound's clock; the numbers
 * are means per refresh, and processor seconds per second (all threads:
 * the decoders' too; the window's thread alone). */
static void window_cost(const char *path, const char *name)
{
    enum { W = 1920, H = 1080 };
    kui_app *a = win_open(path, true);
    if (a == NULL)
        return;
    struct gfx_surface s = { 0 };
    if (!win_until(a, have_picture, WAIT_LIMIT_MS) || gfx_surface_alloc(&s, W, H) != 0) {
        CHECK(false, "%s: the window's cost: no picture", name);
        win_close(a);
        return;
    }
    kui_ui *ui = kui_app_ui(a);
    for (int pass = 0; pass < 2; pass++) {
        bool paused = pass == 1;
        if (paused)
            player_pause(true);
        long refreshes = 0, pictures = 0;
        double update = 0, paint = 0, paint_new = 0, worst = 0;
        double last_pts = player_picture() != NULL ? player_picture()->pts : -1;
        double cpu0 = cpu_seconds(), main0 = thread_cpu_seconds(), t0 = seconds_now();
        double next = t0;
        while (seconds_now() - t0 < 4.0) {
            double now = seconds_now();
            if (now < next) {
                nap_ms((unsigned)((next - now) * 1000) + 1);
                continue;
            }
            next += 1.0 / 60;
            uint64_t ms = uptime_ms();
            if (ms > win_time)
                win_time = ms;
            kui_app_tick(a, win_time);
            double u0 = seconds_now();
            if (!paused) {
                struct kui_msg m = { .size = sizeof m, .msg = MSG_FRAME, .what = KUI_WHAT_FRAME,
                                     .value = (int64_t)(uptime_ns() + 16000000ull),
                                     .source = KUI_SOURCE_PROGRAM };
                kui_app_deliver(a, &m);
            }
            kui_app_frame(a, W, H);
            double u1 = seconds_now();
            kui_paint(ui, &s, false);
            double u2 = seconds_now();
            const struct picture *p = player_picture();
            bool fresh = p != NULL && p->pts != last_pts;
            if (fresh) {
                last_pts = p->pts;
                pictures++;
                paint_new += u2 - u1;
            }
            refreshes++;
            update += u1 - u0;
            paint += u2 - u1;
            if (u2 - u0 > worst)
                worst = u2 - u0;
        }
        double took = seconds_now() - t0;
        double cpu = (cpu_seconds() - cpu0) / took, main = (thread_cpu_seconds() - main0) / took;
        printf("window cost %s %s at %dx%d: %ld refreshes, %ld new pictures; per refresh: "
               "update + view %.0f us, paint %.0f us (%.0f us with a new picture), worst %.1f ms; "
               "processor %.3f s/s (window thread %.3f s/s)\n", name,
               paused ? "paused" : "playing", W, H, refreshes, pictures,
               refreshes ? update / refreshes * 1e6 : 0, refreshes ? paint / refreshes * 1e6 : 0,
               pictures ? paint_new / pictures * 1e6 : 0, worst * 1e3, cpu, main);
        fflush(stdout);
    }
    gfx_surface_free(&s);
    win_close(a);
}

/* The window's pictures: (scene, dark) hashed, and saved with
 * --golden-disk. A changed hash is printed with the new number; the
 * picture is looked at before the number here changes. */
enum scene { SCENE_START, SCENE_RECENT, SCENE_MENU, SCENE_SETTINGS, SCENE_PAUSED,
             SCENE_EQUALIZER, SCENE_VIEW_MENU, SCENE_POPUP_VIEW, SCENE_COUNT };

/* The bar's icons drawn in the theme's ink (the owner's photo of 28
 * December 2026: dim, dark-fringed icons on the dark theme, a hollow stop
 * square on the light one - straight-alpha icons composited as
 * premultiplied ones, and never inked by the theme). Inside each button's
 * icon square every pixel must be a mix of the face under it and the ink
 * the theme gives that button (the text colour; disabled: the disabled
 * colour; the play button: on-accent over the accent), within rounding,
 * and some pixels must be the ink itself: full white on dark, not grey. */
static uint8_t chan(uint32_t c, int k) { return (uint8_t)(c >> (16 - 8 * k)); }

static int ink_problems(const struct gfx_surface *s, struct gfx_rect r, uint32_t face,
                        uint32_t ink, int *full)
{
    int bad = 0;
    *full = 0;
    for (int32_t y = r.y; y < r.y + r.h; y++)
        for (int32_t x = r.x; x < r.x + r.w; x++) {
            uint32_t p = s->pixels[(size_t)y * s->stride + x];
            /* t: how far from the face to the ink, by the channel that
             * moves most; then every channel must agree with that t */
            int k0 = 0, span = 0;
            for (int k = 0; k < 3; k++) {
                int d = abs(chan(ink, k) - chan(face, k));
                if (d > span) {
                    span = d;
                    k0 = k;
                }
            }
            if (span < 16)
                return -1;                      /* no contrast to tell them apart */
            double t = (double)(chan(p, k0) - chan(face, k0)) / (chan(ink, k0) - chan(face, k0));
            bool ok = t >= -0.02 && t <= 1.02;
            for (int k = 0; k < 3 && ok; k++) {
                double want = chan(face, k) + t * (chan(ink, k) - chan(face, k));
                ok = fabs(chan(p, k) - want) <= 4.0;
            }
            if (!ok)
                bad++;
            if (t >= 0.98)
                (*full)++;
        }
    return bad;
}

static void check_bar_ink(kui_app *a, const struct gfx_surface *s, bool dark)
{
    kui_ui *ui = kui_app_ui(a);
    const struct kui_theme *th = kui_get_theme(ui);
    uint32_t toolbar = kui_theme_color(th, KUI_C_TOOLBAR) | 0xFF000000u;
    static const struct { const char *name; enum command c; } buttons[] = {
        { "stop", CMD_STOP }, { "previous", CMD_PREVIOUS_VIDEO }, { "play", CMD_PLAY_PAUSE },
        { "next", CMD_NEXT_VIDEO }, { "subtitles", CMD_NONE }, { "audio", CMD_NONE },
        { "playlist", CMD_PLAYLIST }, { "more", CMD_NONE }, { "full", CMD_FULL_SCREEN },
        { "mute", CMD_MUTE },
    };
    int32_t icon = kui_scaled(18, kui_scale(ui));
    for (size_t i = 0; i < sizeof buttons / sizeof buttons[0]; i++) {
        const char *name = buttons[i].name;
        kui_id id = ui_bar_button_id(name);
        struct gfx_rect r;
        if (!kui_rect_of(ui, id, &r)) {
            CHECK(false, "the bar's %s button is there (%s)", name, dark ? "dark" : "light");
            continue;
        }
        bool play = strcmp(name, "play") == 0;
        bool disabled = buttons[i].c != CMD_NONE && !command_enabled(buttons[i].c);
        uint32_t face = play ? kui_theme_color(th, KUI_C_ACCENT) | 0xFF000000u : toolbar;
        uint32_t ink = play ? kui_theme_color(th, KUI_C_ON_ACCENT)
                     : kui_theme_color(th, disabled ? KUI_C_DISABLED : KUI_C_TEXT);
        struct gfx_rect sq = { r.x + (r.w - icon) / 2, r.y + (r.h - icon) / 2, icon, icon };
        int full = 0, bad = ink_problems(s, sq, face, ink | 0xFF000000u, &full);
        CHECK(bad == 0 && full >= 4, "the %s button's icon is in the %s theme's ink: %d pixels "
              "off it, %d of the ink itself", name, dark ? "dark" : "light", bad, full);
    }
}

static int scene(const char *av, enum scene which, bool dark, struct gfx_surface *out)
{
    char clip[1024];
    snprintf(clip, sizeof clip, "%s/h264-aac-movtext.mp4", av);
    bool film = which == SCENE_PAUSED || which == SCENE_POPUP_VIEW;
    kui_app *a = win_open(film ? clip : NULL, dark);
    if (a == NULL)
        return -ENOMEM;
    static const struct recent recent[] = {
        { "/home/kovi/Videos/Holiday at the sea.mkv", 1312.0, 2710.0 },
        { "/home/kovi/Videos/Series/Episode 2.mp4", 0, 1495.0 },
        { "/disk/Films/Night train.webm", 4402.0, 6020.0 },
    };
    switch (which) {
    case SCENE_RECENT:
        player_test_recent(recent, 3);
        break;
    case SCENE_MENU:
        player_test_recent(recent, 3);
        ui_s.menu_open = MENU_FILE;
        break;
    case SCENE_SETTINGS:
        ui_s.dialog = DIALOG_SETTINGS;
        break;
    case SCENE_VIEW_MENU:
        ui_s.menu_open = MENU_VIEW;
        break;
    case SCENE_EQUALIZER: {
        /* the Rock preset with one band moved: Custom, and the bar's
         * Equaliser tool on behind the dialog */
        struct kui_msg m = { .msg = MSG_EQ_PRESET + 4 };
        player_update(a, NULL, &m, NULL);
        m = (struct kui_msg){ .msg = MSG_EQ_BAND + 3, .value = 4 };
        player_update(a, NULL, &m, NULL);
        ui_s.dialog = DIALOG_EQUALIZER;
        break;
    }
    case SCENE_PAUSED:
    case SCENE_POPUP_VIEW:
        player_pause(true);
        if (!win_until(a, have_picture, WAIT_LIMIT_MS)) {
            win_close(a);
            return -ETIMEDOUT;
        }
        if (which == SCENE_POPUP_VIEW) {
            /* the right-click menu with its View submenu open */
            ui_s.menu_open = MENU_POPUP;
            ui_s.popup_x = 240;
            ui_s.popup_y = 60;
            ui_s.popup_view_open = true;
        }
        break;
    default:
        break;
    }
    player_test_quiet();
    win_poke(a);
    win_step(a);
    int r = gfx_surface_alloc(out, WIN_W, WIN_H);
    if (r == 0)
        kui_paint(kui_app_ui(a), out, true);
    if (r == 0 && which == SCENE_PAUSED)
        check_bar_ink(a, out, dark);
    win_close(a);
    return r;
}

static void check_pictures(const char *av, bool clips)
{
    static const struct { const char *name; uint64_t dark, light; } scenes[SCENE_COUNT] = {
        [SCENE_START]    = { "start",    0x6e87013156dbb532ull, 0x4366fe0ccfe17483ull },
        [SCENE_RECENT]   = { "recent",   0x81d651fb2acde6acull, 0xc779c3296579cc6full },
        [SCENE_MENU]     = { "menu",     0x88e3991db44c19e4ull, 0x612865592fa9a0bfull },
        [SCENE_SETTINGS] = { "settings", 0x541b613b409187f9ull, 0xec3c83e39eb6d314ull },
        [SCENE_PAUSED]   = { "paused",   0x27734bcd2f1f2bdfull, 0x7c5ec485272f921bull },
        [SCENE_EQUALIZER] = { "equalizer", 0xb9482421f6965ca0ull, 0xeb3cf942b0aa8d64ull },
        [SCENE_VIEW_MENU] = { "view-menu", 0x57103a9de3633023ull, 0xe8d5407e3f37dd71ull },
        [SCENE_POPUP_VIEW] = { "popup-view", 0xbe1f599cc41531f5ull, 0xacfd56d0a8935243ull },
    };
    for (int i = 0; i < SCENE_COUNT; i++) {
        if ((i == SCENE_PAUSED || i == SCENE_POPUP_VIEW) && !clips)
            continue;
        for (int dark = 1; dark >= 0; dark--) {
            struct gfx_surface s = { 0 };
            int r = scene(av, (enum scene)i, dark, &s);
            CHECK(r == 0, "the %s picture: %s", scenes[i].name, error_name(r < 0 ? -r : 0));
            if (r < 0)
                continue;
            char name[48];
            snprintf(name, sizeof name, "%s-%s", scenes[i].name, dark ? "dark" : "light");
            CHECK(golden_check("video", name, &s, dark ? scenes[i].dark : scenes[i].light) == 0,
                  "the %s picture", name);
            gfx_surface_free(&s);
        }
    }
}

/* -------------------------------------------------------------- the run */

int video_selftest(int argc, char **argv)
{
    /* --golden-disk (app.conf's selftest line): the pictures saved in the
     * test disk's "Kovalen Golden", for a person to look at - only where
     * the test disk is (its clips' folder), never on a person's disk. */
    if (argc >= 3 && strcmp(argv[2], "--golden-disk") == 0) {
        struct stat st;
        if (stat(AV_DIR_DEFAULT, &st) == 0) {
            int made = dir_create("/disk/Kovalen Golden");
            if (made == 0 || made == -EEXIST)
                golden_set_output("/disk/Kovalen Golden");
        }
        argv[2] = argv[1];
        argv++;
        argc--;
    }
    const char *av = argc >= 3 ? argv[2] : AV_DIR_DEFAULT;
    const char *bad = argc >= 4 ? argv[3] : BAD_DIR_DEFAULT;
    if (argc > 4) {
        fprintf(stderr, "usage: video --selftest [AVDIR [BADDIR]]\n");
        return 2;
    }
    printf("video selftest: %d processors\n", av_cpu_count());
    check_subtitle_parsing();
    check_speed_parts();
    check_resume_key();
    check_playlist_parts();
    check_chooser_request();
    check_bitmap_subtitles();

    char list_path[1024];
    snprintf(list_path, sizeof list_path, "%s/list.txt", av);
    FILE *list = fopen(list_path, "r");
    if (list == NULL) {
        printf("video selftest: no clips in %s (no ffmpeg on the build machine?): skipped\n",
               av);
    } else {
        char name[256];
        while (fgets(name, sizeof name, list) != NULL) {
            name[strcspn(name, "\r\n")] = '\0';
            if (name[0] == '\0' || name[0] == '#')
                continue;
            check_clip(av, name);
            fflush(stdout);
        }
        fclose(list);
        check_speed_playing(av);
        check_subtitle_tracks(av, "h264-aac-movtext.mp4", 1);
        check_subtitle_tracks(av, "h264-ac3-srt-ass.mkv", 2);
        check_subtitle_tracks(av, "vp8-vorbis-webvtt.webm", 1);
        check_bitmap_clip(av, "h264-aac-pgs.mkv");
        check_bitmap_clip(av, "h264-aac-dvdsub.mkv");
        check_external_srt(av);
        check_damaged(bad);
        check_removed();
    }
    check_long_clips(list != NULL);
    fflush(stdout);
    check_equalizer();
    check_stops(av, list != NULL);
    fflush(stdout);
    check_window(av);
    check_view_window(av);
    fflush(stdout);
    check_pictures(av, list != NULL);
    fflush(stdout);
    check_as_a_whole(av, list != NULL);
    {
        /* last: its 1080p buffers are not in the way of the benchmark's
         * child (a 256 MB test machine) */
        char path[512];
        struct stat st;
        snprintf(path, sizeof path, "%s/resume.mkv", LONG_DIR);
        if (stat(path, &st) == 0)
            window_cost(path, "resume.mkv");   /* numbers for AUDIT.md, no checks */
    }
    if (failures != 0) {
        printf("video selftest: %d checks FAILED\n", failures);
        return 1;
    }
    printf("video selftest: all checks passed\n");
    return 0;
}

/* ---------------------------------------------------------------- bench */

int video_bench(int argc, char **argv)
{
    const char *path = NULL;
    double seconds = 10;
    int scaler = SWS_BILINEAR;
    const char *scaler_name = "bilinear";
    bool windowed = false;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--scaler") == 0 && i + 1 < argc) {
            scaler_name = argv[++i];
            scaler = scaler_flags_for(scaler_name);
            if (scaler < 0) {
                fprintf(stderr, "video: unknown scaler %s (bilinear, fast, bicubic, point)\n",
                        scaler_name);
                return 2;
            }
        } else if (strcmp(argv[i], "--window") == 0) {
            windowed = true;
        } else if (path == NULL && argv[i][0] != '-') {
            path = argv[i];
        } else if (argv[i][0] >= '0' && argv[i][0] <= '9') {
            seconds = atof(argv[i]);
        } else {
            fprintf(stderr, "usage: video --bench FILE [SECONDS] [--scaler NAME] [--window]\n");
            return 2;
        }
    }
    if (path == NULL) {
        fprintf(stderr, "usage: video --bench FILE [SECONDS] [--scaler NAME] [--window]\n");
        return 2;
    }
    struct engine e;
    struct engine_options opt = { .fast = true, .no_audio = true };
    char why[256];
    if (engine_open(&e, path, &opt, false, why, sizeof why) < 0) {
        fprintf(stderr, "video: %s: %s\n", path, why);
        return 1;
    }
    if (e.video_index < 0) {
        fprintf(stderr, "video: %s: no video to measure\n", path);
        engine_close(&e);
        return 1;
    }
    double fps_file = e.frame_duration > 0 ? 1 / e.frame_duration : 0;
    printf("video bench: %s\n  %s %dx%d %s, %.3f pictures/s; %d processors, decoder threads %d "
           "(%s); scaler %s\n", path, e.video_codec, e.width, e.height,
           av_get_pix_fmt_name(e.vdec->pix_fmt), fps_file, av_cpu_count(), e.vdec->thread_count,
           e.vdec->active_thread_type == FF_THREAD_FRAME ? "frame threads"
           : e.vdec->active_thread_type == FF_THREAD_SLICE ? "slice threads" : "one thread",
           scaler_name);

    /* The window: full screen (the size films are watched at) unless
     * --window; without a desktop or screen, scaling goes to memory. */
    int err = 0;
    struct wm_window *w = wm_window_open("Video Player - bench", 1280, 720,
                                         WM_FLAG_RESIZABLE | WM_FLAG_FLIP, "video", &err);
    if (w != NULL && !windowed) {
        wm_window_set_fullscreen(w, true);
        /* Wait for the resize to the screen. */
        for (double limit = seconds_now() + 3; seconds_now() < limit;) {
            struct wm_event ev;
            if (wm_wait_event(&ev, 50) > 0 && ev.type == WM_EVENT_RESIZE)
                break;
        }
    }
    int32_t out_w = 1920, out_h = 1080;
    uint32_t *memory = NULL;
    if (w != NULL) {
        struct gfx_surface *s = wm_window_surface(w);
        out_w = s->width;
        out_h = s->height;
    } else {
        printf("  (no window: %s; the pictures are scaled into memory, %dx%d)\n",
               error_name(-err), (int)out_w, (int)out_h);
    }

    struct scaler sc = { .flags = scaler };
    struct picture cur = { 0 };
    for (int pass = 0; pass < 2; pass++) {
        bool full = pass == 1;
        engine_seek(&e, 0);
        long pictures = 0, presented = 0, scaled = 0;
        double scale_time = 0, start = seconds_now();
        bool stop = false;
        while (!stop) {
            if (w != NULL) {
                struct wm_event ev;
                while (wm_wait_event(&ev, 0) > 0) {
                    if (ev.type == WM_EVENT_CLOSE || ev.type == WM_EVENT_GONE ||
                        (ev.type == WM_EVENT_KEY && ev.input.action != KEY_ACTION_RELEASE &&
                         (ev.input.key == KEY_ESCAPE || ev.input.key == KEY_Q)))
                        stop = true;
                }
            }
            double elapsed = seconds_now() - start;
            if (seconds > 0 && elapsed >= (full ? seconds : seconds / 2))
                break;
            if (!engine_take(&e, &cur)) {
                if (engine_ended(&e)) {
                    if (seconds <= 0)
                        break;
                    engine_seek(&e, 0);                 /* round again */
                }
                nap_ms(1);
                continue;
            }
            pictures++;
            if (!full)
                continue;
            /* Into the window's free frame when it has one, else into
             * memory of the same size: every picture is scaled. */
            struct gfx_surface *s = w != NULL ? wm_window_surface(w) : NULL;
            bool ready = w != NULL && wm_window_ready(w);
            int32_t sw = s ? s->width : out_w, sh = s ? s->height : out_h;
            if (!ready && (memory == NULL || sw != out_w || sh != out_h)) {
                free(memory);
                out_w = sw;
                out_h = sh;
                memory = malloc((size_t)out_w * out_h * 4);
                if (memory == NULL)
                    break;
            }
            int32_t x, y, pw, ph;
            picture_fit(cur.frame, e.sar, sw, sh, &x, &y, &pw, &ph);
            uint32_t *base = ready ? s->pixels : memory;
            int32_t stride = ready ? s->stride : out_w;
            double t0 = seconds_now();
            if (scale_into(&sc, cur.frame, base + (size_t)y * stride + x, stride, pw, ph) >= 0)
                scaled++;
            scale_time += seconds_now() - t0;
            if (ready && wm_window_present(w, NULL, 0) == 0)
                presented++;
        }
        double elapsed = seconds_now() - start;
        double fps = elapsed > 0 ? pictures / elapsed : 0;
        if (!full) {
            printf("  decode:                 %6ld pictures in %6.2f s = %8.2f pictures/s",
                   pictures, elapsed, fps);
        } else {
            printf("  decode + scale + present: %4ld pictures in %6.2f s = %8.2f pictures/s",
                   pictures, elapsed, fps);
        }
        if (fps_file > 0)
            printf(", %.2fx real time", fps / fps_file);
        printf("\n");
        if (full) {
            double ms = scaled > 0 ? scale_time * 1000 / scaled : 0;
            printf("    scale to %dx%d (%s): %.2f ms a picture (%.0f pictures/s alone)\n",
                   (int)out_w, (int)out_h, scaler_name, ms, ms > 0 ? 1000 / ms : 0);
            printf("    presented: %ld frames = %.2f frames/s (the desktop shows at most one a "
                   "refresh)\n", presented, elapsed > 0 ? presented / elapsed : 0);
        }
        fflush(stdout);
    }
    picture_release(&cur);
    scaler_free(&sc);
    free(memory);
    engine_close(&e);
    if (w != NULL)
        wm_window_close(w);
    return 0;
}
