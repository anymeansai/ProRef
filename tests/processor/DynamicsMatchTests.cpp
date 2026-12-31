// The dynamics match, as a host drives the plug-in: MATCH makes each band of my mix move in level
// the way the reference's does and leaves it as loud as it was, in both latency modes; nothing
// happens before a match, at an Amount of nothing or with the power off; nothing clicks; the
// plug-in is as late as its latency mode says and no later; and the match is saved with the
// session, with everything that can go wrong with a reference or a saved state on the way
// (docs/BUILD_PLAN.md, 2.7, 5.4).
//
// Nothing here waits a set time for the module's thread: MATCH is followed by update(), which
// does the same work on the calling thread (or waits for the thread's identical result), and the
// few tests that need the thread itself ask until it has got there.

#include "Allocations.h"
#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "dsp/Measure.h"
#include "dsp/PhaseLab.h"
#include "dsp/Signals.h"
#include "activation/Support.h"
#include "processor/PlugIn.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "engine/DynamicsMatch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using namespace proref;
using namespace plugin;
using dsp::BandLayout;
using engine::DynamicsData;
using engine::DynamicsMatch;
using engine::DynamicsView;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int numBands = BandLayout::numBands;
    constexpr int late = 12286;             // Mastering at 48 kHz: the phase repair's 6144, the EQ's 4095 and the band split's 2047

    using Bands = std::array<signals::Stereo, numBands>;
    using BandLevels = std::array<dynamic::Levels, numBands>;

    double meanSquare (const signals::Stereo& s)
    {
        double sum = 0.0;

        for (size_t n = 0; n < s.left.size(); ++n)
            sum += static_cast<double> (s.left[n]) * static_cast<double> (s.left[n]) + static_cast<double> (s.right[n]) * static_cast<double> (s.right[n]);

        return sum / static_cast<double> (std::max<size_t> (1, s.left.size()));
    }

    signals::Stereo part (const signals::Stereo& s, int from, int count)
    {
        signals::Stereo p;
        p.left.assign (s.left.begin() + from, s.left.begin() + from + count);
        p.right.assign (s.right.begin() + from, s.right.begin() + from + count);
        return p;
    }

    signals::Stereo joined (const signals::Stereo& a, const signals::Stereo& b)
    {
        auto s = a;
        s.left.insert (s.left.end(), b.left.begin(), b.left.end());
        s.right.insert (s.right.end(), b.right.begin(), b.right.end());
        return s;
    }

    signals::Stereo silence (int count)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (count), 0.0f);
        s.right.assign (static_cast<size_t> (count), 0.0f);
        return s;
    }

    //==============================================================================
    /** The plan's test (5.4): 40 s of a mix that moves, and for a reference the same through a
        known 3:1 compressor that is as fast, band by band, as the plug-in's own gain computer.
        Made once, with what the tests measure of it.
    */
    struct Material
    {
        Material()
            : mine (dynamic::dynamicProgram (40.0, 11)),
              mineBands (dynamic::maskBands (mine, rate)),
              reference (dynamic::knownCompressor (mineBands, 3.0)),
              mineLevels (dynamic::bandLevels (mineBands, rate)),
              referenceLevels (dynamic::bandLevels (reference, rate))
        {
            for (size_t b = 0; b < mineBands.size(); ++b)
                minePower[b] = meanSquare (mineBands[b]);

            // Only the levels and the powers are needed again: the bands themselves are 60 MB.
            for (auto& band : mineBands)
                band = {};
        }

        signals::Stereo mine;
        Bands mineBands;
        signals::Stereo reference;
        BandLevels mineLevels, referenceLevels;
        std::array<double, numBands> minePower {};
    };

    const Material& material()
    {
        static const Material made;
        return made;
    }

    /** The same reference through a known EQ as well (4 dB more bass, 3.5 dB less at 1.5 kHz, 5 dB
        more top): for the tests in which the EQ match has something to do before the bands.
    */
    struct ToneMaterial
    {
        ToneMaterial()
            : reference (measure::KnownEq (rate).apply (material().reference)),
              referenceLevels (dynamic::bandLevels (reference, rate))
        {
        }

        signals::Stereo reference;
        BandLevels referenceLevels;
    };

    const ToneMaterial& toneMaterial()
    {
        static const ToneMaterial made;
        return made;
    }

    //==============================================================================
    /** The signal through the plug-in in blocks of one size, with what is queued for the
        measuring taken after every block: what is captured of my mix then does not depend on how
        busy this machine is.
    */
    signals::Stereo heard (Processor& p, const signals::Stereo& input, int blockSize = 512)
    {
        auto buffer = toBuffer (input);
        juce::MidiBuffer midi;

        for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
        {
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (blockSize, buffer.getNumSamples() - start));
            p.processBlock (block, midi);
            p.getAnalysis().drain();
        }

        return toStereo (buffer);
    }

    /** Plays the signal and gives what the plug-in made of it, in step with it: as much later as
        the plug-in is late, with silence sent in after it to bring out the end.
    */
    signals::Stereo heardInStep (Processor& p, const signals::Stereo& input, int blockSize = 512)
    {
        const auto latency = p.getLatencySamples();
        return part (heard (p, joined (input, silence (latency)), blockSize), latency, input.size());
    }

    /** What the plug-in's two threads would do within a few milliseconds, done now. */
    void settle (Processor& p)
    {
        p.getTone().update();
        p.getDynamics().update();
    }

    juce::MemoryBlock saved (Processor& p)
    {
        juce::MemoryBlock state;
        p.getStateInformation (state);
        return state;
    }

    std::unique_ptr<juce::XmlElement> xmlOf (const juce::MemoryBlock& state)
    {
        return juce::AudioProcessor::getXmlFromBinary (state.getData(), static_cast<int> (state.getSize()));
    }

    juce::MemoryBlock stateOf (const juce::XmlElement& xml)
    {
        juce::MemoryBlock state;
        juce::AudioProcessor::copyXmlToBinary (xml, state);
        return state;
    }

    /** The saved session's part that is the dynamics match, or nullptr. */
    juce::XmlElement* dynamicsIn (juce::XmlElement& xml)        { return xml.getChildByName ("Dynamics"); }

    /** Takes out of a saved session what its references' levels were measured to do: as a
        session saved before there were dynamics has them, or one whose file was never read here.
    */
    void forgetReferenceDynamics (juce::XmlElement& xml)
    {
        if (auto* references = xml.getChildByName ("References"))
            for (auto* slot : references->getChildWithTagNameIterator ("Slot"))
                for (const auto* property : { "dynamics", "dynamicsStart", "dynamicsEnd" })
                    slot->removeAttribute (property);
    }

    //==============================================================================
    /** A plug-in at 48 kHz with a reference in its first slot, as a session has it. The EQ match
        is switched off unless a test says otherwise: these tests are the dynamics'.
    */
    struct Session
    {
        explicit Session (const signals::Stereo& reference, bool lowLatency = false, bool toneOn = false)
            : file (temp.file ("reference.wav"))
        {
            CHECK (files::write (file, reference, rate));
            start (lowLatency, toneOn);
        }

        /** With a reference that is a file already. */
        Session (const juce::File& referenceFile, bool lowLatency, bool toneOn)
            : file (referenceFile)
        {
            start (lowLatency, toneOn);
        }

        signals::Stereo play (const signals::Stereo& input, int blockSize = 512)        { return heard (processor, input, blockSize); }
        signals::Stereo playInStep (const signals::Stereo& input, int blockSize = 512)  { return heardInStep (processor, input, blockSize); }

        /** MATCH, and everything that follows from it, finished before this returns. */
        void match()
        {
            CHECK (processor.matchNow() == Processor::MatchOutcome::matched);
            settle (processor);
        }

        /** Another reference, in the second slot, which is then the active one. */
        juce::File addSecond (const signals::Stereo& reference)
        {
            const auto second = temp.file ("second.wav");
            CHECK (files::write (second, reference, rate));
            processor.getReferences().load (1, second);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
            return second;
        }

        files::TempFolder temp;
        juce::File file;
        Processor processor;

    private:
        void start (bool lowLatency, bool toneOn)
        {
            // (The stereo match is switched off as well: these sessions are the dynamics', and
            // the tests of the stereo match switch it on themselves.)
            setParameter (processor, params::id::toneOn, toneOn ? 1.0f : 0.0f);
            setParameter (processor, params::id::stereoOn, 0.0f);
            setParameter (processor, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            processor.setPlayConfigDetails (2, 2, rate, 512);
            processor.prepareToPlay (rate, 512);
            processor.getReferences().load (0, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }
    };

    /** A session that has been matched with the plan's material (Mastering, the dynamics at an
        Amount of 100 %), as it is saved: for the tests that need a plug-in with a match in it,
        not the making of one. Its reference's file stays where it is for as long as the tests run.
    */
    struct Matched
    {
        Matched (const signals::Stereo& reference, bool toneOn)
            : file (temp.file ("reference.wav"))
        {
            CHECK (files::write (file, reference, rate));

            Session session (file, false, toneOn);
            setParameter (session.processor, params::id::dynamicsAmount, 100.0f);
            session.play (material().mine);
            session.match();
            data = session.processor.getDynamics().getData();
            state = saved (session.processor);
            CHECK (data.valid);
        }

        files::TempFolder temp;
        juce::File file;
        juce::MemoryBlock state;
        DynamicsData data;
    };

    /** With the EQ match switched off, and with it on at its opening Amount of 50 %. */
    const Matched& matched()
    {
        static const Matched made (material().reference, false);
        return made;
    }

    const Matched& toneMatched()
    {
        static const Matched made (toneMaterial().reference, true);
        return made;
    }

    /** A plug-in with a saved session in it, restored before prepareToPlay as hosts do, and ready to play. */
    std::unique_ptr<Processor> restored (const juce::MemoryBlock& state, bool lowLatency = false)
    {
        auto p = std::make_unique<Processor>();
        p->setStateInformation (state.getData(), static_cast<int> (state.getSize()));
        setParameter (*p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        p->setPlayConfigDetails (2, 2, rate, 512);
        p->prepareToPlay (rate, 512);
        CHECK (p->getReferences().waitUntilLoaded (30000));
        return p;
    }

    /** Plays on, a block at a time, until the solver has read my mix as MATCH held it still and
        has let go of it: from then on the capture grows again, and the solving itself is under
        way on the module's thread. False if that has not come about within twenty seconds.
        (Nothing here waits a set time for that thread: it asks until the thread has got there.)
    */
    bool playUntilTheSolverHasReadMyMix (Processor& p, const signals::Stereo& source)
    {
        const auto held = p.getAnalysis().getRawCapture().getSeconds();
        const auto deadline = juce::Time::getMillisecondCounter() + 20000u;

        for (int start = 0; juce::Time::getMillisecondCounter() < deadline; start = (start + 512) % (source.size() - 512))
        {
            heard (p, part (source, start, 512));

            if (p.getAnalysis().getRawCapture().getSeconds() > held)
                return true;
        }

        return false;
    }

    /** The end of my mix, played before a measurement: the gain computers then stand where they
        stand in a mix that has been playing, as they do when MATCH is pressed.
    */
    void warm (Processor& p)
    {
        const auto& mine = material().mine;
        heard (p, part (mine, mine.size() - 5 * 48000, 5 * 48000));
    }

    //==============================================================================
    /** How far each band of a signal is from a reference's spread of levels, in dB, against how
        far another signal's bands are; and how much louder each band is than that signal's.
    */
    struct Heard
    {
        /** Against my mix as it is. */
        Heard (const signals::Stereo& output, const Material& m)
            : Heard (output, m.referenceLevels, m.mineLevels, m.minePower)
        {
        }

        /** Against another signal (my mix through the EQ alone, say). */
        Heard (const signals::Stereo& output, const BandLevels& referenceLevels, const signals::Stereo& other)
            : Heard (output, referenceLevels, dynamic::bandLevels (other, rate), powersOf (other))
        {
        }

        Heard (const signals::Stereo& output, const BandLevels& referenceLevels, const BandLevels& otherLevels, const std::array<double, numBands>& otherPower)
        {
            const auto bands = dynamic::maskBands (output, rate);

            for (size_t b = 0; b < bands.size(); ++b)
            {
                distance[b] = dynamic::distance (dynamic::levelsOf (bands[b], rate), referenceLevels[b]);
                before[b] = dynamic::distance (otherLevels[b], referenceLevels[b]);
                louderDb[b] = 10.0 * std::log10 (meanSquare (bands[b]) / otherPower[b]);
            }
        }

        static std::array<double, numBands> powersOf (const signals::Stereo& signal)
        {
            const auto bands = dynamic::maskBands (signal, rate);
            std::array<double, numBands> powers {};

            for (size_t b = 0; b < bands.size(); ++b)
                powers[b] = meanSquare (bands[b]);

            return powers;
        }

        /** By how much of the way to the reference the band has come, 0 to 1. */
        double fall (size_t band) const     { return 1.0 - distance[band] / before[band]; }

        double loudest() const
        {
            double worst = 0.0;

            for (const auto db : louderDb)
                worst = std::max (worst, std::abs (db));

            return worst;
        }

        std::array<double, numBands> distance {}, before {}, louderDb {};
    };

    /** The capture as it lies in the plug-in now: what a press of MATCH would be solved from. */
    signals::Stereo capturedBy (Processor& p)
    {
        auto& capture = p.getAnalysis().getRawCapture();
        const auto hold = capture.freeze();
        auto s = silence (static_cast<int> (hold.count));

        for (std::int64_t offset = 0; offset < hold.count;)
        {
            const auto count = static_cast<int> (std::min<std::int64_t> (engine::CaptureBuffer::maxRead, hold.count - offset));
            CHECK (capture.read (hold, offset, s.left.data() + offset, s.right.data() + offset, count));
            offset += count;
        }

        capture.release (hold);
        return s;
    }

    /** True if two programs are the same to the bit. */
    bool sameProgram (const dsp::BandProgram& a, const dsp::BandProgram& b)
    {
        return std::memcmp (a.curve.data(), b.curve.data(), sizeof (float) * a.curve.size()) == 0
            && std::memcmp (a.makeUp.data(), b.makeUp.data(), sizeof (a.makeUp)) == 0
            && std::memcmp (&a.exponent, &b.exponent, sizeof (float)) == 0
            && std::memcmp (a.anchorDb.data(), b.anchorDb.data(), sizeof (float) * a.anchorDb.size()) == 0;
    }

    /** True if two numbers are the same number. (A zero has a sign that is not kept in a saved
        match, and is not heard: both zeros are zero.)
    */
    bool sameNumber (float a, float b)
    {
        return std::isfinite (a) && std::isfinite (b) && ! (a < b) && ! (b < a);
    }

    /** True if two programs are the same in every number: the solver's own against the one kept. */
    bool sameNumbers (const dsp::BandProgram& a, const dsp::BandProgram& b)
    {
        auto same = sameNumber (a.exponent, b.exponent);

        for (size_t i = 0; i < a.curve.size(); ++i)
            same = same && sameNumber (a.curve[i], b.curve[i]);

        for (size_t m = 0; m < a.makeUp.size(); ++m)
        {
            same = same && sameNumber (a.anchorDb[m], b.anchorDb[m]);

            for (size_t k = 0; k < a.makeUp[m].size(); ++k)
                same = same && sameNumber (a.makeUp[m][k], b.makeUp[m][k]);
        }

        return same;
    }

    /** True if two matches are the same in everything that is saved of them. */
    bool sameData (const DynamicsData& a, const DynamicsData& b)
    {
        auto same = a.valid == b.valid && a.eqShift == b.eqShift;

        for (size_t i = 0; i < a.bands.size(); ++i)
            same = same && sameProgram (a.bands[i].program, b.bands[i].program) && a.bands[i].thin == b.bands[i].thin
                && std::memcmp (&a.bands[i].distanceBefore, &b.bands[i].distanceBefore, sizeof (float)) == 0
                && std::memcmp (&a.bands[i].distanceAfter, &b.bands[i].distanceAfter, sizeof (float)) == 0
                && std::memcmp (&a.bands[i].seconds, &b.bands[i].seconds, sizeof (float)) == 0;

        return same;
    }

    using Note = DynamicsView::Note;
}

//==============================================================================
PROREF_TEST (dynamicsMatchMakesMyLevelsMoveLikeTheReference)
{
    // Plan 5.4 (a), on the plug-in itself: the reference is a file in a slot, my mix is played
    // through the plug-in and captured by it, MATCH is pressed, and what is measured is what
    // then leaves the plug-in.
    const auto& m = material();
    Session session (m.reference);
    auto& p = session.processor;
    setParameter (p, params::id::dynamicsAmount, 100.0f);

    session.play (m.mine);
    session.match();

    const auto view = p.getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none);
    CHECK (view.referenceName == "reference");

    // What the solver itself makes of the same audio, number for number: my mix as the plug-in
    // captured it and the reference as the plug-in holds it in memory. What plays is what was
    // solved, with nothing lost or added on the way through the module.
    {
        const juce::ScopedNoDenormals noDenormals;
        const auto captured = capturedBy (p);
        CHECK (captured.size() == m.mine.size() / 960 * 960);

        const auto audio = p.getReferences().getActiveAudio();
        CHECK (audio != nullptr);

        if (audio != nullptr)
        {
            const auto range = audio->samplesOf (p.getReferences().getSlot (0).region);
            signals::Stereo held;
            held.left.assign (audio->getChannel (0) + range.first, audio->getChannel (0) + range.second);
            held.right.assign (audio->getChannel (1) + range.first, audio->getChannel (1) + range.second);

            const auto expected = dsp::solveDynamics (dynamic::seriesOf (captured, dsp::SeriesWriter::Split::fir),
                                                      dynamic::seriesOf (captured, dsp::SeriesWriter::Split::tree),
                                                      dsp::measureReference (dynamic::seriesOf (held, dsp::SeriesWriter::Split::fir)), nullptr);
            const auto data = p.getDynamics().getData();
            CHECK (expected.valid && data.valid);

            for (size_t b = 0; b < data.bands.size(); ++b)
            {
                CHECK_MSG (sameNumbers (data.bands[b].program, expected.bands[b].program), "band " << b + 1 << ": the program that plays is not the one the solver gives");
                CHECK (! data.bands[b].thin);
                CHECK_NEAR (data.bands[b].distanceBefore, expected.bands[b].distanceBefore, 0.0);
                CHECK_NEAR (data.bands[b].distanceAfter, expected.bands[b].distanceAfter, 0.0);
                CHECK (data.eqShift[b][0] == 0 && data.eqShift[b][1] == 0);
            }
        }
    }

    const Heard out (session.playInStep (m.mine), m);

    for (size_t b = 0; b < numBands; ++b)
    {
        CHECK_MSG (out.fall (b) >= 0.80, "band " << b + 1 << ": the distance falls from " << out.before[b] << " to " << out.distance[b] << " dB, "
                                             << 100.0 * out.fall (b) << " % (limit 80)");
        std::printf ("    band %d: distance %.2f -> %.2f dB (%.1f %%), loudness %+.3f dB\n", static_cast<int> (b) + 1, out.before[b], out.distance[b],
                     100.0 * out.fall (b), out.louderDb[b]);
    }
}

PROREF_TEST (dynamicsMatchKeepsEachBandsLoudness)
{
    // Plan 5.4 (b): matched or not, each band is as loud as it was, at any Amount. 45 % lies
    // between two of the Amounts that the make-up was worked out for.
    const auto& m = material();
    const auto p = restored (matched().state);
    warm (*p);

    for (const auto amount : { 100.0f, 40.0f, 45.0f, 5.0f })
    {
        setParameter (*p, params::id::dynamicsAmount, amount);
        const Heard out (heardInStep (*p, m.mine), m);

        for (size_t b = 0; b < numBands; ++b)
            CHECK_MSG (std::abs (out.louderDb[b]) <= 0.2, "Amount " << amount << " %, band " << b + 1 << " comes out " << out.louderDb[b] << " dB louder (limit 0.2)");

        std::printf ("    Amount %3.0f %%: the bands come out %+.3f %+.3f %+.3f %+.3f dB louder (limit 0.2); the distance falls %.1f to %.1f %%\n",
                     static_cast<double> (amount), out.louderDb[0], out.louderDb[1], out.louderDb[2], out.louderDb[3],
                     100.0 * std::min ({ out.fall (0), out.fall (1), out.fall (2), out.fall (3) }),
                     100.0 * std::max ({ out.fall (0), out.fall (1), out.fall (2), out.fall (3) }));
    }
}

PROREF_TEST (bandsWithInstrumentsAcrossACrossoverStayWithinADecibel)
{
    // Each band's own gain leaves that band as loud as it was (the test above: its low note and
    // its noise lie on either side of 120 Hz, in a band each). Music is not that tidy: a kick
    // and a bass line lie across that crossover, the bands on either side of it each hold a
    // part of them, and each part gets its own band's gain. What then comes out measures a
    // little off band by band, however right each band's own gain is. How far is held here, at
    // the knob's top and where it opens, in both modes (docs/BUILD_PLAN.md, known limit 5).
    struct Bound { float amount; bool lowLatency; double limit; };
    const auto mine = dynamic::kickAndBass (40.0, 11);
    const auto before = Heard::powersOf (mine);

    Session session (dynamic::knownCompressor (mine, 3.0));
    auto& p = session.processor;
    session.play (mine);
    session.match();

    const auto data = p.getDynamics().getData();
    CHECK (p.getDynamics().getView().matched && data.valid);

    for (size_t b = 0; b < data.bands.size(); ++b)
        CHECK_MSG (! data.bands[b].thin && data.bands[b].distanceBefore > 1.0, "band " << b + 1 << " was given nothing to do");

    for (const auto bound : { Bound { 100.0f, false, 1.0 }, Bound { 40.0f, false, 0.4 }, Bound { 100.0f, true, 1.0 }, Bound { 40.0f, true, 0.4 } })
    {
        setParameter (p, params::id::latencyMode, bound.lowLatency ? 1.0f : 0.0f);
        setParameter (p, params::id::dynamicsAmount, bound.amount);
        settle (p);
        p.prepareToPlay (rate, 512);
        heard (p, part (mine, mine.size() - 5 * 48000, 5 * 48000));

        const auto after = Heard::powersOf (heardInStep (p, mine));
        std::array<double, numBands> louderDb {};

        for (size_t b = 0; b < numBands; ++b)
        {
            louderDb[b] = 10.0 * std::log10 (after[b] / before[b]);
            CHECK_MSG (std::abs (louderDb[b]) <= bound.limit, (bound.lowLatency ? "Low latency" : "Mastering") << ", Amount " << bound.amount << " %, band " << b + 1
                                                                << " comes out " << louderDb[b] << " dB louder (limit " << bound.limit << ")");
        }

        std::printf ("    %s, Amount %3.0f %%: with a kick and a bass across 120 Hz the bands come out %+.3f %+.3f %+.3f %+.3f dB louder (limit %.1f)\n",
                     bound.lowLatency ? "Low latency" : "Mastering  ", static_cast<double> (bound.amount), louderDb[0], louderDb[1], louderDb[2], louderDb[3], bound.limit);
    }
}

PROREF_TEST (aLevelChangeAfterMatchMovesEachBandAsTheReadmeSays)
{
    // Each band's curve is tied to the level my mix had when MATCH was pressed, and the README
    // tells the customer what a change of level ahead of the plug-in then does, with the knob
    // where it opens: my mix matched to itself through a 2:1 compressor, 3 dB more into the
    // plug-in is about 0.4 dB less out of every band, and 3 dB less is about 0.5 dB more. (The
    // README said 0.6 dB less once. That is the curve's slope alone, 40 % of half of 3 dB, and
    // holds for a band's middle levels only: the curve ends at the loudest levels my mix had
    // and runs level from there, so the loud moments, which carry most of a band's power, are
    // turned down by less than that once they are louder still.)
    struct Change { double inDb, leastDb, mostDb; };
    const auto& mine = material().mine;

    Session session (dynamic::knownCompressor (mine, 2.0));
    auto& p = session.processor;
    setParameter (p, params::id::dynamicsAmount, 40.0f);
    session.play (mine);
    session.match();

    const auto data = p.getDynamics().getData();
    CHECK (p.getDynamics().getView().matched && data.valid);

    for (size_t b = 0; b < data.bands.size(); ++b)
        CHECK_MSG (! data.bands[b].thin && data.bands[b].distanceBefore > 1.0, "band " << b + 1 << " was given nothing to do");

    for (const auto change : { Change { 0.0, -0.05, 0.05 }, Change { 3.0, -0.5, -0.25 }, Change { -3.0, 0.4, 0.65 } })
    {
        auto input = mine;
        signals::scale (input, signals::dbToGain (change.inDb));
        const auto before = Heard::powersOf (input);

        p.prepareToPlay (rate, 512);
        heard (p, part (input, input.size() - 5 * 48000, 5 * 48000));

        const auto after = Heard::powersOf (heardInStep (p, input));
        std::array<double, numBands> louderDb {};

        for (size_t b = 0; b < numBands; ++b)
        {
            louderDb[b] = 10.0 * std::log10 (after[b] / before[b]);
            CHECK_MSG (louderDb[b] >= change.leastDb && louderDb[b] <= change.mostDb, change.inDb << " dB more into the plug-in, band " << b + 1 << " comes out "
                                                                                          << louderDb[b] << " dB louder than it went in (" << change.leastDb << " to "
                                                                                          << change.mostDb << " allowed)");
        }

        std::printf ("    %+.0f dB into the plug-in after MATCH, knob at 40 %%: the bands come out %+.3f %+.3f %+.3f %+.3f dB against what went in (%+.2f to %+.2f allowed)\n",
                     change.inDb, louderDb[0], louderDb[1], louderDb[2], louderDb[3], change.leastDb, change.mostDb);
    }
}

PROREF_TEST (lowLatencyDynamicsDoTheSameJob)
{
    // The same in Low latency, where the bands are the tree's: MATCH pressed in that mode, and
    // the output not late at all.
    const auto& m = material();
    Session session (m.reference, true);
    auto& p = session.processor;
    CHECK (p.getLatencySamples() == 0);
    setParameter (p, params::id::dynamicsAmount, 100.0f);

    session.play (m.mine);
    session.match();
    CHECK (p.getDynamics().getView().matched);

    // The match is the same one that Mastering makes of this audio: it does not depend on the mode.
    CHECK (sameData (p.getDynamics().getData(), matched().data));

    for (const auto amount : { 100.0f, 40.0f })
    {
        setParameter (p, params::id::dynamicsAmount, amount);
        const Heard out (session.playInStep (m.mine), m);

        for (size_t b = 0; b < numBands; ++b)
        {
            if (amount > 99.0f)
                CHECK_MSG (out.fall (b) >= 0.80, "band " << b + 1 << ": the distance falls from " << out.before[b] << " to " << out.distance[b] << " dB, "
                                                     << 100.0 * out.fall (b) << " % (limit 80)");

            CHECK_MSG (std::abs (out.louderDb[b]) <= 0.2, "Amount " << amount << " %, band " << b + 1 << " comes out " << out.louderDb[b] << " dB louder (limit 0.2)");
        }

        std::printf ("    Amount %3.0f %%: the distance falls %.1f %.1f %.1f %.1f %%; the bands come out %+.3f %+.3f %+.3f %+.3f dB louder\n",
                     static_cast<double> (amount), 100.0 * out.fall (0), 100.0 * out.fall (1), 100.0 * out.fall (2), 100.0 * out.fall (3),
                     out.louderDb[0], out.louderDb[1], out.louderDb[2], out.louderDb[3]);
    }
}

PROREF_TEST (dynamicsAmountDefaultsToFortyAndNothingHappensBeforeAMatch)
{
    // The controls as a session opens: an Amount of 40 %, and the power on.
    {
        Processor fresh;
        auto* amount = fresh.getState().getParameter (params::id::dynamicsAmount);
        auto* power = fresh.getState().getParameter (params::id::dynamicsOn);
        CHECK (amount != nullptr && power != nullptr);

        if (amount != nullptr && power != nullptr)
        {
            CHECK_NEAR (fresh.getState().getRawParameterValue (params::id::dynamicsAmount)->load(), 40.0, 0.0);
            CHECK_NEAR (amount->convertFrom0to1 (amount->getDefaultValue()), 40.0, 1.0e-4);
            CHECK (amount->getText (amount->getValue(), 16) == "40");
            CHECK (amount->getLabel() == "%");
            CHECK (amount->getName (64) == "Dynamics amount");
            CHECK_NEAR (fresh.getState().getRawParameterValue (params::id::dynamicsOn)->load(), 1.0, 0.0);
            CHECK (power->getName (64) == "Dynamics");
        }
    }

    // With a reference loaded and measured, my mix playing, every control where it opens, and
    // MATCH not pressed: what leaves is what came in, bit for bit, as late as the mode says.
    const auto& m = material();
    const auto input = joined (part (m.mine, 0, 3 * 48000), awkwardNoise (48000, 5, false));

    for (const auto lowLatency : { false, true })
    {
        Session session (m.reference, lowLatency);
        auto& p = session.processor;
        CHECK (p.getDynamics().measureReference());
        CHECK (p.getLatencySamples() == (lowLatency ? 0 : late));

        const auto out = session.play (input);
        CHECK_MSG (sameBits (out, lowLatency ? input : delayedBy (input, late)), (lowLatency ? "Low latency" : "Mastering"));

        const auto view = p.getDynamics().getView();
        CHECK (! view.matched && ! view.solving && view.note == Note::none && view.noteSerial == 0);
        CHECK (! p.getDynamics().getData().valid);

        for (const auto gain : p.getBands().getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);
    }
}

PROREF_TEST (dynamicsAmountOfNothingAndPowerOffAreExactlyMyMix)
{
    struct Off { float amount; float power; const char* name; };
    const std::array<Off, 2> ways { Off { 0.0f, 1.0f, "an Amount of nothing" }, Off { 100.0f, 0.0f, "the power off" } };

    // Mastering: my mix, bit for bit, from the first sample (the zeros that are minus zero and
    // the numbers too small to be normal among it).
    {
        const auto p = restored (matched().state);
        const auto input = awkwardNoise (96000, 7, false);

        for (const auto& way : ways)
        {
            setParameter (*p, params::id::dynamicsAmount, way.amount);
            setParameter (*p, params::id::dynamicsOn, way.power);
            p->prepareToPlay (rate, 512);
            CHECK (p->getDynamics().getView().matched);
            CHECK_MSG (sameBits (heard (*p, input), delayedBy (input, late)), "Mastering, " << way.name);
        }

        // And the match does something as soon as both are up again.
        setParameter (*p, params::id::dynamicsAmount, 100.0f);
        setParameter (*p, params::id::dynamicsOn, 1.0f);
        p->prepareToPlay (rate, 512);
        CHECK (! sameBits (heard (*p, input), delayedBy (input, late)));
    }

    // Low latency: the bands of the tree add up to my mix with its phase turned, so it is not
    // my mix bit for bit. It is my mix in level: twenty sines from 30 Hz to 16 kHz, each as
    // loud as it went in.
    {
        const auto p = restored (matched().state, true);
        std::array<int, 20> hz {};
        auto input = silence (4 * 48000);

        for (size_t k = 0; k < hz.size(); ++k)
        {
            // Whole hertz: a second then holds whole periods of every one of them.
            hz[k] = static_cast<int> (std::lround (30.0 * std::pow (16000.0 / 30.0, static_cast<double> (k) / static_cast<double> (hz.size() - 1))));
            const auto sine = signals::sine (rate, hz[k], -32.0, 4.0, 0.37 * static_cast<double> (k));

            for (size_t n = 0; n < input.left.size(); ++n)
            {
                input.left[n] += sine.left[n];
                input.right[n] += sine.right[n];
            }
        }

        for (const auto& way : ways)
        {
            setParameter (*p, params::id::dynamicsAmount, way.amount);
            setParameter (*p, params::id::dynamicsOn, way.power);
            p->prepareToPlay (rate, 512);
            const auto out = heard (*p, input);
            double worst = 0.0;

            for (const auto frequency : hz)
            {
                const auto change = partialAt (out.left, frequency, 3 * 48000, 48000).peakDb() - partialAt (input.left, frequency, 3 * 48000, 48000).peakDb();
                worst = std::max (worst, std::abs (change));
                CHECK_MSG (std::abs (change) <= 0.05, "Low latency, " << way.name << ": " << frequency << " Hz comes out " << change << " dB louder (limit 0.05)");
            }

            std::printf ("    Low latency, %s: twenty sines from 30 Hz to 16 kHz come out within %.4f dB of what went in (limit 0.05)\n", way.name, worst);
        }
    }
}

PROREF_TEST (lowLatencyPowerKeyDoesNotHollowTheBass)
{
    // With a real match in Low latency: the power key takes the gains to nothing and leaves the
    // bands playing, so that near a crossover the sound is never crossed with itself turned in
    // phase. On the way from one level to the other, no 5 ms are more than 1 dB under the lower.
    constexpr int window = 240, every = 9600;

    const auto p = restored (matched().state, true);
    setParameter (*p, params::id::dynamicsAmount, 100.0f);

    for (const auto hz : { 100.0, 790.0 })
    {
        setParameter (*p, params::id::dynamicsOn, 1.0f);
        p->prepareToPlay (rate, 512);

        const auto input = signals::sine (rate, hz, -12.0, 6.0);
        auto out = heard (*p, part (input, 0, 4 * 48000));
        double deepest = 0.0, furthestApart = 0.0;
        auto on = true;

        for (int press = 0; press < 10; ++press)
        {
            on = ! on;
            setParameter (*p, params::id::dynamicsOn, on ? 1.0f : 0.0f);
            const auto from = out.size();
            out = joined (out, heard (*p, part (input, from, every)));

            // The level just before the press and at the end of the 200 ms after it, and the
            // quietest 5 ms anywhere between the two.
            const auto before = rmsDb (out.left, from - window, window);
            const auto after = rmsDb (out.left, from + every - window, window);
            furthestApart = std::max (furthestApart, std::abs (after - before));

            for (int start = from - window; start + window <= from + every; start += 24)
                deepest = std::max (deepest, std::min (before, after) - rmsDb (out.left, start, window));
        }

        CHECK_MSG (deepest <= 1.0, hz << " Hz: the level falls " << deepest << " dB under the lower of the two when the key is pressed (limit 1)");

        // The key is doing something: the match turns a steady note that loud well down.
        CHECK_MSG (furthestApart > 1.0, hz << " Hz: on and off are " << furthestApart << " dB apart");
        std::printf ("    %3.0f Hz, power key ten times: the deepest 5 ms is %.3f dB under the lower level (limit 1); on and off are %.1f dB apart\n",
                     hz, deepest, furthestApart);
    }
}

PROREF_TEST (dynamicsAmountScalesTheWholeSolution)
{
    // The Amount is how much of the match: at 0 nothing, at 100 all of it, and at 40 each
    // band's gain moves 0.4 times as far as it does at 100.
    const auto& m = material();
    const auto p = restored (matched().state);
    std::array<std::array<double, numBands>, 3> distance {}, range {};
    const std::array<float, 3> amounts { 0.0f, 40.0f, 100.0f };

    for (size_t a = 0; a < amounts.size(); ++a)
    {
        setParameter (*p, params::id::dynamicsAmount, amounts[a]);
        p->prepareToPlay (rate, 512);
        warm (*p);

        // My mix, with the gains read as the window reads them, once a block.
        auto buffer = toBuffer (joined (m.mine, silence (late)));
        juce::MidiBuffer midi;
        std::array<float, numBands> lowest {}, highest {};
        lowest.fill (100.0f);
        highest.fill (-100.0f);

        for (int start = 0; start < buffer.getNumSamples(); start += 512)
        {
            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (512, buffer.getNumSamples() - start));
            p->processBlock (block, midi);
            p->getAnalysis().drain();
            const auto gains = p->getBands().getGainsDb();

            for (size_t b = 0; b < gains.size(); ++b)
            {
                lowest[b] = std::min (lowest[b], gains[b]);
                highest[b] = std::max (highest[b], gains[b]);
            }
        }

        const Heard out (part (toStereo (buffer), late, m.mine.size()), m);

        for (size_t b = 0; b < numBands; ++b)
        {
            distance[a][b] = out.distance[b];
            range[a][b] = static_cast<double> (highest[b]) - static_cast<double> (lowest[b]);
        }
    }

    for (size_t b = 0; b < numBands; ++b)
    {
        CHECK_MSG (distance[0][b] > distance[1][b] && distance[1][b] > distance[2][b],
                   "band " << b + 1 << ": the distance is " << distance[0][b] << ", " << distance[1][b] << ", " << distance[2][b] << " dB at 0, 40, 100 %");
        CHECK_NEAR (range[0][b], 0.0, 0.0);

        const auto share = range[1][b] / range[2][b];
        CHECK_MSG (share >= 0.4 * 0.85 && share <= 0.4 * 1.15, "band " << b + 1 << ": the gain moves over " << range[1][b] << " dB at 40 % and " << range[2][b]
                                                                   << " dB at 100 %, " << share << " of it (0.4 within 15 % is 0.34 to 0.46)");
        std::printf ("    band %d: the distance falls %.1f, %.1f, %.1f %% at 0, 40, 100 %%; the gain moves over %.2f dB at 40 %% and %.2f dB at 100 %% (%.3f of it)\n",
                     static_cast<int> (b) + 1, 100.0 * (1.0 - distance[0][b] / distance[0][b]), 100.0 * (1.0 - distance[1][b] / distance[0][b]),
                     100.0 * (1.0 - distance[2][b] / distance[0][b]), range[1][b], range[2][b], share);
    }
}

