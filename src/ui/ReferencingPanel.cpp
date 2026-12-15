#include "ReferencingPanel.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "reference/ReferenceLoader.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    // The design, in logical pixels at 100 %, in the panel's own coordinates.
    namespace layout
    {
        constexpr int padX = 28;
        constexpr int mainRight = 820;              // the analyzer and the reference strip end here
        constexpr int sideLeft = 836;               // the meters start here
        constexpr int sideRight = 1092;

        constexpr int barTop = 8, barHeight = 46;   // the A/B switch
        constexpr int keyHeight = 32;

        constexpr int analyzerTop = 66, analyzerBottom = 372;
        constexpr int slotsTop = 386;               // the slot keys and the read-out of the active one
        constexpr int slotWidth = 32, slotGap = 6;
        constexpr int waveformTop = 430, waveformBottom = 558;
        constexpr int transportTop = 572;

        constexpr int metersTop = 8, metersBottom = 444;
        constexpr int knobCentreY = 512;

        constexpr int hintCentreY = 632;
    }

    using Status = reference::ReferenceLibrary::Status;

    juce::RangedAudioParameter& parameter (Processor& processor, const char* id)
    {
        auto* found = processor.getState().getParameter (id);
        jassert (found != nullptr);
        return *found;
    }

    juce::StringArray upperCase (juce::StringArray texts)
    {
        for (auto& text : texts)
            text = text.toUpperCase();

        return texts;
    }

    juce::Rectangle<int> levelReadoutArea()
    {
        return { 426, layout::barTop + (layout::barHeight - layout::keyHeight) / 2, 150, layout::keyHeight };
    }

    juce::Rectangle<int> slotReadoutArea()
    {
        const auto left = layout::padX + reference::ReferenceLibrary::numSlots * (layout::slotWidth + layout::slotGap) + 6;
        return { left, layout::slotsTop, layout::mainRight - left, layout::keyHeight };
    }
}

