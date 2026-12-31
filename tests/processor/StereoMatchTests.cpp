// The stereo match, as a host drives the plug-in: one press of MATCH makes the EQ, the dynamics
// and each band's side gain together, as one answer; what the session shows and saves of the
// stereo match is what is played; a session saved before there was a stereo match opens without
// one and sounds as it did; and whatever can go wrong with a reference, a saved state or a press
// on the way leaves no stereo match that nobody pressed for (docs/BUILD_PLAN.md, 2.8, 5.4).
//
// Nothing here waits a set time for the module's thread: MATCH is followed by update(), which
// does the same work on the calling thread, and the tests that need the thread itself ask until
// it has got there.

#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "dsp/Signals.h"
#include "dsp/Width.h"
#include "processor/PlugIn.h"
#include "processor/SessionOfM3.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "engine/DynamicsMatch.h"
#include "reference/ReferenceLoader.h"
#include "ui/ReferencingPanel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace proref;
using namespace plugin;
using dsp::StereoNote;
using dsp::StereoReason;
using engine::DynamicsData;
using engine::DynamicsMatch;
using engine::DynamicsView;

namespace
{
    constexpr double rate = 48000.0;
    constexpr int numBands = dsp::BandLayout::numBands;
    constexpr size_t bandCount = static_cast<size_t> (numBands);
    constexpr int late = 12286;             // Mastering at 48 kHz: the phase repair's 6144, the EQ's 4095 and the band split's 2047

    using width::PerBand;
    using width::Split;
    using Gains = std::array<float, bandCount>;

    constexpr std::array<Split, 2> bothSplits { Split::fir, Split::tree };

    size_t indexOf (Split split)        { return split == Split::fir ? size_t { 0 } : size_t { 1 }; }
    const char* nameOf (Split split)    { return split == Split::fir ? "Mastering" : "Low latency"; }

    signals::Stereo part (const signals::Stereo& s, int from, int count)
    {
        signals::Stereo p;
        p.left.assign (s.left.begin() + from, s.left.begin() + from + count);
        p.right.assign (s.right.begin() + from, s.right.begin() + from + count);
        return p;
    }

    signals::Stereo silence (int count)
    {
        signals::Stereo s;
        s.left.assign (static_cast<size_t> (count), 0.0f);
        s.right.assign (static_cast<size_t> (count), 0.0f);
        return s;
    }

    //==============================================================================
    /** The plan's test (5.4): twenty seconds of my music, every band's side 12 dB under its mid,
        and for a reference the same with each band's side scaled by a known factor, by the
        plug-in's own band shapes: once by the linear-phase split's and once by the tree's.
    */
    struct Material
    {
        static constexpr PerBand factorsDb { -6.0, 3.0, -4.0, 5.0 };

        Material()
            : mine (width::music (20.0, 7, { -12.0, -12.0, -12.0, -12.0 }, rate))
        {
            for (const auto split : bothSplits)
                referenceCutBy[indexOf (split)] = width::scaleBandSides (mine, factorsDb, split, rate);
        }

        signals::Stereo mine;
        std::array<signals::Stereo, 2> referenceCutBy;     // [the split whose shapes made it]
    };