PROREF_TEST (matchingMyMixToItselfLeavesTheDynamicsAlone)
{
    // The reference is my mix itself (as a 24-bit file holds it, and my mix is that file's
    // audio exactly). There is nothing to match: the bands are left as they are, and what
    // leaves the plug-in is what came in.
    auto mine = part (material().mine, 0, 30 * 48000);

    for (auto* channel : { &mine.left, &mine.right })
        for (auto& sample : *channel)
            sample = static_cast<float> (std::round (static_cast<double> (sample) * 8388608.0) / 8388608.0);

    Session session (mine);
    auto& p = session.processor;
    setParameter (p, params::id::dynamicsAmount, 100.0f);
    session.play (mine);
    session.match();

    const auto view = p.getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none);

    for (size_t b = 0; b < view.bands.size(); ++b)
    {
        const auto program = p.getDynamics().getData().bands[b].program;
        float largestCurve = 0.0f, largestMakeUp = 0.0f;

        for (const auto value : program.curve)
            largestCurve = std::max (largestCurve, std::abs (value));

        for (const auto& table : program.makeUp)
            for (const auto value : table)
                largestMakeUp = std::max (largestMakeUp, std::abs (value));

        CHECK_MSG (largestCurve <= 0.0f && largestMakeUp <= 0.0f && std::abs (program.exponent - 1.0f) <= 0.0f,
                   "band " << b + 1 << ": curve up to " << largestCurve << " dB, make-up up to " << largestMakeUp << " dB, exponent " << program.exponent);
        std::printf ("    band %d: %.2f dB from the reference before and %.2f after; curve up to %g dB, make-up up to %g dB, exponent %g\n", static_cast<int> (b) + 1,
                     static_cast<double> (view.bands[b].distanceBefore), static_cast<double> (view.bands[b].distanceAfter),
                     static_cast<double> (largestCurve), static_cast<double> (largestMakeUp), static_cast<double> (program.exponent));
    }

    // From the first sample of a fresh start, with the match in place and at all of its Amount.
    p.prepareToPlay (rate, 512);
    CHECK (p.getDynamics().getView().matched);

    const auto input = part (mine, 0, 10 * 48000);
    const auto out = session.play (input);
    const auto difference = largestDifference (out, late, input, 0, input.size() - late);
    CHECK_MSG (difference <= 0.0, "the output is " << difference << " from my mix");
    CHECK (sameBits (out, delayedBy (input, late)));
}

PROREF_TEST (dynamicsSoundTheSameInAnyBlockSize)
{
    const auto input = part (material().mine, 6 * 48000, 2 * 48000);

    for (const auto lowLatency : { false, true })
    {
        const auto p = restored (matched().state, lowLatency);
        setParameter (*p, params::id::dynamicsAmount, 100.0f);
        p->prepareToPlay (rate, 512);
        const auto expected = throughPlugIn (*p, input, 512);

        // The match is heard in it.
        CHECK_GREATER (largestDifference (expected, 48000, delayedBy (input, p->getLatencySamples()), 48000, 48000), 0.01);

        for (const auto blockSize : { 1, 32, 64, 511, 4096 })
        {
            p->prepareToPlay (rate, blockSize);
            CHECK_MSG (sameBits (throughPlugIn (*p, input, blockSize), expected), (lowLatency ? "Low latency" : "Mastering") << ", blocks of " << blockSize);
        }
    }
}

