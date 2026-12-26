#pragma once

// Test signals whose width is known band by band, the plug-in's own bands with each band's side
// scaled (what a stereo match does to the audio), and what a signal's bands read: side against
// mid, in dB, through the series writer the stereo match itself measures with.
//
// Where a rule has a slope, a test works out what it expects from the widths it reads here, not
// from the number a signal was asked for: a band made "at -6 dB" from sounds that cross the
// crossovers reads -5.8 or -6.3.

#include "Signals.h"

#include "dsp/BandSplit.h"
#include "dsp/DynamicsSolve.h"
#include "dsp/StereoSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

namespace width
{

inline constexpr int numBands = proref::dsp::BandLayout::numBands;

using Split = proref::dsp::SeriesWriter::Split;
using PerBand = std::array<double, numBands>;
using Mono = std::vector<float>;

inline double decibels (double power)   { return 10.0 * std::log10 (std::max (power, 1.0e-300)); }

//==============================================================================
/** White noise in one channel, uniform in +-1. Always the same for one seed, on every machine. */
inline Mono noise (int count, std::uint32_t seed)
{
    Mono samples (static_cast<size_t> (count));
    std::uint32_t state = seed * 2654435761u + 12345u;

    for (auto& sample : samples)
    {
        state = state * 1664525u + 1013904223u;
        sample = static_cast<float> (static_cast<double> (state >> 8) / 8388608.0 - 1.0);
    }

    return samples;
}

/** A second-order low-pass or high-pass (the well-known cookbook forms, Q 0.707). */
struct Section
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;

    static Section lowPass (double rate, double hz)
    {
        const auto w = 2.0 * signals::pi * hz / rate;
        const auto alpha = std::sin (w) / (2.0 * 0.7071), c = std::cos (w), a0 = 1.0 + alpha;
        return { (1.0 - c) / 2.0 / a0, (1.0 - c) / a0, (1.0 - c) / 2.0 / a0, -2.0 * c / a0, (1.0 - alpha) / a0 };
    }

    static Section highPass (double rate, double hz)
    {
        const auto w = 2.0 * signals::pi * hz / rate;
        const auto alpha = std::sin (w) / (2.0 * 0.7071), c = std::cos (w), a0 = 1.0 + alpha;
        return { (1.0 + c) / 2.0 / a0, -(1.0 + c) / a0, (1.0 + c) / 2.0 / a0, -2.0 * c / a0, (1.0 - alpha) / a0 };
    }
};

inline Mono filtered (Mono samples, std::initializer_list<Section> sections)
{
    for (const auto& section : sections)
    {
        double s1 = 0.0, s2 = 0.0;

        for (auto& sample : samples)
        {
            const auto in = static_cast<double> (sample);
            const auto out = section.b0 * in + s1;
            s1 = section.b1 * in - section.a1 * out + s2;
            s2 = section.b2 * in - section.a2 * out;
            sample = static_cast<float> (out);
        }
    }

    return samples;
}

inline double powerOf (const Mono& samples)
{
    double sum = 0.0;

    for (const auto sample : samples)
        sum += static_cast<double> (sample) * static_cast<double> (sample);

    return samples.empty() ? 0.0 : sum / static_cast<double> (samples.size());
}

/** Noise between two frequencies, 48 dB an octave at each end (0: open at that end). */
inline Mono bandNoise (int count, std::uint32_t seed, double fromHz, double toHz, double rate = 48000.0)
{
    auto samples = noise (count, seed);

    if (fromHz > 0.0)
        samples = filtered (std::move (samples), { Section::highPass (rate, fromHz), Section::highPass (rate, fromHz),
                                                   Section::highPass (rate, fromHz), Section::highPass (rate, fromHz) });

    if (toHz > 0.0)
        samples = filtered (std::move (samples), { Section::lowPass (rate, toHz), Section::lowPass (rate, toHz),
                                                   Section::lowPass (rate, toHz), Section::lowPass (rate, toHz) });

    return samples;
}

inline Mono midOf (const signals::Stereo& signal)
{
    Mono mid (signal.left.size());

    for (size_t i = 0; i < mid.size(); ++i)
        mid[i] = 0.5f * (signal.left[i] + signal.right[i]);

    return mid;
}

inline Mono sideOf (const signals::Stereo& signal)
{
    Mono side (signal.left.size());

    for (size_t i = 0; i < side.size(); ++i)
        side[i] = 0.5f * (signal.left[i] - signal.right[i]);

    return side;
}

