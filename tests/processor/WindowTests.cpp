// The referencing window, driven as a user drives it: every control is there, named and inside
// the window; the switches move their parameters and follow them; the waveform chooses the region
// and the place to play from; the meters and the analyzer show what was measured; files dropped on
// the window land in the slots; and the strip along the foot says what MATCH made of the tone and
// of the dynamics, and shows what the dynamics do.

#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "dsp/PhaseLab.h"
#include "dsp/Width.h"
#include "processor/PlugIn.h"
#include "processor/SessionOfM3.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/PhaseAlign.h"
#include "dsp/StereoMeter.h"
#include "dsp/StereoSolve.h"
#include "engine/DynamicsMatch.h"
#include "ui/AnalyzerView.h"
#include "ui/BandGainView.h"
#include "ui/Editor.h"
#include "ui/Knob.h"
#include "ui/MetersView.h"
#include "ui/PhaseView.h"
#include "ui/ReferencingPanel.h"
#include "ui/SideGainView.h"
#include "ui/Skin.h"
#include "ui/Widgets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <memory>
#include <random>
#include <utility>
#include <vector>

using namespace proref;

namespace
{
    constexpr double rate = 48000.0;
    using Panel = ui::ReferencingPanel;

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

    /** White noise, and the same with its top taken away (a one-pole low-pass at `cutoff`). */
    signals::Stereo noise (double seconds, std::uint32_t seed, double peak, double cutoff = 0.0)
    {
        signals::Stereo out;
        const auto count = static_cast<int> (seconds * rate);
        out.left.resize (static_cast<size_t> (count));
        out.right.resize (static_cast<size_t> (count));

        std::mt19937 random (seed);
        std::uniform_real_distribution<double> white (-1.0, 1.0);
        const auto keep = cutoff > 0.0 ? std::exp (-2.0 * signals::pi * cutoff / rate) : 0.0;
        auto left = 0.0, right = 0.0;

        for (int i = 0; i < count; ++i)
        {
            left = keep * left + (1.0 - keep) * white (random);
            right = keep * right + (1.0 - keep) * white (random);
            out.left[static_cast<size_t> (i)] = static_cast<float> (peak * left);
            out.right[static_cast<size_t> (i)] = static_cast<float> (peak * right);
        }

        return out;
    }

    /** A plug-in at 48 kHz with its window open. */
    struct Window
    {
        Window()
        {
            // The stereo match is switched off: a press of MATCH in these tests makes the EQ
            // and the dynamics, as the tests were written for.
            processor.getState().getParameter (params::id::stereoOn)->setValueNotifyingHost (0.0f);
            processor.setPlayConfigDetails (2, 2, rate, 512);
            processor.prepareToPlay (rate, 512);
            open();
        }

        ~Window()
        {
            close();
        }

        /** Closes the window as a host does: it tells the plug-in first. */
        void close()
        {
            if (editor != nullptr)
                processor.editorBeingDeleted (editor.get());

            editor.reset();
        }

        void open()
        {
            editor.reset (dynamic_cast<Editor*> (processor.createEditorAndMakeActive()));
            CHECK (editor != nullptr);
            pump (20);
        }

        juce::Component* get (const juce::String& id) const     { return editor != nullptr ? find (*editor, id) : nullptr; }
        juce::Button* button (const juce::String& id) const     { return dynamic_cast<juce::Button*> (get (id)); }
        Panel* panel() const                                    { return dynamic_cast<Panel*> (get (Editor::controlsId)); }
        ui::WaveformView* waveform() const                      { return dynamic_cast<ui::WaveformView*> (get (Panel::waveformId)); }
        ui::MetersView* meters() const                          { return dynamic_cast<ui::MetersView*> (get (Panel::metersId)); }
        ui::AnalyzerView* analyzer() const                      { return dynamic_cast<ui::AnalyzerView*> (get (Panel::analyzerId)); }
        ui::BandGainView* bars() const                          { return dynamic_cast<ui::BandGainView*> (get (Panel::dynamicsGainId)); }
        ui::SideGainView* sideBars() const                      { return dynamic_cast<ui::SideGainView*> (get (Panel::stereoGainId)); }
        ui::PhaseView* losses() const                           { return dynamic_cast<ui::PhaseView*> (get (Panel::phaseLossId)); }
        juce::Component* content() const                        { return editor->getChildComponent (0); }

        void click (const juce::String& id)
        {
            auto* b = button (id);
            CHECK_MSG (b != nullptr, "no button " << id);

            if (b != nullptr)
                b->triggerClick();

            pump (30);
        }

        float value (const char* id)
        {
            return processor.getState().getRawParameterValue (id)->load();
        }

        void set (const char* id, float newValue)
        {
            auto* parameter = processor.getState().getParameter (id);
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (newValue));
            pump (30);
        }

        /** Puts a file in a slot and waits for it. */
        juce::File load (int slot, const juce::String& name, const signals::Stereo& audio)
        {
            const auto file = temp.file (name);
            CHECK (files::write (file, audio, rate));
            processor.getReferences().load (slot, file);
            CHECK (processor.getReferences().waitUntilLoaded (30000));
            pump (30);
            return file;
        }

        /** My mix through the plug-in as a host gives it, measuring as it goes: the window is not
            told.
        */
        void feed (const signals::Stereo& s)
        {
            juce::AudioBuffer<float> block (2, 512);
            juce::MidiBuffer midi;

            for (int start = 0; start + 512 <= s.size(); start += 512)
            {
                block.copyFrom (0, 0, s.left.data() + start, 512);
                block.copyFrom (1, 0, s.right.data() + start, 512);
                processor.processBlock (block, midi);
                processor.getAnalysis().drain();
            }
        }

        /** Plays my mix and has the window look at once. What the window shows when this returns
            is what it read off the plug-in right after the last block, however long this machine
            took over anything on the way: the window goes by its own clock for whether the host
            is still calling, and a look that follows a block finds that it is.
        */
        void playAndLook (const signals::Stereo& s)
        {
            feed (s);

            if (auto* p = panel())
                p->refreshNow();
        }

        /** The same, and then the window's own timer has a turn. */
        void play (const signals::Stereo& s)
        {
            playAndLook (s);
            pump (10);
        }

        /** MATCH, with the dynamics solved before this returns: the solver's own thread is not
            waited for, its work is done here.
        */
        void match()
        {
            click (Panel::matchId);
            processor.getDynamics().update();

            if (auto* p = panel())
                p->refreshNow();
        }

        reference::Region region (int slot = 0)
        {
            auto r = processor.getReferences().getSlot (slot).region;

            if (r.end <= 0.0)
                r.end = processor.getReferences().getSlot (slot).duration;

            return r;
        }

        files::TempFolder temp;
        Processor processor;
        std::unique_ptr<Editor> editor;
    };

    juce::MouseEvent mouseAt (juce::Component& c, float x, float downX, bool dragged, int clicks = 1)
    {
        const auto y = static_cast<float> (c.getHeight()) * 0.5f;
        const auto now = juce::Time::getCurrentTime();

        return { juce::Desktop::getInstance().getMainMouseSource(), { x, y }, juce::ModifierKeys::leftButtonModifier,
                 juce::MouseInputSource::defaultPressure, juce::MouseInputSource::defaultOrientation,
                 juce::MouseInputSource::defaultRotation, juce::MouseInputSource::defaultTiltX, juce::MouseInputSource::defaultTiltY,
                 &c, &c, now, { downX, y }, now, clicks, dragged };
    }

    /** Presses at one place of the waveform, moves to another and lets go. */
    void drag (ui::WaveformView& w, float fromX, float toX)
    {
        w.mouseDown (mouseAt (w, fromX, fromX, false));

        for (int step = 1; step <= 8; ++step)
            w.mouseDrag (mouseAt (w, fromX + (toX - fromX) * static_cast<float> (step) / 8.0f, fromX, true));

        w.mouseUp (mouseAt (w, toX, fromX, true));
        pump (30);
    }

    void clickAt (ui::WaveformView& w, float x, int clicks = 1)
    {
        w.mouseDown (mouseAt (w, x, x, false, clicks));
        w.mouseUp (mouseAt (w, x, x, false, clicks));

        if (clicks == 2)
            w.mouseDoubleClick (mouseAt (w, x, x, false, clicks));

        pump (30);
    }

    bool pressKey (Window& w, juce::juce_wchar character)
    {
        const auto used = w.content()->keyPressed (juce::KeyPress (static_cast<int> (character), juce::ModifierKeys(), character));
        pump (30);
        return used;
    }

    //==============================================================================
    /** Something for the dynamics to do: my mix is noise shaped like music whose level steps up
        and down, and the reference is the same through a 3:1 compressor in each band. Made once.
    */
    struct DynamicMaterial
    {
        DynamicMaterial()
            : mine (dynamic::steppedNoise (24.0, 21)),
              reference (dynamic::knownCompressor (mine, 3.0))
        {
        }

        signals::Stereo mine, reference;
    };

    const DynamicMaterial& dynamicMaterial()
    {
        static const DynamicMaterial made;
        return made;
    }

    signals::Stereo part (const signals::Stereo& s, double fromSeconds, double seconds)
    {
        const auto from = static_cast<std::ptrdiff_t> (fromSeconds * rate);
        const auto to = from + static_cast<std::ptrdiff_t> (seconds * rate);

        signals::Stereo out;
        out.left.assign (s.left.begin() + from, s.left.begin() + to);
        out.right.assign (s.right.begin() + from, s.right.begin() + to);
        return out;
    }

    /** A component as it draws by itself, one pixel to the point. */
    juce::Image picture (juce::Component& c)
    {
        return c.createComponentSnapshot (c.getLocalBounds(), true, 1.0f);
    }

    /** How many pixels of two pictures differ within their first `rows` rows (every one, if the
        pictures are not of one size).
    */
    int pixelsThatDiffer (const juce::Image& a, const juce::Image& b, int rows)
    {
        if (a.getBounds() != b.getBounds())
            return a.getWidth() * a.getHeight() + b.getWidth() * b.getHeight();

        auto count = 0;

        for (int y = 0; y < std::min (rows, a.getHeight()); ++y)
            for (int x = 0; x < a.getWidth(); ++x)
                if (a.getPixelAt (x, y) != b.getPixelAt (x, y))
                    ++count;

        return count;
    }

    int pixelsThatDiffer (const juce::Image& a, const juce::Image& b)
    {
        return pixelsThatDiffer (a, b, a.getHeight());
    }

    /** How many pixels outside `inside` differ between two pictures of one size. */
    int changedOutside (const juce::Image& a, const juce::Image& b, juce::Rectangle<int> inside)
    {
        auto count = 0;

        for (int y = 0; y < a.getHeight(); ++y)
            for (int x = 0; x < a.getWidth(); ++x)
                if (! inside.contains (x, y) && a.getPixelAt (x, y) != b.getPixelAt (x, y))
                    ++count;

        return count;
    }

    float largest (const std::array<float, ui::BandGainView::numBands>& gains)
    {
        auto most = 0.0f;

        for (const auto gain : gains)
            most = std::max (most, std::abs (gain));

        return most;
    }

    /** How far the bars are from the gains they are to show, in dB, at the most. (A bar under a
        tenth of a dB is not lit, and reads as nothing.)
    */
    float apart (const std::array<float, ui::BandGainView::numBands>& shown, const std::array<float, ui::BandGainView::numBands>& gains)
    {
        auto most = 0.0f;

        for (size_t b = 0; b < shown.size(); ++b)
            most = std::max (most, std::abs (shown[b] - gains[b]));

        return most;
    }

    using Note = engine::DynamicsView::Note;

    //==============================================================================
    /** Something for the stereo match to do: twenty seconds of my music, and for a reference the
        same with each band's side scaled by the linear-phase split's own shapes. The low band is
        asked to be 6 dB narrower, the two in the middle 3 dB wider and 4 dB narrower, and the
        high band, which is wide already, 7 dB wider: wider than is mono-safe there. Made once.
    */
    struct StereoMaterial
    {
        StereoMaterial()
            : mine (width::music (20.0, 7, { -12.0, -12.0, -12.0, -3.0 }, rate)),
              reference (width::scaleBandSides (mine, { -6.0, 3.0, -4.0, 7.0 }, width::Split::fir, rate))
        {
        }

        signals::Stereo mine, reference;
    };

    const StereoMaterial& stereoMaterial()
    {
        static const StereoMaterial made;
        return made;
    }

    /** A stereo match made as a customer makes one, with the module on and its knob at 100 %. */
    void matchStereo (Window& w)
    {
        const auto& m = stereoMaterial();
        w.load (0, "wide.wav", m.reference);
        w.set (params::id::stereoOn, 1.0f);
        w.set (params::id::stereoAmount, 100.0f);
        w.play (m.mine);
        w.match();
        CHECK (w.processor.getDynamics().getView().matched && w.processor.getDynamics().getView().stereo.matched);
    }

    using Reason = dsp::StereoReason;
    using FourBands = std::array<dsp::StereoBand, ui::SideGainView::numBands>;
    using Held = std::array<bool, ui::SideGainView::numBands>;

    /** One band of a stereo answer: given `sideDb` where `askedDb` was asked, of a band of mine
        whose side is `mineDb` over its mid.
    */
    dsp::StereoBand stereoBand (Reason reason, float sideDb, float askedDb, float mineDb = -12.0f)
    {
        const auto ratio = std::pow (10.0f, mineDb * 0.1f);

        dsp::StereoBand band;
        band.reason = reason;
        band.sideDb = sideDb;
        band.askedDb = askedDb;
        band.mineDb = mineDb;
        band.referenceDb = mineDb + askedDb;
        band.afterDb = mineDb + sideDb;
        band.mineRho = (1.0f - ratio) / (1.0f + ratio);
        return band;
    }

    /** A stereo answer: the bands of the linear-phase split and the tree's, and the note. */
    dsp::StereoSolution stereoAnswer (const FourBands& linearPhase, const FourBands& tree, dsp::StereoNote note = dsp::StereoNote::none)
    {
        dsp::StereoSolution answer;
        answer.note = note;
        answer.valid = note == dsp::StereoNote::none || note == dsp::StereoNote::mixIsMono;
        answer.bands = { linearPhase, tree };
        return answer;
    }

    dsp::StereoSolution stereoAnswer (const FourBands& bands, dsp::StereoNote note = dsp::StereoNote::none)
    {
        return stereoAnswer (bands, bands, note);
    }

    /** Puts a stereo answer beside the dynamics the plug-in has matched, as a session that is
        opened does, plays a little of my mix through it and has the window look. The answer is
        one a session can hold: it is given as it comes back from its saved form.
    */
    void giveStereo (Window& w, const dsp::StereoSolution& answer)
    {
        const auto kept = engine::DynamicsMatch::unpackStereo (engine::DynamicsMatch::packStereo (answer));
        CHECK (kept.valid == answer.valid && kept.note == answer.note);

        for (size_t split = 0; split < kept.bands.size(); ++split)
        {
            for (size_t b = 0; b < kept.bands[split].size(); ++b)
            {
                CHECK (kept.bands[split][b].reason == answer.bands[split][b].reason);
                CHECK_NEAR (kept.bands[split][b].sideDb, answer.bands[split][b].sideDb, 0.011);
            }
        }

        auto data = w.processor.getDynamics().getData();
        CHECK (data.valid);
        data.stereo = kept;
        w.processor.getDynamics().setData (data);
        w.processor.getDynamics().update();
        w.playAndLook (part (stereoMaterial().mine, 0.0, 0.25));
    }

    /** The minus sign the window prints. */
    juce::String minusSign()
    {
        return juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92"));
    }

    float brightnessOf (juce::Colour colour)
    {
        return colour.getBrightness() * colour.getFloatAlpha();
    }

    /** Whether two pictures differ in every pixel of these areas, and in no other pixel of `within`. */
    bool differExactlyIn (const juce::Image& a, const juce::Image& b, juce::Rectangle<int> within, std::initializer_list<juce::Rectangle<int>> areas)
    {
        for (int y = within.getY(); y < within.getBottom(); ++y)
        {
            for (int x = within.getX(); x < within.getRight(); ++x)
            {
                auto inAnArea = false;

                for (const auto& area : areas)
                    inAnArea = inAnArea || area.contains (x, y);

                if ((a.getPixelAt (x, y) != b.getPixelAt (x, y)) != inAnArea)
                    return false;
            }
        }

        return true;
    }
}

//==============================================================================
PROREF_TEST (windowHasEveryControlNamedAndInPlace)
{
    Window w;

    juce::StringArray ids { Panel::listenAId, Panel::listenBId, Panel::levelMatchId, Panel::monitorId, Panel::analyzerId,
                            Panel::waveformId, Panel::metersId, Panel::playId, Panel::playModeId, Panel::findLoudestId,
                            Panel::loadId, Panel::clearId, Panel::trimId, Panel::toneId, Panel::toneOnId, Panel::toneSmoothId,
                            Panel::dynamicsId, Panel::dynamicsOnId, Panel::dynamicsGainId,
                            Panel::stereoId, Panel::stereoOnId, Panel::stereoGainId,
                            Panel::phaseId, Panel::phaseOnId, Panel::phaseLossId,
                            Panel::matchId, Panel::matchClearId, Panel::latencyModeId };

    for (int i = 1; i <= reference::ReferenceLibrary::numSlots; ++i)
        ids.add (Panel::slotIdPrefix + juce::String (i));

    std::vector<std::pair<juce::String, juce::Rectangle<int>>> placed;
    const auto window = w.content()->getLocalBounds();

    for (const auto& id : ids)
    {
        auto* c = w.get (id);
        CHECK_MSG (c != nullptr, "missing " << id);

        if (c == nullptr)
            continue;

        CHECK_MSG (c->isShowing() || c->isVisible(), id << " is hidden");
        CHECK_MSG (c->getTitle().isNotEmpty(), id << " has no name for a screen reader");

        const auto area = w.content()->getLocalArea (c, c->getLocalBounds());
        CHECK_MSG (window.reduced (8).contains (area), id << " reaches outside the window");

        // Under the header, where the update notice shows.
        CHECK_MSG (area.getY() >= 62, id << " is in the header");

        // The two sides of the A/B switch share its well; everything else has its own place.
        if (id != Panel::listenAId && id != Panel::listenBId)
            placed.emplace_back (id, area.reduced (ember::keyMargin));
    }

    for (size_t i = 0; i < placed.size(); ++i)
        for (size_t j = i + 1; j < placed.size(); ++j)
            CHECK_MSG (! placed[i].second.intersects (placed[j].second), placed[i].first << " overlaps " << placed[j].first);

    // The window draws, at its smallest and its largest, with nothing loaded.
    for (const auto scale : { 0.75f, 2.0f })
    {
        const auto image = w.editor->createComponentSnapshot (w.editor->getLocalBounds(), true, scale);
        CHECK (image.isValid());
    }
}

PROREF_TEST (windowSwitchesMoveTheirParametersAndFollowThem)
{
    Window w;

    // A/B: the switch, the parameter (a host's automation), and the keys.
    CHECK (w.button (Panel::listenAId)->getToggleState());
    w.click (Panel::listenBId);
    CHECK (w.value (params::id::listenB) > 0.5f);
    CHECK (w.button (Panel::listenBId)->getToggleState() && ! w.button (Panel::listenAId)->getToggleState());

    w.set (params::id::listenB, 0.0f);
    CHECK (w.button (Panel::listenAId)->getToggleState() && ! w.button (Panel::listenBId)->getToggleState());

    CHECK (pressKey (w, 'b'));
    CHECK (w.value (params::id::listenB) > 0.5f);
    CHECK (pressKey (w, 'A'));
    CHECK (w.value (params::id::listenB) < 0.5f);
    CHECK (! pressKey (w, 'q'));

    // The level match is on as the plug-in opens.
    CHECK (w.button (Panel::levelMatchId)->getToggleState());
    w.click (Panel::levelMatchId);
    CHECK (w.value (params::id::levelMatch) < 0.5f);
    CHECK (! w.button (Panel::levelMatchId)->getToggleState());
    w.set (params::id::levelMatch, 1.0f);
    CHECK (w.button (Panel::levelMatchId)->getToggleState());

    // The selectors.
    auto* monitor = dynamic_cast<ui::Segmented*> (w.get (Panel::monitorId));
    auto* mode = dynamic_cast<ui::Segmented*> (w.get (Panel::playModeId));
    CHECK (monitor != nullptr && mode != nullptr);

    if (monitor != nullptr && mode != nullptr)
    {
        monitor->getSegment (3)->triggerClick();
        pump (30);
        CHECK_NEAR (w.value (params::id::monitor), 3.0, 0.01);
        w.set (params::id::monitor, 1.0f);
        CHECK (monitor->getSelected() == 1);

        mode->getSegment (2)->triggerClick();
        pump (30);
        CHECK_NEAR (w.value (params::id::playMode), 2.0, 0.01);
        w.set (params::id::playMode, 0.0f);
        CHECK (mode->getSelected() == 0);
    }

    // The trim.
    auto* trim = dynamic_cast<juce::Slider*> (w.get (Panel::trimId));
    CHECK (trim != nullptr);

    if (trim != nullptr)
    {
        CHECK (trim->getTextFromValue (0.0) == "0.0 dB");
        trim->setValue (3.0, juce::sendNotificationSync);
        CHECK_NEAR (w.value (params::id::referenceTrim), 3.0, 0.01);
        CHECK (trim->getTextFromValue (3.0) == "+3.0 dB");
        CHECK_NEAR (trim->getValueFromText (trim->getTextFromValue (-4.5)), -4.5, 0.001);
        w.set (params::id::referenceTrim, -2.5f);
        CHECK_NEAR (trim->getValue(), -2.5, 0.01);
    }
}

PROREF_TEST (windowWaveformChoosesTheRegionAndThePlaceToPlayFrom)
{
    Window w;
    w.load (0, "song.wav", noise (60.0, 3, 0.25));

    auto* wave = w.waveform();
    CHECK (wave != nullptr);

    if (wave == nullptr)
        return;

    const auto x = [wave] (double seconds) { return wave->xOfTime (seconds); };
    const auto secondsPerUnit = 60.0 / static_cast<double> (x (60.0) - x (0.0));

    // The whole file to begin with.
    CHECK_NEAR (w.region().start, 0.0, 0.001);
    CHECK_NEAR (w.region().end, 60.0, 0.01);

    // Dragging over the waveform marks a region.
    drag (*wave, x (20.0), x (40.0));
    CHECK_NEAR (w.region().start, 20.0, secondsPerUnit);
    CHECK_NEAR (w.region().end, 40.0, secondsPerUnit);
    CHECK_NEAR (wave->getShownRegion().start, w.region().start, 0.001);

    // Dragging an edge moves that edge alone.
    drag (*wave, x (w.region().start) + 2.0f, x (10.0));
    CHECK_NEAR (w.region().start, 10.0, 2.0 * secondsPerUnit);
    CHECK_NEAR (w.region().end, 40.0, secondsPerUnit);

    drag (*wave, x (w.region().end) - 2.0f, x (50.0));
    CHECK_NEAR (w.region().end, 50.0, 2.0 * secondsPerUnit);
    CHECK_NEAR (w.region().start, 10.0, 2.0 * secondsPerUnit);

    // An edge cannot cross the other: the region keeps a length.
    drag (*wave, x (w.region().end), x (0.0));
    CHECK (w.region().end - w.region().start >= reference::minimumRegionSeconds - 1.0e-6);

    // A click plays from there.
    CHECK (wave->keyPressed (juce::KeyPress (juce::KeyPress::homeKey)));
    pump (30);
    drag (*wave, x (10.0), x (50.0));
    CHECK_NEAR (w.region().start, 10.0, secondsPerUnit);
    CHECK_NEAR (w.region().end, 50.0, secondsPerUnit);
    clickAt (*wave, x (30.0));
    w.play (noise (0.1, 9, 0.1));
    CHECK_NEAR (w.processor.getPlayer().getPosition() / rate, 30.0, 0.3);

    // The arrow keys move the region; Home takes the whole file, as a double click does.
    const auto before = w.region();
    CHECK (wave->keyPressed (juce::KeyPress (juce::KeyPress::rightKey)));
    pump (30);
    CHECK_NEAR (w.region().start, before.start + 1.0, 0.01);
    CHECK_NEAR (w.region().end, before.end + 1.0, 0.01);

    clickAt (*wave, x (30.0), 2);
    CHECK_NEAR (w.region().start, 0.0, 0.001);
    CHECK_NEAR (w.region().end, 60.0, 0.01);

    // "Find loudest" puts it on twenty seconds.
    w.click (Panel::findLoudestId);
    CHECK_NEAR (w.region().end - w.region().start, 20.0, 0.3);

    // Pause and play.
    CHECK (w.processor.getPlayer().isPlaying());
    w.click (Panel::playId);
    CHECK (! w.processor.getPlayer().isPlaying());
    w.click (Panel::playId);
    CHECK (w.processor.getPlayer().isPlaying());

    // Clear empties the slot, and the keys that need a reference go grey.
    CHECK (w.button (Panel::clearId)->isEnabled() && w.button (Panel::findLoudestId)->isEnabled());
    w.click (Panel::clearId);
    CHECK (w.processor.getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::empty);
    CHECK (! w.button (Panel::clearId)->isEnabled() && ! w.button (Panel::findLoudestId)->isEnabled());

    // With nothing loaded the waveform ignores the mouse.
    drag (*wave, 100.0f, 300.0f);
    clickAt (*wave, 200.0f);
    CHECK (w.processor.getReferences().getSlot (0).status == reference::ReferenceLibrary::Status::empty);
}

PROREF_TEST (windowShowsWhatIsMeasured)
{
    Window w;

    // Before anything: nothing to read, nothing to compare.
    CHECK (w.meters()->getReading (ui::MetersView::integrated, false) == "--");
    CHECK (w.meters()->getReading (ui::MetersView::integrated, true) == "--");
    CHECK (w.panel()->getLevelReadout() == "--");
    CHECK (! w.analyzer()->hasGap());

    // The reference is bright (white noise); my mix is the same noise with its top taken away.
    w.load (0, "bright.wav", noise (20.0, 5, 0.25));
    w.play (noise (12.0, 6, 0.5, 800.0));

    const auto measured = w.processor.getAnalysis().getMeters();
    const auto profile = w.processor.getReferences().getSlot (0).profile;
    CHECK (profile.valid);

    // The meters print what the engine measured: A as it plays, B as its region is.
    CHECK (w.meters()->getReading (ui::MetersView::integrated, false) == ui::formatLevel (measured.mine.integrated));
    CHECK (w.meters()->getReading (ui::MetersView::shortTerm, false) == ui::formatLevel (measured.mine.shortTerm));
    CHECK (w.meters()->getReading (ui::MetersView::truePeak, false) == ui::formatLevel (measured.mine.truePeak));
    CHECK (w.meters()->getReading (ui::MetersView::integrated, true) == ui::formatLevel (profile.integrated));
    CHECK (w.meters()->getReading (ui::MetersView::truePeak, true) == ui::formatLevel (profile.truePeak));
    CHECK (w.meters()->getReading (ui::MetersView::shortTerm, true) == "--");      // B is not playing

    // The level the reference will be played at.
    CHECK (w.processor.isMatchKnown());
    CHECK (w.panel()->getLevelReadout() == ui::formatSigned (w.processor.getMatchGainDb()) + " dB");

    // Without the match only the trim is left.
    w.set (params::id::levelMatch, 0.0f);
    w.set (params::id::referenceTrim, -2.0f);
    w.panel()->refreshNow();
    CHECK (w.panel()->getLevelReadout() == ui::formatSigned (-2.0) + " dB");
    w.set (params::id::levelMatch, 1.0f);
    w.set (params::id::referenceTrim, 0.0f);

    // The gap, at equal loudness: the reference has more top, my mix has more bottom.
    CHECK (w.analyzer()->hasGap());
    float low = 0.0f, high = 0.0f;
    CHECK (w.analyzer()->getGapAt (100.0, low));
    CHECK (w.analyzer()->getGapAt (8000.0, high));
    CHECK_LESS (low, -3.0f);
    CHECK_GREATER (high, 3.0f);

    // Heard, B's short-term loudness is read as well, and the read-out is the level it is held at.
    w.set (params::id::listenB, 1.0f);
    w.play (noise (4.0, 7, 0.5, 800.0));
    CHECK (w.processor.getMonitor().isReferenceHeard());
    CHECK (w.meters()->getReading (ui::MetersView::shortTerm, true) != "--");
    CHECK (w.panel()->getLevelReadout() == ui::formatSigned (w.processor.getMonitor().getAppliedGainDb()) + " dB");

    // Reset starts A's integrated loudness afresh. (A is measured as it leaves, 256 ms after it
    // came: a much quieter noise has been playing for that long when the key is pressed.)
    w.set (params::id::listenB, 0.0f);
    w.play (noise (0.3, 9, 0.05, 800.0));
    w.meters()->getResetKey().triggerClick();
    pump (30);
    w.play (noise (1.0, 8, 0.05, 800.0));
    CHECK_LESS (w.processor.getAnalysis().getMeters().mine.integrated, measured.mine.integrated - 10.0);

    // The window draws with everything on it.
    CHECK (w.editor->createComponentSnapshot (w.editor->getLocalBounds(), true, 1.0f).isValid());

    // A clear takes the comparison away.
    w.click (Panel::clearId);
    CHECK (! w.analyzer()->hasGap());
    CHECK (w.meters()->getReading (ui::MetersView::integrated, true) == "--");
    CHECK (w.panel()->getLevelReadout() == "--");
}

PROREF_TEST (windowMatchKeySaysWhatItNeedsAndThenMatches)
{
    Window w;
    auto* match = w.button (Panel::matchId);
    auto* clear = w.button (Panel::matchClearId);
    CHECK (match != nullptr && clear != nullptr);

    if (match == nullptr || clear == nullptr)
        return;

    // Nothing loaded, nothing played: the read-out asks for my mix, and MATCH says what is missing.
    CHECK (w.panel()->getMatchReadout() == "PLAY YOUR MIX");
    CHECK (! match->getToggleState() && ! clear->isEnabled());
    CHECK (! w.analyzer()->showsEq());
    CHECK (! w.analyzer()->getRegionHandle (true).isVisible() && ! w.analyzer()->getRegionHandle (false).isVisible());

    w.click (Panel::matchId);
    CHECK (w.panel()->getMatchReadout() == "LOAD A REFERENCE FIRST");
    CHECK (! w.processor.getTone().getView().matched);

    w.load (0, "bright.wav", noise (20.0, 5, 0.25));
    w.click (Panel::matchId);
    CHECK (w.panel()->getMatchReadout() == "PLAY YOUR MIX FIRST");
    CHECK (! w.processor.getTone().getView().matched);

    // My mix plays (the same noise with its top taken away), for long enough to match the
    // dynamics too: the note goes, and the read-out says what was matched to.
    w.play (noise (12.0, 6, 0.5, 800.0));
    w.match();
    CHECK (w.processor.getTone().getView().matched);
    CHECK (w.processor.getDynamics().getView().matched);
    CHECK (match->getToggleState() && clear->isEnabled());
    CHECK (w.panel()->getMatchReadout() == "BRIGHT");
    CHECK (w.panel()->getMatchLabel() == "MATCHED TO" && ! w.panel()->isMatchReadoutANote());
    CHECK (w.analyzer()->showsEq());
    CHECK (w.analyzer()->getRegionHandle (true).isVisible() && w.analyzer()->getRegionHandle (false).isVisible());

    // The curve it shows lifts the top that my mix lacks, by the Amount: half as a session opens.
    float atHalf = 0.0f, atFull = 0.0f, low = 0.0f;
    CHECK (w.analyzer()->getEqAt (6000.0, atHalf));
    CHECK (w.analyzer()->getEqAt (150.0, low));
    CHECK_MSG (atHalf > 2.0f && atHalf > low + 2.0f, "EQ at 6 kHz " << atHalf << " dB, at 150 Hz " << low << " dB");

    w.set (params::id::toneAmount, 100.0f);
    w.processor.getTone().update();
    w.panel()->refreshNow();
    CHECK (w.analyzer()->getEqAt (6000.0, atFull));
    CHECK_NEAR (atFull, 2.0f * atHalf, 0.15);

    // Power off: the curve stays to look at, and is the same curve.
    w.click (Panel::toneOnId);
    CHECK (w.value (params::id::toneOn) < 0.5f);
    w.processor.getTone().update();
    w.panel()->refreshNow();
    CHECK (w.analyzer()->showsEq());
    CHECK (! w.processor.getTone().getView().active);
    w.click (Panel::toneOnId);
    CHECK (w.value (params::id::toneOn) > 0.5f);

    // CLEAR MATCH: back to before, and the key M matches again.
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! w.processor.getTone().getView().matched);
    CHECK (! w.processor.getDynamics().getView().matched);
    CHECK (! match->getToggleState() && ! clear->isEnabled());
    CHECK (w.panel()->getMatchLabel() == "MATCH");
    CHECK (! w.analyzer()->showsEq());
    CHECK (w.panel()->getMatchReadout().endsWith ("s OF YOUR MIX READY"));

    CHECK (pressKey (w, 'm'));
    CHECK (w.processor.getTone().getView().matched);
    CHECK (match->getToggleState());

    // The window closed and opened again shows the match as it is.
    w.close();
    w.open();
    w.panel()->refreshNow();
    CHECK (w.button (Panel::matchId)->getToggleState());
    CHECK (w.analyzer()->showsEq());
    CHECK (w.panel()->getMatchReadout() == "BRIGHT");
}

