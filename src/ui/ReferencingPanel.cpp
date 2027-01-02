#include "ReferencingPanel.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "reference/ReferenceLoader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <memory>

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

        // MATCH, CLEAR MATCH and what they have to say, in a row of their own over the analyzer.
        constexpr int matchRowTop = 66;
        constexpr int matchLeft = 28, matchWidth = 132;
        constexpr int clearLeft = 172, clearWidth = 138;
        constexpr int readoutLeft = 322;

        constexpr int analyzerTop = 110, analyzerBottom = 330;
        constexpr int slotsTop = 342;               // the slot keys and the read-out of the active one
        constexpr int slotWidth = 32, slotGap = 6;
        constexpr int waveformTop = 384, waveformBottom = 468;
        constexpr int transportTop = 480;

        constexpr int metersTop = 8, metersBottom = 444;
        constexpr int knobCentreY = 512;

        // The modules, along the foot: a cell for each, five at one pitch over the whole width of
        // the main column. The EQ match, the dynamics match, the stereo match and the phase repair
        // have the first four; the last is free.
        constexpr int numCells = 5;
        constexpr int cellPitch = 158;
        constexpr int toneCell = 0, dynamicsCell = 1, stereoCell = 2, phaseCell = 3;

        constexpr int cellLeft (int cell)           { return padX + cell * cellPitch; }

        // In a cell: the Amount's knob, and to its right the power key over what the module has
        // to show or to choose.
        constexpr int stripTop = 524, stripBottom = 620;
        constexpr int moduleKnobCentreX = 56, moduleKnobCentreY = 570;
        constexpr int moduleKeyLeft = 108, moduleKeyWidth = 52;
        constexpr int gainViewTop = 566, gainViewHeight = stripBottom - gainViewTop;
        constexpr int smoothTop = stripBottom - keyHeight;
        constexpr int dividerLeft = 170;            // the line between a cell and the next

        // Under the trim knob: the latency mode, and a line of key hints.
        constexpr int latencyTop = 598;
        constexpr int latencyWidth = 190;
        constexpr int hintCentreY = 643;
    }

    // How a control with nothing to work on yet is dimmed: the skin's own figures.
    constexpr float dimmedKnobAlpha = 0.45f;
    constexpr float dimmedSmoothAlpha = 0.55f;

    // How long the read-out says why MATCH could not match.
    constexpr juce::uint32 noteMilliseconds = 3500;

    // How long the engine may go without a block before the window takes it that the host has
    // stopped calling, and lets the gain bars fall: the quarter of a second after which the
    // measuring takes a reference to have stopped playing (engine/Analysis.cpp).
    constexpr juce::uint32 hostStoppedMilliseconds = 250;

    // The read-out beside MATCH: its label on the left and its text after it; at its right end,
    // what there is to say of the stereo match.
    constexpr float readoutPadX = 12.0f;
    constexpr float readoutGap = 14.0f;             // between the label and the text, and the least between the text and the stereo line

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
        return { layout::readoutLeft, layout::matchRowTop, layout::mainRight - layout::readoutLeft, layout::keyHeight };
    }

    juce::Rectangle<int> latencyReadoutArea()
    {
        const auto left = layout::sideLeft + layout::latencyWidth + 8;
        return { left, layout::latencyTop, layout::sideRight - left, layout::keyHeight };
    }

    /** A whole number of per cent, as the Amount knobs print and read it. */
    juce::String percentText (double value)
    {
        return juce::String (juce::roundToInt (value)) + " %";
    }

    double percentValue (const juce::String& text)
    {
        return text.retainCharacters (".,0123456789").replaceCharacter (',', '.').getDoubleValue();
    }

    /** Puts a module's Amount in its cell. The knob's component is let go no further than its value
        box, which is where the key and the glass beside it begin: there is nothing in the few
        pixels it loses, and with them over the glass the whole knob would be drawn again each
        time the bars move.
    */
    void placeModuleKnob (KnobSlider& knob, int cell)
    {
        knob.setRingCentre ({ layout::cellLeft (cell) + layout::moduleKnobCentreX, layout::moduleKnobCentreY });
        knob.setSize (layout::moduleKeyLeft, knob.getHeight());
    }

    /** What stands in a cell's right-hand column between two heights. */
    juce::Rectangle<int> moduleColumn (int cell, int top, int height)
    {
        return { layout::cellLeft (cell) + layout::moduleKeyLeft, top, layout::moduleKeyWidth, height };
    }

    /** Between Tone's two keys, where the word for the lower one is printed. */
    juce::Rectangle<int> smoothCaptionArea()
    {
        constexpr auto top = layout::stripTop + layout::keyHeight;
        return moduleColumn (layout::toneCell, top, layout::smoothTop - top);
    }

    juce::Rectangle<int> slotReadoutArea()
    {
        const auto left = layout::padX + reference::ReferenceLibrary::numSlots * (layout::slotWidth + layout::slotGap) + 6;
        return { left, layout::slotsTop, layout::mainRight - left, layout::keyHeight };
    }

    /** How late the plug-in is in a latency mode at a sample rate, in whole milliseconds, as the
        host is told.
    */
    int latencyMilliseconds (double rate, bool lowLatency)
    {
        return juce::roundToInt (1000.0 * Processor::latencyFor (rate, lowLatency) / rate);
    }

    /** What the Mastering segment of the latency mode says of itself. Its lateness depends on the
        session's sample rate (256 ms in the 48 kHz family, 279 ms in the 44.1 kHz family), and
        the figure here is the one the read-out beside the switch shows.
    */
    juce::String masteringWords (int milliseconds)
    {
        return "Linear phase: the EQ and the band split change what they are asked to and nothing else, and Phase can work. The plug-in is "
             + juce::String (milliseconds) + " ms late, which the host makes up for.";
    }

    // What Smooth can be set to, in the order of its parameter: how wide a band is, in octaves,
    // as its key shows it, and what that does.
    struct Smoothing
    {
        const char* octaves;
        const char* words;
    };

    constexpr Smoothing smoothings[] =
    {
        { "1/12", "Follow the reference in bands a twelfth of an octave wide: every detail." },
        { "1/6", "Follow the reference in bands a sixth of an octave wide." },
        { "1/3", "Follow the reference in bands a third of an octave wide: its tone, not its notes." },
        { "1/2", "Follow the reference in bands half an octave wide." },
        { "1", "Follow the reference in bands an octave wide: only its broad balance." }
    };

    constexpr int numSmoothings = static_cast<int> (std::size (smoothings));

    // The stereo lines, in the order they are tried: the first that applies is shown.
    namespace stereoWords
    {
        constexpr const char* needsTheFile = "STEREO NEEDS THE FILE";
        constexpr const char* referenceIsMono = "STEREO: REFERENCE IS MONO";
        constexpr const char* referenceOutOfPhase = "STEREO: REF OUT OF PHASE";
        constexpr const char* mixIsMono = "STEREO: MIX IS NEAR MONO";
        constexpr const char* oneChannel = "STEREO: ONE CHANNEL ONLY";
        constexpr const char* mixOutOfPhase = "STEREO: MIX OUT OF PHASE";
        constexpr const char* heldMonoSafe = "STEREO: HELD MONO-SAFE";
        constexpr const char* atItsLimit = "STEREO: AT ITS LIMIT";
    }

    // What stands in the place of those while the match is for another Phase setting.
    constexpr const char* phaseChanged = "PHASE CHANGED: MATCH AGAIN";

    constexpr const char* phaseKnobWords = "How readily Phase acts. At 100 % a sound is turned over once left and right cancel 3 dB of it, at 70 % 4.6 dB; "
                                           "lower settings leave more alone, 0 % leaves your mix as it is. What is turned is turned fully: this is not a blend.";
    constexpr const char* phaseKeyWords = "Switch the phase correction in and out, without a click and without the timing changing.";

    constexpr const char* bandNames[SideGainView::numBands] = { "Low", "Low-mid", "High-mid", "High" };

    float valueOf (Processor& processor, const char* id)
    {
        return processor.getState().getRawParameterValue (id)->load();
    }

    /** Which of the two splits' answers the latency mode plays: 0 the linear-phase one, 1 the tree's. */
    int splitInUse (Processor& processor)
    {
        return juce::roundToInt (valueOf (processor, params::id::latencyMode)) == 1 ? 1 : 0;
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
      smoothKey (skinToUse, ""),
      dynamicsKnob (KnobSize::small, "DYNAMICS"),
      dynamicsKey (skinToUse, "ON"),
      stereoKnob (KnobSize::small, "STEREO"),
      stereoKey (skinToUse, "ON"),
      phaseKnob (KnobSize::small, "PHASE"),
      phaseKey (skinToUse, "ON"),
      matchEqKey (skinToUse, "MATCH"),
      matchClearKey (skinToUse, "CLEAR MATCH"),
      latencySelector (skinToUse, "Latency mode", upperCase (params::latencyChoices()),
                       { masteringWords (latencyMilliseconds (48000.0, false)),      // until the session's rate is read, in refreshTone()
                         "Minimum phase: no delay at all, for tracking and mixing. The EQ and the band split shift phase as analogue filters would. Phase does not work here." })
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

    //==============================================================================
    // MATCH, which makes every match, in its row over the analyzer.
    add (matchEqKey, matchId);
    matchEqKey.setHasLamp (true);
    matchEqKey.setTitle ("Match");
    matchEqKey.setTooltip ("Match your mix, as it played over the last minute, to the reference's region: an EQ for its tone and, a moment later, its dynamics and its width band by band. Key: M");
    matchEqKey.setHelpText (matchEqKey.getTooltip());
    matchEqKey.onClick = [this] { pressMatch(); };

    add (matchClearKey, matchClearId);
    matchClearKey.setTitle ("Clear the match");
    matchClearKey.setTooltip ("Forget the match: your mix passes through unchanged again.");
    matchClearKey.setHelpText (matchClearKey.getTooltip());
    matchClearKey.onClick = [this]
    {
        processor.clearMatch();
        refreshMatch();
    };

    add (analyzer, analyzerId);
    analyzer.getCoherenceLane().setComponentID (coherenceId);

    //==============================================================================
    // The references.
    for (int i = 0; i < reference::ReferenceLibrary::numSlots; ++i)
    {
        auto* key = slotKeys.add (new KeyButton (skin, juce::String (i + 1)));
        key->setComponentID (slotIdPrefix + juce::String (i + 1));
        key->setExplicitFocusOrder (order++);
        key->onClick = [this, i] { chooseSlot (i); };
        addAndMakeVisible (key);
    }

    add (waveform, waveformId);
    waveform.onRegionChange = [this] (reference::Region region) { changeRegion (region); };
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
    loudestKey.onClick = [this] { findLoudest(); };

    add (loadKey, loadId);
    loadKey.setTitle ("Load a reference");
    loadKey.setTooltip ("Choose an audio file for this slot. You can also drop files on the window.");
    loadKey.setHelpText (loadKey.getTooltip());
    loadKey.onClick = [this] { chooseFile(); };

    add (clearKey, clearId);
    clearKey.setTitle ("Clear this slot");
    clearKey.setTooltip ("Take the reference out of this slot.");
    clearKey.setHelpText (clearKey.getTooltip());
    clearKey.onClick = [this] { clearSlot(); };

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
    // The EQ match: its Amount, its power and Smooth.
    add (toneKnob, toneId);
    toneKnob.setTitle ("Tone amount");
    toneKnob.setTooltip ("How much of the match's EQ is applied: 0 % leaves your mix as it is, 100 % takes it all the way to the reference's tone.");
    toneKnob.setHelpText (toneKnob.getTooltip());
    toneAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::toneAmount, toneKnob);
    toneKnob.textFromValueFunction = [] (double value) { return percentText (value); };
    toneKnob.valueFromTextFunction = [] (const juce::String& text) { return percentValue (text); };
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

    // Smooth is a key that steps: each press the next wider, after the widest the narrowest
    // again, and with Shift held the one before.
    add (smoothKey, toneSmoothId);
    smoothKey.onClick = [this]
    {
        const auto step = juce::ModifierKeys::currentModifiers.isShiftDown() ? numSmoothings - 1 : 1;
        smoothAttachment->setValueAsCompleteGesture (static_cast<float> ((smoothing + step) % numSmoothings));
    };
    smoothAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::toneSmooth),
                                                                    [this] (float value) { showSmoothing (juce::roundToInt (value)); });
    smoothAttachment->sendInitialUpdate();

    //==============================================================================
    // The dynamics match: its Amount, its power, and what it is doing to each band.
    add (dynamicsKnob, dynamicsId);
    dynamicsKnob.setTitle ("Dynamics amount");
    dynamicsKnob.setTooltip ("How much of the match's dynamics is applied: 0 % leaves your mix's dynamics as they are, 100 % makes each band's level move the way the reference's does.");
    dynamicsKnob.setHelpText (dynamicsKnob.getTooltip());
    dynamicsAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::dynamicsAmount, dynamicsKnob);
    dynamicsKnob.textFromValueFunction = [] (double value) { return percentText (value); };
    dynamicsKnob.valueFromTextFunction = [] (const juce::String& text) { return percentValue (text); };
    dynamicsKnob.setGestureTarget (&parameter (processor, params::id::dynamicsAmount), nullptr);
    dynamicsKnob.setKeyboardStep (1.0);
    dynamicsKnob.updateText();

    add (dynamicsKey, dynamicsOnId);
    dynamicsKey.setHasLamp (true);
    dynamicsKey.setTitle ("Dynamics on");
    dynamicsKey.setTooltip ("Switch the match's dynamics in and out, without a click and without the timing changing.");
    dynamicsKey.setHelpText (dynamicsKey.getTooltip());
    dynamicsKey.onClick = [this] { dynamicsOnAttachment->setValueAsCompleteGesture (dynamicsKey.getToggleState() ? 0.0f : 1.0f); };
    dynamicsOnAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::dynamicsOn),
                                                                        [this] (float value) { dynamicsKey.setToggleState (value > 0.5f, juce::dontSendNotification); });
    dynamicsOnAttachment->sendInitialUpdate();

    add (gainView, dynamicsGainId);

    //==============================================================================
    // The stereo match: its Amount, its power, and the side gain each band is given.
    add (stereoKnob, stereoId);
    stereoKnob.setTitle ("Stereo amount");
    stereoKnob.setTooltip ("How much of the reference's width per band your mix is given. At 50 % every band's side gain is half of the full match, in dB. Your mix in mono does not change.");
    stereoKnob.setHelpText (stereoKnob.getTooltip());
    stereoAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::stereoAmount, stereoKnob);
    stereoKnob.textFromValueFunction = [] (double value) { return percentText (value); };
    stereoKnob.valueFromTextFunction = [] (const juce::String& text) { return percentValue (text); };
    stereoKnob.setGestureTarget (&parameter (processor, params::id::stereoAmount), nullptr);
    stereoKnob.setKeyboardStep (1.0);
    stereoKnob.updateText();

    add (stereoKey, stereoOnId);
    stereoKey.setHasLamp (true);
    stereoKey.setTitle ("Stereo on");
    stereoKey.setTooltip ("Switch the stereo match on or off.");
    stereoKey.setHelpText (stereoKey.getTooltip());
    stereoKey.onClick = [this] { stereoOnAttachment->setValueAsCompleteGesture (stereoKey.getToggleState() ? 0.0f : 1.0f); };
    stereoOnAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::stereoOn),
                                                                      [this] (float value) { stereoKey.setToggleState (value > 0.5f, juce::dontSendNotification); });
    stereoOnAttachment->sendInitialUpdate();

    add (sideView, stereoGainId);

    //==============================================================================
    // The phase repair: how readily it acts, its power, and what each band loses in mono.
    add (phaseKnob, phaseId);
    phaseKnob.setTitle ("Phase amount");
    phaseAttachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (processor.getState(), params::id::phaseAmount, phaseKnob);
    phaseKnob.textFromValueFunction = [] (double value) { return percentText (value); };
    phaseKnob.valueFromTextFunction = [] (const juce::String& text) { return percentValue (text); };
    phaseKnob.setGestureTarget (&parameter (processor, params::id::phaseAmount), nullptr);
    phaseKnob.setKeyboardStep (1.0);
    phaseKnob.updateText();

    add (phaseKey, phaseOnId);
    phaseKey.setHasLamp (true);
    phaseKey.setTitle ("Phase on");
    phaseKey.onClick = [this] { phaseOnAttachment->setValueAsCompleteGesture (phaseKey.getToggleState() ? 0.0f : 1.0f); };
    phaseOnAttachment = std::make_unique<juce::ParameterAttachment> (parameter (processor, params::id::phaseOn),
                                                                     [this] (float value) { phaseKey.setToggleState (value > 0.5f, juce::dontSendNotification); });
    phaseOnAttachment->sendInitialUpdate();

    add (phaseView, phaseLossId);

    // A note of the dynamics from before the window was opened is not news any more. Nor is
    // what the engine last gave its bands: whether the host is calling shows with its next block.
    dynamicsNoteSerial = processor.getDynamics().getView().noteSerial;
    blocksSeen = processor.getBands().getBlockCount();

    //==============================================================================
    // The latency mode, which every module follows.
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

    placeModuleKnob (toneKnob, toneCell);
    toneKey.setKeyBounds (moduleColumn (toneCell, stripTop, keyHeight));
    smoothKey.setKeyBounds (moduleColumn (toneCell, smoothTop, keyHeight));

    placeModuleKnob (dynamicsKnob, dynamicsCell);
    dynamicsKey.setKeyBounds (moduleColumn (dynamicsCell, stripTop, keyHeight));
    gainView.setGlassBounds (moduleColumn (dynamicsCell, gainViewTop, gainViewHeight));

    placeModuleKnob (stereoKnob, stereoCell);
    stereoKey.setKeyBounds (moduleColumn (stereoCell, stripTop, keyHeight));
    sideView.setGlassBounds (moduleColumn (stereoCell, gainViewTop, gainViewHeight));

    placeModuleKnob (phaseKnob, phaseCell);
    phaseKey.setKeyBounds (moduleColumn (phaseCell, stripTop, keyHeight));
    phaseView.setGlassBounds (moduleColumn (phaseCell, gainViewTop, gainViewHeight));

    // MATCH's row: the two keys, and the read-out out to where the main column ends.
    matchEqKey.setKeyBounds ({ matchLeft, matchRowTop, matchWidth, keyHeight });
    matchClearKey.setKeyBounds ({ clearLeft, matchRowTop, clearWidth, keyHeight });
    latencySelector.setBounds (sideLeft, latencyTop, latencyWidth, keyHeight);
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

    // The match: what MATCH has to go on, what it is doing, or what it made.
    {
        const auto area = matchReadoutArea().toFloat();
        ember::lcd (g, area);

        const auto faint = ! matchTextIsNote && ! matched;
        skin.drawText (g, TextRole::menuHeader, matchLabel, area.getX() + readoutPadX, area.getCentreY(),
                       juce::Justification::left, ember::col::screenFaint);

        auto text = matchText;
        const auto room = getMatchReadoutRoom();

        if (skin.getTextWidth (TextRole::label, text) > room)
        {
            while (text.length() > 1 && skin.getTextWidth (TextRole::label, text + "...") > room)
                text = text.dropLastCharacters (1);

            text = text.trimEnd() + "...";
        }

        skin.drawText (g, TextRole::label, text, area.getX() + readoutPadX + skin.getTextWidth (TextRole::menuHeader, matchLabel) + readoutGap,
                       area.getCentreY(), juce::Justification::left,
                       matchTextIsNote ? ember::col::alert : (faint ? ember::col::screenSoft : ember::col::screenInk));

        // That MATCH has to be pressed again; else what there is to say of the stereo match, in
        // the colour of the caps on its bars.
        if (const auto line = getPhaseLine() + getStereoLine(); line.isNotEmpty())
            skin.drawText (g, TextRole::label, line, area.getRight() - readoutPadX, area.getCentreY(), juce::Justification::right, ember::col::alert);
    }

    // How late the latency mode makes the plug-in.
    {
        const auto area = latencyReadoutArea().toFloat();
        skin.drawText (g, TextRole::value, latencyText, area.getRight(), area.getCentreY(), juce::Justification::right, skin.getTheme().soft);
    }

    // "Smooth", over its key and dimmed with it, and the lines between the cells.
    {
        const auto area = smoothCaptionArea().toFloat();
        skin.drawText (g, TextRole::tick, getSmoothCaption(), area.getCentreX(), area.getBottom() - 11.0f,
                       juce::Justification::horizontallyCentred, skin.getTheme().soft.withAlpha (0.8f * smoothKey.getAlpha()));
    }

    g.setColour (ember::col::tick.withAlpha (0.35f));

    for (int cell = 0; cell + 1 < layout::numCells; ++cell)
        g.fillRect (static_cast<float> (layout::cellLeft (cell) + layout::dividerLeft), static_cast<float> (layout::stripTop),
                    1.0f, static_cast<float> (layout::stripBottom - layout::stripTop));

    skin.drawText (g, TextRole::tick, getKeyHints(), static_cast<float> (layout::sideLeft + layout::sideRight) * 0.5f,
                   static_cast<float> (layout::hintCentreY), juce::Justification::horizontallyCentred, skin.getTheme().soft.withAlpha (0.55f));
}

