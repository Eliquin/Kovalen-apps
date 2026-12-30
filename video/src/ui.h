/*
 * ui.h - the Video Player's window on Kovalen UI (kui): its state, its
 * commands and the parts that describe and run it.
 *
 *   player.c    the state and update: opening and closing files, the
 *               commands (play, seek, tracks, speed, A-B repeat, frame
 *               steps, delays, the picture's shape...), the folder's
 *               videos, resume and recent files, the settings
 *   ui.c        the view: the picture and its controls, the menus, the
 *               folder's videos at the side, the start page, the dialogs
 *   picture.c   the picture element's painter: the frame scaled (and
 *               turned) once per new picture into a buffer, then copied
 *               where kui asks; subtitles, the messages on the picture
 *   icons.c     the icons
 *   playlist.c  the folder's videos (read off the UI thread), in the order
 *               people expect ("Episode 2" before "Episode 10")
 *   main.c      the program: arguments, kui_run_app, the window test
 *
 * One state, `app` (player.c), lives on the UI thread; the engine's own
 * threads never touch it (video.h's THREADS AND LOCKS).
 *
 * AGENTS (Kovalen's docs/AGENTS.md, docs/TOOLKIT.md "Agents in a
 * window"): an agent may do what a person watching does with the player -
 * play, pause, seek, change the speed, the tracks, the volume, the
 * picture's shape, show the folder's videos and play another of them, and
 * read the window's state from its meaning tree (the picture's name says
 * what plays and where). What touches the person's files, settings or
 * screen is the person's (KUI_PERSON_ONLY): opening files (the system's
 * chooser), snapshots (a new file), the settings, clearing the history,
 * full screen and closing the window.
 */
#ifndef VIDEO_UI_H
#define VIDEO_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "kui/kui.h"

/* The controls hide after this long without the pointer while a film
 * plays (player.c; the self-test passes it without waiting). */
#define CONTROLS_MS 2500

struct engine;
struct picture;
struct bitmap_sub;

/* ---------------------------------------------------------------- icons */

enum icon {
    ICON_PLAY, ICON_PAUSE, ICON_PREVIOUS, ICON_NEXT, ICON_VOLUME, ICON_VOLUME_LOW, ICON_MUTED,
    ICON_SUBTITLES, ICON_AUDIO, ICON_FULL_SCREEN, ICON_WINDOWED, ICON_MORE, ICON_PLAYLIST,
    ICON_FILM, ICON_REPEAT, ICON_STOP, ICON_OPEN, ICON_SNAPSHOT, ICON_EQUALIZER, ICON_COUNT
};
#define ICON_SIZE_MAX 256
/* The icon at `size` pixels into out (white, coverage as alpha): 0,
 * -EINVAL, -ENOMEM. */
int  icon_render(enum icon which, int32_t size, struct gfx_surface *out);
/* The same, kept for the window (NULL without memory). */
const struct gfx_surface *icon_picture(enum icon which, int32_t pixels);
uint64_t icons_version(void);           /* changes when any is made again */
void icons_free(void);

/* ------------------------------------------------------------- playlist */

#define PLAYLIST_MAX       2000         /* videos in the list, at most       */
#define PLAYLIST_NAME_MAX  256          /* bytes of a name, with the NUL      */
#define PLAYLIST_PATH_MAX  1024         /* bytes of a path, with the NUL      */
#define M3U_MAX            (4u << 20)   /* a playlist file read, at most      */

/* The playlist: the videos Next and Previous go through. Either a
 * folder's (made when a video is opened: its folder's videos, sorted;
 * `folder` names it) or the person's own (folder ""): what they added,
 * loaded from an .m3u or kept in the order they gave. Editing a folder's
 * list makes it the person's own. Paths are whole (start with /). */
struct playlist {
    char   folder[PLAYLIST_PATH_MAX];
    char (*paths)[PLAYLIST_PATH_MAX];   /* malloc'd, `capacity` of them       */
    size_t count, capacity;
    bool   truncated;                   /* more than PLAYLIST_MAX were there  */
};

/* Why lines of an .m3u were left out (playlist_parse_m3u). */
struct m3u_report {
    size_t added;
    size_t network;                     /* http://, rtsp://...: local only    */
    size_t unusable;                    /* control characters, too long, a
                                           file:// that isn't a local path    */
    size_t over;                        /* past PLAYLIST_MAX                  */
};

