#pragma once

#include "AnalyzerView.h"
#include "BandGainView.h"
#include "Knob.h"
#include "MetersView.h"
#include "PhaseView.h"
#include "SideGainView.h"
#include "WaveformView.h"
#include "Widgets.h"
#include "engine/DynamicsMatch.h"

#include <array>
#include <cstdint>
#include <memory>

namespace proref
{
class Processor;
}

namespace proref::ui
{

/** Words that are shown for a few seconds and then let go of: why the last press of MATCH did
    less than was asked.

    The time it goes by is the machine's count of milliseconds since it started, which is 32 bits
    wide and is back at nothing every 49.7 days. So the note keeps when it was set and not when it
    ends (the difference of two such counts is right across the turn, where a sum is not), and it
    is emptied when its time is over: a note that is over stays over, wherever the count stands
    later.
*/
class TimedNote final
{
public:
    void set (const juce::String& words, juce::uint32 nowMilliseconds)
    {
        text = words;
        since = nowMilliseconds;
    }

    void clear()                                { text.clear(); }

    /** The words, for as long as they are to be shown; nothing from then on. Ask at least once
        within 49 days of setting it (the window asks thirty times a second).
    */
    juce::String showing (juce::uint32 nowMilliseconds, juce::uint32 forMilliseconds)
    {
        if (text.isNotEmpty() && nowMilliseconds - since >= forMilliseconds)
            text.clear();

        return text;
    }

private:
    juce::String text;
    juce::uint32 since = 0;
};

/** Everything under the header: the A/B switch and the level match, the MATCH key that makes
    every match with what it has to say, the analyzer, the reference slots with the waveform and
    region of the active one, the meters, and along the foot the modules that change the sound:
    the EQ match, the dynamics match, the stereo match and the phase repair.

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

    /** What the read-out beside MATCH says, and the label in front of it: "MATCH", "MATCHING"
        while the dynamics and the stereo match are being solved, "MATCHED TO" before the
        reference's name. And whether what it says is a note: why the last press of MATCH did
        less than was asked, shown for a few seconds in the colour that warns.
    */
    juce::String getMatchReadout() const        { return matchText; }
    juce::String getMatchLabel() const          { return matchLabel; }
    bool isMatchReadoutANote() const            { return matchTextIsNote; }
    juce::String getLatencyReadout() const      { return latencyText; }

    /** What the right end of the read-out says of the stereo match as it stands, in the latency
        mode as it is: why there is none, or what held it. Nothing where nothing held it, nothing
        while the phase line has its place, and nothing while a note is shown (a note has the
        whole glass).
    */
    juce::String getStereoLine() const          { return matchTextIsNote || phaseLine ? juce::String() : stereoLine; }

    /** What stands there instead while the bands play a match made for another Phase setting
        (phaseLineShows): that MATCH has to be pressed again. Nothing at other times, and nothing
        while a note is shown.
    */
    juce::String getPhaseLine() const           { return phaseLine && ! matchTextIsNote ? getPhaseLineText() : juce::String(); }
    static juce::String getPhaseLineText();

    /** The room kept for either line at the read-out's right end, in pixels. */
    static constexpr int stereoLineRoom = 204;

    /** The read-out's glass, in the panel's own coordinates. */
    static juce::Rectangle<int> getMatchReadoutBounds();

    /** How wide the read-out's text may be beside its label as it is now, in pixels; a longer
        one is drawn shortened. And the line of key hints under the latency mode. (For the tests:
        every text the window can print has to fit where it is printed.)
    */
    float getMatchReadoutRoom() const;
    static juce::String getKeyHints();
    static juce::String getSmoothCaption();         // printed over Smooth's key

    /** What the read-out says for a few seconds when MATCH made no dynamics match, and so no
        stereo match either.
    */
    static juce::String noteText (engine::DynamicsView::Note);

    /** The stereo line for a match's stereo half as one split solved it (0: the linear-phase
        split, 1: the tree): the first that applies. And every line there is.
    */
    static juce::String stereoLineText (const engine::StereoView&, int split);
    static juce::StringArray stereoLines();

    /** One band of a stereo match in a sentence, for the side bars' tooltip; whether a guard
        held it (its bar then has a cap); and the whole tooltip.
    */
    static juce::String stereoBandText (const dsp::StereoBand&, int band);
    static bool stereoBandIsHeld (const dsp::StereoBand&) noexcept;
    static juce::String stereoTooltip (const engine::StereoView&, int split);

