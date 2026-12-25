# ProRef

A reference-matching and mastering plug-in by AnyMeans Audio. VST3 (macOS, Windows) and Audio Unit (macOS).

One plug-in for four jobs: A/B referencing at matched loudness, a spectrum overlay of your mix against the reference, matching (tone, dynamics, stereo, phase) with an Amount control for each, and a true-peak limiter to finish.

## Status

Milestone 3 of 8: referencing, the EQ match and the dynamics match.

- eight reference slots (WAV, AIFF, FLAC, Ogg), loaded by the Load key or by dropping files on the window, with a region chosen on the waveform;
- instant A/B at matched loudness, click-free, with a trim on top;
- loudness (short-term, integrated, range), true peak and peak-to-loudness ratio for both sides;
- an analyzer with your mix and the reference over each other, and the gap between them shaded;
- **MATCH**, the tone: an EQ made from the last minute of your mix and the reference's region, scaled by one Tone knob (50 % as a session opens), with its curve on the analyzer, a Smooth control, and a handle at each end of the range it works in;
- **MATCH**, the dynamics: the same press also measures how the level moves in four bands (they cross at 120 Hz, 800 Hz and 5 kHz), in the last minute of your mix and in the reference's region. A moment later (the read-out under the key says MATCHING meanwhile) each band has a curve that compresses or expands it towards the reference, and a setting for how hard its hits land, both scaled by one Dynamics knob (40 % as a session opens). Each band is given back its own loudness: on the output a band stays within about 0.35 dB of where it was with the Dynamics knob at 40 %, and about 0.9 dB at 100 %. Inside a band the balance can still shift, most of all between kick and bass: by up to about 1 dB in a third octave at 40 %, and up to about 4 dB at 100 %. Four bars show what each band is being given as it plays. The dynamics need 10 seconds of your mix and 10 seconds of the reference's region, and the window says so when there is less;
- two latency modes: Mastering is linear phase (128 ms of latency at 48 kHz, reported to the host), Low latency is minimum phase with no latency at all.

With both knobs at nothing, or both modules switched off, your mix passes through bit for bit, as late as the latency mode says. There is one exception, in Low latency mode once there is a match: the four bands are then split and added up again without delay, which keeps the level at every frequency (within 0.05 dB) and turns the phase, so "off" is no longer your mix bit for bit. On four rare actions in that mode (a match arriving, CLEAR MATCH, the host's bypass, a change of latency mode) there is a brief dip near 105 Hz, 790 Hz and 5.8 kHz, for the middle of one fade of 30 ms.

Three things to know about the dynamics match:

- For dynamics, pick the part of the reference that matches what you played. A whole song as the region puts its quiet passages into the match, and the quiet passages of your mix can then be turned down or up, by up to 12 dB with the Dynamics knob at 100 %. FIND LOUDEST puts the region on the loudest twenty seconds.
- Press MATCH again after changing the level that goes into the plug-in. Each band's curve is tied to the level your mix had when MATCH was pressed: 3 dB more into the plug-in is about 0.4 dB less out of a band that is compressed 2:1 (and 3 dB less is about 0.5 dB more), with the knob at 40 %.
- A click or a glitch in the last minute of your mix changes the dynamics match: press MATCH again after a clean minute. (Anything over +40 dBFS, or that is not a number at all, is left out by the plug-in itself.)

It saves all of that with the session, both halves of the match included. Two things to know about saving: an Audio Unit host (Logic, GarageBand, MainStage) cannot be told that a match or a reference has changed the project, so save it yourself before you close it there (a VST3 host is told); and a save made while the read-out still says MATCHING waits a second and a half for the dynamics, then holds the EQ alone, so at high sample rates save once MATCHING has gone. It checks a licence key against the AnyMeans store, and checks for updates. The other modules of the processing chain are not in the build yet: each arrives in its own milestone, finished, or not at all.

The build plan, with the architecture, the DSP choices, the test plan and the milestones, is in [docs/BUILD_PLAN.md](docs/BUILD_PLAN.md).

## Building

CMake 3.22 or later and a C++17 compiler. JUCE 8.0.18 is downloaded when the build is configured.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Every push is built, tested, validated (pluginval at strictness 10, Apple's `auval`), signed, notarised and packaged by GitHub Actions: [.github/workflows/build.yml](.github/workflows/build.yml).

| Option | Default | Meaning |
| --- | --- | --- |
| `PROREF_REQUIRE_ACTIVATION` | `ON` | Lock the plug-in until this computer is activated with a licence key ([docs/ACTIVATION.md](docs/ACTIVATION.md)) |
| `PROREF_BUILD_TESTS` | `ON` | Build `ProRefTests` and the CPU benchmark `ProRefBench` |
| `PROREF_BUILD_TOOLS` | `ON` | Build `ProRefSnapshot`, which draws the interface to PNG files, and `ProRefClips`, which renders before/after clips through the plug-in |

## What is where

| Path | Holds |
| --- | --- |
| `src/PluginProcessor.*`, `src/Parameters.*` | The plug-in and its parameters |
| `src/dsp/` | Loudness and true peak, spectra, resampling, FFT, the EQ's filter, the band split, the dynamics and their solver |
| `src/reference/` | Reference files: loading, slots, regions, the player |
| `src/engine/` | The measuring thread, the A/B switch, the capture of your mix, the two halves of MATCH, and what passes audio between threads |
| `src/ui/` | The window and the Ember skin shared by the AnyMeans plug-ins |
| `src/licensing/`, `src/update/` | Licence activation and the daily update check |
| `tests/` | The tests: the processor as a host drives it, activation, updates, the window |
| `tools/` | The CPU benchmark, the snapshot and listening tools, signing, legal texts |
| `installer/`, `legal/` | The installers and the texts they show |

## Licence

Proprietary. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
