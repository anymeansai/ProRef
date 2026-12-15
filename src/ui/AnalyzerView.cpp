#include "AnalyzerView.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    constexpr double smoothing = 6.0;           // long-term curves: a sixth of an octave
    constexpr float gridStepDb = 12.0f;
    constexpr float rangeStepDb = 6.0f;

    // The plot inside the glass.
    constexpr float marginLeft = 38.0f, marginTop = 28.0f, marginRight = 14.0f, marginBottom = 22.0f;

    struct FrequencyMark
    {
        double hertz;
        const char* label;      // nullptr: a faint line with no number
    };

    constexpr FrequencyMark frequencyMarks[] = {
        { 20.0, "20" }, { 30.0, nullptr }, { 40.0, nullptr }, { 50.0, "50" }, { 60.0, nullptr }, { 70.0, nullptr }, { 80.0, nullptr }, { 90.0, nullptr },
        { 100.0, "100" }, { 200.0, "200" }, { 300.0, nullptr }, { 400.0, nullptr }, { 500.0, "500" }, { 600.0, nullptr }, { 700.0, nullptr }, { 800.0, nullptr }, { 900.0, nullptr },
        { 1000.0, "1k" }, { 2000.0, "2k" }, { 3000.0, nullptr }, { 4000.0, nullptr }, { 5000.0, "5k" }, { 6000.0, nullptr }, { 7000.0, nullptr }, { 8000.0, nullptr }, { 9000.0, nullptr },
        { 10000.0, "10k" }, { 20000.0, "20k" }
    };

    float tiltAt (double frequency) noexcept
    {
        return AnalyzerView::tiltDbPerOctave * static_cast<float> (std::log2 (frequency / 1000.0));
    }

    dsp::GridSpectrum toSmoothDb (const dsp::GridSpectrum& power)
    {
        auto result = dsp::smoothed (power, smoothing);

        for (auto& value : result)
            value = dsp::powerToDb (value);

        return result;
    }

    const juce::Colour mineColour = ember::col::hot;
    const juce::Colour referenceColour = ember::col::glow;
    const juce::Colour lackColour = ember::col::glow;                       // the reference has more here
    const juce::Colour excessColour { 0xffd2466c };                         // my mix has more here
}

AnalyzerView::AnalyzerView (Skin& skinToUse)
    : skin (skinToUse)
{
    setTitle ("Analyzer");
    setDescription ("The spectrum of your mix and of the reference, and the gap between them.");
    setOpaque (false);

    mineLive.fill (dsp::LiveTrace::floorDb);
    referenceLive.fill (dsp::LiveTrace::floorDb);
}

void AnalyzerView::setReference (const reference::Profile& profile)
{
    referenceKnown = profile.valid;

    if (referenceKnown)
    {
        referenceDb = toSmoothDb (profile.mean);
        referenceLowDb = toSmoothDb (profile.low);
        referenceHighDb = toSmoothDb (profile.high);
        referencePower = dsp::weightedPower (profile.mean);
        referenceKnown = referencePower > 0.0;
    }

    refreshGap();
    chooseRange();
    repaint();
}

void AnalyzerView::clearReference()
{
    if (! referenceKnown)
        return;

    referenceKnown = false;
    refreshGap();
    repaint();
}

void AnalyzerView::update (const engine::SpectrumSnapshot& snapshot)
{
    // Nothing new (nothing is playing): nothing to work out or to draw again.
    if (snapshot.mineLive == mineLive && snapshot.referenceLive == referenceLive && snapshot.referencePlaying == referencePlaying
        && snapshot.mineLongTerm == mineLongTerm && std::abs (snapshot.mineSeconds - mineSeconds) < 1.0e-9)
        return;

    mineLongTerm = snapshot.mineLongTerm;
    mineSeconds = snapshot.mineSeconds;
    mineLive = snapshot.mineLive;
    referenceLive = snapshot.referenceLive;
    referencePlaying = snapshot.referencePlaying;

    minePower = dsp::weightedPower (snapshot.mineLongTerm);
    mineKnown = snapshot.mineSeconds >= secondsBeforeCurve && minePower > 0.0;

    if (mineKnown)
        mineDb = toSmoothDb (snapshot.mineLongTerm);

    refreshGap();
    chooseRange();
    repaint();
}

