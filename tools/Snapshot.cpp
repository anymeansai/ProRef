// The UI snapshot tool: ProRefSnapshot <output folder>
//
// Renders the interface to PNG files without putting a window on screen: the window at work (a
// mix playing, a reference loaded and heard), the same with my mix heard and the dynamics match
// moving its four bands, the window with a stereo match that was held mono-safe in one band, the
// window as it first opens, the window waiting for a licence key, and the knob on its own (the
// part the rest of the skin is built around). Nothing reaches the network or the user's own
// settings.

#include "Parameters.h"
#include "PluginProcessor.h"
#include "licensing/Activation.h"
#include "licensing/MachineId.h"
#include "ui/BandGainView.h"
#include "ui/Editor.h"
#include "ui/Knob.h"
#include "ui/LookAndFeel.h"
#include "ui/ReferencingPanel.h"

#include "dsp/Width.h"
#include "reference/Files.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <random>

namespace
{
    bool writePng (const juce::Image& image, const juce::File& file)
    {
        file.deleteFile();
        juce::FileOutputStream stream (file);

        if (! stream.openedOk())
            return false;

        juce::PNGImageFormat png;
        const auto ok = png.writeImageToStream (image, stream);
        std::printf ("%s  %d x %d  %s\n", ok ? "wrote" : "FAILED", image.getWidth(), image.getHeight(), file.getFullPathName().toRawUTF8());
        return ok;
    }

