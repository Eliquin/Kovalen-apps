/*
 * main.c - Tank Fort: the window, the keys, the picture and the sound.
 *
 *   tankfort              play, in a window (F11: the whole screen)
 *   tankfort --selftest   the rules, the stages, the picture and the
 *                         sound, then a sound stream opened on Kovalen,
 *                         then (on the desktop) a short game played by
 *                         script in a full screen window, checked on the
 *                         screen; 0 if all pass
 *   tankfort --help       the keys
 *
 * The game draws a 256x224 picture (art.c); here it is scaled by whole
 * steps to fill the window, centred, black around it. The rules run in
 * fixed steps of 1/120 s, as many as the time since the last frame asks
 * for. The sound is mixed here at 22050 Hz mono and kept a little ahead
 * of the stream's playback, so effects are heard at once.
 *
 * Keys: arrows or WASD drive (the last one pressed wins); Space, Z or J
 * fire; Enter starts; P pauses; F11 full screen; M sound; Esc leaves
 * full screen, pauses, or (paused, or on a menu) quits.
 * Cheats: Ctrl+1 god mode, Ctrl+2 full power, Ctrl+3 ten lives,
 * Ctrl+4 next stage, Ctrl+5 freeze the enemies, Ctrl+6 steel fort.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "tankfort.h"
#include "kovalen.h"
#include "wm/wm.h"
#include "gfx/gfx.h"

#define TITLE        "Tank Fort"
#define WINDOW_W     768                /* the picture times 3 */
#define WINDOW_H     672
#define AHEAD_FRAMES (SOUND_RATE / 16)  /* ~62 ms of sound queued */
#define MAX_CATCH_UP 30                 /* steps per frame at most (1/4 s) */
#define EXIT_NO_DESKTOP 3

#define PROBE_DIR    "/tmp/selftest-screen"
#define PROBE_FILE   PROBE_DIR "/probe"
#define ANSWER_FILE  PROBE_DIR "/answer"

static struct game g;
static uint32_t picture[VIEW_W * VIEW_H];
static struct {
    struct wm_window *window;
    bool quit, fullscreen, muted, focused, visible;
    int  stream;                        /* < 0: no sound */
    uint64_t last_ns;                   /* the rules' clock */
    double   seconds;                   /* for the drawing's animations */
    double   carry;                     /* time not yet stepped */
    struct input in;
    bool held[4];                       /* the arrow keys down, by enum dir */
    unsigned held_order[4], presses;    /* the last pressed wins */
    /* tankfort --selftest's window part */
    bool test;
    int  test_stage;            /* 0 playing by script, 1 paused and asked, 2 done */
    int  test_probe;            /* 0 asked, 1 ok, 2 no runner, -1 wrong      */
    long test_frames;
    float test_start_y;
    bool test_god, test_played, test_fired;
} app = { .stream = -1, .focused = true, .visible = true };

/* ---------------------------------------------------------------- sound -- */

static void play_sounds(void)
{
    uint32_t want = g.sounds;
    g.sounds = 0;
    for (int s = 0; s < SFX_COUNT; s++)
        if (want & (1u << s))
            sound_play((enum sfx)s);
}

static void feed_sound(void)
{
    if (app.stream < 0)
        return;
    struct audio_stream_status st;
    if (audio_stream_status(app.stream, &st) != 0)
        return;
    if (st.queued_frames >= AHEAD_FRAMES)
        return;
    uint32_t frames = AHEAD_FRAMES - st.queued_frames;
    if (frames > st.room_frames)
        frames = st.room_frames;
    static int16_t buf[AHEAD_FRAMES];
    while (frames > 0) {
        sound_mix(buf, frames);
        long taken = audio_stream_write(app.stream, buf, frames * sizeof buf[0], 0);
        if (taken <= 0)
            break;
        frames -= (uint32_t)taken / sizeof buf[0];
    }
}

static void set_muted(bool muted)
{
    app.muted = muted;
    if (app.stream >= 0)
        audio_stream_volume(app.stream, 100, muted);
}

/* ---------------------------------------------------------------- keys -- */

static void release_all(void)
{
    struct input none = { 0 };
    none.dir = -1;
    app.in = none;
    memset(app.held, 0, sizeof app.held);
}

