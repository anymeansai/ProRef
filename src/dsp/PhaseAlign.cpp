#include "PhaseAlign.h"

#include "BandSplit.h"
#include "Spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace proref::dsp
{
namespace
{
    constexpr float pi = 3.14159265358979323846f;
    constexpr double piAsDouble = 3.14159265358979323846;

    // Every value below is this project's own: "reasoned" from the public idea named, or
    // "measured" on the module's prototype with the figure that decided it.

    // The frame at 44.1 and 48 kHz, and how many frames cover a sample. Measured: four frames
    // leave stray components at -64.5 dB beside a turned tone where eight leave -79.5 dB; a frame
    // of 2048 dips 0.32 dB at 82 Hz.
    constexpr int frameBase = 4096;
    constexpr int overlap = 8;

    // Hops a finished frame waits before it is turned, so that its gates can close ahead of it.
    // Measured: seven hops gain 0.4 to 0.5 dB before a hit for 43 ms more delay, and were left.
    constexpr int lookAhead = 3;
    constexpr int slots = lookAhead + 1;            // the frames that wait, and the one turned now

    // Hann in and out. Reasoned (overlap-add): Hann squared, eight times round, adds up to 3.
    constexpr float synthesisScale = 8.0f / (3.0f * static_cast<float> (overlap));

    // The averages' time constant. Measured: at 1 s an inverted snare hit is only half turned
    // (+3.05 dB at its peak).
    constexpr double averageSeconds = 3.0;

    // A fault share of 0.5 is three decibels lost in mono: what counts as a fault at Amount 1.
    // At Amount 0 it is 1, which nothing reaches. Reasoned.
    constexpr float faultShareAtFull = 0.5f;

    // Nats: how unlikely by chance a steady share must be (e^-24 a test). Reasoned; measured: the
    // largest seen on sound material is 19.5.
    constexpr float evidenceOn = 24.0f;

    // Independent looks to a counted look, and the looks that prove nothing (one frame length is
    // one event, however clean). Measured on two unrelated noises.
    constexpr float looksScale = 0.5f;
    constexpr int looksNotCounted = overlap;

    // The coherence is not taken nearer to 1 than this. Reasoned: it bounds the evidence.
    constexpr double leastIncoherence = 1.0e-6;

    // Bins either side of a peak that go with it: a Hann main lobe and its first side lobes.
    // Measured: 2, 4 and 8 leave -85.7, -90.4 and -73.9 dB beside a clean repair.
    constexpr int reach = 4;

    // Under the loudest averaged bin by this much, a peak is not judged. Reasoned; not tuned.
    constexpr float floorDb = -70.0f;

    // What is judged: peaks from 30 Hz (and not under bin 3: a Hann window cannot tell a lower one
    // from DC) to 20 kHz. Bins outside go with the whole. Reasoned.
    constexpr double lowestHz = 30.0;
    constexpr int lowestPeakBin = 3;
    constexpr double highestHz = 20000.0;

    // The ten octaves: under 62.5 Hz, then doubling, the last over 16 kHz. Reasoned.
    constexpr double firstOctaveHz = 31.25;

    // Octaves that must say "fault" before the whole channel is taken, with none saying "sound",
    // and how far under the loudest octave one may lie and still have a say. Measured: without the
    // vote a loud inverted bass turned the whole channel (stick hits 3.26 dB down).
    constexpr int wholeYes = 3;
    constexpr double voteFloorDb = -50.0;

    // An octave whose channels differ by a quarter turn half as much as by a half turn is late, or
    // turned by a filter, not upside down: its peaks are left alone. Taken at 0.5, given back at
    // 0.35. Reasoned (a polarity fault lies on the real axis) and measured: without it 14.5 % of
    // the bins of a mix with its right channel 0.5 ms late are turned.
    constexpr double quadratureOn = 0.5;
    constexpr double quadratureOff = 0.7 * quadratureOn;

    // The furthest a turn moves in a hop: half a turn in 36 hops (0.384 s at 48 kHz). Measured:
    // the level dips 0.05 dB (1 kHz) to 0.11 dB (82 Hz) while a tone is turned; at four times
    // this, 0.45 dB.
    constexpr float slew = 5.0f * pi / 180.0f;

    // A gate opens again by this much a hop: over the frames that wait. Reasoned.
    constexpr float gateStep = 1.0f / static_cast<float> (slots);

    // A sample over this (60 dB over full scale), or not a number, is read as 0 by the frames.
    // Reasoned: it keeps the squared sums finite in float at the longest frame.
    constexpr float soundLimit = 1000.0f;

    // The loudest averaged bin under this (about -310 dB): there is nothing to decide on, and the
    // statistics are dropped. Reasoned.
    constexpr float silencePower = 1.0e-25f;

    // The whole is taken on a rise: its share at least `wholeRise` over the lowest it has lately
    // been (a lowest that comes up to the share over `wholeRiseSeconds`, and starts at -1, so that
    // the first seconds after a start count as a rise), or `wholeFirm` over what counts as a fault.
    // Measured: with the channels 120 degrees apart the share hovers from 0.471 to 0.504 about the
    // 0.5 of Amount 1, and without this rule the whole was taken 3.7 s and 11 s into two such
    // pieces; a share that steady moves 0.03, so 0.05 is not reached, and a fault that begins in
    // running music rises through it.
    constexpr float wholeRise = 0.05f;
    constexpr double wholeRiseSeconds = 1.0;
    constexpr float wholeFirm = 0.1f;

    // The peaks stand down while their decisions are unsettled: decisions changed and gates shut,
    // counted over every judged bin, a bin and second, smoothed over `unrestSeconds`. Measured: a
    // mix with its side 12 dB over its mid reaches 6.7 and stays over 2.5; the most on a part
    // fault (a voice over an opposite noise bed) is 1.52. They are heard again under `unrestOff`.
    constexpr double unrestOn = 2.0;
    constexpr double unrestOff = 0.5;
    constexpr double unrestSeconds = 1.0;

    // Not "== 0.0f": the compilers' warning about comparing floats is right nearly always.
    inline bool isZero (float x) noexcept       { return ! (x < 0.0f || x > 0.0f); }

    inline float smoothStep (float x) noexcept
    {
        x = std::min (1.0f, std::max (0.0f, x));
        return x * x * (3.0f - 2.0f * x);
    }

    int nextPowerOfTwo (int n) noexcept
    {
        int p = 1;

        while (p < n)
            p *= 2;

        return p;
    }
}

//==============================================================================
int PhaseLayout::rateScale (double rate) noexcept   { return ::proref::dsp::rateScale (rate); }
int PhaseLayout::frame (double rate) noexcept       { return frameBase * rateScale (rate); }
int PhaseLayout::hop (double rate) noexcept         { return frame (rate) / overlap; }
int PhaseLayout::latency (double rate) noexcept     { return frame (rate) + slots * hop (rate); }

//==============================================================================
PhaseAlign::PhaseAlign() = default;
PhaseAlign::~PhaseAlign() = default;

void PhaseAlign::prepare (double sampleRate, int /*maxBlock*/)
{
    rate = sampleRate;
    size = PhaseLayout::frame (rate);
    bins = size / 2 + 1;
    hop = PhaseLayout::hop (rate);
    late = PhaseLayout::latency (rate);

    fft = std::make_unique<RealFft> (size);
    time = AlignedFloats (static_cast<size_t> (size));

    window.resize (static_cast<size_t> (size));

    for (int i = 0; i < size; ++i)
        window[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * piAsDouble * i / size));

    const auto ringSize = nextPowerOfTwo (late + hop + 1);
    ringMask = static_cast<std::uint32_t> (ringSize - 1);
    addedMask = static_cast<std::uint32_t> (2 * size - 1);

    for (auto& r : ring)
        r.assign (static_cast<size_t> (ringSize), 0.0f);

    added.assign (static_cast<size_t> (2 * size), 0.0f);

    const auto n = static_cast<size_t> (bins);

    for (auto& r : real)
        r.assign (static_cast<size_t> (slots) * n, 0.0f);

    for (auto& r : imaginary)
        r.assign (static_cast<size_t> (slots) * n, 0.0f);

    gates.assign (static_cast<size_t> (slots) * n, 1.0f);

    for (auto* v : { &powerLeft, &powerRight, &crossReal, &crossImaginary, &meanLeft, &meanRight, &meanReal, &meanImaginary,
                     &targetRight, &turnRight, &appliedRight, &correctionReal, &correctionImaginary })
        v->assign (n, 0.0f);

    meanSquares.assign (n, 0.0);
    held.assign (n, 1.0f);
    scratch.assign (4 * n, 0.0f);
    on.assign (n, 0);
    gateSeen.assign (n, 0);
    octaveOf.assign (n, 0);

    const auto binHz = rate / size;

    for (int k = 1; k < bins; ++k)
        octaveOf[static_cast<size_t> (k)] = static_cast<std::int8_t> (std::min (numOctaves - 1, std::max (0, static_cast<int> (std::floor (std::log2 (k * rate / size / firstOctaveHz))))));

    low = 1;
    high = std::min (bins - 2, static_cast<int> (std::floor (highestHz / binHz)));
    lowestPeak = std::max (lowestPeakBin, static_cast<int> (std::ceil (lowestHz / binHz)));
    follower = std::min (bins - 1, high + 1);

    alpha = static_cast<float> (1.0 - std::exp (-static_cast<double> (hop) / (averageSeconds * rate)));
    floorRatio = std::pow (10.0f, floorDb / 10.0f);

    for (int s = 0; s < numStages; ++s)
        stageAt[static_cast<size_t> (s)] = s * hop / 16;

    wholeLowBlend = 1.0 - std::exp (-static_cast<double> (hop) / (wholeRiseSeconds * rate));
    unrestBlend = static_cast<float> (1.0 - std::exp (-static_cast<double> (hop) / (unrestSeconds * rate)));
    unrestScale = static_cast<float> (rate / hop / static_cast<double> (high - low + 1));       // events in a hop to events a bin and second

    reset();
}

