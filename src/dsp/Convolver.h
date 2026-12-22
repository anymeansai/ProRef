#pragma once

#include "Fft.h"

#include <array>
#include <memory>
#include <vector>

/** Convolution with a long FIR that adds no delay of its own, and changes from one FIR to
    another without a click.

    Own design, of a well-known shape: the first taps are applied directly, sample by sample, and
    the rest in two stages of FFT blocks, each stage starting far enough into the FIR that its
    block is finished before its first sample is due. Both FIRs of a crossfade are fed from the
    same record of the input, so that the new one is complete from the first sample of the fade.
*/
namespace proref::dsp
{

/** How a FIR is cut up. The same at every sample rate; only the length grows. */
struct ConvolverLayout
{
    static constexpr int head = 64;             // taps applied directly
    static constexpr int smallBlock = 64;       // the first stage: taps 64 to 1023
    static constexpr int largeBlock = 1024;     // the second stage: taps 1024 to the end
    static constexpr int smallParts = (largeBlock - smallBlock) / smallBlock;

    static int largeParts (int length) noexcept { return length / largeBlock - 1; }
};

//==============================================================================
/** A FIR made ready for the convolver, or a plain delay. Never changed once made, so the audio
    thread may use it while another thread holds it too.
*/
class ConvolverKernel
{
public:
    /** Makes kernels: the FFTs it needs are its own. One thread at a time. */
    class Builder
    {
    public:
        Builder();

        /** `length` taps (a multiple of 1024, at least 2048). `latency` is how late the FIR's
            output is against its input (the middle of a linear-phase FIR, 0 for minimum phase):
            what an unprocessed signal has to be delayed by to stay in step with it.
        */
        std::unique_ptr<ConvolverKernel> build (const float* taps, int length, int latency);

    private:
        RealFft smallFft, largeFft;
        AlignedFloats smallTime, largeTime;
    };

    /** A delay of `latency` samples and nothing else, for a convolver of FIRs `length` long. */
    static std::unique_ptr<ConvolverKernel> delay (int length, int latency);

    bool isDelay() const noexcept { return plainDelay; }
    int getLatency() const noexcept { return latency; }
    int getLength() const noexcept { return length; }

private:
    friend class Convolver;
    ConvolverKernel() = default;

    bool plainDelay = false;
    int length = 0;
    int latency = 0;
    std::array<float, ConvolverLayout::head> headReversed {};   // the first taps, last first
    AlignedFloats smallSpectra, largeSpectra;                   // each part's spectrum, scaled for the way back
};

//==============================================================================
/** Two channels through one kernel, or through two while one fades into the other.

    process() gives the convolved signal and, beside it, the input delayed by the kernel's
    latency: the same signal with nothing done to it, in step. Everything in process() is for the
    audio thread: nothing is allocated, nothing waits.
*/
class Convolver
{
public:
    Convolver();

    /** For kernels `kernelLength` taps long with a latency of at most `maxLatency`. Allocates. */
    void prepare (int kernelLength, int maxLatency);

    /** Forgets the audio that has passed; keeps its kernel. */
    void reset() noexcept;

    int getKernelLength() const noexcept { return length; }

    /** The kernel in use from now, without a fade (nullptr for none). What it replaces comes
        back through takeRetired(): take those before the next change.
    */
    void setKernel (const ConvolverKernel* kernel) noexcept;

    /** Starts fading to another kernel over this many samples. Not while a fade is running. */
    void fadeTo (const ConvolverKernel* kernel, int fadeSamples) noexcept;

    bool isFading() const noexcept { return kernels[1] != nullptr; }
    const ConvolverKernel* getKernel() const noexcept { return kernels[0]; }

    /** How late the kernel asked for last is: the one fading in if a fade is running, else the
        one in use; 0 without a kernel. What follows the convolver reads this to know which way
        the latency is going as soon as a fade starts, not only once it is over.
    */
    int getNewestLatency() const noexcept
    {
        const auto* newest = kernels[1] != nullptr ? kernels[1] : kernels[0];
        return newest != nullptr ? newest->getLatency() : 0;
    }

    /** A kernel that is no longer used, once: for its owner to take back. */
    const ConvolverKernel* takeRetired() noexcept;

    /** In place. `dryLeft` and `dryRight` receive the input delayed by the latency. Without a
        kernel the output is the input.
    */
    void process (float* left, float* right, float* dryLeft, float* dryRight, int numSamples) noexcept;

    /** Only the delayed input, into the same buffers: for when the convolved signal is not
        wanted at all. The FIRs' own record of the input is not kept up meanwhile, so the next
        process() starts them from silence.
    */
    void processDelayOnly (float* left, float* right, int numSamples) noexcept;

private:
    struct Stage
    {
        void prepare (int blockSize, int numParts);
        void reset() noexcept;

        int block = 0, parts = 0, newest = 0;
        AlignedFloats window;                       // the block before, then the one being filled
        AlignedFloats line;                         // the spectra of the last `parts` windows
        std::array<AlignedFloats, 2> pending;       // per kernel: the output due while this block fills
    };

    struct Channel
    {
        std::vector<float> ring;                    // the input, for the delays
        std::vector<float> recent;                  // the last taps' worth, in a row, for the head
        Stage small, large;
    };

    void complete (Stage&, RealFft&, bool large) noexcept;
    void render (Stage&, RealFft&, const float* spectra, float* destination) noexcept;
    void renderPending (int kernelIndex) noexcept;
    void retire (const ConvolverKernel*) noexcept;

    int length = 0;
    int ringMask = 0, writePosition = 0;
    int fillSmall = 0, fillLarge = 0;
    int fadePosition = 0, fadeLength = 0;
    bool stale = false;                             // only the delay has been kept up
    std::array<const ConvolverKernel*, 2> kernels { nullptr, nullptr };    // in use, and fading in
    std::array<const ConvolverKernel*, 2> retired { nullptr, nullptr };
    std::array<Channel, 2> channels;
    RealFft smallFft, largeFft;
    AlignedFloats sum, time;
    std::array<std::vector<float>, 4> scratch;      // wet and dry of each kernel, a small block at a time
};

} // namespace proref::dsp
