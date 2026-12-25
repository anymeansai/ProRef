#pragma once

// Test signals whose dynamics are known, a compressor that is known too, and a measure of how a
// band's level moves that shares nothing with the plug-in's own: its bands are cut from the
// spectrum of the whole signal, and its windows are counted in samples (docs/BUILD_PLAN.md, 5.4).

#include "Measure.h"
#include "Signals.h"

#include "dsp/BandDynamics.h"
#include "dsp/BandSplit.h"
#include "dsp/DynamicsSolve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <random>
#include <utility>
#include <vector>

namespace dynamic
{

inline constexpr int numBands = proref::dsp::BandLayout::numBands;

//==============================================================================
/** A plain FFT in double precision of a power of two of points, for signals of a minute or so:
    far too slow for the plug-in, but exact enough to cut a signal into bands with nothing left
    over, and it shares no code with what is being tested.
*/
class Transform
{
public:
    explicit Transform (size_t points)
        : size (points), cosines (points / 2), sines (points / 2)
    {
        for (size_t k = 0; k < size / 2; ++k)
        {
            const auto angle = 2.0 * signals::pi * static_cast<double> (k) / static_cast<double> (size);
            cosines[k] = std::cos (angle);
            sines[k] = std::sin (angle);
        }
    }

    /** In place. Forward is not scaled; inverse is, so that inverse (forward (x)) is x. */
    void run (std::vector<double>& real, std::vector<double>& imaginary, bool inverse) const
    {
        // Into bit-reversed order.
        for (size_t i = 1, j = 0; i < size; ++i)
        {
            auto bit = size >> 1;

            for (; (j & bit) != 0; bit >>= 1)
                j ^= bit;

            j ^= bit;

            if (i < j)
            {
                std::swap (real[i], real[j]);
                std::swap (imaginary[i], imaginary[j]);
            }
        }

        // Pairs, then fours, and so on up to the whole.
        const auto sign = inverse ? -1.0 : 1.0;

        for (size_t length = 2; length <= size; length *= 2)
        {
            const auto half = length / 2;
            const auto step = size / length;

            for (size_t start = 0; start < size; start += length)
            {
                for (size_t k = 0; k < half; ++k)
                {
                    const auto c = cosines[k * step];
                    const auto s = sign * sines[k * step];
                    const auto a = start + k;
                    const auto b = a + half;
                    const auto re = real[b] * c + imaginary[b] * s;
                    const auto im = imaginary[b] * c - real[b] * s;

                    real[b] = real[a] - re;
                    imaginary[b] = imaginary[a] - im;
                    real[a] += re;
                    imaginary[a] += im;
                }
            }
        }

        if (inverse)
        {
            const auto scale = 1.0 / static_cast<double> (size);

            for (size_t i = 0; i < size; ++i)
            {
                real[i] *= scale;
                imaginary[i] *= scale;
            }
        }
    }

    /** The transform of this many points, made once. (The tests use it from one thread.) */
    static const Transform& of (size_t points)
    {
        static std::map<size_t, std::unique_ptr<Transform>> made;
        auto& transform = made[points];

        if (transform == nullptr)
            transform = std::make_unique<Transform> (points);

        return *transform;
    }

private:
    const size_t size;
    std::vector<double> cosines, sines;
};

/** The spectrum of a whole stereo signal: the left channel as the real part going in and the
    right as the imaginary, so that one transform does for both.
*/
struct WholeSpectrum
{
    WholeSpectrum (const signals::Stereo& signal, double sampleRate)
        : rate (sampleRate), length (signal.left.size())
    {
        size_t points = 2;

        while (points < length)
            points *= 2;

        real.assign (points, 0.0);
        imaginary.assign (points, 0.0);

        for (size_t n = 0; n < length; ++n)
        {
            real[n] = static_cast<double> (signal.left[n]);
            imaginary[n] = static_cast<double> (signal.right[n]);
        }

        Transform::of (points).run (real, imaginary, false);
    }

    /** The signal again with each frequency scaled by gain (hertz): a filter with no phase. */
    template <typename Gain>
    signals::Stereo filtered (Gain&& gain) const
    {
        const auto points = real.size();
        auto re = real, im = imaginary;

        for (size_t k = 0; k <= points / 2; ++k)
        {
            const auto g = static_cast<double> (gain (static_cast<double> (k) * rate / static_cast<double> (points)));
            re[k] *= g;
            im[k] *= g;

            // The frequencies below zero are the mirror image.
            if (k != 0 && k != points / 2)
            {
                re[points - k] *= g;
                im[points - k] *= g;
            }
        }

        Transform::of (points).run (re, im, true);

        signals::Stereo result;
        result.left.resize (length);
        result.right.resize (length);

        for (size_t n = 0; n < length; ++n)
        {
            result.left[n] = static_cast<float> (re[n]);
            result.right[n] = static_cast<float> (im[n]);
        }

        return result;
    }

