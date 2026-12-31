/*
 * video.h - the Video Player's parts (Kovalen-apps, video/src; main.c has the
 * program's description: usage, keys, settings).
 *
 *   engine.c    the file, its threads and the clock: a reader thread
 *               (demuxing; text subtitles are decoded there too), a
 *               video decoder thread (FFmpeg's own frame threads inside)
 *               and a sound thread that decodes, mixes down to stereo,
 *               resamples to 48 kHz and writes to a Kovalen sound stream.
 *               Bounded queues between them; the pictures are handed to
 *               the window's thread, which picks the one due on the clock
 *   stretch.c   faster or slower sound at the same pitch (WSOLA), and the
 *               map from the sound stream's frames to media time
 *   subs.c      subtitles: text out of SRT/ASS/WebVTT/mov_text, an
 *               external .srt beside the file (UTF-8, or Latin-1)
 *   bitmap.c    picture subtitles (PGS, DVD): kept, found, drawn scaled
 *   view.c      the picture scaled by libswscale; the subtitles' text
 *   resume.c    the key a film's place is remembered under
 *   main.c, player.c, ui.c, picture.c, icons.c, playlist.c: the window on
 *               Kovalen UI (ui.h has the map)
 *   selftest.c  video --selftest (headless) and video --bench FILE
 *
 * THREADS AND LOCKS
 * One mutex (engine.lock) guards everything the threads share: the packet
 * queues, the picture queue, the seek request, the subtitle list and the
 * clock's base. The window and the wm library belong to the main thread
 * only (they take no locks); the sound stream is written and flushed by
 * the sound thread only, while the main thread reads its clock and sets
 * its volume and pause (separate system calls, no shared state).
 *
 * SERIALS
 * Every seek starts a new "serial": the reader empties the queues and
 * sends each decoder a FLUSH carrying the new serial and the seek's
 * target. Anything older - a packet in flight, a picture being decoded
 * when the seek came - carries the old serial and is thrown away where it
 * is found, so no lock is ever held across decoding.
 */
#ifndef VIDEO_VIDEO_H
#define VIDEO_VIDEO_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "gfx/gfx.h"

#define VIDEO_PICTURES_MAX  12          /* decoded pictures waiting (bounded memory) */
#define VIDEO_TRACKS_MAX    32          /* sound and subtitle tracks listed         */
#define VIDEO_SUBS_MAX      512         /* subtitles kept from the file at once     */
#define VIDEO_TEXT_MAX      1024        /* one subtitle's text                      */
#define SOUND_RATE_MIN      1000        /* a sound track's rate, Hz: outside, refused */
#define SOUND_RATE_MAX      768000
#define SOUND_FRAME_MAX     (1 << 20)   /* one decoded frame resampled, at most     */
#define SEEK_MAX_SECONDS    1e9         /* a seek's target, at most (about 31 years) */
#define SNAPSHOT_PIXELS_MAX (40LL << 20) /* a snapshot's pixels (8K is 33M)        */
#define VIDEO_RATE          48000       /* the sound we write: 48 kHz stereo s16    */
#define VIDEO_STREAM_MS     300         /* the sound stream's buffer                */

/* ------------------------------------------------------------------ subs.c */

struct subtitle {
    double start, end;                  /* seconds, the file's own times            */
    char  *text;                        /* UTF-8, lines split by '\n'; malloc'd     */
    size_t order;                       /* as read: ties keep the file's order      */
};

/* Kept in order of start. `longest` is an upper bound on end - start, so
 * the text at a time is found by a binary search and a bounded look back
 * (a hostile .srt can hold many thousands of cues). */
struct sub_list {
    struct subtitle *items;
    size_t count, capacity;
    double longest;
};

#define SRT_CUES_MAX  100000            /* an .srt's cues kept, at most              */
#define SUBS_SHOWN_LOOKBACK 256         /* cues looked at before a time, at most     */

void sub_list_clear(struct sub_list *l);
bool sub_list_add(struct sub_list *l, double start, double end, const char *text);
/* The text shown at time t (all subtitles on at t, one per line) into
 * out; its length (0: none). */
