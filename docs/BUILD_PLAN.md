# ProRef build plan

Status: approved by the owner on 15 December 2026, with the recommendation taken for every open question (section 6). See the README for where the build stands.
"ProRef" is the working title taken from the repo name (see question Q4).

How to read this:

- **Finding** = taken from the documents in the uploaded zip.
- **Own design** = my choice, with the reason given. Nothing in the findings covers it, or the findings are too thin.
- **Public** = from a published standard or paper (ITU-R BS.1770-4, EBU R128 / Tech 3341 / 3342, and so on).

The six sections follow the order asked for: architecture, DSP, UI, milestones, tests, risks and questions.

---

## 0. What I read, and what I left closed

| Material | Read | Used for |
|---|---|---|
| `referencing-plugin-build-spec.md` (product brief) | all | referencing, meters, analyzer, player, state |
| `metric-ab-findings.md` | all | cross-check of the brief |
| `eq-build-spec.md` and its Python appendix | all | overlay, EQ match measurement and curve |
| Ozone specs 01–05, 08, 09; 07 (Imager, Impact); headings of 06 | all of those | match targets, dynamics, stereo, stems, limiter, shell |
| Ozone `BUILD-GUIDE.md` | all | build order, "where to beat it" list |
| `IRC5-behavior-report.md` (500 KB) | headings only | spec 09 already condenses it |
| Phixer `README`, `01`–`04` | all | phase alignment concepts |
| Phixer `raw/` (their binary, decompiled code, disassembly, extracted artwork) | **not opened** | nothing |
| Phixer `reference/cpp/phase_corrector.h`, `reference/phixer_ref.py` | **not opened** | nothing |
| AnyMeans store activation spec and public key | live from the store | licensing |
| Crème, ArtFreq, Vocalyst, macos-signing-kit | surveyed | build, CI, signing, licensing, skin |

Why the Phixer files stayed closed: the brief says clean-room. A port of a reconstruction of decompiled code, with every constant kept, is not clean-room. See risk R1.

---

## 1. Architecture

### 1.1 Stack (copied from Crème, the newest sibling)

