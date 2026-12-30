/*
 * ui.c - the Video Player's view on Kovalen UI: what the window shows,
 * described again after every message (player.c's state; kui keeps what
 * didn't change and draws only what did).
 *
 *   ┌ File  Playback  Audio  Subtitles  Video  View  Help ────────┐  the menu bar
 *   │                                                │ In this    │  (in Kovalen
 *   │               the picture                      │ folder     │  Look, in the
 *   │                                                │  Ep. 1     │  panel; none in
 *   │                                                │ ▸Ep. 2     │  full screen)
 *   ├──────────────────────────────────────────────────────────────┤
 *   │ ━━━━━━━━━|━━━━━━●──────|─────[A-B]────|──────────────────── │  the bar,
 *   │ 📂 ■ ⏮ (⏸) ⏭  38:12 / 1:52:40  [1080p][H.264][AAC 5.1]      │  docked
 *   │                       📷 ⟲ CC ♪ ☰ ⋯ ⛶  🔊 ━━━━ 70%          │
 *   └──────────────────────────────────────────────────────────────┘
 *
 * The bar is docked under the picture, across the whole window, and
 * never covers the film (the owner's choice of 27 December 2026, the
 * layout of KMPlayer's lower bar in Kovalen's look): the seek line on top
 * with the chapters and the A-B part marked on it, then the transport and
 * the time on the left, what plays as small tags in the middle, and the
 * tools and the volume on the right. In full screen the same bar is a
 * card over the picture that hides itself while a film plays and the
 * pointer rests (player.c decides when); the subtitles move up above it
 * while it shows. A narrow window drops the tags first, then the less
 * used tools (their commands stay in the menus and on their keys). With
 * nothing open the window shows the start page: Open, and the recent
 * videos with how far they were watched.
 *
 * Every command is also a hidden KUI_COMMAND element, so its key works
 * wherever the keyboard is and an agent finds it in the meaning tree by
 * its name; what is the person's alone (ui.h's AGENTS) is KUI_PERSON_ONLY
 * there and in the menus.
 */
#include <stdio.h>
#include <string.h>

#include "video.h"
#include "ui.h"
#include "kovalen.h"
#include "wm/wm.h"
#include "gfx/system.h"

#define ELLIPSIS     "\xE2\x80\xA6"
#define BAR_MAX_W    1100               /* points: the full screen card at most */
#define BAR_MARGIN   12                 /* the card's room round it           */
#define BAR_PAD      8                  /* inside the bar                     */
#define BAR_LINE     22                 /* the seek line (the slider's height) */
#define BAR_ROW      46                 /* the buttons                        */
#define BUTTON       34                 /* an icon button                     */
#define PLAY_BUTTON  40                 /* the round play button              */
#define TICK_W       2                  /* a chapter's mark on the seek line  */
#define TICK_H       12
/* What a narrower bar gives up, in this order (points of bar): */
#define EXTRAS_FROM  1040               /* Open, Save this picture, Repeat    */
#define TAGS_FROM    860                /* the tags                           */
#define TOOLS_FROM   640                /* the Equaliser; a shorter volume    */
#define ICON_PT      18                 /* its icon: made at the size it is drawn */
#define PANEL_W      300                /* the folder's videos               */
#define DIALOG_W     460
#define CHAPTERS_SHOWN 30               /* in the menu; Ctrl+arrows reach all */

const char *const menu_titles[MENU_COUNT] = {
    "&File", "&Playback", "Play&list", "&Audio", "&Subtitles", "&Video", "V&iew", "&Help",
};

/* ----------------------------------------------------------------- ids */

static kui_id root_id(void)
{
    return kui_child_id(0, kui_key("kui-root"));
}

static kui_id page_id(void)
{
    return kui_child_id(root_id(), kui_key("video"));
}

static kui_id stage_id(void)
{
    return kui_child_id(kui_child_id(page_id(), kui_key("main")), kui_key("stage"));
}

kui_id ui_picture_id(void)
{
    return kui_child_id(stage_id(), kui_key("picture"));
}

/* The bar: docked under the main row in a window, a card on the stage
 * in full screen (the same children either way). */
static kui_id bar_id(void)
{
    kui_id room = ui_s.full_screen ? kui_child_id(stage_id(), kui_key("bar-room"))
                                   : kui_child_id(page_id(), kui_key("bar-room"));
    return kui_child_id(room, kui_key("bar"));
}

kui_id ui_seek_id(void)
{
    return kui_child_id(kui_child_id(bar_id(), kui_key("line")), kui_key("seek"));
}

static kui_id bar_button_id(const char *name)
{
    return kui_child_id(kui_child_id(bar_id(), kui_key("row")), kui_key(name));
}

kui_id ui_bar_button_id(const char *name)
{
    return bar_button_id(name);
}

kui_id ui_volume_id(void)
{
    return bar_button_id("volume");
}

kui_id ui_menu_title_id(int menu)
{
    return kui_child_id(kui_child_id(page_id(), kui_key("menubar")),
                        kui_key_n("title", (uint64_t)menu));
}

kui_id ui_command_id(enum command c)
{
    return kui_child_id(kui_child_id(page_id(), kui_key("commands")),
                        kui_key_n("cmd", (uint64_t)c));
}

kui_id ui_popup_view_id(void)
{
    return kui_child_id(kui_child_id(root_id(), kui_key_n("menu", ui_s.menu_generation)),
                        kui_key("view"));
}

kui_id ui_popup_view_item_id(enum command c)
{
    return kui_child_id(kui_child_id(root_id(), kui_key_n("view-menu", ui_s.menu_generation)),
                        kui_key_n("cmd", (uint64_t)c));
}

/* The commands' numbers stay below the indexed ranges. */
_Static_assert(CMD_SIMPLE_COUNT <= CMD_AUDIO_FIRST, "commands overlap the indexed ranges");

bool ui_menu_bar_described(void)
{
    return !ui_s.full_screen && (ui_s.menu_bar_shown || ui_s.menu_peek);
}

bool ui_bottom_bar_described(void)
{
    return ui_s.bottom_bar_shown && player_loaded() &&
           (!ui_s.full_screen || ui_s.controls_shown);
}

kui_id ui_menu_item_id(enum command c)
{
    return kui_child_id(kui_child_id(root_id(), kui_key_n("menu", ui_s.menu_generation)),
                        kui_key_n("cmd", (uint64_t)c));
}

kui_id ui_dialog_id(void)
{
    return kui_child_id(root_id(), kui_key_n("dialog", (uint64_t)ui_s.dialog));
}

/* A dialog's own element by its key ("field", "ok", "cancel"; its
 * buttons are in the "buttons" row). */
kui_id ui_dialog_child_id(const char *key)
{
    if (strcmp(key, "ok") == 0 || strcmp(key, "cancel") == 0)
        return kui_child_id(kui_child_id(ui_dialog_id(), kui_key("buttons")), kui_key(key));
    return kui_child_id(ui_dialog_id(), kui_key(key));
}

/* The equaliser dialog's controls: a band's slider (EQ_BANDS: the
 * preamp), a preset's radio, the switch. */
kui_id ui_eq_slider_id(int band)
{
    return kui_child_id(kui_child_id(ui_dialog_child_id("rows"), kui_key_n("band", (uint64_t)band)),
                        kui_key("slider"));
}

kui_id ui_eq_preset_id(int preset)
{
    return kui_child_id(kui_child_id(ui_dialog_child_id("rows"),
                                     kui_key_n("presets", (uint64_t)(preset / 4))),
                        kui_key_n("preset", (uint64_t)preset));
}

kui_id ui_eq_switch_id(void)
{
    return kui_child_id(ui_dialog_child_id("rows"), kui_key("on"));
}

int32_t ui_controls_height(uint32_t scale)
{
    return kui_scaled(BAR_MARGIN + 2 * BAR_PAD + BAR_LINE + BAR_ROW, scale);
}

/* --------------------------------------------------------------- menus */

struct menu_item {
    const char  *label;                 /* NULL: a separator                 */
    const char  *shortcut;
    enum command command;
};

