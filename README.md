# ProRef

A reference-matching and mastering plug-in by AnyMeans Audio. VST3 (macOS, Windows) and Audio Unit (macOS).

One plug-in for four jobs: A/B referencing at matched loudness, a spectrum overlay of your mix against the reference, matching (tone, dynamics, stereo, phase) with an Amount control for each, and a true-peak limiter to finish.

## Status

Milestone 4 of 8: referencing, the EQ match, the dynamics match and the stereo match.

- eight reference slots (WAV, AIFF, FLAC, Ogg), loaded by the Load key or by dropping files on the window, with a region chosen on the waveform;
- instant A/B at matched loudness, click-free, with a trim on top;
- loudness (short-term, integrated, range), true peak and peak-to-loudness ratio for both sides;
- an analyzer with your mix and the reference over each other, and the gap between them shaded;
- **MATCH**, the tone: an EQ made from the last minute of your mix and the reference's region, scaled by one Tone knob (50 % as a session opens), with its curve on the analyzer, a Smooth control, and a handle at each end of the range it works in;
- **MATCH**, the dynamics: the same press also measures how the level moves in four bands (they cross at 120 Hz, 800 Hz and 5 kHz), in the last minute of your mix and in the reference's region. A moment later (the read-out under the key says MATCHING meanwhile) each band has a curve that compresses or expands it towards the reference, and a setting for how hard its hits land, both scaled by one Dynamics knob (40 % as a session opens). Each band is given back its own loudness: on the output a band stays within about 0.35 dB of where it was with the Dynamics knob at 40 %, and about 0.9 dB at 100 %. Inside a band the balance can still shift, most of all between kick and bass: by up to about 1 dB in a third octave at 40 %, and up to about 4 dB at 100 %. Four bars show what each band is being given as it plays. The dynamics need 10 seconds of your mix and 10 seconds of the reference's region, and the window says so when there is less;
- **MATCH**, the stereo width: the same press also measures how wide each of the four bands is, in your mix and in the reference's region. Wide means: how loud the side is (what differs between left and right) against the mid (what they share). With the dynamics' answer, each band's side gets one gain that turns it up or down towards the reference's width, scaled by one Stereo knob (50 % as a session opens, which is half of each gain's decibels). The gain does not move with the music, and only the side gets one: the mid, which is what a mono speaker plays, gets none. Four bars show what each band's side is given, a line beside MATCH says what held the match back where something did, and two rows in the meters show each band's width and the correlation of left and right, for your mix and for the reference;
- two latency modes: Mastering is linear phase (128 ms of latency at 48 kHz, reported to the host), Low latency is minimum phase with no latency at all.

With all three knobs at nothing, or all three modules switched off, your mix passes through bit for bit, as late as the latency mode says. There is one exception, in Low latency mode once there is a match: the four bands are then split and added up again without delay, which keeps the level at every frequency (within 0.05 dB) and turns the phase, so "off" is no longer your mix bit for bit. On four rare actions in that mode (a match arriving, CLEAR MATCH, the host's bypass, a change of latency mode) there is a brief dip near 105 Hz, 790 Hz and 5.8 kHz, for the middle of one fade of 30 ms.

Three things to know about the dynamics match:

- For dynamics, pick the part of the reference that matches what you played. A whole song as the region puts its quiet passages into the match, and the quiet passages of your mix can then be turned down or up, by up to 12 dB with the Dynamics knob at 100 %. FIND LOUDEST puts the region on the loudest twenty seconds.
- Press MATCH again after changing the level that goes into the plug-in. Each band's curve is tied to the level your mix had when MATCH was pressed: 3 dB more into the plug-in is about 0.4 dB less out of a band that is compressed 2:1 (and 3 dB less is about 0.5 dB more), with the knob at 40 %.
- A click or a glitch in the last minute of your mix changes the dynamics match, and can change the stereo match (a pop in one channel reads as width): press MATCH again after a clean minute. (Anything over +40 dBFS, or that is not a number at all, is left out by the plug-in itself.)

What the stereo match will not do, by design:

- It gives the low band (under 120 Hz) no gain above 0 dB: bass is narrowed towards a reference and not widened. The bands overlap, so a note just under 120 Hz still comes up with the band above it: by 2.3 dB at 100 Hz and by 0.4 dB at 60 Hz when that band is at its whole +6 dB, in Mastering.
- It turns no side up by more than 6 dB or down by more than 12 dB.
- It stops widening a band where too much of that band would go missing on a mono speaker, sooner in a lower band than in a higher one. The line beside MATCH then reads STEREO: HELD MONO-SAFE. This is held over all of what MATCH heard and in nine of ten of its three-second passages, not at every instant.
- It does not widen a mix that is mono or nearly so (STEREO: MIX IS NEAR MONO): a side gain cannot make width where there is none. A real stereo mix that is very narrow in every band gets the same line.
- It makes no stereo match from a reference that is mono or whose channels are out of phase, and it does not narrow a band of your mix whose side is as loud as its mid.
- It does not act on a difference under 0.3 dB between a band and the reference. Such a band can still be given a small gain: the bands overlap, and the gain keeps the band as wide as it was when a band beside it is moved. On test noise with the second band asked 5 dB wider, the low band was given 1.2 dB less side in Mastering and 1.6 dB less in Low latency, and a sound that only the low band carries is that much narrower. The tooltip of the four bars gives two figures for each band: "asked" is the difference that was measured, "given" is the gain that plays at 100 %.

Five things to know about the stereo match:

- It keeps your mix in mono and moves its level a little. A side gain is no part of the mono sum: with a stereo match, left and right together are what they are without one (in the listening clips, what differs lies 157 dB under the sum), once a change of the Dynamics key, or of the Dynamics knob to or from nothing, has settled (30 ms). But a band with more side is louder and one with less is quieter, and nothing makes up for it. In the clips a widened band came out 0.8 dB louder with the Stereo knob at 100 % and 0.3 dB at 50 %, and the whole mix 0.2 and 0.1 LU louder; a mix narrowed by 6 dB in every band came out 0.3 LU quieter at 100 %.
- Match like with like, and press MATCH again after a large move of Tone or Smooth. Each band has one width for all of what MATCH heard: a minute of chorus gives the chorus's width. And the widths are those of your mix as the EQ left it when MATCH was pressed: on the listening tool's song a 6 dB shelf set afterwards moved a band's width by up to 2.3 dB (a shelf from 200 Hz, in the low band), and by under 0.6 dB when it began at 450 Hz or higher.
- Use lossless references (WAV, AIFF, FLAC). A lossy file made at a low bit rate can have less side at the top than the master it was made from, and the match would then narrow your top towards it. The plug-in cannot tell.
- An instrument that sits in one speaker counts as width. Widening its band puts some of it into the other speaker, in opposite polarity: for 3 dB of widening, 15 dB under what stays in its own speaker, and the instrument is 1.75 dB louder in all. And widening brings up whatever is in the side: reverb, doubles, hiss that differs between the channels.
- The limits above were set by reasoning and by measuring made-up audio. They have not been tuned by ear on finished records yet.

It saves all of that with the session, the whole match included. Two things to know about saving: an Audio Unit host cannot be told that a match or a reference has changed the project, so save it yourself before you close it there (a VST3 host is told); and a save made while the read-out still says MATCHING waits a second and a half for the dynamics and the stereo match, then holds the EQ alone, so save once MATCHING has gone. (After a full minute of mix the answer took 1.5 to 2.1 seconds at 48 kHz on our build machine, 2.6 to 2.7 at 96 kHz and 5.4 to 6.4 at 192 kHz.) It checks a licence key against the AnyMeans store, and checks for updates. The other modules of the processing chain are not in the build yet: each arrives in its own milestone, finished, or not at all.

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
| `src/dsp/` | Loudness and true peak, spectra, resampling, FFT, the EQ's filter, the band split, the dynamics and their solver, the stereo match's solver, the width meter |
| `src/reference/` | Reference files: loading, slots, regions, the player |
| `src/engine/` | The measuring thread, the A/B switch, the capture of your mix, MATCH (the EQ, and the dynamics with the stereo match), and what passes audio between threads |
| `src/ui/` | The window and the Ember skin shared by the AnyMeans plug-ins |
| `src/licensing/`, `src/update/` | Licence activation and the daily update check |
| `tests/` | The tests: the processor as a host drives it, activation, updates, the window |
| `tools/` | The CPU benchmark, the snapshot and listening tools, signing, legal texts |
| `installer/`, `legal/` | The installers and the texts they show |

## Licence

Proprietary. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