PROREF_TEST (noDynamicsControlEverClicks)
{
    // Sines at 100 Hz and 1 kHz through a matched plug-in while everything about the dynamics
    // is changed, over and over: nowhere does the output step further than a sine of that
    // level can. The measure and the limit are the EQ's own test's.
    const auto& m = material();

    for (const auto frequency : { 100.0, 1000.0 })
    {
        const auto p = restored (matched().state);
        p->prepareToPlay (rate, 256);

        // Twelve seconds of my mix first, for the presses of MATCH further on, and half a second
        // of nothing, so that the note comes in on its own.
        heard (*p, joined (part (m.mine, 0, 12 * 48000), silence (24000)), 256);
        const auto first = p->getDynamics().getData();

        auto buffer = toBuffer (signals::sine (rate, frequency, -6.0, 8.0));
        juce::MidiBuffer midi;
        const std::array<float, 5> amounts { 0.0f, 100.0f, 40.0f, 5.0f, 75.0f };
        auto lowLatency = false;
        int step = 0;

        for (int start = 0; start < buffer.getNumSamples(); start += 256, ++step)
        {
            // The Amount in jumps, the power key, the latency mode (also while it is on its way
            // across), a new match twice, and CLEAR MATCH between them.
            if (step % 53 == 10)    setParameter (*p, params::id::dynamicsAmount, amounts[static_cast<size_t> (step / 53) % amounts.size()]);
            if (step % 97 == 40)    setParameter (*p, params::id::dynamicsOn, 0.0f);
            if (step % 97 == 70)    setParameter (*p, params::id::dynamicsOn, 1.0f);

            if (step % 263 == 200 || step % 263 == 215 || step % 263 == 221)
            {
                lowLatency = ! lowLatency;
                setParameter (*p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
                p->getTone().update();
                p->updateLatency();
            }

            if (step == 400 || step == 1000)
            {
                CHECK (p->matchNow() == Processor::MatchOutcome::matched);
                settle (*p);
                const auto view = p->getDynamics().getView();
                CHECK (view.matched && view.note == Note::none);

                // It is a new match: my mix is not what it was the first time.
                CHECK (! sameData (p->getDynamics().getData(), first));
            }

            if (step == 700)
            {
                p->clearMatch();
                CHECK (! p->getDynamics().getView().matched);
            }

            juce::AudioBuffer<float> block (buffer.getArrayOfWritePointers(), 2, start, std::min (256, buffer.getNumSamples() - start));
            p->processBlock (block, midi);
            p->getAnalysis().drain();
        }

        const auto output = toStereo (buffer);
        CHECK (allFinite (output));

        // The limit of the EQ's test: a sine 12 dB up, which steps by 2 pi f / rate.
        const auto limit = static_cast<float> (signals::dbToGain (-6.0 + 12.0) * 2.0 * signals::pi * frequency / rate) * 1.05f + 0.002f;
        const auto largest = largestStep (output, late + 512, output.size());
        CHECK_MSG (largest <= limit, frequency << " Hz: the largest step is " << largest << ", limit " << limit);

        // What the note itself steps by, as it went in.
        const auto plain = static_cast<float> (signals::dbToGain (-6.0) * 2.0 * signals::pi * frequency / rate);
        std::printf ("    %4.0f Hz: the largest step is %.4f (limit %.4f; the note as it went in steps %.4f)\n", frequency,
                     static_cast<double> (largest), static_cast<double> (limit), static_cast<double> (plain));
    }
}

PROREF_TEST (latencyIsTheLatencyModesAloneWithDynamics)
{
    // An impulse at six sample rates: it comes out as late as the latency mode says and the
    // host was told, matched or not, at any Amount, with the power on or off. The match is one
    // made at 48 kHz: what is kept of a match does not depend on the sample rate.
    struct Expected { double rate; int latency; };
    struct Setting { float amount; float power; };
    const auto& solved = matched().data;

    for (const auto e : { Expected { 44100.0, 12286 }, Expected { 48000.0, 12286 }, Expected { 88200.0, 24574 },
                          Expected { 96000.0, 24574 }, Expected { 176400.0, 49150 }, Expected { 192000.0, 49150 } })
    {
        for (const auto lowLatency : { false, true })
        {
            Processor p;
            setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            setParameter (p, params::id::stereoOn, 0.0f);       // the match holds a stereo match too: this is the dynamics' test
            p.setPlayConfigDetails (2, 2, e.rate, 512);
            p.prepareToPlay (e.rate, 512);

            const auto latency = lowLatency ? 0 : e.latency;
            CHECK_MSG (p.getLatencySamples() == latency, e.rate << " Hz: the host is told " << p.getLatencySamples());

            signals::Stereo impulse;
            impulse.left.assign (static_cast<size_t> (latency + 4096), 0.0f);
            impulse.right = impulse.left;
            impulse.left[100] = 0.5f;
            impulse.right[100] = -0.25f;

            // Not matched: the impulse is all that comes out.
            CHECK (sameBits (throughPlugIn (p, impulse), delayedBy (impulse, latency)));

            p.getDynamics().setData (solved);
            p.getDynamics().update();
            CHECK (p.getDynamics().getView().matched);
            CHECK (p.getLatencySamples() == latency);

            for (const auto setting : { Setting { 100.0f, 1.0f }, Setting { 40.0f, 1.0f }, Setting { 0.0f, 1.0f }, Setting { 100.0f, 0.0f } })
            {
                setParameter (p, params::id::dynamicsAmount, setting.amount);
                setParameter (p, params::id::dynamicsOn, setting.power);
                p.prepareToPlay (e.rate, 512);
                CHECK (p.getLatencySamples() == latency);

                const auto output = throughPlugIn (p, impulse);
                CHECK (p.getLatencySamples() == latency);
                int peak = 0, firstSound = -1;

                for (int i = 0; i < output.size(); ++i)
                {
                    const auto n = static_cast<size_t> (i);

                    if (std::abs (output.left[n]) > std::abs (output.left[static_cast<size_t> (peak)]))
                        peak = i;

                    if (firstSound < 0 && std::abs (output.left[n]) > 0.0f)
                        firstSound = i;
                }

                // Where the output is largest (Mastering), or where it begins (Low latency).
                if (lowLatency)
                    CHECK_MSG (firstSound == 100, e.rate << " Hz, Low latency, Amount " << setting.amount << ": the impulse comes out at " << firstSound);
                else
                    CHECK_MSG (peak == 100 + latency, e.rate << " Hz, Mastering, Amount " << setting.amount << ": the impulse comes out at " << peak
                                                          << ", not " << 100 + latency);

                // The match is in the sound when its Amount and its power say so, and only then.
                const auto atWork = setting.amount > 0.0f && setting.power > 0.5f;

                if (! lowLatency)
                    CHECK_MSG (sameBits (output, delayedBy (impulse, latency)) == ! atWork, e.rate << " Hz, Amount " << setting.amount << ", power " << setting.power);
            }
        }
    }
}

PROREF_TEST (dynamicsFollowTheLatencyModeWithTheEq)
{
    // Four steady notes, one in each band, through a matched plug-in whose latency mode is
    // changed while they play. Once the mode has changed, each note is as loud as in a plug-in
    // that was in the new mode all along: the bands went the way the EQ went.
    signals::Stereo input;
    const std::array<double, numBands> notes { 60.0, 400.0, 2000.0, 8000.0 };

    for (const auto hz : notes)
    {
        const auto note = signals::sine (rate, hz, -18.0, 9.0);

        if (input.left.empty())
        {
            input = note;
            continue;
        }

        for (size_t n = 0; n < input.left.size(); ++n)
        {
            input.left[n] += note.left[n];
            input.right[n] += note.right[n];
        }
    }

    for (const auto toLowLatency : { true, false })
    {
        const auto fresh = restored (matched().state, toLowLatency);
        const auto wanted = heard (*fresh, input);

        const auto p = restored (matched().state, ! toLowLatency);
        CHECK (p->getLatencySamples() == (toLowLatency ? late : 0));
        auto output = heard (*p, part (input, 0, 3 * 48000));

        setParameter (*p, params::id::latencyMode, toLowLatency ? 1.0f : 0.0f);
        p->getTone().update();
        p->updateLatency();
        CHECK (p->getLatencySamples() == (toLowLatency ? 0 : late));

        output = joined (output, heard (*p, part (input, 3 * 48000, 6 * 48000)));
        CHECK (p->getTone().runsLowLatency() == toLowLatency);
        CHECK (p->getLatencySamples() == (toLowLatency ? 0 : late));

        // From 5 s after the switch, in stretches of 100 ms.
        double worst = 0.0, furthestFromTheInput = 0.0;

        for (int start = 8 * 48000; start + 4800 <= input.size(); start += 4800)
        {
            for (const auto hz : notes)
            {
                const auto level = partialAt (output.left, hz, start, 4800).peakDb();
                worst = std::max (worst, std::abs (level - partialAt (wanted.left, hz, start, 4800).peakDb()));
                furthestFromTheInput = std::max (furthestFromTheInput, std::abs (level - partialAt (input.left, hz, start, 4800).peakDb()));
            }
        }

        CHECK_MSG (worst <= 0.02, "to " << (toLowLatency ? "Low latency" : "Mastering") << ": a note is " << worst << " dB from a fresh run's");

        // And the match is at work on them.
        CHECK_GREATER (furthestFromTheInput, 0.5);
        std::printf ("    to %s: 5 s after the switch the notes are within %.5f dB of a fresh run's (limit 0.02); the match moves a note by up to %.2f dB\n",
                     toLowLatency ? "Low latency" : "Mastering", worst, furthestFromTheInput);
    }
}

PROREF_TEST (dynamicsMatchIsSavedWithTheSession)
{
    // A session matched with the EQ in, its Amount then turned to 70 %: saved, and loaded into
    // another plug-in before it is prepared, as hosts do. It sounds the same to the bit, and
    // saves the same to the byte.
    const auto p = restored (toneMatched().state);
    setParameter (*p, params::id::toneAmount, 70.0f);
    settle (*p);
    const auto state = saved (*p);

    const auto input = part (material().mine, 10 * 48000, 4 * 48000);
    p->prepareToPlay (rate, 512);
    const auto expected = throughPlugIn (*p, input);

    const auto q = restored (state);
    const auto kept = p->getDynamics().getData(), loaded = q->getDynamics().getData();
    CHECK (loaded.valid && sameData (loaded, kept));
    CHECK (loaded.referenceName == kept.referenceName && loaded.referenceName == q->getReferences().getSlot (0).name && loaded.referenceName.isNotEmpty());
    CHECK (loaded.referenceHash == kept.referenceHash && loaded.referenceHash.isNotEmpty());
    CHECK (reference::sameRegion (loaded.region, kept.region));
    CHECK_NEAR (loaded.mineSeconds, kept.mineSeconds, 1.0e-6);
    CHECK_NEAR (kept.mineSeconds, 40.0, 0.5);

    const auto view = q->getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none && view.referenceName == kept.referenceName);
    CHECK (q->getTone().getView().matched);

    CHECK (sameBits (throughPlugIn (*q, input), expected));
    CHECK (saved (*q) == state);

    // Both halves of the match are in that sound: it is not my mix, and not the EQ alone.
    CHECK (! sameBits (expected, delayedBy (input, late)));
    setParameter (*q, params::id::dynamicsOn, 0.0f);
    q->prepareToPlay (rate, 512);
    CHECK (! sameBits (throughPlugIn (*q, input), expected));
}

PROREF_TEST (packedDynamicsAreWhatPlays)
{
    // A match solved with the EQ in: what is kept of it, packed and unpacked, is the same match
    // in every field, and the same sound.
    const auto& solved = toneMatched().data;
    CHECK (solved.valid);

    auto shifted = false;

    for (const auto& band : solved.eqShift)
        shifted = shifted || band[0] != 0 || band[1] != 0;

    CHECK (shifted);            // the EQ moved the bands' levels, and how far is kept

    const auto text = DynamicsMatch::pack (solved);
    juce::MemoryBlock bytes;
    CHECK (bytes.fromBase64Encoding (text));
    CHECK (bytes.getSize() == 1208);

    const auto back = DynamicsMatch::unpack (text);
    CHECK (back.valid && sameData (back, solved));
    CHECK (DynamicsMatch::pack (back) == text);

    // No match packs to nothing, and nothing is no match.
    CHECK (DynamicsMatch::pack ({}).isEmpty());
    CHECK (! DynamicsMatch::unpack ({}).valid);

    // Every whole number that can be saved comes back as the very number the solver rounded to:
    // a hundredth, a thousandth or a tenth of it, worked out in either precision.
    int different = 0;

    for (int k = -32768; k <= 32767; ++k)
    {
        for (const auto perUnit : { 10.0, 100.0, 1000.0 })
        {
            const auto solvedAs = static_cast<float> (static_cast<double> (k) / perUnit);
            const auto unpackedAs = static_cast<float> (k) / static_cast<float> (perUnit);
            different += std::memcmp (&solvedAs, &unpackedAs, sizeof (float)) == 0 ? 0 : 1;
        }
    }

    CHECK_MSG (different == 0, different << " of the numbers that can be saved come back different");

    // What plays: the session as it was restored, and the same with its match through the pack again.
    const auto p = restored (toneMatched().state);
    const auto input = part (material().mine, 20 * 48000, 3 * 48000);
    const auto expected = throughPlugIn (*p, input);

    const auto kept = p->getDynamics().getData();
    CHECK (sameData (kept, solved));
    auto through = DynamicsMatch::unpack (DynamicsMatch::pack (kept));
    through.referenceName = kept.referenceName;
    through.referenceHash = kept.referenceHash;
    through.region = kept.region;
    through.mineSeconds = kept.mineSeconds;

    p->getDynamics().clearMatch();
    p->getDynamics().update();
    p->prepareToPlay (rate, 512);
    CHECK (! sameBits (throughPlugIn (*p, input), expected));

    p->getDynamics().setData (through);
    p->getDynamics().update();
    p->prepareToPlay (rate, 512);
    CHECK (sameBits (throughPlugIn (*p, input), expected));
}

PROREF_TEST (damagedDynamicsInAStateIsNoDynamicsMatch)
{
    // Packs of the right size whose numbers no solve gives. Each has one thing wrong, in a
    // match that is in order otherwise: what goes to the audio thread from a saved session is
    // checked number by number, and one number out of place means no dynamics match at all.
    auto sound = toneMatched().data;
    sound.bands[0].program.curve.fill (0.0f);
    const auto inOrder = DynamicsMatch::pack (sound);
    CHECK (DynamicsMatch::unpack (inOrder).valid);

    // A pack with some of its numbers replaced. In each band: 121 points of the curve, 11 and 11
    // of the make-up, the exponent, 2 anchors, 2 shifts of the EQ, 2 distances, the thin flag.
    // (The places are static: a lambda that names what it captures may use them on every
    // compiler without capturing them.)
    struct Change { int band; int index; int value; };
    static constexpr int perBand = 151, curve = 0, makeUpFir = 121, makeUpTree = 132, exponent = 143, anchor = 144, shift = 146, distance = 148, thin = 150;

    const auto changed = [&inOrder] (const std::vector<Change>& changes)
    {
        juce::MemoryBlock bytes;
        CHECK (bytes.fromBase64Encoding (inOrder) && bytes.getSize() == 1208);

        // (Each number is 16 bits, the low byte first.)
        for (const auto& change : changes)
        {
            const auto at = static_cast<size_t> (2 * (change.band * perBand + change.index));
            const auto whole = static_cast<std::uint16_t> (static_cast<std::int16_t> (change.value));
            bytes[at] = static_cast<char> (static_cast<std::uint8_t> (whole & 0xffu));
            bytes[at + 1] = static_cast<char> (static_cast<std::uint8_t> (whole >> 8));
        }

        return bytes.toBase64Encoding();
    };

    /** A stretch of a band's curve, from one point on: so many points, the first at `start`
        hundredths of a decibel and each `step` more than the one before.
    */
    const auto rampOf = [&changed] (int band, int from, int count, int start, int step)
    {
        std::vector<Change> changes;

        for (int i = 0; i < count; ++i)
            changes.push_back ({ band, curve + from + i, start + step * i });

        return changed (changes);
    };

    // (The helper itself changes nothing it is not told to, and a change inside what a solve
    // can give is taken.)
    CHECK (changed ({}) == inOrder);
    CHECK (DynamicsMatch::unpack (changed ({ { 0, makeUpFir + 10, 150 }, { 1, exponent, 1250 }, { 2, anchor, -4000 }, { 3, shift, -300 }, { 0, distance, 0 } })).valid);
    CHECK (DynamicsMatch::unpack (rampOf (0, 80, 41, 0, 20)).valid);        // a curve rising by 0.2 dB a point to +8 dB: a slope of 1.4

    // The pack with one number more, and with one fewer.
    juce::MemoryBlock longer, shorter;
    CHECK (longer.fromBase64Encoding (inOrder) && shorter.fromBase64Encoding (inOrder));
    longer.append ("\0\0", 2);
    shorter.setSize (shorter.getSize() - 2);

    // A band there was too little of, as the solver leaves it: marked thin, and exactly as it
    // came (no curve, no make-up in either table, an exponent of one). That is in order. With
    // any one of the three not as it came, it is not: each is tried by itself below.
    std::vector<Change> leftAlone { { 0, exponent, 1000 }, { 0, thin, 1 } };

    for (int i = 0; i < 22; ++i)
        leftAlone.push_back ({ 0, makeUpFir + i, 0 });

    CHECK (DynamicsMatch::unpack (changed (leftAlone)).valid);

    const auto with = [] (std::vector<Change> changes, Change one)
    {
        changes.push_back (one);
        return changes;
    };

    struct Damage { const char* what; juce::String pack; };

    const std::vector<Damage> damaged {
        { "nothing at all", juce::String() },
        { "not base64", juce::String ("not base64 at all!") },
        { "three bytes", juce::String ("AAAA") },
        { "one number too many", longer.toBase64Encoding() },
        { "one number too few", shorter.toBase64Encoding() },
        { "a slope of 3 (1 dB more over a step of 0.5 dB)", rampOf (0, 61, 60, 100, 0) },
        { "the noise floor lifted by 3 dB", rampOf (0, 0, 8, 300, -40) },
        { "a slope of 0.1 (0.45 dB less over a step of 0.5 dB)", rampOf (0, 100, 21, -45, 0) },
        { "a curve over +9 dB", rampOf (0, 80, 41, 0, 25) },
        { "a curve under -12 dB", rampOf (0, 60, 61, 0, -40) },
        { "a make-up of 12.5 dB", changed ({ { 0, makeUpFir + 10, 1250 } }) },
        { "a make-up of -12.5 dB in the tree's table", changed ({ { 1, makeUpTree + 4, -1250 } }) },
        { "a make-up at an Amount of nothing", changed ({ { 2, makeUpFir, 50 } }) },
        { "a make-up at an Amount of nothing in the tree's table", changed ({ { 2, makeUpTree, -1 } }) },
        { "an exponent of 2.5", changed ({ { 1, exponent, 2500 } }) },
        { "an exponent of 0.4", changed ({ { 3, exponent, 400 } }) },
        { "an exponent of 1.5 in the lowest band, where 1.4 is the most", changed ({ { 0, exponent, 1500 } }) },
        { "an anchor of +25 dBFS", changed ({ { 1, anchor, 2500 } }) },
        { "an anchor of -130 dBFS for the tree", changed ({ { 1, anchor + 1, -13000 } }) },
        { "an EQ shift of 25 dB", changed ({ { 2, shift, 2500 } }) },
        { "an EQ shift of -25 dB for the tree", changed ({ { 2, shift + 1, -2500 } }) },
        { "a distance of 61 dB", changed ({ { 3, distance, 6100 } }) },
        { "a distance under nothing", changed ({ { 3, distance + 1, -1 } }) },
        { "a thin flag of 2", changed ({ { 1, thin, 2 } }) },
        { "a thin band that is not left alone", changed ({ { 1, thin, 1 } }) },
        { "a distance before the match under nothing", changed ({ { 3, distance, -1 } }) },
        { "a distance after the match of 61 dB", changed ({ { 3, distance + 1, 6100 } }) },
        { "a thin band with a curve (0.2 dB down at one point)", changed (with (leftAlone, { 0, curve + 60, -20 })) },
        { "a thin band with a make-up (0.1 dB in the linear-phase split's table)", changed (with (leftAlone, { 0, makeUpFir + 5, 10 })) },
        { "a thin band with a make-up (0.1 dB in the tree's table)", changed (with (leftAlone, { 0, makeUpTree + 5, 10 })) },
        { "a thin band with an exponent of 1.1", changed (with (leftAlone, { 0, exponent, 1100 })) },
    };

    for (const auto& damage : damaged)
    {
        CHECK_MSG (! DynamicsMatch::unpack (damage.pack).valid, damage.what);

        // (Those that are a whole pack are one: it is their numbers that are turned away.)
        if (damage.pack.length() > 100)
        {
            juce::MemoryBlock bytes;
            CHECK_MSG (bytes.fromBase64Encoding (damage.pack) && bytes.getSize() >= 1206 && bytes.getSize() <= 1210, damage.what);
        }

        // In a session: no dynamics match, and the EQ match as it was.
        const auto xml = xmlOf (toneMatched().state);
        CHECK (xml != nullptr && dynamicsIn (*xml) != nullptr);

        if (xml == nullptr || dynamicsIn (*xml) == nullptr)
            continue;

        dynamicsIn (*xml)->setAttribute ("data", damage.pack);

        Processor p;
        const auto state = stateOf (*xml);
        p.setStateInformation (state.getData(), static_cast<int> (state.getSize()));

        const auto view = p.getDynamics().getView();
        CHECK_MSG (! view.matched && ! view.solving && view.note == Note::none, damage.what);
        CHECK_MSG (! p.getDynamics().getData().valid, damage.what);
        CHECK_MSG (p.getTone().getMatch().valid, damage.what);

        // And it is not saved again.
        const auto again = xmlOf (saved (p));
        CHECK_MSG (again != nullptr && dynamicsIn (*again) == nullptr && again->getChildByName ("Match") != nullptr, damage.what);
    }

    // With every band too short to match there is no match to speak of either.
    {
        auto none = sound;

        for (auto& band : none.bands)
        {
            band.thin = true;
            band.program.curve.fill (0.0f);
            band.program.exponent = 1.0f;

            for (auto& table : band.program.makeUp)
                table.fill (0.0f);
        }

        juce::MemoryBlock bytes;
        CHECK (bytes.fromBase64Encoding (DynamicsMatch::pack (none)) && bytes.getSize() == 1208);
        CHECK (! DynamicsMatch::unpack (DynamicsMatch::pack (none)).valid);

        // One band of it matched, and it is one.
        none.bands[2] = sound.bands[2];
        CHECK (DynamicsMatch::unpack (DynamicsMatch::pack (none)).valid);
    }

    // The session whose pack is in order has both, prepared and playing.
    const auto p = restored (toneMatched().state);
    CHECK (p->getDynamics().getView().matched && p->getTone().getView().matched);
    CHECK (! sameBits (throughPlugIn (*p, part (material().mine, 0, 48000)), delayedBy (part (material().mine, 0, 48000), late)));
}

