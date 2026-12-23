#pragma once

#include <cmath>

namespace proref::dsp
{

/** Over this a sample is not sound: +40 dBFS.

    Something ahead of the plug-in can go wrong for a moment (a filter out of control, memory
    nobody wrote to) and put out samples that are not numbers, or numbers far beyond anything a
    mix holds. One such sample is louder than a whole minute of music beside it, so whatever is
    measured with it in the measurement is a measurement of the fault. Everything a match is made
    from leaves it out by this one rule: the minute of my mix the dynamics are matched from
    (engine::CaptureBuffer) and the long-term spectra the EQ is matched from (LongTermFramer).

    The highest level a band can stand at in a match is +20 dBFS (DynamicsLayout::anchorMaxDb),
    and this leaves a peak 20 dB over that: nothing a match could be made from is left out by it.
*/
inline constexpr float faultPeak = 100.0f;

/** True if a sample can be sound: a number, and no further out than faultPeak (a sample of
    exactly that is sound). Written so that a sample that is not a number fails it.
*/
inline bool canBeSound (float sample) noexcept
{
    return std::abs (sample) <= faultPeak;
}

} // namespace proref::dsp
