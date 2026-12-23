/*
 * ui.c - the Video Player's view on Kovalen UI: what the window shows,
 * described again after every message (player.c's state; kui keeps what
 * didn't change and draws only what did).
 *
 *   ┌ File  Playback  Audio  Subtitles  Video  View  Help ────────┐  the menu bar
 *   │                                                │ In this    │  (in Kovalen
 *   │               the picture                      │ folder     │  Look, in the
 *   │                                                │  Ep. 1     │  panel; none in
 *   │   ╭──────────────────────────────────────╮     │ ▸Ep. 2     │  full screen)
 *   │   │ 12:03 ━━━━━━━━━━●────────────  45:00 │     │  Ep. 3     │
 *   │   │ ▶ ⏮ ⏭  🔊 ━━━   Name.mkv    CC ♪ ☰ ⋯ ⛶│     │            │
 *   │   ╰──────────────────────────────────────╯     │            │
 *   └────────────────────────────────────────────────┴────────────┘
 *
 * The controls float over the picture, a card that hides itself while a
 * film plays and the pointer rests (player.c decides when); the
 * subtitles move up above it while it shows. With nothing open the
 * window shows the start page: Open, and the recent videos with how far
 * they were watched.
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
#define BAR_MAX_W    960                /* points: the controls' card at most */
#define BAR_MARGIN   12
#define BAR_PAD      10
#define BAR_ROW1     26                 /* the times and the seek bar        */
#define BAR_ROW2     40                 /* the buttons                       */
#define BAR_GAP      2
#define BUTTON       36                 /* an icon button                    */
#define ICON_PT      20                 /* its icon                          */
#define PANEL_W      300                /* the folder's videos               */
#define DIALOG_W     460
#define CHAPTERS_SHOWN 30               /* in the menu; Ctrl+arrows reach all */