size_t sub_list_text_at(const struct sub_list *l, double t, char *out, size_t size);
/* An SRT file's subtitles (UTF-8, or Latin-1 when it isn't valid UTF-8;
 * a byte-order mark skipped; <i>, {\an8} and the like removed). The
 * number read, or -1 when the file can't be read. *latin1 says which
 * encoding it was. */
long sub_load_srt(struct sub_list *l, const char *path, bool *latin1);
/* The same from memory (the self-test). */
long sub_parse_srt(struct sub_list *l, const char *data, size_t size, bool *latin1);
/* An ASS / SSA file's subtitles: its [Events] Dialogue lines, by its
 * Format line (or ASS's own), the styling taken out (the text is shown in
 * the player's own style: positions, karaoke and effects are not drawn).
 * Same encodings and bounds as SRT. The number read, or -1. */
long sub_parse_ass(struct sub_list *l, const char *data, size_t size, bool *latin1);
/* Is it ASS / SSA ([Script Info] or [Events] near the start)? */
bool sub_is_ass(const char *data, size_t size);
/* Either, by what the text is (not by its name). */
long sub_parse_file(struct sub_list *l, const char *data, size_t size, bool *latin1);
/* "FILE.srt" beside "FILE.mkv": into out; false when the name has no
 * room. */
bool sub_sidecar_path(const char *video, char *out, size_t size);
/* FFmpeg's text of a decoded subtitle: an ASS "Dialogue" line
 * ("ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text") or
 * plain text, with the styling ({\i1}, \N ...) taken out. */
void sub_plain_text(const char *ass, bool is_ass, char *out, size_t size);
/* A time typed by a person or an agent ("1:05:30", "12:00", "90", "90s")
 * in seconds; -1 when it isn't one. */
double video_parse_time(const char *t);
/* Outside text made fit to show, in place: control characters become
 * spaces (a newline stays if keep_newlines), bytes that aren't UTF-8
 * become '?', a character cut off at the end goes. */
void video_text_fix(char *s, bool keep_newlines);
/* Valid UTF-8 (RFC 3629: no overlong forms, surrogates or code points past
 * U+10FFFF)? */
bool sub_utf8_valid(const char *s, size_t n);
/* Latin-1 to UTF-8: a new string (malloc'd, NUL-ended), NULL without memory. */
char *sub_latin1_to_utf8(const char *s, size_t n);

/* bitmap.c: picture subtitles (PGS, DVD; K340). A subtitle is up to
 * VIDEO_BITMAP_RECTS paletted rectangles on a canvas (PGS: the film's
 * size; a DVD's 720 x 480/576), shown from `start` to `end` (NAN: until
 * the next one, at most 30 s). Bounded: the list keeps at most
 * VIDEO_BITMAPS_MAX of them and VIDEO_BITMAP_BYTES in all. */
#define VIDEO_BITMAP_RECTS  8
#define VIDEO_BITMAP_PIXELS (4u << 20)      /* one subtitle's pixels, at most    */
#define VIDEO_BITMAPS_MAX   64
#define VIDEO_BITMAP_BYTES  (32u << 20)

struct bitmap_rect {
    int32_t  x, y, w, h;                    /* on the canvas                      */
    uint8_t *pixels;                        /* w x h palette indices              */
    uint32_t palette[256];                  /* 0xAARRGGBB; past its colours: 0    */
};

struct bitmap_sub {
    double   start, end;                    /* media seconds; end NAN: open       */
    uint64_t id;                            /* the list's number for it (0: none) */
    int32_t  canvas_w, canvas_h;
    uint32_t count;
    struct bitmap_rect rects[VIDEO_BITMAP_RECTS];
};

struct bitmap_list {
    struct bitmap_sub *items;               /* by start                           */
    size_t   count, capacity, bytes;
    uint64_t next_id;
};

/* The window's copy, scaled for the picture's size (main thread). */
struct bitmap_cache {
    bool     valid;
    uint64_t id;
    int32_t  pw, ph;
    uint32_t count;
    uint32_t *scaled[VIDEO_BITMAP_RECTS];   /* premultiplied 0xAARRGGBB           */
    struct gfx_rect place[VIDEO_BITMAP_RECTS];  /* in the picture                 */
};

