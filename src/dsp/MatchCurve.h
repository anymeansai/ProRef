#pragma once

#include "Spectrum.h"

/** The EQ match: from two long-term spectra, mine and the reference's, the curve that would make
    mine sound like the reference in tone, leaving out how loud either is.

    Both spectra come from the same estimator (LongTermFramer, averaged as power), so what is left
    after the loudness is taken out is tone alone. Own design; see docs/BUILD_PLAN.md, 2.5.
*/
namespace proref::dsp
{

/** A curve of decibels on the long-term grid. */
using GridCurve = std::array<float, gridPoints>;

/** The widths the Smooth control chooses from, in octaves; the default is a third. */
inline constexpr std::array<double, 5> smoothWidths { 1.0 / 12.0, 1.0 / 6.0, 1.0 / 3.0, 1.0 / 2.0, 1.0 };
inline constexpr int defaultSmoothIndex = 2;

struct MatchSettings
{
    double smoothOctaves = 1.0 / 3.0;   // how wide a band counts as one: 1/12 to 1 octave
    double lowHz = spectrumMinHz;       // the action region: nothing is changed outside it
    double highHz = spectrumMaxHz;
};

struct MatchCurve
{
    GridCurve db {};            // what to add to mine, in dB, at an Amount of 100 %
    float offsetDb = 0.0f;      // how much louder the reference is than mine, taken out of the curve
    bool valid = false;         // false: nothing to compare (one of the spectra is empty)
};

/** The furthest the curve goes, in dB either way. */
inline constexpr float matchCurveLimitDb = 12.0f;

/** A part of a spectrum counts only where it is within this of the spectrum's highest point. */
inline constexpr float matchValidRangeDb = 80.0f;

/** The curve from mine to the reference. */
MatchCurve solveMatch (const GridSpectrum& mine, const GridSpectrum& reference, const MatchSettings& settings);

/** A curve smoothed over a width in octaves with a raised-cosine weight: no phase, so nothing
    moves along the frequency axis.
*/
GridCurve smoothedCurve (const GridCurve& curve, double widthOctaves);

/** A curve scaled by an Amount from 0 to 1: the decibels, not the gain. */
GridCurve scaledCurve (const GridCurve& curve, float amount);

/** The value of a curve at any frequency: held beyond the ends of the grid, and a smooth line
    through the points between.
*/
float curveAt (const GridCurve& curve, double frequency) noexcept;

} // namespace proref::dsp
