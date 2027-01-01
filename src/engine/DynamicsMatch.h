#pragma once

#include "BandEngine.h"
#include "CaptureBuffer.h"
#include "ToneMatch.h"
#include "dsp/DynamicsSolve.h"
#include "dsp/StereoSolve.h"
#include "reference/ReferenceAudio.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>

namespace proref::engine
{

/** What a press of MATCH keeps of the dynamics: each band's instruction as the solver found it,
    and how loud the EQ made each band then. From these the program for the audio thread is made,
    and made again when the EQ changes, without matching again. Saved with the session.

    And the stereo match of the same press: each band's side gain for both splits, or the note
    that says why there is none. It stands on the same reading of my mix as the dynamics, and
    there is none without them: where `valid` is false, `stereo` holds nothing.
*/
struct DynamicsData
{
    bool valid = false;
    std::array<dsp::BandSolution, dsp::BandLayout::numBands> bands {};      // their `seconds` are not kept: see mineSeconds
    std::array<std::array<int, 2>, dsp::BandLayout::numBands> eqShift {};   // hundredths of a dB, [band][linear-phase bands, tree's], at the solve
    double mineSeconds = 0.0;                   // how much of my audio it was solved from
    juce::String referenceName, referenceHash;  // what it was matched to
    reference::Region region;                   // and which stretch of it
    dsp::StereoSolution stereo;                 // the stereo match of the same press
    float phasePercent = 0.0f;                  // the Phase setting of the press (see startMatch), or phaseNotKnown
};

/** What the window shows of the stereo match: both splits' bands, since the latency mode says
    which of the two plays and changes without a new match.
*/
struct StereoView
{
    bool matched = false;                       // there are side gains to play: one of them, in either split, is not 0
    bool solved = false;                        // the solve ran and no note stopped it. False, too, where no stereo match was ever made: the bands then say nothing
    dsp::StereoNote note = dsp::StereoNote::none;   // why there are none
    std::array<std::array<dsp::StereoBand, dsp::BandLayout::numBands>, 2> bands {};     // [split][band]: linear-phase, then the tree
};

/** What the window shows of the dynamics match. */
struct DynamicsView
{
    /** Why the last press of MATCH made no dynamics match. */
    enum class Note
    {
        none,
        needsMyMix,             // too little of my mix has sounded: ten seconds are the least
        needsReferenceAudio,    // the reference's file is gone, and how its levels move was never measured
        needsLongerReference    // the reference's region holds too little sound
    };

    bool matched = false;       // there are dynamics to play
    bool solving = false;       // MATCH was pressed and the answer is on its way
    Note note = Note::none;
    int noteSerial = 0;         // goes up each time a note is set
    std::array<dsp::BandSolution, dsp::BandLayout::numBands> bands {};
    StereoView stereo;          // the stereo match of the same press: nothing in it unless `matched` above is true
    float phasePercent = 0.0f;  // the Phase setting the match was made for, in percent (0: Phase off), or DynamicsMatch::phaseNotKnown
    juce::String referenceName;
    int revision = 0;           // goes up whenever anything above changes
};

/** The EQ match as the dynamics match needs it: the bands come after the EQ, so how loud each
    one is depends on what the EQ does.
*/
struct ToneState
{
    MatchData match;
    ToneSettings settings;
    dsp::GridCurve applied {};  // what the EQ really does now, in dB
    int revision = 0;           // the EQ's own: another number, another EQ
};

/** The active reference slot, in one consistent read. */
struct ReferenceTake
{
    int slot = -1;
    bool loading = false;                       // its file is being read: the audio is on its way
    juce::String name, hash;
    reference::Region region;
    reference::ReferenceAudio::Ptr audio;       // nullptr unless it is in memory
    dsp::ReferenceDynamics dynamics;            // valid only if they were measured for this region
    dsp::ReferenceStereo stereo;                // how wide the region is: the same
};

/** What the module measured of a reference's region, to be kept with its slot. */
struct ReferenceMeasures
{
    bool hasDynamics = false;                   // false: the dynamics were kept already, and stay as they are kept
    dsp::ReferenceDynamics dynamics;
    dsp::ReferenceStereo stereo;
};

/** The dynamics match: the module that makes each band of my mix move in level the way the
    reference's does.

    The stereo match is made here too, by the same press and from the same reading of my mix:
    one job, one answer, one program for the band engine with both halves in it.

    Three parties. The message thread says when MATCH is pressed, and gets the answer a moment
    later: solving takes a second or two, and nobody waits for it. The module's own thread does
    the work: it measures how the reference's levels move and how wide it is (once, as soon as a
    reference and its region have been left alone for a moment, and gives that back to be kept
    with the slot), reads my mix as it was captured, through the EQ as it is, solves, and makes
    the program that the band engine plays. And it makes that program again whenever the EQ
    changes: the EQ moves each band's level, and the program has to know where a band stands.

    Whoever cannot wait for the thread (a restored session, an offline bounce, the tests) calls
    update(), which does the same work on the calling thread. The same audio gives the same
    answer, bit for bit, on either.
*/
class DynamicsMatch final : private juce::Thread
{
public:
    /** `readTone` and `readReference` are asked whenever the module needs to know how things
        stand, and `keepReference` is given what it measured of a reference: all three on the
        module's thread and on whichever thread calls into it, never with one of its locks held
        that another call into it would wait for.
    */
    DynamicsMatch (BandEngine&, CaptureBuffer&,
                   std::function<ToneState()> readTone,
                   std::function<ReferenceTake()> readReference,
                   std::function<void (const ReferenceTake&, const ReferenceMeasures&)> keepReference);
    ~DynamicsMatch() override;

