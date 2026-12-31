/*
 * engine.c - a file playing: its threads, its queues and its clock.
 *
 *   reader   av_read_frame in a loop: video packets to the video queue,
 *            the chosen sound track's to the sound queue, the chosen text
 *            subtitle track decoded at once into the subtitle list (it is
 *            tiny). It stops reading while both queues have enough, and
 *            does the seeks (below).
 *   video    decodes (libavcodec with its own frame and slice threads:
 *            thread_count 0 = one per processor) into the picture queue,
 *            at most VIDEO_PICTURES_MAX pictures ahead.
 *   sound    decodes, converts with libswresample to 48 kHz stereo s16
 *            (5.1 and 7.1 mixed down by its standard matrix) and writes
 *            to a Kovalen sound stream (abi/audio.h), a few hundred ms
 *            ahead of what is heard.
 * The window's thread (main.c) takes the pictures: engine_pick gives the
 * one due on the clock at the moment the next frame reaches the screen.
 *
 * THE CLOCK (abi/audio.h, "A/V SYNC")
 * With sound, the clock IS the sound: audio_stream_position says which
 * of the stream's frames is heard at a given moment - after every buffer
 * and the device's latency - so a picture is due when the sound written
 * with it is heard. The sound thread records, after each seek, which
 * stream frame (base_frames: the frames written when it flushed) holds
 * which media time (base_pts: the first sample it wrote then); media time
 * = base_pts + (heard - base_frames) / 48000. Pausing pauses the stream,
 * whose position then stands still.
 * At another speed (engine_speed, 0.5x-2.0x) the sound thread stretches
 * the sound (stretch.c: the same pitch) and records an anchor where on
 * the stream the new speed starts: media time = the anchor's pts + (heard
 * - its frame) * its speed / 48000 (speed_map). Sound already in the
 * stream's buffer plays out at the old speed, and the clock follows it
 * exactly, so the pictures never drift from the sound. The sound plays continuously; late
 * pictures are dropped, never sound.
 * Without sound (none in the file, no decoder for it, no stream), and
 * once the sound has ended before the pictures, the clock is the
 * monotonic one, started when the first picture after a seek is taken,
 * running at the speed.
 *
 * STOPPING EARLY: a read that keeps failing (the disk, or a damaged
 * stretch FFmpeg can't skip), an allocation that fails, or a decoder that
 * fails on every packet it gets is not the end of the film: the reader
 * ends the reading as at the end, and engine_stopped says why, for the
 * window to show. A seek clears it and tries again.
 *
 * SEEKING: avformat_seek_file to the keyframe at or before the target,
 * the queues emptied, the decoders flushed (a FLUSH packet with a new
 * serial), the sound stream flushed (AUDIO_STREAM_FLUSH); the decoders
 * then decode forward and drop what is before the target - pictures that
 * end before it, sound samples before it (cut within a frame).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>

/* video.h (pthread, FFmpeg) before kovalen.h: its lib/string.h makes
 * memcpy a macro, which would break the C library headers that follow. */
#include "video.h"
#include "av_removed.h"     /* the formats Kovalen's FFmpeg left out (K1164) */
#include "kovalen.h"

#define QUEUE_BYTES_MAX   (48u << 20)   /* packets waiting, at most (both queues)  */
#define QUEUE_ENOUGH      48            /* packets each queue holds before pausing */
#define READ_ERRORS_MAX   64            /* read errors in a row: it stops           */
#define DECODE_FAILS_MAX  48            /* packets a decoder fails on in a row: too */
#define WRITE_CHUNK       (VIDEO_RATE / 50)  /* frames per write: 20 ms             */
#define DECODER_STACK     (8u << 20)    /* decoding runs in our threads too         */
#define STRETCH_OUT       (STRETCH_HOP * 8)  /* stretched frames made at a time     */