ReferencingPanel::ReferencingPanel (Skin& skinToUse, Processor& processorToUse)
    : skin (skinToUse),
      processor (processorToUse),
      abSwitch (skinToUse),
      matchKey (skinToUse, "LEVEL MATCH"),
      monitorSelector (skinToUse, "Monitor", upperCase (params::monitorChoices()),
                       { "Hear both channels.", "Hear the left channel on both sides.", "Hear the right channel on both sides.",
                         "Hear what the two channels share (mid).", "Hear what differs between the two channels (side)." }),
      analyzer (skinToUse),
      waveform (skinToUse),
      playKey (skinToUse, ""),
      modeSelector (skinToUse, "Reference playback", upperCase (params::playModeChoices()),
                    { "The reference moves on only while you hear it, and picks up where you left it.",
                      "The reference starts from the start of its region every time you switch to it.",
                      "The reference follows the host's timeline: file time is song time.",
                      "The reference runs on, looping its region, heard or not." }),
      loudestKey (skinToUse, "FIND LOUDEST"),
      loadKey (skinToUse, "LOAD..."),
      clearKey (skinToUse, "CLEAR"),
      meters (skinToUse),
      trimKnob (KnobSize::small, "REF TRIM")
{
    setTitle ("ProRef");
    setWantsKeyboardFocus (true);
    setFocusContainerType (FocusContainerType::focusContainer);

    auto order = 1;
    const auto add = [this, &order] (juce::Component& c, const char* id)
    {
        c.setComponentID (id);
        c.setExplicitFocusOrder (order++);
        addAndMakeVisible (c);
    };

    //==============================================================================
    // The top row: A/B, the level match and what is heard.
    add (abSwitch, "ab");
    abSwitch.getA().setComponentID (listenAId);
    abSwitch.getB().setComponentID (listenBId);
    abSwitch.onChoose = [this] (bool toB) { listenAttachment->setValueAsCompleteGesture (toB ? 1.0f : 0.0f); };

    listenAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::listenB),
                                                                    [this] (float value) { abSwitch.setListeningToB (value > 0.5f); });
    listenAttachment->sendInitialUpdate();

    add (matchKey, levelMatchId);
    matchKey.setHasLamp (true);
    matchKey.setTitle ("Level match");
    matchKey.setTooltip ("Play the reference at your mix's loudness, so that louder never passes for better.");
    matchKey.setHelpText (matchKey.getTooltip());
    matchKey.onClick = [this] { matchAttachment->setValueAsCompleteGesture (matchKey.getToggleState() ? 0.0f : 1.0f); };

    matchAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::levelMatch),
                                                                   [this] (float value)
                                                                   {
                                                                       matchKey.setToggleState (value > 0.5f, juce::dontSendNotification);
                                                                       refreshLevelReadout();
                                                                   });
    matchAttachment->sendInitialUpdate();

    add (monitorSelector, monitorId);
    monitorSelector.onChoose = [this] (int index) { monitorAttachment->setValueAsCompleteGesture (static_cast<float> (index)); };
    monitorAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::monitor),
                                                                     [this] (float value) { monitorSelector.setSelected (juce::roundToInt (value)); });
    monitorAttachment->sendInitialUpdate();

    add (analyzer, analyzerId);

    //==============================================================================
    // The references.
    for (int i = 0; i < reference::ReferenceLibrary::numSlots; ++i)
    {
        auto* key = slotKeys.add (new KeyButton (skin, juce::String (i + 1)));
        key->setComponentID (slotIdPrefix + juce::String (i + 1));
        key->setExplicitFocusOrder (order++);
        key->onClick = [this, i] { processor.getReferences().setActive (i); };
        addAndMakeVisible (key);
    }

    add (waveform, waveformId);
    waveform.onRegionChange = [this] (reference::Region region) { processor.getReferences().setRegion (activeIndex, region); };
    waveform.onSeek = [this] (double seconds)
    {
        if (const auto audio = processor.getReferences().getActiveAudio())
            processor.getPlayer().seek (juce::roundToInt (seconds * audio->getSampleRate()));
    };

    add (playKey, playId);
    playKey.setMark (KeyButton::Mark::pause);
    playKey.onClick = [this]
    {
        processor.getPlayer().setPlaying (! processor.getPlayer().isPlaying());
        refreshNow();
    };

    add (modeSelector, playModeId);
    modeSelector.onChoose = [this] (int index) { modeAttachment->setValueAsCompleteGesture (static_cast<float> (index)); };
    modeAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::playMode),
                                                                  [this] (float value) { modeSelector.setSelected (juce::roundToInt (value)); });
    modeAttachment->sendInitialUpdate();

    add (loudestKey, findLoudestId);
    loudestKey.setTitle ("Find the loudest part");
    loudestKey.setTooltip ("Put the region on the reference's loudest twenty seconds: usually the chorus.");
    loudestKey.setHelpText (loudestKey.getTooltip());
    loudestKey.onClick = [this] { processor.getReferences().findLoudest(); };

    add (loadKey, loadId);
    loadKey.setTitle ("Load a reference");
    loadKey.setTooltip ("Choose an audio file for this slot. You can also drop files on the window.");
    loadKey.setHelpText (loadKey.getTooltip());
    loadKey.onClick = [this] { chooseFile(); };

    add (clearKey, clearId);
    clearKey.setTitle ("Clear this slot");
    clearKey.setTooltip ("Take the reference out of this slot.");
    clearKey.setHelpText (clearKey.getTooltip());
    clearKey.onClick = [this] { processor.getReferences().clear (activeIndex); };

    //==============================================================================
    // The meters and the trim.
    add (meters, metersId);
    meters.onReset = [this] { processor.getAnalysis().resetMine(); };

    add (trimKnob, trimId);
    trimKnob.setTitle ("Reference trim");
    trimKnob.setTooltip ("Turn the reference up or down from the matched level.");
    trimKnob.setHelpText (trimKnob.getTooltip());
    trimAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::referenceTrim, trimKnob);
    trimKnob.textFromValueFunction = [] (double value) { return formatSigned (value) + " dB"; };
    trimKnob.valueFromTextFunction = [] (const juce::String& text)
    {
        return text.replaceCharacter (static_cast<juce::juce_wchar> (0x2212), '-').retainCharacters ("+-.,0123456789").replaceCharacter (',', '.').getDoubleValue();
    };
    trimKnob.setGestureTarget (&parameter (processor, params::id::referenceTrim), nullptr);
    trimKnob.setKeyboardStep (0.5);
    trimKnob.updateText();

    //==============================================================================
    processor.getReferences().addChangeListener (this);
    processor.getAnalysis().setAnalyzerActive (true);

    refreshSlots();
    refreshNow();
    startTimerHz (30);
}