// Everything that has been learned, and every turn: as after prepare(), but for the delay line.
void PhaseAlign::forget() noexcept
{
    for (auto* v : { &powerLeft, &powerRight, &crossReal, &crossImaginary, &meanLeft, &meanRight, &meanReal, &meanImaginary,
                     &targetRight, &turnRight, &appliedRight })
        std::fill (v->begin(), v->end(), 0.0f);

    std::fill (meanSquares.begin(), meanSquares.end(), 0.0);
    std::fill (held.begin(), held.end(), 1.0f);
    std::fill (gates.begin(), gates.end(), 1.0f);
    std::fill (on.begin(), on.end(), static_cast<std::int8_t> (0));
    std::fill (gateSeen.begin(), gateSeen.end(), static_cast<std::int8_t> (0));

    for (auto& r : real)
        std::fill (r.begin(), r.end(), 0.0f);

    for (auto& r : imaginary)
        std::fill (r.begin(), r.end(), 0.0f);

    anyTurn = false;
    globalOn = false;
    globalSquares = 0.0;
    wholeLow = -1.0;
    notPolarity = {};
    standing = false;
    unrest = 0.0;
    shown = {};
}

// The averages and what was decided from them; the turns go back by themselves.
void PhaseAlign::forgetStatistics() noexcept
{
    for (auto* v : { &meanLeft, &meanRight, &meanReal, &meanImaginary, &targetRight })
        std::fill (v->begin(), v->end(), 0.0f);

    std::fill (meanSquares.begin(), meanSquares.end(), 0.0);
    std::fill (on.begin(), on.end(), static_cast<std::int8_t> (0));

    globalOn = false;
    globalSquares = 0.0;
    wholeLow = -1.0;
    notPolarity = {};
    standing = false;
    unrest = 0.0;
}

