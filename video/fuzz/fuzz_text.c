/*
 * fuzz_text.c - a libFuzzer harness for the Video Player's text from
 * outside: .srt subtitle files (subs.c sub_parse_srt), the text of
 * subtitle tracks inside a film (sub_plain_text, ASS and plain), the
 * .srt name beside a film (sub_sidecar_path), file names in a folder
 * (playlist.c video_name, natural_compare) and the time a person or an
 * agent types into Go to (video_parse_time).
 *
 * Built on the host with clang, AddressSanitizer and UBSan (`make
 * fuzz-video`); these files use only the C library, so they run as they
 * do on Kovalen. Every input must leave bounded, NUL-ended text and sane
 * numbers; anything else aborts.
 *
 * The first input byte picks the target; the rest is its data (5: the
 * clean-up all outside text goes through before it is shown).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/video.h"
#include "../src/ui.h"

#define NEED(cond) do { if (!(cond)) { fprintf(stderr, "fuzz_text: %s\n", #cond); abort(); } } while (0)

/* data as a NUL-ended string (cut at its first NUL, as a C string is) */
static char *as_text(const uint8_t *data, size_t size)
{
    char *s = malloc(size + 1);
    if (s == NULL)
        return NULL;
    memcpy(s, data, size);
    s[size] = '\0';
    return s;
}

static void check_srt(const uint8_t *data, size_t size)
{
    struct sub_list l = { 0 };
    bool latin1 = false;
    long n = sub_parse_srt(&l, (const char *)data, size, &latin1);
    NEED(n >= -1 && (n < 0 || (size_t)n <= l.count));
    for (size_t i = 0; i < l.count; i++) {
        NEED(l.items[i].text != NULL);
        NEED(isfinite(l.items[i].start) && isfinite(l.items[i].end));
        NEED(strlen(l.items[i].text) < VIDEO_TEXT_MAX);
        NEED(sub_utf8_valid(l.items[i].text, strlen(l.items[i].text)));
    }
    /* what is shown at a few moments: bounded and ended */
    for (size_t i = 1; i < l.count; i++)
        NEED(l.items[i - 1].start <= l.items[i].start);     /* sorted */
    char out[VIDEO_TEXT_MAX];
    for (size_t i = 0; i < l.count && i < 8; i++) {
        size_t len = sub_list_text_at(&l, l.items[i].start, out, sizeof out);
        NEED(len < sizeof out && strlen(out) == len && sub_utf8_valid(out, len));
    }
    char tiny[4];
    size_t len = sub_list_text_at(&l, l.count > 0 ? l.items[0].start : 0, tiny, sizeof tiny);
    NEED(len < sizeof tiny && strlen(tiny) == len);
    sub_list_clear(&l);
}

static void check_plain(const uint8_t *data, size_t size, bool ass)
{
    char *s = as_text(data, size);
    if (s == NULL)
        return;
    char out[VIDEO_TEXT_MAX];
    sub_plain_text(s, ass, out, sizeof out);
    NEED(strlen(out) < sizeof out && sub_utf8_valid(out, strlen(out)));
    char tiny[3];
    sub_plain_text(s, ass, tiny, sizeof tiny);
    NEED(strlen(tiny) < sizeof tiny && sub_utf8_valid(tiny, strlen(tiny)));
    free(s);
}

static void check_names(const uint8_t *data, size_t size)
{
    char *s = as_text(data, size);
    if (s == NULL)
        return;
    char out[256];
    if (sub_sidecar_path(s, out, sizeof out)) {
        size_t n = strlen(out);
        NEED(n >= 4 && n < sizeof out && strcmp(out + n - 4, ".srt") == 0);
    }
    char small[8];
    if (sub_sidecar_path(s, small, sizeof small))
        NEED(strlen(small) < sizeof small);
    (void)video_name(s);
    /* the comparison is an order: antisymmetric, and zero with itself */
    char *half = s + strlen(s) / 2;
    char saved = *half;
    *half = '\0';
    int ab = natural_compare(s, half + (saved != '\0'));
    int ba = natural_compare(half + (saved != '\0'), s);
    NEED((ab < 0 && ba > 0) || (ab > 0 && ba < 0) || (ab == 0 && ba == 0));
    NEED(natural_compare(s, s) == 0);
    *half = saved;
    free(s);
}

/* Outside text made fit to show: valid UTF-8, no controls, never longer. */
static void check_fix(const uint8_t *data, size_t size)
{
    char *s = as_text(data, size);
    if (s == NULL)
        return;
    size_t before = strlen(s);
    bool keep = size > 0 && (data[0] & 1);
    video_text_fix(s, keep);
    size_t n = strlen(s);
    NEED(n <= before && sub_utf8_valid(s, n));
    for (size_t i = 0; i < n; i++)
        NEED((unsigned char)s[i] >= 0x20 && s[i] != 0x7F ? true : keep && s[i] == '\n');
    free(s);
}

static void check_time(const uint8_t *data, size_t size)
{
    char *s = as_text(data, size);
    if (s == NULL)
        return;
    double t = video_parse_time(s);
    NEED(t == -1 || (isfinite(t) && t >= 0));
    free(s);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0)
        return 0;
    uint8_t which = data[0];
    data++;
    size--;
    switch (which % 6) {
    case 0: check_srt(data, size); break;
    case 1: check_plain(data, size, true); break;
    case 2: check_plain(data, size, false); break;
    case 3: check_names(data, size); break;
    case 4: check_time(data, size); break;
    case 5: check_fix(data, size); break;
    }
    return 0;
}
