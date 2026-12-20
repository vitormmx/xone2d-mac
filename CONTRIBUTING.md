# Contributing

Ideas are as welcome as code. Open an issue and say what you would like to do with your records.

## Useful right now

- **Reports from other setups:** your Mac, macOS version, driver, sample rate, and whether you heard clicks or saw the
  overload counter go up. "It works" is a useful report too.
- **The free controls:** three buttons under each fader, columns 3 and 4, and the jog wheel. What would you put there?
- **Latency:** what is the lowest buffer that plays cleanly for you?

## Planned

- DJ filter (low-pass / high-pass)
- Delay and reverb with throws, maybe following the Xone's own BPM clock
- Recording sets of up to three hours

## Changing the code

1. `./scripts/test.sh` checks the math and `./scripts/build.sh` builds everything. Both run on each pull request.
2. Nothing in the audio callback may allocate, lock or wait.
3. Define times in ms and frequencies in Hz, never in samples: the sound must not change with the sample rate.
4. New math goes in `src/dsp.h`, with a check in `tests/dsp_test.c`.
5. For larger changes, open an issue first so nobody works twice.

`build/TwoDecks.app/Contents/MacOS/TwoDecks --snapshot panel.png` draws the panel with demo values, without opening audio.
