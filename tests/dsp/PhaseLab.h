#pragma once

// Signals and measures for the tests of the phase module. Everything is made in code from fixed
// seeds: no file is read. The signals are the ones the module was designed and attacked with: a
// small made-up mix whose parts can be put in upside down one by one, a made-up song of nine
// parts, and the plain cases (tones, noises, hits, clicks).
//
// Nothing here needs JUCE.

#include "Signals.h"
#include "dsp/Fft.h"
#include "dsp/PhaseAlign.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

namespace phaselab
{

using signals::Stereo;
using signals::pi;

inline Stereo silence (int count)
{
    Stereo s;
    s.left.assign (static_cast<size_t> (count), 0.0f);
    s.right.assign (static_cast<size_t> (count), 0.0f);
    return s;
}

/** Numbers from a seed by whole-number steps, not by the standard library's generators. */
struct Rng
{
    explicit Rng (std::uint32_t seed) : state (seed * 2654435761u + 12345u)
    {
        for (int i = 0; i < 8; ++i)
            next();
    }

    std::uint32_t next() noexcept
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    double uniform() noexcept   { return (next() >> 8) * (1.0 / 8388608.0) - 1.0; }      // -1 to 1
    double unit() noexcept      { return 0.5 * (uniform() + 1.0); }

    double gauss() noexcept
    {
        double sum = 0.0;

        for (int i = 0; i < 6; ++i)
            sum += uniform();

        return sum * 0.7071;
    }