static const struct menu_item file_items[] = {
    { "Open" ELLIPSIS, "Ctrl+O", CMD_OPEN },
    { "Open subtitles" ELLIPSIS, NULL, CMD_OPEN_SUBTITLES },
    { "Close", "Ctrl+W", CMD_CLOSE },
    { NULL, NULL, 0 },
    { "Properties", "Ctrl+I", CMD_PROPERTIES },
    { "Save this picture", "Ctrl+Shift+S", CMD_SNAPSHOT },
};
static const struct menu_item playback_items[] = {
    { "Play / pause", "Space", CMD_PLAY_PAUSE },
    { "Stop", NULL, CMD_STOP },
    { "From the start", "Home", CMD_FROM_START },
    { NULL, NULL, 0 },
    { "Back", "Left", CMD_BACK },
    { "Forward", "Right", CMD_FORWARD },
    { "Back a minute", "Shift+Left", CMD_BACK_BIG },
    { "Forward a minute", "Shift+Right", CMD_FORWARD_BIG },
    { "Previous picture", ",", CMD_FRAME_BACK },
    { "Next picture", ".", CMD_FRAME_FORWARD },
    { "Go to a time" ELLIPSIS, "Ctrl+G", CMD_GO_TO },
    { NULL, NULL, 0 },
    { "Previous chapter", "Ctrl+Left", CMD_PREVIOUS_CHAPTER },
    { "Next chapter", "Ctrl+Right", CMD_NEXT_CHAPTER },
    { NULL, NULL, 0 },
    { "Slower", "[", CMD_SLOWER },
    { "Faster", "]", CMD_FASTER },
    { "Normal speed", "\\", CMD_NORMAL_SPEED },
    { NULL, NULL, 0 },
    { "Repeat a part (A-B)", "L", CMD_AB_REPEAT },
    { "Repeat this video", "Ctrl+R", CMD_REPEAT },
    { NULL, NULL, 0 },
    { "Previous video", "Page Up", CMD_PREVIOUS_VIDEO },
    { "Next video", "Page Down", CMD_NEXT_VIDEO },
};
static const struct menu_item audio_items[] = {
    { "Louder", "Up", CMD_VOLUME_UP },
    { "Quieter", "Down", CMD_VOLUME_DOWN },
    { "Mute", "M", CMD_MUTE },
    { NULL, NULL, 0 },
    { "Next track", "A", CMD_NEXT_AUDIO },
    { NULL, NULL, 0 },
    { "Sound earlier", "-", CMD_AUDIO_EARLIER },
    { "Sound later", "+", CMD_AUDIO_LATER },
    { "Sound in step", NULL, CMD_AUDIO_DELAY_RESET },
    { NULL, NULL, 0 },
    { "Equaliser" ELLIPSIS, NULL, CMD_EQUALIZER },
};
static const struct menu_item subtitle_items[] = {
    { "Off", NULL, CMD_SUBTITLES_OFF },
    { "Next subtitles", "S", CMD_NEXT_SUBTITLES },
    { "Open subtitles" ELLIPSIS, NULL, CMD_OPEN_SUBTITLES },
    { NULL, NULL, 0 },
    { "Subtitles earlier", "Z", CMD_SUBS_EARLIER },
    { "Subtitles later", "X", CMD_SUBS_LATER },
    { "Subtitles in step", NULL, CMD_SUBS_DELAY_RESET },
    { NULL, NULL, 0 },
    { "Bigger", NULL, CMD_SUBS_BIGGER },
    { "Smaller", NULL, CMD_SUBS_SMALLER },
};
static const struct menu_item video_items[] = {
    { "Full screen", "F11", CMD_FULL_SCREEN },
    { NULL, NULL, 0 },
    { "Fit to the window", NULL, CMD_FIT },
    { "Fill the window", NULL, CMD_FILL },
    { "Stretch", NULL, CMD_STRETCH },
    { "Its own size", NULL, CMD_ORIGINAL_SIZE },
    { NULL, NULL, 0 },
    { "Shape: as the file says", NULL, CMD_ASPECT_AUTO },
    { "Shape: 16:9", NULL, CMD_ASPECT_16_9 },
    { "Shape: 4:3", NULL, CMD_ASPECT_4_3 },
    { "Shape: 21:9", NULL, CMD_ASPECT_21_9 },
    { NULL, NULL, 0 },
    { "Turn right", "Ctrl+T", CMD_ROTATE_RIGHT },
    { "Turn left", "Ctrl+Shift+T", CMD_ROTATE_LEFT },
    { NULL, NULL, 0 },
    { "Save this picture", "Ctrl+Shift+S", CMD_SNAPSHOT },
};
static const struct menu_item playlist_items[] = {
    { "Show the playlist", "Ctrl+L", CMD_PLAYLIST },
    { NULL, NULL, 0 },
    { "Add a video" ELLIPSIS, NULL, CMD_PLAYLIST_ADD },
    { "Add a folder" ELLIPSIS, NULL, CMD_PLAYLIST_ADD_FOLDER },
    { "Open a playlist" ELLIPSIS, NULL, CMD_PLAYLIST_OPEN },
    { "Save the playlist" ELLIPSIS, NULL, CMD_PLAYLIST_SAVE },
    { NULL, NULL, 0 },
    { "Take it out of the list", "Delete", CMD_PLAYLIST_REMOVE },
    { "Move up", "Alt+Up", CMD_PLAYLIST_UP },
    { "Move down", "Alt+Down", CMD_PLAYLIST_DOWN },
    { "Clear the playlist" ELLIPSIS, NULL, CMD_PLAYLIST_CLEAR },
    { NULL, NULL, 0 },
    { "Shuffle", NULL, CMD_SHUFFLE },
    { "Repeat the playlist", NULL, CMD_REPEAT_ALL },
    { "Repeat this video", "Ctrl+R", CMD_REPEAT },
    { NULL, NULL, 0 },
    { "Previous video", "Page Up", CMD_PREVIOUS_VIDEO },
    { "Next video", "Page Down", CMD_NEXT_VIDEO },
};
/* The window's parts, shown or hidden (the owner, 29 December 2026): the
 * menu bar, the bottom bar and the playlist, each a check mark; the same
 * three are the right-click menu's View submenu. */
static const struct menu_item view_items[] = {
    { "Menu bar", "Ctrl+M", CMD_MENU_BAR },
    { "Bottom bar", "Ctrl+B", CMD_BOTTOM_BAR },
    { "Playlist", "Ctrl+L", CMD_PLAYLIST },
    { NULL, NULL, 0 },
    { "Always show the controls in full screen", NULL, CMD_ALWAYS_CONTROLS },
    { NULL, NULL, 0 },
    { "Forget recent videos" ELLIPSIS, NULL, CMD_CLEAR_HISTORY },
    { "Settings" ELLIPSIS, NULL, CMD_SETTINGS },
};
static const struct menu_item help_items[] = {
    { "Keyboard shortcuts", "F1", CMD_SHORTCUTS },
    { "About Video Player", NULL, CMD_ABOUT },
};

static const struct { const struct menu_item *items; size_t count; } menus[MENU_COUNT] = {
#define M(a) { a, sizeof a / sizeof a[0] }
    M(file_items), M(playback_items), M(playlist_items), M(audio_items), M(subtitle_items),
    M(video_items),
    M(view_items), M(help_items),
#undef M
};

static uint32_t command_flags(enum command c)
{
    return (command_enabled(c) ? 0 : KUI_DISABLED) |
           (command_person_only(c) ? KUI_PERSON_ONLY : 0);
}

static void item(kui_ui *ui, const char *label, const char *shortcut, enum command c)
{
    kui_menu_item(ui, label, .key = kui_key_n("cmd", (uint64_t)c), .msg = MSG_COMMAND,
                  .value = (int32_t)c, .detail = shortcut, .checked = command_checked(c),
                  .flags = command_flags(c));
}

/* "1  Holiday.mkv", the name cut on a character to fit a menu. */
static void numbered(char *out, size_t size, size_t n, const char *name)
{
    size_t length = strlen(name), room = 60;
    if (length <= room) {
        snprintf(out, size, "%zu  %s", n, name);
        return;
    }
    while (room > 0 && ((unsigned char)name[room] & 0xC0) == 0x80)
        room--;
    snprintf(out, size, "%zu  %.*s" ELLIPSIS, n, (int)room, name);
}

/* What a menu holds after its fixed items: the recent files, the tracks,
 * the chapters, the speeds. */
static void menu_extra(kui_ui *ui, int m)
{
    struct engine *e = player_engine();
    char label[128];
    switch (m) {
    case MENU_FILE: {
        const struct recent *recent;
        size_t n = player_recent(&recent);
        if (n > 0)
            kui_menu_separator(ui);
        for (size_t i = 0; i < n; i++) {
            numbered(label, sizeof label, i + 1, base_name(recent[i].path));
            item(ui, label, NULL, (enum command)(CMD_RECENT_FIRST + (int)i));
        }
        kui_menu_separator(ui);
        item(ui, "Exit", "Ctrl+Q", CMD_EXIT);
        break;
    }
    case MENU_PLAYBACK: {
        static const int speeds[] = { 5, 8, 10, 12, 15, 20 };
        kui_menu_separator(ui);
        for (size_t i = 0; i < sizeof speeds / sizeof speeds[0]; i++) {
            snprintf(label, sizeof label, "Speed %d.%dx%s", speeds[i] / 10, speeds[i] % 10,
                     speeds[i] == 10 ? " (normal)" : "");
            item(ui, label, NULL, (enum command)(CMD_SPEED_FIRST + speeds[i]));
        }
        if (e != NULL && e->chapter_count > 0) {
            kui_menu_separator(ui);
            for (int i = 0; i < e->chapter_count && i < CHAPTERS_SHOWN; i++) {
                char at[24];
                format_time(e->chapters[i].start, e->duration >= 3600, at, sizeof at);
                snprintf(label, sizeof label, "%s", e->chapters[i].title);
                item(ui, label, at, (enum command)(CMD_CHAPTER_FIRST + i));
            }
        }
        break;
    }
    case MENU_AUDIO:
        if (e != NULL && e->audio_count > 0) {
            kui_menu_separator(ui);
            for (int i = 0; i < e->audio_count && i < VIDEO_TRACKS_MAX; i++)
                item(ui, e->audio_tracks[i].label, NULL, (enum command)(CMD_AUDIO_FIRST + i));
        }
        break;
    case MENU_SUBTITLES:
        if (e != NULL && (e->sub_count > 0 || e->external.count > 0)) {
            kui_menu_separator(ui);
            for (int i = 0; i < e->sub_count && i < VIDEO_TRACKS_MAX; i++)
                item(ui, e->sub_tracks[i].label, NULL, (enum command)(CMD_SUBS_FIRST + i));
            if (e->external.count > 0)
                item(ui, "From the .srt file", NULL, CMD_SUBTITLES_EXTERNAL);
        }
        break;
    default:
        break;
    }
}

static void menu_body(kui_ui *ui, int m)
{
    for (size_t i = 0; i < menus[m].count; i++) {
        const struct menu_item *it = &menus[m].items[i];
        if (it->label == NULL)
            kui_menu_separator(ui);
        else
            item(ui, it->label, it->shortcut, it->command);
    }
    menu_extra(ui, m);
}

static void menu(kui_ui *ui)
{
    int m = ui_s.menu_open;
    if (m == MENU_NONE)
        return;
    const char *name = m >= 0 && m < MENU_COUNT ? menu_titles[m] + 1 : "Video Player";
    uint64_t key = kui_key_n("menu", ui_s.menu_generation);
    if (m >= 0 && m < MENU_COUNT && !ui_s.menu_from_bar) {
        kui_menu(ui, .key = key, .anchor = ui_menu_title_id(m), .msg = MSG_MENU_CLOSE,
                 .name = name)
            menu_body(ui, m);
    } else if (m >= 0 && m < MENU_COUNT) {
        /* a button of the controls: above it */
        static const char *const buttons[MENU_COUNT] = {
            [MENU_AUDIO] = "audio", [MENU_SUBTITLES] = "subtitles",
        };
        kui_menu(ui, .key = key, .msg = MSG_MENU_CLOSE, .name = name,
                 .anchor = bar_button_id(buttons[m] != NULL ? buttons[m] : "more"),
                 .placement = KUI_PLACE_ABOVE)
            menu_body(ui, m);
    } else {
        /* the picture's right-click, or the controls' "more": the menus
         * themselves as a column of their own (in full screen, the only
         * way to them with a pointer) */
        bool more = m == MENU_MORE;
        kui_menu(ui, .key = key, .msg = MSG_MENU_CLOSE, .name = name,
                 .placement = more ? KUI_PLACE_ABOVE : KUI_PLACE_AT,
                 .anchor = more ? bar_button_id("more") : 0, .at_x = ui_s.popup_x,
                 .at_y = ui_s.popup_y) {
            item(ui, player_playing() ? "Pause" : "Play", "Space", CMD_PLAY_PAUSE);
            item(ui, "Full screen", "F11", CMD_FULL_SCREEN);
            kui_menu_separator(ui);
            item(ui, "Open" ELLIPSIS, "Ctrl+O", CMD_OPEN);
            item(ui, "Open subtitles" ELLIPSIS, NULL, CMD_OPEN_SUBTITLES);
            item(ui, "Save this picture", "Ctrl+Shift+S", CMD_SNAPSHOT);
            item(ui, "Go to a time" ELLIPSIS, "Ctrl+G", CMD_GO_TO);
            kui_menu_separator(ui);
            item(ui, "Repeat a part (A-B)", "L", CMD_AB_REPEAT);
            item(ui, "Repeat this video", "Ctrl+R", CMD_REPEAT);
            item(ui, "Fit to the window", NULL, CMD_FIT);
            item(ui, "Fill the window", NULL, CMD_FILL);
            item(ui, "Turn right", "Ctrl+T", CMD_ROTATE_RIGHT);
            kui_menu_separator(ui);
            /* View: the window's parts (its submenu, beside it) */
            kui_menu_item(ui, "View", .key = kui_key("view"), .variant = KUI_MENU_ITEM_SUBMENU,
                          .msg = MSG_POPUP_VIEW, .checked = ui_s.popup_view_open);
            item(ui, "Properties", "Ctrl+I", CMD_PROPERTIES);
            item(ui, "Settings" ELLIPSIS, NULL, CMD_SETTINGS);
            item(ui, "Keyboard shortcuts", "F1", CMD_SHORTCUTS);
        }
        if (ui_s.popup_view_open)
            kui_menu(ui, .key = kui_key_n("view-menu", ui_s.menu_generation),
                     .placement = KUI_PLACE_RIGHT, .anchor = ui_popup_view_id(),
                     .msg = MSG_POPUP_VIEW_CLOSE, .name = "View") {
                item(ui, "Menu bar", "Ctrl+M", CMD_MENU_BAR);
                item(ui, "Bottom bar", "Ctrl+B", CMD_BOTTOM_BAR);
                item(ui, "Playlist", "Ctrl+L", CMD_PLAYLIST);
                kui_menu_separator(ui);
                item(ui, "Always show the controls in full screen", NULL, CMD_ALWAYS_CONTROLS);
            }
    }
}