juce::Rectangle<int> ReferencingPanel::getMatchReadoutBounds()
{
    return matchReadoutArea();
}

float ReferencingPanel::getMatchReadoutRoom() const
{
    // The whole glass after the label; less the room of the line at its right end while there is one.
    const auto whole = static_cast<float> (matchReadoutArea().getWidth()) - 2.0f * readoutPadX - skin.getTextWidth (TextRole::menuHeader, matchLabel) - readoutGap;
    return getPhaseLine().isEmpty() && getStereoLine().isEmpty() ? whole : whole - static_cast<float> (stereoLineRoom) - readoutGap;
}

juce::String ReferencingPanel::getKeyHints()
{
    return "KEYS  A / B   M MATCH   1 TO 8 REFERENCE";
}

juce::String ReferencingPanel::getSmoothCaption()
{
    return "SMOOTH";
}

juce::String ReferencingPanel::noteText (engine::DynamicsView::Note note)
{
    using Note = engine::DynamicsView::Note;

    switch (note)
    {
        case Note::needsMyMix:              return "DYNAMICS AND STEREO NEED 10 s OF MIX";
        case Note::needsReferenceAudio:     return "DYNAMICS AND STEREO NEED THE FILE";
        case Note::needsLongerReference:    return "DYNAMICS AND STEREO NEED A 10 s REGION";
        case Note::none:                    break;
    }

    return {};
}