    void pump (int milliseconds)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil (milliseconds);
    }

    juce::Component* find (juce::Component& root, const juce::String& id)
    {
        if (root.getComponentID() == id)
            return &root;

        for (auto* child : root.getChildren())
            if (auto* found = find (*child, id))
                return found;

        return nullptr;
    }

    /** Something with the shape of music, for the pictures: noise that falls with frequency
        (`tilt`: 0 is pink, more is darker), a bass note and a few tones, in a verse, a louder
        chorus and a verse again.
    */
    signals::Stereo music (double sampleRate, double seconds, std::uint32_t seed, double tilt, double peak, bool sections)
    {
        signals::Stereo out;
        const auto count = static_cast<int> (sampleRate * seconds);
        out.left.resize (static_cast<size_t> (count));
        out.right.resize (static_cast<size_t> (count));

        std::mt19937 random (seed);
        std::uniform_real_distribution<double> white (-1.0, 1.0);

        // Pink noise: white noise through a few one-pole filters, summed (Paul Kellet's weights).
        struct Pink
        {
            double b0 = 0.0, b1 = 0.0, b2 = 0.0;

            double next (double w)
            {
                b0 = 0.99765 * b0 + w * 0.0990460;
                b1 = 0.96300 * b1 + w * 0.2965164;
                b2 = 0.57000 * b2 + w * 1.0526913;
                return (b0 + b1 + b2 + w * 0.1848) * 0.22;
            }
        };

        Pink pinkLeft, pinkRight, pinkMid;
        auto darkLeft = 0.0, darkRight = 0.0;
        const auto darkCoefficient = std::exp (-2.0 * 3.14159265358979 * 900.0 / sampleRate);
        const auto twoPi = 2.0 * 3.14159265358979;

        for (int i = 0; i < count; ++i)
        {
            const auto t = i / sampleRate;
            const auto mid = pinkMid.next (white (random));
            auto l = mid + 0.45 * pinkLeft.next (white (random));
            auto r = mid + 0.45 * pinkRight.next (white (random));

            // Darker: some of the top taken away.
            darkLeft = darkCoefficient * darkLeft + (1.0 - darkCoefficient) * l;
            darkRight = darkCoefficient * darkRight + (1.0 - darkCoefficient) * r;
            l = (1.0 - tilt) * l + tilt * 2.2 * darkLeft;
            r = (1.0 - tilt) * r + tilt * 2.2 * darkRight;

            // A bass note on every beat, and two held tones.
            const auto beat = std::fmod (t, 0.5);
            const auto bass = 0.55 * std::exp (-beat * 9.0) * std::sin (twoPi * 55.0 * t);
            const auto tones = 0.05 * std::sin (twoPi * 440.0 * t) + 0.035 * std::sin (twoPi * 1320.0 * t);

            auto level = 1.0;

            if (sections)
            {
                const auto chorus = t > seconds * 0.36 && t < seconds * 0.74;
                level = chorus ? 1.0 : 0.42;
                level *= 0.82 + 0.18 * std::exp (-beat * 6.0);
            }

            out.left[static_cast<size_t> (i)] = static_cast<float> (peak * level * (l + bass + tones));
            out.right[static_cast<size_t> (i)] = static_cast<float> (peak * level * (r + bass + tones));
        }

        return out;
    }

    void play (proref::Processor& processor, const signals::Stereo& s)
    {
        constexpr int blockSize = 512;
        juce::AudioBuffer<float> block (2, blockSize);
        juce::MidiBuffer midi;

        for (int start = 0; start + blockSize <= s.size(); start += blockSize)
        {
            block.copyFrom (0, 0, s.left.data() + start, blockSize);
            block.copyFrom (1, 0, s.right.data() + start, blockSize);
            processor.processBlock (block, midi);
            processor.getAnalysis().drain();
        }
    }

    /** Says what the stereo match in a picture answers in Mastering, and what the engine is
        playing of it: the side bars, and whether the Stereo cell is lit, are read against these.
    */
    void printSideGains (const char* picture, proref::Processor& processor)
    {
        const auto view = processor.getDynamics().getView();
        const auto& answer = view.stereo.bands[0];
        const auto played = processor.getBands().getSideGainsDb();

        std::printf ("%s: the stereo match answers %+.2f %+.2f %+.2f %+.2f dB, and %+.2f %+.2f %+.2f %+.2f dB are played\n", picture,
                     static_cast<double> (answer[0].sideDb), static_cast<double> (answer[1].sideDb),
                     static_cast<double> (answer[2].sideDb), static_cast<double> (answer[3].sideDb),
                     static_cast<double> (played[0]), static_cast<double> (played[1]), static_cast<double> (played[2]), static_cast<double> (played[3]));
    }

    /** A transport that is never asked: the locked window is only drawn. */
    struct NoTransport final : public proref::licensing::Transport
    {
        proref::licensing::Reply post (const juce::String&, const juce::String&, int) override   { return {}; }
        void cancel() override {}
    };

    //==============================================================================
    /** A piece of the chassis with knobs on it, each showing a value. */
    class KnobSheet final : public juce::Component
    {
    public:
        struct Entry
        {
            proref::ui::KnobSize size;
            const char* caption;
            double value;
            const char* suffix;
        };

        KnobSheet (int width, int height, std::initializer_list<Entry> entries, int spacing)
        {
            setLookAndFeel (&lookAndFeel);
            setOpaque (true);
            setSize (width, height);

            auto index = 0;
            const auto first = width / 2 - spacing * (static_cast<int> (entries.size()) - 1) / 2;

            for (const auto& entry : entries)
            {
                auto* knob = knobs.add (new proref::ui::KnobSlider (entry.size, entry.caption));
                addAndMakeVisible (knob);
                knob->setRange (0.0, 100.0, 0.1);
                knob->setGlowFollowsValue (true);

                const juce::String suffix (entry.suffix);
                knob->textFromValueFunction = [suffix] (double v) { return juce::String (juce::roundToInt (v)) + suffix; };
                knob->setValue (entry.value, juce::dontSendNotification);
                knob->updateText();
                knob->setRingCentre ({ first + spacing * index++, height / 2 - 8 });
            }

            // The knobs make their value boxes in the look they are told of here.
            sendLookAndFeelChange();

            for (auto* knob : knobs)
                knob->updateText();
        }

        ~KnobSheet() override
        {
            knobs.clear();
            setLookAndFeel (nullptr);
        }

        void paint (juce::Graphics& g) override
        {
            lookAndFeel.getSkin().fillPanel (g, getLocalBounds());
            lookAndFeel.getSkin().drawPanelEdge (g, getLocalBounds());
        }

    private:
        proref::ui::ProRefLookAndFeel lookAndFeel;
        juce::OwnedArray<proref::ui::KnobSlider> knobs;
    };
}