PROREF_TEST (windowToneControlsMoveTheirParametersAndFollowThem)
{
    Window w;

    // The Amount: half as a session opens, in per cent.
    auto* tone = dynamic_cast<juce::Slider*> (w.get (Panel::toneId));
    CHECK (tone != nullptr);

    if (tone != nullptr)
    {
        CHECK_NEAR (tone->getValue(), 50.0, 0.01);
        CHECK (tone->getTextFromValue (50.0) == "50 %");
        tone->setValue (80.0, juce::sendNotificationSync);
        CHECK_NEAR (w.value (params::id::toneAmount), 80.0, 0.01);
        w.set (params::id::toneAmount, 25.0f);
        CHECK_NEAR (tone->getValue(), 25.0, 0.01);
        CHECK_NEAR (tone->getValueFromText ("65 %"), 65.0, 0.001);
    }

    // Power: on as a session opens.
    CHECK (w.button (Panel::toneOnId)->getToggleState());
    w.set (params::id::toneOn, 0.0f);
    CHECK (! w.button (Panel::toneOnId)->getToggleState());
    w.click (Panel::toneOnId);
    CHECK (w.value (params::id::toneOn) > 0.5f);

    // Smooth: a third of an octave as a session opens. It was a selector of five until the strip
    // had to hold five cells; it is a key that steps now (smoothKeyStepsThroughTheFive).
    CHECK (w.get (Panel::toneSmoothId) != nullptr && w.get (Panel::toneSmoothId)->getTitle() == "Smoothing: 1/3 octave");
    w.click (Panel::toneSmoothId);
    CHECK_NEAR (w.value (params::id::toneSmooth), 3.0, 0.01);

    // The latency mode.
    auto* latency = dynamic_cast<ui::Segmented*> (w.get (Panel::latencyModeId));
    CHECK (latency != nullptr);

    if (latency != nullptr)
    {
        // Mastering as a session opens: the plug-in is as late as the window says.
        CHECK (latency->getSelected() == 0);
        CHECK (w.processor.getLatencySamples() == 12286);
        CHECK (w.panel()->getLatencyReadout() == "256 ms");

        // The host is told once the new filter is made, on another thread: within moments, not at once.
        const auto latencyBecomes = [&w] (int samples)
        {
            for (int tries = 0; tries < 300 && w.processor.getLatencySamples() != samples; ++tries)
                pump (10);

            return w.processor.getLatencySamples() == samples;
        };

        latency->getSegment (1)->triggerClick();
        pump (30);
        w.panel()->refreshNow();
        CHECK_NEAR (w.value (params::id::latencyMode), 1.0, 0.01);
        CHECK (latencyBecomes (0));
        CHECK (w.panel()->getLatencyReadout() == "0 ms");

        w.set (params::id::latencyMode, 0.0f);
        w.panel()->refreshNow();
        CHECK (latency->getSelected() == 0);
        CHECK (latencyBecomes (12286));
        CHECK (w.panel()->getLatencyReadout() == "256 ms");
    }
}

PROREF_TEST (masteringSaysHowLateItIsAtTheSessionsRate)
{
    // The read-out beside the latency mode and what the Mastering segment says of itself (its
    // tooltip, and what a screen reader is told) give one figure: how late the plug-in is at the
    // rate the session runs at, which is what the host is told. 256 ms in the 48 kHz family of
    // rates, 279 ms in the 44.1 kHz family.
    struct Session { double sampleRate; int samples; const char* late; };

    for (const auto& session : { Session { 48000.0, 12286, "256 ms" }, Session { 44100.0, 12286, "279 ms" }, Session { 176400.0, 49150, "279 ms" } })
    {
        Window w;
        w.processor.setPlayConfigDetails (2, 2, session.sampleRate, 512);
        w.processor.prepareToPlay (session.sampleRate, 512);
        w.panel()->refreshNow();

        auto* latency = dynamic_cast<ui::Segmented*> (w.get (Panel::latencyModeId));
        CHECK (latency != nullptr);

        if (latency == nullptr)
            continue;

        auto* mastering = latency->getSegment (0);
        auto* lowLatency = latency->getSegment (1);
        CHECK (mastering != nullptr && lowLatency != nullptr);

        if (mastering == nullptr || lowLatency == nullptr)
            continue;

        CHECK (w.processor.getLatencySamples() == session.samples);
        CHECK (juce::String (juce::roundToInt (1000.0 * session.samples / session.sampleRate)) + " ms" == session.late);
        CHECK_MSG (w.panel()->getLatencyReadout() == session.late, session.sampleRate << " Hz: the read-out says " << w.panel()->getLatencyReadout());
        CHECK_MSG (mastering->getTooltip().contains (juce::String ("is ") + session.late + " late"),
                   session.sampleRate << " Hz: the read-out says " << session.late << ", the tooltip: " << mastering->getTooltip());
        CHECK (mastering->getHelpText() == mastering->getTooltip());

        // No figure of another rate is left in it.
        for (const auto* other : { "256 ms", "279 ms" })
            CHECK_MSG (juce::String (other) == session.late || ! mastering->getTooltip().contains (other), session.sampleRate << " Hz: " << mastering->getTooltip());

        // In Low latency the read-out is the mode's, and Mastering still says what Mastering costs.
        w.set (params::id::latencyMode, 1.0f);
        w.panel()->refreshNow();
        CHECK (w.panel()->getLatencyReadout() == "0 ms");
        CHECK (mastering->getTooltip().contains (juce::String ("is ") + session.late + " late"));
        CHECK (lowLatency->getTooltip().contains ("no delay") && lowLatency->getHelpText() == lowLatency->getTooltip());
    }
}

PROREF_TEST (windowEqRegionHandlesMoveByDragAndByKeys)
{
    Window w;
    w.load (0, "bright.wav", noise (20.0, 5, 0.25));
    w.play (noise (8.0, 6, 0.5, 800.0));
    w.click (Panel::matchId);
    CHECK (w.processor.getTone().getView().matched);

    auto* analyzer = w.analyzer();
    auto& low = analyzer->getRegionHandle (true);
    auto& high = analyzer->getRegionHandle (false);
    CHECK (low.getComponentID() == Panel::regionLowId && high.getComponentID() == Panel::regionHighId);
    CHECK (low.getTitle().isNotEmpty() && high.getTitle().isNotEmpty());
    CHECK (low.isVisible() && high.isVisible());

    // The whole range as a session opens.
    CHECK_NEAR (w.value (params::id::toneLow), 20.0, 0.01);
    CHECK_NEAR (w.value (params::id::toneHigh), 20000.0, 0.5);

    // Dragged: the handle goes where the pointer is on the frequency scale, and so does the parameter.
    const auto dragTo = [&] (juce::Component& handle, double hertz)
    {
        const auto x = analyzer->xOfFrequency (hertz) - static_cast<float> (handle.getX());
        handle.mouseDown (mouseAt (handle, static_cast<float> (handle.getWidth()) * 0.5f, static_cast<float> (handle.getWidth()) * 0.5f, false));
        handle.mouseDrag (mouseAt (handle, x, static_cast<float> (handle.getWidth()) * 0.5f, true));
        handle.mouseUp (mouseAt (handle, x, static_cast<float> (handle.getWidth()) * 0.5f, true));
        pump (30);
    };

    dragTo (low, 200.0);
    CHECK_MSG (std::abs (std::log2 (w.value (params::id::toneLow) / 200.0)) < 0.03, "low end at " << w.value (params::id::toneLow) << " Hz");
    CHECK_NEAR (analyzer->getRegionLow(), w.value (params::id::toneLow), 0.01);
    CHECK_NEAR (analyzer->xOfFrequency (200.0), static_cast<float> (low.getBounds().getCentreX()), 1.5);

    dragTo (high, 5000.0);
    CHECK_MSG (std::abs (std::log2 (w.value (params::id::toneHigh) / 5000.0)) < 0.03, "high end at " << w.value (params::id::toneHigh) << " Hz");

    // Outside the region the EQ does nothing; inside it still lifts the top.
    w.processor.getTone().update();
    w.panel()->refreshNow();
    float below = 1.0f, above = 1.0f, inside = 0.0f;
    CHECK (analyzer->getEqAt (60.0, below) && analyzer->getEqAt (12000.0, above) && analyzer->getEqAt (3500.0, inside));
    CHECK_NEAR (below, 0.0, 0.05);
    CHECK_NEAR (above, 0.0, 0.05);
    CHECK_MSG (inside > 1.0f, "EQ at 3.5 kHz inside the region " << inside << " dB");

    // The ends never come closer than a third of an octave.
    dragTo (low, 12000.0);
    CHECK_NEAR (std::log2 (w.value (params::id::toneHigh) / w.value (params::id::toneLow)), 1.0 / 3.0, 0.02);
    dragTo (low, 200.0);

    // Keys: a twelfth of an octave a press, a forty-eighth with Shift.
    const auto before = w.value (params::id::toneLow);
    CHECK (low.keyPressed (juce::KeyPress (juce::KeyPress::rightKey)));
    pump (30);
    CHECK_NEAR (std::log2 (w.value (params::id::toneLow) / before), 1.0 / 12.0, 0.004);
    CHECK (low.keyPressed (juce::KeyPress (juce::KeyPress::leftKey, juce::ModifierKeys::shiftModifier, 0)));
    pump (30);
    CHECK_NEAR (std::log2 (w.value (params::id::toneLow) / before), 1.0 / 12.0 - 1.0 / 48.0, 0.004);
    CHECK (! low.keyPressed (juce::KeyPress (juce::KeyPress::upKey)));

    // A double click: back to the end of the scale.
    low.mouseDoubleClick (mouseAt (low, 8.0f, 8.0f, false, 2));
    high.mouseDoubleClick (mouseAt (high, 8.0f, 8.0f, false, 2));
    pump (30);
    CHECK_NEAR (w.value (params::id::toneLow), 20.0, 0.01);
    CHECK_NEAR (w.value (params::id::toneHigh), 20000.0, 0.5);

    // A host's automation moves the handles.
    w.set (params::id::toneLow, 400.0f);
    CHECK_NEAR (analyzer->getRegionLow(), 400.0, 1.0);
    CHECK_NEAR (analyzer->xOfFrequency (400.0), static_cast<float> (low.getBounds().getCentreX()), 1.5);

    // The window draws with a match in it, at its smallest and its largest.
    for (const auto scale : { 0.75f, 2.0f })
        CHECK (w.editor->createComponentSnapshot (w.editor->getLocalBounds(), true, scale).isValid());
}