    std::uint32_t state;
};

/** `what` added into `to`, with a gain for each channel. */
inline void add (Stereo& to, const Stereo& what, double gainLeft, double gainRight)
{
    const auto n = static_cast<size_t> (std::min (to.size(), what.size()));

    for (size_t i = 0; i < n; ++i)
    {
        to.left[i] += static_cast<float> (gainLeft * what.left[i]);
        to.right[i] += static_cast<float> (gainRight * what.right[i]);
    }
}

inline void add (Stereo& to, const Stereo& what, double gain = 1.0)    { add (to, what, gain, gain); }

inline Stereo fromMono (const std::vector<float>& mono, double left = 1.0, double right = 1.0)
{
    Stereo s;
    s.left.resize (mono.size());
    s.right.resize (mono.size());

    for (size_t i = 0; i < mono.size(); ++i)
    {
        s.left[i] = static_cast<float> (left * mono[i]);
        s.right[i] = static_cast<float> (right * mono[i]);
    }

    return s;
}

inline Stereo scaled (Stereo s, double gain)
{
    signals::scale (s, gain);
    return s;
}

inline Stereo rightInverted (Stereo s)
{
    for (auto& v : s.right)
        v = -v;

    return s;
}

inline double peakOf (const Stereo& s)
{
    double peak = 0.0;

    for (size_t i = 0; i < s.left.size(); ++i)
        peak = std::max ({ peak, std::abs (static_cast<double> (s.left[i])), std::abs (static_cast<double> (s.right[i])) });

    return peak;
}

//==============================================================================
// Signals. `rate` in Hz, lengths in seconds.

/** One sine, mono. */
inline std::vector<float> tone (double rate, double seconds, double hz, double amp, double phase = 0.0)
{
    std::vector<float> v (static_cast<size_t> (rate * seconds));

    for (size_t i = 0; i < v.size(); ++i)
        v[i] = static_cast<float> (amp * std::sin (2.0 * pi * hz * static_cast<double> (i) / rate + phase));

    return v;
}

/** 60 and 110 Hz, the right channel upside down. */
inline Stereo bassPairInverted (double rate, double seconds, double amp = 0.3)
{
    auto a = tone (rate, seconds, 60.0, amp);
    const auto b = tone (rate, seconds, 110.0, amp, 0.7);

    for (size_t i = 0; i < a.size(); ++i)
        a[i] += b[i];

    return fromMono (a, 1.0, -1.0);
}

/** Two noises that have nothing in common, white or pink. */
inline Stereo noisePair (double rate, double seconds, std::uint32_t seed, bool pink, double amp = 0.2)
{
    auto s = silence (static_cast<int> (rate * seconds));
    Rng a (seed), b (seed + 977);
    std::array<double, 3> pl {}, pr {};

    for (size_t i = 0; i < s.left.size(); ++i)
    {
        auto x = a.gauss(), y = b.gauss();

        if (pink)
        {
            // Three one-poles added up: about -3 dB an octave over the audio band.
            pl[0] = 0.997 * pl[0] + 0.029 * x;
            pl[1] = 0.963 * pl[1] + 0.08 * x;
            pl[2] = 0.57 * pl[2] + 0.25 * x;
            pr[0] = 0.997 * pr[0] + 0.029 * y;
            pr[1] = 0.963 * pr[1] + 0.08 * y;
            pr[2] = 0.57 * pr[2] + 0.25 * y;
            x = pl[0] + pl[1] + pl[2] + 0.1 * x;
            y = pr[0] + pr[1] + pr[2] + 0.1 * y;
        }

        s.left[i] = static_cast<float> (amp * x);
        s.right[i] = static_cast<float> (amp * y);
    }

    return s;
}

/** How loud a voice-like source is at a frequency: three formants over a floor. */
inline double formants (double hz, double f1, double w1, double f2, double w2, double g2, double f3, double w3, double g3, double floor)
{
    const auto a = (hz - f1) / w1, b = (hz - f2) / w2, c = (hz - f3) / w3;
    return 1.0 / (1.0 + a * a) + g2 / (1.0 + b * b) + g3 / (1.0 + c * c) + floor;
}

/** A voice-like source: a gliding harmonic series with vibrato, three formants and syllables. Mono. */
inline std::vector<float> voice (double rate, double seconds, std::uint32_t seed = 3)
{
    std::vector<float> v (static_cast<size_t> (rate * seconds), 0.0f);
    Rng rng (seed);
    constexpr int harmonics = 40;
    std::array<double, harmonics> phase {};

    for (auto& p : phase)
        p = 2.0 * pi * rng.unit();

    for (size_t i = 0; i < v.size(); ++i)
    {
        const auto t = static_cast<double> (i) / rate;
        const auto f0 = 180.0 * std::pow (2.0, 0.25 * std::sin (2.0 * pi * 0.23 * t)) * (1.0 + 0.006 * std::sin (2.0 * pi * 5.5 * t));
        const auto syllable = std::fmod (t, 0.55);
        const auto env = syllable < 0.4 ? std::min ({ 1.0, syllable / 0.02, (0.4 - syllable) / 0.05 }) : 0.0;
        double x = 0.0;

        for (int h = 0; h < harmonics; ++h)
        {
            const auto f = f0 * (h + 1);

            if (f > 0.45 * rate)
                break;

            phase[static_cast<size_t> (h)] += 2.0 * pi * f / rate;
            x += formants (f, 700.0, 130.0, 1200.0, 160.0, 0.6, 2600.0, 220.0, 0.35, 0.02) / (h + 1) * std::sin (phase[static_cast<size_t> (h)]);
        }

        v[i] = static_cast<float> (0.5 * env * x);
    }

    return v;
}

/** x convolved with h, by one large FFT; as long as x. */
inline std::vector<float> convolve (const std::vector<float>& x, const std::vector<float>& h)
{
    int n = 32;

    while (n < static_cast<int> (x.size() + h.size()))
        n *= 2;

    proref::dsp::RealFft fft (n);
    std::vector<float> a (static_cast<size_t> (n), 0.0f), b (static_cast<size_t> (n), 0.0f);
    std::copy (x.begin(), x.end(), a.begin());
    std::copy (h.begin(), h.end(), b.begin());

    const auto bins = static_cast<size_t> (n / 2 + 1);
    std::vector<float> ar (bins), ai (bins), br (bins), bi (bins);
    fft.forward (a.data(), ar.data(), ai.data());
    fft.forward (b.data(), br.data(), bi.data());

    for (size_t k = 0; k < bins; ++k)
    {
        const auto re = ar[k] * br[k] - ai[k] * bi[k], im = ar[k] * bi[k] + ai[k] * br[k];
        ar[k] = re;
        ai[k] = im;
    }

    fft.inverse (ar.data(), ai.data(), a.data());
    a.resize (x.size());
    return a;
}

/** A diffuse stereo reverb of a mono source: two unrelated decaying noises as the rooms. */
inline Stereo reverbOf (const std::vector<float>& dry, double rate, double rt60 = 1.2, std::uint32_t seed = 11)
{
    Stereo out;

    for (int c = 0; c < 2; ++c)
    {
        Rng rng (seed + 31u * static_cast<std::uint32_t> (c));
        const auto length = static_cast<size_t> (rate * rt60 * 1.3);
        const auto pre = static_cast<size_t> (rate * 0.012);
        std::vector<float> h (length + pre, 0.0f);
        double energy = 0.0;

        for (size_t i = 0; i < length; ++i)
        {
            h[pre + i] = static_cast<float> (rng.gauss() * std::exp (-6.91 * static_cast<double> (i) / (rt60 * rate)));
            energy += static_cast<double> (h[pre + i]) * h[pre + i];
        }

        for (auto& v : h)
            v = static_cast<float> (v / std::sqrt (energy));

        (c == 0 ? out.left : out.right) = convolve (dry, h);
    }

    return out;
}

/** A wide pad: every partial is one oscillator in each channel, `cents` apart, so that the phase
    between the channels goes round.
*/
inline Stereo pad (double rate, double seconds, double cents, std::uint32_t seed = 5)
{
    auto s = silence (static_cast<int> (rate * seconds));
    Rng rng (seed);
    constexpr std::array<double, 6> notes { 110.0, 138.59, 164.81, 220.0, 277.18, 329.63 };

    for (auto note : notes)
        for (int h = 1; h <= 8; ++h)
        {
            const auto amp = 0.06 / h;
            const auto fl = note * h * std::pow (2.0, +0.5 * cents / 1200.0), fr = note * h * std::pow (2.0, -0.5 * cents / 1200.0);
            const auto pl = 2.0 * pi * rng.unit(), pr = 2.0 * pi * rng.unit();
            const auto trem = 0.1 + 0.2 * rng.unit(), tp = 2.0 * pi * rng.unit();

            for (size_t i = 0; i < s.left.size(); ++i)
            {
                const auto t = static_cast<double> (i) / rate;
                const auto e = 1.0 + 0.3 * std::sin (2.0 * pi * trem * t + tp);
                s.left[i] += static_cast<float> (amp * e * std::sin (2.0 * pi * fl * t + pl));
                s.right[i] += static_cast<float> (amp * e * std::sin (2.0 * pi * fr * t + pr));
            }
        }

    return s;
}

/** A melody of harmonic notes, mono. */
inline std::vector<float> melody (double rate, double seconds, const std::vector<double>& notes, double noteSeconds, int harmonics, double amp, double tilt = 1.0)
{
    std::vector<float> v (static_cast<size_t> (rate * seconds), 0.0f);
    std::vector<double> phase (static_cast<size_t> (harmonics), 0.0);

    for (size_t i = 0; i < v.size(); ++i)
    {
        const auto t = static_cast<double> (i) / rate;
        const auto index = static_cast<size_t> (t / noteSeconds) % notes.size();
        const auto within = std::fmod (t, noteSeconds);
        const auto env = std::min ({ 1.0, within / 0.01, (noteSeconds - within) / 0.02 }) * (0.6 + 0.4 * std::exp (-within / (0.5 * noteSeconds)));
        double x = 0.0;

        for (int h = 0; h < harmonics; ++h)
        {
            const auto f = notes[index] * (h + 1);

            if (f > 0.45 * rate)
                break;

            phase[static_cast<size_t> (h)] += 2.0 * pi * f / rate;
            x += std::sin (phase[static_cast<size_t> (h)]) / std::pow (h + 1.0, tilt);
        }

        v[i] = static_cast<float> (amp * env * x);
    }

    return v;
}

inline std::vector<float> bassLine (double rate, double seconds, double amp = 0.3)
{
    return melody (rate, seconds, { 41.2, 55.0, 49.0, 61.74, 41.2, 82.41, 73.42, 55.0 }, 0.5, 6, amp, 1.3);
}

/** Hard-panned instruments: one in the left only, one in the right only, one 20 dB down in the right. */
inline Stereo hardPanned (double rate, double seconds)
{
    auto s = fromMono (melody (rate, seconds, { 196.0, 220.0, 261.63, 293.66 }, 0.4, 12, 0.2), 1.0, 0.0);
    add (s, fromMono (melody (rate, seconds, { 329.63, 392.0, 440.0, 493.88, 392.0 }, 0.3, 10, 0.2), 0.0, 1.0));
    add (s, fromMono (melody (rate, seconds, { 130.81, 146.83, 164.81 }, 0.6, 14, 0.15), 1.0, 0.1));
    return s;
}

/** Decaying piano-like notes: stretched partials, each a little different in level and phase between
    the channels.
*/
inline Stereo piano (double rate, double seconds, std::uint32_t seed = 9)
{
    auto s = silence (static_cast<int> (rate * seconds));
    Rng rng (seed);
    constexpr std::array<double, 7> notes { 130.81, 196.0, 261.63, 329.63, 392.0, 98.0, 523.25 };
    size_t index = 0;

    for (double start = 0.1; start < seconds - 0.5; start += 1.2, ++index)
    {
        const auto f0 = notes[index % notes.size()];

        for (int h = 1; h <= 16; ++h)
        {
            const auto f = h * f0 * std::sqrt (1.0 + 0.0004 * h * h);

            if (f > 0.45 * rate)
                break;

            const auto amp = 0.25 / std::pow (h, 1.2), tau = 1.8 / (1.0 + 0.25 * h);
            const auto lean = 0.3 * rng.uniform(), offset = (40.0 * pi / 180.0) * rng.uniform(), p0 = 2.0 * pi * rng.unit();

            for (auto i = static_cast<size_t> (start * rate); i < s.left.size(); ++i)
            {
                const auto t = static_cast<double> (i) / rate - start;
                const auto e = std::min (1.0, t / 0.002) * std::exp (-t / tau);

                if (e < 1.0e-5 && t > 0.1)
                    break;

                s.left[i] += static_cast<float> (amp * (1.0 + lean) * e * std::sin (2.0 * pi * f * t + p0 + 0.5 * offset));
                s.right[i] += static_cast<float> (amp * (1.0 - lean) * e * std::sin (2.0 * pi * f * t + p0 - 0.5 * offset));
            }
        }
    }

    return s;
}

/** The kinds of hit addHit() makes. */
enum class Hit
{
    kick,       // a falling sine, centre
    snare,      // noise and a tone, with a part that differs between the channels
    hat,        // bright noise, a little to the right
    stick       // a few milliseconds of noise over 300 Hz, centre
};

/** One hit added at `at` seconds. */
inline void addHit (Stereo& s, double rate, double at, Hit kind, double amp, Rng& rng)
{
    const auto start = static_cast<size_t> (at * rate);
    const auto length = static_cast<size_t> (rate * (kind == Hit::kick ? 0.5 : (kind == Hit::snare ? 0.35 : 0.12)));
    double phase = 0.0, lastA = 0.0, lastB = 0.0, lastC = 0.0, low = 0.0;

    for (size_t i = 0; i < length && start + i < s.left.size(); ++i)
    {
        const auto t = static_cast<double> (i) / rate;
        double l = 0.0, r = 0.0;

        if (kind == Hit::kick)
        {
            phase += 2.0 * pi * (45.0 + 110.0 * std::exp (-t / 0.03)) / rate;
            l = r = amp * std::exp (-t / 0.12) * std::min (1.0, t / 0.001) * std::sin (phase);
        }
        else if (kind == Hit::snare)
        {
            const auto a = rng.gauss(), b = rng.gauss(), c = rng.gauss();
            const auto centre = a - lastA, left = b - lastB, right = c - lastC;     // brightened
            lastA = a;
            lastB = b;
            lastC = c;
            const auto e = std::exp (-t / 0.06) * std::min (1.0, t / 0.0005);
            const auto body = 0.5 * std::sin (2.0 * pi * 190.0 * t) * std::exp (-t / 0.05);
            l = amp * e * (0.5 * centre + 0.2 * left + body);
            r = amp * e * (0.5 * centre + 0.2 * right + body);
        }
        else if (kind == Hit::hat)
        {
            const auto a = rng.gauss();
            const auto bright = a - lastA;
            lastA = a;
            const auto e = std::exp (-t / 0.02) * std::min (1.0, t / 0.0003);
            l = 0.7 * amp * e * bright;
            r = amp * e * bright;
        }
        else
        {
            const auto a = rng.gauss();
            low += 0.04 * (a - low);                                                // under about 300 Hz
            const auto e = std::exp (-t / 0.004) * std::min (1.0, t / 0.0002);
            l = r = amp * e * (a - low);
        }

        s.left[start + i] += static_cast<float> (l);
        s.right[start + i] += static_cast<float> (r);
    }
}

/** Hits of one kind every 0.61 s from 0.37 s, alone; their times go to `times`. `rightGain` -1: each
    hit is itself upside down in the right channel.
*/
inline Stereo hitsAt (double rate, int count, Hit kind, double amp, std::vector<double>& times, double rightGain = 1.0)
{
    auto s = silence (count);
    Rng rng (5);

    for (double t = 0.37; t < count / rate - 0.5; t += 0.61)
    {
        addHit (s, rate, t, kind, amp, rng);
        times.push_back (t);
    }

    for (auto& v : s.right)
        v = static_cast<float> (v * rightGain);

    return s;
}

/** A drum loop at 120 beats a minute: kick, snare and hats. The times of the kicks and snares go to
    `hits`.
*/
inline Stereo drumLoop (double rate, double seconds, std::vector<double>* hits = nullptr, std::uint32_t seed = 21)
{
    auto s = silence (static_cast<int> (rate * seconds));
    Rng rng (seed);

    for (double beat = 0.25; beat < seconds - 0.6; beat += 0.25)
    {
        const auto step = static_cast<int> (std::lround (beat / 0.25)) % 8;

        if (step == 1 || step == 5)
        {
            addHit (s, rate, beat, Hit::kick, 0.7, rng);

            if (hits != nullptr)
                hits->push_back (beat);
        }

        if (step == 3 || step == 7)
        {
            addHit (s, rate, beat, Hit::snare, 0.35, rng);

            if (hits != nullptr)
                hits->push_back (beat);
        }

        addHit (s, rate, beat, Hit::hat, 0.12, rng);
    }

    return s;
}

/** Bursts of noise out of silence, every 0.47 s, each new and unrelated between the channels. */
inline Stereo bursts (double rate, double seconds, double burstSeconds)
{
    auto s = silence (static_cast<int> (rate * seconds));
    Rng rng (77);
    const auto length = static_cast<int> (burstSeconds * rate);

    for (double t = 0.3; t < seconds - 1.0; t += 0.47)
        for (int i = 0; i < length; ++i)
        {
            const auto e = std::exp (-4.0 * i / (burstSeconds * rate));
            const auto n = static_cast<size_t> (static_cast<int> (t * rate) + i);
            s.left[n] = static_cast<float> (0.3 * e * rng.gauss());
            s.right[n] = static_cast<float> (0.3 * e * rng.gauss());
        }

    return s;
}

/** The parts of the small made-up mix, so that a fault can be put into one of them. */
struct Mix
{
    std::vector<float> bass, voiceDry;
    Stereo drums, padPart, room;
    std::vector<double> hits;
};

inline Mix mixParts (double rate, double seconds)
{
    Mix m;
    m.bass = bassLine (rate, seconds, 0.28);
    m.voiceDry = voice (rate, seconds);
    m.drums = drumLoop (rate, seconds, &m.hits);
    m.padPart = pad (rate, seconds, 6.0);
    m.room = reverbOf (m.voiceDry, rate);
    return m;
}

/** The mix. `bassRight` and `voiceRight` are the gains of those two in the right channel: 1 for no
    fault, -1 for upside down.
*/
inline Stereo mixDown (const Mix& m, double bassRight = 1.0, double voiceRight = 1.0)
{
    auto s = silence (static_cast<int> (m.bass.size()));
    add (s, fromMono (m.bass, 1.0, bassRight));
    add (s, fromMono (m.voiceDry, 0.5, 0.5 * voiceRight));
    add (s, m.drums, 0.8);
    add (s, m.padPart, 0.5);
    add (s, m.room, 0.6);
    return s;
}

/** The right channel `samples` late. */
inline Stereo rightLate (const Stereo& in, int samples)
{
    auto s = in;

    for (int i = in.size() - 1; i >= 0; --i)
        s.right[static_cast<size_t> (i)] = i >= samples ? in.right[static_cast<size_t> (i - samples)] : 0.0f;

    return s;
}

/** The right channel a quarter turn on at every frequency (its Hilbert transform). */
inline Stereo rightQuarterTurn (const Stereo& in)
{
    int n = 32;

    while (n < in.size())
        n *= 2;

    proref::dsp::RealFft fft (n);
    std::vector<float> a (static_cast<size_t> (n), 0.0f), re (static_cast<size_t> (n / 2 + 1)), im (static_cast<size_t> (n / 2 + 1));
    std::copy (in.right.begin(), in.right.end(), a.begin());
    fft.forward (a.data(), re.data(), im.data());

    for (size_t k = 1; k < static_cast<size_t> (n / 2); ++k)
    {
        const auto r = re[k], i = im[k];
        re[k] = i;      // times -j
        im[k] = -r;
    }

    re[0] = 0.0f;
    re[static_cast<size_t> (n / 2)] = 0.0f;
    fft.inverse (re.data(), im.data(), a.data());

    auto s = in;
    std::copy (a.begin(), a.begin() + in.size(), s.right.begin());
    return s;
}

/** The right channel turned by `degrees` at every frequency: 180 is upside down. */
inline Stereo rightTurned (const Stereo& in, double degrees)
{
    const auto quarter = rightQuarterTurn (in);
    const auto angle = degrees * pi / 180.0;
    auto s = in;

    for (size_t i = 0; i < s.right.size(); ++i)
        s.right[i] = static_cast<float> (std::cos (angle) * in.right[i] + std::sin (angle) * quarter.right[i]);

    return s;
}

/** The side of a mix times `sideGain`: 2 is a side 6 dB up. */
inline Stereo widened (Stereo s, float sideGain)
{
    for (size_t i = 0; i < s.left.size(); ++i)
    {
        const auto mid = 0.5f * (s.left[i] + s.right[i]), side = 0.5f * (s.left[i] - s.right[i]);
        s.left[i] = mid + sideGain * side;
        s.right[i] = mid - sideGain * side;
    }

    return s;
}

//==============================================================================
// The made-up song of nine parts.

/** One harmonic note added into a mono buffer. */
inline void note (std::vector<float>& v, double rate, double start, double length, double f0, int harmonics, double amp, double tilt,
                  double vibratoHz = 0.0, double vibratoDepth = 0.0, double attack = 0.008, double decay = 0.0, double glideFrom = 0.0,
                  bool voiceColour = false, double phase0 = 0.0)
{
    const auto first = static_cast<std::int64_t> (start * rate), count = static_cast<std::int64_t> (length * rate);
    std::vector<double> phase (static_cast<size_t> (harmonics));

    for (int h = 0; h < harmonics; ++h)
        phase[static_cast<size_t> (h)] = phase0 * (h + 1) + 0.37 * h * h;

    for (std::int64_t i = 0; i < count; ++i)
    {
        const auto n = first + i;

        if (n < 0 || n >= static_cast<std::int64_t> (v.size()))
            continue;

        const auto t = static_cast<double> (i) / rate;
        auto f = f0;

        if (glideFrom > 0.0)
            f = f0 * std::pow (glideFrom / f0, std::exp (-t / 0.025));

        if (vibratoDepth > 0.0)
            f *= 1.0 + vibratoDepth * std::min (1.0, t / 0.15) * std::sin (2.0 * pi * vibratoHz * t);

        auto env = std::min ({ 1.0, t / attack, (length - t) / 0.02 });

        if (decay > 0.0)
            env *= std::exp (-t / decay);

        double x = 0.0;

        for (int h = 0; h < harmonics; ++h)
        {
            const auto fh = f * (h + 1);

            if (fh > 0.45 * rate)
                break;

            phase[static_cast<size_t> (h)] += 2.0 * pi * fh / rate;
            const auto colour = voiceColour ? formants (fh, 620.0, 110.0, 1150.0, 140.0, 0.55, 2700.0, 240.0, 0.3, 0.03) : 1.0;
            x += colour / std::pow (h + 1.0, tilt) * std::sin (phase[static_cast<size_t> (h)]);
        }

        v[static_cast<size_t> (n)] += static_cast<float> (amp * env * x);
    }
}

struct Song
{
    double rate = 48000.0, seconds = 0.0, beat = 0.5;
    std::vector<float> bass, kick, voice;
    Stereo snare, hats, guitar, keys, room, shaker;
    std::vector<double> kickTimes, snareTimes;
};

/** A made-up song of nine parts. Every part is in phase between the channels (panned by level only)
    or is unrelated between them (room, shaker, a part of the snare).
*/
inline Song song (double rate, double seconds, std::uint32_t seed)
{
    Song s;
    s.rate = rate;
    s.seconds = seconds;
    Rng rng (seed);
    const auto n = static_cast<size_t> (rate * seconds);
    s.beat = 60.0 / (96.0 + 8.0 * (seed % 6));
    constexpr std::array<double, 7> scale { 1.0, 9.0 / 8.0, 5.0 / 4.0, 4.0 / 3.0, 3.0 / 2.0, 5.0 / 3.0, 15.0 / 8.0 };
    const auto root = 41.2 * std::pow (2.0, (seed % 5) / 12.0);

    // Bass: notes of one, two or three half beats.
    s.bass.assign (n, 0.0f);

    for (double t = 0.0; t < seconds - 0.2;)
    {
        // Each number is drawn in a statement of its own: every compiler then draws them in this order.
        const auto length = s.beat * 0.5 * (1 + static_cast<int> (3 * rng.unit()));
        const auto degree = static_cast<size_t> (7 * rng.unit()) % 7;
        const auto octaveUp = rng.unit() < 0.25;
        const auto f = root * scale[degree] * (octaveUp ? 2.0 : 1.0);
        note (s.bass, rate, t, std::min (length, seconds - t), f, 8, 0.30, 1.2, 0.0, 0.0, 0.006, 0.7);
        t += length;
    }

    // Kick on every beat; snare on every second; hats on the half beats.
    s.kick.assign (n, 0.0f);
    s.snare = silence (static_cast<int> (n));
    s.hats = silence (static_cast<int> (n));
    s.shaker = silence (static_cast<int> (n));
    int count = 0;

    for (double t = 0.1; t < seconds - 0.6; t += s.beat, ++count)
    {
        s.kickTimes.push_back (t);
        const auto a = static_cast<size_t> (t * rate);
        double phase = 0.0;

        for (size_t i = 0; i < static_cast<size_t> (0.4 * rate) && a + i < n; ++i)
        {
            const auto u = static_cast<double> (i) / rate;
            phase += 2.0 * pi * (50.0 + 85.0 * std::exp (-u / 0.022)) / rate;
            const auto click = u < 0.003 ? 0.35 * rng.gauss() * (1.0 - u / 0.003) : 0.0;
            s.kick[a + i] += static_cast<float> (0.8 * (std::exp (-u / 0.14) * std::min (1.0, u / 0.0008) * std::sin (phase) + click));
        }

        if (count % 2 == 1)
        {
            s.snareTimes.push_back (t);
            double la = 0.0, lb = 0.0, lc = 0.0;

            for (size_t i = 0; i < static_cast<size_t> (0.3 * rate) && a + i < n; ++i)
            {
                const auto u = static_cast<double> (i) / rate;
                const auto x = rng.gauss(), y = rng.gauss(), z = rng.gauss();
                const auto e = std::exp (-u / 0.055) * std::min (1.0, u / 0.0004);
                const auto body = 0.6 * std::sin (2.0 * pi * 205.0 * u) * std::exp (-u / 0.04);
                s.snare.left[a + i] += static_cast<float> (0.4 * e * (0.6 * (x - la) + 0.15 * (y - lb) + body));
                s.snare.right[a + i] += static_cast<float> (0.4 * e * (0.6 * (x - la) + 0.15 * (z - lc) + body));
                la = x;
                lb = y;
                lc = z;
            }
        }

        for (int half = 0; half < 2; ++half)
        {
            const auto b = static_cast<size_t> ((t + 0.5 * half * s.beat) * rate);
            double last = 0.0;

            for (size_t i = 0; i < static_cast<size_t> (0.06 * rate) && b + i < n; ++i)
            {
                const auto u = static_cast<double> (i) / rate;
                const auto x = rng.gauss();
                const auto e = std::exp (-u / 0.015) * std::min (1.0, u / 0.0003);
                s.hats.left[b + i] += static_cast<float> (0.10 * e * (x - last));
                s.hats.right[b + i] += static_cast<float> (0.06 * e * (x - last));
                last = x;
            }
        }

        for (int q = 0; q < 4; ++q)
        {
            const auto b = static_cast<size_t> ((t + 0.25 * q * s.beat) * rate);
            double ll = 0.0, lr = 0.0;

            for (size_t i = 0; i < static_cast<size_t> (0.05 * rate) && b + i < n; ++i)
            {
                const auto u = static_cast<double> (i) / rate;
                const auto x = rng.gauss(), y = rng.gauss();
                const auto e = std::sin (pi * std::min (1.0, u / 0.05));
                s.shaker.left[b + i] += static_cast<float> (0.03 * e * (x - ll));
                s.shaker.right[b + i] += static_cast<float> (0.03 * e * (y - lr));
                ll = x;
                lr = y;
            }
        }
    }

    // Guitar: plucked chords, mostly left. Keys: held chords, mostly right.
    std::vector<float> guitar (n, 0.0f), keys (n, 0.0f);

    for (double t = 0.0; t < seconds - 0.3; t += 2.0 * s.beat)
    {
        const auto degree = static_cast<size_t> (7 * rng.unit()) % 7;

        for (int part = 0; part < 3; ++part)
        {
            const auto f = 4.0 * root * scale[(degree + 2 * static_cast<size_t> (part)) % 7] * (part == 2 ? 2.0 : 1.0);

            for (int strum = 0; strum < 4; ++strum)
            {
                const auto phase0 = rng.unit();
                note (guitar, rate, t + 0.5 * strum * s.beat + 0.012 * part, 0.5 * s.beat, f, 12, 0.07, 1.0, 0.0, 0.0, 0.002, 0.35, 0.0, false, phase0);
            }

            const auto phase0 = rng.unit();
            note (keys, rate, t, 2.0 * s.beat, 2.0 * f, 6, 0.05, 1.4, 0.0, 0.0, 0.03, 0.0, 0.0, false, phase0);
        }
    }

    s.guitar = fromMono (guitar, 1.0, 0.4);
    s.keys = fromMono (keys, 0.45, 1.0);

    // Voice: held notes with vibrato, a short glide from the note before, three formants.
    s.voice.assign (n, 0.0f);
    double before = 0.0;

    for (double t = 0.3; t < seconds - 1.0;)
    {
        const auto length = s.beat * (1 + static_cast<int> (3 * rng.unit())) * 0.75;
        const auto degree = static_cast<size_t> (7 * rng.unit()) % 7;
        const auto octaveDown = rng.unit() < 0.3;
        const auto f = 8.0 * root * scale[degree] * (octaveDown ? 0.5 : 1.0);
        const auto sung = rng.unit() < 0.85;

        if (sung)
        {
            const auto phase0 = rng.unit();
            note (s.voice, rate, t, std::min (length, seconds - t - 0.1), f, 30, 0.22, 1.0, 5.3, 0.008, 0.025, 0.0, before, true, phase0);
        }

        before = f;
        const auto rest = rng.unit() < 0.2;
        t += length + (rest ? s.beat : 0.0);
    }

    // The room: voice and snare through two unrelated decays.
    std::vector<float> dry (n);

    for (size_t i = 0; i < n; ++i)
        dry[i] = s.voice[i] + 0.5f * (s.snare.left[i] + s.snare.right[i]);

    s.room = reverbOf (dry, rate, 1.6, 100 + seed);
    return s;
}

/** The gain of each part in the right channel: -1 puts it in upside down. */
struct Faults
{
    double bass = 1.0, kick = 1.0, voice = 1.0, guitar = 1.0, keys = 1.0, snare = 1.0;
};

/** The song's parts mixed, each at its level. */
inline Stereo mixOf (const Song& s, const Faults& f = {})
{
    auto mix = silence (static_cast<int> (s.bass.size()));
    add (mix, fromMono (s.bass, 1.0, f.bass));
    add (mix, fromMono (s.kick, 0.8, 0.8 * f.kick));
    add (mix, fromMono (s.voice, 0.7, 0.7 * f.voice));
    add (mix, s.snare, 1.0, f.snare);
    add (mix, s.hats);
    add (mix, s.guitar, 1.0, f.guitar);
    add (mix, s.keys, 1.0, f.keys);
    add (mix, s.room, 0.5);
    add (mix, s.shaker);
    return mix;
}

/** A sparse piece: a sung line with pauses, in the middle, over a soft bass; the line's reverb; and
    the line's echo in the right channel alone. In its pauses a frame holds little but the tail in
    one channel and the echo in the other: the same few partials, at whatever angle they happen to
    lie to each other.
*/
inline Stereo sparsePiece (double rate, double seconds)
{
    const auto n = static_cast<size_t> (rate * seconds);
    std::vector<float> line (n, 0.0f), bass (n, 0.0f), echo (n, 0.0f);
    Rng rng (31);
    constexpr std::array<double, 4> steps { 1.0, 1.25, 1.5, 1.125 };
    int count = 0;

    for (double t = 0.2; t < seconds - 2.0; t += 1.6, ++count)
    {
        const auto f = 330.0 * steps[static_cast<size_t> (count) % steps.size()];
        note (line, rate, t, 0.9, f, 30, 0.2, 1.0, 5.0, 0.008, 0.04, 0.0, 0.0, true, rng.unit());

        if (count % 2 == 0)
            note (bass, rate, t, 2.8, 0.125 * f, 6, 0.2, 1.5, 0.0, 0.0, 0.02, 1.5);
    }

    const auto late = static_cast<size_t> (0.52 * rate);

    for (size_t i = late; i < n; ++i)
        echo[i] = 0.5f * line[i - late] + (i >= 2 * late ? 0.22f * line[i - 2 * late] : 0.0f);

    auto s = fromMono (line);
    add (s, fromMono (bass));
    add (s, reverbOf (line, rate, 2.4, 818), 0.7);
    add (s, fromMono (echo, 0.0, 1.0));
    return s;
}

//==============================================================================
// Playing and measuring.

/** The signal through the module in blocks of `block`, with the module's delay taken off again:
    sample n of what comes back is the module's answer to sample n of what went in. `beforeBlock` is
    given the position of each block before it is played.
*/
inline Stereo play (proref::dsp::PhaseAlign& module, const Stereo& in, int block = 512, const std::function<void (int)>& beforeBlock = {})
{
    const auto late = module.latency();
    auto work = in;
    work.left.resize (in.left.size() + static_cast<size_t> (late), 0.0f);
    work.right.resize (in.right.size() + static_cast<size_t> (late), 0.0f);

    for (int position = 0; position < work.size(); position += block)
    {
        if (beforeBlock)
            beforeBlock (position);

        module.process (work.left.data() + position, work.right.data() + position, std::min (block, work.size() - position));
    }

    Stereo out;
    out.left.assign (work.left.begin() + late, work.left.end());
    out.right.assign (work.right.begin() + late, work.right.end());
    return out;
}

/** What a mix came out as, and one part of it as the module passed it. */
struct Passed
{
    Stereo out;                     // the mix, the module's delay taken off
    std::vector<float> part;        // the part's right channel with the turns the mix was given
};

/** The mix through a new-prepared module, a hop a call, and `partRight` (the right channel of one
    of the mix's parts) given the same turns, frame by frame: the part as it was passed. The turns
    are the module's own (turns()); the frames, the window and the adding up are done here again.
*/
inline Passed playWithPart (proref::dsp::PhaseAlign& module, const Stereo& in, const std::vector<float>& partRight, double rate)
{
    using proref::dsp::PhaseLayout;

    const auto size = PhaseLayout::frame (rate), hop = PhaseLayout::hop (rate), late = module.latency();
    const auto waits = (late - size) / hop - 1;         // hops a frame waits before it is turned
    const auto bins = static_cast<size_t> (size / 2 + 1);
    const auto count = in.size();

    proref::dsp::RealFft fft (size);
    std::vector<float> window (static_cast<size_t> (size)), frame (static_cast<size_t> (size)), re (bins), im (bins);

    for (int i = 0; i < size; ++i)
        window[static_cast<size_t> (i)] = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * pi * i / size));

    auto work = in;
    work.left.resize (static_cast<size_t> (count + late), 0.0f);
    work.right.resize (static_cast<size_t> (count + late), 0.0f);

    Passed result;
    result.part = partRight;

    for (int h = 0; h * hop < work.size(); ++h)
    {
        const auto length = std::min (hop, work.size() - h * hop);
        module.process (work.left.data() + h * hop, work.right.data() + h * hop, length);

        if (length < hop)
            break;

        // The frame that was turned in this hop ended `waits` hops ago.
        const auto& turns = module.turns();
        const auto start = (h - waits) * hop - size;

        // Nothing turned: nothing added.
        if (! std::any_of (turns.begin(), turns.end(), [] (float turn) { return turn < 0.0f || turn > 0.0f; }))
            continue;

        for (int i = 0; i < size; ++i)
        {
            const auto n = start + i;
            frame[static_cast<size_t> (i)] = (n >= 0 && n < count) ? partRight[static_cast<size_t> (n)] * window[static_cast<size_t> (i)] : 0.0f;
        }

        fft.forward (frame.data(), re.data(), im.data());

        for (size_t k = 0; k < bins; ++k)
        {
            // What the turn adds: X (e^(j angle) - 1).
            const auto c = std::cos (turns[k]) - 1.0f, s = std::sin (turns[k]);
            const auto r = re[k], i = im[k];
            re[k] = r * c - i * s;
            im[k] = r * s + i * c;
        }

        fft.inverse (re.data(), im.data(), frame.data());

        for (int i = 0; i < size; ++i)
        {
            const auto n = start + i;

            if (n >= 0 && n < count)
                result.part[static_cast<size_t> (n)] += frame[static_cast<size_t> (i)] * window[static_cast<size_t> (i)] * (1.0f / 3.0f);
        }
    }

    result.out.left.assign (work.left.begin() + late, work.left.end());
    result.out.right.assign (work.right.begin() + late, work.right.end());
    return result;
}

