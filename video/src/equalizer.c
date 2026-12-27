/*
 * equalizer.c - the Video Player's ten-band sound equaliser.
 *
 * Ten peaking filters an octave apart (31 Hz .. 16 kHz), each a biquad
 * from Robert Bristow-Johnson's "Audio EQ Cookbook" (the peakingEQ
 * shape, Q = sqrt(2), about one octave wide), run one after another on
 * the 48 kHz stereo s16 sound the engine writes, before the speed
 * stretch. A preamp goes first so boosted bands have room; whatever
 * still goes past full scale is clipped (saturated), never wrapped.
 *
 * Cost: nothing while the equaliser is off or flat (eq_process returns at
 * once; the samples are not touched, so the sound is bit for bit what it
 * was). Bands at 0 dB are skipped. A band is five multiplies a sample a
 * channel, in float (Transposed Direct Form II, the form with the least
 * rounding trouble in float). A tiny constant is added to each input so
 * the filters' state never sinks into denormal numbers in silence (which
 * x86 computes hundreds of times slower).
 *
 * The filters belong to the sound thread (engine.c): the person's
 * settings come through the engine's lock as a copy and a version, and
 * the thread makes its filters again when the version changes. Their
 * state stays, so moving a slider while a film plays doesn't click; a
 * seek resets it (the old sound's tail must not ring into the new place).
 */
#include <math.h>
#include <string.h>

#include "video.h"

const int eq_frequencies[EQ_BANDS] = { 31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };

const char *const eq_preset_names[EQ_PRESETS] = {
    "Flat", "Bass", "Treble", "Voice", "Rock", "Pop", "Classical", "Jazz",
};

static const int8_t preset_gain[EQ_PRESETS][EQ_BANDS] = {
    {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 },     /* Flat                   */
    {  6,  5,  4,  2,  0,  0,  0,  0,  0,  0 },     /* Bass: the low end up   */
    {  0,  0,  0,  0,  0,  1,  2,  4,  5,  6 },     /* Treble                 */
    { -4, -3, -1,  1,  3,  4,  3,  1,  0, -2 },     /* Voice: speech forward  */
    {  5,  3,  1, -1, -2, -1,  1,  3,  4,  5 },     /* Rock: the "smile"      */
    { -1,  1,  3,  4,  3,  0, -1, -1,  1,  2 },     /* Pop                    */
    {  3,  2,  1,  0,  0,  0,  0,  1,  2,  3 },     /* Classical              */
    {  3,  2,  1,  2, -1, -1,  0,  1,  2,  3 },     /* Jazz                   */
};

#define EQ_Q          1.41421356f       /* about an octave                    */
#define ANTI_DENORMAL 1e-20f

static int8_t clamp_db(int v)
{
    return (int8_t)(v < -EQ_GAIN_MAX ? -EQ_GAIN_MAX : v > EQ_GAIN_MAX ? EQ_GAIN_MAX : v);
}

void eq_clamp(struct eq_settings *s)
{
    s->preamp = clamp_db(s->preamp);
    for (int b = 0; b < EQ_BANDS; b++)
        s->gain[b] = clamp_db(s->gain[b]);
}

void eq_preset(int i, struct eq_settings *out)
{
    if (i < 0 || i >= EQ_PRESETS)
        i = 0;
    int top = 0;
    out->on = true;
    for (int b = 0; b < EQ_BANDS; b++) {
        out->gain[b] = preset_gain[i][b];
        if (out->gain[b] > top)
            top = out->gain[b];
    }
    out->preamp = clamp_db(-(top / 2));
}

int eq_preset_of(const struct eq_settings *s)
{
    for (int i = 0; i < EQ_PRESETS; i++)
        if (memcmp(s->gain, preset_gain[i], sizeof s->gain) == 0)
            return i;
    return -1;
}

void eq_reset(struct eq_filter *f)
{
    memset(f->z1, 0, sizeof f->z1);
    memset(f->z2, 0, sizeof f->z2);
}

void eq_design(struct eq_filter *f, const struct eq_settings *s, int rate)
{
    struct eq_settings c = *s;
    eq_clamp(&c);
    f->live = 0;
    f->pre = powf(10.0f, (float)c.preamp / 20.0f);
    for (int b = 0; b < EQ_BANDS; b++) {
        f->b0[b] = 1.0f;
        f->b1[b] = f->b2[b] = f->a1[b] = f->a2[b] = 0.0f;
        /* a band at 0 dB, or one too near half the rate to shape, is left out */
        if (c.gain[b] == 0 || rate <= 0 || (float)eq_frequencies[b] >= 0.45f * (float)rate)
            continue;
        float A = powf(10.0f, (float)c.gain[b] / 40.0f);
        float w0 = 2.0f * (float)M_PI * (float)eq_frequencies[b] / (float)rate;
        float alpha = sinf(w0) / (2.0f * EQ_Q), cw = cosf(w0);
        float a0 = 1.0f + alpha / A;
        f->b0[b] = (1.0f + alpha * A) / a0;
        f->b1[b] = (-2.0f * cw) / a0;
        f->b2[b] = (1.0f - alpha * A) / a0;
        f->a1[b] = (-2.0f * cw) / a0;
        f->a2[b] = (1.0f - alpha / A) / a0;
        f->live |= (uint16_t)(1u << b);
    }
    bool was = f->active;
    f->active = c.on && (c.preamp != 0 || f->live != 0);
    if (f->active && !was)
        eq_reset(f);                    /* coming on: from silence, not old state */
}

void eq_process(struct eq_filter *f, int16_t *samples, int frames)
{
    if (!f->active || frames <= 0)
        return;
    float pre = f->pre * (1.0f / 32768.0f);
    for (int i = 0; i < frames; i++) {
        for (int ch = 0; ch < 2; ch++) {
            float x = (float)samples[2 * i + ch] * pre + ANTI_DENORMAL;
            for (int b = 0; b < EQ_BANDS; b++) {
                if (!(f->live & (1u << b)))
                    continue;
                float y = f->b0[b] * x + f->z1[b][ch];
                f->z1[b][ch] = f->b1[b] * x - f->a1[b] * y + f->z2[b][ch];
                f->z2[b][ch] = f->b2[b] * x - f->a2[b] * y;
                x = y;
            }
            float out = x * 32768.0f;
            samples[2 * i + ch] = (int16_t)(out >= 32767.0f ? 32767 : out <= -32768.0f ? -32768
                                            : (int)lrintf(out));
        }
    }
}
