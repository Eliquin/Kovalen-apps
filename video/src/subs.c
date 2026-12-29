/*
 * subs.c - subtitles as plain text: what the file's text tracks say
 * (FFmpeg decodes SRT, ASS/SSA, WebVTT and mov_text into ASS "Dialogue"
 * lines) and an external .srt beside the video, with the styling taken
 * out - the player draws every line the same way: white, outlined,
 * bottom centre (view.c).
 *
 * ENCODINGS: an .srt is read as UTF-8 when it is valid UTF-8 (a
 * byte-order mark is skipped), else as Latin-1 (ISO 8859-1, each byte
 * its own character) - Western files that are not UTF-8 are nearly
 * always that or Windows-1252, whose extra characters (curly quotes,
 * the euro) show as close neighbours. Tracks inside a file are UTF-8 by
 * their formats' rules.
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "video.h"

#define SRT_MAX_BYTES (8u << 20)        /* a subtitle file larger than this is not one */

/* --------------------------------------------------------------- the list */

void sub_list_clear(struct sub_list *l)
{
    for (size_t i = 0; i < l->count; i++)
        free(l->items[i].text);
    free(l->items);
    memset(l, 0, sizeof *l);
}

/* Room for one more; false when there is none. */
static bool sub_list_room(struct sub_list *l)
{
    if (l->count < l->capacity)
        return true;
    if (l->capacity > SIZE_MAX / 2 / sizeof *l->items)
        return false;
    size_t capacity = l->capacity ? l->capacity * 2 : 64;
    struct subtitle *items = realloc(l->items, capacity * sizeof *items);
    if (items == NULL)
        return false;
    l->items = items;
    l->capacity = capacity;
    return true;
}

/* At the end, unsorted (sub_parse_srt sorts once when it is done). */
static bool sub_list_append(struct sub_list *l, double start, double end, const char *text)
{
    if (text == NULL || text[0] == '\0' || !(end > start) || !sub_list_room(l))
        return false;
    char *copy = strdup(text);
    if (copy == NULL)
        return false;
    l->items[l->count] = (struct subtitle){ start, end, copy, l->count };
    l->count++;
    if (end - start > l->longest)
        l->longest = end - start;
    return true;
}

static int by_start(const void *x, const void *y)
{
    const struct subtitle *a = x, *b = y;
    if (a->start != b->start)
        return a->start < b->start ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

bool sub_list_add(struct sub_list *l, double start, double end, const char *text)
{
    if (text == NULL || text[0] == '\0' || !(end > start))
        return false;
    if (!sub_list_room(l))
        return false;
    char *copy = strdup(text);
    if (copy == NULL)
        return false;
    /* Kept in order of start (a film's own track, VIDEO_SUBS_MAX at most
     * and nearly always in order: this only looks back past the few that
     * don't). */
    size_t at = l->count;
    while (at > 0 && l->items[at - 1].start > start)
        at--;
    memmove(&l->items[at + 1], &l->items[at], (l->count - at) * sizeof *l->items);
    l->items[at] = (struct subtitle){ start, end, copy, l->count };
    l->count++;
    if (end - start > l->longest)
        l->longest = end - start;
    return true;
}

size_t sub_list_text_at(const struct sub_list *l, double t, char *out, size_t size)
{
    size_t used = 0;
    if (size == 0)
        return 0;
    out[0] = '\0';
    /* the first that starts after t, by a binary search */
    size_t lo = 0, hi = l->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (l->items[mid].start <= t)
            lo = mid + 1;
        else
            hi = mid;
    }
    /* back from there over those that may still be on (started no more
     * than `longest` ago), a bounded number, then shown in order */
    size_t first = lo;
    while (first > 0 && lo - first < SUBS_SHOWN_LOOKBACK &&
           l->items[first - 1].start >= t - l->longest)
        first--;
    for (size_t i = first; i < lo; i++) {
        const struct subtitle *s = &l->items[i];
        if (t >= s->end)
            continue;
        size_t n = strlen(s->text);
        if (used > 0 && used + 1 < size)
            out[used++] = '\n';
        if (used + n >= size)
            n = size - 1 - used;
        memcpy(out + used, s->text, n);
        used += n;
        out[used] = '\0';
    }
    video_text_fix(out, true);                      /* the cut at `size` */
    return strlen(out);
}