/** A power in dB; -300 for nothing. What is not a number stays so, and fails any check on it. */
inline double db (double power)
{
    if (std::isnan (power))
        return power;

    return power > 1.0e-30 ? 10.0 * std::log10 (power) : -300.0;
}

/** Exactly this value, and false for what is not a number. Not "==": the compilers' warning about
    comparing floats is right nearly always.
*/
inline bool exactly (float value, float wanted)     { return value <= wanted && value >= wanted; }

/** Mean power of samples `from` to `to`. */
inline double power (const std::vector<float>& v, int from, int to)
{
    double p = 0.0;

    for (int i = std::max (0, from); i < std::min (to, static_cast<int> (v.size())); ++i)
        p += static_cast<double> (v[static_cast<size_t> (i)]) * v[static_cast<size_t> (i)];

    return p / std::max (1, to - from);
}

/** How much louder `out` is than `in` over a stretch, in dB. */
inline double levelChange (const std::vector<float>& out, const std::vector<float>& in, int from, int to)
{
    return db (power (out, from, to) / power (in, from, to));
}

inline double correlation (const Stereo& s, int from, int to)
{
    double ll = 0.0, rr = 0.0, lr = 0.0;

    for (int i = from; i < to; ++i)
    {
        const auto l = static_cast<double> (s.left[static_cast<size_t> (i)]), r = static_cast<double> (s.right[static_cast<size_t> (i)]);
        ll += l * l;
        rr += r * r;
        lr += l * r;
    }

    return ll > 0.0 && rr > 0.0 ? lr / std::sqrt (ll * rr) : 0.0;
}