    const Material& material()
    {
        static const Material made;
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

    /** Plays the signal and gives what the plug-in made of it, in step with it. */
    signals::Stereo heardInStep (Processor& p, const signals::Stereo& input)
    {
        const auto latency = p.getLatencySamples();
        auto longer = input;
        longer.append (silence (latency));
        return part (heard (p, longer), latency, input.size());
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

    juce::XmlElement* dynamicsIn (juce::XmlElement& xml)        { return xml.getChildByName ("Dynamics"); }

    juce::XmlElement* slotIn (juce::XmlElement& xml)
    {
        auto* references = xml.getChildByName ("References");
        return references != nullptr ? references->getChildByName ("Slot") : nullptr;
    }

    //==============================================================================
    /** A plug-in at 48 kHz with a reference in its first slot, as a session has it. These tests
        are the stereo match's: the EQ is switched off, and so are the dynamics unless a test
        says otherwise (a match is made of them all the same); Stereo is on, at 100 %.
    */
    struct Session
    {
        explicit Session (const signals::Stereo& reference, bool lowLatency = false, bool dynamicsOn = false)
            : file (temp.file ("reference.wav"))
        {
            CHECK (files::write (file, reference, rate));
            start (lowLatency, dynamicsOn);
        }

        /** With a reference that is a file already. */
        Session (const juce::File& referenceFile, bool lowLatency, bool dynamicsOn)
            : file (referenceFile)
        {
            start (lowLatency, dynamicsOn);
        }

        signals::Stereo play (const signals::Stereo& input)         { return heard (processor, input); }

        /** MATCH, and everything that follows from it, finished before this returns. */
        void match()
        {
            CHECK (processor.matchNow() == Processor::MatchOutcome::matched);
            settle (processor);
        }

        /** Another reference, in the second slot, which is then the active one. */
        void addSecond (const signals::Stereo& reference)
        {
            const auto second = temp.file ("second.wav");
            CHECK (files::write (second, reference, rate));
            processor.getReferences().load (1, second);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }

        /** The other slot made the active one, and its file in memory. */
        void choose (int slot)
        {
            processor.getReferences().setActive (slot);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }

        files::TempFolder temp;
        juce::File file;
        Processor processor;

    private:
        void start (bool lowLatency, bool dynamicsOn)
        {
            setParameter (processor, params::id::toneOn, 0.0f);
            setParameter (processor, params::id::dynamicsOn, dynamicsOn ? 1.0f : 0.0f);
            setParameter (processor, params::id::dynamicsAmount, 100.0f);
            setParameter (processor, params::id::stereoAmount, 100.0f);
            setParameter (processor, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
            processor.setPlayConfigDetails (2, 2, rate, 512);
            processor.prepareToPlay (rate, 512);
            processor.getReferences().load (0, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
        }
    };

    /** A plug-in with a saved session in it, restored before prepareToPlay as hosts do, and ready to play. */
    std::unique_ptr<Processor> restored (const juce::MemoryBlock& state, bool lowLatency = false, double sampleRate = rate)
    {
        auto p = std::make_unique<Processor>();
        p->setStateInformation (state.getData(), static_cast<int> (state.getSize()));
        setParameter (*p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        p->setPlayConfigDetails (2, 2, sampleRate, 512);
        p->prepareToPlay (sampleRate, 512);
        CHECK (p->getReferences().waitUntilLoaded (30000));
        return p;
    }

    /** The signal with its level stepping up and down within 24 dB every 0.3 to 1.2 s, both
        channels alike: each band is as wide as it was, and its levels move as the reference's
        do not, so that the dynamics of a match have something to do.
    */
    signals::Stereo withLevelsMoving (signals::Stereo signal, std::uint32_t seed)
    {
        const auto envelope = dynamic::envelopeOf (dynamic::sectionsFor (signal.size(), rate, seed), signal.size(), rate);

        for (size_t n = 0; n < envelope.size(); ++n)
        {
            signal.left[n] = static_cast<float> (static_cast<double> (signal.left[n]) * envelope[n]);
            signal.right[n] = static_cast<float> (static_cast<double> (signal.right[n]) * envelope[n]);
        }

        return signal;
    }

    /** The plan's material matched in Mastering, as it is saved: for the tests that need a
        session with a stereo match in it, not the making of one. The reference is the one cut
        by the tree's shapes, so the two splits' answers are not the same four gains. Its file
        stays where it is for as long as the tests run.

        Matched as it is, the material's dynamics have nothing to do (the reference's levels
        move as mine do), and the session is saved with the Dynamics key off. `withDynamics`:
        my mix with its levels moving, and the key on, so that both halves of the match play.
    */
    struct Matched
    {
        explicit Matched (bool withDynamics)
            : file (temp.file ("reference.wav")),
              mine (withDynamics ? withLevelsMoving (material().mine, 3) : material().mine)
        {
            CHECK (files::write (file, material().referenceCutBy[indexOf (Split::tree)], rate));

            Session session (file, false, withDynamics);
            session.play (mine);
            session.match();
            data = session.processor.getDynamics().getData();
            state = saved (session.processor);
            CHECK (data.valid && data.stereo.valid && data.stereo.atWork());
        }

        files::TempFolder temp;
        juce::File file;
        signals::Stereo mine;
        juce::MemoryBlock state;
        DynamicsData data;
    };

    const Matched& matched()
    {
        static const Matched made (false);
        return made;
    }

    const Matched& matchedWithDynamics()
    {
        static const Matched made (true);
        return made;
    }

    /** The session saved before there was a stereo match (SessionOfM3.h), with its slot's path
        put on a file of this machine. The file is not there: the slot comes back with all it
        had kept, its region's dynamics among it, and no audio.
    */
    std::unique_ptr<juce::XmlElement> sessionOfM3 (const juce::File& referenceFile)
    {
        auto xml = juce::parseXML (m3session::text());
        CHECK (xml != nullptr);

        if (xml != nullptr)
        {
            auto* slot = slotIn (*xml);
            CHECK (slot != nullptr);

            if (slot != nullptr)
                slot->setAttribute ("path", referenceFile.getFullPathName());
        }

        return xml;
    }

    //==============================================================================
    /** The side gains of one split, low band first. */
    Gains gainsOf (const dsp::StereoSolution& solution, Split split)
    {
        Gains gains {};

        for (size_t b = 0; b < bandCount; ++b)
            gains[b] = solution.bands[indexOf (split)][b].sideDb;

        return gains;
    }

    /** What the band engine says its bands' sides are getting, after a moment of playing. */
    Gains playedGains (Processor& p)
    {
        heard (p, part (material().mine, 0, 4800));
        return p.getBands().getSideGainsDb();
    }

    bool allZero (const Gains& gains)
    {
        return std::all_of (gains.begin(), gains.end(), [] (float g) { return ! (g < 0.0f) && ! (g > 0.0f); });
    }

    double furthestApart (const Gains& a, const Gains& b)
    {
        double worst = 0.0;

        for (size_t i = 0; i < a.size(); ++i)
            worst = std::max (worst, std::abs (static_cast<double> (a[i]) - static_cast<double> (b[i])));

        return worst;
    }

    /** True if two stereo matches are the same in everything that is saved of them. */
    bool sameStereo (const dsp::StereoSolution& a, const dsp::StereoSolution& b)
    {
        auto same = a.valid == b.valid && a.note == b.note;

        for (size_t split = 0; split < a.bands.size(); ++split)
        {
            for (size_t band = 0; band < bandCount; ++band)
            {
                const auto& x = a.bands[split][band];
                const auto& y = b.bands[split][band];
                const auto alike = [] (float p, float q) { return std::isfinite (p) && std::isfinite (q) && ! (p < q) && ! (q < p); };

                same = same && alike (x.sideDb, y.sideDb) && alike (x.askedDb, y.askedDb) && alike (x.mineDb, y.mineDb)
                       && alike (x.referenceDb, y.referenceDb) && alike (x.afterDb, y.afterDb) && alike (x.mineRho, y.mineRho) && x.reason == y.reason;
            }
        }

        return same;
    }

    /** True if there is no stereo match at all: none to play, and no note. */
    bool noStereo (const dsp::StereoSolution& s)
    {
        return ! s.valid && s.note == StereoNote::none && ! s.atWork();
    }

    void show (const char* what, const dsp::StereoSolution& solution)
    {
        for (const auto split : bothSplits)
        {
            const auto g = gainsOf (solution, split);
            std::printf ("    %s, %s: side gains %+.2f %+.2f %+.2f %+.2f dB\n", what, nameOf (split),
                         static_cast<double> (g[0]), static_cast<double> (g[1]), static_cast<double> (g[2]), static_cast<double> (g[3]));
        }
    }

    //==============================================================================
    // A stereo match as it is saved: 57 whole numbers of 16 bits. Seven a band (the gain, what
    // was asked, three widths, rho, the reason), linear-phase bands first, and then the note.
    constexpr int valuesPerBand = 7, noteValue = 56;
    constexpr int gainField = 0, reasonField = 6;

    int valueOf (Split split, int band, int field)      { return (static_cast<int> (indexOf (split)) * numBands + band) * valuesPerBand + field; }

    /** The saved text with whole numbers put in the place of some of its own. */
    juce::String withWholes (const juce::String& text, std::initializer_list<std::pair<int, int>> changes)
    {
        juce::MemoryBlock block;
        CHECK (block.fromBase64Encoding (text));

        for (const auto& change : changes)
        {
            CHECK (block.getSize() >= static_cast<size_t> (2 * change.first + 2));

            if (block.getSize() < static_cast<size_t> (2 * change.first + 2))
                return text;

            const auto held = static_cast<std::uint32_t> (change.second) & 0xffffu;
            block[2 * change.first] = static_cast<char> (static_cast<std::uint8_t> (held & 0xffu));
            block[2 * change.first + 1] = static_cast<char> (static_cast<std::uint8_t> (held >> 8));
        }

        return block.toBase64Encoding();
    }

    /** A session's state with the stereo match of its <Dynamics> put to another text (nothing: taken out). */
    juce::MemoryBlock withStereoText (const juce::MemoryBlock& state, const juce::String& text)
    {
        auto xml = xmlOf (state);
        CHECK (xml != nullptr && dynamicsIn (*xml) != nullptr);

        if (xml == nullptr || dynamicsIn (*xml) == nullptr)
            return state;

        if (text.isEmpty())
            dynamicsIn (*xml)->removeAttribute ("stereo");
        else
            dynamicsIn (*xml)->setAttribute ("stereo", text);

        return stateOf (*xml);
    }

    juce::String stereoTextOf (const juce::MemoryBlock& state)
    {
        const auto xml = xmlOf (state);
        return xml != nullptr && dynamicsIn (*xml) != nullptr ? dynamicsIn (*xml)->getStringAttribute ("stereo") : juce::String();
    }

    //==============================================================================
    double powerOf (const std::vector<float>& x)
    {
        double sum = 0.0;

        for (const auto v : x)
            sum += static_cast<double> (v) * static_cast<double> (v);

        return sum / static_cast<double> (std::max<size_t> (1, x.size()));
    }

    /** How far apart two signals are, against the first: in dB. */
    double apartDb (const std::vector<float>& a, const std::vector<float>& b)
    {
        double difference = 0.0;

        for (size_t i = 0; i < a.size(); ++i)
        {
            const auto d = static_cast<double> (a[i]) - static_cast<double> (b[i]);
            difference += d * d;
        }

        return 10.0 * std::log10 (std::max (difference / static_cast<double> (std::max<size_t> (1, a.size())), 1.0e-300) / std::max (powerOf (a), 1.0e-300));
    }

    /** The same music at twice the sample rate: the samples as they are, and between each two
        of them what a band-limited curve through them reads there.
    */
    signals::Stereo atTwiceTheRate (const signals::Stereo& signal)
    {
        static constexpr int reach = 48;
        std::array<double, 2 * reach> taps {};

        for (int k = 0; k < 2 * reach; ++k)
        {
            const auto x = static_cast<double> (k - reach) + 0.5;
            const auto window = 0.5 + 0.5 * std::cos (signals::pi * x / (static_cast<double> (reach) + 0.5));
            taps[static_cast<size_t> (k)] = window * std::sin (signals::pi * x) / (signals::pi * x);
        }

        const auto doubled = [&taps] (const std::vector<float>& in)
        {
            const auto count = static_cast<int> (in.size());
            std::vector<float> out (in.size() * 2, 0.0f);

            for (int n = 0; n < count; ++n)
            {
                double between = 0.0;

                // The value half a sample after n: sample n + j lies j - 0.5 from it.
                for (int k = 0; k < 2 * reach; ++k)
                {
                    const auto at = n + 1 - reach + k;

                    if (at >= 0 && at < count)
                        between += taps[static_cast<size_t> (2 * reach - 1 - k)] * static_cast<double> (in[static_cast<size_t> (at)]);
                }

                out[static_cast<size_t> (2 * n)] = in[static_cast<size_t> (n)];
                out[static_cast<size_t> (2 * n + 1)] = static_cast<float> (between);
            }

            return out;
        };

        signals::Stereo twice;
        twice.left = doubled (signal.left);
        twice.right = doubled (signal.right);
        return twice;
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

    /** True once the active reference has its width kept beside its dynamics, if that is within
        the time given. The module measures it on a thread of its own, a third of a second after
        the reference was last changed: this asks until it has, and gives up at the deadline.
    */
    bool widthIsMeasuredWithin (Processor& p, int milliseconds)
    {
        const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (milliseconds);

        while (! p.getReferences().getDynamicsTake().stereo.valid)
        {
            if (juce::Time::getMillisecondCounter() > deadline)
                return false;

            juce::Thread::sleep (2);
        }

        return true;
    }

    //==============================================================================
    /** The dynamics module by itself, with my mix in its capture and a reference of which the
        test says what it is. What the module measures of it is kept with it, as a slot keeps it.
    */
    struct Rig
    {
        explicit Rig (const signals::Stereo& mine)
            : module (bands, capture,
                      [] { return engine::ToneState {}; },
                      [this]
                      {
                          const juce::ScopedLock sl (takeLock);
                          return take;
                      },
                      [this] (const engine::ReferenceTake& of, const engine::ReferenceMeasures& measured)
                      {
                          {
                              const juce::ScopedLock sl (takeLock);

                              if (take.hash == of.hash && reference::sameRegion (take.region, of.region))
                              {
                                  if (measured.hasDynamics)
                                      take.dynamics = measured.dynamics;

                                  take.stereo = measured.stereo;
                              }

                              ++kept;
                              keptWithDynamics += measured.hasDynamics ? 1 : 0;
                          }

                          if (whenKept != nullptr)
                              whenKept();
                      })
        {
            bands.prepare (rate, 512);
            capture.prepare (rate);

            for (int start = 0; start + 4800 <= mine.size(); start += 4800)
                capture.write (mine.left.data() + start, mine.right.data() + start, 4800);

            module.onDataChange = [this] { ++changes; };
            module.prepare (rate);
        }

        void set (const engine::ReferenceTake& now)
        {
            const juce::ScopedLock sl (takeLock);
            take = now;
        }

        engine::ReferenceTake get()
        {
            const juce::ScopedLock sl (takeLock);
            return take;
        }

        engine::BandEngine bands;
        engine::CaptureBuffer capture;
        juce::CriticalSection takeLock;
        engine::ReferenceTake take;
        int kept = 0, keptWithDynamics = 0;         // takeLock
        std::atomic<int> changes { 0 };
        std::function<void()> whenKept;             // set before the reference has audio: nobody calls it until then
        DynamicsMatch module;                       // last: it goes first
    };

    using Note = DynamicsView::Note;
}

//==============================================================================
PROREF_TEST (stereoAmountDefaultsToFiftyAndNothingHappensBeforeAMatch)
{
    // The controls as a session opens: an Amount of 50 %, and the power on.
    {
        Processor fresh;
        auto* amount = fresh.getState().getParameter (params::id::stereoAmount);
        auto* power = fresh.getState().getParameter (params::id::stereoOn);
        CHECK (amount != nullptr && power != nullptr);

        if (amount != nullptr && power != nullptr)
        {
            CHECK_NEAR (fresh.getState().getRawParameterValue (params::id::stereoAmount)->load(), 50.0, 0.0);
            CHECK_NEAR (amount->convertFrom0to1 (amount->getDefaultValue()), 50.0, 1.0e-4);
            CHECK_NEAR (amount->convertFrom0to1 (0.0f), 0.0, 0.0);
            CHECK_NEAR (amount->convertFrom0to1 (1.0f), 100.0, 0.0);
            CHECK (amount->getText (amount->getValue(), 16) == "50");
            CHECK (amount->getLabel() == "%");
            CHECK (amount->getName (64) == "Stereo amount");
            CHECK_NEAR (fresh.getState().getRawParameterValue (params::id::stereoOn)->load(), 1.0, 0.0);
            CHECK (power->getName (64) == "Stereo");
        }
    }

    // With a reference loaded and measured, my mix playing, every control where it opens, and
    // MATCH not pressed: what leaves is what came in, bit for bit, as late as the mode says.
    const auto& m = material();
    const auto input = part (m.mine, 0, 3 * 48000);
    files::TempFolder temp;
    const auto file = temp.file ("reference.wav");
    CHECK (files::write (file, m.referenceCutBy[indexOf (Split::tree)], rate));

    for (const auto lowLatency : { false, true })
    {
        Processor p;
        setParameter (p, params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        p.getReferences().load (0, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        CHECK (p.getDynamics().measureReference());
        CHECK (p.getReferences().getSlot (0).stereo.valid);
        CHECK (p.getLatencySamples() == (lowLatency ? 0 : late));

        const auto out = heard (p, input);
        CHECK_MSG (sameBits (out, lowLatency ? input : delayedBy (input, late)), (lowLatency ? "Low latency" : "Mastering"));

        const auto view = p.getDynamics().getView();
        CHECK (! view.matched && ! view.solving && ! view.stereo.matched && view.stereo.note == StereoNote::none);
        CHECK (! p.getDynamics().getData().valid && noStereo (p.getDynamics().getData().stereo));
        CHECK (allZero (p.getBands().getSideGainsDb()));
    }
}

PROREF_TEST (onePressOfMatchGivesEqDynamicsAndStereo)
{
    // One press: the EQ at once, and a moment later the dynamics and the stereo match together,
    // as one answer. The module says once that its match has become another, and the host is
    // told twice: at the press, and when the answer is there.
    std::atomic<int> changes { 0 };
    const auto& m = material();
    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    HostNotices notices (p);

    // (Counted where the module says it; the plug-in goes on hearing it.)
    const auto tellThePlugIn = p.getDynamics().onDataChange;
    p.getDynamics().onDataChange = [&changes, tellThePlugIn]
    {
        ++changes;
        tellThePlugIn();
    };

    session.play (m.mine);
    CHECK (deliverMessages());
    CHECK (notices.take() == 0 && changes.load() == 0);

    const auto before = juce::Time::getMillisecondCounterHiRes();
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);
    CHECK (p.getTone().getView().matched);
    settle (p);
    const auto took = juce::Time::getMillisecondCounterHiRes() - before;

    const auto view = p.getDynamics().getView();
    const auto data = p.getDynamics().getData();
    CHECK (view.matched && ! view.solving && view.note == Note::none);
    CHECK (view.stereo.matched && view.stereo.note == StereoNote::none);
    CHECK (data.valid && data.stereo.valid && data.stereo.atWork());
    show ("factors -6 +3 -4 +5", data.stereo);

    // The view shows the answer that is kept, both splits of it. The reference was cut by the
    // tree's own shapes, so the tree's four gains are the factors; the linear-phase split's
    // are near them and not the same.
    double worst = 0.0;

    for (const auto split : bothSplits)
        for (size_t b = 0; b < bandCount; ++b)
            CHECK (std::memcmp (&view.stereo.bands[indexOf (split)][b].sideDb, &data.stereo.bands[indexOf (split)][b].sideDb, sizeof (float)) == 0);

    for (size_t b = 0; b < bandCount; ++b)
    {
        worst = std::max (worst, std::abs (static_cast<double> (data.stereo.bands[1][b].sideDb) - Material::factorsDb[b]));
        CHECK_NEAR (data.stereo.bands[1][b].sideDb, Material::factorsDb[b], 0.015);
        CHECK_NEAR (data.stereo.bands[0][b].sideDb, Material::factorsDb[b], 1.0);
    }

    CHECK_GREATER (furthestApart (gainsOf (data.stereo, Split::fir), gainsOf (data.stereo, Split::tree)), 0.2);

    // One answer: said once by the module, told once to the host, and nothing follows it.
    CHECK (deliverMessages());
    CHECK (notices.take() == 1);
    CHECK (changes.load() == 1);
    settle (p);
    CHECK (deliverMessages());
    CHECK (notices.take() == 0 && changes.load() == 1);
    CHECK (notices.fromOtherThreads.load() == 0);

    // And the session saves the press whole: the EQ, the dynamics, and the stereo match beside them.
    const auto xml = xmlOf (saved (p));
    CHECK (xml != nullptr && xml->getChildByName ("Match") != nullptr && dynamicsIn (*xml) != nullptr);

    if (xml != nullptr && dynamicsIn (*xml) != nullptr)
        CHECK (dynamicsIn (*xml)->hasAttribute ("data") && dynamicsIn (*xml)->hasAttribute ("stereo"));

    std::printf ("    MATCH and its answer: %.0f ms for 20 s of mix; the tree's gains within %.3f dB of the factors (limit 0.015)\n", took, worst);
    p.getDynamics().onDataChange = tellThePlugIn;
}

PROREF_TEST (stereoMatchShownIsTheOnePlayed)
{
    // What the window and the saved session say of the stereo match is what the band engine
    // plays: each band's gain of the split that plays, band for band, in both latency modes.
    // (The engine takes a stereo half that it cannot play for none, without a word.)
    const auto& kept = matched().data.stereo;

    for (const auto split : bothSplits)
    {
        const auto p = restored (matched().state, split == Split::tree);
        const auto view = p->getDynamics().getView();
        CHECK (view.stereo.matched && sameStereo (p->getDynamics().getData().stereo, kept));

        const auto played = playedGains (*p);
        const auto shown = gainsOf (kept, split);
        CHECK_MSG (furthestApart (played, shown) < 1.0e-4, nameOf (split) << ": played " << played[0] << " " << played[1] << " " << played[2] << " " << played[3]);
        CHECK (! allZero (played));

        // (The two splits' answers are told apart: one given for the other would be seen here.)
        CHECK_GREATER (furthestApart (shown, gainsOf (kept, split == Split::fir ? Split::tree : Split::fir)), 0.2);
    }

    // The furthest gains a saved session can hold, each band and split with a gain of its
    // own: they are played as they are held.
    dsp::StereoSolution furthest;
    furthest.valid = true;
    static constexpr float held[2][4] = { { -12.0f, 6.0f, -0.01f, 0.01f }, { -0.01f, 0.01f, -12.0f, 6.0f } };

    for (size_t split = 0; split < 2; ++split)
    {
        for (size_t b = 0; b < bandCount; ++b)
        {
            auto& band = furthest.bands[split][b];
            band.sideDb = band.askedDb = held[split][b];
            band.mineDb = -12.0f;
            band.referenceDb = band.afterDb = -12.0f + held[split][b];
            band.mineRho = 0.9f;
            band.reason = StereoReason::matched;
        }
    }

    const auto text = DynamicsMatch::packStereo (furthest);
    CHECK (text.isNotEmpty());

    for (const auto split : bothSplits)
    {
        const auto p = restored (withStereoText (matched().state, text), split == Split::tree);
        const auto data = p->getDynamics().getData();
        CHECK (data.valid && sameStereo (data.stereo, furthest) && p->getDynamics().getView().stereo.matched);

        const auto played = playedGains (*p);

        for (size_t b = 0; b < bandCount; ++b)
            CHECK_MSG (std::abs (static_cast<double> (played[b]) - static_cast<double> (held[indexOf (split)][b])) < 1.0e-4,
                       nameOf (split) << ", band " << b + 1 << ": held " << held[indexOf (split)][b] << " dB, played " << played[b]);
    }

    // An answer of all zeros (my mix matched to itself: there is nothing to do) is no match to
    // play, and the session says so: no stereo match is shown, its bands say why, and that is
    // what it saves and opens with. Nothing is played: the same bits as with the key off.
    Session session (material().mine, false, true);
    auto& p = session.processor;
    session.play (material().mine);
    session.match();

    const auto nothing = p.getDynamics().getData();
    const auto view = p.getDynamics().getView();
    CHECK (nothing.valid && nothing.stereo.valid && nothing.stereo.note == StereoNote::none && ! nothing.stereo.atWork());
    CHECK (view.matched && ! view.stereo.matched && view.stereo.note == StereoNote::none);

    for (const auto& split : view.stereo.bands)
        for (const auto& band : split)
            CHECK (band.reason == StereoReason::matched && std::abs (band.askedDb) < 0.3f);

    const auto state = saved (p);
    CHECK (stereoTextOf (state).isNotEmpty());
    const auto input = part (material().mine, 5 * 48000, 2 * 48000);

    for (const auto split : bothSplits)
    {
        const auto on = restored (state, split == Split::tree);
        CHECK (sameStereo (on->getDynamics().getData().stereo, nothing.stereo) && ! on->getDynamics().getView().stereo.matched);
        const auto with = throughPlugIn (*on, input);
        CHECK (allZero (on->getBands().getSideGainsDb()));

        const auto off = restored (state, split == Split::tree);
        setParameter (*off, params::id::stereoOn, 0.0f);
        CHECK (sameBits (throughPlugIn (*off, input), with));
    }
}

PROREF_TEST (monoSourceAgainstAWideReferenceIsLeftAlone)
{
    // The plan's test (5.4), through the plug-in: a mono mix against a wide reference is not
    // widened. Every gain is exactly 0, the session says why, and what leaves the plug-in is
    // what leaves it with the Stereo key off, to the bit (the dynamics play in both). Then the
    // same mono source with its right channel 3 dB down: a lean is not width either.
    const auto mid = width::midOf (material().mine);
    const auto wide = width::music (20.0, 18, { -3.0, -3.0, -3.0, -3.0 }, rate);
    const auto input = part (material().mine, 6 * 48000, 2 * 48000);

    for (const auto rightDb : { 0.0, -3.0 })
    {
        auto mono = width::fromMidSide (mid, {});

        for (auto& sample : mono.right)
            sample *= static_cast<float> (signals::dbToGain (rightDb));

        Session session (wide, false, true);
        auto& p = session.processor;
        session.play (mono);
        session.match();

        const auto data = p.getDynamics().getData();
        const auto view = p.getDynamics().getView();
        CHECK (data.valid && view.matched);
        CHECK_MSG (view.stereo.note == StereoNote::mixIsMono && ! view.stereo.matched, "right channel " << rightDb << " dB: note " << static_cast<int> (view.stereo.note));

        for (const auto split : bothSplits)
            CHECK_MSG (allZero (gainsOf (data.stereo, split)), "right channel " << rightDb << " dB, " << nameOf (split));

        // The session keeps the note, and opens with it.
        const auto state = saved (p);
        const auto opened = restored (state);
        CHECK (opened->getDynamics().getView().stereo.note == StereoNote::mixIsMono && sameStereo (opened->getDynamics().getData().stereo, data.stereo));

        const auto with = throughPlugIn (*opened, input);
        CHECK (allZero (opened->getBands().getSideGainsDb()));

        const auto off = restored (state);
        setParameter (*off, params::id::stereoOn, 0.0f);
        CHECK (sameBits (throughPlugIn (*off, input), with));
        CHECK (! sameBits (with, delayedBy (input, late)));         // the dynamics are in that sound
    }

    // And a mix that is mono in one band alone (its low mids), with the rest as wide as it was:
    // that band is not widened, exactly, and the bands above it are.
    const auto partly = width::scaleBandSides (material().mine, PerBand { 0.0, -200.0, 0.0, 0.0 }, Split::fir, rate);
    Session session (wide, false, true);
    session.play (partly);
    session.match();

    const auto data = session.processor.getDynamics().getData();
    CHECK (data.valid && data.stereo.valid && data.stereo.note == StereoNote::none && session.processor.getDynamics().getView().stereo.matched);
    show ("the low mids mono", data.stereo);

    for (const auto split : bothSplits)
    {
        const auto& bands = data.stereo.bands[indexOf (split)];
        CHECK_MSG (! (bands[1].sideDb < 0.0f) && ! (bands[1].sideDb > 0.0f), nameOf (split) << ": the mono band has a gain of " << bands[1].sideDb << " dB");
        CHECK_MSG (bands[1].reason == StereoReason::nearMono && bands[1].askedDb > 6.0f, nameOf (split) << ": reason " << static_cast<int> (bands[1].reason));
        CHECK_MSG (bands[2].sideDb > 1.0f && bands[3].sideDb > 1.0f, nameOf (split) << ": the wide bands were not widened");
    }
}

PROREF_TEST (stereoAtHalfHalvesEveryGainInDecibels)
{
    // Stereo at 50 % is half of each band's gain in decibels: what the engine says, and what is
    // heard. Read on the output, band by band, each band at 50 % lies under the straight line
    // from where it was to where it is at 100 %, and not far under: measured 0.06 to 0.24 dB
    // on this music, whose bands are narrowed and widened in turn.
    const auto& m = material();

    for (const auto split : bothSplits)
    {
        const auto lowLatency = split == Split::tree;
        const auto before = width::bandWidths (m.mine, split, rate);
        std::array<PerBand, 2> read {};
        std::array<Gains, 2> played {};
        static constexpr float amounts[2] = { 50.0f, 100.0f };

        for (size_t a = 0; a < 2; ++a)
        {
            const auto p = restored (matched().state, lowLatency);
            setParameter (*p, params::id::stereoAmount, amounts[a]);
            p->prepareToPlay (rate, 512);
            read[a] = width::bandWidths (heardInStep (*p, m.mine), split, rate);
            played[a] = p->getBands().getSideGainsDb();
        }

        double over = -100.0, under = -100.0;
        auto wider = 0, narrower = 0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            CHECK_NEAR (played[0][b], 0.5 * static_cast<double> (played[1][b]), 0.01);
            CHECK_NEAR (played[1][b], gainsOf (matched().data.stereo, split)[b], 1.0e-4);
            wider += played[1][b] > 0.5f ? 1 : 0;
            narrower += played[1][b] < -0.5f ? 1 : 0;

            const auto line = 0.5 * (before[b] + read[1][b]);
            over = std::max (over, read[0][b] - line);
            under = std::max (under, line - read[0][b]);
            CHECK_MSG (read[0][b] <= line, nameOf (split) << ", band " << b + 1 << ": " << read[0][b] << " dB at 50 %, the line is at " << line);
            CHECK_MSG (read[0][b] >= line - 0.35, nameOf (split) << ", band " << b + 1 << ": " << read[0][b] << " dB at 50 %, the line is at " << line);
        }

        CHECK (wider >= 2 && narrower >= 2);        // gains of both signs
        std::printf ("    %s: at 50 %% the bands read from %.3f to %.3f dB under the line from 0 to 100 %% (limits 0 and 0.35; the specification allows 0.02 over and 0.6 under)\n",
                     nameOf (split), -over, under);
    }
}

PROREF_TEST (stereoMatchAtFullMeetsTheReferenceThroughThePlugIn)
{
    // The reference is my music with each band's side scaled by the other split's band shapes:
    // no four gains of the split that plays make it exactly, and what leaves the plug-in at
    // 100 % still reads as the reference does, band by band. Both latency modes, Dynamics off.
    const auto& m = material();
    static constexpr double limits[2] = { 0.03, 0.1 };

    for (const auto split : bothSplits)
    {
        const auto other = split == Split::fir ? Split::tree : Split::fir;
        Session session (m.referenceCutBy[indexOf (other)], split == Split::tree);
        auto& p = session.processor;
        session.play (m.mine);
        session.match();

        const auto data = p.getDynamics().getData();
        CHECK (data.valid && data.stereo.valid && data.stereo.atWork());
        show ("cut by the other split", data.stereo);

        // What the plug-in measured of the reference's file, and what it makes of my music.
        const auto profile = p.getReferences().getSlot (0).stereo;
        CHECK (profile.valid);
        p.prepareToPlay (rate, 512);
        const auto read = width::bandWidths (heardInStep (p, m.mine), split, rate);
        double worst = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            const auto wanted = static_cast<double> (profile.bands[indexOf (split)][b].widthDb);
            worst = std::max (worst, std::abs (read[b] - wanted));
            CHECK_MSG (std::abs (read[b] - wanted) <= limits[indexOf (split)], nameOf (split) << ", band " << b + 1 << ": reads " << read[b] << " dB S/M, the reference " << wanted);
        }

        std::printf ("    %s: the output reads within %.3f dB of the reference (limit %.2f; the specification allows 0.5)\n", nameOf (split), worst, limits[indexOf (split)]);
    }
}

PROREF_TEST (sessionKeepsTheStereoMatch)
{
    // A session with both halves of its match playing, its Stereo Amount then turned to 80 %:
    // saved, and loaded into another plug-in before it is prepared, as hosts do. It holds the
    // same stereo match, sounds the same to the bit, and saves the same to the byte.
    const auto& made = matchedWithDynamics();
    const auto p = restored (made.state);
    setParameter (*p, params::id::stereoAmount, 80.0f);
    settle (*p);
    const auto state = saved (*p);
    const auto kept = p->getDynamics().getData();
    CHECK (kept.valid && kept.stereo.atWork() && sameStereo (kept.stereo, made.data.stereo));

    const auto xml = xmlOf (state);
    CHECK (xml != nullptr && xml->getIntAttribute ("stateVersion") == 4 && Processor::stateVersion == 4);

    // The stereo match lies beside the dynamics under a name of its own: 57 numbers of 16 bits.
    juce::MemoryBlock bytes;
    CHECK (bytes.fromBase64Encoding (stereoTextOf (state)) && bytes.getSize() == 114);
    CHECK (stereoTextOf (state) == DynamicsMatch::packStereo (kept.stereo));
    CHECK (sameStereo (DynamicsMatch::unpackStereo (stereoTextOf (state)), kept.stereo));

    const auto input = part (made.mine, 8 * 48000, 3 * 48000);
    p->prepareToPlay (rate, 512);
    const auto expected = throughPlugIn (*p, input);

    const auto q = restored (state);
    const auto loaded = q->getDynamics().getData();
    CHECK (loaded.valid && sameStereo (loaded.stereo, kept.stereo));
    CHECK (DynamicsMatch::pack (loaded) == DynamicsMatch::pack (kept));
    CHECK (q->getDynamics().getView().stereo.matched);
    CHECK_NEAR (q->getState().getRawParameterValue (params::id::stereoAmount)->load(), 80.0, 1.0e-4);
    CHECK (sameBits (throughPlugIn (*q, input), expected));
    CHECK (saved (*q) == state);

    // Both halves are in that sound: it is not my mix, not the dynamics alone and not the
    // stereo match alone.
    CHECK (! sameBits (expected, delayedBy (input, late)));

    for (const auto* key : { params::id::stereoOn, params::id::dynamicsOn })
    {
        const auto one = restored (state);
        setParameter (*one, key, 0.0f);
        const auto alone = throughPlugIn (*one, input);
        CHECK_MSG (! sameBits (alone, expected) && ! sameBits (alone, delayedBy (input, late)), key << " off");
    }

    // No stereo match packs to nothing, and nothing is no stereo match.
    CHECK (DynamicsMatch::packStereo ({}).isEmpty());
    CHECK (noStereo (DynamicsMatch::unpackStereo ({})));
}

PROREF_TEST (sessionOfM3OpensWithoutAStereoMatch)
{
    // A session saved by the build before there was a stereo match (SessionOfM3.h: written by
    // that build, kept as it wrote it). It opens with its EQ and its dynamics, and with no
    // stereo match: the Stereo key and Amount stand where they stand in a new session, on and
    // at 50 %, and have nothing to play. What leaves the plug-in is what leaves it with the key
    // off and the Amount at nothing, to the bit: the EQ and the dynamics alone.
    files::TempFolder temp;
    const auto input = part (matchedWithDynamics().mine, 4 * 48000, 3 * 48000);

    const auto opensAsBefore = [&input] (const juce::XmlElement& xml, const char* what)
    {
        CHECK (xml.getIntAttribute ("stateVersion") == 2);
        CHECK (xml.getChildByAttribute ("id", params::id::stereoOn) == nullptr && xml.getChildByAttribute ("id", params::id::stereoAmount) == nullptr);
        const auto state = stateOf (xml);

        const auto p = restored (state);
        const auto data = p->getDynamics().getData();
        const auto view = p->getDynamics().getView();
        CHECK_MSG (p->getTone().getMatch().valid && data.valid && view.matched, what);
        CHECK_MSG (noStereo (data.stereo) && ! view.stereo.matched && view.stereo.note == StereoNote::none, what);
        CHECK_NEAR (p->getState().getRawParameterValue (params::id::stereoAmount)->load(), 50.0, 0.0);
        CHECK_NEAR (p->getState().getRawParameterValue (params::id::stereoOn)->load(), 1.0, 0.0);

        // The dynamics are the ones the session holds, number for number.
        const auto* held = xml.getChildByName ("Dynamics");
        CHECK (held != nullptr && held->getStringAttribute ("data") == DynamicsMatch::pack (data));

        const auto expected = throughPlugIn (*p, input);
        CHECK_MSG (allZero (p->getBands().getSideGainsDb()), what);
        CHECK_MSG (! sameBits (expected, delayedBy (input, late)), what);

        const auto off = restored (state);
        setParameter (*off, params::id::stereoOn, 0.0f);
        setParameter (*off, params::id::stereoAmount, 0.0f);
        CHECK_MSG (sameBits (throughPlugIn (*off, input), expected), what << ": the Stereo key and Amount change what a session without a stereo match sounds like");

        // And it saves as today's sessions do, still without a stereo match.
        const auto now = xmlOf (saved (*p));
        CHECK (now != nullptr && now->getIntAttribute ("stateVersion") == 4);

        if (now != nullptr)
            CHECK (dynamicsIn (*now) != nullptr && ! dynamicsIn (*now)->hasAttribute ("stereo"));
    };

    const auto old = sessionOfM3 (temp.file ("not there.wav"));
    CHECK (old != nullptr);

    if (old == nullptr)
        return;

    CHECK (dynamicsIn (*old) != nullptr && ! dynamicsIn (*old)->hasAttribute ("stereo"));
    CHECK (slotIn (*old) != nullptr && slotIn (*old)->hasAttribute ("dynamics") && ! slotIn (*old)->hasAttribute ("stereo"));
    opensAsBefore (*old, "the session of the build before");

    // The same for a session of today with everything of the stereo match taken out of it.
    auto stripped = xmlOf (matchedWithDynamics().state);
    CHECK (stripped != nullptr);

    if (stripped == nullptr)
        return;

    stripped->setAttribute ("stateVersion", 2);
    dynamicsIn (*stripped)->removeAttribute ("stereo");
    slotIn (*stripped)->removeAttribute ("stereo");

    for (const auto* id : { params::id::stereoOn, params::id::stereoAmount })
        stripped->removeChildElement (stripped->getChildByAttribute ("id", id), true);

    opensAsBefore (*stripped, "today's session without its stereo match");

    // A plug-in that holds a stereo match and is given the old session has none left.
    const auto p = restored (matched().state);
    CHECK (p->getDynamics().getView().stereo.matched && ! allZero (playedGains (*p)));
    const auto state = stateOf (*old);
    p->setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    CHECK (p->getReferences().waitUntilLoaded (30000));
    settle (*p);
    CHECK (p->getDynamics().getData().valid && noStereo (p->getDynamics().getData().stereo));
    CHECK (! p->getDynamics().getView().stereo.matched);
    CHECK (allZero (playedGains (*p)));
}

PROREF_TEST (damagedStereoLosesTheStereoAlone)
{
    // A saved stereo match with one thing wrong in it: there is no stereo match then, and the
    // EQ and the dynamics of the same session are kept as they are. (The gains read from a
    // session go to the audio thread: one number out of place and none of them is used.)
    const auto whole = stereoTextOf (matched().state);
    const auto dynamics = DynamicsMatch::pack (matched().data);
    CHECK (whole.isNotEmpty() && dynamics.isNotEmpty());

    juce::MemoryBlock bytes;
    CHECK (bytes.fromBase64Encoding (whole) && bytes.getSize() == 114);
    const auto shorter = juce::MemoryBlock (bytes.getData(), bytes.getSize() - 2).toBase64Encoding();
    bytes.append ("\0\0", 2);
    const auto longer = bytes.toBase64Encoding();

    struct Case { const char* what; juce::String text; bool kept; };

    for (const auto& c : { Case { "as it was saved", whole, true },
                           Case { "one number short", shorter, false },
                           Case { "one number too many", longer, false },
                           Case { "not a text of the kind", "114.this is no stereo match", false },
                           Case { "a gain of +6.01 dB", withWholes (whole, { { valueOf (Split::fir, 1, gainField), 601 } }), false },
                           Case { "a gain of -12.01 dB", withWholes (whole, { { valueOf (Split::tree, 2, gainField), -1201 } }), false },
                           Case { "the low band at +0.01 dB", withWholes (whole, { { valueOf (Split::fir, 0, gainField), 1 } }), false },
                           Case { "the tree's low band at +0.01 dB", withWholes (whole, { { valueOf (Split::tree, 0, gainField), 1 } }), false },
                           Case { "a reason that there is none of", withWholes (whole, { { valueOf (Split::fir, 3, reasonField), 10 } }), false },
                           Case { "a note that there is none of", withWholes (whole, { { noteValue, 5 } }), false },
                           Case { "gains beside a note that says there are none", withWholes (whole, { { noteValue, static_cast<int> (StereoNote::mixIsMono) } }), false } })
    {
        const auto p = restored (withStereoText (matched().state, c.text));
        const auto data = p->getDynamics().getData();
        const auto view = p->getDynamics().getView();

        // The EQ and the dynamics: there, and the very ones.
        CHECK_MSG (p->getTone().getMatch().valid && data.valid && view.matched && DynamicsMatch::pack (data) == dynamics, c.what);

        if (c.kept)
        {
            CHECK_MSG (sameStereo (data.stereo, matched().data.stereo) && view.stereo.matched, c.what);
            CHECK_MSG (! allZero (playedGains (*p)), c.what);
            continue;
        }

        CHECK_MSG (noStereo (data.stereo), c.what << ": a stereo match was read");
        CHECK_MSG (! view.stereo.matched && view.stereo.note == StereoNote::none, c.what);
        CHECK_MSG (allZero (playedGains (*p)), c.what << ": side gains are played");

        // What it saves next holds no stereo match, and the dynamics still.
        const auto now = xmlOf (saved (*p));
        CHECK (now != nullptr && dynamicsIn (*now) != nullptr);

        if (now != nullptr && dynamicsIn (*now) != nullptr)
            CHECK_MSG (! dynamicsIn (*now)->hasAttribute ("stereo") && dynamicsIn (*now)->getStringAttribute ("data") == dynamics, c.what);
    }
}

PROREF_TEST (damagedDynamicsTakeTheStereoWithThem)
{
    // A session whose saved dynamics have lost one character, with its stereo match whole. The
    // window's "matched" and CLEAR MATCH go by the dynamics: a stereo match left alone would
    // play with nothing to show or clear it. So there is neither, and the EQ is kept.
    auto xml = xmlOf (matched().state);
    CHECK (xml != nullptr && dynamicsIn (*xml) != nullptr);

    if (xml == nullptr || dynamicsIn (*xml) == nullptr)
        return;

    const auto data = dynamicsIn (*xml)->getStringAttribute ("data");
    dynamicsIn (*xml)->setAttribute ("data", data.substring (0, 700) + data.substring (701));
    CHECK (dynamicsIn (*xml)->getStringAttribute ("stereo") == stereoTextOf (matched().state));

    const auto p = restored (stateOf (*xml));
    HostNotices notices (*p);
    const auto kept = p->getDynamics().getData();
    const auto view = p->getDynamics().getView();
    CHECK (p->getTone().getMatch().valid);
    CHECK (! kept.valid && noStereo (kept.stereo));
    CHECK (! view.matched && ! view.stereo.matched && view.stereo.note == StereoNote::none);

    // The engine is given nothing: my mix, late and bit for bit (the EQ is switched off here).
    const auto input = part (material().mine, 0, 2 * 48000);
    CHECK (sameBits (throughPlugIn (*p, input), delayedBy (input, late)));
    CHECK (allZero (p->getBands().getSideGainsDb()));

    // The next save holds the EQ's match alone, and CLEAR MATCH has that one thing to clear.
    const auto now = xmlOf (saved (*p));
    CHECK (now != nullptr && now->getChildByName ("Match") != nullptr && dynamicsIn (*now) == nullptr);
    p->clearMatch();
    CHECK (notices.take() == 1);
    CHECK (! p->getTone().getMatch().valid);
    p->clearMatch();
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);
}

PROREF_TEST (sessionSavedWhileSolvingHoldsOnePress)
{
    // Matched to one reference; then MATCH to another, and the session is saved before the
    // answer is there. What is saved is one press: the EQ, the dynamics and the stereo match of
    // the second reference (the save waits for the answer), or its EQ alone. And at no moment
    // does the plug-in hold the stereo match of one press beside the dynamics of another.
    const auto& m = material();
    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    session.addSecond (width::scaleBandSides (m.mine, PerBand { -3.0, -5.0, 4.0, -2.0 }, Split::tree, rate));
    const auto hashOf = [&p] (int slot) { return p.getReferences().getSlot (slot).hash; };
    const auto nameIn = [&p] (int slot) { return p.getReferences().getSlot (slot).name; };
    CHECK (hashOf (0).isNotEmpty() && hashOf (1).isNotEmpty() && hashOf (0) != hashOf (1));

    session.play (m.mine);
    int active = 1;

    for (const auto underWay : { false, true, false, true })
    {
        // Where the session stands before the press: matched to the other reference, both halves.
        const auto other = 1 - active;
        session.choose (other);
        session.match();
        const auto held = p.getDynamics().getData();
        CHECK (held.valid && held.referenceHash == hashOf (other) && held.stereo.atWork());

        session.choose (active);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);

        if (underWay)
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

        auto state = saved (p);

        // (Should the machine be so busy that the answer is not there in time, the save holds
        // the EQ alone: never anything of the other reference. Which of the two it holds, the
        // save itself says. The answer can arrive a moment after the save gave up waiting for
        // it, and the plug-in asked then is no longer solving.)
        const auto savedAs = xmlOf (state);
        CHECK (savedAs != nullptr);

        if (savedAs != nullptr && dynamicsIn (*savedAs) == nullptr)
        {
            const auto early = restored (state);
            CHECK (early->getTone().getMatch().valid && early->getTone().getMatch().referenceName == nameIn (active));
            CHECK (! early->getDynamics().getData().valid && noStereo (early->getDynamics().getData().stereo));
            CHECK (p.getDynamics().waitForAnswer (60000));
            state = saved (p);
        }

        const auto kept = p.getDynamics().getData();
        CHECK (kept.valid && kept.referenceHash == hashOf (active) && kept.stereo.atWork());
        CHECK_MSG (! sameStereo (kept.stereo, held.stereo), "the stereo match is still the one of \"" << nameIn (other) << "\"");

        const auto q = restored (state);
        const auto loaded = q->getDynamics().getData();
        CHECK (q->getTone().getMatch().valid && q->getTone().getMatch().referenceName == nameIn (active));
        CHECK_MSG (loaded.valid && loaded.referenceHash == hashOf (active), "the dynamics that were saved are those of \"" << loaded.referenceName << "\"");
        CHECK_MSG (sameStereo (loaded.stereo, kept.stereo), "the stereo match that was saved is not the one of this press");
        active = other;
    }

    // The same press watched from outside for as long as it is solved: whatever is held at any
    // moment is one press whole, the one before or this one.
    const auto other = 1 - active;
    session.choose (other);
    session.match();
    const auto held = p.getDynamics().getData();
    session.choose (active);
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));

    const auto deadline = juce::Time::getMillisecondCounter() + 60000u;
    auto looks = 0, mixed = 0;

    for (auto answered = false; ! answered && juce::Time::getMillisecondCounter() < deadline;)
    {
        answered = ! p.getDynamics().getView().solving;
        const auto now = p.getDynamics().getData();
        const auto ofTheOther = now.valid && now.referenceHash == hashOf (other) && sameStereo (now.stereo, held.stereo);
        const auto ofThisPress = now.valid && now.referenceHash == hashOf (active) && ! sameStereo (now.stereo, held.stereo);
        mixed += ofTheOther || ofThisPress ? 0 : 1;
        ++looks;
        juce::Thread::yield();
    }

    CHECK_MSG (mixed == 0, mixed << " of " << looks << " looks found the halves of two presses side by side");
    CHECK (! p.getDynamics().getView().solving && p.getDynamics().getData().referenceHash == hashOf (active));
    std::printf ("    looked %d times while the press was solved: one press whole each time\n", looks);
}

PROREF_TEST (prepareDuringASolveLeavesNoStereoOfAnotherReference)
{
    // The host prepares the plug-in while a press is being solved. The press is answered then
    // and there, as one for which too little of my mix had sounded; the EQ is the second
    // reference's already, and neither the dynamics nor the stereo match of the first stay
    // beside it, to play or to be saved. (Should the solver ever have its answer before the
    // prepare comes, that go shows nothing, and there is another.)
    const auto& m = material();
    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    session.addSecond (width::scaleBandSides (m.mine, PerBand { -3.0, -5.0, 4.0, -2.0 }, Split::tree, rate));
    const auto hashOf = [&p] (int slot) { return p.getReferences().getSlot (slot).hash; };
    auto caught = false;

    for (int attempt = 0; attempt < 10 && ! caught; ++attempt)
    {
        session.play (m.mine);
        session.choose (0);
        session.match();
        CHECK (p.getDynamics().getData().referenceHash == hashOf (0) && p.getDynamics().getView().stereo.matched);

        session.choose (1);
        CHECK (p.matchNow() == Processor::MatchOutcome::matched);
        p.prepareToPlay (rate, attempt % 2 == 0 ? 256 : 512);

        const auto kept = p.getDynamics().getData();
        caught = ! (kept.valid && kept.referenceHash == hashOf (1));

        if (! caught)
            continue;

        const auto view = p.getDynamics().getView();
        CHECK (! view.solving && ! view.matched && view.note == Note::needsMyMix);
        CHECK (! view.stereo.matched && view.stereo.note == StereoNote::none);
        CHECK_MSG (! kept.valid && noStereo (kept.stereo), "after the prepare a stereo match of the first reference is still held");
        CHECK (allZero (playedGains (p)));

        const auto opened = restored (saved (p));
        CHECK (opened->getTone().getMatch().valid);
        CHECK (! opened->getDynamics().getData().valid && noStereo (opened->getDynamics().getData().stereo));
    }

    CHECK_MSG (caught, "ten times the solver had its answer before the host prepared");
}

PROREF_TEST (hostIsToldOnlyWhenTheSessionChanges)
{
    // What a host hears of the stereo match beside its parameters: MATCH twice (the press, and
    // the answer with both halves in it), CLEAR MATCH once. A reference's width being measured,
    // the Stereo and Phase knobs and keys, the match coming to be out of step with the Phase
    // setting and in step again, and a session being restored are told nothing.
    const auto& m = material();
    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    HostNotices notices (p);

    // A region that was never measured: its dynamics and its width are measured here and now.
    p.getReferences().setRegion (0, { 1.0, 19.0 });
    CHECK (p.getDynamics().measureReference());
    CHECK (p.getReferences().getSlot (0).stereo.valid && p.getReferences().getSlot (0).dynamics.valid);
    CHECK (deliverMessages());
    CHECK_MSG (notices.take() == 0, "the host was told that a reference had been measured");

    setParameter (p, params::id::phaseAmount, 70.0f);
    setParameter (p, params::id::phaseOn, 1.0f);
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    session.play (m.mine);
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);
    settle (p);
    CHECK (deliverMessages());
    CHECK (notices.take() == 1);
    CHECK (p.getDynamics().getView().stereo.matched);
    const auto state = saved (p);

