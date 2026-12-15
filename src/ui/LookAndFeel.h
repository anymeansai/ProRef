#pragma once

#include "Skin.h"

namespace proref::ui
{

/** The LookAndFeel shared by everything in one editor window, including its settings
    menu. It owns the Skin, so the two can be kept alive together for as long as a
    menu that is still closing needs them.
*/
class ProRefLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    ProRefLookAndFeel();
    ~ProRefLookAndFeel() override;

    Skin& getSkin() noexcept                    { return skin; }
    const Skin& getSkin() const noexcept        { return skin; }

    void setTheme (ThemeId);

    //==============================================================================
    void drawRotarySlider (juce::Graphics&, int x, int y, int width, int height,
                           float sliderPosProportional, float rotaryStartAngle, float rotaryEndAngle,
                           juce::Slider&) override;
    juce::Label* createSliderTextBox (juce::Slider&) override;
    juce::Slider::SliderLayout getSliderLayout (juce::Slider&) override;

    void drawLabel (juce::Graphics&, juce::Label&) override;
    void fillTextEditorBackground (juce::Graphics&, int width, int height, juce::TextEditor&) override;
    void drawTextEditorOutline (juce::Graphics&, int width, int height, juce::TextEditor&) override;

    //==============================================================================
    juce::Font getPopupMenuFont() override;
    void drawPopupMenuBackgroundWithOptions (juce::Graphics&, int width, int height,
                                             const juce::PopupMenu::Options&) override;
    void drawPopupMenuItemWithOptions (juce::Graphics&, const juce::Rectangle<int>& area, bool isHighlighted,
                                       const juce::PopupMenu::Item&, const juce::PopupMenu::Options&) override;
    void drawPopupMenuSectionHeaderWithOptions (juce::Graphics&, const juce::Rectangle<int>& area,
                                                const juce::String& sectionName,
                                                const juce::PopupMenu::Options&) override;
    void getIdealPopupMenuItemSizeWithOptions (const juce::String& text, bool isSeparator, int standardMenuItemHeight,
                                               int& idealWidth, int& idealHeight,
                                               const juce::PopupMenu::Options&) override;
    void getIdealPopupMenuSectionHeaderSizeWithOptions (const juce::String& text, int standardMenuItemHeight,
                                                        int& idealWidth, int& idealHeight,
                                                        const juce::PopupMenu::Options&) override;
    int getPopupMenuBorderSizeWithOptions (const juce::PopupMenu::Options&) override;
    void preparePopupMenuWindow (juce::Component&) override;
    void drawResizableFrame (juce::Graphics&, int width, int height, const juce::BorderSize<int>&) override;

    //==============================================================================
    /** Tooltips are shown inside the editor (a juce::TooltipWindow that is a child of it),
        on a small panel like the settings menu's, below the pointer, or above it where there
        is no room below.
    */
    juce::Rectangle<int> getTooltipBounds (const juce::String& tipText, juce::Point<int> position,
                                           juce::Rectangle<int> parentArea) override;
    void drawTooltip (juce::Graphics&, const juce::String& text, int width, int height) override;

    //==============================================================================
    void drawCornerResizer (juce::Graphics&, int width, int height, bool isMouseOver, bool isMouseDragging) override;

private:
    void updateColours();

    Skin skin;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ProRefLookAndFeel)
};

} // namespace proref::ui
