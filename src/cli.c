// twodecks: the engine on the command line.
#include "engine.h"
#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>

static volatile sig_atomic_t quit;
static void onSig(int s) { (void)s; quit = 1; }
static float db(float v) { return v > 1e-6f ? 20.f * log10f(v) : -120.f; }

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "list")) return td_list();
    TDConfig c = {"Xone", 1, 3, 1, 3, 64};
    double secs = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--device")) c.device = argv[i + 1];
        else if (!strcmp(argv[i], "--in1")) c.in1 = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--in2")) c.in2 = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--out")) c.out = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--cue")) c.cue = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--buffer")) c.buffer = atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--seconds")) secs = atof(argv[i + 1]);
        else { fprintf(stderr, "usage: twodecks list | twodecks [--device Xone] [--in1 1] [--in2 3] [--out 1] [--cue 3] [--buffer 64] [--seconds N]\n"); return 2; }
    }
    td_midi_init();
    if (td_start(&c)) return 1;
    signal(SIGINT, onSig); signal(SIGTERM, onSig);
    TDState s; td_state(&s);
    printf("%.0f Hz, block %d, %d in, %d out, latency in %d + out %d frames = %.1f ms (driver USB buffers not included)\n",
           s.rate, s.buffer, s.inCh, s.outCh, s.latIn, s.latOut, 1000.0 * (s.latIn + s.latOut) / s.rate);
    printf("deck 1 = in %d-%d, deck 2 = in %d-%d, master = out %d-%d\n",
           c.in1, c.in1 + 1, c.in2, c.in2 + 1, c.out, c.out + 1);
    double t = 0;
    while (!quit && (secs <= 0 || t < secs)) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.5, false); t += 0.5;
        uint32_t was = s.blocks;
        td_state(&s);
        if (s.lost || s.blocks == was) {   // cable out: wait and come back
            printf("no Xone, trying again\n"); fflush(stdout);
            if (td_present(c.device)) td_start(&c);
            continue;
        }
        printf("in dB:");
        for (int i = 0; i < s.inCh && i < 8; ++i) printf(" %4.0f", db(s.inPeak[i]));
        printf(" | out %4.0f %4.0f | fader %3.0f%% %3.0f%% | xf %3.0f%% | cue %d %d | midi %u | overloads %u\n",
               db(s.outPeak[0]), db(s.outPeak[1]), 100 * s.fader[0], 100 * s.fader[1], 100 * s.xfader, s.cue[0], s.cue[1], s.midiCount, s.overloads);
        fflush(stdout);
    }
    td_shutdown();
    return 0;
}