    const auto lineShows = [&p]
    {
        const auto valueOf = [&p] (const char* id) { return p.getState().getRawParameterValue (id)->load(); };
        return ui::ReferencingPanel::phaseLineShows (p.getDynamics().getView(), false, valueOf (params::id::dynamicsOn) > 0.5f, valueOf (params::id::stereoOn) > 0.5f,
                                                     valueOf (params::id::phaseOn) > 0.5f, valueOf (params::id::phaseAmount));
    };

    // The Phase knob and key, each away from what the match was made for and back again: the line
    // that says so comes and goes, and is no part of the session.
    CHECK (! lineShows());

    struct Move { const char* id; float value; bool shows; };

    for (const auto& move : { Move { params::id::phaseAmount, 40.0f, true }, Move { params::id::phaseAmount, 70.0f, false },
                              Move { params::id::phaseOn, 0.0f, true }, Move { params::id::phaseOn, 1.0f, false } })
    {
        setParameter (p, move.id, move.value);
        settle (p);
        CHECK (deliverMessages());
        CHECK (lineShows() == move.shows);
        CHECK_MSG (notices.take() == 0, "the host was told of " << move.id << " at " << move.value);
    }

    // The knob and the key are parameters: the host hears of those by itself.
    setParameter (p, params::id::stereoAmount, 30.0f);
    setParameter (p, params::id::stereoOn, 0.0f);
    setParameter (p, params::id::stereoOn, 1.0f);
    settle (p);
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    p.clearMatch();
    CHECK (notices.take() == 1);
    CHECK (! p.getDynamics().getView().stereo.matched);
    p.clearMatch();
    CHECK (deliverMessages());
    CHECK (notices.take() == 0);

