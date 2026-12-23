/*
 * playlist.c - the folder's videos: the next episode a key away.
 *
 * Opening a file lists the other videos in its folder (by their endings,
 * the chooser's types), so Next and Previous (PgDn, PgUp, the buttons)
 * and the list at the side play the folder like a series. The list is
 * read on a kui task (player.c), never on the UI thread: a folder of
 * thousands on a slow USB stick must not hold the window. It is bounded
 * (PLAYLIST_MAX names, each under PLAYLIST_NAME_MAX bytes; longer names
 * are left out, as are names with control characters or bad UTF-8: they
 * could not be shown or opened safely by name).
 *
 * The order is the one people expect from Files and from Windows'
 * Explorer: letters without regard to case, and runs of digits by their
 * value, so "Episode 2" comes before "Episode 10".
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "video.h"
#include "ui.h"

static const char *const endings[] = { "mkv", "mp4", "m4v", "mov", "avi", "webm", "ts", "m2ts",
                                       "mts", "mpg", "mpeg", "ogv", "flv" };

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

static int compare_names(const void *x, const void *y)
{
    int d = natural_compare((const char *)x, (const char *)y);
    return d != 0 ? d : strcmp((const char *)x, (const char *)y);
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

void playlist_free(struct playlist *p)
{
    free(p->names);
    memset(p, 0, sizeof *p);
}

int playlist_read(const char *folder, struct playlist *out)
{
    playlist_free(out);
    size_t fl = strlen(folder);
    if (fl == 0 || fl >= sizeof out->folder)
        return -ENAMETOOLONG;
    DIR *d = opendir(folder);
    if (d == NULL)
        return errno != 0 ? -errno : -EIO;
    size_t capacity = 0;
    int err = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t length = strlen(de->d_name);
        if (de->d_type == DT_DIR || !name_usable(de->d_name, length) || !video_name(de->d_name))
            continue;
        if (out->count == PLAYLIST_MAX) {
            out->truncated = true;
            break;
        }
        if (out->count == capacity) {
            size_t more = capacity ? capacity * 2 : 64;
            if (more > PLAYLIST_MAX)
                more = PLAYLIST_MAX;
            void *grown = realloc(out->names, more * sizeof *out->names);
            if (grown == NULL) {
                err = -ENOMEM;
                break;
            }
            out->names = grown;
            capacity = more;
        }
        memcpy(out->names[out->count++], de->d_name, length + 1);
    }
    closedir(d);
    if (err < 0) {
        playlist_free(out);
        return err;
    }
    memcpy(out->folder, folder, fl + 1);
    if (out->count > 1)
        qsort(out->names, out->count, sizeof *out->names, compare_names);
    return 0;
}

long playlist_find(const struct playlist *p, const char *name)
{
    for (size_t i = 0; i < p->count; i++)
        if (strcmp(p->names[i], name) == 0)
            return (long)i;
    return -1;
}
