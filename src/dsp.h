// TwoDecks: channel math (3-band EQ, curves, limiter). No globals, no allocation: safe on the audio thread.
#pragma once
#include <math.h>
#include <string.h>

#define EQ_LO_HZ 250.0
#define EQ_HI_HZ 2500.0

typedef struct { double b0, b1, b2, a1, a2; } Coef;
typedef struct { double z1, z2; } Z;

static inline double bq(const Coef *c, Z *z, double x) {
    double y = c->b0 * x + z->z1;
    z->z1 = c->b1 * x - c->a1 * y + z->z2;
    z->z2 = c->b2 * x - c->a2 * y;
    return y;
}

typedef struct { Coef lp1, hp1, lp2, hp2, ap2; } EqCoef;          // shared by the decks
typedef struct { Z lp1[2], hp1[2], lp2[2], hp2[2], ap2; } EqState;  // one per channel (L, R)

static inline void eqDesign(EqCoef *e, double rate) {
    for (int k = 0; k < 2; ++k) {
        double w = 2 * M_PI * (k ? EQ_HI_HZ : EQ_LO_HZ) / rate, c = cos(w), al = sin(w) * M_SQRT1_2;   // Q = 0.7071
        double n = 1 / (1 + al), a1 = -2 * c * n, a2 = (1 - al) * n;
        Coef lp = {(1 - c) / 2 * n, (1 - c) * n, (1 - c) / 2 * n, a1, a2};
        Coef hp = {(1 + c) / 2 * n, -(1 + c) * n, (1 + c) / 2 * n, a1, a2};
        if (k) { e->lp2 = lp; e->hp2 = hp; e->ap2 = (Coef){a2, a1, 1, a1, a2}; }
        else   { e->lp1 = lp; e->hp1 = hp; }
    }
}

// 24 dB/oct Linkwitz-Riley: with all three gains at 1 the sum is flat at every frequency.
static inline double eqRun(const EqCoef *c, EqState *s, double x, const float g[3]) {   // g = High, Mid, Low
    double lo = bq(&c->lp1, &s->lp1[1], bq(&c->lp1, &s->lp1[0], x));
    double up = bq(&c->hp1, &s->hp1[1], bq(&c->hp1, &s->hp1[0], x));
    double mid = bq(&c->lp2, &s->lp2[1], bq(&c->lp2, &s->lp2[0], up));
    double hi = bq(&c->hp2, &s->hp2[1], bq(&c->hp2, &s->hp2[0], up));
    lo = bq(&c->ap2, &s->ap2, lo);   // same phase as the other two bands
    return g[0] * hi + g[1] * mid + g[2] * lo;
}

// knob position (0..127, center 64) -> gain: 0 = full kill, 64 = 0 dB, 127 = +6 dB
static inline float eqGain(float v) {
    if (v <= 64.f) { float t = v / 64.f; return t * t; }
    return powf(10.f, 6.f * (v - 64.f) / 63.f / 20.f);
}

// fader (0..1): 0 = silent, middle = 100% (0 dB), top = +12 dB, like a trim knob
#define FADER_MAX_DB 12.f
static inline float faderGain(float x) {
    if (fabsf(x - 0.5f) < 0.016f) return 1.f;           // small dead zone around the mark
    if (x < 0.5f) { float t = x * 2.f; return t * t; }
    return powf(10.f, FADER_MAX_DB * (x - 0.5f) * 2.f / 20.f);
}

// crossfader (0..1): both decks full in the middle, one fades out towards each end
static inline float xfGain(float x, int deck) {
    float d = (deck ? 0.5f - x : x - 0.5f) * 2.f;   // how far past the middle, towards the other deck's side
    if (d <= 0.f) return 1.f;
    return d >= 1.f ? 0.f : cosf(d * (float)M_PI_2);
}

// master limiter: looks 1 ms ahead and never passes the ceiling; below it the sound is untouched (only delayed)
#define LIM_CEIL 0.966f          // -0.3 dBFS
#define LIM_MAX 256
typedef struct { int w, i; float rel, env, x[2][LIM_MAX], q[2][LIM_MAX], e[LIM_MAX], m[LIM_MAX]; } Lim;

static inline void limInit(Lim *l, double rate) {
    memset(l, 0, sizeof *l);
    l->w = (int)(rate * 0.001 + 0.5);
    if (l->w < 1) l->w = 1;
    if (l->w > LIM_MAX) l->w = LIM_MAX;
    l->rel = (float)(1 - exp(-1 / (0.150 * rate)));      // recovers in ~150 ms
    l->env = 1;
    for (int k = 0; k < LIM_MAX; ++k) l->e[k] = l->m[k] = 1;
}
// m = master (in and out), q = headphones: same delay, so master + cue summed in the headphones do not comb-filter.
// Returns the gain applied (1 = idle).
static inline float limRun(Lim *l, float m[2], float q[2]) {
    float a = fmaxf(fabsf(m[0]), fabsf(m[1])), t = a > LIM_CEIL ? LIM_CEIL / a : 1.f;
    l->env += (1.f - l->env) * l->rel;
    if (t < l->env) l->env = t;
    int i = l->i, w = l->w, o = i + 1 == w ? 0 : i + 1;  // o = oldest sample
    l->e[i] = l->env;
    float lo = 1.f, g = 0.f;
    for (int k = 0; k < w; ++k) lo = fminf(lo, l->e[k]);
    l->m[i] = lo;
    for (int k = 0; k < w; ++k) g += l->m[k];
    g = fminf(g / w, 1.f);
    for (int c = 0; c < 2; ++c) {
        l->x[c][i] = m[c]; l->q[c][i] = q[c];
        m[c] = l->x[c][o] * g; q[c] = l->q[c][o];
    }
    l->i = o;
    return g;
}
