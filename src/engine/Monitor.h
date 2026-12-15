#pragma once

#include <atomic>

namespace proref::engine
{

/** What is sent to the output of whichever side is heard. */
enum class MonitorMode
{
    stereo = 0,
    left,
    right,
    mid,
    side
};

/** The A/B switch, on the audio thread.

    A is my signal; B is the reference, brought to my loudness. Switching crossfades over 50 ms.
    B's gain moves in a 12 ms ramp and only while A is all that is heard, so the reference never
    changes level under the listener's ears. The monitor modes crossfade over 10 ms.

    While A is all that is heard, in stereo, the buffer is not touched: my signal leaves exactly
    as it came.
*/
class Monitor
{
public:
    /** Before audio starts, and whenever the sample rate changes. */
    void prepare (double sampleRate) noexcept;

    /** Whether any of B will be heard in the next block if `wantB` is asked for. */
    bool isReferenceAudible (bool wantB) const noexcept { return wantB || mix > 0.0f; }

    /** Mixes in place. `left` and `right` hold A on entry and the output on return. `referenceLeft`
        and `referenceRight` hold B before its gain, or are nullptr for silence. `gainDb` is the
        gain B should have.
    */
    void process (float* left, float* right, const float* referenceLeft, const float* referenceRight,
                  int numSamples, bool wantB, float gainDb, MonitorMode mode) noexcept;

    /** The gain B has, in decibels; and whether any of B is heard. Any thread. */
    float getAppliedGainDb() const noexcept { return appliedGainDb.load (std::memory_order_acquire); }
    bool isReferenceHeard() const noexcept { return heard.load (std::memory_order_acquire); }

    static constexpr double switchSeconds = 0.050;
    static constexpr double gainSeconds = 0.012;
    static constexpr double modeSeconds = 0.010;

private:
    float mixStep = 0.0f;       // per sample
    float mix = 0.0f;           // 0: A, 1: B

    float gain = 1.0f, gainTarget = 1.0f, gainStep = 0.0f;
    float gainTargetDb = 0.0f;
    int gainSamples = 576;

    // The monitor mode as a 2x2 matrix: out L = ll L + lr R, out R = rl L + rr R.
    float matrix[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    float matrixTarget[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    float matrixStep = 0.0f;    // per sample
    bool matrixMoving = false;
    MonitorMode targetMode = MonitorMode::stereo;

    std::atomic<float> appliedGainDb { 0.0f };
    std::atomic<bool> heard { false };
};

} // namespace proref::engine