    /** True while the bands play a match that was made for another Phase setting than the one
        that stands, so that MATCH has to be pressed again for the two to belong together. It goes
        by the match that is held and by the parameters, in the latency mode as it is: `phaseOn`
        and `phaseAmount` are the Phase key and its Amount in percent (with the key off the setting
        is 0, whatever the Amount). Never while a solve is running, nor in Low latency, which has
        no phase repair, nor with the Dynamics key and the Stereo key both off.
    */
    static bool phaseLineShows (const engine::DynamicsView&, bool lowLatency, bool dynamicsOn, bool stereoOn,
                                bool phaseOn, float phaseAmount) noexcept;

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
    static constexpr const char* coherenceId = "coherence";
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
    static constexpr const char* dynamicsId = "dynamics";
    static constexpr const char* dynamicsOnId = "dynamics-on";
    static constexpr const char* dynamicsGainId = "dynamics-gain";
    static constexpr const char* stereoId = "stereo";
    static constexpr const char* stereoOnId = "stereo-on";
    static constexpr const char* stereoGainId = "stereo-gain";
    static constexpr const char* phaseId = "phase";
    static constexpr const char* phaseOnId = "phase-on";
    static constexpr const char* phaseLossId = "phase-loss";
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
    void showSmoothing (int choice);
    void refreshDynamics();
    void refreshPhase();
    void refreshMatch();
    void pressMatch();
    void chooseFile();
    void setListening (bool toB);

    // What the user does to the references. Each changes what the session saves, and tells the
    // host so (Processor::noteStateChange) when it has changed anything.
    void chooseSlot (int slot);
    void changeRegion (reference::Region);
    void findLoudest();
    void clearSlot();
    void loadInto (int slot, const juce::File&);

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
    KeyButton toneKey, smoothKey;
    int smoothing = 0;                      // which of Smooth's choices its key shows

    // The dynamics match.
    KnobSlider dynamicsKnob;
    KeyButton dynamicsKey;
    BandGainView gainView;

    // The stereo match.
    KnobSlider stereoKnob;
    KeyButton stereoKey;
    SideGainView sideView;

    // The phase repair.
    KnobSlider phaseKnob;
    KeyButton phaseKey;
    PhaseView phaseView;

    // What makes every match, and what the modules share.
    KeyButton matchEqKey, matchClearKey;
    Segmented latencySelector;

    std::unique_ptr<juce::ParameterAttachment> listenAttachment, matchAttachment, monitorAttachment, modeAttachment;
    std::unique_ptr<juce::ParameterAttachment> toneOnAttachment, smoothAttachment, latencyAttachment, regionLowAttachment, regionHighAttachment;
    std::unique_ptr<juce::ParameterAttachment> dynamicsOnAttachment, stereoOnAttachment, phaseOnAttachment;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> trimAttachment, toneAttachment, dynamicsAttachment, stereoAttachment, phaseAttachment;
    std::unique_ptr<juce::FileChooser> chooser;

    reference::ReferenceLibrary::Slot activeSlot;
    int activeIndex = 0;
    juce::String levelText;
    bool levelOver = false;

    juce::String matchText, matchLabel { "MATCH" }, latencyText;
    bool matchTextIsNote = false, matched = false;
    int toneRevision = -1;

    bool dynamicsMatched = false, dynamicsSolving = false;
    int dynamicsRevision = -1;

    // The stereo half as it is shown: of the split the latency mode uses, picked at every look.
    bool stereoMatched = false;
    int stereoSplit = -1;
    std::array<bool, SideGainView::numBands> stereoHeld {};
    juce::String stereoLine;

    bool phaseLine = false;                 // the match is for another Phase setting
    int phaseMode = -1;                     // which latency mode the Phase cell is drawn for: 1 is Low latency
    int dynamicsNoteSerial = 0;             // of the last note of the dynamics that was shown, or was there when the window opened
    std::uint32_t blocksSeen = 0;           // the engine's count of blocks when it was last seen to have moved
    juce::uint32 blocksSeenAt = 0;          // and when that was
    bool hostCalling = false;               // audio is running: the count has moved within the last quarter of a second
    int masteringShown = -1;                // the lateness the Mastering segment says it has, in ms
    double captureShown = -1.0;
    TimedNote matchNote;                    // why MATCH could not match, for a few seconds
    bool dropping = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReferencingPanel)
};

} // namespace proref::ui
