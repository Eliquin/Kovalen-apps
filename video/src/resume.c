/*
 * resume.c - the key the Video Player remembers a film's place under
 * (K346): the file's size and a hash of its first and last 64 KiB, not
 * its path, so a film that is moved or renamed (or copied to another
 * disk) goes on where it stopped.
 *
 * WHY THIS KEY: it is cheap (at most 128 KiB read, once, when a file
 * opens: well under a millisecond against a film's own reading) and needs
 * nothing from the file system - an inode number would change on a copy
 * and is not kept by FAT or exFAT across a move. Two files that share
 * their size and both ends are, for a film, the same film; a false match
 * would only offer to go on from a remembered place, which Home undoes.
 *
 * The key is "id:SIZE:HASH" (HASH: 16 hex digits, 64-bit FNV-1a over the
 * size and the bytes read). A remembered entry that is a path (it starts
 * with '/': what the player kept before) still matches its file by path,
 * and is replaced by the key the next time the place is remembered.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "video.h"

#define KEY_PART   (64 * 1024)          /* bytes hashed at each end */

static uint64_t fnv1a(uint64_t h, const unsigned char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

/* Read `n` bytes at `at` in full; false on an error or a short file. */
static bool read_at(int fd, unsigned char *buffer, size_t n, off_t at)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = pread(fd, buffer + got, n - got, at + (off_t)got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return false;
        got += (size_t)r;
    }
    return true;
}

bool resume_key(const char *path, char *out, size_t size)
{
    if (size > 0)
        out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
    uint64_t length = ok ? (uint64_t)st.st_size : 0;
    uint64_t h = 0xCBF29CE484222325ull;
    unsigned char len_bytes[8];
    for (int i = 0; i < 8; i++)
        len_bytes[i] = (unsigned char)(length >> (8 * i));
    h = fnv1a(h, len_bytes, sizeof len_bytes);
    static unsigned char buffer[KEY_PART];          /* the main thread only */
    /* The first part, then the last; a file of up to two parts is hashed
     * whole (the parts do not overlap). */
    uint64_t first = length < KEY_PART ? length : KEY_PART;
    if (ok)
        ok = read_at(fd, buffer, (size_t)first, 0);
    if (ok)
        h = fnv1a(h, buffer, (size_t)first);
    if (ok && length > first) {
        uint64_t rest = length - first, last = rest < KEY_PART ? rest : KEY_PART;
        ok = read_at(fd, buffer, (size_t)last, (off_t)(length - last));
        if (ok)
            h = fnv1a(h, buffer, (size_t)last);
    }
    close(fd);
    if (!ok)
        return false;
    int n = snprintf(out, size, "id:%llu:%016llx", (unsigned long long)length,
                     (unsigned long long)h);
    if (n < 0 || (size_t)n >= size) {
        if (size > 0)
            out[0] = '\0';
        return false;
    }
    return true;
}

long resume_find(const char *const *entries, size_t count, const char *key, const char *path)
{
    for (size_t i = 0; i < count; i++) {
        if (entries[i] == NULL)
            continue;
        /* A key matches only a key, a path only a path. */
        if (key != NULL && strncmp(key, "id:", 3) == 0 && strcmp(entries[i], key) == 0)
            return (long)i;
        if (entries[i][0] == '/' && path != NULL && strcmp(entries[i], path) == 0)
            return (long)i;
    }
    return -1;
}
