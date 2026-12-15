#include "LookAndFeel.h"

#include "Knob.h"

#include <cmath>

namespace proref::ui
{
namespace
{
    // Settings menu, in logical pixels. The menu window is larger than the panel it
    // shows by metrics::menuMargin on every side, which is where the shadow goes.
    constexpr int menuItemHeight = 27;
    constexpr int menuHeaderHeight = 25;
    constexpr int menuSeparatorHeight = 11;
    constexpr int menuMinimumPanelWidth = 176;
    constexpr float menuTextLeft = 34.0f;       // from the panel's left edge; the tick sits before it
    constexpr float menuTextRight = 22.0f;
    constexpr float menuHeaderLeft = 34.0f;     // from the panel's left edge: in line with the items

    int menuBorder() noexcept
    {
        return metrics::menuMargin + metrics::menuPadding;
    }

    /** The width JUCE should give an item so that the panel ends up panelWidth wide. */
    int itemWidthForPanel (float contentWidth) noexcept
    {
        const auto panelWidth = juce::jmax (menuMinimumPanelWidth, juce::roundToInt (std::ceil (contentWidth)));
        return panelWidth + 2 * metrics::menuMargin - 2 * menuBorder();
    }

    // Tooltips, in logical pixels. The window is larger than the panel it shows by
    // tooltipMargin on every side, which is where the shadow goes.
    constexpr float tooltipTextWidth = 232.0f;  // the most a line of text may take
    constexpr float tooltipPaddingX = 11.0f;
    constexpr float tooltipPaddingY = 7.0f;
    constexpr float tooltipLineSpacing = 1.42f; // line height, in ems
    constexpr int tooltipMargin = 8;
    constexpr int tooltipBelow = 20;            // from the pointer down to the panel,
    constexpr int tooltipAbove = 12;            // or up to it,
    constexpr int tooltipClearance = 6;         // and from the panel to the edges of the window

    constexpr juce::juce_wchar noBreakSpace = 0x00a0;

    /** The lines a tooltip's text is broken into, and the width of the longest. A space that
        does not break (between a number and its unit) is kept on one line.
    */
    struct TooltipText
    {
        juce::StringArray lines;
        float width = 0.0f;
        float lineHeight = 0.0f;
    };

    TooltipText layOutTooltip (const Type& type, const juce::String& text)
    {
        TooltipText result;
        result.lineHeight = std::round (type.size * tooltipLineSpacing);

        const auto measure = [&type] (const juce::String& s)
        {
            return juce::GlyphArrangement::getStringWidth (type.font, s.replaceCharacter (noBreakSpace, ' ')) - type.tracking;
        };

        juce::String line;

        for (const auto& word : juce::StringArray::fromTokens (text, " ", ""))
        {
            if (word.isEmpty())
                continue;

            const auto longer = line.isEmpty() ? word : line + " " + word;

            if (line.isNotEmpty() && measure (longer) > tooltipTextWidth)
            {
                result.lines.add (line);
                line = word;
            }
            else
            {
                line = longer;
            }
        }

        if (line.isNotEmpty())
            result.lines.add (line);

        for (auto& l : result.lines)
        {
            result.width = juce::jmax (result.width, measure (l));
            l = l.replaceCharacter (noBreakSpace, ' ');
        }

        return result;
    }

