#include "PhaseAlign.h"

#include "BandSplit.h"
#include "Spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <tuple>

namespace proref::dsp
{
namespace
{
    constexpr float pi = 3.14159265358979323846f;
    constexpr double piAsDouble = 3.14159265358979323846;

    // Every value below is this project's own: "reasoned" from the public idea named, or
    // "measured", with the figure that decided it. The decisions' own are in PhaseJudge.cpp.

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

    // The ten ranges are octaves: under 62.5 Hz, then doubling, the last from 16 to 20 kHz. The
    // bins outside them, DC and what nobody hears, go with the whole. Reasoned.
    constexpr double firstOctaveHz = 31.25;
    constexpr double highestHz = 20000.0;

    // The low end is turned as one up to here. Its turn passes into that of the next range in one of
    // nine places, a bin apart, in the octave above: where the mono sum gains most, by the channels'
    // shared sound of the last two seconds. It moves for this part of all that is there.
    constexpr double lowEndHz = 120.0;
    constexpr int numPlaces = 9;
    constexpr float betterPlace = 0.005f;

    // It passes over this many bins to either side. Measured: at half a bin a bass's harmonic that
    // lies there loses 0.6 to 2.2 dB, with this 0.2 to 1.2 dB. The next border, near 250 Hz, is
    // wider: as a step it took up to 2.2 dB from a third of an octave there, so 0.7 dB. Between the
    // ranges over it it is a step: wider, it takes from the tones that lie on it.
    constexpr float lowEndHalf = 2.0f, nextHalf = 4.0f, rangeHalf = 0.5f;
    constexpr int borderBins = numPlaces + 2;   // that a place can touch
    constexpr float borderStep = 0.25f;         // bins a hop

    inline float easing (float x) noexcept      { return x <= 0.0f ? 0.0f : (x >= 1.0f ? 1.0f : x * x * (3.0f - 2.0f * x)); }

    // How far a border between two ranges may be laid from its octave: a tenth of its bin, one to
    // four bins. Four is a Hann main lobe and its first side lobes. Measured: at a quarter the drum
    // hits over an inverted bass lose 1.3 dB of their peak, at a tenth 0.7 dB.
    constexpr double aroundPart = 0.1;
    constexpr int mostAround = 4;

    // Between two ranges treated alike the border lies in the weakest bin near it, by the power of
    // the last second, and moves only to one 3 dB weaker. Reasoned.
    constexpr double usualSeconds = 1.0;
    constexpr float weaker = 0.5f;

    // Between a turned range and one that is not, it lies where the shared sound of the last two
    // seconds changes from opposite to alike, and moves only for this part of all that is there.
    // Measured: a song's inverted 125 to 500 Hz comes back to within 0.0 to 0.6 dB of the sound
    // song with it, 1.9 to 3.0 dB with the weakest bin alone.
    constexpr double leanSeconds = 2.0;
    constexpr float betterCut = 0.1f;

    // The furthest a turn moves in a hop: half a turn in 36 hops (0.384 s at 48 kHz). Measured:
    // the level dips 0.05 dB (1 kHz) to 0.11 dB (82 Hz) while a tone is turned; at four times
    // this, 0.45 dB.
    constexpr float slew = 5.0f * pi / 180.0f;

    // Further than this beyond its turn, the low end's angle is on the way round, not back.
    constexpr float farBeyond = 20.0f * pi / 180.0f;

    // A gate opens again by this much a hop: over the frames that wait. Reasoned.
    constexpr float gateStep = 1.0f / static_cast<float> (slots);

    // A sample over this (60 dB over full scale), or not a number, is read as 0 by the frames.
    // Reasoned: it keeps the squared sums finite in float at the longest frame.
    constexpr float soundLimit = 1000.0f;

    // Not "== 0.0f": the compilers' warning about comparing floats is right nearly always.
    inline bool isZero (float x) noexcept       { return ! (x < 0.0f || x > 0.0f); }

    inline float wrapped (float x) noexcept     { return x > pi ? x - 2.0f * pi : (x < -pi ? x + 2.0f * pi : x); }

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

    for (auto* v : { &appliedRight, &correctionReal, &correctionImaginary, &usual, &lean })
        v->assign (n, 0.0f);

    const auto binHz = rate / size;
    low = 1;
    high = std::min (bins - 2, static_cast<int> (std::floor (highestHz / binHz)));

