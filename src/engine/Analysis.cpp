#include "Analysis.h"

namespace proref::engine
{

void SpectrumHistory::prepare (int seconds, int framesPerSecond)
{
    sums.assign (static_cast<size_t> (seconds), dsp::GridSpectrum {});
    frames.assign (static_cast<size_t> (seconds), 0);
    framesPerSlot = std::max (1, framesPerSecond);
    index = 0;
}

void SpectrumHistory::clear() noexcept
{
    for (auto& sum : sums)
        sum.fill (0.0f);

    std::fill (frames.begin(), frames.end(), 0);
    index = 0;
}

void SpectrumHistory::add (const dsp::GridSpectrum& frame) noexcept
{
    if (sums.empty())
        return;

    if (frames[static_cast<size_t> (index)] >= framesPerSlot)
    {
        // This second is full: on to the next, which replaces the oldest.
        index = (index + 1) % static_cast<int> (sums.size());
        sums[static_cast<size_t> (index)].fill (0.0f);
        frames[static_cast<size_t> (index)] = 0;
    }

    auto& sum = sums[static_cast<size_t> (index)];

    for (int i = 0; i < dsp::gridPoints; ++i)
        sum[static_cast<size_t> (i)] += frame[static_cast<size_t> (i)];

    ++frames[static_cast<size_t> (index)];
}

int SpectrumHistory::mean (dsp::GridSpectrum& result, int seconds) const noexcept
{
    std::array<double, dsp::gridPoints> total {};
    int count = 0;
    const auto size = static_cast<int> (sums.size());

    for (int back = 0; back < std::min (seconds, size); ++back)
    {
        const auto slot = static_cast<size_t> ((index - back + size) % size);

        if (frames[slot] == 0)
            continue;

        count += frames[slot];

        for (int i = 0; i < dsp::gridPoints; ++i)
            total[static_cast<size_t> (i)] += sums[slot][static_cast<size_t> (i)];
    }

    for (int i = 0; i < dsp::gridPoints; ++i)
        result[static_cast<size_t> (i)] = count > 0 ? static_cast<float> (total[static_cast<size_t> (i)] / count) : 0.0f;

    return count;
}

//==============================================================================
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

        // The input is also kept as audio, and where the queue has dropped some of it the capture
        // has to be told exactly where: this queue keeps the two sides of a gap apart.
        inputTap.prepare (capacity, true);
        mineTap.prepare (capacity);
        referenceTap.prepare (capacity);
        phaseInTap.prepare (capacity);
        phaseOutTap.prepare (capacity);

        for (auto* tap : { &inputTap, &mineTap, &referenceTap, &phaseInTap, &phaseOutTap })
            tap->reset();

        scratchLeft.assign (8192, 0.0f);
        scratchRight.assign (8192, 0.0f);

        mineMeter.prepare (newSampleRate);
        referenceMeter.prepare (newSampleRate);

        // The widths are of my signal only: a reference's are in its saved profile.
        mineStereo.prepare (newSampleRate, true);
        referenceStereo.prepare (newSampleRate, false);
        arriving.prepare (newSampleRate, true);
        afterPhase.prepare (newSampleRate, true);
        mineCoherence.prepare (newSampleRate);
        referenceCoherence.prepare (newSampleRate);
        mineTrace.prepare (newSampleRate);
        referenceTrace.prepare (newSampleRate);
        inputFramer.prepare (newSampleRate);
        mineFramer.prepare (newSampleRate);

