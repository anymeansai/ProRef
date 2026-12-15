#include "MetersView.h"

#include <cmath>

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
        { "PEAK TO LOUDNESS", "dB" }
    };

    constexpr float headerHeight = 40.0f;
    constexpr float footerHeight = 38.0f;
    constexpr float padX = 16.0f;
    constexpr double barFloorLufs = -48.0;      // the momentary bars: from here up to 0 LUFS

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
    setDescription ("Loudness, range and true peak of your mix and of the reference.");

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

    const auto barsMoved = std::abs (nextMomentary[0] - momentary[0]) > 0.002f || std::abs (nextMomentary[1] - momentary[1]) > 0.002f;

    if (next != readings || barsMoved)
    {
        readings = next;
        momentary = nextMomentary;
        repaint();
    }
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
        g.fillRect (glass.getX() + padX, glass.getY() + headerHeight, glass.getWidth() - 2.0f * padX, 1.0f);
    }

    const auto rowsTop = glass.getY() + headerHeight;
    const auto rowHeight = (glass.getHeight() - headerHeight - footerHeight) / static_cast<float> (numRows);

    for (int row = 0; row < numRows; ++row)
    {
        const auto top = rowsTop + rowHeight * static_cast<float> (row);
        const auto index = static_cast<size_t> (row);

        skin.drawText (g, TextRole::menuHeader, rowTexts[row].caption, glass.getX() + padX, top + 15.0f,
                       juce::Justification::left, ember::col::screenFaint);
        skin.drawText (g, TextRole::tick, rowTexts[row].unit, glass.getRight() - padX, top + 15.0f,
                       juce::Justification::right, ember::col::screenFaint);

        const auto valueY = top + 15.0f + (rowHeight - 15.0f) * (row == shortTerm ? 0.40f : 0.50f);

        // A true peak over full scale is an over: it is printed as one.
        const auto mineOver = row == truePeak && std::isfinite (meters.mine.truePeak) && meters.mine.truePeak > 0.0;
        const auto theirsOver = row == truePeak && hasReference && std::isfinite (profile.truePeak) && profile.truePeak > 0.0;

        skin.drawText (g, TextRole::valueLarge, readings[0][index], columnA, valueY, juce::Justification::horizontallyCentred,
                       mineOver ? ember::col::alert : ember::col::screenInk);
        skin.drawText (g, TextRole::valueLarge, readings[1][index], columnB, valueY, juce::Justification::horizontallyCentred,
                       theirsOver ? ember::col::alert : (readings[1][index] == "--" ? ember::col::screenFaint : ember::col::glow));

        if (row == shortTerm)
        {
            // Momentary loudness, as a bar under each.
            const auto barY = valueY + 19.0f;
            const auto barWidth = glass.getWidth() * 0.34f;

            ember::activityBar (g, { columnA - barWidth * 0.5f, barY, barWidth, 4.0f }, momentary[0]);
            ember::activityBar (g, { columnB - barWidth * 0.5f, barY, barWidth, 4.0f }, momentary[1]);
        }

        if (row + 1 < numRows)
        {
            g.setColour (juce::Colours::white.withAlpha (0.045f));
            g.fillRect (glass.getX() + padX, top + rowHeight, glass.getWidth() - 2.0f * padX, 1.0f);
        }
    }

    skin.drawText (g, TextRole::tick, "B: as in its file", glass.getX() + padX, static_cast<float> (resetKey.getBounds().getCentreY()),
                   juce::Justification::left, ember::col::screenFaint);

    frame.paintOver (g, getLocalBounds());
}

} // namespace proref::ui
