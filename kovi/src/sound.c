/*
 * sound.c - Kovi's Quest: sound effects and music, made from waves.
 *
 * No recordings: every effect is a few segments of a square, triangle or
 * noise wave sliding from one pitch to another, and the music is two
 * short tunes written for the game (a bright one for open air, a darker
 * one for caves and the citadel), played by a square-wave lead and a
 * triangle bass. Everything is mixed here into one mono stream of
 * SOUND_RATE samples a second; main.c hands it to Kovalen's sound.
 */
#include "kovi.h"

#include <math.h>
#include <string.h>

enum wave { SQ50, SQ25, TRI, NOISE };

struct seg {
    enum wave wave;
    float f0, f1;       /* pitch at the start and end, Hz */
    float dur;          /* seconds */
    float vol;          /* 0..1 */
};

struct effect {
    int n;
    struct seg seg[8];
};

#define N(f, d) { SQ50, f, f, d, 0.35f }

static const struct effect effects[SFX_COUNT] = {
    [SFX_JUMP]          = { 1, { { SQ25, 220, 560, 0.13f, 0.30f } } },
    [SFX_GEM]           = { 2, { { SQ50, 988, 988, 0.05f, 0.30f }, { SQ50, 1319, 1319, 0.16f, 0.30f } } },
    [SFX_STOMP]         = { 2, { { SQ50, 420, 160, 0.07f, 0.40f }, { NOISE, 2000, 800, 0.05f, 0.30f } } },
    [SFX_BUMP]          = { 1, { { TRI, 140, 70, 0.09f, 0.60f } } },
    [SFX_BREAK]         = { 2, { { NOISE, 3000, 600, 0.12f, 0.45f }, { NOISE, 900, 300, 0.12f, 0.30f } } },
    [SFX_POWER_APPEARS] = { 4, { { SQ25, 300, 340, 0.07f, 0.30f }, { SQ25, 400, 450, 0.07f, 0.30f },
                                 { SQ25, 500, 560, 0.07f, 0.30f }, { SQ25, 620, 700, 0.07f, 0.30f } } },
    [SFX_POWER_UP]      = { 5, { N(523, 0.06f), N(659, 0.06f), N(784, 0.06f), N(1047, 0.06f),
                                 N(1319, 0.12f) } },
    [SFX_EMBER]         = { 1, { { SQ25, 900, 280, 0.08f, 0.28f } } },
    [SFX_HURT]          = { 2, { { SQ50, 600, 300, 0.15f, 0.35f }, { SQ50, 400, 180, 0.20f, 0.35f } } },
    [SFX_DIE]           = { 6, { N(494, 0.12f), N(440, 0.12f), N(392, 0.12f), N(330, 0.12f),
                                 N(262, 0.12f), N(196, 0.35f) } },
    [SFX_LIFE]          = { 6, { N(659, 0.07f), N(784, 0.07f), N(1319, 0.07f), N(1047, 0.07f),
                                 N(1175, 0.07f), N(1568, 0.14f) } },
    [SFX_CLEAR]         = { 6, { N(523, 0.12f), N(659, 0.12f), N(784, 0.12f), N(1047, 0.12f),
                                 N(988, 0.12f), N(1047, 0.45f) } },
    [SFX_SPRING]        = { 1, { { SQ25, 180, 950, 0.22f, 0.30f } } },
    [SFX_KICK]          = { 1, { { SQ50, 950, 300, 0.07f, 0.35f } } },
    [SFX_CHEAT]         = { 3, { N(1568, 0.05f), N(2093, 0.05f), N(2637, 0.08f) } },
    [SFX_CHECKPOINT]    = { 3, { N(784, 0.08f), N(1047, 0.08f), N(1568, 0.14f) } },
    [SFX_GAME_OVER]     = { 5, { N(392, 0.22f), N(330, 0.22f), N(262, 0.22f), N(247, 0.22f),
                                 N(196, 0.6f) } },
};

#define VOICES 8