    p.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
    CHECK (p.getReferences().waitUntilLoaded (30000));
    settle (p);
    CHECK (deliverMessages());
    CHECK (p.getDynamics().getView().stereo.matched);
    CHECK_NEAR (p.getDynamics().getView().phasePercent, 70.0, 0.0);
    CHECK_MSG (notices.take() == 0, "a restore told the host that the session had changed");
    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (slotOfM3GetsItsStereoProfileWhenTheFileIsThere)
{
    // A slot as a session of the build before has it: its region's dynamics kept, and no
    // width. With the file there, the width is measured when the reference is (here at once, on
    // this thread). The dynamics it had kept stay as they were kept, to the last digit: one of
    // their numbers is moved by a thousandth here, so that measuring them again would show.
    const auto& m = material();
    juce::String keptText, widthText;
    juce::MemoryBlock state;
    files::TempFolder temp;
    const auto file = temp.file ("reference.wav");
    CHECK (files::write (file, m.referenceCutBy[indexOf (Split::tree)], rate));

    {
        Session session (file, false, false);
        CHECK (session.processor.getDynamics().measureReference());
        auto xml = xmlOf (saved (session.processor));
        CHECK (xml != nullptr && slotIn (*xml) != nullptr);

        if (xml == nullptr || slotIn (*xml) == nullptr)
            return;

        auto* slot = slotIn (*xml);
        widthText = slot->getStringAttribute ("stereo");
        CHECK (widthText.isNotEmpty());

        // (The first band's contrast: the 202nd of its numbers.)
        juce::MemoryBlock bytes;
        CHECK (bytes.fromBase64Encoding (slot->getStringAttribute ("dynamics")) && bytes.getSize() == 1632);
        const auto low = static_cast<std::uint8_t> (bytes[2 * 201]);
        bytes[2 * 201] = static_cast<char> (static_cast<std::uint8_t> (low < 128 ? low + 1 : low - 1));
        keptText = bytes.toBase64Encoding();
        CHECK (keptText != slot->getStringAttribute ("dynamics"));

        slot->setAttribute ("dynamics", keptText);
        slot->removeAttribute ("stereo");
        xml->setAttribute ("stateVersion", 2);

        for (const auto* id : { params::id::stereoOn, params::id::stereoAmount })
            xml->removeChildElement (xml->getChildByAttribute ("id", id), true);

        state = stateOf (*xml);
    }

    const auto p = restored (state);
    HostNotices notices (*p);
    CHECK (reference::ReferenceLibrary::packDynamics (p->getReferences().getSlot (0).dynamics) == keptText);

    CHECK (p->getDynamics().measureReference());
    const auto slot = p->getReferences().getSlot (0);
    CHECK (slot.stereo.valid && slot.dynamics.valid);
    CHECK_MSG (reference::ReferenceLibrary::packDynamics (slot.dynamics) == keptText, "the dynamics the slot had kept were written again");
    CHECK (reference::ReferenceLibrary::packStereo (slot.stereo) == widthText);     // what a slot of today measures

    const auto now = xmlOf (saved (*p));
    CHECK (now != nullptr && slotIn (*now) != nullptr);

    if (now != nullptr && slotIn (*now) != nullptr)
    {
        CHECK (slotIn (*now)->getStringAttribute ("dynamics") == keptText);
        CHECK (slotIn (*now)->getStringAttribute ("stereo") == widthText);
    }

    CHECK (deliverMessages());
    CHECK_MSG (notices.take() == 0, "the host was told that a reference had been measured");

    // And with nobody asking for it: the module measures the width by itself once the
    // reference has been left alone for a moment, as it measures a new reference. (Asked until
    // it has, never for a set time.) The dynamics stay as they were kept, to the last digit,
    // and the host is told nothing.
    const auto q = restored (state);
    HostNotices unasked (*q);
    CHECK (reference::ReferenceLibrary::packDynamics (q->getReferences().getSlot (0).dynamics) == keptText);
    CHECK_MSG (widthIsMeasuredWithin (*q, 30000), "the slot's width was not measured without being asked for");

    const auto later = q->getReferences().getSlot (0);
    CHECK (reference::ReferenceLibrary::packStereo (later.stereo) == widthText);
    CHECK_MSG (reference::ReferenceLibrary::packDynamics (later.dynamics) == keptText, "the dynamics the slot had kept were written again");
    CHECK (deliverMessages());
    CHECK_MSG (unasked.take() == 0, "the host was told that a reference had been measured");
}

PROREF_TEST (slotOfM3WithoutItsFileMatchesDynamicsAlone)
{
    // The session of the build before, its reference's file gone: how the region's levels move
    // was kept with the slot, how wide it is never was. MATCH gives the EQ and the dynamics as
    // it did, and the stereo match says what it lacks. The session keeps saying so.
    files::TempFolder temp;
    const auto old = sessionOfM3 (temp.file ("not there.wav"));
    CHECK (old != nullptr);

    if (old == nullptr)
        return;

    const auto p = restored (stateOf (*old));
    const auto slot = p->getReferences().getSlot (0);
    CHECK (slot.status == reference::ReferenceLibrary::Status::offline && slot.dynamics.valid && ! slot.stereo.valid);

    p->clearMatch();
    heard (*p, material().mine);
    CHECK (p->matchNow() == Processor::MatchOutcome::matched);
    settle (*p);

    const auto view = p->getDynamics().getView();
    const auto data = p->getDynamics().getData();
    CHECK_MSG (view.matched && ! view.solving && view.note == Note::none, "the dynamics were not matched: note " << static_cast<int> (view.note));
    CHECK (view.stereo.note == StereoNote::needsTheFile && ! view.stereo.matched);
    CHECK (data.valid && ! data.stereo.valid && ! data.stereo.atWork());
    CHECK (allZero (playedGains (*p)));

    const auto state = saved (*p);
    CHECK (stereoTextOf (state).isNotEmpty());
    const auto opened = restored (state);
    CHECK (opened->getDynamics().getView().matched && opened->getDynamics().getView().stereo.note == StereoNote::needsTheFile);
    CHECK (saved (*opened) == state);
}

PROREF_TEST (clearMatchClearsTheStereoToo)
{
    const auto p = restored (matched().state);
    HostNotices notices (*p);
    CHECK (p->getDynamics().getView().stereo.matched && ! allZero (playedGains (*p)));

    p->clearMatch();
    CHECK (notices.take() == 1);

    const auto view = p->getDynamics().getView();
    const auto data = p->getDynamics().getData();
    CHECK (! view.matched && ! view.stereo.matched && view.stereo.note == StereoNote::none);
    CHECK (! data.valid && noStereo (data.stereo));

    for (const auto& split : view.stereo.bands)
        for (const auto& band : split)
            CHECK (! (band.sideDb < 0.0f) && ! (band.sideDb > 0.0f));

    // Nothing is left to play or to save: my mix, late and bit for bit.
    const auto input = part (material().mine, 0, 2 * 48000);
    p->prepareToPlay (rate, 512);
    CHECK (sameBits (throughPlugIn (*p, input), delayedBy (input, late)));
    CHECK (allZero (p->getBands().getSideGainsDb()));

    const auto now = xmlOf (saved (*p));
    CHECK (now != nullptr && dynamicsIn (*now) == nullptr && now->getChildByName ("Match") == nullptr);

    // The reference's width is not the match's: it stays with its slot.
    CHECK (p->getReferences().getSlot (0).stereo.valid);
}

PROREF_TEST (sessionSavedAt48OpensAt96WithTheSameStereoMatch)
{
    // A side gain is a number of decibels for a band, whatever the sample rate. A session
    // matched at 48 kHz and opened at 96 kHz holds the same stereo match, shows the same and
    // plays the same gains; and the same music, at twice the rate, leaves the plug-in as wide.
    //
    // How wide is read with the linear-phase bands' shapes in both modes: they are the same
    // shapes at both rates (held below: the 48 kHz output, put at twice the rate, reads the
    // same). The tree's are not quite, and a reading with them would measure itself as well:
    // it is printed beside the other, and not held.
    const auto& m = material();
    const auto mineAt96 = atTwiceTheRate (m.mine);
    static constexpr double limits[2] = { 0.01, 0.1 };

    for (const auto split : bothSplits)
    {
        const auto lowLatency = split == Split::tree;
        const auto at48 = restored (matched().state, lowLatency);
        const auto at96 = restored (matched().state, lowLatency, 96000.0);
        CHECK (sameStereo (at96->getDynamics().getData().stereo, at48->getDynamics().getData().stereo));
        CHECK (sameStereo (at96->getDynamics().getData().stereo, matched().data.stereo));
        CHECK (at96->getDynamics().getView().stereo.matched);

        const auto out48 = heardInStep (*at48, m.mine);
        const auto out96 = heardInStep (*at96, mineAt96);
        const auto played48 = at48->getBands().getSideGainsDb(), played96 = at96->getBands().getSideGainsDb();

        const auto before = width::bandWidths (m.mine, Split::fir, rate);
        const auto read48 = width::bandWidths (out48, Split::fir, rate);
        const auto read96 = width::bandWidths (out96, Split::fir, 96000.0);
        const auto sameSound = width::bandWidths (atTwiceTheRate (out48), Split::fir, 96000.0);
        double worst = 0.0, least = 100.0, reading = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            CHECK (std::memcmp (&played48[b], &played96[b], sizeof (float)) == 0 && std::abs (played96[b]) > 0.5f);
            CHECK_NEAR (played96[b], gainsOf (matched().data.stereo, split)[b], 1.0e-4);
            worst = std::max (worst, std::abs (read96[b] - read48[b]));
            least = std::min (least, std::abs (read48[b] - before[b]));
            reading = std::max (reading, std::abs (sameSound[b] - read48[b]));
            CHECK_MSG (std::abs (read96[b] - read48[b]) <= limits[indexOf (split)],
                       nameOf (split) << ", band " << b + 1 << ": " << read96[b] << " dB S/M at 96 kHz, " << read48[b] << " at 48 kHz");
        }

        CHECK_MSG (reading <= 0.005, "the reading itself is " << reading << " dB apart between the two rates");
        CHECK_GREATER (least, 1.0);         // every band was moved: the two runs agree on something

        const auto tree48 = width::bandWidths (out48, Split::tree, rate);
        const auto tree96 = width::bandWidths (out96, Split::tree, 96000.0);
        const auto treeSame = width::bandWidths (atTwiceTheRate (out48), Split::tree, 96000.0);
        double byTheTree = 0.0, treeReading = 0.0;

        for (size_t b = 0; b < bandCount; ++b)
        {
            byTheTree = std::max (byTheTree, std::abs (tree96[b] - tree48[b]));
            treeReading = std::max (treeReading, std::abs (treeSame[b] - tree48[b]));
        }

        std::printf ("    %s: the same music reads within %.3f dB at 96 kHz of what it reads at 48 kHz (limit %.2f; the reading itself %.3f dB apart)\n",
                     nameOf (split), worst, limits[indexOf (split)], reading);
        std::printf ("      read with the tree's shapes: %.3f dB, of which the reading itself up to %.3f dB\n", byTheTree, treeReading);
    }
}