    octave[0] = low;

    for (int b = 1; b < numRanges; ++b)
        octave[static_cast<size_t> (b)] = std::min (high + 1, static_cast<int> (std::ceil (firstOctaveHz * std::pow (2.0, b) / binHz)));

    octave[static_cast<size_t> (numRanges)] = high + 1;
    lowEnd = static_cast<int> (lowEndHz / binHz);

    const auto blend = [this] (double seconds) { return static_cast<float> (1.0 - std::exp (-static_cast<double> (hop) / (seconds * rate))); };
    usualBlend = blend (usualSeconds);
    leanBlend = blend (leanSeconds);
    judge.prepare (rate / hop);

    // A sine of level 1 in both channels is 1 to the judge, whatever the frame's length: Hann's
    // squares add up to three eighths of it.
    powerScale = 2.0 / (0.375 * static_cast<double> (size) * static_cast<double> (size));

    for (int s = 0; s < numStages; ++s)
        stageAt[static_cast<size_t> (s)] = s * hop / 16;

    reset();
}

// Everything that has been learned, and every turn: as after prepare(), but for the delay line.
void PhaseAlign::forget() noexcept
{
    for (auto* v : { &appliedRight, &usual, &lean })
        std::fill (v->begin(), v->end(), 0.0f);

    for (auto& g : gates)
        g.fill (1.0f);

    held.fill (1.0f);
    turned.fill (0.0f);
    readings.fill (PhaseReading());
    lowReading = {};
    firstBin = octave;
    lowWasOn = false;
    place = 0;
    tried = 0;
    placeAll = 0.0f;
    placeReal.fill (0.0f);
    placeImaginary.fill (0.0f);

    for (int p = 0; p < rest; ++p)
        borders[static_cast<size_t> (p)] = borderOf (p);

    judge.reset();

    for (auto& r : real)
        std::fill (r.begin(), r.end(), 0.0f);

    for (auto& r : imaginary)
        std::fill (r.begin(), r.end(), 0.0f);

    anyTurn = false;
    shown = {};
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

void PhaseAlign::recall (const PhaseMemory& m) noexcept
{
    reset();
    judge.recall (m);
}

void PhaseAlign::forgetAll() noexcept       { recall ({}); }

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

// Where the range ends and the next begins. Each bin near there is heard first: its power, and
// what the channels share in it, of that of all of them, so that a loud moment counts for no more
// than a quiet one. A hit says nothing of the fault under it.
void PhaseAlign::layBorder (int range) noexcept
{
    const auto slot = static_cast<size_t> (hopIndex % slots) * static_cast<size_t> (bins);
    const auto* lr = real[0].data() + slot;
    const auto* li = imaginary[0].data() + slot;
    const auto* rr = real[1].data() + slot;
    const auto* ri = imaginary[1].data() + slot;

    const auto end = static_cast<size_t> (range + 1);
    const auto around = std::max (1, std::min (mostAround, static_cast<int> (aroundPart * octave[end])));
    const auto from = std::max (low + 1, octave[end] - around);
    const auto to = std::min (high, octave[end] + around);
    auto border = std::min (high, firstBin[end]);
    float power = 0.0f;

    for (int k = from; k <= to; ++k)
    {
        const auto own = lr[k] * lr[k] + li[k] * li[k] + rr[k] * rr[k] + ri[k] * ri[k];
        auto& average = usual[static_cast<size_t> (k)];
        average += usualBlend * (own - average);
        power += own;
    }

    if (power > 0.0f && ! judge.struck (range) && ! judge.struck (range + 1))
        for (int k = from; k <= to; ++k)
        {
            auto& average = lean[static_cast<size_t> (k)];
            average += leanBlend * ((lr[k] * rr[k] + li[k] * ri[k]) / power - average);
        }

    if (judge.turned (range) == judge.turned (range + 1))
    {
        for (int k = from; k <= to; ++k)
            if (usual[static_cast<size_t> (k)] < weaker * usual[static_cast<size_t> (border)])
                border = k;
    }
    else
    {
        // What is alike is to lie on the side that is not turned.
        const auto sign = judge.turned (range) ? -1.0f : 1.0f;
        float sum = 0.0f, all = 0.0f, most = 0.0f, here = 0.0f;
        auto best = from;

        for (int k = from; k <= to; ++k)
        {
            if (k == border)
                here = sum;

            if (sum > most)
            {
                most = sum;
                best = k;
            }

            sum += sign * lean[static_cast<size_t> (k)];
            all += std::abs (lean[static_cast<size_t> (k)]);
        }

        if (most > here + betterCut * all)
            border = best;
    }

    firstBin[end] = std::max (border, firstBin[end - 1]);
}

// What the newest frame says of each range.
void PhaseAlign::measure() noexcept
{
    for (int b = 0; b < numRanges - 1; ++b)
        layBorder (b);

    layLowEnd();

    const auto slot = static_cast<size_t> (hopIndex % slots) * static_cast<size_t> (bins);
    const auto* lr = real[0].data() + slot;
    const auto* li = imaginary[0].data() + slot;
    const auto* rr = real[1].data() + slot;
    const auto* ri = imaginary[1].data() + slot;

    const auto readingOf = [&] (int first, int end)
    {
        float power = 0.0f, along = 0.0f, across = 0.0f;

        for (int k = first; k < end; ++k)
        {
            power += lr[k] * lr[k] + li[k] * li[k] + rr[k] * rr[k] + ri[k] * ri[k];
            along += lr[k] * rr[k] + li[k] * ri[k];
            across += li[k] * rr[k] - lr[k] * ri[k];
        }

        return PhaseReading { powerScale * static_cast<double> (power), powerScale * static_cast<double> (along), powerScale * static_cast<double> (across) };
    };

    for (size_t b = 0; b < numRanges; ++b)
        readings[b] = readingOf (firstBin[b], firstBin[b + 1]);

    lowReading = readingOf (low, lowEnd + 1);
}

void PhaseAlign::decide() noexcept
{
    judge.hop (readings, lowReading, wantOn ? amount : 0.0f);

    auto& newest = gates[static_cast<size_t> (hopIndex % slots)];
    newest[0] = judge.lowGate();

    for (int p = 1; p < rest; ++p)
        newest[static_cast<size_t> (p)] = judge.gate (rangeOf (p));

    newest[static_cast<size_t> (rest)] = 1.0f;
    shown.whole = judge.whole();
}

// Where a part's turn passes into that of the next.
float PhaseAlign::borderOf (int part) const noexcept
{
    return part == 0 ? static_cast<float> (lowEnd + place) + 0.5f : static_cast<float> (firstBin[static_cast<size_t> (rangeOf (part) + 1)]) - 0.5f;
}

// Moves every part's turn towards what was decided, and gates it for the frame that has waited.
void PhaseAlign::turn() noexcept
{
    const auto oldest = (hopIndex + 1) % slots;     // the slot of the frame that is turned now
    std::array<float, numParts> given;
    anyTurn = false;

    for (int p = 0; p < numParts; ++p)
    {
        const auto i = static_cast<size_t> (p);

        // The gates of the frames behind it close ahead of a hit, a step a frame.
        auto open = 1.0f;

        for (int s = 0; s < slots; ++s)
            open = std::min (open, gates[static_cast<size_t> ((oldest + s) % slots)][i] + static_cast<float> (s) * gateStep);

        held[i] = std::min (open, held[i] + gateStep);

        const auto isLow = p == 0, isRest = p == rest;
        const auto side = (isLow && ! judge.whole() ? judge.lowRecently() : (isRest || isLow ? judge.side() : judge.side (rangeOf (p)))) < 0.0 ? -pi : pi;
        const auto on = isLow ? judge.lowTurned() : (isRest ? judge.whole() : judge.turned (rangeOf (p)));
        const auto now = isLow ? judge.lowAtOnce() : (isRest ? judge.atOnce() : judge.atOnce (rangeOf (p)));
        const auto wanted = ! on ? 0.0f : (isLow && ! judge.whole() ? static_cast<float> (judge.lowAngle()) : side);
        auto& t = turned[i];

        // Behind a shut gate a turn is not heard: one that is let go there is gone at once. So is
        // one that ends, or begins, with the music.
        if (now || (! on && isZero (held[i])))
            t = wanted;

        // Half a turn is the same both ways round: the way back is free to choose again.
        const auto letGo = isLow && lowWasOn && ! on;

        if (std::abs (t) >= pi && (! isLow || letGo))
            t = side;
        else if (letGo)
        {
            // A low end whose angle has gone on beyond its turn goes back that way, further round.
            const auto beyond = wrapped (static_cast<float> (judge.lowRecently()) - t);

            if (beyond * t > 0.0f && std::abs (beyond) > farBeyond)
                t += t > 0.0f ? -2.0f * pi : 2.0f * pi;
        }

        if (isLow)
            lowWasOn = on;

        const auto way = on ? wrapped (wanted - t) : -t;
        t = std::abs (way) <= slew ? wanted : t + (way < 0.0f ? -slew : slew);

        if (on)
            t = wrapped (t);
        given[i] = t * held[i];
        anyTurn = anyTurn || ! isZero (t);
    }

    // DC and all above 20 kHz are the rest's; at each border between two parts the angle passes from
    // the one to the other, the shorter way round.
    auto* a = appliedRight.data();
    a[0] = std::abs (given[0]) > 0.5f * pi ? pi : 0.0f;
    std::fill (a + high + 1, a + bins, given[static_cast<size_t> (rest)]);
    auto k = low;

    for (int p = 0; p < rest; ++p)
    {
        const auto i = static_cast<size_t> (p);
        const auto from = given[i];

        if (p == rest - 1)
        {
            std::fill (a + std::min (k, high + 1), a + high + 1, from);
            break;
        }

        borders[i] += std::min (borderStep, std::max (-borderStep, borderOf (p) - borders[i]));
        const auto half = p == 0 ? lowEndHalf : (p == 1 ? nextHalf : rangeHalf);
        const auto start = borders[i] - half;
        const auto first = std::max (k, static_cast<int> (std::ceil (start)));
        const auto end = std::max (first, static_cast<int> (std::ceil (start + 2.0f * half)));
        const auto step = wrapped (given[i + 1] - from);

        std::fill (a + k, a + first, from);

        for (k = first; k < end; ++k)
            a[k] = from + step * easing ((static_cast<float> (k) - start) / (2.0f * half));
    }
}

// How much the mono sum gains over the low end when its turn passes into the next range's there.
float PhaseAlign::gainOfPlace (int step) const noexcept
{
    const auto from = judge.lowTurned() ? static_cast<float> (judge.lowAngle()) : 0.0f;
    const auto way = wrapped ((judge.turned (PhaseJudge::numLow) ? pi : 0.0f) - from);
    const auto start = static_cast<float> (step) + 0.5f - lowEndHalf;
    float sum = 0.0f;

    for (int i = 0; i < borderBins; ++i)
    {
        const auto angle = from + way * easing ((static_cast<float> (i + 1) - start) / (2.0f * lowEndHalf));
        sum += placeReal[static_cast<size_t> (i)] * std::cos (angle) + placeImaginary[static_cast<size_t> (i)] * std::sin (angle);
    }

    return sum;
}

// One place a hop is tried against the one it is at.
void PhaseAlign::layLowEnd() noexcept
{
    static_assert (std::tuple_size<decltype (placeReal)>::value == static_cast<size_t> (borderBins), "a value for each bin that a place can touch");

    const auto slot = static_cast<size_t> (hopIndex % slots) * static_cast<size_t> (bins);
    float power = 0.0f;
    std::array<float, borderBins> along {}, across {};

    for (int i = 0; i < borderBins; ++i)
    {
        const auto k = slot + static_cast<size_t> (lowEnd + 1 + i);
        const auto lr = real[0][k], li = imaginary[0][k], rr = real[1][k], ri = imaginary[1][k];
        along[static_cast<size_t> (i)] = lr * rr + li * ri;
        across[static_cast<size_t> (i)] = li * rr - lr * ri;
        power += lr * lr + li * li + rr * rr + ri * ri;
    }

    if (power > 0.0f && ! judge.lowStruck() && ! judge.lowWaits() && ! judge.struck (PhaseJudge::numLow))
    {
        placeAll += leanBlend * (1.0f - placeAll);

        for (size_t i = 0; i < placeReal.size(); ++i)
        {
            placeReal[i] += leanBlend * (along[i] / power - placeReal[i]);
            placeImaginary[i] += leanBlend * (across[i] / power - placeImaginary[i]);
        }
    }

    tried = (tried + 1) % numPlaces;

    if (! judge.whole() && (judge.lowTurned() || judge.turned (PhaseJudge::numLow)) && gainOfPlace (tried) > gainOfPlace (place) + betterPlace * placeAll)
        place = tried;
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
            const auto flip = isZero (std::abs (angle) - pi);       // exactly the other polarity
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
