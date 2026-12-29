#pragma once

#include "ReferenceAudio.h"
#include "ReferencePlayer.h"
#include "dsp/DynamicsSolve.h"
#include "dsp/StereoSolve.h"

#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>

#include <array>
#include <atomic>
#include <memory>

namespace proref::reference
{

/** The eight reference slots: which file is in each, the region chosen in it, and how that
    region measures: its loudness and tone, and how its levels move and how wide it is (which
    the dynamics match measures and gives back to be kept here).

    One slot is active: its audio is in memory, at the session's sample rate, and is what the
    player plays. The others keep their profile and waveform (so they can be looked at, and are
    saved with the session) and load in a moment when they are made active. Files are read on the
    library's own thread. Everything here may be called from the message thread; it tells its
    listeners, on the message thread, when anything changes.
*/
class ReferenceLibrary final : public juce::ChangeBroadcaster,
                               private juce::Thread
{
public:
    static constexpr int numSlots = 8;

    enum class Status
    {
        empty,
        loading,    // the active slot, while its file is read
        ready,      // has a file (in memory if it is the active slot)
        offline,    // its file has gone missing: the saved profile is still compared against
        failed      // its file could not be used: see the message
    };

    struct Slot
    {
        Status status = Status::empty;
        juce::File file;
        juce::String name;          // the file's name without its extension
        juce::String message;       // why it failed
        juce::String hash;
        double duration = 0.0;      // seconds
        Region region;              // end of zero: to the end
        Profile profile;            // of the region
        std::shared_ptr<const Overview> overview;
        dsp::ReferenceDynamics dynamics;    // how the levels of `dynamicsRegion` move: what the dynamics match needs
        dsp::ReferenceStereo stereo;        // how wide `dynamicsRegion` is: what the stereo match needs. Only beside dynamics
        Region dynamicsRegion;
    };

    /** The active slot as the dynamics match needs it, in one consistent read. */
    struct DynamicsTake
    {
        int slot = -1;
        Status status = Status::empty;
        juce::String name, hash;
        Region region;
        ReferenceAudio::Ptr audio;          // nullptr unless it is in memory
        dsp::ReferenceDynamics dynamics;    // valid only if they were measured for this region
        dsp::ReferenceStereo stereo;        // the same
    };

    explicit ReferenceLibrary (ReferencePlayer&);
    ~ReferenceLibrary() override;

    /** The session's sample rate, from prepareToPlay. A change reloads the active reference. */
    void setSessionRate (double sampleRate);

    /** Puts a file in a slot and makes that slot the active one. */
    void load (int slot, const juce::File&);

    /** Empties a slot. */
    void clear (int slot);

    /** Makes a slot the active one. */
    void setActive (int slot);
    int getActive() const;

    Slot getSlot (int slot) const;

    /** Chooses the region of a slot (clamped to its file). */
    void setRegion (int slot, Region);

    /** Puts the active slot's region on its loudest twenty seconds. */
    void findLoudest();

    /** The active reference's audio, or nullptr while there is none in memory. */
    ReferenceAudio::Ptr getActiveAudio() const;

    /** The active slot for the dynamics match. Any thread. */
    DynamicsTake getDynamicsTake() const;

    /** Keeps what was measured of a region's dynamics with its slot, if the slot still holds the
        file with that hash (false if it does not). Any thread: the dynamics match measures on a
        thread of its own.
    */
    bool setDynamics (int slot, const juce::String& hash, Region, const dsp::ReferenceDynamics&);

    /** Keeps how wide a region was measured to be, beside its dynamics: false, with nothing
        kept, unless the slot still holds the file with that hash and its dynamics are kept for
        this very region. (One region for the two: a width without dynamics is of no use to a
        match, and both are measured in one pass.) Any thread. What is saved of the dynamics is
        not touched.
    */
    bool setStereo (int slot, const juce::String& hash, Region, const dsp::ReferenceStereo&);

    /** A region's dynamics as they are saved: every number as 16 bits, 204 a band (nothing, for
        dynamics that are not valid). And back: not valid unless the text holds exactly that,
        with every number where it can be.
    */
    static juce::String packDynamics (const dsp::ReferenceDynamics&);
    static dsp::ReferenceDynamics unpackDynamics (const juce::String&);

    /** A region's width as it is saved (nothing, for one that is not valid), and back: not
        valid unless the text holds exactly a profile, with every number where it can be.
    */
    static juce::String packStereo (const dsp::ReferenceStereo&);
    static dsp::ReferenceStereo unpackStereo (const juce::String&);

    /** The gated loudness (LUFS) and true peak (dBTP) of the active reference's region, for the
        audio thread; minus infinity when there is none.
    */
    float getActiveLoudness() const noexcept { return activeLoudness.load (std::memory_order_acquire); }
    float getActiveTruePeak() const noexcept { return activeTruePeak.load (std::memory_order_acquire); }

    /** Everything that is saved with the session, and its restoring. */
    juce::ValueTree toState() const;
    void fromState (const juce::ValueTree&);

    static const juce::Identifier stateType;

    /** For the tests: waits until nothing is being loaded. False if that took longer than asked. */
    bool waitUntilLoaded (int timeoutMs) const;

private:
    void run() override;
    void startLoadingActive();          // with the lock held
    void publishActive();               // with the lock held
    void updateProfile (int slot);      // with the lock held

    ReferencePlayer& player;

    mutable juce::CriticalSection lock;
    std::array<Slot, numSlots> slots;
    int active = 0;
    double sessionRate = 0.0;
    ReferenceAudio::Ptr activeAudio;

    // What the thread should load next: bumped every time that changes, so that a load which is
    // no longer wanted is abandoned and its result thrown away.
    std::atomic<int> wanted { 0 };
    int loaded = 0;
    juce::File wantedFile;
    double wantedRate = 0.0;
    std::atomic<bool> busy { false };

    std::atomic<float> activeLoudness { -std::numeric_limits<float>::infinity() };
    std::atomic<float> activeTruePeak { -std::numeric_limits<float>::infinity() };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ReferenceLibrary)
};

} // namespace proref::reference