/* ------------------------------------------------------------- encodings */

/* The length of the well-formed UTF-8 character at p (at most `left`
 * bytes there), or 0 when it isn't one: overlong forms (C0, C1, E0 80-9F,
 * F0 80-8F), surrogates (ED A0-BF) and code points past U+10FFFF (F4 90+,
 * F5-FF) are not (RFC 3629). */
static size_t utf8_char(const unsigned char *p, size_t left)
{
    unsigned c = p[0];
    if (c < 0x80)
        return 1;
    size_t more;
    unsigned lo = 0x80, hi = 0xBF;              /* the second byte's range */
    if (c >= 0xC2 && c <= 0xDF)
        more = 1;
    else if (c >= 0xE0 && c <= 0xEF) {
        more = 2;
        if (c == 0xE0)
            lo = 0xA0;
        else if (c == 0xED)
            hi = 0x9F;
    } else if (c >= 0xF0 && c <= 0xF4) {
        more = 3;
        if (c == 0xF0)
            lo = 0x90;
        else if (c == 0xF4)
            hi = 0x8F;
    } else
        return 0;
    if (left < more + 1 || p[1] < lo || p[1] > hi)
        return 0;
    for (size_t i = 2; i <= more; i++)
        if ((p[i] & 0xC0) != 0x80)
            return 0;
    return more + 1;
}

bool sub_utf8_valid(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n;) {
        size_t len = utf8_char(p + i, n - i);
        if (len == 0)
            return false;
        i += len;
    }
    return true;
}

void video_text_fix(char *s, bool keep_newlines)
{
    unsigned char *p = (unsigned char *)s;
    size_t n = strlen(s);
    for (size_t i = 0; i < n;) {
        if (p[i] < 0x20 || p[i] == 0x7F) {
            if (!(keep_newlines && p[i] == '\n'))
                p[i] = ' ';
            i++;
            continue;
        }
        size_t len = utf8_char(p + i, n - i);
        if (len > 0) {
            i += len;
            continue;
        }
        /* a character cut off at the end (a limit cut it): dropped;
         * anything else not UTF-8: a '?' each byte */
        bool cut_at_end = p[i] >= 0xC2 && p[i] <= 0xF4 && n - i < 4;
        for (size_t k = i + 1; cut_at_end && k < n; k++)
            if ((p[k] & 0xC0) != 0x80)
                cut_at_end = false;
        if (cut_at_end) {
            p[i] = '\0';
            return;
        }
        p[i++] = '?';
    }
}

/* Latin-1 to UTF-8: a new string (each byte >= 0x80 becomes two). */
static char *latin1_to_utf8(const char *s, size_t n)
{
    char *out = malloc(n * 2 + 1);
    if (out == NULL)
        return NULL;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            out[o++] = (char)c;
        } else {
            out[o++] = (char)(0xC0 | c >> 6);
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[o] = '\0';
    return out;
}

char *sub_latin1_to_utf8(const char *s, size_t n)
{
    return latin1_to_utf8(s, n);
}

/* ---------------------------------------------------------- the styling */

/* Append text, taking out <tags> (SRT's <i>, <font color=...>) and
 * {overrides} ({\an8}, {\i1}); ASS's \N and \n are new lines, \h a space.
 * Leading and trailing blanks of each line, and empty lines, go. */