    /** The fields in which a value is typed: a knob's. */
    bool isValueField (const juce::TextEditor& editor) noexcept
    {
        const auto* parent = editor.getParentComponent();

        return dynamic_cast<const ValueBox*> (parent) != nullptr;
    }
}

ProRefLookAndFeel::ProRefLookAndFeel()
{
    updateColours();
}

ProRefLookAndFeel::~ProRefLookAndFeel() = default;

void ProRefLookAndFeel::setTheme (ThemeId id)
{
    skin.setTheme (id);
    updateColours();
}

void ProRefLookAndFeel::updateColours()
{
    const auto& theme = skin.getTheme();
    const auto none = juce::Colours::transparentBlack;

    setColour (juce::ResizableWindow::backgroundColourId, theme.panelBottom);

    setColour (juce::Label::textColourId, theme.ink);
    setColour (juce::Label::textWhenEditingColourId, theme.ink);
    setColour (juce::Label::backgroundColourId, none);
    setColour (juce::Label::backgroundWhenEditingColourId, none);
    setColour (juce::Label::outlineColourId, none);
    setColour (juce::Label::outlineWhenEditingColourId, none);

    setColour (juce::TextEditor::textColourId, theme.ink);
    setColour (juce::TextEditor::backgroundColourId, none);
    setColour (juce::TextEditor::outlineColourId, none);
    setColour (juce::TextEditor::focusedOutlineColourId, none);
    setColour (juce::TextEditor::shadowColourId, none);
    setColour (juce::TextEditor::highlightColourId, skin.getAccent().withAlpha (0.38f));
    setColour (juce::TextEditor::highlightedTextColourId, theme.ink);
    setColour (juce::CaretComponent::caretColourId, theme.ink);

    // A translucent menu colour lets the menu window have rounded corners and a soft shadow.
    setColour (juce::PopupMenu::backgroundColourId, none);
    setColour (juce::PopupMenu::textColourId, theme.ink);
    setColour (juce::PopupMenu::headerTextColourId, theme.soft);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, skin.getMenuHighlight());
    setColour (juce::PopupMenu::highlightedTextColourId, theme.ink);
}

//==============================================================================
void ProRefLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                                         float sliderPosProportional, float rotaryStartAngle, float rotaryEndAngle,
                                         juce::Slider& slider)
{
    if (auto* knob = dynamic_cast<KnobSlider*> (&slider))
    {
        const auto centre = knob->getRingCentre();

        skin.drawKnob (g, centre, knob->getKnobSize(), sliderPosProportional,
                       knob->getGlowLevel() > 0.5f, knob->shouldShowFocus());

        skin.drawText (g, TextRole::label, knob->getCaption(), centre.x, knob->getCaptionCentreY(),
                       juce::Justification::horizontallyCentred, skin.getTheme().soft);
        return;
    }

    juce::LookAndFeel_V4::drawRotarySlider (g, x, y, width, height, sliderPosProportional,
                                            rotaryStartAngle, rotaryEndAngle, slider);
}

juce::Label* ProRefLookAndFeel::createSliderTextBox (juce::Slider& slider)
{
    if (auto* knob = dynamic_cast<KnobSlider*> (&slider))
    {
        const auto role = knob->getKnobSize() == KnobSize::large ? TextRole::valueLarge : TextRole::value;

        auto* box = new ValueBox (role);
        box->setFont (skin.getType (role).font);   // also the font of the editor that opens on a double-click
        return box;
    }

    return juce::LookAndFeel_V4::createSliderTextBox (slider);
}

juce::Slider::SliderLayout ProRefLookAndFeel::getSliderLayout (juce::Slider& slider)
{
    if (auto* knob = dynamic_cast<KnobSlider*> (&slider))
    {
        juce::Slider::SliderLayout layout;
        layout.sliderBounds = slider.getLocalBounds();
        layout.textBoxBounds = knob->getValueBoxBounds();
        return layout;
    }

    return juce::LookAndFeel_V4::getSliderLayout (slider);
}

void ProRefLookAndFeel::drawLabel (juce::Graphics& g, juce::Label& label)
{
    if (auto* box = dynamic_cast<ValueBox*> (&label))
    {
        if (! label.isBeingEdited())
            skin.drawText (g, box->getRole(), label.getText(),
                           static_cast<float> (label.getWidth()) * 0.5f,
                           static_cast<float> (label.getHeight()) * 0.5f,
                           juce::Justification::horizontallyCentred, skin.getTheme().ink);
        return;
    }

    juce::LookAndFeel_V4::drawLabel (g, label);
}

