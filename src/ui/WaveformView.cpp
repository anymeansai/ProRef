#include "WaveformView.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    constexpr float marginX = 12.0f, marginTop = 9.0f, marginBottom = 19.0f;
    constexpr float edgeReach = 6.0f;           // how near an edge of the region the pointer takes hold of it
    constexpr float dragThreshold = 3.0f;       // less than this is a click

    using Status = reference::ReferenceLibrary::Status;
}

WaveformView::WaveformView (Skin& skinToUse)
    : skin (skinToUse)
{
    setTitle ("Reference waveform");
    setDescription ("The reference and the region it is compared by.");
    setHelpText ("Drag to mark the region the comparison uses. Click to play from there. Double-click for the whole file.");
    setWantsKeyboardFocus (true);
}

void WaveformView::setSlot (const reference::ReferenceLibrary::Slot& newSlot)
{
    slot = newSlot;
    repaint();
}

void WaveformView::setPlayhead (double seconds)
{
    if (std::abs (seconds - playhead) < 1.0e-4)
        return;

    // Only the two strips the line leaves and enters are redrawn.
    const auto strip = [this] (double time)
    {
        if (time >= 0.0 && hasAudio())
            repaint (juce::Rectangle<float> (xOfTime (time) - 4.0f, 0.0f, 8.0f, static_cast<float> (getHeight())).getSmallestIntegerContainer());
    };

    strip (playhead);
    playhead = seconds;
    strip (playhead);
}

bool WaveformView::hasAudio() const noexcept
{
    return slot.duration > 0.0 && slot.overview != nullptr && ! slot.overview->isEmpty()
        && (slot.status == Status::ready || slot.status == Status::offline);
}

reference::Region WaveformView::getShownRegion() const noexcept
{
    auto region = (drag != Drag::none && dragged) ? dragRegion : slot.region;

    if (region.end <= 0.0 || region.end > slot.duration)
        region.end = slot.duration;

    region.start = juce::jlimit (0.0, region.end, region.start);
    return region;
}

juce::Rectangle<float> WaveformView::waveArea() const noexcept
{
    return ScreenFrame::glassOf (getLocalBounds()).toFloat()
               .withTrimmedLeft (marginX).withTrimmedRight (marginX).withTrimmedTop (marginTop).withTrimmedBottom (marginBottom);
}

float WaveformView::xOfTime (double seconds) const noexcept
{
    const auto area = waveArea();
    return area.getX() + area.getWidth() * static_cast<float> (slot.duration > 0.0 ? seconds / slot.duration : 0.0);
}

double WaveformView::timeOfX (float x) const noexcept
{
    const auto area = waveArea();
    return juce::jlimit (0.0, slot.duration, slot.duration * static_cast<double> ((x - area.getX()) / juce::jmax (1.0f, area.getWidth())));
}