static void clean_text(const char *in, size_t n, bool ass_escapes, char *out, size_t size)
{
    size_t o = 0;
    if (size == 0)
        return;
    for (size_t i = 0; i < n && o + 1 < size; i++) {
        char c = in[i];
        if (c == '{') {
            const char *close = memchr(in + i, '}', n - i);
            if (close != NULL) {
                i = (size_t)(close - in);
                continue;
            }
        }
        if (c == '<') {
            /* Only things that look like tags: <i>, </i>, <b>, <u>, <font ...>, <c.x>. */
            const char *close = memchr(in + i, '>', n - i);
            if (close != NULL && close - (in + i) < 64 &&
                (in[i + 1] == '/' || (in[i + 1] >= 'a' && in[i + 1] <= 'z') ||
                 (in[i + 1] >= 'A' && in[i + 1] <= 'Z'))) {
                i = (size_t)(close - in);
                continue;
            }
        }
        if (ass_escapes && c == '\\' && i + 1 < n) {
            char next = in[i + 1];
            if (next == 'N' || next == 'n') {
                out[o++] = '\n';
                i++;
                continue;
            }
            if (next == 'h') {
                out[o++] = ' ';
                i++;
                continue;
            }
        }
        if (c == '\r')
            continue;
        out[o++] = c == '\t' ? ' ' : c;
    }
    out[o] = '\0';
    /* Tidy the lines: trim each, drop empty ones. */
    size_t w = 0;
    const char *line = out;
    while (*line != '\0') {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        const char *a = line, *b = line + len;
        while (a < b && (*a == ' '))
            a++;
        while (b > a && (b[-1] == ' '))
            b--;
        if (b > a) {
            if (w > 0)
                out[w++] = '\n';
            memmove(out + w, a, (size_t)(b - a));
            w += (size_t)(b - a);
        }
        line = end ? end + 1 : line + len;
    }
    out[w] = '\0';
    video_text_fix(out, true);                  /* the cut at `size`, controls */
}

void sub_plain_text(const char *ass, bool is_ass, char *out, size_t size)
{
    if (size == 0)
        return;
    out[0] = '\0';
    if (ass == NULL)
        return;
    const char *text = ass;
    if (is_ass) {
        /* "ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text":
         * the text is after the eighth comma (it may hold commas itself).
         * An old-style "Dialogue: ..." line has one field fewer and the
         * prefix; both are handled. */
        int fields = 8;
        if (strncmp(text, "Dialogue:", 9) == 0) {
            text += 9;
            fields = 9;
        }
        for (int i = 0; i < fields && text != NULL; i++) {
            text = strchr(text, ',');
            if (text != NULL)
                text++;
        }
        if (text == NULL)
            return;
    }
    clean_text(text, strlen(text), true, out, size);
}

/* ------------------------------------------------------- a typed time */

double video_parse_time(const char *t)
{
    double parts[3] = { 0 };
    int count = 0;
    const char *c = t;
    while (*c == ' ')
        c++;
    if (*c == '\0')
        return -1;
    while (*c) {
        if (count == 3)
            return -1;
        char *end;
        double v = strtod(c, &end);
        if (end == c || !isfinite(v) || v < 0)
            return -1;
        parts[count++] = v;
        c = end;
        while (*c == ' ')
            c++;
        if (*c == ':')
            c++;
        else if (*c == 's' && c[1] == '\0')
            c++;
        else if (*c != '\0')
            return -1;
    }
    double s = 0;
    for (int i = 0; i < count; i++)
        s = s * 60 + parts[i];
    return isfinite(s) ? s : -1;            /* "1e308:0" is no time */
}

/* ------------------------------------------------------------------ SRT */

/* "00:01:02,345" (or with '.') to seconds; false if it isn't one. */
/* Up to `most` decimal digits into *out; false when there are none or
 * more (sscanf's %u is undefined past UINT_MAX: a file could say
 * 99999999999:00:00). */
static bool srt_number(const char **p, unsigned most, unsigned *out)
{
    const char *q = *p;
    unsigned v = 0, digits = 0;
    while (*q >= '0' && *q <= '9') {
        if (++digits > most)
            return false;
        v = v * 10 + (unsigned)(*q++ - '0');
    }
    if (digits == 0)
        return false;
    *out = v;
    *p = q;
    return true;
}