ReferencingPanel::~ReferencingPanel()
{
    stopTimer();
    processor.getAnalysis().setAnalyzerActive (false);
    processor.getReferences().removeChangeListener (this);
}

void ReferencingPanel::themeChanged()
{
    resized();
    repaint();
}

//==============================================================================
void ReferencingPanel::resized()
{
    using namespace layout;

    const auto keyTop = barTop + (barHeight - keyHeight) / 2;

    abSwitch.setBounds (padX, barTop, 252, barHeight);
    matchKey.setKeyBounds ({ 292, keyTop, 124, keyHeight });
    monitorSelector.setBounds (588, keyTop, mainRight - 588, keyHeight);

    analyzer.setBounds (padX, analyzerTop, mainRight - padX, analyzerBottom - analyzerTop);

    for (int i = 0; i < slotKeys.size(); ++i)
        slotKeys[i]->setKeyBounds ({ padX + i * (slotWidth + slotGap), slotsTop, slotWidth, keyHeight });

    waveform.setBounds (padX, waveformTop, mainRight - padX, waveformBottom - waveformTop);

    playKey.setKeyBounds ({ padX, transportTop, 46, keyHeight });
    modeSelector.setBounds (padX + 58, transportTop, 224, keyHeight);
    loudestKey.setKeyBounds ({ padX + 58 + 224 + 12, transportTop, 136, keyHeight });
    clearKey.setKeyBounds ({ mainRight - 80, transportTop, 80, keyHeight });
    loadKey.setKeyBounds ({ mainRight - 80 - 10 - 92, transportTop, 92, keyHeight });

    meters.setBounds (sideLeft, metersTop, sideRight - sideLeft, metersBottom - metersTop);
    trimKnob.setRingCentre ({ (sideLeft + sideRight) / 2, knobCentreY });
}

void ReferencingPanel::paint (juce::Graphics& g)
{
    // The level the reference is played at.
    {
        const auto area = levelReadoutArea().toFloat();
        ember::lcd (g, area);

        skin.drawText (g, TextRole::menuHeader, levelOver ? "B OVER 0 dBTP" : "B LEVEL", area.getX() + 11.0f, area.getCentreY(),
                       juce::Justification::left, levelOver ? ember::col::alert : ember::col::screenFaint);

        if (! levelOver)
            skin.drawText (g, TextRole::value, levelText, area.getRight() - 11.0f, area.getCentreY(), juce::Justification::right,
                           levelText == "--" ? ember::col::screenFaint : ember::col::screenInk);
        else
            skin.drawText (g, TextRole::value, levelText.upToFirstOccurrenceOf (" ", false, false), area.getRight() - 11.0f, area.getCentreY(),
                           juce::Justification::right, ember::col::alert);
    }

    // The active slot: its name, and how its region measures.
    {
        const auto area = slotReadoutArea().toFloat();
        ember::lcd (g, area);

        const auto centreY = area.getCentreY();
        auto right = area.getRight() - 12.0f;

        if (activeSlot.status == Status::empty)
        {
            skin.drawText (g, TextRole::label, "SLOT " + juce::String (activeIndex + 1) + " IS EMPTY", area.getX() + 12.0f, centreY,
                           juce::Justification::left, ember::col::screenFaint);
        }
        else
        {
            if (activeSlot.profile.valid && activeSlot.duration > 0.0)
            {
                auto region = activeSlot.region;

                if (region.end <= 0.0 || region.end > activeSlot.duration)
                    region.end = activeSlot.duration;

                const auto numbers = formatLevel (activeSlot.profile.integrated) + " LUFS   " + formatLevel (activeSlot.profile.truePeak) + " dBTP   "
                                   + formatTime (region.start) + juce::String::fromUTF8 ("\xe2\x80\x93") + formatTime (region.end);

                skin.drawText (g, TextRole::value, numbers, right, centreY, juce::Justification::right, ember::col::glow);
                right -= skin.getTextWidth (TextRole::value, numbers) + 16.0f;
            }

            // The name, shortened to the room that is left.
            auto name = activeSlot.name.toUpperCase();
            const auto room = right - (area.getX() + 12.0f);

            if (skin.getTextWidth (TextRole::label, name) > room)
            {
                while (name.length() > 1 && skin.getTextWidth (TextRole::label, name + "...") > room)
                    name = name.dropLastCharacters (1);

                name = name.trimEnd() + "...";
            }

            skin.drawText (g, TextRole::label, name, area.getX() + 12.0f, centreY, juce::Justification::left,
                           activeSlot.status == Status::failed || activeSlot.status == Status::offline ? ember::col::alert : ember::col::screenInk);
        }
    }

    // Files held over the window: the waveform is where they land.
    if (dropping)
    {
        g.setColour (ember::col::glow.withAlpha (0.85f));
        g.drawRoundedRectangle (waveform.getBounds().toFloat().expanded (2.0f), ember::glassRadius + ember::bezelInset + 2.0f, 1.5f);
    }

    skin.drawText (g, TextRole::tick, "KEYS A AND B SWITCH  /  1 TO 8 CHOOSE A REFERENCE", static_cast<float> (layout::padX),
                   static_cast<float> (layout::hintCentreY), juce::Justification::left, skin.getTheme().soft.withAlpha (0.55f));
}

