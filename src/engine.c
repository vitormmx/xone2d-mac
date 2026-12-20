// TwoDecks: audio and MIDI engine. One IOProc on the Xone itself (inputs and outputs share a clock).
#include "engine.h"
#include "dsp.h"
#include <CoreAudio/CoreAudio.h>
#include <CoreMIDI/CoreMIDI.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>

static AudioObjectID gDev;
static AudioDeviceIOProcID gProc;
static MIDIClientRef gMidi;
static MIDIPortRef gMidiIn, gMidiOut;
static MIDIEndpointRef gXoneDst;   // where the Xone lights are driven from
static TDConfig gCfg;
static char gErr[128];
static int gOn;
static double gRate = 96000;

// MIDI to audio: fader targets (0..1) as atomic floats
static _Atomic float aFader[2] = {0.f, 0.f};
static _Atomic float aEq[2][3] = {{64.f, 64.f, 64.f}, {64.f, 64.f, 64.f}};   // High, Mid, Low (0..127, center 64)
static _Atomic float aXf = 0.5f, aMaster = 0.f;   // master gain in dB
static _Atomic int aCue[2], aMidiCh = 15;      // Xone MIDI channel (from 0), learned from what it sends
static _Atomic uint32_t aOver, aMidi, aBlocks;
static _Atomic int aLost;                      // device gone (cable) or sample rate changed
// audio to UI: peaks (a loose max; missing one update does not matter)
static _Atomic float aLimMin = 1.f;                // deepest limiter reduction since the last read
static _Atomic float aInPeak[TD_MAX_CH], aOutPeak[2], aCuePeak[2];
static int gInCh, gOutCh, gLatIn, gLatOut, gBuf;

// audio thread only
static float gGain[2], gCueG[2], gEqG[2][3];   // smoothed gains
static float gMasterG = 1.f;
static Lim gLim;
static EqCoef gEqC;
static EqState gEqS[2][2];                    // [deck][L, R]
static float gCoef;          // smoothing coefficient (~10 ms)

static void peakMax(_Atomic float *p, float v) {
    float o = atomic_load_explicit(p, memory_order_relaxed);
    if (v > o) atomic_store_explicit(p, v, memory_order_relaxed);
}

// finds channel c (from 0), interleaved or one buffer per channel
static inline const float *chPtr(const AudioBufferList *l, int c, int *stride) {
    for (UInt32 b = 0; b < l->mNumberBuffers; ++b) {
        int n = (int)l->mBuffers[b].mNumberChannels;
        if (c < n) { *stride = n; return (const float *)l->mBuffers[b].mData + c; }
        c -= n;
    }
    return NULL;
}