- C++17, CMake 3.22, JUCE `8.0.18-security` by FetchContent, with the guard that the bundled VST3 SDK is 3.8.0 or later.
- Formats: VST3 on macOS and Windows, AU on macOS. Universal macOS binary, deployment target 10.15.
- `COMPANY_NAME "AnyMeans Audio"`, `BUNDLE_ID com.anymeans.proref`, manufacturer code `Anym`, plug-in code `PrRf`.
- Version set once in `project(ProRef VERSION x.y.z)`.
- Stereo in, stereo out only. No mono layout: every matching feature needs two channels.
- Sample rates 44.1 to 192 kHz. Any block size from 1 to 8192, changing at any time.
- Third-party code, all with notices in `THIRD_PARTY_NOTICES.md`: Monocypher (already used for licences), PFFFT for FFTs (JUCE's own FFT is slow on Windows), and a stem separator (question Q2).

### 1.2 Modules

| Module | Job | Thread |
|---|---|---|
| `ReferenceLibrary` | slots, file paths, content hashes, region, cached profiles | loader |
| `ReferencePlayer` | plays the active reference, loop region, play modes | audio reads, loader fills |
| `LoudnessMeter` ×2 | BS.1770 momentary, short-term, integrated, LRA, true peak, PSR | analysis |
| `SpectrumEngine` ×3 | live and long-term spectra for input, output, reference | analysis |
| `StereoAnalyzer` ×2 | correlation, balance, per-band mid/side, spectral correlation | analysis |
| `CaptureBuffer` | last 60 s of my input, for the match solve | audio writes, solver reads |
| `ProfileBuilder` | turns audio into a `Profile` (all measurements of one stretch of audio) | loader, solver |
| `StemSeparator` | reference → drums, bass, vocals, other; cached | separation (low priority) |
| `MatchSolver` | profile of mine + profile of reference → parameter set for every module | solver |
| `PhaseAlign` | STFT inter-channel phase correction | audio |
| `MatchEQ` | FIR built from the match curve | audio; kernel built on solver |
| `BandEngine` | one 4-band split shared by dynamics and stereo | audio |
| `DynamicsMatch` | per-band gain computer inside `BandEngine` | audio |
| `StereoMatch` | per-band side gain inside `BandEngine` | audio |
| `Limiter` | true-peak look-ahead limiter, last | audio |
| `ABSwitch` | crossfade A/B, match gains, monitor modes | audio |
| `Activation`, `UpdateChecker` | copied from Crème | worker, message |
| `Editor` (Ember skin) | drawing and controls | message |

### 1.3 Signal flow (audio thread, per block)

```
host in ──► tap IN ──► CaptureBuffer
        │
        ▼
   PhaseAlign ──► MatchEQ ──► BandEngine [ split ► DynamicsMatch ► StereoMatch ► sum ]
        │
        ▼
   output gain ──► Limiter ──► tap OUT ──► A
                                           │
reference file ──► ReferencePlayer ──► match gain ──► tap REF ──► B
                                           │
                              ABSwitch: crossfade(A, B) ──► monitor mode ──► host out
```

- Order reason: fix phase before anything measures or equalises; tone before dynamics; width after dynamics; the limiter is always last so nothing can exceed the ceiling.
- All three taps are analysed all the time, whichever side is audible. That is what makes the overlay possible (finding: brief §1.1).
- A is my processed mix. B is the reference, never processed, only gain-matched.

### 1.4 Threads

| Thread | Does | Never does |
|---|---|---|
| Audio | chain, player mixing, pushes samples into lock-free FIFOs | allocate, lock, file access, FFT for analysis, logging |
| Analysis (1) | drains the three taps; loudness, spectra, stereo; publishes snapshots | block the audio thread |
| Loader (1) | decode, resample, waveform overview, offline loudness, reference profiles, cache files | touch parameters |
| Separation (1, low priority) | stem separation of a reference, once per file | run on the audio thread |
| Solver (1) | match solve, FIR kernel builds | block audio or UI |
| Message (UI) | draws at 30 Hz from published snapshots | compute analysis |

- Results reach the UI as immutable snapshots swapped by atomic pointer (finding: brief §1.2).
- New parameter sets and FIR kernels reach the audio thread by pointer swap; old objects are freed off the audio thread. Every swap is crossfaded (finding: Ozone swaps Match EQ kernels with no crossfade and can click; we do not copy that).
- If an analysis FIFO overflows, the oldest audio is dropped and counted. The audio thread never waits.

### 1.5 How matching works (the central idea)

**Own design, based on the Ozone finding that its assistant solves offline on cached audio, module by module (spec 02 §3).**

1. The plug-in always keeps the last 60 s of my input in `CaptureBuffer` (23 MB at 48 kHz).
2. Pressing **MATCH** freezes that capture and starts the solver on its own thread.
3. The solver runs the capture through the chain offline, one module at a time, in chain order. For each module it measures the audio arriving at that module, compares it with the reference profile, sets that module, renders, and moves on.
4. The result is one static parameter set. It is crossfaded into the live chain.
5. Amount controls scale that parameter set. Moving an Amount never needs a new capture.

Why this design:

- Every target is solved on real rendered audio, so modules do not fight each other.
- It is deterministic, so CI can test it with synthetic signals and exact expected answers.
- Corrections are static, which is what a mastering engineer expects. Nothing drifts while the song plays.
- Before the first Match the plug-in is a transparent referencing tool.

### 1.6 Reference loading, separation, caching

**Loading (loader thread)**

1. Decode with JUCE's format readers: WAV, AIFF, FLAC, OGG, MP3; AAC/M4A through the OS decoders.
2. Resample to the session rate with a windowed-sinc resampler. Mono files are copied to both channels. More than two channels: rejected with a message.
3. Build the waveform overview (min/max per 10 ms) and the offline integrated loudness.
4. Hash the file bytes (SHA-256). The hash is the cache key.
5. Build the reference `Profile` for the whole file and for the selected region.

**Slots**: 8 reference slots (own design; question Q7). The active slot is held in memory at session rate. Other slots keep their profile and overview and reload in about a second when selected.

**Profile** (one struct, used for the reference, for my capture, and per stem):

- integrated and short-term loudness, LRA, true peak, PSR
- long-term power spectrum on a 256-point log grid, for L+R power, mid, and side
- 5th and 95th percentile spectrum (the natural spread of the reference, drawn as a band)
- per band (4 bands): level histogram, crest factor, fast/slow envelope contrast, mid/side ratio, correlation
- valid-frame count, so the UI can show confidence

**Region select**: one region per reference. It is both the loop you hear and the stretch that is analysed. Changing it rebuilds the region profile from memory in well under a second. A **Find loudest** button places a 20 s region on the loudest stretch by short-term loudness.

**Separation**: starts automatically after a reference loads, on the low-priority thread, with a progress readout. Global (non-stem) matching works straight away; stem-informed targets switch on when separation finishes.

**Cache** (per user, in the AnyMeans application-data folder, never in the session):

- `<hash>.profile`: profiles, about 100 KB.
- `<hash>.stems.flac`: four stereo stems, lossless, roughly 100–150 MB per reference. Least-recently-used files are deleted above a size cap (default 2 GB). A **Clear cache** entry sits in the gear menu.
- Keeping stem audio (not only measurements) is what makes phase 2 Stem Match possible without separating again.

**Session state** stores, per slot: path, hash, display name, region, gain, and the profile itself. If the file is missing on reload, the slot shows "offline": matching still works from the stored profile, only playback is unavailable (finding: brief §14, extended).

### 1.7 Latency budget

**Own design.** One rule: **latency depends only on the Latency Mode switch.** It never changes with bypass, power buttons, Amounts or Match. Bypassed modules are replaced by an equal delay (finding: Ozone build guide §7).

| Stage | Mastering mode (default), samples at 48 kHz | Low-latency mode |
|---|---|---|
| PhaseAlign (FFT 4096, hop 512, 4 hops look-ahead) | 6144 | unavailable (needs the STFT) |
| MatchEQ | 4095 (linear phase, 8191 taps) | 0 (minimum phase) |
| BandEngine split | 2047 (linear-phase FIR) | 0 (IIR, all-pass compensated) |
| Limiter look-ahead + true-peak detector | about 250 | about 75 |
| **Total** | **about 12,500 (260 ms)** | **about 75 (1.6 ms)** |

- FFT and FIR sizes double at 88.2/96 kHz and quadruple at 176.4/192 kHz, so latency in milliseconds stays the same.
- The exact number is reported with `setLatencySamples` in `prepareToPlay` and again only when Latency Mode changes.
- Verified by an impulse test at every sample rate (section 5).
- In Sync play mode the reference position is offset by the reported latency, so B stays lined up with the delayed A.
- For comparison: Ozone's IRC 5 limiter alone is 337 ms (finding: spec 09).

---

## 2. DSP choices per module

### 2.1 Loudness, true peak, dynamics readouts

All **public** (BS.1770-4, EBU Tech 3341/3342), as written out in the brief §8–9.

- K-weighting designed analytically at the session rate, 64-bit.
- Sub-blocks of 1/30 s; momentary = 400 ms, short-term = 3 s; gating blocks every 100 ms.
- Integrated: histogram, −70 LUFS absolute gate, −10 LU relative gate. LRA: −20 LU gate, 10th–95th percentile.
- True peak: BS.1770 Annex 2 4× polyphase below 88.2 kHz, 2× to 176.4 kHz, none above.
- PSR = 3 s peak − short-term; PLR = true-peak max − integrated.
- Conflict in the findings: Metric AB's PSR uses sample peak; the brief says true peak. **I follow the brief**, with sample peak as an option.
- Not copied: Ozone's Hann-smoothed momentary and short-term windows (spec 08 §4.5). We use the standard rectangles so readings agree with other meters.

### 2.2 Reference player

**Own design** (the brief says the commercial player was not analysed).

- Play modes: Latch (default; B advances only while audible), Cue (restart at region start on each switch), Sync (follows host timeline), Free.
- Region loop wraps with a 10 ms crossfade.
- Resampler: Kaiser-windowed sinc, 32 taps per phase, built once per file on the loader thread.

### 2.3 A/B switch and level match

- Crossfade 50 ms linear (finding: Metric AB default). Monitor modes Stereo / L / R / Mid / Side with a 10 ms crossfade.
- Match gain = difference of gated integrated loudness (finding: Metric AB; public measure).
- **Own design: automatic by default.** B's gain follows `LUFS(A) − LUFS(B region)`. A is measured after my chain, so the reference is always heard at my current level and louder never wins.
- The gain updates only while A is audible, is rounded to 0.1 dB, clamped to ±24 dB, and ramps over 12 ms. It freezes while B is audible so the reference does not move under your ears.
- Match direction is selectable: reference to me (default), me to reference, both to a target.
- A warning shows when the matched reference would exceed 0 dBTP.

### 2.4 Spectrum overlay

| Choice | Value | Source |
|---|---|---|
| Live trace FFT | 4096 at 44.1/48 kHz, scaled with rate; Hann; 30 frames/s | brief §11.1 |
| Long-term trace FFT | 8192 at 44.1/48 kHz, scaled; Kaiser 120 dB; hop N/4 | EQ spec §7 |
| Averaging | power, never dB | brief §11.4, EQ spec §7 |
| Channel | power average of L and R (default); mid or side selectable | EQ spec; Ozone build note |
| Display points | 512 log-spaced, 20 Hz–20 kHz; max of bins per point; monotone cubic below bin spacing | EQ spec §4 |
| Tilt | 4.5 dB/oct, pivot 1 kHz, display only | brief §11.3 |
| Display smoothing | 1/6 octave on long-term traces | brief §11.6 |
| Gate | frames below −90 dBFS RMS skipped | EQ spec §7 |

- Three curves on one analyzer: **mine in** (grey), **mine out** (teal), **reference** (amber). Each has its own FFT; output is never derived from input plus the EQ curve (finding: EQ spec §5).
- The reference is drawn as its region average with a soft band between its 5th and 95th percentile (finding: Ozone target curves carry these percentiles, spec 01 §4.6).
- The **gap** between mine and reference is shaded. The overall loudness difference is removed first so the gap shows tone only.
- The EQ correction curve is drawn in white on its own ±18 dB axis.
- Conflicts resolved: Metric AB averages in dB and pivots the tilt near 500 Hz; the brief chose power and 1 kHz. I follow the brief.

### 2.5 EQ match

**Measurement** (finding: EQ spec §7, Ozone spec 04 build notes)

- Both sides: the long-term trace above, reduced to 256 log points by mean power in a 1/3-octave band.
- Mine: from the frozen capture. Reference: from the region.
- The same estimator on both sides. (Finding: Ozone uses different estimators for track and target, spec 01 §5; noted there as a weakness.)

**Curve**

1. Difference = reference dB − mine dB. A point counts only where both spectra are within 80 dB of their own peak (EQ spec §8).
2. Remove loudness: subtract the median difference between 100 Hz and 10 kHz (EQ spec §8). Ozone removes the full-band energy ratio, which lets bass dominate; not copied.
3. Smooth with a constant-octave-width zero-phase kernel. The **Smooth** control maps to 1/12 … 1 octave, default 1/3. (Ozone's smoother has uneven width, spec 04 §5; not copied.)
4. Action region: two handles on the analyzer. Smooth first, then fade with 1/3-octave raised-cosine skirts (Ozone build note 4).
5. Safety (own design, from Ozone build note 5): limit ±12 dB; taper boosts below 30 Hz and above 16 kHz; no boost where my spectrum is within 10 dB of its noise floor.
6. **Amount** scales the dB curve linearly, 0–100 %. Default 50 %.

**Filter** (question Q5)

- One FIR built from the curve. Mastering mode: linear phase, 8191 taps at 48 kHz, Kaiser window. Low-latency mode: minimum phase by the cepstral method.
- Run by a zero-latency partitioned convolver.
- Kernel changes: old and new kernels run together for 30 ms with an equal-gain crossfade.
- Unity curve gives an exact delayed copy, so Amount 0 nulls.
- Reason for FIR over fitted bands: the filter is exactly the curve on screen, at any Amount, with no fitting error. The EQ spec's band fitter is the alternative; it is zero-latency and editable but approximates.

### 2.6 Shared band split

**Own design, informed by Ozone spec 05 §4.1 and its "do better" notes.**

- Four bands, crossovers at 120 Hz, 800 Hz, 5 kHz (own choice: sub and kick; body; presence; air).
- One split feeds both dynamics and stereo. That saves a second crossover's latency and phase shift.
- Mastering mode: linear-phase FIR bands with raised-cosine edges in log frequency; the top band is the delayed input minus the lower bands, so the bands sum to an exact delayed copy.
- Low-latency mode: Linkwitz-Riley 24 dB/oct with all-pass compensation so the sum stays flat at any spacing. (Finding: Ozone's analog crossover has no all-pass alignment and dips up to 8 dB when cutoffs are close; not copied.)
- FIR length scales with sample rate. (Finding: Ozone's fixed 1024 taps resolves poorly below 150 Hz.)

### 2.7 Dynamics match

The findings are thin here. Ozone's "Dynamics Match" drives a transient shaper, not a compressor, and the statistic it uses is partly unknown (spec 02 §4.3, spec 01 §7). This module is **own design**.

**Measurements per band** (both sides, same code)

- Level distribution: histogram of the band's 50 ms RMS level in dB, relative to the band's own mean. This carries both crest factor and loudness movement.
- Envelope contrast: standard deviation of ln(fast/slow) with 5 ms and 500 ms power followers (finding: this is the statistic Ozone's learner uses, spec 02 §4.3).

**Stage 1: level-distribution matching (compression or expansion)**

- The transfer curve that maps my band's level distribution onto the reference's is `T(L) = F_ref⁻¹(F_mine(L))`. That is the static curve of the ideal compressor for this band.
- The curve is smoothed and slope-limited: compression no stronger than 4:1, expansion no stronger than 1:1.5.
- Applied as a feed-forward gain computer in dB with a stereo-linked detector (sum of squares of L and R, so anti-phase content is still detected; Ozone's mono-sum detector misses it, spec 07 §3.9).
- Attack and release are fixed per band (starting values 30/250, 15/150, 8/100, 4/60 ms low to high) and tuned by the tests. Gain is smoothed in dB.
- Each band's long-term RMS is preserved, solved offline, so that the dynamics keep the tone match band by band. (As built, the balance inside a band can still shift, and on the output a band can come out a little off where an instrument lies across a crossover: the figures are under "M3 as built", the fifth known limit.)

**Stage 2: transient contrast**

- Gain = `(fast/slow)^(a−1)` in power, the fast/slow-ratio law (finding: spec 07 §3.4).
- `a` = reference contrast ÷ my contrast measured **after stage 1**, clamped to 0.5–2. The solver measures on rendered audio, so the two stages do not double-count.
- A dead zone of ±10 % around `a = 1` (finding: Ozone lacks one and always applies at least ±7 %, spec 02 §4.3).

**Amount** scales both stages in dB, 0–100 %. Default 40 %.

### 2.8 Stereo match

- Per band: mid/side RMS ratio and correlation, both sides (finding: spec 01 §4.8, spec 02 §4.4).
- Side gain `w = (S/M of reference) ÷ (S/M of mine)`, clamped to −∞…+6 dB. Mid is untouched (finding: spec 07 §1.3).
- **Amount** scales the side gain in dB. Default 50 %.
- Guards (own design, extending the findings):
  - The lowest band is never widened when my mix is near mono there (finding: Ozone's 14.8 dB rule, spec 02 §4.4).
  - Widening stops where the band's correlation would fall below a mono-safe floor (finding: Ozone's hidden antiphase guard, spec 07 §1.4; here it is always on and shown).
  - Bands with almost no energy on either side give no instruction.
- Side gain is smoothed per sample. (Finding: Ozone sets it per block, a source of zipper noise.)
- Not in version 1: synthetic widening (Haas, velvet noise). Side gain cannot widen a truly mono source; the UI says so when a guard is limiting.

### 2.9 Phase alignment

**What the findings support** (Phixer `01`, `02` read as a description of an approach):

- Work in the STFT domain. Per bin, read the inter-channel phase from the cross-spectrum.
- Act only where the channels are more than 90° apart **and** the content is coherent and stable. Diffuse content (reverb, wide noise) is left alone.
- Rotate the phase of the two channels toward each other. Never change magnitudes.
- Leave a bounded phase difference instead of forcing mono; pull the bass closest.
- Share the rotation by power so the louder channel moves less.
- Lock each bin to its nearest spectral peak so partials stay intact.
- Protect transients with look-ahead.
- Amount scales the rotation. It is never a dry/wet audio blend, so there is no comb filtering at mid settings.
- Output the delayed dry signal bit-for-bit when nothing is being corrected.

**How I will build it (own design, same principles, own numbers)**

- These building blocks are all public: magnitude-squared coherence, cross-spectrum phase, identity phase locking (Laroche and Dolson), spectral-flux onset detection, GCC-PHAT (Knapp and Carter).
- FFT 4096 at 44.1/48 kHz, 8× overlap, periodic Hann analysis and synthesis. Reason: 11.7 Hz bins are needed to act cleanly below 120 Hz; 8× overlap keeps time-varying phase changes smooth.
- Every threshold and time constant is chosen and tuned against our own test suite (section 5), not taken from the Phixer constant table.
- The supplied C++ core and test vectors are not used. The vectors come from a reconstruction that was never compared with the real product (finding: Phixer `04` §3), so they are not ground truth anyway.

**Display**

- Correlation meter for input and output.
- **Mono loss** per band: how many dB each band loses when summed to mono, before and after. One number says whether the module is earning its latency.
- Spectral correlation lane under the analyzer (brief §12.2), mine against reference.

**Amount** default 70 %.

### 2.10 Stem-informed targets

**Own design.** The Ozone finding (spec 03) describes a separator architecture and a training recipe but, correctly, ships no model. It is too thin to build from: see Q2.

**What it does in live mode**

1. Reference stems come from the cache (drums, bass, vocals, other).
2. On Match, the frozen capture of my mix is also separated, on the separation thread. The global match applies at once; the stem-informed refinement lands when separation finishes, with a visible "refining" state.
3. Per stem, both sides get a `Profile`.
4. Targets become weighted sums of per-stem differences. For tone: `D(f) = Σ_s w_s(f) · D_s(f)`, where `w_s(f)` is the share of **my** energy at `f` that belongs to stem `s`.

What that buys:

- Each frequency region is corrected according to the instrument that owns it in my mix.
- A stem that is missing on my side gets zero weight. A reference with a loud vocal no longer pushes 2–4 kHz into an instrumental.
- Dynamics targets lean on the drum stem for contrast; low-band width targets lean on the bass stem.

**Designed now for phase 2 (offline Stem Match)**

- `Profile` and `MatchSolver` already take per-stem pairs.
- The cache keeps stem audio.
- `StemSeparator` is an interface with a fake implementation for tests and one real implementation behind it.

### 2.11 Limiter

**Structure (finding: spec 09 §4.6, §4.12, build notes §6.1)**

- Brickwall demand in dB from a true-peak detector (4× oversampled, BS.1770 filter; stereo-linked).
- Sliding-maximum hold, then release, then a Hann smoothing window the same length as the hold. Because hold and window are equal, the smoothed gain always covers the peak it is applied to.
- Gain applied to the delayed audio. A short catch stage and a final safety clip follow.
- Release is dual (fast and slow) and blends by how busy the gain reduction is, so isolated peaks recover fast and dense passages do not pump.

**Loudness target (own design, from Ozone build note 6)**

- Target choices: **reference loudness** (default), −14, −9, custom.
- The solver predicts the gain from the capture's peak and loudness histograms, then bisects on rendered, gated integrated loudness in both directions to ±0.3 LU. (Finding: Ozone's loop only adds gain and compares against ungated level.)
- Ceiling default −1.0 dBTP.

**Not in version 1**: the psychoacoustic envelope selector and the 4-band shared-ceiling design of the top Ozone modes. See risk R3.

**Switching**: any configuration change crossfades. (Finding: Ozone drops to silence for about half a second on mode changes.)

---

## 3. UI layout

One screen. Design size 1120 × 720 (the size ArtFreq uses), scaled as a whole, resizable 75–250 % with fixed aspect ratio, like the siblings.

```
┌──────────────────────────────────────────────────────────────────────────────────────┐
│ PROREF      ┌───────┬───────┐   ┌─────────┐   capture ●●●●●○ 42 s      ⚙            │
│             │   A   │   B   │   │  MATCH  │   A −9.8 LUFS   B −9.6 (+0.2 dB)        │
│             └───────┴───────┘   └─────────┘   mode: Mastering | Low latency          │
├──────────────────────────────────────────────────────────────────────────────────────┤
│ REFERENCE  [1][2][3][4][5][6][7][8]   song-name.wav   −8.4 LUFS   TP −0.3            │
│ ▁▂▅▇█▇▅▃▂▁▂▃▅▇██▇▅▃▂▁▂▅▇█[═══════ region ═══════]█▇▅▃▂▁▁▂▃▅▇▇▅▃▂▁                    │
│ ▶  Latch ▾   Find loudest          stems: ◐ 62 %                                     │
├───────────────────────────────────────────────────────────┬──────────────────────────┤
│  ANALYZER                                                 │  METERS      A      B    │
│   0 dB ┤                                                  │  Short-term −9.8   −9.6  │
│        │ ░░ reference (amber, with spread band)           │  Integrated −10.1  −9.9  │
│        │ ── mine in (grey)   ── mine out (teal)           │  True peak  −1.0   −0.3  │
│        │ ▒▒ gap shading      ── EQ curve (white, ±18 dB)  │  PSR         8.2    7.6  │
│  −90   ┤ [◄ action region ►]                              │  Width per band ▮▮▮▮     │
│        20      100       1k        10k      20k           │  Correlation −1 ─●─ +1   │
│   correlation lane:  mine ── reference ──                 │  Limiter GR ▮▮▯▯▯ 1.8 dB │
├───────────────────────────────────────────────────────────┴──────────────────────────┤
│    TONE          DYNAMICS         STEREO          PHASE           FINISH             │
│    ( ◯ )          ( ◯ )           ( ◯ )           ( ◯ )           ( ◯ )              │
│   Amount 50      Amount 40       Amount 50       Amount 70     Target = REF          │
│   ⏻  Smooth ◦    ⏻  ▮▮▮▮ GR      ⏻  ▮▮▮▮ side    ⏻  mono loss  ⏻  Ceiling −1.0 ◦     │
│                                                    −7.2 → −0.4 dB                    │
└──────────────────────────────────────────────────────────────────────────────────────┘
```

**Always visible**

- The A/B switch, MATCH, both loudness readouts and the match gain.
- The reference waveform with its region.
- The analyzer with all three curves, the gap and the EQ curve.
- The meters column for A and B side by side.
- Five big knobs. Nothing lives in a menu except window scale, licence, cache and update settings (the gear).

**The Amount controls**

| Knob | Scales | Default | Small control beside it |
|---|---|---|---|
| Tone | the EQ match curve, in dB | 50 % | Smooth |
| Dynamics | both dynamics stages, in dB | 40 % | none |
| Stereo | per-band side gain, in dB | 50 % | none |
| Phase | the phase rotation | 70 % | none |
| Finish | target loudness (not an Amount) | reference loudness | Ceiling |

- Each module has a power button. Power off is a click-free, delay-matched bypass.
- Before the first Match every module is at unity; the knobs are dimmed until there is something to scale.
- No Amount defaults to 100 %.

**How A/B works**

- One big two-position switch, also on a key. A = my processed mix, B = the reference at matched level.
- 50 ms crossfade, no clicks. The switch lights the side you are hearing.
- Clicking the waveform seeks; dragging sets the region.
- Holding a modifier while on A gives **in/out**: my mix with the whole chain bypassed, at matched loudness, so the corrections can be judged fairly too.

**Skin**

- Ember, the shared AnyMeans look already in Crème and ArtFreq: dark chassis, turned-metal collar, two soft drop shadows under each cap, LED value ring with glow, Space Grotesk and DM Mono. It is vector code, not filmstrips.
- Per the brief: **one knob first.** Milestone 0 ends with a rendered image of one large ProRef knob for approval before any other skinning.

---

## 4. Milestones

Rules for every milestone: compiles on macOS and Windows in GitHub Actions, all tests pass, pluginval strictness 10, installers produced, usable on its own. I stop after each one and report what works, test results, CPU numbers and what is next, then wait.

Time is given in my working sessions. A session is one sitting in this chat. Each CI run takes roughly 20–30 minutes (estimate from Crème's workflow; measured for real in M0).

| # | Milestone | You get | Sessions |
|---|---|---|---|
| M0 | Shell | Pass-through plug-in, licence activation, update check, signed installers, CI green, test harness, CPU benchmark harness. **One rendered knob for approval.** | 1–2 |
| M1 | Referencing + overlay | Load references, region, play modes, instant level-matched A/B, loudness and true-peak meters for both sides, three-curve analyzer with gap. A complete referencing tool. Zero latency. | 2–3 |
| M2 | EQ match | Capture, MATCH, correction curve, Tone Amount, Smooth, action region, linear and minimum phase. | 2 |
| M3 | Dynamics match | Shared band split, both dynamics stages, Dynamics Amount, per-band gain-reduction display. | 2 |
| M4 | Stereo match | Per-band side gain with guards, Stereo Amount, width and correlation displays. | 1 |
| M5 | Phase alignment | Phase module, Phase Amount, mono-loss and correlation displays. | 2 |
| M6 | Stem-informed targets | Separator integration, stem cache, stem-weighted targets, progress and "refining" states. | 2–3 |
| M7 | Limiter | True-peak limiter, loudness target solve, Finish knob, gain-reduction meter. | 2 |
| M8 | Release polish | Full Ember skin on every control, presets, state hardening, in/out compare, manual, final CPU pass. | 2 |

Total: roughly 16–20 sessions.

### M1 as built: where it differs from this plan

M1 is done. These are the places where what was built is not what sections 1 to 3 say, and why.

| Plan | Built | Why |
|---|---|---|
| Reference meters after the match gain | The reference is measured before the match gain | The meters show the reference as it is in its file; the level it is played at has its own read-out |
| Resampler with 32 taps | 64 zero crossings a side (128 taps), 110 dB | Measured: 32 taps could not hold ±0.01 dB to 19 kHz |
| Match direction: reference to me, me to reference, both to a target | Only the reference moves | A, my mix, stays bit-exact, which is what a referencing tool is trusted for. The other directions belong with the limiter's loudness target (M7) |
| Three curves: input, output, reference | Two: my mix and the reference | Until the EQ exists (M2) input and output are the same signal |
| Profile cache on disk | The profile is saved in the session | A session then opens with its references' measurements even when a file has gone missing; the disk cache comes with the stem cache (M6) |
| Stereo analyzer (width, correlation) | Not in M1 | Arrives with the stereo match (M4), where it is used |
| A/B switch in the header | In the top row of the panel | One component covers everything a locked plug-in must not offer |

Added beyond the plan: the gap is drawn at equal loudness (the reference's curve is moved until both would measure the same, so the gap is a difference in tone); the reference's curve has a band showing where its spectrum stayed for nine tenths of the time; "Find loudest" puts the region on the loudest twenty seconds; a reset of the meters starts from audio after the reset only.

### M2 as built: where it differs from this plan

M2, the EQ match, is done. The curve, the filter and the convolver are as section 2.5 says; these are the differences.

| Plan | Built | Why |
|---|---|---|
| Capture: a frozen stretch of my mix's audio | The last 60 seconds of my mix's long-term spectrum, kept a second at a time (silence left out); MATCH takes what is there, 3 seconds at least | Lighter, never stale, and the same estimator as the reference's region. Nothing has to be armed before the chorus plays |
| The spectra are reduced to 1/3-octave bands, then the difference is smoothed | Both spectra are smoothed in power over the Smooth width, then the difference is smoothed in dB over the same width | With Smooth at 1/12 octave the match can follow narrow differences; a fixed 1/3-octave reduction would have hidden them |
| Boosts taper below 30 Hz and above 16 kHz; none within 10 dB of my noise floor | Boosts fade from 30 Hz down to nothing at 20 Hz and from 16 kHz up to nothing at 20 kHz, and from 20 dB down to 10 dB above the floor of my spectrum | The same safety, with stated ends and no step |
| "Match results" are saved | The two spectra are saved (mine as captured, the reference's region), with the reference's name | Amount, Smooth and the region can be changed in a reopened session without capturing again |
| Five big knobs along the foot; MATCH, the capture's length and the latency mode in the header | A strip at the foot of the panel: a small Tone knob (the Amount), power, Smooth, MATCH, CLEAR MATCH, a read-out of the capture and of what was matched to, the latency mode | The referencing window of M1 keeps its place and its size; the knobs of M3 to M5 join the strip |
| In/out at matched loudness on a modifier key | The EQ's power key | An EQ match barely moves loudness (the level difference is taken out of the curve). The matched in/out did not arrive with the dynamics module (M3) either, as this line first said it would: each band is given back its loudness there too, so it is looked at again with the limiter (M7). See "M3 as built" |
| EQ curve in white | Mint, about the middle of the plot on its own scale (plus and minus 12 dB marked), with my mix before the EQ in grey | White is my mix; the EQ's curve has to read apart from both spectra |
| Update notice at the window's foot | In the header | The foot is the module strip now |

The FIR is 8192 taps long at 48 kHz (16384 at 96 kHz, 32768 at 192 kHz), Kaiser window with β = 6, designed on an FFT eight times its length; the convolver runs its first 64 taps directly and the rest in blocks of 64 and of 1024, so it adds no delay of its own. A flat curve is a plain delay, bit for bit. Measured on a Linux build: 0.24 % of a core at 48 kHz in blocks of 512, against a budget of 3 %. Tonal balance in the listening tool's clips (`ProRefClips`): 3.7 dB from the reference before, 1.8 dB at an Amount of 50 %, 0.3 dB at 100 % (RMS over third-octave bands, 40 Hz to 16 kHz).

"Mine" on the analyzer and the meters is the plug-in's output from M2 on (A as it is heard); the capture for MATCH is the input, so matching again with the EQ on does not chase its own tail.

### M3 as built: where it differs from this plan

M3, the dynamics match, is done. The four bands, the two stages and the one Dynamics knob are as sections 2.6 and 2.7 say. These are the differences, and after them, in the same table, what the module is known not to do well yet (marked **Known limit**) and seven things the plan did not foresee. Every number was measured on a Linux build, at 48 kHz unless the row says otherwise.

| Plan | Built | Why |
|---|---|---|
| 1.5: MATCH works from measurements of my mix (M2 kept its spectrum only) | The last 60 seconds of my mix are kept as audio too (silence left out), and the dynamics are worked out on that audio, played through the EQ as it is set | The EQ moves the levels inside a band, so levels measured before the EQ would describe a mix that is not the one being heard |
| 1.5: the solver renders the chain module by module | One pass through the EQ and the band split, kept as each band's level every two thirds of a millisecond; everything after that is worked out on those levels | A gain multiplies a band's level exactly, so nothing is lost by it, and a minute of mix is solved in 1.0 to 1.4 s (allowed: 5 s) |
| 1.6: the reference's profile holds a histogram of levels, built as the file loads | A table of 201 levels for each band, measured by a thread of its own 0.3 s after the file is loaded or its region comes to rest, and saved with the slot | The same information. A region of 20 seconds takes 0.06 s and a long one takes seconds, too long to do while the region is being dragged. A slot whose file has gone still matches, as the plan says |
| 2.6: linear-phase bands with raised-cosine edges | Low-passes of 2047 taps at 48 kHz (43 ms; twice and four times as many taps at 96 and 192 kHz), edges two octaves wide, one FFT of the input shared by all three | The 2047 samples of latency that 1.7 allows, at about a third of the cost; gentle edges suit gains that move |
| 2.7: a gain for every sample | A gain every 32 samples (two thirds of a millisecond), with a straight line from one to the next | The same code then runs in the plug-in and in the solver, so what the solver found is what plays: the two agree to the sixth decimal place of a sample |
| 2.7, stage 1: the curve is `F_ref⁻¹(F_mine(L))` as it stands | That curve, then corrected in a few damped passes against what the band does when it is really played | Attack and release change the levels that come out. With the correction the distance to the reference falls by 91.8 to 92.8 % in the plan's test (80 % asked) |
| 2.7: attack and release on the gain | On the measured level, in dB, after 12 ms of smoothing | An expansion then opens as fast as a compression closes, and the bass stays clean: at the strongest settings a 30 Hz note has its distortion 70.7 dB under it (60 dB asked) |
| 2.7, stage 2: a fast follower of 5 ms | 20 ms in the low band, 5 ms above it; and the fast reading is held for 26 ms, one period of the lowest bass note, before it lets go | At 5 ms the low band follows the waveform itself and distorts. With the hold a single held note no longer makes the gain flutter (it stays within 0.1 dB), and a drum is met as quickly as before |
| 2.7, stage 2: `a` is one contrast divided by the other, with a dead zone of ±10 % | `a` is searched for on the band as it plays; it fades in between 10 % and 20 % of difference; the low band is held to 0.7 to 1.4; a band with no hits of its own (steady noise, one held note) gets none | The plain ratio goes too far or not far enough once stage 1 is in place; a hard dead zone jumps; under 120 Hz one cycle of a note already looks like a hit |
| 2.7: no limits but the slopes | Stage 2 moves the gain by 6 dB at the most and treats nothing more than 40 dB under the band's own level as signal; the curve stays within −12 and +9 dB, and everything together within −18 and +12 dB | So that the noise floor is not pumped. +9 dB is what a reference compressed 3:1 asks for |
| 2.7: each band's long-term RMS is preserved, solved offline | A make-up gain is solved for the Dynamics knob at 0, 10 ... 100 % and for both latency modes | A band's own gain leaves that band's power where it was, wherever the knob stands and in both modes: within 0.03 dB in the plan's test (0.2 dB asked). What a band then measures on the output, where its neighbours overlap it, is the fifth known limit below |
| 2.7, 5.4: a reference of any dynamics is matched | A reference far more dynamic than my mix is matched only as far as the limits go | That is what the limits are for. With my mix through an expander as the reference, 1:1.5 is matched whole (80 to 90 % of the distance gone), 1:2 by half and 1:3 by a sixth to a fifth |
| 5.1: a module switched off, or at an Amount of nothing, nulls | Bit for bit in Mastering. In Low latency, once there is a match, "off" is the four bands added up again: the level at every frequency is unchanged (0.00 dB measured at twenty frequencies, 0.05 dB allowed) and the phase is turned | Fading between the input and the bands at every press of the power key would leave a hole 26 dB deep at 100 Hz for as long as the fade. That fade now happens on four rare actions only (a match arriving, CLEAR MATCH, the host's bypass, a change of latency mode): a dip near 105 Hz, 790 Hz and 5.8 kHz for the middle of 30 ms (measured: 103 Hz, 798 Hz and 5.77 kHz; the deepest 5 ms are 18 to 21 dB down there, and 7 dB at 4.5 kHz). The README says so |
| 5.4: "a known 3:1 compressor" | The test's compressor has its own attack and release in each band, those of 2.7 | With one speed for every band the recovered slope scatters past 15 % on some signals. As built it is within 15 % on each of the test's three signals (0.361 at the furthest, 0.383 allowed) |
| MATCH is one action | The EQ is there at once. The dynamics follow about a second later, and the read-out under MATCH says MATCHING until they do | The solve is too long for the thread that draws the window: 0.6 to 0.9 s for 40 seconds of mix, 1.0 to 1.4 s for a minute |
| MATCH needs 3 seconds of my mix | The EQ still does. The dynamics need 10 seconds of my mix and 10 seconds of the reference's region. With less the EQ is matched alone and the window says what is missing: "DYNAMICS NEED 10 s OF MIX", "DYNAMICS NEED A 10 s REGION", or "DYNAMICS NEED THE FILE" for a reference whose file has gone before it was measured | Fewer levels than that do not say how a band moves |
| "M2 as built": the matched in/out arrives with the dynamics module | Not in M3. Looked at again with the limiter (M7) | Each band is given back its own loudness, so the Dynamics power key is already a fair compare: across it the whole signal differs by up to 0.2 LU with the knob at 40 % and up to 0.5 LU at 100 % (six pairs of mix and reference; the fifth known limit below) |
| The strip of M2 | A Dynamics cell (knob, power key, four bars) beside the tone's. MATCH and CLEAR MATCH moved to the right, their read-out to a second row, the latency mode under the trim knob; the key hints are one line | Room for the cell. When the Stereo cell arrives (M4) the strip is full and MATCH needs a new home |
| M3: a per-band gain-reduction display | Four bars, the low band on the left, each from a middle line: up is louder, down is quieter, 9 dB to either end. A bar jumps to a larger gain at once and falls back at 20 dB a second. When the host stops calling the plug-in (a stopped transport, in the hosts that do that) the bars fall back to the middle line after a quarter of a second, and stand up again with the first block | The dynamics expand as well as compress; "reduction" would show half of what they do. The gain a band was given last is not being given to anything once nothing plays |
| 5.6: a budget of 4 % for the band engine and the dynamics | 0.46 to 0.54 % of a core in Mastering and 0.45 to 0.58 % in Low latency; 1.7 to 2.2 % at 192 kHz. The benchmark also gives each row's slowest single block, as a share of that block's own length: 0.9 to 2.1 % at 48 kHz, 7 to 13 % at 192 kHz. That figure is reported and has no budget: it does not fail the build | The linear-phase split does its FFTs once every 1024 samples, so a mean alone would hide what the audio thread has to fit into one block. One block is too short a measurement to fail a build on: another program on the build machine is enough to double it |
| 5.6: M1's audio thread within 1 % | Still within it, with no budget raised, but a plug-in with no match now costs 0.4 to 0.5 % of a core (0.36 to 0.48 % in the benchmark's first three rows), where M2's cost 0.05 to 0.11 % | The bands are split and listened to from the first sample, so that a match plays at once when it arrives, from a saved session as well |
| 2.7: stage 2 answers the hits in a band | **Known limit.** Notes held together (a pad, a held chord) beat against each other, the beating reads as soft hits, and such a band can be given a setting for hits. At that setting's limit, with the knob at 100 %, the gain follows the beating: by 1.6 to 3.3 dB for two bass notes, by up to 5.4 dB for a sung triad | It is what a control of contrast does to any level that moves between 26 ms and half a second, and twelve ways of measuring were tried that do not part the two. It is at its worst only at the limit and at 100 % (the knob opens at 40 %). It can be heard in `ProRefClips`: `chord-2-dynamics-40.wav` and `chord-3-dynamics-100.wav`. A measure of how one-way in time the movement is (a hit rises fast and falls slowly, a beat does both alike) is a candidate for M8 |
| 2.7: stage 2 answers the hits in a band | **Known limit.** Under steady hiss 12 dB below a held note, the gain moves with the hiss's own grain at the setting's limit: by up to 2.6 dB in the low band, 3.4 dB in the second and 1.5 dB in the third, where 1 dB was wanted (2 dB for notes under 80 Hz). The top band stays inside what was wanted | The movement is the noise's, not the note's: in time with the note the gain moves by 0.3 dB at the most. Every way found to lower it costs the answer to drums |
| 2.7: each band's long-term RMS is preserved | **Known limit.** A band's own gain leaves its power within 0.1 dB once a minute of my mix has been heard. With 10 seconds it can be about 1 dB off at the worst: 0.91 dB, on music whose level jumps by up to 24 dB several times a second, at the setting's limit | The capture is all the plug-in has heard. What played just before a short capture is not there for the solver to know, and a short capture stands for the song less well in any case |
| 1.5: MATCH measures my mix | **Known limit.** A click or a glitch in the last minute of my mix is taken as music while it is under +40 dBFS. One sample 13 dB over the mix's own peak puts a band's setting for hits at its limit of 0.5, which lets that band's hits through half as much, and nothing in the window says so | The contrast figure counts every moment of the minute, so one spike counts in full. Guards today: the setting's limits, the knob's 40 %, and MATCH pressed again after a clean minute (README). A figure that one rare event cannot move is a candidate for M8, with the one two rows up |
| 2.7: each band's long-term RMS is preserved | **Known limit.** What is preserved is each band's power as the plug-in splits it, before the bands are added up again. The bands overlap (their edges are two octaves wide), so on the output a band can come out a little off when an instrument lies across a crossover, as kick and bass do at 120 Hz: by up to 0.34 dB with the knob at 40 % and 0.77 dB at 100 % (0.90 dB in Low latency) over six pairs of mix and reference, and by 0.19 and 0.50 dB (0.52 dB) on the test's kick and bass. Across the power key the whole signal then differs by up to 0.20 LU at 40 % and 0.48 LU at 100 %. The balance inside a band shifts as well, most between kick and bass: a third octave by up to 1.2 dB at 40 % and 3.8 dB at 100 % | Each band's make-up is measured on that band alone. Where two bands carry the same instrument and are given different gains, what they add up to is not what each of them kept. A test holds the figures (1.0 dB at 100 %, 0.4 dB at 40 %). A make-up measured after the bands are added up is a candidate for the matched loudness of M7 and M8 |
| (not in the plan) | What cannot be sound is no part of MATCH. A 20 ms block of the capture that holds a sample which is not a number, or is over +40 dBFS, is left out with the 20 ms before it and the 20 ms after, and the join is faded. The EQ's half goes by the same rule | A fault ahead of the plug-in would otherwise decide the match. One sample of a million million moved the EQ's curve by 10.2 dB before; it is 0.07 dB now (0.1 dB allowed), and the dynamics are those of the same music without the fault. A capture of exactly 10 seconds with such a fault in it is 9.94 seconds (the faulty block and its two neighbours; 9.96 when the fault is in the first or the last block), and the window then asks for more mix |
| (not in the plan) | Which moments count as music goes by the signal's own level, and by nothing counted from full scale. A 50 ms stretch of a band counts when the four bands together are, on average, no more than 50 dB louder than it, and then when it is no more than 40 dB under the band's own level. That average of the four bands together is taken over the 50 ms stretches that lie no more than 60 dB under the signal's loud level, which is the level that one stretch in a hundred is over, so that a click does not set it. How far that holds goes with how much was captured. In a minute of mix one click of 50 ms moves that level by 0.2 dB at the most, and up to five such clicks, or one burst of half a second, by 2 dB at the most; six to eight clicks, or a burst of 0.6 s, set it again. In the shortest capture there is a match from, 10 to 12 seconds, one click already moves it, by up to 1.8 dB when it is 10 dB over the music's loudest moment, 4.4 dB at 20 dB over and 14.3 dB at 30 dB over, depending on where it falls, and a second click sets it outright; from 13 seconds on one click moves it by 1.9 dB at the most. Digital silence never counts, and a signal whose loudest 50 ms lies under −70 dBFS is not matched at all | As first built the first of the two was fixed at −70 dBFS, and the match then depended on how loud my mix came into the plug-in and how loud the reference's file had been bounced: the same mix 12 dB hotter was given a curve 6.7 dB off in its top band, and my mix against a copy of itself 6 dB lower was given up to 6 dB of gain where there is nothing to do. Now the same music gives the same match at every level, as my mix or as the reference. Measured with the peak anywhere from +6 to −40 dBFS on a full song, a drum loop by itself, a hi-hat loop that lives above 7 kHz, and drum hits with digital silence between them: the curves and the make-up come out within 0.00 dB and the setting for hits within 0.000 (the tests allow 0.05 dB and 0.01; with the gate fixed at −70 dBFS the drum loop moved by 9 to 17 dB). My mix against itself 6 dB lower is left alone (0.00 dB in every band). A click is still taken as music (the fourth known limit, three rows up), and its own power still counts in the signal's level. What it does was measured against the build just before this rule, which took the average over every stretch above −70 dBFS: one 50 ms burst of noise or one full-scale sample, 10, 20 and 30 dB over the music's loudest moment, on nine kinds of music, in my mix and in the reference. With the music's loudest moment at −14 dBFS no band's curve moves more than 0.45 dB further than it did there, and no make-up more than 0.34 dB (72 cases). With the music lower, its loudest moment between −24 and −61 dBFS, a click can move one band's curve by up to 8.0 dB and its make-up by up to 3.7 dB more than it did there (in 18 of 90 cases a band moves more than 0.5 dB further; in others the click does less, by up to 11.8 dB): at those levels that build's match still went with the level, and this one's does not. A dynamics match saved before this stays as it was saved |
| (not in the plan) | A session saved while the read-out says MATCHING waits for the dynamics, for a second and a half at the most. If they are there by then, the press is saved whole; if not, its EQ is saved alone, never beside the dynamics of the reference that was matched before. The same when the host prepares the plug-in again in the middle of a solve (another buffer size, a bounce starting): the solve stops, the EQ stays, dynamics of another reference go, and the window says "DYNAMICS NEED 10 s OF MIX" | A host saves from the thread that draws its windows, and the solve of a minute of mix takes about a second at 48 kHz but 2.3 to 3.5 s at 192 kHz, and 7 to 8 s on a busy machine: the host would stand still for as long, at every press of MATCH in a host that saves when it is told of a change. Measured at 192 kHz: the save comes back after 1.50 s, where it took 2.6 to 3.1 s. In a VST3 host the project is marked as changed once more when the dynamics arrive |
| (not in the plan) | A match and a reference are no parameters, so the plug-in itself tells the host when one of them changes what the session saves: MATCH, the dynamics arriving, CLEAR MATCH, a reference loaded, cleared, chosen or given another region. Not for a session being restored, and not when the same is asked for again (FIND LOUDEST pressed twice). **Known limit.** Only VST3 hosts hear of it. An Audio Unit host (Logic, GarageBand, MainStage) is told of none of these, and can close a project without asking whether to save it | VST3 has a call for it, and the project then asks to be saved before it closes. JUCE's Audio Unit wrapper passes on a change of latency, of parameters or of program, and nothing for this (read in its source; no Mac here to try it on): there the project has to be saved by hand after a match. A way round it has to be tried in Logic, which belongs to a later milestone |
| (not in the plan) | When Tone or Smooth is moved after MATCH, each band's working level moves by what the EQ now does to that band, worked out from the spectra and not by solving again. In the top band at 192 kHz that is up to 0.42 dB too much when my mix has a lot above 20 kHz | Solving again at every movement of a knob would take a second each time. 0.42 dB is inside the 0.5 dB the tests allow, and pressing MATCH again makes it exact |
| (not in the plan) | The EQ's own lateness is made up for when the dynamics are solved | Left 4095 samples late, exactly 10.00 seconds of mix would give 400 of the 404 windows the dynamics need, and would read as too little |
| (not in the plan) | A note's entry after a silence is louder for a moment when the setting for hits is at its limit: never more than 6 dB from stage 2, 1.9 dB over steady half a second in, under 1 dB from 0.8 s | It is what the plan's own 500 ms follower and the 6 dB limit give; the design's first figure (within 1 dB after half a second) was a slip in its arithmetic. The followers and the limit are as planned |

Latency is as 1.7 says: the EQ's 4095 samples and the split's 2047 make 6142 samples in Mastering at 48 kHz, 128 ms (85 ms in M2; 139 ms at 44.1 kHz, where the same 6142 samples last longer, and the window says which), and none in Low latency. Low latency meets the same numbers as Mastering: the distance falls by 91.8 to 92.5 % and each band's own gain leaves its power within 0.03 dB.

Measured by the benchmark (`ProRefBench`, 60 s, median of 5 runs, one core, blocks of 512; the lowest and the highest of four goes of it, two of them after the final review): no reference 0.36 to 0.48 %, listening to A 0.38 to 0.46 %, listening to B 0.41 to 0.49 % (budget 1 %); EQ match 0.54 to 0.76 % in Mastering and 0.71 to 0.79 % in Low latency (3 %); dynamics match 0.46 to 0.54 % and 0.45 to 0.58 % (4 %), 1.7 to 2.2 % at 192 kHz; the measuring thread, which now writes the capture as well, 0.68 to 0.83 % (5 %). In the listening tool's clips (`ProRefClips`), a band played unevenly against a compressed master of another song: the spread of each band's levels is 2.3, 0.9, 1.2 and 4.3 dB from the reference's before, and 2.0, 0.4, 0.4 and 3.6 dB with the dynamics alone at 100 %; the tonal balance is 3.2 dB from the reference before, 1.7 dB with Tone at 50 %, 0.3 dB at 100 %, and 0.4 dB with both at 100 %. With kick and bass across the lowest crossover the dynamics take back more of the tone match: my mix against its own master is 1.33 dB from the reference's tonal balance before and 0.78 dB with Tone at 100 %, then 0.83 dB with Dynamics at 40 % as well and 1.04 dB with Dynamics at 100 % (the third octaves under 130 Hz move by up to 0.9 dB and 2.7 dB). Bands 2 and 3 come more than half of the way; the low band, the kick's, and the top band come about a sixth of the way. In the low band the compressed master's level moves so evenly that it counts as having no hits of its own (it reads 0.53 where 0.54 is the least that counts; my mix reads 0.86), so the kick's band gets its curve and no setting for hits.

**No placeholder DSP**: a module that is not finished is not in the build and not on the screen. The window shows only the parts that are finished.

**State from M1 on**: parameters, references (path, hash, region, gain, profile), match results, window scale. Saved with a version number; damaged state loads defaults and never crashes.

---

## 5. Test plan

Everything runs in GitHub Actions on macOS (arm64, and Intel under Rosetta) and Windows. No step needs your computer. I can also build and run the same tests on Linux inside my own cloud session for a faster loop.

Framework: the siblings' header-only test framework, run by `ctest`. DSP code has no UI or JUCE-GUI dependency so it tests offline.

### 5.1 Null tests

| Test | Pass |
|---|---|
| Fresh instance, nothing matched | output = input, bit-exact (zero latency in M1; delayed by reported latency later) |
| Each module at Amount 0, and each module powered off | nulls against delayed input below −120 dBFS |
| Band split with no processing, both modes | sums to delayed input below −120 dBFS (linear) / flat within 0.05 dB (IIR) |
| EQ with unity curve | exact delayed copy |
| Phase module on in-phase material | bit-identical to delayed input |
| Limiter below threshold | nulls after gain compensation |
| Self-match: my mix matched to itself as reference | every module stays at unity within 0.1 dB |

### 5.2 Level-match accuracy

| Test | Pass |
|---|---|
| K-weighting coefficients at 48 kHz | published values to 1e-10 |
| 1 kHz sine at −23 dBFS, 20 s, at 44.1 / 48 / 88.2 / 96 / 192 kHz | momentary, short-term, integrated = −23.0 ±0.1 LUFS |
| EBU Tech 3341 and 3342 signals, synthesised from their definitions | within the tolerances those documents state |
| Sine at fs/4, phase 45° | sample peak −3.0 dBFS, true peak 0.0 dBTP (+0.2/−0.4) |
| Two files at −10 and −16 LUFS | match gain +6.0 ±0.1 dB; both sides then meter equal within 0.1 LU |
| A/B toggled 20 times a second on a sine | no discontinuity beyond the ramp |

### 5.3 EQ-match curve accuracy against synthetic targets

| Test | Pass |
|---|---|
| Reference = my signal through a known EQ (shelf + bell + shelf), Amount 100 | recovered curve within 0.5 dB RMS, 40 Hz–16 kHz |
| Reference identical but 9 dB louder | flat curve, loudness offset 9.0 dB reported |
| Two independent 10 s noise recordings, one equalised and 9.5 dB louder | curve error ≤ 0.5 dB RMS above 40 Hz |
| Amount 50 | exactly half the dB of Amount 100 at every point |
| Same recording as 44.1 and 96 kHz files in a 48 kHz session | curves agree within 0.5 dB, 40 Hz–18 kHz |
| Display tilt, zoom, smoothing and FFT size changed | match result identical |
| Measured response of the FIR against the drawn curve | within 0.1 dB to 0.9 × Nyquist |

### 5.4 Dynamics, stereo, phase, stems, limiter

| Area | Test | Pass |
|---|---|---|
| Dynamics | reference = my signal through a known 3:1 compressor | distance between level distributions falls by at least 80 %; recovered curve slope within 15 % |
| Dynamics | band RMS before and after | equal within 0.2 dB |
| Stereo | side scaled by a known factor per band | recovered within 0.5 dB |
| Stereo | mono source, wide reference | no widening; guard reported |
| Stereo | any input | band correlation never pushed below the floor |
| Phase | 60 + 110 Hz with one channel inverted | correlation from −1 to above +0.6; mono sum within 3 dB of the stereo level |
| Phase | two independent noises | untouched |
| Phase | any input | each channel's RMS unchanged within 0.01 dB |
| Phase | drum hits over inverted bass | transient peak level and timing unchanged within 0.1 dB / 1 sample |
| Stems | fake separator with known stems | weighted targets equal the hand-computed answer |
| Stems | real separator | four stems sum back to the input; same input gives same output; second load is a cache hit |
| Limiter | hot program material at several gains | no true peak above the ceiling, checked by an independent 16× oversampled meter |
| Limiter | loudness target solve on the test set | within ±0.3 LU of target |
| Limiter | sustained 50 Hz sine at 6 dB gain reduction | distortion below a fixed limit, tracked per build |

### 5.5 Robustness (every module)

- Impulse arrives exactly at the reported latency at 44.1, 48, 88.2, 96 and 192 kHz.
- Block sizes 1, 32, 64, 511, 512, 4096 give identical output.
- Silence in gives silence out. NaN input is cleaned and the module recovers.
- Every parameter swept on 100 Hz and 1 kHz sines: no clicks.
- **Audio-thread safety**: an allocation counter around `processBlock` (as Crème does) must read zero; a Linux CI job also builds with clang's real-time sanitizer if the runner's compiler supports it.
- State: save and reload restores the exact sound, including reference, region and match. Missing reference file: slot offline, match intact. Corrupt state: defaults.
- pluginval strictness 10 on the built VST3 and AU, strictness 5 on installed copies, `auval` on macOS, all unactivated and with no network.
- Licence and update tests use a fake transport, as in Crème.

### 5.6 CPU budget

Measured by a benchmark program in CI: 60 s of program-like noise at 48 kHz, 512-sample blocks, median of 5 runs, reported as percent of one core of the macOS runner. Budgets are for the audio thread.

| Module | Budget |
|---|---|
| Taps, player, A/B (M1 total on the audio thread) | 1 % |
| MatchEQ | 3 % |
| BandEngine + dynamics + stereo | 4 % |
| PhaseAlign | 6 % |
| Limiter | 4 % |
| **Whole chain, Mastering mode** | **18 %** |
| Analysis thread (not audio) | 5 % |

- A build fails if any module exceeds 1.5 × its budget. CI runners are noisy, hence the margin.
- Each milestone report lists the measured numbers.
- Separation is offline; its speed is reported as seconds per minute of audio, not budgeted.

### 5.7 What tests cannot show

I cannot listen. Every check above is a measurement. See R2 for how listening is covered.

---

## 6. Risks and open questions

### Questions that need your answer

Answered on 15 December 2026: build with the recommendations below. Q1 has its product ID; Q2 (the stem model's licence) still needs a go/no-go when milestone 6 starts, and Q6 (listening material) an upload when milestone 2 starts.

**Q1. Store product.** Answered. Product ID supplied by the owner: `prod_VogR9uRJf6XFHl`. ProRef accepts only this ID.
Still open:
- The store's activation spec lists ProRef (checked on 15 December 2026), so builds are made with the activation lock on.
- Still open: a real activation and deactivation with a ProRef test key, and the EULA text, which lists products by name and does not include this one.
Recommendation: have the EULA list updated before M8.

**Q2. Stem separation model.** I cannot train a separator in this workflow; that needs GPUs for weeks and licensed multitrack data. The realistic choices:

1. An open pretrained model run through a permissively licensed C++ port. Works offline, good quality. The licence position of weights trained on research datasets is unsettled for commercial products, and my knowledge of current model licences may be out of date.
2. A commercially licensed separation SDK. Clean licence, costs money.
3. Train our own later and ship stems in a later version.

Recommendation: option 1 behind the `StemSeparator` interface for development, with the licence checked properly at the start of M6, and your go/no-go before anything ships. M6 is the only milestone this blocks.
Related: the model adds roughly 80–170 MB. Recommendation: a separate download hosted on your store, fetched on first use, so the installer stays small.

**Q3. Latency.** Mastering mode is about 260 ms at 48 kHz; Low-latency mode is about 1.6 ms but has no phase module and uses minimum-phase EQ.
Recommendation: ship both, default to Mastering.

**Q4. Name.** "ProRef" is the repo name. I have not checked it against existing products or trademarks.
Recommendation: confirm the name before the faceplate is drawn in M8; everything before that uses one constant.

**Q5. EQ match engine.** FIR built straight from the curve (exact, one Amount, not editable band by band) or fitted parametric bands (editable, zero latency, approximate).
Recommendation: FIR. Bands can be added later as a view if you want to edit the result by hand.

**Q6. Listening material.** I need audio to render before/after clips for you.
Recommendation: upload one of your own mixes and one or two reference tracks in this chat when M2 starts. They stay in the session and are never committed.

**Q7. Reference slots.** 8, with the active one in memory.
Recommendation: 8. Metric AB has 16; fewer keeps memory and the screen simple.

**Q8. Keep the findings in the repo?** The uploaded documents disappear when this cloud session ends.
Recommendation: commit only this plan. The plan records every decision taken from the findings, and reverse-engineering notes on other companies' products are better kept out of the product's repository. Re-upload the zip if a later session needs a detail.

### Risks

**R1. Clean-room and the Phixer material.**
- The zip contains the vendor's binary, decompiled source, extracted artwork, a constant-for-constant algorithm description, and a ready-made C++ core.
- The brief says clean-room: no copied code, assets, names or branding.
- What I did: read the descriptive documents; did not open `raw/`, the C++ core or the Python port.
- What I will do: build the phase module from published signal-processing methods with our own constants and our own tests; never commit anything from `raw/`.
- The same applies to Ozone: its specs say not to reuse their constants, curves, presets or models as product data. All target numbers and timings here are our own or from public standards.
- I am not a lawyer. If the product's legal footing matters to you, have someone qualified look at how the findings were made before release.

**R2. I cannot hear.**
- Measurements prove accuracy, not that it sounds good.
- Mitigation: from M2 on, each milestone report includes short level-matched before/after clips rendered in the cloud, for you to play on your phone. Your ears decide the default Amounts and the dynamics timings.

**R3. Limiter ambition.**
- A transparent true-peak limiter is achievable and testable. Matching the best commercial limiters at very high loudness is the hardest DSP in this project and would take as long as everything else together.
- Recommendation: version 1 aims to be clean up to about 4–6 dB of gain reduction and says so. The envelope design leaves room to add psychoacoustic selection later.

**R4. Dynamics match is original design.**
- Nothing in the findings gives a proven method for matching dynamics to a reference with a compressor.
- The level-distribution method is principled and testable, but its musical behaviour is unproven until heard. Expect tuning rounds at M3.

**R5. Separation speed.**
- A high-quality separator on CPU may take one to several minutes per song. It runs once per reference and is cached, and global matching works meanwhile.
- Separating the 60 s capture at Match takes proportionally less; the "refining" state covers the wait.

**R6. Reference files in sandboxed or moved sessions.**
- A session moved to another computer loses the file path. The stored profile keeps matching alive; playback needs the file re-linked.
- Some hosts restrict file access for plug-ins. Tested per host only as far as pluginval and auval allow in CI.

**R7. Sibling inconsistencies I have to pick a side on.**
- The live store spec names a `workers.dev` address; Crème's rule is that every call goes to `store.anymeansaudio.com`. I follow Crème.
- The machine-ID salt differs in all three siblings. I follow Crème (`"AnyMeans:"`), licence stored per user.
- ArtFreq's docs still say two machines per key; the store and EULA say one. I follow one.
- Windows installers are unsigned in every sibling. Same here unless told otherwise.

### Conflicts and thin spots in the findings

| Topic | Problem | Resolution |
|---|---|---|
| Spectrum averaging | Metric AB averages dB; the brief and EQ spec average power | power |
| Tilt pivot | Metric AB near 500 Hz; brief 1 kHz | 1 kHz |
| Analyzer window | brief Hann; EQ spec Kaiser 120 dB | Hann for the live trace, Kaiser for long-term and matching |
| PSR peak source | Metric AB sample peak; brief true peak | true peak, selectable |
| Capture statistic | Ozone: mean magnitude of a mono sum; EQ spec: mean power per channel | mean power per channel |
| Loudness removal in the curve | Ozone: full-band energy; EQ spec: mid-band median | mid-band median |
| Curve smoothing | Ozone: uneven one-pole; EQ spec: 3-point | constant octave width |
| Track vs target estimator | Ozone uses two different ones | one estimator for both |
| Momentary / short-term windows | Ozone non-standard | standard |
| Metric AB 2× true-peak stage | unknown | BS.1770 filter phases |
| Reference player behaviour | not analysed | own design |
| Reference level matching in Ozone | unknown | integrated loudness |
| Ozone dynamics statistic and factory targets | partly unknown; data must not be reused | own measurements |
| Phixer test vectors | reconstruction never checked against the product | not used |
| Phixer 1.4 controls | unknown | not relevant |
| Stem separation | architecture and training recipe only | Q2 |
| Limiter combiner, true-peak refinement, OLA normalisation | unknown in spec 09 | own design, verified by null and ceiling tests |