static bool srt_time(const char **p, double *out)
{
    unsigned h, m, s, ms = 0;
    const char *q = *p;
    /* hours: up to 6 digits (over 100 years of film); minutes, seconds: 2 */
    if (!srt_number(&q, 6, &h) || *q++ != ':' || !srt_number(&q, 2, &m) || *q++ != ':' ||
        !srt_number(&q, 2, &s))
        return false;
    if (*q == ',' || *q == '.') {
        q++;
        unsigned frac = 0, digits = 0;
        while (*q >= '0' && *q <= '9' && digits < 9) {
            frac = frac * 10 + (unsigned)(*q++ - '0');
            digits++;
        }
        while (digits < 3) {
            frac *= 10;
            digits++;
        }
        while (digits > 3) {
            frac /= 10;
            digits--;
        }
        ms = frac;
    }
    if (m > 59 || s > 59)
        return false;
    *out = h * 3600.0 + m * 60.0 + s + ms / 1000.0;
    *p = q;
    return true;
}

long sub_parse_srt(struct sub_list *l, const char *data, size_t size, bool *latin1)
{
    char *owned = NULL;
    if (size >= 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0) {
        data += 3;
        size -= 3;
    }
    bool is_latin1 = !sub_utf8_valid(data, size);
    if (latin1 != NULL)
        *latin1 = is_latin1;
    owned = is_latin1 ? latin1_to_utf8(data, size) : malloc(size + 1);
    if (owned == NULL)
        return -1;
    if (!is_latin1) {
        memcpy(owned, data, size);
        owned[size] = '\0';
    }
    long added = 0;
    char *text = malloc(VIDEO_TEXT_MAX * 2);
    char *clean = malloc(VIDEO_TEXT_MAX);
    if (text == NULL || clean == NULL) {
        free(owned);
        free(text);
        free(clean);
        return -1;
    }
    /* Line by line: a cue is a line with "-->", then text up to an empty
     * line (the number line before it, if any, is ignored). */
    char *p = owned;
    while (*p != '\0') {
        char *eol = strchr(p, '\n');
        char *next = eol ? eol + 1 : p + strlen(p);
        if (eol)
            *eol = '\0';
        char *arrow = strstr(p, "-->");
        double start, end;
        const char *a = p;
        while (*a == ' ')
            a++;
        const char *b = arrow ? arrow + 3 : NULL;
        while (b && *b == ' ')
            b++;
        if (arrow != NULL && srt_time(&a, &start) && srt_time(&b, &end)) {
            size_t used = 0;
            p = next;
            while (*p != '\0') {
                eol = strchr(p, '\n');
                next = eol ? eol + 1 : p + strlen(p);
                if (eol)
                    *eol = '\0';
                size_t len = strlen(p);
                if (len > 0 && p[len - 1] == '\r')
                    p[--len] = '\0';
                if (len == 0) {
                    p = next;
                    break;
                }
                if (used > 0 && used + 1 < VIDEO_TEXT_MAX * 2)
                    text[used++] = '\n';
                if (used + len >= VIDEO_TEXT_MAX * 2)
                    len = VIDEO_TEXT_MAX * 2 - 1 - used;
                memcpy(text + used, p, len);
                used += len;
                p = next;
            }
            text[used] = '\0';
            clean_text(text, used, false, clean, VIDEO_TEXT_MAX);
            if (l->count < SRT_CUES_MAX && sub_list_append(l, start, end, clean))
                added++;
            continue;
        }
        p = next;
    }
    free(text);
    free(clean);
    free(owned);
    /* sorted once (a file's cues out of order would otherwise cost a
     * move each: O(n^2)); stable by the file's order */
    if (l->count > 1)
        qsort(l->items, l->count, sizeof *l->items, by_start);
    return added;
}

/* ------------------------------------------------------- ASS / SSA files */