/** How far a is from b times `sign`, in dB under b. */
inline double under (const std::vector<float>& a, const std::vector<float>& b, int from, int to, double sign = 1.0)
{
    double difference = 0.0, p = 0.0;

    for (int i = std::max (0, from); i < std::min (to, static_cast<int> (a.size())); ++i)
    {
        const auto n = static_cast<size_t> (i);
        const auto e = static_cast<double> (a[n]) - sign * b[n];
        difference += e * e;
        p += static_cast<double> (b[n]) * b[n];
    }

    return db (difference / (p + 1.0e-300));
}

/** How far `out` is from `in`, both channels together, in dB under `in`. */
inline double differenceDb (const Stereo& out, const Stereo& in, int from, int to)
{
    double difference = 0.0, p = 0.0;

    for (int i = from; i < to; ++i)
    {
        const auto n = static_cast<size_t> (i);
        const auto a = static_cast<double> (out.left[n]) - in.left[n], b = static_cast<double> (out.right[n]) - in.right[n];
        difference += a * a + b * b;
        p += static_cast<double> (in.left[n]) * in.left[n] + static_cast<double> (in.right[n]) * in.right[n];
    }

    return db (difference / (p + 1.0e-300));
}

/** The same bits, sample for sample (a NaN is the same as itself here, and -0 is not 0). */
inline bool sameBits (const std::vector<float>& a, const std::vector<float>& b, int from, int to)
{
    return to <= from || std::memcmp (a.data() + from, b.data() + from, static_cast<size_t> (to - from) * sizeof (float)) == 0;
}