//==============================================================================
void ReferencingPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshSlots();
}

void ReferencingPanel::refreshSlots()
{
    auto& references = processor.getReferences();

    activeIndex = references.getActive();

    for (int i = 0; i < slotKeys.size(); ++i)
    {
        const auto slot = references.getSlot (i);
        const auto empty = slot.status == Status::empty;
        auto* key = slotKeys[i];

        key->setToggleState (i == activeIndex, juce::dontSendNotification);
        key->setDimmed (empty);
        key->setTitle ("Reference " + juce::String (i + 1) + (empty ? juce::String (": empty") : ": " + slot.name));
        key->setTooltip (empty ? "Slot " + juce::String (i + 1) + ": empty. Key: " + juce::String (i + 1)
                               : slot.name + ". Key: " + juce::String (i + 1));

        if (i == activeIndex)
            activeSlot = slot;
    }

    const auto ready = activeSlot.status == Status::ready;
    const auto hasProfile = activeSlot.status != Status::empty && activeSlot.profile.valid;

    waveform.setSlot (activeSlot);
    abSwitch.setReferenceName (activeSlot.status == Status::empty ? juce::String() : activeSlot.name);

    if (hasProfile)
    {
        analyzer.setReference (activeSlot.profile);
        meters.setReference (activeSlot.profile);
    }
    else
    {
        analyzer.clearReference();
        meters.clearReference();
    }

    playKey.setEnabled (ready);
    loudestKey.setEnabled (ready);
    clearKey.setEnabled (activeSlot.status != Status::empty);

    refreshLevelReadout();
    repaint (slotReadoutArea());
}

void ReferencingPanel::refreshLevelReadout()
{
    const auto& state = processor.getState();
    const auto matching = state.getRawParameterValue (params::id::levelMatch)->load() > 0.5f;
    const auto trim = state.getRawParameterValue (params::id::referenceTrim)->load();
    const auto hasReference = activeSlot.status == Status::ready && activeSlot.profile.valid;

    juce::String text ("--");
    auto over = false;

    if (hasReference)
    {
        // While the reference is heard its level stands still: that is the level shown.
        auto gain = static_cast<double> (trim);
        auto known = true;

        if (processor.getMonitor().isReferenceHeard())
            gain = processor.getMonitor().getAppliedGainDb();
        else if (matching)
        {
            known = processor.isMatchKnown();
            gain += processor.getMatchGainDb();
        }

        if (known)
        {
            text = formatSigned (gain) + " dB";
            over = std::isfinite (activeSlot.profile.truePeak) && activeSlot.profile.truePeak + gain > 0.05;
        }
    }

    if (text != levelText || over != levelOver)
    {
        levelText = text;
        levelOver = over;
        repaint (levelReadoutArea());
    }
}