/* Is `name` a video by its ending (the chooser's types)? */
bool video_name(const char *name);
/* The order people expect: case aside, numbers by their value
 * ("2" < "10"). <0, 0, >0. */
int  natural_compare(const char *a, const char *b);
/* Read `folder`'s videos into out (emptied first). 0, or a negative
 * error (the folder can't be read, -ENOMEM, -ENAMETOOLONG). */
int  playlist_read(const char *folder, struct playlist *out);
void playlist_free(struct playlist *p);
bool playlist_own(const struct playlist *p);
/* Entry i's file name (after the last /). */
const char *playlist_name(const struct playlist *p, size_t i);
/* The index of `path`, or -1. */
long playlist_find(const struct playlist *p, const char *path);
/* Add a whole path at the end: 0, -EINVAL (not a whole path, control
 * characters, bad UTF-8), -ENAMETOOLONG, -ENOSPC (PLAYLIST_MAX), -ENOMEM.
 * The list becomes the person's own. */
int  playlist_add(struct playlist *p, const char *path);
/* Take out entry i; move entry `from` to place `to` (both own the list
 * then). -EINVAL for an index out of range. */
int  playlist_remove(struct playlist *p, size_t i);
int  playlist_move(struct playlist *p, size_t from, size_t to);
/* Read an .m3u / .m3u8's text (hostile: any bytes, at most M3U_MAX) into
 * out (emptied first; the person's own list). Relative paths are taken
 * from `folder` (the file's); file:// URLs are decoded; other URLs and
 * unusable lines are counted in `r`, never followed. 0, -E2BIG, -ENOMEM. */
int  playlist_parse_m3u(const char *text, size_t size, const char *folder,
                        struct playlist *out, struct m3u_report *r);
/* The list as an .m3u8 (UTF-8, #EXTM3U, a #EXTINF title per entry, whole
 * paths): a malloc'd text of *size bytes, NULL without memory. */
char *playlist_m3u(const struct playlist *p, size_t *size);
/* The order shuffled: out[0..count) a permutation with `first` first
 * (the video playing stays where it is), from `seed`. */
void playlist_shuffle(size_t count, size_t first, uint64_t seed, uint32_t *out);

/* ------------------------------------------------------------- commands */

/* Everything the person (or an agent) can ask, from the menus, the
 * buttons and the keys. CMD_*_FIRST ranges carry an index. */
enum command {
    CMD_NONE,
    /* File */
    CMD_OPEN, CMD_OPEN_SUBTITLES, CMD_CLOSE, CMD_PROPERTIES, CMD_SNAPSHOT, CMD_EXIT,
    /* Playback */
    CMD_PLAY_PAUSE, CMD_STOP, CMD_FROM_START, CMD_BACK, CMD_FORWARD, CMD_BACK_BIG,
    CMD_FORWARD_BIG, CMD_FRAME_BACK, CMD_FRAME_FORWARD, CMD_PREVIOUS_CHAPTER, CMD_NEXT_CHAPTER,
    CMD_GO_TO, CMD_SLOWER, CMD_FASTER, CMD_NORMAL_SPEED, CMD_AB_REPEAT, CMD_REPEAT,
    CMD_PREVIOUS_VIDEO, CMD_NEXT_VIDEO,
    /* Audio */
    CMD_VOLUME_UP, CMD_VOLUME_DOWN, CMD_MUTE, CMD_NEXT_AUDIO, CMD_AUDIO_EARLIER,
    CMD_AUDIO_LATER, CMD_AUDIO_DELAY_RESET, CMD_EQUALIZER,
    /* Subtitles */
    CMD_SUBTITLES_OFF, CMD_NEXT_SUBTITLES, CMD_SUBTITLES_EXTERNAL, CMD_SUBS_EARLIER,
    CMD_SUBS_LATER, CMD_SUBS_DELAY_RESET, CMD_SUBS_BIGGER, CMD_SUBS_SMALLER,
    /* Video */
    CMD_FULL_SCREEN, CMD_LEAVE_FULL_SCREEN, CMD_FIT, CMD_FILL, CMD_STRETCH, CMD_ORIGINAL_SIZE,
    CMD_ASPECT_AUTO, CMD_ASPECT_16_9, CMD_ASPECT_4_3, CMD_ASPECT_21_9, CMD_ROTATE_RIGHT,
    CMD_ROTATE_LEFT,
    /* View, Help */
    CMD_PLAYLIST, CMD_ALWAYS_CONTROLS, CMD_SETTINGS, CMD_SHORTCUTS, CMD_ABOUT,
    CMD_CLEAR_HISTORY, CMD_MENU_BAR, CMD_BOTTOM_BAR,
    /* Playlist */
    CMD_PLAYLIST_ADD, CMD_PLAYLIST_ADD_FOLDER, CMD_PLAYLIST_OPEN, CMD_PLAYLIST_SAVE,
    CMD_PLAYLIST_REMOVE, CMD_PLAYLIST_UP, CMD_PLAYLIST_DOWN, CMD_PLAYLIST_CLEAR, CMD_SHUFFLE,
    CMD_REPEAT_ALL,
    CMD_SIMPLE_COUNT,
    /* with an index */
    CMD_AUDIO_FIRST = 100,              /* + the track's place in audio_tracks */
    CMD_SUBS_FIRST = 140,               /* + the track's place in sub_tracks   */
    CMD_CHAPTER_FIRST = 180,            /* + the chapter                       */
    CMD_RECENT_FIRST = 260,             /* + the recent file                   */
    CMD_SPEED_FIRST = 280,              /* + tenths (5 .. 20)                  */
    CMD_LAST = 301
};
bool command_person_only(enum command c);
bool command_enabled(enum command c);
bool command_checked(enum command c);
/* Carry it out (the person's or an agent's: kui refused an agent at a
 * person-only element already; the source is checked again here). */