PROREF_TEST (secondMatchAgainstAnotherReferenceReplacesBothHalves)
{
    // MATCH against the first slot, then against the second: the dynamics and the stereo match
    // are both the second's, by one answer, as if the first press had never been.
    std::atomic<int> changes { 0 };
    const auto& m = material();
    const auto second = width::scaleBandSides (m.mine, PerBand { -3.0, -5.0, 4.0, -2.0 }, Split::tree, rate);

    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    HostNotices notices (p);
    const auto tellThePlugIn = p.getDynamics().onDataChange;
    p.getDynamics().onDataChange = [&changes, tellThePlugIn]
    {
        ++changes;
        tellThePlugIn();
    };

    session.play (m.mine);
    session.match();
    const auto first = p.getDynamics().getData();
    CHECK (first.valid && first.stereo.atWork());
    CHECK (deliverMessages());
    CHECK (notices.take() == 2 && changes.load() == 1);

    session.addSecond (second);
    CHECK (p.matchNow() == Processor::MatchOutcome::matched);
    CHECK (notices.take() == 1);
    settle (p);
    CHECK (deliverMessages());
    CHECK (notices.take() == 1);
    CHECK_MSG (changes.load() == 2, "the second press's answer was said " << changes.load() - 1 << " times");

    const auto data = p.getDynamics().getData();
    const auto view = p.getDynamics().getView();
    CHECK (data.valid && data.referenceHash == p.getReferences().getSlot (1).hash && view.referenceName == p.getReferences().getSlot (1).name);
    CHECK (view.stereo.matched && ! sameStereo (data.stereo, first.stereo));
    show ("the second reference", data.stereo);

    // It is what a press against the second reference gives where there never was a first:
    // the same mix was captured, so the same answer to the last digit, in both halves.
    Session alone (second);
    alone.play (m.mine);
    alone.match();
    const auto expected = alone.processor.getDynamics().getData();
    CHECK (expected.valid && sameStereo (data.stereo, expected.stereo));
    CHECK (DynamicsMatch::pack (data) == DynamicsMatch::pack (expected));

    // And it is what plays.
    CHECK (furthestApart (playedGains (p), gainsOf (data.stereo, Split::fir)) < 1.0e-4);
    p.getDynamics().onDataChange = tellThePlugIn;
}