//==============================================================================
PROREF_TEST (dynamicsControlsUseTheSharedSkin)
{
    // The dynamics' controls are the skin's own knob and key, the very ones the EQ has, in the
    // places the strip gives them: nothing drawn for this module alone but the four bars.
    Window w;
    auto* knob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::dynamicsId));
    auto* toneKnob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::toneId));
    auto* key = dynamic_cast<ui::KeyButton*> (w.get (Panel::dynamicsOnId));
    auto* toneKey = dynamic_cast<ui::KeyButton*> (w.get (Panel::toneOnId));
    auto* bars = w.bars();
    CHECK (knob != nullptr && toneKnob != nullptr && key != nullptr && toneKey != nullptr && bars != nullptr);

    if (knob == nullptr || toneKnob == nullptr || key == nullptr || toneKey == nullptr || bars == nullptr)
        return;

    CHECK (knob->getKnobSize() == ui::KnobSize::small && toneKnob->getKnobSize() == ui::KnobSize::small);
    CHECK (knob->getCaption() == "DYNAMICS");
    CHECK (knob->getTitle() == "Dynamics amount" && key->getTitle() == "Dynamics on" && bars->getTitle() == "Dynamics gain per band");
    CHECK (knob->getTooltip().isNotEmpty() && key->getTooltip().isNotEmpty() && bars->getTooltip().isNotEmpty());

    // Where the strip puts them, in the panel's own coordinates.
    CHECK_MSG (toneKnob->getBounds() == juce::Rectangle<int> (28, 514, 108, 134), toneKnob->getBounds().toString());
    CHECK_MSG (knob->getBounds() == juce::Rectangle<int> (186, 514, 108, 134), knob->getBounds().toString());
    CHECK_MSG (toneKey->getKeyBounds() == juce::Rectangle<int> (136, 524, 52, 32), toneKey->getKeyBounds().toString());
    CHECK_MSG (key->getKeyBounds() == juce::Rectangle<int> (294, 524, 52, 32), key->getKeyBounds().toString());
    CHECK_MSG (bars->getGlassBounds() == juce::Rectangle<int> (294, 566, 52, 54), bars->getGlassBounds().toString());
    CHECK_MSG (w.get (Panel::toneSmoothId)->getBounds().reduced (ember::keyMargin) == juce::Rectangle<int> (136, 588, 52, 32),
               w.get (Panel::toneSmoothId)->getBounds().toString());
    CHECK_MSG (w.get (Panel::latencyModeId)->getBounds() == juce::Rectangle<int> (836, 598, 190, 32), w.get (Panel::latencyModeId)->getBounds().toString());

    // MATCH and CLEAR MATCH stood at the end of this strip until the stereo match took their
    // place. They have a row of their own over the analyzer now:
    // matchRowAndStereoCellAreWhereTheyBelong holds it.
    if (auto* match = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchId)))
        CHECK_MSG (match->getKeyBounds() == juce::Rectangle<int> (28, 66, 132, 32), match->getKeyBounds().toString());

    // What ends where everything in the main column ends is their read-out: the slot's CLEAR
    // key, the waveform, the analyzer.
    auto* clear = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchClearId));
    auto* slotClear = dynamic_cast<ui::KeyButton*> (w.get (Panel::clearId));
    CHECK (clear != nullptr && slotClear != nullptr && w.waveform() != nullptr && w.analyzer() != nullptr);

    if (clear != nullptr && slotClear != nullptr && w.waveform() != nullptr && w.analyzer() != nullptr)
    {
        const auto end = Panel::getMatchReadoutBounds().getRight();
        CHECK_MSG (clear->getKeyBounds() == juce::Rectangle<int> (172, 66, 138, 32), clear->getKeyBounds().toString());
        CHECK_MSG (end == slotClear->getKeyBounds().getRight(), "the read-out ends at " << end << ", CLEAR at " << slotClear->getKeyBounds().getRight());
        CHECK (end == w.waveform()->getRight() && end == w.analyzer()->getRight());
    }

    // The bars' glass stands under its key, exactly as wide; only the glass takes the mouse, so
    // the knob beside it is not covered by the margin kept for the glass's rim.
    CHECK (bars->getGlassBounds().getX() == key->getKeyBounds().getX() && bars->getGlassBounds().getWidth() == key->getKeyBounds().getWidth());
    CHECK (bars->hitTest (ember::keyMargin + 2, ember::keyMargin + 2));
    CHECK (! bars->hitTest (ember::keyMargin - 2, bars->getHeight() / 2));
    CHECK (! bars->hitTest (bars->getWidth() / 2, ember::keyMargin - 2));

    // And the glass lies clear of the knob and of the key: the bars are drawn again up to thirty
    // times a second, and what they ask to have drawn again is their part of the glass (the test
    // gainBarsAskToBeDrawnWhenWhatIsSeenChanges), so neither neighbour is drawn again with them.
    // Nor is the knob of the next cell, over whose edge the glass's end lies. (In a window sized so
    // that the edge between the two falls inside a pixel, that one is.)
    auto* nextKnob = w.get (Panel::stereoId);
    CHECK (nextKnob != nullptr);
    CHECK_MSG (! bars->getGlassBounds().intersects (knob->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the knob " << knob->getBounds().toString());
    CHECK_MSG (! bars->getGlassBounds().intersects (key->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the key " << key->getBounds().toString());
    CHECK_MSG (nextKnob != nullptr && ! bars->getBarsBounds().intersects (nextKnob->getBounds()),
               "the bars " << bars->getBarsBounds().toString() << ", the next cell's knob " << (nextKnob != nullptr ? nextKnob->getBounds().toString() : juce::String()));

    // The key draws as the EQ's key does, to the pixel, in each of its states: on; off and
    // dimmed (nothing matched yet); and, further down, off with a match behind it.
    CHECK (pixelsThatDiffer (picture (*key), picture (*toneKey)) == 0);
    const auto on = picture (*key);

    w.set (params::id::dynamicsOn, 0.0f);
    w.set (params::id::toneOn, 0.0f);
    const auto offAndDimmed = picture (*key);
    CHECK (pixelsThatDiffer (offAndDimmed, picture (*toneKey)) == 0);
    CHECK (pixelsThatDiffer (offAndDimmed, on) > 0);

    // The knob draws as the EQ's knob does at the same value: all of it above its caption.
    w.set (params::id::dynamicsAmount, 50.0f);
    w.set (params::id::toneAmount, 50.0f);
    const auto rows = juce::roundToInt (knob->getCaptionCentreY()) - 12;
    CHECK (rows > 60);
    CHECK_MSG (pixelsThatDiffer (picture (*knob), picture (*toneKnob), rows) == 0,
               pixelsThatDiffer (picture (*knob), picture (*toneKnob), rows) << " pixels of the two knobs differ");

    // Turned, it is another picture: the comparison above is of knobs that draw their value.
    w.set (params::id::dynamicsAmount, 90.0f);
    CHECK (pixelsThatDiffer (picture (*knob), picture (*toneKnob), rows) > 0);

    // With a match behind both, and both still switched off: the same key again, and not the
    // dimmed one.
    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.play (part (m.mine, 0.0, 12.0));
    w.match();
    CHECK (w.processor.getTone().getView().matched && w.processor.getDynamics().getView().matched);
    CHECK (pixelsThatDiffer (picture (*key), picture (*toneKey)) == 0);
    CHECK (pixelsThatDiffer (picture (*key), offAndDimmed) > 0);
}

PROREF_TEST (windowDynamicsControlsMoveTheirParametersAndFollowThem)
{
    Window w;

    // The Amount: 40 % as a session opens.
    auto* amount = dynamic_cast<juce::Slider*> (w.get (Panel::dynamicsId));
    CHECK (amount != nullptr);

    if (amount != nullptr)
    {
        CHECK_NEAR (amount->getValue(), 40.0, 0.01);
        CHECK (amount->getTextFromValue (40.0) == "40 %");
        amount->setValue (75.0, juce::sendNotificationSync);
        CHECK_NEAR (w.value (params::id::dynamicsAmount), 75.0, 0.01);
        w.set (params::id::dynamicsAmount, 15.0f);
        CHECK_NEAR (amount->getValue(), 15.0, 0.01);
        CHECK_NEAR (amount->getValueFromText ("65 %"), 65.0, 0.001);
        CHECK_NEAR (amount->getMinimum(), 0.0, 0.001);
        CHECK_NEAR (amount->getMaximum(), 100.0, 0.001);
    }

    // Power: on as a session opens. The EQ's power is another switch.
    CHECK (w.button (Panel::dynamicsOnId)->getToggleState());
    w.set (params::id::dynamicsOn, 0.0f);
    CHECK (! w.button (Panel::dynamicsOnId)->getToggleState());
    CHECK (w.button (Panel::toneOnId)->getToggleState());
    w.click (Panel::dynamicsOnId);
    CHECK (w.value (params::id::dynamicsOn) > 0.5f);
    CHECK (w.button (Panel::dynamicsOnId)->getToggleState());
    w.click (Panel::dynamicsOnId);
    CHECK (w.value (params::id::dynamicsOn) < 0.5f);
    CHECK (w.value (params::id::toneOn) > 0.5f);
}

PROREF_TEST (dynamicsControlsAreDimmedUntilAMatch)
{
    Window w;
    auto* knob = w.get (Panel::dynamicsId);
    auto* toneKnob = w.get (Panel::toneId);
    auto* smooth = w.get (Panel::toneSmoothId);
    auto* clear = w.button (Panel::matchClearId);
    auto* bars = w.bars();
    CHECK (knob != nullptr && toneKnob != nullptr && smooth != nullptr && clear != nullptr && bars != nullptr);

    if (knob == nullptr || toneKnob == nullptr || smooth == nullptr || clear == nullptr || bars == nullptr)
        return;

    // As a session opens there is nothing for the module to scale: it is dimmed as the EQ is,
    // Smooth's key with it, and nothing is lit.
    CHECK_NEAR (toneKnob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (smooth->getAlpha(), 0.55, 0.001);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (! bars->isMatched() && ! clear->isEnabled());

    // Eight seconds of my mix: enough for the EQ and not for the dynamics. The EQ's half wakes,
    // the dynamics' stays dimmed, and CLEAR MATCH has something to clear.
    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.set (params::id::dynamicsAmount, 100.0f);
    w.play (part (m.mine, 0.0, 8.0));
    w.match();
    CHECK (w.processor.getTone().getView().matched && ! w.processor.getDynamics().getView().matched);
    CHECK_NEAR (toneKnob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (smooth->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (clear->isEnabled());

    // Not matched: nothing is lit, whatever the engine says.
    w.play (part (m.mine, 8.0, 2.0));
    w.panel()->refreshNow();
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // Enough of it: MATCH is pressed, and until the dynamics are solved they stay dimmed.
    w.play (part (m.mine, 10.0, 8.0));
    w.processor.getDynamics().shutdown();        // the solver's thread: the answer comes when this test asks for it
    w.click (Panel::matchId);
    CHECK (w.processor.getDynamics().getView().solving);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);

    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (w.processor.getDynamics().getView().matched);
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (bars->getAlpha(), 1.0, 0.001);
    CHECK (bars->isMatched() && clear->isEnabled());

    // CLEAR MATCH: both halves dimmed again.
    const auto kept = w.processor.getDynamics().getData();
    CHECK (kept.valid);
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! w.processor.getTone().getView().matched && ! w.processor.getDynamics().getView().matched);
    CHECK_NEAR (toneKnob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (smooth->getAlpha(), 0.55, 0.001);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (! bars->isMatched() && ! clear->isEnabled());

    // Dynamics with no EQ beside them (as a session can hold): their half alone wakes, and
    // CLEAR MATCH clears them.
    w.processor.getDynamics().setData (kept);
    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (w.processor.getDynamics().getView().matched && ! w.processor.getTone().getView().matched);
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (toneKnob->getAlpha(), 0.45, 0.001);
    CHECK (clear->isEnabled());

    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! w.processor.getDynamics().getView().matched);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK (! clear->isEnabled());

    // The window opened on a plug-in that has a match shows it at once.
    w.processor.getDynamics().setData (kept);
    w.processor.getDynamics().update();
    w.close();
    w.open();
    CHECK (w.get (Panel::dynamicsId) != nullptr && w.bars() != nullptr);

    if (w.get (Panel::dynamicsId) != nullptr && w.bars() != nullptr)
    {
        CHECK_NEAR (w.get (Panel::dynamicsId)->getAlpha(), 1.0, 0.001);
        CHECK (w.bars()->isMatched());
    }
}

PROREF_TEST (dynamicsGainBarsFollowTheEngine)
{
    Window w;
    auto* bars = w.bars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.set (params::id::dynamicsAmount, 100.0f);
    w.play (m.mine);
    w.match();
    CHECK (w.processor.getDynamics().getView().matched);

    const auto furthest = [&w, bars]
    {
        const auto engine = w.processor.getBands().getGainsDb();
        const auto shown = bars->getShownGains();
        auto most = 0.0f;

        for (size_t b = 0; b < shown.size(); ++b)
            most = std::max (most, std::abs (shown[b] - engine[b]));

        return most;
    };

    // My mix as the host goes on playing it, from wherever it has got to and round again.
    static constexpr int second = 48000;
    auto position = 0;

    const auto more = [&m, &position] (int samples)
    {
        if (position + samples > m.mine.size())
            position = 0;

        signals::Stereo piece;
        piece.left.assign (m.mine.left.begin() + position, m.mine.left.begin() + position + samples);
        piece.right.assign (m.mine.right.begin() + position, m.mine.right.begin() + position + samples);
        position += samples;
        return piece;
    };

    // My mix goes on, through the match: two looks of the window later, each bar is where the
    // engine has its band. (And the engine is doing something to see.)
    w.playAndLook (more (2 * second));
    w.playAndLook (more (512));
    auto engine = w.processor.getBands().getGainsDb();
    auto shown = bars->getShownGains();

    for (size_t b = 0; b < shown.size(); ++b)
        CHECK_MSG (std::abs (shown[b] - engine[b]) <= 0.5f, "band " << b + 1 << ": the bar is at " << shown[b] << " dB, the engine at " << engine[b] << " dB");

    std::printf ("    the engine's gains: %+.2f %+.2f %+.2f %+.2f dB; the bars: %+.2f %+.2f %+.2f %+.2f dB\n",
                 static_cast<double> (engine[0]), static_cast<double> (engine[1]), static_cast<double> (engine[2]), static_cast<double> (engine[3]),
                 static_cast<double> (shown[0]), static_cast<double> (shown[1]), static_cast<double> (shown[2]), static_cast<double> (shown[3]));
    CHECK_MSG (largest (engine) > 1.0f, "the largest gain is " << largest (engine) << " dB: nothing to see");

    // On through the programme, a quarter of a second at a time, and then with the window's own
    // timer doing the looking while the host goes on calling, two blocks to each turn of the
    // timer. A bar that has to fall takes its time (20 dB a second) and the music does not wait
    // for it, so each look goes on until every bar is where its band is: for three seconds at
    // the most, far longer than the largest gain there can be takes to fall.
    auto worst = 0.0f;
    auto mostTurns = 0;

    for (int piece = 0; piece < 12; ++piece)
    {
        w.play (more (second / 4));
        auto turns = 0;

        for (; turns < 75 && furthest() > 0.5f; ++turns)
        {
            w.feed (more (1024));
            pump (40);
        }

        worst = std::max (worst, furthest());
        mostTurns = std::max (mostTurns, turns);
        CHECK_MSG (furthest() <= 0.5f, "piece " << piece << ": a bar is " << furthest() << " dB from its band after " << turns << " turns of the timer");
    }

    std::printf ("    over twelve looks the bars were within %.2f dB of the engine (limit 0.5), after %d turns of the timer at the most\n",
                 static_cast<double> (worst), mostTurns);

    // Switched off, the engine gives every band its own level again, and the bars go dark.
    w.set (params::id::dynamicsOn, 0.0f);
    w.play (more (second));
    engine = w.processor.getBands().getGainsDb();
    CHECK_MSG (! (largest (engine) > 0.0f), "switched off, the engine still says " << largest (engine) << " dB");

    for (int tries = 0; tries < 150 && largest (bars->getShownGains()) > 0.0f; ++tries)
        pump (20);

    CHECK_MSG (! (largest (bars->getShownGains()) > 0.0f), "switched off, a bar still shows " << largest (bars->getShownGains()) << " dB");

    // And on again: lit again, at once.
    w.set (params::id::dynamicsOn, 1.0f);
    w.playAndLook (more (2 * second));
    CHECK (largest (bars->getShownGains()) > 0.5f);
    CHECK (furthest() <= 0.5f);

    // CLEAR MATCH: nothing lit, at once.
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! bars->isMatched());
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);
}

PROREF_TEST (gainBarsFallBackWhenTheHostStopsCalling)
{
    // There are hosts that call the plug-in no more once they are stopped, and the engine's
    // last word then stays what it was: several dB, if the music stopped in a loud passage.
    // Nothing is being done to any band then. The bars fall back to the middle line, as the
    // analyzer's live trace beside them falls away, and stand up again with the first block the
    // host plays.
    Window w;
    auto* bars = w.bars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.set (params::id::dynamicsAmount, 100.0f);
    w.play (m.mine);
    w.match();
    CHECK (w.processor.getDynamics().getView().matched);

    // Playing: each bar is where the engine has its band.
    const auto before = juce::Time::getMillisecondCounter();
    w.playAndLook (part (m.mine, 0.0, 2.0));
    const auto engine = w.processor.getBands().getGainsDb();
    const auto playing = bars->getShownGains();
    CHECK_MSG (largest (engine) > 1.0f, "the largest gain is " << largest (engine) << " dB: nothing to see");
    CHECK_MSG (apart (playing, engine) <= ui::BandGainView::stepDb, "playing, a bar is " << apart (playing, engine) << " dB from its band");

    // The host stops calling. The bars stay for a quarter of a second (a host's blocks do not
    // come evenly, and a bar must not flicker for that), then fall, and are dark well within the
    // time the largest gain takes to fall at 20 dB a second. This follows the window's own clock,
    // the one it goes by, until they are.
    juce::uint32 letGoAfter = 0, darkAfter = 0;

    for (int tries = 0; tries < 1500 && largest (bars->getShownGains()) > 0.0f; ++tries)
    {
        pump (4);

        if (letGoAfter == 0 && bars->getShownGains() != playing)
            letGoAfter = juce::Time::getMillisecondCounter() - before;
    }

    darkAfter = juce::Time::getMillisecondCounter() - before;
    CHECK_MSG (! (largest (bars->getShownGains()) > 0.0f), "the host has stopped, and a bar still shows " << largest (bars->getShownGains()) << " dB after " << darkAfter << " ms");
    CHECK_MSG (letGoAfter >= 250, "the bars were let go of " << letGoAfter << " ms after the last block");
    CHECK_MSG (darkAfter < 4000, "the bars were dark " << darkAfter << " ms after the last block");
    std::printf ("    the host stops with the engine at %+.2f %+.2f %+.2f %+.2f dB: the bars are let go of after %d ms and dark after %d ms\n",
                 static_cast<double> (engine[0]), static_cast<double> (engine[1]), static_cast<double> (engine[2]), static_cast<double> (engine[3]),
                 static_cast<int> (letGoAfter), static_cast<int> (darkAfter));

    // It is the window that let go of them: the engine's last word is what it was.
    CHECK (w.processor.getBands().getGainsDb() == engine);

    // And they stay dark for as long as nothing plays.
    pump (300);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // The host plays again: with its first block the bars are where the engine has its bands.
    w.playAndLook (part (m.mine, 2.0, 0.02));
    CHECK (largest (w.processor.getBands().getGainsDb()) > 0.5f);
    CHECK_MSG (apart (bars->getShownGains(), w.processor.getBands().getGainsDb()) <= ui::BandGainView::stepDb,
               "with the first block a bar is " << apart (bars->getShownGains(), w.processor.getBands().getGainsDb()) << " dB from its band");

    // A window opened on a plug-in whose host is stopped shows no gains either, whatever the
    // engine last said; they are there with the first block.
    w.close();
    w.open();
    bars = w.bars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    w.panel()->refreshNow();
    CHECK (bars->isMatched());
    CHECK (largest (w.processor.getBands().getGainsDb()) > 0.5f);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    w.playAndLook (part (m.mine, 2.02, 0.02));
    CHECK_MSG (apart (bars->getShownGains(), w.processor.getBands().getGainsDb()) <= ui::BandGainView::stepDb,
               "opened again, with the first block a bar is " << apart (bars->getShownGains(), w.processor.getBands().getGainsDb()) << " dB from its band");
}

PROREF_TEST (gainBarsJumpUpAndFallBack)
{
    using Gains = std::array<float, ui::BandGainView::numBands>;
    ui::BandGainView bars;
    bars.setGlassBounds ({ 10, 10, 52, 54 });
    CHECK (bars.getGlassBounds() == juce::Rectangle<int> (10, 10, 52, 54));
    CHECK (bars.getBounds() == juce::Rectangle<int> (10, 10, 52, 54).expanded (ember::keyMargin));

    const auto near = [&bars] (const Gains& expected)
    {
        const auto shown = bars.getShownGains();
        auto ok = true;

        for (size_t b = 0; b < shown.size(); ++b)
            ok = ok && std::abs (shown[b] - expected[b]) < 1.0e-3f;

        return ok;
    };

    // Without a match nothing is lit, whatever it is given.
    bars.setGains (Gains { 3.0f, -4.0f, 1.0f, 2.0f }, 0.033);
    CHECK (near (Gains { 0.0f, 0.0f, 0.0f, 0.0f }));
    CHECK_NEAR (bars.getAlpha(), 0.45, 0.001);
    const auto dark = picture (bars);

    // With one: a gain is shown at once, up or down, and one under a tenth of a dB not at all.
    bars.setMatched (true);
    CHECK_NEAR (bars.getAlpha(), 1.0, 0.001);
    CHECK (near (Gains { 0.0f, 0.0f, 0.0f, 0.0f }));
    bars.setGains (Gains { 3.0f, -4.0f, 0.05f, 12.0f }, 0.033);
    CHECK (near (Gains { 3.0f, -4.0f, 0.0f, 12.0f }));

    // The gains gone: the bars fall back at 20 dB a second, and no faster.
    bars.setGains (Gains { 0.0f, 0.0f, 0.0f, 0.0f }, 0.05);
    CHECK (near (Gains { 2.0f, -3.0f, 0.0f, 11.0f }));

    // A larger gain is there at once; a smaller one is come down to.
    bars.setGains (Gains { 5.0f, -3.5f, 0.0f, 10.5f }, 0.05);
    CHECK (near (Gains { 5.0f, -3.5f, 0.0f, 10.5f }));

    // To the other side: through the middle at the same rate, then there.
    bars.setGains (Gains { -1.0f, 6.0f, 0.0f, 10.5f }, 0.1);
    CHECK (near (Gains { 3.0f, 6.0f, 0.0f, 10.5f }));
    bars.setGains (Gains { -1.0f, 6.0f, 0.0f, 10.5f }, 0.1);
    CHECK (near (Gains { 1.0f, 6.0f, 0.0f, 10.5f }));
    bars.setGains (Gains { -1.0f, 6.0f, 0.0f, 10.5f }, 0.033);
    CHECK (near (Gains { -1.0f, 6.0f, 0.0f, 10.5f }));

    // A bar never falls past what it is given.
    bars.setGains (Gains { -0.5f, 5.5f, 0.0f, 10.0f }, 5.0);
    CHECK (near (Gains { -0.5f, 5.5f, 0.0f, 10.0f }));

    // What is not a number is no gain.
    bars.setGains (Gains { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 0.0f, 0.0f }, 1.0);
    CHECK (near (Gains { 0.0f, 0.0f, 0.0f, 0.0f }));

    // As it is drawn: the low band on the left; up is louder, down is quieter; full at 9 dB and
    // never past the end of its track; nothing lit where there is no gain.
    bars.setGains (Gains { 12.0f, -12.0f, 0.05f, 4.5f }, 0.033);
    const auto lit = picture (bars);
    const auto glass = bars.getLocalBounds().reduced (ember::keyMargin);
    const auto top = glass.getY() + 6, bottom = glass.getBottom() - 6, middle = glass.getCentreY();

    const auto brighter = [&lit, &dark, &glass] (int band, int y)
    {
        const auto x = glass.getX() + 6 + band * 11 + 3;
        return lit.getPixelAt (x, y).getBrightness() - dark.getPixelAt (x, y).getBrightness();
    };

    CHECK_MSG (brighter (0, top + 3) > 0.3f, "band 1, +12 dB, near its top: " << brighter (0, top + 3));
    CHECK_MSG (brighter (0, middle - 4) > 0.3f, "band 1 over the middle: " << brighter (0, middle - 4));
    CHECK_MSG (std::abs (brighter (0, bottom - 3)) < 0.05f, "band 1 under the middle: " << brighter (0, bottom - 3));
    CHECK_MSG (brighter (1, bottom - 3) > 0.3f, "band 2, -12 dB, near its foot: " << brighter (1, bottom - 3));
    CHECK_MSG (std::abs (brighter (1, top + 3)) < 0.05f, "band 2 over the middle: " << brighter (1, top + 3));
    CHECK_MSG (std::abs (brighter (2, top + 3)) < 0.05f && std::abs (brighter (2, bottom - 3)) < 0.05f, "band 3, no gain");
    CHECK_MSG (brighter (3, middle - 4) > 0.3f, "band 4, +4.5 dB, over the middle: " << brighter (3, middle - 4));
    CHECK_MSG (std::abs (brighter (3, top + 3)) < 0.05f, "band 4, +4.5 dB, near its top: " << brighter (3, top + 3));

    // Full at 9 dB, and not before: at +8 dB a bar is 18.67 of the 21 px it can be.
    bars.setGains (Gains { 8.0f, 0.0f, 0.0f, 0.0f }, 5.0);
    const auto eight = picture (bars);

    const auto lift = [&eight, &dark, &glass] (int y)
    {
        const auto x = glass.getX() + 6 + 3;
        return eight.getPixelAt (x, y).getBrightness() - dark.getPixelAt (x, y).getBrightness();
    };

    CHECK_MSG (lift (middle - 18) > 0.3f, "band 1, +8 dB, 18 px over the middle: " << lift (middle - 18));
    CHECK_MSG (lift (top) < 0.15f, "band 1, +8 dB, at the top of its track: " << lift (top));

    // The middle line is one row of pixels, whole, and the rows over and under it are the glass:
    // drawn across two rows at half its strength it is a soft band where the smallest bars
    // stand. Looked at between two tracks and on a track, with nothing lit.
    bars.setGains (Gains { 0.0f, 0.0f, 0.0f, 0.0f }, 5.0);
    const auto resting = picture (bars);

    for (const auto x : { glass.getX() + 6 + 7 + 2, glass.getX() + 6 + 11 + 3 })
    {
        const auto over = [&resting, x, middle] (int y)
        {
            return resting.getPixelAt (x, y).getBrightness() - resting.getPixelAt (x, middle - 4).getBrightness();
        };

        // At its whole strength the line is 0.31 brighter than the glass between two tracks and
        // 0.23 on a track; across two rows it was 0.15 and 0.11 on each.
        CHECK_MSG (over (middle) > 0.18f, "x " << x << ": the middle line's own row is " << over (middle) << " brighter than the glass");
        CHECK_MSG (std::abs (over (middle - 1)) < 0.02f, "x " << x << ": the row over the middle line is " << over (middle - 1) << " brighter than the glass");
        CHECK_MSG (std::abs (over (middle + 1)) < 0.02f, "x " << x << ": the row under the middle line is " << over (middle + 1) << " brighter than the glass");
    }

    bars.setGains (Gains { 12.0f, -12.0f, 0.05f, 4.5f }, 0.033);

    // The bars, the first and the last of them full, change nothing outside the part of the glass
    // they ask to have drawn again.
    bars.setGains (Gains { 12.0f, 0.0f, 0.0f, 12.0f }, 0.033);
    CHECK_MSG (changedOutside (picture (bars), resting, bars.getBarsBounds() - bars.getPosition()) == 0,
               changedOutside (picture (bars), resting, bars.getBarsBounds() - bars.getPosition()) << " pixels outside the bars' own part change with them");

    // Nothing is drawn outside the glass and its rim.
    auto outside = 0;

    for (int y = 0; y < lit.getHeight(); ++y)
        for (int x = 0; x < lit.getWidth(); ++x)
            if (! glass.expanded (2).contains (x, y) && lit.getPixelAt (x, y).getAlpha() > 0)
                ++outside;

    CHECK_MSG (outside == 0, outside << " pixels are drawn outside the glass");

    // The match gone: dark at once, and dimmed.
    bars.setMatched (false);
    CHECK (near (Gains { 0.0f, 0.0f, 0.0f, 0.0f }));
    CHECK_NEAR (bars.getAlpha(), 0.45, 0.001);
    CHECK (pixelsThatDiffer (picture (bars), dark) == 0);
}

PROREF_TEST (gainBarsAskToBeDrawnWhenWhatIsSeenChanges)
{
    using Gains = std::array<float, ui::BandGainView::numBands>;

    // What the view asks to have drawn again. A component's repaint() goes to its cached image
    // first, so this needs no window.
    struct Asked final : public juce::CachedComponentImage
    {
        void paint (juce::Graphics&) override {}
        bool invalidateAll() override                                 { ++times; whole = true; return false; }
        bool invalidate (const juce::Rectangle<int>& area) override   { ++times; whole = false; last = area; return false; }
        void releaseResources() override {}

        int times = 0;
        bool whole = false;
        juce::Rectangle<int> last;
    };

    ui::BandGainView bars;
    bars.setGlassBounds ({ 10, 10, 52, 54 });
    bars.setVisible (true);
    auto* asked = new Asked();
    bars.setCachedComponentImage (asked);       // the view owns it
    const auto itsBars = bars.getLocalBounds().reduced (ember::keyMargin).reduced (2, 0);
    CHECK (bars.getBarsBounds() == itsBars + bars.getPosition());

    // The screen draws the view: all of it, or only the top two rows of its margin (as when the
    // key over it is drawn again).
    const auto draw = [&bars] (bool all)
    {
        juce::Image image (juce::Image::ARGB, bars.getWidth(), bars.getHeight(), true);
        juce::Graphics g (image);

        if (! all)
            g.reduceClipRegion (0, 0, bars.getWidth(), 2);

        static_cast<juce::Component&> (bars).paint (g);
    };

    const auto askedSince = [asked] { const auto times = asked->times; asked->times = 0; return times; };

    bars.setMatched (true);
    CHECK (askedSince() >= 1);
    draw (true);

    // A change that can be seen: the bars' part of the glass is asked for, once, and no more. (The
    // glass's ends and the margin round it never change, and lie over the knobs and the key beside
    // them, which would be drawn again with them.)
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    CHECK_MSG (! asked->whole && asked->last == itsBars, "asked for " << asked->last.toString() << ", the bars are in " << itsBars.toString());

    // Until it has been drawn it is still owed; once drawn, nothing is asked for while nothing moves.
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    draw (true);
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 0);

    // Steps too small to see are not asked for one by one, but they add up to one that is.
    bars.setGains (Gains { 3.04f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 0);
    bars.setGains (Gains { 3.08f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 0);
    bars.setGains (Gains { 3.12f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);

    // A corner of the margin drawn again is not the bars drawn again: the change is still owed.
    draw (false);
    bars.setGains (Gains { 3.12f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    draw (true);
    bars.setGains (Gains { 3.12f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 0);

    // Their part of the glass alone drawn again, as the view itself asks for it, is the bars drawn
    // again.
    bars.setGains (Gains { 4.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    {
        juce::Image image (juce::Image::ARGB, bars.getWidth(), bars.getHeight(), true);
        juce::Graphics g (image);
        g.reduceClipRegion (itsBars);
        static_cast<juce::Component&> (bars).paint (g);
    }
    bars.setGains (Gains { 4.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 0);

    // A bar that goes dark is a change, however small the step that takes it there.
    bars.setGains (Gains { 4.0f, 0.12f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    draw (true);
    bars.setGains (Gains { 4.0f, 0.06f, 0.0f, 0.0f }, 5.0);
    CHECK (askedSince() == 1);
    draw (true);

    // The match gone: all of the view, dimmed.
    bars.setMatched (false);
    CHECK (askedSince() >= 1);
}

PROREF_TEST (stripTextsFitTheirRooms)
{
    // Every text the strip can print is measured in the face it is printed in, against the room
    // it has: nothing is cut short but a reference's name, which can be any length.
    Window w;
    ui::Skin skin;
    skin.setTheme (w.editor->getTheme());

    // The read-out beside MATCH: a glass of 498 px, 12 px kept free at each end, the label, 14 px
    // and then the text. With a note in it its label is "MATCH", and the text has all the rest.
    // (Until the stereo match the read-out stood in the strip, 282 px wide, and a note had 150
    // to 282 px: its place, its room and the three notes' words changed on purpose.)
    static constexpr float glassWidth = 498.0f, glassPad = 12.0f, gap = 14.0f;
    CHECK (Panel::getMatchReadoutBounds().getWidth() == 498 && Panel::stereoLineRoom == 204);
    CHECK (w.panel()->getMatchLabel() == "MATCH");
    const auto room = w.panel()->getMatchReadoutRoom();
    CHECK_NEAR (room, glassWidth - 2.0f * glassPad - gap - skin.getTextWidth (ui::TextRole::menuHeader, "MATCH"), 0.01);
    CHECK_MSG (room > 400.0f && room < glassWidth, "the read-out's room is " << room << " px");

    for (const auto note : { Note::needsMyMix, Note::needsReferenceAudio, Note::needsLongerReference })
    {
        const auto text = Panel::noteText (note);
        const auto width = skin.getTextWidth (ui::TextRole::label, text);
        CHECK_MSG (text.isNotEmpty() && width <= room, text << " is " << width << " px wide, its room " << room << " px");
        std::printf ("    %-40s %6.1f px of %.1f\n", text.toRawUTF8(), static_cast<double> (width), static_cast<double> (room));
    }

    CHECK (Panel::noteText (Note::needsMyMix) == "DYNAMICS AND STEREO NEED 10 s OF MIX");
    CHECK (Panel::noteText (Note::needsReferenceAudio) == "DYNAMICS AND STEREO NEED THE FILE");
    CHECK (Panel::noteText (Note::needsLongerReference) == "DYNAMICS AND STEREO NEED A 10 s REGION");
    CHECK (Panel::noteText (Note::none).isEmpty());

    for (const auto* text : { "LOAD A REFERENCE FIRST", "PLAY YOUR MIX FIRST" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::label, text) <= room,
                   text << " is " << skin.getTextWidth (ui::TextRole::label, text) << " px wide, its room " << room << " px");

    // The stereo line: the last 204 px before the glass's free end, in every wording there is.
    const auto lines = Panel::stereoLines();
    CHECK (lines.size() == 8);

    for (const auto& line : lines)
    {
        const auto width = skin.getTextWidth (ui::TextRole::label, line);
        CHECK_MSG (line.isNotEmpty() && width <= static_cast<float> (Panel::stereoLineRoom), line << " is " << width << " px wide, its room " << Panel::stereoLineRoom << " px");
        std::printf ("    %-40s %6.1f px of %d\n", line.toRawUTF8(), static_cast<double> (width), Panel::stereoLineRoom);
    }

    // In the same place: that MATCH has to be pressed again.
    {
        const auto line = Panel::getPhaseLineText();
        const auto width = skin.getTextWidth (ui::TextRole::label, line);
        CHECK (line == "PHASE CHANGED: MATCH AGAIN");
        CHECK_MSG (width <= static_cast<float> (Panel::stereoLineRoom), line << " is " << width << " px wide, its room " << Panel::stereoLineRoom << " px");
        std::printf ("    %-40s %6.1f px of %d\n", line.toRawUTF8(), static_cast<double> (width), Panel::stereoLineRoom);
    }

    // The Phase knob's caption in its cell, and what the meters print of my mix as it arrives:
    // beside the word CORRELATION, with 60 px to itself.
    CHECK_MSG (skin.getTextWidth (ui::TextRole::label, "PHASE") <= 104.0f, "PHASE is " << skin.getTextWidth (ui::TextRole::label, "PHASE") << " px wide");

    for (const auto& text : { juce::String ("IN +0.42"), "IN " + minusSign() + "1.00", juce::String ("IN --") })
    {
        const auto width = skin.getTextWidth (ui::TextRole::tick, text);
        CHECK_MSG (width <= 60.0f, text << " is " << width << " px wide");
        CHECK (skin.getTextWidth (ui::TextRole::menuHeader, "CORRELATION") + width + 12.0f <= 216.0f);
        std::printf ("    %-28s %6.1f px of 60\n", text.toRawUTF8(), static_cast<double> (width));
    }

    // The coherence lane's two numbers, in the margin of 38 px they share with the curves' scale;
    // and what stands at the analyzer's head under the pointer, beside the names of the curves.
    for (const auto& text : { juce::String ("+1"), minusSign() + "1" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::tick, text) <= 26.0f, text << " is " << skin.getTextWidth (ui::TextRole::tick, text) << " px wide");

    {
        const auto text = "20.0 kHz   GAP " + minusSign() + "12.0 dB   EQ " + minusSign() + "12.0 dB   L/R " + minusSign() + "1.00";
        const auto width = skin.getTextWidth (ui::TextRole::value, text);
        const auto names = skin.getTextWidth (ui::TextRole::menuHeader, "MY MIX") + skin.getTextWidth (ui::TextRole::menuHeader, "REFERENCE")
                         + skin.getTextWidth (ui::TextRole::menuHeader, "EQ") + skin.getTextWidth (ui::TextRole::menuHeader, "BEFORE EQ");
        static constexpr float plotWidth = 732.0f, marks = 4.0f * 20.0f, gaps = 3.0f * 18.0f, tab = 14.0f, clear = 16.0f;
        CHECK_MSG (width + names + marks + gaps + tab + clear <= plotWidth, "the figures under the pointer are " << width << " px wide, the names " << names);
        std::printf ("    %-28s %6.1f px\n", "the figures at the pointer", static_cast<double> (width));
    }

    // What the read-out says while nothing is matched can stand beside a stereo line too (a
    // session can hold dynamics and a stereo match with no EQ): it fits what a line leaves.
    for (const auto* text : { "PLAY YOUR MIX", "59 s OF YOUR MIX READY" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::label, text) <= room - static_cast<float> (Panel::stereoLineRoom) - gap,
                   text << " is " << skin.getTextWidth (ui::TextRole::label, text) << " px wide, its room beside a stereo line "
                        << room - static_cast<float> (Panel::stereoLineRoom) - gap << " px");

    // The latency mode: each caption fits half the selector less 12, and the segment it is given.
    auto* latency = dynamic_cast<ui::Segmented*> (w.get (Panel::latencyModeId));
    CHECK (latency != nullptr);

    if (latency != nullptr)
    {
        const auto half = static_cast<float> (latency->getWidth()) * 0.5f - 12.0f;

        for (int i = 0; i < 2; ++i)
        {
            auto* segment = latency->getSegment (i);
            CHECK (segment != nullptr);

            if (segment == nullptr)
                continue;

            const auto width = skin.getTextWidth (ui::TextRole::label, segment->getName());
            CHECK_MSG (width <= half, segment->getName() << " is " << width << " px wide, half the selector less 12 is " << half << " px");
            CHECK_MSG (width <= static_cast<float> (segment->getWidth()) - 12.0f,
                       segment->getName() << " is " << width << " px wide, its segment " << segment->getWidth() << " px");
            std::printf ("    %-28s %6.1f px of %.1f, in a segment of %d\n", segment->getName().toRawUTF8(),
                         static_cast<double> (width), static_cast<double> (half), segment->getWidth());
        }

        CHECK (latency->getSegment (0)->getName() == "MASTERING" && latency->getSegment (1)->getName() == "LOW LATENCY");
    }

    // How late the plug-in is, beside it: 58 px.
    for (const auto* text : { "256 ms", "279 ms", "0 ms" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::value, text) <= 58.0f, text << " is " << skin.getTextWidth (ui::TextRole::value, text) << " px wide");

    CHECK (w.panel()->getLatencyReadout() == "256 ms");

    // The key hints, on one line under it: the side column is 256 px wide.
    const auto hints = Panel::getKeyHints();
    const auto hintWidth = skin.getTextWidth (ui::TextRole::tick, hints);
    CHECK_MSG (hints.isNotEmpty() && hintWidth < 256.0f, "the key hints are " << hintWidth << " px wide");
    CHECK (hints.contains ("A / B") && hints.contains ("M MATCH") && hints.contains ("1 TO 8"));
    std::printf ("    %-28s %6.1f px of 256\n", "the key hints", static_cast<double> (hintWidth));

    // The power keys: "ON" beside its lamp, in a key of 52 (the lamp takes 26 of it).
    CHECK_MSG (skin.getTextWidth (ui::TextRole::label, "ON") <= 52.0f - 26.0f - 6.0f,
               "ON is " << skin.getTextWidth (ui::TextRole::label, "ON") << " px wide");

    // Smooth: the word over its key is no wider than the key, and each of the five on it leaves
    // 6 px free at each end.
    {
        const auto word = Panel::getSmoothCaption();
        const auto wordWidth = skin.getTextWidth (ui::TextRole::tick, word);
        CHECK_MSG (word.isNotEmpty() && wordWidth <= 52.0f, word << " is " << wordWidth << " px wide");
        std::printf ("    %-28s %6.1f px of 52\n", word.toRawUTF8(), static_cast<double> (wordWidth));

        for (const auto& choice : params::smoothChoices())
        {
            const auto caption = choice.upToFirstOccurrenceOf (" ", false, false);
            const auto width = skin.getTextWidth (ui::TextRole::label, caption);
            CHECK_MSG (caption.isNotEmpty() && width <= 52.0f - 12.0f, caption << " is " << width << " px wide");
            std::printf ("    %-28s %6.1f px of 40\n", caption.toRawUTF8(), static_cast<double> (width));
        }
    }

    // The name and the stereo line side by side, as they are painted. The pictures are of the
    // read-out's glass alone, and what is looked for is in which columns two of them differ.
    {
        Window v;
        const auto& m = dynamicMaterial();
        const auto glass = [&v] { return picture (*v.panel()).getClippedImage (Panel::getMatchReadoutBounds()); };

        struct Columns { int first = -1, last = -1, pixels = 0; };

        const auto differing = [] (const juce::Image& a, const juce::Image& b)
        {
            Columns columns;

            for (int x = 0; x < a.getWidth(); ++x)
            {
                for (int y = 0; y < a.getHeight(); ++y)
                {
                    if (a.getPixelAt (x, y) != b.getPixelAt (x, y))
                    {
                        columns.first = columns.first < 0 ? x : columns.first;
                        columns.last = x;
                        ++columns.pixels;
                    }
                }
            }

            return columns;
        };

        // A match to a reference with a short name: an answer with nothing to say of the
        // stereo match, and one with the widest line there is.
        const FourBands still { stereoBand (Reason::matched, 0.0f, 0.0f), stereoBand (Reason::matched, 0.0f, 0.0f),
                                stereoBand (Reason::matched, 0.0f, 0.0f), stereoBand (Reason::matched, 0.0f, 0.0f) };
        v.load (0, "X.wav", m.reference);
        v.play (part (m.mine, 0.0, 12.0));
        v.match();
        giveStereo (v, stereoAnswer (still));
        CHECK (v.panel()->getMatchLabel() == "MATCHED TO" && v.panel()->getMatchReadout() == "X");
        CHECK (v.panel()->getStereoLine().isEmpty());

        const auto labelWidth = skin.getTextWidth (ui::TextRole::menuHeader, "MATCHED TO");
        const auto whole = glassWidth - 2.0f * glassPad - gap - labelWidth;
        CHECK_NEAR (v.panel()->getMatchReadoutRoom(), whole, 0.01);
        const auto shortNameAlone = glass();

        giveStereo (v, stereoAnswer (FourBands {}, dsp::StereoNote::referenceIsMono));
        CHECK (v.panel()->getStereoLine() == "STEREO: REFERENCE IS MONO");
        CHECK_NEAR (v.panel()->getMatchReadoutRoom(), whole - static_cast<float> (Panel::stereoLineRoom) - gap, 0.01);
        const auto shortNameAndLine = glass();

        // The line is in its 204 px, right up to their end, and the 12 px after them are free.
        static constexpr int lineFrom = 498 - 12 - 204, lineTo = 498 - 12;
        const auto line = differing (shortNameAlone, shortNameAndLine);
        CHECK_MSG (line.pixels > 100 && line.first >= lineFrom && line.last < lineTo && line.last >= lineTo - 3,
                   "the line is painted in columns " << line.first << " to " << line.last << " of the glass (" << line.pixels << " pixels)");

        // A name far too long for the glass, beside the same line: it is cut short, it uses
        // its room, and it ends before the 14 px that are kept free between it and the line.
        v.load (1, "A reference whose name goes on for longer than any glass has room for (master).wav", m.reference);
        v.match();
        giveStereo (v, stereoAnswer (FourBands {}, dsp::StereoNote::referenceIsMono));
        CHECK (v.panel()->getStereoLine() == "STEREO: REFERENCE IS MONO");
        CHECK (skin.getTextWidth (ui::TextRole::label, v.panel()->getMatchReadout()) > glassWidth);

        const auto nameFrom = static_cast<int> (std::floor (glassPad + labelWidth + gap)) - 1;
        const auto name = differing (shortNameAndLine, glass());
        CHECK_MSG (name.pixels > 100 && name.first >= nameFrom && name.last < lineFrom - static_cast<int> (gap) && name.last >= lineFrom - static_cast<int> (gap) - 24,
                   "the long name is painted in columns " << name.first << " to " << name.last << " of the glass; its room is " << nameFrom << " to "
                        << lineFrom - static_cast<int> (gap));
        std::printf ("    the stereo line in columns %d to %d of the glass, a long name beside it in %d to %d\n", line.first, line.last, name.first, name.last);
    }
}

PROREF_TEST (windowSaysMatchingWhileTheDynamicsAreSolved)
{
    // MATCH returns with the EQ made; the dynamics come a moment later, from another thread.
    // Until they are there the read-out says so. (That thread is stopped here, so that the moment
    // lasts until this test ends it.)
    Window w;
    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.play (part (m.mine, 0.0, 14.0));
    w.processor.getDynamics().shutdown();

    w.click (Panel::matchId);
    CHECK (w.processor.getTone().getView().matched);
    CHECK (w.processor.getDynamics().getView().solving && ! w.processor.getDynamics().getView().matched);
    CHECK (w.panel()->getMatchLabel() == "MATCHING");
    CHECK (w.panel()->getMatchReadout() == "MASTER" && ! w.panel()->isMatchReadoutANote());
    CHECK (w.button (Panel::matchId)->getToggleState());

    // It goes on saying so for as long as that is so, tick after tick.
    w.panel()->refreshNow();
    pump (50);
    CHECK (w.panel()->getMatchLabel() == "MATCHING");

    // The name still fits beside the longer label: a long one is cut short, as it always was.
    {
        ui::Skin skin;
        skin.setTheme (w.editor->getTheme());
        CHECK (skin.getTextWidth (ui::TextRole::label, w.panel()->getMatchReadout()) <= w.panel()->getMatchReadoutRoom());
    }

    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (w.processor.getDynamics().getView().matched && ! w.processor.getDynamics().getView().solving);
    CHECK (w.panel()->getMatchLabel() == "MATCHED TO");
    CHECK (w.panel()->getMatchReadout() == "MASTER");

    // Pressed again, and cleared before the answer came: nothing is being matched any more.
    w.click (Panel::matchId);
    CHECK (w.panel()->getMatchLabel() == "MATCHING");
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! w.processor.getDynamics().getView().solving);
    CHECK (w.panel()->getMatchLabel() == "MATCH");
    CHECK (w.panel()->getMatchReadout().endsWith ("s OF YOUR MIX READY"));
}

PROREF_TEST (windowSaysWhyTheDynamicsWereNotMatched)
{
    Window w;
    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);

    const auto serial = [&w] { return w.processor.getDynamics().getView().noteSerial; };

    // Eight seconds of my mix: the EQ is matched, and the read-out says what the dynamics are
    // waiting for, in the colour that warns.
    w.play (part (m.mine, 0.0, 8.0));
    CHECK (serial() == 0);
    w.click (Panel::matchId);
    CHECK (w.processor.getTone().getView().matched && ! w.processor.getDynamics().getView().matched);
    CHECK (w.button (Panel::matchId)->getToggleState());
    CHECK (serial() == 1);
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS AND STEREO NEED 10 s OF MIX");
    CHECK (w.panel()->isMatchReadoutANote() && w.panel()->getMatchLabel() == "MATCH");

    // Pressed again with still too little: the same note, and it is said again. (The press
    // takes the note of the press before away; it is there now because this press set it.)
    w.play (part (m.mine, 8.0, 1.0));
    w.click (Panel::matchId);
    CHECK (serial() == 2);
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS AND STEREO NEED 10 s OF MIX");
    CHECK (w.panel()->isMatchReadoutANote());

    // Enough of my mix, and a region of six seconds: too little of the reference. That is found
    // when the solver has looked, a moment after the press: until then, "MATCHING".
    w.play (part (m.mine, 9.0, 6.0));
    w.processor.getReferences().setRegion (0, { 2.0, 8.0 });
    pump (30);
    w.processor.getDynamics().shutdown();
    w.click (Panel::matchId);
    CHECK (serial() == 2);
    CHECK (w.processor.getDynamics().getView().solving);
    CHECK (w.panel()->getMatchLabel() == "MATCHING" && ! w.panel()->isMatchReadoutANote());

    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (serial() == 3);
    CHECK (w.processor.getDynamics().getView().note == Note::needsLongerReference);
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS AND STEREO NEED A 10 s REGION");
    CHECK (w.panel()->isMatchReadoutANote() && w.panel()->getMatchLabel() == "MATCH");
    CHECK (w.processor.getTone().getView().matched);

    // Each note the dynamics can give has its own words, and is shown each time it is given.
    const auto slot = w.processor.getReferences().getSlot (0);

    for (const auto note : { Note::needsReferenceAudio, Note::needsMyMix, Note::needsLongerReference, Note::needsLongerReference })
    {
        const auto before = serial();
        w.processor.getDynamics().cannotMatch (note, slot.hash, slot.region);
        CHECK (serial() == before + 1);
        w.panel()->refreshNow();
        CHECK_MSG (w.panel()->getMatchReadout() == Panel::noteText (note), "the read-out says " << w.panel()->getMatchReadout());
        CHECK (w.panel()->isMatchReadoutANote());
    }

    CHECK (Panel::noteText (Note::needsReferenceAudio) == "DYNAMICS AND STEREO NEED THE FILE");

    // A press that MATCH itself can do nothing with says its own: there is no dynamics note to
    // show for it.
    w.processor.getReferences().clear (0);
    pump (30);
    w.click (Panel::matchId);
    CHECK (w.panel()->getMatchReadout() == "LOAD A REFERENCE FIRST");
    CHECK (w.panel()->isMatchReadoutANote());

    // A note from before the window was opened is not news: the window opens without it.
    w.close();
    w.processor.getDynamics().cannotMatch (Note::needsReferenceAudio, slot.hash, slot.region);
    w.open();
    w.panel()->refreshNow();
    CHECK (! w.panel()->isMatchReadoutANote());
    CHECK (w.panel()->getMatchReadout() != Panel::noteText (Note::needsReferenceAudio));

    // And one that comes while it is open goes away by itself, after a few seconds: the window's
    // own clock, which this test follows until it has.
    w.processor.getDynamics().cannotMatch (Note::needsReferenceAudio, slot.hash, slot.region);
    w.panel()->refreshNow();
    CHECK (w.panel()->isMatchReadoutANote());
    const auto shownAt = juce::Time::getMillisecondCounterHiRes();

    for (int tries = 0; tries < 500 && w.panel()->isMatchReadoutANote(); ++tries)
        pump (20);

    const auto shownFor = juce::Time::getMillisecondCounterHiRes() - shownAt;
    CHECK_MSG (! w.panel()->isMatchReadoutANote(), "the note is still there after " << shownFor << " ms");
    CHECK_MSG (shownFor > 3000.0 && shownFor < 6000.0, "the note was shown for " << shownFor << " ms");
    CHECK (w.panel()->getMatchReadout() != Panel::noteText (Note::needsReferenceAudio));
}

PROREF_TEST (aNoteIsShownForItsTimeAndNeverAgain)
{
    // The note under MATCH goes by the machine's count of milliseconds since it started, which
    // is back at nothing after 49.7 days. A note set just before that is shown for its 3.5 s
    // all the same, across the turn; and one that is over does not come back when the count
    // stands, later, where it stood while the note was shown. (A deadline kept as "now + 3.5 s"
    // does both wrong: the first is over before it is shown, the second is back for weeks.)
    static constexpr juce::uint32 shownFor = 3500;

    /** The count so many milliseconds after it stood at `start`, round the turn if need be. */
    const auto after = [] (juce::uint32 start, std::uint64_t milliseconds)
    {
        return static_cast<juce::uint32> ((static_cast<std::uint64_t> (start) + milliseconds) & 0xffffffffu);
    };

    static constexpr std::uint64_t wholeCount = 0x100000000u;       // once round the count: 49.7 days

    // Set two seconds before the turn.
    {
        const juce::uint32 set = 0xffffffffu - 1999u;
        CHECK (after (set, 2000) == 0u);

        ui::TimedNote note;
        CHECK (note.showing (set, shownFor).isEmpty());
        note.set ("DYNAMICS NEED 10 s OF MIX", set);
        CHECK (note.showing (set, shownFor) == "DYNAMICS NEED 10 s OF MIX");
        CHECK (note.showing (after (set, 1999), shownFor).isNotEmpty());        // the last millisecond before the turn
        CHECK (note.showing (after (set, 2000), shownFor).isNotEmpty());        // the count is at nothing
        CHECK (note.showing (after (set, 3499), shownFor).isNotEmpty());
        CHECK (note.showing (after (set, 3500), shownFor).isEmpty());
        CHECK (note.showing (after (set, 3533), shownFor).isEmpty());

        // Over is over: a round of the count later, at the very moments it was shown.
        CHECK (note.showing (after (set, wholeCount), shownFor).isEmpty());
        CHECK (note.showing (after (set, wholeCount + 1000), shownFor).isEmpty());
        CHECK (note.showing (after (set, wholeCount + 3499), shownFor).isEmpty());
    }

    // Set long before the turn, and over long before it: the count passing the turn sixteen
    // minutes later brings nothing back.
    {
        const juce::uint32 set = 4294000000u;
        ui::TimedNote note;
        note.set ("DYNAMICS NEED THE FILE", set);
        CHECK (note.showing (after (set, 3499), shownFor) == "DYNAMICS NEED THE FILE");
        CHECK (note.showing (after (set, 3501), shownFor).isEmpty());

        for (const auto later : { std::uint64_t { 967296 }, std::uint64_t { 967296 + 3594000 }, wholeCount - 1, wholeCount, wholeCount + 100 })
            CHECK_MSG (note.showing (after (set, later), shownFor).isEmpty(), later << " ms after it was set");
    }

    // Set anew, a note has its whole time again; cleared, it is gone at once.
    {
        ui::TimedNote note;
        note.set ("LOAD A REFERENCE FIRST", 1000u);
        CHECK (note.showing (4400u, shownFor).isNotEmpty());
        note.set ("PLAY YOUR MIX FIRST", 4400u);
        CHECK (note.showing (7899u, shownFor) == "PLAY YOUR MIX FIRST");
        note.clear();
        CHECK (note.showing (7899u, shownFor).isEmpty());
        note.set ("PLAY YOUR MIX FIRST", 8000u);
        CHECK (note.showing (11500u, shownFor).isEmpty());
    }
}

PROREF_TEST (windowTakesDroppedFilesAndSlotKeys)
{
    Window w;
    auto* panel = w.panel();
    using Status = reference::ReferenceLibrary::Status;

    const auto one = w.temp.file ("one.wav"), two = w.temp.file ("two.flac"), text = w.temp.file ("notes.txt");
    CHECK (files::write (one, noise (3.0, 1, 0.2), rate));
    CHECK (files::write (two, noise (3.0, 2, 0.2), rate));
    text.replaceWithText ("not audio");

    CHECK (panel->isInterestedInFileDrag ({ one.getFullPathName() }));
    CHECK (panel->isInterestedInFileDrag ({ text.getFullPathName(), two.getFullPathName() }));
    CHECK (! panel->isInterestedInFileDrag ({ text.getFullPathName() }));

    // Two files and something else: the first into the active slot, the second into the next.
    panel->filesDropped ({ one.getFullPathName(), text.getFullPathName(), two.getFullPathName() }, 10, 10);
    CHECK (w.processor.getReferences().waitUntilLoaded (30000));
    pump (50);

    auto& references = w.processor.getReferences();
    CHECK (references.getActive() == 0);
    CHECK (references.getSlot (0).file == one && references.getSlot (0).status == Status::ready);
    CHECK (references.getSlot (1).file == two && references.getSlot (1).status != Status::empty);
    CHECK (references.getSlot (2).status == Status::empty);
    CHECK (w.button (Panel::slotIdPrefix + juce::String (1))->getToggleState());

    // A slot's key, and the number keys, make it the active one.
    w.click (Panel::slotIdPrefix + juce::String (2));
    CHECK (references.getActive() == 1);
    CHECK (references.waitUntilLoaded (30000));
    pump (50);
    CHECK (w.button (Panel::slotIdPrefix + juce::String (2))->getToggleState());
    CHECK (! w.button (Panel::slotIdPrefix + juce::String (1))->getToggleState());
    CHECK (references.getSlot (1).status == Status::ready);

    CHECK (pressKey (w, '5'));
    CHECK (references.getActive() == 4);
    CHECK (pressKey (w, '1'));
    CHECK (references.getActive() == 0);
    CHECK (references.waitUntilLoaded (30000));
    pump (50);

    // One file dropped replaces what the active slot holds.
    panel->filesDropped ({ two.getFullPathName() }, 10, 10);
    CHECK (references.waitUntilLoaded (30000));
    pump (50);
    CHECK (references.getSlot (0).file == two && references.getActive() == 0);
}

PROREF_TEST (windowTellsTheHostWhenTheReferencesChange)
{
    // A reference dropped into a slot, another slot chosen, a region marked, LOUDEST, CLEAR:
    // each changes what the session saves and moves no parameter. The host is told of each, as
    // it is told of a match, so that a project that was given a reference is one it offers to
    // save. What the plug-in does with a reference by itself tells the host nothing: reading
    // the file, reading it again at another rate, measuring it, and a session restored.
    Window w;
    plugin::HostNotices notices (w.processor);
    auto* panel = w.panel();
    auto* wave = w.waveform();
    auto& references = w.processor.getReferences();
    using Status = reference::ReferenceLibrary::Status;
    CHECK (panel != nullptr && wave != nullptr);

    if (panel == nullptr || wave == nullptr)
        return;

    juce::MemoryBlock fresh;
    w.processor.getStateInformation (fresh);

    const auto one = w.temp.file ("one.wav"), two = w.temp.file ("two.wav"), text = w.temp.file ("notes.txt");
    CHECK (files::write (one, noise (30.0, 1, 0.2), rate));
    CHECK (files::write (two, noise (30.0, 2, 0.2), rate));
    text.replaceWithText ("not audio");

    // What the plug-in then does by itself: the file is read, and a third of a second after it
    // was last touched its dynamics are measured and kept with the slot. Asked until they are,
    // and until the window has the file too: the library says "ready" a moment before it sends
    // word of it, and until that word has come the waveform takes no mouse and no key. (Asked
    // for the library alone, a drag right after this was lost about one run in nine on a busy
    // machine.)
    const auto settled = [&references, wave]
    {
        const auto deadline = juce::Time::getMillisecondCounter() + 30000u;

        while (references.getSlot (references.getActive()).status == Status::loading
               || (references.getActiveAudio() != nullptr && (! references.getDynamicsTake().dynamics.valid || ! wave->hasAudio())))
        {
            if (juce::Time::getMillisecondCounter() > deadline)
                return false;

            juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
        }

        return plugin::deliverMessages();
    };

    // Nothing has happened yet, and something that is no audio file changes nothing.
    panel->filesDropped ({ text.getFullPathName() }, 10, 10);
    CHECK (settled());
    CHECK (notices.take() == 0);

    // A file dropped on the window: told, once. Reading and measuring it: not.
    panel->filesDropped ({ one.getFullPathName() }, 10, 10);
    CHECK (notices.take() == 1);
    CHECK (settled());
    CHECK (references.getSlot (0).status == Status::ready && references.getDynamicsTake().dynamics.valid);
    CHECK (notices.take() == 0);

    // Two at once are one thing the user did.
    panel->filesDropped ({ one.getFullPathName(), two.getFullPathName() }, 10, 10);
    CHECK (notices.take() == 1);
    CHECK (settled());
    CHECK (references.getSlot (1).status != Status::empty && references.getActive() == 0);
    CHECK (notices.take() == 0);

    // Another slot, by its key and by its number: told. The slot that is the active one already: not.
    w.click (Panel::slotIdPrefix + juce::String (2));
    CHECK (references.getActive() == 1);
    CHECK (notices.take() == 1);
    w.click (Panel::slotIdPrefix + juce::String (2));
    CHECK (notices.take() == 0);
    CHECK (pressKey (w, '1'));
    CHECK (references.getActive() == 0);
    CHECK (notices.take() == 1);
    CHECK (pressKey (w, '1'));
    CHECK (notices.take() == 0);
    CHECK (settled());
    CHECK (notices.take() == 0);

    // A region marked on the waveform, moved with the keys, and LOUDEST.
    drag (*wave, wave->xOfTime (5.0), wave->xOfTime (20.0));
    CHECK_NEAR (w.region().start, 5.0, 0.2);
    CHECK (notices.take() >= 1);
    CHECK (wave->keyPressed (juce::KeyPress (juce::KeyPress::rightKey)));
    pump (30);
    CHECK_NEAR (w.region().start, 6.0, 0.2);
    CHECK (notices.take() == 1);
    CHECK (wave->keyPressed (juce::KeyPress (juce::KeyPress::homeKey)));
    pump (30);
    CHECK (notices.take() == 1);
    w.click (Panel::findLoudestId);
    CHECK_NEAR (w.region().end - w.region().start, 20.0, 0.3);
    CHECK (notices.take() == 1);
    CHECK (settled());
    CHECK (notices.take() == 0);

    // The same asked for again changes nothing, and nothing is told: LOUDEST pressed once more
    // finds the same twenty seconds, Home with the whole file chosen already leaves it so, and
    // a step to the left has nowhere to go. What the session saves is the same, byte for byte.
    const auto savedNow = [&w]
    {
        juce::MemoryBlock state;
        w.processor.getStateInformation (state);
        return state;
    };

    const auto asFound = savedNow();
    const auto found = w.region();
    w.click (Panel::findLoudestId);
    CHECK (w.region() == found);
    CHECK_MSG (notices.take() == 0, "LOUDEST pressed again told the host that the session had changed");
    CHECK (savedNow() == asFound);

    CHECK (wave->keyPressed (juce::KeyPress (juce::KeyPress::homeKey)));
    pump (30);
    const auto atStart = w.region();
    const auto asMoved = savedNow();
    CHECK (! (atStart == found));
    CHECK (notices.take() == 1);

    for (const auto key : { juce::KeyPress::homeKey, juce::KeyPress::leftKey })
    {
        wave->keyPressed (juce::KeyPress (key));
        pump (30);
        CHECK (w.region() == atStart);
        CHECK_MSG (notices.take() == 0, "a key that left the region where it was told the host that the session had changed");
        CHECK (savedNow() == asMoved);
    }

    CHECK (settled());
    CHECK (notices.take() == 0);

    // The host prepares for another rate, and the file is read again: nothing of the session
    // has changed.
    const auto before = w.processor.getReferences().getSlot (0).region;
    w.processor.prepareToPlay (44100.0, 512);
    CHECK (references.waitUntilLoaded (30000));
    w.processor.prepareToPlay (rate, 512);
    CHECK (references.waitUntilLoaded (30000));
    CHECK (settled());
    CHECK (reference::sameRegion (w.processor.getReferences().getSlot (0).region, before));
    CHECK (notices.take() == 0);

    // The host restores the session as it is, and as it was before there was a reference.
    juce::MemoryBlock withReferences;
    w.processor.getStateInformation (withReferences);

    for (const auto* state : { &withReferences, &fresh, &withReferences })
    {
        w.processor.setStateInformation (state->getData(), static_cast<int> (state->getSize()));
        CHECK (references.waitUntilLoaded (30000));
        CHECK (settled());
        pump (50);
        CHECK ((references.getSlot (0).status != Status::empty) == (state == &withReferences));
        CHECK_MSG (notices.stateChanges.load() == 0, "a restore told the host " << notices.stateChanges.load() << " times that the session had changed");
    }

    // CLEAR: told. With nothing in the slot its key is grey, and the waveform ignores the mouse.
    w.click (Panel::clearId);
    CHECK (references.getSlot (0).status == Status::empty);
    CHECK (notices.take() == 1);
    w.click (Panel::clearId);
    w.click (Panel::findLoudestId);
    drag (*wave, 100.0f, 300.0f);
    CHECK (settled());
    CHECK (notices.take() == 0);

    CHECK (notices.fromOtherThreads.load() == 0);
}

PROREF_TEST (windowOpensAndClosesWhileAudioRuns)
{
    // The window comes and goes while the plug-in works: the measuring for it starts and stops,
    // and nothing is left pointing at a window that has gone.
    Window w;
    w.load (0, "song.wav", noise (5.0, 3, 0.25));

    for (int i = 0; i < 4; ++i)
    {
        w.play (noise (0.5, 10, 0.2));
        w.close();
        w.play (noise (0.5, 11, 0.2));
        w.processor.getReferences().setRegion (0, { 1.0, 3.0 + i * 0.25 });
        pump (20);
        w.open();
        CHECK (w.waveform() != nullptr);

        if (w.waveform() != nullptr)
            CHECK_NEAR (w.waveform()->getShownRegion().end, 3.0 + i * 0.25, 0.01);
    }
}

//==============================================================================
// The stereo match in the window: MATCH's own row, the Stereo cell and its bars, what the read-out
// and the tooltip say of a match, and the meters' WIDTH and CORRELATION rows.

PROREF_TEST (matchRowAndStereoCellAreWhereTheyBelong)
{
    Window w;
    auto* match = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchId));
    auto* clear = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchClearId));
    auto* slotClear = dynamic_cast<ui::KeyButton*> (w.get (Panel::clearId));
    auto* knob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::stereoId));
    auto* key = dynamic_cast<ui::KeyButton*> (w.get (Panel::stereoOnId));
    auto* dynamicsKnob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::dynamicsId));
    auto* dynamicsKey = dynamic_cast<ui::KeyButton*> (w.get (Panel::dynamicsOnId));
    auto* toneKnob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::toneId));
    auto* toneKey = dynamic_cast<ui::KeyButton*> (w.get (Panel::toneOnId));
    auto* listenA = w.get (Panel::listenAId);
    auto* bars = w.sideBars();
    auto* gainBars = w.bars();

    const auto allThere = match != nullptr && clear != nullptr && slotClear != nullptr && knob != nullptr && key != nullptr
                       && dynamicsKnob != nullptr && dynamicsKey != nullptr && toneKnob != nullptr && toneKey != nullptr && listenA != nullptr
                       && bars != nullptr && gainBars != nullptr && w.analyzer() != nullptr && w.waveform() != nullptr;
    CHECK (allThere);

    if (! allThere)
        return;

    // MATCH, CLEAR MATCH and the read-out: a row of their own between the top row and the
    // analyzer, which begins 44 px lower than it did and ends where it ended.
    const auto readout = Panel::getMatchReadoutBounds();
    CHECK_MSG (match->getKeyBounds() == juce::Rectangle<int> (28, 66, 132, 32), match->getKeyBounds().toString());
    CHECK_MSG (clear->getKeyBounds() == juce::Rectangle<int> (172, 66, 138, 32), clear->getKeyBounds().toString());
    CHECK_MSG (readout == juce::Rectangle<int> (322, 66, 498, 32), readout.toString());
    CHECK_MSG (w.analyzer()->getBounds() == juce::Rectangle<int> (28, 110, 792, 220), w.analyzer()->getBounds().toString());

    // The row begins where the analyzer under it begins and ends where it ends, which is where
    // the waveform and the slot's CLEAR key end.
    CHECK (match->getKeyBounds().getX() == w.analyzer()->getX());
    CHECK (readout.getRight() == w.analyzer()->getRight() && readout.getRight() == w.waveform()->getRight());
    CHECK (readout.getRight() == slotClear->getKeyBounds().getRight());

    // Twelve pixels between the A/B switch over it and the row, and twelve between the row and
    // the analyzer.
    if (auto* abSwitch = listenA->getParentComponent())
    {
        CHECK_MSG (readout.getY() - abSwitch->getBottom() == 12, "the A/B switch ends at " << abSwitch->getBottom() << ", the row begins at " << readout.getY());
        CHECK (abSwitch->getX() == match->getKeyBounds().getX());
    }

    CHECK (w.analyzer()->getY() - readout.getBottom() == 12);

    // The Stereo cell is laid out as the Dynamics cell is, 158 px further right.
    CHECK_MSG (knob->getBounds() == juce::Rectangle<int> (344, 514, 108, 134), knob->getBounds().toString());
    CHECK_MSG (key->getKeyBounds() == juce::Rectangle<int> (452, 524, 52, 32), key->getKeyBounds().toString());
    CHECK_MSG (bars->getGlassBounds() == juce::Rectangle<int> (452, 566, 52, 54), bars->getGlassBounds().toString());
    CHECK (knob->getBounds() == dynamicsKnob->getBounds().translated (158, 0));
    CHECK (key->getKeyBounds() == dynamicsKey->getKeyBounds().translated (158, 0));
    CHECK (bars->getGlassBounds() == gainBars->getGlassBounds().translated (158, 0));

    // And the Dynamics cell as the Tone cell is, as far as the two hold the same things. (The
    // lines between the cells and the free room after them: stripHasFiveCellsAndFinishIsEmptyRoom.)
    CHECK (dynamicsKnob->getBounds() == toneKnob->getBounds().translated (158, 0));
    CHECK (dynamicsKey->getKeyBounds() == toneKey->getKeyBounds().translated (158, 0));
}

