#pragma once

#include "BandEngine.h"
#include "CaptureBuffer.h"
#include "ToneMatch.h"
#include "dsp/DynamicsSolve.h"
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
*/
struct DynamicsData
{
    bool valid = false;
    std::array<dsp::BandSolution, dsp::BandLayout::numBands> bands {};      // their `seconds` are not kept: see mineSeconds
    std::array<std::array<int, 2>, dsp::BandLayout::numBands> eqShift {};   // hundredths of a dB, [band][linear-phase bands, tree's], at the solve
    double mineSeconds = 0.0;                   // how much of my audio it was solved from
    juce::String referenceName, referenceHash;  // what it was matched to
    reference::Region region;                   // and which stretch of it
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
};

/** The dynamics match: the module that makes each band of my mix move in level the way the
    reference's does.

    Three parties. The message thread says when MATCH is pressed, and gets the answer a moment
    later: solving takes a second or two, and nobody waits for it. The module's own thread does
    the work: it measures how the reference's levels move (once, as soon as a reference and its
    region have been left alone for a moment, and gives that back to be kept with the slot),
    reads my mix as it was captured, through the EQ as it is, solves, and makes the program that
    the band engine plays. And it makes that program again whenever the EQ changes: the EQ moves
    each band's level, and the program has to know where a band stands.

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
                   std::function<void (const ReferenceTake&, const dsp::ReferenceDynamics&)> keepReference);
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
    */
    void startMatch (const juce::String& referenceName, const juce::String& referenceHash, reference::Region);

    /** MATCH was pressed and there can be no dynamics match, for this reason. Dynamics that
        were matched to this same reference and region stay; any others go, since the EQ now
        belongs to another reference than they do.
    */
    void cannotMatch (DynamicsView::Note, const juce::String& referenceHash, reference::Region);

    /** Forgets the match: the bands are left as they are. */
    void clearMatch();

    /** A match from a saved session (one that is not valid: none). */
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
        keep the host's message thread only so long: a solve takes a second at 48 kHz, three
        at 192 kHz, and more on a machine that is busy. The module's own thread does the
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

    /** Measures how the active reference's levels move, on the calling thread, if it is in
        memory and that is not known yet for its region. The module's own thread does this once
        a reference has been left alone for a moment; this is for the tests and the tools, which
        do not wait for it. True if it is known when this returns.
    */
    bool measureReference();

    //==============================================================================
    /** A match as it is saved: every number as 16 bits, 151 a band. And back: not valid unless
        the text holds exactly that, with every number where the solver could have put it.
        (The names, the region and the seconds are kept beside it by whoever saves.)
    */
    static juce::String pack (const DynamicsData&);
    static DynamicsData unpack (const juce::String&);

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

    static dsp::ReferenceDynamics measure (const ReferenceTake&, const std::function<bool()>& shouldStop);
    bool readMine (const Job&, double rate, dsp::SeriesWriter& fir, dsp::SeriesWriter& tree);

    BandEngine& engine;
    CaptureBuffer& capture;
    std::function<ToneState()> readTone;
    std::function<ReferenceTake()> readReference;
    std::function<void (const ReferenceTake&, const dsp::ReferenceDynamics&)> keepReference;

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