static void hold(enum dir d, bool down, bool press)
{
    app.held[d] = down;
    if (press)
        app.held_order[d] = ++app.presses;
    int best = -1;
    for (int i = 0; i < 4; i++)
        if (app.held[i] && (best < 0 || app.held_order[i] > app.held_order[best]))
            best = i;
    app.in.dir = best;
}

static void pause_toggle(void)
{
    if (g.state == S_PLAY) {
        g.paused = !g.paused;
        release_all();
    }
}

static void set_fullscreen(bool on)
{
    if (wm_window_set_fullscreen(app.window, on) == 0)
        app.fullscreen = on;
}

static void on_key(const struct input_event *ev)
{
    bool down = ev->action != KEY_ACTION_RELEASE;
    bool press = ev->action == KEY_ACTION_PRESS;
    bool ctrl = (ev->modifiers & MOD_CTRL) != 0;
    struct input *in = &app.in;

    if (ctrl && press) {
        static const unsigned digits[] = { KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6 };
        for (int i = 0; i < CHEAT_LAST; i++)
            if (ev->key == digits[i]) {
                game_cheat(&g, (enum cheat)(CHEAT_GOD + i));
                return;
            }
        if (ev->key == KEY_Q)
            app.quit = true;
    }

    switch (ev->key) {
    case KEY_LEFT:  case KEY_A: hold(LEFT, down, press); break;
    case KEY_RIGHT: case KEY_D: hold(RIGHT, down, press); break;
    case KEY_DOWN:  case KEY_S: hold(DOWN, down, press); break;
    case KEY_UP:    case KEY_W: hold(UP, down, press); break;
    case KEY_SPACE: case KEY_Z: case KEY_J: case KEY_X:
        if (press)
            in->fire_pressed = true;
        in->fire = down;
        break;
    case KEY_ENTER:
        if (press) {
            if (g.state == S_PLAY)
                pause_toggle();
            else
                in->start_pressed = true;
        }
        break;
    case KEY_P:
        if (press)
            pause_toggle();
        break;
    case KEY_M:
        if (press && !ctrl)
            set_muted(!app.muted);
        break;
    case KEY_F11:
        if (press)
            set_fullscreen(!app.fullscreen);
        break;
    case KEY_ESCAPE:
        if (!press)
            break;
        if (app.fullscreen)
            set_fullscreen(false);
        else if (g.state == S_PLAY && !g.paused)
            pause_toggle();
        else
            app.quit = true;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------- picture -- */

static void present(void)
{
    struct gfx_surface *s = wm_window_surface(app.window);
    if (s == NULL || s->width <= 0 || s->height <= 0)
        return;
    art_draw(&g, picture, app.seconds);
    art_scale(picture, s->pixels, s->width, s->height, s->stride);
    wm_window_present(app.window, NULL, 0);
}

/* Run the rules up to `now`. */
static void advance(uint64_t now)
{
    if (app.last_ns == 0 || now < app.last_ns)
        app.last_ns = now;
    double dt = (double)(now - app.last_ns) / 1e9;
    app.last_ns = now;
    app.seconds += dt;
    app.carry += dt;
    int steps = 0;
    while (app.carry >= STEP_S && steps < MAX_CATCH_UP) {
        game_step(&g, &app.in);
        app.carry -= STEP_S;
        steps++;
    }
    if (steps == MAX_CATCH_UP)
        app.carry = 0;                  /* too far behind: drop the rest */
    play_sounds();
}

/* The window test: Enter on the title, then Ctrl+1, Space and driving
 * up, through the keys as a player would press them; then P, and the
 * paused picture is checked on the screen. */
static void test_key(unsigned key, bool down, bool ctrl)
{
    struct input_event ev = { 0 };
    ev.key = key;
    ev.action = down ? KEY_ACTION_PRESS : KEY_ACTION_RELEASE;
    ev.modifiers = ctrl ? MOD_CTRL : 0;
    on_key(&ev);
}

static void test_step(void)
{
    if (!app.test)
        return;
    if (app.test_stage == 0) {
        if (app.test_frames == 10)
            test_key(KEY_ENTER, true, false);
        if (app.test_frames == 11)
            test_key(KEY_ENTER, false, false);
        if (g.state == S_PLAY && !app.test_god) {
            test_key(KEY_1, true, true);
            test_key(KEY_1, false, true);
            app.test_god = CHEAT_ON(&g, CHEAT_GOD);
            app.test_start_y = g.tank[0].y;
            test_key(KEY_UP, true, false);
        }
        if (app.test_god && !app.test_fired && g.tank[0].spawn_t <= 0) {
            test_key(KEY_SPACE, true, false);
            test_key(KEY_SPACE, false, false);
            for (int i = 0; i < SHELLS; i++)
                if (g.shell[i].alive && g.shell[i].owner == 0)
                    app.test_fired = true;
        }
        int32_t sw = 0, sh = 0, work = 0;
        wm_screen_size(&sw, &sh, &work);
        struct gfx_surface *s = wm_window_surface(app.window);
        if (app.test_god && g.state == S_PLAY && app.test_fired && g.tank[0].y < app.test_start_y - 48 &&
            s != NULL && s->width == sw && s->height == sh) {
            test_key(KEY_UP, false, false);
            test_key(KEY_P, true, false);
            test_key(KEY_P, false, false);
            app.test_played = g.paused;
            present();
            /* Three pixels of the paused picture, full screen: the
             * window's pixels are the screen's. */
            static const int at[3][2] = { { 1, 1 }, { 2, 3 }, { 3, 1 } };
            char lines[3][40];
            for (int i = 0; i < 3; i++) {
                int32_t x = s->width * at[i][0] / 4, y = s->height * at[i][1] / 4;
                snprintf(lines[i], sizeof lines[i], "%d %d %06x\n", (int)x, (int)y,
                         (unsigned)(s->pixels[(size_t)y * s->stride + x] & 0xFFFFFF));
                printf("tankfort --selftest window: drew %s", lines[i]);
            }
            struct stat st;
            app.test_probe = 2;
            if (stat(PROBE_DIR, &st) == 0) {
                remove(ANSWER_FILE);
                FILE *f = fopen(PROBE_FILE ".new", "w");
                if (f != NULL) {
                    for (int i = 0; i < 3; i++)
                        fputs(lines[i], f);
                    if (fclose(f) == 0 && rename(PROBE_FILE ".new", PROBE_FILE) == 0)
                        app.test_probe = 0;
                }
            }
            app.test_stage = 1;
        }
        return;
    }
    if (app.test_stage == 1) {
        FILE *f = app.test_probe == 0 ? fopen(ANSWER_FILE, "r") : NULL;
        if (f != NULL) {
            char line[200] = "";
            if (fgets(line, sizeof line, f) != NULL) {
                app.test_probe = strncmp(line, "ok", 2) == 0 ? 1 : -1;
                printf("tankfort --selftest window: the screen probe says: %s", line);
            }
            fclose(f);
        }
        if (app.test_probe != 0) {
            app.test_stage = 2;
            app.quit = true;
        }
    }
}

static void on_sigterm(int sig)
{
    (void)sig;
    app.quit = true;
}

static int run_window(void)
{
    int err = 0;
    if (app.test)
        printf("tankfort --selftest window: opening a window\n");
    app.window = wm_window_open(TITLE, WINDOW_W, WINDOW_H, WM_FLAG_RESIZABLE | WM_FLAG_FLIP,
                                NULL, &err);
    if (app.window == NULL) {
        fprintf(stderr, "tankfort: no window (error %d): it runs on the desktop\n", err);
        return app.test ? EXIT_NO_DESKTOP : 1;
    }
    struct sigaction sa = { 0 };
    sa.sa_handler = on_sigterm;
    sigaction(SIGTERM, &sa, NULL);

    sound_init();
    app.stream = audio_stream_open_simple(1, SOUND_RATE);
    if (app.test) {
        set_muted(true);
        set_fullscreen(true);
    }
    release_all();
    game_init(&g);
    app.last_ns = uptime_ns();
    play_sounds();
    present();
    wm_window_animate(app.window, true);

    uint64_t deadline = uptime_ns() + 60ull * 1000000000ull;
    while (!app.quit) {
        if (app.test && uptime_ns() > deadline)
            break;
        struct wm_event ev;
        /* Frames come while the window can be seen; otherwise a slow tick
         * keeps the sound fed and the clock honest. */
        int got = wm_wait_event(&ev, app.visible ? 20 : 50);
        if (got < 0)
            break;
        if (got > 0) {
            switch (ev.type) {
            case WM_EVENT_CLOSE:
            case WM_EVENT_GONE:
                app.quit = true;
                break;
            case WM_EVENT_KEY:
                on_key(&ev.input);
                break;
            case WM_EVENT_FOCUS:
                app.focused = ev.on;
                if (!ev.on && !app.test) {
                    release_all();
                    if (g.state == S_PLAY && !g.paused)
                        pause_toggle();
                }
                break;
            case WM_EVENT_VISIBLE:
                app.visible = ev.on;
                if (!ev.on && !app.test && g.state == S_PLAY && !g.paused)
                    pause_toggle();
                break;
            case WM_EVENT_RESIZE:
                present();
                break;
            case WM_EVENT_FRAME:
                if (app.test_stage > 0)
                    break;              /* the asked-about picture stays */
                advance(ev.frame.next_ns);
                feed_sound();
                present();
                app.test_frames++;
                break;
            default:
                break;
            }
        }
        if (!app.visible) {
            advance(uptime_ns());
            feed_sound();
        } else if (got == 0) {
            feed_sound();
        }
        test_step();
    }
    wm_window_animate(app.window, false);
    if (app.stream >= 0)
        handle_close(app.stream);
    wm_window_close(app.window);
    if (!app.test)
        return 0;
    const char *probe = app.test_probe == 1 ? "on the screen"
                      : app.test_probe == 2 ? "not checked on the screen (no runner)"
                      : app.test_probe == -1 ? "NOT ON THE SCREEN" : "NO ANSWER";
    bool ok = app.test_god && app.test_fired && app.test_played && (app.test_probe == 1 || app.test_probe == 2);
    printf("%s: tankfort --selftest window: %ld frames, Ctrl+1 %s, Space %s, %s, "
           "the paused picture %s\n",
           ok ? "ok" : "FAILED", app.test_frames, app.test_god ? "turned god mode on" : "DID NOTHING",
           app.test_fired ? "fired a shell" : "FIRED NOTHING",
           app.test_played ? "the tank drove up and P paused" : "NO PLAY REACHED", probe);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------- selftest -- */

/* The game's own checks, then what only Kovalen can show: a sound stream
 * opens (streams work without a sound device) and takes the mix. */
static int selftest(void)
{
    int failed = tankfort_selftest();
    int stream = audio_stream_open_simple(1, SOUND_RATE);
    if (stream < 0) {
        printf("tankfort selftest: FAILED: a sound stream at %d Hz opens (error %d)\n", SOUND_RATE,
               stream);
        failed = failed ? failed : 1;
    } else {
        static int16_t buf[1024];
        sound_init();
        sound_play(SFX_FIRE);
        sound_mix(buf, 1024);
        long taken = audio_stream_write(stream, buf, sizeof buf, 0);
        if (taken <= 0) {
            printf("tankfort selftest: FAILED: the sound stream takes the mix (%ld)\n", taken);
            failed = failed ? failed : 1;
        } else {
            printf("ok: a sound stream at %d Hz opens and takes the mix\n", SOUND_RATE);
        }
        handle_close(stream);
    }
    app.test = true;
    int window = run_window();
    if (window == EXIT_NO_DESKTOP)
        printf("tankfort selftest: no desktop here: the window part skipped\n");
    else if (window != 0)
        failed = failed ? failed : 1;
    printf("tankfort selftest: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}

static void usage(FILE *out)
{
    fprintf(out,
            "Tank Fort - guard the beacon against twenty tanks a stage.\n"
            "  tankfort              play, in a window\n"
            "  tankfort --selftest   check the game; 0 if all is well\n"
            "Keys: arrows or WASD drive; Space, Z or J fire; Enter start; P pause;\n"
            "F11 full screen; M sound; Esc quit.\n"
            "Cheats: Ctrl+1 god mode, Ctrl+2 full power, Ctrl+3 ten lives,\n"
            "Ctrl+4 next stage, Ctrl+5 freeze the enemies, Ctrl+6 steel fort.\n");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--selftest") == 0)
        return selftest();
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        usage(stdout);
        return 0;
    }
    if (argc > 1) {
        usage(stderr);
        return 2;
    }
    return run_window();
}
