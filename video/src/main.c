/*
 * video - the Video Player: plays the films and series on this computer.
 * A Kovalen UI (kui) app: ui.h has its parts and ui.c its window.
 *
 *   video                  the window: the start page (Open, the recent
 *                          videos and how far they were watched)
 *   video FILE             play FILE (Files opens videos this way)
 *   video --selftest       the app's self-test (app.conf's selftest line,
 *                          run by Kovalen's app test runner): the engine
 *                          without a window or a sound card (every clip of
 *                          the test disk, seeking, subtitles, damaged
 *                          clips, failures injected), the window without a
 *                          screen (its commands, keys, agents' refusals,
 *                          golden images dark and light), then as child
 *                          processes its command line, the window check
 *                          and the benchmark on the desktop (skipped
 *                          without one); exit code 0 when all pass
 *   video --selftest window FILE
 *                          the window check alone: plays FILE in full
 *                          screen, pauses after a second and five pictures,
 *                          and has the runner's screen probe confirm the
 *                          pixel it drew is on the screen
 *   video --bench FILE [SECONDS] [--scaler NAME] [--window]
 *                          as fast as it goes, no clock and no sound: each
 *                          stage's pictures per second (selftest.c)
 *   video --help           this
 *
 * WHAT IT PLAYS: what Kovalen's FFmpeg build has (Kovalen's docs/MUSL.md
 * 8.5): MKV, WebM, MP4/MOV, AVI, MPEG-TS, MPEG-PS, Ogg, FLV, ASF; H.264,
 * HEVC, VP8, VP9, AV1 (dav1d), MPEG-1/2/4, Theora, MJPEG; AAC, AC-3,
 * E-AC-3, DTS, TrueHD, MP3, MP2, Opus, Vorbis, FLAC, ALAC, WMA v2, PCM.
 * 8- and 10-bit pictures, turned as the camera recorded it. Surround is
 * mixed to stereo. Subtitles: the file's text tracks (SRT, ASS/SSA without
 * their styling, WebVTT, mov_text), FILE.srt beside FILE or any .srt
 * chosen or dropped (UTF-8 or Latin-1), and picture subtitles (PGS,
 * VobSub) where the disc puts them.
 *
 * WHAT IT DOES (player.c): play, pause, seek (the bar, the keys, Go to),
 * a picture on or back, chapters, speed 0.5x-2x with the pitch kept, A-B
 * repeat and repeat, the folder's videos (a list at the side, Next and
 * Previous, the next one played at the end), the sound and subtitle
 * tracks and their delays, the subtitles' size and box, the picture's
 * fit, shape and turn, a snapshot to Pictures/Screenshots, properties,
 * full screen, files dropped onto the window, going on where a video was
 * stopped, and the recent videos. Everything stays on this computer: no
 * network, no account, no cloud.
 *
 * KEYS: ui.c's commands() and the Keyboard shortcuts dialog (F1).
 *
 * SETTINGS (defaults/video.conf in the app's folder, yours in
 * /config/video.conf): player.c's header.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* video.h (pthread, FFmpeg) before kovalen.h: its lib/string.h makes
 * memcpy a macro, which would break the C library headers that follow. */
#include "video.h"
#include "ui.h"
#include "kovalen.h"
#include "settings.h"

int video_selftest(int argc, char **argv);
int video_bench(int argc, char **argv);

#define WINDOW_W_DEFAULT 960
#define WINDOW_H_DEFAULT 600
#define WINDOW_W_MIN     480
#define WINDOW_H_MIN     320
#define EXIT_NO_DESKTOP  3              /* --selftest window: no window       */

static const char *start_file;

static int setup(kui_app *app, void *user)
{
    int err = player_setup(app, user);
    if (err < 0)
        return err;
    if (start_file != NULL)
        player_open(start_file);
    return 0;
}

/* The app as kui runs it (the self-test makes the same one headless). */
struct kui_app_def video_app_def(int32_t width, int32_t height)
{
    return (struct kui_app_def){
        .size = sizeof(struct kui_app_def), .title = "Video Player", .icon = NULL,
        .width = width, .height = height, .resizable = true,
        .view = ui_view, .update = player_update, .close_msg = MSG_CLOSE,
        .keys_msg = MSG_KEYS, .choices_msg = MSG_CHOICES, .setup = setup,
    };
}

void video_set_start_file(const char *file)
{
    start_file = file;
}

static void on_sigterm(int sig)
{
    (void)sig;
    player_stop_soon();                 /* the next tick quits, saving first */
}

int video_window(const char *file, bool test)
{
    struct settings *prefs = settings_open("video");
    int32_t width = WINDOW_W_DEFAULT, height = WINDOW_H_DEFAULT;
    if (prefs != NULL) {
        width = (int32_t)settings_get_int_in(prefs, "window", "width", WINDOW_W_DEFAULT,
                                             WINDOW_W_MIN, 4096);
        height = (int32_t)settings_get_int_in(prefs, "window", "height", WINDOW_H_DEFAULT,
                                              WINDOW_H_MIN, 4096);
        settings_close(prefs);
    }
    struct sigaction sa = { 0 };
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);
    start_file = file;
    ui_s.window_test = test;
    struct kui_app_def def = video_app_def(width, height);
    int code = kui_run_app(&def);
    if (code < 0) {
        fprintf(stderr, "video: no window: %s\n", error_name(-code));
        code = test ? EXIT_NO_DESKTOP : 1;
    }
    player_end();
    return code;
}

static int usage(FILE *out)
{
    fprintf(out,
            "usage: video [FILE]                   play FILE (or open the window to choose one)\n"
            "       video --selftest               check the player on the test disk's clips\n"
            "       video --selftest window FILE   only the window check (part of --selftest)\n"
            "       video --bench FILE [SECONDS] [--scaler NAME] [--window]\n"
            "                                      decode, scale and present as fast as it goes\n"
            "                                      (no clock, no sound; default 10 s, full screen;\n"
            "                                      NAME: bilinear, fast, bicubic, point) and print\n"
            "                                      each stage's pictures per second\n"
            "In the window, F1 lists the keys.\n");
    return out == stdout ? 0 : 2;
}

int main(int argc, char **argv)
{
    av_log_set_level(AV_LOG_QUIET);
    if (argc >= 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0))
        return usage(stdout);
    if (argc >= 2 && strcmp(argv[1], "--bench") == 0)
        return video_bench(argc, argv);
    if (argc == 4 && strcmp(argv[1], "--selftest") == 0 && strcmp(argv[2], "window") == 0)
        return video_window(argv[3], true);
    if (argc >= 2 && strcmp(argv[1], "--selftest") == 0)
        return video_selftest(argc, argv);
    if (argc > 2 || (argc == 2 && argv[1][0] == '-'))
        return usage(stderr);
    return video_window(argc == 2 ? argv[1] : NULL, false);
}