PROREF_TEST (oldSessionsLoadWithoutADynamicsMatch)
{
    // A session as the version before saved it: an EQ match, and nothing of the dynamics at
    // all. No dynamics match in the state, no levels kept with its reference, neither parameter.
    const auto xml = xmlOf (toneMatched().state);
    CHECK (xml != nullptr);

    if (xml == nullptr)
        return;

    CHECK (xml->getIntAttribute ("stateVersion") == 4 && Processor::stateVersion == 4);
    xml->setAttribute ("stateVersion", 1);
    CHECK (dynamicsIn (*xml) != nullptr);
    xml->removeChildElement (dynamicsIn (*xml), true);
    forgetReferenceDynamics (*xml);

    for (const auto* id : { params::id::dynamicsAmount, params::id::dynamicsOn })
    {
        auto* parameter = xml->getChildByAttribute ("id", id);
        CHECK (parameter != nullptr);
        xml->removeChildElement (parameter, true);
    }

    CHECK (! xml->toString().containsIgnoreCase ("dynamics"));

    // Loaded into a plug-in whose dynamics controls are somewhere else: they go to where a new
    // session has them.
    Processor p;
    setParameter (p, params::id::dynamicsAmount, 77.0f);
    setParameter (p, params::id::dynamicsOn, 0.0f);
    const auto old = stateOf (*xml);
    p.setStateInformation (old.getData(), static_cast<int> (old.getSize()));
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    CHECK (p.getReferences().waitUntilLoaded (30000));

    CHECK_NEAR (p.getState().getRawParameterValue (params::id::dynamicsAmount)->load(), 40.0, 0.0);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::dynamicsOn)->load(), 1.0, 0.0);
    CHECK_NEAR (p.getState().getRawParameterValue (params::id::toneAmount)->load(), 50.0, 0.0);
    CHECK (p.getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::ready);

    const auto view = p.getDynamics().getView();
    CHECK (! view.matched && ! view.solving && view.note == Note::none);
    CHECK (! p.getDynamics().getData().valid);
    CHECK (p.getTone().getView().matched);

    // The sound is the EQ's alone: that of the session as it is saved today with its dynamics
    // switched off, which in Mastering leaves the bands as they are, to the bit.
    const auto input = part (material().mine, 15 * 48000, 3 * 48000);
    const auto output = throughPlugIn (p, input);

    const auto today = restored (toneMatched().state);
    setParameter (*today, params::id::dynamicsOn, 0.0f);
    today->prepareToPlay (rate, 512);
    CHECK (sameBits (output, throughPlugIn (*today, input)));
    CHECK (! sameBits (output, delayedBy (input, late)));

    // Its reference is measured for its dynamics as any reference is, and the session saves as
    // today's do.
    CHECK (p.getDynamics().measureReference());
    const auto now = xmlOf (saved (p));
    CHECK (now != nullptr && now->getIntAttribute ("stateVersion") == 4 && dynamicsIn (*now) == nullptr);
}

PROREF_TEST (missingReferenceFileStillMatches)
{
    // A session is matched and saved, and then its reference's file is moved away. The session
    // sounds as it did, and MATCH still works: how the reference's levels move was saved with it.
    const auto& m = material();
    const auto mine = part (m.mine, 0, 15 * 48000);
    const auto later = part (m.mine, 25 * 48000, 12 * 48000);
    const auto input = part (m.mine, 20 * 48000, 3 * 48000);

    Session session (m.reference);
    setParameter (session.processor, params::id::dynamicsAmount, 100.0f);
    session.play (mine);
    session.match();
    const auto state = saved (session.processor);
    const auto first = session.processor.getDynamics().getData();

    session.processor.prepareToPlay (rate, 512);
    const auto expected = throughPlugIn (session.processor, input);
    CHECK (! sameBits (expected, delayedBy (input, late)));

    // What MATCH makes of twelve seconds of another part of my mix while the file is there.
    session.processor.prepareToPlay (rate, 512);
    session.play (later);
    session.match();
    const auto withTheFile = session.processor.getDynamics().getData();
    CHECK (withTheFile.valid && ! sameData (withTheFile, first));

    CHECK (session.file.moveFileTo (session.temp.file ("moved away.wav")));

    const auto p = restored (state);
    CHECK (p->getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::offline);
    CHECK (p->getReferences().getActiveAudio() == nullptr);
    CHECK (p->getDynamics().getView().matched);
    CHECK (sameData (p->getDynamics().getData(), first));
    CHECK (sameBits (throughPlugIn (*p, input), expected));

    // The same twelve seconds, and MATCH, with the file gone.
    p->prepareToPlay (rate, 512);
    heard (*p, later);
    CHECK (p->matchNow() == Processor::MatchOutcome::matched);
    settle (*p);

    const auto view = p->getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none && view.noteSerial == 0);

    // It is the very match that the file gives: what was saved of the reference is all that a
    // match is made from.
    const auto second = p->getDynamics().getData();
    CHECK (second.valid && sameData (second, withTheFile));
    CHECK_NEAR (second.mineSeconds, 12.0, 0.05);
    CHECK (second.referenceHash == first.referenceHash);
    CHECK (p->getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::offline);
}

PROREF_TEST (aGoneFileNeverMeasuredShowsTheNote)
{
    // The same, but the saved session does not say how the reference's levels move (a session
    // from another computer, where the file was never read to the end of a measurement). With
    // the file gone there is nothing to match the dynamics to: the note says so at once, and
    // the match that was there, to this same reference and region, stays.
    const auto& m = material();

    Session session (m.reference);
    setParameter (session.processor, params::id::dynamicsAmount, 100.0f);
    session.play (part (m.mine, 0, 15 * 48000));
    session.match();
    const auto first = session.processor.getDynamics().getData();

    const auto xml = xmlOf (saved (session.processor));
    CHECK (xml != nullptr);

    if (xml == nullptr)
        return;

    CHECK (xml->toString().contains ("dynamicsStart"));
    forgetReferenceDynamics (*xml);
    CHECK (! xml->toString().contains ("dynamicsStart"));
    CHECK (session.file.moveFileTo (session.temp.file ("moved away.wav")));

    const auto p = restored (stateOf (*xml));
    CHECK (p->getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::offline);
    CHECK (p->getDynamics().getView().matched);
    CHECK (! p->getReferences().getDynamicsTake().dynamics.valid);

    heard (*p, part (m.mine, 25 * 48000, 12 * 48000));
    CHECK (p->matchNow() == Processor::MatchOutcome::matched);

    // The press is in the solver's hands, or the solver's thread has had it already: there is
    // nothing to solve here, so it is done with it some hundredths of a millisecond after it
    // wakes, which on a busy machine is before this thread gets to look. Either way round.
    {
        const auto atOnce = p->getDynamics().getView();
        CHECK (atOnce.solving || (atOnce.note == Note::needsReferenceAudio && atOnce.noteSerial == 1));
    }

    const auto before = juce::Time::getMillisecondCounterHiRes();
    settle (*p);
    const auto took = juce::Time::getMillisecondCounterHiRes() - before;

    const auto view = p->getDynamics().getView();
    CHECK (view.note == Note::needsReferenceAudio && view.noteSerial == 1 && ! view.solving);
    CHECK_MSG (took < 1000.0, "the note took " << took << " ms");
    std::printf ("    the note is there %.1f ms after MATCH (limit 1000)\n", took);

    // The match to this reference and region is still the one that plays.
    CHECK (view.matched);
    CHECK (sameData (p->getDynamics().getData(), first));
    CHECK (p->getTone().getView().matched);
}

PROREF_TEST (dynamicsOfAnotherReferenceAreNotKept)
{
    // Matched to one reference; then MATCH to another, whose file is gone and whose levels were
    // never measured. The dynamics of the first are not left playing under the name of the
    // second: there is no dynamics match, and the note says why.
    const auto& m = material();

    Session session (m.reference);
    auto& first = session.processor;
    const auto other = session.addSecond (dynamic::steppedNoise (15.0, 31));
    first.getReferences().setActive (0);
    CHECK (first.getReferences().waitUntilLoaded (30000));

    session.play (part (m.mine, 0, 15 * 48000));
    session.match();
    CHECK (first.getDynamics().getView().matched);
    CHECK (first.getDynamics().getData().referenceHash == first.getReferences().getSlot (0).hash);

    const auto xml = xmlOf (saved (first));
    CHECK (xml != nullptr);

    if (xml == nullptr)
        return;

    // (The second slot was never the active one for long enough to be measured; were it, this
    // takes that out as well.)
    forgetReferenceDynamics (*xml);
    CHECK (other.moveFileTo (session.temp.file ("moved away.wav")));

    const auto p = restored (stateOf (*xml));
    CHECK (p->getReferences().getSlot (1).status == reference::ReferenceLibrary::Status::offline);
    CHECK (p->getReferences().getSlot (1).profile.valid);
    CHECK (p->getDynamics().getView().matched);

    p->getReferences().setActive (1);
    CHECK (p->getReferences().waitUntilLoaded (30000));
    heard (*p, part (m.mine, 25 * 48000, 12 * 48000));
    CHECK (p->matchNow() == Processor::MatchOutcome::matched);
    settle (*p);

    const auto view = p->getDynamics().getView();
    CHECK (! view.matched && ! view.solving);
    CHECK (view.note == Note::needsReferenceAudio && view.noteSerial == 1);
    CHECK (! p->getDynamics().getData().valid);
    CHECK (p->getTone().getView().matched);

    // Nothing of the first match is in the sound any more.
    setParameter (*p, params::id::toneOn, 0.0f);
    settle (*p);
    p->prepareToPlay (rate, 512);
    const auto input = part (m.mine, 20 * 48000, 2 * 48000);
    CHECK (sameBits (throughPlugIn (*p, input), delayedBy (input, late)));
}

PROREF_TEST (tooLittleOfMyMixKeepsOnlyThisReferencesDynamics)
{
    // MATCH with four seconds of my mix: enough for the EQ, not for the dynamics. Pressed for
    // the reference the dynamics are matched to already, they stay; pressed for another, they go.
    const auto& m = material();

    Session session (m.reference);
    auto& p = session.processor;
    session.addSecond (dynamic::steppedNoise (15.0, 31));
    p.getReferences().setActive (0);
    CHECK (p.getReferences().waitUntilLoaded (30000));

    session.play (part (m.mine, 0, 15 * 48000));
    session.match();
    const auto first = p.getDynamics().getData();
    CHECK (first.valid);

    p.prepareToPlay (rate, 512);
    session.play (part (m.mine, 20 * 48000, 4 * 48000));
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);

    // (Nothing was started: there is nothing to wait for, and nothing changes when the threads
    // have had their turn.)
    for (int pass = 0; pass < 2; ++pass)
    {
        const auto view = p.getDynamics().getView();
        CHECK (view.matched && ! view.solving);
        CHECK (view.note == Note::needsMyMix && view.noteSerial == 1);
        CHECK (sameData (p.getDynamics().getData(), first));
        settle (p);
    }

    p.getReferences().setActive (1);
    CHECK (p.getReferences().waitUntilLoaded (30000));
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);

    for (int pass = 0; pass < 2; ++pass)
    {
        const auto view = p.getDynamics().getView();
        CHECK (! view.matched && ! view.solving);
        CHECK (view.note == Note::needsMyMix && view.noteSerial == 2);
        CHECK (! p.getDynamics().getData().valid);
        settle (p);
    }

    CHECK (p.getTone().getView().matched);
}

PROREF_TEST (restoringASessionStopsARunningSolve)
{
    // MATCH is pressed, and before the solver is done the host restores an earlier state of the
    // session. What plays is that state's match: the solve that was running is for a session
    // that is no longer here, and its answer is not taken.
    const auto& m = material();

    Session session (m.reference);
    auto& p = session.processor;
    session.play (part (m.mine, 0, 15 * 48000));
    session.match();
    const auto earlier = saved (p);
    const auto first = p.getDynamics().getData();

    // More of my mix has played since: left alone, a new MATCH gives another answer.
    session.play (part (m.mine, 15 * 48000, 20 * 48000));
    session.match();
    const auto second = p.getDynamics().getData();
    CHECK (second.valid && ! sameData (second, first));

    // Restored at once, while the press is still waiting for the solver's thread; and restored
    // when that thread has read my mix and is in the middle of solving.
    for (const auto underWay : { false, true, true })
    {
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (p.getDynamics().getView().solving);

        if (underWay)
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

        const auto stillSolving = p.getDynamics().getView().solving;
        const auto before = juce::Time::getMillisecondCounterHiRes();
        p.setStateInformation (earlier.getData(), static_cast<int> (earlier.getSize()));
        const auto took = juce::Time::getMillisecondCounterHiRes() - before;
        p.getDynamics().update();

        const auto view = p.getDynamics().getView();
        CHECK (view.matched && ! view.solving && view.note == Note::none);
        CHECK (sameData (p.getDynamics().getData(), first));

        // And it stays that state's when the threads have had another turn.
        CHECK (p.getReferences().waitUntilLoaded (30000));
        settle (p);
        CHECK (sameData (p.getDynamics().getData(), first));

        std::printf ("    restored %s: the session's own match is back %.1f ms later\n",
                     ! underWay ? "before the solver's thread took the press up" : (stillSolving ? "with the solve under way" : "as the solve ended"), took);
    }
}

PROREF_TEST (preparingWhileTheSolverGivesIsSafe)
{
    // The host prepares the plug-in again and again while the dynamics' own thread is solving,
    // or has a program on its way to the audio thread. 200 times: MATCH, prepare, a block.
    // Every twentieth time ten seconds of my mix have played first, so that MATCH starts a real
    // solve for the prepare to stop; the other times a match is put in the thread's hands just
    // before, for it to make a program of and give while the prepare runs.
    const auto& m = material();
    const auto mine = part (m.mine, 0, 10 * 48000 + 9600);

    Session session (m.reference);
    auto& p = session.processor;
    session.play (mine);
    session.match();
    const auto first = p.getDynamics().getData();
    CHECK (first.valid);

    auto block = toBuffer (part (m.mine, 30 * 48000, 512));
    const auto fresh = block;
    juce::MidiBuffer midi;
    int started = 0;

    for (int pass = 0; pass < 200; ++pass)
    {
        if (pass % 20 == 0)
            session.play (mine);
        else
            p.getDynamics().setData (pass % 2 == 0 ? first : matched().data);

        if (p.matchNow() == Processor::MatchOutcome::matched && p.getDynamics().getView().solving)
            ++started;

        p.prepareToPlay (rate, pass % 3 == 0 ? 512 : 64);
        block = fresh;
        p.processBlock (block, midi);
        CHECK (allFinite (toStereo (block)));
    }

    CHECK_MSG (started == 10, started << " solves were started");

    // At the end, from a fresh start as the first time: the same of my mix, MATCH, and the same
    // match comes of it and plays. Nothing of the 200 times is left anywhere.
    p.prepareToPlay (rate, 512);
    session.play (mine);
    session.match();
    const auto view = p.getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none);
    CHECK (sameData (p.getDynamics().getData(), first));

    setParameter (p, params::id::dynamicsAmount, 100.0f);
    const auto input = part (m.mine, 20 * 48000, 2 * 48000);
    const auto output = session.play (input);
    CHECK (allFinite (output));
    CHECK_GREATER (largestDifference (output, 48000, delayedBy (input, late), 48000, 48000), 0.01);
}

PROREF_TEST (dynamicsNeverAllocateOnTheAudioThread)
{
    // The audio thread asks for no memory and gives none back, whatever arrives from the
    // dynamics' thread: a first program, another in its place, the other latency mode, no
    // program at all. (What it has finished with goes back to be freed elsewhere.)
    Processor p;
    p.setPlayConfigDetails (2, 2, rate, 512);
    p.prepareToPlay (rate, 512);
    setParameter (p, params::id::dynamicsAmount, 100.0f);

    const auto input = part (material().mine, 5 * 48000, 512 * 40);
    juce::AudioBuffer<float> block (2, 512);
    juce::MidiBuffer midi;
    int position = 0;

    const auto quiet = [&] (const char* when)
    {
        int asked = 0, givenBack = 0;

        for (int n = 0; n < 40; ++n)
        {
            block.copyFrom (0, 0, input.left.data() + position, 512);
            block.copyFrom (1, 0, input.right.data() + position, 512);
            position = (position + 512) % input.size();

            {
                const test::AllocationCount memory;
                p.processBlock (block, midi);
                asked += memory.count();
                givenBack += memory.frees();
            }

            // (The measuring is another thread's work.)
            p.getAnalysis().drain();
        }

        CHECK_MSG (asked == 0 && givenBack == 0, when << ": " << asked << " allocations and " << givenBack << " frees on the audio thread");
    };

    const auto give = [&p] (const DynamicsData& data)
    {
        p.getDynamics().setData (data);
        p.getDynamics().update();
    };

    quiet ("no match yet");
    give (matched().data);
    quiet ("a match arrives");
    give (toneMatched().data);
    quiet ("another takes its place");

    setParameter (p, params::id::latencyMode, 1.0f);
    p.getTone().update();
    p.updateLatency();
    quiet ("to Low latency");
    give (matched().data);
    quiet ("a match arrives in Low latency");

    setParameter (p, params::id::latencyMode, 0.0f);
    p.getTone().update();
    p.updateLatency();
    quiet ("back to Mastering");

    setParameter (p, params::id::dynamicsOn, 0.0f);
    quiet ("power off");
    setParameter (p, params::id::dynamicsOn, 1.0f);
    setParameter (p, params::id::dynamicsAmount, 35.0f);
    quiet ("power on, another Amount");

    p.clearMatch();
    quiet ("CLEAR MATCH");
    give (matched().data);
    quiet ("and a match again");
    CHECK (p.getDynamics().getView().matched);
}

PROREF_TEST (dynamicsRecoverFromSamplesThatAreNotNumbers)
{
    // A burst of samples that are not numbers while a match plays: nothing that is not a
    // number comes out, and three seconds later the output is what it would have been.
    const auto clean = part (material().mine, 8 * 48000, 8 * 48000);
    auto dirty = clean;

    for (size_t n = 96000; n < 96100; ++n)
    {
        dirty.left[n] = n % 3 == 0 ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
        dirty.right[n] = n % 2 == 0 ? -std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
    }

    for (const auto lowLatency : { false, true })
    {
        const auto p = restored (matched().state, lowLatency);
        const auto wanted = throughPlugIn (*p, clean);
        p->prepareToPlay (rate, 512);
        const auto output = throughPlugIn (*p, dirty);

        CHECK (allFinite (output));
        CHECK (! sameBits (wanted, delayedBy (clean, p->getLatencySamples())));

        // Three seconds after the burst has left the plug-in, to the end.
        const auto from = 96100 + p->getLatencySamples() + 3 * 48000, count = clean.size() - from;
        double difference = 0.0, signal = 0.0;

        for (int i = 0; i < count; ++i)
        {
            const auto n = static_cast<size_t> (from + i);
            const auto d = static_cast<double> (output.left[n]) - static_cast<double> (wanted.left[n]);
            difference += d * d;
            signal += static_cast<double> (wanted.left[n]) * static_cast<double> (wanted.left[n]);
        }

        const auto relative = 10.0 * std::log10 (std::max (1.0e-30, difference) / std::max (1.0e-30, signal));
        CHECK_MSG (relative <= -60.0, (lowLatency ? "Low latency" : "Mastering") << ": 3 s after the burst the output is " << relative << " dB from the clean run's");
        std::printf ("    %s: 3 s after a burst that is not numbers the output is %.1f dB from the clean run's (limit -60)\n",
                     lowLatency ? "Low latency" : "Mastering  ", relative);
    }
}