static void menu_bar(kui_ui *ui)
{
    kui_menubar(ui, KUI_KEY("menubar"), .background = KUI_TOKEN(KUI_C_WINDOW)) {
        for (int i = 0; i < MENU_COUNT; i++)
            kui_menu_title(ui, menu_titles[i], .key = kui_key_n("title", (uint64_t)i),
                           .checked = ui_s.menu_open == i && !ui_s.menu_from_bar,
                           .msg = MSG_MENU_TITLE, .value = i);
    }
}

/* The window's keys (and its commands for agents, by name). Letters
 * without Ctrl reach player.c as typed text (keys_msg). */
static void commands(kui_ui *ui)
{
    static const struct { const char *name; uint32_t mods, key; enum command c; } list[] = {
        { "Play or pause",    0,                            KUI_KEY_SPACE,     CMD_PLAY_PAUSE },
        { "Back",             0,                            KUI_KEY_LEFT,      CMD_BACK },
        { "Forward",          0,                            KUI_KEY_RIGHT,     CMD_FORWARD },
        { "Back a minute",    KUI_MOD_SHIFT,                KUI_KEY_LEFT,      CMD_BACK_BIG },
        { "Forward a minute", KUI_MOD_SHIFT,                KUI_KEY_RIGHT,     CMD_FORWARD_BIG },
        { "Previous chapter", KUI_MOD_CTRL,                 KUI_KEY_LEFT,      CMD_PREVIOUS_CHAPTER },
        { "Next chapter",     KUI_MOD_CTRL,                 KUI_KEY_RIGHT,     CMD_NEXT_CHAPTER },
        { "Louder",           0,                            KUI_KEY_UP,        CMD_VOLUME_UP },
        { "Quieter",          0,                            KUI_KEY_DOWN,      CMD_VOLUME_DOWN },
        { "From the start",   0,                            KUI_KEY_HOME,      CMD_FROM_START },
        { "Previous video",   0,                            KUI_KEY_PAGE_UP,   CMD_PREVIOUS_VIDEO },
        { "Next video",       0,                            KUI_KEY_PAGE_DOWN, CMD_NEXT_VIDEO },
        { "Full screen",      0,                            KUI_KEY_F11,       CMD_FULL_SCREEN },
        { "Keyboard shortcuts", 0,                          KUI_KEY_F1,        CMD_SHORTCUTS },
        { "Open",             KUI_MOD_CTRL,                 'o',               CMD_OPEN },
        { "Close",            KUI_MOD_CTRL,                 'w',               CMD_CLOSE },
        { "Properties",       KUI_MOD_CTRL,                 'i',               CMD_PROPERTIES },
        { "Go to a time",     KUI_MOD_CTRL,                 'g',               CMD_GO_TO },
        { "Exit",             KUI_MOD_CTRL,                 'q',               CMD_EXIT },
        { "Playlist",         KUI_MOD_CTRL,                 'l',               CMD_PLAYLIST },
        { "Menu bar",         KUI_MOD_CTRL,                 'm',               CMD_MENU_BAR },
        { "Bottom bar",       KUI_MOD_CTRL,                 'b',               CMD_BOTTOM_BAR },
        { "Take it out of the playlist", 0,                 KUI_KEY_DELETE,    CMD_PLAYLIST_REMOVE },
        { "Move up in the playlist", KUI_MOD_ALT,           KUI_KEY_UP,        CMD_PLAYLIST_UP },
        { "Move down in the playlist", KUI_MOD_ALT,         KUI_KEY_DOWN,      CMD_PLAYLIST_DOWN },
        { "Repeat this video", KUI_MOD_CTRL,                'r',               CMD_REPEAT },
        { "Save this picture", KUI_MOD_CTRL | KUI_MOD_SHIFT, 's',              CMD_SNAPSHOT },
        { "Turn right",       KUI_MOD_CTRL,                 't',               CMD_ROTATE_RIGHT },
        { "Turn left",        KUI_MOD_CTRL | KUI_MOD_SHIFT, 't',               CMD_ROTATE_LEFT },
        /* by name only (agents; the letters are typed keys) */
        { "Mute",             0, 0, CMD_MUTE },
        { "Equaliser",        0, 0, CMD_EQUALIZER },
        { "Next audio track", 0, 0, CMD_NEXT_AUDIO },
        { "Next subtitles",   0, 0, CMD_NEXT_SUBTITLES },
        { "Subtitles off",    0, 0, CMD_SUBTITLES_OFF },
        { "Slower",           0, 0, CMD_SLOWER },
        { "Faster",           0, 0, CMD_FASTER },
        { "Normal speed",     0, 0, CMD_NORMAL_SPEED },
        { "Next picture",     0, 0, CMD_FRAME_FORWARD },
        { "Previous picture", 0, 0, CMD_FRAME_BACK },
        { "Repeat a part",    0, 0, CMD_AB_REPEAT },
        { "Stop",             0, 0, CMD_STOP },
        { "Settings",         0, 0, CMD_SETTINGS },
        { "Forget recent videos", 0, 0, CMD_CLEAR_HISTORY },
        { "Fit to the window", 0, 0, CMD_FIT },
        { "Fill the window",  0, 0, CMD_FILL },
        { "Add a video to the playlist", 0, 0, CMD_PLAYLIST_ADD },
        { "Add a folder to the playlist", 0, 0, CMD_PLAYLIST_ADD_FOLDER },
        { "Open a playlist",  0, 0, CMD_PLAYLIST_OPEN },
        { "Save the playlist", 0, 0, CMD_PLAYLIST_SAVE },
        { "Clear the playlist", 0, 0, CMD_PLAYLIST_CLEAR },
        { "Shuffle",          0, 0, CMD_SHUFFLE },
        { "Repeat the playlist", 0, 0, CMD_REPEAT_ALL },
    };
    kui_column(ui, KUI_KEY("commands"), .width = KUI_FIXED(0), .height = KUI_FIXED(0)) {
        for (size_t i = 0; i < sizeof list / sizeof list[0]; i++) {
            enum command c = list[i].c;
            kui_command(ui, .key = kui_key_n("cmd", (uint64_t)c), .name = list[i].name,
                        .shortcut = list[i].key ? KUI_SHORTCUT(list[i].mods, list[i].key) : 0,
                        .msg = MSG_COMMAND, .value = (int32_t)c, .flags = command_flags(c));
        }
    }
}

/* ------------------------------------------------------------ controls */

/* THE ICON BUTTONS' INK (the owner's photo of 28 December 2026: on the
 * dark theme stop, previous, next and every tool were dim and fringed,
 * and the light theme drew the stop square wrong). kui's built-in icon
 * button shows its .image as a picture, as it is: never in the theme's
 * colours, never dimmed when disabled, never re-inked for high contrast.
 * So the bar's icons are drawn by this template instead - the built-in
 * one's face, with the image as a SHAPE (its alpha in the part's colour):
 *   normal    the theme's text colour (white on dark, near black on light)
 *   disabled  the theme's disabled colour (kui dims shapes there too)
 *   on        a face of its own (tool_on); the ink stays the text colour
 *   accent    the play button's face sets the colour to on-accent
 *   hover, pressed: the theme's pills behind the same ink
 *   high contrast: kui keeps the ink at 3:1 or better on what it sits on
 * and the image part is ICON_PT points, the size icons.c makes it at, so
 * nothing is resampled (a 20-point picture squeezed into 16 points smeared
 * its thin strokes). One template for every icon button: the colour is
 * decided in one place, not per button. */
static const struct kui_setter icon_face[] = {
    KUI_SET(0, 0, KUI_PR_RADIUS, KUI_V_SIZE, KUI_S_RADIUS),
    KUI_SET_TOKEN(KUI_ST_HOT, KUI_PR_BACKGROUND, KUI_C_HOVER),
    KUI_SET_TOKEN(KUI_ST_PRESSED, KUI_PR_BACKGROUND, KUI_C_PRESSED),
};
static const struct kui_setter icon_ink[] = {
    KUI_SET_TOKEN(0, KUI_PR_COLOR, KUI_C_TEXT),
    KUI_SET_TOKEN(KUI_ST_DISABLED, KUI_PR_COLOR, KUI_C_DISABLED),
};
static const struct kui_part icon_parts[] = {
    { .kind = KUI_STACK, .depth = 0, .flags = KUI_PART_RING,
      .bind = KUI_PROP_BIT(KUI_PR_BACKGROUND) | KUI_PROP_BIT(KUI_PR_BORDER) |
              KUI_PROP_BIT(KUI_PR_RADIUS),
      .props = { .size = sizeof(struct kui_props), .width = KUI_SIZED(KUI_S_BUTTON_HEIGHT),
                 .height = KUI_SIZED(KUI_S_BUTTON_HEIGHT), .align_x = KUI_CENTER,
                 .align_y = KUI_CENTER },
      .setters = icon_face, .setter_count = sizeof icon_face / sizeof icon_face[0] },
    { .kind = KUI_IMAGE, .depth = 1, .show = KUI_SHOW_IMAGE, .bind = KUI_PROP_BIT(KUI_PR_COLOR),
      .props = { .size = sizeof(struct kui_props), .width = KUI_FIXED(ICON_PT),
                 .height = KUI_FIXED(ICON_PT) },
      .setters = icon_ink, .setter_count = sizeof icon_ink / sizeof icon_ink[0] },
};
static const struct kui_template icon_template = {
    .size = sizeof(struct kui_template), .name = "video-icon", .parts = icon_parts,
    .part_count = sizeof icon_parts / sizeof icon_parts[0],
};
static uint32_t icon_template_id;       /* 0: kui's own (the icons still white) */