void WaveformView::paint (juce::Graphics& g)
{
    const auto glass = frame.paintBehind (g, getLocalBounds());
    const auto area = waveArea();

    if (! hasAudio())
    {
        juce::String text;
        auto colour = ember::col::screenSoft;

        if (slot.status == Status::loading)
            text = "READING " + slot.name.toUpperCase() + "...";
        else if (slot.status == Status::failed)
        {
            text = (slot.message.isNotEmpty() ? slot.message : juce::String ("This file could not be used.")).toUpperCase();
            colour = ember::col::alert;
        }
        else if (slot.status == Status::offline)
        {
            text = "FILE NOT FOUND: " + slot.name.toUpperCase();
            colour = ember::col::alert;
        }
        else
            text = "DROP A REFERENCE TRACK HERE, OR PRESS LOAD";

        skin.drawText (g, TextRole::label, text, glass.getCentreX(), glass.getCentreY(), juce::Justification::horizontallyCentred, colour);
    }
    else
    {
        const auto region = getShownRegion();
        const auto regionLeft = xOfTime (region.start), regionRight = xOfTime (region.end);
        const auto centreY = area.getCentreY();
        const auto halfHeight = area.getHeight() * 0.5f;
        const auto offline = slot.status == Status::offline;

        // The region, faintly lit.
        g.setColour (ember::col::glow.withAlpha (0.055f));
        g.fillRect (juce::Rectangle<float> (regionLeft, area.getY() - 3.0f, regionRight - regionLeft, area.getHeight() + 6.0f));

        // The waveform: a bar per unit of width, from the lowest to the highest sample it covers.
        const auto& minimum = slot.overview->minimum;
        const auto& maximum = slot.overview->maximum;
        const auto columns = static_cast<int> (juce::jmin (minimum.size(), maximum.size()));
        const auto bars = juce::jmax (1, juce::roundToInt (area.getWidth()));

        juce::RectangleList<float> inside, outside;
        inside.ensureStorageAllocated (bars);
        outside.ensureStorageAllocated (bars);

        for (int bar = 0; bar < bars; ++bar)
        {
            const auto first = juce::jlimit (0, columns - 1, bar * columns / bars);
            const auto last = juce::jlimit (first + 1, columns, (bar + 1) * columns / bars);

            auto low = 1.0f, high = -1.0f;

            for (int c = first; c < last; ++c)
            {
                low = juce::jmin (low, minimum[static_cast<size_t> (c)]);
                high = juce::jmax (high, maximum[static_cast<size_t> (c)]);
            }

            low = juce::jlimit (-1.0f, 1.0f, low);
            high = juce::jlimit (-1.0f, 1.0f, high);

            const auto x = area.getX() + static_cast<float> (bar);
            const auto top = centreY - high * halfHeight;
            const auto bottom = juce::jmax (top + 1.0f, centreY - low * halfHeight);
            const juce::Rectangle<float> rect (x, top, 1.0f, bottom - top);

            if (x + 0.5f >= regionLeft && x + 0.5f <= regionRight)
                inside.addWithoutMerging (rect);
            else
                outside.addWithoutMerging (rect);
        }

        g.setColour (ember::col::screenFaint.withAlpha (0.42f));
        g.fillRectList (outside);

        {
            auto fill = juce::ColourGradient (juce::Colour (0xfffce7a0), 0.0f, area.getY(), juce::Colour (0xfffce7a0), 0.0f, area.getBottom(), false);
            fill.addColour (0.5, juce::Colour (0xfff9a13a));
            fill.multiplyOpacity (offline ? 0.45f : 0.95f);
            g.setGradientFill (fill);
            g.fillRectList (inside);
        }

        // The region's edges, each with a tab to take hold of.
        for (const auto x : { regionLeft, regionRight })
        {
            g.setColour (ember::col::lit.withAlpha (0.9f));
            g.fillRect (std::round (x) - 0.5f, area.getY() - 4.0f, 1.0f, area.getHeight() + 8.0f);
            g.fillRoundedRectangle (std::round (x) - 3.0f, area.getY() - 5.0f, 6.0f, 9.0f, 2.0f);
        }

        // The time scale.
        {
            constexpr double steps[] = { 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0 };
            auto step = steps[std::size (steps) - 1];

            for (const auto candidate : steps)
            {
                if (slot.duration / candidate <= 9.0)
                {
                    step = candidate;
                    break;
                }
            }

            for (auto time = 0.0; time <= slot.duration + 1.0e-6; time += step)
            {
                const auto x = std::round (xOfTime (time));

                g.setColour (juce::Colours::white.withAlpha (0.10f));
                g.fillRect (x, area.getBottom() + 3.0f, 1.0f, 4.0f);

                if (x + 30.0f < glass.getRight())
                    skin.drawText (g, TextRole::tick, formatTime (time), x + 4.0f, area.getBottom() + 10.0f,
                                   juce::Justification::left, ember::col::screenFaint);
            }
        }

        // Where it is playing.
        if (playhead >= 0.0 && ! offline)
        {
            const auto x = std::round (xOfTime (playhead));

            g.setColour (ember::col::hot.withAlpha (0.22f));
            g.fillRect (x - 2.0f, area.getY() - 4.0f, 5.0f, area.getHeight() + 8.0f);
            g.setColour (ember::col::hot);
            g.fillRect (x, area.getY() - 4.0f, 1.0f, area.getHeight() + 8.0f);
        }

        if (offline)
            skin.drawText (g, TextRole::menuHeader, "FILE NOT FOUND. STILL COMPARING AGAINST ITS SAVED MEASUREMENTS.",
                           glass.getRight() - 12.0f, glass.getBottom() - 9.0f, juce::Justification::right, ember::col::alert);
    }

    frame.paintOver (g, getLocalBounds());

    if (focusFromKeyboard && hasKeyboardFocus (false))
    {
        g.setColour (ember::col::ink.withAlpha (0.5f));
        g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.75f), ember::glassRadius + ember::bezelInset, 1.25f);
    }
}