const char *const menu_titles[MENU_COUNT] = {
    "&File", "&Playback", "&Audio", "&Subtitles", "&Video", "V&iew", "&Help",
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

static kui_id bar_id(void)
{
    return kui_child_id(kui_child_id(stage_id(), kui_key("bar-room")), kui_key("bar"));
}

kui_id ui_seek_id(void)
{
    return kui_child_id(kui_child_id(bar_id(), kui_key("row1")), kui_key("seek"));
}

static kui_id bar_button_id(const char *name)
{
    return kui_child_id(kui_child_id(bar_id(), kui_key("row2")), kui_key(name));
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

int32_t ui_controls_height(uint32_t scale)
{
    return kui_scaled(BAR_MARGIN + 2 * BAR_PAD + BAR_ROW1 + BAR_GAP + BAR_ROW2, scale);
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
static const struct menu_item view_items[] = {
    { "Videos in this folder", "Ctrl+L", CMD_PLAYLIST },
    { "Always show the controls", NULL, CMD_ALWAYS_CONTROLS },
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
    M(file_items), M(playback_items), M(audio_items), M(subtitle_items), M(video_items),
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
            item(ui, "Videos in this folder", "Ctrl+L", CMD_PLAYLIST);
            item(ui, "Always show the controls", NULL, CMD_ALWAYS_CONTROLS);
            item(ui, "Properties", "Ctrl+I", CMD_PROPERTIES);
            item(ui, "Settings" ELLIPSIS, NULL, CMD_SETTINGS);
            item(ui, "Keyboard shortcuts", "F1", CMD_SHORTCUTS);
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
        { "Videos in this folder", KUI_MOD_CTRL,            'l',               CMD_PLAYLIST },
        { "Repeat this video", KUI_MOD_CTRL,                'r',               CMD_REPEAT },
        { "Save this picture", KUI_MOD_CTRL | KUI_MOD_SHIFT, 's',              CMD_SNAPSHOT },
        { "Turn right",       KUI_MOD_CTRL,                 't',               CMD_ROTATE_RIGHT },
        { "Turn left",        KUI_MOD_CTRL | KUI_MOD_SHIFT, 't',               CMD_ROTATE_LEFT },
        /* by name only (agents; the letters are typed keys) */
        { "Mute",             0, 0, CMD_MUTE },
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

static void icon_button(kui_ui *ui, const char *key, enum icon icon, const char *name,
                        const char *tip, uint32_t msg, int32_t value, uint32_t flags)
{
    uint32_t scale = kui_scale(ui);
    kui_button(ui, "", .key = kui_key(key), .variant = KUI_BUTTON_ICON, .name = name,
               .tooltip = tip, .msg = msg, .value = value, .flags = flags,
               .width = KUI_FIXED(BUTTON), .height = KUI_FIXED(BUTTON), .radius = 6,
               .image = icon_picture(icon, kui_scaled(ICON_PT, scale)),
               .image_version = icons_version() << 8 | (uint64_t)icon);
}

static void command_button(kui_ui *ui, const char *key, enum icon icon, const char *name,
                           const char *tip, enum command c)
{
    icon_button(ui, key, icon, name, tip, MSG_COMMAND, (int32_t)c, command_flags(c));
}

static void controls(kui_ui *ui)
{
    double at = player_position(), length = player_duration();
    bool hours = length >= 3600;
    char now[24], total[24], name[160];
    format_time(at, hours, now, sizeof now);
    if (length > 0)
        format_time(length, hours, total, sizeof total);
    else
        snprintf(total, sizeof total, "--:--");
    int32_t tenths = length > 0 ? (int32_t)(length * 10) : 1;
    int32_t value = (int32_t)(at * 10);
    if (value > tenths)
        value = tenths;
    snprintf(name, sizeof name, "Position, %s of %s", now, total);
    bool playing = player_playing();
    unsigned volume = player_volume();
    bool muted = player_muted() || volume == 0;
    struct engine *e = player_engine();
    double a, b;
    bool ab = player_ab(&a, &b);
    kui_column(ui, KUI_KEY("bar-room"), .width = KUI_GROW, .max_width = BAR_MAX_W + 2 * BAR_MARGIN,
               .pad = { .left = BAR_MARGIN, .right = BAR_MARGIN, .bottom = BAR_MARGIN }) {
        kui_column(ui, KUI_KEY("bar"), .width = KUI_GROW, .gap = BAR_GAP, .radius = 10,
                   .pad = { .left = BAR_PAD + 4, .right = BAR_PAD + 4, .top = BAR_PAD,
                            .bottom = BAR_PAD },
                   .background = KUI_TOKEN(KUI_C_FLYOUT), .border = KUI_TOKEN(KUI_C_CARD_BORDER),
                   .name = "Controls") {
            kui_row(ui, KUI_KEY("row1"), .width = KUI_GROW, .height = KUI_FIXED(BAR_ROW1),
                    .gap = 12, .align_y = KUI_CENTER) {
                kui_text(ui, now, KUI_KEY("now"), .font = KUI_FONT(KUI_F_CAPTION),
                         .min_width = hours ? 52 : 38, .text_align = KUI_END,
                         .color = KUI_TOKEN(KUI_C_TEXT_2));
                kui_slider(ui, KUI_KEY("seek"), .width = KUI_GROW, .min = 0, .max = tenths,
                           .value = value, .step = 50, .msg = MSG_SEEK, .name = name,
                           .tooltip = ab ? "Repeating a part (L: stop)" : NULL,
                           .flags = length > 0 ? 0 : KUI_DISABLED);
                kui_text(ui, total, KUI_KEY("total"), .font = KUI_FONT(KUI_F_CAPTION),
                         .min_width = hours ? 52 : 38, .color = KUI_TOKEN(KUI_C_TEXT_2));
            }
            kui_row(ui, KUI_KEY("row2"), .width = KUI_GROW, .height = KUI_FIXED(BAR_ROW2),
                    .gap = 2, .align_y = KUI_CENTER) {
                command_button(ui, "play", playing ? ICON_PAUSE : ICON_PLAY,
                               playing ? "Pause" : "Play", playing ? "Pause (Space)"
                                                                   : "Play (Space)",
                               CMD_PLAY_PAUSE);
                command_button(ui, "previous", ICON_PREVIOUS, "Previous video",
                               "Previous video (Page Up)", CMD_PREVIOUS_VIDEO);
                command_button(ui, "next", ICON_NEXT, "Next video", "Next video (Page Down)",
                               CMD_NEXT_VIDEO);
                kui_box(ui, .width = KUI_FIXED(10));
                command_button(ui, "mute", muted ? ICON_MUTED : volume < 50 ? ICON_VOLUME_LOW
                                                                            : ICON_VOLUME,
                               muted ? "Sound on" : "Mute", muted ? "Sound on (M)" : "Mute (M)",
                               CMD_MUTE);
                char vol[32];
                snprintf(vol, sizeof vol, "Volume, %u per cent", volume);
                kui_slider(ui, KUI_KEY("volume"), .width = KUI_FIXED(96), .min = 0, .max = 100,
                           .value = (int32_t)volume, .step = 5, .msg = MSG_VOLUME, .name = vol);
                /* what plays, in the middle */
                const char *title = base_name(player_path());
                char speed[32] = "";
                if (player_speed_tenths() != 10)
                    snprintf(speed, sizeof speed, "  %d.%dx", player_speed_tenths() / 10,
                             player_speed_tenths() % 10);
                char middle[400];
                int chapter = e != NULL ? engine_chapter_at(e, at) : -1;
                if (chapter >= 0)
                    snprintf(middle, sizeof middle, "%s  \xC2\xB7  %s%s", title,
                             e->chapters[chapter].title, speed);
                else
                    snprintf(middle, sizeof middle, "%s%s", title, speed);
                kui_text(ui, middle, KUI_KEY("title"), .width = KUI_GROW, .text_align = KUI_CENTER,
                         .pad = { .left = 12, .right = 12 }, .color = KUI_TOKEN(KUI_C_TEXT_2));
                bool any_subs = e != NULL && (e->sub_count > 0 || e->external.count > 0);
                icon_button(ui, "subtitles", ICON_SUBTITLES, "Subtitles", "Subtitles (S)",
                            MSG_MENU_POPUP, MENU_SUBTITLES, 0);
                (void)any_subs;
                icon_button(ui, "audio", ICON_AUDIO, "Sound and tracks", "Sound and tracks",
                            MSG_MENU_POPUP, MENU_AUDIO, 0);
                command_button(ui, "playlist", ICON_PLAYLIST, "Videos in this folder",
                               "Videos in this folder (Ctrl+L)", CMD_PLAYLIST);
                icon_button(ui, "more", ICON_MORE, "More", "More", MSG_MENU_POPUP, MENU_MORE, 0);
                command_button(ui, "full", ui_s.full_screen ? ICON_WINDOWED : ICON_FULL_SCREEN,
                               ui_s.full_screen ? "Leave full screen" : "Full screen",
                               ui_s.full_screen ? "Leave full screen (F11, Esc)"
                                                : "Full screen (F11)",
                               ui_s.full_screen ? CMD_LEAVE_FULL_SCREEN : CMD_FULL_SCREEN);
            }
        }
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
    for (int32_t y = 0; y < sign_surface.height; y++)
        for (int32_t x = 0; x < sign_surface.width; x++) {
            uint32_t *px = &sign_surface.pixels[(size_t)y * sign_surface.stride + x];
            *px = (*px & 0xFF000000u) | accent;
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
    long at = player_playlist_at();
    kui_separator_v(ui);
    kui_column(ui, KUI_KEY("playlist"), .width = KUI_FIXED(PANEL_W), .height = KUI_GROW,
               .background = KUI_TOKEN(KUI_C_SIDEBAR), .name = "Videos in this folder") {
        kui_row(ui, KUI_KEY("head"), .width = KUI_GROW, .height = KUI_FIXED(44), .gap = 8,
                .pad = { .left = 14, .right = 6 }, .align_y = KUI_CENTER) {
            char count[48];
            snprintf(count, sizeof count, "%zu%s", pl->count, pl->truncated ? "+" : "");
            kui_text(ui, "In this folder", KUI_KEY("title"), .font = KUI_FONT(KUI_F_STRONG),
                     .width = KUI_GROW);
            if (pl->count > 0)
                kui_badge(ui, count, KUI_KEY("count"));
            icon_button(ui, "close", ICON_PLAYLIST, "Hide the folder's videos",
                        "Hide (Ctrl+L, Esc)", MSG_COMMAND, CMD_PLAYLIST, 0);
        }
        if (pl->count == 0) {
            kui_empty(ui, "No videos here", player_loaded() ? "This folder has no other videos."
                                                            : "Open a video first.",
                      KUI_KEY("empty"), .width = KUI_GROW, .height = KUI_GROW);
        } else {
            struct kui_range in;
            kui_list(ui, in, KUI_KEY("list"), .width = KUI_GROW, .height = KUI_GROW,
                     .count = (uint32_t)pl->count, .value = (int32_t)at, .msg = MSG_PLAYLIST_ITEM,
                     .item_height = 34, .flags = KUI_ARROWS_OUT, .name = "Videos") {
                for (uint32_t i = in.first; i < in.first + in.count && i < pl->count; i++)
                    kui_item(ui, .value = (int32_t)i, KUI_KEY_N("item", i),
                             .checked = (long)i == at) {
                        kui_text(ui, pl->names[i], KUI_KEY("name"), .width = KUI_GROW,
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
        { "F11, F, double-click", "Full screen" }, { "Esc", "Leave full screen" },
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
    case DIALOG_SHORTCUTS:  shortcuts(ui); break;
    case DIALOG_ABOUT:      about(ui); break;
    case DIALOG_CLEAR:      clear_dialog(ui); break;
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
        if (!ui_s.full_screen)
            menu_bar(ui);
        kui_row(ui, KUI_KEY("main"), .width = KUI_GROW, .height = KUI_GROW) {
            kui_stack(ui, KUI_KEY("stage"), .width = KUI_GROW, .height = KUI_GROW,
                      .align_x = KUI_CENTER, .align_y = KUI_END,
                      .background = loaded ? KUI_ARGB(0xFF000000) : KUI_TOKEN(KUI_C_WINDOW)) {
                if (loaded) {
                    picture(ui);
                    if (ui_s.controls_shown)
                        controls(ui);
                } else {
                    start_page(ui);
                }
            }
            if (ui_s.playlist_shown && !ui_s.full_screen)
                playlist_panel(ui);
        }
    }
    menu(ui);
    dialog(ui);
}