static OSStatus ioProc(AudioObjectID dev, const AudioTimeStamp *now, const AudioBufferList *in,
                       const AudioTimeStamp *inTime, AudioBufferList *out, const AudioTimeStamp *outTime,
                       void *ud) {
    (void)dev; (void)now; (void)inTime; (void)outTime; (void)ud;
    // block size, from the output
    if (!out || out->mNumberBuffers == 0) return noErr;
    int frames = (int)(out->mBuffers[0].mDataByteSize / (sizeof(float) * out->mBuffers[0].mNumberChannels));

    const float *src[2][2];
    int st[2][2] = {{1, 1}, {1, 1}};
    for (int d = 0; d < 2; ++d)
        for (int c = 0; c < 2; ++c) src[d][c] = in ? chPtr(in, (d ? gCfg.in2 : gCfg.in1) - 1 + c, &st[d][c]) : NULL;

    // peaks of every input (helps to find the turntables)
    if (in) {
        int c = 0;
        for (UInt32 b = 0; b < in->mNumberBuffers; ++b) {
            int n = (int)in->mBuffers[b].mNumberChannels;
            const float *p = in->mBuffers[b].mData;
            int fr = (int)(in->mBuffers[b].mDataByteSize / (sizeof(float) * (n ? n : 1)));
            for (int k = 0; k < n && c + k < TD_MAX_CH; ++k) {
                float m = 0;
                for (int i = 0; i < fr; ++i) { float v = fabsf(p[i * n + k]); if (v > m) m = v; }
                peakMax(&aInPeak[c + k], m);
            }
            c += n;
        }
    }

    atomic_fetch_add_explicit(&aBlocks, 1, memory_order_relaxed);
    float tg[2], tc[2], te[2][3];   // targets: volume (fader times crossfader), cue and EQ
    float xf = atomic_load_explicit(&aXf, memory_order_relaxed);
    for (int d = 0; d < 2; ++d) {
        float f = atomic_load_explicit(&aFader[d], memory_order_relaxed);
        tg[d] = faderGain(f) * xfGain(xf, d);
        tc[d] = atomic_load_explicit(&aCue[d], memory_order_relaxed) ? 1.f : 0.f;
        for (int b = 0; b < 3; ++b) te[d][b] = eqGain(atomic_load_explicit(&aEq[d][b], memory_order_relaxed));
    }

    int so[2] = {1, 1}, sq[2] = {1, 1};
    float *mo[2], *co[2], pm[2] = {0, 0}, pc[2] = {0, 0}, k = gCoef;
    for (UInt32 b = 0; b < out->mNumberBuffers; ++b) memset(out->mBuffers[b].mData, 0, out->mBuffers[b].mDataByteSize);
    for (int c = 0; c < 2; ++c) {
        mo[c] = (float *)chPtr(out, gCfg.out - 1 + c, &so[c]);
        co[c] = gCfg.cue > 0 ? (float *)chPtr(out, gCfg.cue - 1 + c, &sq[c]) : NULL;
    }
    float tm = powf(10.f, atomic_load_explicit(&aMaster, memory_order_relaxed) / 20.f), gr = 1.f;
    for (int i = 0; i < frames; ++i) {
        float m[2] = {0, 0}, q[2] = {0, 0};
        for (int d = 0; d < 2; ++d) {
            gGain[d] += (tg[d] - gGain[d]) * k;
            gCueG[d] += (tc[d] - gCueG[d]) * k;
            for (int b = 0; b < 3; ++b) gEqG[d][b] += (te[d][b] - gEqG[d][b]) * k;
            for (int c = 0; c < 2; ++c) {
                float x = src[d][c] ? src[d][c][i * st[d][c]] : 0.f;
                float y = (float)eqRun(&gEqC, &gEqS[d][c], x, gEqG[d]);
                q[c] += gCueG[d] * y;      // cue: after the EQ, before fader and crossfader
                m[c] += gGain[d] * y;
            }
        }
        gMasterG += (tm - gMasterG) * k;
        m[0] *= gMasterG; m[1] *= gMasterG;
        gr = fminf(gr, limRun(&gLim, m, q));
        for (int c = 0; c < 2; ++c) {
            m[c] = fminf(1.f, fmaxf(-1.f, m[c]));
            q[c] = fminf(1.f, fmaxf(-1.f, q[c]));
            if (mo[c]) mo[c][i * so[c]] = m[c];
            if (co[c]) co[c][i * sq[c]] = q[c];
            pm[c] = fmaxf(pm[c], fabsf(m[c]));
            pc[c] = fmaxf(pc[c], fabsf(q[c]));
        }
    }
    if (gr < atomic_load_explicit(&aLimMin, memory_order_relaxed)) atomic_store_explicit(&aLimMin, gr, memory_order_relaxed);
    for (int c = 0; c < 2; ++c) { peakMax(&aOutPeak[c], pm[c]); peakMax(&aCuePeak[c], pc[c]); }
    return noErr;
}