/* A decoded AVSubtitle's bitmap rectangles, copied and checked; the
 * canvas the decoder's (canvas_w x canvas_h), else the film's. The
 * number of rectangles kept (0: a subtitle that clears), or -1 (no
 * memory, no canvas). */
int  bitmap_from_avsub(const AVSubtitle *s, int canvas_w, int canvas_h, int video_w, int video_h,
                       double start, double end, struct bitmap_sub *out);
int  bitmap_sub_copy(struct bitmap_sub *dst, const struct bitmap_sub *src);
void bitmap_sub_free(struct bitmap_sub *b);
/* Takes `b` (it is emptied either way); ends the earlier ones at its
 * start. False when it could not be kept (no memory, too large). */
bool bitmap_list_add(struct bitmap_list *l, struct bitmap_sub *b);
const struct bitmap_sub *bitmap_list_at(const struct bitmap_list *l, double t);
void bitmap_list_clear(struct bitmap_list *l);
void bitmap_list_free(struct bitmap_list *l);
/* Blend `b` over the picture shown at (px, py), pw x ph, of surface `s`. */
void draw_bitmap_subtitle(struct gfx_surface *s, int32_t px, int32_t py, int32_t pw, int32_t ph,
                          const struct bitmap_sub *b, struct bitmap_cache *c);
void bitmap_cache_free(struct bitmap_cache *c);

/* resume.c: the key a film's place is remembered under (its size and a
 * hash of both ends, so it survives a move or rename): "id:SIZE:HASH",
 * false (and "") when the file can't be read. resume_find: the entry
 * that is `key`, or an old path entry equal to `path`; -1 none. */
#define RESUME_KEY_MAX      48
bool resume_key(const char *path, char *out, size_t size);
long resume_find(const char *const *entries, size_t count, const char *key, const char *path);

/* main.c: "Open..." asks the system's file chooser (K341). The name
 * endings it offers, and the folder it starts in for the open film's
 * `path` ("" when none: the chooser's own place, where this program last
 * chose; also when it would not fit in `size`). */
const char *chooser_types(void);
void chooser_start(const char *path, char *out, size_t size);
/* The window and its test (main.c); 0 or an exit code. */
int  video_window(const char *file, bool test);

/* --------------------------------------------------------------- stretch.c */

#define STRETCH_N           1024        /* a window: 21 ms                          */
#define STRETCH_HOP         (STRETCH_N / 2)
#define STRETCH_SEEK        192         /* how far a window may move to line up     */
#define STRETCH_IN_MAX      (1u << 20)  /* input frames held, at most (a bound)     */
#define STRETCH_SPEED_MIN   0.5
#define STRETCH_SPEED_MAX   2.0
/* Playing speed in tenths: the [ and ] keys step it by one. */
#define SPEED_TENTHS_MIN    5
#define SPEED_TENTHS_MAX    20

struct stretch {
    float   *in;                        /* stereo input, as floats                  */
    size_t   in_len, in_cap;            /* frames                                   */
    double   in_pts;                    /* media time of in[0] (s)                  */
    double   pos;                       /* where the next window is due (frames)    */
    long     prev;                      /* where the last one was taken (-1: none)  */
    float    ola[STRETCH_N * 2];        /* the output being overlapped and added    */
};

void stretch_reset(struct stretch *s);
void stretch_free(struct stretch *s);
/* Add s16 stereo input whose first frame is at media time pts. 0, or -1
 * (no memory, or more than STRETCH_IN_MAX frames waiting). */
int  stretch_push(struct stretch *s, const int16_t *samples, int frames, double pts);
/* Output at `speed` (clamped to 0.5..2.0) into out, in whole blocks of
 * STRETCH_HOP frames, at most max_frames: the frames made (0: it needs
 * more input). *pts: the media time the output starts at. */
int  stretch_pull(struct stretch *s, double speed, int16_t *out, int max_frames, double *pts);

/* Where the speed changed on the sound stream: from stream frame `frame`
 * on, media time runs from `pts` at `speed` seconds per second. */
struct speed_anchor {
    uint64_t frame;
    double   pts;
    double   speed;
};
#define SPEED_ANCHORS_MAX   32
/* The media time heard at stream frame `frames` (anchors in order). */
double speed_map(const struct speed_anchor *a, int count, uint64_t frames);