/* An ASS time, "H:MM:SS.cc" (hours any length up to 5 digits). */
static bool ass_time(const char *s, size_t n, double *out)
{
    unsigned h = 0, m = 0, sec = 0, cs = 0, digits = 0;
    size_t i = 0;
    while (i < n && s[i] == ' ')
        i++;
    for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
        if (++digits > 5)
            return false;
        else
            h = h * 10 + (unsigned)(s[i] - '0');
    if (digits == 0 || i >= n || s[i++] != ':')
        return false;
    if (i + 2 > n || s[i] < '0' || s[i] > '5' || s[i + 1] < '0' || s[i + 1] > '9')
        return false;
    m = (unsigned)(s[i] - '0') * 10 + (unsigned)(s[i + 1] - '0');
    i += 2;
    if (i >= n || s[i++] != ':')
        return false;
    if (i + 2 > n || s[i] < '0' || s[i] > '5' || s[i + 1] < '0' || s[i + 1] > '9')
        return false;
    sec = (unsigned)(s[i] - '0') * 10 + (unsigned)(s[i + 1] - '0');
    i += 2;
    if (i < n && (s[i] == '.' || s[i] == ',')) {
        i++;
        unsigned scale = 100;
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) {
            if (scale >= 1)                 /* hundredths; more digits are dropped */
                cs += (unsigned)(s[i] - '0') * scale / 10;
            scale /= 10;
        }
    }
    while (i < n && s[i] == ' ')
        i++;
    if (i != n)
        return false;
    *out = h * 3600.0 + m * 60.0 + sec + cs / 100.0;
    return true;
}

/* The field of `line` at `index` (comma separated; the last, `last`,
 * takes the rest, commas and all). */
static bool ass_field(const char *line, size_t n, int index, bool last, const char **out,
                      size_t *out_n)
{
    size_t at = 0;
    for (int f = 0; f < index; f++) {
        const char *comma = memchr(line + at, ',', n - at);
        if (comma == NULL)
            return false;
        at = (size_t)(comma - line) + 1;
    }
    const char *comma = last ? NULL : memchr(line + at, ',', n - at);
    *out = line + at;
    *out_n = comma ? (size_t)(comma - (line + at)) : n - at;
    return true;
}

static bool starts_with_word(const char *line, size_t n, const char *word)
{
    size_t w = strlen(word);
    return n >= w && strncasecmp(line, word, w) == 0;
}