void PhaseAlign::reset() noexcept
{
    forget();

    for (auto& r : ring)
        std::fill (r.begin(), r.end(), 0.0f);

    std::fill (added.begin(), added.end(), 0.0f);

    writePosition = 0;
    hopPosition = 0;
    hopIndex = 0;
    lastLiveHop = -1000;
    toAdd = false;
    running = false;
    outputLive = false;
}

void PhaseAlign::setOn (bool shouldBeOn) noexcept       { wantOn = shouldBeOn; }
void PhaseAlign::setAmount (float zeroToOne) noexcept   { amount = std::isfinite (zeroToOne) ? std::min (1.0f, std::max (0.0f, zeroToOne)) : 0.0f; }

//==============================================================================
void PhaseAlign::process (float* left, float* right, int numSamples) noexcept
{
    // Not prepared: nothing is late and nothing is turned.
    if (hop <= 0)
        return;

    int done = 0;

    while (done < numSamples)
    {
        if (hopPosition == 0)
        {
            const auto wanted = wantOn && amount > 0.0f;

            // The frames that cover this hop were all added in hops before it.
            outputLive = hopIndex - lastLiveHop <= overlap;

            if (! running && wanted)
            {
                running = true;
            }
            else if (running && ! wanted && ! anyTurn && hopIndex - lastLiveHop > overlap)
            {
                forget();
                running = false;
            }
        }

        // The block is cut at the next stage's offset: a stage runs at its own place in the hop
        // however the audio is cut into blocks, and the hop's work is spread over the hop.
        auto next = hop;

        if (running)
            for (int s = 0; s < numStages; ++s)
            {
                const auto at = stageAt[static_cast<size_t> (s)];

                if (at == hopPosition)
                    runStage (s);
                else if (at > hopPosition)
                    next = std::min (next, at);
            }

        const auto count = std::min (numSamples - done, next - hopPosition);

        // Left: the delay and nothing else.
        {
            auto* samples = left + done;
            auto* r = ring[0].data();

            for (int i = 0; i < count; ++i)
            {
                const auto position = writePosition + static_cast<std::uint32_t> (i);
                r[position & ringMask] = samples[i];
                samples[i] = r[(position - static_cast<std::uint32_t> (late)) & ringMask];
            }
        }

        // Right: the same while no frame with a turn in it covers the output; else what the turns
        // add, on a delayed sample that is a number.
        {
            auto* samples = right + done;
            auto* r = ring[1].data();
            auto* a = added.data();

            if (outputLive)
            {
                for (int i = 0; i < count; ++i)
                {
                    const auto position = writePosition + static_cast<std::uint32_t> (i);
                    r[position & ringMask] = samples[i];
                    auto& extra = a[position & addedMask];
                    samples[i] = cleanSample (r[(position - static_cast<std::uint32_t> (late)) & ringMask]) + extra;
                    extra = 0.0f;
                }
            }
            else
            {
                for (int i = 0; i < count; ++i)
                {
                    const auto position = writePosition + static_cast<std::uint32_t> (i);
                    r[position & ringMask] = samples[i];
                    samples[i] = r[(position - static_cast<std::uint32_t> (late)) & ringMask];
                }
            }
        }

        writePosition += static_cast<std::uint32_t> (count);
        hopPosition += count;
        done += count;

        if (hopPosition == hop)
        {
            hopPosition = 0;
            ++hopIndex;
        }
    }
}