// ---------- MIDI ----------
// Lights: per the manual (p. 13) each ring toggles on every Note On of its own button's note.
static const uint8_t kCueNote[2][2] = {{70, 38}, {55, 23}};   // [deck][normal layer, SHIFT]
static void cueLight(int d) {
    if (!gXoneDst || !gMidiOut) return;
    uint8_t msg[3] = {(uint8_t)(0x90 | atomic_load(&aMidiCh)), kCueNote[d][0], 127};
    MIDIPacketList pl;
    MIDIPacket *p = MIDIPacketListInit(&pl);
    if (MIDIPacketListAdd(&pl, sizeof pl, p, 0, 3, msg)) MIDISend(gMidiOut, gXoneDst, &pl);
}
void td_cue(int d) { atomic_fetch_xor(&aCue[d], 1); cueLight(d); }

// High encoder: relative steps, about one turn each way, stops at the center (0 dB)
static void encHigh(int d, int steps) {
    float v = atomic_load(&aEq[d][0]), n = v + 3.f * steps;
    if ((v < 64.f && n > 64.f) || (v > 64.f && n < 64.f)) n = 64.f;
    atomic_store(&aEq[d][0], n < 0.f ? 0.f : n > 127.f ? 127.f : n);
}

// encoder next to the jog wheel: master gain, 0.5 dB per step, stops at 0 dB
static void encMaster(int steps) {
    float v = atomic_load(&aMaster), n = v + 0.5f * steps;
    if ((v < 0.f && n > 0.f) || (v > 0.f && n < 0.f)) n = 0.f;
    atomic_store(&aMaster, n < -24.f ? -24.f : n > 12.f ? 12.f : n);
}

static void onCC(int cc, int v) {
    float x = v / 127.f;
    // both Xone layers (normal and SHIFT) do the same
    if (cc == 31 || cc == 19) atomic_store(&aFader[0], x);
    else if (cc == 30 || cc == 18) atomic_store(&aFader[1], x);
    else if (cc == 21 || cc == 9)  atomic_store(&aEq[0][1], (float)v);   // upper pots: Mid
    else if (cc == 23 || cc == 11) atomic_store(&aEq[1][1], (float)v);
    else if (cc == 20 || cc == 8)  atomic_store(&aEq[0][2], (float)v);   // lower pots: Low
    else if (cc == 22 || cc == 10) atomic_store(&aEq[1][2], (float)v);
    else if (cc == 44 || cc == 36) encMaster(v < 64 ? v : v - 128);
    else if (cc == 5) atomic_store(&aXf, v == 63 || v == 64 ? 0.5f : x);
    else if (cc == 40 || cc == 32) encHigh(0, v < 64 ? v : v - 128);     // Map 2: two's complement
    else if (cc == 41 || cc == 33) encHigh(1, v < 64 ? v : v - 128);
}

static void onNote(int n) {
    static const uint8_t push[2][2] = {{60, 28}, {46, 14}}, step[2] = {97, 89};   // step: Map 1
    for (int d = 0; d < 2; ++d)
        for (int l = 0; l < 2; ++l) {
            if (n == push[d][l]) atomic_store(&aEq[d][0], 64.f);
            else if (n == kCueNote[d][l]) td_cue(d);
            else if (n == step[l] + 2 * d) encHigh(d, -1);
            else if (n == step[l] + 2 * d + 1) encHigh(d, +1);
        }
}

static void midiRead(const MIDIPacketList *pl, void *a, void *b) {
    (void)a; (void)b;
    const MIDIPacket *p = &pl->packet[0];
    for (UInt32 n = 0; n < pl->numPackets; ++n) {
        int i = 0, len = p->length;
        while (i < len) {
            uint8_t s = p->data[i];
            if (s >= 0xF8) { i += 1; continue; }                       // clock and real time
            if (!(s & 0x80)) { i += 1; continue; }                     // stray data (no running status)
            int t = s & 0xF0, sz = (t == 0xC0 || t == 0xD0) ? 2 : (s == 0xF0 ? len - i : 3);
            if ((t == 0xB0 || t == 0x90) && i + 2 < len) {
                atomic_store(&aMidiCh, s & 0x0F);
                if (t == 0xB0) onCC(p->data[i + 1], p->data[i + 2]);
                else if (p->data[i + 2]) onNote(p->data[i + 1]);
                atomic_fetch_add(&aMidi, 1);
            }
            i += sz;
        }
        p = MIDIPacketNext(p);
    }
}

