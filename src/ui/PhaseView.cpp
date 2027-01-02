#include "PhaseView.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace proref::ui
{
namespace
{
    // The glass, in its own coordinates.
    constexpr float glassRadius = 6.0f;
    constexpr int trackTop = 8;
    constexpr int trackHeight = static_cast<int> (PhaseView::fullScaleDb) * PhaseView::pixelsPerDb;
    constexpr int trackLeft = 6, trackWidth = 7, trackPitch = 11;
    constexpr float trackRadius = 2.0f;
    constexpr int tickOver = 1, tickHeight = 2;         // how far a tick reaches past its track on either side
    constexpr int tracksWidth = (PhaseView::numBands - 1) * trackPitch + trackWidth;

    int lengthFor (float lossDb) noexcept
    {
        return juce::roundToInt (static_cast<float> (PhaseView::pixelsPerDb) * juce::jlimit (0.0f, PhaseView::fullScaleDb, lossDb));
    }

    bool anyBand (const PhaseView::Reading& reading) noexcept
    {
        return std::any_of (reading.hasWidth.begin(), reading.hasWidth.end(), [] (bool has) { return has; });
    }

    /** "-4.2, -0.8, -0.3, -0.1 dB": what each band loses, low to high; two dashes for a band
        with nothing to read.
    */
    juce::String lossesText (const PhaseView::Reading& reading)
    {
        juce::String text;

        for (size_t b = 0; b < reading.hasWidth.size(); ++b)
        {
            const auto loss = PhaseView::monoLossDb (reading.widthDb[b]);
            text << (b > 0 ? ", " : "")
                 << (! reading.hasWidth[b] ? juce::String ("--")
                     : loss < 0.05f        ? juce::String ("0.0")
                                           : ember::withMinus (juce::String (-static_cast<double> (loss), 1)));
        }

        return text + " dB";
    }
}

float PhaseView::monoLossDb (float widthDb) noexcept
{
    return static_cast<float> (10.0 * std::log10 (1.0 + std::pow (10.0, 0.1 * static_cast<double> (widthDb))));
}

juce::String PhaseView::lowLatencyReason()
{
    return "Phase works in Mastering only: it has to look ahead, and Low latency has no delay to look in.";
}

juce::String PhaseView::tooltipFor (const Reading& arriving, const Reading& afterPhase, bool lowLatency, bool phaseOn)
{
    const auto readable = anyBand (arriving);

    if (! readable && lowLatency)
        return lowLatencyReason();

    if (! readable)
        return "What each band loses when left and right are added to mono. Low band on the left. Play your mix to see it.";

    const auto lost = "Lost in mono, low to high: " + lossesText (arriving);

    if (lowLatency)
        return lost + ". " + lowLatencyReason();

    return phaseOn ? lost + " arriving; " + lossesText (afterPhase) + " after Phase." : lost + ". Phase is off.";
}

PhaseView::PhaseView()
{
    setTitle ("Mono loss per band");

    for (auto* losses : { &shown.bar, &shown.tick, &drawn.bar, &drawn.tick })
        losses->fill (none);

    update ({}, {}, false, false);
}

bool PhaseView::hitTest (int x, int y)
{
    // The glass alone: the margin round it lies over the knob and the key beside it.
    return glass().contains (x, y);
}

void PhaseView::update (const Reading& arriving, const Reading& afterPhase, bool lowLatency, bool phaseOn, juce::uint32 now)
{
    const auto repairing = phaseOn && ! lowLatency;
    const auto lossOf = [] (const Reading& reading, size_t band) { return reading.hasWidth[band] ? monoLossDb (reading.widthDb[band]) : none; };

    // A band that appears or goes counts as a change whatever it reads: there is a whole dB
    // between nothing lost and no reading.
    auto changed = false;

    for (size_t b = 0; b < shown.bar.size(); ++b)
    {
        shown.bar[b] = lossOf (repairing ? afterPhase : arriving, b);
        shown.tick[b] = repairing ? lossOf (arriving, b) : none;
        changed = changed || std::abs (shown.bar[b] - drawn.bar[b]) >= stepDb || std::abs (shown.tick[b] - drawn.tick[b]) >= stepDb;
    }

    // The bars' part of the glass and no more: the rest of the view lies over the knob and the
    // key beside it.
    if (changed)
        repaint (barsArea());

    if (lowLatency != dimmed)
    {
        dimmed = lowLatency;
        setAlpha (dimmed ? dimmedAlpha : 1.0f);
    }

    // Another sentence is said at once. New figures in the same one wait until it has stood a while:
    // a tooltip whose words change before its delay is over starts to wait again, and would not
    // come up while music plays.
    const Said saying { anyBand (arriving), lowLatency, phaseOn };

    if (saying == said && now - saidAt < wordsStandMs && getTooltip().isNotEmpty())
        return;

    if (const auto text = tooltipFor (arriving, afterPhase, lowLatency, phaseOn); text != getTooltip())
    {
        setTooltip (text);
        setDescription (text);
        saidAt = now;
    }

    said = saying;
}

float PhaseView::getLoss (int band) const noexcept          { return shown.bar[static_cast<size_t> (band)]; }
float PhaseView::getTickLoss (int band) const noexcept      { return shown.tick[static_cast<size_t> (band)]; }

juce::Rectangle<int> PhaseView::getBarInGlass (int band) const noexcept
{
    const auto length = lengthFor (getLoss (band));
    return length > 0 ? juce::Rectangle<int> (trackLeft + band * trackPitch, trackTop, trackWidth, length) : juce::Rectangle<int>();
}

juce::Rectangle<int> PhaseView::getTickInGlass (int band) const noexcept
{
    const auto loss = getTickLoss (band);

    if (loss < 0.0f)
        return {};

    // Its lower edge is where the bar would end.
    return { trackLeft + band * trackPitch - tickOver, trackTop + lengthFor (loss) - tickHeight, trackWidth + 2 * tickOver, tickHeight };
}

void PhaseView::paint (juce::Graphics& g)
{
    const auto area = glass();
    ember::lcd (g, area.toFloat(), glassRadius);
    const auto inGlass = [&area] (juce::Rectangle<int> r) { return (r + area.getPosition()).toFloat(); };

    g.setColour (ember::col::ledOff);

    for (int b = 0; b < numBands; ++b)
        g.fillRoundedRectangle (inGlass ({ trackLeft + b * trackPitch, trackTop, trackWidth, trackHeight }), trackRadius);

    g.setColour (juce::Colours::white.withAlpha (0.2f));
    g.fillRect (inGlass ({ trackLeft, trackTop + lengthFor (unrelatedDb), tracksWidth, 1 }));

    // Only a paint of all the bars counts as the bars drawn anew.
    if (g.getClipBounds().contains (barsArea()))
        drawn = shown;

    // (The last trace of a bar's light would go a pixel further, and stay there when the bar goes.)
    g.reduceClipRegion (barsArea());

    for (int b = 0; b < numBands; ++b)
    {
        const auto bar = getBarInGlass (b);

        if (bar.isEmpty())
            continue;

        // Round where its track is: at the top, and at the foot once it reaches there.
        const auto full = bar.getHeight() >= trackHeight;
        const auto r = inGlass (bar);
        juce::Path shape;
        shape.addRoundedRectangle (r.getX(), r.getY(), r.getWidth(), r.getHeight(), trackRadius, trackRadius, true, true, full, full);

        ember::shadow (g, shape, ember::col::glow.withAlpha (0.55f), 4);
        g.setColour (ember::heat (0.3f + 0.7f * std::min (1.0f, getLoss (b) / fullScaleDb)));
        g.fillPath (shape);
    }

    // The ticks last: no bar's glow lies over one.
    g.setColour (ember::col::screenSoft);

    for (int b = 0; b < numBands; ++b)
        if (const auto tick = getTickInGlass (b); ! tick.isEmpty())
            g.fillRect (inGlass (tick));
}

} // namespace proref::ui