/** Left and right from a mid and a side as they are. */
inline signals::Stereo fromMidSide (const Mono& mid, const Mono& side)
{
    signals::Stereo s;
    s.left.resize (mid.size());
    s.right.resize (mid.size());

    for (size_t i = 0; i < mid.size(); ++i)
    {
        const auto d = i < side.size() ? side[i] : 0.0f;
        s.left[i] = mid[i] + d;
        s.right[i] = mid[i] - d;
    }

    return s;
}

/** The whole side of a signal turned up or down, the mid as it is: every band's S/M moves by
    exactly that, through either split.
*/
inline signals::Stereo withSideScaled (const signals::Stereo& signal, double sideDb)
{
    auto side = sideOf (signal);
    const auto gain = static_cast<float> (signals::dbToGain (sideDb));

    for (auto& sample : side)
        sample *= gain;

    return fromMidSide (midOf (signal), side);
}

/** Left and right from a mid and a side: the side is put `sideDb` against the mid, whatever
    their own levels (a side of nothing stays nothing).
*/
inline signals::Stereo withWidth (const Mono& mid, const Mono& side, double sideDb)
{
    const auto sidePower = powerOf (side);
    const auto gain = sidePower > 0.0 ? signals::dbToGain (sideDb) * std::sqrt (powerOf (mid) / sidePower) : 0.0;

    signals::Stereo s;
    s.left.resize (mid.size());
    s.right.resize (mid.size());

    for (size_t i = 0; i < mid.size(); ++i)
    {
        const auto m = static_cast<double> (mid[i]);
        const auto d = gain * static_cast<double> (i < side.size() ? side[i] : 0.0f);
        s.left[i] = static_cast<float> (m + d);
        s.right[i] = static_cast<float> (m - d);
    }

    return s;
}

inline void addTo (signals::Stereo& sum, const signals::Stereo& other, double gain = 1.0)
{
    for (size_t i = 0; i < sum.left.size() && i < other.left.size(); ++i)
    {
        sum.left[i] = static_cast<float> (static_cast<double> (sum.left[i]) + gain * static_cast<double> (other.left[i]));
        sum.right[i] = static_cast<float> (static_cast<double> (sum.right[i]) + gain * static_cast<double> (other.right[i]));
    }
}

/** The four layers music() is made of, low to high: where each lies, how loud it is and how it
    moves. Each one reaches across a crossover into the bands beside its own.
*/
struct Layer
{
    double fromHz = 0.0, toHz = 0.0;        // 0: open at that end
    double levelDb = 0.0;
    double beatSeconds = 0.0;               // 0: steady. Else it is struck this often and dies away to a floor
};

inline std::array<Layer, numBands> layers()
{
    return {{ { 0.0, 170.0, 0.0, 0.5 },
              { 110.0, 1000.0, -3.0, 0.0 },
              { 650.0, 6000.0, -6.0, 0.0 },
              { 4000.0, 15000.0, -10.0, 0.125 } }};
}

/** One layer of music(): a mid and a side of its own, the side `sideDb` against the mid. The
    side may be made wider (or narrower) by `chorusDb` in every other section of
    `sectionSeconds`: a song whose chorus is wider than its verse.
*/
inline signals::Stereo layerOf (int index, int count, std::uint32_t seed, double sideDb, double rate,
                                double chorusDb = 0.0, double sectionSeconds = 0.0, double levelDb = 0.0)
{
    auto layer = layers()[static_cast<size_t> (index)];
    layer.levelDb += levelDb;
    const auto shaped = [&layer, rate] (Mono samples)
    {
        if (layer.fromHz > 0.0)
            samples = filtered (std::move (samples), { Section::highPass (rate, layer.fromHz), Section::highPass (rate, layer.fromHz) });

        if (layer.toHz > 0.0)
            samples = filtered (std::move (samples), { Section::lowPass (rate, layer.toHz), Section::lowPass (rate, layer.toHz) });

        return samples;
    };

    const auto base = seed * 16u + static_cast<std::uint32_t> (index) * 2u;
    auto s = withWidth (shaped (noise (count, base + 1u)), shaped (noise (count, base + 2u)), sideDb);
    const auto level = 0.25 * signals::dbToGain (layer.levelDb) / std::sqrt (std::max (powerOf (s.left), 1.0e-30));
    const auto chorus = signals::dbToGain (chorusDb);

    for (int i = 0; i < count; ++i)
    {
        const auto n = static_cast<size_t> (i);
        const auto t = static_cast<double> (i) / rate;
        const auto beat = layer.beatSeconds > 0.0 ? 0.35 + 0.65 * std::exp (-std::fmod (t, layer.beatSeconds) / (0.3 * layer.beatSeconds)) : 1.0;
        const auto inChorus = sectionSeconds > 0.0 && (static_cast<int> (t / sectionSeconds) % 2) == 1;
        const auto m = 0.5 * (static_cast<double> (s.left[n]) + static_cast<double> (s.right[n]));
        const auto d = 0.5 * (static_cast<double> (s.left[n]) - static_cast<double> (s.right[n])) * (inChorus ? chorus : 1.0);

        s.left[n] = static_cast<float> (level * beat * (m + d));
        s.right[n] = static_cast<float> (level * beat * (m - d));
    }

    return s;
}