    /** Stops the module's thread and whatever it was solving: onDataChange is not called again.
        For its owner's destructor.
    */
    void shutdown();

    /** Called when the match itself has become another without anybody having called in for
        it: a solve has ended and its answer is kept, or it has ended without one and the
        dynamics of another reference went with it, or prepare() has stopped it and they went
        then. On whichever thread did the solving or the preparing, with none of the module's
        locks held. (What a caller does to the match with startMatch, cannotMatch, clearMatch
        or setData, the caller knows of.)
    */
    std::function<void()> onDataChange;

    /** Before audio starts, and whenever the sample rate changes. The match is kept; a solve
        that was running is not (my mix as it was captured is gone with the old rate), and the
        program is made again at the next update(). The press that solve was for is answered
        here, as one for which too little of my mix had sounded: dynamics that were matched to
        another reference or region go, since the EQ belongs to that press already.
    */
    void prepare (double sampleRate);

    //==============================================================================
    // Any thread but the audio thread.

    /** MATCH: my mix as it is captured now, against this reference's region. Returns at once;
        the view says `solving` until the answer is there.

        `phasePercent` is the Phase setting of this moment: the Phase Amount in percent with the
        Phase key on, 0 with it off. My mix is captured before the phase repair, and in Mastering
        the bands come after it: so Mastering's half of the answer is solved from my mix as the
        repair at that setting puts it out. Low latency has no repair, and what is its own in the
        answer (its side gains, anchors and make-up) is solved from my mix as it is. The dynamics
        curve of a band is one for both modes, and is Mastering's.
    */
    void startMatch (const juce::String& referenceName, const juce::String& referenceHash, reference::Region, float phasePercent = 0.0f);

    /** MATCH was pressed and there can be no dynamics match, for this reason. Dynamics that
        were matched to this same reference and region stay; any others go, since the EQ now
        belongs to another reference than they do.
    */
    void cannotMatch (DynamicsView::Note, const juce::String& referenceHash, reference::Region);

    /** Forgets the match: the bands are left as they are. */
    void clearMatch();

    /** A match from a saved session (one that is not valid: none, and no stereo match either,
        whatever came with it).
    */
    void setData (const DynamicsData&);

    DynamicsData getData() const;
    DynamicsView getView() const;

    /** The match as a session is to save it. While a press of MATCH for another reference or
        region has still to be answered, the EQ is that reference's already and the dynamics
        held here are not: saved together, the two would come back as a pair that was never
        pressed. Then this gives none. (Call waitForAnswer() first: a solve that ends in time
        is waited for, and what is left is one that takes longer than a save may, or whose
        reference is still being read from its file.)
    */
    DynamicsData getDataForState() const;

    /** Waits until the press of MATCH has its answer, `milliseconds` at the longest. True if
        no press is waiting for one when this returns. False if the time ran out with the solve
        still under way, and false at once if the press waits for its reference to be read
        from its file: nobody knows how long that takes. For a session being saved, which may
        keep the host's message thread only so long: a solve of a minute of my mix was
        measured at 1.3 s at 48 kHz and 5 s at 192 kHz, with the Phase key on at 1.6 and
        6.7 s, and takes longer on a machine that is busy. The module's own thread does the
        solving meanwhile, and needs nothing from the thread that waits.
    */
    bool waitForAnswer (int milliseconds);

    /** Finishes whatever is pending, on the calling thread: a solve that MATCH started, and the
        program for the band engine. The module's own thread does both by itself; this is for
        whoever cannot wait for it. If that thread is in the middle of the same work, this waits
        for it instead: the result is the same. A solve whose reference is still being read
        from its file is left to the thread.
    */
    void update();

    /** Measures how the active reference's levels move and how wide it is, on the calling
        thread, if it is in memory and either is not known yet for its region. The module's own
        thread does this once a reference has been left alone for a moment; this is for the
        tests and the tools, which do not wait for it. True if how its levels move is known
        when this returns.
    */
    bool measureReference();