void ReferencingPanel::timerCallback()
{
    refreshNow();
}

void ReferencingPanel::refreshNow()
{
    auto& analysis = processor.getAnalysis();
    auto& player = processor.getPlayer();

    meters.update (analysis.getMeters());
    analyzer.update (analysis.getSpectra());

    auto playhead = -1.0;

    if (activeSlot.status == Status::ready && player.isReady())
        if (const auto audio = processor.getReferences().getActiveAudio())
            playhead = player.getPosition() / audio->getSampleRate();

    waveform.setPlayhead (playhead);

    const auto playing = player.isPlaying();
    playKey.setMark (playing ? KeyButton::Mark::pause : KeyButton::Mark::play);
    playKey.setTitle (playing ? "Pause the reference" : "Play the reference");
    playKey.setTooltip (playing ? "Pause the reference." : "Let the reference play.");

    refreshLevelReadout();
}

//==============================================================================
void ReferencingPanel::setListening (bool toB)
{
    listenAttachment->setValueAsCompleteGesture (toB ? 1.0f : 0.0f);
}

bool ReferencingPanel::handleKey (const juce::KeyPress& key)
{
    if (! isEnabled())
        return false;

    const auto mods = key.getModifiers();

    if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
        return false;

    const auto character = juce::CharacterFunctions::toLowerCase (key.getTextCharacter());

    if (character == 'a' || character == 'b')
    {
        setListening (character == 'b');
        return true;
    }

    if (character >= '1' && character < '1' + reference::ReferenceLibrary::numSlots)
    {
        processor.getReferences().setActive (static_cast<int> (character - '1'));
        return true;
    }

    return false;
}

bool ReferencingPanel::keyPressed (const juce::KeyPress& key)
{
    return handleKey (key);
}

//==============================================================================
void ReferencingPanel::chooseFile()
{
    auto folder = activeSlot.file.getParentDirectory();

    if (activeSlot.file == juce::File() || ! folder.isDirectory())
        folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    chooser = std::make_unique<juce::FileChooser> ("Choose a reference track", folder, reference::referenceFilePatterns());

    const auto slot = activeIndex;

    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [safe = juce::Component::SafePointer<ReferencingPanel> (this), slot] (const juce::FileChooser& fc)
                          {
                              const auto file = fc.getResult();

                              if (safe != nullptr && file != juce::File())
                                  safe->processor.getReferences().load (slot, file);
                          });
}

bool ReferencingPanel::isInterestedInFileDrag (const juce::StringArray& files)
{
    if (! isEnabled())
        return false;

    for (const auto& path : files)
        if (reference::looksLikeAudioFile (juce::File (path)))
            return true;

    return false;
}

void ReferencingPanel::fileDragEnter (const juce::StringArray&, int, int)
{
    dropping = true;
    repaint();
}

void ReferencingPanel::fileDragExit (const juce::StringArray&)
{
    dropping = false;
    repaint();
}

void ReferencingPanel::filesDropped (const juce::StringArray& files, int, int)
{
    dropping = false;
    repaint();

    auto& references = processor.getReferences();

    // The first file goes into the active slot; the others into the empty slots after it. The
    // first stays the active one.
    const auto first = references.getActive();
    auto slot = first;
    auto placed = 0;

    for (const auto& path : files)
    {
        const juce::File file (path);

        if (! reference::looksLikeAudioFile (file))
            continue;

        if (placed > 0)
        {
            do
                ++slot;
            while (slot < reference::ReferenceLibrary::numSlots && references.getSlot (slot).status != Status::empty);

            if (slot >= reference::ReferenceLibrary::numSlots)
                break;
        }

        references.load (slot, file);
        ++placed;
    }

    if (placed > 1)
        references.setActive (first);
}

} // namespace proref::ui