juce::String ReferencingPanel::getPhaseLineText()
{
    return phaseChanged;
}

juce::StringArray ReferencingPanel::stereoLines()
{
    return { stereoWords::needsTheFile, stereoWords::referenceIsMono, stereoWords::referenceOutOfPhase, stereoWords::mixIsMono,
             stereoWords::oneChannel, stereoWords::mixOutOfPhase, stereoWords::heldMonoSafe, stereoWords::atItsLimit };
}

bool ReferencingPanel::phaseLineShows (const engine::DynamicsView& view, bool lowLatency, bool dynamicsOn, bool stereoOn,
                                       bool phaseOn, float phaseAmount) noexcept
{
    if (! view.matched || view.solving || lowLatency || ! (dynamicsOn || stereoOn))
        return false;

    // In tenths of a percent, as the match keeps it. (A match whose setting is not known holds
    // less than nothing, which no setting is: the line then stands until MATCH is pressed.)
    const auto now = engine::DynamicsMatch::phaseAsKept (phaseOn ? phaseAmount : 0.0f);
    return std::lround (10.0f * now) != std::lround (10.0f * view.phasePercent);
}

juce::String ReferencingPanel::stereoLineText (const engine::StereoView& stereo, int split)
{
    using Note = dsp::StereoNote;
    using Reason = dsp::StereoReason;

    const auto& bands = stereo.bands[split == 1 ? 1 : 0];
    const auto outOfPhase = std::any_of (bands.begin(), bands.end(), [] (const dsp::StereoBand& band) { return dsp::readsOutOfPhase (band); });

    // Why there is no stereo match at all. One note is kept for both splits, and a mix is near
    // mono by either one's word. With Phase on the two hear different mixes: what is mono once
    // it is repaired can be upside down as it comes, which is what Low latency plays.
    switch (stereo.note)
    {
        case Note::needsTheFile:            return stereoWords::needsTheFile;
        case Note::referenceIsMono:         return stereoWords::referenceIsMono;
        case Note::referenceOutOfPhase:     return stereoWords::referenceOutOfPhase;
        case Note::mixIsMono:               return outOfPhase ? stereoWords::mixOutOfPhase : stereoWords::mixIsMono;
        case Note::none:                    break;
    }

    // What held a band: the gravest first.
    const auto any = [&bands] (Reason reason)
    {
        for (const auto& band : bands)
            if (band.reason == reason)
                return true;

        return false;
    };

    if (any (Reason::oneChannel))
        return stereoWords::oneChannel;

    if (outOfPhase)
        return stereoWords::mixOutOfPhase;

    if (any (Reason::ceiling))
        return stereoWords::heldMonoSafe;

    if (any (Reason::limit))
        return stereoWords::atItsLimit;

    return {};
}