inline bool sameBits (const Stereo& a, const Stereo& b, int from, int to)
{
    return sameBits (a.left, b.left, from, to) && sameBits (a.right, b.right, from, to);
}

/** How many samples of `a` are not `b` bit for bit. */
inline int differing (const std::vector<float>& a, const std::vector<float>& b, int from, int to)
{
    int count = 0;

    for (int i = std::max (0, from); i < to; ++i)
        if (std::memcmp (&a[static_cast<size_t> (i)], &b[static_cast<size_t> (i)], sizeof (float)) != 0)
            ++count;

    return count;
}

/** The last sample of `a` that is not `b` bit for bit, or -1. */
inline int lastDifference (const std::vector<float>& a, const std::vector<float>& b)
{
    for (int i = static_cast<int> (std::min (a.size(), b.size())) - 1; i >= 0; --i)
        if (std::memcmp (&a[static_cast<size_t> (i)], &b[static_cast<size_t> (i)], sizeof (float)) != 0)
            return i;

    return -1;
}

/** Left plus `right` times right. */
inline std::vector<float> monoOf (const Stereo& s, double right = 1.0)
{
    auto mono = s.left;

    for (size_t i = 0; i < mono.size(); ++i)
        mono[i] += static_cast<float> (right) * s.right[i];

    return mono;
}

