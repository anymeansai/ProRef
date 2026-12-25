#pragma once

// What the tests of the plug-in's chain share: a signal through the plug-in as a host would send
// it, and the ways two signals are compared (bit for bit, by their largest difference, by the
// level of a sine in them).

#include "TestFramework.h"
#include "dsp/Measure.h"
#include "dsp/Signals.h"

#include "PluginProcessor.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace plugin
{

//==============================================================================
inline bool sameBits (const signals::Stereo& a, const signals::Stereo& b)
{
    return a.left.size() == b.left.size() && a.right.size() == b.right.size()
        && std::memcmp (a.left.data(), b.left.data(), sizeof (float) * a.left.size()) == 0
        && std::memcmp (a.right.data(), b.right.data(), sizeof (float) * a.right.size()) == 0;
}

/** True if `a` from `from` on, `count` samples of it, is `b` from `fromB` on, bit for bit. */
inline bool sameBits (const signals::Stereo& a, int from, const signals::Stereo& b, int fromB, int count)
{
    if (from < 0 || fromB < 0 || count < 0 || from + count > a.size() || fromB + count > b.size())
        return false;

    return std::memcmp (a.left.data() + from, b.left.data() + fromB, sizeof (float) * static_cast<size_t> (count)) == 0
        && std::memcmp (a.right.data() + from, b.right.data() + fromB, sizeof (float) * static_cast<size_t> (count)) == 0;
}

/** The signal as something that does nothing but be late puts it out. */
inline signals::Stereo delayedBy (const signals::Stereo& input, int samples)
{
    signals::Stereo s;
    s.left.assign (input.left.size(), 0.0f);
    s.right.assign (input.right.size(), 0.0f);
    const auto kept = std::max (0, input.size() - samples);
    std::copy (input.left.begin(), input.left.begin() + kept, s.left.begin() + samples);
    std::copy (input.right.begin(), input.right.begin() + kept, s.right.begin() + samples);
    return s;
}

/** The largest difference between two signals from `from` to `to`, each read from its own place. */
inline double largestDifference (const signals::Stereo& a, int fromA, const signals::Stereo& b, int fromB, int count)
{
    double largest = 0.0;

    for (int i = 0; i < count; ++i)
    {
        const auto ia = static_cast<size_t> (fromA + i), ib = static_cast<size_t> (fromB + i);
        largest = std::max ({ largest, static_cast<double> (std::abs (a.left[ia] - b.left[ib])),
                              static_cast<double> (std::abs (a.right[ia] - b.right[ib])) });
    }

    return largest;
}

/** The furthest the signal goes from one sample to the next, between `from` and `to`. */
inline float largestStep (const signals::Stereo& s, int from, int to)
{
    float worst = 0.0f;

    for (int i = std::max (1, from); i < to; ++i)
    {
        const auto n = static_cast<size_t> (i);
        worst = std::max ({ worst, std::abs (s.left[n] - s.left[n - 1]), std::abs (s.right[n] - s.right[n - 1]) });
    }

    return worst;
}

inline bool allFinite (const signals::Stereo& s)
{
    for (size_t n = 0; n < s.left.size(); ++n)
        if (! std::isfinite (s.left[n]) || ! std::isfinite (s.right[n]))
            return false;

    return true;
}

inline double rmsDb (const std::vector<float>& x, int from, int count)
{
    double sum = 0.0;

    for (int i = 0; i < count; ++i)
        sum += static_cast<double> (x[static_cast<size_t> (from + i)]) * static_cast<double> (x[static_cast<size_t> (from + i)]);

    return 10.0 * std::log10 (std::max (1.0e-30, sum / std::max (1, count)));
}

/** The sine at `hz` in a stretch of a channel: how much of it there is in step with a sine
    and with a cosine that start with the stretch. Exact when the stretch holds whole periods.
*/
struct Partial
{
    double sine = 0.0, cosine = 0.0;

    double peakDb() const   { return 20.0 * std::log10 (std::max (1.0e-15, std::sqrt (sine * sine + cosine * cosine))); }
};

inline Partial partialAt (const std::vector<float>& x, double hz, int from, int count, double sampleRate = 48000.0)
{
    Partial p;

    for (int i = 0; i < count; ++i)
    {
        const auto angle = 2.0 * signals::pi * hz * static_cast<double> (i) / sampleRate;
        p.sine += static_cast<double> (x[static_cast<size_t> (from + i)]) * std::sin (angle);
        p.cosine += static_cast<double> (x[static_cast<size_t> (from + i)]) * std::cos (angle);
    }

    p.sine *= 2.0 / count;
    p.cosine *= 2.0 / count;
    return p;
}

/** Everything in a stretch that is not the sine at `hz`, against that sine, in dB. */
inline double residueDbc (const std::vector<float>& x, double hz, int from, int count, double sampleRate = 48000.0)
{
    const auto p = partialAt (x, hz, from, count, sampleRate);
    double residue = 0.0, fundamental = 0.0;

    for (int i = 0; i < count; ++i)
    {
        const auto angle = 2.0 * signals::pi * hz * static_cast<double> (i) / sampleRate;
        const auto own = p.sine * std::sin (angle) + p.cosine * std::cos (angle);
        const auto rest = static_cast<double> (x[static_cast<size_t> (from + i)]) - own;
        fundamental += own * own;
        residue += rest * rest;
    }

    return 10.0 * std::log10 (std::max (1.0e-30, residue) / std::max (1.0e-30, fundamental));
}

/** Noise shaped like music, with every awkward number a host can send among it: both
    zeros, a number too small to be normal, and (if asked for) numbers that are none.
*/
inline signals::Stereo awkwardNoise (int count, std::uint32_t seed, bool withNotNumbers)
{
    auto s = measure::programNoise (count, seed);

    for (size_t n = 100; n + 40 < s.left.size(); n += 997)
    {
        s.left[n] = -0.0f;
        s.right[n + 1] = 0.0f;
        s.left[n + 2] = std::numeric_limits<float>::denorm_min();
        s.right[n + 3] = -1.0e-41f;

        if (withNotNumbers && n % 5 == 0)
        {
            s.left[n + 10] = std::numeric_limits<float>::quiet_NaN();
            s.right[n + 11] = std::numeric_limits<float>::infinity();
            s.left[n + 12] = -std::numeric_limits<float>::infinity();
        }
    }

    return s;
}

inline juce::AudioBuffer<float> toBuffer (const signals::Stereo& s)
{
    juce::AudioBuffer<float> buffer (2, s.size());
    buffer.copyFrom (0, 0, s.left.data(), s.size());
    buffer.copyFrom (1, 0, s.right.data(), s.size());
    return buffer;
}

inline signals::Stereo toStereo (const juce::AudioBuffer<float>& buffer)
{
    signals::Stereo s;
    s.left.assign (buffer.getReadPointer (0), buffer.getReadPointer (0) + buffer.getNumSamples());
    s.right.assign (buffer.getReadPointer (1), buffer.getReadPointer (1) + buffer.getNumSamples());
    return s;
}

/** The signal through the plug-in, in blocks of one size, as it comes out. */
inline signals::Stereo throughPlugIn (proref::Processor& p, const signals::Stereo& input, int blockSize = 512, bool bypassedCall = false)
{
    auto buffer = toBuffer (input);
    juce::MidiBuffer midi;

    for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
    {
        juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (blockSize, buffer.getNumSamples() - start));

        if (bypassedCall)
            p.processBlockBypassed (block, midi);
        else
            p.processBlock (block, midi);
    }

    return toStereo (buffer);
}

