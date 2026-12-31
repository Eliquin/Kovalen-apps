/*
 * playlist.c - the playlist: the folder's videos, or the person's own.
 *
 * Opening a file lists the other videos in its folder (by their endings,
 * the chooser's types), so Next and Previous (PgDn, PgUp, the buttons)
 * and the list at the side play the folder like a series. The list is
 * read on a kui task (player.c), never on the UI thread: a folder of
 * thousands on a slow USB stick must not hold the window. It is bounded
 * (PLAYLIST_MAX entries; names under PLAYLIST_NAME_MAX bytes and paths
 * under PLAYLIST_PATH_MAX; longer ones are left out, as are names with
 * control characters or bad UTF-8: they could not be shown or opened
 * safely by name).
 *
 * The person can make the list their own (player.c): add files and
 * folders, take entries out, move them, load and save .m3u / .m3u8
 * playlists (local files only: a URL in one is counted and left out,
 * never fetched). An .m3u is outside data: any bytes, read whole up to
 * M3U_MAX, each line checked (fuzzed: video/fuzz/fuzz_text.c target 6).
 *
 * The folder's order is the one people expect from Files and from
 * Windows' Explorer: letters without regard to case, and runs of digits
 * by their value, so "Episode 2" comes before "Episode 10".
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <strings.h>

#include "video.h"
#include "ui.h"

/* Every container the player's FFmpeg reads (Kovalen's user/musl/
 * ffmpeg.mk): Matroska, MP4/QuickTime (3GP too), AVI (DivX), MPEG-TS,
 * MPEG-PS (DVD's .vob), raw MPEG video, Ogg, FLV and ASF (Windows Media).
 * RealMedia (.rm, .rmvb) is not among them: Kovalen removed its decoders
 * for security (K1164), and opening one says so. chooser_types() offers
 * the common ones of these (the chooser's request holds 63 bytes of
 * them). */
static const char *const endings[] = { "mkv", "mp4", "m4v", "mov", "3gp", "3g2", "avi", "divx",
                                       "webm", "ts", "m2ts", "mts", "mpg", "mpeg", "vob", "m2v",
                                       "ogv", "flv", "asf", "wmv" };

bool video_name(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot == name)
        return false;
    for (size_t i = 0; i < sizeof endings / sizeof endings[0]; i++)
        if (strcasecmp(dot + 1, endings[i]) == 0)
            return true;
    return false;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int natural_compare(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            /* two numbers: skip their leading zeros, then the longer is
             * larger, then the first digit that differs decides */
            while (*a == '0' && a[1] >= '0' && a[1] <= '9')
                a++;
            while (*b == '0' && b[1] >= '0' && b[1] <= '9')
                b++;
            size_t la = 0, lb = 0;
            while (a[la] >= '0' && a[la] <= '9')
                la++;
            while (b[lb] >= '0' && b[lb] <= '9')
                lb++;
            if (la != lb)
                return la < lb ? -1 : 1;
            int d = strncmp(a, b, la);
            if (d != 0)
                return d;
            a += la;
            b += lb;
            continue;
        }
        int ca = lower((unsigned char)*a), cb = lower((unsigned char)*b);
        if (ca != cb)
            return ca < cb ? -1 : 1;
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

