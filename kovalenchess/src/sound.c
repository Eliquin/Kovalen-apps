/*
 * sound.c - KovalenChess: the sounds of the moves and the cards.
 *
 * Five short sounds, made here from sine waves and a little noise when
 * the stream opens (no sound files): a wooden "tock" for a move, a
 * heavier double knock for a capture, two rising notes for check, and a
 * three-note chord for the end of the game, and a
 * soft swish of paper for a card played. Each is written to the sound
 * stream in one go, at 22050 Hz mono; if the stream has no room for all
 * of it (another sound still playing), the rest is dropped rather than
 * waited for. Without a sound device the stream still opens and plays
 * into nothing; if it can't open at all, the game is silent.
 */
#include "sound.h"

#include <math.h>
#include <string.h>

#include "kovalen.h"

#define RATE    22050
#define MAX_LEN (RATE / 2)          /* the longest sound: half a second */

static int stream = -1;
static bool muted;
static int16_t clip[SOUND_COUNT][MAX_LEN];
static uint32_t clip_len[SOUND_COUNT];

/* A decaying tone, mixed into out[0..len). */
static void tone(int16_t *out, uint32_t len, uint32_t start, float hz, float amp, float decay)
{
    for (uint32_t i = start; i < len; i++) {
        float t = (float)(i - start) / RATE;
        float v = amp * expf(-t * decay) * sinf(2.0f * 3.14159265f * hz * t);
        int s = out[i] + (int)(v * 32767.0f);
        out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
}

/* A short knock: a low tone and a burst of noise, both dying fast. */
static void knock(int16_t *out, uint32_t len, uint32_t start, float hz, float amp)
{
    uint32_t seed = 0x1234567u + start;
    tone(out, len, start, hz, amp, 60.0f);
    tone(out, len, start, hz * 2.7f, amp * 0.3f, 90.0f);
    for (uint32_t i = start; i < len && i < start + RATE / 60; i++) {
        seed = seed * 1664525u + 1013904223u;
        float n = ((float)(seed >> 16) / 32768.0f - 1.0f) * amp * 0.5f;
        float env = 1.0f - (float)(i - start) / (RATE / 60);
        int s = out[i] + (int)(n * env * 32767.0f);
        out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
}

/* A card slid onto the table: smoothed noise that swells and fades,
 * over a faint high tone. */
static void swish(int16_t *out, uint32_t len)
{
    uint32_t seed = 0x9E3779B9u;
    float smooth = 0;
    for (uint32_t i = 0; i < len; i++) {
        seed = seed * 1664525u + 1013904223u;
        float n = (float)(seed >> 16) / 32768.0f - 1.0f;
        smooth += (n - smooth) * 0.35f;         /* a little low-pass: paper, not hiss */
        float x = (float)i / (float)len;
        float env = sinf(3.14159265f * x) * (1.0f - x);
        int s = out[i] + (int)(smooth * env * 0.5f * 32767.0f);
        out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
    }
    tone(out, len, len / 3, 1320.0f, 0.05f, 30.0f);
}

static void make_clips(void)
{
    memset(clip, 0, sizeof clip);
    clip_len[SOUND_MOVE] = RATE / 8;
    knock(clip[SOUND_MOVE], clip_len[SOUND_MOVE], 0, 520.0f, 0.35f);
    clip_len[SOUND_CAPTURE] = RATE / 5;
    knock(clip[SOUND_CAPTURE], clip_len[SOUND_CAPTURE], 0, 380.0f, 0.4f);
    knock(clip[SOUND_CAPTURE], clip_len[SOUND_CAPTURE], RATE / 14, 300.0f, 0.4f);
    clip_len[SOUND_CHECK] = RATE / 3;
    knock(clip[SOUND_CHECK], clip_len[SOUND_CHECK], 0, 520.0f, 0.3f);
    tone(clip[SOUND_CHECK], clip_len[SOUND_CHECK], RATE / 20, 660.0f, 0.18f, 9.0f);
    tone(clip[SOUND_CHECK], clip_len[SOUND_CHECK], RATE / 7, 880.0f, 0.18f, 9.0f);
    clip_len[SOUND_END] = MAX_LEN;
    tone(clip[SOUND_END], MAX_LEN, 0, 523.25f, 0.16f, 4.0f);
    tone(clip[SOUND_END], MAX_LEN, RATE / 10, 659.25f, 0.16f, 4.0f);
    tone(clip[SOUND_END], MAX_LEN, RATE / 5, 783.99f, 0.16f, 4.0f);
    clip_len[SOUND_CARD] = RATE / 6;
    swish(clip[SOUND_CARD], clip_len[SOUND_CARD]);
}

bool sound_open(void)
{
    if (stream >= 0)
        return true;
    make_clips();
    stream = audio_stream_open_simple(1, RATE);
    if (stream < 0)
        return false;
    audio_stream_volume(stream, 100, muted);
    return true;
}

void sound_close(void)
{
    if (stream >= 0)
        handle_close(stream);
    stream = -1;
}

bool sound_play(enum sound which)
{
    if (stream < 0 || muted || which < 0 || which >= SOUND_COUNT)
        return false;
    long taken = audio_stream_write(stream, clip[which], clip_len[which] * sizeof clip[0][0], 0);
    return taken > 0;
}

void sound_set_muted(bool on)
{
    muted = on;
    if (stream >= 0)
        audio_stream_volume(stream, 100, on);
}

bool sound_muted(void)
{
    return muted;
}

/* For the self-test: the stream is open and takes a whole clip. */
bool sound_check(void)
{
    if (stream < 0)
        return false;
    long taken = audio_stream_write(stream, clip[SOUND_MOVE],
                                    clip_len[SOUND_MOVE] * sizeof clip[0][0], 0);
    return taken > 0;
}