// A hop's work in ten steps, one every sixteenth of a hop, so that short blocks share it.
void PhaseAlign::runStage (int stage) noexcept
{
    switch (stage)
    {
        case 0: frameOf (0); break;
        case 1: spectrumOf (0); break;
        case 2: frameOf (1); break;
        case 3: spectrumOf (1); break;
        case 4: measure(); break;
        case 5: decide(); break;
        case 6: turn(); break;
        case 7: correction(); break;
        case 8: if (toAdd) fft->inverse (correctionReal.data(), correctionImaginary.data(), time.data()); break;
        case 9: addCorrection(); break;
        default: break;
    }
}

// The frame that ended where this hop began, under the window.
void PhaseAlign::frameOf (int channel) noexcept
{
    const auto* r = ring[static_cast<size_t> (channel)].data();
    const auto start = writePosition - static_cast<std::uint32_t> (hopPosition + size);
    auto* t = time.data();

    for (int i = 0; i < size; ++i)
    {
        const auto x = r[(start + static_cast<std::uint32_t> (i)) & ringMask];
        t[i] = (std::abs (x) <= soundLimit ? x : 0.0f) * window[static_cast<size_t> (i)];      // not a number: the comparison is false
    }
}

void PhaseAlign::spectrumOf (int channel) noexcept
{
    const auto slot = static_cast<size_t> (hopIndex % slots) * static_cast<size_t> (bins);
    fft->forward (time.data(), real[static_cast<size_t> (channel)].data() + slot, imaginary[static_cast<size_t> (channel)].data() + slot);
}