void command_run(enum command c, enum kui_source source);

/* ------------------------------------------------------------- messages */

enum {
    MSG_COMMAND = 1,                    /* .value an enum command             */
    MSG_PICTURE,                        /* the picture's pointer (KUI_TRACK)  */
    MSG_SEEK,                           /* the position slider: tenths of s   */
    MSG_VOLUME,                         /* the volume slider: 0..100          */
    MSG_FRAME,                          /* kui_frames: a refresh is coming    */
    MSG_TICK,                           /* the clock's timer                  */
    MSG_KEYS,                           /* keys nothing else took             */
    MSG_MENU_TITLE,                     /* a menu bar title (.value its place) */
    MSG_MENU_CLOSE,                     /* Esc or a click away from a menu    */
    MSG_MENU_POPUP,                     /* the picture's right-click / ... menu */
    MSG_CHOSEN,                         /* the file chooser's answer          */
    MSG_DROP,                           /* files dragged onto the window      */
    MSG_CHOICES,                        /* the person's theme / scale changed */
    MSG_CLOSE,                          /* the window's X                     */
    MSG_DIALOG_CLOSE,                   /* a dialog's Close / Esc              */
    MSG_GOTO_TEXT,                      /* Go to's field                       */
    MSG_GOTO_OK,
    MSG_PLAYLIST_ITEM,                  /* the folder's list: .value the video */
    MSG_RECENT_ITEM,                    /* the start page's list               */
    MSG_PLAYLIST_READ,                  /* the folder's task came back         */
    MSG_SUBS_READ,                      /* the chosen .srt's task came back    */
    MSG_CLEAR_CONFIRM,                  /* "Clear" in the clear-history dialog */
    MSG_LIST_READ,                      /* a playlist task came back           */
    MSG_LIST_CLEAR_CONFIRM,             /* "Clear" in Clear the playlist       */
    MSG_LIST_REPLACE_CONFIRM,           /* "Open" in Replace the playlist      */
    MSG_POPUP_VIEW,                     /* the right-click menu's View item:
                                           its submenu opens                   */
    MSG_POPUP_VIEW_CLOSE,               /* ... and closes (Esc, Left, away)    */
    MSG_SETTING = 100,                  /* + enum setting: a settings control  */
    /* the equaliser's dialog (agents too: it is the sound, like the volume) */
    MSG_EQ_ON = 200,                    /* its switch: .value 0 or 1           */
    MSG_EQ_PRESET = 210,                /* + the preset (EQ_PRESETS radios)    */
    MSG_EQ_BAND = 230,                  /* + the band: .value dB; + EQ_BANDS:
                                           the preamp                          */
};

