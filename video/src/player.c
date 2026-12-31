/*
 * player.c - the Video Player's state and update: what each message and
 * command does.
 *
 * THE CLOCK. While a film plays the window asks for a message per screen
 * refresh (kui_frames, MSG_FRAME, with the time that refresh is shown):
 * the picture due then is picked (engine_pick, the sound's clock, plus
 * the person's audio delay) and, if it is a new one, the picture element
 * is drawn again - one refresh, one picture, never a queue of them. A
 * 40 ms timer (MSG_TICK) does the rest: the end of the file, the A-B
 * repeat, the controls hiding, the messages going, the seek bar's time -
 * and picks pictures too while the window is hidden (no refreshes come
 * then, but the decoder must not wait for a window nobody sees).
 *
 * THE PLAYLIST. Opening a file reads its folder's other videos on a kui
 * task (playlist.c): Next / Previous and the list at the side, and with
 * "Play the next video" on (the default) an episode's end opens the next.
 * The person can make the list their own (add videos and folders, take
 * out, move, load and save .m3u / .m3u8, shuffle, repeat it); clearing it,
 * or loading a file over it, asks first, and only the person can.
 *
 * REMEMBERED (/config/video.conf): the volume and mute; where the last
 * files were stopped ([resume], resume.c's keys: a film moved or renamed
 * goes on); the recent files ([recent], for File > Recent and the start
 * page); the settings dialog's choices ([player], [subtitles], [video]);
 * View's menu bar, bottom bar and playlist ([view]);
 * shuffle and repeat ([playlist]); the person's own playlist in
 * /config/video-playlist.m3u8.
 * Nothing of the person's goes anywhere else: the player has no network,
 * no account and no cloud.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "video.h"
#include "ui.h"
#include "kovalen.h"
#include "settings.h"
#include "gfx/bmp.h"
#include "gfx/system.h"
#include "wm/wm.h"

#define TICK_MS           40        /* while a film plays                      */
#define TICK_IDLE_MS      250       /* paused, or nothing open: messages expire */

#define OSD_MS            2500
#define FLASH_MS          500
#define DRAG_SEEK_MS      120       /* dragging the bar seeks this often         */
#define RESUME_MAX        8
#define RESUME_MIN_S      10.0
#define DELAY_STEP        0.05      /* audio delay steps: 50 ms                  */
#define DELAY_MAX         2.0
#define SUBS_DELAY_STEP   0.1
#define SUBS_DELAY_MAX    30.0
#define PREVIOUS_RESTARTS 3.0       /* Previous past this far in: from the start */
#define SRT_MAX           (8u << 20)
#define WINDOW_TEST_MS    120000    /* the window test gives up after this */
/* Kovalen's screen probe (its docs/APPS-SDK.md section 3): under its app
 * test runner this folder exists; the player writes there which pixel of
 * the picture it drew where, and the runner, which sees the screen,
 * answers whether the screen shows it. */
#define PROBE_DIR    "/tmp/selftest-screen"
#define PROBE_FILE   PROBE_DIR "/probe"
#define ANSWER_FILE  PROBE_DIR "/answer"

struct ui_state ui_s = { .menu_open = MENU_NONE, .menu_bar_shown = true, .bottom_bar_shown = true };

/* A task's data (kui_task_start): the worker's alone until its message. */
struct folder_job { char folder[VIDEO_PATH_MAX]; struct playlist list; };
/* The person's playlist work on a task: a folder to add, or an .m3u to
 * read (outside data: parsed off the UI thread, playlist.c). */
enum list_kind { LIST_ADD_FOLDER = 1, LIST_LOAD_M3U };
struct list_job {
    enum list_kind kind;
    char path[VIDEO_PATH_MAX];
    struct playlist list;
    struct m3u_report report;
};
#define PLAYLIST_FILE "/config/video-playlist.m3u8"   /* the person's own list, kept */
/* An .srt read and parsed on a task (hostile input: off the UI thread),
 * for the film open when it started (`film`): one opened meanwhile
 * doesn't get it. */
struct srt_job {
    char path[VIDEO_PATH_MAX];
    char film[VIDEO_PATH_MAX];
    struct sub_list list;
    bool latin1;
    long cues;
};

static struct {
    struct settings  *prefs;
    bool              test;
    bool              loaded;
    struct engine     engine;
    char              path[VIDEO_PATH_MAX];
    char              key[RESUME_KEY_MAX];
    char              error[400];
    struct picture    cur;
    bool              paused, ended, stepped;
    char              stopped[200];
    unsigned          volume;
    bool              muted;
    int               speed_tenths;
    struct eq_settings eq;                      /* the equaliser (saved)          */
    double            ab_a, ab_b;               /* < 0: not set */
    bool              repeat, repeat_all, shuffle;     /* one video; the list; its order */
    double            audio_delay, subs_delay;
    enum fit          fit;
    enum aspect       aspect;
    int               rotation;                 /* the person's, on top of the file's */
    struct bitmap_sub bitmap;
    uint64_t          bitmap_id;
    long              shown_second;
    /* the folder */
    struct playlist   playlist;
    long              playlist_at;
    struct folder_job reading;
    int               reading_task;                 /* the task's id, or 0 */
    long              list_selected;                /* the row the list's keys act on */
    uint32_t         *order;                        /* shuffled: the playing order */
    size_t            order_count;                  /* 0: to be made again */
    struct list_job   list_job;
    int               list_task;
    int               save_request;                 /* Save playlist's chooser, or 0 */
    uint64_t          last_frame_ms;                /* the last refresh message */
    uint32_t          tick_ms;                      /* the tick timer's period */
    /* a chosen .srt, read by a task */
    struct srt_job    srt;
    char              folder_failed[VIDEO_PATH_MAX];  /* the last that couldn't be listed */
    int               srt_task;
    /* remembered */
    struct recent     recent[RECENT_MAX];
    size_t            recent_count;
    bool              resume_on, auto_next, wheel_seeks, subs_box;
    int               seek_step, subs_size;
    char              scaler[16];
    volatile sig_atomic_t stop_soon;            /* SIGTERM */
    /* video --selftest window */
    struct {
        int      stage;                         /* 0 playing, 1 paused, 2 probed, 3 asked */
        long     presented;                     /* pictures picked, each once        */
        bool     out_of_order;
        double   last_pts;
        int      probe;                         /* 0 waiting, 1 on screen, -1 not, 2 no runner */
        uint64_t deadline;
    } wt;
} p = { .ab_a = -1, .ab_b = -1, .playlist_at = -1, .list_selected = -1 };

static void list_changed(void);

/* ---------------------------------------------------------------- small */