bool ReferencingPanel::stereoBandIsHeld (const dsp::StereoBand& band) noexcept
{
    using Reason = dsp::StereoReason;

    switch (band.reason)
    {
        case Reason::nearMono:
        case Reason::lowBand:
        case Reason::ceiling:
        case Reason::limit:
        case Reason::sideOverMid:
        case Reason::oneChannel:
        case Reason::overlap:               return true;
        case Reason::matched:
        case Reason::thin:
        case Reason::noSide:                break;
    }

    return false;
}

juce::String ReferencingPanel::stereoBandText (const dsp::StereoBand& band, int bandIndex)
{
    using Reason = dsp::StereoReason;

    const juce::String name (juce::String (bandNames[juce::jlimit (0, SideGainView::numBands - 1, bandIndex)]) + " band: ");
    const auto numbers = "asked " + formatSigned (band.askedDb) + " dB, given " + formatSigned (band.sideDb) + " dB";

    switch (band.reason)
    {
        case Reason::matched:               return name + numbers + ".";
        case Reason::ceiling:               return name + numbers + ", held mono-safe.";
        case Reason::overlap:               return name + numbers + ", held near what was asked.";
        case Reason::limit:                 return name + numbers + ", at its limit.";
        case Reason::nearMono:              return name + "near mono, widened less.";
        case Reason::lowBand:               return name + "never widened.";
        case Reason::sideOverMid:           return name + "side as loud as mid, not narrowed.";
        case Reason::oneChannel:            return name + "one channel only, left alone.";
        case Reason::thin:                  return name + "too little sound to match.";
        case Reason::noSide:                return name + "no side to match.";
    }

    return {};
}