    //==============================================================================
    /** A match as it is saved: every number as 16 bits, 151 a band. And back: not valid unless
        the text holds exactly that, with every number where the solver could have put it.
        (The names, the region and the seconds are kept beside it by whoever saves.)
    */
    static juce::String pack (const DynamicsData&);
    static DynamicsData unpack (const juce::String&);

    /** The stereo match as it is saved beside that, under a name of its own: nothing, for one
        that neither is valid nor has a note to keep. And back: none unless the text holds
        exactly a stereo match, with every number where the solver could have put it.
    */
    static juce::String packStereo (const dsp::StereoSolution&);
    static dsp::StereoSolution unpackStereo (const juce::String&);

    /** The Phase setting as a match keeps it: in tenths of a percent, as the parameter has it.
        As a session saves it, and back: phaseNotKnown for a text that is anything else than a
        plain number from 0 to 100.
    */
    static float phaseAsKept (float percent) noexcept;
    static juce::String phaseToText (float percent);
    static float phaseFromText (const juce::String&);

    /** A match of which it cannot be said what Phase setting it was made for. */
    static constexpr float phaseNotKnown = -1.0f;

    /** How much of my mix the solver's phase repair hears before the part it is measured on, in
        seconds: a repair that has only just been started has not found what is wrong yet, and
        the one that the bands stand behind has been running for as long as the song.
    */
    static constexpr double phaseLeadIn = 6.0;

    /** How much of my mix has to have sounded before a dynamics match can be made, in seconds. */
    static constexpr double minimumSeconds = 10.0;

    /** How long a reference and its region have to be left alone before the module measures
        them by itself, in polls of its thread (fifteen milliseconds each).
    */
    static constexpr int settledPolls = 20;

private:
    /** One press of MATCH, until it is answered. */
    struct Job
    {
        bool active = false;
        int serial = 0;                         // of the cancelling: another number by now, and the job is void
        juce::String name, hash;
        reference::Region region;
        CaptureBuffer::Hold hold;               // my mix, held still until it has been read
        ToneState tone;                         // the EQ at the press
        float phase = 0.0f;                     // the Phase setting at the press, in percent
    };

    /** The program as the band engine was last given it: what says whether it is another now. */
    struct Given
    {
        bool anything = false;
        bool valid = false;
        int dataSerial = 0;
        int toneRevision = 0;                   // the EQ it was made for
        std::array<std::array<int, 2>, dsp::BandLayout::numBands> anchors {};   // hundredths of a dBFS
    };

    void run() override;
    bool runJob();                              // with solveLock held
    void measureAhead();                        // with solveLock held
    void giveProgram();                         // with solveLock held
    void cancel (Job& dropped);                 // with dataLock held
    void fail (const Job&, DynamicsView::Note);
    void abandon (const Job&);
    bool isCancelled (const Job&) const noexcept;
    bool forget (DynamicsView::Note, const juce::String& hash, reference::Region);  // with dataLock held; true if a match went
    void showData();                            // with dataLock held

    static ReferenceMeasures measure (const ReferenceTake&, bool withDynamics, const std::function<bool()>& shouldStop);
    bool readMine (const Job&, double rate, dsp::SeriesWriter& fir, dsp::SeriesWriter& tree);

    BandEngine& engine;
    CaptureBuffer& capture;
    std::function<ToneState()> readTone;
    std::function<ReferenceTake()> readReference;
    std::function<void (const ReferenceTake&, const ReferenceMeasures&)> keepReference;

    // One piece of work at a time, on the module's thread or on a caller of update(): held from
    // a job's first step to its last, and while a program is made and given. Taken before
    // dataLock, which is taken before the band engine's own lock for giving.
    juce::CriticalSection solveLock;
    Given given;                                // solveLock
    juce::String watchedHash;                   // solveLock: the reference the thread saw at its last poll,
    reference::Region watchedRegion;            //   and for how many polls in a row
    int watchedSlot = -1, watchedPolls = 0;
    std::atomic<int> waiting { 0 };             // callers that want solveLock: measuring ahead of MATCH makes way

    // What the callers and the work share. Never held while anything outside the module is
    // called: not the readers above, not the capture, not the band engine.
    mutable juce::CriticalSection dataLock;
    double sampleRate = 0.0;                    // 0 until prepared
    DynamicsData data;
    DynamicsView view;
    Job pending;
    bool parked = false;                        // the pending job has been put back to wait for its reference's file
    juce::String askedHash;                     // what MATCH was last pressed for: while the view says
    reference::Region askedRegion;              //   `solving`, that press has still to be answered
    int dataSerial = 0;                         // goes up whenever the program has to be made again
    std::atomic<int> cancelSerial { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (DynamicsMatch)
};

} // namespace proref::engine