PROREF_TEST (silenceInIsSilenceOutWithDynamics)
{
    // Music, then five seconds of nothing, with a match that turns quiet passages up.
    const auto music = 3 * 48000;
    const auto input = joined (part (material().mine, 12 * 48000, music), silence (5 * 48000));

    for (const auto lowLatency : { false, true })
    {
        const auto p = restored (matched().state, lowLatency);
        const auto output = throughPlugIn (*p, input);

        // Mastering: exactly nothing once the latency and the split's filters' length have
        // passed. Low latency: as good as nothing after two seconds (the tree's filters die away).
        const auto from = lowLatency ? music + 2 * 48000 : music + late + 3072;
        float largest = 0.0f;

        for (int i = from; i < input.size(); ++i)
            largest = std::max ({ largest, std::abs (output.left[static_cast<size_t> (i)]), std::abs (output.right[static_cast<size_t> (i)]) });

        if (lowLatency)
            CHECK_MSG (largest < 1.0e-10f, "Low latency: " << largest << " is still coming out two seconds into the silence");
        else
            CHECK_MSG (largest <= 0.0f, "Mastering: " << largest << " is still coming out");

        std::printf ("    %s: the largest sample from %d samples into the silence on is %g\n", lowLatency ? "Low latency" : "Mastering  ",
                     from - music, static_cast<double> (largest));

        // And there was sound before it, with the match at work on it.
        CHECK_GREATER (rmsDb (output.left, music - 24000, 24000), -60.0);
        CHECK (allFinite (output));
    }
}

PROREF_TEST (theTailTheHostIsToldCoversWhatStillComesOut)
{
    // Loud music that stops dead, with both halves of a match at work. A host that is told of
    // no tail stops calling a plug-in whose input has gone silent, and ends a bounce where the
    // clip ends: what the EQ and the bands still had to give is cut off. Counted from where my
    // mix ends in the output (its own end, as late as the plug-in is), everything is out within
    // the tail the host is told: at the lowest rate, where the tree's filters take the longest
    // to die away, and at 48 kHz, in both modes. With the phase repair at work on a mix whose
    // right channel is upside down, and without it.
    struct Way { bool lowLatency, withPhase; };
    auto longest = 0.0;

    for (const auto sampleRate : { 44100.0, 48000.0 })
    {
        for (const auto& way : { Way { false, false }, Way { false, true }, Way { true, false }, Way { true, true } })
        {
            const auto lowLatency = way.lowLatency;
            Processor p;
            p.setStateInformation (toneMatched().state.getData(), static_cast<int> (toneMatched().state.getSize()));
            setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            setParameter (p, params::id::dynamicsAmount, 100.0f);
            setParameter (p, params::id::toneAmount, 100.0f);
            setParameter (p, params::id::phaseAmount, 100.0f);
            setParameter (p, params::id::phaseOn, way.withPhase ? 1.0f : 0.0f);
            p.setPlayConfigDetails (2, 2, sampleRate, 512);
            p.prepareToPlay (sampleRate, 512);
            CHECK (p.getReferences().waitUntilLoaded (30000));
            settle (p);
            CHECK (p.getTone().getView().matched && p.getDynamics().getView().matched);

            const auto second = static_cast<int> (sampleRate);
            const auto music = way.withPhase ? phaselab::rightInverted (phaselab::mixDown (phaselab::mixParts (sampleRate, 3.0)))
                                             : measure::programNoise (3 * second, 5);
            auto output = throughPlugIn (p, music);
            CHECK (p.getPhase().activity().correcting == (way.withPhase && ! lowLatency));
            output.append (throughPlugIn (p, silence (2 * second)));
            const auto ended = music.size() + p.getLatencySamples();
            auto last = -1, lastOver24Bits = -1;

            for (int i = ended; i < output.size(); ++i)
            {
                const auto size = std::max (std::abs (output.left[static_cast<size_t> (i)]), std::abs (output.right[static_cast<size_t> (i)]));

                if (size > 0.0f)
                    last = i - ended;

                if (size > 6.3e-8f)
                    lastOver24Bits = i - ended;
            }

            const auto tail = static_cast<double> (last + 1) / sampleRate;
            longest = std::max (longest, tail);

            // There is one, and the host is told of all of it.
            CHECK_GREATER (tail, 0.05);
            CHECK_MSG (tail <= p.getTailLengthSeconds(), sampleRate << " Hz, " << (lowLatency ? "Low latency" : "Mastering") << ": something still comes out " << 1000.0 * tail
                                                             << " ms after my mix has ended, and the host is told of " << 1000.0 * p.getTailLengthSeconds() << " ms");
            CHECK (allFinite (output));

            std::printf ("    %5.0f Hz, %s, Phase %s: the last sample over -144 dBFS comes %.1f ms after my mix's end, the last that is not nothing %.1f ms (the host is told %.0f ms)\n",
                         sampleRate, lowLatency ? "Low latency" : "Mastering  ", way.withPhase ? "on " : "off", 1000.0 * (lastOver24Bits + 1) / sampleRate, 1000.0 * tail, 1000.0 * p.getTailLengthSeconds());
        }
    }

    // And no more than it has to be: a host goes on calling a silent plug-in for that long.
    CHECK_LESS (Processor::tailSeconds, 1.5 * longest);

    // Without a match nothing comes after my mix at all, and the host is told the same tail:
    // it asks once, before anybody has pressed anything.
    Processor fresh;
    CHECK_NEAR (fresh.getTailLengthSeconds(), Processor::tailSeconds, 0.0);
}

PROREF_TEST (aBounceUsesTheDynamicsAsTheyAre)
{
    // Offline nothing may lag: MATCH is pressed and the render starts, and the dynamics are in
    // its first block, solved before a sample of it is made. Done twice from the same start, it
    // is the same sound twice: nothing in it depends on how fast another thread was.
    const auto& m = material();
    const auto mine = part (m.mine, 0, 11 * 48000);
    const auto input = part (m.mine, 11 * 48000, 2 * 48000);
    std::array<signals::Stereo, 2> bounces;

    for (auto& bounce : bounces)
    {
        Session session (m.reference);
        auto& p = session.processor;
        setParameter (p, params::id::dynamicsAmount, 100.0f);
        session.play (mine);

        p.setNonRealtime (true);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        bounce = throughPlugIn (p, input);
        p.setNonRealtime (false);

        const auto view = p.getDynamics().getView();
        CHECK (view.matched && ! view.solving);
    }

    // What leaves the plug-in with no match: my mix as it was played, 12286 samples late.
    const auto dry = delayedBy (joined (mine, input), late);
    const auto difference = largestDifference (bounces[0], 0, dry, mine.size(), 4800);
    CHECK_MSG (difference > 1.0e-4, "in its first 100 ms the bounce is " << difference << " from my mix");
    CHECK (sameBits (bounces[0], bounces[1]));
    std::printf ("    in its first 100 ms the bounce is up to %.4f from my mix; the second bounce is the first, bit for bit\n", static_cast<double> (difference));
}

PROREF_TEST (lockedPlugInWithDynamicsIsAsLateAsAnUnlockedOne)
{
    // A session with a dynamics match, opened on a computer that is not activated: the plug-in
    // is its input, bit for bit, and as late as the session's latency mode makes the activated
    // one. Nothing of the match plays.
    const auto input = joined (part (material().mine, 7 * 48000, 2 * 48000), awkwardNoise (24000, 9, false));

    for (const auto lowLatency : { false, true })
    {
        const activationtest::ScratchFolder scratch;
        const auto transport = std::make_shared<activationtest::FakeTransport>();
        const auto activation = std::make_shared<licensing::Activation> (activationtest::testOptions (transport, scratch.file()));

        Processor p (activation);
        CHECK (p.isLocked());
        p.setStateInformation (matched().state.getData(), static_cast<int> (matched().state.getSize()));
        setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        CHECK (p.getDynamics().getView().matched);

        const auto unlocked = restored (matched().state, lowLatency);
        const auto latency = lowLatency ? 0 : late;
        CHECK (p.getLatencySamples() == latency && unlocked->getLatencySamples() == latency);

        if (lowLatency)
        {
            // (Low latency turns the phase of what it passes when it is activated; locked, it
            // does not touch it.)
            CHECK (sameBits (throughPlugIn (p, input), input));
        }
        else
        {
            CHECK (sameBits (throughPlugIn (p, input), delayedBy (input, late)));
            p.prepareToPlay (rate, 64);
            CHECK (sameBits (throughPlugIn (p, input, 64), delayedBy (input, late)));
            p.prepareToPlay (rate, 512);
            CHECK (sameBits (throughPlugIn (p, input, 512, true), delayedBy (input, late)));
        }

        for (const auto gain : p.getBands().getGainsDb())
            CHECK_NEAR (gain, 0.0, 0.0);

        // The activated one plays the match.
        CHECK (! sameBits (throughPlugIn (*unlocked, input), delayedBy (input, latency)));
    }
}

PROREF_TEST (matchReturnsBeforeTheDynamicsAreSolved)
{
    // MATCH does not make the window wait for the solver: the EQ is matched when it returns,
    // and the dynamics are on their way.
    const auto& m = material();
    Session session (m.reference);
    auto& p = session.processor;
    session.play (m.mine);

    auto before = juce::Time::getMillisecondCounterHiRes();
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    const auto pressed = juce::Time::getMillisecondCounterHiRes() - before;

    auto view = p.getDynamics().getView();
    CHECK (p.getTone().getView().matched);
    CHECK (view.solving && ! view.matched && view.note == Note::none);
    CHECK (! p.getDynamics().getData().valid);

    before = juce::Time::getMillisecondCounterHiRes();
    p.getDynamics().update();
    const auto solved = juce::Time::getMillisecondCounterHiRes() - before;

    view = p.getDynamics().getView();
    CHECK (! view.solving && view.matched && view.note == Note::none);
    CHECK (p.getDynamics().getData().valid);
    CHECK (sameData (p.getDynamics().getData(), matched().data));
    std::printf ("    MATCH returned after %.1f ms; the dynamics of 40 s of my mix were solved %.0f ms later\n", pressed, solved);
}

PROREF_TEST (aNewMatchOrAClearStopsAnOlderSolve)
{
    // MATCH to one region of the reference and, before its dynamics are solved, MATCH to
    // another: there is one answer, the second press's. And MATCH, then CLEAR MATCH: there is
    // none. Each both ways: with the first press still waiting for the solver's thread, and with
    // that thread in the middle of solving it.
    const auto& m = material();
    const reference::Region whole {}, chosen { 5.0, 35.0 };

    Session session (m.reference);
    auto& p = session.processor;
    session.play (part (m.mine, 0, 20 * 48000));

    for (const auto underWay : { false, true, true })
    {
        p.getReferences().setRegion (0, whole);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (p.getDynamics().getView().solving);

        if (underWay)
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

        const auto stillSolving = p.getDynamics().getView().solving;
        p.getReferences().setRegion (0, chosen);
        const auto before = juce::Time::getMillisecondCounterHiRes();
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        const auto took = juce::Time::getMillisecondCounterHiRes() - before;
        settle (p);

        const auto view = p.getDynamics().getView();
        CHECK (view.matched && ! view.solving && view.note == Note::none);

        const auto data = p.getDynamics().getData();
        CHECK (data.valid && reference::sameRegion (data.region, chosen));

        // Nothing of the first press turns up later.
        settle (p);
        CHECK (sameData (p.getDynamics().getData(), data));

        // And it is what a press for that region gives when nothing was in its way, from my mix
        // as it is captured now (nothing has played since).
        p.clearMatch();
        session.match();
        CHECK (reference::sameRegion (p.getDynamics().getData().region, chosen));
        CHECK (sameData (p.getDynamics().getData(), data));

        // The whole region gives another answer: the two presses are told apart.
        p.getReferences().setRegion (0, whole);
        session.match();
        CHECK (! sameData (p.getDynamics().getData(), data));

        std::printf ("    MATCH again %s: returned after %.1f ms\n",
                     ! underWay ? "before the solver's thread took the first press up" : (stillSolving ? "with the first solve under way" : "as the first solve ended"), took);
    }

    for (const auto underWay : { false, true, true })
    {
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (p.getDynamics().getView().solving);

        if (underWay)
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

        // (CLEAR MATCH comes back when the solver has let go of what it was at: how long the
        // window waits for that is shown.)
        const auto stillSolving = p.getDynamics().getView().solving;
        const auto before = juce::Time::getMillisecondCounterHiRes();
        p.clearMatch();
        const auto took = juce::Time::getMillisecondCounterHiRes() - before;

        for (int turn = 0; turn < 2; ++turn)
        {
            const auto view = p.getDynamics().getView();
            CHECK (! view.matched && ! view.solving && view.note == Note::none);
            CHECK (! p.getDynamics().getData().valid);
            CHECK (! p.getTone().getView().matched);
            settle (p);
        }

        std::printf ("    CLEAR MATCH %s: returned after %.1f ms\n",
                     ! underWay ? "before the solver's thread took the press up" : (stillSolving ? "with the solve under way" : "as the solve ended"), took);
    }
}

PROREF_TEST (aSessionSavedWhileTheDynamicsAreSolvedHoldsOnePressOfMatch)
{
    // Matched to one reference; then MATCH to another, and before its dynamics are solved the
    // host saves the session (the user's save, or an autosave: it is a second or so that the
    // solver takes). The EQ is the second reference's from the moment of the press. What is
    // saved is that press: its EQ and its dynamics, which the save waits for, and never its EQ
    // with the dynamics of the first, which nobody ever pressed and which would come back as
    // that pair for good.
    const auto& m = material();

    Session session (m.reference);
    auto& p = session.processor;
    session.addSecond (dynamic::steppedNoise (15.0, 31));
    const auto hashOf = [&p] (int slot) { return p.getReferences().getSlot (slot).hash; };
    const auto nameOf = [&p] (int slot) { return p.getReferences().getSlot (slot).name; };
    CHECK (hashOf (0).isNotEmpty() && hashOf (1).isNotEmpty() && hashOf (0) != hashOf (1));

    session.play (part (m.mine, 0, 15 * 48000));

    // Back and forth between the two, each press saved at once: while it still waits for the
    // solver's thread, and with that thread in the middle of solving it.
    int active = 1;

    for (const auto underWay : { false, true, false, true })
    {
        // Where the session stands before the press: matched to the other reference, both halves.
        const auto other = 1 - active;
        p.getReferences().setActive (other);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        session.match();
        CHECK (p.getDynamics().getData().referenceHash == hashOf (other));

        p.getReferences().setActive (active);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (p.getDynamics().getView().solving);
        CHECK (p.getDynamics().getData().referenceHash == hashOf (other));

        if (underWay)
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

        const auto stillSolving = p.getDynamics().getView().solving;
        const auto before = juce::Time::getMillisecondCounterHiRes();
        auto state = saved (p);
        const auto took = juce::Time::getMillisecondCounterHiRes() - before;

        // The save waits for the answer, but keeps the host's message thread no longer than
        // Processor::saveWaitMs. The solve of these fifteen seconds takes a fraction of that.
        // Should the machine be so busy that it does not end in time, the save has waited its
        // whole time and holds the EQ with no dynamics (never those of the other reference);
        // the pair is what is saved once the answer is there. Which of the two it holds, the
        // save itself says: the answer can arrive a moment after the save gave up waiting for
        // it, and the plug-in asked then is no longer solving.
        const auto savedAs = xmlOf (state);
        CHECK (savedAs != nullptr);

        if (savedAs != nullptr && dynamicsIn (*savedAs) == nullptr)
        {
            CHECK_MSG (took >= static_cast<double> (Processor::saveWaitMs) - 1.0, "the save came back after " << took << " ms without the answer");
            const auto early = restored (state);
            CHECK (early->getTone().getMatch().valid && early->getTone().getMatch().referenceName == nameOf (active));
            CHECK (! early->getDynamics().getData().valid);
            CHECK (p.getDynamics().waitForAnswer (60000));
            state = saved (p);
        }

        // The plug-in that was saved has its answer by now, and that is what was saved.
        const auto view = p.getDynamics().getView();
        const auto kept = p.getDynamics().getData();
        CHECK (! view.solving && view.matched && view.note == Note::none);
        CHECK (kept.valid && kept.referenceHash == hashOf (active));

        const auto q = restored (state);
        const auto tone = q->getTone().getMatch();
        const auto loaded = q->getDynamics().getData();
        CHECK_MSG (tone.valid && tone.referenceName == nameOf (active), "the EQ that was saved is matched to \"" << tone.referenceName << "\"");
        CHECK_MSG (loaded.valid && loaded.referenceHash == hashOf (active), "the dynamics that were saved are those of \"" << loaded.referenceName
                                                                              << "\", beside an EQ matched to \"" << tone.referenceName << "\"");
        CHECK (sameData (loaded, kept));
        CHECK (q->getDynamics().getView().referenceName == nameOf (active));

        std::printf ("    saved %s: the save took %.0f ms and holds the EQ and the dynamics of \"%s\"\n",
                     ! underWay ? "before the solver's thread took the press up" : (stillSolving ? "with the solve under way" : "as the solve ended"),
                     took, nameOf (active).toRawUTF8());
        active = other;
    }

    // A press whose reference is still being read from its file: nobody knows how long that
    // takes, and a save does not wait for it. Then the EQ is saved without dynamics (those held
    // are another reference's), and the session opens with the EQ alone. The second reference
    // gets a region here that was never measured, so its dynamics need the audio; whether the
    // file is still being read when the save comes is the machine's affair, and either way the
    // pair that nobody pressed is not what is saved.
    p.getReferences().setActive (1);
    CHECK (p.getReferences().waitUntilLoaded (30000));
    p.getReferences().setRegion (1, { 2.0, 12.0 });
    p.getReferences().setActive (0);
    CHECK (p.getReferences().waitUntilLoaded (30000));
    session.match();
    CHECK (p.getDynamics().getData().referenceHash == hashOf (0));

    p.getReferences().setActive (1);
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);

    const auto before = juce::Time::getMillisecondCounterHiRes();
    const auto state = saved (p);
    const auto took = juce::Time::getMillisecondCounterHiRes() - before;
    const auto stillReading = p.getReferences().getSlot (1).status == reference::ReferenceLibrary::Status::loading;
    const auto waiting = p.getDynamics().getView().solving;

    const auto q = restored (state);
    const auto tone = q->getTone().getMatch();
    const auto loaded = q->getDynamics().getData();
    CHECK (tone.valid && tone.referenceName == nameOf (1));
    CHECK_MSG (! loaded.valid || loaded.referenceHash == hashOf (1), "the dynamics that were saved are those of \"" << loaded.referenceName
                                                                       << "\", beside an EQ matched to \"" << tone.referenceName << "\"");

    // (A save that came back with the file still being read cannot have waited for it.)
    if (stillReading || waiting)
        CHECK (! loaded.valid && ! q->getDynamics().getView().matched);

    std::printf ("    saved with the reference %s: the save took %.0f ms and holds the EQ of \"%s\" and %s\n",
                 stillReading ? "still being read" : "read by then", took, tone.referenceName.toRawUTF8(),
                 loaded.valid ? "its dynamics" : "no dynamics");

    // The plug-in itself gets its dynamics when the file is in, as it always did.
    CHECK (p.getReferences().waitUntilLoaded (30000));
    settle (p);
    CHECK (p.getDynamics().getData().valid && p.getDynamics().getData().referenceHash == hashOf (1));

    // The host prepares the plug-in while a press is being solved (another buffer size, a
    // bounce about to start). My mix as it was captured goes with that, and the solve with it.
    // The press is answered then and there, as one for which too little of my mix had sounded:
    // the EQ is the second reference's, and the dynamics of the first do not stay beside it,
    // neither to play nor to be saved, and the host is told that they went. (Should the
    // solver ever have its answer before the prepare comes, that go shows nothing, and there
    // is another.)
    HostNotices notices (p);
    auto caught = false;

    for (int attempt = 0; attempt < 10 && ! caught; ++attempt)
    {
        session.play (part (m.mine, 0, 15 * 48000));
        p.getReferences().setActive (0);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        session.match();
        CHECK (p.getDynamics().getData().referenceHash == hashOf (0));
        CHECK (deliverMessages());
        notices.take();

        p.getReferences().setActive (1);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        p.prepareToPlay (rate, attempt % 2 == 0 ? 256 : 512);

        const auto kept = p.getDynamics().getData();
        caught = ! (kept.valid && kept.referenceHash == hashOf (1));

        if (! caught)
            continue;

        const auto view = p.getDynamics().getView();
        CHECK (! view.solving && ! view.matched && view.note == Note::needsMyMix);
        CHECK_MSG (! kept.valid, "after the prepare the plug-in plays the dynamics of \"" << kept.referenceName << "\" under an EQ matched to \"" << nameOf (1) << "\"");

        const auto opened = restored (saved (p));
        const auto eq = opened->getTone().getMatch();
        const auto beside = opened->getDynamics().getData();
        CHECK (eq.valid && eq.referenceName == nameOf (1));
        CHECK_MSG (! beside.valid, "the dynamics that were saved after the prepare are those of \"" << beside.referenceName
                                     << "\", beside an EQ matched to \"" << eq.referenceName << "\"");

        // The press was told, and so is what the prepare took away.
        CHECK (deliverMessages());
        CHECK (notices.take() == 2);
        std::printf ("    prepared with the solve under way: the session holds the EQ of \"%s\" and no dynamics\n", eq.referenceName.toRawUTF8());
    }

    CHECK_MSG (caught, "ten times the solver had its answer before the host prepared");
    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (aPressWaitingForItsFileSavesNoDynamicsOfAnotherReference)
{
    // The same with the module by itself, and a reference of which this test says what it is:
    // one whose file is still being read for as long as the test likes. The press waits for
    // it, nobody waits for the press, and what a session would save meanwhile is no dynamics
    // at all when those held belong to another reference or region. Those that play go on
    // playing all the while.
    const auto& held = matched().data;
    CHECK (held.valid && held.referenceHash.isNotEmpty());

    engine::BandEngine bands;
    engine::CaptureBuffer capture;
    juce::CriticalSection takeLock;
    engine::ReferenceTake take;

    bands.prepare (rate, 512);
    capture.prepare (rate);

    const auto mine = part (material().mine, 0, 12 * 48000);

    for (int start = 0; start < mine.size(); start += 4800)
        capture.write (mine.left.data() + start, mine.right.data() + start, 4800);

    DynamicsMatch module (bands, capture,
                          [] { return engine::ToneState {}; },
                          [&takeLock, &take]
                          {
                              const juce::ScopedLock sl (takeLock);
                              return take;
                          },
                          [] (const engine::ReferenceTake&, const engine::ReferenceMeasures&) {});
    module.prepare (rate);

    // The reference there is from here on: this file and region, still being read.
    const auto readingStill = [&takeLock, &take] (const juce::String& hash, reference::Region region)
    {
        const juce::ScopedLock sl (takeLock);
        take = {};
        take.slot = 1;
        take.loading = true;
        take.name = "still being read";
        take.hash = hash;
        take.region = region;
    };

    struct Press { const char* what; juce::String hash; reference::Region region; bool saved; };
    const reference::Region other { 3.0, 9.0 };
    CHECK (! reference::sameRegion (other, held.region));

    for (const auto& press : { Press { "another reference", "the hash of another file", held.region, false },
                               Press { "another region of the same reference", held.referenceHash, other, false },
                               Press { "the same reference and region", held.referenceHash, held.region, true } })
    {
        module.setData (held);
        module.update();
        CHECK (module.getView().matched && sameData (module.getDataForState(), held));

        readingStill (press.hash, press.region);
        module.startMatch ("still being read", press.hash, press.region);

        // Whoever calls in is not kept waiting for the file, however often it asks.
        for (int turn = 0; turn < 3; ++turn)
        {
            module.update();
            const auto view = module.getView();
            CHECK_MSG (view.solving && view.note == Note::none, press.what);
            CHECK_MSG (sameData (module.getData(), held), press.what << ": what plays is no longer the match that was there");

            const auto forState = module.getDataForState();
            CHECK_MSG (forState.valid == press.saved, press.what << ": a session saved now would hold " << (forState.valid ? "the dynamics that are held" : "no dynamics"));
            CHECK (! forState.valid || sameData (forState, held));
        }

        // The press is taken back: what is held is what a session saves again.
        module.setData (held);
        CHECK (! module.getView().solving && sameData (module.getDataForState(), held));
    }

    // And with nothing held there is nothing to save, waiting or not.
    module.clearMatch();
    readingStill ("the hash of another file", held.region);
    module.startMatch ("still being read", "the hash of another file", held.region);
    module.update();
    CHECK (module.getView().solving && ! module.getDataForState().valid && ! module.getData().valid);
    module.clearMatch();
    CHECK (! module.getView().solving);
}