const char *playlist_name(const struct playlist *p, size_t i)
{
    const char *path = p->paths[i];
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int compare_paths(const void *x, const void *y)
{
    const char *a = strrchr((const char *)x, '/'), *b = strrchr((const char *)y, '/');
    a = a ? a + 1 : (const char *)x;
    b = b ? b + 1 : (const char *)y;
    int d = natural_compare(a, b);
    return d != 0 ? d : strcmp(a, b);
}

static bool name_usable(const char *name, size_t length)
{
    if (length == 0 || length >= PLAYLIST_NAME_MAX || name[0] == '.')
        return false;                   /* hidden files, too long to keep */
    for (size_t i = 0; i < length; i++)
        if ((unsigned char)name[i] < 0x20 || name[i] == 0x7F)
            return false;
    return sub_utf8_valid(name, length);
}

/* A whole path that can be kept and shown: starts with /, fits, no
 * control characters, valid UTF-8, and a file name after the last /. */
static bool path_usable(const char *path, size_t length)
{
    if (length < 2 || length >= PLAYLIST_PATH_MAX || path[0] != '/' || path[length - 1] == '/')
        return false;
    for (size_t i = 0; i < length; i++)
        if ((unsigned char)path[i] < 0x20 || path[i] == 0x7F)
            return false;
    return sub_utf8_valid(path, length);
}

void playlist_free(struct playlist *p)
{
    free(p->paths);
    memset(p, 0, sizeof *p);
}

bool playlist_own(const struct playlist *p)
{
    return p->folder[0] == '\0';
}

/* Room for one more: -ENOSPC at PLAYLIST_MAX, -ENOMEM. */
static int grow(struct playlist *p)
{
    if (p->count == PLAYLIST_MAX)
        return -ENOSPC;
    if (p->count < p->capacity)
        return 0;
    size_t more = p->capacity ? p->capacity * 2 : 32;
    if (more > PLAYLIST_MAX)
        more = PLAYLIST_MAX;
    void *grown = realloc(p->paths, more * sizeof *p->paths);
    if (grown == NULL)
        return -ENOMEM;
    p->paths = grown;
    p->capacity = more;
    return 0;
}

int playlist_read(const char *folder, struct playlist *out)
{
    playlist_free(out);
    size_t fl = strlen(folder);
    if (fl == 0 || fl >= sizeof out->folder || folder[0] != '/')
        return -ENAMETOOLONG;
    bool root = strcmp(folder, "/") == 0;
    DIR *d = opendir(folder);
    if (d == NULL)
        return errno != 0 ? -errno : -EIO;
    int err = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t length = strlen(de->d_name);
        if (de->d_type == DT_DIR || !name_usable(de->d_name, length) || !video_name(de->d_name))
            continue;
        if (fl + 1 + length >= PLAYLIST_PATH_MAX)
            continue;                   /* its whole path can't be kept */
        int g = grow(out);
        if (g == -ENOSPC) {
            out->truncated = true;
            break;
        }
        if (g < 0) {
            err = g;
            break;
        }
        snprintf(out->paths[out->count++], PLAYLIST_PATH_MAX, "%s%s%s", folder,
                 root ? "" : "/", de->d_name);
    }
    closedir(d);
    if (err < 0) {
        playlist_free(out);
        return err;
    }
    memcpy(out->folder, folder, fl + 1);
    if (out->count > 1)
        qsort(out->paths, out->count, sizeof *out->paths, compare_paths);
    return 0;
}

long playlist_find(const struct playlist *p, const char *path)
{
    for (size_t i = 0; i < p->count; i++)
        if (strcmp(p->paths[i], path) == 0)
            return (long)i;
    return -1;
}

int playlist_add(struct playlist *p, const char *path)
{
    size_t length = strlen(path);
    if (length >= PLAYLIST_PATH_MAX)
        return -ENAMETOOLONG;
    if (!path_usable(path, length))
        return -EINVAL;
    int g = grow(p);
    if (g < 0)
        return g;
    memcpy(p->paths[p->count++], path, length + 1);
    p->folder[0] = '\0';
    return 0;
}

int playlist_remove(struct playlist *p, size_t i)
{
    if (i >= p->count)
        return -EINVAL;
    memmove(p->paths[i], p->paths[i + 1], (p->count - i - 1) * sizeof *p->paths);
    p->count--;
    p->folder[0] = '\0';
    return 0;
}

int playlist_move(struct playlist *p, size_t from, size_t to)
{
    if (from >= p->count || to >= p->count)
        return -EINVAL;
    if (from == to)
        return 0;
    char keep[PLAYLIST_PATH_MAX];
    memcpy(keep, p->paths[from], sizeof keep);
    if (from < to)
        memmove(p->paths[from], p->paths[from + 1], (to - from) * sizeof *p->paths);
    else
        memmove(p->paths[to + 1], p->paths[to], (from - to) * sizeof *p->paths);
    memcpy(p->paths[to], keep, sizeof keep);
    p->folder[0] = '\0';
    return 0;
}

/* --------------------------------------------------------------- .m3u */