void ProRefLookAndFeel::fillTextEditorBackground (juce::Graphics& g, int width, int height, juce::TextEditor& editor)
{
    if (! isValueField (editor))
    {
        juce::LookAndFeel_V4::fillTextEditorBackground (g, width, height, editor);
        return;
    }

    // A quiet field behind the text while a value is being typed.
    const auto& theme = skin.getTheme();
    const auto line = Skin::snapToPixels (g, 1.0f);
    const auto field = juce::Rectangle<float> (static_cast<float> (width), static_cast<float> (height))
                           .withSizeKeepingCentre (juce::jmin (static_cast<float> (width), 104.0f), static_cast<float> (height))
                           .reduced (line * 0.5f);
    const auto radius = juce::jmin (6.0f, field.getHeight() * 0.3f);

    g.setColour (theme.ink.withAlpha (0.06f));
    g.fillRoundedRectangle (field, radius);
    g.setColour (skin.getAccent());
    g.drawRoundedRectangle (field, radius, line);
}

void ProRefLookAndFeel::drawTextEditorOutline (juce::Graphics& g, int width, int height, juce::TextEditor& editor)
{
    if (! isValueField (editor))
        juce::LookAndFeel_V4::drawTextEditorOutline (g, width, height, editor);
}

//==============================================================================
juce::Font ProRefLookAndFeel::getPopupMenuFont()
{
    return skin.getType (TextRole::menuItem).font;
}

void ProRefLookAndFeel::drawPopupMenuBackgroundWithOptions (juce::Graphics& g, int width, int height,
                                                           const juce::PopupMenu::Options&)
{
    skin.drawMenuBackground (g, juce::Rectangle<float> (static_cast<float> (width), static_cast<float> (height)));
}

void ProRefLookAndFeel::drawPopupMenuItemWithOptions (juce::Graphics& g, const juce::Rectangle<int>& area,
                                                     bool isHighlighted, const juce::PopupMenu::Item& item,
                                                     const juce::PopupMenu::Options&)
{
    const auto& theme = skin.getTheme();
    const auto row = area.toFloat().reduced (static_cast<float> (metrics::menuMargin), 0.0f);

    if (item.isSeparator)
    {
        const auto line = Skin::snapToPixels (g, 1.0f);
        g.setColour (theme.menuEdge);
        g.fillRect (row.getX() + 1.0f, std::floor (row.getCentreY()), row.getWidth() - 2.0f, line);
        return;
    }

    if (isHighlighted && item.isEnabled)
    {
        g.setColour (skin.getMenuHighlight());
        g.fillRoundedRectangle (row.reduced (4.0f, 1.0f), juce::jlimit (2.0f, 6.0f, theme.menuRadius - 3.0f));
    }

    if (item.isTicked)
        skin.drawCheckMark (g, { row.getX() + 13.0f, row.getCentreY() - 6.0f, 12.0f, 12.0f }, theme.ink);

    skin.drawText (g, TextRole::menuItem, item.text, row.getX() + menuTextLeft, row.getCentreY(),
                   juce::Justification::left, item.isEnabled ? theme.ink : theme.soft);
}

void ProRefLookAndFeel::drawPopupMenuSectionHeaderWithOptions (juce::Graphics& g, const juce::Rectangle<int>& area,
                                                              const juce::String& sectionName,
                                                              const juce::PopupMenu::Options&)
{
    // JUCE gives a header the row less the menu's border at either end, so this area starts
    // menuPadding inside the panel.
    const auto row = area.toFloat();

    skin.drawText (g, TextRole::menuHeader, sectionName,
                   row.getX() - static_cast<float> (metrics::menuPadding) + menuHeaderLeft, row.getCentreY() + 1.5f,
                   juce::Justification::left, skin.getTheme().soft);
}

void ProRefLookAndFeel::getIdealPopupMenuItemSizeWithOptions (const juce::String& text, bool isSeparator, int,
                                                             int& idealWidth, int& idealHeight,
                                                             const juce::PopupMenu::Options&)
{
    if (isSeparator)
    {
        idealWidth = itemWidthForPanel (0.0f);
        idealHeight = menuSeparatorHeight;
        return;
    }

    idealWidth = itemWidthForPanel (menuTextLeft + skin.getTextWidth (TextRole::menuItem, text) + menuTextRight);
    idealHeight = menuItemHeight;
}

