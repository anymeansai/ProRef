#include "BandGainView.h"

#include <algorithm>
#include <cmath>

namespace proref::ui
{
namespace
{
    constexpr float glassRadius = 6.0f;
    constexpr float inset = 6.0f;               // from the glass's edge to the bars
    constexpr float trackWidth = 7.0f;
    constexpr float trackGap = 4.0f;
    constexpr float trackRadius = 2.0f;
    constexpr double longestStepSeconds = 0.1;  // a window that was hidden does not make the bars drop at once
}

BandGainView::BandGainView()
{
    setTitle ("Dynamics gain per band");
    setTooltip ("What the dynamics are doing to each band now. Low band on the left; up is louder, down is quieter.");
    setDescription (getTooltip());
    setAlpha (dimmedAlpha);
}

bool BandGainView::isLit (float gainDb) noexcept
{
    return std::abs (gainDb) >= stepDb;
}

bool BandGainView::hitTest (int x, int y)
{
    // The glass alone: the margin round it lies over the knob and the key beside it.
    return glass().contains (x, y);
}

void BandGainView::setMatched (bool shouldBeMatched)
{
    if (matched == shouldBeMatched)
        return;

    matched = shouldBeMatched;
    shown.fill (0.0f);
    drawn.fill (0.0f);
    lastTime = 0.0;
    setAlpha (matched ? 1.0f : dimmedAlpha);
    repaint();
}

void BandGainView::setGains (const std::array<float, numBands>& gainsDb)
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto seconds = lastTime > 0.0 ? juce::jlimit (0.0, longestStepSeconds, (now - lastTime) * 0.001) : 0.0;
    lastTime = now;

    setGains (gainsDb, seconds);
}

void BandGainView::setGains (const std::array<float, numBands>& gainsDb, double secondsSinceTheLast)
{
    if (! matched)
        return;

    const auto fall = fallDbPerSecond * static_cast<float> (std::max (0.0, secondsSinceTheLast));
    auto changed = false;

    for (size_t b = 0; b < shown.size(); ++b)
    {
        const auto target = std::isfinite (gainsDb[b]) ? gainsDb[b] : 0.0f;
        auto& bar = shown[b];

        // Further from the middle than the bar is: there at once. Nearer: the bar comes after it
        // at its steady rate, through the middle if the gain has changed sides.
        if (std::abs (target) >= std::abs (bar))
            bar = target;
        else if (target > bar)
            bar = std::min (target, bar + fall);
        else
            bar = std::max (target, bar - fall);

        changed = changed || std::abs (bar - drawn[b]) >= stepDb || isLit (bar) != isLit (drawn[b]);
    }

    // The bars' part of the glass and no more. The rest never changes, and the glass's ends and
    // the margin kept for its rim lie over the knobs and the key beside it: one column of a knob
    // asked for, and the whole knob would be drawn again thirty times a second for the bars' sake.
    if (changed)
        repaint (barsArea());
}

std::array<float, BandGainView::numBands> BandGainView::getShownGains() const noexcept
{
    std::array<float, numBands> gains {};

    for (size_t b = 0; b < gains.size(); ++b)
        gains[b] = matched && isLit (shown[b]) ? shown[b] : 0.0f;

    return gains;
}

void BandGainView::paint (juce::Graphics& g)
{
    const auto bounds = glass().toFloat();
    ember::lcd (g, bounds, glassRadius);

    const auto inner = bounds.reduced (inset);
    const auto middle = inner.getCentreY();
    const auto reach = inner.getHeight() * 0.5f;        // a bar's full height, either way

    // The four tracks, centred as a group whatever size the view is given.
    const auto groupWidth = static_cast<float> (numBands) * trackWidth + static_cast<float> (numBands - 1) * trackGap;
    const auto left = inner.getCentreX() - groupWidth * 0.5f;

    g.setColour (ember::col::ledOff);

    for (int b = 0; b < numBands; ++b)
        g.fillRoundedRectangle (left + static_cast<float> (b) * (trackWidth + trackGap), inner.getY(), trackWidth, inner.getHeight(), trackRadius);

    // The middle line, on one whole row of pixels: across two it is a soft band at half its
    // strength wherever a pixel is a point, and it is what the smallest bars are read against.
    // A bar that goes up stands on it, a bar that goes down starts on it.
    g.setColour (ember::col::screenFaint.withAlpha (0.6f));
    g.fillRect (inner.getX(), std::floor (middle), inner.getWidth(), 1.0f);

    // Only a paint of all the bars counts as the bars drawn anew. The knobs and the key beside
    // the glass have a corner of the view painted again now and then, which leaves the bars as
    // they were on the screen.
    if (g.getClipBounds().contains (barsArea()))
        drawn = shown;

    if (! matched)
        return;

    // (The last trace of a bar's light would go a pixel further, and stay there when the bar falls.)
    g.reduceClipRegion (barsArea());

    for (int b = 0; b < numBands; ++b)
    {
        const auto gain = shown[static_cast<size_t> (b)];

        if (! isLit (gain))
            continue;

        // A lit bar is a pixel high at the least: the smallest gain that is shown is seen.
        const auto magnitude = std::min (1.0f, std::abs (gain) / fullScaleDb);
        const auto height = std::max (1.0f, magnitude * reach);
        const auto x = left + static_cast<float> (b) * (trackWidth + trackGap);
        const auto up = gain > 0.0f;

        // Square, standing on the middle line. Only where it reaches the round end of its track
        // is its far end rounded, as far as the track's is there.
        const auto corner = juce::jlimit (0.0f, trackRadius, height - (reach - trackRadius));

        juce::Path shape;
        shape.addRoundedRectangle (x, up ? middle - height : middle, trackWidth, height, corner, corner, up, up, ! up, ! up);

        ember::shadow (g, shape, ember::col::glow.withAlpha (0.55f), 4);
        g.setColour (ember::heat (0.3f + 0.7f * magnitude));
        g.fillPath (shape);
    }
}

} // namespace proref::ui