inline void setParameter (proref::Processor& p, const char* id, float value)
{
    auto* parameter = p.getState().getParameter (id);
    CHECK (parameter != nullptr);

    if (parameter != nullptr)
        parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

//==============================================================================
/** What a host hears from the plug-in beside its parameters: listens as a plug-in format's
    wrapper does, and counts the notices that say the session would now save something else
    (a match, a reference), which is what a host goes by when it asks whether to save.
*/
struct HostNotices final : juce::AudioProcessorListener
{
    explicit HostNotices (proref::Processor& p) : processor (p)     { processor.addListener (this); }
    ~HostNotices() override                                         { processor.removeListener (this); }

    void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}

    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
    {
        if (! details.nonParameterStateChanged)
            return;

        ++stateChanges;

        // A host is only ever told from the message thread.
        if (! juce::MessageManager::getInstance()->isThisTheMessageThread())
            ++fromOtherThreads;
    }

    /** How many notices there have been since this was last asked. */
    int take()                                                      { return stateChanges.exchange (0); }

    proref::Processor& processor;
    std::atomic<int> stateChanges { 0 }, fromOtherThreads { 0 };
};

/** Runs the message loop until everything that was waiting in its queue when this was called
    has been delivered: what the plug-in had to tell the host has then been told. False if that
    has not come about within five seconds. (It waits for the queue, not for a time.)
*/
inline bool deliverMessages()
{
    const auto delivered = std::make_shared<std::atomic<bool>> (false);
    juce::MessageManager::callAsync ([delivered] { delivered->store (true); });
    const auto deadline = juce::Time::getMillisecondCounter() + 5000u;

    while (! delivered->load())
    {
        if (juce::Time::getMillisecondCounter() > deadline)
            return false;

        juce::MessageManager::getInstance()->runDispatchLoopUntil (2);
    }

    return true;
}

} // namespace plugin