/* ---------------------------------------------------------------- engine.c */

enum packet_kind { PKT_DATA, PKT_FLUSH, PKT_EOF };

struct pkt_node {
    AVPacket        *pkt;               /* PKT_DATA                                 */
    enum packet_kind kind;
    int              serial;
    double           target;            /* PKT_FLUSH: where the seek went (s)       */
    int              stream;            /* PKT_FLUSH: the sound stream now          */
    struct pkt_node *next;
};

struct packet_queue {
    struct pkt_node *first, *last;
    int              count;
    size_t           bytes;
    pthread_cond_t   cond;              /* a packet came, or abort                  */
};

struct picture {
    AVFrame *frame;                     /* NULL: none                               */
    double   pts, duration;             /* seconds                                  */
    int      serial;
    bool     shown;                     /* presented at least once                  */
};

struct track {
    int  index;                         /* the file's stream                        */
    char label[96];                     /* "2: English, AC-3 5.1"                   */
};

/* A chapter (the file's own marks: a film's scenes, an episode's intro
 * and credits), from its start in seconds from the file's start. */
#define VIDEO_CHAPTERS_MAX  64
struct chapter {
    double start;
    char   title[64];                   /* the file's title, or "Chapter N" */
};

/* Subtitle choice: an index into the file's streams, or these. */
#define SUB_OFF       (-1)
#define SUB_EXTERNAL  (-2)

/* Why a file stopped before its end (engine_stopped). */
enum engine_stop {
    STOP_NONE,                          /* it played to its end (or plays on)        */
    STOP_MEMORY,                        /* an allocation failed                      */
    STOP_READ,                          /* the disk could not be read                */
    STOP_DAMAGED,                       /* the file could not be read here: damaged  */
    STOP_DECODE,                        /* the decoder failed on everything it got   */
};

/* A failure made on purpose, for the self-test: after `fault_after`
 * packets read, every read fails (FAULT_READ), a packet can't be
 * allocated (FAULT_MEMORY), or every packet fails to decode
 * (FAULT_DECODE). */
/* FAULT_SLOW_VIDEO: the video decoder stalls for SLOW_STALL_MS at packet
 * fault_after, then takes most of a picture's time for each one it is
 * given - a decoder that only just keeps up (a large film on a busy
 * machine), which never catches up on its own. */
/* FAULT_SOUND_GAP: SOUND_GAP_PACKETS sound packets from fault_after are
 * lost (never decoded), as a damaged stretch of a file loses them. */
enum engine_fault { FAULT_NONE, FAULT_READ, FAULT_MEMORY, FAULT_DECODE, FAULT_SLOW_VIDEO,
                    FAULT_SOUND_GAP };
#define SOUND_GAP_PACKETS 40
#define SOUND_LOG_MAX     256           /* the self-test's record of sound written */
struct sound_mark { uint64_t frame; double pts, speed; };
#define SLOW_STALL_MS     2500
#define SLOW_COST         0.85          /* of a picture's time, per packet after it */

/* The late pictures (engine.c, video_main): how far behind the clock the
 * decoded pictures may fall before the decoder lightens its work. */
#define LATE_LIGHTEN      0.08          /* s: skip the pictures nothing refers to   */
#define LATE_TO_KEY       0.40          /* s: skip to the next keyframe            */
#define LATE_BACK         0.02          /* s: within this, the full work again     */
#define KEY_GAP_MAX       10.0          /* s: keyframes further apart: never skip  */
#define SOUND_JUMP        0.15          /* s: the sound's times jump: the clock follows */

/* ------------------------------------------------------------ equaliser */

/* Ten bands an octave apart, 31 Hz to 16 kHz, each -12..+12 dB, and a
 * preamp of the same range (equalizer.c). */
#define EQ_BANDS     10
#define EQ_GAIN_MAX  12
#define EQ_PRESETS   8

struct eq_settings {
    bool   on;
    int8_t preamp;                      /* dB                                       */
    int8_t gain[EQ_BANDS];              /* dB                                       */
};

/* The filters made from the settings, with their state (one per sound
 * thread; not shared). */