PROREF_TEST (stripHasFiveCellsAndFinishIsEmptyRoom)
{
    // The strip along the foot: a cell for each module, five at a pitch of 158 px from x 28, which
    // is the whole of the main column (28 + 5 x 158 + 2 = 820). Four of them have their module; the
    // fifth is room, and nothing is painted there.
    Window w;

    struct Cell { const char* knob; const char* key; const char* under; };
    static constexpr std::array<Cell, 4> cells { { { Panel::toneId, Panel::toneOnId, Panel::toneSmoothId },
                                                   { Panel::dynamicsId, Panel::dynamicsOnId, Panel::dynamicsGainId },
                                                   { Panel::stereoId, Panel::stereoOnId, Panel::stereoGainId },
                                                   { Panel::phaseId, Panel::phaseOnId, Panel::phaseLossId } } };

    std::vector<juce::Rectangle<int>> column, valueBoxes;

    for (size_t c = 0; c < cells.size(); ++c)
    {
        auto* knob = dynamic_cast<ui::KnobSlider*> (w.get (cells[c].knob));
        auto* key = dynamic_cast<ui::KeyButton*> (w.get (cells[c].key));
        auto* under = w.get (cells[c].under);
        CHECK (knob != nullptr && key != nullptr && under != nullptr);

        if (knob == nullptr || key == nullptr || under == nullptr)
            return;

        // (A knob's component is 112 px wide by itself and 108 here: it ends where the key begins.)
        const auto x = 28 + 158 * static_cast<int> (c);
        const auto below = under->getBounds().reduced (ember::keyMargin);
        CHECK_MSG (knob->getBounds() == juce::Rectangle<int> (x, 514, 108, 134), cells[c].knob << ": " << knob->getBounds().toString());
        CHECK (knob->getRingCentre() + knob->getPosition().toFloat() == juce::Point<float> (static_cast<float> (x + 56), 570.0f));
        CHECK_MSG (key->getKeyBounds() == juce::Rectangle<int> (x + 108, 524, 52, 32), cells[c].key << ": " << key->getKeyBounds().toString());

        // Under the key: Smooth's key, or the bars' glass. All three columns end at one height.
        CHECK_MSG (below == (c == 0 ? juce::Rectangle<int> (x + 108, 588, 52, 32) : juce::Rectangle<int> (x + 108, 566, 52, 54)),
                   cells[c].under << ": " << below.toString());

        column.push_back (key->getKeyBounds());
        column.push_back (below);
        valueBoxes.push_back (knob->getValueBoxBounds() + knob->getPosition());

        CHECK (knob->getValueBoxBounds().getRight() == knob->getWidth());

        // A click goes to what is seen there, up to the corners, although a knob's component ends
        // at its key and begins under the glass before it. On the line after the cell it goes to
        // nothing.
        const auto at = [&w] (int px, int py) { return w.panel()->getComponentAt (px, py); };
        CHECK (at (x + 56 - 34, 570) == knob && at (x + 56 + 34, 570) == knob);
        CHECK (dynamic_cast<ui::ValueBox*> (at (x + 4, 626)) != nullptr && at (x + 4, 626)->getParentComponent() == knob);
        CHECK (dynamic_cast<ui::ValueBox*> (at (x + 107, 645)) != nullptr && at (x + 107, 645)->getParentComponent() == knob);
        CHECK (at (x + 108, 524) == key && at (x + 159, 555) == key);
        CHECK_MSG (at (x + 108, below.getY()) == under && at (x + 159, 619) == under, "a click on " << cells[c].under << " goes elsewhere");
        CHECK (at (x + 170, 572) == w.panel());
    }

    // Nothing of a knob is lost with its last 4 px: a whole one, its ring lit to the end, paints
    // nothing there.
    {
        ui::KnobSlider whole (ui::KnobSize::small, "DYNAMICS");
        whole.setLookAndFeel (&w.get (Panel::toneId)->getLookAndFeel());
        whole.setValue (whole.getMaximum());
        CHECK (whole.getWidth() == 112);
        const auto drawn = picture (whole);
        auto lost = 0, kept = 0;

        for (int y = 0; y < drawn.getHeight(); ++y)
            for (int x = 0; x < drawn.getWidth(); ++x)
                (x >= 108 ? lost : kept) += drawn.getPixelAt (x, y).getAlpha() > 0 ? 1 : 0;

        CHECK_MSG (lost == 0 && kept > 1000, lost << " pixels of a knob are in its last 4 columns, " << kept << " in the others");
        whole.setLookAndFeel (nullptr);
    }

    // No key and no glass within 4 px of a value.
    for (const auto& box : valueBoxes)
        for (const auto& part : column)
            CHECK_MSG (! part.intersects (box.expanded (4)), part.toString() << " is at the value " << box.toString());

    // The word over Smooth's key, dimmed with the key until there is a match. (Between Tone's two
    // keys nothing else is painted.) What the panel is asked to draw again is kept from here on.
    struct Asked final : public juce::CachedComponentImage
    {
        explicit Asked (juce::Component& c) : panel (c) {}

        void paint (juce::Graphics&) override {}
        bool invalidateAll() override                                 { areas.add (panel.getLocalBounds()); return false; }
        bool invalidate (const juce::Rectangle<int>& area) override   { areas.add (area); return false; }
        void releaseResources() override {}

        juce::Component& panel;
        juce::RectangleList<int> areas;
    };

    const auto word = [&w]
    {
        const auto image = picture (*w.panel());
        std::pair<juce::Rectangle<int>, int> found;      // where it is, and all its light

        for (int y = 562; y < 582; ++y)
            for (int x = 136; x < 188; ++x)
                if (const auto alpha = static_cast<int> (image.getPixelAt (x, y).getAlpha()); alpha > 0)
                {
                    const juce::Rectangle<int> pixel (x, y, 1, 1);
                    found.first = found.second == 0 ? pixel : found.first.getUnion (pixel);
                    found.second += alpha;
                }

        return found;
    };

    const auto dimmed = word();
    auto* asked = new Asked (*w.panel());
    w.panel()->setCachedComponentImage (asked);         // the panel owns it
    asked->areas.clear();                               // (which asks for all of the panel)

    // Every ring lit to its end, as bright and as wide as a knob ever draws.
    const auto& m = dynamicMaterial();
    w.load (0, "master.wav", m.reference);
    w.play (part (m.mine, 0.0, 12.0));
    w.match();
    CHECK (w.processor.getTone().getView().matched && w.processor.getDynamics().getView().matched);

    // SMOOTH in its place, 41 px wide and centred on x 162, y 577; bright now, and asked for.
    {
        const auto bright = word();
        const auto box = bright.first.toFloat();
        CHECK_MSG (std::abs (box.getCentreX() - 162.0f) <= 1.5f && std::abs (box.getCentreY() - 577.0f) <= 1.5f && box.getWidth() < 46.0f,
                   "SMOOTH is in " << bright.first.toString());
        CHECK_MSG (asked->areas.containsRectangle (bright.first), "SMOOTH is not drawn again when there is a match");
        CHECK_NEAR (static_cast<double> (dimmed.second) / std::max (1, bright.second), 0.55, 0.05);
        w.panel()->setCachedComponentImage (nullptr);
    }

    for (const auto* amount : { params::id::toneAmount, params::id::dynamicsAmount, params::id::stereoAmount, params::id::phaseAmount })
        w.set (amount, 100.0f);

    // A line after each of the first four cells, one pixel wide, as high as the keys and what is
    // under them.
    const auto image = picture (*w.panel());
    const auto line = image.getPixelAt (198, 572);
    CHECK (line.getAlpha() > 0);

    for (const auto x : { 198, 356, 514, 672 })
    {
        for (const auto y : { 524, 572, 619 })
            CHECK_MSG (image.getPixelAt (x, y) == line, "the line at " << x << ", " << y << " is " << image.getPixelAt (x, y).toString());

        CHECK_MSG (image.getPixelAt (x, 523).getAlpha() == 0 && image.getPixelAt (x, 620).getAlpha() == 0, "the line at " << x << " is longer than its cell");

        // Clear of the key's shadow on its left and of the ring's light on its right.
        auto beside = 0;

        for (int y = 524; y < 620; ++y)
            for (int off = 1; off <= 4; ++off)
                beside += (image.getPixelAt (x - off, y).getAlpha() > 0 ? 1 : 0) + (image.getPixelAt (x + off, y).getAlpha() > 0 ? 1 : 0);

        CHECK_MSG (beside == 0, beside << " pixels are painted within 4 px of the line at " << x);
    }

    // The free room. (From y 520 down: the keys of the row over the strip throw their shadow as
    // far as that.)
    const auto paintedIn = [&image] (int from, int to)
    {
        auto painted = 0;

        for (int y = 520; y < 648; ++y)
            for (int x = from; x < to; ++x)
                painted += image.getPixelAt (x, y).getAlpha() > 0 ? 1 : 0;

        return painted;
    };

    CHECK_MSG (paintedIn (675, 820) == 0, paintedIn (675, 820) << " pixels are painted in the fifth cell, which has no module");
    CHECK (paintedIn (28, 197) > 1000 && paintedIn (515, 672) > 1000);
}

PROREF_TEST (smoothKeyStepsThroughTheFive)
{
    Window w;
    auto* key = dynamic_cast<ui::KeyButton*> (w.get (Panel::toneSmoothId));
    CHECK (key != nullptr);

    if (key == nullptr)
        return;

    // What the host is told of the parameter.
    struct Told final : public juce::AudioProcessorParameter::Listener
    {
        void parameterValueChanged (int, float) override            { ++values; }
        void parameterGestureChanged (int, bool starting) override  { ++(starting ? begun : ended); }

        int values = 0, begun = 0, ended = 0;
    };

    auto* parameter = w.processor.getState().getParameter (params::id::toneSmooth);
    CHECK (parameter != nullptr);
    Told told;
    parameter->addListener (&told);

    // The key as one with this caption on it draws. (It has no lamp and is no switch: it is
    // never the pressed-in key that is on.)
    ui::Skin skin;
    skin.setTheme (w.editor->getTheme());

    // The tooltip says what the choice does, which all five there are, and how to go back.
    static constexpr std::array<const char*, 5> wide { "a twelfth of an octave wide: every detail.", "a sixth of an octave wide.",
                                                       "a third of an octave wide: its tone, not its notes.", "half an octave wide.",
                                                       "an octave wide: only its broad balance." };

    const auto shows = [&w, &skin, key] (int choice)
    {
        const auto octaves = params::smoothChoices()[choice].upToFirstOccurrenceOf (" ", false, false);
        ui::KeyButton other (skin, octaves);
        other.setBounds (key->getBounds());

        // (A key that was clicked is down for a tenth of a second, and until it has been drawn so.)
        for (int tries = 0; tries < 300 && key->isDown(); ++tries)
        {
            picture (*key);
            pump (10);
        }

        const auto drawn = pixelsThatDiffer (picture (*key), picture (other)) == 0;
        const auto named = key->getTitle() == "Smoothing: " + octaves + " octave";
        const auto helped = key->getHelpText() == key->getTooltip();
        const auto said = key->getTooltip() == juce::String ("Follow the reference in bands ") + wide[static_cast<size_t> (choice)]
                                               + " Click for the next of 1/12, 1/6, 1/3, 1/2 and 1 octave; Shift-click for the one before.";
        CHECK_MSG (said, "at " << octaves << " the tooltip is: " << key->getTooltip());
        CHECK_MSG (drawn, "at " << octaves << " the key draws something else");
        CHECK_MSG (named, "at " << octaves << " the key is called " << key->getTitle());
        return drawn && named && helped && said && juce::roundToInt (w.value (params::id::toneSmooth)) == choice;
    };

    // A third of an octave as a session opens. Each click is the next wider, and after the widest
    // comes the narrowest: five clicks are once round.
    CHECK (shows (2));

    for (const auto next : { 3, 4, 0, 1, 2 })
    {
        const auto before = told.values;
        told.begun = told.ended = 0;
        w.click (Panel::toneSmoothId);
        CHECK_MSG (shows (next), "after a click the parameter is at " << w.value (params::id::toneSmooth) << ", not at " << next);
        CHECK_MSG (told.values == before + 1 && told.begun == 1 && told.ended == 1,
                   "one click: " << told.values - before << " values, " << told.begun << " gestures begun, " << told.ended << " ended");
        CHECK (! key->getToggleState());
    }

    // With Shift held: the one before, and before the narrowest the widest.
    const auto held = juce::ModifierKeys::currentModifiers;

    for (const auto before : { 1, 0, 4, 3 })
    {
        juce::ModifierKeys::currentModifiers = held.withFlags (juce::ModifierKeys::shiftModifier);
        w.click (Panel::toneSmoothId);
        juce::ModifierKeys::currentModifiers = held;
        CHECK_MSG (shows (before), "after a Shift-click the parameter is at " << w.value (params::id::toneSmooth) << ", not at " << before);
    }

    // Set from outside, by the host's automation or a session: the key follows, and a click goes
    // on from there.
    w.set (params::id::toneSmooth, 0.0f);
    CHECK (shows (0));
    w.set (params::id::toneSmooth, 4.0f);
    CHECK (shows (4));
    w.click (Panel::toneSmoothId);
    CHECK (shows (0));

    // With the keyboard's focus on it, Return is a click. Space is left alone, as on every key of
    // the window: hosts start and stop with it.
    auto& component = static_cast<juce::Component&> (*key);
    CHECK (component.keyPressed (juce::KeyPress (juce::KeyPress::returnKey)));
    pump (30);
    CHECK (shows (1));
    CHECK (! component.keyPressed (juce::KeyPress (juce::KeyPress::spaceKey, juce::ModifierKeys(), ' ')));
    pump (30);
    CHECK (shows (1));

    // A window opened on another setting shows it.
    parameter->removeListener (&told);
    w.close();
    w.open();
    CHECK (w.get (Panel::toneSmoothId) != nullptr && w.get (Panel::toneSmoothId)->getTitle() == "Smoothing: 1/6 octave");
}

PROREF_TEST (stereoControlsUseTheSharedSkin)
{
    // The stereo match's controls are the skin's own knob and key, the very ones the dynamics
    // have: nothing is drawn for this module alone but its four bars.
    Window w;
    auto* knob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::stereoId));
    auto* otherKnob = dynamic_cast<ui::KnobSlider*> (w.get (Panel::dynamicsId));
    auto* key = dynamic_cast<ui::KeyButton*> (w.get (Panel::stereoOnId));
    auto* otherKey = dynamic_cast<ui::KeyButton*> (w.get (Panel::dynamicsOnId));
    auto* bars = w.sideBars();
    CHECK (knob != nullptr && otherKnob != nullptr && key != nullptr && otherKey != nullptr && bars != nullptr);

    if (knob == nullptr || otherKnob == nullptr || key == nullptr || otherKey == nullptr || bars == nullptr)
        return;

    CHECK (knob->getKnobSize() == ui::KnobSize::small && knob->getCaption() == "STEREO");
    CHECK (knob->getTitle() == "Stereo amount" && key->getTitle() == "Stereo on" && bars->getTitle() == "Side gain per band");
    CHECK (knob->getTooltip() == "How much of the reference's width per band your mix is given. At 50 % every band's side gain is half of the full match, "
                                 "in dB. Your mix in mono does not change.");
    CHECK (key->getTooltip() == "Switch the stereo match on or off.");
    CHECK (bars->getTooltip() == "What the stereo match gives each band's side. Low band on the left; up is wider, down is narrower.");
    CHECK (bars->getTooltip() == ui::SideGainView::plainTooltip());

    // The bars' glass stands under its key, exactly as wide. Only the glass takes the mouse, and
    // it lies clear of the knob and of the key: neither is drawn again when the bars are.
    CHECK (bars->getGlassBounds().getX() == key->getKeyBounds().getX() && bars->getGlassBounds().getWidth() == key->getKeyBounds().getWidth());
    CHECK (bars->hitTest (ember::keyMargin + 2, ember::keyMargin + 2));
    CHECK (! bars->hitTest (ember::keyMargin - 2, bars->getHeight() / 2));
    CHECK (! bars->hitTest (bars->getWidth() / 2, ember::keyMargin - 2));
    CHECK_MSG (! bars->getGlassBounds().intersects (knob->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the knob " << knob->getBounds().toString());
    CHECK_MSG (! bars->getGlassBounds().intersects (key->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the key " << key->getBounds().toString());

    // The bars' part of it ends where the next cell begins, 158 px after this one.
    CHECK_MSG (bars->getBarsBounds().getRight() <= knob->getX() + 158, "the bars " << bars->getBarsBounds().toString() << ", the knob " << knob->getBounds().toString());

    // How many pixels of the two keys differ, and of the two knobs above their captions.
    const auto rows = juce::roundToInt (knob->getCaptionCentreY()) - 12;
    CHECK (rows > 60);
    const auto keys = [key, otherKey] { return pixelsThatDiffer (picture (*key), picture (*otherKey)); };
    const auto knobs = [knob, otherKnob, rows] { return pixelsThatDiffer (picture (*knob), picture (*otherKnob), rows); };

    // Both dimmed: nothing is matched as a session opens. The key is the Dynamics key to the
    // pixel, on and off, and the knob is the Dynamics knob at the same value.
    w.set (params::id::stereoOn, 1.0f);
    w.set (params::id::dynamicsOn, 1.0f);
    w.set (params::id::stereoAmount, 50.0f);
    w.set (params::id::dynamicsAmount, 50.0f);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (otherKnob->getAlpha(), 0.45, 0.001);
    CHECK_MSG (keys() == 0, keys() << " pixels of the two keys differ, both on and dimmed");
    CHECK_MSG (knobs() == 0, knobs() << " pixels of the two knobs differ, both dimmed");
    const auto dimmedAndOn = picture (*key);

    w.set (params::id::stereoOn, 0.0f);
    w.set (params::id::dynamicsOn, 0.0f);
    CHECK_MSG (keys() == 0, keys() << " pixels of the two keys differ, both off and dimmed");
    const auto dimmedAndOff = picture (*key);
    CHECK (pixelsThatDiffer (dimmedAndOn, dimmedAndOff) > 0);

    // Turned, the knob is another picture: the comparison is of knobs that draw their value.
    w.set (params::id::stereoAmount, 90.0f);
    CHECK (knobs() > 0);
    w.set (params::id::dynamicsAmount, 90.0f);
    CHECK (knobs() == 0);

    // Both lit: a match with dynamics and a stereo half in it. The same again. (A key that is
    // on is drawn the same with a match behind it or without: it is the key that is off that
    // shows there is nothing to switch on, further down.)
    matchStereo (w);
    w.set (params::id::dynamicsOn, 1.0f);
    w.set (params::id::dynamicsAmount, 100.0f);
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (otherKnob->getAlpha(), 1.0, 0.001);
    CHECK_MSG (keys() == 0, keys() << " pixels of the two keys differ, both on and lit");
    CHECK_MSG (knobs() == 0, knobs() << " pixels of the two knobs differ, both lit");
    CHECK (pixelsThatDiffer (picture (*key), dimmedAndOn) == 0);

    w.set (params::id::stereoOn, 0.0f);
    w.set (params::id::dynamicsOn, 0.0f);
    w.set (params::id::stereoAmount, 25.0f);
    w.set (params::id::dynamicsAmount, 25.0f);
    CHECK_MSG (keys() == 0, keys() << " pixels of the two keys differ, both off with a match behind them");
    CHECK_MSG (knobs() == 0, knobs() << " pixels of the two knobs differ at 25 %");
    CHECK (pixelsThatDiffer (picture (*key), dimmedAndOff) > 0);
}

PROREF_TEST (stereoControlsAreDimmedUntilAMatch)
{
    Window w;
    auto* knob = w.get (Panel::stereoId);
    auto* dynamicsKnob = w.get (Panel::dynamicsId);
    auto* key = w.button (Panel::stereoOnId);
    auto* clear = w.button (Panel::matchClearId);
    auto* bars = w.sideBars();
    CHECK (knob != nullptr && dynamicsKnob != nullptr && key != nullptr && clear != nullptr && bars != nullptr);

    if (knob == nullptr || dynamicsKnob == nullptr || key == nullptr || clear == nullptr || bars == nullptr)
        return;

    const auto view = [&w] { return w.processor.getDynamics().getView(); };

    /** The key as it draws while it is off, which is when a key shows that it is dimmed. */
    const auto keyWhenOff = [&w, key]
    {
        w.set (params::id::stereoOn, 0.0f);
        const auto image = picture (*key);
        w.set (params::id::stereoOn, 1.0f);
        return image;
    };

    // As a session opens there is no stereo match to scale: the knob and the bars are dimmed as
    // the Dynamics' are, the key is the dimmed key, and CLEAR MATCH has nothing to clear.
    w.set (params::id::stereoOn, 1.0f);
    w.set (params::id::stereoAmount, 100.0f);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (! bars->isMatched() && ! clear->isEnabled());
    const auto dimmedKey = keyWhenOff();

    // Eight seconds of my mix: enough for the EQ, and not for the dynamics and the stereo match
    // that come with them. The cell stays dimmed, and CLEAR MATCH has the EQ to clear.
    const auto& m = stereoMaterial();
    w.load (0, "wide.wav", m.reference);
    w.play (part (m.mine, 0.0, 8.0));
    w.match();
    CHECK (w.processor.getTone().getView().matched && ! view().matched && ! view().stereo.matched);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (pixelsThatDiffer (keyWhenOff(), dimmedKey) == 0);
    CHECK (clear->isEnabled());

    // Not matched: nothing is lit, whatever plays.
    w.play (part (m.mine, 8.0, 2.0));
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // Enough of it: MATCH is pressed, and until the answer is there the cell stays dimmed.
    w.play (part (m.mine, 10.0, 8.0));
    w.processor.getDynamics().shutdown();        // the solver's thread: the answer comes when this test asks for it
    w.click (Panel::matchId);
    CHECK (view().solving && ! view().stereo.matched);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);

    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (view().matched && view().stereo.matched);
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (bars->getAlpha(), 1.0, 0.001);
    CHECK (bars->isMatched() && clear->isEnabled());
    CHECK (pixelsThatDiffer (keyWhenOff(), dimmedKey) > 0);

    // And with my mix playing through it, its bars are lit.
    w.playAndLook (part (m.mine, 0.0, 0.5));
    CHECK (largest (bars->getShownGains()) > 1.0f);

    // A match whose stereo half gives every band nothing (my mix was next to mono): the
    // dynamics are lit, the Stereo cell is not, and no bar is.
    const auto kept = w.processor.getDynamics().getData();
    CHECK (kept.valid && kept.stereo.valid && kept.stereo.atWork());
    giveStereo (w, stereoAnswer (FourBands {}, dsp::StereoNote::mixIsMono));
    CHECK (view().matched && ! view().stereo.matched);
    CHECK_NEAR (dynamicsKnob->getAlpha(), 1.0, 0.001);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (! bars->isMatched() && clear->isEnabled());
    CHECK (pixelsThatDiffer (keyWhenOff(), dimmedKey) == 0);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // The answer it had, back: lit again.
    w.processor.getDynamics().setData (kept);
    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK (bars->isMatched());

    // CLEAR MATCH clears the stereo match with the rest: the cell is dimmed, its key is the
    // dimmed key, CLEAR MATCH has nothing left to clear, and no band's side is given anything.
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! w.processor.getTone().getView().matched && ! view().matched && ! view().stereo.matched);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (bars->getAlpha(), 0.45, 0.001);
    CHECK (! bars->isMatched() && ! clear->isEnabled());
    CHECK (pixelsThatDiffer (keyWhenOff(), dimmedKey) == 0);

    w.playAndLook (part (m.mine, 0.0, 0.25));
    CHECK_NEAR (largest (w.processor.getBands().getSideGainsDb()), 0.0, 1.0e-6);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // A stereo match and its dynamics with no EQ beside them (as a session can hold): the cell
    // wakes, and CLEAR MATCH clears it.
    w.processor.getDynamics().setData (kept);
    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (view().stereo.matched && ! w.processor.getTone().getView().matched);
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    CHECK (clear->isEnabled());

    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! view().matched && ! view().stereo.matched);
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK (! clear->isEnabled());

    // The window opened on a plug-in that has a stereo match shows it at once.
    w.processor.getDynamics().setData (kept);
    w.processor.getDynamics().update();
    w.close();
    w.open();
    CHECK (w.get (Panel::stereoId) != nullptr && w.sideBars() != nullptr);

    if (w.get (Panel::stereoId) != nullptr && w.sideBars() != nullptr)
    {
        CHECK_NEAR (w.get (Panel::stereoId)->getAlpha(), 1.0, 0.001);
        CHECK (w.sideBars()->isMatched());
    }
}