struct voice {
    const struct effect *fx;
    int   seg;
    float t;            /* seconds into the segment */
    float phase;
    unsigned lfsr;
    float noise;
};

static struct voice voice[VOICES];

/* ---------------------------------------------------------------- music -- */

/* 32 sixteenth notes a bar; MIDI note numbers, 0 = hold, -1 = rest. */
struct tune {
    int bpm;
    int lead[64];
    int bass[64];
};

static const struct tune tunes[2] = {
    {   /* "Meadow Morning": open air */
        150,
        { 72, 0, 76, 0, 79, 0, 76, 0, 74, 0, 77, 0, 81, 0, 77, 0,
          72, 0, 76, 0, 79, 0, 84, 0, 83, 0, 79, 0, 74, 0, -1, 0,
          76, 0, 79, 0, 84, 0, 79, 0, 77, 0, 81, 0, 86, 0, 81, 0,
          79, 0, 76, 0, 72, 0, 74, 0, 76, 0, 74, 0, 72, 0, -1, 0 },
        { 48, -1, 55, -1, 48, -1, 55, -1, 50, -1, 57, -1, 50, -1, 57, -1,
          48, -1, 55, -1, 48, -1, 55, -1, 43, -1, 50, -1, 43, -1, 50, -1,
          48, -1, 55, -1, 48, -1, 55, -1, 53, -1, 60, -1, 53, -1, 60, -1,
          55, -1, 50, -1, 55, -1, 50, -1, 48, -1, 55, -1, 48, -1, -1, -1 },
    },
    {   /* "Deep Halls": caves and the citadel */
        112,
        { 69, 0, 0, 72, 0, 0, 76, 0, 74, 0, 0, 72, 0, 0, 71, 0,
          69, 0, 0, 72, 0, 0, 77, 0, 76, 0, 0, 74, 0, 0, 72, 0,
          -1, 0, 76, 0, 77, 0, 76, 0, 74, 0, 72, 0, 71, 0, 72, 0,
          69, 0, 0, 0, 68, 0, 0, 0, 69, 0, 0, 0, -1, 0, 0, 0 },
        { 45, 0, 0, 0, 45, 0, 52, 0, 41, 0, 0, 0, 41, 0, 48, 0,
          38, 0, 0, 0, 38, 0, 45, 0, 40, 0, 0, 0, 40, 0, 47, 0,
          45, 0, 0, 0, 45, 0, 52, 0, 41, 0, 0, 0, 43, 0, 47, 0,
          45, 0, 0, 0, 40, 0, 0, 0, 45, 0, 0, 0, 45, 0, 0, 0 },
    },
};

static struct {
    const struct tune *tune;
    int   shift;        /* semitones */
    float tempo;        /* times the tune's own */
    float t;            /* seconds into the current sixteenth */
    int   step;
    float lead_f, bass_f;
    float lead_phase, bass_phase;
    float lead_age;     /* seconds since the lead note started */
} music;

static float midi_hz(int note)
{
    return 440.0f * powf(2.0f, (float)(note - 69) / 12.0f);
}

static void music_note(void)
{
    int lead = music.tune->lead[music.step], bass = music.tune->bass[music.step];
    if (lead > 0) {
        music.lead_f = midi_hz(lead + music.shift);
        music.lead_age = 0;
    } else if (lead < 0) {
        music.lead_f = 0;
    }
    if (bass > 0)
        music.bass_f = midi_hz(bass + music.shift);
    else if (bass < 0)
        music.bass_f = 0;
}

void sound_music(int theme, bool on)
{
    if (!on || theme < 0) {
        music.tune = NULL;
        return;
    }
    switch ((enum theme)theme) {
    case THEME_MEADOW:  music.tune = &tunes[0]; music.shift = 0;  music.tempo = 1.0f; break;
    case THEME_SKY:     music.tune = &tunes[0]; music.shift = 5;  music.tempo = 1.08f; break;
    case THEME_CAVE:    music.tune = &tunes[1]; music.shift = 0;  music.tempo = 1.0f; break;
    case THEME_CITADEL: music.tune = &tunes[1]; music.shift = -2; music.tempo = 1.3f; break;
    }
    music.t = 0;
    music.step = 0;
    music.lead_phase = music.bass_phase = 0;
    music_note();
}