long sub_parse_ass(struct sub_list *l, const char *data, size_t size, bool *latin1)
{
    if (size >= 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0) {
        data += 3;
        size -= 3;
    }
    bool is_latin1 = !sub_utf8_valid(data, size);
    if (latin1 != NULL)
        *latin1 = is_latin1;
    char *owned = is_latin1 ? latin1_to_utf8(data, size) : NULL;
    if (is_latin1) {
        if (owned == NULL)
            return -1;
        data = owned;
        size = strlen(owned);
    }
    char *clean = malloc(VIDEO_TEXT_MAX);
    if (clean == NULL) {
        free(owned);
        return -1;
    }
    /* The [Events] Format line names the fields; without one, ASS's own
     * (SSA's has Marked where ASS has Layer: the same places). */
    int start_at = 1, end_at = 2, text_at = 9;
    bool events = false;
    long added = 0;
    size_t at = 0;
    while (at < size) {
        const char *line = data + at;
        const char *nl = memchr(line, '\n', size - at);
        size_t n = nl ? (size_t)(nl - line) : size - at;
        at += n + (nl ? 1 : 0);
        if (n > 0 && line[n - 1] == '\r')
            n--;
        if (n > 0 && line[0] == '[') {
            events = starts_with_word(line, n, "[Events]");
            continue;
        }
        if (!events)
            continue;
        if (starts_with_word(line, n, "Format:")) {
            int f = 0, s_at = -1, e_at = -1, t_at = -1;
            size_t i = 7;
            while (i <= n && f < 32) {
                const char *comma = memchr(line + i, ',', n - i);
                size_t len = comma ? (size_t)(comma - (line + i)) : n - i;
                const char *name = line + i;
                while (len > 0 && *name == ' ') {
                    name++;
                    len--;
                }
                while (len > 0 && name[len - 1] == ' ')
                    len--;
                if (len == 5 && strncasecmp(name, "Start", 5) == 0)
                    s_at = f;
                else if (len == 3 && strncasecmp(name, "End", 3) == 0)
                    e_at = f;
                else if (len == 4 && strncasecmp(name, "Text", 4) == 0)
                    t_at = f;
                f++;
                if (comma == NULL)
                    break;
                i = (size_t)(comma - line) + 1;
            }
            /* Text is the last field by the format's rule; else ignored */
            if (s_at >= 0 && e_at >= 0 && t_at == f - 1) {
                start_at = s_at;
                end_at = e_at;
                text_at = t_at;
            }
            continue;
        }
        if (!starts_with_word(line, n, "Dialogue:"))
            continue;                       /* Comment:, Style: and the rest */
        const char *body = line + 9;
        size_t bn = n - 9;
        const char *f;
        size_t fn;
        double start, end;
        if (!ass_field(body, bn, start_at, false, &f, &fn) || !ass_time(f, fn, &start) ||
            !ass_field(body, bn, end_at, false, &f, &fn) || !ass_time(f, fn, &end) ||
            !ass_field(body, bn, text_at, true, &f, &fn))
            continue;
        if (fn >= VIDEO_TEXT_MAX * 4)
            fn = VIDEO_TEXT_MAX * 4;        /* clean_text cuts at VIDEO_TEXT_MAX anyway */
        clean_text(f, fn, true, clean, VIDEO_TEXT_MAX);
        if (clean[0] != '\0' && end > start && l->count < SRT_CUES_MAX &&
            sub_list_append(l, start, end, clean))
            added++;
    }
    free(clean);
    free(owned);
    if (l->count > 1)
        qsort(l->items, l->count, sizeof *l->items, by_start);
    return added;
}

bool sub_is_ass(const char *data, size_t size)
{
    size_t look = size < 4096 ? size : 4096;
    for (size_t i = 0; i + 13 <= look; i++)
        if (data[i] == '[' && (strncasecmp(data + i, "[Script Info]", 13) == 0 ||
                               strncasecmp(data + i, "[Events]", 8) == 0))
            return true;
    return false;
}

long sub_parse_file(struct sub_list *l, const char *data, size_t size, bool *latin1)
{
    return sub_is_ass(data, size) ? sub_parse_ass(l, data, size, latin1)
                                  : sub_parse_srt(l, data, size, latin1);
}

long sub_load_srt(struct sub_list *l, const char *path, bool *latin1)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return -1;
    char *data = NULL;
    size_t size = 0, cap = 0;
    for (;;) {
        if (size == cap) {
            cap = cap ? cap * 2 : 64 * 1024;
            if (cap > SRT_MAX_BYTES) {
                free(data);
                fclose(f);
                return -1;
            }
            char *bigger = realloc(data, cap);
            if (bigger == NULL) {
                free(data);
                fclose(f);
                return -1;
            }
            data = bigger;
        }
        size_t got = fread(data + size, 1, cap - size, f);
        if (got == 0)
            break;
        size += got;
    }
    fclose(f);
    long n = sub_parse_srt(l, data != NULL ? data : "", size, latin1);
    free(data);
    return n;
}

bool sub_sidecar_path(const char *video, char *out, size_t size)
{
    const char *slash = strrchr(video, '/');
    const char *dot = strrchr(video, '.');
    size_t stem = dot != NULL && (slash == NULL || dot > slash + 1) ? (size_t)(dot - video)
                                                                  : strlen(video);
    if (stem + 5 > size)
        return false;
    memcpy(out, video, stem);
    memcpy(out + stem, ".srt", 5);
    return strcmp(out, video) != 0;
}