/** Something like music: four layers of sound, one mostly in each band and each reaching into
    its neighbours (a bass that is struck, two steady layers, a top that ticks), each with a
    side of its own that lies `widthsDb` against its mid. A band then reads near its layer's
    width, not on it. Always the same for one seed. `levelsDb` turns single layers up or down.
*/
inline signals::Stereo music (double seconds, std::uint32_t seed, const PerBand& widthsDb, double rate = 48000.0,
                              const PerBand& levelsDb = {})
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    signals::Stereo s;
    s.left.assign (static_cast<size_t> (count), 0.0f);
    s.right = s.left;

    for (int index = 0; index < numBands; ++index)
        addTo (s, layerOf (index, count, seed, widthsDb[static_cast<size_t> (index)], rate, 0.0, 0.0, levelsDb[static_cast<size_t> (index)]));

    return s;
}

/** The same with a verse and a chorus, `sectionSeconds` each, the verse first: in the chorus
    every layer's side is `chorusDb[layer]` wider.
*/
inline signals::Stereo song (double seconds, std::uint32_t seed, const PerBand& widthsDb, const PerBand& chorusDb,
                             double sectionSeconds, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    signals::Stereo s;
    s.left.assign (static_cast<size_t> (count), 0.0f);
    s.right = s.left;

    for (int index = 0; index < numBands; ++index)
        addTo (s, layerOf (index, count, seed, widthsDb[static_cast<size_t> (index)], rate, chorusDb[static_cast<size_t> (index)], sectionSeconds));

    return s;
}

//==============================================================================
/** The plug-in's own bands of a signal, in step with it (the linear-phase split's lateness is
    taken off), handed to `use (band, left, right, start, count)` piece by piece.
*/
template <typename Use>
void throughBands (const signals::Stereo& signal, Split split, double rate, Use&& use)
{
    constexpr int chunk = 4096;
    const auto latency = split == Split::fir ? proref::dsp::BandLayout::latency (rate) : 0;
    const auto length = signal.size() + latency;

    auto fir = std::make_unique<proref::dsp::FirBandSplit>();
    auto tree = std::make_unique<proref::dsp::TreeBandSplit>();

    if (split == Split::fir)
        fir->prepare (rate);
    else
        tree->prepare (rate);

    std::array<std::array<std::vector<float>, 2>, numBands> buffers;
    proref::dsp::BandBlock block {};

    for (size_t b = 0; b < buffers.size(); ++b)
    {
        for (auto& channel : buffers[b])
            channel.assign (static_cast<size_t> (chunk), 0.0f);

        block[b] = { buffers[b][0].data(), buffers[b][1].data() };
    }

    std::vector<float> left (static_cast<size_t> (chunk)), right (static_cast<size_t> (chunk));

    for (int start = 0; start < length; start += chunk)
    {
        const auto count = std::min (chunk, length - start);

        // The signal, and silence after it to bring out what the split still holds.
        for (int i = 0; i < count; ++i)
        {
            const auto at = start + i;
            left[static_cast<size_t> (i)] = at < signal.size() ? signal.left[static_cast<size_t> (at)] : 0.0f;
            right[static_cast<size_t> (i)] = at < signal.size() ? signal.right[static_cast<size_t> (at)] : 0.0f;
        }

        if (split == Split::fir)
            fir->process (left.data(), right.data(), count, nullptr, nullptr, block);
        else
            tree->process (left.data(), right.data(), count, block);

        // What comes out first is from before the signal began.
        const auto skip = std::clamp (latency - start, 0, count);

        if (count > skip)
            for (int b = 0; b < numBands; ++b)
                use (b, buffers[static_cast<size_t> (b)][0].data() + skip, buffers[static_cast<size_t> (b)][1].data() + skip, start + skip - latency, count - skip);
    }
}

