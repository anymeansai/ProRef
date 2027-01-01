#include "ToneMatch.h"

#include <algorithm>
#include <cmath>

namespace proref::engine
{
namespace
{
    /** makeToneTaps(), and beside it the whole curve of the match, which the window shows. */
    bool designTone (const MatchData& match, const ToneSettings& settings, dsp::EqPhase phase, dsp::EqDesigner& designer,
                     std::vector<float>& taps, dsp::GridCurve& responseDb, dsp::MatchCurve& target)
    {
        // The whole curve, from the two spectra of the match.
        dsp::MatchSettings shape;
        shape.smoothOctaves = dsp::smoothWidths[static_cast<size_t> (juce::jlimit (0, static_cast<int> (dsp::smoothWidths.size()) - 1, settings.smooth))];
        shape.lowHz = settings.lowHz;
        shape.highHz = settings.highHz;
        target = match.valid ? dsp::solveMatch (match.mine, match.reference, shape) : dsp::MatchCurve {};

        // As much of it as the Amount says, if the module is on.
        const auto wanted = target.valid && settings.on ? dsp::scaledCurve (target.db, juce::jlimit (0.0f, 1.0f, settings.amount))
                                                        : dsp::GridCurve {};
        responseDb = {};

        if (dsp::EqDesigner::isFlat (wanted))
            return false;

        taps.resize (static_cast<size_t> (designer.getLength()));
        designer.design (wanted, phase, taps.data(), responseDb);
        return true;
    }
}

bool makeToneTaps (const MatchData& match, const ToneSettings& settings, dsp::EqPhase phase, dsp::EqDesigner& designer,
                   std::vector<float>& taps, dsp::GridCurve& responseDb)
{
    dsp::MatchCurve target;
    return designTone (match, settings, phase, designer, taps, responseDb, target);
}

ToneMatch::ToneMatch (std::function<ToneSettings()> settingsReader)
    : juce::Thread ("ProRef tone match"), readSettings (std::move (settingsReader))
{
}

void ToneMatch::shutdown()
{
    signalThreadShouldExit();
    notify();
    stopThread (5000);
}

ToneMatch::~ToneMatch()
{
    shutdown();

    // Nothing runs any more: what the convolver holds is ours again.
    for (auto* node : held)
        delete node;
}

int ToneMatch::latencyFor (double rate, bool lowLatency) noexcept
{
    return lowLatency ? 0 : 4096 * dsp::rateScale (rate) - 1;
}

void ToneMatch::prepare (double newSampleRate, int maxBlockSize)
{
    {
        const juce::ScopedLock sl (designLock);

        // Audio is not running: everything the convolver held, and anything on its way there,
        // is taken back before it is made again for this rate.
        convolver.setKernel (nullptr);

        while (convolver.takeRetired() != nullptr) {}

        for (auto& node : held)
        {
            delete node;
            node = nullptr;
        }

        returning.fill (false);
        delete handoff.take();
        handoff.collect();

        if (designer == nullptr || ! juce::exactlyEqual (designer->getSampleRate(), newSampleRate))
            designer = std::make_unique<dsp::EqDesigner> (newSampleRate);

        sampleRate = newSampleRate;
        taps.assign (static_cast<size_t> (designer->getLength()), 0.0f);
        convolver.prepare (designer->getLength(), designer->getLatency (dsp::EqPhase::linear));

        for (auto& channel : dry)
            channel.assign (static_cast<size_t> (std::max (64, maxBlockSize)), 0.0f);

        fadeSamples = std::max (1, static_cast<int> (std::lround (newSampleRate * fadeSeconds)));
        bypassMix = 0.0f;
        started = false;
        begun = false;
        locked = false;
        unheard = 0;

        dirty.store (false);
        design (readSettings(), true);
    }

    if (! isThreadRunning())
        startThread (juce::Thread::Priority::normal);
}

//==============================================================================
void ToneMatch::setMatch (const MatchData& data)
{
    {
        const juce::ScopedLock sl (designLock);
        match = data;
        dirty.store (true);
    }

    notify();
}

void ToneMatch::clearMatch()
{
    setMatch ({});
}

MatchData ToneMatch::getMatch() const
{
    const juce::ScopedLock sl (designLock);
    return match;
}

ToneView ToneMatch::getView() const
{
    const juce::ScopedLock sl (viewLock);
    return view;
}

void ToneMatch::update()
{
    const juce::ScopedLock sl (designLock);

    if (designer == nullptr)
        return;

    handoff.collect();
    const auto settings = readSettings();

    if (dirty.exchange (false) || ! anythingDesigned || settings != designed)
        design (settings, false);

    if (onLook != nullptr)
        onLook();
}

void ToneMatch::run()
{
    while (! threadShouldExit())
    {
        update();
        wait (15);
    }
}

void ToneMatch::design (const ToneSettings& settings, bool direct)
{
    const auto phase = settings.lowLatency ? dsp::EqPhase::minimum : dsp::EqPhase::linear;
    const auto latency = designer->getLatency (phase);

    dsp::GridCurve response {};
    const auto flat = ! designTone (match, settings, phase, *designer, taps, response, target);

    // Nothing to do is a plain delay: the signal comes out as it went in, bit for bit.
    auto kernel = flat ? dsp::ConvolverKernel::delay (designer->getLength(), latency)
                       : builder.build (taps.data(), designer->getLength(), latency);

    if (direct)
    {
        auto* node = new Handoff::Node { std::move (kernel) };
        held[0] = node;
        convolver.setKernel (node->value.get());
    }
    else
    {
        handoff.give (std::move (kernel));
    }

    const auto modeChanged = anythingDesigned && settings.lowLatency != designed.lowLatency;
    designed = settings;
    anythingDesigned = true;

    if (modeChanged && ! direct && onLatencyModeChange != nullptr)
        onLatencyModeChange();

    const juce::ScopedLock sl (viewLock);
    view.matched = target.valid;
    view.active = ! flat;
    view.target = target.db;
    view.applied = response;
    view.offsetDb = target.offsetDb;
    view.referenceName = match.valid ? match.referenceName : juce::String();
    ++view.revision;
}

//==============================================================================
void ToneMatch::handBackRetired() noexcept
{
    while (const auto* kernel = convolver.takeRetired())
        for (size_t i = 0; i < held.size(); ++i)
            if (held[i] != nullptr && held[i]->value.get() == kernel)
                returning[i] = true;

    for (size_t i = 0; i < held.size(); ++i)
    {
        if (returning[i] && handoff.handBack (held[i]))
        {
            held[i] = nullptr;
            returning[i] = false;
        }
    }
}

void ToneMatch::takeKernel() noexcept
{
    if (convolver.isFading())
        return;

    handBackRetired();
    const auto slot = std::find (held.begin(), held.end(), nullptr);

    if (slot == held.end())
        return;     // nowhere to keep another yet

    auto* node = handoff.take();

    if (node == nullptr)
        return;

    *slot = node;

    // Before any audio has run there is nothing to fade from.
    if (started)
        convolver.fadeTo (node->value.get(), fadeSamples);
    else
        convolver.setKernel (node->value.get());

    handBackRetired();
}

void ToneMatch::beginBlock() noexcept
{
    takeKernel();
    begun = true;
}

void ToneMatch::process (float* left, float* right, int numSamples, bool bypass) noexcept
{
    if (! begun)
        takeKernel();

    begun = false;

    const auto capacity = static_cast<int> (dry[0].size());
    const auto goal = bypass ? 1.0f : 0.0f;
    const auto step = 1.0f / static_cast<float> (fadeSamples);

    if (locked)
    {
        // The plug-in was locked until now: what was heard was my late signal, and the FIR has no
        // record of it. That goes on until the FIR has one again; then the EQ fades in.
        locked = false;
        bypassMix = 1.0f;
        unheard = convolver.getKernelLength();
    }
    else if (! started)
    {
        bypassMix = goal;
    }

    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (numSamples - done, unheard > 0 ? std::min (capacity, unheard) : capacity);
        auto* l = left + done;
        auto* r = right + done;
        const auto* dryLeft = dry[0].data();
        const auto* dryRight = dry[1].data();

        convolver.process (l, r, dry[0].data(), dry[1].data(), count);

        if (unheard > 0 || juce::exactlyEqual (bypassMix, goal))
        {
            if (unheard > 0 || bypass)
            {
                std::copy (dryLeft, dryLeft + count, l);
                std::copy (dryRight, dryRight + count, r);
            }
        }
        else
        {
            for (int i = 0; i < count; ++i)
            {
                bypassMix = bypass ? std::min (1.0f, bypassMix + step) : std::max (0.0f, bypassMix - step);
                l[i] += bypassMix * (dryLeft[i] - l[i]);
                r[i] += bypassMix * (dryRight[i] - r[i]);
            }
        }

        unheard = std::max (0, unheard - count);
        done += count;
    }

    started = true;
    handBackRetired();
}

void ToneMatch::processLocked (float* left, float* right, int numSamples) noexcept
{
    begun = false;
    locked = true;
    convolver.processDelayOnly (left, right, numSamples);
    handBackRetired();
}

bool ToneMatch::runsLowLatency() const noexcept
{
    // (Without a FIR nothing has been prepared, and the mode is the one a plug-in starts in.)
    return (convolver.getKernel() != nullptr || convolver.isFading()) && convolver.getNewestLatency() == 0;
}

void ToneMatch::reset() noexcept
{
    convolver.reset();
    handBackRetired();
    started = false;
    begun = false;
    locked = false;
    unheard = 0;
}

} // namespace proref::engine
