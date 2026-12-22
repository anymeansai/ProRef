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

        constexpr int analyzerTop = 66, analyzerBottom = 330;
        constexpr int slotsTop = 342;               // the slot keys and the read-out of the active one
        constexpr int slotWidth = 32, slotGap = 6;
        constexpr int waveformTop = 384, waveformBottom = 468;
        constexpr int transportTop = 480;

        constexpr int metersTop = 8, metersBottom = 444;
        constexpr int knobCentreY = 512;

        // The modules, along the foot: so far the EQ match.
        constexpr int stripTop = 532;
        constexpr int moduleKnobCentreY = 570;
        constexpr int toneKnobCentreX = 84;
        constexpr int toneLeft = 152;               // the power key, and Smooth under it
        constexpr int toneRight = 344;
        constexpr int dividerX = 362;
        constexpr int matchLeft = 380, matchWidth = 132, matchHeight = 46;
        constexpr int readoutLeft = 524;
        constexpr int secondRowTop = 596;
        constexpr int latencyWidth = 216;

        constexpr int hintCentreY = 622;            // two lines, under the trim knob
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

    juce::Rectangle<int> matchReadoutArea()
    {
        return { layout::readoutLeft, layout::stripTop, layout::mainRight - layout::readoutLeft, layout::matchHeight };
    }

    juce::Rectangle<int> latencyReadoutArea()
    {
        const auto left = layout::readoutLeft + layout::latencyWidth + 8;
        return { left, layout::secondRowTop, layout::mainRight - left, layout::keyHeight };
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
      trimKnob (KnobSize::small, "REF TRIM"),
      toneKnob (KnobSize::small, "TONE"),
      toneKey (skinToUse, "ON"),
      smoothSelector (skinToUse, "Smoothing", { "1/12", "1/6", "1/3", "1/2", "1" },
                      { "Follow the reference in bands a twelfth of an octave wide: every detail.",
                        "Follow the reference in bands a sixth of an octave wide.",
                        "Follow the reference in bands a third of an octave wide: its tone, not its notes.",
                        "Follow the reference in bands half an octave wide.",
                        "Follow the reference in bands an octave wide: only its broad balance." }),
      matchEqKey (skinToUse, "MATCH"),
      matchClearKey (skinToUse, "CLEAR MATCH"),
      latencySelector (skinToUse, "Latency mode", upperCase (params::latencyChoices()),
                       { "Linear phase: the EQ changes the tone and nothing else. The plug-in is 128 ms late, which the host makes up for.",
                         "Minimum phase: no delay at all, for tracking and mixing. The EQ shifts phase as an analogue EQ would." })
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
    // The EQ match: its Amount, its power and Smooth, MATCH itself, and the latency mode.
    add (toneKnob, toneId);
    toneKnob.setTitle ("Tone amount");
    toneKnob.setTooltip ("How much of the match's EQ is applied: 0 % leaves your mix as it is, 100 % takes it all the way to the reference's tone.");
    toneKnob.setHelpText (toneKnob.getTooltip());
    toneAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::toneAmount, toneKnob);
    toneKnob.textFromValueFunction = [] (double value) { return juce::String (juce::roundToInt (value)) + " %"; };
    toneKnob.valueFromTextFunction = [] (const juce::String& text) { return text.retainCharacters (".,0123456789").replaceCharacter (',', '.').getDoubleValue(); };
    toneKnob.setGestureTarget (&parameter (processor, params::id::toneAmount), nullptr);
    toneKnob.setKeyboardStep (1.0);
    toneKnob.updateText();

    add (toneKey, toneOnId);
    toneKey.setHasLamp (true);
    toneKey.setTitle ("EQ match on");
    toneKey.setTooltip ("Switch the match's EQ in and out, without a click and without the timing changing.");
    toneKey.setHelpText (toneKey.getTooltip());
    toneKey.onClick = [this] { toneOnAttachment->setValueAsCompleteGesture (toneKey.getToggleState() ? 0.0f : 1.0f); };
    toneOnAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::toneOn),
                                                                    [this] (float value) { toneKey.setToggleState (value > 0.5f, juce::dontSendNotification); });
    toneOnAttachment->sendInitialUpdate();

    add (smoothSelector, toneSmoothId);
    smoothSelector.onChoose = [this] (int index) { smoothAttachment->setValueAsCompleteGesture (static_cast<float> (index)); };
    smoothAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::toneSmooth),
                                                                    [this] (float value) { smoothSelector.setSelected (juce::roundToInt (value)); });
    smoothAttachment->sendInitialUpdate();

    add (matchEqKey, matchId);
    matchEqKey.setHasLamp (true);
    matchEqKey.setTitle ("Match");
    matchEqKey.setTooltip ("Make an EQ that takes your mix, as it played over the last minute, to the tone of the reference's region. Key: M");
    matchEqKey.setHelpText (matchEqKey.getTooltip());
    matchEqKey.onClick = [this] { pressMatch(); };

    add (matchClearKey, matchClearId);
    matchClearKey.setTitle ("Clear the match");
    matchClearKey.setTooltip ("Forget the match: your mix passes through unchanged again.");
    matchClearKey.setHelpText (matchClearKey.getTooltip());
    matchClearKey.onClick = [this]
    {
        processor.clearMatch();
        refreshTone();
    };

    add (latencySelector, latencyModeId);
    latencySelector.onChoose = [this] (int index) { latencyAttachment->setValueAsCompleteGesture (static_cast<float> (index)); };
    latencyAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::latencyMode),
                                                                     [this] (float value)
                                                                     {
                                                                         latencySelector.setSelected (juce::roundToInt (value));
                                                                         toneRevision = -1;      // the read-out of the delay follows
                                                                     });
    latencyAttachment->sendInitialUpdate();

    // The action region: the two handles on the analyzer.
    analyzer.getRegionHandle (true).setComponentID (regionLowId);
    analyzer.getRegionHandle (false).setComponentID (regionHighId);
    analyzer.getRegionHandle (true).setExplicitFocusOrder (order++);
    analyzer.getRegionHandle (false).setExplicitFocusOrder (order++);

    const auto showRegion = [this]
    {
        const auto& state = processor.getState();
        analyzer.setRegion (state.getRawParameterValue (params::id::toneLow)->load(), state.getRawParameterValue (params::id::toneHigh)->load());
    };

    regionLowAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::toneLow),
                                                                       [this] (float value) { analyzer.setRegion (value, analyzer.getRegionHigh()); });
    regionHighAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::toneHigh),
                                                                        [this] (float value) { analyzer.setRegion (analyzer.getRegionLow(), value); });
    showRegion();

    analyzer.onRegionDragStart = [this] (bool lowEnd) { (lowEnd ? regionLowAttachment : regionHighAttachment)->beginGesture(); };
    analyzer.onRegionDragEnd = [this] (bool lowEnd) { (lowEnd ? regionLowAttachment : regionHighAttachment)->endGesture(); };
    analyzer.onRegionChange = [this] (bool lowEnd, float hertz, bool dragging)
    {
        auto& attachment = lowEnd ? regionLowAttachment : regionHighAttachment;

        if (dragging)
            attachment->setValueAsPartOfGesture (hertz);
        else
            attachment->setValueAsCompleteGesture (hertz);
    };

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

    toneKnob.setRingCentre ({ toneKnobCentreX, moduleKnobCentreY });
    toneKey.setKeyBounds ({ toneLeft, stripTop, 76, keyHeight });
    smoothSelector.setBounds (toneLeft, secondRowTop, toneRight - toneLeft, keyHeight);

    matchEqKey.setKeyBounds ({ matchLeft, stripTop, matchWidth, matchHeight });
    matchClearKey.setKeyBounds ({ matchLeft, secondRowTop, matchWidth, keyHeight });
    latencySelector.setBounds (readoutLeft, secondRowTop, latencyWidth, keyHeight);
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

    // The EQ match: what MATCH has to go on, or what it made.
    {
        const auto area = matchReadoutArea().toFloat();
        ember::lcd (g, area);

        const auto faint = ! matchTextIsNote && ! matched;
        skin.drawText (g, TextRole::menuHeader, matched && ! matchTextIsNote ? "MATCHED TO" : "MATCH", area.getX() + 12.0f, area.getCentreY(),
                       juce::Justification::left, ember::col::screenFaint);

        const auto labelWidth = skin.getTextWidth (TextRole::menuHeader, matched && ! matchTextIsNote ? "MATCHED TO" : "MATCH");
        auto text = matchText;
        const auto room = area.getWidth() - 24.0f - labelWidth - 14.0f;

        if (skin.getTextWidth (TextRole::label, text) > room)
        {
            while (text.length() > 1 && skin.getTextWidth (TextRole::label, text + "...") > room)
                text = text.dropLastCharacters (1);

            text = text.trimEnd() + "...";
        }

        skin.drawText (g, TextRole::label, text, area.getRight() - 12.0f, area.getCentreY(), juce::Justification::right,
                       matchTextIsNote ? ember::col::alert : (faint ? ember::col::screenSoft : ember::col::screenInk));
    }

    // How late the latency mode makes the plug-in.
    {
        const auto area = latencyReadoutArea().toFloat();
        skin.drawText (g, TextRole::value, latencyText, area.getRight(), area.getCentreY(), juce::Justification::right, skin.getTheme().soft);
    }

    // "Smooth", over its selector, and the line between the module and MATCH.
    skin.drawText (g, TextRole::tick, "SMOOTH, OCTAVES", static_cast<float> (layout::toneLeft + 2), static_cast<float> (layout::secondRowTop - 11),
                   juce::Justification::left, skin.getTheme().soft.withAlpha (0.8f));

    g.setColour (ember::col::tick.withAlpha (0.35f));
    g.fillRect (static_cast<float> (layout::dividerX), static_cast<float> (layout::stripTop), 1.0f,
                static_cast<float> (layout::secondRowTop + layout::keyHeight - layout::stripTop));

    const auto hintX = static_cast<float> (layout::sideLeft + layout::sideRight) * 0.5f;
    const auto hintColour = skin.getTheme().soft.withAlpha (0.55f);
    skin.drawText (g, TextRole::tick, "KEYS  A / B SWITCH   M MATCH", hintX, static_cast<float> (layout::hintCentreY),
                   juce::Justification::horizontallyCentred, hintColour);
    skin.drawText (g, TextRole::tick, "1 TO 8 CHOOSE A REFERENCE", hintX, static_cast<float> (layout::hintCentreY + 16),
                   juce::Justification::horizontallyCentred, hintColour);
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

