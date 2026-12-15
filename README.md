# ProRef

A reference-matching and mastering plug-in by AnyMeans Audio. VST3 (macOS, Windows) and Audio Unit (macOS).

One plug-in for four jobs: A/B referencing at matched loudness, a spectrum overlay of your mix against the reference, matching (tone, dynamics, stereo, phase) with an Amount control for each, and a true-peak limiter to finish.

## Status

Milestone 1 of 8: referencing. The plug-in is a complete referencing tool with no latency:

- eight reference slots (WAV, AIFF, FLAC, Ogg), loaded by the Load key or by dropping files on the window, with a region chosen on the waveform;
- instant A/B at matched loudness, click-free, with a trim on top; A, your mix, passes through bit for bit;
- loudness (short-term, integrated, range), true peak and peak-to-loudness ratio for both sides;
- an analyzer with your mix and the reference over each other, and the gap between them shaded.

It saves all of that with the session, checks a licence key against the AnyMeans store, and checks for updates. No module of the processing chain is in the build yet: each arrives in its own milestone, finished, or not at all.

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
| `PROREF_BUILD_TOOLS` | `ON` | Build `ProRefSnapshot`, which draws the interface to PNG files |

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
| `tools/` | The CPU benchmark, the snapshot tool, signing, legal texts |
| `installer/`, `legal/` | The installers and the texts they show |

## Licence

Proprietary. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
