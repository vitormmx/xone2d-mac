// Checks the DSP with numbers, no hardware needed: scripts/test.sh
#include "../src/dsp.h"
#include <stdio.h>
static double level(double hz, double rate, const float pos[3]) {   // output in dB for a 0 dB sine
    EqCoef c; EqState s; memset(&s, 0, sizeof s); eqDesign(&c, rate);
    float g[3]; for (int b = 0; b < 3; ++b) g[b] = eqGain(pos[b]);
    int n = (int)rate; double si = 0, co = 0;
    for (int i = 0; i < 2 * n; ++i) {
        double w = 2 * M_PI * hz * i / rate, y = eqRun(&c, &s, sin(w), g);
        if (i >= n) { si += y * sin(w); co += y * cos(w); }
    }
    return 20 * log10(2 * sqrt(si * si + co * co) / n + 1e-9);
}
int main(void) {
    int bad = 0;
    const float flat[3] = {64, 64, 64}, max[3] = {127, 127, 127}, zero[3] = {0, 0, 0};
    for (double rate = 48000; rate <= 96000; rate *= 2) {
        double worst = 0, wmax = 0;
        for (double f = 20; f < 20000; f *= 1.19) {
            double a = level(round(f), rate, flat), b = level(round(f), rate, max);
            if (fabs(a) > worst) worst = fabs(a);
            if (fabs(b - 6) > wmax) wmax = fabs(b - 6);
        }
        printf("%.0f Hz: flat, worst error %.4f dB; all at max, error from +6: %.4f dB; all at zero: %.0f dB\n",
               rate, worst, wmax, level(1000, rate, zero));
        bad |= worst > 0.01 || wmax > 0.01;
        const char *nm[3] = {"High", "Mid", "Low"}; double hz[3] = {10000, 800, 60};
        for (int b = 0; b < 3; ++b) {
            float p[3] = {64, 64, 64}; p[b] = 0;
            double in = level(hz[b], rate, p), o1 = level(hz[(b + 1) % 3], rate, p), o2 = level(hz[(b + 2) % 3], rate, p);
            printf("  %-4s at zero: %.0f dB at %.0f Hz; other bands %.2f and %.2f dB\n", nm[b], in, hz[b], o1, o2);
            bad |= in > -30 || fabs(o1) > 1 || fabs(o2) > 1;
        }
    }
    bad |= xfGain(0.5f, 0) != 1 || xfGain(0.5f, 1) != 1 || xfGain(0, 0) != 1 || xfGain(0, 1) != 0 || xfGain(1, 0) != 0 || xfGain(1, 1) != 1;
    for (double rate = 48000; rate <= 96000; rate *= 2) {
        static Lim l; limInit(&l, rate);
        float top = 0, diff = 0, hist[LIM_MAX] = {0};
        unsigned rnd = 1;
        for (int i = 0; i < 3 * (int)rate; ++i) {
            rnd = rnd * 1664525u + 1013904223u;
            float loud = i > rate, x = (loud ? 5.f : 0.9f) * sinf(i * 0.013f) + (loud && rnd % 997 == 0 ? 8.f : 0);
            float m[2] = {x, -0.5f * x}, q[2] = {x, x};
            limRun(&l, m, q);
            top = fmaxf(top, fabsf(m[0]));
            if (!loud && i >= l.w) diff = fmaxf(diff, fabsf(m[0] - hist[(i - l.w + 1) % LIM_MAX]));
            hist[i % LIM_MAX] = x;
        }
        printf("limiter %.0f Hz: peak %.4f (ceiling %.4f), error below ceiling %.7f, delay %.2f ms\n", rate, top, LIM_CEIL, diff, 1000.0 * (l.w - 1) / rate);
        bad |= top > LIM_CEIL + 0.0005f || diff > 1e-5f;
    }
    bad |= faderGain(0) != 0 || faderGain(63 / 127.f) != 1 || faderGain(64 / 127.f) != 1 || fabsf(faderGain(1) - 3.981f) > 0.01f;
    float was = -1, jump = 0;
    for (int v = 0; v < 128; ++v) {
        float g = faderGain(v / 127.f);
        bad |= g < was;                                  // never goes down as the fader goes up
        if (v > 32) jump = fmaxf(jump, 20 * log10f(g / was));
        was = g;
    }
    printf("fader: top %.1f dB, largest step above a quarter of the travel %.2f dB\n", 20 * log10f(was), jump);
    bad |= jump > 1;
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}