/** v without what lies on the other side of `hz`, by a filter with no delay: 48 dB down an octave away. */
inline std::vector<float> passed (const std::vector<float>& v, double rate, double hz, bool high)
{
    int n = 1024;

    while (n < static_cast<int> (v.size()))
        n *= 2;

    proref::dsp::RealFft fft (n);
    std::vector<float> x (static_cast<size_t> (n), 0.0f), re (static_cast<size_t> (n / 2 + 1)), im (re.size());
    std::copy (v.begin(), v.end(), x.begin());
    fft.forward (x.data(), re.data(), im.data());

    for (size_t k = 0; k < re.size(); ++k)
    {
        const auto under = 1.0 / (1.0 + std::pow (static_cast<double> (k) * rate / n / hz, 8.0));
        const auto gain = static_cast<float> (high ? 1.0 - under : under);
        re[k] *= gain;
        im[k] *= gain;
    }

    fft.inverse (re.data(), im.data(), x.data());
    x.resize (v.size());
    return x;
}

inline std::vector<float> lowPassed (const std::vector<float>& v, double rate, double hz)     { return passed (v, rate, hz, false); }
inline std::vector<float> highPassed (const std::vector<float>& v, double rate, double hz)    { return passed (v, rate, hz, true); }

/** Mono loss under 120 Hz, to 800 Hz, to 5 kHz, over, and of everything: 10 log10 (mid / (mid + side)).
    0 for a band that is the same in both channels; -3.01 for two unrelated channels.
*/
inline std::array<double, 5> monoLossBands (const Stereo& s, double rate, int from, int to)
{
    const int n = 8192 * proref::dsp::PhaseLayout::rateScale (rate);
    proref::dsp::RealFft fft (n);
    std::vector<float> a (static_cast<size_t> (n)), b (static_cast<size_t> (n)), pm (static_cast<size_t> (n / 2 + 1)), ps (static_cast<size_t> (n / 2 + 1));
    std::array<double, 5> mid {}, side {};

    for (int start = std::max (0, from); start + n <= std::min (to, s.size()); start += n / 2)
    {
        for (int i = 0; i < n; ++i)
        {
            const auto w = static_cast<float> (0.5 - 0.5 * std::cos (2.0 * pi * i / n));
            const auto l = s.left[static_cast<size_t> (start + i)], r = s.right[static_cast<size_t> (start + i)];
            a[static_cast<size_t> (i)] = w * (l + r);
            b[static_cast<size_t> (i)] = w * (l - r);
        }

        fft.power (a.data(), pm.data());
        fft.power (b.data(), ps.data());

        for (int k = 1; k < n / 2; ++k)
        {
            const auto hz = k * rate / n;
            const auto band = static_cast<size_t> (hz > 5000.0 ? 3 : (hz > 800.0 ? 2 : (hz > 120.0 ? 1 : 0)));
            mid[band] += static_cast<double> (pm[static_cast<size_t> (k)]);
            side[band] += static_cast<double> (ps[static_cast<size_t> (k)]);
            mid[4] += static_cast<double> (pm[static_cast<size_t> (k)]);
            side[4] += static_cast<double> (ps[static_cast<size_t> (k)]);
        }
    }

    std::array<double, 5> loss {};

    for (size_t i = 0; i < loss.size(); ++i)
        loss[i] = db (mid[i] / (mid[i] + side[i] + 1.0e-30));

    return loss;
}