// Power and cross-spectrum of the newest frame, three bins wide, and their averages over time.
void PhaseAlign::measure() noexcept
{
    const auto slot = static_cast<size_t> (hopIndex % slots) * static_cast<size_t> (bins);
    const auto* lr = real[0].data() + slot;
    const auto* li = imaginary[0].data() + slot;
    const auto* rr = real[1].data() + slot;
    const auto* ri = imaginary[1].data() + slot;

    const auto n = static_cast<size_t> (bins);
    auto* pl = scratch.data();
    auto* pr = pl + n;
    auto* cr = pr + n;
    auto* ci = cr + n;

    for (int k = 0; k <= follower; ++k)
    {
        pl[k] = lr[k] * lr[k] + li[k] * li[k];
        pr[k] = rr[k] * rr[k] + ri[k] * ri[k];
        cr[k] = lr[k] * rr[k] + li[k] * ri[k];      // left times the conjugate of right
        ci[k] = li[k] * rr[k] - lr[k] * ri[k];
    }

    // The squares' average is kept in double: in float it runs out at low levels.
    const auto keep = 1.0 - static_cast<double> (alpha), keepSquared = keep * keep, alphaSquared = static_cast<double> (alpha) * alpha;

    for (int k = low; k <= high; ++k)
    {
        const auto i = static_cast<size_t> (k);
        const auto a = 0.25f * (pl[k - 1] + pl[k + 1]) + 0.5f * pl[k];
        const auto b = 0.25f * (pr[k - 1] + pr[k + 1]) + 0.5f * pr[k];
        const auto c = 0.25f * (cr[k - 1] + cr[k + 1]) + 0.5f * cr[k];
        const auto d = 0.25f * (ci[k - 1] + ci[k + 1]) + 0.5f * ci[k];

        powerLeft[i] = a;
        powerRight[i] = b;
        crossReal[i] = c;
        crossImaginary[i] = d;

        meanLeft[i] += alpha * (a - meanLeft[i]);
        meanRight[i] += alpha * (b - meanRight[i]);
        meanReal[i] += alpha * (c - meanReal[i]);
        meanImaginary[i] += alpha * (d - meanImaginary[i]);
        meanSquares[i] = keepSquared * meanSquares[i] + alphaSquared * static_cast<double> (a + b) * static_cast<double> (a + b);
    }
}