/* The settings dialog's controls (MSG_SETTING + each). */
enum setting {
    SET_RESUME = 1, SET_AUTO_NEXT, SET_WHEEL_SEEKS, SET_SEEK_STEP, SET_SUBS_SIZE,
    SET_SUBS_BOX, SET_SCALER,
};

/* ---------------------------------------------------------------- state */

enum fit { FIT_FIT, FIT_FILL, FIT_STRETCH, FIT_ORIGINAL };
enum aspect { ASPECT_AUTO, ASPECT_16_9, ASPECT_4_3, ASPECT_21_9 };
enum dialog { DIALOG_NONE, DIALOG_GOTO, DIALOG_PROPERTIES, DIALOG_SETTINGS, DIALOG_SHORTCUTS,
              DIALOG_ABOUT, DIALOG_CLEAR, DIALOG_TYPED_OPEN, DIALOG_EQUALIZER,
              DIALOG_CLEAR_LIST, DIALOG_REPLACE_LIST };
enum menu { MENU_NONE = -1, MENU_FILE, MENU_PLAYBACK, MENU_PLAYLIST, MENU_AUDIO, MENU_SUBTITLES,
            MENU_VIDEO, MENU_VIEW, MENU_HELP, MENU_COUNT, MENU_POPUP = 50, MENU_MORE };

#define RECENT_MAX     8
#define VIDEO_PATH_MAX 1024

struct recent {
    char   path[VIDEO_PATH_MAX];
    double position, duration;          /* where it stopped (0: the start)   */
};

/* The window's state - one, on the UI thread (player.c). */
struct ui_state {
    kui_app *kui;
    bool     headless;                  /* the self-test's window (no screen) */
    bool     window_test;               /* video --selftest window             */
    /* the picture element's size, pixels (KUI_TELL_SIZE) */
    int32_t  picture_w, picture_h;
    /* the controls */
    uint64_t motion_ms;                 /* the pointer last moved over it     */
    bool     pointer_on_controls;       /* it left the picture into the bar   */
    bool     controls_shown;
    bool     always_controls;
    bool     seeking;                   /* the slider is being dragged        */
    int32_t  seek_tenths;               /* its value while dragged            */
    uint64_t seek_sent_ms;
    /* menus and dialogs */
    int      menu_open;                 /* enum menu                          */
    uint32_t menu_generation;
    bool     menu_from_bar;             /* opened by a button of the controls */
    int32_t  popup_x, popup_y;
    enum dialog dialog;
    char     goto_text[32], goto_problem[96];
    char     typed_path[VIDEO_PATH_MAX], typed_problem[160];
    bool     playlist_shown;
    /* View > Menu bar, Bottom bar (kept in [view]): hidden, the window
     * gives their room to the picture. While the menu bar is hidden, F10
     * or Alt (or Alt+a menu's letter) shows it for a moment - "peek" -
     * until the keyboard leaves it; the right-click menu's View submenu
     * and Ctrl+M bring it back for good. */
    bool     menu_bar_shown, bottom_bar_shown;
    bool     menu_peek;
    bool     peek_fresh;                /* the bar not described since the
                                           peek began: the keyboard is not
                                           on it yet (ui_view clears it)    */
    bool     popup_view_open;           /* the right-click menu's View submenu */
    /* the messages on the picture */
    char     osd[200];
    uint64_t osd_until;
    uint64_t flash_until;               /* the big play / pause sign          */
    bool     flash_paused;
    /* the window */
    bool     full_screen;
    int      choose_request;            /* the file chooser's, or 0           */
    int      choose_what;               /* CMD_OPEN or CMD_OPEN_SUBTITLES     */
    int      tick_timer;
};
extern struct ui_state ui_s;

/* ------------------------------------------------------- ui.c, player.c */

void ui_view(kui_ui *ui, const void *state, void *user);
void ui_free(void);                     /* the view's own pictures */
/* player_setup: the view's own template (the icon buttons' ink). 0 or
 * kui_template_add's error (the bar then uses kui's own icon button). */
int  ui_templates_add(kui_ui *ui);
/* The controls' band over the picture, pixels at `scale` (subtitles go
 * above it). */