PROREF_TEST (waitingForTheAnswerOfAPressHasAnEnd)
{
    // A session being saved waits for the dynamics of a press that are still being solved, so
    // that what it saves is the press. It waits on the host's message thread, though, and a
    // solve takes as long as the sample rate and the machine make it: so the wait has an end
    // that the caller sets. The module by itself here, with a reference that this test hands
    // out, and with the solver's thread stopped in the middle of a press for as long as the
    // test likes: nothing depends on how fast the machine is.
    const auto& held = matched().data;
    CHECK (held.valid && held.referenceHash.isNotEmpty());

    engine::BandEngine bands;
    engine::CaptureBuffer capture;
    juce::CriticalSection takeLock;
    engine::ReferenceTake take;
    juce::WaitableEvent goOn (true);
    std::atomic<bool> stopped { false };
    std::atomic<int> changes { 0 };

    bands.prepare (rate, 512);
    capture.prepare (rate);

    const auto mine = part (material().mine, 0, 20 * 48000);
    const auto play = [&capture, &mine]
    {
        for (int start = 0; start < mine.size(); start += 4800)
            capture.write (mine.left.data() + start, mine.right.data() + start, 4800);
    };

    play();

    DynamicsMatch module (bands, capture,
                          [] { return engine::ToneState {}; },
                          [&takeLock, &take, &goOn, &stopped]
                          {
                              // Whoever asks while the test says so is kept here: the press it
                              // is at work on has no answer until it is let go.
                              if (stopped.load())
                                  goOn.wait (60000);

                              const juce::ScopedLock sl (takeLock);
                              return take;
                          },
                          [] (const engine::ReferenceTake&, const engine::ReferenceMeasures&) {});
    module.onDataChange = [&changes] { ++changes; };
    module.prepare (rate);

    const juce::String otherHash ("the hash of another file");
    const reference::Region region {};
    const auto measured = dsp::measureReference (dynamic::seriesOf (material().reference, dsp::SeriesWriter::Split::fir));
    CHECK (measured.valid);

    const auto thereIs = [&takeLock, &take, &otherHash, region] (bool loading, const dsp::ReferenceDynamics& dynamics)
    {
        const juce::ScopedLock sl (takeLock);
        take = {};
        take.slot = 1;
        take.loading = loading;
        take.name = "another";
        take.hash = otherHash;
        take.region = region;
        take.dynamics = dynamics;
    };

    const auto letGo = [&goOn, &stopped]
    {
        stopped.store (false);
        goOn.signal();
    };

    // 1. A press whose solve does not end: the wait comes back when its time is up, not before
    // and not much after, and says that there is no answer. A session saved now holds no
    // dynamics (those held are another reference's); what plays goes on playing.
    module.setData (held);
    module.update();
    thereIs (false, measured);
    goOn.reset();
    stopped.store (true);
    module.startMatch ("another", otherHash, region);

    auto before = juce::Time::getMillisecondCounterHiRes();
    CHECK (! module.waitForAnswer (40));
    auto took = juce::Time::getMillisecondCounterHiRes() - before;
    CHECK_MSG (took >= 39.0 && took < 20000.0, "a wait of 40 ms at the most came back after " << took << " ms");
    CHECK (module.getView().solving && ! module.getDataForState().valid && sameData (module.getData(), held));
    std::printf ("    a solve that does not end: the wait of 40 ms came back after %.1f ms\n", took);

    // 2. The host prepares meanwhile, and my mix as it was captured goes first. The solver,
    // let go, finds nothing to read: the press is answered without dynamics for want of my
    // mix, those of the other reference go, and whoever listens is told.
    //
    // (The answer is in a moment before whoever listens is told: the solver's thread tells
    // with none of the data's locks held. update() comes back when that thread is through
    // with the press, the telling included, and only then is the telling counted. Here and
    // below.)
    changes.store (0);
    capture.prepare (rate);
    letGo();
    CHECK (module.waitForAnswer (60000));
    module.update();

    auto view = module.getView();
    CHECK (! view.solving && ! view.matched && view.note == Note::needsMyMix);
    CHECK_MSG (! module.getData().valid, "with my mix gone the module still plays the dynamics of \"" << module.getData().referenceName << "\"");
    CHECK (changes.load() == 1);

    // 3. A press whose reference is still being read from its file: nobody knows how long that
    // takes, and the wait does not last its ten seconds. It comes back as soon as the solver's
    // thread has seen how things stand.
    play();
    module.setData (held);
    module.update();
    thereIs (true, {});
    module.startMatch ("another", otherHash, region);

    before = juce::Time::getMillisecondCounterHiRes();
    CHECK (! module.waitForAnswer (10000));
    took = juce::Time::getMillisecondCounterHiRes() - before;
    CHECK_MSG (took < 5000.0, "the wait for a press whose file is still being read came back after " << took << " ms");
    CHECK (module.getView().solving && ! module.getDataForState().valid && sameData (module.getData(), held));
    std::printf ("    a press whose file is still being read: the wait of ten seconds came back after %.1f ms\n", took);

    // 4. The file is in. As soon as the solver's thread has seen that (asked until it has,
    // never for a set time), the wait lasts until the solve ends, and says so.
    changes.store (0);
    thereIs (false, measured);
    auto answered = false;

    for (const auto deadline = juce::Time::getMillisecondCounter() + 60000u; ! answered && juce::Time::getMillisecondCounter() < deadline;)
        answered = module.waitForAnswer (60000);

    CHECK (answered);
    module.update();

    view = module.getView();
    const auto data = module.getData();
    CHECK (! view.solving && view.matched && view.note == Note::none);
    CHECK (data.valid && data.referenceHash == otherHash && sameData (module.getDataForState(), data));
    CHECK (changes.load() == 1);

    // And with no press to answer there is nothing to wait for.
    before = juce::Time::getMillisecondCounterHiRes();
    CHECK (module.waitForAnswer (60000));
    CHECK (juce::Time::getMillisecondCounterHiRes() - before < 30000.0);

    letGo();
}

PROREF_TEST (aSaveNeverKeepsTheHostForAWholeLongSolve)
{
    // The same from the host's side, where the solve is longest: a minute of my mix at
    // 192 kHz, which the solver's thread is at for about six seconds (the stereo match is
    // solved in the same job; three, before there was one). MATCH, and the host
    // saves at once (an undo step, an autosave, or because the plug-in has just told it that
    // the session changed). The save keeps the host's message thread for Processor::saveWaitMs
    // at the most. If the dynamics are there by then, the session holds the press whole. If
    // not, it holds the press's EQ and no dynamics, the host is told again when they arrive,
    // and a save then holds the two. (A fast machine may solve within the time: then the
    // first is what this shows. The time itself is taken up to three times and the best
    // counts, so that a moment in which this thread did not run is not taken for a long wait.)
    constexpr double fast = 192000.0;
    const auto& m = material();

    Session session (m.reference);
    auto& p = session.processor;
    p.setPlayConfigDetails (2, 2, fast, 512);
    p.prepareToPlay (fast, 512);
    CHECK (p.getReferences().waitUntilLoaded (60000));

    const auto mine = dynamic::steppedNoise (20.0, 7, fast);

    for (int turn = 0; turn < 3; ++turn)
        session.play (mine);

    CHECK_GREATER (p.getAnalysis().getRawCapture().getSeconds(), 59.0);

    HostNotices notices (p);
    const auto name = p.getReferences().getSlot (0).name;
    const auto limit = static_cast<double> (Processor::saveWaitMs) + 500.0;
    auto best = std::numeric_limits<double>::max();

    for (int attempt = 0; attempt < 3 && best > limit; ++attempt)
    {
        // (A region of the reference that has not been measured yet: the press has that to
        // do as well, as the first press on a reference just loaded has.)
        p.clearMatch();
        p.getReferences().setRegion (0, { 0.0, 39.0 - attempt });
        CHECK (deliverMessages());
        notices.take();

        const auto pressed = juce::Time::getMillisecondCounterHiRes();
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (notices.take() == 1);

        const auto before = juce::Time::getMillisecondCounterHiRes();
        const auto state = saved (p);
        const auto took = juce::Time::getMillisecondCounterHiRes() - before;
        best = std::min (best, took);

        // What was saved: the press's EQ in any case, and its dynamics, or none if the save
        // had waited its whole time for them.
        auto whole = false;

        {
            const auto xml = xmlOf (state);
            CHECK (xml != nullptr);

            if (xml != nullptr)
            {
                const auto* match = xml->getChildByName ("Match");
                const auto* dynamics = dynamicsIn (*xml);
                whole = dynamics != nullptr;
                CHECK (match != nullptr && match->getStringAttribute ("name") == name);
                CHECK (dynamics == nullptr || dynamics->getStringAttribute ("reference") == name);
                CHECK_MSG (whole || took >= static_cast<double> (Processor::saveWaitMs) - 1.0, "the save came back after " << took << " ms without the dynamics");
            }
        }

        // The answer, when it comes, is told to the host as after any press, and is saved then.
        // (The solver's thread sends its word to the message thread a moment after the answer
        // is in: update() comes back when it has, and then the message loop has it to deliver.)
        CHECK (p.getDynamics().waitForAnswer (120000));
        const auto solved = juce::Time::getMillisecondCounterHiRes() - pressed;
        p.getDynamics().update();
        CHECK (p.getDynamics().getData().valid);
        CHECK (deliverMessages());
        CHECK (notices.take() == 1);

        const auto xml = xmlOf (saved (p));
        CHECK (xml != nullptr && dynamicsIn (*xml) != nullptr);

        std::printf ("    192 kHz, a minute of my mix: the solve took %.0f ms; the save right after the press took %.0f ms and holds the EQ and %s\n",
                     solved, took, whole ? "the dynamics" : "no dynamics, which the host was told of when they came");
    }

    CHECK_MSG (best <= limit, "the save kept the host for " << best << " ms (limit " << limit << ")");
    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (hostIsToldWhenTheMatchChanges)
{
    // A host asks whether to save a project by what its plug-ins have told it. A match is no
    // parameter: MATCH, the dynamics that arrive a second later from the solver's thread, and
    // CLEAR MATCH each change what the session saves, and each is told, on the message thread.
    // A session being restored is the host's own doing and is told nothing: a project that
    // was only opened is not one with changes to save.
    const auto& m = material();
    Session session (m.reference);
    auto& p = session.processor;
    HostNotices notices (p);

    // Nothing to match from yet: nothing has changed, and nothing is told.
    CHECK (p.matchNow() == Processor::MatchOutcome::needsAudio);
    p.clearMatch();
    session.play (part (m.mine, 0, 12 * 48000));
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    // MATCH: the EQ is made, and told at once. The dynamics are left to the solver's own thread
    // here, as in a session: told when they are there, by way of the message thread. (This
    // once that thread is waited for: the message loop runs until it has told, or half a
    // minute has gone by. Never for a set time.)
    const auto empty = saved (p);
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);

    const auto deadline = juce::Time::getMillisecondCounter() + 30000u;

    while (notices.stateChanges.load() == 0 && juce::Time::getMillisecondCounter() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (2);

    CHECK (p.getDynamics().getData().valid && ! p.getDynamics().getView().solving);
    CHECK (deliverMessages());
    CHECK (notices.take() == 1);
    const auto matchedState = saved (p);
    CHECK (empty.getSize() < matchedState.getSize());

    // The same with the solve finished on this thread (a bounce, a save): it is still told
    // through the message thread's queue, never from inside the call that finished it.
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);
    settle (p);
    CHECK (p.getDynamics().getData().valid);
    CHECK (notices.stateChanges.load() == 0);
    CHECK (deliverMessages());
    CHECK (notices.take() == 1);

    // A knob is a parameter, and the host hears of those by itself.
    setParameter (p, params::id::dynamicsAmount, 77.0f);
    setParameter (p, params::id::latencyMode, 1.0f);
    settle (p);
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    // CLEAR MATCH: told. Again, with nothing left to clear: not.
    p.clearMatch();
    CHECK (notices.take() == 1);
    p.clearMatch();
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    // The host restores a session, with a match in it and with none; and once in the middle of
    // a solve, which the restore stops. Nothing is told.
    for (const auto* state : { &matchedState, &empty, &matchedState })
    {
        p.setStateInformation (state->getData(), static_cast<int> (state->getSize()));
        CHECK (p.getReferences().waitUntilLoaded (30000));
        settle (p);
        CHECK (deliverMessages());
        CHECK (p.getDynamics().getView().matched == (state == &matchedState));
        CHECK_MSG (notices.stateChanges.load() == 0, "a restore told the host " << notices.stateChanges.load() << " times that the session had changed");
    }

    session.play (part (m.mine, 12 * 48000, 12 * 48000));
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);
    CHECK (p.getDynamics().getView().solving);
    p.setStateInformation (empty.getData(), static_cast<int> (empty.getSize()));
    CHECK (p.getReferences().waitUntilLoaded (30000));
    settle (p);
    CHECK (deliverMessages());
    CHECK (! p.getDynamics().getView().matched && ! p.getDynamics().getView().solving);
    CHECK (notices.take() == 0);

    // The host was never told from any thread but the message thread.
    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (hostIsToldWhenASolveEndsWithoutDynamics)
{
    // Matched to one reference; then MATCH to another whose file is gone and whose levels were
    // never measured. The press is told (the EQ is the second's now). A moment later the solver
    // finds that it cannot match the dynamics, and those of the first go: the session saves
    // something else again, and the host is told again. With no dynamics to lose, it is not.
    const auto& m = material();

    Session session (m.reference);
    auto& first = session.processor;
    const auto other = session.addSecond (dynamic::steppedNoise (15.0, 31));
    first.getReferences().setActive (0);
    CHECK (first.getReferences().waitUntilLoaded (30000));
    session.play (part (m.mine, 0, 15 * 48000));
    session.match();

    const auto xml = xmlOf (saved (first));
    CHECK (xml != nullptr);

    if (xml == nullptr)
        return;

    forgetReferenceDynamics (*xml);
    CHECK (other.moveFileTo (session.temp.file ("moved away.wav")));

    const auto p = restored (stateOf (*xml));
    HostNotices notices (*p);
    CHECK (p->getDynamics().getView().matched);
    p->getReferences().setActive (1);
    CHECK (p->getReferences().waitUntilLoaded (30000));
    heard (*p, part (m.mine, 25 * 48000, 12 * 48000));
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    for (const auto hadDynamics : { true, false })
    {
        CHECK (p->getDynamics().getData().valid == hadDynamics);
        CHECK (p->matchNow() == Processor::MatchOutcome::matched);
        CHECK (notices.take() == 1);

        settle (*p);
        CHECK (! p->getDynamics().getData().valid);
        CHECK (p->getDynamics().getView().note == Note::needsReferenceAudio);
        CHECK (notices.stateChanges.load() == 0);
        CHECK (deliverMessages());
        CHECK_MSG (notices.take() == (hadDynamics ? 1 : 0), "with " << (hadDynamics ? "dynamics" : "no dynamics") << " to lose");
    }

    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (latencyIsRightWhenTheHostPreparesOnAThreadOfItsOwn)
{
    // Some hosts prepare a plug-in from a thread that is not the message thread. The message
    // thread may be in the middle of telling the host the latency just then (a latency mode
    // that changed, a session restored from another thread): it has read the rate from before,
    // and what it tells the host last is the latency at that rate. So a prepare from another
    // thread has the message thread tell it once more, for the rate that stands.
    Processor p;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    CHECK (p.getLatencySamples() == late);

    std::thread host ([&p]
    {
        p.setPlayConfigDetails (2, 2, 96000.0, 512);
        p.prepareToPlay (96000.0, 512);
    });

    host.join();
    CHECK (p.getLatencySamples() == 24574);

    // The update that had read 48 kHz comes in last.
    p.setLatencySamples (late);
    CHECK (deliverMessages());
    CHECK_MSG (p.getLatencySamples() == 24574, "at 96 kHz the host is left with a latency of " << p.getLatencySamples());
}

PROREF_TEST (latencyIsToldByOneThreadAtATime)
{
    // The host's wrapper keeps the latency in a plain number, and tells the host from whichever
    // thread sets it. With a host that prepares on a thread of its own, that thread and the
    // message thread (a latency mode that changed) must not be at it together. Here the host's
    // thread is kept in the middle of telling for as long as the test likes, and the message
    // thread comes to report meanwhile: it does not join in, does not wait and does not keep
    // coming round, and reports when its turn comes, for the rate and the mode that stand then.
    struct Told final : juce::AudioProcessorListener
    {
        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}

        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
        {
            if (! details.latencyChanged)
                return;

            if (inside.fetch_add (1) > 0)
                ++together;

            if (! juce::MessageManager::getInstance()->isThisTheMessageThread())
            {
                reached.signal();
                goOn.wait (60000);
            }

            --inside;
        }

        std::atomic<int> inside { 0 }, together { 0 };
        juce::WaitableEvent reached { true }, goOn { true };
    };

    Processor p;
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    CHECK (p.getLatencySamples() == late);

    Told told;
    p.addListener (&told);

    std::thread host ([&p]
    {
        p.setPlayConfigDetails (2, 2, 96000.0, 512);
        p.prepareToPlay (96000.0, 512);
    });

    CHECK (told.reached.wait (60000));
    CHECK (p.getLatencySamples() == 24574);

    // The latency mode changes now, and the message thread comes to report it.
    setParameter (p, params::id::latencyMode, 1.0f);
    const auto before = juce::Time::getMillisecondCounterHiRes();
    p.updateLatency();
    const auto took = juce::Time::getMillisecondCounterHiRes() - before;
    CHECK_MSG (told.together.load() == 0, "two threads were telling the host its latency at once");
    CHECK_MSG (took < 30000.0, "the message thread waited " << took << " ms for the host's thread");
    CHECK (p.getLatencySamples() == 24574);

    // The message thread has other work meanwhile, and the plug-in sends for it too: the EQ's
    // thread does when it sees the new mode (done here, now). The message loop has its turn
    // and comes back with the host's thread still where it was, and with nothing left that
    // it would have to come round for. (It sent for itself once, each time it found the
    // other at it: on Linux the loop then did not come back before the host's thread was let
    // go, and elsewhere it came back and was sent for again at once, for as long as that
    // took, with a whole core.)
    p.getTone().update();
    CHECK (deliverMessages());
    CHECK_MSG (told.inside.load() == 1, "the message loop came back only when the host's thread had been let go");
    CHECK_MSG (! p.hasMessagePending(), "the message thread sends for itself for as long as the host's thread is telling");
    CHECK (told.together.load() == 0);
    CHECK (p.getLatencySamples() == 24574);

    told.goOn.signal();
    host.join();

    // Its turn: Low latency at 96 kHz.
    const auto wanted = Processor::latencyFor (96000.0, true);
    CHECK (wanted != 24574);
    CHECK (deliverMessages());
    CHECK_MSG (p.getLatencySamples() == wanted, "in Low latency at 96 kHz the host is left with a latency of " << p.getLatencySamples() << ", not " << wanted);
    CHECK (told.together.load() == 0);
    CHECK (! p.hasMessagePending());

    // Whoever gives way is not forgotten, and it is the one who was at it that sees to that.
    // A latency that is not the right one is put in by hand (as an update that had read an
    // older rate leaves it), a thread that is not the message thread reports, and is kept in
    // the middle of telling. The mode goes back to Mastering, the message thread comes by,
    // finds the other at it and goes away. No prepare follows this time and the EQ's thread
    // has sent its one message: nobody else will ask again. The thread that was at it sends
    // for the message thread when it lets go, and the host is told the latency of Mastering.
    told.reached.reset();
    told.goOn.reset();
    p.setLatencySamples (24574);

    std::thread other ([&p] { p.updateLatency(); });

    CHECK (told.reached.wait (60000));
    CHECK (p.getLatencySamples() == wanted);

    setParameter (p, params::id::latencyMode, 0.0f);
    p.getTone().update();
    CHECK (deliverMessages());
    CHECK_MSG (told.inside.load() == 1, "the message loop came back only when the other thread had been let go");
    CHECK_MSG (! p.hasMessagePending(), "the message thread sends for itself for as long as the other thread is telling");
    CHECK (p.getLatencySamples() == wanted);

    told.goOn.signal();
    other.join();
    CHECK_MSG (p.hasMessagePending(), "the thread that was telling the host has not sent for the message thread, which had come by meanwhile");
    CHECK (deliverMessages());
    CHECK_MSG (p.getLatencySamples() == 24574, "back in Mastering at 96 kHz the host is left with a latency of " << p.getLatencySamples());
    CHECK (told.together.load() == 0);
    CHECK (! p.hasMessagePending());
    p.removeListener (&told);
}