static int isXone(MIDIEndpointRef e) {
    CFStringRef s = NULL; char nm[256] = "";
    MIDIObjectGetStringProperty(e, kMIDIPropertyDisplayName, &s);
    if (s) { CFStringGetCString(s, nm, sizeof nm, kCFStringEncodingUTF8); CFRelease(s); }
    return strstr(nm, "Xone") != NULL;
}

// Xone only: other MIDI gear on the Mac must not move the mixer
static void midiConnect(void) {
    MIDIEndpointRef dst = 0;
    ItemCount n = MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < n && !dst; ++i) if (isXone(MIDIGetDestination(i))) dst = MIDIGetDestination(i);
    gXoneDst = dst;
    n = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < n; ++i) {
        MIDIEndpointRef e = MIDIGetSource(i);
        if (!isXone(e)) continue;
        MIDIPortDisconnectSource(gMidiIn, e);      // never connect the same source twice
        MIDIPortConnectSource(gMidiIn, e, NULL);
    }
}
static void midiNotify(const MIDINotification *m, void *ud) {
    (void)ud;
    if (m->messageID == kMIDIMsgSetupChanged) midiConnect();   // cable out or back in
}
void td_midi_init(void) {
    if (gMidi || MIDIClientCreate(CFSTR("twodecks"), midiNotify, NULL, &gMidi)) return;
    if (MIDIOutputPortCreate(gMidi, CFSTR("out"), &gMidiOut)) gMidiOut = 0;
    if (MIDIInputPortCreate(gMidi, CFSTR("in"), midiRead, NULL, &gMidiIn)) return;
    midiConnect();
}

// ---------- device ----------
static UInt32 getU32(AudioObjectID o, AudioObjectPropertySelector s, AudioObjectPropertyScope sc) {
    AudioObjectPropertyAddress a = {s, sc, kAudioObjectPropertyElementMain};
    UInt32 v = 0, sz = sizeof v;
    AudioObjectGetPropertyData(o, &a, 0, NULL, &sz, &v);
    return v;
}

static int chCount(AudioObjectID d, AudioObjectPropertyScope sc) {
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreamConfiguration, sc, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    if (AudioObjectGetPropertyDataSize(d, &a, 0, NULL, &sz)) return 0;
    AudioBufferList *l = malloc(sz);
    int n = 0;
    if (!AudioObjectGetPropertyData(d, &a, 0, NULL, &sz, l))
        for (UInt32 i = 0; i < l->mNumberBuffers; ++i) n += (int)l->mBuffers[i].mNumberChannels;
    free(l);
    return n;
}

static void devName(AudioObjectID d, char *buf, size_t n) {
    AudioObjectPropertyAddress a = {kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    CFStringRef s = NULL; UInt32 sz = sizeof s;
    buf[0] = 0;
    if (!AudioObjectGetPropertyData(d, &a, 0, NULL, &sz, &s) && s) { CFStringGetCString(s, buf, (CFIndex)n, kCFStringEncodingUTF8); CFRelease(s); }
}

static int devices(AudioObjectID *ids, int max) {
    AudioObjectPropertyAddress a = {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 sz = 0;
    AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &sz);
    if (sz > max * sizeof(AudioObjectID)) sz = max * sizeof(AudioObjectID);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &sz, ids);
    return (int)(sz / sizeof(AudioObjectID));
}