//==============================================================================
WaveformView::Drag WaveformView::edgeAt (float x) const noexcept
{
    if (! hasAudio() || slot.status != Status::ready)
        return Drag::none;

    const auto region = getShownRegion();
    const auto toStart = std::abs (x - xOfTime (region.start));
    const auto toEnd = std::abs (x - xOfTime (region.end));

    if (juce::jmin (toStart, toEnd) > edgeReach)
        return Drag::none;

    return toStart <= toEnd ? Drag::start : Drag::end;
}

void WaveformView::choose (reference::Region region)
{
    if (onRegionChange != nullptr)
        onRegionChange (region);

    repaint();
}

void WaveformView::mouseMove (const juce::MouseEvent& event)
{
    setMouseCursor (edgeAt (static_cast<float> (event.x)) != Drag::none ? juce::MouseCursor::LeftRightResizeCursor
                                                                         : juce::MouseCursor::NormalCursor);
}

void WaveformView::mouseDown (const juce::MouseEvent& event)
{
    drag = Drag::none;
    dragged = false;

    if (! hasAudio() || slot.status != Status::ready)
        return;

    const auto x = static_cast<float> (event.x);

    dragRegion = getShownRegion();
    dragAnchor = timeOfX (x);
    drag = edgeAt (x);

    if (drag == Drag::none)
        drag = Drag::mark;
}

void WaveformView::mouseDrag (const juce::MouseEvent& event)
{
    if (drag == Drag::none)
        return;

    if (! dragged && static_cast<float> (event.getDistanceFromDragStart()) < dragThreshold)
        return;

    dragged = true;

    const auto time = timeOfX (static_cast<float> (event.x));
    const auto shortest = juce::jmin (reference::minimumRegionSeconds, slot.duration);

    if (drag == Drag::start)
    {
        dragRegion.start = juce::jlimit (0.0, dragRegion.end - shortest, time);
    }
    else if (drag == Drag::end)
    {
        dragRegion.end = juce::jlimit (dragRegion.start + shortest, slot.duration, time);
    }
    else
    {
        dragRegion.start = juce::jmin (dragAnchor, time);
        dragRegion.end = juce::jmax (dragAnchor, time);

        if (dragRegion.end - dragRegion.start < shortest)
        {
            dragRegion.end = juce::jmin (slot.duration, dragRegion.start + shortest);
            dragRegion.start = juce::jmax (0.0, dragRegion.end - shortest);
        }
    }

    choose (dragRegion);
}

void WaveformView::mouseUp (const juce::MouseEvent& event)
{
    const auto wasClick = drag == Drag::mark && ! dragged;

    drag = Drag::none;
    dragged = false;

    if (wasClick && event.getNumberOfClicks() < 2 && onSeek != nullptr)
        onSeek (dragAnchor);

    repaint();
}

void WaveformView::mouseDoubleClick (const juce::MouseEvent&)
{
    if (hasAudio() && slot.status == Status::ready)
        choose ({ 0.0, 0.0 });
}

bool WaveformView::keyPressed (const juce::KeyPress& key)
{
    if (! hasAudio() || slot.status != Status::ready)
        return false;

    const auto mods = key.getModifiers();

    if (mods.isCommandDown() || mods.isCtrlDown())
        return false;

    if (key.isKeyCode (juce::KeyPress::homeKey))
    {
        choose ({ 0.0, 0.0 });
        return true;
    }

    const auto left = key.isKeyCode (juce::KeyPress::leftKey), right = key.isKeyCode (juce::KeyPress::rightKey);

    if (! (left || right))
        return false;

    auto region = getShownRegion();
    const auto step = (mods.isShiftDown() ? 0.1 : 1.0) * (left ? -1.0 : 1.0);
    const auto shortest = juce::jmin (reference::minimumRegionSeconds, slot.duration);

    if (mods.isAltDown())
    {
        region.end = juce::jlimit (region.start + shortest, slot.duration, region.end + step);
    }
    else
    {
        const auto length = region.end - region.start;
        region.start = juce::jlimit (0.0, slot.duration - length, region.start + step);
        region.end = region.start + length;
    }

    choose (region);
    return true;
}

void WaveformView::focusGained (FocusChangeType cause)
{
    focusFromKeyboard = cause != focusChangedByMouseClick;
    repaint();
}

void WaveformView::focusLost (FocusChangeType)
{
    focusFromKeyboard = false;
    repaint();
}

} // namespace proref::ui