PROREF_TEST (slotOfM3StillLoadingWaitsForItsStereoProfile)
{
    // The module by itself, with a reference as a slot of the build before gives it while its
    // file is being read: the region's dynamics kept, no width, and no audio yet. The file is
    // on its way, so the press waits for it: it does not settle for the dynamics alone and say
    // that the file is needed. When the audio is in, the width is measured (the dynamics are
    // not measured again), and one answer holds both halves.
    const auto& m = material();
    files::TempFolder temp;
    const auto file = temp.file ("reference.wav");
    CHECK (files::write (file, m.referenceCutBy[indexOf (Split::tree)], rate));
    const auto loaded = reference::loadReference (file, rate);
    CHECK (loaded.audio != nullptr && loaded.hash.isNotEmpty());

    if (loaded.audio == nullptr)
        return;

    Rig rig (m.mine);
    const reference::Region region { 0.0, 20.0 };

    engine::ReferenceTake whole;
    whole.slot = 0;
    whole.name = "reference";
    whole.hash = loaded.hash;
    whole.region = region;
    whole.audio = loaded.audio;
    rig.set (whole);

    // What a slot of today has kept, and what a press against it gives.
    CHECK (rig.module.measureReference());
    const auto measured = rig.get();
    CHECK (measured.dynamics.valid && measured.stereo.valid);
    rig.module.startMatch ("reference", loaded.hash, region);
    CHECK (rig.module.waitForAnswer (60000));
    rig.module.update();
    const auto expected = rig.module.getData();
    CHECK (expected.valid && expected.stereo.valid && expected.stereo.atWork());
    rig.module.clearMatch();
    rig.module.update();

    auto kept = 0, keptWithDynamics = 0;
    const auto readCounts = [&rig, &kept, &keptWithDynamics]
    {
        const juce::ScopedLock sl (rig.takeLock);
        kept = rig.kept;
        keptWithDynamics = rig.keptWithDynamics;
    };

    readCounts();
    CHECK (kept == 1 && keptWithDynamics == 1);
    CHECK (rig.changes.load() == 1);

    // The slot of the build before, its file still being read.
    auto reading = measured;
    reading.stereo = {};
    reading.audio = nullptr;
    reading.loading = true;
    rig.set (reading);
    rig.changes.store (0);
    rig.module.startMatch ("reference", loaded.hash, region);

    for (int turn = 0; turn < 3; ++turn)
    {
        // (The wait comes back as soon as the solver's thread has seen how things stand.)
        CHECK_MSG (! rig.module.waitForAnswer (20000), "the press did not wait for its file");
        rig.module.update();

        const auto view = rig.module.getView();
        CHECK_MSG (view.solving && ! view.matched && view.note == Note::none, "the press did not wait for its file");
        CHECK_MSG (view.stereo.note != StereoNote::needsTheFile && ! view.stereo.matched, "a file that is on its way was said to be needed");
        CHECK (! rig.module.getData().valid && ! rig.module.getDataForState().valid);
    }

    CHECK (rig.changes.load() == 0);

    // The file is in. As soon as the solver's thread has seen that (asked until it has, never
    // for a set time), the press is answered.
    auto in = reading;
    in.audio = loaded.audio;
    in.loading = false;
    rig.set (in);
    auto answered = false;

    for (const auto deadline = juce::Time::getMillisecondCounter() + 60000u; ! answered && juce::Time::getMillisecondCounter() < deadline;)
        answered = rig.module.waitForAnswer (60000);

    CHECK (answered);
    rig.module.update();

    const auto view = rig.module.getView();
    const auto data = rig.module.getData();
    CHECK (view.matched && ! view.solving && view.note == Note::none);
    CHECK (view.stereo.matched && view.stereo.note == StereoNote::none);
    CHECK_MSG (rig.changes.load() == 1, "both halves came by " << rig.changes.load() << " answers");

    // It is the answer of a press against a slot that had its width all along.
    CHECK (data.valid && sameStereo (data.stereo, expected.stereo));
    CHECK (DynamicsMatch::pack (data) == DynamicsMatch::pack (expected));

    // The width was kept with the slot, by itself: the dynamics that were kept were left alone.
    readCounts();
    CHECK (kept == 2);
    CHECK_MSG (keptWithDynamics == 1, "the dynamics that the slot had kept were measured again");
    CHECK (rig.get().stereo.valid);
    CHECK (reference::ReferenceLibrary::packStereo (rig.get().stereo) == reference::ReferenceLibrary::packStereo (measured.stereo));
}