int ui_templates_add(kui_ui *ui)
{
    return kui_template_add(ui, &icon_template, &icon_template_id);
}

/* What a bar button looks like beyond its icon: a face of its own (the
 * play button's accent, a tool that is on). */
struct face { const struct kui_setter *setters; uint32_t count; uint16_t size, radius; };
static const struct face plain_face = { NULL, 0, BUTTON, 6 };

static void icon_button_face(kui_ui *ui, const char *key, enum icon icon, const char *name,
                             const char *tip, uint32_t msg, int32_t value, uint32_t flags,
                             const struct face *face)
{
    kui_button(ui, "", .key = kui_key(key), .variant = KUI_BUTTON_ICON,
               .template_id = icon_template_id, .name = name, .tooltip = tip, .msg = msg,
               .value = value, .flags = flags, .width = KUI_FIXED(face->size),
               .height = KUI_FIXED(face->size), .radius = face->radius,
               .setters = face->setters, .setter_count = face->count,
               .image = icon_picture(icon, kui_scaled(ICON_PT, kui_scale(ui))),
               .image_version = icons_version() << 8 | (uint64_t)icon);
}

static void icon_button(kui_ui *ui, const char *key, enum icon icon, const char *name,
                        const char *tip, uint32_t msg, int32_t value, uint32_t flags)
{
    icon_button_face(ui, key, icon, name, tip, msg, value, flags, &plain_face);
}

static void command_button(kui_ui *ui, const char *key, enum icon icon, const char *name,
                           const char *tip, enum command c)
{
    icon_button(ui, key, icon, name, tip, MSG_COMMAND, (int32_t)c, command_flags(c));
}

/* --- the seek line's marks: drawn under the slider, whose own track is
 * clear (the template takes the track's colour from the slider's
 * .background), so the fill and the knob go over them. Chapters stand out
 * above and below the track, so they show on the played part too. */

struct seek_marks {
    float chapter[VIDEO_CHAPTERS_MAX];  /* where each starts: 0 .. 1          */
    int   chapters;
    float a, b;                         /* the A-B part: < 0 not set          */
};

static struct seek_marks marks;

static void paint_marks(void *user, struct gfx_surface *s, struct gfx_rect r,
                        const struct kui_theme *theme, uint32_t scale)
{
    (void)user;
    /* the slider's track: 9 points in from each end, 6 high, centred */
    int32_t inset = kui_scaled(9, scale), th = kui_scaled(6, scale);
    struct gfx_rect track = { r.x + inset, r.y + (r.h - th) / 2, r.w - 2 * inset, th };
    if (track.w <= 0 || track.h <= 0)
        return;
    gfx_fill_round_rect(s, track, th / 2, kui_theme_color(theme, KUI_C_SLIDER_TRACK));
    uint32_t warn = kui_theme_color(theme, KUI_C_WARNING);
    if (marks.a >= 0) {
        int32_t x0 = track.x + (int32_t)(marks.a * (float)track.w);
        int32_t x1 = marks.b >= 0 ? track.x + (int32_t)(marks.b * (float)track.w)
                                  : x0 + kui_scaled(2, scale);   /* A alone: a line */
        int32_t grow = kui_scaled(2, scale);
        struct gfx_rect ab = { x0, track.y - grow, x1 - x0 > 0 ? x1 - x0 : 1,
                               track.h + 2 * grow };
        gfx_fill_round_rect(s, ab, kui_scaled(2, scale), gfx_with_alpha(warn, 0x50));
        gfx_draw_round_rect(s, ab, kui_scaled(2, scale), 1, warn);
    }
    int32_t tw = kui_scaled(TICK_W, scale), tall = kui_scaled(TICK_H, scale);
    uint32_t tick = kui_theme_color(theme, KUI_C_TEXT_3);
    for (int i = 0; i < marks.chapters; i++) {
        struct gfx_rect t = { track.x + (int32_t)(marks.chapter[i] * (float)track.w) - tw / 2,
                              r.y + (r.h - tall) / 2, tw > 0 ? tw : 1, tall };
        gfx_fill_rect(s, t, tick);
    }
}

static struct kui_painter marks_painter = { .paint = paint_marks };

/* The marks for the open file; the painter's version changes with them. */
static void marks_update(struct engine *e, double length)
{
    struct seek_marks m = { .chapters = 0, .a = -1, .b = -1 };
    if (e != NULL && length > 0) {
        for (int i = 0; i < e->chapter_count && i < VIDEO_CHAPTERS_MAX; i++) {
            double at = e->chapters[i].start / length;
            if (at > 0.002 && at < 0.998)           /* not the very start or end */
                m.chapter[m.chapters++] = (float)at;
        }
        double a, b;
        if (player_ab(&a, &b)) {
            m.a = (float)(a / length);
            m.b = (float)(b / length);
        } else if (player_ab_a() >= 0) {
            m.a = (float)(player_ab_a() / length);
        }
        if (m.a > 1) m.a = 1;
        if (m.b > 1) m.b = 1;
    }
    if (memcmp(&m, &marks, sizeof m) != 0 || marks_painter.version == 0) {
        marks = m;
        marks_painter.version++;
    }
}

/* --- what plays, as tags: the picture's height, the codecs, the sound's
 * channels; the A-B part and the speed while they are on. */