struct eq_filter {
    bool     active;                    /* off, or flat: the samples are untouched  */
    float    pre;                       /* the preamp, as a factor                  */
    uint16_t live;                      /* bit b: band b changes the sound          */
    float    b0[EQ_BANDS], b1[EQ_BANDS], b2[EQ_BANDS], a1[EQ_BANDS], a2[EQ_BANDS];
    float    z1[EQ_BANDS][2], z2[EQ_BANDS][2];   /* per band, per channel           */
};

extern const int eq_frequencies[EQ_BANDS];       /* Hz                              */
/* The presets: their names and gains (the preamp is made from the gains:
 * eq_preset). */
extern const char *const eq_preset_names[EQ_PRESETS];
/* Settings from preset i (0 is Flat): the gains, a preamp that keeps the
 * loudest band from clipping by more than half, on. */
void eq_preset(int i, struct eq_settings *out);
/* The preset the gains are, or -1 (Custom). */
int  eq_preset_of(const struct eq_settings *s);
/* Clamp everything into range (settings read from a file). */
void eq_clamp(struct eq_settings *s);
/* Make the filters for `rate` Hz; the state is kept (a change while
 * playing doesn't click). */
void eq_design(struct eq_filter *f, const struct eq_settings *s, int rate);
void eq_reset(struct eq_filter *f);                      /* the state to silence  */
/* Filter `frames` stereo frames in place (a no-op unless f->active). */
void eq_process(struct eq_filter *f, int16_t *samples, int frames);

struct engine_options {
    bool     fast;                      /* no clock and no sound: every picture as
                                           soon as it is decoded (bench, tests)    */
    bool     no_audio;                  /* leave the sound out (bench)              */
    bool     bitexact;                  /* the decoders' bit-exact mode (tests)     */
    unsigned volume;                    /* 0..100                                   */
    bool     muted;
    double   speed;                     /* 0 or 1.0: as recorded (engine_speed)     */
    enum engine_fault fault;            /* the self-test only                       */
    long     fault_after;
    struct eq_settings eq;              /* the equaliser from the first sound       */
};

struct engine {
    /* Fixed after engine_open. */
    char             path[1024];
    AVFormatContext *fmt;
    int              video_index;       /* -1: none                                 */
    AVCodecContext  *vdec;
    double           start;             /* the file's first time (s)                */
    double           duration;          /* 0: unknown                               */
    double           frame_duration;    /* 1 / frame rate (a guess when unknown)    */
    int              width, height;     /* the picture's size                       */
    AVRational       sar;               /* its pixels' shape                        */
    struct track     audio_tracks[VIDEO_TRACKS_MAX];
    int              audio_count;
    struct track     sub_tracks[VIDEO_TRACKS_MAX];
    int              sub_count;
    struct sub_list  external;          /* the .srt beside the file                 */
    bool             external_latin1;
    struct engine_options opt;
    char             video_codec[32], audio_codec[32];
    bool             video_missing;     /* a video stream we have no decoder for    */
    const char      *audio_removed;     /* the unplayable sound's format was removed
                                           on purpose: the sentence (K1164), or NULL */
    /* For the person (Properties): the container, the bit rate, the
     * picture's frame rate and format, the sound's rate and channels. */
    char             container[48];
    int64_t          bit_rate;          /* bits per second, 0: unknown              */
    double           frame_rate;        /* 0: unknown                               */
    char             pixel_format[24];
    int              audio_rate, audio_channels;
    int              rotation;          /* the picture is shown turned clockwise by
                                           this (0, 90, 180, 270: a phone's video,
                                           its display matrix)                     */
    struct chapter   chapters[VIDEO_CHAPTERS_MAX];
    int              chapter_count;

    pthread_t        reader, video_thread, audio_thread;
    bool             started_reader, started_video, started_audio;