/** A signal's four bands as the plug-in cuts them. */
inline std::array<signals::Stereo, numBands> bandsOf (const signals::Stereo& signal, Split split, double rate = 48000.0)
{
    std::array<signals::Stereo, numBands> bands;

    for (auto& band : bands)
    {
        band.left.assign (signal.left.size(), 0.0f);
        band.right = band.left;
    }

    throughBands (signal, split, rate, [&bands] (int b, const float* left, const float* right, int start, int count)
    {
        std::copy (left, left + count, bands[static_cast<size_t> (b)].left.begin() + start);
        std::copy (right, right + count, bands[static_cast<size_t> (b)].right.begin() + start);
    });

    return bands;
}

/** What a stereo match does to the audio: the plug-in's own bands, each band's side times its
    factor, the mid as it is, and the bands added up again. Several sets of factors in one go.
*/
inline std::vector<signals::Stereo> scaleBandSides (const signals::Stereo& signal, const std::vector<PerBand>& factorsDb, Split split,
                                                    double rate = 48000.0)
{
    std::vector<signals::Stereo> outputs (factorsDb.size());

    for (auto& output : outputs)
    {
        output.left.assign (signal.left.size(), 0.0f);
        output.right = output.left;
    }

    throughBands (signal, split, rate, [&outputs, &factorsDb] (int b, const float* left, const float* right, int start, int count)
    {
        for (size_t set = 0; set < outputs.size(); ++set)
        {
            const auto more = static_cast<float> (signals::dbToGain (factorsDb[set][static_cast<size_t> (b)]) - 1.0);
            auto* outLeft = outputs[set].left.data() + start;
            auto* outRight = outputs[set].right.data() + start;

            for (int i = 0; i < count; ++i)
            {
                const auto side = more * (0.5f * (left[i] - right[i]));
                outLeft[i] += left[i] + side;
                outRight[i] += right[i] - side;
            }
        }
    });

    return outputs;
}

inline signals::Stereo scaleBandSides (const signals::Stereo& signal, const PerBand& factorsDb, Split split, double rate = 48000.0)
{
    return std::move (scaleBandSides (signal, std::vector<PerBand> { factorsDb }, split, rate).front());
}

//==============================================================================
/** A signal through a series writer, pushed in blocks of one size. */
inline std::unique_ptr<proref::dsp::SeriesWriter> written (const signals::Stereo& signal, Split split, proref::dsp::StereoWanted wanted,
                                                           double rate = 48000.0, int blockSize = 16384)
{
    auto writer = std::make_unique<proref::dsp::SeriesWriter>();
    writer->prepare (rate, signal.size() / rate, split, wanted);

    for (int start = 0; start < signal.size(); start += blockSize)
        writer->push (signal.left.data() + start, signal.right.data() + start, std::min (blockSize, signal.size() - start));

    writer->finish();
    return writer;
}

/** A band's blocks added up by the test's own arithmetic: every block whose cells all count,
    each with all it has. What measureStereo gives where it holds no block; where it holds
    one, its sums are smaller. And how many blocks have a cell that counts at all.
*/
struct Counted
{
    double mid = 0.0, side = 0.0;
    int blocks = 0;                                 // every cell of them counts
    int touched = 0;                                // any cell of them counts
};

inline Counted countedSumsOf (const proref::dsp::StereoSeries& stereo, const proref::dsp::CountedCells& cells, size_t band)
{
    Counted result;
    const auto blockCells = static_cast<size_t> (stereo.blockCells);
    const auto& counted = cells.counted[band];

    // The blocks there are: those every list of the series has, and the cells too.
    auto blocks = std::min ({ stereo.mid[band].size(), stereo.side[band].size(), stereo.lean[band].size(), counted.size() / blockCells });

    for (const auto& pair : stereo.cross[band])
        if (! stereo.cross[band][0].empty())
            blocks = std::min (blocks, pair.size());

    for (size_t n = 0; n < blocks; ++n)
    {
        size_t counting = 0;

        for (size_t cell = n * blockCells; cell < (n + 1) * blockCells; ++cell)
            counting += counted[cell] != 0 ? size_t { 1 } : size_t { 0 };

        result.touched += counting > 0 ? 1 : 0;

        if (counting == blockCells)
        {
            result.mid += static_cast<double> (stereo.mid[band][n]);
            result.side += static_cast<double> (stereo.side[band][n]);
            ++result.blocks;
        }
    }

    return result;
}