void sound_init(void)
{
    memset(voice, 0, sizeof voice);
    memset(&music, 0, sizeof music);
}

void sound_play(enum sfx s)
{
    if ((unsigned)s >= SFX_COUNT || effects[s].n == 0)
        return;
    int pick = -1;
    for (int i = 0; i < VOICES && pick < 0; i++)
        if (voice[i].fx == &effects[s])
            pick = i;                   /* the same sound again: restart it */
    for (int i = 0; i < VOICES && pick < 0; i++)
        if (voice[i].fx == NULL)
            pick = i;
    if (pick < 0)
        pick = 0;
    voice[pick] = (struct voice){ &effects[s], 0, 0, 0, 0xACE1u, 0 };
}

static float wave_at(enum wave w, float phase, struct voice *v, float f)
{
    switch (w) {
    case SQ50:  return phase < 0.5f ? 1.0f : -1.0f;
    case SQ25:  return phase < 0.25f ? 1.0f : -1.0f;
    case TRI:   return 4.0f * fabsf(phase - 0.5f) - 1.0f;
    case NOISE:
        (void)f;
        return v->noise;
    }
    return 0;
}

void sound_mix(int16_t *out, size_t frames)
{
    const float dt = 1.0f / SOUND_RATE;
    for (size_t n = 0; n < frames; n++) {
        float sum = 0;
        for (int i = 0; i < VOICES; i++) {
            struct voice *v = &voice[i];
            if (v->fx == NULL)
                continue;
            const struct seg *s = &v->fx->seg[v->seg];
            float k = v->t / s->dur;
            float f = s->f0 + (s->f1 - s->f0) * k;
            float before = v->phase;
            v->phase += f * dt;
            if (v->phase >= 1.0f) {
                v->phase -= floorf(v->phase);
                if (s->wave == NOISE) {
                    unsigned bit = (v->lfsr ^ (v->lfsr >> 2) ^ (v->lfsr >> 3) ^ (v->lfsr >> 5)) & 1;
                    v->lfsr = (v->lfsr >> 1) | (bit << 15);
                    v->noise = (v->lfsr & 1) ? 1.0f : -1.0f;
                }
            }
            (void)before;
            float env = 1.0f - 0.4f * k;
            sum += wave_at(s->wave, v->phase, v, f) * s->vol * env;
            v->t += dt;
            if (v->t >= s->dur) {
                v->t = 0;
                if (++v->seg >= v->fx->n)
                    v->fx = NULL;
            }
        }
        if (music.tune) {
            float sixteenth = 60.0f / (float)music.tune->bpm / 4.0f / music.tempo;
            music.t += dt;
            if (music.t >= sixteenth) {
                music.t -= sixteenth;
                music.step = (music.step + 1) % 64;
                music_note();
            }
            if (music.lead_f > 0) {
                music.lead_phase += music.lead_f * dt;
                music.lead_phase -= floorf(music.lead_phase);
                float env = music.lead_age < 0.25f ? 1.0f - music.lead_age * 2.0f : 0.5f;
                sum += (music.lead_phase < 0.25f ? 1.0f : -1.0f) * 0.10f * env;
                music.lead_age += dt;
            }
            if (music.bass_f > 0) {
                music.bass_phase += music.bass_f * dt;
                music.bass_phase -= floorf(music.bass_phase);
                sum += (4.0f * fabsf(music.bass_phase - 0.5f) - 1.0f) * 0.22f;
            }
        }
        if (sum > 1.0f)
            sum = 1.0f;
        if (sum < -1.0f)
            sum = -1.0f;
        out[n] = (int16_t)(sum * 26000.0f);
    }
}