    /* Shared, under `lock`. */
    pthread_mutex_t  lock;
    /* The equaliser the person set (under lock); the sound thread makes
     * its filters again when eq_version changes. */
    struct eq_settings eq;
    unsigned         eq_version;
    pthread_cond_t   reader_cond;       /* room in the queues, a seek, abort        */
    pthread_cond_t   picture_cond;      /* room in the picture queue                */
    bool             abort;
    int              serial;
    struct packet_queue vq, aq;
    struct picture   pictures[VIDEO_PICTURES_MAX];
    int              picture_first, picture_count;
    bool             seek_pending;      /* until the reader has done it (all of it)  */
    unsigned         seek_requests;     /* counts requests: a newer one stays pending */
    double           seek_target;       /* absolute seconds                         */
    bool             seek_near;         /* ... or the keyframe just before it        */
    int              seek_audio, seek_sub;
    double           target;            /* the last seek's target                   */
    int              audio_index;       /* the sound track playing (-1: none)       */
    int              sub_choice;        /* stream, SUB_OFF or SUB_EXTERNAL          */
    struct sub_list  subs;              /* decoded from the file's track            */
    struct bitmap_list bitmaps;         /* ... when it is pictures (PGS, DVD)       */
    bool             read_eof, video_eof, audio_eof;
    bool             seek_failed;       /* the last seek didn't work                */
    long             decoded, dropped, decode_errors;
    long             seek_decoded;      /* pictures decoded before the last seek's
                                           target, only to be dropped (the tests) */
    /* Where the pictures are due: engine_pick's clock at due_ns, for
     * due_serial (due_valid false while paused or before the first). The
     * video thread measures its lateness against it. */
    bool             due_valid;
    double           due_clock;
    uint64_t         due_ns;
    int              due_serial;
    /* The late policy's work: packets skipped on the way to a keyframe,
     * the skips, and the time it spent lightened (s), for Properties and
     * the tests. */
    long             late_packets, key_skips;
    double           lightened;
    long             sound_jumps;       /* times the clock followed a jump (above)  */
    struct sound_mark sound_log[SOUND_LOG_MAX];  /* with a fault only (self-test)   */
    unsigned long    sound_log_at;
    /* Why it stopped early (STOP_NONE: it didn't), and a sentence for the
     * person; cleared by a seek, which tries again. */
    enum engine_stop stop;
    char             stop_text[200];
    /* The sound clock's base: media time base_pts is the stream's frame
     * base_frames (the frames written when the seek flushed); then the
     * anchors (the first is the base): where the speed changed on the
     * stream. The clock lets go of those heard and passed. */
    bool             base_valid;
    double           base_pts;
    uint64_t         base_frames;
    struct speed_anchor anchors[SPEED_ANCHORS_MAX];
    int              anchor_count;
    /* The playing speed (1.0: as recorded; 0.5..2.0), set by engine_speed. */
    double           speed;

    /* The sound stream (handle) - written by the sound thread only. */
    int              stream;            /* -1: none (the clock is the monotonic one) */
    bool             paused;
    /* The monotonic clock, when there is no sound (or it has ended):
     * media time mono_media at mono_ns, moving at `speed` unless paused. */
    bool             mono;              /* the clock is the monotonic one now       */
    bool             mono_started;      /* (for this serial)                        */
    double           mono_media;
    uint64_t         mono_ns;
};

/* Open `path` and start playing it (paused if `paused`). 0, or -1 with a
 * sentence for the person in `error`. On failure nothing is left open. */
int  engine_open(struct engine *e, const char *path, const struct engine_options *opt,
                 bool paused, char *error, size_t error_size);
void engine_close(struct engine *e);
/* The media time (s, the file's own times) heard - or due - at
 * monotonic time at_ns. */
double engine_clock(struct engine *e, uint64_t at_ns);
/* The position for the person: engine_clock(now) - start, in [0, duration]. */
double engine_position(struct engine *e);
/* Pick the picture due at `clock` into *cur (the one shown so far is let
 * go; pictures whose time passed unseen are dropped). True when *cur
 * changed. The first picture after a seek is taken at once. */
bool engine_pick(struct engine *e, double clock, struct picture *cur);
/* The next picture, whatever the clock (fast mode). False: none ready. */
bool engine_take(struct engine *e, struct picture *cur);
void picture_release(struct picture *p);
void engine_seek(struct engine *e, double position);       /* from the start, s */
/* The same, but starting at the keyframe at or before `position` when the
 * file's index has one at most 10 s before it (going on where a film was
 * stopped: the first picture at once, not after decoding to the exact
 * place); else exactly there. */