PROREF_TEST (clearMatchOrRestoreDuringASolveLeavesNoStereoOfThatPress)
{
    // CLEAR MATCH, and a session restored, between a press and its answer: nothing of that
    // press is kept, neither dynamics nor a stereo match, and nobody is told of an answer.
    //
    // 1. The module by itself, the press stopped at a known place: its reference has still to
    // be measured, and the moment the job hands on what it measured, the press is taken back.
    const auto& m = material();
    const auto& held = matched().data;
    files::TempFolder temp;
    const auto file = temp.file ("another.wav");
    CHECK (files::write (file, m.referenceCutBy[indexOf (Split::fir)], rate));
    const auto loaded = reference::loadReference (file, rate);
    CHECK (loaded.audio != nullptr && loaded.hash.isNotEmpty() && loaded.hash != held.referenceHash);

    if (loaded.audio == nullptr)
        return;

    {
        std::atomic<int> takeBack { 0 };            // 1: CLEAR MATCH, 2: the session restored
        std::atomic<int> takenBack { 0 };
        Rig rig (m.mine);
        const reference::Region region { 0.0, 20.0 };

        rig.whenKept = [&rig, &held, &takeBack, &takenBack]
        {
            const auto how = takeBack.exchange (0);

            if (how == 1)
                rig.module.clearMatch();
            else if (how == 2)
                rig.module.setData (held);

            takenBack += how != 0 ? 1 : 0;
        };

        // A press whose reference is not measured yet: its file is "being read" until the press
        // is in, so that nobody measures it ahead of the job.
        const auto press = [&rig, &loaded, region]
        {
            engine::ReferenceTake take;
            take.slot = 0;
            take.name = "another";
            take.hash = loaded.hash;
            take.region = region;
            take.loading = true;
            rig.set (take);
            rig.module.startMatch ("another", loaded.hash, region);
            CHECK (! rig.module.waitForAnswer (20000));

            take.loading = false;
            take.audio = loaded.audio;
            rig.set (take);
        };

        const auto throughWithIt = [&rig]
        {
            auto answered = false;

            for (const auto deadline = juce::Time::getMillisecondCounter() + 60000u; ! answered && juce::Time::getMillisecondCounter() < deadline;)
                answered = rig.module.waitForAnswer (60000);

            CHECK (answered);
            rig.module.update();
        };

        for (const auto how : { 1, 2, 1 })
        {
            // Where the session stands before the press: a match of another reference.
            rig.module.setData (held);
            rig.module.update();
            rig.changes.store (0);
            takenBack.store (0);
            takeBack.store (how);
            press();
            throughWithIt();

            CHECK_MSG (takenBack.load() == 1, "the press was not taken back while it was being solved");
            const auto view = rig.module.getView();
            const auto data = rig.module.getData();
            CHECK (! view.solving && view.note == Note::none);
            CHECK_MSG (rig.changes.load() == 0, "an answer was told of a press that was taken back");
            CHECK (rig.get().stereo.valid);         // the reference's own measures are kept all the same

            if (how == 1)
            {
                CHECK (! view.matched && ! view.stereo.matched && view.stereo.note == StereoNote::none);
                CHECK_MSG (! data.valid && noStereo (data.stereo), "after CLEAR MATCH something of the press is held");
            }
            else
            {
                CHECK (view.matched && view.stereo.matched && data.referenceHash == held.referenceHash);
                CHECK_MSG (DynamicsMatch::pack (data) == DynamicsMatch::pack (held) && sameStereo (data.stereo, held.stereo),
                           "the session that was restored holds something of the press");
            }
        }

        // Left alone, the same press is answered: both halves, told once.
        rig.module.clearMatch();
        rig.module.update();
        rig.changes.store (0);
        press();
        throughWithIt();
        CHECK (takenBack.load() == 1);
        CHECK (rig.module.getView().matched && rig.module.getView().stereo.matched);
        CHECK (rig.module.getData().referenceHash == loaded.hash && ! sameStereo (rig.module.getData().stereo, held.stereo));
        CHECK (rig.changes.load() == 1);
        rig.whenKept = nullptr;
    }

    // 2. Through the plug-in, with its own thread in the middle of solving: my mix has been
    // read and the dynamics are being solved when the press is taken back. (Should the solver
    // ever be through before that, the go shows nothing and there is another.)
    std::atomic<int> changes { 0 };
    Session session (m.referenceCutBy[indexOf (Split::tree)]);
    auto& p = session.processor;
    const auto tellThePlugIn = p.getDynamics().onDataChange;
    p.getDynamics().onDataChange = [&changes, tellThePlugIn]
    {
        ++changes;
        tellThePlugIn();
    };

    // (The session that is restored holds both references: a go that showed nothing leaves the
    // next one its second slot to press MATCH against.)
    session.addSecond (m.referenceCutBy[indexOf (Split::fir)]);
    session.choose (0);
    session.play (m.mine);
    session.match();
    const auto earlier = saved (p);
    const auto first = p.getDynamics().getData();
    CHECK (first.valid && first.stereo.atWork() && first.referenceHash == p.getReferences().getSlot (0).hash);
    CHECK (p.getReferences().getSlot (1).profile.valid);

    for (const auto restore : { false, true })
    {
        auto caught = false;

        for (int attempt = 0; attempt < 10 && ! caught; ++attempt)
        {
            session.choose (0);
            session.match();
            session.choose (1);
            changes.store (0);
            CHECK (p.matchNow() == Processor::MatchOutcome::matched);
            CHECK (playUntilTheSolverHasReadMyMix (p, m.mine));
            caught = p.getDynamics().getView().solving;

            if (restore)
                p.setStateInformation (earlier.getData(), static_cast<int> (earlier.getSize()));
            else
                p.clearMatch();

            p.getDynamics().update();

            for (int look = 0; look < 2; ++look)
            {
                const auto view = p.getDynamics().getView();
                const auto data = p.getDynamics().getData();
                CHECK (! view.solving && view.note == Note::none);

                if (restore)
                {
                    CHECK (view.matched && view.stereo.matched);
                    CHECK_MSG (DynamicsMatch::pack (data) == DynamicsMatch::pack (first) && sameStereo (data.stereo, first.stereo),
                               "the session that was restored holds something of the press");
                }
                else
                {
                    CHECK (! view.matched && ! view.stereo.matched && view.stereo.note == StereoNote::none);
                    CHECK_MSG (! data.valid && noStereo (data.stereo), "after CLEAR MATCH something of the press is held");
                }

                // And it stays so when the threads have had another turn.
                CHECK (p.getReferences().waitUntilLoaded (30000));
                settle (p);
            }

            if (caught)
                CHECK_MSG (changes.load() == 0, "an answer was told of a press that was taken back");
        }

        CHECK_MSG (caught, "ten times the solver was through before the press was taken back");
    }

    p.getDynamics().onDataChange = tellThePlugIn;
}

PROREF_TEST (everyModuleOffIsMyMixBitForBit)
{
    // A session with both halves of its match at work, in Mastering. With the Dynamics and the
    // Stereo both off, each by its key or by an Amount of nothing, what leaves the plug-in is
    // my mix, late and bit for bit. With one of them on, that one is heard: the stereo match
    // alone moves the side and leaves the mono sum where it was. The same for the phase repair,
    // which needs no match, with a mix whose right channel is upside down.
    const auto& made = matchedWithDynamics();
    const auto input = part (made.mine, 6 * 48000, 3 * 48000);
    const auto unchanged = delayedBy (input, late);

    struct Off { const char* what; const char* dynamics; const char* stereo; };

    for (const auto& off : { Off { "both keys off", params::id::dynamicsOn, params::id::stereoOn },
                             Off { "both Amounts at nothing", params::id::dynamicsAmount, params::id::stereoAmount },
                             Off { "the Dynamics key off, the Stereo Amount at nothing", params::id::dynamicsOn, params::id::stereoAmount },
                             Off { "the Dynamics Amount at nothing, the Stereo key off", params::id::dynamicsAmount, params::id::stereoOn } })
    {
        const auto p = restored (made.state);
        setParameter (*p, off.dynamics, 0.0f);
        setParameter (*p, off.stereo, 0.0f);
        CHECK_MSG (sameBits (throughPlugIn (*p, input), unchanged), off.what);
        CHECK (p->getDynamics().getView().matched && p->getDynamics().getView().stereo.matched);
    }

    // All four, over a mix that Phase would repair: off by their keys, and then by their knobs.
    {
        auto faulty = part (input, 0, 3 * 48000);

        for (auto& sample : faulty.right)
            sample = -sample;

        for (const auto byKeys : { true, false })
        {
            const auto p = restored (made.state);

            for (const auto* id : { params::id::toneOn, params::id::dynamicsOn, params::id::stereoOn, params::id::phaseOn })
                setParameter (*p, id, byKeys ? 0.0f : 1.0f);

            for (const auto* id : { params::id::toneAmount, params::id::dynamicsAmount, params::id::stereoAmount, params::id::phaseAmount })
                setParameter (*p, id, byKeys ? 100.0f : 0.0f);

            settle (*p);
            CHECK (p->getTone().getView().matched && p->getDynamics().getView().stereo.matched);
            CHECK_MSG (sameBits (throughPlugIn (*p, faulty), delayedBy (faulty, late)), (byKeys ? "all four keys off" : "all four knobs at nothing"));

            // And Phase alone is heard.
            setParameter (*p, params::id::phaseOn, 1.0f);
            setParameter (*p, params::id::phaseAmount, 100.0f);
            settle (*p);
            CHECK (! sameBits (throughPlugIn (*p, faulty), delayedBy (faulty, late)));
        }
    }

    // The three knobs of the match at nothing with every key of it on, as the README says it. The press made an
    // EQ match as well, and that one is heard as soon as the Tone knob alone is up.
    //
    // The session was saved with the Tone key off, and the EQ's filter for the key and the knob
    // as they are set here is made by the EQ's own thread, at its next look. That look is taken
    // here (settle), so that what is played is the new filter however busy this machine is:
    // played at once, the three seconds were through before the thread had looked in 7 runs of
    // 20 on the build machine, and the Tone knob at 100 was then my mix bit for bit.
    for (const auto toneAmount : { 0.0f, 100.0f })
    {
        const auto p = restored (made.state);
        setParameter (*p, params::id::toneOn, 1.0f);
        setParameter (*p, params::id::toneAmount, toneAmount);
        setParameter (*p, params::id::dynamicsAmount, 0.0f);
        setParameter (*p, params::id::stereoAmount, 0.0f);
        settle (*p);
        CHECK (p->getTone().getView().matched);
        CHECK_MSG (sameBits (throughPlugIn (*p, input), unchanged) == (toneAmount <= 0.0f),
                   "every key on, the Dynamics and Stereo knobs at nothing, the Tone knob at " << toneAmount);
    }

    // The stereo match alone.
    for (const auto* dynamicsOff : { params::id::dynamicsOn, params::id::dynamicsAmount })
    {
        const auto p = restored (made.state);
        setParameter (*p, dynamicsOff, 0.0f);
        const auto out = throughPlugIn (*p, input);
        CHECK_MSG (! sameBits (out, unchanged), dynamicsOff << " at nothing: the stereo match is not heard");
        CHECK (! allZero (p->getBands().getSideGainsDb()));

        const auto side = apartDb (width::sideOf (unchanged), width::sideOf (out));
        const auto mono = apartDb (width::midOf (unchanged), width::midOf (out));
        CHECK_MSG (side > -13.0, "the side is " << side << " dB from my mix's");
        CHECK_MSG (mono < -135.0, "the mono sum is " << mono << " dB from my mix's");

        std::printf ("    the stereo match alone (%s at nothing): the side %.1f dB from my mix's, the mono sum %.1f dB (limits -13 and -135; the specification allows -120)\n",
                     dynamicsOff, side, mono);
    }

    // The dynamics alone.
    for (const auto* stereoOff : { params::id::stereoOn, params::id::stereoAmount })
    {
        const auto p = restored (made.state);
        setParameter (*p, stereoOff, 0.0f);
        const auto out = throughPlugIn (*p, input);
        CHECK_MSG (! sameBits (out, unchanged), stereoOff << " at nothing: the dynamics are not heard");
        CHECK (allZero (p->getBands().getSideGainsDb()));
    }
}

