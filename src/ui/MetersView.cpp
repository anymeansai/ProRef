#include "MetersView.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace proref::ui
{
namespace
{
    struct RowText
    {
        const char* caption;
        const char* unit;
    };

    constexpr RowText rowTexts[MetersView::numRows] = {
        { "SHORT-TERM", "LUFS" },
        { "INTEGRATED", "LUFS" },
        { "LOUDNESS RANGE", "LU" },
        { "TRUE PEAK", "dBTP" },
        { "PEAK TO LOUDNESS", "dB" },
        { "WIDTH", "LOW TO HIGH" },
        { "CORRELATION", "" }
    };

    constexpr float headerHeight = static_cast<float> (MetersView::rowsTop);
    constexpr float rowPitch = static_cast<float> (MetersView::rowHeight);
    constexpr int padX = 16;
    constexpr double barFloorLufs = -48.0;      // the momentary bars: from here up to 0 LUFS

    // Where things stand in a row, from its top: the middle of its caption, the middle of its
    // value (a little higher in SHORT-TERM, which has the momentary bars under it). The bars
    // are 4 px high and glow for 5 px round them: at 41 the glow ends in the row's last pixels.
    constexpr float captionY = 12.0f, valueY = 31.0f, shortTermValueY = 28.0f, momentaryY = 41.0f;

    // WIDTH: four tracks side by side, a marker over each for A and one under it for B.
    constexpr int widthTrack = 48, widthGap = 8, widthTrackY = 30, widthTrackHeight = 6;
    constexpr int markerWidth = 3, markerReach = 4;

    // CORRELATION: A's bar and B's under it, and each one's reading printed after it.
    constexpr int correlationBar = 164, correlationBarHeight = 4, correlationReach = 2;
    constexpr int correlationY[2] = { 26, 38 };
    constexpr int notchY = 19, notchHeight = 4;             // of my mix as it arrives, clear of A's marker

    /** Where a marker's left edge is along a track or a bar of this width: whole pixels, a half
        going to the pixel on the right.
    */
    int markerOffset (float position, int width) noexcept
    {
        return static_cast<int> (std::floor (position * static_cast<float> (width - markerWidth) + 0.5f));
    }

    float widthPosition (float widthDb) noexcept
    {
        return juce::jlimit (0.0f, 1.0f, (widthDb - MetersView::widthFloorDb) / (MetersView::widthTopDb - MetersView::widthFloorDb));
    }

    float correlationPosition (float correlation) noexcept
    {
        return juce::jlimit (0.0f, 1.0f, 0.5f * (correlation + 1.0f));
    }

    float barPosition (double lufs) noexcept
    {
        if (! std::isfinite (lufs))
            return 0.0f;

        return static_cast<float> (juce::jlimit (0.0, 1.0, (lufs - barFloorLufs) / -barFloorLufs));
    }
}

MetersView::MetersView (Skin& skinToUse)
    : skin (skinToUse), resetKey (skinToUse, "RESET A")
{
    setTitle ("Meters");
    setDescription ("Loudness, range, true peak, width and correlation of your mix and of the reference, and the correlation of your mix as it arrives.");

    for (auto& side : widths)
        side.fill (-1.0f);

    resetKey.setTitle ("Reset my mix's meters");
    resetKey.setTooltip ("Start your mix's integrated loudness, range and true peak afresh.");
    resetKey.setHelpText (resetKey.getTooltip());
    resetKey.onClick = [this] { if (onReset != nullptr) onReset(); };
    addAndMakeVisible (resetKey);

    refresh();
}

void MetersView::update (const engine::MeterSnapshot& snapshot)
{
    meters = snapshot;
    refresh();
}

void MetersView::setReference (const reference::Profile& newProfile)
{
    profile = newProfile;
    hasReference = profile.valid;
    refresh();
}

void MetersView::clearReference()
{
    hasReference = false;
    referenceStereo = {};
    refresh();
}

void MetersView::setReferenceStereo (const dsp::ReferenceStereo& measured)
{
    referenceStereo = measured;
    refresh();
}

void MetersView::refresh()
{
    auto next = readings;
    auto nextMomentary = momentary;

    auto& mine = next[0];
    mine[shortTerm] = formatLevel (meters.mine.shortTerm);
    mine[integrated] = formatLevel (meters.mine.integrated);
    mine[range] = std::isfinite (meters.mine.integrated) ? juce::String (meters.mine.range, 1) : juce::String ("--");
    mine[truePeak] = formatLevel (meters.mine.truePeak);
    mine[peakToLoudness] = std::isfinite (meters.mine.peakToShortTerm) ? juce::String (meters.mine.peakToShortTerm, 1) : juce::String ("--");
    nextMomentary[0] = barPosition (meters.mine.momentary);

    auto& theirs = next[1];
    const auto playing = hasReference && meters.referencePlaying;

    theirs[shortTerm] = playing ? formatLevel (meters.reference.shortTerm) : juce::String ("--");
    theirs[integrated] = hasReference ? formatLevel (profile.integrated) : juce::String ("--");
    theirs[range] = hasReference && std::isfinite (profile.integrated) ? juce::String (profile.range, 1) : juce::String ("--");
    theirs[truePeak] = hasReference ? formatLevel (profile.truePeak) : juce::String ("--");
    theirs[peakToLoudness] = playing && std::isfinite (meters.reference.peakToShortTerm) ? juce::String (meters.reference.peakToShortTerm, 1)
                                                                                          : juce::String ("--");
    nextMomentary[1] = playing ? barPosition (meters.reference.momentary) : 0.0f;

    // The widths: mine as they are measured now, the reference's as a match measured its
    // region (through the linear-phase split, as mine are). A band with too little in it has
    // no marker.
    auto nextWidths = widths;
    const auto profiled = hasReference && referenceStereo.valid;

    for (size_t b = 0; b < nextWidths[0].size(); ++b)
    {
        const auto& theirBand = referenceStereo.bands[0][b];
        nextWidths[0][b] = meters.mineStereo.hasWidth[b] ? widthPosition (meters.mineStereo.widthDb[b]) : -1.0f;
        nextWidths[1][b] = profiled && ! theirBand.thin ? widthPosition (theirBand.widthDb) : -1.0f;
    }

    // The correlation: mine as it plays; the reference's as it plays, and its region's while
    // it is stopped.
    auto nextCorrelations = correlations;
    const auto live = playing && meters.referenceStereo.hasCorrelation;
    const auto kept = ! playing && profiled && referenceStereo.hasCorrelation;

    mine[correlation] = meters.mineStereo.hasCorrelation ? formatSigned (meters.mineStereo.correlation, 2) : juce::String ("--");
    theirs[correlation] = live ? formatSigned (meters.referenceStereo.correlation, 2)
                        : kept ? formatSigned (referenceStereo.correlation, 2)
                               : juce::String ("--");
    nextCorrelations[0] = meters.mineStereo.hasCorrelation ? correlationPosition (meters.mineStereo.correlation) : -1.0f;
    nextCorrelations[1] = live ? correlationPosition (meters.referenceStereo.correlation)
                        : kept ? correlationPosition (referenceStereo.correlation)
                               : -1.0f;

    const auto arrives = meters.arriving.hasCorrelation;
    const auto nextArrivingReading = "IN " + (arrives ? formatSigned (meters.arriving.correlation, 2) : juce::String ("--"));
    const auto nextArriving = arrives ? correlationPosition (meters.arriving.correlation) : -1.0f;

    const auto barsMoved = std::abs (nextMomentary[0] - momentary[0]) > 0.002f || std::abs (nextMomentary[1] - momentary[1]) > 0.002f;

    // A marker has moved when it stands on other pixels, or has come or gone.
    const auto moved = [] (float now, float before, int length)
    {
        return (now < 0.0f) != (before < 0.0f) || (now >= 0.0f && markerOffset (now, length) != markerOffset (before, length));
    };

    auto markersMoved = live != referenceCorrelationIsLive || moved (nextArriving, arrivingCorrelation, correlationBar);

    for (size_t side = 0; side < widths.size(); ++side)
    {
        markersMoved = markersMoved || moved (nextCorrelations[side], correlations[side], correlationBar);

        for (size_t b = 0; b < widths[side].size(); ++b)
            markersMoved = markersMoved || moved (nextWidths[side][b], widths[side][b], widthTrack);
    }

    if (next != readings || nextArrivingReading != arrivingReading || barsMoved || markersMoved)
    {
        readings = next;
        arrivingReading = nextArrivingReading;
        arrivingCorrelation = nextArriving;
        momentary = nextMomentary;
        widths = nextWidths;
        correlations = nextCorrelations;
        referenceCorrelationIsLive = live;
        repaint();
    }
}

juce::Rectangle<int> MetersView::getRowBounds (Row row) const noexcept
{
    const auto glass = ScreenFrame::glassOf (getLocalBounds());
    return { glass.getX(), glass.getY() + rowsTop + rowHeight * rowIndex (row), glass.getWidth(), rowHeight };
}

float MetersView::getWidthPosition (int band, bool ofReference) const noexcept
{
    return band >= 0 && band < numBands ? widths[ofReference ? 1 : 0][static_cast<size_t> (band)] : -1.0f;
}

float MetersView::getCorrelationPosition (bool ofReference) const noexcept
{
    return correlations[ofReference ? 1 : 0];
}

juce::Rectangle<int> MetersView::getWidthMarker (int band, bool ofReference) const noexcept
{
    const auto position = getWidthPosition (band, ofReference);

    if (position < 0.0f)
        return {};

    // Mine: the upper half of the track and above it. The reference's: the lower half and below.
    const auto row = getRowBounds (width);
    const auto x = row.getX() + padX + band * (widthTrack + widthGap) + markerOffset (position, widthTrack);
    const auto half = widthTrackHeight / 2;
    const auto y = row.getY() + widthTrackY + (ofReference ? half : -markerReach);

    return { x, y, markerWidth, half + markerReach };
}

juce::Rectangle<int> MetersView::getCorrelationMarker (bool ofReference) const noexcept
{
    const auto position = getCorrelationPosition (ofReference);

    if (position < 0.0f)
        return {};

    const auto row = getRowBounds (correlation);
    return { row.getX() + padX + markerOffset (position, correlationBar), row.getY() + correlationY[ofReference ? 1 : 0] - correlationReach,
             markerWidth, correlationBarHeight + 2 * correlationReach };
}

juce::Rectangle<int> MetersView::getArrivingNotch() const noexcept
{
    if (arrivingCorrelation < 0.0f)
        return {};

    const auto row = getRowBounds (correlation);
    return { row.getX() + padX + markerOffset (arrivingCorrelation, correlationBar), row.getY() + notchY, markerWidth, notchHeight };
}

juce::Rectangle<int> MetersView::getCeilingLine (int band) const noexcept
{
    if (band < 0 || band >= numBands)
        return {};

    // The middle pixel of a marker that reads the ceiling: a band held there stands on its line.
    const auto row = getRowBounds (width);
    const auto ceiling = widthPosition (dsp::StereoLayout::ceilingDb (band));
    const auto x = row.getX() + padX + band * (widthTrack + widthGap) + markerOffset (ceiling, widthTrack) + markerWidth / 2;

    return { x, row.getY() + widthTrackY - 2, 1, widthTrackHeight + 4 };
}

void MetersView::resized()
{
    const auto glass = ScreenFrame::glassOf (getLocalBounds());
    resetKey.setBounds (glass.getRight() - 14 - 74, glass.getBottom() - 10 - 22, 74, 22);
}

void MetersView::paint (juce::Graphics& g)
{
    const auto glass = frame.paintBehind (g, getLocalBounds());
    const auto columnA = glass.getX() + glass.getWidth() * 0.27f;
    const auto columnB = glass.getX() + glass.getWidth() * 0.73f;

    // The two sides.
    {
        const auto y = glass.getY() + 21.0f;
        const auto& large = skin.getType (TextRole::valueLarge);

        ember::glowText (g, large.font, "A", columnA - 30.0f, y + large.capHeight * 0.5f, ember::Align::centre,
                         ember::col::hot, ember::col::hot.withAlpha (0.4f), 5);
        skin.drawText (g, TextRole::menuHeader, "MY MIX", columnA - 16.0f, y, juce::Justification::left, ember::col::screenSoft);

        ember::glowText (g, large.font, "B", columnB - 42.0f, y + large.capHeight * 0.5f, ember::Align::centre,
                         ember::col::glow, ember::col::glow.withAlpha (0.45f), 5);
        skin.drawText (g, TextRole::menuHeader, "REFERENCE", columnB - 28.0f, y, juce::Justification::left, ember::col::screenSoft);

        g.setColour (juce::Colours::white.withAlpha (0.07f));
        g.fillRect (glass.getX() + static_cast<float> (padX), glass.getY() + headerHeight, glass.getWidth() - 2.0f * static_cast<float> (padX), 1.0f);
    }

    for (int row = 0; row < numRows; ++row)
    {
        const auto top = glass.getY() + headerHeight + rowPitch * static_cast<float> (row);
        const auto index = static_cast<size_t> (row);

        skin.drawText (g, TextRole::menuHeader, rowTexts[row].caption, glass.getX() + static_cast<float> (padX), top + captionY,
                       juce::Justification::left, ember::col::screenFaint);
        skin.drawText (g, TextRole::tick, rowTexts[row].unit, glass.getRight() - static_cast<float> (padX), top + captionY,
                       juce::Justification::right, ember::col::screenFaint);

        if (row == width)
        {
            paintWidths (g);
        }
        else if (row == correlation)
        {
            paintCorrelations (g);
        }
        else
        {
            const auto y = top + (row == shortTerm ? shortTermValueY : valueY);

            // A true peak over full scale is an over: it is printed as one.
            const auto mineOver = row == truePeak && std::isfinite (meters.mine.truePeak) && meters.mine.truePeak > 0.0;
            const auto theirsOver = row == truePeak && hasReference && std::isfinite (profile.truePeak) && profile.truePeak > 0.0;

            skin.drawText (g, TextRole::valueLarge, readings[0][index], columnA, y, juce::Justification::horizontallyCentred,
                           mineOver ? ember::col::alert : ember::col::screenInk);
            skin.drawText (g, TextRole::valueLarge, readings[1][index], columnB, y, juce::Justification::horizontallyCentred,
                           theirsOver ? ember::col::alert : (readings[1][index] == "--" ? ember::col::screenFaint : ember::col::glow));

            if (row == shortTerm)
            {
                // Momentary loudness, as a bar under each.
                const auto barWidth = glass.getWidth() * 0.34f;

                ember::activityBar (g, { columnA - barWidth * 0.5f, top + momentaryY, barWidth, 4.0f }, momentary[0]);
                ember::activityBar (g, { columnB - barWidth * 0.5f, top + momentaryY, barWidth, 4.0f }, momentary[1]);
            }
        }

        if (row + 1 < numRows)
        {
            g.setColour (juce::Colours::white.withAlpha (0.045f));
            g.fillRect (glass.getX() + static_cast<float> (padX), top + rowPitch, glass.getWidth() - 2.0f * static_cast<float> (padX), 1.0f);
        }
    }

    skin.drawText (g, TextRole::tick, "B: as in its file", glass.getX() + static_cast<float> (padX), static_cast<float> (resetKey.getBounds().getCentreY()),
                   juce::Justification::left, ember::col::screenFaint);

    frame.paintOver (g, getLocalBounds());
}

void MetersView::paintWidths (juce::Graphics& g)
{
    const auto row = getRowBounds (width);

    for (int b = 0; b < numBands; ++b)
    {
        const juce::Rectangle<int> track (row.getX() + padX + b * (widthTrack + widthGap), row.getY() + widthTrackY, widthTrack, widthTrackHeight);

        g.setColour (ember::col::ledOff);
        g.fillRoundedRectangle (track.toFloat(), 2.0f);

        // Where the band stops being mono-safe: a faint line through the track and a little past it.
        g.setColour (juce::Colours::white.withAlpha (0.2f));
        g.fillRect (getCeilingLine (b));

        if (const auto marker = getWidthMarker (b, true); ! marker.isEmpty())
        {
            g.setColour (ember::col::glow);
            g.fillRect (marker);
        }

        if (const auto marker = getWidthMarker (b, false); ! marker.isEmpty())
        {
            g.setColour (ember::col::hot);
            g.fillRect (marker);
        }
    }
}

void MetersView::paintCorrelations (juce::Graphics& g)
{
    const auto row = getRowBounds (correlation);
    const auto arrives = arrivingCorrelation >= 0.0f;

    // My mix as it arrives, on the caption's line and over A's bar.
    skin.drawText (g, TextRole::tick, arrivingReading, static_cast<float> (row.getRight() - padX), static_cast<float> (row.getY()) + captionY,
                   juce::Justification::right, arrives ? ember::col::screenSoft : ember::col::screenFaint);

    if (arrives)
    {
        g.setColour (ember::col::screenSoft);
        g.fillRect (getArrivingNotch());
    }

    for (int side = 0; side < 2; ++side)
    {
        const auto ofReference = side == 1;
        const juce::Rectangle<int> bar (row.getX() + padX, row.getY() + correlationY[side], correlationBar, correlationBarHeight);

        g.setColour (ember::col::ledOff);
        g.fillRoundedRectangle (bar.toFloat(), 2.0f);

        // Under nought the two channels work against each other: that half is tinted.
        g.setColour (ember::col::alert.withAlpha (0.25f));
        g.fillRoundedRectangle (bar.withWidth (correlationBar / 2).toFloat(), 2.0f);

        // Nought.
        g.setColour (ember::col::screenFaint.withAlpha (0.6f));
        g.fillRect (bar.getX() + correlationBar / 2, bar.getY() - correlationReach, 1, correlationBarHeight + 2 * correlationReach);

        // The reference's is dim while it stands where its region reads, not where it plays.
        const auto dim = ofReference && ! referenceCorrelationIsLive;
        const auto colour = ofReference ? ember::col::glow : ember::col::hot;

        if (const auto marker = getCorrelationMarker (ofReference); ! marker.isEmpty())
        {
            g.setColour (colour.withMultipliedAlpha (dim ? 0.45f : 1.0f));
            g.fillRect (marker);
        }

        const auto& text = readings[static_cast<size_t> (side)][static_cast<size_t> (correlation)];
        skin.drawText (g, TextRole::tick, text, static_cast<float> (row.getRight() - padX), static_cast<float> (bar.getCentreY()),
                       juce::Justification::right,
                       text == "--" || dim ? ember::col::screenFaint : (ofReference ? ember::col::glow : ember::col::screenInk));
    }
}

} // namespace proref::ui