int td_list(void) {
    AudioObjectID ids[64]; int n = devices(ids, 64);
    printf("Audio devices:\n");
    for (int i = 0; i < n; ++i) {
        char nm[256]; devName(ids[i], nm, sizeof nm);
        Float64 sr = 0; UInt32 sz = sizeof sr;
        AudioObjectPropertyAddress a = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectGetPropertyData(ids[i], &a, 0, NULL, &sz, &sr);
        printf("  %-40s in %2d  out %2d  %.0f Hz\n", nm, chCount(ids[i], kAudioObjectPropertyScopeInput),
               chCount(ids[i], kAudioObjectPropertyScopeOutput), sr);
    }
    printf("MIDI sources:\n");
    ItemCount m = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < m; ++i) {
        CFStringRef s = NULL; char nm[256] = "";
        MIDIObjectGetStringProperty(MIDIGetSource(i), kMIDIPropertyDisplayName, &s);
        if (s) { CFStringGetCString(s, nm, sizeof nm, kCFStringEncodingUTF8); CFRelease(s); }
        printf("  %s\n", nm);
    }
    printf("Xone MIDI output (lights): ");
    int found = 0;
    for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); ++i) found |= isXone(MIDIGetDestination(i));
    printf(found ? "yes\n" : "no\n");
    return 0;
}

static OSStatus onOverload(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *ud) {
    (void)o; (void)n; (void)a; (void)ud;
    atomic_fetch_add(&aOver, 1);
    return noErr;
}

static AudioObjectID findDevice(const char *name) {
    AudioObjectID ids[64]; int n = devices(ids, 64);
    for (int i = 0; i < n; ++i) {
        char nm[256]; devName(ids[i], nm, sizeof nm);
        if (name && !strstr(nm, name)) continue;
        if (chCount(ids[i], kAudioObjectPropertyScopeInput) >= 2 && chCount(ids[i], kAudioObjectPropertyScopeOutput) >= 2) return ids[i];
    }
    return 0;
}
int td_present(const char *name) { return findDevice(name) != 0; }