static int hex_value(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* One entry's line (no line end, not a comment) to a whole path in out:
 * true, or false with the reason counted. */
static bool m3u_entry(const char *line, size_t n, const char *folder, char *out,
                      struct m3u_report *r)
{
    /* a URL? file:///path is a local file; any other scheme is not */
    size_t colon = 0;
    while (colon < n && colon < 16 &&
           ((line[colon] >= 'a' && line[colon] <= 'z') || (line[colon] >= 'A' && line[colon] <= 'Z') ||
            (colon > 0 && ((line[colon] >= '0' && line[colon] <= '9') || line[colon] == '+' ||
                           line[colon] == '-' || line[colon] == '.'))))
        colon++;
    bool url = colon >= 2 && colon + 2 < n && line[colon] == ':' && line[colon + 1] == '/' &&
               line[colon + 2] == '/';
    size_t o = 0;
    if (url) {
        if (colon != 4 || strncasecmp(line, "file", 4) != 0) {
            r->network++;
            return false;
        }
        /* file://host/path: only an empty host or localhost is here */
        const char *s = line + 7, *end = line + n;
        const char *slash = memchr(s, '/', (size_t)(end - s));
        if (slash == NULL || !(slash == s || (slash - s == 9 && strncasecmp(s, "localhost", 9) == 0))) {
            r->unusable++;
            return false;
        }
        for (const char *c = slash; c < end; c++) {
            char ch = *c;
            if (ch == '%') {
                int hi = c + 2 < end ? hex_value(c[1]) : -1, lo = c + 2 < end ? hex_value(c[2]) : -1;
                if (hi < 0 || lo < 0) {
                    r->unusable++;
                    return false;
                }
                ch = (char)(hi << 4 | lo);
                c += 2;
            }
            if (o + 1 >= PLAYLIST_PATH_MAX) {
                r->unusable++;
                return false;
            }
            out[o++] = ch;
        }
    } else if (line[0] == '/') {
        if (n >= PLAYLIST_PATH_MAX) {
            r->unusable++;
            return false;
        }
        memcpy(out, line, n);
        o = n;
    } else {
        /* relative to the playlist's own folder ("Season 1/E01.mkv") */
        size_t fl = strlen(folder);
        bool root = fl == 1 && folder[0] == '/';
        if (fl == 0 || folder[0] != '/' || fl + 1 + n >= PLAYLIST_PATH_MAX) {
            r->unusable++;
            return false;
        }
        memcpy(out, folder, fl);
        o = fl;
        if (!root)
            out[o++] = '/';
        memcpy(out + o, line, n);
        o += n;
    }
    out[o] = '\0';
    if (!path_usable(out, o) || memchr(out, '\0', o) != NULL) {
        r->unusable++;
        return false;
    }
    return true;
}

int playlist_parse_m3u(const char *text, size_t size, const char *folder,
                       struct playlist *out, struct m3u_report *r)
{
    playlist_free(out);
    memset(r, 0, sizeof *r);
    if (size > M3U_MAX)
        return -E2BIG;
    /* .m3u8 is UTF-8; an old .m3u may be Latin-1 (Windows' players):
     * taken as such when it isn't valid UTF-8 */
    char *latin = NULL;
    if (!sub_utf8_valid(text, size)) {
        latin = sub_latin1_to_utf8(text, size);
        if (latin == NULL)
            return -ENOMEM;
        text = latin;
        size = strlen(latin);           /* a NUL in the text ends it there */
    }
    if (size >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
        text += 3;                      /* the byte-order mark */
        size -= 3;
    }
    int err = 0;
    char *path = malloc(PLAYLIST_PATH_MAX);
    if (path == NULL)
        err = -ENOMEM;
    size_t at = 0;
    while (err == 0 && at < size) {
        const char *line = text + at;
        const char *nl = memchr(line, '\n', size - at);
        size_t n = nl ? (size_t)(nl - line) : size - at;
        at += n + (nl ? 1 : 0);
        if (n > 0 && line[n - 1] == '\r')
            n--;                        /* Windows' line ends */
        /* Blanks are kept: a file's name may end in one (what is written
         * is read back the same). A blank line, or a comment after
         * blanks, is passed over. */
        size_t lead = 0;
        while (lead < n && (line[lead] == ' ' || line[lead] == '\t'))
            lead++;
        if (lead == n || line[lead] == '#')
            continue;                   /* #EXTM3U, #EXTINF and other comments */
        if (!m3u_entry(line, n, folder, path, r))
            continue;
        int g = grow(out);
        if (g == -ENOSPC) {
            r->over++;
            continue;
        }
        if (g < 0) {
            err = g;
            break;
        }
        memcpy(out->paths[out->count++], path, strlen(path) + 1);
        r->added++;
    }
    free(path);
    free(latin);
    if (err < 0)
        playlist_free(out);
    out->folder[0] = '\0';
    out->truncated = r->over > 0;
    return err;
}

char *playlist_m3u(const struct playlist *p, size_t *size)
{
    /* each entry: "#EXTINF:-1," name "\n" path "\n" */
    size_t room = 16;
    for (size_t i = 0; i < p->count; i++)
        room += 16 + strlen(playlist_name(p, i)) + strlen(p->paths[i]);
    char *text = malloc(room);
    if (text == NULL)
        return NULL;
    size_t o = (size_t)snprintf(text, room, "#EXTM3U\n");
    for (size_t i = 0; i < p->count; i++)
        o += (size_t)snprintf(text + o, room - o, "#EXTINF:-1,%s\n%s\n", playlist_name(p, i),
                              p->paths[i]);
    *size = o;
    return text;
}

/* splitmix64: a small, good mixer for a shuffle (not for secrets) */
static uint64_t mix(uint64_t *state)
{
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

void playlist_shuffle(size_t count, size_t first, uint64_t seed, uint32_t *out)
{
    for (size_t i = 0; i < count; i++)
        out[i] = (uint32_t)i;
    if (count == 0)
        return;
    if (first < count) {
        out[first] = 0;
        out[0] = (uint32_t)first;
    }
    /* Fisher-Yates over the rest (the first stays first) */
    for (size_t i = count - 1; i > 1; i--) {
        size_t j = 1 + (size_t)(mix(&seed) % i);       /* 1..i */
        uint32_t t = out[i];
        out[i] = out[j];
        out[j] = t;
    }
}