int main (int argc, char* argv[])
{
   #if JUCE_LINUX || JUCE_BSD
    // JUCE's own X error handlers, should anything touch the display.
    juce::JUCEApplicationBase::createInstance = [] () -> juce::JUCEApplicationBase* { return nullptr; };
   #endif

    const juce::ScopedJuceInitialiser_GUI gui;

    if (argc < 2)
    {
        std::printf ("usage: ProRefSnapshot <output folder>\n");
        return 2;
    }

    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile (juce::String::fromUTF8 (argv[1]));

    if (! folder.createDirectory())
    {
        std::printf ("cannot create %s\n", folder.getFullPathName().toRawUTF8());
        return 1;
    }

    auto ok = true;

    // The knob, alone and large, as it would look on a high-density display.
    {
        KnobSheet sheet (360, 320, { { proref::ui::KnobSize::large, "TONE", 50.0, "%" } }, 0);
        ok = writePng (sheet.createComponentSnapshot (sheet.getLocalBounds(), true, 3.0f), folder.getChildFile ("knob.png")) && ok;
    }

    // The same knob through its travel, and the small one beside it.
    {
        using Size = proref::ui::KnobSize;
        KnobSheet sheet (1120, 320, { { Size::large, "OFF", 0.0, "%" },
                                      { Size::large, "TONE", 50.0, "%" },
                                      { Size::large, "FULL", 100.0, "%" },
                                      { Size::small, "SMOOTH", 33.0, "%" },
                                      { Size::small, "CEILING", 80.0, "%" } }, 216);
        ok = writePng (sheet.createComponentSnapshot (sheet.getLocalBounds(), true, 2.0f), folder.getChildFile ("knob-states.png")) && ok;
    }

    // The window at work: a reference is loaded with its region on the chorus, my mix has played
    // and been matched to it, and B is being heard. Then the same with my mix heard, and the
    // dynamics match moving its bands.
    {
        constexpr double rate = 48000.0;
        files::TempFolder temp;
        const auto file = temp.folder.getChildFile ("Summer Chorus (Master).wav");
        ok = files::write (file, music (rate, 95.0, 7, 0.0, 0.44, true), rate) && ok;

        proref::Processor processor;
        processor.setPlayConfigDetails (2, 2, rate, 512);
        processor.prepareToPlay (rate, 512);

        std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
        editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);

        processor.getReferences().load (0, file);
        ok = processor.getReferences().waitUntilLoaded (30000) && ok;
        pump (50);
        processor.getReferences().findLoudest();
        pump (50);

        const auto mine = music (rate, 34.0, 21, 0.42, 0.21, false);
        play (processor, mine);

        // MATCH, and my mix once more through what it made. (The dynamics are solved on a
        // thread of their own; here they are finished before the mix plays again, so that the
        // picture does not depend on when that thread has its turn.)
        ok = processor.matchNow() == proref::Processor::MatchOutcome::matched && ok;
        processor.getDynamics().update();

        if (! processor.getDynamics().getView().matched)
        {
            std::printf ("FAILED  the dynamics were not matched: the pictures would show their controls dimmed\n");
            ok = false;
        }

        play (processor, mine);

        if (auto* listen = processor.getState().getParameter (proref::params::id::listenB))
            listen->setValueNotifyingHost (1.0f);

        signals::Stereo more;
        more.left.assign (mine.left.begin(), mine.left.begin() + static_cast<int> (rate * 4.0));
        more.right.assign (mine.right.begin(), mine.right.begin() + static_cast<int> (rate * 4.0));
        play (processor, more);

        pump (150);
        ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window.png")) && ok;

        // My mix heard again, for long enough that the reference's live trace has died away,
        // and the dynamics at work on it. The four bars are put where a picture shows all they
        // can show: two bands held down, two brought up, each by another amount. (What the
        // engine gives them moves with the music, and with the moment the picture is taken.)
        if (auto* listen = processor.getState().getParameter (proref::params::id::listenB))
            listen->setValueNotifyingHost (0.0f);

        play (processor, mine);
        pump (150);

        if (auto* bars = dynamic_cast<proref::ui::BandGainView*> (find (*editor, proref::ui::ReferencingPanel::dynamicsGainId)))
        {
            bars->setMatched (false);       // lets go of whatever the bars were holding
            bars->setMatched (true);
            bars->setGains (std::array<float, proref::ui::BandGainView::numBands> { -3.2f, -1.1f, 0.8f, 2.4f });
        }
        else
        {
            std::printf ("FAILED  the window has no gain bars\n");
            ok = false;
        }

        printSideGains ("window-dynamics.png", processor);
        ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window-dynamics.png")) && ok;

        editor.reset();
        processor.releaseResources();
    }

    // The stereo match at work. The reference is wide at the top, wider than is mono-safe; my
    // mix is a little wider than it in the lows and narrower everywhere else. So the low band
    // is narrowed, the two in the middle are widened, and the high band is widened as far as
    // is mono-safe and no further: its bar has a cap, and the read-out says so. The picture is
    // taken while my mix plays, with the knob at the 50 % it has as a session opens: A's width
    // markers stand between where my mix was and B's.
    {
        constexpr double rate = 48000.0;
        using Split = width::Split;
        files::TempFolder temp;
        const auto file = temp.folder.getChildFile ("Wide Chorus (Master).wav");
        ok = files::write (file, width::scaleBandSides (music (rate, 95.0, 7, 0.0, 0.44, true), { 0.0, 0.0, 0.0, 11.0 }, Split::fir, rate), rate) && ok;

        proref::Processor processor;
        processor.setPlayConfigDetails (2, 2, rate, 512);
        processor.prepareToPlay (rate, 512);

        std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
        editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);

        processor.getReferences().load (0, file);
        ok = processor.getReferences().waitUntilLoaded (30000) && ok;
        pump (50);
        processor.getReferences().findLoudest();
        pump (50);

        const auto mine = width::scaleBandSides (music (rate, 34.0, 21, 0.42, 0.21, false), { 3.0, -4.5, -4.5, 5.5 }, Split::fir, rate);
        play (processor, mine);

        ok = processor.matchNow() == proref::Processor::MatchOutcome::matched && ok;
        processor.getDynamics().update();

        const auto view = processor.getDynamics().getView();

        if (! view.stereo.matched || view.stereo.bands[0][3].reason != proref::dsp::StereoReason::ceiling)
        {
            std::printf ("FAILED  the stereo match is not the one the picture is of: its high band was not held mono-safe\n");
            ok = false;
        }

        // The window looks right after the last block: the side bars show what is being played.
        pump (50);
        play (processor, mine);

        if (auto* panel = dynamic_cast<proref::ui::ReferencingPanel*> (find (*editor, proref::Editor::controlsId)))
            panel->refreshNow();

        printSideGains ("window-stereo.png", processor);
        ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window-stereo.png")) && ok;

        editor.reset();
        processor.releaseResources();
    }

    // The window as it first opens: nothing played, nothing loaded.
    {
        proref::Processor processor;
        std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
        editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);
        pump (50);
        ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window-empty.png")) && ok;
    }

    // The window waiting for a licence key.
    {
        const auto scratch = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                 .getNonexistentChildFile ("proref-snapshot", "", false);
        scratch.createDirectory();

        {
            proref::licensing::Activation::Options options;
            options.transport = std::make_shared<NoTransport>();
            options.file = scratch.getChildFile ("ProRef.activation");
            options.serverBaseUrl = "https://store.invalid";
            options.machineId = proref::licensing::thisMachineId();

            proref::Processor processor (std::make_shared<proref::licensing::Activation> (options));
            std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
            editor->setSize (proref::Editor::baseWidth, proref::Editor::baseHeight);
            pump (50);
            ok = writePng (editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f), folder.getChildFile ("window-locked.png")) && ok;
        }

        scratch.deleteRecursively();
    }

    return ok ? 0 : 1;
}