juce::String ReferencingPanel::stereoTooltip (const engine::StereoView& stereo, int split)
{
    // With no answer to tell of, what the bars are: a note stopped the solve, or none was ever
    // made (the bands are then as they are born, and "too little sound" would be said of each).
    if (! stereo.solved || stereo.note != dsp::StereoNote::none)
        return SideGainView::plainTooltip();

    juce::String text ("The full match, at 100 %.");
    const auto& bands = stereo.bands[split == 1 ? 1 : 0];

    for (int b = 0; b < SideGainView::numBands; ++b)
        text << " " << stereoBandText (bands[static_cast<size_t> (b)], b);

    return text;
}

//==============================================================================
void ReferencingPanel::changeListenerCallback (juce::ChangeBroadcaster*)
{
    refreshSlots();
}

void ReferencingPanel::refreshSlots()
{
    auto& references = processor.getReferences();
    const auto before = activeSlot;
    const auto indexBefore = activeIndex;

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

    // What the coherence lane keeps of a reference that is stopped is of the region that played.
    if (activeIndex != indexBefore || activeSlot.file != before.file || ! reference::sameRegion (activeSlot.region, before.region))
        processor.getAnalysis().forgetReferenceCoherence();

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

    // How wide the region is, once a match (or the measuring ahead of one) has measured it:
    // what is kept of another region says nothing of this one.
    const auto measuredHere = hasProfile && activeSlot.dynamics.valid && reference::sameRegion (activeSlot.dynamicsRegion, activeSlot.region);
    meters.setReferenceStereo (measuredHere ? activeSlot.stereo : dsp::ReferenceStereo {});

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
    const auto now = juce::Time::getMillisecondCounter();

    switch (processor.matchNow())
    {
        case Processor::MatchOutcome::matched:          matchNote.clear(); break;
        case Processor::MatchOutcome::needsReference:   matchNote.set ("LOAD A REFERENCE FIRST", now); break;
        case Processor::MatchOutcome::needsAudio:       matchNote.set ("PLAY YOUR MIX FIRST", now); break;
    }

    // The EQ is made by now. The dynamics follow in a moment, or have already said why not.
    refreshMatch();
}