// What is at fault: the whole right channel, then each peak; and how far the newest frame itself
// agrees with what the averages say (its gates).
void PhaseAlign::decide() noexcept
{
    auto* total = scratch.data();           // the averaged power of both channels, bin by bin

    float loudest = 0.0f;

    for (int k = low - 1; k <= high + 1; ++k)
    {
        total[k] = meanLeft[static_cast<size_t> (k)] + meanRight[static_cast<size_t> (k)];
        loudest = std::max (loudest, total[k]);
    }

    Terms terms;
    terms.amount = wantOn ? amount : 0.0f;
    terms.onAt = 1.0f - (1.0f - faultShareAtFull) * terms.amount;
    terms.offAt = 0.5f * terms.onAt;
    terms.floor = loudest * floorRatio;
    terms.silent = ! (loudest > silencePower);

    if (terms.silent && loudest > 0.0f)
        forgetStatistics();

    unrestEvents = 0;

    // The whole spectrum as one thing: is the right channel as a whole the wrong way up?
    {
        double sumLeft = 0.0, sumRight = 0.0, sumReal = 0.0, sumImaginary = 0.0, frame = 0.0, frameReal = 0.0;
        std::array<double, numOctaves> octavePower {}, octaveReal {}, octaveAxis {}, octaveQuadrature {};

        for (int k = low; k <= high; ++k)
        {
            const auto i = static_cast<size_t> (k);
            const auto octave = static_cast<size_t> (octaveOf[i]);

            sumLeft += meanLeft[i];
            sumRight += meanRight[i];
            sumReal += meanReal[i];
            sumImaginary += meanImaginary[i];
            frame += powerLeft[i] + powerRight[i];
            frameReal += crossReal[i];
            octavePower[octave] += meanLeft[i] + meanRight[i];
            octaveReal[octave] += meanReal[i];
            octaveAxis[octave] += std::abs (meanReal[i]);
            octaveQuadrature[octave] += std::abs (meanImaginary[i]);
        }

        for (size_t b = 0; b < octaveAxis.size(); ++b)
        {
            const auto q = octaveAxis[b] > 0.0 ? octaveQuadrature[b] / octaveAxis[b] : 0.0;
            notPolarity[b] = notPolarity[b] ? q > quadratureOff : q >= quadratureOn;
        }

        const auto keep = 1.0 - static_cast<double> (alpha);
        globalSquares = keep * keep * globalSquares + static_cast<double> (alpha) * alpha * frame * frame;

        // Each octave that is loud enough to have a say: yes (it loses in mono), no (it is sound
        // as it is), or neither.
        const auto voteFloor = *std::max_element (octavePower.begin(), octavePower.end()) * std::pow (10.0, voteFloorDb / 10.0);
        int yes = 0, no = 0;

        for (size_t b = 0; b < octavePower.size(); ++b)
            if (octavePower[b] > 0.0 && octavePower[b] >= voteFloor)
            {
                const auto fault = -2.0 * octaveReal[b] / octavePower[b];

                if (fault >= terms.offAt)
                    ++yes;

                if (fault <= -terms.offAt)
                    ++no;
            }

        const auto all = sumLeft + sumRight;
        const auto fault = all > 0.0 ? -2.0 * sumReal / all : 0.0;

        // The whole is taken on a rise. A share that only hovers at what counts as a fault has not
        // risen, and the whole stays as it is.
        auto risen = true;

        if (all > 0.0 && ! terms.silent)
        {
            risen = fault - wholeLow >= wholeRise || fault >= terms.onAt + wholeFirm;
            wholeLow = std::min (fault, wholeLow + wholeLowBlend * (fault - wholeLow));
        }

        if (terms.amount <= 0.0f || terms.silent || ! (all > 0.0) || no > 0)
        {
            globalOn = false;
        }
        else if (globalOn)
        {
            globalOn = fault > -static_cast<double> (terms.offAt);      // kept until the opposite is seen
        }
        else if (fault >= terms.onAt && risen && yes >= wholeYes && sumLeft > 0.0 && sumRight > 0.0 && globalSquares > 0.0)
        {
            const auto coherence = std::min (1.0, (sumReal * sumReal + sumImaginary * sumImaginary) / (sumLeft * sumRight));
            const auto looks = all * all / globalSquares;
            const auto evidence = looksScale * std::max (0.0, looks - looksNotCounted) * -std::log (std::max (leastIncoherence, 1.0 - coherence));
            globalOn = evidence >= evidenceOn;
        }

        // The whole is let go for a frame that is itself sound: closed where turning it would lose
        // as much as counts as a fault, open from half of that.
        const auto frameFault = frame > 0.0 ? static_cast<float> (-2.0 * frameReal / frame) : 0.0f;
        wholeAgree = globalOn ? smoothStep ((frameFault + terms.onAt) / (terms.onAt - terms.offAt)) : 1.0f;
    }

    decidePeaks (terms);

    // How unsettled the peaks' decisions are, over the whole judged range. From `unrestOn` the
    // peaks stand down, from the next hop on; they go on being decided, and counted, as if they
    // did not, so that standing down does not itself settle the count.
    unrest += static_cast<double> (unrestBlend) * (static_cast<double> (unrestScale) * unrestEvents - unrest);
    standing = standing ? unrest > unrestOff : unrest >= unrestOn;

    shown.whole = globalOn;
}

void PhaseAlign::decidePeaks (const Terms& terms) noexcept
{
    const auto n = static_cast<size_t> (bins);
    auto* gate = gates.data() + static_cast<size_t> (hopIndex % slots) * n;
    const auto* total = scratch.data();
    auto* shape = scratch.data() + n;       // the newest frame's own power

    // The bins that are not judged (0, and over 20 kHz) go with the whole, so that a whole channel
    // turned is turned whole. Every bin over `high` is the same at every moment: only the first of
    // them, the follower, is worked out, and turn() copies it to the rest.
    const auto wholeTurn = globalOn ? pi : 0.0f;
    const auto mark = static_cast<std::int8_t> (wholeAgree < 1.0f ? slots : 0);

    for (int k = 0; k < low; ++k)
    {
        targetRight[static_cast<size_t> (k)] = wholeTurn;
        gate[k] = wholeAgree;
        gateSeen[static_cast<size_t> (k)] = std::max (gateSeen[static_cast<size_t> (k)], mark);
    }

    targetRight[static_cast<size_t> (follower)] = wholeTurn;
    gate[follower] = wholeAgree;
    gateSeen[static_cast<size_t> (follower)] = std::max (gateSeen[static_cast<size_t> (follower)], mark);

    for (int k = low - 1; k <= high + 1; ++k)
        shape[k] = powerLeft[static_cast<size_t> (k)] + powerRight[static_cast<size_t> (k)];

    // The peaks are those of the averaged spectrum (what has been sounding, and is decided on) and
    // the newest frame's own (what sounds now, so that a new partial is whole). Every bin within
    // `reach` of a peak goes with the nearest, a tie to the lower; a bin near none is its own.
    int previous = -1, start = low;

    for (int k = low; k <= high; ++k)
    {
        if ((total[k] > total[k - 1] && total[k] >= total[k + 1]) || (shape[k] > shape[k - 1] && shape[k] >= shape[k + 1]))
        {
            if (previous >= 0)
            {
                const auto border = std::min ((previous + k) / 2, previous + reach);
                settle (start, border, previous, terms);
                start = border + 1;
            }

            const auto first = std::max (start, k - reach);

            for (int lone = start; lone < first; ++lone)
                settle (lone, lone, lone, terms);

            start = first;
            previous = k;
        }
    }

    if (previous >= 0)
    {
        const auto border = std::min (high, previous + reach);
        settle (start, border, previous, terms);
        start = border + 1;
    }

    for (int lone = start; lone <= high; ++lone)
        settle (lone, lone, lone, terms);
}