void engine_seek_near(struct engine *e, double position);
void engine_pause(struct engine *e, bool paused);
void engine_volume(struct engine *e, unsigned volume, bool muted);
/* The equaliser: from the next sound decoded (the stream's buffer,
 * VIDEO_STREAM_MS, still plays as it was). */
void engine_equalizer(struct engine *e, const struct eq_settings *s);
/* Play at `speed` (clamped to 0.5..2.0): the pictures and the clock at
 * once, the sound - at the same pitch - from what is written next (the
 * stream's buffer, VIDEO_STREAM_MS, still plays at the old speed; the
 * clock follows exactly). It lasts through seeks and track changes. */
void engine_speed(struct engine *e, double speed);
/* The next sound track / subtitle choice; its label into out. */
void engine_next_audio(struct engine *e, char *out, size_t size);
void engine_next_subtitle(struct engine *e, char *out, size_t size);
void engine_choose_subtitle(struct engine *e, int choice);
/* Play the sound track that is the file's stream `index` (one of
 * audio_tracks); false when it isn't one. Where it is now, the new track
 * goes on. */
bool engine_choose_audio(struct engine *e, int index);
/* The sound track playing (a stream index, -1: none) and the subtitle
 * choice (a stream, SUB_OFF or SUB_EXTERNAL), as last asked for. */
int  engine_audio_now(struct engine *e);
int  engine_sub_now(struct engine *e);
/* Subtitles from an .srt the person chose (parsed off the UI thread by
 * sub_parse_srt): they replace the file beside the video and are shown.
 * The engine takes the list (*l is left empty). */
void engine_set_srt(struct engine *e, struct sub_list *l, bool latin1);
/* The chapter playing at `position` (seconds from the start), -1: none. */
int  engine_chapter_at(const struct engine *e, double position);
/* The subtitle text on at media time t (0: none). */
size_t engine_subtitle(struct engine *e, double t, char *out, size_t size);
/* The picture subtitle shown at `t` (a bitmap track chosen): its id, 0
 * none. When it is not `have` (the id of what *out holds), *out gets a
 * copy of it (and 0 is returned when there is no memory for one). */
uint64_t engine_bitmap_subtitle(struct engine *e, double t, uint64_t have, struct bitmap_sub *out);
/* Everything played: the last picture taken and the sound heard. */
bool engine_ended(struct engine *e);
/* Why the file stopped before its end, with the sentence for the person
 * in `why` (STOP_NONE: it didn't - the end, if it ended, was the real
 * one). */
enum engine_stop engine_stopped(struct engine *e, char *why, size_t size);
/* Read the clock's state (seeking, waiting for the first sound). */
bool engine_waiting(struct engine *e);
const char *engine_sub_label(struct engine *e);

/* ------------------------------------------------------------------ view.c */

struct scaler {
    struct SwsContext *sws;
    AVFrame           *out;             /* the destination, described          */
    int                flags;           /* SWS_BILINEAR, SWS_FAST_BILINEAR...       */
};

/* SWS_* for a name: "fast", "bilinear", "bicubic", "point" (-1: unknown). */
int  scaler_flags_for(const char *name);
void scaler_free(struct scaler *sc);
/* The rectangle the picture fills in an area of w x h, its shape kept. */
void picture_fit(const AVFrame *f, AVRational stream_sar, int32_t w, int32_t h,
                 int32_t *x, int32_t *y, int32_t *pw, int32_t *ph);
/* Scale `src` into the BGRX pixels at `dst` (stride in pixels), a
 * pw x ph picture. 0 or an AVERROR. */
int  scale_into(struct scaler *sc, const AVFrame *src, uint32_t *dst, int32_t stride,
                int32_t pw, int32_t ph);

/* Subtitle text, outlined (or on a dark box), centred in `area`, its
 * last line ending at y = bottom (long lines wrapped); size_percent the
 * person's text size (100: the default). Drawn inside s's clip. */
void draw_subtitle(struct gfx_surface *s, struct gfx_rect area, int32_t bottom, const char *text,
                   int size_percent, bool box);

#endif
