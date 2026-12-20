// TwoDecks: audio and MIDI engine (CoreAudio + CoreMIDI), no UI.
#pragma once
#include <stdint.h>

#define TD_MAX_CH 32

typedef struct {
    const char *device;   // part of the device name; NULL = first device with inputs and outputs
    int in1, in2;         // first (left) input of each deck, counting from 1
    int out;              // first (left) master output, counting from 1
    int cue;              // first (left) headphone cue output; 0 = none
    int buffer;           // frames per block requested from the device
} TDConfig;

int  td_list(void);                    // prints audio devices and MIDI sources
void td_midi_init(void);               // once, on the main thread (its run loop delivers the replug notice)
int  td_present(const char *device);   // is the device connected?
int  td_start(const TDConfig *cfg);    // 0 = ok
void td_stop(void);
void td_shutdown(void);               // turns the cues (and their lights) off and stops
void td_cue(int deck);                // toggles the headphone cue of a deck (0 or 1)
const char *td_error(void);           // last failure ("" = none)
int  td_running(void);

// state for the UI (loose reads, no locks)
typedef struct {
    double rate;
    int buffer, inCh, outCh;
    int latIn, latOut;                // frames: device latency + safety offset + block, each way
    float inPeak[TD_MAX_CH];          // peak since the last read
    float outPeak[2], cuePeak[2];
    float fader[2];                   // 0..1, as sent by the Xone
    float eq[6];                      // per deck: High, Mid, Low (0..127, center 64 = 0 dB)
    float xfader;                     // 0..1
    float masterDb, limiter;          // master gain; lowest limiter gain since the last read (1 = idle)
    int cue[2], lights;               // lights = the Xone MIDI output was found
    int lost;                         // device gone or sample rate changed: call td_start again
    uint32_t overloads, midiCount, blocks;   // blocks not moving = audio stopped
} TDState;
void td_state(TDState *s);            // copies, and clears the peaks