void ProRefLookAndFeel::getIdealPopupMenuSectionHeaderSizeWithOptions (const juce::String& text, int,
                                                                      int& idealWidth, int& idealHeight,
                                                                      const juce::PopupMenu::Options&)
{
    idealWidth = itemWidthForPanel (menuHeaderLeft + skin.getTextWidth (TextRole::menuHeader, text) + menuTextRight);
    idealHeight = menuHeaderHeight;
}

int ProRefLookAndFeel::getPopupMenuBorderSizeWithOptions (const juce::PopupMenu::Options&)
{
    return menuBorder();
}

void ProRefLookAndFeel::preparePopupMenuWindow (juce::Component& window)
{
    // Inside the editor the menu is an ordinary child component, so it can always be
    // translucent, even where the desktop itself cannot composite windows.
    if (window.getParentComponent() != nullptr)
        window.setOpaque (false);
}

void ProRefLookAndFeel::drawResizableFrame (juce::Graphics&, int, int, const juce::BorderSize<int>&)
{
    // JUCE draws this frame over a menu that is shown inside a component. The menu's
    // background already has its own edge, and nothing else in the editor uses the frame.
}

//==============================================================================
juce::Rectangle<int> ProRefLookAndFeel::getTooltipBounds (const juce::String& tipText, juce::Point<int> position,
                                                         juce::Rectangle<int> parentArea)
{
    const auto text = layOutTooltip (skin.getType (TextRole::tooltip), tipText);
    const auto width = juce::roundToInt (std::ceil (text.width + 2.0f * tooltipPaddingX)) + 2 * tooltipMargin;
    const auto height = juce::roundToInt (text.lineHeight * static_cast<float> (text.lines.size()) + 2.0f * tooltipPaddingY)
                      + 2 * tooltipMargin;

    // Centred on the pointer, below it; above it if it would not fit below. Always inside the window.
    const auto inner = parentArea.reduced (tooltipClearance - tooltipMargin);
    auto x = position.x - width / 2;
    auto y = position.y + tooltipBelow - tooltipMargin;

    if (y + height > inner.getBottom())
        y = position.y - tooltipAbove + tooltipMargin - height;

    x = juce::jlimit (inner.getX(), juce::jmax (inner.getX(), inner.getRight() - width), x);
    y = juce::jlimit (inner.getY(), juce::jmax (inner.getY(), inner.getBottom() - height), y);

    return { x, y, width, height };
}

void ProRefLookAndFeel::drawTooltip (juce::Graphics& g, const juce::String& tipText, int width, int height)
{
    const auto& theme = skin.getTheme();
    const auto& type = skin.getType (TextRole::tooltip);
    const auto text = layOutTooltip (type, tipText);
    const auto panel = juce::Rectangle<float> (static_cast<float> (width), static_cast<float> (height))
                           .reduced (static_cast<float> (tooltipMargin));

    juce::Path shape;
    shape.addRoundedRectangle (panel, theme.tooltipRadius);

    if (theme.menuShadow.enabled)
        juce::DropShadow (theme.menuShadow.colour.withMultipliedAlpha (0.7f), tooltipMargin - 2, { 0, 2 }).drawForPath (g, shape);

    g.setColour (theme.menuBackground);
    g.fillPath (shape);

    const auto line = Skin::snapToPixels (g, 1.0f);
    g.setColour (theme.menuEdge);
    g.drawRoundedRectangle (panel.reduced (line * 0.5f), theme.tooltipRadius - line * 0.5f, line);

    for (int i = 0; i < text.lines.size(); ++i)
        skin.drawText (g, TextRole::tooltip, text.lines[i], panel.getX() + tooltipPaddingX,
                       panel.getY() + tooltipPaddingY + text.lineHeight * (static_cast<float> (i) + 0.5f),
                       juce::Justification::left, theme.ink);
}

//==============================================================================
void ProRefLookAndFeel::drawCornerResizer (juce::Graphics& g, int width, int height, bool isMouseOver, bool isMouseDragging)
{
    skin.drawResizeGrip (g, juce::Rectangle<float> (static_cast<float> (width), static_cast<float> (height)),
                         isMouseOver || isMouseDragging);
}

} // namespace proref::ui