void format_time(double seconds, bool hours, char *out, size_t size)
{
    unsigned s = !(seconds > 0) ? 0 : seconds >= 359999 ? 359999 : (unsigned)seconds;
    if (hours || s >= 3600)
        snprintf(out, size, "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60);
    else
        snprintf(out, size, "%u:%02u", s / 60, s % 60);
}

const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static uint64_t now_ms(void)
{
    return uptime_ms();
}

static void osd(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void osd(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(ui_s.osd, sizeof ui_s.osd, format, args);
    va_end(args);
    ui_s.osd_until = now_ms() + OSD_MS;
    picture_changed();
}

static void tick_rate(void);

static void shown_again(void)
{
    ui_s.motion_ms = now_ms();          /* a key or a command shows the controls */
}

static double clampd(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* ------------------------------------------------------------ the reads */

bool player_loaded(void) { return p.loaded; }
bool player_playing(void) { return p.loaded && !p.paused && !p.ended; }
const char *player_path(void) { return p.path; }
const char *player_error(void) { return p.error; }
unsigned player_volume(void) { return p.volume; }
bool player_muted(void) { return p.muted; }
int player_speed_tenths(void) { return p.speed_tenths; }
const struct eq_settings *player_eq(void) { return &p.eq; }
struct engine *player_engine(void) { return p.loaded ? &p.engine : NULL; }
const struct playlist *player_playlist(void) { return &p.playlist; }
long player_playlist_at(void) { return p.playlist_at; }
long player_list_selected(void) { return p.list_selected; }
bool player_shuffle(void) { return p.shuffle; }
bool player_repeat_all(void) { return p.repeat_all; }
double player_ab_a(void) { return p.ab_a; }
double player_audio_delay(void) { return p.audio_delay; }
double player_subs_delay(void) { return p.subs_delay; }
enum fit player_fit(void) { return p.fit; }
enum aspect player_aspect(void) { return p.aspect; }
int player_subs_size(void) { return p.subs_size; }
bool player_subs_box(void) { return p.subs_box; }
bool player_resume_on(void) { return p.resume_on; }
bool player_auto_next(void) { return p.auto_next; }
bool player_wheel_seeks(void) { return p.wheel_seeks; }
int player_seek_step(void) { return p.seek_step; }
const char *player_scaler(void) { return p.scaler; }
const char *player_stopped(void) { return p.stopped; }
bool player_ended(void) { return p.ended; }

bool player_ab(double *a, double *b)
{
    if (a != NULL)
        *a = p.ab_a;
    if (b != NULL)
        *b = p.ab_b;
    return p.ab_a >= 0 && p.ab_b > p.ab_a;
}

int player_rotation(void)
{
    int file = p.loaded ? p.engine.rotation : 0;
    return ((file + p.rotation) % 360 + 360) % 360;
}

double player_position(void)
{
    if (!p.loaded)
        return 0;
    if (ui_s.seeking)
        return ui_s.seek_tenths / 10.0;
    if (p.stepped && p.cur.frame != NULL)
        return clampd(p.cur.pts - p.engine.start, 0, p.engine.duration > 0 ? p.engine.duration
                                                                           : 1e9);
    return engine_position(&p.engine);
}

double player_duration(void)
{
    return p.loaded ? p.engine.duration : 0;
}

const struct picture *player_picture(void)
{
    return p.loaded && p.cur.frame != NULL ? &p.cur : NULL;
}

size_t player_recent(const struct recent **out)
{
    *out = p.recent;
    return p.recent_count;
}

double player_clock(void)
{
    if (!p.loaded)
        return 0;
    if (p.stepped && p.cur.frame != NULL)
        return p.cur.pts;
    return engine_clock(&p.engine, uptime_ns());
}

size_t player_subtitle_text(char *out, size_t size)
{
    if (!p.loaded)
        return 0;
    return engine_subtitle(&p.engine, player_clock() - p.subs_delay, out, size);
}

const struct bitmap_sub *player_bitmap_subtitle(void)
{
    if (!p.loaded)
        return NULL;
    p.bitmap_id = engine_bitmap_subtitle(&p.engine, player_clock() - p.subs_delay, p.bitmap_id,
                                         &p.bitmap);
    return p.bitmap_id != 0 ? &p.bitmap : NULL;
}

/* ------------------------------------------------------------- settings */

/* The settings a self-test starts from, whatever the person chose. */
static void test_settings(void)
{
    p.volume = 0;
    p.muted = true;
    p.resume_on = p.auto_next = true;
    p.wheel_seeks = p.subs_box = false;
    p.seek_step = 5;
    p.subs_size = 100;
    snprintf(p.scaler, sizeof p.scaler, "bilinear");
    p.recent_count = 0;
    memset(&p.eq, 0, sizeof p.eq);
    ui_s.menu_bar_shown = ui_s.bottom_bar_shown = true;
    ui_s.playlist_shown = false;
}

static void load_settings(void)
{
    struct settings *s = p.prefs;
    p.volume = (unsigned)settings_get_int_in(s, "player", "volume", 100, 0, 100);
    p.muted = settings_get_bool(s, "player", "muted", false);
    p.resume_on = settings_get_bool(s, "player", "resume", true);
    p.auto_next = settings_get_bool(s, "player", "auto_next", true);
    p.wheel_seeks = settings_get_bool(s, "player", "wheel_seeks", false);
    p.seek_step = (int)settings_get_int_in(s, "player", "seek_step", 5, 1, 60);
    p.subs_size = (int)settings_get_int_in(s, "subtitles", "size", 100, 75, 200);
    p.subs_box = settings_get_bool(s, "subtitles", "box", false);
    /* the equaliser: off unless the file says on; a band that is missing
     * or not a number reads as 0 dB, and everything is kept in range */
    memset(&p.eq, 0, sizeof p.eq);
    p.eq.on = settings_get_bool(s, "equalizer", "on", false);
    p.eq.preamp = (int8_t)settings_get_int_in(s, "equalizer", "preamp", 0, -EQ_GAIN_MAX,
                                              EQ_GAIN_MAX);
    const char *gains[EQ_BANDS];
    size_t bands = settings_get_list(s, "equalizer", "gains", gains, EQ_BANDS);
    for (size_t b = 0; b < bands; b++) {
        char *end;
        long v = strtol(gains[b], &end, 10);
        p.eq.gain[b] = (int8_t)(end != gains[b] && *end == '\0' && v >= -EQ_GAIN_MAX &&
                                v <= EQ_GAIN_MAX ? v : 0);
    }
    eq_clamp(&p.eq);
    const char *scaler = settings_get_string(s, "video", "scaler", "bilinear");
    snprintf(p.scaler, sizeof p.scaler, "%s", scaler_flags_for(scaler) > 0 ? scaler : "bilinear");
    ui_s.menu_bar_shown = settings_get_bool(s, "view", "menu_bar", true);
    ui_s.bottom_bar_shown = settings_get_bool(s, "view", "bottom_bar", true);
    ui_s.playlist_shown = settings_get_bool(s, "view", "playlist", false);
    /* recent files: three lists of the same length (a broken file: the
     * shortest decides; nonsense numbers read as 0) */
    const char *files[RECENT_MAX], *pos[RECENT_MAX], *len[RECENT_MAX];
    size_t n = settings_get_list(s, "recent", "files", files, RECENT_MAX);
    size_t m = settings_get_list(s, "recent", "positions", pos, RECENT_MAX);
    size_t k = settings_get_list(s, "recent", "durations", len, RECENT_MAX);
    p.recent_count = 0;
    for (size_t i = 0; i < n; i++) {
        if (files[i][0] != '/' || strlen(files[i]) >= VIDEO_PATH_MAX)
            continue;
        struct recent *r = &p.recent[p.recent_count++];
        snprintf(r->path, sizeof r->path, "%s", files[i]);
        r->position = i < m ? clampd(atof(pos[i]), 0, 1e7) : 0;
        r->duration = i < k ? clampd(atof(len[i]), 0, 1e7) : 0;
        if (!isfinite(r->position))
            r->position = 0;
        if (!isfinite(r->duration))
            r->duration = 0;
    }
}

static void save_recent(void)
{
    if (p.prefs == NULL || p.test)
        return;
    const char *files[RECENT_MAX], *pos[RECENT_MAX], *len[RECENT_MAX];
    static char pos_text[RECENT_MAX][24], len_text[RECENT_MAX][24];
    for (size_t i = 0; i < p.recent_count; i++) {
        files[i] = p.recent[i].path;
        snprintf(pos_text[i], sizeof pos_text[i], "%.1f", p.recent[i].position);
        snprintf(len_text[i], sizeof len_text[i], "%.1f", p.recent[i].duration);
        pos[i] = pos_text[i];
        len[i] = len_text[i];
    }
    settings_set_list(p.prefs, "recent", "files", files, p.recent_count);
    settings_set_list(p.prefs, "recent", "positions", pos, p.recent_count);
    settings_set_list(p.prefs, "recent", "durations", len, p.recent_count);
}

/* The open file to the top of the recent list, with where it is now. */
static void touch_recent(void)
{
    if (!p.loaded)
        return;                         /* (a test's list stays in memory: save_recent) */
    struct recent r = { .position = engine_position(&p.engine), .duration = p.engine.duration };
    snprintf(r.path, sizeof r.path, "%s", p.path);
    size_t at = p.recent_count;
    for (size_t i = 0; i < p.recent_count; i++)
        if (strcmp(p.recent[i].path, p.path) == 0)
            at = i;
    if (at == p.recent_count && p.recent_count == RECENT_MAX)
        at = RECENT_MAX - 1;            /* the oldest goes */
    else if (at == p.recent_count)
        p.recent_count++;
    memmove(&p.recent[1], &p.recent[0], at * sizeof p.recent[0]);
    p.recent[0] = r;
    save_recent();
}

static double resume_position(const char *path, const char *key)
{
    const char *files[RESUME_MAX], *positions[RESUME_MAX];
    size_t n = settings_get_list(p.prefs, "resume", "files", files, RESUME_MAX);
    size_t m = settings_get_list(p.prefs, "resume", "positions", positions, RESUME_MAX);
    long i = resume_find(files, n < m ? n : m, key, path);
    double at = i < 0 ? 0 : atof(positions[i]);
    return isfinite(at) && at > 0 ? at : 0;
}

/* Remember where the open file is (or forget it near either end). */
static void remember_position(void)
{
    if (!p.loaded || p.prefs == NULL || p.test)
        return;
    double at = engine_position(&p.engine), length = p.engine.duration;
    bool keep = p.resume_on && (!p.ended || p.stopped[0]) && at >= RESUME_MIN_S &&
                (length <= 0 || at < length - RESUME_MIN_S);
    const char *files[RESUME_MAX], *positions[RESUME_MAX];
    size_t n = settings_get_list(p.prefs, "resume", "files", files, RESUME_MAX);
    size_t m = settings_get_list(p.prefs, "resume", "positions", positions, RESUME_MAX);
    if (m < n)
        n = m;
    static char keep_files[RESUME_MAX][VIDEO_PATH_MAX], keep_pos[RESUME_MAX][24];
    const char *new_files[RESUME_MAX], *new_pos[RESUME_MAX];
    size_t count = 0;
    const char *me = p.key[0] ? p.key : p.path;
    if (keep) {
        snprintf(keep_files[0], sizeof keep_files[0], "%s", me);
        snprintf(keep_pos[0], sizeof keep_pos[0], "%.1f", at);
        new_files[0] = keep_files[0];
        new_pos[0] = keep_pos[0];
        count = 1;
    }
    for (size_t i = 0; i < n && count < RESUME_MAX; i++) {
        if (resume_find(&files[i], 1, p.key, p.path) == 0)
            continue;                   /* itself: replaced above, or dropped */
        snprintf(keep_files[count], sizeof keep_files[count], "%s", files[i]);
        snprintf(keep_pos[count], sizeof keep_pos[count], "%s", positions[i]);
        new_files[count] = keep_files[count];
        new_pos[count] = keep_pos[count];
        count++;
    }
    settings_set_list(p.prefs, "resume", "files", new_files, count);
    settings_set_list(p.prefs, "resume", "positions", new_pos, count);
    touch_recent();
    if (p.recent_count > 0 && strcmp(p.recent[0].path, p.path) == 0 && !keep) {
        p.recent[0].position = 0;       /* watched to the end: from the start next time */
        save_recent();
    }
}

static void save_eq(void)
{
    if (p.prefs == NULL || p.test)
        return;
    char text[EQ_BANDS][8];
    const char *gains[EQ_BANDS];
    for (int b = 0; b < EQ_BANDS; b++) {
        snprintf(text[b], sizeof text[b], "%d", p.eq.gain[b]);
        gains[b] = text[b];
    }
    settings_set_bool(p.prefs, "equalizer", "on", p.eq.on);
    settings_set_int(p.prefs, "equalizer", "preamp", p.eq.preamp);
    settings_set_list(p.prefs, "equalizer", "gains", gains, EQ_BANDS);
    if (settings_dirty(p.prefs))
        settings_save(p.prefs);
}

static void save_settings(void)
{
    if (p.prefs == NULL || p.test)
        return;
    if (settings_get_int(p.prefs, "player", "volume", 100) != p.volume)
        settings_set_int(p.prefs, "player", "volume", p.volume);
    if (settings_get_bool(p.prefs, "player", "muted", false) != p.muted)
        settings_set_bool(p.prefs, "player", "muted", p.muted);
    if (settings_dirty(p.prefs))
        settings_save(p.prefs);
}

/* ----------------------------------------------------------- the window */

/* View's choices, kept at once (as the Settings dialog's are): the menu
 * bar, the bottom bar, the playlist. Only the person's own: an agent may
 * show the playlist for a moment, but what the window looks like next
 * time is the person's. */
static void save_view(enum kui_source source)
{
    if (p.prefs == NULL || p.test || source == KUI_SOURCE_AGENT)
        return;
    settings_set_bool(p.prefs, "view", "menu_bar", ui_s.menu_bar_shown);
    settings_set_bool(p.prefs, "view", "bottom_bar", ui_s.bottom_bar_shown);
    settings_set_bool(p.prefs, "view", "playlist", ui_s.playlist_shown);
    if (settings_dirty(p.prefs))
        settings_save(p.prefs);
}

/* The window's size for the next start (not a full screen's). */
static void remember_window(void)
{
    if (p.test || p.prefs == NULL || ui_s.full_screen)
        return;
    int32_t w = 0, h = 0;
    kui_frame_points(kui_app_ui(ui_s.kui), &w, &h);
    if (w < 480 || h < 320 || w > 4096 || h > 4096)
        return;
    if (settings_get_int(p.prefs, "window", "width", 0) != w)
        settings_set_int(p.prefs, "window", "width", w);
    if (settings_get_int(p.prefs, "window", "height", 0) != h)
        settings_set_int(p.prefs, "window", "height", h);
}

/* The window's title: the playing item's name alone (the owner, 29
 * December 2026), "Video Player" with nothing open. A name too long for
 * the title is cut on a whole character. */
static void set_title(void)
{
    char title[KUI_TITLE_MAX];
    if (p.loaded || p.error[0]) {
        const char *name = base_name(p.path);
        size_t n = strlen(name);
        if (n > sizeof title - 1) {
            n = sizeof title - 1;
            while (n > 0 && ((unsigned char)name[n] & 0xC0) == 0x80)
                n--;
        }
        snprintf(title, sizeof title, "%.*s", (int)n, name);
    } else {
        snprintf(title, sizeof title, "Video Player");
    }
    (void)kui_set_title(ui_s.kui, title);   /* a bad name (refused): the old title stays */
}

static void frames_on(bool on)
{
    (void)kui_frames(ui_s.kui, on ? MSG_FRAME : 0);
}

/* ------------------------------------------------------------ the file */

static void read_folder(const char *path);
static void seek_pending_now(void);
static void remember_window(void);

static void close_file(void)
{
    if (!p.loaded)
        return;
    remember_position();
    save_settings();
    bitmap_sub_free(&p.bitmap);
    p.bitmap_id = 0;
    picture_release(&p.cur);
    picture_forget();
    engine_close(&p.engine);
    p.loaded = false;
    p.stepped = false;
    p.ab_a = p.ab_b = -1;
    frames_on(false);
}

static void open_file(const char *path)
{
    close_file();
    snprintf(p.path, sizeof p.path, "%s", path);
    p.error[0] = '\0';
    p.ended = p.paused = p.stepped = false;
    p.stopped[0] = '\0';
    p.key[0] = '\0';
    p.rotation = 0;
    p.audio_delay = p.subs_delay = 0;
    struct engine_options opt = { .volume = p.volume, .muted = p.muted || p.test,
                                  .speed = p.speed_tenths / 10.0, .eq = p.eq,
                                  .bitexact = ui_s.headless };  /* the same picture each test */
    if (p.test)
        opt.volume = 0;
    char why[256];
    if (engine_open(&p.engine, path, &opt, false, why, sizeof why) < 0) {
        snprintf(p.error, sizeof p.error, "%s can't be played. %s", base_name(path), why);
    } else {
        p.loaded = true;
        struct engine *e = &p.engine;
        if (e->video_missing)
            osd("The video (%s) can't be decoded here: only the sound plays.", e->video_codec);
        else if (e->audio_index < 0 && e->audio_removed != NULL)
            osd("%s: only the picture plays.", e->audio_removed);
        else if (e->audio_index < 0 && e->audio_codec[0])
            osd("The sound (%s) can't be decoded here: only the picture plays.", e->audio_codec);
        else if (e->sub_choice == SUB_EXTERNAL)
            osd("Subtitles: %s%s", base_name(path), e->external_latin1 ? " (.srt, Latin-1)"
                                                                       : " (.srt)");
        if (p.test || !resume_key(path, p.key, sizeof p.key))
            p.key[0] = '\0';
        double at = p.test || !p.resume_on ? 0 : resume_position(path, p.key);
        if (at >= RESUME_MIN_S && (e->duration <= 0 || at < e->duration - RESUME_MIN_S)) {
            /* from the keyframe just before (engine.c, near_keyframe): the
             * picture and the sound at once, a few seconds before where
             * it was stopped */
            engine_seek_near(e, at);
            char t[24];
            format_time(at, false, t, sizeof t);
            osd("Going on from about %s (Home: from the start)", t);
        }
        frames_on(true);
        touch_recent();
        read_folder(path);
    }
    ui_s.motion_ms = now_ms();
    p.shown_second = -1;
    picture_changed();
    set_title();
    tick_rate();
}

/* The folder's videos (a task: playlist.c). The open file's place is
 * found when it comes back. */
static int64_t folder_work(void *data, const kui_task *task)
{
    (void)task;
    struct folder_job *job = data;      /* the task's own until its message */
    return playlist_read(job->folder, &job->list);
}

static void read_folder(const char *path)
{
    char folder[VIDEO_PATH_MAX];
    snprintf(folder, sizeof folder, "%s", path);
    char *slash = strrchr(folder, '/');
    if (slash == NULL)
        return;
    if (slash == folder)
        slash[1] = '\0';
    else
        *slash = '\0';
    if (playlist_own(&p.playlist) && p.playlist.count > 0) {
        /* the person's own list: the file joins it (at the end) */
        p.playlist_at = playlist_find(&p.playlist, path);
        if (p.playlist_at < 0) {
            int r = playlist_add(&p.playlist, path);
            if (r < 0)
                osd("Not added to the playlist: %s", error_name(-r));
            else
                p.playlist_at = (long)p.playlist.count - 1;
            list_changed();
        }
        return;
    }
    if (strcmp(folder, p.playlist.folder) == 0 && p.playlist.count > 0) {
        p.playlist_at = playlist_find(&p.playlist, path);
        return;                         /* the same folder: no need to read it again */
    }
    p.playlist_at = -1;
    if (p.reading_task > 0)
        return;                         /* one at a time: the answer reads the newest */
    if (strcmp(folder, p.folder_failed) == 0)
        return;                         /* it couldn't be listed: not again and again */
    snprintf(p.reading.folder, sizeof p.reading.folder, "%s", folder);
    int id = kui_task_start(ui_s.kui, MSG_PLAYLIST_READ, folder_work, &p.reading);
    p.reading_task = id > 0 ? id : 0;
}

static void folder_read(const struct kui_msg *m)
{
    p.reading_task = 0;
    if (m->value < 0)
        snprintf(p.folder_failed, sizeof p.folder_failed, "%s", p.reading.folder);
    else
        p.folder_failed[0] = '\0';
    if (m->value >= 0 && playlist_own(&p.playlist) && p.playlist.count > 0) {
        /* the person made a list of their own meanwhile: it stays */
        playlist_free(&p.reading.list);
        return;
    }
    if (m->value >= 0) {
        playlist_free(&p.playlist);
        p.playlist = p.reading.list;    /* it moves over: names and all */
        memset(&p.reading.list, 0, sizeof p.reading.list);
        p.order_count = 0;
        p.list_selected = -1;
    } else {
        playlist_free(&p.reading.list);
    }
    /* the file open now may be in another folder (opened meanwhile) */
    if (p.loaded) {
        char folder[VIDEO_PATH_MAX];
        snprintf(folder, sizeof folder, "%s", p.path);
        char *slash = strrchr(folder, '/');
        if (slash != NULL)
            *(slash == folder ? slash + 1 : slash) = '\0';
        if (strcmp(folder, p.playlist.folder) != 0) {
            read_folder(p.path);
            return;
        }
        p.playlist_at = playlist_find(&p.playlist, p.path);
    }
}

static void open_in_folder(long index)
{
    if (index < 0 || (size_t)index >= p.playlist.count)
        return;
    char path[VIDEO_PATH_MAX];
    if ((size_t)snprintf(path, sizeof path, "%s", p.playlist.paths[index]) >= sizeof path) {
        osd("That video's path is too long to open.");
        return;
    }
    open_file(path);
}

/* --------------------------------------------------------- the playlist */

/* The person's own list is kept in /config (an .m3u8, saved whole and
 * atomically: a power cut leaves the old one or the new one); a folder's
 * list is made again from the folder, so nothing is kept for it. */
static void list_keep(void)
{
    if (p.test || !playlist_own(&p.playlist))
        return;
    if (!settings_persistent())
        return;                         /* no /config on a disk: nothing outlives the run */
    size_t size = 0;
    char *text = playlist_m3u(&p.playlist, &size);
    int r = text != NULL ? file_save_atomic(PLAYLIST_FILE, text, size) : -ENOMEM;
    free(text);
    if (r < 0)
        osd("The playlist could not be kept for next time: %s", error_name(-r));
}

/* After any change to the list: the shuffled order is made again, the
 * selection kept in range, the list kept. */
static void list_changed(void)
{
    p.order_count = 0;
    if (p.list_selected >= (long)p.playlist.count)
        p.list_selected = (long)p.playlist.count - 1;
    list_keep();
}

/* The person's list from last time (read whole, at most M3U_MAX, and
 * parsed with the same care as any .m3u). Kept only when it has videos. */
static void list_restore(void)
{
    if (p.test)
        return;
    char *text = malloc(M3U_MAX);
    if (text == NULL)
        return;
    int h = file_open(PLAYLIST_FILE, FILE_READ);
    long got = 0;
    if (h >= 0) {
        while (got < (long)M3U_MAX) {
            long n = file_read(h, text + got, M3U_MAX - (size_t)got);
            if (n <= 0)
                break;
            got += n;
        }
        handle_close(h);
    }
    struct playlist list = { 0 };
    struct m3u_report r;
    if (got > 0 && playlist_parse_m3u(text, (size_t)got, "/", &list, &r) == 0 && list.count > 0) {
        playlist_free(&p.playlist);
        p.playlist = list;
    } else {
        playlist_free(&list);
    }
    free(text);
}

/* Where `by` (+1, -1) goes from the video playing, in the playing order
 * (shuffled or not), round again when the list repeats; -1: nowhere. */
static long list_step_index(int by)
{
    size_t n = p.playlist.count;
    if (p.playlist_at < 0 || n == 0)
        return -1;
    if (!p.shuffle) {
        long to = p.playlist_at + by;
        if (to < 0 || (size_t)to >= n)
            to = p.repeat_all ? (to < 0 ? (long)n - 1 : 0) : -1;
        return to == p.playlist_at && !p.repeat_all ? -1 : to;
    }
    if (p.order_count != n) {
        uint32_t *order = realloc(p.order, n * sizeof *order);
        if (order == NULL)
            return -1;
        p.order = order;
        playlist_shuffle(n, (size_t)p.playlist_at, uptime_ns() ^ (uint64_t)n, p.order);
        p.order_count = n;
    }
    size_t pos = 0;
    while (pos < n && p.order[pos] != (uint32_t)p.playlist_at)
        pos++;
    if (pos == n)
        return -1;
    long to = (long)pos + by;
    if (to < 0 || (size_t)to >= n) {
        if (!p.repeat_all)
            return -1;
        to = to < 0 ? (long)n - 1 : 0;
    }
    return (long)p.order[to];
}

/* An edit to a folder's list makes it the person's own (playlist.c);
 * the playing video's and the selected row's places follow the edit. */
static void list_remove_selected(void)
{
    long i = p.list_selected;
    if (i < 0 || playlist_remove(&p.playlist, (size_t)i) < 0)
        return;
    if (p.playlist_at == i)
        p.playlist_at = -1;             /* it plays on, out of the list */
    else if (p.playlist_at > i)
        p.playlist_at--;
    list_changed();
}

static void list_move_selected(int by)
{
    long i = p.list_selected, to = i + by;
    if (i < 0 || to < 0 || (size_t)to >= p.playlist.count ||
        playlist_move(&p.playlist, (size_t)i, (size_t)to) < 0)
        return;
    if (p.playlist_at == i)
        p.playlist_at = to;
    else if (p.playlist_at == to)
        p.playlist_at = i;
    p.list_selected = to;
    list_changed();
}

static void list_clear(const struct kui_msg *m)
{
    if (m->source == KUI_SOURCE_AGENT)
        return;
    playlist_free(&p.playlist);         /* own and empty */
    p.playlist_at = -1;
    p.list_selected = -1;
    ui_s.dialog = DIALOG_NONE;
    list_changed();
    osd("The playlist is empty. Opening a video lists its folder again.");
}

/* Adding a file to the person's list (from the chooser, a drop). */
static void list_add(const char *path)
{
    int r = playlist_add(&p.playlist, path);
    if (r < 0) {
        osd("%s was not added: %s", base_name(path), r == -ENOSPC ? "the playlist is full"
                                                                   : error_name(-r));
        return;
    }
    if (p.loaded && p.playlist_at < 0)
        p.playlist_at = playlist_find(&p.playlist, p.path);
    list_changed();
}

static int64_t list_work(void *data, const kui_task *task)
{
    (void)task;
    struct list_job *job = data;        /* the task's own until its message */
    if (job->kind == LIST_ADD_FOLDER)
        return playlist_read(job->path, &job->list);
    char *text = malloc(M3U_MAX + 1);
    if (text == NULL)
        return -ENOMEM;
    int h = file_open(job->path, FILE_READ);
    if (h < 0) {
        free(text);
        return h;
    }
    size_t got = 0;
    long n = 0;
    while (got <= M3U_MAX && (n = file_read(h, text + got, M3U_MAX + 1 - got)) > 0)
        got += (size_t)n;
    handle_close(h);
    int r = n < 0 ? (int)n : got > M3U_MAX ? -E2BIG : 0;
    if (r == 0) {
        char folder[VIDEO_PATH_MAX];
        snprintf(folder, sizeof folder, "%s", job->path);
        char *slash = strrchr(folder, '/');
        if (slash != NULL)
            *(slash == folder ? slash + 1 : slash) = '\0';
        r = playlist_parse_m3u(text, got, folder, &job->list, &job->report);
    }
    free(text);
    return r;
}

static void list_start(enum list_kind kind, const char *path)
{
    if (p.list_task > 0) {
        osd("The playlist is still busy with the last one.");
        return;
    }
    playlist_free(&p.list_job.list);
    p.list_job.kind = kind;
    snprintf(p.list_job.path, sizeof p.list_job.path, "%s", path);
    int id = kui_task_start(ui_s.kui, MSG_LIST_READ, list_work, &p.list_job);
    if (id <= 0)
        osd("The playlist can't be read now: %s", error_name(-id));
    p.list_task = id > 0 ? id : 0;
}

static void list_read(const struct kui_msg *m)
{
    p.list_task = 0;
    struct list_job *job = &p.list_job;
    if (m->value < 0) {
        osd("%s can't be read: %s", base_name(job->path), m->value == -E2BIG
            ? "it is too big for a playlist" : error_name((int)-m->value));
        playlist_free(&job->list);
        return;
    }
    if (job->kind == LIST_LOAD_M3U) {
        playlist_free(&p.playlist);
        p.playlist = job->list;
        memset(&job->list, 0, sizeof job->list);
        p.playlist_at = p.loaded ? playlist_find(&p.playlist, p.path) : -1;
        p.list_selected = -1;
        list_changed();
        const struct m3u_report *r = &job->report;
        size_t left = r->network + r->unusable + r->over;
        if (left > 0)
            osd("%s: %zu videos; %zu left out (%zu on the network: local files only)",
                base_name(job->path), r->added, left, r->network);
        else
            osd("%s: %zu videos", base_name(job->path), r->added);
        ui_s.playlist_shown = true;
        return;
    }
    size_t added = 0, before = p.playlist.count;
    for (size_t i = 0; i < job->list.count; i++)
        if (playlist_find(&p.playlist, job->list.paths[i]) < 0 &&
            playlist_add(&p.playlist, job->list.paths[i]) == 0)
            added++;
    if (before == 0 && added > 0 && !p.loaded) {
        /* nothing played yet: the first of them */
    }
    playlist_free(&job->list);
    if (p.loaded && p.playlist_at < 0)
        p.playlist_at = playlist_find(&p.playlist, p.path);
    list_changed();
    osd("%zu videos added from %s", added, base_name(job->path));
    ui_s.playlist_shown = true;
}

/* Save playlist: the chooser hands over an empty temporary file; the
 * list goes into it, and only then does the chosen file change. */
static void list_save_into(int handle, uint32_t request)
{
    size_t size = 0;
    char *text = playlist_m3u(&p.playlist, &size);
    long wrote = text != NULL ? 0 : -ENOMEM;
    while (text != NULL && (size_t)wrote < size) {
        long n = file_write(handle, text + wrote, size - (size_t)wrote);
        if (n <= 0) {
            wrote = n < 0 ? n : -EIO;
            break;
        }
        wrote += n;
    }
    free(text);
    handle_close(handle);
    int r = kui_save_finish(ui_s.kui, request, wrote >= 0);
    if (wrote < 0)
        osd("The playlist was not saved: %s", error_name((int)-wrote));
    else if (r < 0)
        osd("The playlist was not saved: %s", error_name(-r));
}

/* -------------------------------------------------------- playing it */

static void flash(bool paused)
{
    ui_s.flash_paused = paused;
    ui_s.flash_until = now_ms() + FLASH_MS;
    picture_changed();
}

/* After frame steps the sound is where the steps began: put it where the
 * picture is before playing on. */
static void unstep(void)
{
    if (!p.stepped)
        return;
    p.stepped = false;
    if (p.cur.frame != NULL)
        engine_seek(&p.engine, clampd(p.cur.pts - p.engine.start, 0, 1e9));
}

static void set_paused(bool paused)
{
    if (!p.loaded)
        return;
    if (!paused) {
        unstep();
        if (p.ended) {
            p.ended = false;
            p.stopped[0] = '\0';
            engine_seek(&p.engine, 0);
        }
    }
    p.paused = paused;
    engine_pause(&p.engine, paused);
    frames_on(!paused);
    flash(paused);
    tick_rate();
}

/* A seek or a step out of the end (or out of an early stop). ended()
 * paused the ENGINE (the sound stream and the clock) while p.paused stayed
 * false, so the bar showed Pause; a seek back from there used to clear
 * p.ended and leave the engine paused - one still picture and a clock
 * that never moved, until Space was pressed twice (the owner: "fast
 * backwards does not work properly", 28 December 2026). Leaving the end
 * now puts the engine back in step with what the bar shows: playing
 * unless the person paused. */
static void leave_end(void)
{
    if (!p.ended && !p.stopped[0])
        return;
    bool was_ended = p.ended;
    p.ended = false;
    p.stopped[0] = '\0';
    if (was_ended) {
        engine_pause(&p.engine, p.paused);
        frames_on(!p.paused);
    }
}

static void seek_to(double to, bool say)
{
    if (!p.loaded)
        return;
    double length = p.engine.duration;
    if (length > 0 && to > length - 0.5)
        to = length - 0.5;
    if (to < 0)
        to = 0;
    p.stepped = false;
    leave_end();
    engine_seek(&p.engine, to);
    if (!p.paused)
        frames_on(true);
    if (say) {
        char t[24];
        format_time(to, length >= 3600, t, sizeof t);
        osd("%s", t);
    }
    picture_changed();
    tick_rate();
}

static void seek_by(double delta)
{
    if (!p.loaded)
        return;
    seek_to(player_position() + delta, false);
    char t[24];
    format_time(player_position() + 0.0, p.engine.duration >= 3600, t, sizeof t);
    char d[16];
    snprintf(d, sizeof d, "%+d s", (int)lrint(delta));
    osd("%s  (%s)", t, d);
}

static void set_volume(int volume, bool muted)
{
    p.volume = (unsigned)(volume < 0 ? 0 : volume > 100 ? 100 : volume);
    p.muted = muted;
    if (p.loaded && !p.test)
        engine_volume(&p.engine, p.volume, p.muted);
    osd(p.muted ? "Muted" : "Volume %u %%", p.volume);
}

static void set_speed(int tenths)
{
    if (tenths < SPEED_TENTHS_MIN || tenths > SPEED_TENTHS_MAX) {
        osd("Speed %d.%dx (the %s)", p.speed_tenths / 10, p.speed_tenths % 10,
            tenths < p.speed_tenths ? "slowest" : "fastest");
        return;
    }
    p.speed_tenths = tenths;
    if (p.loaded)
        engine_speed(&p.engine, tenths / 10.0);
    osd(tenths == 10 ? "Speed %d.%dx (normal)" : "Speed %d.%dx", tenths / 10, tenths % 10);
}

/* One picture on (from the queue: exact and quick) or back (a seek to the
 * picture before, which the decoder reaches from the key frame). */
/* A step of one picture: exact, and allowed up to the last picture
 * (seek_to keeps ordinary seeks half a second before the end). */
static void step_seek(double to)
{
    double length = p.engine.duration;
    if (to < 0)
        to = 0;
    if (length > 0 && to >= length) {
        osd("The last picture");
        return;
    }
    p.stepped = false;
    leave_end();
    engine_seek(&p.engine, to);
    picture_changed();
}

static void frame_step(bool forward)
{
    if (!p.loaded || p.engine.video_index < 0)
        return;
    if (!p.paused)
        set_paused(true);
    if (forward) {
        struct picture next = { 0 };
        if (engine_take(&p.engine, &next)) {
            picture_release(&p.cur);
            p.cur = next;
            p.stepped = true;
            picture_changed();
        } else if (p.cur.frame != NULL) {
            /* none decoded yet (the queue was used up): to the next one
             * by a seek, which the decoder reaches exactly */
            step_seek(p.cur.pts - p.engine.start + p.engine.frame_duration * 1.5);
        }
    } else {
        double at = (p.cur.frame != NULL ? p.cur.pts - p.engine.start : player_position()) -
                    p.engine.frame_duration;
        step_seek(at);
    }
}

static void chapter_step(int by)
{
    if (!p.loaded || p.engine.chapter_count == 0) {
        osd("This file has no chapters.");
        return;
    }
    double at = player_position();
    int now = engine_chapter_at(&p.engine, at);
    int to = now + by;
    /* Back within the first seconds of a chapter: the one before; later:
     * its own start. */
    if (by < 0 && now >= 0 && at - p.engine.chapters[now].start > PREVIOUS_RESTARTS)
        to = now;
    if (to < 0)
        to = 0;
    if (to >= p.engine.chapter_count) {
        osd("That was the last chapter.");
        return;
    }
    seek_to(p.engine.chapters[to].start, false);
    osd("%s", p.engine.chapters[to].title);
}

static void video_step(int by)
{
    if (!p.loaded && p.playlist.count == 0)
        return;
    if (by < 0 && p.loaded && player_position() > PREVIOUS_RESTARTS) {
        seek_to(0, false);              /* Previous: first back to this one's start */
        return;
    }
    long to = list_step_index(by);
    if (to < 0) {
        osd(by > 0 ? "This is the playlist's last video." : "This is the playlist's first video.");
        return;
    }
    open_in_folder(to);
}

/* A-B repeat: the first press sets A, the second B (the part between
 * repeats), the third clears it. */
static void ab_repeat(void)
{
    if (!p.loaded)
        return;
    double at = player_position();
    if (p.ab_a < 0) {
        p.ab_a = at;
        osd("Repeat from here: press L again where it should end.");
    } else if (p.ab_b < 0 && at > p.ab_a + 0.2) {
        p.ab_b = at;
        seek_to(p.ab_a, false);
        osd("Repeating this part (L again: stop).");
    } else {
        p.ab_a = p.ab_b = -1;
        osd("A-B repeat off");
    }
}

static void set_delay(double *delay, double to, double max, const char *what)
{
    *delay = clampd(round(to * 1000) / 1000, -max, max);
    if (fabs(*delay) < 1e-6)
        osd("%s: in step", what);
    else
        osd("%s: %+d ms", what, (int)lrint(*delay * 1000));
    picture_changed();
}

static void subs_choose(int choice)
{
    if (!p.loaded)
        return;
    engine_choose_subtitle(&p.engine, choice);
    osd("Subtitles: %s", engine_sub_label(&p.engine));
    picture_changed();
}

/* ----------------------------------------------------- snapshot (file) */

static int home_folder(char *out, size_t size)
{
    struct account_entry me;
    if (identity(&me) < 0)
        return -ENOENT;
    if ((size_t)snprintf(out, size, "/home/%s", me.name) >= size)
        return -ENAMETOOLONG;
    struct file_info info;
    if (file_stat(out, &info) < 0 || info.type != FILE_TYPE_DIR)
        return -ENOENT;
    return 0;
}

/* The picture shown now, at the film's own size (its pixels' shape kept,
 * turned as shown), as a new BMP in ~/Pictures/Screenshots - never over a
 * file that is there. */

/* A new .bmp at `path`, never over a file there (-EEXIST: that name is
 * taken). Written whole and synced; on any error the half-written file is
 * deleted, so no damaged picture stays under a good name. */
static int save_new_bmp(const char *path, const struct gfx_surface *s)
{
    struct gfx_rect r = gfx_surface_rect(s);
    size_t size = gfx_bmp_encoded_size(r.w, r.h, false);
    if (size == 0)
        return -EINVAL;
    int err = 0;
    uint8_t *data = memory_map(size, &err);
    if (data == NULL)
        return err < 0 ? err : -ENOMEM;
    int64_t length = gfx_bmp_encode(s, r, false, data, size);
    if (length < 0) {
        memory_unmap(data);
        return -EINVAL;
    }
    int handle = file_open(path, FILE_WRITE | FILE_CREATE | FILE_EXCLUSIVE);
    if (handle < 0) {
        memory_unmap(data);
        return handle;
    }
    size_t done = 0;
    while (err == 0 && done < (size_t)length) {
        long n = file_write(handle, data + done, (size_t)length - done);
        if (n < 0)
            err = (int)n;
        else if (n == 0)
            err = -ENOSPC;
        else
            done += (size_t)n;
    }
    if (err == 0)
        err = file_sync(handle);
    int closed = handle_close(handle);
    if (err == 0 && closed < 0)
        err = closed;
    if (err < 0)
        (void)file_delete(path);
    memory_unmap(data);
    return err;
}

static void snapshot(void)
{
    if (!p.loaded || p.cur.frame == NULL) {
        osd("There is no picture to save.");
        return;
    }
    char home[256], folder[VIDEO_PATH_MAX];
    if (home_folder(home, sizeof home) < 0) {
        osd("There is no home folder to save the picture in.");
        return;
    }
    snprintf(folder, sizeof folder, "%s/Pictures", home);
    int err = dir_create(folder);
    if (err == 0 || err == -EEXIST) {
        strlcat(folder, "/Screenshots", sizeof folder);
        err = dir_create(folder);
    }
    if (err < 0 && err != -EEXIST) {
        osd("The Pictures folder can't be made: %s", error_name(-err));
        return;
    }
    /* the name: the film's, where in it, a number if that is taken */
    char name[96], at[24];
    format_time(player_position(), true, at, sizeof at);
    for (char *c = at; *c; c++)
        if (*c == ':')
            *c = '.';
    const char *film = base_name(p.path);
    const char *dot = strrchr(film, '.');
    int stem = dot != NULL && dot > film ? (int)(dot - film) : (int)strlen(film);
    if (stem > 60)
        stem = 60;
    while (stem > 0 && ((unsigned char)film[stem] & 0xC0) == 0x80)
        stem--;
    char path[VIDEO_PATH_MAX];
    /* the film's own size, its shape kept */
    const AVFrame *f = p.cur.frame;
    AVRational sar = f->sample_aspect_ratio.num > 0 ? f->sample_aspect_ratio : p.engine.sar;
    int32_t w = f->width, h = f->height;
    if (sar.num > 0 && sar.den > 0 && sar.num != sar.den)
        w = (int32_t)lrint(w * av_q2d(sar));
    if (w < 1 || h < 1 || w > 16384 || h > 16384 || (int64_t)w * h > SNAPSHOT_PIXELS_MAX) {
        osd("This picture can't be saved (its size).");
        return;
    }
    int rotation = player_rotation();
    bool side = rotation == 90 || rotation == 270;
    struct gfx_surface flat = { 0 }, out = { 0 };
    struct scaler sc = { .flags = SWS_BICUBIC };
    err = gfx_surface_alloc(&flat, w, h);
    if (err == 0 && scale_into(&sc, f, flat.pixels, flat.stride, w, h) < 0)
        err = -EIO;
    if (err == 0 && rotation != 0) {
        err = gfx_surface_alloc(&out, side ? h : w, side ? w : h);
        if (err == 0)
            for (int32_t y = 0; y < h; y++)
                for (int32_t x = 0; x < w; x++) {
                    int32_t dx = rotation == 90 ? h - 1 - y : rotation == 270 ? y : w - 1 - x;
                    int32_t dy = rotation == 90 ? x : rotation == 270 ? w - 1 - x : h - 1 - y;
                    out.pixels[(size_t)dy * out.stride + dx] = flat.pixels[(size_t)y * flat.stride + x];
                }
    }
    const struct gfx_surface *save = rotation != 0 ? &out : &flat;
    /* a new name each time: the first free one, taken by an exclusive
     * create (never over another picture, whatever made it meanwhile) */
    for (int n = 1; err == 0 || err == -EEXIST; n++) {
        if (n == 100) {
            err = -EEXIST;
            break;
        }
        if (n == 1)
            snprintf(name, sizeof name, "%.*s %s.bmp", stem, film, at);
        else
            snprintf(name, sizeof name, "%.*s %s (%d).bmp", stem, film, at, n);
        if ((size_t)snprintf(path, sizeof path, "%s/%s", folder, name) >= sizeof path) {
            err = -ENAMETOOLONG;
            break;
        }
        err = save_new_bmp(path, save);
        if (err != -EEXIST)
            break;
    }
    scaler_free(&sc);
    if (flat.pixels != NULL)
        gfx_surface_free(&flat);
    if (out.pixels != NULL)
        gfx_surface_free(&out);
    if (err == -EEXIST)
        osd("Too many pictures of this moment already.");
    else if (err < 0)
        osd("The picture can't be saved: %s", error_name(-err));
    else
        osd("Saved: Pictures/Screenshots/%s", name);
}

/* ------------------------------------------------------------- choosing */

static uint32_t choose_next = 1;

const char *chooser_types(void)
{
    /* at most WM_CHOOSE_TYPES_MAX - 1 (63) bytes: the common endings;
     * the rarer ones playlist.c knows (mpeg, 3g2, divx, m2v, asf) still play
     * when dropped, listed from a folder or typed */
    return "mkv mp4 m4v mov 3gp avi webm ts m2ts mts mpg vob ogv flv wmv";
}

void chooser_start(const char *path, char *out, size_t size)
{
    if (size == 0)
        return;
    out[0] = '\0';
    const char *slash = path != NULL && path[0] == '/' ? strrchr(path, '/') : NULL;
    if (slash == NULL)
        return;
    size_t n = slash == path ? 1 : (size_t)(slash - path);
    if (n >= size)
        return;
    memcpy(out, path, n);
    out[n] = '\0';
}

static void choose(int what)
{
    if (ui_s.choose_request != 0)
        return;                         /* it is up already */
    char folder[VIDEO_PATH_MAX];
    chooser_start(p.path, folder, sizeof folder);
    unsigned mode = what == CMD_PLAYLIST_ADD_FOLDER ? WM_CHOOSE_FOLDER
                  : what == CMD_PLAYLIST_SAVE ? WM_CHOOSE_SAVE : WM_CHOOSE_OPEN;
    const char *types = what == CMD_OPEN || what == CMD_PLAYLIST_ADD ? chooser_types()
                      : what == CMD_OPEN_SUBTITLES ? "srt ass ssa"
                      : what == CMD_PLAYLIST_OPEN ? "m3u m3u8"
                      : what == CMD_PLAYLIST_SAVE ? "m3u8" : NULL;
    int r = kui_choose(ui_s.kui, MSG_CHOSEN, mode, folder[0] ? folder : NULL,
                       what == CMD_PLAYLIST_SAVE ? "Playlist.m3u8" : NULL, types);
    (void)choose_next;
    if ((r == -ENOSYS || (r == -EINVAL && ui_s.headless)) && what != CMD_OPEN &&
        what != CMD_OPEN_SUBTITLES) {
        osd("The playlist's files are chosen in the desktop's file chooser, which isn't "
            "here.");
        return;
    }
    if (r == -ENOSYS || (r == -EINVAL && ui_s.headless)) {
        /* no desktop (the player has the screen; a self-test's window):
         * the path is typed */
        if (what == CMD_OPEN) {
            snprintf(ui_s.typed_path, sizeof ui_s.typed_path, "%s/", folder[0] ? folder : "/disk");
            ui_s.typed_problem[0] = '\0';
            ui_s.dialog = DIALOG_TYPED_OPEN;
        } else {
            osd("Without the desktop, put the .srt beside the video with the same name.");
        }
        return;
    }
    if (r < 0) {
        osd("The file chooser can't be shown: %s", error_name(-r));
        return;
    }
    ui_s.choose_request = r;
    ui_s.choose_what = what;
}

/* The chosen .srt read whole (at most SRT_MAX) and parsed (subs.c, within
 * its bounds). The task's data only. */
static int64_t srt_work(void *data, const kui_task *task)
{
    (void)task;
    struct srt_job *job = data;
    uint8_t *bytes = NULL;
    size_t size = 0;
    int e = gfx_file_read_all(job->path, SRT_MAX, &bytes, &size);
    if (e < 0)
        return e;
    job->cues = sub_parse_file(&job->list, (const char *)bytes, size, &job->latin1);
    memory_unmap(bytes);
    return job->cues < 0 ? -ENOMEM : 0;
}

/* Read the .srt at `path` for the film open now. */
static void srt_start(const char *path)
{
    if (!p.loaded || p.srt_task > 0)
        return;
    snprintf(p.srt.path, sizeof p.srt.path, "%s", path);
    snprintf(p.srt.film, sizeof p.srt.film, "%s", p.path);
    sub_list_clear(&p.srt.list);
    p.srt.cues = 0;
    int id = kui_task_start(ui_s.kui, MSG_SUBS_READ, srt_work, &p.srt);
    if (id < 0)
        osd("The subtitles can't be read now: %s", error_name(-id));
    else
        p.srt_task = id;
}

static void chosen(const struct kui_msg *m)
{
    if (m->what == KUI_WHAT_SAVED && (int)m->last == p.save_request) {
        p.save_request = 0;
        if (m->value == 0)
            osd("The playlist is saved.");
        else
            osd("The playlist was not saved: %s", error_name((int)-m->value));
        return;
    }
    if (m->what != KUI_WHAT_CHOSEN || (int)m->last != ui_s.choose_request)
        return;                         /* not ours */
    int what = ui_s.choose_what;
    ui_s.choose_request = 0;
    if (what == CMD_PLAYLIST_SAVE && m->value >= 0) {
        p.save_request = (int)m->last;
        list_save_into((int)m->value, m->last);
        return;
    }
    if (m->value >= 0)
        handle_close((int)m->value);    /* FFmpeg reads by the path */
    if (m->value == -ECANCELED)
        return;
    if (m->value < 0) {
        osd("The file chooser failed: %s", error_name((int)-m->value));
        return;
    }
    if (m->text == NULL || m->text_len == 0 || m->text[0] != '/' || m->text_len >= VIDEO_PATH_MAX) {
        osd("The chosen file's path is too long to open.");
        return;
    }
    char path[VIDEO_PATH_MAX];
    memcpy(path, m->text, m->text_len);
    path[m->text_len] = '\0';
    if (what == CMD_OPEN_SUBTITLES) {
        srt_start(path);
        return;
    }
    if (what == CMD_PLAYLIST_ADD) {
        list_add(path);
        osd("Added: %s", base_name(path));
        return;
    }
    if (what == CMD_PLAYLIST_ADD_FOLDER || what == CMD_PLAYLIST_OPEN) {
        list_start(what == CMD_PLAYLIST_OPEN ? LIST_LOAD_M3U : LIST_ADD_FOLDER, path);
        return;
    }
    open_file(path);
}

static void subs_read(const struct kui_msg *m)
{
    p.srt_task = 0;
    if (m->value < 0) {
        osd("%s can't be read: %s", base_name(p.srt.path), error_name((int)-m->value));
    } else if (!p.loaded || strcmp(p.srt.film, p.path) != 0) {
        /* another film was opened meanwhile: not its subtitles */
    } else if (p.srt.cues <= 0) {
        osd("%s has no subtitles in it.", base_name(p.srt.path));
    } else {
        long n = p.srt.cues;
        bool latin1 = p.srt.latin1;
        engine_set_srt(&p.engine, &p.srt.list, latin1);
        osd("Subtitles: %s (%ld lines%s)", base_name(p.srt.path), n,
            latin1 ? ", Latin-1" : "");
    }
    sub_list_clear(&p.srt.list);
}

static void typed_open(void)
{
    struct file_info info;
    if (ui_s.typed_path[0] != '/') {
        snprintf(ui_s.typed_problem, sizeof ui_s.typed_problem, "Type the whole path, starting with /.");
    } else if (file_stat(ui_s.typed_path, &info) < 0 || info.type == FILE_TYPE_DIR) {
        snprintf(ui_s.typed_problem, sizeof ui_s.typed_problem, "There is no file there.");
    } else {
        ui_s.dialog = DIALOG_NONE;
        char path[VIDEO_PATH_MAX];
        snprintf(path, sizeof path, "%s", ui_s.typed_path);
        open_file(path);
    }
}

/* "1:02:03", "62:03", "3723" or "90 s" (seconds): the time, or -1. */
static void go_to(void)
{
    double t = video_parse_time(ui_s.goto_text);
    if (t < 0) {
        snprintf(ui_s.goto_problem, sizeof ui_s.goto_problem, "Type a time, as 1:05:30 or 12:00.");
        return;
    }
    if (p.engine.duration > 0 && t > p.engine.duration) {
        char d[24];
        format_time(p.engine.duration, true, d, sizeof d);
        snprintf(ui_s.goto_problem, sizeof ui_s.goto_problem, "The video is only %s long.", d);
        return;
    }
    ui_s.dialog = DIALOG_NONE;
    seek_to(t, true);
}

/* ------------------------------------------------------------- commands */

bool command_person_only(enum command c)
{
    switch (c) {
    /* the person's files, the window and the screen */
    case CMD_OPEN: case CMD_OPEN_SUBTITLES: case CMD_CLOSE: case CMD_SNAPSHOT: case CMD_EXIT:
    case CMD_FULL_SCREEN: case CMD_LEAVE_FULL_SCREEN:
    /* the window's layout, kept for the next start */
    case CMD_MENU_BAR: case CMD_BOTTOM_BAR:
    /* the person's settings and history */
    case CMD_SETTINGS: case CMD_CLEAR_HISTORY:
    /* the person's files again (the chooser) and their whole list */
    case CMD_PLAYLIST_ADD: case CMD_PLAYLIST_ADD_FOLDER: case CMD_PLAYLIST_OPEN:
    case CMD_PLAYLIST_SAVE: case CMD_PLAYLIST_CLEAR:
        return true;
    default:
        /* opening a recent file is opening one of the person's files.
         * Moving to another video in the folder the person opened (Next,
         * Previous, the folder list, the next at the end) is an agent's
         * too, and goes into Recent as any video played (owner, 23
         * December 2026): the person chose that folder by opening a file
         * in it; nothing outside it can be reached that way. */
        return (int)c >= CMD_RECENT_FIRST && (int)c < CMD_RECENT_FIRST + RECENT_MAX;
    }
}

bool command_enabled(enum command c)
{
    struct engine *e = player_engine();
    bool video = e != NULL && e->video_index >= 0;
    switch (c) {
    case CMD_OPEN: case CMD_SETTINGS: case CMD_SHORTCUTS: case CMD_ABOUT: case CMD_EXIT:
    case CMD_PLAYLIST: case CMD_ALWAYS_CONTROLS: case CMD_FULL_SCREEN: case CMD_EQUALIZER:
    case CMD_MENU_BAR: case CMD_BOTTOM_BAR:
    case CMD_LEAVE_FULL_SCREEN:
        return true;
    case CMD_CLEAR_HISTORY:
        return p.recent_count > 0 || settings_get_list(p.prefs, "resume", "files", NULL, 0) > 0;
    case CMD_PREVIOUS_VIDEO:
        return p.loaded && (list_step_index(-1) >= 0 || player_position() > PREVIOUS_RESTARTS);
    case CMD_NEXT_VIDEO:
        return list_step_index(1) >= 0;
    case CMD_PLAYLIST_ADD: case CMD_PLAYLIST_ADD_FOLDER: case CMD_PLAYLIST_OPEN:
    case CMD_SHUFFLE: case CMD_REPEAT_ALL:
        return true;
    case CMD_PLAYLIST_SAVE: case CMD_PLAYLIST_CLEAR:
        return p.playlist.count > 0;
    /* the row chosen in the list on screen (not one chosen long ago in a
     * list since hidden: Delete must not take out what isn't in sight) */
    case CMD_PLAYLIST_REMOVE:
        return ui_s.playlist_shown && p.list_selected >= 0 &&
               (size_t)p.list_selected < p.playlist.count;
    case CMD_PLAYLIST_UP:
        return ui_s.playlist_shown && p.list_selected > 0 &&
               (size_t)p.list_selected < p.playlist.count;
    case CMD_PLAYLIST_DOWN:
        return ui_s.playlist_shown && p.list_selected >= 0 &&
               (size_t)p.list_selected + 1 < p.playlist.count;
    case CMD_PREVIOUS_CHAPTER: case CMD_NEXT_CHAPTER:
        return e != NULL && e->chapter_count > 0;
    case CMD_FRAME_BACK: case CMD_FRAME_FORWARD: case CMD_SNAPSHOT: case CMD_FIT: case CMD_FILL:
    case CMD_STRETCH: case CMD_ORIGINAL_SIZE: case CMD_ASPECT_AUTO: case CMD_ASPECT_16_9:
    case CMD_ASPECT_4_3: case CMD_ASPECT_21_9: case CMD_ROTATE_LEFT: case CMD_ROTATE_RIGHT:
        return video;
    case CMD_NEXT_AUDIO: case CMD_AUDIO_EARLIER: case CMD_AUDIO_LATER:
        return e != NULL && e->audio_count > 0;
    case CMD_AUDIO_DELAY_RESET:
        return e != NULL && p.audio_delay != 0;
    case CMD_SUBS_DELAY_RESET:
        return e != NULL && p.subs_delay != 0;
    case CMD_SUBTITLES_EXTERNAL:
        return e != NULL && e->external.count > 0;
    case CMD_NEXT_SUBTITLES: case CMD_SUBTITLES_OFF:
        return e != NULL && (e->sub_count > 0 || e->external.count > 0);
    case CMD_VOLUME_UP: case CMD_VOLUME_DOWN: case CMD_MUTE:
        return true;
    default:
        if ((int)c >= CMD_RECENT_FIRST && (int)c < CMD_RECENT_FIRST + RECENT_MAX)
            return (size_t)((int)c - CMD_RECENT_FIRST) < p.recent_count;
        if ((int)c >= CMD_SPEED_FIRST && (int)c <= CMD_SPEED_FIRST + SPEED_TENTHS_MAX)
            return true;
        if ((int)c >= CMD_AUDIO_FIRST && (int)c < CMD_AUDIO_FIRST + VIDEO_TRACKS_MAX)
            return e != NULL && (int)c - CMD_AUDIO_FIRST < e->audio_count;
        if ((int)c >= CMD_SUBS_FIRST && (int)c < CMD_SUBS_FIRST + VIDEO_TRACKS_MAX)
            return e != NULL && (int)c - CMD_SUBS_FIRST < e->sub_count;
        if ((int)c >= CMD_CHAPTER_FIRST && (int)c < CMD_CHAPTER_FIRST + VIDEO_CHAPTERS_MAX)
            return e != NULL && (int)c - CMD_CHAPTER_FIRST < e->chapter_count;
        return p.loaded;
    }
}

bool command_checked(enum command c)
{
    struct engine *e = player_engine();
    switch (c) {
    case CMD_REPEAT:          return p.repeat;
    case CMD_REPEAT_ALL:      return p.repeat_all;
    case CMD_SHUFFLE:         return p.shuffle;
    case CMD_AB_REPEAT:       return p.ab_a >= 0;
    case CMD_MUTE:            return p.muted;
    case CMD_PLAYLIST:        return ui_s.playlist_shown;
    case CMD_ALWAYS_CONTROLS: return ui_s.always_controls;
    case CMD_MENU_BAR:        return ui_s.menu_bar_shown;
    case CMD_BOTTOM_BAR:      return ui_s.bottom_bar_shown;
    case CMD_FULL_SCREEN:     return ui_s.full_screen;
    case CMD_FIT:             return p.fit == FIT_FIT;
    case CMD_FILL:            return p.fit == FIT_FILL;
    case CMD_STRETCH:         return p.fit == FIT_STRETCH;
    case CMD_ORIGINAL_SIZE:   return p.fit == FIT_ORIGINAL;
    case CMD_ASPECT_AUTO:     return p.aspect == ASPECT_AUTO;
    case CMD_ASPECT_16_9:     return p.aspect == ASPECT_16_9;
    case CMD_ASPECT_4_3:      return p.aspect == ASPECT_4_3;
    case CMD_ASPECT_21_9:     return p.aspect == ASPECT_21_9;
    case CMD_SUBTITLES_OFF:   return e != NULL && engine_sub_now(e) == SUB_OFF;
    case CMD_SUBTITLES_EXTERNAL: return e != NULL && engine_sub_now(e) == SUB_EXTERNAL;
    default:
        if ((int)c >= CMD_SPEED_FIRST && (int)c <= CMD_SPEED_FIRST + SPEED_TENTHS_MAX)
            return (int)c - CMD_SPEED_FIRST == p.speed_tenths;
        if (e != NULL && (int)c >= CMD_AUDIO_FIRST && (int)c < CMD_AUDIO_FIRST + VIDEO_TRACKS_MAX &&
            (int)c - CMD_AUDIO_FIRST < e->audio_count)
            return e->audio_tracks[(int)c - CMD_AUDIO_FIRST].index == engine_audio_now(e);
        if (e != NULL && (int)c >= CMD_SUBS_FIRST && (int)c < CMD_SUBS_FIRST + VIDEO_TRACKS_MAX &&
            (int)c - CMD_SUBS_FIRST < e->sub_count)
            return e->sub_tracks[(int)c - CMD_SUBS_FIRST].index == engine_sub_now(e);
        if (e != NULL && (int)c >= CMD_CHAPTER_FIRST && (int)c < CMD_CHAPTER_FIRST + VIDEO_CHAPTERS_MAX)
            return engine_chapter_at(e, player_position()) == (int)c - CMD_CHAPTER_FIRST;
        return false;
    }
}

static void set_full_screen(bool on)
{
    ui_s.full_screen = on;
    (void)kui_full_screen(ui_s.kui, on);
}

void command_run(enum command c, enum kui_source source)
{
    if (source == KUI_SOURCE_AGENT && command_person_only(c)) {
        osd("That is for the person only: an agent can't do it.");
        return;                         /* kui refuses it first; twice safe */
    }
    if (!command_enabled(c))
        return;
    shown_again();
    struct engine *e = player_engine();
    switch (c) {
    case CMD_OPEN:              choose(CMD_OPEN); break;
    case CMD_OPEN_SUBTITLES:    choose(CMD_OPEN_SUBTITLES); break;
    case CMD_CLOSE:
        close_file();
        p.error[0] = '\0';
        set_title();
        break;
    case CMD_PROPERTIES:        ui_s.dialog = DIALOG_PROPERTIES; break;
    case CMD_SNAPSHOT:          snapshot(); break;
    case CMD_EXIT:              remember_window(); kui_quit(ui_s.kui, 0); break;
    case CMD_PLAY_PAUSE:        set_paused(!(p.paused || p.ended) ? true : false); break;
    case CMD_STOP:
        seek_to(0, false);
        if (!p.paused)
            set_paused(true);
        break;
    case CMD_FROM_START:        seek_to(0, false); osd("From the start"); break;
    case CMD_BACK:              seek_by(-p.seek_step); break;
    case CMD_FORWARD:           seek_by(p.seek_step); break;
    case CMD_BACK_BIG:          seek_by(-60); break;
    case CMD_FORWARD_BIG:       seek_by(60); break;
    case CMD_FRAME_BACK:        frame_step(false); break;
    case CMD_FRAME_FORWARD:     frame_step(true); break;
    case CMD_PREVIOUS_CHAPTER:  chapter_step(-1); break;
    case CMD_NEXT_CHAPTER:      chapter_step(1); break;
    case CMD_GO_TO:
        format_time(player_position(), p.engine.duration >= 3600, ui_s.goto_text,
                    sizeof ui_s.goto_text);
        ui_s.goto_problem[0] = '\0';
        ui_s.dialog = DIALOG_GOTO;
        break;
    case CMD_SLOWER:            set_speed(p.speed_tenths - 1); break;
    case CMD_FASTER:            set_speed(p.speed_tenths + 1); break;
    case CMD_NORMAL_SPEED:      set_speed(10); break;
    case CMD_AB_REPEAT:         ab_repeat(); break;
    case CMD_REPEAT:
        p.repeat = !p.repeat;
        if (p.repeat)
            p.repeat_all = false;       /* one or the other */
        osd(p.repeat ? "Repeat this video: on" : "Repeat this video: off");
        break;
    case CMD_REPEAT_ALL:
        p.repeat_all = !p.repeat_all;
        if (p.repeat_all)
            p.repeat = false;
        settings_set_bool(p.prefs, "playlist", "repeat", p.repeat_all);
        osd(p.repeat_all ? "Repeat the playlist: on" : "Repeat the playlist: off");
        break;
    case CMD_SHUFFLE:
        p.shuffle = !p.shuffle;
        p.order_count = 0;              /* a new order from the video playing */
        settings_set_bool(p.prefs, "playlist", "shuffle", p.shuffle);
        osd(p.shuffle ? "Shuffle: on" : "Shuffle: off");
        break;
    case CMD_PLAYLIST_ADD:
    case CMD_PLAYLIST_ADD_FOLDER:
        choose(c);
        break;
    case CMD_PLAYLIST_OPEN:
        if (playlist_own(&p.playlist) && p.playlist.count > 0)
            ui_s.dialog = DIALOG_REPLACE_LIST;  /* the person's list: asked first */
        else
            choose(c);
        break;
    case CMD_PLAYLIST_SAVE:
        choose(c);
        break;
    case CMD_PLAYLIST_REMOVE:   list_remove_selected(); break;
    case CMD_PLAYLIST_UP:       list_move_selected(-1); break;
    case CMD_PLAYLIST_DOWN:     list_move_selected(1); break;
    case CMD_PLAYLIST_CLEAR:    ui_s.dialog = DIALOG_CLEAR_LIST; break;
    case CMD_PREVIOUS_VIDEO:    video_step(-1); break;
    case CMD_NEXT_VIDEO:        video_step(1); break;
    case CMD_VOLUME_UP:         set_volume((int)p.volume + 5, false); break;
    case CMD_VOLUME_DOWN:       set_volume((int)p.volume - 5, false); break;
    case CMD_MUTE:              set_volume((int)p.volume, !p.muted); break;
    case CMD_NEXT_AUDIO: {
        char text[160];
        engine_next_audio(e, text, sizeof text);
        osd("%s", text);
        break;
    }
    case CMD_AUDIO_EARLIER:
        set_delay(&p.audio_delay, p.audio_delay - DELAY_STEP, DELAY_MAX, "Sound");
        break;
    case CMD_AUDIO_LATER:
        set_delay(&p.audio_delay, p.audio_delay + DELAY_STEP, DELAY_MAX, "Sound");
        break;
    case CMD_AUDIO_DELAY_RESET: set_delay(&p.audio_delay, 0, DELAY_MAX, "Sound"); break;
    case CMD_SUBTITLES_OFF:     subs_choose(SUB_OFF); break;
    case CMD_SUBTITLES_EXTERNAL: subs_choose(SUB_EXTERNAL); break;
    case CMD_NEXT_SUBTITLES: {
        char text[160];
        engine_next_subtitle(e, text, sizeof text);
        osd("%s", text);
        picture_changed();
        break;
    }
    case CMD_SUBS_EARLIER:
        set_delay(&p.subs_delay, p.subs_delay - SUBS_DELAY_STEP, SUBS_DELAY_MAX, "Subtitles");
        break;
    case CMD_SUBS_LATER:
        set_delay(&p.subs_delay, p.subs_delay + SUBS_DELAY_STEP, SUBS_DELAY_MAX, "Subtitles");
        break;
    case CMD_SUBS_DELAY_RESET:
        set_delay(&p.subs_delay, 0, SUBS_DELAY_MAX, "Subtitles");
        break;
    case CMD_SUBS_BIGGER: case CMD_SUBS_SMALLER: {
        int to = p.subs_size + (c == CMD_SUBS_BIGGER ? 25 : -25);
        p.subs_size = to < 75 ? 75 : to > 200 ? 200 : to;
        osd("Subtitle size %d %%", p.subs_size);
        break;
    }
    case CMD_FULL_SCREEN:       set_full_screen(!ui_s.full_screen); break;
    case CMD_LEAVE_FULL_SCREEN: set_full_screen(false); break;
    case CMD_FIT:               p.fit = FIT_FIT; osd("Fit to the window"); break;
    case CMD_FILL:              p.fit = FIT_FILL; osd("Fill the window (the edges cut)"); break;
    case CMD_STRETCH:           p.fit = FIT_STRETCH; osd("Stretched to the window"); break;
    case CMD_ORIGINAL_SIZE:     p.fit = FIT_ORIGINAL; osd("The video's own size"); break;
    case CMD_ASPECT_AUTO:       p.aspect = ASPECT_AUTO; osd("Shape: as the file says"); break;
    case CMD_ASPECT_16_9:       p.aspect = ASPECT_16_9; osd("Shape: 16:9"); break;
    case CMD_ASPECT_4_3:        p.aspect = ASPECT_4_3; osd("Shape: 4:3"); break;
    case CMD_ASPECT_21_9:       p.aspect = ASPECT_21_9; osd("Shape: 21:9 (2.39)"); break;
    case CMD_ROTATE_RIGHT:      p.rotation = (p.rotation + 90) % 360; osd("Turned right"); break;
    case CMD_ROTATE_LEFT:       p.rotation = (p.rotation + 270) % 360; osd("Turned left"); break;
    case CMD_PLAYLIST:
        ui_s.playlist_shown = !ui_s.playlist_shown;
        save_view(source);
        break;
    case CMD_MENU_BAR:
        ui_s.menu_bar_shown = !ui_s.menu_bar_shown;
        ui_s.menu_peek = false;
        if (!ui_s.menu_bar_shown && ui_s.menu_open >= 0 && ui_s.menu_open < MENU_COUNT &&
            !ui_s.menu_from_bar)
            ui_s.menu_open = MENU_NONE;     /* its menu goes with it */
        if (!ui_s.menu_bar_shown)
            osd("Menu bar hidden: F10 or Alt shows it, Ctrl+M brings it back");
        save_view(source);
        break;
    case CMD_BOTTOM_BAR:
        ui_s.bottom_bar_shown = !ui_s.bottom_bar_shown;
        if (!ui_s.bottom_bar_shown && ui_s.menu_from_bar)
            ui_s.menu_open = MENU_NONE;     /* a menu above one of its buttons */
        if (!ui_s.bottom_bar_shown)
            osd("Bottom bar hidden: Ctrl+B or the right-click menu brings it back");
        picture_changed();                  /* the subtitles' place in full screen */
        save_view(source);
        break;
    case CMD_ALWAYS_CONTROLS:   ui_s.always_controls = !ui_s.always_controls; break;
    case CMD_SETTINGS:          ui_s.dialog = DIALOG_SETTINGS; break;
    case CMD_EQUALIZER:         ui_s.dialog = DIALOG_EQUALIZER; break;
    case CMD_SHORTCUTS:         ui_s.dialog = DIALOG_SHORTCUTS; break;
    case CMD_ABOUT:             ui_s.dialog = DIALOG_ABOUT; break;
    case CMD_CLEAR_HISTORY:     ui_s.dialog = DIALOG_CLEAR; break;
    default:
        if ((int)c >= CMD_RECENT_FIRST && (int)c < CMD_RECENT_FIRST + RECENT_MAX) {
            char path[VIDEO_PATH_MAX];
            snprintf(path, sizeof path, "%s", p.recent[(int)c - CMD_RECENT_FIRST].path);
            open_file(path);
        } else if ((int)c >= CMD_SPEED_FIRST && (int)c <= CMD_SPEED_FIRST + SPEED_TENTHS_MAX) {
            set_speed((int)c - CMD_SPEED_FIRST);
        } else if (e != NULL && (int)c >= CMD_AUDIO_FIRST && (int)c < CMD_AUDIO_FIRST + VIDEO_TRACKS_MAX) {
            const struct track *t = &e->audio_tracks[(int)c - CMD_AUDIO_FIRST];
            if (engine_choose_audio(e, t->index))
                osd("Sound: %s", t->label);
        } else if (e != NULL && (int)c >= CMD_SUBS_FIRST && (int)c < CMD_SUBS_FIRST + VIDEO_TRACKS_MAX) {
            subs_choose(e->sub_tracks[(int)c - CMD_SUBS_FIRST].index);
        } else if (e != NULL && (int)c >= CMD_CHAPTER_FIRST &&
                   (int)c < CMD_CHAPTER_FIRST + VIDEO_CHAPTERS_MAX) {
            const struct chapter *ch = &e->chapters[(int)c - CMD_CHAPTER_FIRST];
            seek_to(ch->start, false);
            osd("%s", ch->title);
        }
        break;
    }
    picture_changed();                  /* the shape, a message: drawn again */
}

/* -------------------------------------------------------- the settings */

static void setting(const struct kui_msg *m, int which)
{
    if (m->source == KUI_SOURCE_AGENT)
        return;                         /* person-only (kui refused it first) */
    struct settings *s = p.prefs;
    switch (which) {
    case SET_RESUME:
        p.resume_on = m->value != 0;
        settings_set_bool(s, "player", "resume", p.resume_on);
        break;
    case SET_AUTO_NEXT:
        p.auto_next = m->value != 0;
        settings_set_bool(s, "player", "auto_next", p.auto_next);
        break;
    case SET_WHEEL_SEEKS:
        p.wheel_seeks = m->value != 0;
        settings_set_bool(s, "player", "wheel_seeks", p.wheel_seeks);
        break;
    case SET_SEEK_STEP:
        if (m->value >= 1 && m->value <= 60) {
            p.seek_step = (int)m->value;
            settings_set_int(s, "player", "seek_step", p.seek_step);
        }
        break;
    case SET_SUBS_SIZE:
        if (m->value >= 75 && m->value <= 200) {
            p.subs_size = (int)m->value;
            settings_set_int(s, "subtitles", "size", p.subs_size);
        }
        break;
    case SET_SUBS_BOX:
        p.subs_box = m->value != 0;
        settings_set_bool(s, "subtitles", "box", p.subs_box);
        break;
    default: {
        /* the scaling's radios: SET_SCALER + which */
        static const char *const names[] = { "bilinear", "bicubic", "fast", "point" };
        int i = which - SET_SCALER;
        if (i < 0 || i >= 4)
            return;
        snprintf(p.scaler, sizeof p.scaler, "%s", names[i]);
        settings_set_string(s, "video", "scaler", p.scaler);
        break;
    }
    }
    if (!p.test && settings_dirty(s))
        settings_save(s);
    picture_changed();
}

/* The equaliser's dialog: the switch, a preset, a band or the preamp.
 * The person's or an agent's (it is the sound, as the volume is; nothing
 * is lost by it and Flat undoes it). Moving a band turns it on. */
static void equalizer_message(const struct kui_msg *m)
{
    if (m->msg == MSG_EQ_ON) {
        p.eq.on = m->value != 0;
    } else if (m->msg >= MSG_EQ_PRESET && m->msg < MSG_EQ_PRESET + EQ_PRESETS) {
        eq_preset((int)(m->msg - MSG_EQ_PRESET), &p.eq);
    } else if (m->msg >= MSG_EQ_BAND && m->msg <= MSG_EQ_BAND + EQ_BANDS) {
        if (m->value < -EQ_GAIN_MAX || m->value > EQ_GAIN_MAX)
            return;
        unsigned band = m->msg - MSG_EQ_BAND;
        if (band == EQ_BANDS)
            p.eq.preamp = (int8_t)m->value;
        else
            p.eq.gain[band] = (int8_t)m->value;
        p.eq.on = true;
    } else {
        return;
    }
    if (p.loaded)
        engine_equalizer(&p.engine, &p.eq);
    save_eq();
}

static void clear_history(const struct kui_msg *m)
{
    if (m->source == KUI_SOURCE_AGENT)
        return;
    p.recent_count = 0;
    save_recent();
    settings_set_list(p.prefs, "resume", "files", NULL, 0);
    settings_set_list(p.prefs, "resume", "positions", NULL, 0);
    if (!p.test && settings_dirty(p.prefs))
        settings_save(p.prefs);
    ui_s.dialog = DIALOG_NONE;
    osd("The recent videos and their places are forgotten.");
}

/* ------------------------------------------------------- time passing */

/* The picture due at `at_ns` (a refresh's time, or now). */
static void pick(uint64_t at_ns)
{
    if (!p.loaded || p.stepped)
        return;
    struct engine *e = &p.engine;
    bool want = (!p.paused && !p.ended) || p.cur.frame == NULL || p.cur.serial != e->serial;
    /* Paused, the clock stays where the pause was: after a seek back it
     * would let the pictures up to there through as well, so paused (or
     * ended) only the first picture of the seek is taken. */
    double clock = !p.paused && !p.ended ? engine_clock(e, at_ns) + p.audio_delay : -1e9;
    if (want && engine_pick(e, clock, &p.cur)) {
        picture_changed();
        if (ui_s.window_test && p.cur.frame != NULL && p.cur.pts != p.wt.last_pts) {
            if (p.cur.pts < p.wt.last_pts && p.wt.presented > 0)
                p.wt.out_of_order = true;
            p.wt.presented++;
            p.wt.last_pts = p.cur.pts;
        }
    }
}

/* The window test's steps: full screen, a second and five pictures
 * played, paused (the play sign gone), a pixel of the picture found where
 * it was painted, the runner asked whether the screen shows it. */
static void window_test_step(void)
{
    if (now_ms() > p.wt.deadline) {
        int32_t w = 0, h = 0, work = 0;
        wm_screen_size(&w, &h, &work);
        printf("video --selftest window: gave up after %d s (stage %d: full screen %s, the "
               "picture %dx%d of a %dx%d screen, %ld pictures, at %.2f s, %s)\n",
               WINDOW_TEST_MS / 1000, p.wt.stage, kui_app_full_screen(ui_s.kui) ? "yes" : "no",
               (int)ui_s.picture_w, (int)ui_s.picture_h, (int)w, (int)h, p.wt.presented,
               p.loaded ? engine_position(&p.engine) : -1.0,
               p.loaded ? "loaded" : p.error[0] ? p.error : "nothing open");
        kui_quit(ui_s.kui, 1);
        return;
    }
    if (!p.loaded)
        return;
    int32_t sw = 0, sh = 0, work = 0;
    switch (p.wt.stage) {
    case 0:
        wm_screen_size(&sw, &sh, &work);
        if (ui_s.picture_w == sw && ui_s.picture_h == sh && p.wt.presented >= 5 &&
            engine_position(&p.engine) >= 1.0) {
            set_paused(true);
            p.wt.stage = 1;
        }
        break;
    case 1:
        if (ui_s.flash_until == 0 && ui_s.osd_until == 0) {
            picture_probe_request();
            p.wt.stage = 2;
        }
        break;
    case 2: {
        int32_t x, y;
        uint32_t rgb;
        if (!picture_probe_result(&x, &y, &rgb))
            break;
        if (rgb == 0) {
            printf("video --selftest window: no picture drawn in the middle row\n");
            p.wt.probe = -1;
            kui_quit(ui_s.kui, 1);
            break;
        }
        printf("video --selftest window: drew %06x at %d,%d\n", (unsigned)rgb, (int)x, (int)y);
        struct stat st;
        p.wt.probe = 2;                 /* no runner: nobody to ask */
        if (stat(PROBE_DIR, &st) == 0) {
            remove(ANSWER_FILE);
            FILE *f = fopen(PROBE_FILE ".new", "w");
            if (f != NULL) {
                fprintf(f, "%d %d %06x\n", (int)x, (int)y, (unsigned)rgb);
                if (fclose(f) == 0 && rename(PROBE_FILE ".new", PROBE_FILE) == 0)
                    p.wt.probe = 0;
            }
        }
        p.wt.stage = 3;
        break;
    }
    case 3: {
        FILE *f = p.wt.probe == 0 ? fopen(ANSWER_FILE, "r") : NULL;
        if (f != NULL) {
            char line[200] = "";
            if (fgets(line, sizeof line, f) != NULL) {
                p.wt.probe = strncmp(line, "ok", 2) == 0 ? 1 : -1;
                printf("video --selftest window: the screen probe says: %s", line);
            }
            fclose(f);
        }
        if (p.wt.probe == 0)
            break;
        const char *probe = p.wt.probe == 1 ? "on the screen"
                          : p.wt.probe == 2 ? "not checked on the screen (no runner)"
                                            : "NOT ON THE SCREEN";
        printf("video --selftest window: %ld pictures presented%s, %ld dropped, a paused "
               "picture shown, %s\n", p.wt.presented, p.wt.out_of_order ? " OUT OF ORDER"
                                                                         : " in order",
               p.engine.dropped, probe);
        kui_quit(ui_s.kui, !p.wt.out_of_order && p.wt.probe > 0 ? 0 : 1);
        break;
    }
    default:
        break;
    }
}

static void ended(void)
{
    struct engine *e = &p.engine;
    char why[200];
    enum engine_stop stop = engine_stopped(e, why, sizeof why);
    if (stop == STOP_NONE && p.repeat) {
        seek_to(0, false);
        return;
    }
    /* the next in the playlist: with "Play the next video" on, or when
     * the person asked the whole list to repeat */
    long next = stop == STOP_NONE && (p.auto_next || p.repeat_all) && !p.test
              ? list_step_index(1) : -1;
    if (next >= 0) {
        remember_position();
        open_in_folder(next);
        return;
    }
    p.ended = true;
    snprintf(p.stopped, sizeof p.stopped, "%s", stop == STOP_NONE ? "" : why);
    engine_pause(e, true);
    frames_on(false);
    remember_position();
    picture_changed();
}

static bool controls_wanted(void)
{
    if (!p.loaded || ui_s.always_controls || p.paused || p.ended || ui_s.seeking ||
        ui_s.dialog != DIALOG_NONE || ui_s.menu_open != MENU_NONE)
        return true;
    if (ui_s.pointer_on_controls)
        return true;
    return now_ms() - ui_s.motion_ms < CONTROLS_MS;
}

/* The tick runs fast only while it has something to follow: a film
 * playing, a drag, a flash, the window test. Else a few times a second
 * (no wake-ups for nothing). */
static void tick_rate(void)
{
    bool fast = player_playing() || ui_s.seeking || ui_s.flash_until != 0 || ui_s.window_test ||
                (p.loaded && p.cur.frame == NULL);
    uint32_t ms = fast ? TICK_MS : TICK_IDLE_MS;
    if (ms == p.tick_ms && ui_s.tick_timer > 0)
        return;
    if (ui_s.tick_timer > 0)
        kui_timer_stop(ui_s.kui, ui_s.tick_timer);
    int id = kui_timer_start(ui_s.kui, MSG_TICK, ms, true);
    ui_s.tick_timer = id > 0 ? id : 0;
    p.tick_ms = id > 0 ? ms : 0;
}

static void tick(void)
{
    uint64_t now = now_ms();
    /* a full screen the desktop refused was taken back (kui_full_screen) */
    ui_s.full_screen = kui_app_full_screen(ui_s.kui);
    if (p.stop_soon) {
        kui_quit(ui_s.kui, 0);
        return;
    }
    if (ui_s.window_test)
        window_test_step();
    if (ui_s.seeking && now - ui_s.seek_sent_ms >= DRAG_SEEK_MS)
        seek_pending_now();
    if (p.loaded) {
        struct engine *e = &p.engine;
        if (!p.ended && p.stopped[0])
            p.stopped[0] = '\0';
        /* No refreshes coming - paused, the window hidden or minimized, a
         * self-test: the picture is picked here, so the decoder never
         * waits for a window nobody sees. */
        if (kui_app_frames(ui_s.kui) == 0 || now - p.last_frame_ms > 100)
            pick(uptime_ns());
        if (!p.paused && !p.ended && !p.stepped && engine_ended(e))
            ended();
        if (e->seek_failed) {
            e->seek_failed = false;
            osd("This file can't be searched; it plays on from where it was.");
        }
        double a, b;
        if (player_ab(&a, &b) && !p.paused && engine_position(e) >= b)
            seek_to(a, false);
        long second = (long)player_position();
        if (second != p.shown_second)
            p.shown_second = second;    /* the time on the bar: view reads it */
    }
    bool shown = controls_wanted();
    if (shown != ui_s.controls_shown) {
        ui_s.controls_shown = shown;
        picture_changed();              /* the subtitles move up or down */
    }
    if (ui_s.osd_until != 0 && ui_s.osd_until <= now) {
        ui_s.osd_until = 0;
        picture_changed();
    }
    if (ui_s.flash_until != 0 && ui_s.flash_until <= now) {
        ui_s.flash_until = 0;
        picture_changed();
    }
    tick_rate();
}

/* The bar's place, seeked (and the bar back to the film's position). */
static void seek_pending_now(void)
{
    if (!ui_s.seeking)
        return;
    ui_s.seeking = false;
    ui_s.seek_sent_ms = now_ms();
    seek_to(ui_s.seek_tenths / 10.0, false);
}

/* ------------------------------------------------- pointer and keys */

static void on_picture(const struct kui_msg *m)
{
    switch (m->what) {
    case KUI_WHAT_HOVER:
        ui_s.pointer_on_controls = false;
        ui_s.motion_ms = now_ms();
        break;
    case KUI_WHAT_LEAVE:
        /* into the controls over the picture (they stay), or out of the
         * window (they go as usual); in a window the bar is docked and
         * always there */
        ui_s.pointer_on_controls = ui_s.full_screen &&
                                   m->y >= ui_s.picture_h - ui_controls_height(
                                                kui_scale(kui_app_ui(ui_s.kui))) - 8 &&
                                   m->y < ui_s.picture_h && m->x >= 0 &&
                                   m->x < ui_s.picture_w;
        break;
    case KUI_WHAT_DOWN:
        /* A double-click with the left button plays or pauses (the owner,
         * 29 December 2026; full screen stays on F11, F, its button and
         * the menus). A single click does nothing but bring the controls
         * back, so the first click of a double-click starts nothing the
         * second would have to undo: no flicker of a pause. */
        ui_s.motion_ms = now_ms();
        if (m->last == 2 && m->button <= 1 && p.loaded)
            command_run(CMD_PLAY_PAUSE, (enum kui_source)m->source);
        break;
    case KUI_WHAT_UP:
        break;
    case KUI_WHAT_WHEEL:
        if (m->modifiers & KUI_MOD_CTRL)
            break;
        if (p.wheel_seeks)
            seek_by(m->value > 0 ? -p.seek_step : p.seek_step);
        else
            set_volume((int)p.volume - (int)m->value * 5, false);
        break;
    case KUI_WHAT_MENU:
        ui_s.menu_open = MENU_POPUP;
        ui_s.menu_from_bar = false;
        ui_s.menu_generation++;
        ui_s.popup_view_open = false;
        ui_s.popup_x = m->x;
        ui_s.popup_y = m->y;
        break;
    case KUI_WHAT_SIZE:
        /* its laid-out size in pixels: .value across, .last down */
        if (m->value < 0 || m->value > 32768 || m->last < 0 || m->last > 32768)
            break;
        ui_s.picture_w = (int32_t)m->value;
        ui_s.picture_h = (int32_t)m->last;
        picture_changed();
        break;
    default:
        break;
    }
}

/* The menu bar while it is hidden: kui found no bar for F10, Alt or
 * Alt+letter, so they come here. The bar shows for a moment with the
 * keyboard on it (Alt+letter: that menu open), as a hidden menu bar does
 * on Windows; it hides again when the keyboard leaves it (peek_end). */
static void menu_bar_peek(const struct kui_msg *m)
{
    if (ui_s.menu_bar_shown || ui_s.full_screen || ui_s.dialog != DIALOG_NONE)
        return;
    int which = -1;
    if ((m->value == KUI_KEY_F10 || m->value == KUI_KEY_ALT) && m->last == 0) {
        which = MENU_FILE;
    } else if (m->last == KUI_MOD_ALT && m->value >= 'a' && m->value <= 'z') {
        for (int i = 0; i < MENU_COUNT && which < 0; i++) {
            const char *amp = strchr(menu_titles[i], '&');
            if (amp != NULL && (amp[1] | 0x20) == (char)m->value)
                which = i;
        }
        if (which < 0)
            return;
        ui_s.menu_open = which;             /* Alt+letter opens its menu */
        ui_s.menu_from_bar = false;
        ui_s.popup_view_open = false;
        ui_s.menu_generation++;
    } else {
        return;
    }
    ui_s.menu_peek = true;
    ui_s.peek_fresh = true;
    (void)kui_focus_soon(kui_app_ui(ui_s.kui), ui_menu_title_id(which));
}

/* After each message: a peeking menu bar hides again once no menu of it
 * is open and the keyboard is not on one of its titles (Esc, a click
 * elsewhere, a command chosen and its menu gone). */
static void peek_end(void)
{
    if (!ui_s.menu_peek)
        return;
    if (ui_s.menu_bar_shown || ui_s.full_screen) {
        ui_s.menu_peek = ui_s.peek_fresh = false;
        return;
    }
    /* Several messages can be handled before the next frame is described
     * (the key, the tick, the frame clock): until the bar has been in a
     * frame, the keyboard can't be on it yet. */
    if (ui_s.peek_fresh)
        return;
    if (ui_s.menu_open >= 0 && ui_s.menu_open < MENU_COUNT && !ui_s.menu_from_bar)
        return;
    kui_id f = kui_focused(kui_app_ui(ui_s.kui));
    for (int i = 0; i < MENU_COUNT; i++)
        if (f != 0 && f == ui_menu_title_id(i))
            return;
    ui_s.menu_peek = false;
}

/* Keys nothing else took: the letters a player has (typed text), Esc. */
static void on_keys(const struct kui_msg *m)
{
    if (m->what == KUI_WHAT_KEY) {
        if (m->value == KUI_KEY_ESCAPE && m->last == 0) {
            if (ui_s.full_screen)
                command_run(CMD_LEAVE_FULL_SCREEN, (enum kui_source)m->source);
            else if (ui_s.playlist_shown) {
                ui_s.playlist_shown = false;
                save_view((enum kui_source)m->source);
            }
            return;
        }
        menu_bar_peek(m);
        return;
    }
    if (m->what != KUI_WHAT_TEXT || m->text_len != 1)
        return;
    static const struct { char c; enum command cmd; } keys[] = {
        { 'm', CMD_MUTE }, { 'M', CMD_MUTE }, { 'f', CMD_FULL_SCREEN }, { 'F', CMD_FULL_SCREEN },
        { 's', CMD_NEXT_SUBTITLES }, { 'S', CMD_NEXT_SUBTITLES }, { 'a', CMD_NEXT_AUDIO },
        { 'A', CMD_NEXT_AUDIO }, { '[', CMD_SLOWER }, { ']', CMD_FASTER },
        { '\\', CMD_NORMAL_SPEED }, { '.', CMD_FRAME_FORWARD }, { ',', CMD_FRAME_BACK },
        { 'l', CMD_AB_REPEAT }, { 'L', CMD_AB_REPEAT }, { 'z', CMD_SUBS_EARLIER },
        { 'x', CMD_SUBS_LATER }, { '-', CMD_AUDIO_EARLIER }, { '+', CMD_AUDIO_LATER },
        { '=', CMD_AUDIO_LATER }, { 'p', CMD_PLAYLIST }, { 'P', CMD_PLAYLIST },
        { 'i', CMD_PROPERTIES }, { 'I', CMD_PROPERTIES }, { '?', CMD_SHORTCUTS },
    };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (m->text[0] == keys[i].c) {
            command_run(keys[i].cmd, (enum kui_source)m->source);
            return;
        }
}

/* ---------------------------------------------------------------- setup */

int player_setup(kui_app *app, void *user)
{
    (void)user;
    ui_s.kui = app;
    p.test = ui_s.headless || ui_s.window_test;
    p.prefs = settings_open("video");
    p.speed_tenths = 10;
    p.shuffle = settings_get_bool(p.prefs, "playlist", "shuffle", false);
    p.repeat_all = settings_get_bool(p.prefs, "playlist", "repeat", false);
    list_restore();
    /* Without the template the icons are still drawn (white, by kui's own
     * icon button): not a reason to refuse to start. */
    int t = ui_templates_add(kui_app_ui(app));
    if (t < 0)
        fprintf(stderr, "video: the icon template was refused (%d)\n", t);
    if (p.prefs == NULL)
        return -ENOMEM;
    if (p.test)
        test_settings();
    else
        load_settings();
    ui_s.tick_timer = kui_timer_start(app, MSG_TICK, TICK_MS, true);
    if (ui_s.tick_timer < 0)
        return ui_s.tick_timer;
    p.tick_ms = TICK_MS;
    (void)kui_accept_drops(app, MSG_DROP);      /* -ENOSYS headless: no drops there */
    ui_s.motion_ms = now_ms();
    if (ui_s.window_test) {
        p.wt.deadline = now_ms() + WINDOW_TEST_MS;
        set_full_screen(true);
    }
    set_title();
    return 0;
}

void player_stop_soon(void)
{
    p.stop_soon = 1;
}

/* The self-test's: everything back as a fresh start (after player_end),
 * and a fixed list of recent videos for its pictures. */
void player_reset(void)
{
    memset(&p, 0, sizeof p);
    p.ab_a = p.ab_b = -1;
    p.playlist_at = -1;
    memset(&ui_s, 0, sizeof ui_s);
    ui_s.menu_open = MENU_NONE;
    ui_s.menu_bar_shown = ui_s.bottom_bar_shown = true;
}

void player_test_recent(const struct recent *list, size_t n)
{
    p.recent_count = n < RECENT_MAX ? n : RECENT_MAX;
    memcpy(p.recent, list, p.recent_count * sizeof *list);
}

/* A still picture for the self-test's pictures: no flash, no message. */
void player_test_quiet(void)
{
    ui_s.flash_until = ui_s.osd_until = 0;
    ui_s.osd[0] = '\0';
    picture_changed();
}

void player_open(const char *path)
{
    open_file(path);
}

void player_end(void)
{
    close_file();
    save_settings();
    playlist_free(&p.playlist);
    playlist_free(&p.reading.list);
    playlist_free(&p.list_job.list);
    free(p.order);
    p.order = NULL;
    p.order_count = 0;
    sub_list_clear(&p.srt.list);
    pictures_free();
    icons_free();
    ui_free();
    if (p.prefs != NULL)
        settings_close(p.prefs);
    p.prefs = NULL;
}

/* The window test's hooks (main.c). */
bool player_paused(void) { return p.paused; }
void player_pause(bool paused) { set_paused(paused); }

static void dropped(const struct kui_msg *m)
{
    const struct wm_drag_info *d = m->raw;
    if (d == NULL || m->source != KUI_SOURCE_PERSON)
        return;
    bool ok = d->count >= 1 && d->paths != NULL && d->paths[0] != NULL &&
              d->paths[0][0] == '/' && strlen(d->paths[0]) < VIDEO_PATH_MAX;
    bool video = ok && video_name(d->paths[0]);
    size_t dn = ok ? strlen(d->paths[0]) : 0;
    bool srt = ok && p.loaded && dn > 4 &&
               (strcasecmp(d->paths[0] + dn - 4, ".srt") == 0 ||
                strcasecmp(d->paths[0] + dn - 4, ".ass") == 0 ||
                strcasecmp(d->paths[0] + dn - 4, ".ssa") == 0);
    switch (m->last) {
    case KUI_DROP_ENTER:
    case KUI_DROP_OVER:
        (void)kui_drag_answer(ui_s.kui, (uint32_t)m->value, video || srt ? WM_DRAG_COPY : 0);
        break;
    case KUI_DROP_DROP:
        if (video && d->count > 1) {
            /* several: all the videos into the person's list, the first
             * of them played */
            long first = -1;
            for (uint32_t i = 0; i < d->count && i < PLAYLIST_MAX; i++) {
                const char *q = d->paths[i];
                if (q == NULL || q[0] != '/' || strlen(q) >= VIDEO_PATH_MAX || !video_name(q))
                    continue;
                long at = playlist_find(&p.playlist, q);
                if (at < 0 && playlist_add(&p.playlist, q) == 0)
                    at = (long)p.playlist.count - 1;
                if (first < 0)
                    first = at;
            }
            if (p.loaded && p.playlist_at < 0)
                p.playlist_at = playlist_find(&p.playlist, p.path);
            list_changed();
            open_in_folder(first);
        } else if (video) {
            char path[VIDEO_PATH_MAX];
            snprintf(path, sizeof path, "%s", d->paths[0]);
            open_file(path);
        } else if (srt) {
            srt_start(d->paths[0]);
        }
        break;
    default:
        break;
    }
}

void player_update(kui_app *app, void *state, const struct kui_msg *m, void *user)
{
    (void)app;
    (void)state;
    (void)user;
    switch (m->msg) {
    case MSG_COMMAND:
        if (ui_s.menu_open != MENU_NONE) {
            ui_s.menu_open = MENU_NONE;
            ui_s.menu_generation++;
        }
        command_run((enum command)m->value, (enum kui_source)m->source);
        break;
    case MSG_PICTURE:   on_picture(m); break;
    case MSG_SEEK:
        if (!p.loaded)
            break;
        /* While dragged the bar shows where it is and the film follows a
         * few times a second; the last place is seeked by the tick. */
        ui_s.seek_tenths = (int32_t)m->value;
        ui_s.seeking = true;
        tick_rate();
        if (now_ms() - ui_s.seek_sent_ms >= DRAG_SEEK_MS)
            seek_pending_now();
        shown_again();
        break;
    case MSG_VOLUME:    set_volume((int)m->value, false); shown_again(); break;
    case MSG_FRAME:
        p.last_frame_ms = now_ms();
        pick((uint64_t)m->value);
        break;
    case MSG_TICK:      tick(); break;
    case MSG_KEYS:      on_keys(m); break;
    case MSG_MENU_TITLE: {
        /* A menu title is a toggle: .value is its new state, so which
         * menu it is comes from the element. */
        int which = MENU_NONE;
        for (int i = 0; i < MENU_COUNT && which == MENU_NONE; i++)
            if (m->element == ui_menu_title_id(i))
                which = i;
        if (which == MENU_NONE)
            break;
        ui_s.menu_open = ui_s.menu_open == which && !ui_s.menu_from_bar ? MENU_NONE : which;
        ui_s.menu_from_bar = false;
        ui_s.menu_generation++;
        break;
    }
    case MSG_MENU_POPUP:
        /* a button of the controls: its menu above it */
        if (m->value == MENU_MORE || (m->value >= 0 && m->value < MENU_COUNT)) {
            ui_s.menu_open = (int)m->value;
            ui_s.menu_from_bar = true;
            ui_s.menu_generation++;
            ui_s.popup_view_open = false;
            shown_again();
        }
        break;
    case MSG_MENU_CLOSE:
        ui_s.menu_open = MENU_NONE;
        ui_s.menu_generation++;
        break;
    case MSG_POPUP_VIEW:
        /* the right-click menu's View: its submenu (a press, Right, or
         * the pointer resting on it) */
        if (ui_s.menu_open == MENU_POPUP || ui_s.menu_open == MENU_MORE)
            ui_s.popup_view_open = true;
        break;
    case MSG_POPUP_VIEW_CLOSE:
        ui_s.popup_view_open = false;
        break;
    case MSG_CHOSEN:    chosen(m); break;
    case MSG_DROP:      dropped(m); break;
    case MSG_CLOSE:
        remember_window();
        kui_quit(ui_s.kui, 0);
        break;
    case MSG_DIALOG_CLOSE: ui_s.dialog = DIALOG_NONE; break;
    case MSG_GOTO_TEXT:
        /* the dialog's field: Go to's time, or the typed path */
        if (ui_s.dialog == DIALOG_TYPED_OPEN) {
            if (m->source != KUI_SOURCE_PERSON || m->text_len >= sizeof ui_s.typed_path)
                break;
            memcpy(ui_s.typed_path, m->text, m->text_len);
            ui_s.typed_path[m->text_len] = '\0';
            ui_s.typed_problem[0] = '\0';
            if (m->value == KUI_EDIT_SUBMIT)
                typed_open();
        } else if (ui_s.dialog == DIALOG_GOTO) {
            if (m->text_len >= sizeof ui_s.goto_text)
                break;
            memcpy(ui_s.goto_text, m->text, m->text_len);
            ui_s.goto_text[m->text_len] = '\0';
            ui_s.goto_problem[0] = '\0';
            if (m->value == KUI_EDIT_SUBMIT)
                go_to();
        }
        break;
    case MSG_GOTO_OK:
        if (ui_s.dialog == DIALOG_GOTO)
            go_to();
        else if (ui_s.dialog == DIALOG_TYPED_OPEN && m->source == KUI_SOURCE_PERSON)
            typed_open();
        break;
    case MSG_PLAYLIST_ITEM:
        /* a click chooses the row (Delete, Alt+Up/Down act on it); a
         * double-click or Enter plays it */
        if (m->value < 0 || (size_t)m->value >= p.playlist.count)
            break;
        p.list_selected = m->value;
        if (m->what == KUI_WHAT_ACTIVATE)
            open_in_folder(m->value);
        break;
    case MSG_LIST_READ: list_read(m); break;
    case MSG_LIST_CLEAR_CONFIRM: list_clear(m); break;
    case MSG_LIST_REPLACE_CONFIRM:
        if (m->source != KUI_SOURCE_AGENT) {
            ui_s.dialog = DIALOG_NONE;
            choose(CMD_PLAYLIST_OPEN);
        }
        break;
    case MSG_RECENT_ITEM:
        if ((m->what == KUI_WHAT_PRESS || m->what == KUI_WHAT_ACTIVATE) && m->value >= 0 &&
            m->value < RECENT_MAX)
            command_run((enum command)(CMD_RECENT_FIRST + m->value), (enum kui_source)m->source);
        break;
    case MSG_PLAYLIST_READ: folder_read(m); break;
    case MSG_SUBS_READ: subs_read(m); break;
    case MSG_CLEAR_CONFIRM: clear_history(m); break;
    default:
        if (m->msg > MSG_SETTING && m->msg <= MSG_SETTING + SET_SCALER + 3)
            setting(m, (int)(m->msg - MSG_SETTING));
        else if (m->msg >= MSG_EQ_ON && m->msg <= MSG_EQ_BAND + EQ_BANDS)
            equalizer_message(m);
        break;
    }
    /* the View submenu lives only with the right-click (or More) menu */
    if (ui_s.menu_open != MENU_POPUP && ui_s.menu_open != MENU_MORE)
        ui_s.popup_view_open = false;
    peek_end();
}
