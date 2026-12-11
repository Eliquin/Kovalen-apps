/*
 * sound.c - Tank Fort: sound effects, made from waves.
 *
 * No recordings: every effect is a few segments of a square, triangle or
 * noise wave sliding from one pitch to another. Everything is mixed here
 * into one mono stream of SOUND_RATE samples a second; main.c hands it to
 * Kovalen's sound.
 */
#include "tankfort.h"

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
    [SFX_FIRE]           = { 2, { { SQ25, 700, 220, 0.06f, 0.30f }, { NOISE, 1800, 900, 0.04f, 0.20f } } },
    [SFX_BRICK]          = { 1, { { NOISE, 2400, 500, 0.10f, 0.40f } } },
    [SFX_STEEL]          = { 2, { { SQ50, 1800, 1700, 0.03f, 0.25f }, { TRI, 900, 880, 0.08f, 0.40f } } },
    [SFX_ENEMY_HIT]      = { 2, { { SQ50, 1200, 1100, 0.04f, 0.30f }, { SQ50, 600, 500, 0.05f, 0.30f } } },
    [SFX_ENEMY_DIE]      = { 2, { { NOISE, 1600, 200, 0.30f, 0.55f }, { NOISE, 300, 100, 0.20f, 0.35f } } },
    [SFX_PLAYER_DIE]     = { 3, { { NOISE, 2200, 150, 0.40f, 0.60f }, { TRI, 200, 60, 0.30f, 0.50f },
                                  { NOISE, 200, 80, 0.25f, 0.30f } } },
    [SFX_BASE_DIE]       = { 3, { { NOISE, 3000, 100, 0.60f, 0.70f }, { TRI, 120, 40, 0.50f, 0.60f },
                                  { NOISE, 150, 60, 0.50f, 0.30f } } },
    [SFX_PICKUP_APPEARS] = { 4, { { SQ25, 500, 520, 0.06f, 0.30f }, { SQ25, 750, 780, 0.06f, 0.30f },
                                  { SQ25, 500, 520, 0.06f, 0.30f }, { SQ25, 750, 780, 0.06f, 0.30f } } },
    [SFX_PICKUP]         = { 5, { N(587, 0.05f), N(740, 0.05f), N(880, 0.05f), N(1175, 0.05f),
                                  N(1480, 0.12f) } },
    [SFX_LIFE]           = { 6, { N(784, 0.07f), N(988, 0.07f), N(1175, 0.07f), N(988, 0.07f),
                                  N(1175, 0.07f), N(1568, 0.16f) } },
    [SFX_START]          = { 7, { N(392, 0.10f), N(392, 0.10f), N(523, 0.10f), N(659, 0.10f),
                                  N(587, 0.10f), N(659, 0.10f), N(784, 0.30f) } },
    [SFX_GAME_OVER]      = { 5, { N(392, 0.22f), N(370, 0.22f), N(330, 0.22f), N(294, 0.22f),
                                  N(196, 0.6f) } },
    [SFX_CHEAT]          = { 3, { N(1568, 0.05f), N(2093, 0.05f), N(2637, 0.08f) } },
    [SFX_TALLY]          = { 6, { N(523, 0.10f), N(659, 0.10f), N(784, 0.10f), N(1047, 0.10f),
                                  N(784, 0.10f), N(1047, 0.40f) } },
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

void sound_init(void)
{
    memset(voice, 0, sizeof voice);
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
        if (sum > 1.0f)
            sum = 1.0f;
        if (sum < -1.0f)
            sum = -1.0f;
        out[n] = (int16_t)(sum * 26000.0f);
    }
}