static void nap_ms(unsigned ms)
{
    /* whole seconds apart: nanosleep refuses 1e9 ns or more (EINVAL) and
     * would not sleep at all */
    struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static double ts_seconds(int64_t ts, AVRational tb)
{
    return ts == AV_NOPTS_VALUE ? NAN : (double)ts * av_q2d(tb);
}

/* ---------------------------------------------------------------- queues */

static void queue_init(struct packet_queue *q)
{
    memset(q, 0, sizeof *q);
    pthread_cond_init(&q->cond, NULL);
}

/* Under the lock. */
static void queue_clear(struct packet_queue *q)
{
    struct pkt_node *n = q->first;
    while (n != NULL) {
        struct pkt_node *next = n->next;
        av_packet_free(&n->pkt);
        free(n);
        n = next;
    }
    q->first = q->last = NULL;
    q->count = 0;
    q->bytes = 0;
}

/* Under the lock. Takes `pkt` (NULL for FLUSH and EOF). */
static bool queue_put(struct packet_queue *q, enum packet_kind kind, AVPacket *pkt, int serial,
                      double target, int stream)
{
    struct pkt_node *n = calloc(1, sizeof *n);
    if (n == NULL) {
        av_packet_free(&pkt);
        return false;
    }
    n->kind = kind;
    n->pkt = pkt;
    n->serial = serial;
    n->target = target;
    n->stream = stream;
    if (q->last)
        q->last->next = n;
    else
        q->first = n;
    q->last = n;
    q->count++;
    q->bytes += pkt != NULL ? (size_t)pkt->size + sizeof *n : sizeof *n;
    pthread_cond_signal(&q->cond);
    return true;
}

/* Wait for a node (NULL: abort). The caller frees it. */
static struct pkt_node *queue_get(struct engine *e, struct packet_queue *q)
{
    pthread_mutex_lock(&e->lock);
    while (!e->abort && q->first == NULL)
        pthread_cond_wait(&q->cond, &e->lock);
    struct pkt_node *n = NULL;
    if (!e->abort) {
        n = q->first;
        q->first = n->next;
        if (q->first == NULL)
            q->last = NULL;
        q->count--;
        q->bytes -= n->pkt != NULL ? (size_t)n->pkt->size + sizeof *n : sizeof *n;
        pthread_cond_signal(&e->reader_cond);       /* room */
    }
    pthread_mutex_unlock(&e->lock);
    return n;
}

static void node_free(struct pkt_node *n)
{
    if (n != NULL) {
        av_packet_free(&n->pkt);
        free(n);
    }
}

/* ------------------------------------------------------------- pictures */

void picture_release(struct picture *p)
{
    av_frame_free(&p->frame);
    memset(p, 0, sizeof *p);
}

/* Under the lock. */
static void pictures_clear(struct engine *e)
{
    while (e->picture_count > 0) {
        picture_release(&e->pictures[e->picture_first]);
        e->picture_first = (e->picture_first + 1) % VIDEO_PICTURES_MAX;
        e->picture_count--;
    }
    pthread_cond_broadcast(&e->picture_cond);
}

/* Under the lock: the front picture out (into *out). */
static void picture_pop(struct engine *e, struct picture *out)
{
    *out = e->pictures[e->picture_first];
    memset(&e->pictures[e->picture_first], 0, sizeof *out);
    e->picture_first = (e->picture_first + 1) % VIDEO_PICTURES_MAX;
    e->picture_count--;
    pthread_cond_signal(&e->picture_cond);
}

/* -------------------------------------------------------- stopping early */

/* Under the lock: the file stops before its end, for `why` (the first
 * reason is kept). Only for the serial playing now and not while a seek
 * is pending: the seek tries again. `what` names the decoder ("video",
 * "sound") for STOP_DECODE; err is FFmpeg's error, or 0. */
static void stop_early(struct engine *e, int serial, enum engine_stop why, const char *what,
                       int err)
{
    if (e->stop != STOP_NONE || serial != e->serial || e->seek_pending)
        return;
    char detail[AV_ERROR_MAX_STRING_SIZE + 4] = "";
    if (err < 0 && why != STOP_MEMORY)
        snprintf(detail, sizeof detail, " (%s)", av_err2str(err));
    switch (why) {
    case STOP_MEMORY:
        snprintf(e->stop_text, sizeof e->stop_text, "It stopped: the player ran out of memory.");
        break;
    case STOP_READ:
        snprintf(e->stop_text, sizeof e->stop_text, "It stopped: the disk could not be read%s.",
                 detail);
        break;
    case STOP_DAMAGED:
        snprintf(e->stop_text, sizeof e->stop_text,
                 "It stopped: the file is damaged here and could not be read on%s.", detail);
        break;
    case STOP_DECODE:
        snprintf(e->stop_text, sizeof e->stop_text, "It stopped: the %s could not be decoded%s.",
                 what != NULL ? what : "file", detail);
        break;
    case STOP_NONE:
        return;
    }
    e->stop = why;
    pthread_cond_signal(&e->reader_cond);           /* the reader ends the reading */
}

/* Under the lock: a packet (or picture) a decoder failed on. Out of
 * memory stops at once; so does a run of DECODE_FAILS_MAX failures (a
 * good picture or sound resets *failing). */
static void decoder_failed(struct engine *e, int serial, int *failing, const char *what, int err)
{
    e->decode_errors++;
    if (err == AVERROR(ENOMEM))
        stop_early(e, serial, STOP_MEMORY, what, err);
    else if (++*failing >= DECODE_FAILS_MAX)
        stop_early(e, serial, STOP_DECODE, what, err);
}

enum engine_stop engine_stopped(struct engine *e, char *why, size_t size)
{
    pthread_mutex_lock(&e->lock);
    enum engine_stop stop = e->stop;
    if (size > 0)
        snprintf(why, size, "%s", stop != STOP_NONE ? e->stop_text : "");
    pthread_mutex_unlock(&e->lock);
    return stop;
}

/* ------------------------------------------------------------- decoders */

static AVCodecContext *open_decoder(AVStream *st, bool bitexact, char *why, size_t size)
{
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (codec == NULL) {
        snprintf(why, size, "no decoder for %s", avcodec_get_name(st->codecpar->codec_id));
        return NULL;
    }
    AVCodecContext *dec = avcodec_alloc_context3(codec);
    if (dec == NULL) {
        snprintf(why, size, "out of memory");
        return NULL;
    }
    int err = avcodec_parameters_to_context(dec, st->codecpar);
    if (err >= 0) {
        dec->pkt_timebase = st->time_base;
        dec->thread_count = 0;                      /* one per processor */
        dec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        if (bitexact)
            dec->flags |= AV_CODEC_FLAG_BITEXACT;
        err = avcodec_open2(dec, codec, NULL);
    }
    if (err < 0) {
        snprintf(why, size, "%s: %s", codec->name, av_err2str(err));
        avcodec_free_context(&dec);
        return NULL;
    }
    return dec;
}

/* -------------------------------------------------------------- the reader */

static bool queues_full(struct engine *e)
{
    if (e->vq.bytes + e->aq.bytes > QUEUE_BYTES_MAX)
        return true;
    bool video_enough = e->video_index < 0 || e->vq.count >= QUEUE_ENOUGH;
    bool audio_enough = e->audio_index < 0 || e->aq.count >= QUEUE_ENOUGH;
    return video_enough && audio_enough;
}

/* The subtitle decoder for the chosen track (the reader's own). */
struct reader_state {
    AVCodecContext *sdec;
    int             sdec_index;
};

static void reader_choose_subs(struct engine *e, struct reader_state *rs, int choice)
{
    if (rs->sdec_index == choice && (choice < 0 || rs->sdec != NULL)) {
        if (rs->sdec != NULL)
            avcodec_flush_buffers(rs->sdec);
        return;
    }
    avcodec_free_context(&rs->sdec);
    rs->sdec_index = choice;
    for (unsigned i = 0; i < e->fmt->nb_streams; i++)
        if (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE)
            e->fmt->streams[i]->discard = (int)i == choice ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    if (choice >= 0) {
        char why[128];
        rs->sdec = open_decoder(e->fmt->streams[choice], false, why, sizeof why);
    }
}

/* A decoded subtitle into the list (under the lock). */
/* A subtitle's times: false when it has none. `open`: it gave no end
 * (*end is then the packet's duration, or 4 s: what text gets). */
static bool subtitle_times(const AVSubtitle *sub, const AVPacket *pkt, AVRational tb,
                           double *start, double *end, bool *open)
{
    double base = sub->pts != AV_NOPTS_VALUE ? sub->pts / (double)AV_TIME_BASE
                                             : ts_seconds(pkt->pts, tb);
    if (isnan(base))
        return false;
    *start = base + sub->start_display_time / 1000.0;
    *end = base + sub->end_display_time / 1000.0;
    *open = sub->end_display_time == 0 || sub->end_display_time == UINT32_MAX ||
            *end <= *start;
    if (*open)
        *end = pkt->duration > 0 ? base + pkt->duration * av_q2d(tb) : *start + 4.0;
    return true;
}

static bool bitmap_codec(const AVCodecContext *c)
{
    return c->codec_id == AV_CODEC_ID_HDMV_PGS_SUBTITLE || c->codec_id == AV_CODEC_ID_DVD_SUBTITLE;
}

/* A decoded picture subtitle, kept (bitmap.c), outside the lock: the
 * copy is made here and put in the list under the lock. */
static void add_bitmap_subtitle(struct engine *e, const AVCodecContext *dec, const AVSubtitle *sub,
                                const AVPacket *pkt, AVRational tb, int serial)
{
    double start, end;
    bool open;
    if (!subtitle_times(sub, pkt, tb, &start, &end, &open))
        return;
    struct bitmap_sub b;
    if (bitmap_from_avsub(sub, dec->width, dec->height, e->width, e->height, start,
                          open ? NAN : end, &b) < 0)
        return;
    pthread_mutex_lock(&e->lock);
    if (serial == e->serial)
        bitmap_list_add(&e->bitmaps, &b);           /* takes it */
    pthread_mutex_unlock(&e->lock);
    bitmap_sub_free(&b);                            /* empty if it was taken */
}

static void add_subtitle(struct engine *e, const AVSubtitle *sub, const AVPacket *pkt,
                         AVRational tb)
{
    double start, end;
    bool open;
    if (!subtitle_times(sub, pkt, tb, &start, &end, &open))
        return;
    char text[VIDEO_TEXT_MAX] = "", part[VIDEO_TEXT_MAX];
    size_t used = 0;
    for (unsigned i = 0; i < sub->num_rects; i++) {
        const AVSubtitleRect *r = sub->rects[i];
        if (r->type == SUBTITLE_BITMAP)
            continue;                               /* add_bitmap_subtitle's */
        sub_plain_text(r->type == SUBTITLE_ASS ? r->ass : r->text, r->type == SUBTITLE_ASS, part,
                       sizeof part);
        size_t n = strlen(part);
        if (n == 0)
            continue;
        if (used > 0 && used + 1 < sizeof text)
            text[used++] = '\n';
        if (used + n >= sizeof text)
            n = sizeof text - 1 - used;
        memcpy(text + used, part, n);
        used += n;
        text[used] = '\0';
    }
    if (used == 0)
        return;
    /* Bounded: the oldest go first (they are long past). */
    if (e->subs.count >= VIDEO_SUBS_MAX) {
        size_t drop = VIDEO_SUBS_MAX / 4;
        for (size_t i = 0; i < drop; i++)
            free(e->subs.items[i].text);
        memmove(e->subs.items, e->subs.items + drop,
                (e->subs.count - drop) * sizeof *e->subs.items);
        e->subs.count -= drop;
    }
    sub_list_add(&e->subs, start, end, text);
}

/* MPEG transport and program streams (.ts, .m2ts, .mpg: the formats
 * whose clock may jump, AVFMT_TS_DISCONT) have no index. FFmpeg seeks
 * there by bytes, to a packet with about the right time but usually in
 * the middle of a group of pictures, and the decoder then shows nothing
 * until the next key frame - half a second late, or two, or (a seek to
 * the start that lands just after the first key frame) never. So there
 * the reader looks at what it landed on: if the first key frame comes
 * after the target, it starts earlier (1, 2, 4... seconds), and at the
 * start it goes to the file's first byte. The decoders drop what comes
 * before the target. Indexed formats land on a key frame by themselves. */
#define LANDING_PACKETS  1024           /* read this far for a key frame          */
#define LANDING_TRIES    5

/* The time of the first key frame of the video after a seek, or NAN. */
static double first_key_frame(struct engine *e)
{
    AVPacket *pkt = av_packet_alloc();
    double at = NAN;
    for (int n = 0; pkt != NULL && n < LANDING_PACKETS && isnan(at); n++) {
        if (av_read_frame(e->fmt, pkt) < 0)
            break;
        if (pkt->stream_index == e->video_index && (pkt->flags & AV_PKT_FLAG_KEY)) {
            AVRational tb = e->fmt->streams[pkt->stream_index]->time_base;
            at = ts_seconds(pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, tb);
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    return at;
}

/* One seek to `from` (absolute seconds): 0, or FFmpeg's error. The start
 * itself, when both timestamp seeks refuse it, is the first byte: FFmpeg
 * 9.1's FLV demuxer refuses a seek to 0 in a file whose first picture is
 * at 0 (its index starts after that picture; found with a Sorenson H.263
 * clip, K1164's tests), and Home would otherwise do nothing at all. */
static int seek_once(struct engine *e, double from, bool unindexed)
{
    if (unindexed && from <= e->start)
        return av_seek_frame(e->fmt, -1, 0, AVSEEK_FLAG_BYTE);     /* the first byte */
    int64_t ts = (int64_t)(from * AV_TIME_BASE);
    int err = avformat_seek_file(e->fmt, -1, INT64_MIN, ts, ts, 0);
    if (err < 0)                                    /* some demuxers only go this way */
        err = av_seek_frame(e->fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (err < 0 && from <= e->start && !(e->fmt->iformat->flags & AVFMT_NO_BYTE_SEEK))
        err = av_seek_frame(e->fmt, -1, 0, AVSEEK_FLAG_BYTE);
    return err;
}

/* A seek "near" a place (engine_seek_near: going on where a film was
 * stopped) starts at the keyframe at or before it, when the file's index
 * has one at most NEAR_BACK_MAX before: the first picture is then the
 * first one decoded, at once, instead of after decoding the whole way
 * from that keyframe to the exact place (seek_skim, video_main). A few
 * seconds before where the person stopped is also where people expect to
 * pick a film up again. Formats without an index (MPEG-TS) and keyframes
 * further back keep the exact place. */
#define NEAR_BACK_MAX 10.0

static double near_keyframe(struct engine *e, double target)
{
    if (e->video_index < 0 || (e->fmt->iformat->flags & AVFMT_TS_DISCONT))
        return target;
    AVStream *st = e->fmt->streams[e->video_index];
    if (st->time_base.num <= 0 || st->time_base.den <= 0)
        return target;
    int64_t ts = av_rescale_q((int64_t)(target * AV_TIME_BASE), AV_TIME_BASE_Q, st->time_base);
    const AVIndexEntry *ie = avformat_index_get_entry_from_timestamp(st, ts, AVSEEK_FLAG_BACKWARD);
    if (ie == NULL || !(ie->flags & AVINDEX_KEYFRAME))
        return target;
    double key = ts_seconds(ie->timestamp, st->time_base);
    /* the file's index is outside data: only a place just before is taken */
    if (!isfinite(key) || key > target || target - key > NEAR_BACK_MAX || key < e->start)
        return target;
    return key;
}

static void do_seek(struct engine *e, struct reader_state *rs, double target, int audio,
                    int sub, unsigned request, bool near)
{
    bool unindexed = (e->fmt->iformat->flags & AVFMT_TS_DISCONT) && e->video_index >= 0;
    double from = target > e->start ? target : e->start;
    if (e->fmt->pb != NULL)
        e->fmt->pb->error = 0;                      /* a disk error before: try again */
    int err = seek_once(e, from, unindexed);
    for (int tries = 0, back = 1; unindexed && err >= 0 && from > e->start &&
                                  tries < LANDING_TRIES; tries++, back *= 2) {
        double key = first_key_frame(e);
        if (!isnan(key) && key <= target + e->frame_duration / 2) {
            err = seek_once(e, from, unindexed);    /* good: back to it to read for real */
            break;
        }
        from = target - back > e->start ? target - back : e->start;
        err = seek_once(e, from, unindexed);
    }
    if (near && err >= 0)
        target = near_keyframe(e, target);
    reader_choose_subs(e, rs, sub);
    if (audio != e->audio_index) {
        for (unsigned i = 0; i < e->fmt->nb_streams; i++)
            if (e->fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
                e->fmt->streams[i]->discard = (int)i == audio ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
    pthread_mutex_lock(&e->lock);
    /* Done only now: until here the old state (its clock, its end) must
     * not be taken for the new one. A request that came meanwhile is
     * left pending, and the reader seeks again. */
    if (e->seek_requests == request)
        e->seek_pending = false;
    e->seek_failed = err < 0;
    e->serial++;
    queue_clear(&e->vq);
    queue_clear(&e->aq);
    pictures_clear(e);
    sub_list_clear(&e->subs);
    bitmap_list_clear(&e->bitmaps);
    e->audio_index = audio;
    e->sub_choice = sub;
    e->target = target;
    e->seek_decoded = 0;
    e->read_eof = e->video_eof = e->audio_eof = false;
    e->stop = STOP_NONE;                            /* it tries again from here */
    e->base_valid = false;
    e->mono = e->stream < 0 || audio < 0;
    e->mono_started = false;
    e->mono_media = target;
    e->mono_ns = uptime_ns();
    if (e->video_index >= 0)
        queue_put(&e->vq, PKT_FLUSH, NULL, e->serial, target, audio);
    if (audio >= 0)
        queue_put(&e->aq, PKT_FLUSH, NULL, e->serial, target, audio);
    pthread_mutex_unlock(&e->lock);
}

/* Under the lock: the reading is over - the end, or stopped early. Each
 * decoder gets an EOF and plays out what it has; when there is no memory
 * for the EOF, its end is marked at once. */
static void reader_end(struct engine *e, int serial, int audio)
{
    if (serial != e->serial)
        return;
    if (e->video_index >= 0 && !queue_put(&e->vq, PKT_EOF, NULL, serial, 0, audio))
        e->video_eof = true;
    if (audio >= 0 && !queue_put(&e->aq, PKT_EOF, NULL, serial, 0, audio))
        e->audio_eof = true;
    e->read_eof = true;
}

/* Why a read that failed for good stopped the film. */
static enum engine_stop read_failure(int err)
{
    if (err == AVERROR(ENOMEM))
        return STOP_MEMORY;
    /* The system's errors (EIO and the like) are small negative numbers;
     * FFmpeg's own (AVERROR_INVALIDDATA...) are four-letter tags. */
    if (err > -4096)
        return STOP_READ;
    return STOP_DAMAGED;
}

static void *reader_main(void *arg)
{
    struct engine *e = arg;
    struct reader_state rs = { .sdec = NULL, .sdec_index = SUB_OFF };
    AVPacket *pkt = av_packet_alloc();
    int errors = 0;
    long packets = 0;                               /* read: for the self-test's fault */
    bool eof = false;
    reader_choose_subs(e, &rs, e->sub_choice);
    for (;;) {
        pthread_mutex_lock(&e->lock);
        while (!e->abort && !e->seek_pending &&
               (eof || (queues_full(e) && e->stop == STOP_NONE)))
            pthread_cond_wait(&e->reader_cond, &e->lock);
        if (e->abort) {
            pthread_mutex_unlock(&e->lock);
            break;
        }
        if (e->seek_pending) {
            double target = e->seek_target;
            int audio = e->seek_audio, sub = e->seek_sub;
            unsigned request = e->seek_requests;
            bool near = e->seek_near;
            pthread_mutex_unlock(&e->lock);
            do_seek(e, &rs, target, audio, sub, request, near);
            eof = false;
            errors = 0;
            continue;
        }
        int serial = e->serial;
        int audio = e->audio_index;
        if (pkt == NULL)
            stop_early(e, serial, STOP_MEMORY, NULL, AVERROR(ENOMEM));
        if (e->stop != STOP_NONE) {                 /* stopped early: no more reading */
            reader_end(e, serial, audio);
            pthread_mutex_unlock(&e->lock);
            eof = true;
            continue;
        }
        pthread_mutex_unlock(&e->lock);

        bool fault = e->opt.fault != FAULT_NONE && packets >= e->opt.fault_after;
        int err = fault && e->opt.fault == FAULT_READ ? AVERROR(EIO) : av_read_frame(e->fmt, pkt);
        if (err == AVERROR(EAGAIN)) {
            nap_ms(5);
            continue;
        }
        if (err < 0) {
            /* The end - or a damaged stretch: av_read_frame skips what it
             * can by itself, so many errors in a row stop it, and say
             * why. The disk's own error (the file's buffer keeps it)
             * stops it at once. */
            AVIOContext *pb = e->fmt->pb;
            int io = pb != NULL && pb->error < 0 && pb->error != AVERROR_EOF ? pb->error : 0;
            bool end = io == 0 && (err == AVERROR_EOF || avio_feof(pb));
            if (!end && io == 0 && ++errors < READ_ERRORS_MAX)
                continue;
            pthread_mutex_lock(&e->lock);
            if (!end)
                stop_early(e, serial, read_failure(io < 0 ? io : err), NULL, io < 0 ? io : err);
            reader_end(e, serial, audio);
            pthread_mutex_unlock(&e->lock);
            eof = true;
            continue;
        }
        errors = 0;
        packets++;
        int index = pkt->stream_index;
        if (index == e->video_index || index == audio) {
            AVPacket *copy = fault && e->opt.fault == FAULT_MEMORY ? NULL : av_packet_alloc();
            pthread_mutex_lock(&e->lock);
            if (copy == NULL) {
                av_packet_unref(pkt);
                stop_early(e, serial, STOP_MEMORY, NULL, AVERROR(ENOMEM));
            } else {
                av_packet_move_ref(copy, pkt);
                if (serial != e->serial)
                    av_packet_free(&copy);
                else if (!queue_put(index == e->video_index ? &e->vq : &e->aq, PKT_DATA, copy,
                                    serial, 0, audio))
                    stop_early(e, serial, STOP_MEMORY, NULL, AVERROR(ENOMEM));
            }
            pthread_mutex_unlock(&e->lock);
        } else if (index == rs.sdec_index && rs.sdec != NULL) {
            AVSubtitle sub;
            int got = 0;
            if (avcodec_decode_subtitle2(rs.sdec, &sub, &got, pkt) >= 0 && got) {
                AVRational tb = e->fmt->streams[index]->time_base;
                if (bitmap_codec(rs.sdec)) {
                    add_bitmap_subtitle(e, rs.sdec, &sub, pkt, tb, serial);
                } else {
                    pthread_mutex_lock(&e->lock);
                    if (serial == e->serial)
                        add_subtitle(e, &sub, pkt, tb);
                    pthread_mutex_unlock(&e->lock);
                }
                avsubtitle_free(&sub);
            }
            av_packet_unref(pkt);
        } else {
            av_packet_unref(pkt);
        }
    }
    avcodec_free_context(&rs.sdec);
    av_packet_free(&pkt);
    return NULL;
}

/* ------------------------------------------------------------------ video */

/* A decoded picture into the queue: waits for room; false when it is no
 * longer wanted (a seek, or the end). Takes `frame`. */
static bool put_picture(struct engine *e, AVFrame *frame, double pts, double duration, int serial)
{
    pthread_mutex_lock(&e->lock);
    while (!e->abort && serial == e->serial && e->picture_count >= VIDEO_PICTURES_MAX)
        pthread_cond_wait(&e->picture_cond, &e->lock);
    bool wanted = !e->abort && serial == e->serial;
    if (wanted) {
        int at = (e->picture_first + e->picture_count) % VIDEO_PICTURES_MAX;
        e->pictures[at] = (struct picture){ frame, pts, duration, serial, false };
        e->picture_count++;
        e->decoded++;
    }
    pthread_mutex_unlock(&e->lock);
    if (!wanted)
        av_frame_free(&frame);
    return wanted;
}

/* Every picture the decoder has ready. */
static void receive_pictures(struct engine *e, AVCodecContext *dec, int serial, double target,
                             double *last_pts, int *failing)
{
    AVRational tb = e->fmt->streams[e->video_index]->time_base;
    for (;;) {
        AVFrame *frame = av_frame_alloc();
        if (frame == NULL) {
            pthread_mutex_lock(&e->lock);
            stop_early(e, serial, STOP_MEMORY, "video", AVERROR(ENOMEM));
            pthread_mutex_unlock(&e->lock);
            return;
        }
        int err = avcodec_receive_frame(dec, frame);
        if (err < 0) {
            av_frame_free(&frame);
            if (err != AVERROR(EAGAIN) && err != AVERROR_EOF) {
                pthread_mutex_lock(&e->lock);
                decoder_failed(e, serial, failing, "video", err);
                bool stop = e->stop != STOP_NONE;
                pthread_mutex_unlock(&e->lock);
                if (stop)
                    return;
                continue;                           /* a damaged picture: the next */
            }
            return;
        }
        *failing = 0;
        double duration = frame->duration > 0 ? frame->duration * av_q2d(tb)
                                              : e->frame_duration;
        double pts = ts_seconds(frame->best_effort_timestamp, tb);
        if (isnan(pts))
            pts = isnan(*last_pts) ? target : *last_pts + duration;
        *last_pts = pts;
        /* After a seek: decode forward from the keyframe, drop what ends
         * before the target. */
        if (pts + duration * 0.5 < target) {
            av_frame_free(&frame);
            pthread_mutex_lock(&e->lock);
            if (serial == e->serial)
                e->seek_decoded++;              /* decoded only to be dropped */
            pthread_mutex_unlock(&e->lock);
            continue;
        }
        if (!put_picture(e, frame, pts, duration, serial))
            return;
    }
}

/* How late (s) the picture at `pts` is against the clock the pictures
 * are picked by, now; NAN when that isn't known (paused, fast mode, after
 * a seek before the first pick, or no pick for half a second: the window
 * is not drawing, and nothing should be skipped for that). Under the lock. */
static double lateness(const struct engine *e, int serial, double pts)
{
    if (!e->due_valid || e->due_serial != serial || e->paused || isnan(pts))
        return NAN;
    uint64_t now = uptime_ns();
    if (now < e->due_ns)
        return e->due_clock - pts;
    if (now - e->due_ns > 500000000ull)
        return NAN;
    return e->due_clock + (double)(now - e->due_ns) / 1e9 * e->speed - pts;
}

/* THE LATE PICTURES. The sound is the clock and plays on whatever the
 * pictures do; engine_pick shows the picture due and drops those whose
 * time passed. But a decoder that fell behind (a stall: the disk, the
 * machine busy, a heavy scene) and then only just keeps up never catches
 * up: every picture arrives late by the same amount, and the reader keeps
 * the sound fed from the packet queue's slack (QUEUE_BYTES_MAX: seconds
 * of a film) - the picture stays behind the sound until a seek (the
 * owner, 28 December 2026: "I have to fast forward 10 seconds for them to
 * realign"). So, measured on each packet against the clock:
 *  - LATE_LIGHTEN behind: the decoder skips the pictures no other picture
 *    refers to (most B pictures) and the loop filter of the rest - the
 *    picture is coarser for a moment, the work about halved;
 *  - LATE_TO_KEY behind: the packets are passed over to the next keyframe
 *    (the picture holds; the decoder starts clean there, in step), if the
 *    film has keyframes at most KEY_GAP_MAX apart - one seen in this
 *    stretch and the gap between two measured; else lightening only;
 *  - within LATE_BACK, the full work again.
 * ffplay drops late pictures after decoding (which saves nothing of the
 * decoding) and mpv's "decoder+vo" frame dropping does the same as the
 * first step here; the keyframe skip is VLC's "hurry up" in spirit. */
struct video_state {
    int     serial;
    double  target, last_pts;
    int     failing;
    long    packets;                    /* for the self-test's fault              */
    bool    light;                      /* the decoder lightened                  */
    uint64_t light_ns;                  /* since when                             */
    bool    to_key;                     /* passing over packets to a keyframe     */
    double  skip_from;                  /* the first passed over's time            */
    double  key_pts, key_gap;           /* the last keyframe seen, and the gap
                                           between the last two (NAN: unknown)   */
    bool    skim;                       /* before the seek's target: the pictures
                                           nothing refers to are not decoded     */
};

/* THE WAY TO A SEEK'S TARGET. A seek lands on the keyframe before its
 * target, and every picture from there to the target is decoded only to
 * be dropped (receive_pictures) - up to a whole group of pictures, ten
 * seconds of film in most encodes, decoded at full work before the first
 * picture shows (the owner, 29 December 2026: a film opened where it was
 * stopped stayed black and silent for about 10 s, the processors busy).
 * The pictures no other picture refers to (most B pictures: half or more
 * of an encode's pictures) are never shown on that stretch, so they are
 * not decoded at all there: skip_frame is the decoder's per-packet
 * setting (frame threads copy it with each packet), set here from the
 * packet's own time. Reference pictures are decoded as always, so the
 * picture at the target is exactly what it would be. mpv does the same
 * ("hr-seek-framedrop"). Packets without a time are decoded in full. */
static void seek_skim(AVCodecContext *dec, struct video_state *vs, double pts, double duration)
{
    bool skim = !isnan(pts) && pts + duration < vs->target;
    if (skim == vs->skim)
        return;
    vs->skim = skim;
    if (!vs->light)                     /* (lightened: it skips them already) */
        dec->skip_frame = skim ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}

static void lighten(struct engine *e, AVCodecContext *dec, struct video_state *vs, bool light)
{
    if (light == vs->light)
        return;
    dec->skip_frame = light || vs->skim ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
    dec->skip_loop_filter = light ? AVDISCARD_ALL : AVDISCARD_DEFAULT;
    vs->light = light;
    uint64_t now = uptime_ns();
    if (light) {
        vs->light_ns = now;
    } else {
        pthread_mutex_lock(&e->lock);
        e->lightened += (double)(now - vs->light_ns) / 1e9;
        pthread_mutex_unlock(&e->lock);
    }
}

/* Whether to give the decoder this packet (false: passed over on the way
 * to a keyframe). The first keyframe after a pass starts the decoder
 * clean. */
static bool late_policy(struct engine *e, AVCodecContext *dec, struct video_state *vs,
                        const AVPacket *pkt)
{
    AVRational tb = e->fmt->streams[e->video_index]->time_base;
    bool key = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
    double pts = ts_seconds(pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, tb);
    if (key && !isnan(pts)) {
        if (!isnan(vs->key_pts) && pts > vs->key_pts)
            vs->key_gap = pts - vs->key_pts;
        vs->key_pts = pts;
    }
    if (vs->to_key) {
        /* No keyframe where one was due (a gap twice the measured one):
         * decode on (the picture mends at the next keyframe) rather than
         * hold it to the end. */
        bool overdue = !isnan(pts) && !isnan(vs->skip_from) &&
                       pts - vs->skip_from > 2 * vs->key_gap + 1;
        if (!key && !overdue) {
            pthread_mutex_lock(&e->lock);
            e->late_packets++;
            pthread_mutex_unlock(&e->lock);
            return false;
        }
        vs->to_key = false;
        if (key) {
            avcodec_flush_buffers(dec);     /* what is in flight is late too */
            vs->last_pts = NAN;             /* measured again from here */
        }
        return true;
    }
    /* Not while decoding forward from a seek's keyframe to its target:
     * those pictures are "late" by design, and are dropped anyway (and
     * the ones nothing refers to are not decoded: seek_skim). */
    seek_skim(dec, vs, pts, e->frame_duration);
    if (isnan(vs->last_pts) || vs->last_pts < vs->target)
        return true;
    pthread_mutex_lock(&e->lock);
    double late = lateness(e, vs->serial, vs->last_pts);
    pthread_mutex_unlock(&e->lock);
    if (isnan(late))
        return true;
    if (late > LATE_TO_KEY && !key && !isnan(vs->key_gap) && vs->key_gap <= KEY_GAP_MAX) {
        vs->to_key = true;
        vs->skip_from = pts;
        pthread_mutex_lock(&e->lock);
        e->key_skips++;
        e->late_packets++;
        pthread_mutex_unlock(&e->lock);
        lighten(e, dec, vs, true);
        return false;
    }
    if (late > LATE_LIGHTEN)
        lighten(e, dec, vs, true);
    else if (late < LATE_BACK)
        lighten(e, dec, vs, false);
    return true;
}

/* The self-test's slow decoder (FAULT_SLOW_VIDEO). */
static void slow_fault(struct engine *e, struct video_state *vs)
{
    if (e->opt.fault != FAULT_SLOW_VIDEO || vs->packets < e->opt.fault_after)
        return;
    if (vs->packets == e->opt.fault_after)
        nap_ms(SLOW_STALL_MS);
    else
        nap_ms((unsigned)(e->frame_duration * SLOW_COST * 1000));
}

static void *video_main(void *arg)
{
    struct engine *e = arg;
    AVCodecContext *dec = e->vdec;
    struct video_state vs = { .serial = -1, .last_pts = NAN, .key_pts = NAN, .key_gap = NAN };
    for (;;) {
        struct pkt_node *n = queue_get(e, &e->vq);
        if (n == NULL)
            break;
        if (n->kind == PKT_FLUSH) {
            avcodec_flush_buffers(dec);
            vs.serial = n->serial;
            vs.target = n->target;
            vs.last_pts = NAN;
            vs.failing = 0;
            vs.to_key = false;
            vs.key_pts = NAN;               /* the gap is the film's: kept */
            lighten(e, dec, &vs, false);
            vs.skim = false;
            dec->skip_frame = AVDISCARD_DEFAULT;
            node_free(n);
            continue;
        }
        if (n->serial != vs.serial) {               /* from before a seek */
            node_free(n);
            continue;
        }
        if (n->kind == PKT_EOF) {
            avcodec_send_packet(dec, NULL);
            receive_pictures(e, dec, vs.serial, vs.target, &vs.last_pts, &vs.failing);
            pthread_mutex_lock(&e->lock);
            if (vs.serial == e->serial)
                e->video_eof = true;
            pthread_mutex_unlock(&e->lock);
            node_free(n);
            continue;
        }
        if (!late_policy(e, dec, &vs, n->pkt)) {
            node_free(n);
            continue;
        }
        bool fault = e->opt.fault == FAULT_DECODE && vs.packets >= e->opt.fault_after;
        slow_fault(e, &vs);
        vs.packets++;
        for (;;) {
            int err = fault ? AVERROR_INVALIDDATA : avcodec_send_packet(dec, n->pkt);
            if (err == AVERROR(EAGAIN)) {
                receive_pictures(e, dec, vs.serial, vs.target, &vs.last_pts, &vs.failing);
                pthread_mutex_lock(&e->lock);
                bool stale = e->abort || vs.serial != e->serial;
                pthread_mutex_unlock(&e->lock);
                if (stale)
                    break;
                continue;
            }
            if (err < 0) {
                pthread_mutex_lock(&e->lock);
                decoder_failed(e, vs.serial, &vs.failing, "video", err);
                pthread_mutex_unlock(&e->lock);
            }
            break;
        }
        receive_pictures(e, dec, vs.serial, vs.target, &vs.last_pts, &vs.failing);
        node_free(n);
    }
    lighten(e, dec, &vs, false);
    return NULL;
}

/* ------------------------------------------------------------------ sound */

struct sound_state {
    AVCodecContext   *dec;
    int               index;
    struct SwrContext *swr;
    AVChannelLayout   in_layout;
    int               in_format, in_rate;
    uint8_t          *buffer;
    int               buffer_frames;
    int               serial;
    double            target;
    double            next_pts;             /* where the next sample is (NAN: unknown) */
    uint64_t          written;              /* stream frames written (from the flush's) */
    struct stretch    stretch;              /* in use since the speed first changed    */
    bool              stretching;           /* (until the next flush)                  */
    int16_t          *stretched;            /* its output, STRETCH_OUT frames           */
    int               failing;              /* packets failed in a row                 */
    long              packets;              /* decoded: for the self-test's fault      */
    struct eq_filter  eq;                   /* the equaliser's filters (equalizer.c)   */
    unsigned          eq_version;           /* the settings they were made from        */
    int               eq_serial;            /* the place they last ran at (a seek resets) */
};

/* The equaliser's filters, made again when the person changed it; their
 * state back to silence after a seek. */
static void eq_follow(struct engine *e, struct sound_state *ss)
{
    pthread_mutex_lock(&e->lock);
    bool changed = e->eq_version != ss->eq_version;
    struct eq_settings settings = e->eq;
    unsigned version = e->eq_version;
    pthread_mutex_unlock(&e->lock);
    if (changed) {
        eq_design(&ss->eq, &settings, VIDEO_RATE);
        ss->eq_version = version;
    }
    if (ss->eq_serial != ss->serial) {
        eq_reset(&ss->eq);
        ss->eq_serial = ss->serial;
    }
}

/* Write `frames` frames of s16 stereo to the stream; false when a seek
 * or the end made them unwanted. In fast mode the sound goes nowhere. */
static bool write_sound(struct engine *e, struct sound_state *ss, const int16_t *samples,
                        int frames, double pts, double speed)
{
    pthread_mutex_lock(&e->lock);
    bool wanted = !e->abort && ss->serial == e->serial;
    if (wanted && !e->base_valid) {
        e->base_valid = true;
        e->base_pts = pts;
        /* base_frames was set at the flush, as was ss->written. */
        e->anchors[0] = (struct speed_anchor){ e->base_frames, pts, speed };
        e->anchor_count = 1;
    } else if (wanted && e->anchors[e->anchor_count - 1].speed != speed &&
               e->anchor_count < SPEED_ANCHORS_MAX) {
        /* (sound_frame keeps the old speed while the list is full) */
        e->anchors[e->anchor_count++] = (struct speed_anchor){ ss->written, pts, speed };
    } else if (wanted && e->stream >= 0 && !e->opt.fast) {
        /* A jump in the sound's own times: packets lost or damaged (the
         * decoder skipped them), a gap in the file, a timestamp break.
         * The stream plays the next sound straight after the last, so the
         * clock - counted in frames from the anchor - would tell the time
         * of the sound that was NOT there, off by the gap until the next
         * seek, and every picture with it. The clock is put back on the
         * sound's own time from this frame on. */
        struct speed_anchor *last = &e->anchors[e->anchor_count - 1];
        double expect = speed_map(e->anchors, e->anchor_count, ss->written);
        if (fabs(pts - expect) > SOUND_JUMP) {
            if (last->frame == ss->written)
                last->pts = pts;
            else if (e->anchor_count < SPEED_ANCHORS_MAX)
                e->anchors[e->anchor_count++] = (struct speed_anchor){ ss->written, pts,
                                                                       last->speed };
            e->sound_jumps++;
        }
    }
    pthread_mutex_unlock(&e->lock);
    if (!wanted)
        return false;
    if (e->stream < 0 || e->opt.fast)
        return true;
    const uint8_t *p = (const uint8_t *)samples;
    size_t bytes = (size_t)frames * 4;
    while (bytes > 0) {
        size_t chunk = bytes < WRITE_CHUNK * 4 ? bytes : WRITE_CHUNK * 4;
        long taken = audio_stream_write(e->stream, p, chunk, 0);
        if (taken < 0)
            return false;                   /* the stream broke: the clock goes on */
        if (taken == 0) {
            nap_ms(8);                      /* full (or paused): later */
            pthread_mutex_lock(&e->lock);
            wanted = !e->abort && ss->serial == e->serial;
            pthread_mutex_unlock(&e->lock);
            if (!wanted)
                return false;
            continue;
        }
        p += taken;
        bytes -= (size_t)taken;
    }
    if (e->opt.fault != FAULT_NONE) {
        /* The self-test's record of what was written where (its own
         * measure of the time heard, beside the clock's). */
        pthread_mutex_lock(&e->lock);
        e->sound_log[e->sound_log_at % SOUND_LOG_MAX] =
            (struct sound_mark){ ss->written, pts, speed };
        e->sound_log_at++;
        pthread_mutex_unlock(&e->lock);
    }
    ss->written += (uint64_t)frames;
    return true;
}

/* The speed the next sound is made at: the one asked for, unless the
 * clock's anchors are full (a burst of key presses within the stream's
 * buffer): then the last one, until the clock has let go of some. */
static double sound_speed(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    double speed = e->speed;
    if (e->base_valid && e->anchor_count >= SPEED_ANCHORS_MAX)
        speed = e->anchors[e->anchor_count - 1].speed;
    pthread_mutex_unlock(&e->lock);
    return speed;
}

static void sound_frame(struct engine *e, struct sound_state *ss, AVFrame *frame)
{
    AVRational tb = e->fmt->streams[ss->index]->time_base;
    if (ss->swr == NULL || ss->in_format != frame->format || ss->in_rate != frame->sample_rate ||
        av_channel_layout_compare(&ss->in_layout, &frame->ch_layout) != 0) {
        swr_free(&ss->swr);
        av_channel_layout_uninit(&ss->in_layout);
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        int err = swr_alloc_set_opts2(&ss->swr, &stereo, AV_SAMPLE_FMT_S16, VIDEO_RATE,
                                      &frame->ch_layout, (enum AVSampleFormat)frame->format,
                                      frame->sample_rate, 0, NULL);
        if (err >= 0)
            err = swr_init(ss->swr);
        if (err < 0) {
            swr_free(&ss->swr);
            return;
        }
        ss->in_format = frame->format;
        ss->in_rate = frame->sample_rate;
        av_channel_layout_copy(&ss->in_layout, &frame->ch_layout);
    }
    double pts = ts_seconds(frame->best_effort_timestamp, tb);
    if (isnan(pts))
        pts = isnan(ss->next_pts) ? ss->target : ss->next_pts;
    double length = frame->sample_rate > 0 ? (double)frame->nb_samples / frame->sample_rate : 0;
    ss->next_pts = pts + length;
    if (pts + length <= ss->target)
        return;                             /* before the seek's target */
    /* A hostile file can claim any rate: 1 Hz would make every frame
     * hundreds of megabytes once resampled. Real sound is 1 kHz-768 kHz,
     * and one frame's output is bounded (about 22 s at 48 kHz). */
    if (frame->sample_rate < SOUND_RATE_MIN || frame->sample_rate > SOUND_RATE_MAX)
        return;
    int room = swr_get_out_samples(ss->swr, frame->nb_samples);
    if (room <= 0 || room > SOUND_FRAME_MAX)
        return;
    if (room > ss->buffer_frames) {
        av_freep(&ss->buffer);
        ss->buffer = av_malloc((size_t)room * 4);
        if (ss->buffer == NULL) {
            ss->buffer_frames = 0;
            return;
        }
        ss->buffer_frames = room;
    }
    uint8_t *out[1] = { ss->buffer };
    int got = swr_convert(ss->swr, out, room, (const uint8_t **)frame->extended_data,
                          frame->nb_samples);
    if (got <= 0)
        return;
    eq_follow(e, ss);
    eq_process(&ss->eq, (int16_t *)ss->buffer, got);
    const int16_t *samples = (const int16_t *)ss->buffer;
    /* Cut within the frame at the target. */
    if (pts < ss->target) {
        double skip_d = (ss->target - pts) * VIDEO_RATE;     /* compared first: */
        if (!(skip_d < got))                                /* no int overflow */
            return;
        int skip = (int)skip_d;
        samples += skip * 2;
        got -= skip;
        pts = ss->target;
    }
    double speed = sound_speed(e);
    if (!ss->stretching && speed == 1.0) {
        write_sound(e, ss, samples, got, pts, 1.0);
        return;
    }
    /* Another speed: from here to the next flush the sound goes through
     * the stretch (at 1.0 too, so a change back is seamless). */
    if (ss->stretched == NULL &&
        (ss->stretched = av_malloc((size_t)STRETCH_OUT * 4)) == NULL)
        return;                             /* no memory: this frame is not heard */
    if (!ss->stretching) {
        stretch_reset(&ss->stretch);
        ss->stretching = true;
    }
    if (stretch_push(&ss->stretch, samples, got, pts) < 0) {
        stretch_reset(&ss->stretch);        /* no memory: start again from the next */
        return;
    }
    for (;;) {
        double at = pts;
        int made = stretch_pull(&ss->stretch, speed, ss->stretched, STRETCH_OUT, &at);
        if (made == 0 || !write_sound(e, ss, ss->stretched, made, at, speed))
            return;
    }
}

static void receive_sound(struct engine *e, struct sound_state *ss, AVFrame *frame)
{
    for (;;) {
        int err = avcodec_receive_frame(ss->dec, frame);
        if (err == AVERROR(EAGAIN) || err == AVERROR_EOF)
            return;
        if (err < 0) {
            pthread_mutex_lock(&e->lock);
            decoder_failed(e, ss->serial, &ss->failing, "sound", err);
            bool stop = e->stop != STOP_NONE;
            pthread_mutex_unlock(&e->lock);
            if (stop)
                return;
            continue;
        }
        ss->failing = 0;
        sound_frame(e, ss, frame);
        av_frame_unref(frame);
        pthread_mutex_lock(&e->lock);
        bool stale = e->abort || ss->serial != e->serial;
        pthread_mutex_unlock(&e->lock);
        if (stale)
            return;
    }
}

static void *audio_main(void *arg)
{
    struct engine *e = arg;
    /* eq_version ~0: the filters are made at the first sound */
    struct sound_state ss = { .index = -1, .serial = -1, .next_pts = NAN,
                              .eq_version = ~0u, .eq_serial = -1 };
    AVFrame *frame = av_frame_alloc();
    for (;;) {
        struct pkt_node *n = queue_get(e, &e->aq);
        if (n == NULL)
            break;
        if (n->kind == PKT_FLUSH) {
            /* Sound from before the seek out of the stream at once, and
             * where the new sound starts on the stream's timeline. */
            uint64_t written = 0;
            if (e->stream >= 0 && !e->opt.fast) {
                struct audio_stream_status st;
                audio_stream_flush(e->stream, 0);
                if (audio_stream_status(e->stream, &st) == 0)
                    written = st.written_frames;
            }
            if (n->stream != ss.index) {            /* another track */
                avcodec_free_context(&ss.dec);
                swr_free(&ss.swr);
                ss.index = n->stream;
                char why[128];
                if (ss.index >= 0)
                    ss.dec = open_decoder(e->fmt->streams[ss.index], e->opt.bitexact, why,
                                          sizeof why);
            } else if (ss.dec != NULL) {
                avcodec_flush_buffers(ss.dec);
            }
            if (ss.swr != NULL)
                swr_init(ss.swr);                   /* forget buffered samples */
            ss.stretching = false;                  /* and stretched ones */
            ss.written = written;
            ss.serial = n->serial;
            ss.target = n->target;
            ss.next_pts = NAN;
            ss.failing = 0;
            pthread_mutex_lock(&e->lock);
            if (ss.serial == e->serial) {
                e->base_frames = written;
                if (ss.dec == NULL)                 /* no decoder: the clock is time */
                    e->mono = true;
            }
            pthread_mutex_unlock(&e->lock);
            node_free(n);
            continue;
        }
        if (n->serial != ss.serial || ss.dec == NULL) {
            node_free(n);
            continue;
        }
        if (frame == NULL && (frame = av_frame_alloc()) == NULL) {
            /* No memory to decode into: it stops (and the end is here). */
            pthread_mutex_lock(&e->lock);
            stop_early(e, ss.serial, STOP_MEMORY, "sound", AVERROR(ENOMEM));
            if (n->kind == PKT_EOF && ss.serial == e->serial)
                e->audio_eof = true;
            pthread_mutex_unlock(&e->lock);
            node_free(n);
            continue;
        }
        if (n->kind == PKT_EOF) {
            avcodec_send_packet(ss.dec, NULL);
            receive_sound(e, &ss, frame);
            pthread_mutex_lock(&e->lock);
            if (ss.serial == e->serial)
                e->audio_eof = true;
            pthread_mutex_unlock(&e->lock);
            node_free(n);
            continue;
        }
        bool fault = e->opt.fault == FAULT_DECODE && ss.packets >= e->opt.fault_after;
        if (e->opt.fault == FAULT_SOUND_GAP && ss.packets >= e->opt.fault_after &&
            ss.packets < e->opt.fault_after + SOUND_GAP_PACKETS) {
            ss.packets++;                           /* lost: never decoded */
            node_free(n);
            continue;
        }
        ss.packets++;
        for (;;) {
            int err = fault ? AVERROR_INVALIDDATA : avcodec_send_packet(ss.dec, n->pkt);
            if (err == AVERROR(EAGAIN)) {
                receive_sound(e, &ss, frame);
                continue;
            }
            if (err < 0) {
                pthread_mutex_lock(&e->lock);
                decoder_failed(e, ss.serial, &ss.failing, "sound", err);
                pthread_mutex_unlock(&e->lock);
            }
            break;
        }
        receive_sound(e, &ss, frame);
        node_free(n);
    }
    av_frame_free(&frame);
    avcodec_free_context(&ss.dec);
    swr_free(&ss.swr);
    av_channel_layout_uninit(&ss.in_layout);
    av_freep(&ss.buffer);
    av_freep(&ss.stretched);
    stretch_free(&ss.stretch);
    return NULL;
}

/* -------------------------------------------------------------- the clock */

double engine_clock(struct engine *e, uint64_t at_ns)
{
    pthread_mutex_lock(&e->lock);
    bool mono = e->mono, valid = e->base_valid, paused = e->paused;
    double speed = e->speed;
    double base_pts = e->base_pts, target = e->target;
    uint64_t base_frames = e->base_frames;
    bool audio_done = e->audio_eof;
    double mono_media = e->mono_media;
    uint64_t mono_ns = e->mono_ns;
    bool mono_started = e->mono_started;
    bool pending = e->seek_pending;
    double pending_target = e->seek_target;
    pthread_mutex_unlock(&e->lock);

    if (pending)
        return pending_target;                      /* where it is going */
    if (!mono && e->stream >= 0 && !e->opt.fast) {
        if (!valid)
            return target;                          /* no sound yet since the seek */
        uint64_t frames, now;
        struct audio_stream_status st;
        if (audio_stream_position(e->stream, &frames, &now, &st) == 0) {
            if ((st.flags & AUDIO_STREAM_FLAG_PLAYING) && at_ns > now)
                frames += (at_ns - now) * VIDEO_RATE / 1000000000ull;
            pthread_mutex_lock(&e->lock);
            double t = base_pts;
            if (e->base_valid && e->anchor_count > 0) {
                t = speed_map(e->anchors, e->anchor_count, frames);
                /* Anchors heard and passed are let go (the first stays). */
                int passed = 0;
                while (passed + 1 < e->anchor_count && e->anchors[passed + 1].frame <= frames)
                    passed++;
                if (passed > 0) {
                    memmove(e->anchors, e->anchors + passed,
                            (size_t)(e->anchor_count - passed) * sizeof e->anchors[0]);
                    e->anchor_count -= passed;
                }
            }
            pthread_mutex_unlock(&e->lock);
            (void)base_frames;
            if (t < base_pts)
                t = base_pts;
            if (audio_done && st.queued_frames == 0) {
                /* The sound has ended: the pictures go on by the clock. */
                pthread_mutex_lock(&e->lock);
                e->mono = true;
                e->mono_started = true;
                e->mono_media = t;
                e->mono_ns = uptime_ns();
                pthread_mutex_unlock(&e->lock);
            }
            return t;
        }
        return target;
    }
    if (!mono_started)
        return target;
    if (paused || at_ns < mono_ns)
        return mono_media;
    return mono_media + (double)(at_ns - mono_ns) / 1e9 * speed;
}

double engine_position(struct engine *e)
{
    double t = engine_clock(e, uptime_ns()) - e->start;
    if (t < 0)
        t = 0;
    if (e->duration > 0 && t > e->duration)
        t = e->duration;
    return t;
}

bool engine_waiting(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    bool waiting = e->seek_pending || (!e->mono && e->stream >= 0 && !e->base_valid);
    pthread_mutex_unlock(&e->lock);
    return waiting;
}

/* Under the lock: the monotonic clock starts at the first picture. */
static void mono_start(struct engine *e, double pts)
{
    if (e->mono && !e->mono_started) {
        e->mono_started = true;
        e->mono_media = pts;
        e->mono_ns = uptime_ns();
    }
}

bool engine_pick(struct engine *e, double clock, struct picture *cur)
{
    bool changed = false;
    pthread_mutex_lock(&e->lock);
    /* Where the pictures are due, for the video thread's late policy (a
     * paused player passes a clock far in the past: nothing is due). */
    e->due_valid = clock > -1e8 && !e->seek_pending;
    e->due_clock = clock;
    e->due_ns = uptime_ns();
    e->due_serial = e->serial;
    while (e->picture_count > 0) {
        struct picture *p = &e->pictures[e->picture_first];
        if (p->serial != e->serial) {
            struct picture old;
            picture_pop(e, &old);
            picture_release(&old);
            continue;
        }
        bool first = cur->frame == NULL || cur->serial != e->serial;
        if (!first && p->pts > clock + 0.002)
            break;
        if (cur->frame != NULL && !cur->shown && !first)
            e->dropped++;                           /* its moment passed unseen */
        picture_release(cur);
        picture_pop(e, cur);
        mono_start(e, cur->pts);
        changed = true;
        if (first)
            clock = cur->pts > clock ? cur->pts : clock;
    }
    pthread_mutex_unlock(&e->lock);
    return changed;
}

bool engine_take(struct engine *e, struct picture *cur)
{
    bool got = false;
    pthread_mutex_lock(&e->lock);
    while (e->picture_count > 0 && !got) {
        struct picture *p = &e->pictures[e->picture_first];
        bool current = p->serial == e->serial;
        if (current)
            picture_release(cur);
        struct picture old;
        picture_pop(e, current ? cur : &old);
        if (!current)
            picture_release(&old);
        got = current;
    }
    pthread_mutex_unlock(&e->lock);
    return got;
}

bool engine_ended(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    bool video_done = e->video_index < 0 || (e->video_eof && e->picture_count == 0);
    bool audio_done = e->audio_index < 0 || e->audio_eof || e->mono;
    bool pending = e->seek_pending;
    pthread_mutex_unlock(&e->lock);
    if (pending || !video_done || !audio_done)
        return false;
    if (e->audio_index >= 0 && e->stream >= 0 && !e->opt.fast) {
        struct audio_stream_status st;
        if (audio_stream_status(e->stream, &st) == 0 && st.queued_frames > 0)
            return false;                           /* still to be heard */
    }
    return true;
}

/* -------------------------------------------------------------- controls */

static void request_seek(struct engine *e, double absolute, int audio, int sub, bool near)
{
    pthread_mutex_lock(&e->lock);
    e->seek_pending = true;
    e->seek_near = near;
    e->seek_requests++;
    e->stop = STOP_NONE;                            /* the seek tries again */
    e->seek_target = absolute;
    e->seek_audio = audio;
    e->seek_sub = sub;
    pthread_cond_signal(&e->reader_cond);
    pthread_mutex_unlock(&e->lock);
}

static void seek_to_position(struct engine *e, double position, bool near)
{
    if (!(position >= 0))
        position = 0;                               /* and NaN */
    if (position > SEEK_MAX_SECONDS)                /* the length unknown: a typed */
        position = SEEK_MAX_SECONDS;                /* 1e300 must not overflow ts */
    if (e->duration > 0 && position > e->duration)
        position = e->duration;
    pthread_mutex_lock(&e->lock);
    int audio = e->seek_pending ? e->seek_audio : e->audio_index;
    int sub = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    request_seek(e, e->start + position, audio, sub, near);
}

void engine_seek(struct engine *e, double position)
{
    seek_to_position(e, position, false);
}

void engine_seek_near(struct engine *e, double position)
{
    seek_to_position(e, position, true);
}

void engine_pause(struct engine *e, bool paused)
{
    if (e->stream >= 0 && !e->opt.fast)
        audio_stream_pause(e->stream, paused);
    pthread_mutex_lock(&e->lock);
    if (paused != e->paused) {
        uint64_t now = uptime_ns();
        if (paused && e->mono_started && now > e->mono_ns)
            e->mono_media += (double)(now - e->mono_ns) / 1e9 * e->speed;
        e->mono_ns = now;
        e->paused = paused;
        e->due_valid = false;
    }
    pthread_mutex_unlock(&e->lock);
}

void engine_speed(struct engine *e, double speed)
{
    if (!(speed >= STRETCH_SPEED_MIN))              /* NaN too */
        speed = STRETCH_SPEED_MIN;
    if (speed > STRETCH_SPEED_MAX)
        speed = STRETCH_SPEED_MAX;
    pthread_mutex_lock(&e->lock);
    /* The monotonic clock goes on from where it is, at the new speed. */
    uint64_t now = uptime_ns();
    if (!e->paused && e->mono_started && now > e->mono_ns)
        e->mono_media += (double)(now - e->mono_ns) / 1e9 * e->speed;
    e->mono_ns = now;
    e->speed = speed;
    pthread_mutex_unlock(&e->lock);
}

void engine_volume(struct engine *e, unsigned volume, bool muted)
{
    e->opt.volume = volume;
    e->opt.muted = muted;
    if (e->stream >= 0)
        audio_stream_volume(e->stream, volume, muted);
}

void engine_equalizer(struct engine *e, const struct eq_settings *s)
{
    pthread_mutex_lock(&e->lock);
    e->eq = *s;
    eq_clamp(&e->eq);
    e->eq_version++;
    if (e->eq_version == ~0u)           /* never the sound thread's "not made" */
        e->eq_version = 0;
    pthread_mutex_unlock(&e->lock);
}

static const char *track_label(const struct track *tracks, int count, int index)
{
    for (int i = 0; i < count; i++)
        if (tracks[i].index == index)
            return tracks[i].label;
    return "";
}

void engine_next_audio(struct engine *e, char *out, size_t size)
{
    if (e->audio_count < 2) {
        snprintf(out, size, e->audio_count == 0 ? "No sound tracks" : "Sound: %s (the only one)",
                 e->audio_count ? e->audio_tracks[0].label : "");
        return;
    }
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_audio : e->audio_index;
    int sub = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    int at = 0;
    for (int i = 0; i < e->audio_count; i++)
        if (e->audio_tracks[i].index == now)
            at = i;
    int next = e->audio_tracks[(at + 1) % e->audio_count].index;
    request_seek(e, e->start + engine_position(e), next, sub, false);
    snprintf(out, size, "Sound: %s", track_label(e->audio_tracks, e->audio_count, next));
}

const char *engine_sub_label(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    if (now == SUB_OFF)
        return "off";
    if (now == SUB_EXTERNAL)
        return "the .srt file beside the video";
    return track_label(e->sub_tracks, e->sub_count, now);
}

void engine_choose_subtitle(struct engine *e, int choice)
{
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_sub : e->sub_choice;
    int audio = e->seek_pending ? e->seek_audio : e->audio_index;
    bool file_track = choice >= 0 || now >= 0;
    if (!file_track)
        e->sub_choice = choice;             /* off <-> external: nothing to read again */
    pthread_mutex_unlock(&e->lock);
    if (file_track)                         /* read the file's track from here again */
        request_seek(e, e->start + engine_position(e), audio, choice, false);
}

bool engine_choose_audio(struct engine *e, int index)
{
    bool known = false;
    for (int i = 0; i < e->audio_count; i++)
        if (e->audio_tracks[i].index == index)
            known = true;
    if (!known)
        return false;
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_audio : e->audio_index;
    int sub = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    if (now != index)
        request_seek(e, e->start + engine_position(e), index, sub, false);
    return true;
}

int engine_audio_now(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_audio : e->audio_index;
    pthread_mutex_unlock(&e->lock);
    return now;
}

int engine_sub_now(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    return now;
}

void engine_set_srt(struct engine *e, struct sub_list *l, bool latin1)
{
    pthread_mutex_lock(&e->lock);
    struct sub_list old = e->external;
    e->external = *l;
    e->external_latin1 = latin1;
    pthread_mutex_unlock(&e->lock);
    memset(l, 0, sizeof *l);                        /* the engine's now */
    sub_list_clear(&old);
    engine_choose_subtitle(e, SUB_EXTERNAL);
}

int engine_chapter_at(const struct engine *e, double position)
{
    int at = -1;
    for (int i = 0; i < e->chapter_count; i++)
        if (e->chapters[i].start <= position + 0.001)
            at = i;
    return at;
}

void engine_next_subtitle(struct engine *e, char *out, size_t size)
{
    /* The order: the file's tracks, the .srt beside it, off. */
    int choices[VIDEO_TRACKS_MAX + 2], count = 0;
    for (int i = 0; i < e->sub_count; i++)
        choices[count++] = e->sub_tracks[i].index;
    if (e->external.count > 0)
        choices[count++] = SUB_EXTERNAL;
    choices[count++] = SUB_OFF;
    if (count == 1) {
        snprintf(out, size, "No subtitles");
        return;
    }
    pthread_mutex_lock(&e->lock);
    int now = e->seek_pending ? e->seek_sub : e->sub_choice;
    pthread_mutex_unlock(&e->lock);
    int at = count - 1;
    for (int i = 0; i < count; i++)
        if (choices[i] == now)
            at = i;
    engine_choose_subtitle(e, choices[(at + 1) % count]);
    snprintf(out, size, "Subtitles: %s", engine_sub_label(e));
}

size_t engine_subtitle(struct engine *e, double t, char *out, size_t size)
{
    size_t n = 0;
    pthread_mutex_lock(&e->lock);
    if (e->sub_choice == SUB_EXTERNAL)
        n = sub_list_text_at(&e->external, t - e->start, out, size);
    else if (e->sub_choice >= 0)
        n = sub_list_text_at(&e->subs, t, out, size);
    else if (size > 0)
        out[0] = '\0';
    pthread_mutex_unlock(&e->lock);
    return n;
}

uint64_t engine_bitmap_subtitle(struct engine *e, double t, uint64_t have, struct bitmap_sub *out)
{
    uint64_t id = 0;
    pthread_mutex_lock(&e->lock);
    const struct bitmap_sub *b = e->sub_choice >= 0 ? bitmap_list_at(&e->bitmaps, t) : NULL;
    if (b != NULL) {
        id = b->id;
        if (id != have && bitmap_sub_copy(out, b) < 0)
            id = 0;                                 /* no memory: not shown this time */
    }
    pthread_mutex_unlock(&e->lock);
    return id;
}

/* ---------------------------------------------------------- open, close */

static void describe_track(AVStream *st, int number, char *out, size_t size)
{
    const AVDictionaryEntry *lang = av_dict_get(st->metadata, "language", NULL, 0);
    const AVDictionaryEntry *title = av_dict_get(st->metadata, "title", NULL, 0);
    const AVCodecParameters *par = st->codecpar;
    const char *channels = "";
    if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
        int ch = par->ch_layout.nb_channels;
        channels = ch == 1 ? " mono" : ch == 2 ? " stereo" : ch == 6 ? " 5.1" : ch == 8 ? " 7.1"
                 : " surround";
    }
    /* "2: Commentary (eng), aac stereo", "1: eng, subrip", "1: ac3 5.1" */
    size_t n = (size_t)snprintf(out, size, "%d: ", number);
    if (title != NULL && n < size)
        n += (size_t)snprintf(out + n, size - n, "%s%s%s%s, ", title->value, lang ? " (" : "",
                              lang ? lang->value : "", lang ? ")" : "");
    else if (lang != NULL && n < size)
        n += (size_t)snprintf(out + n, size - n, "%s, ", lang->value);
    if (n < size)
        snprintf(out + n, size - n, "%s%s", avcodec_get_name(par->codec_id), channels);
    video_text_fix(out, false);             /* the file's title and language */
}

static bool text_subtitles(enum AVCodecID id)
{
    const AVCodecDescriptor *d = avcodec_descriptor_get(id);
    return d != NULL && (d->props & AV_CODEC_PROP_TEXT_SUB);
}

static int start_thread(pthread_t *t, void *(*fn)(void *), void *arg, size_t stack)
{
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    int err = pthread_create(t, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    return err;
}

int engine_open(struct engine *e, const char *path, const struct engine_options *opt,
                bool paused, char *error, size_t error_size)
{
    memset(e, 0, sizeof *e);
    e->stream = -1;
    e->video_index = -1;
    e->audio_index = -1;
    e->sub_choice = SUB_OFF;
    e->opt = *opt;
    e->eq = opt->eq;
    eq_clamp(&e->eq);
    e->speed = 1.0;
    if (opt->speed > 0 && opt->speed != 1.0)
        e->speed = opt->speed < STRETCH_SPEED_MIN ? STRETCH_SPEED_MIN
                 : opt->speed > STRETCH_SPEED_MAX ? STRETCH_SPEED_MAX : opt->speed;
    snprintf(e->path, sizeof e->path, "%s", path);
    pthread_mutex_init(&e->lock, NULL);
    pthread_cond_init(&e->reader_cond, NULL);
    pthread_cond_init(&e->picture_cond, NULL);
    queue_init(&e->vq);
    queue_init(&e->aq);

    int err = avformat_open_input(&e->fmt, path, NULL, NULL);
    if (err < 0) {
        /* A container removed on purpose (RealMedia, raw H.261: K1164) is
         * named with the rule, not called unknown. */
        const char *removed = err == AVERROR_INVALIDDATA ? av_removed_file(path) : NULL;
        if (removed != NULL)
            snprintf(error, error_size, "%s.", removed);
        else
            snprintf(error, error_size, err == AVERROR(ENOENT) ? "The file is not there."
                     : err == AVERROR_INVALIDDATA ? "This is not a video or sound file the player knows."
                     : "The file can't be opened: %s.", av_err2str(err));
        engine_close(e);
        return -1;
    }
    err = avformat_find_stream_info(e->fmt, NULL);
    if (err < 0) {
        snprintf(error, error_size, "The file can't be read: %s.", av_err2str(err));
        engine_close(e);
        return -1;
    }
    e->start = e->fmt->start_time != AV_NOPTS_VALUE ? e->fmt->start_time / (double)AV_TIME_BASE
                                                    : 0;
    e->duration = e->fmt->duration > 0 ? e->fmt->duration / (double)AV_TIME_BASE : 0;

    /* The picture: the best video stream that is not a cover. */
    char why[160] = "";
    for (unsigned i = 0; i < e->fmt->nb_streams; i++)
        e->fmt->streams[i]->discard = AVDISCARD_ALL;
    int v = av_find_best_stream(e->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (v >= 0 && !(e->fmt->streams[v]->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        AVStream *st = e->fmt->streams[v];
        snprintf(e->video_codec, sizeof e->video_codec, "%s",
                 avcodec_get_name(st->codecpar->codec_id));
        /* A film whose picture is in a format removed on purpose (Indeo,
         * Cinepak, Sorenson ...: K1164) is refused, saying which format
         * and why - not played as sound alone. */
        const char *removed = avcodec_find_decoder(st->codecpar->codec_id) == NULL
                              ? av_removed_codec(st->codecpar->codec_id) : NULL;
        if (removed != NULL) {
            snprintf(error, error_size, "%s.", removed);
            engine_close(e);
            return -1;
        }
        e->vdec = open_decoder(st, opt->bitexact, why, sizeof why);
        if (e->vdec != NULL) {
            e->video_index = v;
            st->discard = AVDISCARD_DEFAULT;
            e->width = st->codecpar->width;
            e->height = st->codecpar->height;
            e->sar = av_guess_sample_aspect_ratio(e->fmt, st, NULL);
            AVRational rate = av_guess_frame_rate(e->fmt, st, NULL);
            e->frame_duration = rate.num > 0 && rate.den > 0 ? av_q2d(av_inv_q(rate)) : 1 / 25.0;
        } else {
            e->video_missing = true;
        }
    }
    /* What the person sees in Properties. */
    if (e->fmt->iformat != NULL && e->fmt->iformat->long_name != NULL)
        snprintf(e->container, sizeof e->container, "%s", e->fmt->iformat->long_name);
    else if (e->fmt->iformat != NULL && e->fmt->iformat->name != NULL)
        snprintf(e->container, sizeof e->container, "%s", e->fmt->iformat->name);
    e->bit_rate = e->fmt->bit_rate > 0 ? e->fmt->bit_rate : 0;
    if (e->video_index >= 0) {
        AVStream *st = e->fmt->streams[e->video_index];
        AVRational rate = av_guess_frame_rate(e->fmt, st, NULL);
        e->frame_rate = rate.num > 0 && rate.den > 0 ? av_q2d(rate) : 0;
        const char *pf = av_get_pix_fmt_name((enum AVPixelFormat)st->codecpar->format);
        snprintf(e->pixel_format, sizeof e->pixel_format, "%s", pf != NULL ? pf : "");
        /* A phone holds its picture sideways and says how to turn it. */
        const AVPacketSideData *sd = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                             st->codecpar->nb_coded_side_data,
                                                             AV_PKT_DATA_DISPLAYMATRIX);
        if (sd != NULL && sd->size >= 9 * sizeof(int32_t)) {
            double turn = -av_display_rotation_get((const int32_t *)sd->data);
            if (isfinite(turn)) {
                long q = lrint(turn / 90.0) % 4;    /* to the nearest quarter */
                e->rotation = (int)((q + 4) % 4) * 90;
            }
        }
    }
    /* The chapters, in order and inside the file (a file's own list is
     * input like any other: bounded, nonsense times left out). */
    for (unsigned i = 0; i < e->fmt->nb_chapters && e->chapter_count < VIDEO_CHAPTERS_MAX; i++) {
        const AVChapter *c = e->fmt->chapters[i];
        if (c == NULL || c->time_base.num <= 0 || c->time_base.den <= 0)
            continue;
        double at = c->start * av_q2d(c->time_base) - e->start;
        if (!isfinite(at) || at < 0)
            at = 0;
        if (e->duration > 0 && at >= e->duration)
            continue;
        if (e->chapter_count > 0 && at <= e->chapters[e->chapter_count - 1].start)
            continue;                   /* out of order or a repeat */
        struct chapter *ch = &e->chapters[e->chapter_count++];
        ch->start = at;
        const AVDictionaryEntry *t = av_dict_get(c->metadata, "title", NULL, 0);
        if (t != NULL && t->value != NULL && t->value[0] != '\0') {
            snprintf(ch->title, sizeof ch->title, "%s", t->value);
            video_text_fix(ch->title, false);   /* controls, bad UTF-8, the cut */
        } else {
            snprintf(ch->title, sizeof ch->title, "Chapter %d", e->chapter_count);
        }
    }

    /* The sound tracks we can decode, and the text subtitle tracks. */
    for (unsigned i = 0; i < e->fmt->nb_streams; i++) {
        AVStream *st = e->fmt->streams[i];
        enum AVMediaType type = st->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_AUDIO && e->audio_count < VIDEO_TRACKS_MAX &&
            avcodec_find_decoder(st->codecpar->codec_id) != NULL) {
            struct track *t = &e->audio_tracks[e->audio_count++];
            t->index = (int)i;
            describe_track(st, e->audio_count, t->label, sizeof t->label);
        } else if (type == AVMEDIA_TYPE_AUDIO && e->audio_codec[0] == '\0') {
            snprintf(e->audio_codec, sizeof e->audio_codec, "%s",
                     avcodec_get_name(st->codecpar->codec_id));
            e->audio_removed = av_removed_codec(st->codecpar->codec_id);
        } else if (type == AVMEDIA_TYPE_SUBTITLE && e->sub_count < VIDEO_TRACKS_MAX &&
                   avcodec_find_decoder(st->codecpar->codec_id) != NULL) {
            struct track *t = &e->sub_tracks[e->sub_count++];
            t->index = (int)i;
            describe_track(st, e->sub_count, t->label, sizeof t->label);
            if (!text_subtitles(st->codecpar->codec_id))
                strncat(t->label, " (pictures)", sizeof t->label - strlen(t->label) - 1);
        }
    }
    if (!opt->no_audio && e->audio_count > 0) {
        int a = av_find_best_stream(e->fmt, AVMEDIA_TYPE_AUDIO, -1, e->video_index, NULL, 0);
        e->audio_index = a >= 0 && avcodec_find_decoder(e->fmt->streams[a]->codecpar->codec_id)
                         ? a : e->audio_tracks[0].index;
        e->fmt->streams[e->audio_index]->discard = AVDISCARD_DEFAULT;
        snprintf(e->audio_codec, sizeof e->audio_codec, "%s",
                 avcodec_get_name(e->fmt->streams[e->audio_index]->codecpar->codec_id));
        const AVCodecParameters *cp = e->fmt->streams[e->audio_index]->codecpar;
        e->audio_rate = cp->sample_rate > 0 ? cp->sample_rate : 0;
        e->audio_channels = cp->ch_layout.nb_channels > 0 ? cp->ch_layout.nb_channels : 0;
    }
    if (e->video_index < 0 && e->audio_index < 0) {
        if (e->video_missing)
            snprintf(error, error_size, "The video can't be played: %s.", why);
        else if (e->audio_removed != NULL && !opt->no_audio)
            snprintf(error, error_size, "%s.", e->audio_removed);
        else if (e->audio_codec[0] && !opt->no_audio)
            snprintf(error, error_size, "The sound can't be played: no decoder for %s.",
                     e->audio_codec);
        else
            snprintf(error, error_size, "There is no video or sound in this file.");
        engine_close(e);
        return -1;
    }

    /* Subtitles: the .srt beside the file first; else a track marked
     * default or forced; else none (S chooses). */
    char srt[1024];
    if (sub_sidecar_path(path, srt, sizeof srt) &&
        sub_load_srt(&e->external, srt, &e->external_latin1) > 0)
        e->sub_choice = SUB_EXTERNAL;
    else
        for (int i = 0; i < e->sub_count; i++) {
            AVStream *st = e->fmt->streams[e->sub_tracks[i].index];
            if (st->disposition & (AV_DISPOSITION_DEFAULT | AV_DISPOSITION_FORCED)) {
                e->sub_choice = e->sub_tracks[i].index;
                break;
            }
        }

    /* The sound stream: 48 kHz stereo; the clock. */
    if (e->audio_index >= 0 && !opt->fast) {
        struct audio_stream_config config = {
            .format = AUDIO_FORMAT_S16, .channels = 2, .rate = VIDEO_RATE,
            .buffer_ms = VIDEO_STREAM_MS, .volume = opt->volume > 100 ? 100 : opt->volume,
            .flags = (opt->muted ? AUDIO_STREAM_START_MUTED : 0) |
                     (paused ? AUDIO_STREAM_START_PAUSED : 0),
        };
        e->stream = audio_stream_open(&config);     /* < 0: the clock is time alone */
    }
    e->paused = paused;
    e->mono = e->stream < 0 || e->audio_index < 0;
    e->target = e->start;
    e->mono_media = e->start;

    /* Each decoder gets a FLUSH first: where to start, and (sound) which
     * track. */
    if (e->video_index >= 0)
        queue_put(&e->vq, PKT_FLUSH, NULL, 0, e->start, e->audio_index);
    if (e->audio_index >= 0)
        queue_put(&e->aq, PKT_FLUSH, NULL, 0, e->start, e->audio_index);
    if (start_thread(&e->reader, reader_main, e, 2u << 20) == 0)
        e->started_reader = true;
    if (e->video_index >= 0 && start_thread(&e->video_thread, video_main, e, DECODER_STACK) == 0)
        e->started_video = true;
    if (e->audio_index >= 0 && start_thread(&e->audio_thread, audio_main, e, DECODER_STACK) == 0)
        e->started_audio = true;
    if (!e->started_reader || (e->video_index >= 0 && !e->started_video) ||
        (e->audio_index >= 0 && !e->started_audio)) {
        snprintf(error, error_size, "The player could not start its threads.");
        engine_close(e);
        return -1;
    }
    return 0;
}

void engine_close(struct engine *e)
{
    pthread_mutex_lock(&e->lock);
    e->abort = true;
    pthread_cond_broadcast(&e->reader_cond);
    pthread_cond_broadcast(&e->picture_cond);
    pthread_cond_broadcast(&e->vq.cond);
    pthread_cond_broadcast(&e->aq.cond);
    pthread_mutex_unlock(&e->lock);
    if (e->started_reader)
        pthread_join(e->reader, NULL);
    if (e->started_video)
        pthread_join(e->video_thread, NULL);
    if (e->started_audio)
        pthread_join(e->audio_thread, NULL);
    queue_clear(&e->vq);
    queue_clear(&e->aq);
    pictures_clear(e);
    sub_list_clear(&e->subs);
    bitmap_list_free(&e->bitmaps);
    sub_list_clear(&e->external);
    if (e->stream >= 0)
        handle_close(e->stream);
    e->stream = -1;
    avcodec_free_context(&e->vdec);
    avformat_close_input(&e->fmt);
    pthread_cond_destroy(&e->vq.cond);
    pthread_cond_destroy(&e->aq.cond);
    pthread_cond_destroy(&e->reader_cond);
    pthread_cond_destroy(&e->picture_cond);
    pthread_mutex_destroy(&e->lock);
    e->started_reader = e->started_video = e->started_audio = false;
}