PROREF_TEST (sideGainBarsFollowTheEngine)
{
    Window w;
    auto* bars = w.sideBars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    matchStereo (w);
    const auto& m = stereoMaterial();
    const auto answer = w.processor.getDynamics().getView().stereo.bands[0];        // Mastering plays the linear-phase split's
    const auto sides = [&w] { return w.processor.getBands().getSideGainsDb(); };

    // My mix plays with the knob at 100 %: the engine gives each band's side what the match
    // answered, and each bar is what the engine gives. Exactly: a side gain stands still while
    // the music plays, and a bar has no fall to be behind by.
    w.playAndLook (part (m.mine, 0.0, 1.0));
    auto engine = sides();

    for (size_t b = 0; b < engine.size(); ++b)
        CHECK_MSG (std::abs (engine[b] - answer[b].sideDb) <= 0.001f, "band " << b + 1 << ": the engine gives " << engine[b] << " dB, the answer was " << answer[b].sideDb << " dB");

    CHECK (bars->getShownGains() == engine);
    CHECK_MSG (largest (engine) > 3.0f, "the largest side gain is " << largest (engine) << " dB: nothing to see");
    std::printf ("    the answer: %+.2f %+.2f %+.2f %+.2f dB; the bars: %+.2f %+.2f %+.2f %+.2f dB\n",
                 static_cast<double> (answer[0].sideDb), static_cast<double> (answer[1].sideDb), static_cast<double> (answer[2].sideDb), static_cast<double> (answer[3].sideDb),
                 static_cast<double> (bars->getShownGains()[0]), static_cast<double> (bars->getShownGains()[1]),
                 static_cast<double> (bars->getShownGains()[2]), static_cast<double> (bars->getShownGains()[3]));

    // The high band was asked for more width than is mono-safe, and held: its bar has a cap.
    CHECK (answer[3].reason == Reason::ceiling);
    CHECK (bars->getShownHeld() == Held ({ false, false, false, true }));

    /** Where the cap of a bar that goes up belongs, in the view. The glass lies 6 px inside the
        view and the tracks 6 px inside the glass; a track is 7 px wide and the next begins 11 px
        on. The middle line is 27 px down the glass, and 12 dB are the 21 px from it to a
        track's end. The cap is 2 px high, with one pixel between it and the row its bar ends in.
    */
    const auto capOver = [] (int band, float gainDb)
    {
        static constexpr int glassAt = 6, tracksAt = 6, pitch = 11, trackWidth = 7, capHeight = 2;
        static constexpr float middle = 27.0f, reach = 21.0f, fullScaleDb = 12.0f;
        const auto barEnd = static_cast<int> (std::floor (middle - gainDb / fullScaleDb * reach));
        return juce::Rectangle<int> (glassAt + tracksAt + band * pitch, glassAt + barEnd - 1 - capHeight, trackWidth, capHeight);
    };

    /** How many pixels of an area of the bars are painted in the colour the caps have. */
    const auto alert = [bars] (juce::Rectangle<int> area)
    {
        const auto image = picture (*bars);
        auto count = 0;

        for (int y = area.getY(); y < area.getBottom(); ++y)
            for (int x = area.getX(); x < area.getRight(); ++x)
                count += image.getPixelAt (x, y) == ember::col::alert ? 1 : 0;

        return count;
    };

    const auto cap = bars->getCapBounds (3);
    CHECK_MSG (cap == capOver (3, engine[3]), "the cap is at " << cap.toString() << ", its place is " << capOver (3, engine[3]).toString());
    CHECK (bars->getCapBounds (0).isEmpty() && bars->getCapBounds (1).isEmpty() && bars->getCapBounds (2).isEmpty());

    // It is painted there, in the skin's alert colour, and nothing else on the glass is.
    CHECK_MSG (alert (cap) == 14, alert (cap) << " of the cap's 14 pixels are painted");
    CHECK_MSG (alert (bars->getLocalBounds()) == 14, alert (bars->getLocalBounds()) << " pixels of the glass have the caps' colour");

    // The knob at 50 %: half of every gain, in dB. The bars are the engine's again, and the cap
    // has come down with its bar.
    w.set (params::id::stereoAmount, 50.0f);
    w.playAndLook (part (m.mine, 1.0, 0.5));
    engine = sides();

    for (size_t b = 0; b < engine.size(); ++b)
        CHECK_MSG (std::abs (engine[b] - 0.5f * answer[b].sideDb) <= 0.01f, "band " << b + 1 << " at 50 %: the engine gives " << engine[b] << " dB of " << answer[b].sideDb << " dB");

    CHECK (bars->getShownGains() == engine);
    CHECK (bars->getCapBounds (3) == capOver (3, engine[3]) && bars->getCapBounds (3).getY() > cap.getY());
    CHECK (alert (bars->getCapBounds (3)) == 14 && alert (bars->getLocalBounds()) == 14);

    // The knob at nothing: no band's side is given anything, no bar is lit and there is no cap.
    w.set (params::id::stereoAmount, 0.0f);
    w.playAndLook (part (m.mine, 1.5, 0.5));
    CHECK_NEAR (largest (sides()), 0.0, 1.0e-6);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);
    CHECK (bars->getShownHeld() == Held {} && alert (bars->getLocalBounds()) == 0);

    // Switched off with the knob at 100 %: the same. And on again: lit at once, cap and all.
    w.set (params::id::stereoAmount, 100.0f);
    w.set (params::id::stereoOn, 0.0f);
    w.playAndLook (part (m.mine, 2.0, 0.5));
    CHECK_NEAR (largest (sides()), 0.0, 1.0e-6);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);
    CHECK (bars->getShownHeld() == Held {} && alert (bars->getLocalBounds()) == 0);
    CHECK (bars->isMatched());

    w.set (params::id::stereoOn, 1.0f);
    w.playAndLook (part (m.mine, 2.5, 0.5));
    CHECK (bars->getShownGains() == sides() && largest (bars->getShownGains()) > 3.0f);
    CHECK (bars->getShownHeld() == Held ({ false, false, false, true }) && bars->getCapBounds (3) == cap);

    // CLEAR MATCH: nothing lit, at once.
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (! bars->isMatched());
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);
    CHECK (bars->getShownHeld() == Held {} && alert (bars->getLocalBounds()) == 0);
}

PROREF_TEST (sideGainBarsGoDarkWhenTheHostStopsCalling)
{
    // A host that calls the plug-in no more once it is stopped leaves the engine's last word
    // standing: side gains of several dB with nothing playing. The side bars go dark then, with
    // the gain bars beside them, and are back with the first block the host plays. A side gain
    // does not fall as a dynamics gain does: the bars are what they were, and then dark.
    Window w;
    auto* bars = w.sideBars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    matchStereo (w);
    const auto& m = stereoMaterial();

    // Playing: each bar is what the engine gives its band's side, and the held band has its cap.
    // The test's clock is read after the last block and before the window looks at it: the
    // window counts its quarter second from that look, so what is timed here is not shorter
    // than what the window timed.
    w.feed (part (m.mine, 0.0, 1.0));
    const auto before = juce::Time::getMillisecondCounter();
    w.panel()->refreshNow();
    const auto engine = w.processor.getBands().getSideGainsDb();
    const auto playing = bars->getShownGains();
    CHECK_MSG (largest (engine) > 3.0f, "the largest side gain is " << largest (engine) << " dB: nothing to see");
    CHECK (playing == engine);
    CHECK (bars->getShownHeld() == Held ({ false, false, false, true }));

    // The host stops calling. This follows the window's own clock, the one it goes by, until the
    // bars are dark: they stay for a quarter of a second (a host's blocks do not come evenly),
    // and nothing but what was playing is ever seen on the way.
    juce::uint32 letGoAfter = 0;
    auto somethingBetween = false;

    for (int tries = 0; tries < 1500 && largest (bars->getShownGains()) > 0.0f; ++tries)
    {
        pump (4);
        const auto shown = bars->getShownGains();

        if (shown != playing)
        {
            if (letGoAfter == 0)
                letGoAfter = juce::Time::getMillisecondCounter() - before;

            somethingBetween = somethingBetween || largest (shown) > 0.0f;
        }
    }

    const auto darkAfter = juce::Time::getMillisecondCounter() - before;
    CHECK_MSG (! (largest (bars->getShownGains()) > 0.0f), "the host has stopped, and a bar still shows " << largest (bars->getShownGains()) << " dB after " << darkAfter << " ms");
    CHECK_MSG (letGoAfter >= 250, "the bars were let go of " << letGoAfter << " ms after the last block");
    CHECK_MSG (! somethingBetween, "the bars showed gains that were never played on their way to dark");
    CHECK_MSG (darkAfter < 4000, "the bars were dark " << darkAfter << " ms after the last block");
    CHECK (bars->getShownHeld() == Held {} && bars->getCapBounds (3).isEmpty());
    std::printf ("    the host stops with the sides at %+.2f %+.2f %+.2f %+.2f dB: the bars are dark after %d ms\n",
                 static_cast<double> (engine[0]), static_cast<double> (engine[1]), static_cast<double> (engine[2]), static_cast<double> (engine[3]),
                 static_cast<int> (letGoAfter));

    // It is the window that let go of them: the engine's last word is what it was.
    CHECK (w.processor.getBands().getSideGainsDb() == engine);

    // They stay dark for as long as nothing plays.
    pump (300);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    // The host plays again: with its first block the bars and the cap are there.
    w.playAndLook (part (m.mine, 1.0, 0.02));
    CHECK (bars->getShownGains() == w.processor.getBands().getSideGainsDb() && largest (bars->getShownGains()) > 3.0f);
    CHECK (bars->getShownHeld() == Held ({ false, false, false, true }));

    // A window opened on a plug-in whose host is stopped shows no side gains either, whatever
    // the engine last said; they are there with the first block.
    w.close();
    w.open();
    bars = w.sideBars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    w.panel()->refreshNow();
    CHECK (bars->isMatched());
    CHECK (largest (w.processor.getBands().getSideGainsDb()) > 3.0f);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);

    w.playAndLook (part (m.mine, 1.02, 0.02));
    CHECK (bars->getShownGains() == w.processor.getBands().getSideGainsDb() && largest (bars->getShownGains()) > 3.0f);
}

PROREF_TEST (windowSaysWhyTheStereoWasHeld)
{
    Window w;
    auto* bars = w.sideBars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    const auto minus = minusSign();
    const auto view = [&w] { return w.processor.getDynamics().getView(); };

    // A match as a customer makes one. The high band is asked for more width than is mono-safe:
    // the read-out says so, the band's bar has a cap, and the tooltip tells what was asked and
    // what was given.
    matchStereo (w);
    {
        const auto high = view().stereo.bands[0][3];
        CHECK (high.reason == Reason::ceiling && high.sideDb > 1.0f && high.sideDb < high.askedDb);
        CHECK_MSG (w.panel()->getStereoLine() == "STEREO: HELD MONO-SAFE", "the line is '" << w.panel()->getStereoLine() << "'");
        CHECK (bars->getTooltip().startsWith ("The full match, at 100 %. Low band: asked "));
        CHECK_MSG (bars->getTooltip().endsWith ("High band: asked " + ui::formatSigned (high.askedDb) + " dB, given " + ui::formatSigned (high.sideDb) + " dB, held mono-safe."),
                   "the tooltip is '" << bars->getTooltip() << "'");
        CHECK (bars->getDescription() == bars->getTooltip());

        w.playAndLook (part (stereoMaterial().mine, 0.0, 0.5));
        CHECK (bars->getShownHeld() == Held ({ false, false, false, true }));
        std::printf ("    %s\n    %s\n", w.panel()->getStereoLine().toRawUTF8(), bars->getTooltip().toRawUTF8());
    }

    // Every case there is, each on an answer made for it: the line word for word, which bars
    // have a cap, and what the tooltip says of the band.
    const auto narrowed = stereoBand (Reason::matched, -2.0f, -2.0f);
    const auto widened = stereoBand (Reason::matched, 2.0f, 2.0f);
    const auto atCeiling = stereoBand (Reason::ceiling, 2.9f, 5.8f, -6.0f);

    struct Case
    {
        const char* what;
        FourBands bands;
        juce::String line;
        Held caps;
        juce::StringArray sentences;
    };

    const std::vector<Case> cases
    {
        { "a band held where it is mono-safe", { narrowed, widened, widened, atCeiling }, "STEREO: HELD MONO-SAFE", { false, false, false, true },
          { "High band: asked +5.8 dB, given +2.9 dB, held mono-safe.", "Low band: asked " + minus + "2.0 dB, given " + minus + "2.0 dB.",
            "Low-mid band: asked +2.0 dB, given +2.0 dB.", "High-mid band: asked +2.0 dB, given +2.0 dB." } },

        { "a band widened as far as any is", { narrowed, widened, stereoBand (Reason::limit, 6.0f, 9.0f, -20.0f), widened }, "STEREO: AT ITS LIMIT", { false, false, true, false },
          { "High-mid band: asked +9.0 dB, given +6.0 dB, at its limit." } },

        { "a band narrowed as far as any is", { stereoBand (Reason::limit, -12.0f, -15.0f), widened, widened, widened }, "STEREO: AT ITS LIMIT", { true, false, false, false },
          { "Low band: asked " + minus + "15.0 dB, given " + minus + "12.0 dB, at its limit." } },

        { "one band at its limit and one mono-safe", { narrowed, stereoBand (Reason::limit, 6.0f, 9.0f, -20.0f), widened, atCeiling }, "STEREO: HELD MONO-SAFE",
          { false, true, false, true }, { "Low-mid band: asked +9.0 dB, given +6.0 dB, at its limit.", "High band: asked +5.8 dB, given +2.9 dB, held mono-safe." } },

        { "a band with one channel only", { narrowed, widened, atCeiling, stereoBand (Reason::oneChannel, 0.0f, 0.0f, 0.0f) }, "STEREO: ONE CHANNEL ONLY",
          { false, false, true, true }, { "High band: one channel only, left alone." } },

        { "a band of mine 3.5 dB side over mid", { narrowed, widened, stereoBand (Reason::sideOverMid, 0.0f, -8.0f, 3.5f), atCeiling }, "STEREO: MIX OUT OF PHASE",
          { false, false, true, true }, { "High-mid band: side as loud as mid, not narrowed." } },

        { "a band of mine 2.5 dB side over mid", { narrowed, widened, stereoBand (Reason::sideOverMid, 0.0f, -8.0f, 2.5f), widened }, "",
          { false, false, true, false }, { "High-mid band: side as loud as mid, not narrowed." } },

        { "a band of mine 3 dB side over mid, and no more", { narrowed, widened, stereoBand (Reason::sideOverMid, 0.0f, -8.0f, 3.0f), widened }, "",
          { false, false, true, false }, { "High-mid band: side as loud as mid, not narrowed." } },

        { "a band of mine 3.01 dB side over mid", { narrowed, widened, stereoBand (Reason::sideOverMid, 0.0f, -8.0f, 3.01f), widened }, "STEREO: MIX OUT OF PHASE",
          { false, false, true, false }, { "High-mid band: side as loud as mid, not narrowed." } },

        { "channels with nothing in common", { narrowed, stereoBand (Reason::sideOverMid, 0.0f, -6.0f, 0.0f), stereoBand (Reason::sideOverMid, 0.0f, -6.0f, 0.0f), widened }, "",
          { false, true, true, false }, { "Low-mid band: side as loud as mid, not narrowed." } },

        { "the guards that say nothing in the read-out",
          { stereoBand (Reason::lowBand, 0.0f, 3.0f), stereoBand (Reason::nearMono, 1.0f, 4.0f, -22.0f), stereoBand (Reason::overlap, -5.0f, -2.0f), stereoBand (Reason::thin, 0.0f, 0.0f) },
          "", { true, true, true, false },
          { "Low band: never widened.", "Low-mid band: near mono, widened less.", "High-mid band: asked " + minus + "2.0 dB, given " + minus + "5.0 dB, held near what was asked.",
            "High band: too little sound to match." } },

        { "a band asked for nothing that its neighbours moved", { narrowed, widened, stereoBand (Reason::overlap, -0.4f, 0.0f), stereoBand (Reason::noSide, 0.0f, 0.0f, -90.0f) }, "",
          { false, false, true, false }, { "High-mid band: asked 0.0 dB, given " + minus + "0.4 dB, held near what was asked.", "High band: no side to match." } }
    };

    for (const auto& c : cases)
    {
        giveStereo (w, stereoAnswer (c.bands));
        CHECK_MSG (view().stereo.matched && bars->isMatched(), c.what << ": the answer is not shown as a match");
        CHECK_MSG (w.panel()->getStereoLine() == c.line, c.what << ": the line is '" << w.panel()->getStereoLine() << "'");
        CHECK_MSG (bars->getShownHeld() == c.caps, c.what << ": the caps are " << bars->getShownHeld()[0] << bars->getShownHeld()[1] << bars->getShownHeld()[2] << bars->getShownHeld()[3]);

        for (const auto& sentence : c.sentences)
            CHECK_MSG (bars->getTooltip().contains (sentence), c.what << ": the tooltip is '" << bars->getTooltip() << "'");
    }

    // The whole tooltip, once: what the numbers are of, and then a sentence a band, low band first.
    giveStereo (w, stereoAnswer (cases.front().bands));
    CHECK_MSG (bars->getTooltip() == "The full match, at 100 %. Low band: asked " + minus + "2.0 dB, given " + minus + "2.0 dB. Low-mid band: asked +2.0 dB, given +2.0 dB. "
                                     "High-mid band: asked +2.0 dB, given +2.0 dB. High band: asked +5.8 dB, given +2.9 dB, held mono-safe.",
               "the tooltip is '" << bars->getTooltip() << "'");

    // The cap of a band that was given nothing lies on the middle line: 27 px down the glass,
    // which is 6 px inside the view, on the third track (each 11 px on from the one before).
    giveStereo (w, stereoAnswer (cases[6].bands));
    CHECK_MSG (bars->getCapBounds (2) == juce::Rectangle<int> (6 + 6 + 2 * 11, 6 + 27 - 1, 7, 2), "the cap is at " << bars->getCapBounds (2).toString());

    // No stereo match at all, and why: the line says it, the cell is dimmed, and the bars'
    // tooltip says what the bars are.
    struct NoMatch
    {
        dsp::StereoNote note;
        const char* line;
    };

    for (const auto& none : { NoMatch { dsp::StereoNote::needsTheFile, "STEREO NEEDS THE FILE" }, NoMatch { dsp::StereoNote::referenceIsMono, "STEREO: REFERENCE IS MONO" },
                              NoMatch { dsp::StereoNote::referenceOutOfPhase, "STEREO: REF OUT OF PHASE" }, NoMatch { dsp::StereoNote::mixIsMono, "STEREO: MIX IS NEAR MONO" } })
    {
        giveStereo (w, stereoAnswer (FourBands {}, none.note));
        CHECK_MSG (w.panel()->getStereoLine() == none.line, "the line is '" << w.panel()->getStereoLine() << "', not '" << none.line << "'");
        CHECK (view().matched && ! view().stereo.matched && ! bars->isMatched());
        CHECK (bars->getTooltip() == ui::SideGainView::plainTooltip());
        CHECK (bars->getShownHeld() == Held {});
    }

    // An answer that gives every band nothing because nothing was asked: no line, a dimmed
    // cell, and the tooltip tells the four bands.
    const auto asIs = stereoBand (Reason::matched, 0.0f, 0.0f);
    giveStereo (w, stereoAnswer ({ asIs, asIs, asIs, asIs }));
    CHECK (w.panel()->getStereoLine().isEmpty() && ! bars->isMatched());
    CHECK (bars->getTooltip().contains ("High band: asked 0.0 dB, given 0.0 dB."));

    // A note has the whole glass: while one shows, the line does not. When the note has had
    // its time (the window's own clock, which this follows) the line is there again.
    giveStereo (w, stereoAnswer (cases.front().bands));
    CHECK (w.panel()->getStereoLine() == "STEREO: HELD MONO-SAFE");
    const auto roomBesideTheLine = w.panel()->getMatchReadoutRoom();

    const auto slot = w.processor.getReferences().getSlot (0);
    w.processor.getDynamics().cannotMatch (Note::needsMyMix, slot.hash, slot.region);
    w.panel()->refreshNow();
    CHECK (w.panel()->isMatchReadoutANote() && w.panel()->getMatchReadout() == "DYNAMICS AND STEREO NEED 10 s OF MIX");
    CHECK (view().stereo.matched);
    CHECK (w.panel()->getStereoLine().isEmpty());
    CHECK (w.panel()->getMatchReadoutRoom() > roomBesideTheLine + static_cast<float> (Panel::stereoLineRoom));

    for (int tries = 0; tries < 500 && w.panel()->isMatchReadoutANote(); ++tries)
        pump (20);

    CHECK (! w.panel()->isMatchReadoutANote());
    CHECK (w.panel()->getStereoLine() == "STEREO: HELD MONO-SAFE");

    // CLEAR MATCH takes the line away with the match.
    w.click (Panel::matchClearId);
    w.panel()->refreshNow();
    CHECK (w.panel()->getStereoLine().isEmpty());
    CHECK (bars->getTooltip() == ui::SideGainView::plainTooltip());

    // And a match as a customer makes one of a mix whose two channels have nothing in common
    // (side as loud as mid in every band): that is wide, not out of phase, and nothing is said.
    {
        Window v;
        const auto apart = noise (14.0, 31, 0.25);
        v.load (0, "narrower.wav", width::withSideScaled (apart, -6.0));
        v.set (params::id::stereoOn, 1.0f);
        v.play (apart);
        v.match();
        const auto answer = v.processor.getDynamics().getView();
        CHECK (answer.matched);

        for (const auto& split : answer.stereo.bands)
        {
            for (const auto& band : split)
            {
                CHECK_MSG (! dsp::readsOutOfPhase (band), "a band reads " << band.mineDb << " dB side over mid");
                CHECK_MSG (band.reason == Reason::thin || std::abs (band.mineDb) < 1.0f, "a band reads " << band.mineDb << " dB side over mid");
            }
        }

        CHECK_MSG (v.panel()->getStereoLine().isEmpty(), "the line is '" << v.panel()->getStereoLine() << "'");
        std::printf ("    channels with nothing in common: side over mid %+.2f %+.2f %+.2f %+.2f dB, given %+.2f %+.2f %+.2f %+.2f dB; the line: '%s'\n",
                     static_cast<double> (answer.stereo.bands[0][0].mineDb), static_cast<double> (answer.stereo.bands[0][1].mineDb),
                     static_cast<double> (answer.stereo.bands[0][2].mineDb), static_cast<double> (answer.stereo.bands[0][3].mineDb),
                     static_cast<double> (answer.stereo.bands[0][0].sideDb), static_cast<double> (answer.stereo.bands[0][1].sideDb),
                     static_cast<double> (answer.stereo.bands[0][2].sideDb), static_cast<double> (answer.stereo.bands[0][3].sideDb),
                     v.panel()->getStereoLine().toRawUTF8());
    }
}

PROREF_TEST (sessionWithoutAStereoMatchSaysNothingOfItsBands)
{
    // A session that holds an EQ and dynamics and no stereo match: none was ever made for it.
    // The Stereo cell is dimmed, no line stands beside MATCH, and the bars' tooltip says what
    // the bars are. Nothing was measured for a stereo match, so nothing is said of any band.
    const auto opensWithNothingToSay = [] (Window& w, const juce::XmlElement& session, const char* what)
    {
        juce::MemoryBlock state;
        juce::AudioProcessor::copyXmlToBinary (session, state);

        // Opened as a host opens a session: the plug-in first, and then its window.
        w.close();
        w.processor.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
        CHECK (w.processor.getReferences().waitUntilLoaded (30000));
        w.open();

        auto* bars = w.sideBars();
        CHECK (bars != nullptr && w.panel() != nullptr);

        if (bars == nullptr || w.panel() == nullptr)
            return;

        w.panel()->refreshNow();
        const auto view = w.processor.getDynamics().getView();
        CHECK_MSG (w.processor.getTone().getMatch().valid && view.matched, what << ": the session's EQ and dynamics are not there");
        CHECK_MSG (! view.stereo.matched && view.stereo.note == dsp::StereoNote::none, what << ": the session opened with a stereo match");
        CHECK_NEAR (w.value (params::id::stereoOn), 1.0, 0.0);
        CHECK_MSG (! bars->isMatched() && w.panel()->getStereoLine().isEmpty(), what << ": the line is '" << w.panel()->getStereoLine() << "'");
        CHECK_MSG (bars->getTooltip() == ui::SideGainView::plainTooltip(), what << ": the tooltip is '" << bars->getTooltip() << "'");
        CHECK_MSG (bars->getDescription() == ui::SideGainView::plainTooltip(), what << ": the description is '" << bars->getDescription() << "'");
    };

    // Saved by the build before there was a stereo match (SessionOfM3.h, as that build wrote
    // it). Its slot's file is not on this machine: the slot comes back with what it had kept.
    {
        Window w;
        auto old = juce::parseXML (m3session::text());
        CHECK (old != nullptr && old->getChildByName ("Dynamics") != nullptr && ! old->getChildByName ("Dynamics")->hasAttribute ("stereo"));

        if (old == nullptr)
            return;

        if (auto* references = old->getChildByName ("References"))
            if (auto* slot = references->getChildByName ("Slot"))
                slot->setAttribute ("path", w.temp.file ("not there.wav").getFullPathName());

        opensWithNothingToSay (w, *old, "a session of the build before");
    }

    // Saved by this build with a stereo match that says something of every band, and then
    // its stereo half damaged on the way: the half is dropped alone, and with it what it said.
    {
        Window w;
        matchStereo (w);
        w.panel()->refreshNow();
        CHECK (w.sideBars() != nullptr && w.sideBars()->getTooltip().startsWith ("The full match, at 100 %. Low band: asked "));

        juce::MemoryBlock state;
        w.processor.getStateInformation (state);
        auto session = juce::AudioProcessor::getXmlFromBinary (state.getData(), static_cast<int> (state.getSize()));
        CHECK (session != nullptr && session->getChildByName ("Dynamics") != nullptr && session->getChildByName ("Dynamics")->hasAttribute ("stereo"));

        if (session == nullptr || session->getChildByName ("Dynamics") == nullptr)
            return;

        // As it was saved, it opens saying what it said.
        {
            Window v;
            v.close();
            v.processor.setStateInformation (state.getData(), static_cast<int> (state.getSize()));
            CHECK (v.processor.getReferences().waitUntilLoaded (30000));
            v.open();
            CHECK (v.panel() != nullptr && v.sideBars() != nullptr);

            if (v.panel() != nullptr && v.sideBars() != nullptr)
            {
                v.panel()->refreshNow();
                CHECK (v.processor.getDynamics().getView().stereo.matched && v.sideBars()->isMatched());
                CHECK_MSG (v.sideBars()->getTooltip() == w.sideBars()->getTooltip(), "the tooltip is '" << v.sideBars()->getTooltip() << "'");
            }
        }

        session->getChildByName ("Dynamics")->setAttribute ("stereo", "not a stereo match");
        opensWithNothingToSay (w, *session, "a session whose stereo half cannot be read");
    }
}

