#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <memory>

namespace proref
{
class Processor;
namespace licensing { class Activation; }
namespace update { class UpdateChecker; }

/** The look. There is one: Ember, the look every AnyMeans plug-in shares (a black chassis,
    LED rings, light as the only colour). The enum is kept so that a look can be added.
*/
enum class ThemeId
{
    ember = 0
};

inline constexpr int numThemes = 1;

inline constexpr ThemeId defaultTheme = ThemeId::ember;

/** The plug-in window: the header, and under it the referencing panel (ui/ReferencingPanel.h).

    Given an activation, the window shows the key panel over the controls for as long as this
    computer is not activated, and offers "Deactivate this computer…" in the settings menu once it
    is. Without one (a build that needs no activation) there is neither.

    Given an update check, the window shows a small notice in its header when a newer version is out,
    and offers "Check for updates" (a tick) in the settings menu. Without one there is neither.

    The interface is designed at baseWidth x baseHeight and scaled as a whole, so the
    window keeps that aspect ratio at every size. The look and the window size are
    global user preferences shared by every open ProRef window, not session state.
*/
class Editor final : public juce::AudioProcessorEditor
{
public:
    explicit Editor (Processor&,
                     std::shared_ptr<licensing::Activation> activation = nullptr,
                     std::shared_ptr<update::UpdateChecker> updateChecker = nullptr);
    ~Editor() override;

    /** The size of the window at 100 %, in logical pixels. */
    static constexpr int baseWidth = 1120;
    static constexpr int baseHeight = 720;

    /** Switches the look immediately without touching the saved preference. */
    void applyTheme (ThemeId);
    ThemeId getTheme() const noexcept;

    /** The settings menu as the gear opens it, and what choosing one of its items does (for the
        tests and the snapshot tool, which cannot click inside a menu).
    */
    juce::PopupMenu createSettingsMenu();
    void chooseSettingsMenuItem (int itemId);

    void paint (juce::Graphics&) override;
    void resized() override;
    void parentHierarchyChanged() override;
    void visibilityChanged() override;

    /** Component IDs of the controls (everything under the header), the settings button, the
        activation's panels and the update notice, and the settings menu's items, for the snapshot
        tool and the tests.
    */
    static constexpr const char* controlsId = "controls";
    static constexpr const char* settingsButtonId = "settings";
    static constexpr const char* activationPanelId = "activation-panel";
    static constexpr const char* deactivatePanelId = "deactivate-panel";
    static constexpr const char* updateNoticeId = "update-notice";
    static constexpr int deactivateMenuItemId = 400;
    static constexpr int checkForUpdatesMenuItemId = 500;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Editor)
};

} // namespace proref