    const double rate;
    const size_t length;
    std::vector<double> real, imaginary;
};

/** A signal's four bands, cut from its spectrum by the shapes the plan gives the bands: three
    low-passes with no phase, and each band one of them less the one below, as the plug-in makes
    them. They add up to the signal.
*/
inline std::array<signals::Stereo, numBands> maskBands (const signals::Stereo& signal, double rate)
{
    using proref::dsp::BandLayout;
    const WholeSpectrum spectrum (signal, rate);
    std::array<signals::Stereo, numBands> bands;

    for (size_t k = 0; k < BandLayout::crossovers.size(); ++k)
        bands[k] = spectrum.filtered ([k] (double hz) { return BandLayout::edge (hz, BandLayout::crossovers[k]); });

    bands[3] = signal;

    for (size_t b = bands.size() - 1; b > 0; --b)
    {
        for (size_t n = 0; n < signal.left.size(); ++n)
        {
            bands[b].left[n] -= bands[b - 1].left[n];
            bands[b].right[n] -= bands[b - 1].right[n];
        }
    }

    return bands;
}

//==============================================================================
/** How one band's level is spread: its windows of 50 ms that count, in dB against their mean. */
struct Levels
{
    std::vector<double> sorted;
    double mean = 0.0;          // the mean power of the windows that count
    double seconds = 0.0;
};

/** The level a part `u` of the windows stays under. */
inline double quantile (const Levels& levels, double u)
{
    const auto position = u * static_cast<double> (levels.sorted.size() - 1);
    const auto index = std::min (static_cast<size_t> (position), levels.sorted.size() - 1);
    const auto next = std::min (index + 1, levels.sorted.size() - 1);
    return levels.sorted[index] + (position - static_cast<double> (index)) * (levels.sorted[next] - levels.sorted[index]);
}

/** One band's levels: windows of 50 ms of the two channels' power added up, 25 ms apart; those
    under -70 dBFS do not count, nor those more than 40 dB under the mean of the rest.
*/
inline Levels levelsOf (const signals::Stereo& band, double rate)
{
    const auto window = static_cast<size_t> (std::lround (0.05 * rate));
    const auto hop = window / 2;
    std::vector<double> total (band.left.size() + 1, 0.0);

    for (size_t n = 0; n < band.left.size(); ++n)
        total[n + 1] = total[n] + static_cast<double> (band.left[n]) * static_cast<double> (band.left[n])
                                + static_cast<double> (band.right[n]) * static_cast<double> (band.right[n]);

    std::vector<double> powers;

    for (size_t start = 0; start + window <= band.left.size(); start += hop)
    {
        const auto power = (total[start + window] - total[start]) / static_cast<double> (window);

        if (power >= 1.0e-7)
            powers.push_back (power);
    }

    const auto mean = [] (const std::vector<double>& values)
    {
        double sum = 0.0;

        for (const auto v : values)
            sum += v;

        return values.empty() ? 0.0 : sum / static_cast<double> (values.size());
    };

    const auto gate = 1.0e-4 * mean (powers);
    powers.erase (std::remove_if (powers.begin(), powers.end(), [gate] (double p) { return p < gate; }), powers.end());

    Levels levels;
    levels.mean = mean (powers);
    levels.seconds = static_cast<double> (powers.size()) * static_cast<double> (hop) / rate;

    for (const auto p : powers)
        levels.sorted.push_back (10.0 * std::log10 (p / levels.mean));

    std::sort (levels.sorted.begin(), levels.sorted.end());
    return levels;
}

/** The levels of all four bands of a signal: of bands already cut, or of the signal itself. */
inline std::array<Levels, numBands> bandLevels (const std::array<signals::Stereo, numBands>& bands, double rate)
{
    std::array<Levels, numBands> levels;

    for (size_t b = 0; b < bands.size(); ++b)
        levels[b] = levelsOf (bands[b], rate);

    return levels;
}

inline std::array<Levels, numBands> bandLevels (const signals::Stereo& signal, double rate)
{
    return bandLevels (maskBands (signal, rate), rate);
}

/** How far apart two spreads of levels are, in dB: the root of the mean square of their
    differences at every hundredth from the 5th to the 95th.
*/
inline double distance (const Levels& a, const Levels& b)
{
    double squares = 0.0;

    for (int h = 5; h <= 95; ++h)
    {
        const auto difference = quantile (a, h / 100.0) - quantile (b, h / 100.0);
        squares += difference * difference;
    }

    return std::sqrt (squares / 91.0);
}

/** The slope of a stage 1 curve as a compressor's would be read: decibels out for each decibel
    in, by the straight line that fits level plus gain best over the curve's points from 4 dB
    under the band's own level up to `topDb`.
*/
inline double fittedSlope (const std::array<float, proref::dsp::DynamicsLayout::curvePoints>& curve, double topDb)
{
    using Layout = proref::dsp::DynamicsLayout;
    double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;

    for (int i = 0; i < Layout::curvePoints; ++i)
    {
        const auto x = static_cast<double> (Layout::curveLowDb) + static_cast<double> (Layout::curveStepDb) * i;

        if (x < -4.0 || x > topDb)
            continue;

        const auto y = x + static_cast<double> (curve[static_cast<size_t> (i)]);
        n += 1.0;
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
    }

    return (n * sxy - sx * sy) / (n * sxx - sx * sx);
}

//==============================================================================
/** The sections a test signal is made of: how long each lasts, how far down it is and which
    bass note sounds in it. The same for one seed on every machine: the numbers are taken
    straight from the generator, not through the standard library's distributions, which differ
    from one library to the next.
*/
struct Section
{
    int length = 0;
    double gain = 1.0;
    double note = 0.0;
};

inline std::vector<Section> sectionsFor (int count, double rate, std::uint32_t seed)
{
    constexpr std::array<double, 4> notes { 41.2, 49.0, 55.0, 61.7 };
    std::mt19937 generator (seed);
    const auto next = [&generator] { return static_cast<double> (generator()) / 4294967296.0; };

    std::vector<Section> sections;

    for (int filled = 0; filled < count;)
    {
        Section s;
        s.length = static_cast<int> (std::lround ((0.3 + 0.9 * next()) * rate));
        s.gain = signals::dbToGain (-24.0 * next());
        s.note = notes[std::min (notes.size() - 1, static_cast<size_t> (4.0 * next()))];
        sections.push_back (s);
        filled += s.length;
    }

    return sections;
}

/** The sections' gains sample by sample, each step from one to the next taken over 5 ms the way
    a step comes out of a Hann window of that length.
*/
inline std::vector<double> envelopeOf (const std::vector<Section>& sections, int count, double rate)
{
    std::vector<double> envelope (static_cast<size_t> (count), 0.0);
    const auto half = static_cast<int> (std::lround (0.0025 * rate));
    int start = 0;

    for (size_t s = 0; s < sections.size(); ++s)
    {
        const auto end = std::min (count, start + sections[s].length);

        for (int n = start; n < end; ++n)
            envelope[static_cast<size_t> (n)] = sections[s].gain;

        // The step into this section, centred on where it starts.
        if (s > 0)
        {
            const auto from = sections[s - 1].gain;

            for (int n = std::max (0, start - half); n < std::min (count, start + half); ++n)
            {
                const auto t = static_cast<double> (n - (start - half)) / (2.0 * half);
                const auto along = t - std::sin (2.0 * signals::pi * t) / (2.0 * signals::pi);
                envelope[static_cast<size_t> (n)] = from + along * (sections[s].gain - from);
            }
        }

        start = end;
    }

    return envelope;
}

/** Noise shaped like music whose level steps up and down, anywhere within 24 dB, every 0.3 to
    1.2 s.
*/
inline signals::Stereo steppedNoise (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    auto signal = measure::programNoise (count, seed);
    const auto envelope = envelopeOf (sectionsFor (count, rate, seed), count, rate);

    for (size_t n = 0; n < envelope.size(); ++n)
    {
        signal.left[n] = static_cast<float> (signal.left[n] * envelope[n]);
        signal.right[n] = static_cast<float> (signal.right[n] * envelope[n]);
    }

    return signal;
}

/** The same with a bass line in place of the noise's lows: nothing of the noise under 150 Hz,
    and a sine that moves between four notes from one section to the next without a break, as
    loud as the section it is in. The low band then holds a note, as music's does, and not the
    slow heaving of noise.
*/
inline signals::Stereo dynamicProgram (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    const auto sections = sectionsFor (count, rate, seed);
    const auto envelope = envelopeOf (sections, count, rate);

    auto signal = WholeSpectrum (measure::programNoise (count, seed), rate).filtered ([] (double hz) { return hz < 150.0 ? 0.0 : 1.0; });

    double phase = 0.0;
    int n = 0;

    for (const auto& section : sections)
    {
        for (int i = 0; i < section.length && n < count; ++i, ++n)
        {
            const auto index = static_cast<size_t> (n);
            const auto bass = 0.35 * std::sin (phase);
            signal.left[index] = static_cast<float> (envelope[index] * (signal.left[index] + bass));
            signal.right[index] = static_cast<float> (envelope[index] * (signal.right[index] + bass));
            phase = std::fmod (phase + 2.0 * signals::pi * section.note / rate, 2.0 * signals::pi);
        }
    }

    return signal;
}

/** Music whose top band is quiet and full of pauses while the rest never stops: a bass line and
    noise up to 2.5 kHz whose level steps within 8 dB, and above 7 kHz a hat every quarter of a
    second that dies away by 60 dB before the next. The top band's own level is near -38 dBFS,
    and its windows lie anywhere from there to 50 dB under it: which of them count is what a
    gate decides. The whole stays within 15 dB of its own level, so nothing of it is silence at
    any gain a test gives it.
*/
inline signals::Stereo bedWithHats (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    const auto sections = sectionsFor (count, rate, seed);
    const auto envelope = envelopeOf (sections, count, rate);

    auto signal = WholeSpectrum (measure::programNoise (count, seed), rate).filtered ([] (double hz) { return hz < 150.0 || hz > 2500.0 ? 0.0 : 1.0; });
    const auto hats = WholeSpectrum (signals::noise (count, seed + 1, 1.0), rate).filtered ([] (double hz) { return hz < 7000.0 ? 0.0 : 1.0; });

    const auto every = static_cast<int> (std::lround (0.25 * rate));
    const auto hatLevel = signals::dbToGain (-24.0);
    double phase = 0.0;
    int n = 0;

    for (const auto& section : sections)
    {
        for (int i = 0; i < section.length && n < count; ++i, ++n)
        {
            const auto index = static_cast<size_t> (n);
            const auto bass = 0.35 * std::sin (phase);
            const auto bed = std::cbrt (envelope[index]);           // the sections' 24 dB brought within 8
            const auto hat = hatLevel * signals::dbToGain (-60.0 * (n % every) / every);
            signal.left[index] = static_cast<float> (bed * (signal.left[index] + bass) + hat * hats.left[index]);
            signal.right[index] = static_cast<float> (bed * (signal.right[index] + bass) + hat * hats.right[index]);
            phase = std::fmod (phase + 2.0 * signals::pi * section.note / rate, 2.0 * signals::pi);
        }
    }

    return signal;
}

/** A drum loop by itself, with nothing between its hits: under 150 Hz a kick every 0.6 s that
    dies away by 60 dB in 0.4 s, over 150 Hz a snare between the kicks that dies away in 0.25 s,
    and above 7 kHz a hat every 0.15 s that is gone in 0.1 s. Each goes on dying away to
    nothing, so the loop's windows of 50 ms lie anywhere from its hits down to silence, and
    which of them count is what the gates decide. Its peak is at -6 dBFS.
*/
inline signals::Stereo drumLoop (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    const auto kicks = WholeSpectrum (measure::programNoise (count, seed), rate).filtered ([] (double hz) { return hz < 150.0 ? 1.0 : 0.0; });
    const auto snares = WholeSpectrum (measure::programNoise (count, seed + 1), rate).filtered ([] (double hz) { return hz < 150.0 ? 0.0 : 1.0; });
    const auto hats = WholeSpectrum (signals::noise (count, seed + 2, 1.0), rate).filtered ([] (double hz) { return hz < 7000.0 ? 0.0 : 1.0; });

    const auto bar = static_cast<int> (std::lround (0.6 * rate));
    const auto half = bar / 2, quarter = bar / 4, eighth = bar / 8;

    // How far a hit that began `since` samples ago has died away, 60 dB in `seconds`.
    const auto diedAway = [rate] (int since, double secondsTo60)
    {
        return signals::dbToGain (-60.0 * static_cast<double> (since) / (secondsTo60 * rate));
    };

    signals::Stereo signal;
    signal.left.assign (static_cast<size_t> (count), 0.0f);
    signal.right.assign (static_cast<size_t> (count), 0.0f);
    double peak = 0.0;

    for (int n = 0; n < count; ++n)
    {
        const auto index = static_cast<size_t> (n);
        const auto kick = 6.0 * diedAway (n % bar, 0.4);
        const auto snare = n < half ? 0.0 : diedAway ((n - half) % bar, 0.25);
        const auto hat = n < eighth ? 0.0 : 0.12 * diedAway ((n - eighth) % quarter, 0.1);
        const auto left = kick * kicks.left[index] + snare * snares.left[index] + hat * hats.left[index];
        const auto right = kick * kicks.right[index] + snare * snares.right[index] + hat * hats.right[index];
        signal.left[index] = static_cast<float> (left);
        signal.right[index] = static_cast<float> (right);
        peak = std::max ({ peak, std::abs (left), std::abs (right) });
    }

    signals::scale (signal, signals::dbToGain (-6.0) / std::max (1.0e-9, peak));
    return signal;
}

/** Hats by themselves, as a stem of them is bounced: nothing under 7 kHz, a hat every 0.15 s
    that comes in over 2 ms, dies away by 60 dB in 0.1 s and goes on dying to nothing, the
    first of every four at full level, the third 4 dB under it and the two between 8 dB under.
    The top band has it, the band under that a skirt of it (the two share what lies between
    2.5 and 10 kHz), and the lower two nothing to speak of. Its peak is at -12 dBFS.
*/
inline signals::Stereo hatLoop (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    auto signal = WholeSpectrum (signals::noise (count, seed, 1.0), rate).filtered ([] (double hz) { return hz < 7000.0 ? 0.0 : 1.0; });

    static constexpr std::array<double, 4> accentDb { 0.0, -8.0, -4.0, -8.0 };
    const auto every = static_cast<int> (std::lround (0.15 * rate));
    const auto rise = static_cast<int> (std::lround (0.002 * rate));
    double peak = 0.0;

    for (int n = 0; n < count; ++n)
    {
        const auto index = static_cast<size_t> (n);
        const auto since = n % every;
        const auto comingIn = since < rise ? 0.5 - 0.5 * std::cos (signals::pi * since / rise) : 1.0;
        const auto hat = comingIn * signals::dbToGain (accentDb[static_cast<size_t> ((n / every) % 4)] - 60.0 * static_cast<double> (since) / (0.1 * rate));
        const auto left = hat * signal.left[index], right = hat * signal.right[index];
        signal.left[index] = static_cast<float> (left);
        signal.right[index] = static_cast<float> (right);
        peak = std::max ({ peak, std::abs (left), std::abs (right) });
    }

    signals::scale (signal, signals::dbToGain (-12.0) / std::max (1.0e-9, peak));
    return signal;
}

/** A signal with stretches of it taken out, as a stem bounced with its gaps has them: `sound`
    seconds are left as they are, the next `gap` seconds are digital silence, and so on by turns.
*/
inline signals::Stereo withGaps (signals::Stereo signal, double sound, double gap, double rate = 48000.0)
{
    const auto kept = static_cast<size_t> (std::lround (sound * rate));
    const auto turn = kept + static_cast<size_t> (std::lround (gap * rate));

    for (size_t n = 0; n < signal.left.size(); ++n)
        if (n % turn >= kept)
            signal.left[n] = signal.right[n] = 0.0f;

    return signal;
}

/** Music whose kick and bass lie across the 120 Hz crossover, which is where most music has
    them: the plan's signal (dynamicProgram: a low note, and noise from 150 Hz up, stepping
    within 24 dB) at half its level, its note given four overtones (82 to 310 Hz with the four
    notes there are), and a kick every half second whose pitch falls from 163 Hz to 48 Hz as it
    dies away, every other one softer. The low band and the one above it then each hold a part
    of the same two instruments, and no gain that a band is given can be given to one band's
    part alone.
*/
inline signals::Stereo kickAndBass (double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    const auto sections = sectionsFor (count, rate, seed);
    const auto envelope = envelopeOf (sections, count, rate);

    auto signal = dynamicProgram (seconds, seed, rate);
    std::vector<double> low (static_cast<size_t> (count), 0.0);

    // The note's overtones, each a part of its number and in step with the note from the start.
    constexpr int overtones = 4;
    double phase = 0.0;
    int n = 0;

    for (const auto& section : sections)
    {
        for (int i = 0; i < section.length && n < count; ++i, ++n)
        {
            for (int k = 2; k <= overtones + 1; ++k)
                low[static_cast<size_t> (n)] += envelope[static_cast<size_t> (n)] * 0.35 / k * std::sin (k * phase);

            phase = std::fmod (phase + 2.0 * signals::pi * section.note / rate, 2.0 * signals::pi);
        }
    }

    // The kick: 0.42 s of a sine falling in pitch, in over a millisecond and gone 60 dB down.
    const auto every = static_cast<int> (std::lround (0.5 * rate));
    const auto length = static_cast<int> (std::lround (0.42 * rate));

    for (int start = 0, hit = 0; start < count; start += every, ++hit)
    {
        const auto velocity = hit % 2 == 0 ? 0.9 : 0.55;
        double turn = 0.0;

        for (int i = 0; i < length && start + i < count; ++i)
        {
            const auto t = static_cast<double> (i) / rate;
            turn += 2.0 * signals::pi * (48.0 + 115.0 * std::exp (-t / 0.026)) / rate;
            const auto shape = std::exp (-t / 0.061) * std::min (1.0, t / 0.0012);
            low[static_cast<size_t> (start + i)] += velocity * shape * std::sin (turn);
        }
    }

    for (size_t i = 0; i < low.size(); ++i)
    {
        signal.left[i] = static_cast<float> (0.5 * (signal.left[i] + low[i]));
        signal.right[i] = static_cast<float> (0.5 * (signal.right[i] + low[i]));
    }

    return signal;
}

/** A held note, three ways, each with every harmonic up to 20 kHz and no more (so that nothing
    folds back), on both channels alike and with a peak of about `peak`. What they are for: in
    the bands above its fundamental a low note is one burst for each of its periods, and a gain
    computer must not take those for hits.

    A sawtooth: the harmonics fall off as one over their number.
*/
inline signals::Stereo sawtooth (double hz, double seconds, double peak = 0.25, double rate = 48000.0)
{
    const auto count = static_cast<size_t> (std::lround (seconds * rate));
    const auto harmonics = static_cast<int> (std::floor (20000.0 / hz));

    signals::Stereo out;
    out.left.resize (count);

    for (size_t n = 0; n < count; ++n)
    {
        // sin (k angle) for each k in turn, by its recurrence.
        const auto angle = 2.0 * signals::pi * hz * static_cast<double> (n) / rate;
        const auto twice = 2.0 * std::cos (angle);
        double before = 0.0, now = std::sin (angle), sum = 0.0;

        for (int k = 1; k <= harmonics; ++k)
        {
            sum += now / k;
            const auto next = twice * now - before;
            before = now;
            now = next;
        }

        out.left[n] = static_cast<float> (peak * sum * 2.0 / signals::pi);
    }

    out.right = out.left;
    return out;
}

/** A train of narrow pulses, one a period: all the harmonics equally strong, which is the
    hardest a held note gets for a follower. As samples in double precision, peak 1.
*/
inline std::vector<double> pulseSamples (double hz, double seconds, double rate = 48000.0)
{
    const auto count = static_cast<size_t> (std::lround (seconds * rate));
    const auto harmonics = static_cast<int> (std::floor (20000.0 / hz));
    const auto terms = 2.0 * harmonics + 1.0;
    std::vector<double> out (count);

    for (size_t n = 0; n < count; ++n)
    {
        // The sum of the harmonics in closed form, a quarter of a sample off so that no sample
        // sits on a pulse's very top; the steady part is taken out.
        const auto x = hz * (static_cast<double> (n) + 0.25) / rate;
        const auto denominator = terms * std::sin (signals::pi * x);
        const auto whole = std::abs (denominator) < 1.0e-9 ? 1.0 : std::sin (signals::pi * terms * x) / denominator;
        out[n] = (whole * terms - 1.0) / (terms - 1.0);
    }

    return out;
}

inline signals::Stereo pulseTrain (double hz, double seconds, double peak = 0.25, double rate = 48000.0)
{
    const auto samples = pulseSamples (hz, seconds, rate);

    signals::Stereo out;
    out.left.resize (samples.size());

    for (size_t n = 0; n < samples.size(); ++n)
        out.left[n] = static_cast<float> (peak * samples[n]);

    out.right = out.left;
    return out;
}

/** The pulse train through three resonances, one after the other (700, 1220 and 2600 Hz): a
    sung "ah", near enough.
*/
inline signals::Stereo voice (double hz, double seconds, double peak = 0.25, double rate = 48000.0)
{
    auto samples = pulseSamples (hz, seconds, rate);
    constexpr double formants[3][2] = { { 700.0, 130.0 }, { 1220.0, 70.0 }, { 2600.0, 160.0 } };     // where, and how wide, in Hz

    for (const auto& formant : formants)
    {
        const auto r = std::exp (-signals::pi * formant[1] / rate);
        const auto a1 = -2.0 * r * std::cos (2.0 * signals::pi * formant[0] / rate), a2 = r * r;
        const auto b0 = 1.0 + a1 + a2;
        double y1 = 0.0, y2 = 0.0;

        for (auto& x : samples)
        {
            const auto y = b0 * x - a1 * y1 - a2 * y2;
            y2 = y1;
            y1 = y;
            x = y;
        }
    }

    // Its peak once the resonances ring steadily.
    double highest = 0.0;

    for (size_t n = samples.size() / 2; n < samples.size(); ++n)
        highest = std::max (highest, std::abs (samples[n]));

    signals::Stereo out;
    out.left.resize (samples.size());

    for (size_t n = 0; n < samples.size(); ++n)
        out.left[n] = static_cast<float> (peak * samples[n] / highest);

    out.right = out.left;
    return out;
}

/** Several notes held together: the sum of them, each at its own share of `peak`. */
inline signals::Stereo together (std::initializer_list<signals::Stereo> notes)
{
    signals::Stereo sum;

    for (const auto& note : notes)
    {
        if (sum.left.empty())
        {
            sum = note;
            continue;
        }

        const auto count = std::min (sum.left.size(), note.left.size());

        for (size_t n = 0; n < count; ++n)
        {
            sum.left[n] += note.left[n];
            sum.right[n] += note.right[n];
        }
    }

    return sum;
}

/** Steady noise with both channels the same, as a bass is, falling by 0, 3 or 6 dB an octave:
    white, pink, and brown from 25 Hz up. Of all that only stays as it is this reads the most
    contrast: one channel's worth of noise has the most grain of its own, most of all in a
    narrow band.
*/
inline signals::Stereo noiseInBothChannels (int dbAnOctave, double seconds, std::uint32_t seed, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    auto signal = dbAnOctave == 3 ? measure::programNoise (count, seed) : signals::noise (count, seed, 0.25);

    if (dbAnOctave == 6)
    {
        // One pole at 25 Hz, then brought to half of full scale at its highest.
        const auto step = 1.0 - std::exp (-2.0 * signals::pi * 25.0 / rate);
        std::vector<double> low (signal.left.size());
        double state = 0.0, peak = 0.0;

        for (size_t n = 0; n < low.size(); ++n)
        {
            state += step * (static_cast<double> (signal.left[n]) - state);
            low[n] = state;
            peak = std::max (peak, std::abs (state));
        }

        for (size_t n = 0; n < low.size(); ++n)
            signal.left[n] = static_cast<float> (0.5 * low[n] / peak);
    }

    signal.right = signal.left;
    return signal;
}

/** Adds steady noise shaped like music, `downDb` under the signal's own power. */
inline void addNoiseUnder (signals::Stereo& signal, double downDb, std::uint32_t seed)
{
    const auto noise = measure::programNoise (signal.size(), seed);
    const auto powerOf = [] (const signals::Stereo& s)
    {
        double sum = 0.0;

        for (size_t n = 0; n < s.left.size(); ++n)
            sum += static_cast<double> (s.left[n]) * s.left[n] + static_cast<double> (s.right[n]) * s.right[n];

        return sum;
    };

    const auto gain = std::sqrt (powerOf (signal) / powerOf (noise)) * std::pow (10.0, -downDb / 20.0);

    for (size_t n = 0; n < signal.left.size(); ++n)
    {
        signal.left[n] += static_cast<float> (gain * noise.left[n]);
        signal.right[n] += static_cast<float> (gain * noise.right[n]);
    }
}

/** Something like a drum over a steady bed of noise: every 400 ms the noise rises by 15 dB in
    1 ms and dies away again, 60 dB down after 80 ms. `hits` is given the sample each begins at.
*/
inline signals::Stereo drumHits (double seconds, std::uint32_t seed, std::vector<int>& hits, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    auto signal = measure::programNoise (count, seed, 0.03);
    const auto every = static_cast<int> (std::lround (0.4 * rate));
    const auto rise = static_cast<int> (std::lround (0.001 * rate));
    const auto length = static_cast<int> (std::lround (0.08 * rate));
    const auto top = std::pow (10.0, 15.0 / 20.0);
    const auto dyingAway = 0.08 * rate / std::log (1000.0);

    hits.clear();

    for (int n = every; n < count; ++n)
    {
        const auto at = n % every;

        if (at == 0)
            hits.push_back (n);

        if (at < length)
        {
            const auto envelope = at < rise ? static_cast<double> (at) / rise : std::exp (-(at - rise) / dyingAway);
            const auto gain = 1.0 + (top - 1.0) * envelope;
            const auto index = static_cast<size_t> (n);
            signal.left[index] = static_cast<float> (signal.left[index] * gain);
            signal.right[index] = static_cast<float> (signal.right[index] * gain);
        }
    }

    return signal;
}

/** Steady noise with a burst `upDb` louder for 100 ms every 250 ms, in and out over 2 ms. */
inline signals::Stereo bursts (double seconds, std::uint32_t seed, double upDb, double rate = 48000.0)
{
    const auto count = static_cast<int> (std::lround (seconds * rate));
    auto signal = measure::programNoise (count, seed, 0.05);
    const auto every = static_cast<int> (std::lround (0.25 * rate));
    const auto length = static_cast<int> (std::lround (0.1 * rate));
    const auto ramp = static_cast<int> (std::lround (0.002 * rate));
    const auto up = signals::dbToGain (upDb);

    for (int n = 0; n < count; ++n)
    {
        const auto at = n % every;
        const auto in = std::clamp (static_cast<double> (at) / ramp, 0.0, 1.0);
        const auto out = std::clamp (static_cast<double> (length - at) / ramp, 0.0, 1.0);
        const auto gain = 1.0 + (up - 1.0) * std::min (in, out);
        signal.left[static_cast<size_t> (n)] = static_cast<float> (signal.left[static_cast<size_t> (n)] * gain);
        signal.right[static_cast<size_t> (n)] = static_cast<float> (signal.right[static_cast<size_t> (n)] * gain);
    }

    return signal;
}

//==============================================================================
/** A compressor's attack and release for each band, in milliseconds, low band first. */
struct CompressorTimes
{
    std::array<double, numBands> attackMs, releaseMs;