void ReferencingPanel::pressMatch()
{
    switch (processor.matchNow())
    {
        case Processor::MatchOutcome::matched:          matchNote.clear(); break;
        case Processor::MatchOutcome::needsReference:   matchNote = "LOAD A REFERENCE FIRST"; break;
        case Processor::MatchOutcome::needsAudio:       matchNote = "PLAY YOUR MIX FIRST"; break;
    }

    matchNoteUntil = juce::Time::getMillisecondCounter() + 3500;
    refreshTone();
}

void ReferencingPanel::refreshTone()
{
    const auto view = processor.getTone().getView();

    if (view.revision != toneRevision)
    {
        toneRevision = view.revision;
        matched = view.matched;
        analyzer.setTone (view);

        matchEqKey.setToggleState (matched, juce::dontSendNotification);
        matchClearKey.setEnabled (matched);

        // Until there is something to scale, the module's controls are dimmed.
        toneKnob.setAlpha (matched ? 1.0f : 0.45f);
        toneKey.setDimmed (! matched);
        smoothSelector.setAlpha (matched ? 1.0f : 0.55f);

        captureShown = -1.0;
    }

    // How late the plug-in is in this latency mode.
    {
        const auto lowLatency = juce::roundToInt (processor.getState().getRawParameterValue (params::id::latencyMode)->load()) == 1;
        const auto rate = processor.getSampleRate() > 0.0 ? processor.getSampleRate() : 48000.0;
        const auto ms = 1000.0 * (engine::ToneMatch::latencyFor (rate, lowLatency) + engine::BandEngine::latencyFor (rate, lowLatency)) / rate;
        const auto text = juce::String (juce::roundToInt (ms)) + " ms";

        if (text != latencyText)
        {
            latencyText = text;
            repaint (latencyReadoutArea());
        }
    }

    // What the read-out says: why MATCH did nothing, for a moment; else what was matched to; else
    // how much of my mix there is to match with.
    const auto noteShowing = matchNote.isNotEmpty() && juce::Time::getMillisecondCounter() < matchNoteUntil;
    juce::String text;

    if (noteShowing)
    {
        text = matchNote;
    }
    else if (matched)
    {
        text = view.referenceName.toUpperCase();
    }
    else
    {
        const auto seconds = std::floor (processor.getAnalysis().getSpectra().captureSeconds);

        text = seconds < Processor::minimumCaptureSeconds ? juce::String ("PLAY YOUR MIX")
                                                          : juce::String (juce::roundToInt (seconds)) + " s OF YOUR MIX READY";
    }

    if (text != matchText || noteShowing != matchTextIsNote)
    {
        matchText = text;
        matchTextIsNote = noteShowing;
        repaint (matchReadoutArea());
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
    refreshTone();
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

    if (character == 'm')
    {
        pressMatch();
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