PROREF_TEST (latencyIsRightWhenTheModeGoesAndComesBackAtOnce)
{
    // The EQ's thread looks at the latency mode every 15 ms, and asks for the host to be told
    // when the mode is not the one it last made its filter for. Automation, or a control
    // surface, can take the mode to the other value and back between two looks, and the
    // message thread can come by in between for something else (here the session changed, as
    // when the dynamics of a MATCH arrive): it tells the host the latency of the mode at
    // that moment. The EQ's thread then finds the mode it has its filter for. By that alone
    // nobody asked again, and the host kept the other mode's latency for good: at 96 kHz it
    // was told 0 samples while the plug-in was 12286 late. So a look also asks whenever the
    // mode is not the one the host was last told a latency for.
    Processor p;
    p.setPlayConfigDetails (2, 2, 96000.0, 512);
    p.prepareToPlay (96000.0, 512);
    CHECK (deliverMessages());
    CHECK (p.getLatencySamples() == 24574);

    const auto lowLatency = Processor::latencyFor (96000.0, true);
    CHECK (lowLatency != 24574);

    // There and back, with the message thread's visit in between.
    const auto thereAndBack = [&p] (float there, float back, int latencyThere)
    {
        setParameter (p, params::id::latencyMode, there);

        std::thread other ([&p] { p.noteStateChange(); });
        other.join();
        CHECK (deliverMessages());
        CHECK_MSG (p.getLatencySamples() == latencyThere, "the visit in between left the host with a latency of " << p.getLatencySamples());

        setParameter (p, params::id::latencyMode, back);
    };

    // From Mastering, three times, and from Low latency, three times. The EQ's thread is not
    // held back here: once in a while its own look falls between the two changes, and then
    // it sees both and asks as it always did. Its look after them is done here, now.
    for (int round = 0; round < 6; ++round)
    {
        const auto fromLow = round >= 3;

        if (round == 3)
        {
            setParameter (p, params::id::latencyMode, 1.0f);
            p.getTone().update();
            CHECK (deliverMessages());
            CHECK (p.getLatencySamples() == lowLatency);
        }

        thereAndBack (fromLow ? 0.0f : 1.0f, fromLow ? 1.0f : 0.0f, fromLow ? 24574 : lowLatency);
        p.getTone().update();
        CHECK (deliverMessages());

        const auto wanted = fromLow ? lowLatency : 24574;
        CHECK_MSG (p.getLatencySamples() == wanted, "round " << round << ": the mode went and came back, and the host is left with a latency of "
                                                        << p.getLatencySamples() << ", not " << wanted);
        CHECK_MSG (! p.hasMessagePending(), "round " << round << ": the host has been told, and the message thread is still sent for");
    }

    // In a host nobody does the EQ's thread's look for it: the thread itself asks, at its
    // next look. Asked here until the host has been told, with the message loop running.
    thereAndBack (0.0f, 1.0f, 24574);

    for (const auto deadline = juce::Time::getMillisecondCounter() + 60000u;
         p.getLatencySamples() != lowLatency && juce::Time::getMillisecondCounter() < deadline;)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (2);

    CHECK_MSG (p.getLatencySamples() == lowLatency, "left to the EQ's thread, the host keeps a latency of " << p.getLatencySamples() << " in Low latency");
}

PROREF_TEST (latencyIsRightWhenTheModeChangesInTheMiddleOfAPrepare)
{
    // A prepare tells the host the latency first and prepares the EQ afterwards. A latency
    // mode that changes in between (automation, from a thread of the host's) is taken in by
    // the EQ as it is prepared: its thread never sees a change, and asks for nothing. A
    // prepare on a host's own thread has the message thread report once more at its end. A
    // prepare on the message thread did not report again, and the host kept the latency of
    // the mode from before: at 96 kHz it was told 12286 samples while an impulse came out 0
    // late. Here the mode changes from another thread while the host is being told, which
    // is inside that gap, and the latency is right when the prepare returns: an offline
    // bounce may follow at once, before the message loop has had a turn.
    struct Told final : juce::AudioProcessorListener
    {
        explicit Told (Processor& proc) : p (proc) {}

        void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override {}

        void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
        {
            if (! details.latencyChanged || ! armed.exchange (false))
                return;

            std::thread surface ([this]
            {
                if (auto* mode = p.getState().getParameter (params::id::latencyMode))
                    mode->setValueNotifyingHost (1.0f);      // Low latency
            });

            surface.join();
        }

        Processor& p;
        std::atomic<bool> armed { false };
    };

    const auto isLowLatency = [] (Processor& plugIn)
    {
        return plugIn.getState().getRawParameterValue (params::id::latencyMode)->load() > 0.5f;
    };

    // The first prepare of a plug-in: its EQ's thread is not running yet.
    Processor p;
    Told told (p);
    p.addListener (&told);
    told.armed.store (true);
    p.setPlayConfigDetails (2, 2, 96000.0, 512);
    p.prepareToPlay (96000.0, 512);
    CHECK_MSG (! told.armed.load(), "the host was not told a latency in the prepare, so the mode did not change in it");
    CHECK (isLowLatency (p));

    auto wanted = Processor::latencyFor (96000.0, true);
    CHECK (wanted != 24574);
    CHECK_MSG (p.getLatencySamples() == wanted, "the first prepare, at 96 kHz, leaves the host with a latency of " << p.getLatencySamples()
                                                    << " in Low latency, not " << wanted);

    // The plug-in is as late as the host was told: not matched, an impulse is all that comes out.
    {
        signals::Stereo impulse;
        impulse.left.assign (static_cast<size_t> (24574 + 4096), 0.0f);
        impulse.right = impulse.left;
        impulse.left[100] = 0.5f;
        impulse.right[100] = -0.25f;
        CHECK_MSG (sameBits (throughPlugIn (p, impulse), delayedBy (impulse, p.getLatencySamples())),
                   "the host was told " << p.getLatencySamples() << " samples, and the plug-in is not as late as that");
    }

    // Nothing is left to be told. (The EQ's thread may have looked before the prepare had
    // reported again, and sent for the message thread: its look is done here once more, so
    // that one of its own is not still on its way when the message loop has had its turn.)
    p.getTone().update();
    CHECK (deliverMessages());
    CHECK (p.getLatencySamples() == wanted);
    CHECK (! p.hasMessagePending());

    // A later prepare, with the EQ's thread running. Back in Mastering first.
    setParameter (p, params::id::latencyMode, 0.0f);
    p.getTone().update();
    CHECK (deliverMessages());
    CHECK (p.getLatencySamples() == 24574);

    told.armed.store (true);
    p.setPlayConfigDetails (2, 2, 48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    CHECK_MSG (! told.armed.load(), "the host was not told a latency in the prepare, so the mode did not change in it");
    CHECK (isLowLatency (p));

    wanted = Processor::latencyFor (48000.0, true);
    CHECK (wanted != late);
    CHECK_MSG (p.getLatencySamples() == wanted, "a later prepare, at 48 kHz, leaves the host with a latency of " << p.getLatencySamples()
                                                    << " in Low latency, not " << wanted);
    p.getTone().update();
    CHECK (deliverMessages());
    CHECK (p.getLatencySamples() == wanted);
    CHECK (! p.hasMessagePending());
    p.removeListener (&told);
}

PROREF_TEST (dynamicsFollowAToneChangeWithoutANewMatch)
{
    // Matched with the EQ at half its Amount; then, while the plug-in runs, the EQ is turned all
    // the way up, and MATCH is not pressed again. The EQ moves each band's level, and the
    // dynamics move their curves with it. Two guard rails, on my mix: each band stays as loud as
    // the EQ alone makes it, and still comes most of the way to how the reference's levels move.
    const auto& m = material();
    const auto p = restored (toneMatched().state);
    CHECK_NEAR (p->getState().getRawParameterValue (params::id::toneAmount)->load(), 50.0, 0.0);

    for (const auto toneAmount : { 50.0f, 100.0f })
    {
        // The knob is turned, and the two threads have their turn, as they do within a few
        // milliseconds. Nothing is prepared again: the plug-in goes on playing.
        setParameter (*p, params::id::toneAmount, toneAmount);
        setParameter (*p, params::id::dynamicsOn, 1.0f);
        settle (*p);
        warm (*p);
        const auto output = heardInStep (*p, m.mine);

        // The EQ alone: in Mastering the power key leaves the bands exactly as they are.
        setParameter (*p, params::id::dynamicsOn, 0.0f);
        warm (*p);
        const auto eqAlone = heardInStep (*p, m.mine);

        const Heard out (output, toneMaterial().referenceLevels, eqAlone);

        for (size_t b = 0; b < numBands; ++b)
        {
            CHECK_MSG (std::abs (out.louderDb[b]) <= 0.5, "Tone " << toneAmount << " %, band " << b + 1 << " comes out " << out.louderDb[b]
                                                              << " dB louder than the EQ alone makes it (limit 0.5)");
            CHECK_MSG (out.fall (b) >= 0.70, "Tone " << toneAmount << " %, band " << b + 1 << ": the distance falls from " << out.before[b] << " to "
                                                 << out.distance[b] << " dB, " << 100.0 * out.fall (b) << " % (limit 70)");
        }

        std::printf ("    Tone %3.0f %% (%s): the distance falls %.1f %.1f %.1f %.1f %%; the bands come out %+.3f %+.3f %+.3f %+.3f dB louder than the EQ alone makes them\n",
                     static_cast<double> (toneAmount), toneAmount < 75.0f ? "as matched" : "turned up after MATCH",
                     100.0 * out.fall (0), 100.0 * out.fall (1), 100.0 * out.fall (2), 100.0 * out.fall (3),
                     out.louderDb[0], out.louderDb[1], out.louderDb[2], out.louderDb[3]);
    }

    // What the EQ did to the bands between the two: without the dynamics' following it, each
    // band would be read that far from where it stands.
    const auto half = toneMatched().data.eqShift;
    std::printf ("    (at the match the EQ, at 50 %%, moved the bands by %+.2f %+.2f %+.2f %+.2f dB)\n",
                 0.01 * half[0][0], 0.01 * half[1][0], 0.01 * half[2][0], 0.01 * half[3][0]);
}

PROREF_TEST (tenSecondsOfMyMixThroughTheEqAreEnoughForTheDynamics)
{
    // The dynamics ask for ten seconds of my mix, and ten seconds are enough: exactly ten, with
    // the EQ in and all the way up, at both families of sample rates. (The solver hears my mix
    // through the EQ, whose filter is 85 ms late. Were that not made up for, ten seconds would
    // come out of it as 9.915 s and every band would be too short to match: see below.) One
    // block of the capture less, and MATCH says that the dynamics need more of my mix.
    for (const auto sampleRate : { 48000.0, 44100.0 })
    {
        const auto perBlock = static_cast<int> (sampleRate / 50.0);         // the capture keeps blocks of 20 ms
        const auto tenSeconds = 500 * perBlock;

        const files::TempFolder temp;
        const auto file = temp.file ("reference.wav");
        CHECK (files::write (file, toneMaterial().reference, sampleRate));

        Processor p;
        setParameter (p, params::id::toneAmount, 100.0f);
        setParameter (p, params::id::dynamicsAmount, 100.0f);
        setParameter (p, params::id::stereoOn, 0.0f);
        p.setPlayConfigDetails (2, 2, sampleRate, 512);
        p.prepareToPlay (sampleRate, 512);
        p.getReferences().load (0, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));

        // One block short of ten seconds: the EQ is matched, the dynamics are not.
        heard (p, part (material().mine, 0, tenSeconds - perBlock));
        CHECK_NEAR (p.getAnalysis().getRawCapture().getSeconds(), 9.98, 1.0e-9);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (! p.getDynamics().getView().solving);        // said at once: nothing is tried first
        settle (p);

        auto view = p.getDynamics().getView();
        CHECK (p.getTone().getView().matched);
        CHECK_MSG (! view.matched && ! view.solving && view.note == Note::needsMyMix && view.noteSerial == 1, sampleRate << " Hz, 9.98 s");

        // That block more: ten seconds, and every band is matched.
        heard (p, part (material().mine, tenSeconds - perBlock, perBlock));
        CHECK_NEAR (p.getAnalysis().getRawCapture().getSeconds(), 10.0, 1.0e-9);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        CHECK (p.getDynamics().getView().solving);
        settle (p);

        view = p.getDynamics().getView();
        CHECK_MSG (view.matched && ! view.solving && view.note == Note::none && view.noteSerial == 1, sampleRate << " Hz, 10 s");

        const auto data = p.getDynamics().getData();
        CHECK_NEAR (data.mineSeconds, 10.0, 1.0e-9);

        for (size_t b = 0; b < data.bands.size(); ++b)
        {
            CHECK_MSG (! data.bands[b].thin, sampleRate << " Hz: band " << b + 1 << " is too short to match with 10 s captured");
            CHECK_MSG (data.bands[b].distanceAfter < data.bands[b].distanceBefore, sampleRate << " Hz: band " << b + 1 << " is left as it was");
        }

        // What the 85 ms would have cost: the same ten seconds with the EQ's lateness left at
        // their front, as the filter puts them out when nothing makes up for it. Too short, in
        // every band; as captured, long enough in every band.
        const auto captured = capturedBy (p);
        const auto eqLate = 4095;
        CHECK (captured.size() == tenSeconds);

        const juce::ScopedNoDenormals noDenormals;
        const auto asCaptured = dsp::measureReference (dynamic::seriesOf (captured, dsp::SeriesWriter::Split::fir, sampleRate));
        const auto leftLate = dsp::measureReference (dynamic::seriesOf (part (delayedBy (captured, eqLate), 0, tenSeconds), dsp::SeriesWriter::Split::fir, sampleRate));

        for (size_t b = 0; b < asCaptured.bands.size(); ++b)
        {
            CHECK_MSG (! asCaptured.bands[b].thin, sampleRate << " Hz: band " << b + 1);
            CHECK_MSG (leftLate.bands[b].thin, sampleRate << " Hz: band " << b + 1);
        }

        std::printf ("    %.1f kHz: 9.98 s captured: the note; 10.00 s captured, through the EQ at 100 %%: bands thin %d %d %d %d, distance %.2f->%.2f %.2f->%.2f %.2f->%.2f %.2f->%.2f dB\n",
                     sampleRate / 1000.0, static_cast<int> (data.bands[0].thin), static_cast<int> (data.bands[1].thin), static_cast<int> (data.bands[2].thin),
                     static_cast<int> (data.bands[3].thin),
                     static_cast<double> (data.bands[0].distanceBefore), static_cast<double> (data.bands[0].distanceAfter),
                     static_cast<double> (data.bands[1].distanceBefore), static_cast<double> (data.bands[1].distanceAfter),
                     static_cast<double> (data.bands[2].distanceBefore), static_cast<double> (data.bands[2].distanceAfter),
                     static_cast<double> (data.bands[3].distanceBefore), static_cast<double> (data.bands[3].distanceAfter));
    }
}