    /** As fast as each band's gain computer in the plug-in. */
    static CompressorTimes perBand()                            { return { { 30.0, 15.0, 8.0, 4.0 }, { 250.0, 150.0, 100.0, 60.0 } }; }

    /** One speed for all four bands. */
    static CompressorTimes same (double attack, double release) { return { { attack, attack, attack, attack }, { release, release, release, release } }; }
};

/** A four-band compressor of a known ratio (under 1: an expander), written for the tests alone.

    Bands cut from the whole signal's spectrum. In each band: the level is the RMS of the last
    10 ms of the two channels' power added up, read every 16 samples; the threshold is 8 dB under
    the band's own mean level; over it the gain falls by (1 - 1/ratio) dB for each dB; the gain
    is smoothed in dB, by the attack when it falls and the release when it rises, and runs in a
    straight line from one reading to the next.
*/
inline signals::Stereo knownCompressor (const std::array<signals::Stereo, numBands>& bands, double ratio,
                                        const CompressorTimes& times = CompressorTimes::perBand(), double rate = 48000.0)
{
    constexpr size_t every = 16;
    const auto count = bands[0].left.size();
    const auto window = static_cast<size_t> (std::lround (0.01 * rate));

    std::vector<double> left (count, 0.0), right (count, 0.0), total (count + 1, 0.0);

    for (size_t b = 0; b < bands.size(); ++b)
    {
        const auto& band = bands[b];
        const auto thresholdDb = 10.0 * std::log10 (std::max (levelsOf (band, rate).mean, 1.0e-30)) - 8.0;

        for (size_t n = 0; n < count; ++n)
            total[n + 1] = total[n] + static_cast<double> (band.left[n]) * static_cast<double> (band.left[n])
                                    + static_cast<double> (band.right[n]) * static_cast<double> (band.right[n]);

        const auto attack = 1.0 - std::exp (-static_cast<double> (every) / (0.001 * times.attackMs[b] * rate));
        const auto release = 1.0 - std::exp (-static_cast<double> (every) / (0.001 * times.releaseMs[b] * rate));

        // The gain at every reading, as what the samples are multiplied by.
        std::vector<double> gains (count / every + 2, 1.0);
        double gainDb = 0.0;

        for (size_t m = 0; m < gains.size(); ++m)
        {
            const auto n = std::min (m * every, count);
            const auto from = n > window ? n - window : 0;
            const auto levelDb = 10.0 * std::log10 (std::max ((total[n] - total[from]) / static_cast<double> (window), 1.0e-30));
            const auto wanted = -(1.0 - 1.0 / ratio) * std::max (0.0, levelDb - thresholdDb);

            gainDb += (wanted < gainDb ? attack : release) * (wanted - gainDb);
            gains[m] = signals::dbToGain (gainDb);
        }

        for (size_t n = 0; n < count; ++n)
        {
            const auto m = n / every;
            const auto along = static_cast<double> (n % every) / static_cast<double> (every);
            const auto gain = gains[m] + along * (gains[m + 1] - gains[m]);
            left[n] += gain * static_cast<double> (band.left[n]);
            right[n] += gain * static_cast<double> (band.right[n]);
        }
    }

    signals::Stereo result;
    result.left.resize (count);
    result.right.resize (count);

    for (size_t n = 0; n < count; ++n)
    {
        result.left[n] = static_cast<float> (left[n]);
        result.right[n] = static_cast<float> (right[n]);
    }

    return result;
}

/** The same of a signal that has not been cut into bands yet. */
inline signals::Stereo knownCompressor (const signals::Stereo& signal, double ratio,
                                        const CompressorTimes& times = CompressorTimes::perBand(), double rate = 48000.0)
{
    return knownCompressor (maskBands (signal, rate), ratio, times, rate);
}

//==============================================================================
/** A program played on a signal the way the plug-in's engine is to play it: the split, a
    gain for each cell from the cell before, reached by a straight line across the cell, and
    the bands added up. In step with the input (the split's latency is taken off). It shares the
    split and the gain computer with the engine, and nothing else: the engine is tested against it.
*/
inline signals::Stereo played (const signals::Stereo& input, const proref::dsp::DynamicsProgram& program, float amount, bool tree,
                               double rate = 48000.0)
{
    constexpr int chunk = 4096;
    const auto cell = proref::dsp::DynamicsLayout::cellSamples (rate);
    const auto latency = tree ? 0 : proref::dsp::BandLayout::latency (rate);
    const auto length = input.size() + latency;

    auto padded = input;
    padded.left.resize (static_cast<size_t> (length), 0.0f);
    padded.right.resize (static_cast<size_t> (length), 0.0f);

    signals::Stereo output;
    output.left.assign (static_cast<size_t> (length), 0.0f);
    output.right = output.left;

    proref::dsp::FirBandSplit fir;
    proref::dsp::TreeBandSplit treeSplit;
    fir.prepare (rate);
    treeSplit.prepare (rate);

    std::array<std::array<std::vector<float>, 2>, numBands> buffers;
    proref::dsp::BandBlock block {};
    std::array<proref::dsp::CellMeter, numBands> meters;
    std::array<proref::dsp::BandDynamics, numBands> dynamics;
    std::array<float, numBands> from {}, goal {};
    std::array<int, numBands> position {};

    for (size_t b = 0; b < buffers.size(); ++b)
    {
        for (auto& channel : buffers[b])
            channel.assign (static_cast<size_t> (chunk), 0.0f);

        block[b] = { buffers[b][0].data(), buffers[b][1].data() };
        meters[b].prepare (cell);
        dynamics[b].prepare (rate, static_cast<int> (b));
        from[b] = goal[b] = 1.0f;
    }

    for (int start = 0; start < length; start += chunk)
    {
        const auto count = std::min (chunk, length - start);

        if (tree)
            treeSplit.process (padded.left.data() + start, padded.right.data() + start, count, block);
        else
            fir.process (padded.left.data() + start, padded.right.data() + start, count, nullptr, nullptr, block);

        for (size_t b = 0; b < buffers.size(); ++b)
        {
            for (int i = 0; i < count; ++i)
            {
                const auto l = buffers[b][0][static_cast<size_t> (i)];
                const auto r = buffers[b][1][static_cast<size_t> (i)];
                const auto gain = from[b] + (goal[b] - from[b]) * static_cast<float> (position[b] + 1) / static_cast<float> (cell);

                output.left[static_cast<size_t> (start + i)] += gain * l;
                output.right[static_cast<size_t> (start + i)] += gain * r;
                ++position[b];

                if (meters[b].add (l * l + r * r))
                {
                    from[b] = goal[b];
                    goal[b] = proref::dsp::gainFromDb (dynamics[b].advance (meters[b].up, meters[b].down, program.bands[b], amount, tree));
                    position[b] = 0;
                }
            }
        }
    }

    output.left.erase (output.left.begin(), output.left.begin() + latency);
    output.right.erase (output.right.begin(), output.right.begin() + latency);
    return output;
}

//==============================================================================
/** A signal as the plug-in's gain computers see it, pushed in blocks of one size: how a test
    hands audio to the solver. (This one is the plug-in's own code, and meant to be.)
*/
inline proref::dsp::LevelSeries seriesOf (const signals::Stereo& signal, proref::dsp::SeriesWriter::Split split,
                                          double rate = 48000.0, int blockSize = 16384)
{
    proref::dsp::SeriesWriter writer;
    writer.prepare (rate, signal.size() / rate, split);

    for (int start = 0; start < signal.size(); start += blockSize)
        writer.push (signal.left.data() + start, signal.right.data() + start, std::min (blockSize, signal.size() - start));

    writer.finish();
    return std::move (writer.series);
}

} // namespace dynamic
