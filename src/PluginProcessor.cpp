#include "PluginProcessor.h"

#include "Parameters.h"
#include "reference/ReferenceLoader.h"
#include "ui/Editor.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace proref
{
namespace
{
    const juce::Identifier stateType { "ProRefState" };
    constexpr const char* stateVersionAttribute = "stateVersion";

    // The match, as it is saved: the two spectra it was made from.
    const juce::Identifier matchType { "Match" };
    constexpr const char* matchMine = "mine";
    constexpr const char* matchReference = "reference";
    constexpr const char* matchSeconds = "seconds";
    constexpr const char* matchName = "name";

    // The dynamics match, as it is saved: what it was matched to, and what the solver found.
    const juce::Identifier dynamicsType { "Dynamics" };
    constexpr const char* dynamicsReference = "reference";
    constexpr const char* dynamicsHash = "hash";
    constexpr const char* dynamicsRegionStart = "regionStart";
    constexpr const char* dynamicsRegionEnd = "regionEnd";
    constexpr const char* dynamicsSeconds = "seconds";
    constexpr const char* dynamicsPacked = "data";
    constexpr const char* dynamicsStereo = "stereo";            // the stereo match of the same press
    constexpr const char* dynamicsPhase = "phase";              // the Phase setting both were solved for: not there for none

    // What the parameter state keeps one of for each parameter.
    constexpr const char* parameterTag = "PARAM";

    juce::String spectrumToText (const dsp::GridSpectrum& spectrum)
    {
        return juce::MemoryBlock (spectrum.data(), sizeof (float) * spectrum.size()).toBase64Encoding();
    }

    /** False unless the text is a whole spectrum of finite, non-negative powers. */
    bool spectrumFromText (const juce::String& text, dsp::GridSpectrum& spectrum)
    {
        juce::MemoryBlock block;

        if (! block.fromBase64Encoding (text) || block.getSize() != sizeof (float) * spectrum.size())
            return false;

        std::memcpy (spectrum.data(), block.getData(), block.getSize());
        return std::all_of (spectrum.begin(), spectrum.end(), [] (float v) { return std::isfinite (v) && v >= 0.0f; });
    }

    /** Nothing that is not a number leaves the plug-in: silence in its place. What the chain
        works on it cleans by itself; what it only delays it hands on as it came.
    */
    void silenceWhatIsNoNumber (float* samples, int count) noexcept
    {
        for (int i = 0; i < count; ++i)
            if (! std::isfinite (samples[i]))
                samples[i] = 0.0f;
    }

    bool onMessageThread()
    {
        return juce::MessageManager::getInstanceWithoutCreating() != nullptr && juce::MessageManager::getInstance()->isThisTheMessageThread();
    }
}

Processor::Processor()
    : Processor (nullptr)
{
}

Processor::Processor (std::shared_ptr<licensing::Activation> activationToUse,
                      std::shared_ptr<update::UpdateChecker> updateCheckerToUse)
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      activation (std::move (activationToUse)),
      updateChecker (std::move (updateCheckerToUse)),
      state (*this, nullptr, stateType, params::createLayout()),
      tone ([this] { return readToneSettings(); }),
      dynamics (bands, analysis.getRawCapture(),
                [this]
                {
                    // The EQ as it is shown first, and then the match it was made from: if a
                    // new match comes in between the two, the number seen here is still the
                    // old EQ's, and the dynamics ask again when the new EQ is made.
                    const auto view = tone.getView();

                    engine::ToneState now;
                    now.match = tone.getMatch();
                    now.settings = readToneSettings();
                    now.applied = view.applied;
                    now.revision = view.revision;
                    return now;
                },
                [this]
                {
                    const auto slot = references.getDynamicsTake();

                    engine::ReferenceTake take;
                    take.slot = slot.slot;
                    take.loading = slot.status == reference::ReferenceLibrary::Status::loading;
                    take.name = slot.name;
                    take.hash = slot.hash;
                    take.region = slot.region;
                    take.audio = slot.audio;
                    take.dynamics = slot.dynamics;
                    take.stereo = slot.stereo;
                    return take;
                },
                [this] (const engine::ReferenceTake& take, const engine::ReferenceMeasures& measured)
                {
                    // (Dynamics that the slot kept already are not written again.)
                    if (measured.hasDynamics)
                        references.setDynamics (take.slot, take.hash, take.region, measured.dynamics);

                    references.setStereo (take.slot, take.hash, take.region, measured.stereo);
                })
{
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (state.getParameter (params::id::bypass));
    jassert (bypassParam != nullptr);

    listenB = state.getRawParameterValue (params::id::listenB);
    levelMatch = state.getRawParameterValue (params::id::levelMatch);
    referenceTrim = state.getRawParameterValue (params::id::referenceTrim);
    monitorMode = state.getRawParameterValue (params::id::monitor);
    playMode = state.getRawParameterValue (params::id::playMode);
    jassert (listenB != nullptr && levelMatch != nullptr && referenceTrim != nullptr && monitorMode != nullptr && playMode != nullptr);

    toneAmount = state.getRawParameterValue (params::id::toneAmount);
    toneSmooth = state.getRawParameterValue (params::id::toneSmooth);
    toneOn = state.getRawParameterValue (params::id::toneOn);
    toneLow = state.getRawParameterValue (params::id::toneLow);
    toneHigh = state.getRawParameterValue (params::id::toneHigh);
    latencyMode = state.getRawParameterValue (params::id::latencyMode);
    jassert (toneAmount != nullptr && toneSmooth != nullptr && toneOn != nullptr && toneLow != nullptr && toneHigh != nullptr && latencyMode != nullptr);

    dynamicsAmount = state.getRawParameterValue (params::id::dynamicsAmount);
    dynamicsOn = state.getRawParameterValue (params::id::dynamicsOn);
    jassert (dynamicsAmount != nullptr && dynamicsOn != nullptr);

    stereoAmount = state.getRawParameterValue (params::id::stereoAmount);
    stereoOn = state.getRawParameterValue (params::id::stereoOn);
    jassert (stereoAmount != nullptr && stereoOn != nullptr);

    phaseAmount = state.getRawParameterValue (params::id::phaseAmount);
    phaseOn = state.getRawParameterValue (params::id::phaseOn);
    jassert (phaseAmount != nullptr && phaseOn != nullptr);

    // The host is told of a new latency from the message thread, whichever thread saw the change.
    tone.onLatencyModeChange = [this] { triggerAsyncUpdate(); };

    // And of one that nobody saw change: the EQ's thread asks at every look whether the host
    // has been told a latency for the mode that stands.
    tone.onLook = [this] { checkLatencyMode(); };

    // And of dynamics that arrive a second after MATCH was pressed (or go, when the solve ends
    // without any): the session saves another thing from then on. Always by way of the message
    // thread's queue, never from inside the call that finished the solve: that may be the
    // host's own, asking for the state to save.
    dynamics.onDataChange = [this]
    {
        stateChangeToTell.store (true);
        triggerAsyncUpdate();
    };
}

Processor::~Processor()
{
    // The dynamics read the EQ and the references from their own thread: that one stops first.
    // The EQ's thread is the one that asks for the latency to be reported again.
    dynamics.shutdown();
    tone.shutdown();
    cancelPendingUpdate();
}

engine::ToneSettings Processor::readToneSettings() const noexcept
{
    engine::ToneSettings settings;
    settings.amount = toneAmount->load (std::memory_order_relaxed) * 0.01f;
    settings.smooth = juce::roundToInt (toneSmooth->load (std::memory_order_relaxed));
    settings.lowHz = toneLow->load (std::memory_order_relaxed);
    settings.highHz = toneHigh->load (std::memory_order_relaxed);
    settings.on = toneOn->load (std::memory_order_relaxed) > 0.5f;
    settings.lowLatency = juce::roundToInt (latencyMode->load (std::memory_order_relaxed)) == 1;
    return settings;
}

engine::BandControls Processor::readBandControls() const noexcept
{
    engine::BandControls controls;
    controls.dynamicsAmount = dynamicsAmount->load (std::memory_order_relaxed) * 0.01f;
    controls.dynamicsOn = dynamicsOn->load (std::memory_order_relaxed) > 0.5f;

    // A Stereo Amount or key that holds no number is no setting to go by: the stereo match is
    // then off, whatever the other of the two says.
    const auto amount = stereoAmount->load (std::memory_order_relaxed);
    const auto key = stereoOn->load (std::memory_order_relaxed);
    const auto numbers = std::isfinite (amount) && std::isfinite (key);
    controls.stereoAmount = numbers ? amount * 0.01f : 0.0f;
    controls.stereoOn = numbers && key > 0.5f;
    return controls;
}

engine::PhaseControls Processor::readPhaseControls() const noexcept
{
    // As the Stereo Amount and key: one of the two that holds no number is no setting to go by.
    const auto amount = phaseAmount->load (std::memory_order_relaxed);
    const auto key = phaseOn->load (std::memory_order_relaxed);
    const auto numbers = std::isfinite (amount) && std::isfinite (key);

    engine::PhaseControls controls;
    controls.amount = numbers ? amount * 0.01f : 0.0f;
    controls.on = numbers && key > 0.5f;
    return controls;
}

float Processor::getPhaseSetting() const noexcept
{
    const auto controls = readPhaseControls();
    return engine::DynamicsMatch::phaseAsKept (controls.on ? 100.0f * controls.amount : 0.0f);
}

int Processor::latencyFor (double sampleRate, bool lowLatency) noexcept
{
    // The phase repair, the EQ and the band split after it, each as late as the latency mode
    // makes it.
    return engine::PhaseStage::latencyFor (sampleRate, lowLatency)
         + engine::ToneMatch::latencyFor (sampleRate, lowLatency)
         + engine::BandEngine::latencyFor (sampleRate, lowLatency);
}

void Processor::updateLatency()
{
    // One thread at a time: a host may be preparing on a thread of its own while the message
    // thread reports a latency mode that changed, and the host's wrapper keeps the latency in
    // a plain number. Whoever finds the other at it does not wait (the other may be in the
    // middle of telling the host, and a host may hold up a thread there for as long as it
    // likes), and does not come back by itself either: it leaves word, and the one who was
    // at it sends for the message thread once, when it has let go. (The message thread sent
    // for itself once, found the other still at it, and sent for itself again, round and
    // round without a pause: a host that kept its thread there for a second had its message
    // thread do nothing else for that second.)
    latencyOwed.store (true);       // before the try: whoever holds the lock sees it on letting go

    {
        const juce::ScopedTryLock sl (latencyLock);

        if (! sl.isLocked())
            return;

        // What is read from here on is newer than everything that has been asked for so far.
        // In one step for the EQ's thread, which looks at both: nothing is owed any more, and
        // this is the mode the host is told a latency for.
        auto rate = 0.0;
        auto lowLatency = false;

        {
            const juce::ScopedLock told (toldLock);
            latencyOwed.store (false);
            rate = preparedRate.load();
            lowLatency = readToneSettings().lowLatency;

            if (rate > 0.0)
                modeTold = lowLatency ? 1 : 0;
        }

        if (rate > 0.0)
            setLatencySamples (latencyFor (rate, lowLatency));
    }

    // Somebody came by meanwhile and went away again: the message thread reports once more,
    // with the lock free, for the rate and the mode as they stand then.
    if (latencyOwed.load())
        triggerAsyncUpdate();
}

void Processor::checkLatencyMode()
{
    // The EQ's thread, at every look (and whoever does its look for it). It asks for the
    // latency to be reported when the mode is not the one it last made its filter for, and
    // that misses two things. A mode that goes to the other value and back between two looks
    // (automation, a control surface), with the message thread coming by in between for
    // something else: the host is told the latency of that moment, the EQ's thread finds the
    // mode it has its filter for, and the host kept the other mode's latency for good (told
    // 0 samples at 96 kHz with the plug-in 24574 late). And a mode that changes in a prepare
    // between the host being told and the EQ being prepared, which the EQ takes in without
    // its thread seeing a change. So the look asks this as well: has the host been told a
    // latency for the mode that stands? If not, and nothing is owed already, it leaves word
    // as anyone who comes by does, and sends for the message thread. Once: with word left
    // the looks that follow send nothing, however long a host keeps a thread in the middle
    // of being told, and whoever is at it sends for the message thread when it lets go.
    auto ask = false;

    {
        const juce::ScopedLock told (toldLock);

        if (preparedRate.load() > 0.0 && ! latencyOwed.load() && modeTold != (readToneSettings().lowLatency ? 1 : 0))
        {
            latencyOwed.store (true);
            ask = true;
        }
    }

    if (ask)
        triggerAsyncUpdate();
}

void Processor::handleAsyncUpdate()
{
    updateLatency();

    if (stateChangeToTell.exchange (false))
        updateHostDisplay (juce::AudioProcessor::ChangeDetails().withNonParameterStateChanged (true));
}

void Processor::noteStateChange()
{
    if (onMessageThread())
    {
        updateHostDisplay (juce::AudioProcessor::ChangeDetails().withNonParameterStateChanged (true));
        return;
    }

    stateChangeToTell.store (true);
    triggerAsyncUpdate();
}

Processor::MatchOutcome Processor::matchNow()
{
    const auto slot = references.getSlot (references.getActive());

    if (! slot.profile.valid)
        return MatchOutcome::needsReference;

    const auto capture = analysis.getCapture();

    if (capture.seconds < minimumCaptureSeconds)
        return MatchOutcome::needsAudio;

    engine::MatchData data;
    data.valid = true;
    data.mine = capture.mean;
    data.reference = slot.profile.mean;
    data.mineSeconds = capture.seconds;
    data.referenceName = slot.name;

    {
        const juce::ScopedLock sl (matchLock);
        tone.setMatch (data);
        tone.update();

        // The dynamics, from my mix itself as it was captured and through the EQ just made. They
        // need more of it than the EQ does: with less, the EQ is matched alone, and the dynamics
        // say what they are waiting for.
        if (analysis.getRawCapture().getSeconds() >= engine::DynamicsMatch::minimumSeconds)
            dynamics.startMatch (slot.name, slot.hash, slot.region, getPhaseSetting());
        else
            dynamics.cannotMatch (engine::DynamicsView::Note::needsMyMix, slot.hash, slot.region);
    }

    // The session saves another match from here on. (The dynamics that follow say so again
    // when they arrive: see onDataChange.)
    noteStateChange();
    return MatchOutcome::matched;
}

void Processor::clearMatch()
{
    auto hadOne = false;

    {
        const juce::ScopedLock sl (matchLock);
        hadOne = tone.getMatch().valid || dynamics.getData().valid;
        tone.clearMatch();
        tone.update();
        dynamics.clearMatch();
        dynamics.update();
    }

    if (hadOne)
        noteStateChange();
}

bool Processor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Stereo only: every matching feature compares two channels.
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void Processor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // How late the plug-in is depends only on the latency mode, never on what is bypassed or
    // matched (docs/BUILD_PLAN.md, 1.7).
    preparedRate.store (sampleRate);
    updateLatency();

    chunkSize = juce::jlimit (64, 8192, samplesPerBlock);
    referenceBuffer.setSize (2, chunkSize, false, true, false);

    player.prepare (sampleRate);
    monitor.prepare (sampleRate);
    analysis.prepare (sampleRate);
    phase.prepare (sampleRate, samplesPerBlock);
    tone.prepare (sampleRate, samplesPerBlock);
    bands.prepare (sampleRate, samplesPerBlock);

    // The bands have given up their program: the dynamics make it again, for the EQ as it is,
    // before the first block.
    dynamics.prepare (sampleRate);
    dynamics.update();

    references.setSessionRate (sampleRate);     // reads the active reference again if the rate is new

    // The latency was reported at the top, and the EQ has been prepared since, for the latency
    // mode as it was by then: a mode that changed in between is no change that its thread
    // will see. On the message thread it is reported once more here, and is right when this
    // returns (an offline bounce may follow at once, before the message loop has a turn).
    // A host may also prepare on a thread of its own. Whatever latency has been set meanwhile
    // from anywhere else, for the rate from before: the message thread reports once more,
    // for the rate and the mode that stand.
    if (onMessageThread())
        updateLatency();
    else
        triggerAsyncUpdate();
}