/** A signal measured as the stereo match measures one: through both splits, counting what the
    dynamics count. As my mix (with cross sums) or as a reference (without).
*/
struct Measured
{
    proref::dsp::StereoMeasure fir, tree;
    std::array<double, 3> input {};                 // of the signal as pushed: left squared, right squared, left times right

    // How much of each band's mid and side together, over what counts, the measure left out
    // because a block was held to what a loud block weighs: in dB, [split][band]. Nothing
    // where no block was held (the last digit of a sum aside).
    std::array<PerBand, 2> heldDb {};

    const proref::dsp::StereoMeasure& of (Split split) const    { return split == Split::fir ? fir : tree; }
    const PerBand& heldOf (Split split) const                   { return split == Split::fir ? heldDb[0] : heldDb[1]; }
};

inline Measured measured (const signals::Stereo& signal, proref::dsp::StereoWanted wanted, double rate = 48000.0)
{
    const auto fir = written (signal, Split::fir, wanted, rate);
    const auto tree = written (signal, Split::tree, wanted, rate);
    const auto firCells = proref::dsp::countedCells (fir->series);
    const auto treeCells = proref::dsp::countedCells (tree->series, fir->series);

    Measured result;
    result.fir = proref::dsp::measureStereo (fir->stereo, firCells, fir->series.cellRate);
    result.tree = proref::dsp::measureStereo (tree->stereo, treeCells, tree->series.cellRate);
    result.input = fir->stereo.input;

    for (size_t b = 0; b < static_cast<size_t> (numBands); ++b)
    {
        const auto all = [b] (const proref::dsp::StereoSeries& stereo, const proref::dsp::CountedCells& cells, const proref::dsp::StereoMeasure& measure)
        {
            const auto counted = countedSumsOf (stereo, cells, b);
            const auto kept = measure.whole[b].mid + measure.whole[b].side;
            return counted.mid + counted.side > kept ? decibels (counted.mid + counted.side) - decibels (kept) : 0.0;
        };

        result.heldDb[0][b] = all (fir->stereo, firCells, result.fir);
        result.heldDb[1][b] = all (tree->stereo, treeCells, result.tree);
    }

    return result;
}

inline Measured measureMine (const signals::Stereo& signal, double rate = 48000.0)
{
    return measured (signal, proref::dsp::StereoWanted::sumsAndCross, rate);
}

inline proref::dsp::ReferenceStereo measureReference (const signals::Stereo& signal, double rate = 48000.0)
{
    const auto m = measured (signal, proref::dsp::StereoWanted::sums, rate);
    return proref::dsp::measureReferenceStereo (m.fir, m.tree, m.input);
}

//==============================================================================
// What sums say, by the test's own arithmetic.

/** Side against mid, in dB. */
inline double widthOf (const proref::dsp::StereoSums& sums)
{
    return decibels (sums.side) - decibels (sums.mid);
}

/** The free side against the mid: the side less what is only the mid again. */
inline double freeWidthOf (const proref::dsp::StereoSums& sums)
{
    return decibels (std::max (0.0, sums.side - sums.lean * sums.lean / std::max (sums.mid, 1.0e-300))) - decibels (sums.mid);
}

/** What a band reads on the output once each band's side has its gain: from its cross sums. */
inline double outputWidthOf (const proref::dsp::StereoSums& sums, const PerBand& gainsDb)
{
    double side = 0.0;

    for (int j = 0; j < numBands; ++j)
        for (int k = 0; k < numBands; ++k)
            side += signals::dbToGain (gainsDb[static_cast<size_t> (j)]) * signals::dbToGain (gainsDb[static_cast<size_t> (k)])
                    * sums.cross[static_cast<size_t> (proref::dsp::StereoSeries::pairOf (j, k))];

    return decibels (side) - decibels (sums.mid);
}

/** What stands for a reading where there is nothing to read: no passage was kept. */
inline constexpr double nothingToRead = -200.0;

