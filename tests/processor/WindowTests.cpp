// The referencing window, driven as a user drives it: every control is there, named and inside
// the window; the switches move their parameters and follow them; the waveform chooses the region
// and the place to play from; the meters and the analyzer show what was measured; files dropped on
// the window land in the slots; and the strip along the foot says what MATCH made of the tone and
// of the dynamics, and shows what the dynamics do.

#include "TestFramework.h"
#include "dsp/Dynamic.h"
#include "processor/PlugIn.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "engine/DynamicsMatch.h"
#include "ui/BandGainView.h"
#include "ui/Editor.h"
#include "ui/Knob.h"
#include "ui/ReferencingPanel.h"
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
}

//==============================================================================
PROREF_TEST (windowHasEveryControlNamedAndInPlace)
{
    Window w;

    juce::StringArray ids { Panel::listenAId, Panel::listenBId, Panel::levelMatchId, Panel::monitorId, Panel::analyzerId,
                            Panel::waveformId, Panel::metersId, Panel::playId, Panel::playModeId, Panel::findLoudestId,
                            Panel::loadId, Panel::clearId, Panel::trimId, Panel::toneId, Panel::toneOnId, Panel::toneSmoothId,
                            Panel::dynamicsId, Panel::dynamicsOnId, Panel::dynamicsGainId,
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

    // Reset starts A's integrated loudness afresh.
    w.set (params::id::listenB, 0.0f);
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

    // Smooth and the latency mode.
    auto* smooth = dynamic_cast<ui::Segmented*> (w.get (Panel::toneSmoothId));
    auto* latency = dynamic_cast<ui::Segmented*> (w.get (Panel::latencyModeId));
    CHECK (smooth != nullptr && latency != nullptr);

    if (smooth != nullptr && latency != nullptr)
    {
        CHECK (smooth->getSelected() == 2);
        smooth->getSegment (0)->triggerClick();
        pump (30);
        CHECK_NEAR (w.value (params::id::toneSmooth), 0.0, 0.01);
        w.set (params::id::toneSmooth, 4.0f);
        CHECK (smooth->getSelected() == 4);

        // Mastering as a session opens: the plug-in is as late as the window says.
        CHECK (latency->getSelected() == 0);
        CHECK (w.processor.getLatencySamples() == 6142);
        CHECK (w.panel()->getLatencyReadout() == "128 ms");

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
        CHECK (latencyBecomes (6142));
        CHECK (w.panel()->getLatencyReadout() == "128 ms");
    }
}

PROREF_TEST (masteringSaysHowLateItIsAtTheSessionsRate)
{
    // The read-out beside the latency mode and what the Mastering segment says of itself (its
    // tooltip, and what a screen reader is told) give one figure: how late the plug-in is at the
    // rate the session runs at, which is what the host is told. 128 ms in the 48 kHz family of
    // rates, 139 ms in the 44.1 kHz family.
    struct Session { double sampleRate; int samples; const char* late; };

    for (const auto& session : { Session { 48000.0, 6142, "128 ms" }, Session { 44100.0, 6142, "139 ms" }, Session { 176400.0, 24574, "139 ms" } })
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
        for (const auto* other : { "128 ms", "139 ms" })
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
    CHECK_MSG (toneKnob->getBounds() == juce::Rectangle<int> (28, 514, 112, 134), toneKnob->getBounds().toString());
    CHECK_MSG (knob->getBounds() == juce::Rectangle<int> (356, 514, 112, 134), knob->getBounds().toString());
    CHECK_MSG (toneKey->getKeyBounds() == juce::Rectangle<int> (152, 532, 52, 32), toneKey->getKeyBounds().toString());
    CHECK_MSG (key->getKeyBounds() == juce::Rectangle<int> (468, 532, 52, 32), key->getKeyBounds().toString());
    CHECK_MSG (bars->getGlassBounds() == juce::Rectangle<int> (468, 574, 52, 54), bars->getGlassBounds().toString());
    CHECK_MSG (w.get (Panel::toneSmoothId)->getBounds() == juce::Rectangle<int> (152, 596, 192, 32), w.get (Panel::toneSmoothId)->getBounds().toString());
    CHECK_MSG (w.get (Panel::latencyModeId)->getBounds() == juce::Rectangle<int> (836, 598, 190, 32), w.get (Panel::latencyModeId)->getBounds().toString());

    if (auto* match = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchId)))
        CHECK_MSG (match->getKeyBounds() == juce::Rectangle<int> (538, 532, 132, 46), match->getKeyBounds().toString());

    // CLEAR MATCH ends where everything in the main column ends: the slot's CLEAR key over it,
    // the waveform, the analyzer.
    auto* clear = dynamic_cast<ui::KeyButton*> (w.get (Panel::matchClearId));
    auto* slotClear = dynamic_cast<ui::KeyButton*> (w.get (Panel::clearId));
    CHECK (clear != nullptr && slotClear != nullptr && w.waveform() != nullptr && w.analyzer() != nullptr);

    if (clear != nullptr && slotClear != nullptr && w.waveform() != nullptr && w.analyzer() != nullptr)
    {
        CHECK_MSG (clear->getKeyBounds() == juce::Rectangle<int> (682, 539, 138, 32), clear->getKeyBounds().toString());
        CHECK_MSG (clear->getKeyBounds().getRight() == slotClear->getKeyBounds().getRight(),
                   "CLEAR MATCH ends at " << clear->getKeyBounds().getRight() << ", CLEAR at " << slotClear->getKeyBounds().getRight());
        CHECK (clear->getKeyBounds().getRight() == w.waveform()->getRight() && clear->getKeyBounds().getRight() == w.analyzer()->getRight());
    }

    // The bars' glass stands under its key, exactly as wide; only the glass takes the mouse, so
    // the knob beside it is not covered by the margin kept for the glass's rim.
    CHECK (bars->getGlassBounds().getX() == key->getKeyBounds().getX() && bars->getGlassBounds().getWidth() == key->getKeyBounds().getWidth());
    CHECK (bars->hitTest (ember::keyMargin + 2, ember::keyMargin + 2));
    CHECK (! bars->hitTest (ember::keyMargin - 2, bars->getHeight() / 2));
    CHECK (! bars->hitTest (bars->getWidth() / 2, ember::keyMargin - 2));

    // And the glass lies clear of the knob and of the key: the bars are drawn again up to thirty
    // times a second, and what they ask to have drawn again is the glass (the test
    // gainBarsAskToBeDrawnWhenWhatIsSeenChanges), so neither neighbour is drawn again with them.
    CHECK_MSG (! bars->getGlassBounds().intersects (knob->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the knob " << knob->getBounds().toString());
    CHECK_MSG (! bars->getGlassBounds().intersects (key->getBounds()), "the glass " << bars->getGlassBounds().toString() << ", the key " << key->getBounds().toString());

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
    auto* clear = w.button (Panel::matchClearId);
    auto* bars = w.bars();
    CHECK (knob != nullptr && toneKnob != nullptr && clear != nullptr && bars != nullptr);

    if (knob == nullptr || toneKnob == nullptr || clear == nullptr || bars == nullptr)
        return;

    // As a session opens there is nothing for the module to scale: it is dimmed as the EQ is,
    // and nothing is lit.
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
    const auto glass = bars.getLocalBounds().reduced (ember::keyMargin);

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

    // A change that can be seen: the glass is asked for, once, and no more than the glass. (Its
    // rim never changes, and the margin round it lies over the knob and the key beside it, which
    // would be drawn again with it.)
    bars.setGains (Gains { 3.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    CHECK_MSG (! asked->whole && asked->last == glass, "asked for " << asked->last.toString() << ", the glass is " << glass.toString());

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

    // The glass alone drawn again, as the view itself asks for it, is the bars drawn again.
    bars.setGains (Gains { 4.0f, 0.0f, 0.0f, 0.0f }, 0.033);
    CHECK (askedSince() == 1);
    {
        juce::Image image (juce::Image::ARGB, bars.getWidth(), bars.getHeight(), true);
        juce::Graphics g (image);
        g.reduceClipRegion (glass);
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

    // The read-out under MATCH. With a note in it, its label is "MATCH".
    CHECK (w.panel()->getMatchLabel() == "MATCH");
    const auto room = w.panel()->getMatchReadoutRoom();
    CHECK_MSG (room > 150.0f && room < 282.0f, "the read-out's room is " << room << " px");

    for (const auto note : { Note::needsMyMix, Note::needsReferenceAudio, Note::needsLongerReference })
    {
        const auto text = Panel::noteText (note);
        const auto width = skin.getTextWidth (ui::TextRole::label, text);
        CHECK_MSG (text.isNotEmpty() && width <= room, text << " is " << width << " px wide, its room " << room << " px");
        std::printf ("    %-28s %6.1f px of %.1f\n", text.toRawUTF8(), static_cast<double> (width), static_cast<double> (room));
    }

    CHECK (Panel::noteText (Note::needsMyMix) == "DYNAMICS NEED 10 s OF MIX");
    CHECK (Panel::noteText (Note::needsReferenceAudio) == "DYNAMICS NEED THE FILE");
    CHECK (Panel::noteText (Note::needsLongerReference) == "DYNAMICS NEED A 10 s REGION");
    CHECK (Panel::noteText (Note::none).isEmpty());

    for (const auto* text : { "LOAD A REFERENCE FIRST", "PLAY YOUR MIX FIRST", "PLAY YOUR MIX", "59 s OF YOUR MIX READY" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::label, text) <= room,
                   text << " is " << skin.getTextWidth (ui::TextRole::label, text) << " px wide, its room " << room << " px");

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
    for (const auto* text : { "128 ms", "139 ms", "0 ms" })
        CHECK_MSG (skin.getTextWidth (ui::TextRole::value, text) <= 58.0f, text << " is " << skin.getTextWidth (ui::TextRole::value, text) << " px wide");

    CHECK (w.panel()->getLatencyReadout() == "128 ms");

    // The key hints, on one line under it: the side column is 256 px wide.
    const auto hints = Panel::getKeyHints();
    const auto hintWidth = skin.getTextWidth (ui::TextRole::tick, hints);
    CHECK_MSG (hints.isNotEmpty() && hintWidth < 256.0f, "the key hints are " << hintWidth << " px wide");
    CHECK (hints.contains ("A / B") && hints.contains ("M MATCH") && hints.contains ("1 TO 8"));
    std::printf ("    %-28s %6.1f px of 256\n", "the key hints", static_cast<double> (hintWidth));

    // The power keys: "ON" beside its lamp, in a key of 52 (the lamp takes 26 of it).
    CHECK_MSG (skin.getTextWidth (ui::TextRole::label, "ON") <= 52.0f - 26.0f - 6.0f,
               "ON is " << skin.getTextWidth (ui::TextRole::label, "ON") << " px wide");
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
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS NEED 10 s OF MIX");
    CHECK (w.panel()->isMatchReadoutANote() && w.panel()->getMatchLabel() == "MATCH");

    // Pressed again with still too little: the same note, and it is said again. (The press
    // takes the note of the press before away; it is there now because this press set it.)
    w.play (part (m.mine, 8.0, 1.0));
    w.click (Panel::matchId);
    CHECK (serial() == 2);
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS NEED 10 s OF MIX");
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
    CHECK (w.panel()->getMatchReadout() == "DYNAMICS NEED A 10 s REGION");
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

    CHECK (Panel::noteText (Note::needsReferenceAudio) == "DYNAMICS NEED THE FILE");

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