        const auto framesPerSecond = static_cast<int> (std::lround (newSampleRate / mineFramer.hopLength()));
        inputHistory.prepare (captureSeconds, framesPerSecond);
        mineHistory.prepare (longTermSeconds, framesPerSecond);
        raw.prepare (newSampleRate);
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

void Analysis::drainPhase (bool analyzer)
{
    // What is queued by now and no more: a bounce can bring more while this is measured, faster
    // than it is measured, and there would be no end to it.
    const auto chunk = static_cast<int> (scratchLeft.size());

    for (auto left = phaseOutTap.getQueued(); left > 0;)
    {
        // First what came out, then exactly as much of what went in: the audio thread queues them
        // the other way round, so that much is there.
        const auto count = phaseOutTap.pop (scratchLeft.data(), scratchRight.data(), std::min (chunk, left));
        left -= count;

        if (analyzer)
        {
            afterPhase.push (scratchLeft.data(), scratchRight.data(), count, true);
            mineCoherence.push (scratchLeft.data(), scratchRight.data(), count);
        }

        const auto arrived = phaseInTap.pop (scratchLeft.data(), scratchRight.data(), count);
        jassert (arrived == count);

        if (analyzer)
            arriving.push (scratchLeft.data(), scratchRight.data(), arrived, true);
    }
}

void Analysis::drain()
{
    // Numbers too small to be normal are nothing, here as on the audio thread. The taps hand
    // this thread the samples as they came, and a tail dying away ahead of the plug-in passes
    // through such numbers for seconds: left as they are, the meter, the framers and the trace
    // take ten to sixty times as long over them (a fifth of a core at 48 kHz and two fifths at
    // 192 kHz, for a thread that takes under 2 % with music). Here and not in run(), so that
    // whoever else calls this measures the same.
    const juce::ScopedNoDenormals noDenormals;
    const juce::ScopedLock sl (stateLock);

    if (sampleRate <= 0.0)
        return;

    const auto analyzer = analyzerActive.load (std::memory_order_acquire);

    if (analyzer != analyzerWasActive)
    {
        // The window has just opened, or closed: what is only measured for it starts from
        // nothing rather than from wherever it was left.
        mineTrace.reset();
        referenceTrace.reset();
        arriving.reset();
        afterPhase.reset();
        mineCoherence.reset();
        referenceCoherence.reset();
    }

    analyzerWasActive = analyzer;

    if (resetRequested.exchange (false, std::memory_order_acq_rel))
        mineMeter.resetIntegrated();

    if (referenceForgotten.exchange (false, std::memory_order_acq_rel))
        referenceCoherence.reset();

    const auto chunk = static_cast<int> (scratchLeft.size());
    const auto now = juce::Time::getMillisecondCounter();
    const auto elapsed = juce::jlimit (0.0, 0.5, (now - lastDrain) * 0.001);
    lastDrain = now;
    auto mineArrived = false;

    // The input: its long-term spectrum is the capture a match is made from, gathered whether
    // or not anyone is looking, and beside it the input itself, for the dynamics.
    inputTap.popAll (scratchLeft.data(), scratchRight.data(), chunk,
                     [this] (int count)
                     {
                         raw.write (scratchLeft.data(), scratchRight.data(), count);

                         inputFramer.process (scratchLeft.data(), scratchRight.data(), count, [this] (const dsp::GridSpectrum& frame, bool silent)
                         {
                             if (! silent)
                                 inputHistory.add (frame);
                         });
                     },
                     [this]
                     {
                         // The queue was full at some point (this thread was kept waiting for more
                         // than a second, or a bounce runs far faster than the music): samples are
                         // missing between what has just been written and what comes next. The
                         // queue says so at the gap itself, having let nothing in behind it: the
                         // capture has everything from before the gap by now, and nothing from
                         // after it, though the audio thread went on playing all the while.
                         raw.splice();
                     });

    for (;;)
    {
        const auto count = mineTap.pop (scratchLeft.data(), scratchRight.data(), chunk);

        if (count == 0)
            break;

        mineArrived = true;
        mineMeter.process (scratchLeft.data(), scratchRight.data(), count);

        // The widths take a band split of their own: only while a window is there to show them.
        mineStereo.push (scratchLeft.data(), scratchRight.data(), count, analyzer);

        if (analyzer)
            mineTrace.process (scratchLeft.data(), scratchRight.data(), count);

        // The long-term spectrum is gathered whether or not anyone is looking, so that it is
        // there the moment the window opens.
        mineFramer.process (scratchLeft.data(), scratchRight.data(), count, [this] (const dsp::GridSpectrum& frame, bool silent)
        {
            if (! silent)
                mineHistory.add (frame);
        });
    }

    drainPhase (analyzer);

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
            referenceStereo.reset();
            referenceTrace.reset();
            referenceCoherence.reset();
            referencePlaying = true;
        }

        lastReferenceAudio = now;
        referenceMeter.process (scratchLeft.data(), scratchRight.data(), count);
        referenceStereo.push (scratchLeft.data(), scratchRight.data(), count, false);

        if (analyzer)
        {
            referenceTrace.process (scratchLeft.data(), scratchRight.data(), count);
            referenceCoherence.push (scratchLeft.data(), scratchRight.data(), count);
        }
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
        meters.mineStereo = mineStereo.read();
        meters.arriving = arriving.read();
        meters.afterPhase = afterPhase.read();
        meters.referencePlaying = referencePlaying;

        if (referencePlaying)
        {
            meters.reference = referenceMeter.read();
            meters.referenceStereo = referenceStereo.read();
        }

        if (analyzer)
        {
            spectra.mineLive = mineTrace.trace();
            spectra.referenceLive = referenceTrace.trace();
            spectra.referencePlaying = referencePlaying;
            spectra.mineCoherence = mineCoherence.read();

            // (Forgotten while this was being measured: what was measured is not of what plays now.)
            if (referenceForgotten.load (std::memory_order_acquire))
                spectra.referenceCoherence = {};
            else
                spectra.referenceCoherence = referenceCoherence.read();

            const auto secondsOf = [this] (int frames) { return sampleRate > 0.0 ? frames * mineFramer.hopLength() / sampleRate : 0.0; };
            spectra.mineSeconds = secondsOf (mineHistory.mean (spectra.mineLongTerm, longTermSeconds));
            spectra.inputSeconds = secondsOf (inputHistory.mean (spectra.inputLongTerm, longTermSeconds));

            dsp::GridSpectrum whole {};
            spectra.captureSeconds = secondsOf (inputHistory.mean (whole, captureSeconds));
        }
    }
}

void Analysis::forgetReferenceCoherence()
{
    // The meter itself is left to whoever measures next. To wait for it here would hold the window
    // up for as long as a fast bounce keeps the queues filled.
    referenceForgotten.store (true, std::memory_order_release);

    const juce::ScopedLock sl (snapshotLock);
    spectra.referenceCoherence = {};
}

Capture Analysis::getCapture() const
{
    const juce::ScopedLock sl (stateLock);
    Capture capture;
    const auto frames = inputHistory.mean (capture.mean, captureSeconds);
    capture.seconds = sampleRate > 0.0 ? frames * inputFramer.hopLength() / sampleRate : 0.0;
    return capture;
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