void Processor::releaseResources() {}

void Processor::reset()
{
    phase.reset();
    tone.reset();
    bands.reset();
}

void Processor::render (juce::AudioBuffer<float>& buffer, bool forceBypass) noexcept
{
    juce::ScopedNoDenormals noDenormals;

    // Only channels the host gave no input for are silenced.
    for (auto channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear (channel, 0, buffer.getNumSamples());

    const auto numSamples = buffer.getNumSamples();

    if (numSamples == 0 || buffer.getNumChannels() < 2 || referenceBuffer.getNumSamples() == 0)
        return;

    auto* left = buffer.getWritePointer (0);
    auto* right = buffer.getWritePointer (1);

    // Locked, the output is the input, bit for bit and as late as the plug-in always is, and
    // nothing else happens. (The EQ still takes a filter that waits for it: the latency mode
    // comes with it, and the host is told of a new latency whether the plug-in is locked or not.)
    if (isLocked())
    {
        tone.beginBlock();
        phase.processLocked (left, right, numSamples, tone.runsLowLatency());
        tone.processLocked (left, right, numSamples);
        bands.processLocked (left, right, numSamples, tone.runsLowLatency());
        silenceWhatIsNoNumber (left, numSamples);
        silenceWhatIsNoNumber (right, numSamples);
        return;
    }

    const auto bypassed = forceBypass || bypassParam->get();

    // My signal as it arrives is what a match is made from.
    analysis.pushInput (left, right, numSamples);

    // In a bounce nothing may lag behind: the EQ for the controls as they are is made now, and
    // so are the dynamics for that EQ (and a match that MATCH has only just asked for).
    if (isNonRealtime())
    {
        tone.update();
        dynamics.update();
    }

    // The chain. Bypassed, it puts out my signal as it came, equally late. The phase repair and
    // the bands follow the latency mode the EQ is really in, which changes on a sample of its
    // own choosing and not when the parameter does. The repair comes before the EQ, so the EQ
    // takes the filter that waits for it before either of them is asked for the mode.
    tone.beginBlock();
    const auto lowLatency = tone.runsLowLatency();
    phase.process (left, right, numSamples, lowLatency, bypassed, readPhaseControls());

    // What the repair did, for the window: what went in beside what came out. (A block longer
    // than the host announced has no such pair.)
    if (phase.dryLeft() != nullptr)
        analysis.pushPhase (phase.dryLeft(), phase.dryRight(), left, right, numSamples);

    tone.process (left, right, numSamples, bypassed);
    bands.process (left, right, numSamples, lowLatency, bypassed, readBandControls());
    silenceWhatIsNoNumber (left, numSamples);
    silenceWhatIsNoNumber (right, numSamples);

    // A, my signal as it leaves, is measured whichever side is heard.
    analysis.pushMine (left, right, numSamples);

    // B is for listening: a bypassed plug-in, or one the host is bouncing, puts out A alone.
    const auto listening = ! bypassed && ! isNonRealtime();
    const auto referenceReady = player.beginBlock();
    const auto wantB = listening && referenceReady && listenB->load (std::memory_order_relaxed) > 0.5f;
    const auto mode = listening ? static_cast<engine::MonitorMode> (juce::roundToInt (monitorMode->load (std::memory_order_relaxed)))
                                : engine::MonitorMode::stereo;

    player.setMode (static_cast<reference::PlayMode> (juce::roundToInt (playMode->load (std::memory_order_relaxed))));

    // The level match: the reference is brought to my loudness over the last half minute, in
    // tenths of a decibel. Until both are known it stays where it was.
    const auto mine = analysis.getMineRecentLoudness();
    const auto theirs = references.getActiveLoudness();
    const auto known = std::isfinite (mine) && std::isfinite (theirs);

    if (known)
        matchGainDb.store (juce::jlimit (-params::range::matchLimit, params::range::matchLimit, std::round ((mine - theirs) * 10.0f) / 10.0f),
                           std::memory_order_relaxed);

    matchKnown.store (known, std::memory_order_relaxed);

    const auto gainDb = referenceTrim->load (std::memory_order_relaxed)
                      + (levelMatch->load (std::memory_order_relaxed) > 0.5f ? matchGainDb.load (std::memory_order_relaxed) : 0.0f);

    reference::ReferencePlayer::Transport transport;

    if (auto* head = getPlayHead())
    {
        if (const auto info = head->getPosition())
        {
            if (const auto time = info->getTimeInSamples())
            {
                transport.known = true;
                transport.playing = info->getIsPlaying();

                // What leaves the plug-in now entered it a latency ago: the reference follows
                // the song as it is heard, not as it arrives.
                transport.timeInSamples = *time - getLatencySamples();
            }
        }
    }

    auto* referenceLeft = referenceBuffer.getWritePointer (0);
    auto* referenceRight = referenceBuffer.getWritePointer (1);

    for (int start = 0; start < numSamples; start += chunkSize)
    {
        const auto count = std::min (chunkSize, numSamples - start);
        const auto rendered = player.render (referenceLeft, referenceRight, count, monitor.isReferenceAudible (wantB), transport);

        // The reference is measured as it is in its file, before the match gain.
        if (rendered)
            analysis.pushReference (referenceLeft, referenceRight, count);

        monitor.process (left + start, right + start, rendered ? referenceLeft : nullptr, rendered ? referenceRight : nullptr,
                         count, wantB, gainDb, mode);

        if (transport.playing)
            transport.timeInSamples += count;
    }
}

void Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    render (buffer, false);
}