void AnalyzerView::refreshGap()
{
    referenceShift = 0.0f;

    if (! (mineKnown && referenceKnown))
        return;

    referenceShift = static_cast<float> (10.0 * std::log10 (minePower / referencePower));

    for (size_t i = 0; i < gapDb.size(); ++i)
        gapDb[i] = referenceDb[i] + referenceShift - mineDb[i];
}

bool AnalyzerView::getGapAt (double frequency, float& gap) const noexcept
{
    if (! hasGap())
        return false;

    const auto position = juce::jlimit (0.0, static_cast<double> (dsp::gridPoints - 1), dsp::gridPosition (frequency));
    const auto index = juce::jmin (dsp::gridPoints - 2, static_cast<int> (position));
    const auto fraction = static_cast<float> (position - index);

    gap = gapDb[static_cast<size_t> (index)] * (1.0f - fraction) + gapDb[static_cast<size_t> (index + 1)] * fraction;
    return true;
}

/** Keeps the curves in the upper half of the plot, moving the scale in steps and only when they
    have drifted well out of place, so it never follows the music.
*/
void AnalyzerView::chooseRange()
{
    if (! (mineKnown || referenceKnown))
        return;

    auto peak = -200.0f;

    for (int i = 0; i < dsp::gridPoints; ++i)
    {
        const auto tilt = tiltAt (dsp::gridFrequency (i));
        const auto index = static_cast<size_t> (i);

        if (mineKnown)
            peak = juce::jmax (peak, mineDb[index] + tilt);

        if (referenceKnown)
            peak = juce::jmax (peak, referenceDb[index] + referenceShift + tilt);
    }

    if (peak < -190.0f)
        return;

    if (peak > topDb - 7.0f || peak < topDb - 25.0f)
        topDb = std::ceil ((peak + 13.0f) / rangeStepDb) * rangeStepDb;
}

juce::Rectangle<float> AnalyzerView::plotArea() const noexcept
{
    return ScreenFrame::glassOf (getLocalBounds()).toFloat()
               .withTrimmedLeft (marginLeft).withTrimmedTop (marginTop).withTrimmedRight (marginRight).withTrimmedBottom (marginBottom);
}

float AnalyzerView::xOf (double frequency) const noexcept
{
    const auto plot = plotArea();
    const auto position = std::log (frequency / dsp::spectrumMinHz) / std::log (dsp::spectrumMaxHz / dsp::spectrumMinHz);
    return plot.getX() + plot.getWidth() * static_cast<float> (position);
}

float AnalyzerView::yOf (float decibels, double frequency) const noexcept
{
    const auto plot = plotArea();
    return plot.getY() + plot.getHeight() * (topDb - (decibels + tiltAt (frequency))) / spanDb;
}