void ReferencingPanel::refreshMatch()
{
    refreshDynamics();
    refreshPhase();
    refreshTone();
}

void ReferencingPanel::refreshDynamics()
{
    const auto view = processor.getDynamics().getView();
    const auto newAnswer = view.revision != dynamicsRevision;

    if (newAnswer)
    {
        dynamicsRevision = view.revision;
        dynamicsMatched = view.matched;
        dynamicsSolving = view.solving;

        // Until there is something to scale, the module's controls are dimmed, as the EQ's are.
        dynamicsKnob.setAlpha (dynamicsMatched ? 1.0f : dimmedKnobAlpha);
        dynamicsKey.setDimmed (! dynamicsMatched);
        gainView.setMatched (dynamicsMatched);
        matchClearKey.setEnabled (matched || dynamicsMatched);
    }

    // The stereo half, as the split in use solved it. The latency mode is a parameter and
    // changes with no new answer, so which split that is, is looked up at every look.
    if (const auto split = splitInUse (processor); newAnswer || split != stereoSplit)
    {
        stereoSplit = split;
        const auto& bands = view.stereo.bands[static_cast<size_t> (split)];

        // Matched in this mode where this split's answer gives some band something: the other
        // split's gains are not played here.
        auto givesSomething = false;

        for (const auto& band : bands)
            givesSomething = givesSomething || band.sideDb > 0.0f || band.sideDb < 0.0f;

        stereoMatched = view.matched && view.stereo.matched && givesSomething;

        stereoKnob.setAlpha (stereoMatched ? 1.0f : dimmedKnobAlpha);
        stereoKey.setDimmed (! stereoMatched);
        sideView.setMatched (stereoMatched);

        for (size_t b = 0; b < stereoHeld.size(); ++b)
            stereoHeld[b] = stereoMatched && stereoBandIsHeld (bands[b]);

        // An answer whose gains are all nothing is told of too: its bars are dark, and the
        // tooltip and the line say why.
        sideView.setTooltip (view.matched ? stereoTooltip (view.stereo, split) : SideGainView::plainTooltip());
        sideView.setDescription (sideView.getTooltip());

        if (const auto line = view.matched ? stereoLineText (view.stereo, split) : juce::String(); line != stereoLine)
        {
            stereoLine = line;
            repaint (matchReadoutArea());
        }
    }

    // Why the last press of MATCH made no dynamics match: said once for each press, where the
    // read-out says why MATCH could do nothing at all. It comes when the solver has looked, which
    // is a moment after the press.
    if (view.noteSerial != dynamicsNoteSerial)
    {
        dynamicsNoteSerial = view.noteSerial;
        const auto text = noteText (view.note);

        if (text.isNotEmpty())
            matchNote.set (text, juce::Time::getMillisecondCounter());
    }

    // What each band is being given, for as long as the host is calling. What the engine says is
    // its last block's word, and a host that stops calling the plug-in when its transport is
    // stopped leaves that standing: gains of several dB, with nothing playing. The engine counts its
    // blocks; once the count has stood still for a quarter of a second the bars are given
    // nothing, and fall back at their own rate, as the analyzer's live trace beside them falls
    // away. With the next block they are the engine's again.
    {
        const auto blocks = processor.getBands().getBlockCount();
        const auto now = juce::Time::getMillisecondCounter();

        if (blocks != blocksSeen)
        {
            blocksSeen = blocks;
            blocksSeenAt = now;
            hostCalling = true;
        }
        else if (hostCalling && now - blocksSeenAt >= hostStoppedMilliseconds)
        {
            hostCalling = false;
        }

        gainView.setGains (hostCalling ? processor.getBands().getGainsDb() : std::array<float, BandGainView::numBands> {});

        // The side gains go dark with them. A cap belongs to a gain that is being played: with
        // the module switched off or its knob at nothing, there is none to see.
        const auto sideGains = hostCalling ? processor.getBands().getSideGainsDb() : std::array<float, SideGainView::numBands> {};
        auto atWork = false;

        for (const auto gain : sideGains)
            atWork = atWork || std::abs (gain) >= SideGainView::stepDb;

        sideView.setGains (sideGains);
        sideView.setHeld (atWork ? stereoHeld : std::array<bool, SideGainView::numBands> {});
    }
}

