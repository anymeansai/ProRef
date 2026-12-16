#pragma once

#include "AnalyzerView.h"
#include "Knob.h"
#include "MetersView.h"
#include "WaveformView.h"
#include "Widgets.h"

#include <array>
#include <memory>

namespace proref
{
class Processor;
}

namespace proref::ui
{

/** Everything under the header: the A/B switch and the level match, the analyzer, the reference
    slots with the waveform and region of the active one, the meters, and along the foot the
    modules that change the sound: so far the EQ match, with its MATCH key.

    It reads the processor's measurements thirty times a second and never makes the audio thread
    wait. Audio files dropped anywhere on it go into the reference slots.
*/
class ReferencingPanel final : public juce::Component,
                               public juce::FileDragAndDropTarget,
                               private juce::ChangeListener,
                               private juce::Timer
{
public:
    ReferencingPanel (Skin&, Processor&);
    ~ReferencingPanel() override;

    /** A key that reached the window without anything using it: A and B switch, 1 to 8 choose a
        reference, M matches. True if it was used.
    */
    bool handleKey (const juce::KeyPress&);

    /** Call after the skin's theme has changed. */
    void themeChanged();

    /** Reads the measurements now, as the timer does (for the tests and the snapshot tool). */
    void refreshNow();

    /** What the level read-out beside the level match shows. */
    juce::String getLevelReadout() const        { return levelText; }

    /** What the read-out beside MATCH says. */
    juce::String getMatchReadout() const        { return matchText; }
    juce::String getLatencyReadout() const      { return latencyText; }

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    bool isInterestedInFileDrag (const juce::StringArray& files) override;
    void fileDragEnter (const juce::StringArray& files, int x, int y) override;
    void fileDragExit (const juce::StringArray& files) override;
    void filesDropped (const juce::StringArray& files, int x, int y) override;

    // Component IDs, for the tests and the snapshot tool.
    static constexpr const char* listenAId = "listen-a";
    static constexpr const char* listenBId = "listen-b";
    static constexpr const char* levelMatchId = "level-match";
    static constexpr const char* monitorId = "monitor";
    static constexpr const char* analyzerId = "analyzer";
    static constexpr const char* waveformId = "waveform";
    static constexpr const char* metersId = "meters";
    static constexpr const char* slotIdPrefix = "slot-";        // slot-1 to slot-8
    static constexpr const char* playId = "play";
    static constexpr const char* playModeId = "play-mode";
    static constexpr const char* findLoudestId = "find-loudest";
    static constexpr const char* loadId = "load";
    static constexpr const char* clearId = "clear";
    static constexpr const char* trimId = "trim";
    static constexpr const char* toneId = "tone";
    static constexpr const char* toneOnId = "tone-on";
    static constexpr const char* toneSmoothId = "tone-smooth";
    static constexpr const char* matchId = "match";
    static constexpr const char* matchClearId = "match-clear";
    static constexpr const char* latencyModeId = "latency-mode";
    static constexpr const char* regionLowId = "region-low";
    static constexpr const char* regionHighId = "region-high";

private:
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void refreshSlots();
    void refreshLevelReadout();
    void refreshTone();
    void pressMatch();
    void chooseFile();
    void setListening (bool toB);

    Skin& skin;
    Processor& processor;

    ABSwitch abSwitch;
    KeyButton matchKey;
    Segmented monitorSelector;
    AnalyzerView analyzer;
    juce::OwnedArray<KeyButton> slotKeys;
    WaveformView waveform;
    KeyButton playKey;
    Segmented modeSelector;
    KeyButton loudestKey, loadKey, clearKey;
    MetersView meters;
    KnobSlider trimKnob;

    // The EQ match.
    KnobSlider toneKnob;
    KeyButton toneKey;
    Segmented smoothSelector;
    KeyButton matchEqKey, matchClearKey;
    Segmented latencySelector;

    std::unique_ptr<juce::ParameterAttachment> listenAttachment, matchAttachment, monitorAttachment, modeAttachment;
    std::unique_ptr<juce::ParameterAttachment> toneOnAttachment, smoothAttachment, latencyAttachment, regionLowAttachment, regionHighAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> trimAttachment, toneAttachment;
    std::unique_ptr<juce::FileChooser> chooser;

    reference::ReferenceLibrary::Slot activeSlot;
    int activeIndex = 0;
    juce::String levelText;
    bool levelOver = false;

    juce::String matchText, latencyText;
    bool matchTextIsNote = false, matched = false;
    int toneRevision = -1;
    double captureShown = -1.0;
    juce::String matchNote;                 // why MATCH could not match, for a few seconds
    juce::uint32 matchNoteUntil = 0;
    bool dropping = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReferencingPanel)
};

} // namespace proref::ui