static const char *codec_name(const char *ffmpeg, char *out, size_t size)
{
    static const struct { const char *from, *to; } names[] = {
        { "h264", "H.264" }, { "hevc", "HEVC" }, { "av1", "AV1" }, { "vp9", "VP9" },
        { "vp8", "VP8" }, { "mpeg4", "MPEG-4" }, { "mpeg2video", "MPEG-2" },
        { "mpeg1video", "MPEG-1" }, { "theora", "Theora" }, { "aac", "AAC" },
        { "mp3", "MP3" }, { "mp3float", "MP3" }, { "opus", "Opus" }, { "vorbis", "Vorbis" },
        { "flac", "FLAC" }, { "ac3", "AC-3" }, { "eac3", "E-AC-3" }, { "dts", "DTS" },
        { "truehd", "TrueHD" }, { "alac", "ALAC" },
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (strcmp(ffmpeg, names[i].from) == 0)
            return names[i].to;
    /* another: its FFmpeg name in capitals ("pcm_s16le" -> "PCM_S16LE") */
    size_t n = 0;
    for (; ffmpeg[n] != '\0' && n + 1 < size; n++)
        out[n] = ffmpeg[n] >= 'a' && ffmpeg[n] <= 'z' ? (char)(ffmpeg[n] - 32) : ffmpeg[n];
    out[n] = '\0';
    return out;
}

static void tag(kui_ui *ui, const char *key, const char *text, const char *name, bool on)
{
    kui_row(ui, KUI_KEY(key), .pad = { .left = 7, .right = 7, .top = 2, .bottom = 2 },
            .radius = 4, .align_y = KUI_CENTER, .name = name,
            .background = KUI_TOKEN(on ? KUI_C_ROW_SELECTED : KUI_C_BOX),
            .border = KUI_TOKEN(KUI_C_BOX_EDGE)) {
        kui_text(ui, text, KUI_KEY("text"), .font = KUI_FONT(KUI_F_CAPTION),
                 .color = KUI_TOKEN(on ? KUI_C_TEXT : KUI_C_TEXT_2));
    }
}

static void tags(kui_ui *ui, struct engine *e)
{
    char text[48], name[96], codec[32];
    if (e == NULL)
        return;
    if (e->vdec != NULL && e->height > 0) {
        snprintf(text, sizeof text, e->height >= 2160 ? "4K" : "%dp", e->height);
        snprintf(name, sizeof name, "Picture, %d by %d", e->width, e->height);
        tag(ui, "size", text, name, false);
    }
    if (e->vdec != NULL && e->video_codec[0]) {
        const char *c = codec_name(e->video_codec, codec, sizeof codec);
        snprintf(name, sizeof name, "Video, %s", c);
        tag(ui, "video", c, name, false);
    }
    if (e->audio_codec[0]) {
        const char *c = codec_name(e->audio_codec, codec, sizeof codec);
        int ch = e->audio_channels;
        const char *layout = ch == 1 ? " mono" : ch == 2 ? " 2.0" : ch == 6 ? " 5.1"
                           : ch == 8 ? " 7.1" : "";
        if (layout[0] == '\0' && ch > 0)
            snprintf(text, sizeof text, "%s %dch", c, ch);
        else
            snprintf(text, sizeof text, "%s%s", c, layout);
        snprintf(name, sizeof name, "Sound, %s", text);
        tag(ui, "audio", text, name, false);
    }
    double a, b;
    if (player_ab(&a, &b))
        tag(ui, "ab", "A-B", "Repeating a part (L: stop)", true);
    else if (player_ab_a() >= 0)
        tag(ui, "ab", "A-", "Part starts here (L: its end)", true);
    int speed = player_speed_tenths();
    if (speed != 10) {
        snprintf(text, sizeof text, "%d.%d\xC3\x97", speed / 10, speed % 10);
        snprintf(name, sizeof name, "Speed, %d.%d times", speed / 10, speed % 10);
        tag(ui, "speed", text, name, true);
    }
}

/* The round play button: the accent's face, the window's main action. */
static const struct kui_setter play_face[] = {
    KUI_SET_TOKEN(0, KUI_PR_BACKGROUND, KUI_C_ACCENT),
    KUI_SET_TOKEN(KUI_ST_HOT, KUI_PR_BACKGROUND, KUI_C_ACCENT_HOVER),
    KUI_SET_TOKEN(KUI_ST_PRESSED, KUI_PR_BACKGROUND, KUI_C_ACCENT_PRESSED),
    KUI_SET_TOKEN(0, KUI_PR_COLOR, KUI_C_ON_ACCENT),
};
static const struct face play_button = { play_face, sizeof play_face / sizeof play_face[0],
                                         PLAY_BUTTON, PLAY_BUTTON / 2 };
/* A tool that is on (Repeat, the equaliser): a face that stays. */
static const struct kui_setter tool_on[] = {
    KUI_SET_TOKEN(0, KUI_PR_BACKGROUND, KUI_C_ROW_SELECTED),
};
static const struct face on_face = { tool_on, 1, BUTTON, 6 };

static void bar_separator(kui_ui *ui, const char *key)
{
    kui_row(ui, KUI_KEY(key), .pad = { .left = 6, .right = 6 }, .align_y = KUI_CENTER)
        kui_box(ui, KUI_KEY("line"), .width = KUI_FIXED(1), .height = KUI_FIXED(22),
                .background = KUI_TOKEN(KUI_C_SEPARATOR));
}

/* The bar's width in points, for what fits: the window's in it, the
 * card's (at most BAR_MAX_W) in full screen. */
static int32_t bar_width(kui_ui *ui)
{
    uint32_t scale = kui_scale(ui);
    int32_t w = scale > 0 ? (int32_t)((int64_t)ui_s.picture_w * 100 / scale) : 0;
    if (ui_s.full_screen)
        return w - 2 * BAR_MARGIN < BAR_MAX_W ? w - 2 * BAR_MARGIN : BAR_MAX_W;
    if (ui_s.playlist_shown)
        w += PANEL_W;
    return w;
}

static void bar_body(kui_ui *ui)
{
    double at = player_position(), length = player_duration();
    bool hours = length >= 3600;
    char now[24], total[24], name[240];
    format_time(at, hours, now, sizeof now);
    if (length > 0)
        format_time(length, hours, total, sizeof total);
    else
        snprintf(total, sizeof total, "--:--");
    int32_t tenths = length > 0 ? (int32_t)(length * 10) : 1;
    int32_t value = (int32_t)(at * 10);
    if (value > tenths)
        value = tenths;
    struct engine *e = player_engine();
    int chapter = e != NULL ? engine_chapter_at(e, at) : -1;
    if (chapter >= 0)
        snprintf(name, sizeof name, "Position, %s of %s, %s", now, total,
                 e->chapters[chapter].title);
    else
        snprintf(name, sizeof name, "Position, %s of %s", now, total);
    bool playing = player_playing();
    unsigned volume = player_volume();
    bool muted = player_muted() || volume == 0;
    int32_t width = bar_width(ui);
    bool show_extras = width >= EXTRAS_FROM, show_tags = width >= TAGS_FROM,
         show_tools = width >= TOOLS_FROM;
    marks_update(e, length);

    kui_stack(ui, KUI_KEY("line"), .width = KUI_GROW, .height = KUI_FIXED(BAR_LINE)) {
        kui_custom(ui, KUI_KEY("marks"), .width = KUI_GROW, .height = KUI_GROW,
                   .painter = &marks_painter);
        kui_slider(ui, KUI_KEY("seek"), .width = KUI_GROW, .min = 0, .max = tenths,
                   .value = value, .step = 50, .msg = MSG_SEEK, .name = name,
                   .background = KUI_ARGB(0x00000000),   /* the marks show the track */
                   .flags = length > 0 ? 0 : KUI_DISABLED);
    }
    kui_row(ui, KUI_KEY("row"), .width = KUI_GROW, .height = KUI_FIXED(BAR_ROW), .gap = 2,
            .align_y = KUI_CENTER) {
        if (show_extras) {
            command_button(ui, "open", ICON_OPEN, "Open", "Open (Ctrl+O)", CMD_OPEN);
            bar_separator(ui, "sep-open");
        }
        command_button(ui, "stop", ICON_STOP, "Stop", "Stop", CMD_STOP);
        command_button(ui, "previous", ICON_PREVIOUS, "Previous video",
                       "Previous video (Page Up)", CMD_PREVIOUS_VIDEO);
        kui_box(ui, KUI_KEY("play-room"), .width = KUI_FIXED(4));
        icon_button_face(ui, "play", playing ? ICON_PAUSE : ICON_PLAY, playing ? "Pause" : "Play",
                         playing ? "Pause (Space)" : "Play (Space)", MSG_COMMAND,
                         (int32_t)CMD_PLAY_PAUSE, command_flags(CMD_PLAY_PAUSE), &play_button);
        kui_box(ui, KUI_KEY("play-room2"), .width = KUI_FIXED(4));
        command_button(ui, "next", ICON_NEXT, "Next video", "Next video (Page Down)",
                       CMD_NEXT_VIDEO);
        bar_separator(ui, "sep-time");
        char time_name[64];
        snprintf(time_name, sizeof time_name, "%s of %s", now, total);
        kui_row(ui, KUI_KEY("time"), .align_y = KUI_CENTER, .name = time_name) {
            kui_text(ui, now, KUI_KEY("now"), .font = KUI_FONT(KUI_F_MONO),
                     .min_width = hours ? 62 : 44, .text_align = KUI_END);
            kui_text(ui, " / ", KUI_KEY("slash"), .font = KUI_FONT(KUI_F_MONO),
                     .color = KUI_TOKEN(KUI_C_TEXT_3));
            kui_text(ui, total, KUI_KEY("total"), .font = KUI_FONT(KUI_F_MONO),
                     .color = KUI_TOKEN(KUI_C_TEXT_3));
        }
        kui_row(ui, KUI_KEY("tags"), .width = KUI_GROW, .gap = 6, .align_x = KUI_CENTER,
                .align_y = KUI_CENTER, .flags = KUI_CLIP, .pad = { .left = 10, .right = 10 }) {
            if (show_tags)
                tags(ui, e);
        }
        if (show_extras) {
            command_button(ui, "snapshot", ICON_SNAPSHOT, "Save this picture",
                           "Save this picture (Ctrl+Shift+S)", CMD_SNAPSHOT);
            bool repeat = command_checked(CMD_REPEAT);
            icon_button_face(ui, "repeat", ICON_REPEAT,
                             repeat ? "Repeat this video, on" : "Repeat this video, off",
                             "Repeat this video (Ctrl+R)", MSG_COMMAND, (int32_t)CMD_REPEAT,
                             command_flags(CMD_REPEAT), repeat ? &on_face : &plain_face);
        }
        icon_button(ui, "subtitles", ICON_SUBTITLES, "Subtitles", "Subtitles (S)",
                    MSG_MENU_POPUP, MENU_SUBTITLES, 0);
        icon_button(ui, "audio", ICON_AUDIO, "Sound and tracks", "Sound and tracks",
                    MSG_MENU_POPUP, MENU_AUDIO, 0);
        if (show_tools) {
            const struct eq_settings *eq = player_eq();
            icon_button_face(ui, "equalizer", ICON_EQUALIZER,
                             eq->on ? "Equaliser, on" : "Equaliser, off", "Equaliser",
                             MSG_COMMAND, (int32_t)CMD_EQUALIZER, command_flags(CMD_EQUALIZER),
                             eq->on ? &on_face : &plain_face);
        }
        command_button(ui, "playlist", ICON_PLAYLIST, "Playlist",
                       "Playlist (Ctrl+L)", CMD_PLAYLIST);
        icon_button(ui, "more", ICON_MORE, "More", "More", MSG_MENU_POPUP, MENU_MORE, 0);
        command_button(ui, "full", ui_s.full_screen ? ICON_WINDOWED : ICON_FULL_SCREEN,
                       ui_s.full_screen ? "Leave full screen" : "Full screen",
                       ui_s.full_screen ? "Leave full screen (F11, Esc)" : "Full screen (F11)",
                       ui_s.full_screen ? CMD_LEAVE_FULL_SCREEN : CMD_FULL_SCREEN);
        bar_separator(ui, "sep-volume");
        command_button(ui, "mute", muted ? ICON_MUTED : volume < 50 ? ICON_VOLUME_LOW
                                                                    : ICON_VOLUME,
                       muted ? "Sound on" : "Mute", muted ? "Sound on (M)" : "Mute (M)",
                       CMD_MUTE);
        char vol[32], pct[8];
        snprintf(vol, sizeof vol, "Volume, %u per cent", volume);
        snprintf(pct, sizeof pct, "%u%%", volume);
        kui_slider(ui, KUI_KEY("volume"), .width = KUI_FIXED(show_tools ? 96 : 72), .min = 0,
                   .max = 100, .value = (int32_t)volume, .step = 5, .msg = MSG_VOLUME,
                   .name = vol);
        kui_text(ui, pct, KUI_KEY("percent"), .font = KUI_FONT(KUI_F_CAPTION),
                 .min_width = 34, .text_align = KUI_END, .color = KUI_TOKEN(KUI_C_TEXT_2));
    }
}

/* The bar docked under the main row (a window). */
static void controls_docked(kui_ui *ui)
{
    kui_column(ui, KUI_KEY("bar-room"), .width = KUI_GROW) {
        kui_column(ui, KUI_KEY("bar"), .width = KUI_GROW, .name = "Controls",
                   .pad = { .left = BAR_PAD + 4, .right = BAR_PAD + 4, .top = BAR_PAD - 2,
                            .bottom = 2 },
                   .background = KUI_TOKEN(KUI_C_TOOLBAR),
                   .border = KUI_TOKEN(KUI_C_TOOLBAR_LINE))
            bar_body(ui);
    }
}

/* The same bar as a card over the picture (full screen). */
static void controls_card(kui_ui *ui)
{
    kui_column(ui, KUI_KEY("bar-room"), .width = KUI_GROW, .max_width = BAR_MAX_W + 2 * BAR_MARGIN,
               .pad = { .left = BAR_MARGIN, .right = BAR_MARGIN, .bottom = BAR_MARGIN }) {
        kui_column(ui, KUI_KEY("bar"), .width = KUI_GROW, .radius = 10, .name = "Controls",
                   .pad = { .left = BAR_PAD + 4, .right = BAR_PAD + 4, .top = BAR_PAD,
                            .bottom = BAR_PAD },
                   .background = KUI_TOKEN(KUI_C_FLYOUT), .border = KUI_TOKEN(KUI_C_CARD_BORDER))
            bar_body(ui);
    }
}

/* ------------------------------------------------------------ the stage */

static void picture(kui_ui *ui)
{
    char name[400];
    char at[24], total[24];
    double length = player_duration();
    format_time(player_position(), length >= 3600, at, sizeof at);
    format_time(length, length >= 3600, total, sizeof total);
    snprintf(name, sizeof name, "%s: %s, %s of %s", player_playing() ? "Playing" :
             player_ended() ? "Ended" : "Paused", base_name(player_path()), at,
             length > 0 ? total : "unknown");
    bool hide_pointer = !ui_s.controls_shown && player_playing();
    kui_custom(ui, KUI_KEY("picture"), .width = KUI_GROW, .height = KUI_GROW,
               .painter = picture_painter(), .msg = MSG_PICTURE, .name = name,
               .flags = KUI_TRACK | KUI_TELL_SIZE,
               .cursor = hide_pointer ? KUI_CURSOR_NONE : 0);
}

/* The start page's sign: the film icon in the theme's accent (a
 * KUI_IMAGE shows its pixels as they are). Made again when the size or
 * the accent changes. */
static struct gfx_surface sign_surface;
static uint64_t sign_version;
static uint32_t sign_colour;

static const struct gfx_surface *start_sign(kui_ui *ui)
{
    int32_t size = kui_scaled(40, kui_scale(ui));
    uint32_t accent = kui_theme_color(kui_get_theme(ui), KUI_C_ACCENT) & 0xFFFFFFu;
    if (sign_surface.pixels != NULL && sign_surface.width == size && sign_colour == accent)
        return &sign_surface;
    if (icon_render(ICON_FILM, size > ICON_SIZE_MAX ? ICON_SIZE_MAX : size, &sign_surface) < 0)
        return NULL;                    /* without memory: no sign, the words stay */
    /* premultiplied, as kui composites pictures (icons.c) */
    uint32_t r = accent >> 16 & 0xFF, g = accent >> 8 & 0xFF, b = accent & 0xFF;
    for (int32_t y = 0; y < sign_surface.height; y++)
        for (int32_t x = 0; x < sign_surface.width; x++) {
            uint32_t *px = &sign_surface.pixels[(size_t)y * sign_surface.stride + x];
            uint32_t a = *px >> 24;
            *px = a << 24 | (r * a + 127) / 255 << 16 | (g * a + 127) / 255 << 8 |
                  (b * a + 127) / 255;
        }
    sign_colour = accent;
    sign_version++;
    return &sign_surface;
}

void ui_free(void)
{
    if (sign_surface.pixels != NULL)
        gfx_surface_free(&sign_surface);
    sign_version++;
}

/* A recent video: its name and folder, and how far it was watched. */
static void recent_row(kui_ui *ui, uint32_t i, const struct recent *r)
{
    char detail[96], at[24], length[24];
    bool hours = r->duration >= 3600;
    format_time(r->position, hours, at, sizeof at);
    format_time(r->duration, hours, length, sizeof length);
    bool started = r->duration > 0 && r->position >= 10;
    if (started)
        snprintf(detail, sizeof detail, "%s of %s", at, length);
    else if (r->duration > 0)
        snprintf(detail, sizeof detail, "%s", length);
    else
        detail[0] = '\0';
    char folder[VIDEO_PATH_MAX];
    snprintf(folder, sizeof folder, "%s", r->path);
    char *slash = strrchr(folder, '/');
    if (slash != NULL)
        *(slash == folder ? slash + 1 : slash) = '\0';
    kui_item(ui, .value = (int32_t)i, KUI_KEY_N("item", i)) {
        kui_row(ui, KUI_KEY("in"), .width = KUI_GROW, .height = KUI_GROW, .gap = 12,
                .pad = { .left = 10, .right = 10 }, .align_y = KUI_CENTER) {
            kui_column(ui, KUI_KEY("words"), .width = KUI_GROW, .gap = 2) {
                kui_text(ui, base_name(r->path), KUI_KEY("name"), .font = KUI_FONT(KUI_F_STRONG));
                kui_text(ui, folder, KUI_KEY("folder"), .font = KUI_FONT(KUI_F_CAPTION),
                         .color = KUI_TOKEN(KUI_C_TEXT_3));
            }
            kui_column(ui, KUI_KEY("how"), .width = KUI_FIXED(140), .gap = 5, .align_x = KUI_END) {
                kui_text(ui, detail, KUI_KEY("time"), .font = KUI_FONT(KUI_F_CAPTION),
                         .color = KUI_TOKEN(KUI_C_TEXT_2));
                if (started)
                    kui_progress(ui, KUI_KEY("done"), .width = KUI_GROW, .height = KUI_FIXED(4),
                                 .min = 0, .max = 1000,
                                 .value = (int32_t)(r->position * 1000 / r->duration));
            }
        }
    }
}

static void start_page(kui_ui *ui)
{
    const struct recent *recent;
    size_t n = player_recent(&recent);
    kui_scroll(ui, KUI_KEY("start"), .width = KUI_GROW, .height = KUI_GROW,
               .background = KUI_TOKEN(KUI_C_WINDOW)) {
        kui_column(ui, KUI_KEY("in"), .width = KUI_GROW, .max_width = 720, .gap = 14,
                   .pad = { .left = 32, .right = 32, .top = 36, .bottom = 32 }) {
            if (player_error()[0])
                kui_infobar(ui, kui_key("error"), KUI_C_DANGER, player_error(), 0);
            kui_row(ui, KUI_KEY("head"), .width = KUI_GROW, .gap = 16, .align_y = KUI_CENTER) {
                const struct gfx_surface *sign = start_sign(ui);
                if (sign != NULL)
                    kui_image(ui, KUI_KEY("sign"), .image = sign, .image_version = sign_version,
                              .width = KUI_FIXED(40), .height = KUI_FIXED(40));
                kui_column(ui, KUI_KEY("words"), .width = KUI_GROW, .gap = 2) {
                    kui_text(ui, "Video Player", KUI_KEY("title"),
                             .font = KUI_FONT(KUI_F_TITLE));
                    kui_text(ui, "Open a video, or drop one onto this window.", KUI_KEY("hint"),
                             .color = KUI_TOKEN(KUI_C_TEXT_3));
                }
                kui_button(ui, "Open a video" ELLIPSIS, KUI_KEY("open"),
                           .variant = KUI_BUTTON_PRIMARY, .msg = MSG_COMMAND, .value = CMD_OPEN,
                           .flags = KUI_PERSON_ONLY, .height = KUI_FIXED(32));
            }
            if (n == 0) {
                kui_empty(ui, "No recent videos", "The videos you watch show here, with how far "
                          "you got, so you can go on later.", KUI_KEY("empty"),
                          .width = KUI_GROW, .height = KUI_FIXED(180));
            } else {
                kui_text(ui, "Recent", KUI_KEY("recent-title"), .font = KUI_FONT(KUI_F_STRONG),
                         .pad = { .top = 8 });
                struct kui_range in;
                kui_list(ui, in, KUI_KEY("recent"), .width = KUI_GROW,
                         .height = KUI_FIXED((int32_t)n * 60 + 4), .count = (uint32_t)n,
                         .value = -1, .msg = MSG_RECENT_ITEM, .item_height = 60,
                         .flags = KUI_PERSON_ONLY, .name = "Recent videos") {
                    for (uint32_t i = in.first; i < in.first + in.count && i < n; i++)
                        recent_row(ui, i, &recent[i]);
                }
            }
        }
    }
}

static void playlist_panel(kui_ui *ui)
{
    const struct playlist *pl = player_playlist();
    long at = player_playlist_at(), chosen = player_list_selected();
    bool own = playlist_own(pl);
    kui_separator_v(ui);
    kui_column(ui, KUI_KEY("playlist"), .width = KUI_FIXED(PANEL_W), .height = KUI_GROW,
               .background = KUI_TOKEN(KUI_C_SIDEBAR), .name = "Playlist") {
        kui_row(ui, KUI_KEY("head"), .width = KUI_GROW, .height = KUI_FIXED(44), .gap = 8,
                .pad = { .left = 14, .right = 6 }, .align_y = KUI_CENTER) {
            char count[48];
            snprintf(count, sizeof count, "%zu%s", pl->count, pl->truncated ? "+" : "");
            /* what the list is, said plainly (a person and an agent alike) */
            kui_text(ui, own || pl->count == 0 ? "Playlist" : "In this folder", KUI_KEY("title"),
                     .font = KUI_FONT(KUI_F_STRONG), .width = KUI_GROW);
            if (pl->count > 0)
                kui_badge(ui, count, KUI_KEY("count"));
            icon_button(ui, "close", ICON_PLAYLIST, "Hide the playlist",
                        "Hide (Ctrl+L, Esc)", MSG_COMMAND, CMD_PLAYLIST, 0);
        }
        /* the list's own tools: what is done most, as text a person reads
         * and an agent finds by name; the rest is in the Playlist menu */
        kui_row(ui, KUI_KEY("tools"), .width = KUI_GROW, .height = KUI_FIXED(36), .gap = 4,
                .pad = { .left = 10, .right = 6 }, .align_y = KUI_CENTER) {
            static const struct { const char *key, *label; enum command c; } tools[] = {
                { "add", "Add", CMD_PLAYLIST_ADD },
                { "remove", "Remove", CMD_PLAYLIST_REMOVE },
                { "shuffle", "Shuffle", CMD_SHUFFLE },
                { "repeat", "Repeat all", CMD_REPEAT_ALL },
            };
            for (size_t i = 0; i < sizeof tools / sizeof tools[0]; i++) {
                enum command c = tools[i].c;
                kui_button(ui, tools[i].label, .key = kui_key(tools[i].key), .msg = MSG_COMMAND,
                           .value = (int32_t)c, .variant = KUI_BUTTON_FLAT,
                           .checked = command_checked(c), .height = KUI_FIXED(28),
                           .flags = command_flags(c));
            }
        }
        if (pl->count == 0) {
            kui_empty(ui, "The playlist is empty",
                      player_loaded() ? "Add videos, a folder or a playlist file."
                                      : "Open a video, or add videos here.",
                      KUI_KEY("empty"), .width = KUI_GROW, .height = KUI_GROW);
        } else {
            struct kui_range in;
            kui_list(ui, in, KUI_KEY("list"), .width = KUI_GROW, .height = KUI_GROW,
                     .count = (uint32_t)pl->count, .value = (int32_t)(chosen >= 0 ? chosen : at),
                     .msg = MSG_PLAYLIST_ITEM, .item_height = 34, .flags = KUI_ARROWS_OUT,
                     .name = "Videos") {
                for (uint32_t i = in.first; i < in.first + in.count && i < pl->count; i++)
                    kui_item(ui, .value = (int32_t)i, KUI_KEY_N("item", i),
                             .checked = (long)i == at) {
                        kui_text(ui, playlist_name(pl, i), KUI_KEY("name"), .width = KUI_GROW,
                                 .pad = { .left = 6 },
                                 .font = (long)i == at ? KUI_FONT(KUI_F_STRONG) : 0);
                    }
            }
        }
    }
}

/* ------------------------------------------------------------- dialogs */

static void dialog_buttons(kui_ui *ui, const char *ok, uint32_t ok_msg, bool person_only,
                           bool spacer)
{
    /* a dialog whose list grows takes the room itself; others push the
     * buttons to the bottom */
    if (spacer)
        kui_box(ui, .height = KUI_GROW);
    kui_row(ui, KUI_KEY("buttons"), .width = KUI_GROW, .height = KUI_FIXED(32), .gap = 8,
            .align_x = KUI_END) {
        if (ok != NULL)
            kui_button(ui, ok, KUI_KEY("ok"), .variant = KUI_BUTTON_PRIMARY, .msg = ok_msg,
                       .width = KUI_FIXED(96), .height = KUI_FIXED(32),
                       .flags = person_only ? KUI_PERSON_ONLY : 0);
        kui_button(ui, ok != NULL ? "Cancel" : "Close", KUI_KEY("cancel"),
                   .variant = ok != NULL ? KUI_BUTTON_NORMAL : KUI_BUTTON_PRIMARY,
                   .msg = MSG_DIALOG_CLOSE, .width = KUI_FIXED(96), .height = KUI_FIXED(32));
    }
}

static void open_dialog(kui_ui *ui, const char *title, int32_t h, bool person_only)
{
    kui_dialog_open(ui, KUI_P(.key = kui_key_n("dialog", (uint64_t)ui_s.dialog),
                              .msg = MSG_DIALOG_CLOSE, .width = KUI_FIXED(DIALOG_W),
                              .height = KUI_FIXED(h), .name = title, .gap = 10,
                              .flags = person_only ? KUI_PERSON_ONLY : 0,
                              .pad = { .left = 24, .top = 18, .right = 24, .bottom = 24 }),
                    title);
}

static void field_dialog(kui_ui *ui, const char *title, const char *prompt, const char *text,
                         const char *problem, const char *ok, bool person_only)
{
    open_dialog(ui, title, 210, person_only);
    kui_text(ui, prompt, KUI_KEY("prompt"), .width = KUI_GROW, .flags = KUI_WRAP,
             .color = KUI_TOKEN(KUI_C_TEXT_2));
    kui_field(ui, text, KUI_KEY("field"), .width = KUI_GROW, .height = KUI_FIXED(32),
              .msg = MSG_GOTO_TEXT, .name = prompt,
              .max_length = person_only ? VIDEO_PATH_MAX - 1 : sizeof ui_s.goto_text - 1);
    kui_text(ui, problem, KUI_KEY("problem"), .width = KUI_GROW, .height = KUI_FIXED(18),
             .color = KUI_TOKEN(KUI_C_DANGER), .name = problem);
    dialog_buttons(ui, ok, MSG_GOTO_OK, person_only, true);
    kui_close(ui);
}

static void row(kui_ui *ui, uint64_t key, const char *label, const char *value)
{
    kui_row(ui, .key = key, .width = KUI_GROW, .gap = 12) {
        kui_text(ui, label, KUI_KEY("label"), .width = KUI_FIXED(110),
                 .color = KUI_TOKEN(KUI_C_TEXT_3));
        kui_text(ui, value, KUI_KEY("value"), .width = KUI_GROW, .flags = KUI_WRAP);
    }
}

static void properties(kui_ui *ui)
{
    struct engine *e = player_engine();
    open_dialog(ui, "Properties", 440, false);
    kui_scroll(ui, KUI_KEY("rows"), .width = KUI_GROW, .height = KUI_GROW, .gap = 6) {
        char text[400];
        uint64_t n = 0;
        row(ui, kui_key_n("row", n++), "File", base_name(player_path()));
        char folder[VIDEO_PATH_MAX];
        snprintf(folder, sizeof folder, "%s", player_path());
        char *slash = strrchr(folder, '/');
        if (slash != NULL)
            *(slash == folder ? slash + 1 : slash) = '\0';
        row(ui, kui_key_n("row", n++), "Folder", folder);
        if (e != NULL) {
            row(ui, kui_key_n("row", n++), "Kind", e->container[0] ? e->container : "Unknown");
            format_time(e->duration, true, text, sizeof text);
            row(ui, kui_key_n("row", n++), "Length", e->duration > 0 ? text : "Unknown");
            if (e->bit_rate > 0) {
                snprintf(text, sizeof text, "%.1f Mbit/s", e->bit_rate / 1e6);
                row(ui, kui_key_n("row", n++), "Data rate", text);
            }
            if (e->video_index >= 0) {
                snprintf(text, sizeof text, "%s, %d x %d%s%s", e->video_codec, e->width,
                         e->height, e->pixel_format[0] ? ", " : "", e->pixel_format);
                row(ui, kui_key_n("row", n++), "Video", text);
                if (e->frame_rate > 0) {
                    snprintf(text, sizeof text, "%.3f pictures a second", e->frame_rate);
                    row(ui, kui_key_n("row", n++), "Frame rate", text);
                }
                if (e->rotation != 0) {
                    snprintf(text, sizeof text, "Turned %d degrees (as filmed)", e->rotation);
                    row(ui, kui_key_n("row", n++), "Turned", text);
                }
            } else if (e->video_codec[0]) {
                snprintf(text, sizeof text, "%s (can't be decoded here)", e->video_codec);
                row(ui, kui_key_n("row", n++), "Video", text);
            }
            if (e->audio_index >= 0) {
                snprintf(text, sizeof text, "%s, %d Hz, %d channel%s", e->audio_codec,
                         e->audio_rate, e->audio_channels, e->audio_channels == 1 ? "" : "s");
                row(ui, kui_key_n("row", n++), "Sound", text);
            }
            snprintf(text, sizeof text, "%d sound, %d subtitle%s%s", e->audio_count,
                     e->sub_count, e->sub_count == 1 ? "" : "s",
                     e->external.count > 0 ? ", and a .srt file" : "");
            row(ui, kui_key_n("row", n++), "Tracks", text);
            if (e->chapter_count > 0) {
                snprintf(text, sizeof text, "%d", e->chapter_count);
                row(ui, kui_key_n("row", n++), "Chapters", text);
            }
        }
    }
    dialog_buttons(ui, NULL, 0, false, false);
    kui_close(ui);
}

static void settings(kui_ui *ui)
{
    open_dialog(ui, "Settings", 470, true);
    kui_scroll(ui, KUI_KEY("rows"), .width = KUI_GROW, .height = KUI_GROW, .gap = 12) {
        kui_switch(ui, "Go on where I stopped", KUI_KEY("resume"), .checked = player_resume_on(),
                   .msg = MSG_SETTING + SET_RESUME);
        kui_switch(ui, "Play the next video in the folder", KUI_KEY("next"),
                   .checked = player_auto_next(), .msg = MSG_SETTING + SET_AUTO_NEXT);
        kui_switch(ui, "The wheel seeks (else it sets the volume)", KUI_KEY("wheel"),
                   .checked = player_wheel_seeks(), .msg = MSG_SETTING + SET_WHEEL_SEEKS);
        kui_row(ui, KUI_KEY("step"), .width = KUI_GROW, .gap = 12, .align_y = KUI_CENTER) {
            kui_text(ui, "Left and Right seek (seconds)", KUI_KEY("label"), .width = KUI_GROW);
            kui_spinbox(ui, KUI_KEY("value"), .width = KUI_FIXED(110), .height = KUI_FIXED(32),
                        .min = 1, .max = 60, .step = 1, .value = player_seek_step(),
                        .msg = MSG_SETTING + SET_SEEK_STEP,
                        .name = "Left and Right seek, seconds");
        }
        kui_row(ui, KUI_KEY("size"), .width = KUI_GROW, .gap = 12, .align_y = KUI_CENTER) {
            kui_text(ui, "Subtitle size (per cent)", KUI_KEY("label"), .width = KUI_GROW);
            kui_spinbox(ui, KUI_KEY("value"), .width = KUI_FIXED(110), .height = KUI_FIXED(32),
                        .min = 75, .max = 200, .step = 25, .value = player_subs_size(),
                        .msg = MSG_SETTING + SET_SUBS_SIZE, .name = "Subtitle size, per cent");
        }
        kui_switch(ui, "Subtitles on a dark box", KUI_KEY("box"), .checked = player_subs_box(),
                   .msg = MSG_SETTING + SET_SUBS_BOX);
        kui_text(ui, "Picture scaling", KUI_KEY("scaling"), .font = KUI_FONT(KUI_F_STRONG));
        static const char *const names[] = { "bilinear", "bicubic", "fast", "point" };
        static const char *const labels[] = { "Smooth (bilinear)", "Sharper (bicubic)",
                                              "Fastest", "Pixels (nearest)" };
        /* two a row: four don't fit the dialog's width (at any text size) */
        for (int r = 0; r < 2; r++)
            kui_row(ui, .key = kui_key_n("scalers", (uint64_t)r), .width = KUI_GROW, .gap = 14) {
                for (int i = r * 2; i < r * 2 + 2; i++)
                    kui_radio(ui, labels[i], .key = kui_key_n("scaler", (uint64_t)i),
                              .width = KUI_GROW,
                              .checked = strcmp(player_scaler(), names[i]) == 0,
                              .msg = MSG_SETTING + SET_SCALER + (uint32_t)i);
            }
        kui_text(ui, "The Video Player keeps everything on this computer: no network, no "
                 "account, no cloud. What it remembers (the volume, the recent videos and "
                 "where you stopped) is in its own settings file.", KUI_KEY("privacy"),
                 .width = KUI_GROW, .flags = KUI_WRAP, .font = KUI_FONT(KUI_F_CAPTION),
                 .color = KUI_TOKEN(KUI_C_TEXT_3));
    }
    dialog_buttons(ui, NULL, 0, true, false);
    kui_close(ui);
}

/* The equaliser: on or off, a preset, and each band and the preamp on
 * a slider of -12..+12 dB with its value beside it. Agents may use it
 * (it is the sound, as the volume is); Flat undoes any change. */
static void equalizer(kui_ui *ui)
{
    const struct eq_settings *eq = player_eq();
    open_dialog(ui, "Equaliser", 560, false);
    /* room on the right for the scroll bar, which shows when the text is
     * big enough not to fit */
    kui_scroll(ui, KUI_KEY("rows"), .width = KUI_GROW, .height = KUI_GROW, .gap = 6,
               .pad = { .right = 14 }) {
        kui_switch(ui, "Equaliser on", KUI_KEY("on"), .checked = eq->on, .msg = MSG_EQ_ON);
        int chosen = eq_preset_of(eq);
        kui_row(ui, KUI_KEY("preset-title"), .width = KUI_GROW, .align_y = KUI_CENTER) {
            kui_text(ui, "Preset", KUI_KEY("label"), .font = KUI_FONT(KUI_F_STRONG),
                     .width = KUI_GROW);
            if (chosen < 0)
                kui_text(ui, "Custom", KUI_KEY("custom"), .color = KUI_TOKEN(KUI_C_TEXT_3));
        }
        for (int r = 0; r < EQ_PRESETS / 4; r++)
            kui_row(ui, .key = kui_key_n("presets", (uint64_t)r), .width = KUI_GROW, .gap = 8) {
                for (int i = r * 4; i < r * 4 + 4; i++)
                    kui_radio(ui, eq_preset_names[i], .key = kui_key_n("preset", (uint64_t)i),
                              .width = KUI_GROW, .checked = i == chosen,
                              .msg = MSG_EQ_PRESET + (uint32_t)i);
            }
        kui_text(ui, "Bands", KUI_KEY("bands"), .font = KUI_FONT(KUI_F_STRONG));
        for (int b = 0; b <= EQ_BANDS; b++) {
            char label[24], value[16], name[64];
            int db = b == EQ_BANDS ? eq->preamp : eq->gain[b];
            int hz = b < EQ_BANDS ? eq_frequencies[b] : 0;
            if (b == EQ_BANDS)
                snprintf(label, sizeof label, "Preamp");
            else if (hz >= 1000)
                snprintf(label, sizeof label, "%d kHz", hz / 1000);
            else
                snprintf(label, sizeof label, "%d Hz", hz);
            snprintf(value, sizeof value, "%+d dB", db);
            snprintf(name, sizeof name, "%s, %+d decibels", label, db);
            kui_row(ui, .key = kui_key_n("band", (uint64_t)b), .width = KUI_GROW, .gap = 10,
                    .height = KUI_FIXED(24), .align_y = KUI_CENTER) {
                kui_text(ui, label, KUI_KEY("label"), .min_width = 64,
                         .color = KUI_TOKEN(KUI_C_TEXT_2));
                kui_slider(ui, KUI_KEY("slider"), .width = KUI_GROW, .min = -EQ_GAIN_MAX,
                           .max = EQ_GAIN_MAX, .value = db, .step = 1,
                           .msg = MSG_EQ_BAND + (uint32_t)b, .name = name);
                kui_text(ui, value, KUI_KEY("value"), .min_width = 52, .text_align = KUI_END,
                         .font = KUI_FONT(KUI_F_MONO));
            }
        }
        kui_text(ui, "The equaliser shapes the sound as it is played; the files are not "
                 "changed. It stays as set for every video.", KUI_KEY("note"),
                 .width = KUI_GROW, .flags = KUI_WRAP, .font = KUI_FONT(KUI_F_CAPTION),
                 .color = KUI_TOKEN(KUI_C_TEXT_3));
    }
    dialog_buttons(ui, NULL, 0, false, false);
    kui_close(ui);
}

static void shortcuts(kui_ui *ui)
{
    static const char *const keys[][2] = {
        { "Space", "Play or pause" }, { "Left / Right", "Back / forward (the step in Settings)" },
        { "Shift+Left / Right", "A minute back / forward" },
        { "Ctrl+Left / Right", "Previous / next chapter" }, { ", / .", "A picture back / on" },
        { "Home", "From the start" }, { "Ctrl+G", "Go to a time" },
        { "Up / Down, wheel", "Louder / quieter" }, { "M", "Mute" },
        { "[ / ] / \\", "Slower / faster / normal speed" }, { "L", "Repeat a part (A-B)" },
        { "A", "Next sound track" }, { "- / +", "Sound earlier / later" },
        { "S", "Next subtitles" }, { "Z / X", "Subtitles earlier / later" },
        { "Double-click", "Play or pause (on the picture)" },
        { "F11, F", "Full screen" }, { "Esc", "Leave full screen" },
        { "Ctrl+M", "Show or hide the menu bar" },
        { "F10, Alt", "The menu bar while it is hidden" },
        { "Ctrl+B", "Show or hide the bottom bar" },
        { "Page Up / Down", "Previous / next video in the folder" },
        { "Ctrl+L, P", "The folder's videos" }, { "Ctrl+O", "Open" }, { "Ctrl+W", "Close" },
        { "Ctrl+I, I", "Properties" }, { "Ctrl+Shift+S", "Save this picture" },
        { "Ctrl+T, Ctrl+Shift+T", "Turn right, left" }, { "Ctrl+R", "Repeat this video" },
        { "Ctrl+Q", "Exit" },
    };
    open_dialog(ui, "Keyboard shortcuts", 480, false);
    kui_scroll(ui, KUI_KEY("rows"), .width = KUI_GROW, .height = KUI_GROW, .gap = 6) {
        for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
            kui_row(ui, .key = kui_key_n("key", i), .width = KUI_GROW, .gap = 12) {
                kui_text(ui, keys[i][0], KUI_KEY("key"), .width = KUI_FIXED(150),
                         .font = KUI_FONT(KUI_F_STRONG));
                kui_text(ui, keys[i][1], KUI_KEY("does"), .width = KUI_GROW,
                         .color = KUI_TOKEN(KUI_C_TEXT_2));
            }
    }
    dialog_buttons(ui, NULL, 0, false, false);
    kui_close(ui);
}

static void about(kui_ui *ui)
{
    open_dialog(ui, "About Video Player", 270, false);
    kui_text(ui, "Video Player 2.0", KUI_KEY("name"), .font = KUI_FONT(KUI_F_SUBTITLE));
    char text[300];
    snprintf(text, sizeof text, "Plays films and their sound with FFmpeg %s and dav1d, on "
             "Kovalen's own window and sound. Everything stays on this computer.",
             av_version_info());
    kui_text(ui, text, KUI_KEY("what"), .width = KUI_GROW, .flags = KUI_WRAP,
             .color = KUI_TOKEN(KUI_C_TEXT_2));
    kui_text(ui, "FFmpeg is LGPL 2.1, dav1d BSD: their notices and where their source is "
             "are in the app's licenses folder.", KUI_KEY("licenses"), .width = KUI_GROW,
             .flags = KUI_WRAP, .font = KUI_FONT(KUI_F_CAPTION), .color = KUI_TOKEN(KUI_C_TEXT_3));
    dialog_buttons(ui, NULL, 0, false, true);
    kui_close(ui);
}

static void clear_dialog(kui_ui *ui)
{
    open_dialog(ui, "Forget recent videos?", 200, true);
    kui_text(ui, "The list of recent videos and the places where you stopped them are "
             "forgotten. The videos themselves stay.", KUI_KEY("what"), .width = KUI_GROW,
             .flags = KUI_WRAP, .color = KUI_TOKEN(KUI_C_TEXT_2));
    kui_box(ui, .height = KUI_GROW);
    kui_row(ui, KUI_KEY("buttons"), .width = KUI_GROW, .height = KUI_FIXED(32), .gap = 8,
            .align_x = KUI_END) {
        kui_button(ui, "Forget", KUI_KEY("ok"), .variant = KUI_BUTTON_DANGER,
                   .msg = MSG_CLEAR_CONFIRM, .width = KUI_FIXED(96), .height = KUI_FIXED(32),
                   .flags = KUI_PERSON_ONLY);
        kui_button(ui, "Cancel", KUI_KEY("cancel"), .variant = KUI_BUTTON_PRIMARY,
                   .msg = MSG_DIALOG_CLOSE, .width = KUI_FIXED(96), .height = KUI_FIXED(32));
    }
    kui_close(ui);
}

/* Asked before the person's own list goes: clearing it, or opening a
 * playlist file in its place. The videos themselves stay. */
static void list_dialog(kui_ui *ui, bool clear)
{
    open_dialog(ui, clear ? "Clear the playlist?" : "Replace the playlist?", 200, true);
    kui_text(ui, clear ? "Every video is taken out of the playlist. The videos themselves stay."
                       : "The playlist file you choose takes the place of this playlist. "
                         "Save this one first to keep it. The videos themselves stay.",
             KUI_KEY("what"), .width = KUI_GROW, .flags = KUI_WRAP,
             .color = KUI_TOKEN(KUI_C_TEXT_2));
    kui_box(ui, .height = KUI_GROW);
    kui_row(ui, KUI_KEY("buttons"), .width = KUI_GROW, .height = KUI_FIXED(32), .gap = 8,
            .align_x = KUI_END) {
        kui_button(ui, clear ? "Clear" : "Choose" ELLIPSIS, KUI_KEY("ok"),
                   .variant = clear ? KUI_BUTTON_DANGER : KUI_BUTTON_PRIMARY,
                   .msg = clear ? MSG_LIST_CLEAR_CONFIRM : MSG_LIST_REPLACE_CONFIRM,
                   .width = KUI_FIXED(96), .height = KUI_FIXED(32), .flags = KUI_PERSON_ONLY);
        kui_button(ui, "Cancel", KUI_KEY("cancel"),
                   .variant = clear ? KUI_BUTTON_PRIMARY : KUI_BUTTON_NORMAL,
                   .msg = MSG_DIALOG_CLOSE, .width = KUI_FIXED(96), .height = KUI_FIXED(32));
    }
    kui_close(ui);
}

static void dialog(kui_ui *ui)
{
    switch (ui_s.dialog) {
    case DIALOG_GOTO:
        field_dialog(ui, "Go to a time", "The time to go to, as 1:05:30, 12:00 or 90:",
                     ui_s.goto_text, ui_s.goto_problem, "Go", false);
        break;
    case DIALOG_TYPED_OPEN:
        field_dialog(ui, "Open a video", "There is no file chooser here: type the video's "
                     "whole path.", ui_s.typed_path, ui_s.typed_problem, "Open", true);
        break;
    case DIALOG_PROPERTIES: properties(ui); break;
    case DIALOG_SETTINGS:   settings(ui); break;
    case DIALOG_EQUALIZER:  equalizer(ui); break;
    case DIALOG_SHORTCUTS:  shortcuts(ui); break;
    case DIALOG_ABOUT:      about(ui); break;
    case DIALOG_CLEAR:      clear_dialog(ui); break;
    case DIALOG_CLEAR_LIST:   list_dialog(ui, true); break;
    case DIALOG_REPLACE_LIST: list_dialog(ui, false); break;
    default:                break;
    }
}

/* ---------------------------------------------------------------- view */

void ui_view(kui_ui *ui, const void *state, void *user)
{
    (void)state;
    (void)user;
    bool loaded = player_loaded();
    kui_column(ui, KUI_KEY("video"), .width = KUI_GROW, .height = KUI_GROW,
               .background = KUI_TOKEN(KUI_C_WINDOW)) {
        commands(ui);
        if (ui_menu_bar_described()) {
            menu_bar(ui);
            /* a peeking bar is in this frame now: the keyboard reaches
             * its title at this frame's end (kui_focus_soon), and from
             * the next message on peek_end may look where it is */
            ui_s.peek_fresh = false;
        }
        kui_row(ui, KUI_KEY("main"), .width = KUI_GROW, .height = KUI_GROW) {
            kui_stack(ui, KUI_KEY("stage"), .width = KUI_GROW, .height = KUI_GROW,
                      .align_x = KUI_CENTER, .align_y = KUI_END,
                      .background = loaded ? KUI_ARGB(0xFF000000) : KUI_TOKEN(KUI_C_WINDOW)) {
                if (loaded) {
                    picture(ui);
                    if (ui_s.full_screen && ui_bottom_bar_described())
                        controls_card(ui);
                } else {
                    start_page(ui);
                }
            }
            if (ui_s.playlist_shown && !ui_s.full_screen)
                playlist_panel(ui);
        }
        if (!ui_s.full_screen && ui_bottom_bar_described())
            controls_docked(ui);
    }
    menu(ui);
    dialog(ui);
}