void ReferencingPanel::refreshPhase()
{
    const auto lowLatency = splitInUse (processor) == 1;
    const auto on = valueOf (processor, params::id::phaseOn) > 0.5f;

    // Whether the match is for the setting as it is, which goes by parameters as well: looked up
    // at every look.
    const auto stale = phaseLineShows (processor.getDynamics().getView(), lowLatency, valueOf (processor, params::id::dynamicsOn) > 0.5f,
                                       valueOf (processor, params::id::stereoOn) > 0.5f, on, valueOf (processor, params::id::phaseAmount));

    if (stale != phaseLine)
    {
        phaseLine = stale;
        repaint (matchReadoutArea());
    }

    // Low latency has no repair: the cell is dimmed and says why. It works all the same, for the
    // day the mode is Mastering again.
    if (const auto mode = lowLatency ? 1 : 0; mode != phaseMode)
    {
        phaseMode = mode;
        phaseKnob.setAlpha (lowLatency ? dimmedKnobAlpha : 1.0f);
        phaseKey.setDimmed (lowLatency);
        phaseKnob.setTooltip (lowLatency ? PhaseView::lowLatencyReason() : juce::String (phaseKnobWords));
        phaseKnob.setHelpText (phaseKnob.getTooltip());
        phaseKey.setTooltip (lowLatency ? PhaseView::lowLatencyReason() : juce::String (phaseKeyWords));
        phaseKey.setHelpText (phaseKey.getTooltip());
    }

    // What each band loses, for as long as the host is calling: dark with the gain bars beside it.
    const auto heard = hostCalling ? processor.getAnalysis().getMeters() : engine::MeterSnapshot {};
    phaseView.update (heard.arriving, heard.afterPhase, lowLatency, on);
}

