# Xone:2D on the Mac

The Allen & Heath Xone:2D working on a current Mac: **sound card, MIDI and a two-deck mixer app**.

| | Status |
|---|---|
| Sound card | Works on Apple Silicon through [Ozzy](https://github.com/mischa85/Ozzy), an open source driver by mischa85: 8 inputs, 8 outputs |
| MIDI | Works over the same USB cable, also through Ozzy: faders, knobs, buttons and the lit cue buttons |
| TwoDecks, the app in this repository | Mixes two turntables using the Xone's own faders and knobs |

The Xone:2D is a MIDI controller with a sound card and two phono inputs, but it does not mix on its own. TwoDecks takes
the two turntables from its inputs, mixes them, and sends the result back to its outputs. It lives in the menu bar. No
DAW needed.

<img src="docs/panel.png" width="296" alt="The TwoDecks panel: two decks with EQ, fader and cue, master and headphones">

**This is an open, early project, not a finished product.** It has been played with records on one Mac and one Xone:2D.
Ideas, tests on other setups and pull requests are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md).

## What it does

- Two decks, each with a 3-band EQ (full kill to +6 dB), a fader and a headphone cue
- Faders with 100% at the middle of the travel and up to +12 dB above it, to match quiet and loud records
- Crossfader, with both decks full in the middle
- Master gain and a limiter with 1 ms of lookahead
- Reconnects by itself when the USB cable comes back
- Meters for everything, plus a counter of audio overloads

The faders' extra gain, the master gain, the limiter and the reconnection are new and have had little testing so far.

## What you need

- A Mac with macOS 13 or later and Apple's Command Line Tools (`xcode-select --install`). Xcode is not needed.
- A Xone:2D.
- The [Ozzy](https://github.com/mischa85/Ozzy) driver. Its support for the Xone:2D is experimental. Install it first and
  check that the Xone shows up in Audio MIDI Setup. Ozzy is a separate project and is not included here.

## Build and run

```sh
./scripts/build.sh
open build/TwoDecks.app
```

macOS asks for microphone access: that is how an app reads audio inputs. Allow it, then click the dial icon in the menu
bar. The footer should say **Running**.

**Start with your speakers turned down.** The app only learns where a fader or knob is once you move it, so move each one
once after opening.

There is also a command line version, `build/twodecks`, that prints levels twice a second. `build/twodecks list` shows
your devices.

## Connections

| Xone:2D | Use |
|---|---|
| Inputs 1-2 and 3-4 | Turntables 1 and 2 (phono/line switch on the back) |
| Outputs 1-2 | Master |
| Outputs 3-4 | Headphone cue: press **SC OUT 3-4** in the Monitor section |

Inputs and outputs can be changed in the panel.

## Controls

| Control | Columns 1 and 2 (decks) | MIDI |
|---|---|---|
| Encoder | High; push for 0 dB | CC 40, 41; push C3, A#1 |
| Upper pot | Mid | CC 21, 23 |
| Lower pot | Low | CC 20, 22 |
| Fader | Volume: middle is 100%, top is +12 dB | CC 31, 30 |
| Lit button | Headphone cue, after the EQ and before the fader | A#3, G2 |

The encoder next to the jog wheel (CC 44) is the master gain, away from the faders on purpose, so a stray hand does not
change it. The crossfader is CC 5. Both Xone MIDI maps and the SHIFT layer work, on any MIDI channel.

**Still free:** the three buttons under each fader, columns 3 and 4, and the jog wheel.

## How it is built

| File | What is in it |
|---|---|
| `src/dsp.h` | The math: EQ, curves, limiter. No globals, no allocation |
| `src/engine.c` | CoreAudio and CoreMIDI. One IOProc on the device, so inputs and outputs share a clock |
| `src/App.swift` | The menu bar panel, in SwiftUI |
| `src/cli.c` | The command line version |
| `tests/dsp_test.c` | Checks the math with numbers, no hardware needed: `./scripts/test.sh` |

## Known issues

- Once, on one Mac, CoreAudio stopped opening new audio in every app after TwoDecks was closed while running. The cause
  is not known. Restarting it fixed the problem: `sudo killall coreaudiod`.
- The app is signed ad hoc, so macOS may ask for microphone access again after each build.
- The cue lights toggle on each MIDI note, as the manual describes. They could end up inverted.

## License

[MIT](LICENSE). Made by offtone.

Xone and Allen & Heath are trademarks of their owner. This project is not affiliated with or endorsed by Allen & Heath.