void Processor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    render (buffer, true);
}

juce::AudioProcessorEditor* Processor::createEditor()
{
    return new Editor (*this, activation, updateChecker);
}

void Processor::getStateInformation (juce::MemoryBlock& destData)
{
    // MATCH was pressed and its dynamics are still being solved: the EQ is the new reference's
    // already, and the dynamics held are the old one's or none. What is saved is what was
    // pressed, so the solve is waited for, but no longer than a host's message thread may be
    // kept (saveWaitMs): a solve of a minute of my mix, the stereo match with it, was measured
    // at 1.3 s at 48 kHz, 2.5 s at 96 kHz and 5 s at 192 kHz, with the Phase key on at 1.6, 3.1
    // and 6.7 s, and takes longer on a busy machine or where the reference is still to be
    // measured. Past that the EQ is saved alone, and the host is told again when the answer is
    // there (onDataChange), as after any press. A bounce waits for the whole solve in any case,
    // and so does a save made during one. (A solve whose reference is still being read from its
    // file is not waited for: nobody knows how long that takes. See getDataForState.)
    if (dynamics.getView().solving)
    {
        if (isNonRealtime())
            dynamics.update();
        else
            dynamics.waitForAnswer (saveWaitMs);
    }

    if (const auto xml = state.copyState().createXml())
    {
        xml->setAttribute (stateVersionAttribute, stateVersion);

        // The references: which file is in each slot, its region, and how that region measures.
        if (auto referencesXml = references.toState().createXml())
            xml->addChildElement (referencesXml.release());

        // The two halves of the match, as one press of MATCH left them.
        engine::MatchData match;
        engine::DynamicsData solved;

        {
            const juce::ScopedLock sl (matchLock);
            match = tone.getMatch();
            solved = dynamics.getDataForState();
        }

        // The match: the two spectra the EQ is made from.
        if (match.valid)
        {
            auto* matchXml = xml->createNewChildElement (matchType);
            matchXml->setAttribute (matchMine, spectrumToText (match.mine));
            matchXml->setAttribute (matchReference, spectrumToText (match.reference));
            matchXml->setAttribute (matchSeconds, match.mineSeconds);
            matchXml->setAttribute (matchName, match.referenceName);
        }

        // The dynamics match: what the solver found, as the audio thread plays it.
        if (solved.valid)
        {
            auto* dynamicsXml = xml->createNewChildElement (dynamicsType);
            dynamicsXml->setAttribute (dynamicsReference, solved.referenceName);
            dynamicsXml->setAttribute (dynamicsHash, solved.referenceHash);
            dynamicsXml->setAttribute (dynamicsRegionStart, solved.region.start);
            dynamicsXml->setAttribute (dynamicsRegionEnd, solved.region.end);
            dynamicsXml->setAttribute (dynamicsSeconds, solved.mineSeconds);
            dynamicsXml->setAttribute (dynamicsPacked, engine::DynamicsMatch::pack (solved));

            // The stereo match of the same press, under a name of its own. Also where all it
            // holds is the note that says why there is none: a session opened again says so still.
            if (const auto stereo = engine::DynamicsMatch::packStereo (solved.stereo); stereo.isNotEmpty())
                dynamicsXml->setAttribute (dynamicsStereo, stereo);

            // Nothing is written for a match made with Phase off: such a session reads as one
            // that was saved before there was a phase repair, and means the same.
            if (solved.phasePercent < 0.0f || solved.phasePercent > 0.0f)
                dynamicsXml->setAttribute (dynamicsPhase, engine::DynamicsMatch::phaseToText (solved.phasePercent));
        }

        copyXmlToBinary (*xml, destData);
    }
}