PROREF_TEST (stereoViewFollowsTheLatencyMode)
{
    // MATCH solves the stereo match for both latency modes at once, and the mode is a switch
    // that is moved with no new press: what the window says is of the answer that plays.
    Window w;
    auto* bars = w.sideBars();
    CHECK (bars != nullptr);

    if (bars == nullptr)
        return;

    matchStereo (w);
    const auto minus = minusSign();

    /** The latency mode, moved as a customer moves it. The bands go the way the EQ goes, and
        the EQ's own thread makes the filter of the new mode a few milliseconds after the
        switch. This test plays at once, so that work is done here and not waited for: with
        no wait at all and without this, the engine was still on the other mode's bands when
        the test looked.
    */
    const auto toMode = [&w] (float mode)
    {
        w.set (params::id::latencyMode, mode);
        w.processor.getTone().update();
    };

    // An answer whose two halves differ. By the linear-phase split's bands the high band is
    // held where it is mono-safe. By the tree's it is given what was asked, and the band under
    // it is held near what was asked. (Made by hand: a real match's two answers are close, and
    // which side of a ceiling each falls is not for a test of the window to rest on.)
    const FourBands linearPhase { stereoBand (Reason::matched, -6.0f, -4.4f), stereoBand (Reason::matched, 3.0f, 2.4f),
                                  stereoBand (Reason::matched, -3.9f, -1.9f), stereoBand (Reason::ceiling, 2.9f, 5.8f, -6.0f) };
    const FourBands tree { stereoBand (Reason::matched, -6.3f, -4.4f), stereoBand (Reason::matched, 3.3f, 2.4f),
                           stereoBand (Reason::overlap, -4.7f, -1.7f), stereoBand (Reason::matched, 5.6f, 5.8f, -6.0f) };
    giveStereo (w, stereoAnswer (linearPhase, tree));
    const auto revision = w.processor.getDynamics().getView().revision;

    /** My mix plays on, the window looks: the bars are the engine's, and the engine's are this answer's. */
    const auto plays = [&w, bars] (const FourBands& answer, const char* mode)
    {
        w.playAndLook (part (stereoMaterial().mine, 0.0, 0.25));
        const auto engine = w.processor.getBands().getSideGainsDb();

        for (size_t b = 0; b < engine.size(); ++b)
            CHECK_MSG (std::abs (engine[b] - answer[b].sideDb) <= 0.011f, mode << ", band " << b + 1 << ": the engine gives " << engine[b] << " dB, the answer is " << answer[b].sideDb << " dB");

        CHECK_MSG (bars->getShownGains() == engine, mode << ": the bars are not the engine's");
    };

    const auto saysTheLinearPhaseAnswer = [&w, bars]
    {
        CHECK_MSG (w.panel()->getStereoLine() == "STEREO: HELD MONO-SAFE", "the line is '" << w.panel()->getStereoLine() << "'");
        CHECK (bars->getShownHeld() == Held ({ false, false, false, true }));
        CHECK_MSG (bars->getTooltip().contains ("High band: asked +5.8 dB, given +2.9 dB, held mono-safe.") && ! bars->getTooltip().contains ("held near what was asked"),
                   "the tooltip is '" << bars->getTooltip() << "'");
    };

    // Mastering: the linear-phase split's answer.
    CHECK (w.value (params::id::latencyMode) < 0.5f);
    plays (linearPhase, "Mastering");
    saysTheLinearPhaseAnswer();

    // Low latency, and no new press: the tree's.
    toMode (1.0f);
    w.panel()->refreshNow();
    CHECK_MSG (w.panel()->getStereoLine().isEmpty(), "in Low latency the line is '" << w.panel()->getStereoLine() << "'");
    CHECK_MSG (bars->getTooltip().contains ("High band: asked +5.8 dB, given +5.6 dB.")
                   && bars->getTooltip().contains ("High-mid band: asked " + minus + "1.7 dB, given " + minus + "4.7 dB, held near what was asked.")
                   && ! bars->getTooltip().contains ("held mono-safe"),
               "in Low latency the tooltip is '" << bars->getTooltip() << "'");
    CHECK (bars->getDescription() == bars->getTooltip());
    plays (tree, "Low latency");
    CHECK (bars->getShownHeld() == Held ({ false, false, true, false }));

    // And back: the linear-phase split's again.
    toMode (0.0f);
    w.panel()->refreshNow();
    plays (linearPhase, "Mastering again");
    saysTheLinearPhaseAnswer();

    // Nobody pressed MATCH, and nothing was solved again: it is the answer it was.
    CHECK (w.processor.getDynamics().getView().revision == revision);

    // An answer that gives the tree's bands nothing: in Low latency there is no stereo match to
    // scale, and the cell is dimmed as it is before any match; in Mastering it is lit.
    const auto asIs = stereoBand (Reason::matched, 0.0f, 0.0f);
    giveStereo (w, stereoAnswer (linearPhase, FourBands { asIs, asIs, asIs, asIs }));
    auto* knob = w.get (Panel::stereoId);
    CHECK (knob != nullptr);

    if (knob == nullptr)
        return;

    CHECK (bars->isMatched());
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    saysTheLinearPhaseAnswer();

    toMode (1.0f);
    w.playAndLook (part (stereoMaterial().mine, 0.0, 0.25));
    CHECK (! bars->isMatched());
    CHECK_NEAR (knob->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (largest (w.processor.getBands().getSideGainsDb()), 0.0, 1.0e-6);
    CHECK_NEAR (largest (bars->getShownGains()), 0.0, 1.0e-6);
    CHECK (w.panel()->getStereoLine().isEmpty() && bars->getShownHeld() == Held {});
    CHECK_MSG (bars->getTooltip().contains ("High band: asked 0.0 dB, given 0.0 dB."), "the tooltip is '" << bars->getTooltip() << "'");

    toMode (0.0f);
    w.panel()->refreshNow();
    CHECK (bars->isMatched());
    CHECK_NEAR (knob->getAlpha(), 1.0, 0.001);
    plays (linearPhase, "Mastering, a third time");
    saysTheLinearPhaseAnswer();
}

PROREF_TEST (metersShowWidthAndCorrelation)
{
    using Meters = ui::MetersView;
    const auto minus = minusSign();

    // The view by itself, given readings whose places are known to the pixel.
    {
        ui::Skin skin;
        Meters view (skin);
        view.setBounds (0, 0, 256, 436);

        const auto widthRow = view.getRowBounds (Meters::width);
        const auto correlationRow = view.getRowBounds (Meters::correlation);

        /** A band's track: four of 48 px, 8 px apart, from 16 px inside the glass; 6 px high, 30 px down the row. */
        const auto track = [widthRow] (int band)
        {
            return juce::Rectangle<int> (widthRow.getX() + 16 + band * 56, widthRow.getY() + 30, 48, 6);
        };

        /** Mine, 3 px wide: from 4 px over the track to its middle. The reference's: from the middle to 4 px under it. */
        const auto markerOn = [track] (int band, int offset, bool ofReference)
        {
            return juce::Rectangle<int> (track (band).getX() + offset, track (band).getY() + (ofReference ? 3 : -4), 3, 7);
        };

        /** A correlation bar, 164 px from 16 px inside the glass and 4 px high: mine 26 px down the row, the reference's 38. Its marker reaches 2 px over and under it. */
        const auto correlationMarker = [correlationRow] (int offset, bool ofReference)
        {
            return juce::Rectangle<int> (correlationRow.getX() + 16 + offset, correlationRow.getY() + (ofReference ? 38 : 26) - 2, 3, 8);
        };

        // Nothing read: no marker anywhere, and no number.
        for (int b = 0; b < Meters::numBands; ++b)
        {
            CHECK (view.getWidthPosition (b, false) < 0.0f && view.getWidthPosition (b, true) < 0.0f);
            CHECK (view.getWidthMarker (b, false).isEmpty() && view.getWidthMarker (b, true).isEmpty());
        }

        CHECK (view.getReading (Meters::correlation, false) == "--" && view.getReading (Meters::correlation, true) == "--");
        CHECK (view.getCorrelationMarker (false).isEmpty() && view.getCorrelationMarker (true).isEmpty());
        CHECK (view.getReading (Meters::width, false).isEmpty() && view.getReading (Meters::width, true).isEmpty());
        const auto nothingRead = picture (view);

        // My mix: a side 24 dB under its mid, 12 dB under it, and as loud as it; the fourth
        // band has nothing to read. The markers stand at the left end of their tracks, in the
        // middle (45 px to move in: the half pixel goes to the right) and at the right end.
        engine::MeterSnapshot snapshot;
        snapshot.mineStereo.hasWidth = { true, true, true, false };
        snapshot.mineStereo.widthDb = { -24.0f, -12.0f, 0.0f, -6.0f };
        view.update (snapshot);

        CHECK_NEAR (view.getWidthPosition (0, false), 0.0, 1.0e-6);
        CHECK_NEAR (view.getWidthPosition (1, false), 0.5, 1.0e-6);
        CHECK_NEAR (view.getWidthPosition (2, false), 1.0, 1.0e-6);
        CHECK (view.getWidthPosition (3, false) < 0.0f && view.getWidthMarker (3, false).isEmpty());
        CHECK_MSG (view.getWidthMarker (0, false) == markerOn (0, 0, false), view.getWidthMarker (0, false).toString());
        CHECK_MSG (view.getWidthMarker (1, false) == markerOn (1, 23, false), view.getWidthMarker (1, false).toString());
        CHECK_MSG (view.getWidthMarker (2, false) == markerOn (2, 45, false), view.getWidthMarker (2, false).toString());

        // They are painted on those pixels, and nothing else in the row has changed.
        const auto mineRead = picture (view);
        CHECK (differExactlyIn (nothingRead, mineRead, widthRow, { markerOn (0, 0, false), markerOn (1, 23, false), markerOn (2, 45, false) }));

        // Past either end of the scale, a marker stands at that end.
        snapshot.mineStereo.hasWidth = { true, true, true, true };
        snapshot.mineStereo.widthDb = { -90.0f, 6.0f, -24.1f, 0.1f };
        view.update (snapshot);
        CHECK (view.getWidthMarker (0, false) == markerOn (0, 0, false) && view.getWidthMarker (1, false) == markerOn (1, 45, false));
        CHECK (view.getWidthMarker (2, false) == markerOn (2, 0, false) && view.getWidthMarker (3, false) == markerOn (3, 45, false));

        snapshot.mineStereo.hasWidth = { true, true, true, false };
        snapshot.mineStereo.widthDb = { -24.0f, -12.0f, 0.0f, -6.0f };
        view.update (snapshot);

        // The reference's, as a match measured its region by the linear-phase split's bands
        // (the tree's are not what is shown); none for a band there was too little of. Before
        // there is a reference, nothing of it is shown.
        dsp::ReferenceStereo theirs;
        theirs.valid = true;
        theirs.hasCorrelation = true;
        theirs.correlation = -1.0f;

        for (size_t b = 0; b < theirs.bands[0].size(); ++b)
        {
            theirs.bands[0][b].widthDb = snapshot.mineStereo.widthDb[b];
            theirs.bands[0][b].thin = b == 3;
            theirs.bands[1][b].widthDb = -18.0f;
            theirs.bands[1][b].thin = false;
        }
        view.setReferenceStereo (theirs);
        CHECK (view.getWidthMarker (0, true).isEmpty() && view.getReading (Meters::correlation, true) == "--");
        CHECK (differExactlyIn (mineRead, picture (view), view.getLocalBounds(), {}));

        reference::Profile profile;
        profile.valid = true;
        view.setReference (profile);
        view.setReferenceStereo (theirs);
        CHECK_MSG (view.getWidthMarker (0, true) == markerOn (0, 0, true), view.getWidthMarker (0, true).toString());
        CHECK_MSG (view.getWidthMarker (1, true) == markerOn (1, 23, true), view.getWidthMarker (1, true).toString());
        CHECK_MSG (view.getWidthMarker (2, true) == markerOn (2, 45, true), view.getWidthMarker (2, true).toString());
        CHECK (view.getWidthMarker (3, true).isEmpty() && view.getWidthPosition (3, true) < 0.0f);

        const auto bothRead = picture (view);
        CHECK (differExactlyIn (mineRead, bothRead, widthRow, { markerOn (0, 0, true), markerOn (1, 23, true), markerOn (2, 45, true) }));

        // CORRELATION. Mine as it is read: +1 at the right end of its bar, printed with its
        // sign and two decimals. The reference's while it does not play: its region's, here -1,
        // at the left end.
        snapshot.mineStereo.hasCorrelation = true;
        snapshot.mineStereo.correlation = 1.0f;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, false) == "+1.00" && view.getReading (Meters::correlation, true) == minus + "1.00");
        CHECK_MSG (view.getCorrelationMarker (false) == correlationMarker (161, false), view.getCorrelationMarker (false).toString());
        CHECK_MSG (view.getCorrelationMarker (true) == correlationMarker (0, true), view.getCorrelationMarker (true).toString());

        // Nought: the middle of the bar. And a reading in between.
        snapshot.mineStereo.correlation = 0.0f;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, false) == "0.00");
        CHECK_MSG (view.getCorrelationMarker (false) == correlationMarker (81, false), view.getCorrelationMarker (false).toString());
        CHECK_NEAR (view.getCorrelationPosition (false), 0.5, 1.0e-6);

        snapshot.mineStereo.correlation = -0.5f;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, false) == minus + "0.50");
        CHECK_MSG (view.getCorrelationMarker (false) == correlationMarker (40, false), view.getCorrelationMarker (false).toString());

        snapshot.mineStereo.correlation = 0.62f;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, false) == "+0.62");

        // Painted: both markers and both numbers, in the row and nowhere else.
        const auto correlationsRead = picture (view);
        CHECK (pixelsThatDiffer (bothRead, correlationsRead) > 0);
        CHECK (differExactlyIn (bothRead, correlationsRead, view.getLocalBounds().withBottom (correlationRow.getY()), {}));
        CHECK (differExactlyIn (bothRead, correlationsRead, view.getLocalBounds().withTop (correlationRow.getBottom()), {}));

        // The reference as it plays: its own reading, at +0.5 three quarters of the way along.
        // With nothing to read while it plays (a silent stretch), no number: not its region's.
        snapshot.referencePlaying = true;
        snapshot.referenceStereo.hasCorrelation = true;
        snapshot.referenceStereo.correlation = 0.5f;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, true) == "+0.50");
        CHECK_MSG (view.getCorrelationMarker (true) == correlationMarker (121, true), view.getCorrelationMarker (true).toString());

        snapshot.referenceStereo.hasCorrelation = false;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, true) == "--" && view.getCorrelationMarker (true).isEmpty());

        // Stopped again: its region's again. And with the reference gone, nothing of it.
        snapshot.referencePlaying = false;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, true) == minus + "1.00");

        view.clearReference();
        CHECK (view.getReading (Meters::correlation, true) == "--" && view.getCorrelationMarker (true).isEmpty());

        for (int b = 0; b < Meters::numBands; ++b)
            CHECK (view.getWidthMarker (b, true).isEmpty());

        // My mix with no correlation to read (silence, or one channel only).
        snapshot.mineStereo.hasCorrelation = false;
        view.update (snapshot);
        CHECK (view.getReading (Meters::correlation, false) == "--" && view.getCorrelationMarker (false).isEmpty());
    }

    // Through the plug-in: what plays is what is read.
    Window w;
    auto* meters = w.meters();
    CHECK (meters != nullptr);

    if (meters == nullptr)
        return;

    const auto correlation = [meters] (bool ofReference) { return meters->getReading (Meters::correlation, ofReference); };
    CHECK (correlation (false) == "--" && correlation (true) == "--");

    // Both channels the same.
    auto same = noise (2.0, 5, 0.25);
    same.right = same.left;
    w.play (same);
    CHECK_MSG (correlation (false) == "+1.00", "equal channels read " << correlation (false));
    CHECK_NEAR (meters->getCorrelationPosition (false), 1.0, 1.0e-4);

    // One the other upside down.
    auto inverted = same;

    for (auto& sample : inverted.right)
        sample = -sample;

    w.play (inverted);
    CHECK_MSG (correlation (false) == minus + "1.00", "inverted channels read " << correlation (false));
    CHECK_NEAR (meters->getCorrelationPosition (false), 0.0, 1.0e-4);

    // Two sines of different pitch: nought, within 0.02.
    auto sines = signals::sine (rate, 440.0, -12.0, 2.0);
    sines.right = signals::sine (rate, 587.33, -12.0, 2.0).left;
    w.play (sines);
    {
        const auto read = w.processor.getAnalysis().getMeters().mineStereo;
        CHECK (read.hasCorrelation);
        CHECK_MSG (std::abs (read.correlation) < 0.02f, "two sines of different pitch read " << read.correlation);
        CHECK (correlation (false) == ui::formatSigned (read.correlation, 2));
        std::printf ("    two sines of different pitch: %+.4f, printed %s\n", static_cast<double> (read.correlation), correlation (false).toRawUTF8());
    }

    // One channel only, and silence: nothing to read.
    auto oneSided = same;
    std::fill (oneSided.right.begin(), oneSided.right.end(), 0.0f);
    w.play (oneSided);
    CHECK_MSG (correlation (false) == "--", "one channel only reads " << correlation (false));
    CHECK (meters->getCorrelationMarker (false).isEmpty());

    w.play (same);
    CHECK (correlation (false) == "+1.00");
    auto silent = same;
    std::fill (silent.left.begin(), silent.left.end(), 0.0f);
    std::fill (silent.right.begin(), silent.right.end(), 0.0f);
    w.play (silent);
    CHECK_MSG (correlation (false) == "--", "silence reads " << correlation (false));

    // The widths are of the last three seconds: there are some until the silence is that long.
    CHECK (! meters->getWidthMarker (1, false).isEmpty());
    w.play (silent);

    for (int b = 0; b < Meters::numBands; ++b)
        CHECK (meters->getWidthMarker (b, false).isEmpty());
}

PROREF_TEST (metersShowAMatchedMixStandingOnItsReference)
{
    // The widths through the plug-in: mine as it leaves, and the reference's as the match
    // measured its region. (The slot's news comes to the window through the message loop.)
    using Meters = ui::MetersView;
    Window w;
    auto* meters = w.meters();
    CHECK (meters != nullptr);

    if (meters == nullptr)
        return;

    const auto correlation = [meters] (bool ofReference) { return meters->getReading (Meters::correlation, ofReference); };
    matchStereo (w);

    for (int tries = 0; tries < 200 && meters->getWidthPosition (0, true) < 0.0f; ++tries)
        pump (10);

    const auto& m = stereoMaterial();
    w.play (part (m.mine, 0.0, 4.0));
    const auto mine = w.processor.getAnalysis().getMeters().mineStereo;
    const auto theirs = w.processor.getReferences().getSlot (0).stereo;
    CHECK (theirs.valid && theirs.hasCorrelation && mine.hasCorrelation);

    const auto along = [] (float widthDb) { return juce::jlimit (0.0f, 1.0f, (widthDb + 24.0f) / 24.0f); };

    for (int b = 0; b < Meters::numBands; ++b)
    {
        const auto index = static_cast<size_t> (b);
        CHECK (mine.hasWidth[index] && ! theirs.bands[0][index].thin);
        CHECK_NEAR (meters->getWidthPosition (b, false), along (mine.widthDb[index]), 1.0e-6);
        CHECK_NEAR (meters->getWidthPosition (b, true), along (theirs.bands[0][index].widthDb), 1.0e-6);
        std::printf ("    band %d: my mix leaves at %+.2f dB side over mid, the reference is at %+.2f dB; the markers at %d and %d px\n", b + 1,
                     static_cast<double> (mine.widthDb[index]), static_cast<double> (theirs.bands[0][index].widthDb),
                     meters->getWidthMarker (b, false).getX(), meters->getWidthMarker (b, true).getX());
    }

    // Mastering, the knob at 100 %: in the bands no guard held, my mix leaves as wide as the
    // reference is, and my marker stands over the reference's, within a pixel. The high band
    // was held where it is mono-safe: my marker stands left of the reference's.
    for (int b = 0; b < 3; ++b)
        CHECK_MSG (std::abs (meters->getWidthMarker (b, false).getX() - meters->getWidthMarker (b, true).getX()) <= 1,
                   "band " << b + 1 << ": my marker at " << meters->getWidthMarker (b, false).getX() << " px, the reference's at " << meters->getWidthMarker (b, true).getX() << " px");

    CHECK (w.processor.getDynamics().getView().stereo.bands[0][3].reason == Reason::ceiling);
    CHECK_MSG (meters->getWidthMarker (3, false).getX() < meters->getWidthMarker (3, true).getX(),
               "the high band: my marker at " << meters->getWidthMarker (3, false).getX() << " px, the reference's at " << meters->getWidthMarker (3, true).getX() << " px");

    // The correlations: mine as it plays; the reference's, while it is not heard, its region's.
    CHECK (correlation (false) == ui::formatSigned (mine.correlation, 2));
    CHECK_MSG (correlation (true) == ui::formatSigned (theirs.correlation, 2), "the reference's correlation is printed " << correlation (true));

    // Heard, the reference's is read as it plays.
    w.set (params::id::listenB, 1.0f);
    w.play (part (m.mine, 4.0, 2.0));
    {
        const auto live = w.processor.getAnalysis().getMeters();
        CHECK (live.referencePlaying && live.referenceStereo.hasCorrelation);
        CHECK_MSG (correlation (true) == ui::formatSigned (live.referenceStereo.correlation, 2), "heard, the reference's correlation is printed " << correlation (true));
        std::printf ("    the reference's correlation: %+.3f over its region, %+.3f as it plays\n", static_cast<double> (theirs.correlation),
                     static_cast<double> (live.referenceStereo.correlation));
    }

    w.set (params::id::listenB, 0.0f);

    // Another region of the reference: what was measured was of the region before, and is not
    // shown for this one. (The module that would measure it by itself in a moment is stopped.)
    w.processor.getDynamics().shutdown();
    w.processor.getReferences().setRegion (0, { 2.0, 14.0 });
    pump (30);

    for (int b = 0; b < Meters::numBands; ++b)
        CHECK_MSG (meters->getWidthMarker (b, true).isEmpty(), "band " << b + 1 << " still has the reference's marker");

    // A clear takes everything of the reference's away.
    w.click (Panel::clearId);
    CHECK (correlation (true) == "--" && meters->getCorrelationMarker (true).isEmpty());
}

PROREF_TEST (metersRowsKeepToTheirOwnHeight)
{
    using Meters = ui::MetersView;
    ui::Skin skin;
    Meters view (skin);
    view.setBounds (0, 0, 256, 436);
    const auto glass = ui::ScreenFrame::glassOf (view.getLocalBounds());

    // Seven rows of 50 px, the first 40 px under the glass's top, each right under the one
    // before, and the foot with its key under the last.
    CHECK (Meters::numRows == 7 && Meters::rowHeight == 50 && Meters::rowsTop == 40);

    for (int r = 0; r < Meters::numRows; ++r)
        CHECK_MSG (view.getRowBounds (static_cast<Meters::Row> (r)) == juce::Rectangle<int> (glass.getX(), glass.getY() + 40 + 50 * r, glass.getWidth(), 50),
                   "row " << r + 1 << " is at " << view.getRowBounds (static_cast<Meters::Row> (r)).toString());

    CHECK (view.getRowBounds (Meters::correlation).getBottom() <= view.getResetKey().getY());
    CHECK (view.getResetKey().getBottom() <= glass.getBottom());

    /** Everything the view is given. */
    struct Shown
    {
        engine::MeterSnapshot meters;
        reference::Profile profile;
        dsp::ReferenceStereo stereo;
    };

    /** Every reading there is, each number made of `level` and each marker and bar `along` its way. */
    const auto shown = [] (double level, float along)
    {
        Shown s;
        s.meters.referencePlaying = true;

        for (auto* side : { &s.meters.mine, &s.meters.reference })
        {
            side->momentary = -48.0 + 48.0 * static_cast<double> (along);
            side->shortTerm = level;
            side->integrated = level;
            side->range = -level;
            side->truePeak = level;
            side->peakToShortTerm = -level;
        }

        for (auto* side : { &s.meters.mineStereo, &s.meters.referenceStereo, &s.meters.arriving })
        {
            side->hasCorrelation = true;
            side->correlation = 2.0f * along - 1.0f;
            side->hasWidth.fill (true);
            side->widthDb.fill (-24.0f + 24.0f * along);
        }

        s.profile.valid = true;
        s.profile.integrated = level;
        s.profile.range = -level;
        s.profile.truePeak = level;

        s.stereo.valid = true;
        s.stereo.hasCorrelation = true;
        s.stereo.correlation = 2.0f * along - 1.0f;

        for (auto& band : s.stereo.bands[0])
            band.widthDb = -24.0f + 24.0f * along;

        return s;
    };

    /** The same with one row's readings taken from another. */
    const auto withRowOf = [] (Shown s, const Shown& other, Meters::Row row)
    {
        switch (row)
        {
            case Meters::shortTerm:
                s.meters.mine.shortTerm = other.meters.mine.shortTerm;
                s.meters.mine.momentary = other.meters.mine.momentary;
                s.meters.reference.shortTerm = other.meters.reference.shortTerm;
                s.meters.reference.momentary = other.meters.reference.momentary;
                break;

            case Meters::integrated:
                s.meters.mine.integrated = other.meters.mine.integrated;
                s.profile.integrated = other.profile.integrated;
                break;

            case Meters::range:
                s.meters.mine.range = other.meters.mine.range;
                s.profile.range = other.profile.range;
                break;

            case Meters::truePeak:
                s.meters.mine.truePeak = other.meters.mine.truePeak;
                s.profile.truePeak = other.profile.truePeak;
                break;

            case Meters::peakToLoudness:
                s.meters.mine.peakToShortTerm = other.meters.mine.peakToShortTerm;
                s.meters.reference.peakToShortTerm = other.meters.reference.peakToShortTerm;
                break;

            case Meters::width:
                s.meters.mineStereo.widthDb = other.meters.mineStereo.widthDb;
                s.stereo.bands = other.stereo.bands;
                break;

            case Meters::correlation:
                s.meters.mineStereo.correlation = other.meters.mineStereo.correlation;
                s.meters.referenceStereo.correlation = other.meters.referenceStereo.correlation;
                s.meters.arriving.correlation = other.meters.arriving.correlation;
                break;

            case Meters::numRows:
                break;
        }

        return s;
    };

    const auto pictureOf = [&view] (const Shown& s)
    {
        view.setReference (s.profile);
        view.setReferenceStereo (s.stereo);
        view.update (s.meters);
        return picture (view);
    };

    // Every reading at its fullest (the widest numbers, the momentary bars full, every marker
    // at the right end), and the same with one row's readings changed, row by row: what is
    // painted differently is inside that row's 50 px, every pixel of it.
    const auto full = shown (-88.8, 1.0f);
    const auto other = shown (-11.1, 0.25f);
    const auto fullPicture = pictureOf (full);

    for (int r = 0; r < Meters::numRows; ++r)
    {
        const auto row = static_cast<Meters::Row> (r);
        const auto bounds = view.getRowBounds (row);
        const auto changed = pictureOf (withRowOf (full, other, row));
        auto inside = 0, outside = 0, top = view.getHeight(), bottom = -1;

        for (int y = 0; y < view.getHeight(); ++y)
        {
            for (int x = 0; x < view.getWidth(); ++x)
            {
                if (fullPicture.getPixelAt (x, y) != changed.getPixelAt (x, y))
                {
                    ++(bounds.contains (x, y) ? inside : outside);
                    top = std::min (top, y);
                    bottom = std::max (bottom, y);
                }
            }
        }

        CHECK_MSG (inside > 20 && outside == 0, "row " << r + 1 << ": " << inside << " pixels changed inside its 50 px and " << outside << " outside them (rows "
                                                       << top - bounds.getY() << " to " << bottom - bounds.getY() << " of it)");
        std::printf ("    row %d: its readings are painted in rows %d to %d of its 50\n", r + 1, top - bounds.getY(), bottom - bounds.getY());
    }

    // And what is there whatever is read (the captions, the tracks) keeps clear of the lines
    // between the rows: along each line no pixel is brighter than 0.26 (measured: 0.20, on the
    // line under the header), while each row has a pixel brighter than 0.4 in it.
    auto brightestLine = 0.0f;

    for (int r = 0; r <= Meters::numRows; ++r)
    {
        const auto y = glass.getY() + Meters::rowsTop + Meters::rowHeight * r;

        for (int x = glass.getX() + 4; x < glass.getRight() - 4; ++x)
            brightestLine = std::max (brightestLine, brightnessOf (fullPicture.getPixelAt (x, y)));
    }

    CHECK_MSG (brightestLine < 0.26f, "along a line between two rows a pixel is " << brightestLine << " bright");

    for (int r = 0; r < Meters::numRows; ++r)
    {
        const auto bounds = view.getRowBounds (static_cast<Meters::Row> (r));
        auto brightest = 0.0f;

        for (int y = bounds.getY() + 1; y < bounds.getBottom(); ++y)
            for (int x = bounds.getX() + 4; x < bounds.getRight() - 4; ++x)
                brightest = std::max (brightest, brightnessOf (fullPicture.getPixelAt (x, y)));

        CHECK_MSG (brightest > 0.4f, "row " << r + 1 << ": its brightest pixel is " << brightest);
    }

    std::printf ("    along the lines between the rows the brightest pixel is %.2f (limit 0.26); text is 0.4 and over\n", static_cast<double> (brightestLine));
}

//==============================================================================
// What is drawn, and when it is asked to be drawn again: the side bars and the two new rows of
// the meters, each by itself.

namespace
{
    /** What a view asks to have drawn again. A component's repaint() goes to its cached image
        first, so this needs no window.
    */
    struct AskedToDraw final : public juce::CachedComponentImage
    {
        void paint (juce::Graphics&) override {}
        bool invalidateAll() override                                 { ++times; whole = true; return false; }
        bool invalidate (const juce::Rectangle<int>& area) override   { ++times; whole = false; last = area; return false; }
        void releaseResources() override {}

        /** How often since this was last asked. */
        int since() noexcept
        {
            const auto count = times;
            times = 0;
            return count;
        }

        int times = 0;
        bool whole = false;
        juce::Rectangle<int> last;
    };
}

PROREF_TEST (sideGainBarsAreDrawnUpForWiderAndDownForNarrower)
{
    using Gains = std::array<float, ui::SideGainView::numBands>;
    ui::SideGainView bars;
    bars.setGlassBounds ({ 10, 10, 52, 54 });
    CHECK (bars.getGlassBounds() == juce::Rectangle<int> (10, 10, 52, 54));
    CHECK (bars.getBounds() == juce::Rectangle<int> (10, 10, 52, 54).expanded (ember::keyMargin));

    // Without a match nothing is lit, whatever it is given.
    bars.setGains (Gains { 3.0f, -4.0f, 1.0f, 2.0f });
    CHECK (bars.getShownGains() == Gains {});
    CHECK_NEAR (bars.getAlpha(), 0.45, 0.001);
    const auto unmatched = picture (bars);

    // With one: a gain is shown as it is given, at once (a side gain stands still while the
    // music plays, so a bar has nothing to fall from), and one under a tenth of a dB not at all.
    bars.setMatched (true);
    CHECK_NEAR (bars.getAlpha(), 1.0, 0.001);
    CHECK (bars.getShownGains() == Gains {});
    const auto resting = picture (bars);

    bars.setGains (Gains { 12.0f, -12.0f, 0.05f, 6.0f });
    CHECK (bars.getShownGains() == Gains ({ 12.0f, -12.0f, 0.0f, 6.0f }));
    const auto lit = picture (bars);

    // As it is drawn. The glass lies inside the view's margin and the tracks 6 px inside the
    // glass, 7 px wide and 11 px from one to the next; the middle line is 27 px down the glass
    // and 12 dB are the 21 px from it to a track's end. The low band on the left; up is wider,
    // down is narrower; nothing lit where there is no gain. (Measured: a lit bar is 0.75 and
    // more brighter than its track, and the places looked at beside it not brighter at all.)
    const auto glass = bars.getLocalBounds().reduced (ember::keyMargin);
    const auto top = glass.getY() + 6, bottom = glass.getBottom() - 6, middle = glass.getY() + 27;
    CHECK (middle - top == 21 && bottom - middle == 21);

    const auto brighter = [&resting, &glass] (const juce::Image& image, int band, int y)
    {
        const auto x = glass.getX() + 6 + band * 11 + 3;
        return image.getPixelAt (x, y).getBrightness() - resting.getPixelAt (x, y).getBrightness();
    };

    CHECK_MSG (brighter (lit, 0, top + 1) > 0.5f, "band 1, +12 dB, at the top of its track: " << brighter (lit, 0, top + 1));
    CHECK_MSG (brighter (lit, 0, middle - 4) > 0.5f, "band 1 over the middle: " << brighter (lit, 0, middle - 4));
    CHECK_MSG (std::abs (brighter (lit, 0, bottom - 3)) < 0.05f, "band 1 under the middle: " << brighter (lit, 0, bottom - 3));
    CHECK_MSG (brighter (lit, 1, bottom - 2) > 0.5f, "band 2, -12 dB, at the foot of its track: " << brighter (lit, 1, bottom - 2));
    CHECK_MSG (brighter (lit, 1, middle + 4) > 0.5f, "band 2 under the middle: " << brighter (lit, 1, middle + 4));
    CHECK_MSG (std::abs (brighter (lit, 1, top + 3)) < 0.05f, "band 2 over the middle: " << brighter (lit, 1, top + 3));

    for (const auto y : { top + 3, middle - 4, middle + 4, bottom - 3 })
        CHECK_MSG (std::abs (brighter (lit, 2, y)) < 0.05f, "band 3, no gain, row " << y << ": " << brighter (lit, 2, y));

    // +6 dB is half the way up: 10.5 px.
    CHECK_MSG (brighter (lit, 3, middle - 4) > 0.5f, "band 4, +6 dB, over the middle: " << brighter (lit, 3, middle - 4));
    CHECK_MSG (brighter (lit, 3, middle - 9) > 0.5f, "band 4, +6 dB, 9 px up: " << brighter (lit, 3, middle - 9));
    CHECK_MSG (std::abs (brighter (lit, 3, middle - 17)) < 0.05f, "band 4, +6 dB, 17 px up: " << brighter (lit, 3, middle - 17));
    CHECK_MSG (std::abs (brighter (lit, 3, bottom - 3)) < 0.05f, "band 4 under the middle: " << brighter (lit, 3, bottom - 3));
    std::printf ("    +12, -12, 0.05 and +6 dB: lit by %.2f at the top of band 1, %.2f at the foot of band 2, %.2f 9 px up band 4; band 3 by %.3f; band 4 17 px up by %.3f\n",
                 static_cast<double> (brighter (lit, 0, top + 1)), static_cast<double> (brighter (lit, 1, bottom - 2)), static_cast<double> (brighter (lit, 3, middle - 9)),
                 static_cast<double> (brighter (lit, 2, middle - 4)), static_cast<double> (brighter (lit, 3, middle - 17)));

    // Full at 12 dB and not before: at +9 dB a bar is 15.75 of the 21 px it can be, and
    // nothing of it reaches the top of its track.
    bars.setGains (Gains { 9.0f, 0.0f, 0.0f, 0.0f });
    {
        const auto nine = picture (bars);
        CHECK_MSG (brighter (nine, 0, middle - 14) > 0.5f, "band 1, +9 dB, 14 px up: " << brighter (nine, 0, middle - 14));
        CHECK_MSG (std::abs (brighter (nine, 0, top + 1)) < 0.05f, "band 1, +9 dB, at the top of its track: " << brighter (nine, 0, top + 1));
        std::printf ("    +9 dB: lit by %.2f 14 px up and by %.3f at the top of its track\n",
                     static_cast<double> (brighter (nine, 0, middle - 14)), static_cast<double> (brighter (nine, 0, top + 1)));
    }

    bars.setGains (Gains {});

    // The faint line at +6 dB, the most a band is widened by: one whole row of pixels, 11 px
    // over the middle line (the row 10.5 px up falls in), half as strong as the middle line.
    // Looked at between two tracks, with nothing lit. Measured: 0.15 and 0.30 brighter than
    // the glass.
    {
        const auto x = glass.getX() + 6 + 7 + 2;
        const auto over = [&resting, x, middle] (int y)
        {
            return resting.getPixelAt (x, y).getBrightness() - resting.getPixelAt (x, middle - 5).getBrightness();
        };

        CHECK_MSG (over (middle - 11) > 0.1f, "the +6 dB line's own row is " << over (middle - 11) << " brighter than the glass");
        CHECK_MSG (std::abs (over (middle - 12)) < 0.02f, "the row over the +6 dB line is " << over (middle - 12) << " brighter than the glass");
        CHECK_MSG (std::abs (over (middle - 10)) < 0.02f, "the row under the +6 dB line is " << over (middle - 10) << " brighter than the glass");
        CHECK_MSG (over (middle) > over (middle - 11) + 0.1f, "the middle line is " << over (middle) << " brighter than the glass, the +6 dB line " << over (middle - 11));
        std::printf ("    between two tracks the +6 dB line is %.2f brighter than the glass and the middle line %.2f\n",
                     static_cast<double> (over (middle - 11)), static_cast<double> (over (middle)));
    }

    // The bars, the first and the last of them full, change nothing outside the part of the glass
    // they ask to have drawn again.
    bars.setGains (Gains { 12.0f, 0.0f, 0.0f, -12.0f });
    CHECK_MSG (changedOutside (picture (bars), resting, bars.getBarsBounds() - bars.getPosition()) == 0,
               changedOutside (picture (bars), resting, bars.getBarsBounds() - bars.getPosition()) << " pixels outside the bars' own part change with them");

    // What is not a number is no gain.
    bars.setGains (Gains { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 0.0f, 0.0f });
    CHECK (bars.getShownGains() == Gains {});
    CHECK (pixelsThatDiffer (picture (bars), resting) == 0);

    // Nothing is drawn outside the glass and its rim.
    auto outside = 0;

    for (int y = 0; y < lit.getHeight(); ++y)
        for (int x = 0; x < lit.getWidth(); ++x)
            if (! glass.expanded (2).contains (x, y) && lit.getPixelAt (x, y).getAlpha() > 0)
                ++outside;

    CHECK_MSG (outside == 0, outside << " pixels are drawn outside the glass");

    // The match gone: dark at once, and dimmed.
    bars.setGains (Gains { 12.0f, -12.0f, 0.05f, 6.0f });
    bars.setMatched (false);
    CHECK (bars.getShownGains() == Gains {});
    CHECK_NEAR (bars.getAlpha(), 0.45, 0.001);
    CHECK (pixelsThatDiffer (picture (bars), unmatched) == 0);
}