struct Peak
{
    double level = 0.0;
    int at = 0;
};

/** The largest sample of a stretch, and where. */
inline Peak peakIn (const std::vector<float>& v, int from, int to)
{
    Peak p;

    for (int i = std::max (0, from); i < std::min (to, static_cast<int> (v.size())); ++i)
        if (std::abs (static_cast<double> (v[static_cast<size_t> (i)])) > p.level)
        {
            p.level = std::abs (static_cast<double> (v[static_cast<size_t> (i)]));
            p.at = i;
        }

    return p;
}

/** The furthest any channel moves from one sample to the next. */
inline double largestStep (const Stereo& s, int from, int to)
{
    double worst = 0.0;

    for (int i = std::max (1, from); i < to; ++i)
    {
        const auto n = static_cast<size_t> (i);
        worst = std::max ({ worst, std::abs (static_cast<double> (s.left[n]) - s.left[n - 1]), std::abs (static_cast<double> (s.right[n]) - s.right[n - 1]) });
    }

    return worst;
}

inline bool allFinite (const Stereo& s, int from, int to)
{
    for (int i = from; i < to; ++i)
        if (! std::isfinite (s.left[static_cast<size_t> (i)]) || ! std::isfinite (s.right[static_cast<size_t> (i)]))
            return false;

    return true;
}