// One peak and the bins `from` to `to` that go with it: at fault or not, the turn wanted, and the
// newest frame's gates.
void PhaseAlign::settle (int from, int to, int peak, const Terms& terms) noexcept
{
    const auto n = static_cast<size_t> (bins);
    auto* gate = gates.data() + static_cast<size_t> (hopIndex % slots) * n;
    const auto* gateBefore = gates.data() + static_cast<size_t> ((hopIndex + lookAhead) % slots) * n;      // the frame before this one
    const auto p = static_cast<size_t> (peak);
    const auto t = scratch[p];              // the peak's averaged power, both channels

    auto isOn = false;

    if (! terms.silent && peak >= lowestPeak && t >= terms.floor && t > 0.0f)
    {
        // The share as it is once the whole has been turned.
        const auto fault = (globalOn ? 2.0f : -2.0f) * meanReal[p] / t;

        if (terms.amount <= 0.0f || (! globalOn && notPolarity[static_cast<size_t> (octaveOf[p])]))
        {
            isOn = false;
        }
        else if (on[p] != 0)
        {
            isOn = fault > terms.offAt;
        }
        else if (fault >= terms.onAt)
        {
            // Products of averages in double. Measured: in float they run out at a millionth of a
            // millionth of full level, and the turn with them (-44 dB from what it should be).
            const auto product = static_cast<double> (meanLeft[p]) * meanRight[p];
            const auto crossSquared = static_cast<double> (meanReal[p]) * meanReal[p] + static_cast<double> (meanImaginary[p]) * meanImaginary[p];
            const auto coherence = product > 0.0 ? static_cast<float> (std::min (1.0, crossSquared / product)) : 0.0f;
            const auto looks = meanSquares[p] > 0.0 ? static_cast<float> (static_cast<double> (t) * t / meanSquares[p]) : 1.0f;
            const auto evidence = looksScale * std::max (0.0f, looks - static_cast<float> (looksNotCounted)) * -std::log (std::max (static_cast<float> (leastIncoherence), 1.0f - coherence));
            isOn = evidence >= evidenceOn;
        }
    }

    // The right channel's polarity, and nothing else. Under the whole, a peak that is at fault once
    // the whole has been turned is the one left as it came. While the peaks stand down, each is
    // turned as if it were not at fault; what it would be is still kept in `on` and counted.
    const auto acts = isOn && ! standing;
    const auto wanted = (acts != globalOn && terms.amount > 0.0f) ? pi : 0.0f;

    // The peak's own gate, from its bins together: is this frame, around this peak, itself at
    // fault? Closed at half of what counts as a fault, open from it.
    float peakAgree = 1.0f;

    if (! globalOn)
    {
        float c = 0.0f, power = 0.0f;

        for (int k = from; k <= to; ++k)
        {
            c += crossReal[static_cast<size_t> (k)];
            power += powerLeft[static_cast<size_t> (k)] + powerRight[static_cast<size_t> (k)];
        }

        if (power > 0.0f)
            peakAgree = smoothStep ((-2.0f * c / power - terms.offAt) / (terms.onAt - terms.offAt));
    }

    for (int k = from; k <= to; ++k)
    {
        const auto i = static_cast<size_t> (k);

        if ((on[i] != 0) != isOn)
            ++unrestEvents;

        on[i] = isOn ? 1 : 0;
        targetRight[i] = wanted;

        // A bin is turned for a frame only as far as that frame, in that bin, is itself at fault:
        // closed at a share of 0, open from half of what counts as a fault. Asked of every bin that
        // has a turn, also one on its way back. Under the whole: the whole's gate.
        float agree = 1.0f;

        if (globalOn)
        {
            agree = wholeAgree;
        }
        else if (isOn || ! isZero (turnRight[i]))
        {
            const auto power = powerLeft[i] + powerRight[i];

            if (power > 0.0f)
                agree = smoothStep (-2.0f * crossReal[i] / power / terms.offAt);

            agree = std::min (agree, peakAgree);
        }

        if (isOn && ! globalOn && agree < 1.0f && gateBefore[k] >= 1.0f)
            ++unrestEvents;

        gate[k] = agree;

        if (agree < 1.0f)
            gateSeen[i] = static_cast<std::int8_t> (slots);
    }
}

