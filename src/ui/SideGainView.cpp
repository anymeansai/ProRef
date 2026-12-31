#include "SideGainView.h"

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
    constexpr int capGap = 1;                   // between a bar's end and its cap

    /** Where things are on a glass: the tracks, the middle line and how far a bar reaches. */
    struct Layout
    {
        juce::Rectangle<float> inner;
        float left = 0.0f, middle = 0.0f, reach = 0.0f;

        explicit Layout (juce::Rectangle<int> glass)
            : inner (glass.toFloat().reduced (inset))
        {
            // The four tracks, centred as a group whatever size the view is given.
            const auto groupWidth = static_cast<float> (SideGainView::numBands) * trackWidth
                                  + static_cast<float> (SideGainView::numBands - 1) * trackGap;
            left = inner.getCentreX() - groupWidth * 0.5f;
            middle = inner.getCentreY();
            reach = inner.getHeight() * 0.5f;
        }

        float trackX (int band) const noexcept      { return left + static_cast<float> (band) * (trackWidth + trackGap); }

        /** A lit bar is a pixel high at the least: the smallest gain that is shown is seen. */
        float barHeight (float gainDb) const noexcept
        {
            return std::max (1.0f, std::min (1.0f, std::abs (gainDb) / SideGainView::fullScaleDb) * reach);
        }
    };
}

juce::String SideGainView::plainTooltip()
{
    return "What the stereo match gives each band's side. Low band on the left; up is wider, down is narrower.";
}

SideGainView::SideGainView()
{
    setTitle ("Side gain per band");
    setTooltip (plainTooltip());
    setDescription (getTooltip());
    setAlpha (dimmedAlpha);
}

bool SideGainView::isLit (float gainDb) noexcept
{
    return std::abs (gainDb) >= stepDb;
}

bool SideGainView::hitTest (int x, int y)
{
    // The glass alone: the margin round it lies over the knob and the key beside it.
    return glass().contains (x, y);
}

void SideGainView::setMatched (bool shouldBeMatched)
{
    if (matched == shouldBeMatched)
        return;

    matched = shouldBeMatched;
    shown.fill (0.0f);
    drawn.fill (0.0f);
    held.fill (false);
    setAlpha (matched ? 1.0f : dimmedAlpha);
    repaint();
}

void SideGainView::setGains (const std::array<float, numBands>& gainsDb)
{
    if (! matched)
        return;

    auto changed = false;

    for (size_t b = 0; b < shown.size(); ++b)
    {
        shown[b] = std::isfinite (gainsDb[b]) ? gainsDb[b] : 0.0f;
        changed = changed || std::abs (shown[b] - drawn[b]) >= stepDb || isLit (shown[b]) != isLit (drawn[b]);
    }

    // The bars' part of the glass and no more: the rest of the view lies over the knobs and the
    // key beside it.
    if (changed)
        repaint (barsArea());
}

void SideGainView::setHeld (const std::array<bool, numBands>& nowHeld)
{
    if (! matched || held == nowHeld)
        return;

    held = nowHeld;
    repaint (barsArea());
}

std::array<float, SideGainView::numBands> SideGainView::getShownGains() const noexcept
{
    std::array<float, numBands> gains {};

    for (size_t b = 0; b < gains.size(); ++b)
        gains[b] = matched && isLit (shown[b]) ? shown[b] : 0.0f;

    return gains;
}

std::array<bool, SideGainView::numBands> SideGainView::getShownHeld() const noexcept
{
    return matched ? held : std::array<bool, numBands> {};
}

juce::Rectangle<int> SideGainView::getCapBounds (int band) const noexcept
{
    if (band < 0 || band >= numBands || ! matched || ! held[static_cast<size_t> (band)])
        return {};

    const Layout layout (glass());
    const auto gain = shown[static_cast<size_t> (band)];
    const auto top = juce::roundToInt (layout.inner.getY()), bottom = juce::roundToInt (layout.inner.getBottom());
    const auto middle = static_cast<int> (std::floor (layout.middle));
    int y = middle - capHeight / 2;                 // given nothing: on the middle line

    // A pixel clear of the bar's end, so that the two are told apart; over the bar's last
    // pixels where the bar fills its track.
    if (isLit (gain) && gain > 0.0f)
        y = std::max (top, static_cast<int> (std::floor (layout.middle - layout.barHeight (gain))) - capGap - capHeight);
    else if (isLit (gain))
        y = std::min (bottom - capHeight, static_cast<int> (std::ceil (layout.middle + layout.barHeight (gain))) + capGap);

    return { juce::roundToInt (layout.trackX (band)), y, juce::roundToInt (trackWidth), capHeight };
}

void SideGainView::paint (juce::Graphics& g)
{
    const auto bounds = glass().toFloat();
    ember::lcd (g, bounds, glassRadius);

    const Layout layout (glass());
    const auto& inner = layout.inner;

    g.setColour (ember::col::ledOff);

    for (int b = 0; b < numBands; ++b)
        g.fillRoundedRectangle (layout.trackX (b), inner.getY(), trackWidth, inner.getHeight(), trackRadius);

    // The most a band is widened by: a faint line, on one whole row of pixels.
    g.setColour (ember::col::screenFaint.withAlpha (0.3f));
    g.fillRect (inner.getX(), std::floor (layout.middle - layout.reach * widestDb / fullScaleDb), inner.getWidth(), 1.0f);

    // The middle line, on one whole row too: a bar that goes up stands on it, a bar that goes
    // down starts on it.
    g.setColour (ember::col::screenFaint.withAlpha (0.6f));
    g.fillRect (inner.getX(), std::floor (layout.middle), inner.getWidth(), 1.0f);

    // Only a paint of all the bars counts as the bars drawn anew.
    if (g.getClipBounds().contains (barsArea()))
        drawn = shown;

    if (! matched)
        return;

    // (The last trace of a bar's light would go a pixel further, and stay there when the bar goes.)
    g.reduceClipRegion (barsArea());

    for (int b = 0; b < numBands; ++b)
    {
        const auto gain = shown[static_cast<size_t> (b)];

        if (isLit (gain))
        {
            const auto height = layout.barHeight (gain);
            const auto up = gain > 0.0f;

            // Square, standing on the middle line. Only where it reaches the round end of its
            // track is its far end rounded, as far as the track's is there.
            const auto corner = juce::jlimit (0.0f, trackRadius, height - (layout.reach - trackRadius));

            juce::Path shape;
            shape.addRoundedRectangle (layout.trackX (b), up ? layout.middle - height : layout.middle, trackWidth, height,
                                       corner, corner, up, up, ! up, ! up);

            ember::shadow (g, shape, ember::col::glow.withAlpha (0.55f), 4);
            g.setColour (ember::heat (0.3f + 0.7f * std::min (1.0f, std::abs (gain) / fullScaleDb)));
            g.fillPath (shape);
        }
    }

    // The caps last: no bar's glow lies over one.
    g.setColour (ember::col::alert);

    for (int b = 0; b < numBands; ++b)
        if (const auto cap = getCapBounds (b); ! cap.isEmpty())
            g.fillRect (cap);
}

} // namespace proref::ui