void AnalyzerView::paint (juce::Graphics& g)
{
    const auto glass = frame.paintBehind (g, getLocalBounds());
    const auto plot = plotArea();

    {
        juce::Graphics::ScopedSaveState state (g);

        juce::Path glassShape;
        glassShape.addRoundedRectangle (glass, ember::glassRadius);
        g.reduceClipRegion (glassShape);

        //==============================================================================
        // The scales.
        for (const auto& mark : frequencyMarks)
        {
            const auto x = std::round (xOf (mark.hertz));

            g.setColour (juce::Colours::white.withAlpha (mark.label != nullptr ? 0.075f : 0.03f));
            g.fillRect (x, plot.getY(), 1.0f, plot.getHeight());

            if (mark.label != nullptr)
                skin.drawText (g, TextRole::tick, mark.label, x, plot.getBottom() + 11.0f,
                               juce::Justification::horizontallyCentred, ember::col::screenFaint);
        }

        for (auto level = topDb; level >= topDb - spanDb - 0.5f; level -= gridStepDb)
        {
            const auto y = std::round (plot.getY() + plot.getHeight() * (topDb - level) / spanDb);

            g.setColour (juce::Colours::white.withAlpha (0.06f));
            g.fillRect (plot.getX(), y, plot.getWidth(), 1.0f);
            skin.drawText (g, TextRole::tick, ember::withMinus (juce::String (juce::roundToInt (level))), plot.getX() - 8.0f, y,
                           juce::Justification::right, ember::col::screenFaint);
        }

        //==============================================================================
        // The curves, clipped to the plot.
        {
            juce::Graphics::ScopedSaveState plotState (g);
            g.reduceClipRegion (plot.getSmallestIntegerContainer());

            const auto floorY = plot.getBottom() + 4.0f;

            const auto tracePath = [&] (const dsp::TraceSpectrum& trace, float shift, bool closed)
            {
                juce::Path path;

                for (int i = 0; i < dsp::tracePoints; ++i)
                {
                    const auto f = dsp::gridFrequency (i, dsp::tracePoints);
                    const auto y = juce::jmin (floorY, yOf (trace[static_cast<size_t> (i)] + shift, f));
                    const auto x = plot.getX() + plot.getWidth() * static_cast<float> (i) / static_cast<float> (dsp::tracePoints - 1);

                    if (i == 0)
                        path.startNewSubPath (x, y);
                    else
                        path.lineTo (x, y);
                }

                if (closed)
                {
                    path.lineTo (plot.getRight(), floorY);
                    path.lineTo (plot.getX(), floorY);
                    path.closeSubPath();
                }

                return path;
            };

            const auto gridPath = [&] (const dsp::GridSpectrum& curve, float shift)
            {
                juce::Path path;

                for (int i = 0; i < dsp::gridPoints; ++i)
                {
                    const auto y = yOf (curve[static_cast<size_t> (i)] + shift, dsp::gridFrequency (i));
                    const auto x = plot.getX() + plot.getWidth() * static_cast<float> (i) / static_cast<float> (dsp::gridPoints - 1);

                    if (i == 0)
                        path.startNewSubPath (x, y);
                    else
                        path.lineTo (x, y);
                }

                return path;
            };

            // My mix as it plays: filled with the heat of the screen, with a line along its top.
            {
                auto fill = ember::heatFill (plot.getY(), plot.getBottom());
                fill.multiplyOpacity (0.34f);
                g.setGradientFill (fill);
                g.fillPath (tracePath (mineLive, 0.0f, true));

                g.setColour (ember::col::screenSoft.withAlpha (0.38f));
                g.strokePath (tracePath (mineLive, 0.0f, false), juce::PathStrokeType (1.0f));
            }

            // The reference as it plays, at the loudness it is compared at.
            if (referencePlaying)
            {
                g.setColour (referenceColour.withAlpha (0.45f));
                g.strokePath (tracePath (referenceLive, referenceShift, false), juce::PathStrokeType (1.0f));
            }

            if (referenceKnown)
            {
                // Where the reference's spectrum stayed, nine tenths of the time.
                juce::Path band;

                for (int i = 0; i < dsp::gridPoints; ++i)
                {
                    const auto x = plot.getX() + plot.getWidth() * static_cast<float> (i) / static_cast<float> (dsp::gridPoints - 1);
                    const auto y = yOf (referenceHighDb[static_cast<size_t> (i)] + referenceShift, dsp::gridFrequency (i));

                    if (i == 0)
                        band.startNewSubPath (x, y);
                    else
                        band.lineTo (x, y);
                }

                for (int i = dsp::gridPoints; --i >= 0;)
                    band.lineTo (plot.getX() + plot.getWidth() * static_cast<float> (i) / static_cast<float> (dsp::gridPoints - 1),
                                 juce::jmin (floorY, yOf (referenceLowDb[static_cast<size_t> (i)] + referenceShift, dsp::gridFrequency (i))));

                band.closeSubPath();
                g.setColour (referenceColour.withAlpha (0.07f));
                g.fillPath (band);
            }

            // The gap: lit in the ember where the reference has more, in magenta where my mix has.
            if (hasGap())
            {
                juce::Path lack, excess;

                for (int i = 0; i + 1 < dsp::gridPoints; ++i)
                {
                    const auto a = static_cast<size_t> (i), b = static_cast<size_t> (i + 1);
                    const auto fa = dsp::gridFrequency (i), fb = dsp::gridFrequency (i + 1);
                    const auto xa = plot.getX() + plot.getWidth() * static_cast<float> (i) / static_cast<float> (dsp::gridPoints - 1);
                    const auto xb = plot.getX() + plot.getWidth() * static_cast<float> (i + 1) / static_cast<float> (dsp::gridPoints - 1);

                    auto& side = gapDb[a] + gapDb[b] >= 0.0f ? lack : excess;

                    side.startNewSubPath (xa, yOf (mineDb[a], fa));
                    side.lineTo (xb, yOf (mineDb[b], fb));
                    side.lineTo (xb, yOf (referenceDb[b] + referenceShift, fb));
                    side.lineTo (xa, yOf (referenceDb[a] + referenceShift, fa));
                    side.closeSubPath();
                }

                g.setColour (lackColour.withAlpha (0.26f));
                g.fillPath (lack);
                g.setColour (excessColour.withAlpha (0.34f));
                g.fillPath (excess);
            }

            if (referenceKnown)
            {
                const auto line = gridPath (referenceDb, referenceShift);

                g.setColour (referenceColour.withAlpha (0.16f));
                g.strokePath (line, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                g.setColour (referenceColour);
                g.strokePath (line, juce::PathStrokeType (1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }

            if (mineKnown)
            {
                const auto line = gridPath (mineDb, 0.0f);

                g.setColour (mineColour.withAlpha (0.14f));
                g.strokePath (line, juce::PathStrokeType (5.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
                g.setColour (mineColour);
                g.strokePath (line, juce::PathStrokeType (1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }

            // Under the pointer: a hairline.
            if (hoverX >= plot.getX() && hoverX <= plot.getRight())
            {
                g.setColour (ember::col::screenInk.withAlpha (0.28f));
                g.fillRect (std::round (hoverX), plot.getY(), 1.0f, plot.getHeight());
            }
        }

        //==============================================================================
        // What the lines are.
        {
            const auto y = glass.getY() + 15.0f;
            auto x = plot.getX();

            const auto entry = [&] (const juce::String& text, juce::Colour colour, bool block)
            {
                g.setColour (colour.withAlpha (block ? 0.45f : 1.0f));

                if (block)
                    g.fillRoundedRectangle (x, y - 4.0f, 14.0f, 8.0f, 2.0f);
                else
                    g.fillRoundedRectangle (x, y - 1.0f, 14.0f, 2.0f, 1.0f);

                x += 20.0f;
                skin.drawText (g, TextRole::menuHeader, text, x, y, juce::Justification::left, ember::col::screenSoft);
                x += skin.getTextWidth (TextRole::menuHeader, text) + 18.0f;
            };

            entry ("MY MIX", mineColour, false);

            if (referenceKnown)
                entry ("REFERENCE", referenceColour, false);

            if (hasGap())
            {
                entry ("REFERENCE HAS MORE", lackColour, true);
                entry ("MY MIX HAS MORE", excessColour, true);
            }
        }

        // Under the pointer: the frequency, and the gap there.
        if (hoverX >= plot.getX() && hoverX <= plot.getRight())
        {
            const auto frequency = dsp::spectrumMinHz * std::pow (dsp::spectrumMaxHz / dsp::spectrumMinHz,
                                                                  static_cast<double> ((hoverX - plot.getX()) / plot.getWidth()));
            auto text = formatFrequency (frequency);
            auto colour = ember::col::screenInk;
            float gap = 0.0f;

            if (getGapAt (frequency, gap))
                text << "   GAP " << formatSigned (gap) << " dB";

            skin.drawText (g, TextRole::value, text, plot.getRight(), glass.getY() + 15.0f, juce::Justification::right, colour);
        }
        else if (! mineKnown && ! referenceKnown)
        {
            skin.drawText (g, TextRole::menuHeader, "PLAY YOUR MIX AND LOAD A REFERENCE TO COMPARE THEM", plot.getRight(), glass.getY() + 15.0f,
                           juce::Justification::right, ember::col::screenFaint);
        }
    }

    frame.paintOver (g, getLocalBounds());
}

void AnalyzerView::mouseMove (const juce::MouseEvent& event)
{
    const auto x = static_cast<float> (event.x);

    if (std::abs (x - hoverX) > 0.01f)
    {
        hoverX = x;
        repaint();
    }
}

void AnalyzerView::mouseExit (const juce::MouseEvent&)
{
    hoverX = -1.0f;
    repaint();
}

} // namespace proref::ui