void ReferencingPanel::showSmoothing (int choice)
{
    smoothing = juce::jlimit (0, numSmoothings - 1, choice);
    const auto& shown = smoothings[smoothing];

    smoothKey.setCaption (shown.octaves);
    smoothKey.setTitle (juce::String ("Smoothing: ") + shown.octaves + " octave");
    smoothKey.setTooltip (juce::String (shown.words) + " Click for the next of 1/12, 1/6, 1/3, 1/2 and 1 octave; Shift-click for the one before.");
    smoothKey.setHelpText (smoothKey.getTooltip());

    // The key's name is its choice: a screen reader is told that it is another one.
    if (auto* handler = smoothKey.getAccessibilityHandler())
        handler->notifyAccessibilityEvent (juce::AccessibilityEvent::titleChanged);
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
        matchClearKey.setEnabled (matched || dynamicsMatched);

        // Until there is something to scale, the module's controls are dimmed.
        toneKnob.setAlpha (matched ? 1.0f : dimmedKnobAlpha);
        toneKey.setDimmed (! matched);
        smoothKey.setAlpha (matched ? 1.0f : dimmedSmoothAlpha);
        repaint (smoothCaptionArea());

        captureShown = -1.0;
    }

    // How late the plug-in is in this latency mode, and how late Mastering says it is: both at
    // the session's sample rate.
    {
        const auto lowLatency = juce::roundToInt (processor.getState().getRawParameterValue (params::id::latencyMode)->load()) == 1;
        const auto rate = processor.getSampleRate() > 0.0 ? processor.getSampleRate() : 48000.0;
        const auto text = juce::String (latencyMilliseconds (rate, lowLatency)) + " ms";

        if (text != latencyText)
        {
            latencyText = text;
            repaint (latencyReadoutArea());
        }

        const auto mastering = latencyMilliseconds (rate, false);

        if (mastering != masteringShown)
        {
            masteringShown = mastering;

            if (auto* segment = latencySelector.getSegment (0))
            {
                segment->setTooltip (masteringWords (mastering));
                segment->setHelpText (segment->getTooltip());
            }
        }
    }

    // What the read-out says: why MATCH did nothing, or did not match the dynamics, for a moment;
    // else what was matched to; else how much of my mix there is to match with. Its label says
    // "MATCHING" for as long as the dynamics are being solved.
    const auto note = matchNote.showing (juce::Time::getMillisecondCounter(), noteMilliseconds);
    const auto noteShowing = note.isNotEmpty();
    const juce::String label (noteShowing ? "MATCH" : dynamicsSolving ? "MATCHING" : matched ? "MATCHED TO" : "MATCH");
    juce::String text;

    if (noteShowing)
    {
        text = note;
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

    if (text != matchText || label != matchLabel || noteShowing != matchTextIsNote)
    {
        matchText = text;
        matchLabel = label;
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
    refreshMatch();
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
        chooseSlot (static_cast<int> (character - '1'));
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
                                  safe->loadInto (slot, file);
                          });
}

//==============================================================================
void ReferencingPanel::chooseSlot (int slot)
{
    auto& references = processor.getReferences();

    if (slot == references.getActive())
        return;

    references.setActive (slot);
    processor.noteStateChange();
}

void ReferencingPanel::changeRegion (reference::Region region)
{
    auto& references = processor.getReferences();

    if (references.getSlot (activeIndex).status == Status::empty)
        return;

    // (The region as the slot keeps it, before and after: asked for again as it is, or for
    // more than the file holds, it is the same region, and the session saves what it did.)
    const auto before = references.getSlot (activeIndex).region;
    references.setRegion (activeIndex, region);

    if (references.getSlot (activeIndex).region != before)
        processor.noteStateChange();
}

void ReferencingPanel::findLoudest()
{
    auto& references = processor.getReferences();

    // (It looks through the reference as it is in memory: without that it does nothing.)
    if (references.getActiveAudio() == nullptr)
        return;

    // (Pressed again, it finds the same twenty seconds: nothing has changed then.)
    const auto slot = references.getActive();
    const auto before = references.getSlot (slot).region;
    references.findLoudest();

    if (references.getSlot (slot).region != before)
        processor.noteStateChange();
}

void ReferencingPanel::clearSlot()
{
    auto& references = processor.getReferences();

    if (references.getSlot (activeIndex).status == Status::empty)
        return;

    references.clear (activeIndex);
    processor.noteStateChange();
}

void ReferencingPanel::loadInto (int slot, const juce::File& file)
{
    processor.getReferences().load (slot, file);
    processor.noteStateChange();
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

    if (placed > 0)
        processor.noteStateChange();
}

} // namespace proref::ui
