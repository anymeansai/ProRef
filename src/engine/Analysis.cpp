#include "Analysis.h"

namespace proref::engine
{

Analysis::Analysis()
    : juce::Thread ("ProRef analysis")
{
    // Before any audio: nothing on the traces.
    spectra.mineLive.fill (dsp::LiveTrace::floorDb);
    spectra.referenceLive.fill (dsp::LiveTrace::floorDb);
}

Analysis::~Analysis()
{
    signalThreadShouldExit();
    notify();
    stopThread (5000);
}

void Analysis::prepare (double newSampleRate)
{
    {
        const juce::ScopedLock sl (stateLock);

        sampleRate = newSampleRate;

        // Room for a second and a half: the thread comes round every few milliseconds.
        const auto capacity = static_cast<int> (newSampleRate * 1.5);
        mineTap.prepare (capacity);
        referenceTap.prepare (capacity);
        mineTap.reset();
        referenceTap.reset();
        scratchLeft.assign (8192, 0.0f);
        scratchRight.assign (8192, 0.0f);

        mineMeter.prepare (newSampleRate);
        referenceMeter.prepare (newSampleRate);
        mineTrace.prepare (newSampleRate);
        referenceTrace.prepare (newSampleRate);
        mineFramer.prepare (newSampleRate);

        framesPerSlot = std::max (1, static_cast<int> (std::lround (newSampleRate / mineFramer.hopLength())));

        for (auto& slot : slotSums)
            slot.fill (0.0f);

        slotFrames.fill (0);
        slotIndex = 0;
        referencePlaying = false;
        lastDrain = juce::Time::getMillisecondCounter();
    }

    {
        const juce::ScopedLock sl (snapshotLock);
        meters = {};
        spectra = {};
        spectra.mineLive.fill (dsp::LiveTrace::floorDb);
        spectra.referenceLive.fill (dsp::LiveTrace::floorDb);
    }

    mineRecent.store (-std::numeric_limits<float>::infinity());

    if (! isThreadRunning())
        startThread (juce::Thread::Priority::normal);
}

void Analysis::run()
{
    while (! threadShouldExit())
    {
        drain();
        wait (12);
    }
}

void Analysis::drain()
{
    const juce::ScopedLock sl (stateLock);

    if (sampleRate <= 0.0)
        return;

    const auto analyzer = analyzerActive.load (std::memory_order_acquire);

    if (analyzer && ! analyzerWasActive)
    {
        // The window has just opened: the traces start from nothing rather than from wherever
        // they were left.
        mineTrace.reset();
        referenceTrace.reset();
    }

    analyzerWasActive = analyzer;

    if (resetRequested.exchange (false, std::memory_order_acq_rel))
        mineMeter.resetIntegrated();

    const auto chunk = static_cast<int> (scratchLeft.size());
    const auto now = juce::Time::getMillisecondCounter();
    const auto elapsed = juce::jlimit (0.0, 0.5, (now - lastDrain) * 0.001);
    lastDrain = now;
    auto mineArrived = false;

    for (;;)
    {
        const auto count = mineTap.pop (scratchLeft.data(), scratchRight.data(), chunk);

        if (count == 0)
            break;

        mineArrived = true;
        mineMeter.process (scratchLeft.data(), scratchRight.data(), count);

        if (analyzer)
            mineTrace.process (scratchLeft.data(), scratchRight.data(), count);

        // The long-term spectrum is gathered whether or not anyone is looking, so that it is
        // there the moment the window opens.
        mineFramer.process (scratchLeft.data(), scratchRight.data(), count, [this] (const dsp::GridSpectrum& frame, bool silent)
        {
            if (silent)
                return;

            if (slotFrames[static_cast<size_t> (slotIndex)] >= framesPerSlot)
            {
                // This second is full: on to the next, which replaces the oldest.
                slotIndex = (slotIndex + 1) % longTermSeconds;
                slotSums[static_cast<size_t> (slotIndex)].fill (0.0f);
                slotFrames[static_cast<size_t> (slotIndex)] = 0;
            }

            auto& sum = slotSums[static_cast<size_t> (slotIndex)];

            for (int i = 0; i < dsp::gridPoints; ++i)
                sum[static_cast<size_t> (i)] += frame[static_cast<size_t> (i)];

            ++slotFrames[static_cast<size_t> (slotIndex)];
        });
    }

    // With no audio arriving (the host has stopped calling) the trace falls away by itself.
    if (analyzer && ! mineArrived)
        mineTrace.decay (elapsed);

    for (;;)
    {
        const auto count = referenceTap.pop (scratchLeft.data(), scratchRight.data(), chunk);

        if (count == 0)
            break;

        if (! referencePlaying)
        {
            // It has just started (again): its readings start afresh.
            referenceMeter.reset();
            referenceTrace.reset();
            referencePlaying = true;
        }

        lastReferenceAudio = now;
        referenceMeter.process (scratchLeft.data(), scratchRight.data(), count);

        if (analyzer)
            referenceTrace.process (scratchLeft.data(), scratchRight.data(), count);
    }

    if (referencePlaying && now - lastReferenceAudio > 250)
        referencePlaying = false;

    if (analyzer && ! referencePlaying)
        referenceTrace.decay (elapsed);

    const auto mine = mineMeter.read();
    mineRecent.store (std::isfinite (mine.recent) ? static_cast<float> (mine.recent) : -std::numeric_limits<float>::infinity(), std::memory_order_release);

    {
        const juce::ScopedLock snapshot (snapshotLock);
        meters.mine = mine;
        meters.referencePlaying = referencePlaying;

        if (referencePlaying)
            meters.reference = referenceMeter.read();

        if (analyzer)
        {
            spectra.mineLive = mineTrace.trace();
            spectra.referenceLive = referenceTrace.trace();
            spectra.referencePlaying = referencePlaying;

            std::array<double, dsp::gridPoints> sum {};
            int frames = 0;

            for (int s = 0; s < longTermSeconds; ++s)
            {
                if (slotFrames[static_cast<size_t> (s)] == 0)
                    continue;

                frames += slotFrames[static_cast<size_t> (s)];

                for (int i = 0; i < dsp::gridPoints; ++i)
                    sum[static_cast<size_t> (i)] += slotSums[static_cast<size_t> (s)][static_cast<size_t> (i)];
            }

            for (int i = 0; i < dsp::gridPoints; ++i)
                spectra.mineLongTerm[static_cast<size_t> (i)] = frames > 0 ? static_cast<float> (sum[static_cast<size_t> (i)] / frames) : 0.0f;

            spectra.mineSeconds = sampleRate > 0.0 ? frames * mineFramer.hopLength() / sampleRate : 0.0;
        }
    }
}

MeterSnapshot Analysis::getMeters() const
{
    const juce::ScopedLock sl (snapshotLock);
    return meters;
}

SpectrumSnapshot Analysis::getSpectra() const
{
    const juce::ScopedLock sl (snapshotLock);
    return spectra;
}

} // namespace proref::engine