static OSStatus onChange(AudioObjectID o, UInt32 n, const AudioObjectPropertyAddress *a, void *ud) {
    (void)ud;
    for (UInt32 i = 0; i < n; ++i) {
        if (a[i].mSelector == kAudioDevicePropertyDeviceIsAlive && !getU32(o, a[i].mSelector, a[i].mScope)) atomic_store(&aLost, 1);
        if (a[i].mSelector == kAudioDevicePropertyNominalSampleRate) {
            Float64 sr = 0; UInt32 sz = sizeof sr;
            if (!AudioObjectGetPropertyData(o, &a[i], 0, NULL, &sz, &sr) && sr > 0 && sr != gRate) atomic_store(&aLost, 1);
        }
    }
    return noErr;
}
static void listen(int on) {
    static const AudioObjectPropertySelector sel[3] = {kAudioDeviceProcessorOverload, kAudioDevicePropertyDeviceIsAlive, kAudioDevicePropertyNominalSampleRate};
    for (int i = 0; i < 3; ++i) {
        AudioObjectPropertyAddress a = {sel[i], kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        if (on) AudioObjectAddPropertyListener(gDev, &a, i ? onChange : onOverload, NULL);
        else AudioObjectRemovePropertyListener(gDev, &a, i ? onChange : onOverload, NULL);
    }
}

int td_start(const TDConfig *cfg) {
    td_stop();
    atomic_store(&aLost, 0);
    gErr[0] = 0;
    gCfg = *cfg;
    gDev = findDevice(cfg->device);
    if (!gDev) { snprintf(gErr, sizeof gErr, "Xone:2D not found"); fprintf(stderr, "%s\n", gErr); return 1; }
    gInCh = chCount(gDev, kAudioObjectPropertyScopeInput);
    gOutCh = chCount(gDev, kAudioObjectPropertyScopeOutput);
    if (cfg->in1 + 1 > gInCh || cfg->in2 + 1 > gInCh || cfg->out + 1 > gOutCh || cfg->cue + 1 > gOutCh) { snprintf(gErr, sizeof gErr, "Channel not on the device"); fprintf(stderr, "%s\n", gErr); return 1; }

    if (cfg->buffer > 0) {
        UInt32 b = (UInt32)cfg->buffer;
        AudioObjectPropertyAddress a = {kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectSetPropertyData(gDev, &a, 0, NULL, sizeof b, &b);
    }
    gBuf = (int)getU32(gDev, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal);
    {
        Float64 sr = 0; UInt32 sz = sizeof sr;
        AudioObjectPropertyAddress a = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        AudioObjectGetPropertyData(gDev, &a, 0, NULL, &sz, &sr);
        if (sr > 0) gRate = sr;
    }
    gLatIn = (int)(getU32(gDev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeInput) +
                   getU32(gDev, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeInput)) + gBuf;
    gLatOut = (int)(getU32(gDev, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput) +
                    getU32(gDev, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput)) + gBuf;

    gCoef = (float)(1.0 - exp(-1.0 / (0.010 * gRate)));
    memset(gGain, 0, sizeof gGain); memset(gCueG, 0, sizeof gCueG);
    memset(gEqS, 0, sizeof gEqS);
    eqDesign(&gEqC, gRate);
    limInit(&gLim, gRate);
    gLatOut += gLim.w - 1;
    for (int d = 0; d < 2; ++d) for (int b = 0; b < 3; ++b) gEqG[d][b] = eqGain(atomic_load(&aEq[d][b]));

    listen(1);
    if (AudioDeviceCreateIOProcID(gDev, ioProc, NULL, &gProc)) { snprintf(gErr, sizeof gErr, "Audio could not open"); fprintf(stderr, "%s\n", gErr); return 1; }
    OSStatus e = AudioDeviceStart(gDev, gProc);
    if (e) { snprintf(gErr, sizeof gErr, "Audio could not start (%d)", (int)e); fprintf(stderr, "%s\n", gErr); AudioDeviceDestroyIOProcID(gDev, gProc); gProc = NULL; return 1; }
    gOn = 1;
    return 0;
}

void td_stop(void) {
    if (gDev) listen(0);
    gOn = 0;
    if (gDev && gProc) { AudioDeviceStop(gDev, gProc); AudioDeviceDestroyIOProcID(gDev, gProc); gProc = NULL; }
    gDev = 0;
}

void td_shutdown(void) {
    for (int d = 0; d < 2; ++d) if (atomic_load(&aCue[d])) td_cue(d);
    td_stop();
}

void td_state(TDState *s) {
    memset(s, 0, sizeof *s);
    s->rate = gRate; s->buffer = gBuf; s->inCh = gInCh; s->outCh = gOutCh; s->latIn = gLatIn; s->latOut = gLatOut;
    for (int i = 0; i < TD_MAX_CH; ++i) s->inPeak[i] = atomic_exchange(&aInPeak[i], 0.f);
    for (int i = 0; i < 2; ++i) { s->outPeak[i] = atomic_exchange(&aOutPeak[i], 0.f); s->cuePeak[i] = atomic_exchange(&aCuePeak[i], 0.f); }
    s->fader[0] = atomic_load(&aFader[0]); s->fader[1] = atomic_load(&aFader[1]);
    for (int d = 0; d < 2; ++d) { s->cue[d] = atomic_load(&aCue[d]); for (int b = 0; b < 3; ++b) s->eq[3 * d + b] = atomic_load(&aEq[d][b]); }
    s->xfader = atomic_load(&aXf); s->lights = gXoneDst != 0;
    s->lost = atomic_load(&aLost); s->blocks = atomic_load(&aBlocks);
    s->masterDb = atomic_load(&aMaster); s->limiter = atomic_exchange(&aLimMin, 1.f);
    s->overloads = atomic_load(&aOver); s->midiCount = atomic_load(&aMidi);
}

const char *td_error(void) { return gErr; }
int td_running(void) { return gOn; }