void Processor::setStateInformation (const void* data, int sizeInBytes)
{
    if (const auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        if (! xml->hasTagName (state.state.getType()))
            return;

        // A damaged state must not plant a NaN in a parameter, where it would be shown to
        // the host and saved again. A parameter without a value loads at its default.
        for (auto* child : xml->getChildIterator())
            if (child->hasAttribute ("value") && ! std::isfinite (child->getDoubleAttribute ("value")))
                child->removeAttribute ("value");

        // The references are the library's, not parameters: they are taken out before the rest
        // goes to the parameter state. A state without any (the shell's) clears them.
        juce::ValueTree referencesTree;

        if (auto* referencesXml = xml->getChildByName (reference::ReferenceLibrary::stateType.toString()))
        {
            referencesTree = juce::ValueTree::fromXml (*referencesXml);
            xml->removeChildElement (referencesXml, true);
        }

        // The match is the EQ module's. A state without one, or with a damaged one, has none.
        engine::MatchData match;

        if (auto* matchXml = xml->getChildByName (matchType))
        {
            match.valid = spectrumFromText (matchXml->getStringAttribute (matchMine), match.mine)
                       && spectrumFromText (matchXml->getStringAttribute (matchReference), match.reference);
            const auto seconds = matchXml->getDoubleAttribute (matchSeconds);
            match.mineSeconds = std::isfinite (seconds) ? juce::jlimit (0.0, 3600.0, seconds) : 0.0;
            match.referenceName = matchXml->getStringAttribute (matchName).substring (0, 200);
            xml->removeChildElement (matchXml, true);
        }

        // The dynamics match is the dynamics module's. A state without one (every session saved
        // before there were dynamics), or with one that is damaged in any way, has none.
        engine::DynamicsData solved;

        if (auto* dynamicsXml = xml->getChildByName (dynamicsType))
        {
            const auto finite = [dynamicsXml] (const char* name, double highest)
            {
                const auto value = dynamicsXml->getDoubleAttribute (name);
                return std::isfinite (value) ? juce::jlimit (0.0, highest, value) : 0.0;
            };

            solved = engine::DynamicsMatch::unpack (dynamicsXml->getStringAttribute (dynamicsPacked));
            solved.referenceName = dynamicsXml->getStringAttribute (dynamicsReference).substring (0, 256);
            solved.referenceHash = dynamicsXml->getStringAttribute (dynamicsHash).substring (0, 64);
            solved.region = { finite (dynamicsRegionStart, reference::maximumReferenceSeconds), finite (dynamicsRegionEnd, reference::maximumReferenceSeconds) };
            solved.mineSeconds = finite (dynamicsSeconds, 3600.0);

            // The stereo match is read only beside dynamics that are whole: the window's
            // "matched" and CLEAR MATCH go by the dynamics. One that is damaged is none, and
            // costs nothing else. A session saved before there was a stereo match has none.
            if (solved.valid)
                solved.stereo = engine::DynamicsMatch::unpackStereo (dynamicsXml->getStringAttribute (dynamicsStereo));

            // One that is there and cannot be read costs nothing of the match: only what it was
            // made for is then not known.
            if (dynamicsXml->hasAttribute (dynamicsPhase))
                solved.phasePercent = engine::DynamicsMatch::phaseFromText (dynamicsXml->getStringAttribute (dynamicsPhase));

            xml->removeChildElement (dynamicsXml, true);
        }

        // Whatever else the state holds is not this build's to keep: what a later build saved
        // would be carried along half understood, and saved again as if it still held. Only
        // the parameters go on. (The tag to the letter: hasTagName() takes "param" for it.)
        for (auto* child = xml->getFirstChildElement(); child != nullptr;)
        {
            auto* next = child->getNextElement();

            if (child->getTagName() != parameterTag)
                xml->removeChildElement (child, true);

            child = next;
        }

        // A state saved before a parameter existed does not mention it, and a parameter that
        // is not mentioned would stay wherever it happens to be. Give it an entry without a
        // value, so that it loads at its default as well.
        for (auto* parameter : getParameters())
            if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
                if (xml->getChildByAttribute ("id", withId->paramID) == nullptr)
                    xml->createNewChildElement (parameterTag)->setAttribute ("id", withId->paramID);

        references.fromState (referencesTree);
        state.replaceState (juce::ValueTree::fromXml (*xml));

        // The EQ for what was restored is made before this returns, and the host is told if the
        // latency mode came out different. The dynamics' program is made for that EQ, and a
        // solve that was running is for a session that is no longer the one here.
        {
            const juce::ScopedLock sl (matchLock);
            tone.setMatch (match.valid ? match : engine::MatchData {});
            tone.update();
            dynamics.setData (solved);
            dynamics.update();
        }

        // A solve that ended a moment ago may still have had the host to tell that the session
        // had changed. That was the session before this one: the host has just put another in
        // its place itself, and a project that was only opened has no changes to save.
        stateChangeToTell.store (false);

        if (onMessageThread())
            updateLatency();
        else
            triggerAsyncUpdate();
    }
}

} // namespace proref

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    // Every instance in the process shares the update check (once a day, from an open editor; never
    // under pluginval) and, when the build needs one, the activation: locked until this computer is activated.
   #if PROREF_REQUIRE_ACTIVATION
    return new proref::Processor (proref::licensing::Activation::getShared(), proref::update::UpdateChecker::getShared());
   #else
    return new proref::Processor (nullptr, proref::update::UpdateChecker::getShared());
   #endif
}
