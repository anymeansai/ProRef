# ProRef

A reference-matching and mastering plug-in by AnyMeans Audio. VST3 (macOS, Windows) and Audio Unit (macOS).

One plug-in for four jobs: A/B referencing at matched loudness, a spectrum overlay of your mix against the reference, matching (tone, dynamics, stereo, phase) with an Amount control for each, and a true-peak limiter to finish.

## Status

Milestone 2 of 8: referencing and the EQ match.

- eight reference slots (WAV, AIFF, FLAC, Ogg), loaded by the Load key or by dropping files on the window, with a region chosen on the waveform;
- instant A/B at matched loudness, click-free, with a trim on top;
- loudness (short-term, integrated, range), true peak and peak-to-loudness ratio for both sides;
- an analyzer with your mix and the reference over each other, and the gap between them shaded;
- **MATCH**: an EQ made from the last minute of your mix and the reference's region, scaled by one Tone knob (50 % as a session opens), with its curve on the analyzer, a Smooth control, and a handle at each end of the range it works in. Linear phase in Mastering mode (128 ms of latency at 48 kHz, reported to the host), minimum phase with no latency in Low latency mode.

With the Tone knob at nothing, or the EQ switched off, your mix passes through bit for bit (as late as the latency mode says). It saves all of that with the session, the match included, checks a licence key against the AnyMeans store, and checks for updates. The other modules of the processing chain are not in the build yet: each arrives in its own milestone, finished, or not at all.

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
| `src/dsp/` | Loudness and true peak, spectra, resampling, FFT |
| `src/reference/` | Reference files: loading, slots, regions, the player |
| `src/engine/` | The measuring thread, the A/B switch and what passes audio between threads |
| `src/ui/` | The window and the Ember skin shared by the AnyMeans plug-ins |
| `src/licensing/`, `src/update/` | Licence activation and the daily update check |
| `tests/` | The tests: the processor as a host drives it, activation, updates, the window |
| `tools/` | The CPU benchmark, the snapshot and listening tools, signing, legal texts |
| `installer/`, `legal/` | The installers and the texts they show |

## Licence

Proprietary. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