PROREF_TEST (sideGainBarsAskToBeDrawnWhenWhatIsSeenChanges)
{
    using Gains = std::array<float, ui::SideGainView::numBands>;
    using Caps = std::array<bool, ui::SideGainView::numBands>;

    ui::SideGainView bars;
    bars.setGlassBounds ({ 10, 10, 52, 54 });
    bars.setVisible (true);
    auto* asked = new AskedToDraw();
    bars.setCachedComponentImage (asked);       // the view owns it
    const auto itsBars = bars.getLocalBounds().reduced (ember::keyMargin).reduced (2, 0);
    CHECK (bars.getBarsBounds() == itsBars + bars.getPosition());

    /** The screen draws the view, all of it. */
    const auto draw = [&bars]
    {
        juce::Image image (juce::Image::ARGB, bars.getWidth(), bars.getHeight(), true);
        juce::Graphics g (image);
        static_cast<juce::Component&> (bars).paint (g);
    };

    bars.setMatched (true);
    CHECK (asked->since() >= 1);
    draw();

    // A gain that can be seen: the bars' part of the glass is asked for, once, and no more. (The
    // rest of the view lies over the knobs and the key beside it, which would be drawn again
    // with it.)
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 1);
    CHECK_MSG (! asked->whole && asked->last == itsBars, "asked for " << asked->last.toString() << ", the bars are in " << itsBars.toString());

    // Until it has been drawn it is still owed; once drawn, nothing is asked for while nothing moves.
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 1);
    draw();
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 0);

    // Steps too small to see are not asked for one by one, but they add up to one that is.
    bars.setGains (Gains { 3.04f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 0);
    bars.setGains (Gains { 3.08f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 0);
    bars.setGains (Gains { 3.12f, 0.0f, 0.0f, 0.0f });
    CHECK (asked->since() == 1);
    draw();

    // A bar that goes dark is a change, however small the step that takes it there.
    bars.setGains (Gains { 3.12f, -0.12f, 0.0f, 0.0f });
    CHECK (asked->since() == 1);
    draw();
    bars.setGains (Gains { 3.12f, -0.06f, 0.0f, 0.0f });
    CHECK (asked->since() == 1);
    draw();

    // A cap that comes or goes: the bars' part of the glass, once.
    bars.setHeld (Caps { true, false, false, false });
    CHECK (asked->since() == 1);
    CHECK (! asked->whole && asked->last == itsBars);
    bars.setHeld (Caps { true, false, false, false });
    CHECK (asked->since() == 0);
    bars.setHeld (Caps {});
    CHECK (asked->since() == 1);

    // The match gone: all of the view, dimmed.
    bars.setMatched (false);
    CHECK (asked->since() >= 1);
}

PROREF_TEST (metersMarkWhereEachBandStopsBeingMonoSafe)
{
    // WIDTH's faint line on each track: where the band's side is as far over its mid as is
    // mono-safe there. A band that a match holds at its ceiling stands on its line.
    using Meters = ui::MetersView;
    ui::Skin skin;
    Meters view (skin);
    view.setBounds (0, 0, 256, 436);
    const auto row = view.getRowBounds (Meters::width);

    // The ceilings are -9.54, -6.02, -3.68 and -1.76 dB, low band first, on tracks that show
    // -24 to 0 dB: the middle pixel of a marker that reads them is 28, 35, 39 and 43 px along
    // its track. (None is within 0.19 px, which is 0.1 dB, of rounding to another pixel.)
    static constexpr std::array<int, Meters::numBands> along { 28, 35, 39, 43 };
    engine::MeterSnapshot atTheCeiling;

    for (int b = 0; b < Meters::numBands; ++b)
    {
        const auto index = static_cast<size_t> (b);
        const juce::Rectangle<int> track (row.getX() + 16 + b * 56, row.getY() + 30, 48, 6);

        // One pixel wide, through the track and 2 px past it either way.
        CHECK_MSG (view.getCeilingLine (b) == juce::Rectangle<int> (track.getX() + along[index], track.getY() - 2, 1, 10),
                   "band " << b + 1 << ": the line is at " << view.getCeilingLine (b).toString() << ", its track at " << track.toString());

        atTheCeiling.mineStereo.hasWidth[index] = true;
        atTheCeiling.mineStereo.widthDb[index] = dsp::StereoLayout::ceilingDb (b);
    }

    CHECK (view.getCeilingLine (-1).isEmpty() && view.getCeilingLine (Meters::numBands).isEmpty());

    // Painted, with nothing read: over its track and under it the line's pixel is lighter than
    // the glass 3 px to its left (measured: by 0.15 at the least), and the pixels next to it
    // are not.
    const auto resting = picture (view);
    auto faintest = 1.0f;

    for (int b = 0; b < Meters::numBands; ++b)
    {
        const auto line = view.getCeilingLine (b);

        for (const auto y : { line.getY(), line.getBottom() - 1 })
        {
            const auto over = [&resting, &line, y] (int dx)
            {
                return brightnessOf (resting.getPixelAt (line.getX() + dx, y)) - brightnessOf (resting.getPixelAt (line.getX() - 3, y));
            };

            CHECK_MSG (over (0) > 0.1f, "band " << b + 1 << ", row " << y << ": the line is " << over (0) << " brighter than the glass");
            CHECK_MSG (std::abs (over (-1)) < 0.02f && std::abs (over (1)) < 0.02f,
                       "band " << b + 1 << ", row " << y << ": the pixels beside the line are " << over (-1) << " and " << over (1) << " brighter than the glass");
            faintest = std::min (faintest, over (0));
        }
    }

    std::printf ("    the mono-safe lines are %.2f brighter than the glass at the least\n", static_cast<double> (faintest));

    // A band that reads exactly its ceiling: its marker's middle pixel is the line's.
    view.update (atTheCeiling);

    for (int b = 0; b < Meters::numBands; ++b)
        CHECK_MSG (view.getWidthMarker (b, false).getX() + 1 == view.getCeilingLine (b).getX(),
                   "band " << b + 1 << " at its ceiling: the marker is at " << view.getWidthMarker (b, false).toString() << ", the line at " << view.getCeilingLine (b).toString());
}

PROREF_TEST (metersDimTheReferencesCorrelationWhileItIsStopped)
{
    // B's correlation is of the reference as it plays. Stopped, its marker stands where its
    // region as a whole reads, and is dim, and so is its number: neither is of what plays.
    using Meters = ui::MetersView;
    ui::Skin skin;
    Meters view (skin);
    view.setBounds (0, 0, 256, 436);

    reference::Profile profile;
    profile.valid = true;
    view.setReference (profile);

    dsp::ReferenceStereo region;
    region.valid = true;
    region.hasCorrelation = true;
    region.correlation = 0.5f;
    view.setReferenceStereo (region);

    // Playing and stopped at the same reading: the same pixels and the same number.
    engine::MeterSnapshot snapshot;
    snapshot.referencePlaying = true;
    snapshot.referenceStereo.hasCorrelation = true;
    snapshot.referenceStereo.correlation = 0.5f;
    view.update (snapshot);
    const auto marker = view.getCorrelationMarker (true);
    const auto playing = picture (view);
    CHECK (view.getReading (Meters::correlation, true) == "+0.50" && ! marker.isEmpty());

    snapshot.referencePlaying = false;
    view.update (snapshot);
    const auto stopped = picture (view);
    CHECK (view.getReading (Meters::correlation, true) == "+0.50" && view.getCorrelationMarker (true) == marker);

    // The marker: every pixel of it is under 0.7 times as bright as it is while the reference
    // plays (measured: 0.46 to 0.53).
    auto least = 1.0f, most = 0.0f;

    for (int y = marker.getY(); y < marker.getBottom(); ++y)
    {
        for (int x = marker.getX(); x < marker.getRight(); ++x)
        {
            const auto ratio = brightnessOf (stopped.getPixelAt (x, y)) / std::max (0.001f, brightnessOf (playing.getPixelAt (x, y)));
            least = std::min (least, ratio);
            most = std::max (most, ratio);
        }
    }

    CHECK_MSG (most < 0.7f, "stopped, a pixel of the marker is " << most << " times as bright as it is playing");

    // The number, printed right of the bar: its brightest pixel is under 0.8 times as bright
    // (measured: 0.54 against 0.87).
    const auto row = view.getRowBounds (Meters::correlation);
    const juce::Rectangle<int> number (row.getX() + 16 + 164 + 2, marker.getY() - 4, row.getRight() - 16 - (row.getX() + 16 + 164 + 2), marker.getHeight() + 8);

    const auto brightestIn = [&number] (const juce::Image& image)
    {
        auto brightest = 0.0f;

        for (int y = number.getY(); y < number.getBottom(); ++y)
            for (int x = number.getX(); x < number.getRight(); ++x)
                brightest = std::max (brightest, brightnessOf (image.getPixelAt (x, y)));

        return brightest;
    };

    CHECK_MSG (brightestIn (playing) > 0.4f, "playing, the number's brightest pixel is " << brightestIn (playing));
    CHECK_MSG (brightestIn (stopped) < 0.8f * brightestIn (playing), "the number's brightest pixel is " << brightestIn (stopped) << " stopped and " << brightestIn (playing) << " playing");
    std::printf ("    stopped, the marker is %.2f to %.2f times as bright as playing; the number's brightest pixel %.2f against %.2f\n",
                 static_cast<double> (least), static_cast<double> (most), static_cast<double> (brightestIn (stopped)), static_cast<double> (brightestIn (playing)));

    // Nothing but B's marker and number is drawn differently.
    const auto lane = marker.getUnion (number);
    auto elsewhere = 0;

    for (int y = 0; y < playing.getHeight(); ++y)
        for (int x = 0; x < playing.getWidth(); ++x)
            if (! lane.contains (x, y) && playing.getPixelAt (x, y) != stopped.getPixelAt (x, y))
                ++elsewhere;

    CHECK_MSG (elsewhere == 0, elsewhere << " pixels outside B's marker and number differ");
}

PROREF_TEST (metersAskToBeDrawnWhenAMarkerMoves)
{
    // WIDTH prints no number: a marker that comes, moves to other pixels or goes is all that
    // changes, and the view has to ask to be drawn again for it.
    using Meters = ui::MetersView;
    ui::Skin skin;
    Meters view (skin);
    view.setBounds (0, 0, 256, 436);
    view.setVisible (true);
    auto* asked = new AskedToDraw();
    view.setCachedComponentImage (asked);       // the view owns it

    reference::Profile profile;
    profile.valid = true;
    view.setReference (profile);
    asked->since();

    engine::MeterSnapshot snapshot;
    view.update (snapshot);
    CHECK (asked->since() == 0);

    // Mine comes, and stands.
    snapshot.mineStereo.hasWidth[1] = true;
    snapshot.mineStereo.widthDb[1] = -12.0f;
    view.update (snapshot);
    CHECK (asked->since() == 1);
    view.update (snapshot);
    CHECK (asked->since() == 0);

    // It moves by less than a pixel (0.2 dB is 0.4 px, and the marker stays on its pixels),
    // then by more than one, then goes.
    snapshot.mineStereo.widthDb[1] = -11.8f;
    view.update (snapshot);
    CHECK (asked->since() == 0);
    snapshot.mineStereo.widthDb[1] = -11.0f;
    view.update (snapshot);
    CHECK (asked->since() == 1);
    snapshot.mineStereo.hasWidth[1] = false;
    view.update (snapshot);
    CHECK (asked->since() == 1);

    // The reference's, as a match measured its region: there, the same again, moved, gone.
    dsp::ReferenceStereo region;
    region.valid = true;

    for (auto& band : region.bands[0])
    {
        band.widthDb = -6.0f;
        band.thin = false;
    }

    view.setReferenceStereo (region);
    CHECK (asked->since() == 1);
    view.setReferenceStereo (region);
    CHECK (asked->since() == 0);
    region.bands[0][2].widthDb = -3.0f;
    view.setReferenceStereo (region);
    CHECK (asked->since() == 1);
    view.setReferenceStereo ({});
    CHECK (asked->since() == 1);

    // The reference's correlation where its region reads, and then the reference plays and
    // reads the same: the marker stands where it stood and the number is the same, but both
    // are lit now, not dim.
    region.hasCorrelation = true;
    region.correlation = 0.5f;
    view.setReferenceStereo (region);
    CHECK (asked->since() == 1);
    const auto marker = view.getCorrelationMarker (true);
    const auto number = view.getReading (Meters::correlation, true);

    snapshot.referencePlaying = true;
    snapshot.referenceStereo.hasCorrelation = true;
    snapshot.referenceStereo.correlation = 0.5f;
    view.update (snapshot);
    CHECK (view.getCorrelationMarker (true) == marker && view.getReading (Meters::correlation, true) == number);
    CHECK (asked->since() == 1);
    view.update (snapshot);
    CHECK (asked->since() == 0);

    // My mix as it arrives: the notch and its number come, stand while neither moves, move, and go.
    snapshot.arriving.hasCorrelation = true;
    snapshot.arriving.correlation = 0.5f;
    view.update (snapshot);
    CHECK (asked->since() == 1);
    snapshot.arriving.correlation = 0.501f;
    view.update (snapshot);
    CHECK (asked->since() == 0);

    // (A pixel to the left, and the number is +0.50 still: the notch alone is reason enough.)
    const auto notch = view.getArrivingNotch();
    snapshot.arriving.correlation = 0.496f;
    view.update (snapshot);
    CHECK (view.getArrivingReading() == "IN +0.50" && view.getArrivingNotch() == notch.translated (-1, 0));
    CHECK (asked->since() == 1);
    snapshot.arriving.correlation = 0.6f;
    view.update (snapshot);
    CHECK (asked->since() == 1);
    snapshot.arriving.hasCorrelation = false;
    view.update (snapshot);
    CHECK (asked->since() == 1);
}

PROREF_TEST (widthsAreMeasuredOnlyWhileTheWindowIsOpen)
{
    // The widths take a band split of their own on the measuring thread. It runs for a window
    // that shows them and for nothing else; the correlation, which costs next to nothing, is
    // read all the time.
    Window w;
    const auto music = width::music (5.0, 3, { -6.0, -6.0, -6.0, -6.0 }, rate);
    const auto read = [&w] { return w.processor.getAnalysis().getMeters().mineStereo; };

    const auto widths = [&read]
    {
        const auto reading = read();
        auto count = 0;

        for (const auto has : reading.hasWidth)
            count += has ? 1 : 0;

        return count;
    };

    w.play (part (music, 0.0, 3.0));
    CHECK_MSG (widths() == 4, widths() << " bands have a width with the window open");
    CHECK (read().hasCorrelation);

    // Closed: with the next audio the widths are gone, and none come.
    w.close();
    w.feed (part (music, 3.0, 1.0));
    CHECK_MSG (widths() == 0, widths() << " bands have a width with no window open");
    CHECK (read().hasCorrelation);

    // Opened again: none until there is new audio, and then they are there again.
    w.open();
    auto* meters = w.meters();
    CHECK (meters != nullptr && widths() == 0);

    if (meters == nullptr)
        return;

    w.panel()->refreshNow();

    for (int b = 0; b < ui::MetersView::numBands; ++b)
        CHECK_MSG (meters->getWidthMarker (b, false).isEmpty(), "opened again, band " << b + 1 << " has a marker before anything has played");

    w.play (part (music, 4.0, 1.0));
    CHECK_MSG (widths() == 4, widths() << " bands have a width a second after the window opened again");

    for (int b = 0; b < ui::MetersView::numBands; ++b)
        CHECK (! meters->getWidthMarker (b, false).isEmpty());
}

//==============================================================================
// The Phase cell, the line that says to match again, and what the meters and the analyzer show of
// left and right against each other.

namespace
{
    using Reading = dsp::StereoMeter::Reading;

    /** A made-up mix that is in order, and the same with its bass upside down in the right channel. */
    const signals::Stereo& soundMix()
    {
        static const auto made = phaselab::mixDown (phaselab::mixParts (rate, 12.0));
        return made;
    }

    const signals::Stereo& bassFault()
    {
        static const auto made = phaselab::mixDown (phaselab::mixParts (rate, 12.0), -1.0);
        return made;
    }

    Reading widthsRead (const std::array<float, 4>& widthsDb)
    {
        Reading reading;
        reading.hasWidth.fill (true);
        reading.widthDb = widthsDb;
        return reading;
    }

    /** What a meter of the test's own reads of all of a signal. */
    Reading readingOf (const signals::Stereo& signal)
    {
        dsp::StereoMeter meter;
        meter.prepare (rate, true);
        meter.push (signal.left.data(), signal.right.data(), signal.size(), true);
        return meter.read();
    }

    /** "-4.2": how the window prints what a band of this width loses in mono. */
    juce::String lossText (float widthDb)
    {
        const auto loss = 10.0 * std::log10 (1.0 + std::pow (10.0, 0.1 * static_cast<double> (widthDb)));
        return loss < 0.05 ? juce::String ("0.0") : minusSign() + juce::String (loss, 1);
    }

    const juce::String lowLatencyReason ("Phase works in Mastering only: it has to look ahead, and Low latency has no delay to look in.");
}

PROREF_TEST (phaseControlsMoveTheirParametersAndFollowThem)
{
    Window w;
    auto* amount = dynamic_cast<ui::KnobSlider*> (w.get (Panel::phaseId));
    auto* key = w.button (Panel::phaseOnId);
    CHECK (amount != nullptr && key != nullptr);

    if (amount == nullptr || key == nullptr)
        return;

    // As a session opens: 70 %, and off.
    CHECK_NEAR (amount->getValue(), 70.0, 0.01);
    CHECK_NEAR (w.value (params::id::phaseAmount), 70.0, 0.01);
    CHECK (! key->getToggleState() && w.value (params::id::phaseOn) < 0.5f);
    CHECK (amount->getTextFromValue (70.0) == "70 %");
    CHECK_NEAR (amount->getMinimum(), 0.0, 0.001);
    CHECK_NEAR (amount->getMaximum(), 100.0, 0.001);

    // The control moves the parameter.
    amount->setValue (80.0, juce::sendNotificationSync);
    CHECK_NEAR (w.value (params::id::phaseAmount), 80.0, 0.01);
    amount->setValue (amount->getValueFromText ("35"), juce::sendNotificationSync);
    CHECK_NEAR (w.value (params::id::phaseAmount), 35.0, 0.01);
    CHECK (amount->getTextFromValue (amount->getValue()) == "35 %");
    amount->keyPressed (juce::KeyPress (juce::KeyPress::upKey));
    CHECK_NEAR (w.value (params::id::phaseAmount), 36.0, 0.01);
    CHECK_NEAR (amount->getDoubleClickReturnValue(), 70.0, 0.01);

    w.click (Panel::phaseOnId);
    CHECK (key->getToggleState() && w.value (params::id::phaseOn) > 0.5f);

    // And follows it, set from outside.
    w.set (params::id::phaseAmount, 12.0f);
    CHECK_NEAR (amount->getValue(), 12.0, 0.01);
    w.set (params::id::phaseOn, 0.0f);
    CHECK (! key->getToggleState());

    // No other module's key has moved.
    CHECK (w.value (params::id::toneOn) > 0.5f && w.value (params::id::dynamicsOn) > 0.5f);

    // What they say of themselves.
    CHECK (amount->getTitle() == "Phase amount" && key->getTitle() == "Phase on" && w.losses()->getTitle() == "Mono loss per band");
    CHECK (amount->getTooltip() == "How readily Phase acts. At 100 % a sound is turned over once left and right cancel 3 dB of it, at 70 % 4.6 dB; "
                                   "lower settings leave more alone, 0 % leaves your mix as it is. What is turned is turned fully: this is not a blend.");
    CHECK (key->getTooltip() == "Switch the phase correction in and out, without a click and without the timing changing.");
    CHECK (amount->getHelpText() == amount->getTooltip() && key->getHelpText() == key->getTooltip());
}

PROREF_TEST (phaseCellIsDimmedInLowLatencyAndSaysWhy)
{
    Window w;
    auto* amount = dynamic_cast<ui::KnobSlider*> (w.get (Panel::phaseId));
    auto* key = dynamic_cast<ui::KeyButton*> (w.get (Panel::phaseOnId));
    auto* otherKey = dynamic_cast<ui::KeyButton*> (w.get (Panel::stereoOnId));
    auto* losses = w.losses();
    auto* latency = dynamic_cast<ui::Segmented*> (w.get (Panel::latencyModeId));
    CHECK (amount != nullptr && key != nullptr && otherKey != nullptr && losses != nullptr && latency != nullptr);

    if (amount == nullptr || key == nullptr || otherKey == nullptr || losses == nullptr || latency == nullptr)
        return;

    const auto knobWords = amount->getTooltip(), keyWords = key->getTooltip(), lossWords = losses->getTooltip();
    const auto lit = picture (*key);

    // Nothing is matched: the other modules' controls are dimmed, and Phase's are not. It needs
    // no reference.
    CHECK_NEAR (w.get (Panel::stereoId)->getAlpha(), 0.45, 0.001);

    const auto isLit = [&]
    {
        CHECK_NEAR (amount->getAlpha(), 1.0, 0.001);
        CHECK_NEAR (losses->getAlpha(), 1.0, 0.001);
        CHECK (pixelsThatDiffer (picture (*key), lit) == 0);
        CHECK (amount->getTooltip() == knobWords && key->getTooltip() == keyWords && losses->getTooltip() == lossWords);
    };

    isLit();
    CHECK (lossWords == "What each band loses when left and right are added to mono. Low band on the left. Play your mix to see it.");

    // Low latency. The parameter is what counts: the EQ's own thread has not been given its turn.
    w.processor.getState().getParameter (params::id::latencyMode)->setValueNotifyingHost (1.0f);
    w.panel()->refreshNow();
    CHECK_NEAR (amount->getAlpha(), 0.45, 0.001);
    CHECK_NEAR (losses->getAlpha(), 0.45, 0.001);
    CHECK (pixelsThatDiffer (picture (*key), lit) > 0);
    CHECK_MSG (pixelsThatDiffer (picture (*key), picture (*otherKey)) == 0 || otherKey->getToggleState() != key->getToggleState(), "a dimmed key looks another way than its neighbour");
    CHECK_MSG (amount->getTooltip() == lowLatencyReason, amount->getTooltip());
    CHECK_MSG (key->getTooltip() == lowLatencyReason, key->getTooltip());
    CHECK_MSG (losses->getTooltip() == lowLatencyReason, losses->getTooltip());
    CHECK (amount->getHelpText() == lowLatencyReason && key->getHelpText() == lowLatencyReason && losses->getDescription() == lowLatencyReason);

    // They move their parameters all the same.
    w.click (Panel::phaseOnId);
    CHECK (w.value (params::id::phaseOn) > 0.5f && key->getToggleState());
    amount->setValue (55.0, juce::sendNotificationSync);
    CHECK_NEAR (w.value (params::id::phaseAmount), 55.0, 0.01);
    w.click (Panel::phaseOnId);
    CHECK (w.value (params::id::phaseOn) < 0.5f);

    // And back. (A key that was clicked is down for a tenth of a second, and until it has been
    // drawn so.)
    for (int tries = 0; tries < 300 && key->isDown(); ++tries)
    {
        picture (*key);
        pump (10);
    }

    w.processor.getState().getParameter (params::id::latencyMode)->setValueNotifyingHost (0.0f);
    w.panel()->refreshNow();
    isLit();

    // The latency mode's two captions tell of Phase as well.
    CHECK_MSG (latency->getSegment (0)->getTooltip() == "Linear phase: the EQ and the band split change what they are asked to and nothing else, and Phase can work. "
                                                        "The plug-in is 256 ms late, which the host makes up for.", latency->getSegment (0)->getTooltip());
    CHECK_MSG (latency->getSegment (1)->getTooltip() == "Minimum phase: no delay at all, for tracking and mixing. The EQ and the band split shift phase as analogue filters would. "
                                                        "Phase does not work here.", latency->getSegment (1)->getTooltip());
}

PROREF_TEST (phaseBarsAreTheMetersOwnSums)
{
    // A bar is what the mono sum of its band is short of its two channels, worked out of the
    // band's side and mid as the meters measure them: read here by the same meter, of signals
    // whose loss is known.
    ui::PhaseView view;
    view.setGlassBounds ({ 10, 10, 52, 54 });
    CHECK (view.getGlassBounds() == juce::Rectangle<int> (10, 10, 52, 54));

    // The formula, against a sum of its own: a side of `a` and a mid of `b` keep b^2 of a^2 + b^2.
    for (const auto widthDb : { -90.0f, -30.0f, -12.0f, -3.0f, 0.0f, 2.12f, 9.0f, 30.0f })
    {
        const auto side = std::pow (10.0, 0.1 * static_cast<double> (widthDb));
        CHECK_NEAR (ui::PhaseView::monoLossDb (widthDb), -10.0 * std::log10 (1.0 / (1.0 + side)), 1.0e-4);
    }

    const auto noiseOf = [] (std::uint32_t seed) { return signals::noise (4 * 48000, seed); };
    auto same = noiseOf (1), one = noiseOf (2);
    same.right = same.left;
    std::fill (one.right.begin(), one.right.end(), 0.0f);

    struct Case { const char* name; signals::Stereo signal; double loss, within; int bar; };

    for (const auto& c : { Case { "both channels the same", same, 0.0, 0.001, 0 }, Case { "one channel", one, 3.01, 0.001, 9 },
                           Case { "unrelated", noiseOf (3), 3.01, 0.1, 9 } })
    {
        view.update (readingOf (c.signal), {}, false, false);

        for (int b = 0; b < ui::PhaseView::numBands; ++b)
        {
            CHECK_MSG (std::abs (static_cast<double> (view.getLoss (b)) - c.loss) <= c.within, c.name << ", band " << b + 1 << " loses " << view.getLoss (b) << " dB");
            const auto bar = view.getBarInGlass (b);
            CHECK_MSG (bar == (c.bar == 0 ? juce::Rectangle<int>() : juce::Rectangle<int> (6 + 11 * b, 8, 7, c.bar)), c.name << ", band " << b + 1 << ": " << bar.toString());
            CHECK (view.getTickInGlass (b).isEmpty());
        }
    }

    // A side 2.12 dB over its mid: 4.2 dB, 13 px. And a bar is full at 12 dB and over. (The words
    // take new figures once the last ones have stood their time.)
    view.update (widthsRead ({ 2.12f, 11.7f, 30.0f, -90.0f }), {}, false, false,
                 juce::Time::getMillisecondCounter() + ui::PhaseView::wordsStandMs);
    CHECK_NEAR (view.getLoss (0), 4.2, 0.02);
    CHECK_MSG (view.getBarInGlass (0) == juce::Rectangle<int> (6, 8, 7, 13), view.getBarInGlass (0).toString());
    CHECK (view.getBarInGlass (1) == juce::Rectangle<int> (17, 8, 7, 36) && view.getBarInGlass (2) == juce::Rectangle<int> (28, 8, 7, 36));
    CHECK (view.getBarInGlass (3).isEmpty());
    CHECK_MSG (view.getTooltip() == "Lost in mono, low to high: " + minusSign() + "4.2, " + minusSign() + "12.0, " + minusSign() + "30.0, 0.0 dB. Phase is off.", view.getTooltip());

    // With a repair: the bars are what is left behind it, and the ticks where the mix arrived. A
    // band with nothing to read has neither, and is two dashes.
    auto arriving = widthsRead ({ 2.12f, -7.0f, -11.5f, -16.0f }), after = widthsRead ({ -8.3f, -9.0f, -11.5f, -16.0f });
    arriving.hasWidth[3] = after.hasWidth[3] = false;
    view.update (arriving, after, false, true);
    CHECK_NEAR (view.getLoss (0), 0.6, 0.02);
    CHECK_NEAR (view.getTickLoss (0), 4.2, 0.02);
    CHECK (view.getBarInGlass (0) == juce::Rectangle<int> (6, 8, 7, 2));
    CHECK_MSG (view.getTickInGlass (0) == juce::Rectangle<int> (5, 8 + 13 - 2, 9, 2), view.getTickInGlass (0).toString());
    CHECK (view.getBarInGlass (3).isEmpty() && view.getTickInGlass (3).isEmpty());
    CHECK_MSG (view.getTooltip() == "Lost in mono, low to high: " + lossText (2.12f) + ", " + lossText (-7.0f) + ", " + lossText (-11.5f) + ", -- dB arriving; "
                                    + lossText (-8.3f) + ", " + lossText (-9.0f) + ", " + lossText (-11.5f) + ", -- dB after Phase.", view.getTooltip());

    // In Low latency there is no repair to show, whatever the key says.
    view.update (arriving, after, true, true);
    CHECK_NEAR (view.getLoss (0), 4.2, 0.02);
    CHECK (view.getTickInGlass (0).isEmpty());
    CHECK_MSG (view.getTooltip() == "Lost in mono, low to high: " + lossText (2.12f) + ", " + lossText (-7.0f) + ", " + lossText (-11.5f) + ", -- dB. " + lowLatencyReason, view.getTooltip());
}

PROREF_TEST (phaseFiguresStandLongEnoughToBeRead)
{
    // Over music some figure moves at nearly every look. A tooltip comes up only once its words have
    // stood for 600 ms, and the window that shows it looks about every 123 ms: words renewed at
    // every change would never be seen. The bars follow at every look all the same.
    using View = ui::PhaseView;
    CHECK (View::wordsStandMs >= 600 + 2 * 123);

    View view;
    constexpr int lookEveryMs = 33;
    auto now = juce::Time::getMillisecondCounter() + View::wordsStandMs;

    const auto readingAt = [] (int look)
    {
        return widthsRead ({ 2.0f + 0.1f * static_cast<float> (look % 40), -6.0f, -9.0f, -12.0f });
    };

    view.update (readingAt (0), readingAt (0), false, true, now);
    auto words = view.getTooltip();
    auto since = now;
    auto renewals = 0;

    for (int look = 1; look <= 900; ++look)     // half a minute
    {
        now += lookEveryMs;
        const auto reading = readingAt (look);
        view.update (reading, reading, false, true, now);
        CHECK_NEAR (view.getLoss (0), static_cast<double> (View::monoLossDb (reading.widthDb[0])), 1.0e-6);

        if (view.getTooltip() == words)
            continue;

        CHECK_MSG (now - since >= View::wordsStandMs, "the words stood for " << now - since << " ms");
        CHECK_MSG (now - since <= View::wordsStandMs + 2 * lookEveryMs, "new figures waited for " << now - since << " ms");
        words = view.getTooltip();
        since = now;
        ++renewals;
        CHECK_MSG (words == View::tooltipFor (reading, reading, false, true), words);
        CHECK (view.getDescription() == words);
    }

    CHECK_MSG (renewals >= 18 && renewals <= 20, renewals << " times new figures");

    // Another sentence does not wait: the key, the mode, and nothing to read any more.
    const auto last = readingAt (17);

    for (const auto& state : { std::array<bool, 3> { false, false, true }, std::array<bool, 3> { true, false, true },
                               std::array<bool, 3> { true, true, true }, std::array<bool, 3> { false, true, true },
                               std::array<bool, 3> { false, true, false }, std::array<bool, 3> { false, false, true } })
    {
        now += lookEveryMs;
        const auto reading = state[2] ? last : View::Reading {};
        view.update (reading, reading, state[0], state[1], now);
        CHECK_MSG (view.getTooltip() == View::tooltipFor (reading, reading, state[0], state[1]), view.getTooltip());
    }
}

PROREF_TEST (phaseBarsAreDrawnWhereTheySay)
{
    // Pictures of the glass: a lit bar is far brighter than its track, hangs from the top of it and
    // ends where it says; the tick is there, on the glass's own pixels, and nothing is painted past
    // the glass but its rim.
    ui::PhaseView view;
    view.setGlassBounds ({ 10, 10, 52, 54 });
    const auto resting = picture (view);
    view.update (widthsRead ({ 2.12f, 30.0f, -90.0f, -3.0f }), {}, false, false);
    const auto lit = picture (view);
    const juce::Rectangle<int> glass (ember::keyMargin, ember::keyMargin, 52, 54);
    const auto at = [&glass] (const juce::Image& image, int x, int y) { return brightnessOf (image.getPixelAt (glass.getX() + x, glass.getY() + y)); };

    for (int b = 0; b < ui::PhaseView::numBands; ++b)
    {
        const auto bar = view.getBarInGlass (b);
        const auto x = 6 + 11 * b + 3;

        if (bar.isEmpty())
        {
            CHECK_MSG (at (lit, x, 14) <= at (resting, x, 14) + 0.05f, "band " << b + 1 << " loses nothing and is lit");
            continue;
        }

        CHECK_MSG (at (lit, x, bar.getY() + 1) > at (resting, x, bar.getY() + 1) + 0.5f, "band " << b + 1 << " is not lit at its top");
        CHECK_MSG (at (lit, x, bar.getBottom() - 1) > at (resting, x, bar.getBottom() - 1) + 0.4f, "band " << b + 1 << " is not lit at its end");

        if (bar.getHeight() < 36)
            CHECK_MSG (at (lit, x, bar.getBottom() + 5) < at (resting, x, bar.getBottom() + 5) + 0.15f, "band " << b + 1 << " is lit past its end");
    }

    CHECK_MSG (changedOutside (resting, lit, glass.reduced (2, 0)) == 0, changedOutside (resting, lit, glass.reduced (2, 0)) << " pixels changed outside the bars' part of the glass");

    // The faint line at 3 dB, across an empty track.
    CHECK (at (resting, 9, 17) > at (resting, 9, 16) && at (resting, 9, 17) > at (resting, 9, 18));

    // The tick, over an otherwise dark track.
    view.update (widthsRead ({ 2.12f, -90.0f, -90.0f, -90.0f }), widthsRead ({ -90.0f, -90.0f, -90.0f, -90.0f }), false, true);
    const auto ticked = picture (view);

    for (const auto x : { 5, 9, 13 })
        for (const auto y : { 19, 20 })
            CHECK_MSG (ticked.getPixelAt (glass.getX() + x, glass.getY() + y) == ember::col::screenSoft, "the tick at " << x << ", " << y);

    CHECK (at (ticked, 9, 18) < 0.5f && at (ticked, 9, 21) < 0.5f && at (ticked, 4, 19) < 0.5f);
    CHECK (changedOutside (resting, ticked, glass.reduced (2, 0)) == 0);
}

PROREF_TEST (phaseTicksStandWhereTheMixArrived)
{
    // A mix whose bass is upside down, in Mastering with the Phase key on at 100 %, from the first
    // sample on. Beside it a module and a meter of the test's own are given the same audio.
    Window w;
    w.set (params::id::phaseAmount, 100.0f);
    w.set (params::id::phaseOn, 1.0f);
    auto* losses = w.losses();
    CHECK (losses != nullptr);

    if (losses == nullptr)
        return;

    constexpr int fed = 5 * 48000 / 512 * 512;
    const auto input = part (bassFault(), 0.0, static_cast<double> (fed) / rate);
    w.playAndLook (input);

    signals::Stereo repaired;
    {
        const juce::ScopedNoDenormals noDenormals;
        dsp::PhaseAlign module;
        module.prepare (rate, 512);
        module.setOn (true);
        module.setAmount (1.0f);
        repaired = phaselab::play (module, input);
    }

    // (Both as late as the plug-in plays them: a meter reads the last three seconds it was given.)
    const auto asLate = [] (const signals::Stereo& s)
    {
        signals::Stereo late;
        late.left.assign (6144, 0.0f);
        late.right.assign (6144, 0.0f);
        late.left.insert (late.left.end(), s.left.begin(), s.left.end() - 6144);
        late.right.insert (late.right.end(), s.right.begin(), s.right.end() - 6144);
        return late;
    };

    const auto after = readingOf (asLate (repaired)), arriving = readingOf (asLate (input));

    for (int b = 0; b < ui::PhaseView::numBands; ++b)
    {
        const auto n = static_cast<size_t> (b);
        CHECK (after.hasWidth[n] && arriving.hasWidth[n]);
        CHECK_MSG (std::abs (losses->getLoss (b) - ui::PhaseView::monoLossDb (after.widthDb[n])) <= 0.02f,
                   "band " << b + 1 << " loses " << losses->getLoss (b) << " dB after Phase, and by itself " << ui::PhaseView::monoLossDb (after.widthDb[n]));
        CHECK_MSG (std::abs (losses->getTickLoss (b) - ui::PhaseView::monoLossDb (arriving.widthDb[n])) <= 0.02f,
                   "band " << b + 1 << " loses " << losses->getTickLoss (b) << " dB arriving, and by itself " << ui::PhaseView::monoLossDb (arriving.widthDb[n]));
        CHECK (! losses->getTickInGlass (b).isEmpty());
    }

    const auto shorter = losses->getTickLoss (0) - losses->getLoss (0);
    CHECK_MSG (shorter >= 3.0f, "the low band loses " << losses->getLoss (0) << " dB where " << losses->getTickLoss (0) << " arrive");
    std::printf ("    the bass upside down: %.1f dB lost arriving, %.1f dB after Phase\n", static_cast<double> (losses->getTickLoss (0)), static_cast<double> (losses->getLoss (0)));

    const auto meters = [&w] { return w.processor.getAnalysis().getMeters(); };
    const auto isTheMixAsItArrives = [&] (const char* when)
    {
        for (int b = 0; b < ui::PhaseView::numBands; ++b)
        {
            const auto n = static_cast<size_t> (b);
            CHECK_MSG (std::abs (losses->getLoss (b) - ui::PhaseView::monoLossDb (meters().arriving.widthDb[n])) < 1.0e-4f, when << ", band " << b + 1);
            CHECK_MSG (losses->getTickInGlass (b).isEmpty(), when << ", band " << b + 1 << " has a tick");
        }

        CHECK_MSG (losses->getLoss (0) > 3.0f, when << ": the low band loses " << losses->getLoss (0) << " dB");
    };

    // Bypassed, nothing is repaired: once the meters have heard no more of the repair, every bar
    // ends on its tick.
    w.set (params::id::bypass, 1.0f);
    w.playAndLook (part (bassFault(), 5.0, 4.0));

    for (int b = 0; b < ui::PhaseView::numBands; ++b)
        CHECK_MSG (losses->getBarInGlass (b).getHeight() == losses->getTickInGlass (b).getBottom() - 8,
                   "bypassed, band " << b + 1 << ": the bar " << losses->getBarInGlass (b).toString() << ", the tick " << losses->getTickInGlass (b).toString());

    CHECK (losses->getLoss (0) > 3.0f);
    w.set (params::id::bypass, 0.0f);

    // The key off: no tick, and the bars are my mix as it arrives.
    w.set (params::id::phaseOn, 0.0f);
    w.playAndLook (part (bassFault(), 4.0, 4.0));
    isTheMixAsItArrives ("the key off");

    // Low latency, the key on again: the same.
    w.set (params::id::phaseOn, 1.0f);
    w.set (params::id::latencyMode, 1.0f);
    w.processor.getTone().update();
    w.playAndLook (part (bassFault(), 4.0, 4.0));
    isTheMixAsItArrives ("Low latency");
}

PROREF_TEST (phaseBarsGoDarkWhenTheHostStopsCalling)
{
    Window w;
    auto* losses = w.losses();
    CHECK (losses != nullptr);

    if (losses == nullptr)
        return;

    const auto lit = [&losses]
    {
        for (int b = 0; b < ui::PhaseView::numBands; ++b)
            if (losses->getLoss (b) >= 0.0f)
                return true;

        return false;
    };

    // A quarter of a second after the last block the window saw: a look that ends before that
    // finds the bars lit, one that begins after it finds them dark, whatever this machine is
    // kept busy with on the way.
    static constexpr juce::uint32 quarterSecond = 250;
    CHECK (! lit());
    w.feed (part (bassFault(), 0.0, 1.0));
    const auto before = juce::Time::getMillisecondCounter();
    w.panel()->refreshNow();
    const auto seen = juce::Time::getMillisecondCounter();
    CHECK (lit() && losses->getLoss (0) > 3.0f);

    for (int tries = 0; tries < 1500 && lit(); ++tries)
    {
        pump (4);
        const auto begun = juce::Time::getMillisecondCounter();
        w.panel()->refreshNow();
        CHECK_MSG (! lit() || begun - seen <= quarterSecond, "the host has stopped, and the bars are lit after " << begun - seen << " ms");
    }

    const auto darkAfter = juce::Time::getMillisecondCounter() - before;
    CHECK_MSG (! lit() && darkAfter >= quarterSecond, "the bars were dark " << darkAfter << " ms after the last block");
    CHECK (losses->getTooltip().endsWith ("Play your mix to see it."));
    std::printf ("    the host stops: the bars are dark after %d ms\n", static_cast<int> (darkAfter));

    // What the meters read is what it was: it is the window that let go of it. With the first
    // block the host plays the bars are back.
    CHECK (w.processor.getAnalysis().getMeters().arriving.hasWidth[0]);
    w.playAndLook (part (bassFault(), 1.0, 0.02));
    CHECK (lit());
}

PROREF_TEST (phaseBarsAskToBeDrawnWhenWhatIsSeenChanges)
{
    ui::PhaseView view;
    view.setGlassBounds ({ 10, 10, 52, 54 });
    view.setVisible (true);
    auto* asked = new AskedToDraw();
    view.setCachedComponentImage (asked);       // the view owns it
    asked->since();

    /** The view as a window paints it: all of it, so that the bars count as drawn. */
    const auto draw = [&view]
    {
        juce::Image image (juce::Image::ARGB, view.getWidth(), view.getHeight(), true);
        juce::Graphics g (image);
        view.paint (g);
    };

    const auto bars = view.getBarsBounds() - view.getPosition();
    CHECK (bars == juce::Rectangle<int> (ember::keyMargin + 2, ember::keyMargin, 48, 54));
    draw();

    // Nothing to read, and still nothing.
    view.update ({}, {}, false, false);
    CHECK (asked->since() == 0);

    // A reading comes, even one of nothing lost (the number comes with it), and stands.
    auto reading = widthsRead ({ -90.0f, -90.0f, -90.0f, -90.0f });
    view.update (reading, {}, false, false);
    CHECK (asked->since() == 1 && ! asked->whole && asked->last == bars);
    draw();
    view.update (reading, {}, false, false);
    CHECK (asked->since() == 0);

    // By less than a tenth of a dB, over and over: only when it has come to a tenth in all.
    reading.widthDb[1] = 0.0f;                  // 3.01 dB lost
    view.update (reading, {}, false, false);
    CHECK (asked->since() == 1);
    draw();
    reading.widthDb[1] = 0.12f;                 // 3.07
    view.update (reading, {}, false, false);
    CHECK (asked->since() == 0);
    reading.widthDb[1] = 0.24f;                 // 3.13
    view.update (reading, {}, false, false);
    CHECK (asked->since() == 1 && asked->last == bars);
    draw();

    // The repair in: the ticks come. A tick that moves, and the bar not. The repair out: they go.
    view.update (reading, reading, false, true);
    CHECK (asked->since() == 1);
    draw();
    auto arriving = reading;
    arriving.widthDb[2] = -3.0f;
    view.update (arriving, reading, false, true);
    CHECK (asked->since() == 1);
    draw();
    view.update (reading, reading, false, false);
    CHECK (asked->since() == 1);
    draw();

    // And dark.
    view.update ({}, {}, false, false);
    CHECK (asked->since() == 1);
}

PROREF_TEST (metersShowTheCorrelationAsTheMixArrives)
{
    using Meters = ui::MetersView;
    const auto minus = minusSign();

    // The view by itself: the number at the right end of the caption's line, and a notch 3 px wide
    // and 4 high over A's bar, where A's marker would stand.
    {
        ui::Skin skin;
        Meters view (skin);
        view.setBounds (0, 0, 256, 436);
        CHECK (view.getDescription() == "Loudness, range, true peak, width and correlation of your mix and of the reference, and the correlation of your mix as it arrives.");
        CHECK (view.getArrivingReading() == "IN --" && view.getArrivingNotch().isEmpty());
        const auto nothing = picture (view);

        view.setVisible (true);
        auto* asked = new AskedToDraw();
        view.setCachedComponentImage (asked);
        engine::MeterSnapshot snapshot;
        snapshot.arriving.hasCorrelation = true;

        struct Case { float correlation; juce::String text; int offset; };

        for (const auto& c : { Case { 1.0f, "IN +1.00", 161 }, Case { -1.0f, "IN " + minus + "1.00", 0 }, Case { 0.0f, "IN 0.00", 81 }, Case { 0.42f, "IN +0.42", 114 } })
        {
            snapshot.arriving.correlation = c.correlation;
            asked->since();
            view.update (snapshot);
            CHECK (asked->since() == 1);
            CHECK_MSG (view.getArrivingReading() == c.text, view.getArrivingReading());
            CHECK_MSG (view.getArrivingNotch() == juce::Rectangle<int> (20 + c.offset, 363, 3, 4), c.text << ": " << view.getArrivingNotch().toString());
            CHECK (view.getCorrelationMarker (false).isEmpty());
            view.update (snapshot);
            CHECK (asked->since() == 0);
        }

        view.setCachedComponentImage (nullptr);
        const auto read = picture (view);
        const auto notch = view.getArrivingNotch();
        const auto row = view.getRowBounds (Meters::correlation);
        CHECK (brightnessOf (read.getPixelAt (notch.getCentreX(), notch.getCentreY())) > brightnessOf (nothing.getPixelAt (notch.getCentreX(), notch.getCentreY())) + 0.3f);

        // Nothing but the notch and the number: the last 60 px before the row's free end.
        auto elsewhere = 0;

        for (int y = 0; y < read.getHeight(); ++y)
            for (int x = 0; x < read.getWidth(); ++x)
                if (read.getPixelAt (x, y) != nothing.getPixelAt (x, y) && ! notch.contains (x, y)
                    && ! juce::Rectangle<int> (row.getRight() - 16 - 60, row.getY() + 2, 61, 20).contains (x, y))
                    ++elsewhere;

        CHECK_MSG (elsewhere == 0, elsewhere << " pixels outside the notch and the number differ");
    }

    // And measured, through the plug-in. With nothing at work in it, what arrives is what leaves.
    const auto steady = [] (double right)
    {
        auto s = signals::noise (3 * 48000, 4);

        for (size_t n = 0; n < s.left.size(); ++n)
            s.right[n] = static_cast<float> (right) * s.left[n];

        return s;
    };

    struct Case { const char* name; signals::Stereo signal; float wanted, within; };

    for (const auto& c : { Case { "the same", steady (1.0), 1.0f, 0.001f }, Case { "upside down", steady (-1.0), -1.0f, 0.001f },
                           Case { "unrelated", signals::noise (3 * 48000, 5), 0.0f, 0.02f } })
    {
        Window w;
        w.playAndLook (c.signal);
        const auto meters = w.processor.getAnalysis().getMeters();
        CHECK_MSG (meters.arriving.hasCorrelation && std::abs (meters.arriving.correlation - c.wanted) <= c.within, c.name << " reads " << meters.arriving.correlation);
        CHECK_MSG (std::abs (meters.arriving.correlation - meters.mineStereo.correlation) <= 0.02f,
                   c.name << ": " << meters.arriving.correlation << " arrives, " << meters.mineStereo.correlation << " leaves");
        CHECK (w.meters()->getArrivingReading() == "IN " + ui::formatSigned (meters.arriving.correlation, 2));

        // Silence has no reading.
        signals::Stereo silence;
        silence.left.assign (48000, 0.0f);
        silence.right.assign (48000, 0.0f);
        w.playAndLook (silence);
        CHECK (w.meters()->getArrivingReading() == "IN --" && w.meters()->getArrivingNotch().isEmpty());
    }

    // A bass upside down with Phase at work: my mix leaves better than it arrives, and A's marker
    // stands to the right of the notch.
    Window w;
    w.set (params::id::phaseAmount, 100.0f);
    w.set (params::id::phaseOn, 1.0f);
    w.playAndLook (part (bassFault(), 0.0, 6.0));
    const auto meters = w.processor.getAnalysis().getMeters();
    CHECK_MSG (meters.mineStereo.correlation > meters.arriving.correlation + 0.4f,
               meters.arriving.correlation << " arrives, " << meters.mineStereo.correlation << " leaves");
    CHECK_MSG (w.meters()->getCorrelationMarker (false).getX() > w.meters()->getArrivingNotch().getRight(),
               "the notch " << w.meters()->getArrivingNotch().toString() << ", A's marker " << w.meters()->getCorrelationMarker (false).toString());
    std::printf ("    the bass upside down, Phase on: %+.2f arrives, %+.2f leaves\n", static_cast<double> (meters.arriving.correlation), static_cast<double> (meters.mineStereo.correlation));
}

PROREF_TEST (windowSaysWhenPhaseChangedSinceTheMatch)
{
    Window w;
    const juce::String again ("PHASE CHANGED: MATCH AGAIN"), held ("STEREO: HELD MONO-SAFE");
    const auto shows = [&w] (const juce::String& phaseLine, const juce::String& stereoLine, const char* when)
    {
        w.panel()->refreshNow();
        CHECK_MSG (w.panel()->getPhaseLine() == phaseLine, when << ": the phase line is '" << w.panel()->getPhaseLine() << "'");
        CHECK_MSG (w.panel()->getStereoLine() == stereoLine, when << ": the stereo line is '" << w.panel()->getStereoLine() << "'");
    };

    shows ({}, {}, "nothing matched");
    w.set (params::id::phaseOn, 1.0f);
    shows ({}, {}, "nothing matched, Phase on");
    w.set (params::id::phaseOn, 0.0f);

    // MATCH with the Phase key off, and a stereo line that has something to say.
    matchStereo (w);
    const auto asked = stereoBand (Reason::matched, 1.0f, 1.0f);
    const auto answer = stereoAnswer ({ stereoBand (Reason::matched, -1.0f, -1.0f), asked, asked, stereoBand (Reason::ceiling, 2.9f, 5.8f, -6.0f) });
    giveStereo (w, answer);
    shows ({}, held, "matched");
    const auto roomBeside = w.panel()->getMatchReadoutRoom();

    // The key on: another setting than the match was made for. The Amount at nothing is none.
    w.set (params::id::phaseOn, 1.0f);
    shows (again, {}, "the key on");
    CHECK_NEAR (w.panel()->getMatchReadoutRoom(), roomBeside, 0.01);

    // Painted at the glass's right end: another picture than the stereo line's there, and the same
    // one in the rest of the glass.
    {
        const auto glass = [&w] { return picture (*w.panel()).getClippedImage (Panel::getMatchReadoutBounds()); };
        w.panel()->refreshNow();
        const auto withPhase = glass();
        w.set (params::id::phaseOn, 0.0f);
        w.panel()->refreshNow();
        const auto withStereo = glass();
        w.set (params::id::phaseOn, 1.0f);
        const auto room = withPhase.getBounds().withTrimmedRight (12).removeFromRight (Panel::stereoLineRoom);
        CHECK (pixelsThatDiffer (withPhase, withStereo) > 300);
        CHECK_MSG (changedOutside (withPhase, withStereo, room) == 0, changedOutside (withPhase, withStereo, room) << " pixels beside the line's room differ");
    }

    w.set (params::id::phaseAmount, 0.0f);
    shows ({}, held, "the key on, the Amount at 0 %");
    w.set (params::id::phaseAmount, 55.0f);
    shows (again, {}, "the Amount moved");
    w.set (params::id::phaseOn, 0.0f);
    shows ({}, held, "the key off again");

    // Low latency has no Phase, and the line belongs to the modules the match is played by.
    w.set (params::id::phaseOn, 1.0f);
    shows (again, {}, "the key on once more");
    w.set (params::id::latencyMode, 1.0f);
    shows ({}, held, "Low latency");
    w.set (params::id::latencyMode, 0.0f);
    shows (again, {}, "Mastering again");
    w.set (params::id::dynamicsOn, 0.0f);
    shows (again, {}, "Dynamics off");
    w.set (params::id::stereoOn, 0.0f);
    shows ({}, held, "Dynamics and Stereo off");
    w.set (params::id::stereoOn, 1.0f);
    shows (again, {}, "Stereo on");

    // A press of MATCH: no line while it is being solved (that thread is stopped here, so that the
    // moment lasts until this test ends it), and none after.
    w.set (params::id::dynamicsOn, 1.0f);
    w.processor.getDynamics().shutdown();
    w.click (Panel::matchId);
    w.panel()->refreshNow();
    CHECK (w.processor.getDynamics().getView().solving && w.panel()->getPhaseLine().isEmpty());
    w.processor.getDynamics().update();
    w.panel()->refreshNow();
    CHECK (w.processor.getDynamics().getView().matched && ! w.processor.getDynamics().getView().solving);
    CHECK_MSG (w.panel()->getPhaseLine().isEmpty(), "matched with Phase on, and the line says '" << w.panel()->getPhaseLine() << "'");

    // The setting moved again; and a note has the glass to itself.
    w.set (params::id::phaseAmount, 90.0f);
    w.panel()->refreshNow();
    CHECK (w.panel()->getPhaseLine() == again);
    w.click (Panel::clearId);
    w.click (Panel::matchId);
    w.panel()->refreshNow();
    CHECK_MSG (w.panel()->isMatchReadoutANote(), "the read-out says '" << w.panel()->getMatchReadout() << "'");
    CHECK (w.panel()->getPhaseLine().isEmpty() && w.panel()->getStereoLine().isEmpty());

    // CLEAR MATCH: nothing to match again.
    w.click (Panel::matchClearId);
    CHECK (w.panel()->getPhaseLine().isEmpty());
}

//==============================================================================
// The coherence lane.

namespace
{
    /** How left and right agree, the same at every frequency. */
    dsp::CoherenceReading agreementOf (float agreement, float weight = 1.0f)
    {
        dsp::CoherenceReading reading;
        reading.valid = true;
        reading.agreement.fill (agreement);
        reading.weight.fill (weight);
        return reading;
    }
}

PROREF_TEST (coherenceLaneShowsHowTheChannelsAgree)
{
    ui::Skin skin;
    ui::AnalyzerView view (skin);
    view.setBounds (28, 110, 792, 220);

    // 28 px along the foot of the glass, as wide as the plot over it and on its frequency axis,
    // 6 px under it, with the axis's numbers under both.
    auto& lane = view.getCoherenceLane();
    CHECK_MSG (lane.getBounds() == juce::Rectangle<int> (42, 166, 732, 28), lane.getBounds().toString());
    CHECK (juce::roundToInt (view.xOfFrequency (20.0)) == lane.getX() && juce::roundToInt (view.xOfFrequency (20000.0)) == lane.getRight());
    CHECK (view.getRegionHandle (true).getBottom() == lane.getY() - 6);
    CHECK (lane.isVisible() && lane.getTitle() == "Coherence" && lane.getDescription().isNotEmpty());

    auto* tooltip = dynamic_cast<juce::TooltipClient*> (&lane);
    CHECK (tooltip != nullptr);

    if (tooltip != nullptr)
        for (const auto* word : { "the same", "nothing in common", "upside down", "lost in mono", "White is your mix, after Phase", "the reference", "Quiet sounds fade" })
            CHECK_MSG (tooltip->getTooltip().contains (word), "the tooltip does not say '" << word << "'");

    CHECK (view.yOfCoherence (1.0f) < view.yOfCoherence (0.0f) && view.yOfCoherence (0.0f) < view.yOfCoherence (-1.0f));
    CHECK (lane.getBounds().toFloat().contains (100.0f, view.yOfCoherence (1.0f)) && lane.getBounds().toFloat().contains (100.0f, view.yOfCoherence (-1.0f)));

    const auto empty = picture (view);
    engine::SpectrumSnapshot snapshot;
    snapshot.mineLive.fill (dsp::LiveTrace::floorDb);
    snapshot.referenceLive.fill (dsp::LiveTrace::floorDb);

    // (Between the lines of the frequency axis, and clear of the lane's name at its right end.)
    static constexpr int column = 300;

    const auto shownWith = [&] (const dsp::CoherenceReading& mine, const dsp::CoherenceReading& theirs = {})
    {
        snapshot.mineCoherence = mine;
        snapshot.referenceCoherence = theirs;
        view.update (snapshot);
        return picture (view);
    };

    const auto litAt = [&] (const juce::Image& image, float agreement)
    {
        const auto y = static_cast<int> (std::floor (view.yOfCoherence (agreement)));
        return brightnessOf (image.getPixelAt (column, y)) - brightnessOf (empty.getPixelAt (column, y));
    };

    // +1 along the top, 0 on the middle line, -1 along the bottom: a line there and nowhere else.
    for (const auto agreement : { 1.0f, 0.5f, -0.6f, -1.0f })
    {
        const auto image = shownWith (agreementOf (agreement));
        CHECK_MSG (litAt (image, agreement) > 0.4f, agreement << " is not drawn in its place");
        CHECK_MSG (litAt (image, agreement > 0.0f ? -0.8f : 0.8f) < 0.05f, agreement << " is drawn on the other side");
        CHECK_MSG (changedOutside (empty, image, lane.getBounds()) == 0, changedOutside (empty, image, lane.getBounds()) << " pixels changed outside the lane");

        // What lies under the middle line is filled, in the warm colour that warns; over it nothing is.
        const auto half = image.getPixelAt (column, static_cast<int> (std::floor (view.yOfCoherence (0.5f * agreement))));
        const auto filled = half.getRed() > half.getBlue() + 40;
        CHECK_MSG (filled == (agreement < 0.0f), agreement << ": between the line and the middle it is " << half.toString());
    }

    // A quiet sound's line is faint, and one too quiet to read is not there.
    const auto full = litAt (shownWith (agreementOf (0.5f, 1.0f)), 0.5f), faint = litAt (shownWith (agreementOf (0.5f, 0.25f)), 0.5f);
    CHECK_MSG (faint > 0.05f && faint < 0.5f * full, "the line is lit by " << full << ", and a quarter of it by " << faint);
    CHECK (pixelsThatDiffer (shownWith (agreementOf (0.5f, 0.0f)), empty) == 0);
    CHECK (pixelsThatDiffer (shownWith ({}), empty) == 0);

    float agreement = 0.0f, weight = 0.0f;
    CHECK (! view.getCoherenceAt (100.0, false, agreement, weight));

    // By frequency: the bass upside down, the rest not.
    auto split = agreementOf (0.9f);

    for (int i = 0; i < dsp::gridPoints && dsp::gridFrequency (i) < 150.0; ++i)
        split.agreement[static_cast<size_t> (i)] = -0.9f;

    shownWith (split);
    CHECK (view.getCoherenceAt (60.0, false, agreement, weight) && std::abs (agreement + 0.9f) < 0.001f);
    CHECK (view.getCoherenceAt (1000.0, false, agreement, weight) && std::abs (agreement - 0.9f) < 0.001f);

    // The reference's: only while there is a reference, in its own colour, and dim while it is
    // stopped. My mix's line lies over it.
    CHECK (pixelsThatDiffer (shownWith ({}, agreementOf (0.5f)), empty) == 0);
    CHECK (! view.getCoherenceAt (100.0, true, agreement, weight));

    reference::Profile profile;
    profile.valid = true;
    profile.mean.fill (1.0e-9f);
    profile.low = profile.high = profile.mean;
    view.setReference (profile);
    const auto referenceAlone = shownWith ({});
    const auto y = static_cast<int> (std::floor (view.yOfCoherence (0.5f)));
    const auto stopped = shownWith ({}, agreementOf (0.5f)).getPixelAt (column, y);
    snapshot.referencePlaying = true;
    const auto playing = shownWith ({}, agreementOf (0.5f)).getPixelAt (column, y);
    CHECK (view.getCoherenceAt (100.0, true, agreement, weight) && std::abs (agreement - 0.5f) < 0.001f);
    CHECK_MSG (playing.getRed() > playing.getBlue() + 60 && playing.getRed() > 120, "the reference's line is " << playing.toString());
    CHECK_MSG (brightnessOf (stopped) < 0.75f * brightnessOf (playing) && brightnessOf (stopped) > brightnessOf (referenceAlone.getPixelAt (column, y)) + 0.1f,
               "the reference's line is " << stopped.toString() << " stopped and " << playing.toString() << " playing");
    const auto both = shownWith (agreementOf (0.5f), agreementOf (0.5f)).getPixelAt (column, y);
    CHECK_MSG (both.getBlue() > playing.getBlue() + 60, "over the reference's line mine is " << both.toString());
}

PROREF_TEST (coherenceLaneAsksToBeDrawnWhenItChanges)
{
    ui::Skin skin;
    ui::AnalyzerView view (skin);
    view.setBounds (28, 110, 792, 220);
    view.setVisible (true);
    auto* asked = new AskedToDraw();
    view.setCachedComponentImage (asked);

    engine::SpectrumSnapshot snapshot;
    view.update (snapshot);
    asked->since();
    view.update (snapshot);
    CHECK (asked->since() == 0);

    for (auto* reading : { &snapshot.mineCoherence, &snapshot.referenceCoherence })
    {
        *reading = agreementOf (0.5f);
        view.update (snapshot);
        CHECK (asked->since() >= 1);
        view.update (snapshot);
        CHECK (asked->since() == 0);
        reading->agreement[100] = 0.4f;
        view.update (snapshot);
        CHECK (asked->since() >= 1);
    }
}

PROREF_TEST (coherenceLaneKeepsItsNameReadable)
{
    // A mix with one channel upside down fills the strip that warns from end to end, where the
    // lane's name is. Its letters are still far brighter than what is round them, wherever my line
    // runs. (Drawn under the fill they were 1.3 to 1.6 times as bright, which cannot be read.)
    ui::Skin skin;
    ui::AnalyzerView view (skin);
    view.setBounds (28, 110, 792, 220);
    const auto empty = picture (view);
    const auto lane = view.getCoherenceLane().getBounds();
    const auto width = juce::roundToInt (skin.getTextWidth (ui::TextRole::tick, "COHERENCE"));
    const juce::Rectangle<int> name (lane.getRight() - 5 - width, lane.getBottom() - 11, width, 8);

    // Which pixels are the letters': the brightest in an empty lane. Against those that are not.
    auto darkest = 1.0f, brightest = 0.0f;

    for (int y = name.getY(); y < name.getBottom(); ++y)
        for (int x = name.getX(); x < name.getRight(); ++x)
        {
            darkest = std::min (darkest, brightnessOf (empty.getPixelAt (x, y)));
            brightest = std::max (brightest, brightnessOf (empty.getPixelAt (x, y)));
        }

    const auto standsOut = [&] (const juce::Image& image)
    {
        auto letters = 0.0f, rest = 0.0f;
        auto numLetters = 0, numRest = 0;

        for (int y = name.getY(); y < name.getBottom(); ++y)
            for (int x = name.getX(); x < name.getRight(); ++x)
            {
                const auto was = (brightnessOf (empty.getPixelAt (x, y)) - darkest) / (brightest - darkest);

                if (was > 0.7f)
                {
                    letters += brightnessOf (image.getPixelAt (x, y));
                    ++numLetters;
                }
                else if (was < 0.15f)
                {
                    rest += brightnessOf (image.getPixelAt (x, y));
                    ++numRest;
                }
            }

        CHECK (numLetters > 20 && numRest > 20 && rest > 0.0f);
        return letters * static_cast<float> (numRest) / (std::max (0.001f, rest) * static_cast<float> (std::max (1, numLetters)));
    };

    engine::SpectrumSnapshot snapshot;
    snapshot.mineLive.fill (dsp::LiveTrace::floorDb);
    snapshot.referenceLive.fill (dsp::LiveTrace::floorDb);

    for (const auto agreement : { -0.2f, -0.4f, -0.6f, -0.8f, -1.0f })
    {
        snapshot.mineCoherence = agreementOf (agreement);
        view.update (snapshot);
        const auto ratio = standsOut (picture (view));
        std::printf ("    my mix at %+.1f: the name is %.2f times as bright as what is round it\n", static_cast<double> (agreement), static_cast<double> (ratio));
        CHECK_MSG (ratio > 1.6f, "with my mix at " << agreement << " the name is " << ratio << " times as bright as what is round it");
    }
}

PROREF_TEST (coherenceLaneShowsTheRepair)
{
    // A bass that is upside down lies under the middle of the lane; once Phase has turned it, its
    // line has come up over it, because my mix is read behind the repair. The reference beside it is in
    // order, and keeps its line while it is stopped.
    Window w;
    w.load (0, "song.wav", soundMix());
    w.set (params::id::listenB, 1.0f);
    w.playAndLook (part (bassFault(), 0.0, 4.0));
    auto* view = w.analyzer();

    const auto at = [view] (double hertz, bool ofReference)
    {
        float agreement = 0.0f, weight = 0.0f;
        return view->getCoherenceAt (hertz, ofReference, agreement, weight) ? agreement : -2.0f;
    };

    const auto broken = at (60.0, false), theirs = at (60.0, true);
    CHECK_MSG (broken > -1.5f && broken < -0.35f, "the bass reads " << broken);     // (the kick drum, which is in order, is in it)
    CHECK_MSG (theirs > 0.9f, "the reference's bass reads " << theirs);
    CHECK (std::abs (at (8000.0, false) - at (8000.0, true)) < 0.2f);

    // My mix heard, the reference stopped: its line stays.
    w.set (params::id::listenB, 0.0f);
    w.set (params::id::phaseAmount, 100.0f);
    w.set (params::id::phaseOn, 1.0f);
    w.playAndLook (part (bassFault(), 4.0, 8.0));
    const auto mended = at (60.0, false);
    CHECK_MSG (mended > 0.6f, "with Phase on the bass reads " << mended);
    CHECK (at (60.0, true) > 0.9f);
    std::printf ("    60 Hz: %+.2f as it arrives, %+.2f behind Phase, the reference %+.2f\n", static_cast<double> (broken), static_cast<double> (mended), static_cast<double> (theirs));

    // Low latency has no repair, and the lane shows the mix as it is.
    w.set (params::id::latencyMode, 1.0f);
    w.processor.getTone().update();
    w.playAndLook (part (bassFault(), 0.0, 4.0));
    CHECK_MSG (std::abs (at (60.0, false) - broken) < 0.05f, "in Low latency the bass reads " << at (60.0, false));

    // Another region, or another reference, has not been heard yet: its line is not the one of
    // what played before.
    w.processor.getReferences().setRegion (0, { 2.0, 9.0 });

    for (int tries = 0; tries < 500 && at (60.0, true) > -1.5f; ++tries)
    {
        pump (10);
        w.panel()->refreshNow();
    }

    CHECK_MSG (at (60.0, true) < -1.5f, "a region that has not played reads " << at (60.0, true));

    // A window that opens starts from nothing: once the measuring has seen that the old one went
    // and that there is a new one.
    w.close();
    w.feed (part (bassFault(), 4.0, 1.0));
    w.processor.getAnalysis().drain();
    w.open();
    w.processor.getAnalysis().drain();
    w.panel()->refreshNow();
    view = w.analyzer();
    CHECK (at (60.0, false) < -1.5f);
}

PROREF_TEST (coherenceIsUnderThePointerToo)
{
    // The lane takes the pointer for its tooltip, and hands its place on: the hairline and the
    // figures at the head of the analyzer are those of the frequency under it.
    Window w;
    w.playAndLook (part (bassFault(), 0.0, 4.0));
    auto* view = w.analyzer();
    auto& lane = view->getCoherenceLane();
    const auto before = picture (*view);
    lane.mouseMove (mouseAt (lane, 200.0f, 200.0f, false));
    const auto hovered = picture (*view);
    const auto x = lane.getX() + 200;
    CHECK (before.getPixelAt (x, lane.getY() + 3) != hovered.getPixelAt (x, lane.getY() + 3) && before.getPixelAt (x, 100) != hovered.getPixelAt (x, 100));
    CHECK (pixelsThatDiffer (before, hovered, 30) > 100);
    lane.mouseExit (mouseAt (lane, 200.0f, 200.0f, false));
    CHECK (pixelsThatDiffer (before, picture (*view)) == 0);

    // It runs through the lane too while there is no line of mine in it.
    w.close();
    w.processor.getAnalysis().drain();          // the measuring sees that the window has gone
    w.open();
    w.processor.getAnalysis().drain();          // and that there is a new one
    w.panel()->refreshNow();
    view = w.analyzer();
    float agreement = 0.0f, weight = 0.0f;
    CHECK (! view->getCoherenceAt (60.0, false, agreement, weight));
    const auto empty = picture (*view);
    auto& newLane = view->getCoherenceLane();
    newLane.mouseMove (mouseAt (newLane, 200.0f, 200.0f, false));
    const auto crossed = picture (*view);

    for (int y = newLane.getY(); y < newLane.getBottom(); ++y)
        CHECK_MSG (empty.getPixelAt (x, y) != crossed.getPixelAt (x, y), "no hairline in row " << y - newLane.getY() << " of an empty lane");
}