PROREF_TEST (stereoKeyThatIsNotANumberIsOff)
{
    // The Stereo key and Amount as the audio thread reads them, with something in them that
    // is not a number (a host's fault, or a damaged automation lane): the stereo match is not
    // played then. The same bits as with the key off, and nothing in the output that is not a
    // number. (The Amount is the band engine's to refuse as well, and step 2's test holds it
    // there; the key is read here.)
    const auto& made = matchedWithDynamics();
    const auto input = part (made.mine, 6 * 48000, 2 * 48000);
    static constexpr float notANumber = std::numeric_limits<float>::quiet_NaN();
    static constexpr float withoutEnd = std::numeric_limits<float>::infinity();

    const auto off = restored (made.state);
    setParameter (*off, params::id::stereoOn, 0.0f);
    const auto expected = throughPlugIn (*off, input);

    const auto on = restored (made.state);
    CHECK (! sameBits (throughPlugIn (*on, input), expected));

    struct Case { const char* what; const char* id; float value; };

    for (const auto& c : { Case { "the key not a number", params::id::stereoOn, notANumber },
                           Case { "the key without end", params::id::stereoOn, withoutEnd },
                           Case { "the key without end, downwards", params::id::stereoOn, -withoutEnd },
                           Case { "the Amount not a number", params::id::stereoAmount, notANumber },
                           Case { "the Amount without end", params::id::stereoAmount, withoutEnd },
                           Case { "the Amount without end, downwards", params::id::stereoAmount, -withoutEnd } })
    {
        const auto p = restored (made.state);
        p->getState().getRawParameterValue (c.id)->store (c.value);
        const auto out = throughPlugIn (*p, input);
        CHECK_MSG (allFinite (out), c.what);
        CHECK_MSG (sameBits (out, expected), c.what << ": the stereo match is played");
        CHECK_MSG (allZero (p->getBands().getSideGainsDb()), c.what);
    }
}

PROREF_TEST (slotKeepsItsStereoProfile)
{
    // How wide a reference's region is goes into the session with its slot, beside how its
    // levels move and under a name of its own, and comes back out of it with the file there
    // or gone. What the session says of the levels is the text it was before there was a width.
    files::TempFolder temp;
    const auto file = temp.file ("kept.wav");
    const auto& music = material().referenceCutBy[indexOf (Split::tree)];
    CHECK (files::write (file, music, rate));

    juce::ValueTree state;
    dsp::ReferenceStereo measured;
    reference::ReferenceLibrary::Slot before;
    const reference::Region region { 1.0, 19.0 };

    {
        Processor p;
        p.setPlayConfigDetails (2, 2, rate, 512);
        p.prepareToPlay (rate, 512);
        p.getReferences().load (2, file);
        CHECK (p.getReferences().waitUntilLoaded (30000));
        p.getReferences().setRegion (2, region);
        CHECK (! p.getReferences().getSlot (2).stereo.valid);
        CHECK (p.getDynamics().measureReference());

        before = p.getReferences().getSlot (2);
        measured = before.stereo;
        CHECK (measured.valid && before.dynamics.valid);
        CHECK (p.getReferences().getDynamicsTake().stereo.valid && p.getReferences().getDynamicsTake().dynamics.valid);

        // It is the region's width: what the test's own measure of that stretch reads, in both splits.
        const auto own = width::measureReference (part (music, 48000, 18 * 48000), rate);

        for (size_t split = 0; split < 2; ++split)
            for (size_t b = 0; b < bandCount; ++b)
                CHECK_NEAR (measured.bands[split][b].widthDb, own.bands[split][b].widthDb, 0.02);

        // A width that is kept is one of this file and of the region the dynamics are kept for.
        CHECK (! p.getReferences().setStereo (2, "the hash of another file", region, measured));
        CHECK (! p.getReferences().setStereo (2, before.hash, { 2.0, 19.0 }, measured));
        CHECK (! p.getReferences().setStereo (3, before.hash, region, measured));
        CHECK (! p.getReferences().setStereo (-1, before.hash, region, measured) && ! p.getReferences().setStereo (8, before.hash, region, measured));
        CHECK (p.getReferences().setStereo (2, before.hash, region, measured));

        state = p.getReferences().toState();
    }

    // As it is packed: 28 numbers of 16 bits, and the same numbers back.
    const auto packed = reference::ReferenceLibrary::packStereo (measured);
    juce::MemoryBlock bytes;
    CHECK (bytes.fromBase64Encoding (packed) && bytes.getSize() == 56);
    CHECK (reference::ReferenceLibrary::unpackStereo (packed).valid);
    CHECK (reference::ReferenceLibrary::packStereo (reference::ReferenceLibrary::unpackStereo (packed)) == packed);
    CHECK (reference::ReferenceLibrary::packStereo ({}).isEmpty());
    CHECK (! reference::ReferenceLibrary::unpackStereo ({}).valid);

    const auto slotOf = [] (juce::ValueTree& tree) { return tree.getChildWithProperty ("index", 2); };
    CHECK (slotOf (state).isValid() && slotOf (state).getProperty ("stereo").toString() == packed);

    // The levels' text is what it was: 204 numbers a band, and nothing of the width in it.
    const auto dynamicsText = slotOf (state).getProperty ("dynamics").toString();
    juce::MemoryBlock dynamicsBytes;
    CHECK (dynamicsBytes.fromBase64Encoding (dynamicsText) && dynamicsBytes.getSize() == 4 * 204 * 2);
    CHECK (dynamicsText == reference::ReferenceLibrary::packDynamics (before.dynamics));

    // The file is gone from here on: nothing can be measured again.
    CHECK (file.deleteFile());

    const auto opened = [] (const juce::ValueTree& tree)
    {
        auto p = std::make_unique<Processor>();
        p->getReferences().fromState (tree);
        p->setPlayConfigDetails (2, 2, rate, 512);
        p->prepareToPlay (rate, 512);
        CHECK (p->getReferences().waitUntilLoaded (30000));
        return p;
    };

    {
        const auto p = opened (state);
        const auto slot = p->getReferences().getSlot (2);
        CHECK (slot.status == reference::ReferenceLibrary::Status::offline);
        CHECK (slot.stereo.valid && reference::ReferenceLibrary::packStereo (slot.stereo) == packed);
        CHECK (slot.dynamics.valid && reference::ReferenceLibrary::packDynamics (slot.dynamics) == dynamicsText);
        CHECK (p->getReferences().getDynamicsTake().stereo.valid);
        CHECK (p->getReferences().toState().isEquivalentTo (state));
    }

    // A damaged width: it alone is lost. The slot is there, with its region, how it measures
    // and how its levels move.
    juce::MemoryBlock longer (bytes), shorter (bytes.getData(), bytes.getSize() - 2);
    longer.append ("\0\0", 2);

    const std::vector<juce::String> damaged {
        juce::String ("AAAA"), juce::String ("not base64 at all!"), packed.dropLastCharacters (4),
        longer.toBase64Encoding(), shorter.toBase64Encoding(),
        withWholes (packed, { { 0, 4001 } }),           // a width over +40 dB
        withWholes (packed, { { 12, -9001 } }),         // and one under -90 dB
        withWholes (packed, { { 1, -1 } }),             // seconds under nothing
        withWholes (packed, { { 2, 2 } }),              // a flag that is neither yes nor no
        withWholes (packed, { { 26, 1001 } }) };        // a correlation over 1

    for (size_t i = 0; i < damaged.size(); ++i)
    {
        CHECK_MSG (! reference::ReferenceLibrary::unpackStereo (damaged[i]).valid, "damaged width " << i);

        auto broken = state.createCopy();
        slotOf (broken).setProperty ("stereo", damaged[i], nullptr);

        const auto p = opened (broken);
        const auto slot = p->getReferences().getSlot (2);
        CHECK_MSG (! slot.stereo.valid && ! p->getReferences().getDynamicsTake().stereo.valid, "damaged width " << i);
        CHECK_MSG (slot.dynamics.valid && reference::ReferenceLibrary::packDynamics (slot.dynamics) == dynamicsText, "damaged width " << i);
        CHECK (slot.name == before.name && slot.hash == before.hash && slot.file == before.file && slot.region == before.region);
        CHECK (slot.profile.valid && p->getReferences().getActive() == 2);
    }

    // The width is the width of the region that the dynamics are kept for. Without them, or
    // with those of another region, it is not this region's: both are measured again together.
    for (const auto* wrong : { "dynamics", "dynamicsStart", "dynamicsEnd" })
    {
        auto broken = state.createCopy();

        if (juce::String (wrong) == "dynamics")
            slotOf (broken).removeProperty (wrong, nullptr);
        else
            slotOf (broken).setProperty (wrong, 5.0, nullptr);

        const auto p = opened (broken);
        CHECK_MSG (! p->getReferences().getDynamicsTake().stereo.valid && ! p->getReferences().getDynamicsTake().dynamics.valid, wrong);
        CHECK (p->getReferences().getSlot (2).profile.valid);
    }

    // Another file in the slot: the width of the old one is forgotten there and then, and one
    // that was still being measured is turned away when it arrives.
    CHECK (files::write (file, music, rate));
    const auto p = opened (state);
    CHECK (p->getReferences().getSlot (2).status == reference::ReferenceLibrary::Status::ready && p->getReferences().getSlot (2).stereo.valid);

    const auto other = temp.file ("other.wav");
    CHECK (files::write (other, material().mine, rate));
    p->getReferences().load (2, other);
    CHECK (! p->getReferences().getSlot (2).stereo.valid && ! p->getReferences().getDynamicsTake().stereo.valid);
    CHECK (p->getReferences().waitUntilLoaded (30000));
    CHECK (p->getReferences().getSlot (2).hash != before.hash);
    CHECK (! p->getReferences().setStereo (2, before.hash, region, measured));
    CHECK (! p->getReferences().getSlot (2).stereo.valid);

    // Another region of the same file: the width that is kept is not that region's.
    CHECK (p->getDynamics().measureReference());
    CHECK (p->getReferences().getDynamicsTake().stereo.valid);
    p->getReferences().setRegion (2, { 3.0, 17.0 });
    CHECK (! p->getReferences().getDynamicsTake().stereo.valid && ! p->getReferences().getDynamicsTake().dynamics.valid);

    // And when another region's dynamics are written to the slot, the width goes there and
    // then: the two are written one after the other, and a session saved in between must not
    // hold the new region's dynamics beside the old region's width. Written again for the
    // region they were kept for, the dynamics leave the width alone. (A plug-in that was never
    // prepared: nothing is read or measured in it behind the test's back.)
    Processor quiet;
    quiet.getReferences().fromState (state);
    const auto kept = quiet.getReferences().getSlot (2);
    CHECK (kept.stereo.valid && kept.dynamics.valid && kept.hash == before.hash && reference::sameRegion (kept.dynamicsRegion, region));

    CHECK (quiet.getReferences().setDynamics (2, kept.hash, region, kept.dynamics));
    CHECK (reference::ReferenceLibrary::packStereo (quiet.getReferences().getSlot (2).stereo) == packed);

    CHECK (quiet.getReferences().setDynamics (2, kept.hash, { 3.0, 17.0 }, kept.dynamics));
    CHECK_MSG (! quiet.getReferences().getSlot (2).stereo.valid, "the width of the region from 1 to 19 s stayed beside the dynamics of 3 to 17 s");

    auto between = quiet.getReferences().toState();
    CHECK (slotOf (between).isValid() && slotOf (between).hasProperty ("dynamics") && ! slotOf (between).hasProperty ("stereo"));
}
