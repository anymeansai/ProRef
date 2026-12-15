// The referencing window, driven as a user drives it: every control is there, named and inside
// the window; the switches move their parameters and follow them; the waveform chooses the region
// and the place to play from; the meters and the analyzer show what was measured; files dropped on
// the window land in the slots.

#include "TestFramework.h"
#include "reference/Files.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "ui/Editor.h"
#include "ui/ReferencingPanel.h"

#include <random>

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

        /** Plays my mix through the plug-in, measuring as it goes. */
        void play (const signals::Stereo& s)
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

            if (auto* p = panel())
                p->refreshNow();

            pump (10);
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
}

//==============================================================================
PROREF_TEST (windowHasEveryControlNamedAndInPlace)
{
    Window w;

    juce::StringArray ids { Panel::listenAId, Panel::listenBId, Panel::levelMatchId, Panel::monitorId, Panel::analyzerId,
                            Panel::waveformId, Panel::metersId, Panel::playId, Panel::playModeId, Panel::findLoudestId,
                            Panel::loadId, Panel::clearId, Panel::trimId };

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

        // Under the header, and clear of the strip at the foot where the update notice shows.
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