int32_t ui_controls_height(uint32_t scale);
/* main.c's: open a file, end, and the window test's pause. */
void player_open(const char *path);
void player_end(void);
bool player_paused(void);
void player_pause(bool paused);
void player_stop_soon(void);            /* SIGTERM: save and quit at the next tick */
/* main.c: the app's definition (the self-test runs it headless) and the
 * file it opens first. */
struct kui_app_def video_app_def(int32_t width, int32_t height);
void video_set_start_file(const char *file);
/* The self-test's hooks (player.c, ui.c). */
void   player_reset(void);
void   player_test_recent(const struct recent *list, size_t n);
void   player_test_quiet(void);
kui_id ui_menu_item_id(enum command c);
kui_id ui_dialog_id(void);
kui_id ui_dialog_child_id(const char *key);
void player_update(kui_app *app, void *state, const struct kui_msg *m, void *user);
int  player_setup(kui_app *app, void *user);
/* The element ids the self-test acts on. */
kui_id ui_command_id(enum command c);
kui_id ui_picture_id(void);
kui_id ui_seek_id(void);
kui_id ui_volume_id(void);
kui_id ui_bar_button_id(const char *name);  /* "stop", "play", "subtitles"...  */
kui_id ui_eq_slider_id(int band);       /* EQ_BANDS: the preamp              */
kui_id ui_eq_preset_id(int preset);
kui_id ui_eq_switch_id(void);
kui_id ui_menu_title_id(int menu);
/* The right-click menu's View item, and an item of its submenu. */
kui_id ui_popup_view_id(void);
kui_id ui_popup_view_item_id(enum command c);
/* Is the menu bar described (shown, or peeking; never in full screen)? */
bool ui_menu_bar_described(void);
bool ui_bottom_bar_described(void);
/* The picture element's painter (picture.c) and what it shows. */
extern const struct kui_painter *picture_painter(void);
void picture_changed(void);             /* a new picture, or the shape/size */
void picture_forget(void);              /* the file closed                  */
void pictures_free(void);
/* The window test: find a drawn pixel of the picture at the next paint. */
void picture_probe_request(void);
bool picture_probe_result(int32_t *x, int32_t *y, uint32_t *rgb);
/* The menus' titles ("&File" ...). */
extern const char *const menu_titles[MENU_COUNT];

/* player.c: what the view reads. */
bool        player_loaded(void);
bool        player_playing(void);
const char *player_path(void);
const char *player_error(void);
double      player_position(void);       /* seconds from the start           */
double      player_duration(void);       /* 0: unknown                       */
unsigned    player_volume(void);
bool        player_muted(void);
int         player_speed_tenths(void);
const struct eq_settings *player_eq(void); /* the equaliser as set            */
struct engine *player_engine(void);      /* NULL while nothing is open       */
const struct playlist *player_playlist(void);
long        player_playlist_at(void);    /* the open file's place, -1        */
long        player_list_selected(void);  /* the playlist's chosen row, -1     */
bool        player_shuffle(void);
bool        player_repeat_all(void);
size_t      player_recent(const struct recent **out);
bool        player_ab(double *a, double *b);  /* the A-B repeat: true when both set */
double      player_ab_a(void);           /* A alone (< 0: not set)            */
double      player_audio_delay(void);
double      player_subs_delay(void);
enum fit    player_fit(void);
enum aspect player_aspect(void);
int         player_rotation(void);       /* 0, 90, 180, 270 (clockwise)      */
int         player_subs_size(void);      /* per cent: 75 .. 200              */
bool        player_subs_box(void);
bool        player_resume_on(void);
bool        player_auto_next(void);
bool        player_wheel_seeks(void);
int         player_seek_step(void);      /* seconds                          */
const char *player_scaler(void);
const char *player_stopped(void);        /* why it stopped early ("": not)   */
bool        player_ended(void);
/* The picture shown now (or NULL) and its stream's shape. */
const struct picture *player_picture(void);
/* The subtitles on now (text, or a picture subtitle's id and data). */
size_t      player_subtitle_text(char *out, size_t size);
const struct bitmap_sub *player_bitmap_subtitle(void);
/* The time a picture shown now reaches the screen: its clock. */
double      player_clock(void);

void format_time(double seconds, bool hours, char *out, size_t size);
const char *base_name(const char *path);

#endif