// Each bin's turn moves towards the one wanted, and is held back by the gates of the frame that
// is turned now and of those that wait behind it.
void PhaseAlign::turn() noexcept
{
    const auto n = static_cast<size_t> (bins);
    const auto oldest = (hopIndex - lookAhead) % slots;     // negative before the first frames: no gate is read then

    bool any = false;

    for (int k = 0; k <= follower; ++k)
    {
        const auto i = static_cast<size_t> (k);

        turnRight[i] += std::min (slew, std::max (-slew, targetRight[i] - turnRight[i]));

        if (isZero (turnRight[i]))
        {
            held[i] = 1.0f;
            appliedRight[i] = 0.0f;
            continue;
        }

        float open = 1.0f;

        if (hopIndex >= lookAhead && (held[i] < 1.0f || gateSeen[i] != 0))
            for (int s = 0; s < slots; ++s)
                open = std::min (open, gates[static_cast<size_t> ((oldest + s) % slots) * n + i] + static_cast<float> (s) * gateStep);

        if (gateSeen[i] > 0)
            --gateSeen[i];

        held[i] = std::min (open, held[i] + gateStep);
        appliedRight[i] = turnRight[i] * held[i];
        any = true;
    }

    if (follower + 1 < bins)
        std::fill (appliedRight.begin() + follower + 1, appliedRight.end(), appliedRight[static_cast<size_t> (follower)]);

    anyTurn = any;
}

// What the turn adds to the frame that has waited: X (e^(j angle) - 1), for the right channel.
void PhaseAlign::correction() noexcept
{
    toAdd = false;

    if (hopIndex < lookAhead || ! anyTurn)
        return;

    const auto slot = static_cast<size_t> ((hopIndex - lookAhead) % slots) * static_cast<size_t> (bins);
    const auto* xr = real[1].data() + slot;
    const auto* xi = imaginary[1].data() + slot;
    const auto* applied = appliedRight.data();
    auto* dr = correctionReal.data();
    auto* di = correctionImaginary.data();

    bool any = false;
    float lastAngle = 0.0f, c = 1.0f, s = 0.0f;

    for (int k = 0; k < bins; ++k)
    {
        const auto angle = applied[k];

        if (isZero (angle))
        {
            dr[k] = 0.0f;
            di[k] = 0.0f;
            continue;
        }

        if (angle < lastAngle || angle > lastAngle)
        {
            const auto flip = angle >= pi;      // exactly the other polarity: no turn is further than half
            c = flip ? -1.0f : std::cos (angle);
            s = flip ? 0.0f : std::sin (angle);
            lastAngle = angle;
        }

        const auto less = c - 1.0f;
        dr[k] = xr[k] * less - xi[k] * s;
        di[k] = xr[k] * s + xi[k] * less;
        any = any || ! isZero (dr[k]) || ! isZero (di[k]);
    }

    toAdd = any;
}

// The correction, under the window again, goes in from where the next hop's output begins.
void PhaseAlign::addCorrection() noexcept
{
    if (toAdd)
    {
        auto* a = added.data();
        const auto start = writePosition + static_cast<std::uint32_t> (hop - hopPosition);
        const auto* t = time.data();

        for (int i = 0; i < size; ++i)
            a[(start + static_cast<std::uint32_t> (i)) & addedMask] += t[i] * window[static_cast<size_t> (i)] * synthesisScale;

        lastLiveHop = hopIndex;
    }

    shown.correcting = hopIndex - lastLiveHop <= overlap;
}

} // namespace proref::dsp