/** The S/M that one of a band's kept passages in ten is over, with these gains. */
inline double widePassageOf (const std::vector<proref::dsp::StereoSums>& passages, const PerBand& gainsDb)
{
    if (passages.empty())
        return nothingToRead;

    std::vector<double> readings;

    for (const auto& passage : passages)
        readings.push_back (outputWidthOf (passage, gainsDb));

    std::sort (readings.begin(), readings.end());
    return readings[readings.size() - 1 - readings.size() / 10];
}

inline PerBand widthsOf (const proref::dsp::StereoMeasure& measure)
{
    PerBand widths {};

    for (size_t b = 0; b < widths.size(); ++b)
        widths[b] = widthOf (measure.whole[b]);

    return widths;
}

inline PerBand freeWidthsOf (const proref::dsp::StereoMeasure& measure)
{
    PerBand widths {};

    for (size_t b = 0; b < widths.size(); ++b)
        widths[b] = freeWidthOf (measure.whole[b]);

    return widths;
}

/** The S/M that one of a band's kept passages in ten is over, as the passages read. */
inline double wideWidthOf (const std::vector<proref::dsp::StereoSums>& passages)
{
    if (passages.empty())
        return nothingToRead;

    std::vector<double> readings;

    for (const auto& passage : passages)
        readings.push_back (widthOf (passage));

    std::sort (readings.begin(), readings.end());
    return readings[readings.size() - 1 - readings.size() / 10];
}

/** A signal read through one split alone, as an instrument: its sums over what counts, with
    the gate found on that split's own bands. For what a test has rendered.
*/
inline proref::dsp::StereoMeasure readThrough (const signals::Stereo& signal, Split split, double rate = 48000.0)
{
    const auto writer = written (signal, split, proref::dsp::StereoWanted::sums, rate);
    return proref::dsp::measureStereo (writer->stereo, proref::dsp::countedCells (writer->series), writer->series.cellRate);
}

/** Each band's S/M, and its free S/M, as the stereo match reads them of a signal. */
inline PerBand bandWidths (const signals::Stereo& signal, Split split, double rate = 48000.0)
{
    return widthsOf (readThrough (signal, split, rate));
}

inline PerBand freeWidths (const signals::Stereo& signal, Split split, double rate = 48000.0)
{
    return freeWidthsOf (readThrough (signal, split, rate));
}

//==============================================================================
/** The three sums of a whole signal, sample by sample, and what they say of it once its side
    has a factor `w`: by formulas, with no audio rendered.
*/
struct Sums
{
    double mid = 0.0, side = 0.0, lean = 0.0;       // mean of mid squared, of side squared, of mid times side

    double rhoAfter (double w) const            { return (mid - w * w * side) / (mid + w * w * side); }

    /** One logarithm of a ratio, not the difference of two: with nothing done to the side the
        ratio is exactly 1 and the level exactly 0, however the compiler puts the sums together.
    */
    double levelAfterDb (double w) const        { return mid + side > 0.0 ? decibels ((mid + w * w * side) / (mid + side)) : 0.0; }

    /** The true correlation of left and right: the lean is what tells it from rho. */
    double correlationAfter (double w) const
    {
        const auto power = mid + w * w * side, common = w * lean;
        return (mid - w * w * side) / std::sqrt (std::max (power * power - 4.0 * common * common, 1.0e-300));
    }
};

inline Sums sumsOf (const proref::dsp::StereoSums& sums)
{
    const auto blocks = std::max (1, sums.blocks);
    return { sums.mid / blocks, sums.side / blocks, sums.lean / blocks };
}

/** Left and right as they are: the sums of their squares and of their product, as means. */
struct Channels
{
    double left = 0.0, right = 0.0, both = 0.0;

    double correlation() const                  { return both / std::sqrt (std::max (left * right, 1.0e-300)); }
    double power() const                        { return 0.5 * (left + right); }
};

inline Channels channelsOf (const signals::Stereo& signal, double sideFactor = 1.0)
{
    Channels c;

    for (size_t i = 0; i < signal.left.size(); ++i)
    {
        const auto m = 0.5 * (static_cast<double> (signal.left[i]) + static_cast<double> (signal.right[i]));
        const auto s = sideFactor * 0.5 * (static_cast<double> (signal.left[i]) - static_cast<double> (signal.right[i]));
        c.left += (m + s) * (m + s);
        c.right += (m - s) * (m - s);
        c.both += (m + s) * (m - s);
    }

    const auto count = static_cast<double> (std::max<size_t> (1, signal.left.size()));
    c.left /= count;
    c.right /= count;
    c.both /= count;
    return c;
}

} // namespace width