PROREF_TEST (tenSecondsOfMyMixWithAFaultInThemAreNotTenSeconds)
{
    // A block of the capture (20 ms) with something in it that cannot be sound goes, and the
    // block before it and the block after it go with it. So a capture of exactly ten seconds
    // with one such sample in it holds 9.94 seconds, MATCH says that the dynamics need more of
    // my mix, and three blocks more make it ten. (9.96 s when the fault is in the first block,
    // which has no block before it, or in the last one played, whose block after has not come
    // yet; it goes when it comes.) These are the figures the plan's "M3 as built" gives.
    static constexpr int perBlock = 960;
    static constexpr int tenSeconds = 500 * perBlock;
    const auto& m = material();

    const files::TempFolder temp;
    const auto file = temp.file ("reference.wav");
    CHECK (files::write (file, m.reference, rate));

    struct Place { const char* where; int sample; double kept; };

    for (const auto& place : { Place { "five seconds in", 250 * perBlock + 100, 9.94 },
                               Place { "in the third block", 2 * perBlock + 5, 9.94 },
                               Place { "in the last block but one", 498 * perBlock + 3, 9.94 },
                               Place { "in the first sample", 0, 9.96 },
                               Place { "in the last sample", tenSeconds - 1, 9.96 } })
    {
        Processor p;
        setParameter (p, params::id::toneOn, 0.0f);
        setParameter (p, params::id::dynamicsAmount, 100.0f);
        setParameter (p, params::id::stereoOn, 0.0f);
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        p.getReferences().load (0, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));

        auto mine = part (m.mine, 0, tenSeconds);
        mine.left[static_cast<size_t> (place.sample)] = 1.0e12f;          // 240 dB over full scale
        heard (p, mine);

        const auto kept = p.getAnalysis().getRawCapture().getSeconds();
        CHECK_MSG (std::abs (kept - place.kept) < 1.0e-9, "the fault " << place.where << ": " << kept << " s of 10.00 are kept, not " << place.kept);

        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        settle (p);
        auto view = p.getDynamics().getView();
        CHECK_MSG (! view.matched && ! view.solving && view.note == Note::needsMyMix, "the fault " << place.where << ": " << kept << " s");

        // As much more of my mix as went with the fault, and there are ten seconds: matched.
        // The last block's neighbour goes as it comes, so that case needs one block more.
        const auto missing = juce::roundToInt ((10.0 - kept) * 50.0) + (place.sample == tenSeconds - 1 ? 1 : 0);
        heard (p, part (m.mine, tenSeconds, (missing - 1) * perBlock));
        CHECK_MSG (p.getAnalysis().getRawCapture().getSeconds() < 10.0 - 1.0e-9, "the fault " << place.where << ": one block short of what is missing");
        heard (p, part (m.mine, tenSeconds + (missing - 1) * perBlock, perBlock));
        CHECK_MSG (std::abs (p.getAnalysis().getRawCapture().getSeconds() - 10.0) < 1.0e-9,
                   "the fault " << place.where << ": " << missing << " blocks more make " << p.getAnalysis().getRawCapture().getSeconds() << " s");

        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        settle (p);
        view = p.getDynamics().getView();
        CHECK_MSG (view.matched && view.note == Note::none, "the fault " << place.where << ": ten seconds are there, and the dynamics are not matched");
        std::printf ("    the fault %s: %.2f s of 10.00 kept, the note; %d blocks more, and matched\n", place.where, kept, missing);
    }

    // Ten clean seconds, and then the fault: the last of the ten goes with it.
    {
        Processor p;
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);

        auto mine = part (m.mine, 0, tenSeconds + perBlock);
        mine.left[static_cast<size_t> (tenSeconds + 7)] = 1.0e12f;
        heard (p, part (mine, 0, tenSeconds));
        CHECK_NEAR (p.getAnalysis().getRawCapture().getSeconds(), 10.0, 1.0e-9);
        heard (p, part (mine, tenSeconds, perBlock));
        CHECK_NEAR (p.getAnalysis().getRawCapture().getSeconds(), 9.98, 1.0e-9);
    }
}

PROREF_TEST (aWholeSongAsTheRegionMovesMyQuietPassagesEitherWay)
{
    // What the README says of a whole song as the region: its range from quiet verse to loud
    // chorus becomes the target, and the quiet passages of my mix are then turned down or up,
    // by up to 12 dB at 100 %. Both ways, on the plug-in:
    //   down: my quiet passage is 12 dB under my loud part, the song's is 20 dB under and most
    //         of the song, so mine has too little range;
    //   up:   my quiet passage is 30 dB under, a quarter of my mix; the song is mostly quiet and
    //         its loud part is short, so against its target my quiet passage lies too low.
    // No band is ever given more than 12 dB either way.
    struct Case
    {
        const char* what;
        bool stepped;
        std::uint32_t seed;
        double mineQuietDb, songLoudSeconds, songQuietDb;
        bool up;
    };

    const auto make = [] (bool stepped, double seconds, std::uint32_t seed)
    {
        return stepped ? dynamic::steppedNoise (seconds, seed) : dynamic::dynamicProgram (seconds, seed);
    };

    static constexpr int second = 48000;

    for (const auto& c : { Case { "turned down", false, 11, -12.0, 20.0, -20.0, false },
                           Case { "turned up", true, 51, -30.0, 12.0, -38.0, true } })
    {
        // My mix: 30 s and a quiet passage of 10 s. The song: a minute, loud and then quiet.
        auto mine = make (c.stepped, 30.0, c.seed);
        auto mineQuiet = make (c.stepped, 10.0, c.seed + 2);
        signals::scale (mineQuiet, signals::dbToGain (c.mineQuietDb));
        mine.append (mineQuiet);

        auto song = make (c.stepped, c.songLoudSeconds, c.seed + 5);
        auto songQuiet = make (c.stepped, 60.0 - c.songLoudSeconds, c.seed + 7);
        signals::scale (songQuiet, signals::dbToGain (c.songQuietDb));
        song.append (songQuiet);

        Session session (song);
        auto& p = session.processor;
        setParameter (p, params::id::dynamicsAmount, 100.0f);
        p.getReferences().setRegion (0, reference::Region {});      // the whole song
        p.getDynamics().measureReference();
        session.play (mine);
        session.match();

        const auto view = p.getDynamics().getView();
        CHECK_MSG (view.matched && view.note == Note::none, c.what << ": the dynamics are not matched");

        if (! view.matched)
            continue;

        // My mix again, from the top, through the match; the gains as they are given, 32
        // samples at a time, from a second into the quiet passage to its end.
        p.reset();
        const auto latency = p.getLatencySamples();
        auto audio = joined (mine, silence (latency + 32));
        const auto quietFrom = 31 * second + latency, quietTo = 40 * second + latency;
        std::array<float, numBands> lowest, highest;
        lowest.fill (1000.0f);
        highest.fill (-1000.0f);
        auto furthest = 0.0f;
        juce::MidiBuffer midi;

        for (int start = 0; start + 32 <= audio.size(); start += 32)
        {
            float* channels[2] = { audio.left.data() + start, audio.right.data() + start };
            juce::AudioBuffer<float> block (channels, 2, 32);
            p.processBlock (block, midi);
            const auto gains = p.getBands().getGainsDb();

            for (size_t b = 0; b < gains.size(); ++b)
            {
                furthest = std::max (furthest, std::abs (gains[b]));

                if (start >= quietFrom && start < quietTo)
                {
                    lowest[b] = std::min (lowest[b], gains[b]);
                    highest[b] = std::max (highest[b], gains[b]);
                }
            }
        }

        // What it did to the quiet passage, band by band: its level out against its level in.
        const auto out = part (audio, latency, mine.size());
        const auto before = dynamic::maskBands (part (mine, 31 * second, 9 * second), rate);
        const auto after = dynamic::maskBands (part (out, 31 * second, 9 * second), rate);
        std::array<double, numBands> moved {};

        for (size_t b = 0; b < moved.size(); ++b)
        {
            moved[b] = 10.0 * std::log10 (meanSquare (after[b]) / meanSquare (before[b]));
            CHECK_MSG (c.up ? moved[b] >= 3.0 : moved[b] <= -3.0, c.what << ": band " << b + 1 << "'s quiet passage is moved by " << moved[b] << " dB");
            CHECK_MSG (c.up ? highest[b] >= 6.0f : lowest[b] <= -6.0f,
                       c.what << ": band " << b + 1 << " is given from " << lowest[b] << " to " << highest[b] << " dB in the quiet passage");
        }

        CHECK_MSG (furthest <= 12.0f + 1.0e-3f, c.what << ": a band is given " << furthest << " dB");

        std::printf ("    %s: the quiet passage's level moves by %+.2f %+.2f %+.2f %+.2f dB; its gains go from %+.2f %+.2f %+.2f %+.2f to %+.2f %+.2f %+.2f %+.2f dB; no band is ever given more than %.2f dB\n",
                     c.what, moved[0], moved[1], moved[2], moved[3],
                     static_cast<double> (lowest[0]), static_cast<double> (lowest[1]), static_cast<double> (lowest[2]), static_cast<double> (lowest[3]),
                     static_cast<double> (highest[0]), static_cast<double> (highest[1]), static_cast<double> (highest[2]), static_cast<double> (highest[3]),
                     static_cast<double> (furthest));
    }
}

PROREF_TEST (theDynamicsAreSolvedForTheMomentMatchWasPressed)
{
    // What is solved is what was there when MATCH was pressed, however long the solving takes
    // and whatever is done meanwhile: my mix as it was captured then, through the EQ as it was
    // set then. Here the EQ is turned up and more of my mix plays before the solver has had
    // its say: the match is the one that the same press gives when nothing else is touched.
    const auto& m = material();

    Session session (toneMatched().file, false, true);
    auto& p = session.processor;
    setParameter (p, params::id::dynamicsAmount, 100.0f);
    session.play (m.mine);

    // The module's own thread is stopped first. The press then waits until update() takes it
    // up, after the EQ has moved and more of my mix has played, whatever this machine is busy
    // with: were my mix or the EQ only read when the solver gets to the press, it would show
    // here every time. (With the thread running it takes the press up some milliseconds after
    // it, before anything else has happened, and such a fault would mostly pass.)
    p.getDynamics().shutdown();

    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (p.getDynamics().getView().solving);

    setParameter (p, params::id::toneAmount, 100.0f);
    p.getTone().update();
    session.play (dynamic::steppedNoise (2.0, 77));
    CHECK (p.getDynamics().getView().solving);
    p.getDynamics().update();

    const auto view = p.getDynamics().getView();
    CHECK (view.matched && ! view.solving && view.note == Note::none);

    const auto data = p.getDynamics().getData();
    CHECK (sameData (data, toneMatched().data));
    CHECK_NEAR (data.mineSeconds, 40.0, 1.0e-9);

    // Pressed again now, it is another match: the EQ is another, and so is my mix.
    session.match();
    CHECK (! sameData (p.getDynamics().getData(), toneMatched().data));
}

PROREF_TEST (aFaultAheadOfThePlugInIsNoPartOfTheDynamicsMatch)
{
    // Two seconds into my mix something ahead of the plug-in goes wrong: a filter gone unstable,
    // whose output is 9.5 times as far out from each sample to the next, through 1e38 to
    // infinity, and then is not a number at all, a tenth of a second in all. Fifteen clean
    // seconds follow, and MATCH is pressed. The fault is no part of my mix: the dynamics are
    // matched from the seconds that are music, as the same press matches them without the fault.
    // (With the fault in what the solver is given, one sample of it is louder than all the music
    // together, every bar of music lies under the solver's gates, and MATCH says that the
    // dynamics need ten seconds of mix, with seventeen there.)
    const auto& m = material();
    const auto mine = part (m.mine, 0, 17 * 48000);

    static constexpr int perBlock = 960;            // the capture keeps blocks of 20 ms
    static constexpr int faultBlock = 100;          // two seconds in
    static constexpr int at = faultBlock * perBlock;
    const auto infinity = std::numeric_limits<float>::infinity();
    const auto notANumber = std::numeric_limits<float>::quiet_NaN();

    /** My mix with the filter gone unstable in it from one sample on: so many samples of its
        growing from 1, then infinity, then nothing that is a number, to the end of the fault.
    */
    const auto blownUp = [&mine, infinity, notANumber] (int from, int growing, int lasting)
    {
        auto faulty = mine;
        double value = 1.0;

        for (int i = 0; i < lasting; ++i)
        {
            const auto sample = i < growing ? static_cast<float> (value) : (i < growing + 21 ? infinity : notANumber);
            faulty.left[static_cast<size_t> (from + i)] = sample;
            faulty.right[static_cast<size_t> (from + i)] = sample;

            if (i < growing)
                value *= -9.5;
        }

        return faulty;
    };

    /** What is to be kept of what was played with a fault in it: all but so many blocks of the
        capture, the two milliseconds before them faded out and the two after them faded in.
    */
    const auto without = [] (const signals::Stereo& played, int firstBlock, int numBlocks)
    {
        static constexpr int fade = 96;
        const auto join = firstBlock * perBlock;
        const auto after = join + numBlocks * perBlock;
        auto kept = joined (part (played, 0, join), part (played, after, played.size() - after));

        for (int k = 0; k < fade; ++k)
        {
            const auto down = static_cast<float> (fade - 1 - k) / static_cast<float> (fade);
            const auto up = static_cast<float> (k) / static_cast<float> (fade);
            kept.left[static_cast<size_t> (join - fade + k)] *= down;
            kept.right[static_cast<size_t> (join - fade + k)] *= down;
            kept.left[static_cast<size_t> (join + k)] *= up;
            kept.right[static_cast<size_t> (join + k)] *= up;
        }

        return kept;
    };

    struct Pressed
    {
        signals::Stereo captured;
        DynamicsData data;
        DynamicsView view;
        dsp::GridCurve eq {};
    };

    const auto pressed = [] (const signals::Stereo& reference, bool toneOn, const signals::Stereo& played)
    {
        Session session (reference, false, toneOn);
        auto& p = session.processor;
        setParameter (p, params::id::toneAmount, 100.0f);
        session.play (played);

        Pressed result;
        result.captured = capturedBy (p);
        session.match();
        result.data = p.getDynamics().getData();
        result.view = p.getDynamics().getView();
        result.eq = p.getTone().getView().applied;
        return result;
    };

    const auto anchorsApart = [] (const DynamicsData& a, const DynamicsData& b)
    {
        double apart = 0.0;

        for (size_t band = 0; band < a.bands.size(); ++band)
            for (size_t split = 0; split < 2; ++split)
                apart = std::max (apart, std::abs (static_cast<double> (a.bands[band].program.anchorDb[split]) - static_cast<double> (b.bands[band].program.anchorDb[split])));

        return apart;
    };

    const auto curvesApart = [] (const DynamicsData& a, const DynamicsData& b)
    {
        double apart = 0.0;

        for (size_t band = 0; band < a.bands.size(); ++band)
            for (size_t i = 0; i < a.bands[band].program.curve.size(); ++i)
                apart = std::max (apart, std::abs (static_cast<double> (a.bands[band].program.curve[i]) - static_cast<double> (b.bands[band].program.curve[i])));

        return apart;
    };

    // The same press with nothing wrong.
    const auto clean = pressed (m.reference, false, mine);
    CHECK (clean.view.matched && clean.view.note == Note::none);
    CHECK (sameBits (clean.captured, mine));

    auto oneSample = mine;
    oneSample.left[static_cast<size_t> (at)] = 1000.0f;
    oneSample.right[static_cast<size_t> (at)] = 1000.0f;

    // A filter that goes out of control slowly, a hundredth further out with each sample and
    // the other way up each time, on top of my mix. Its first sample over +40 dBFS is the first
    // of a block of the capture, so the twelve milliseconds in which it is louder than the
    // music and still under that limit all lie in the block before. It stays a number.
    auto slowly = mine;
    {
        double value = 100.5;

        for (int i = 0; i < 5 * perBlock; ++i, value *= -1.01)
        {
            slowly.left[static_cast<size_t> (at + i)] = static_cast<float> (value);
            slowly.right[static_cast<size_t> (at + i)] = static_cast<float> (value);
        }

        value = -99.0;

        for (int i = 1; std::abs (value) >= 1.0e-3; ++i, value /= -1.01)
        {
            slowly.left[static_cast<size_t> (at - i)] += static_cast<float> (value);
            slowly.right[static_cast<size_t> (at - i)] += static_cast<float> (value);
        }
    }

    // What goes with each fault: its own blocks of the capture, the block before and the block after.
    struct Fault { const char* what; signals::Stereo played; int firstBlock, blocks; };

    const std::vector<Fault> faults {
        { "grows to 1e38, then infinity, then not a number, 100 ms in all", blownUp (at, 39, 5 * perBlock), faultBlock - 1, 7 },
        { "the same, begun three samples before a block of the capture ends", blownUp (at - 3, 39, 5 * perBlock), faultBlock - 1, 7 },
        { "grows to 1e9 in ten samples and is over, a number all the way", blownUp (at, 10, 10), faultBlock - 1, 3 },
        { "one sample of a thousand times full scale", oneSample, faultBlock - 1, 3 },
        { "grows by a hundredth a sample for 100 ms, 12 ms of it under +40 dBFS in the block before", slowly, faultBlock - 1, 7 },
    };

    for (const auto& fault : faults)
    {
        const auto expected = without (fault.played, fault.firstBlock, fault.blocks);
        const auto seconds = static_cast<double> (expected.size()) / rate;
        const auto got = pressed (m.reference, false, fault.played);

        // The capture is my mix with the fault's blocks left out of it, and nothing else.
        CHECK_MSG (sameBits (got.captured, expected), fault.what << ": " << got.captured.size() << " samples are captured, " << expected.size() << " are music");
        CHECK_MSG (allFinite (got.captured), fault.what);

        CHECK_MSG (got.view.matched && ! got.view.solving && got.view.note == Note::none && got.view.noteSerial == 0,
                   fault.what << ": matched " << got.view.matched << ", note " << static_cast<int> (got.view.note));
        CHECK_NEAR (got.data.mineSeconds, seconds, 1.0e-9);

        for (size_t b = 0; b < got.data.bands.size(); ++b)
            CHECK_MSG (got.data.valid && ! got.data.bands[b].thin, fault.what << ": band " << b + 1 << " is too short to match");

        CHECK_MSG (anchorsApart (got.data, clean.data) <= 0.05, fault.what << ": a band stands " << anchorsApart (got.data, clean.data)
                                                                 << " dB from where it stands without the fault (limit 0.05)");

        // And the match is, to the bit, the one that those seconds of music give when they are
        // all that was ever played: nothing of the fault is in it.
        if (&fault == &faults.front() || &fault == &faults.back())
        {
            const auto music = pressed (m.reference, false, expected);
            CHECK (sameBits (music.captured, expected));
            CHECK_MSG (sameData (got.data, music.data), fault.what);
        }

        std::printf ("    %s: %.2f s of music matched; anchors within %.3f dB, curves within %.2f dB of the press without the fault; exponents %.3f %.3f %.3f %.3f (%.3f %.3f %.3f %.3f)\n",
                     fault.what, got.data.mineSeconds, anchorsApart (got.data, clean.data), curvesApart (got.data, clean.data),
                     static_cast<double> (got.data.bands[0].program.exponent), static_cast<double> (got.data.bands[1].program.exponent),
                     static_cast<double> (got.data.bands[2].program.exponent), static_cast<double> (got.data.bands[3].program.exponent),
                     static_cast<double> (clean.data.bands[0].program.exponent), static_cast<double> (clean.data.bands[1].program.exponent),
                     static_cast<double> (clean.data.bands[2].program.exponent), static_cast<double> (clean.data.bands[3].program.exponent));
    }

    // With the EQ in, all the way up: the solver hears my mix through an EQ of its own, and
    // that is given nothing of the fault either. The EQ match's own measuring leaves a fault out
    // by the capture's rule (what is not a number, and what is over +40 dBFS), so both presses
    // have the same EQ, whether the fault ends in what is no number or stays one all the way.
    {
        const auto cleanTone = pressed (toneMaterial().reference, true, mine);
        CHECK (cleanTone.view.matched && cleanTone.view.note == Note::none);

        for (const size_t which : { size_t (0), size_t (2), size_t (3) })
        {
            const auto& fault = faults[which];
            const auto got = pressed (toneMaterial().reference, true, fault.played);
            CHECK_MSG (sameBits (got.captured, without (fault.played, fault.firstBlock, fault.blocks)), "with the EQ: " << fault.what);
            CHECK_MSG (got.view.matched && ! got.view.solving && got.view.note == Note::none && got.view.noteSerial == 0,
                       "with the EQ: " << fault.what << ": matched " << got.view.matched << ", note " << static_cast<int> (got.view.note));

            double eqApart = 0.0;

            for (size_t i = 0; i < got.eq.size(); ++i)
                eqApart = std::max (eqApart, std::abs (static_cast<double> (got.eq[i]) - static_cast<double> (cleanTone.eq[i])));

            CHECK_MSG (eqApart <= 0.1, "with the EQ: " << fault.what << ": the EQ is up to " << eqApart << " dB from the one made without the fault (limit 0.1)");

            for (size_t b = 0; b < got.data.bands.size(); ++b)
                CHECK_MSG (got.data.valid && ! got.data.bands[b].thin, "with the EQ: " << fault.what << ": band " << b + 1 << " is too short to match");

            CHECK_MSG (anchorsApart (got.data, cleanTone.data) <= 0.05, "with the EQ: " << fault.what << ": a band stands " << anchorsApart (got.data, cleanTone.data)
                                                                         << " dB from where it stands without the fault (limit 0.05)");
            std::printf ("    with the EQ at 100 %%, %s: the EQ is within %.3f dB, the anchors within %.3f dB, the curves within %.2f dB of the press without the fault\n",
                         fault.what, eqApart, anchorsApart (got.data, cleanTone.data), curvesApart (got.data, cleanTone.data));
        }
    }
}