/** The level of v in windows of `ms`, each against the same window of the reference: the lowest and
    the highest, in dB.
*/
inline std::pair<double, double> levelInWindows (const std::vector<float>& v, const std::vector<float>& reference, double rate, double fromSeconds, double toSeconds, double ms = 20.0)
{
    const auto w = static_cast<int> (ms * 0.001 * rate);
    double lowest = 1.0e9, highest = -1.0e9;

    for (int a = static_cast<int> (fromSeconds * rate); a + w <= static_cast<int> (toSeconds * rate) && a + w <= static_cast<int> (v.size()); a += w / 2)
    {
        const auto p = power (reference, a, a + w);

        if (p <= 1.0e-12)
            continue;

        const auto d = db (power (v, a, a + w) / p);
        lowest = std::min (lowest, d);
        highest = std::max (highest, d);
    }

    return { lowest, highest };
}

/** What became of the hits of `in` in `out`. */
struct HitChange
{
    double peakDb = 0.0;        // the furthest a hit's largest sample moved in level
    int shift = 0;              // ... and in time, in samples
    double before = -300.0;     // the most energy in the 20 ms before an onset, against the hit's own first 20 ms, in dB
};

/** Each hit from `fromSeconds`, the worst of both channels and all hits. `x` is where the hits are
    as they should come out, `y` what came out.
*/
inline HitChange hitsOf (const std::vector<float>& x, const std::vector<float>& y, const std::vector<double>& times, double rate, double fromSeconds, double toSeconds)
{
    HitChange h;
    const auto ms20 = static_cast<int> (0.02 * rate);

    for (auto t : times)
    {
        if (t < fromSeconds || t > toSeconds)
            continue;

        const auto onset = static_cast<int> (t * rate);
        const auto p = peakIn (x, onset - ms20 / 2, onset + 3 * ms20), q = peakIn (y, onset - ms20, onset + 4 * ms20);

        if (p.level <= 0.0)
            continue;

        const auto d = 20.0 * std::log10 (std::max (1.0e-30, q.level) / p.level);

        if (std::abs (d) > std::abs (h.peakDb))
            h.peakDb = d;

        if (std::abs (q.at - p.at) > std::abs (h.shift))
            h.shift = q.at - p.at;

        h.before = std::max (h.before, db (power (y, onset - ms20, onset) / power (x, onset, onset + ms20)));
    }

    return h;
}

/** The level of a tone over time: a Hann-weighted sum at its own frequency over `length` samples,
    every `step` samples, in dB.
*/
inline std::vector<double> toneLevels (const std::vector<float>& v, double rate, double hz, int length, int step, int from, int to)
{
    std::vector<double> levels;

    for (int start = from; start + length <= to; start += step)
    {
        double re = 0.0, im = 0.0;

        for (int i = 0; i < length; ++i)
        {
            const auto w = 0.5 - 0.5 * std::cos (2.0 * pi * i / length);
            const auto x = w * static_cast<double> (v[static_cast<size_t> (start + i)]), phase = 2.0 * pi * hz * (start + i) / rate;
            re += x * std::cos (phase);
            im -= x * std::sin (phase);
        }

        levels.push_back (10.0 * std::log10 (re * re + im * im + 1.0e-60));
    }

    return levels;
}

/** The loudest thing in v that is neither the tone at `hz` nor the one at `alsoNot` (further than
    `clear` Hz from both), against the tone at `hz`, in dB. Over 131072 samples from `from`.
*/
inline double loudestOther (const std::vector<float>& v, double rate, double hz, int from, double clear, double alsoNot)
{
    constexpr int n = 131072;
    proref::dsp::RealFft fft (n);
    std::vector<float> frame (static_cast<size_t> (n)), p (static_cast<size_t> (n / 2 + 1));

    for (int i = 0; i < n; ++i)
    {
        const auto x = 2.0 * pi * i / n;
        const auto w = 0.35875 - 0.48829 * std::cos (x) + 0.14128 * std::cos (2.0 * x) - 0.01168 * std::cos (3.0 * x);
        frame[static_cast<size_t> (i)] = static_cast<float> (w * static_cast<double> (v[static_cast<size_t> (from + i)]));
    }

    fft.power (frame.data(), p.data());

    const auto centre = static_cast<int> (std::lround (hz * n / rate)), guard = static_cast<int> (clear * n / rate);
    double own = 0.0, other = 0.0;

    for (int k = 1; k < n / 2; ++k)
    {
        const auto value = static_cast<double> (p[static_cast<size_t> (k)]);

        if (std::abs (k - centre) <= 4)
            own = std::max (own, value);
        else if (std::abs (k - centre) > guard && std::abs (k * rate / n - alsoNot) > clear)
            other = std::max (other, value);
    }

    return db (other / own);
}

} // namespace phaselab
