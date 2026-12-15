#pragma once

#include <functional>
#include <vector>

namespace proref::dsp
{

/** Converts a whole recording from one sample rate to another, off the audio thread.

    A windowed sinc: 64 zero crossings to each side under a Kaiser window, with the stop band
    110 dB down and starting at the lower of the two Nyquist frequencies, so that nothing folds
    back. The pass band is flat to within 2.5 kHz of that frequency for a 44.1 kHz file. The
    output is in time with the input: sample n of the output is the input at n * from / to.
*/
class Resampler
{
public:
    /** Returns false if the two rates cannot be converted (either is not positive). */
    bool prepare (double fromRate, double toRate);

    /** The number of output samples for this many input samples. */
    int outputLength (int inputLength) const noexcept;

    /** Converts one channel. `shouldStop`, if given, is asked now and then; when it says yes the
        work is abandoned and false returned.
    */
    bool process (const float* input, int inputLength, float* output, int outLength,
                  const std::function<bool()>& shouldStop = nullptr) const;

    static constexpr int zeroCrossings = 64;

private:
    double ratio = 1.0;             // input samples per output sample
    int phases = 1;                 // rows of the table
    int taps = 0;                   // per row
    int step = 1;                   // table rows advanced per output sample (exact ratios)
    int advance = 0;                // whole input samples advanced per output sample (exact ratios)
    bool exact = true;
    double scale = 1.0;             // how much the sinc is stretched when converting down
    std::vector<float> table;       // (phases + 1) rows of taps
};

} // namespace proref::dsp
