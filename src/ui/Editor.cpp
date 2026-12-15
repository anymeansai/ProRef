#include "Editor.h"

#include "ActivationPanel.h"
#include "HeaderControls.h"
#include "LookAndFeel.h"
#include "Preferences.h"
#include "UpdateNotice.h"
#include "licensing/Activation.h"
#include "update/UpdateChecker.h"

#include <cmath>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>

namespace proref
{
namespace
{
    // The design, in logical pixels at 100 %.
    namespace layout
    {
        constexpr int padX = 28;                    // left and right margins of the panel
        constexpr int headerCentreY = 31;           // logo and settings button
        constexpr int controlsTop = 62;             // everything below the header
        constexpr int settingsButtonSize = 28;
        constexpr int menuDrop = 14;                // from the settings button down to the menu's panel
        constexpr int noticeBottom = 12;            // the update notice: at the foot of the window
        constexpr int noticeMaxWidth = 420;         // centred, clear of the window's resize corner at every size
    }

    constexpr int tooltipDelay = 600;               // milliseconds the pointer rests before a tooltip shows

    constexpr float windowScales[] = { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f };
    constexpr int scaleMenuIdBase = 200;
    constexpr int aboutMenuId = 300;
    constexpr int deactivateMenuId = Editor::deactivateMenuItemId;
    constexpr int checkForUpdatesMenuId = Editor::checkForUpdatesMenuItemId;

    //==============================================================================
    /** Everything under the header. In this build that is the bare chassis and one line saying
        what the build does: no control is shown before the module behind it exists.
    */
    class Controls final : public juce::Component
    {
    public:
        explicit Controls (ui::Skin& skinToUse)
            : skin (skinToUse)
        {
            setInterceptsMouseClicks (false, true);
            setTitle ("ProRef");
        }

        void paint (juce::Graphics& g) override
        {
            const auto centre = getLocalBounds().toFloat().getCentre();
            const auto& theme = skin.getTheme();

            skin.drawText (g, ui::TextRole::label, "AUDIO PASSES THROUGH UNCHANGED", centre.x, centre.y - 9.0f,
                           juce::Justification::horizontallyCentred, theme.soft);
            skin.drawText (g, ui::TextRole::tooltip, juce::String ("Shell build ") + PROREF_VERSION_STRING, centre.x, centre.y + 11.0f,
                           juce::Justification::horizontallyCentred, theme.soft.withAlpha (0.7f));
        }

    private:
        ui::Skin& skin;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Controls)
    };

    //==============================================================================
    /** The whole interface at its design size. The editor scales it to fit the window. */
    class Content final : public juce::Component
    {
    public:
        Content (ui::Skin& skinToUse, const std::shared_ptr<licensing::Activation>& activation, bool withUpdateNotice)
            : settingsButton (skinToUse),
              controls (skinToUse),
              skin (skinToUse)
        {
            setOpaque (true);
            setSize (Editor::baseWidth, Editor::baseHeight);

            controls.setComponentID (Editor::controlsId);
            settingsButton.setComponentID (Editor::settingsButtonId);

            addAndMakeVisible (controls);

            // With an update check: the notice, at the foot of the window, shown while there is
            // something to tell and nothing covers the controls.
            if (withUpdateNotice)
            {
                updateNotice = std::make_unique<ui::UpdateNotice> (skinToUse);
                updateNotice->setComponentID (Editor::updateNoticeId);
                addChildComponent (*updateNotice);
            }

            addAndMakeVisible (settingsButton);

            // With an activation: the key panel while not activated, and the confirmation that
            // deactivates. Both cover the controls.
            if (activation != nullptr)
            {
                activationPanel = std::make_unique<ui::ActivationPanel> (skinToUse, activation);
                deactivatePanel = std::make_unique<ui::DeactivatePanel> (skinToUse, activation);
                activationPanel->setComponentID (Editor::activationPanelId);
                deactivatePanel->setComponentID (Editor::deactivatePanelId);
                deactivatePanel->onClose = [this] { setDeactivateOpen (false); };

                addChildComponent (*activationPanel);
                addChildComponent (*deactivatePanel);

                // Under the header's button in the order of the children.
                settingsButton.toFront (false);
            }

            menuLayer.setInterceptsMouseClicks (false, true);
            addAndMakeVisible (menuLayer);

            // Tooltips are shown inside the window, scaled with it, over everything else.
            tooltipWindow = std::make_unique<juce::TooltipWindow> (this, tooltipDelay);
            tooltipWindow->setOpaque (false);                       // its panel has rounded corners and a shadow
            tooltipWindow->setInterceptsMouseClicks (false, false);
        }

        void paint (juce::Graphics& g) override
        {
            const auto& theme = skin.getTheme();

            skin.fillPanel (g, getLocalBounds());
            skin.drawPanelEdge (g, getLocalBounds());

            // Most repaints are a single control redrawing itself, well away from the header.
            if (g.getClipBounds().getY() < layout::controlsTop)
            {
                skin.drawHeaderRule (g, getLocalBounds(), layout::controlsTop - 2);
                skin.drawText (g, ui::TextRole::logo, theme.logoText,
                               static_cast<float> (layout::padX), static_cast<float> (layout::headerCentreY),
                               juce::Justification::left, theme.ink);

                // The company beside it, where the look prints it and there is room before the buttons.
                const auto bylineLeft = static_cast<float> (layout::padX) + skin.getTextWidth (ui::TextRole::logo, theme.logoText) + 10.0f;

                if (theme.byline.isNotEmpty()
                    && bylineLeft + skin.getTextWidth (ui::TextRole::menuHeader, theme.byline) + 8.0f <= static_cast<float> (settingsButton.getX()))
                    skin.drawText (g, ui::TextRole::menuHeader, theme.byline, bylineLeft,
                                   static_cast<float> (layout::headerCentreY) + (skin.getType (ui::TextRole::logo).capHeight
                                                                                    - skin.getType (ui::TextRole::menuHeader).capHeight) * 0.5f,
                                   juce::Justification::left, theme.soft.withAlpha (0.7f));
            }
        }

        void resized() override
        {
            controls.setBounds (0, layout::controlsTop, getWidth(), getHeight() - layout::controlsTop);

            for (auto* panel : std::initializer_list<juce::Component*> { activationPanel.get(), deactivatePanel.get() })
                if (panel != nullptr)
                    panel->setBounds (controls.getBounds());

            layOutUpdateNotice();

            const auto buttonSize = layout::settingsButtonSize;
            const auto gearRight = getWidth() - layout::padX + 6;   // the icon is smaller than the button around it

            settingsButton.setBounds (gearRight - buttonSize, layout::headerCentreY - buttonSize / 2, buttonSize, buttonSize);
        }

        /** Gets the layer ready for the settings menu and returns where to open it: an empty
            area at a point, in screen coordinates. JUCE puts the right-hand edge of the menu's
            window and the top of its first item at such a point, so that at every window size
            the panel's right-hand edge lines up with the settings button's icon and the panel's
            margin.
        */
        juce::Rectangle<int> prepareMenuLayer()
        {
            // JUCE keeps a menu inside its parent, shadow margin included, with a clearance of
            // its own: the menu's border (margin + padding) in screen pixels, plus 6. The layer
            // overhangs the panel by just enough for the margin to hang over the right-hand edge
            // (where it is clipped away) when the panel is in its place.
            const auto border = ui::metrics::menuMargin + ui::metrics::menuPadding;
            const auto clearance = getLocalArea (nullptr, juce::Rectangle<int> (border, border)).getWidth();

            menuLayer.setBounds (getLocalBounds().expanded (ui::metrics::menuMargin + 6 - layout::padX + clearance));

            const juce::Point<int> corner (getWidth() - layout::padX + ui::metrics::menuMargin,
                                           settingsButton.getBottom() + layout::menuDrop + ui::metrics::menuPadding);
            const auto wanted = corner - menuLayer.getPosition();   // in the layer

            // JUCE takes the point in whole screen pixels and turns it back into the layer's own,
            // rounding at every scaled component on the way. Nudge it until it comes back as the
            // wanted one. (Below 100 % a screen pixel is larger than one of the layer's, so it
            // can still end up one out.)
            auto target = juce::Rectangle<int>().withPosition (localPointToGlobal (corner));

            for (int i = 0; i < 16; ++i)
            {
                const auto offset = wanted - menuLayer.getLocalArea (nullptr, target).getPosition();

                if (offset.isOrigin())
                    break;

                target.translate (juce::jlimit (-1, 1, offset.x), juce::jlimit (-1, 1, offset.y));
            }

            return target;
        }

        /** Call after the skin's theme has changed: the type, and so the layout, may differ. */
        void themeChanged()
        {
            resized();

            if (activationPanel != nullptr)
                activationPanel->themeChanged();

            if (deactivatePanel != nullptr)
                deactivatePanel->themeChanged();

            if (updateNotice != nullptr)
                updateNotice->themeChanged();

            layOutUpdateNotice();
            repaint();
        }

        //==============================================================================
        /** Shows the update notice for this release, or takes it away (nullopt). */
        void setUpdateNotice (const std::optional<update::UpdateChecker::Notice>& notice)
        {
            if (updateNotice == nullptr)
                return;

            noticeWanted = notice.has_value();

            if (notice.has_value())
                updateNotice->setNotice (notice->product, notice->version, notice->message, notice->link.isNotEmpty());

            layOutUpdateNotice();
            updateNoticeVisibility();
        }

        /** As wide as it needs to be, up to a limit, and centred at the foot of the window. */
        void layOutUpdateNotice()
        {
            if (updateNotice == nullptr)
                return;

            const auto width = juce::jmin (updateNotice->getIdealWidth(), layout::noticeMaxWidth);
            updateNotice->setBounds ((getWidth() - width) / 2, getHeight() - layout::noticeBottom - ui::UpdateNotice::preferredHeight,
                                     width, ui::UpdateNotice::preferredHeight);
        }

        /** The notice goes under whatever covers the controls (the key panel, the deactivation's
            confirmation), out of reach of the keyboard and a screen reader as well.
        */
        void updateNoticeVisibility()
        {
            if (updateNotice == nullptr)
                return;

            const auto show = noticeWanted && ! (isLocked() || isDeactivateOpen());

            if (! show && updateNotice->hasKeyboardFocus (true))
                settingsButton.grabKeyboardFocus();

            updateNotice->setVisible (show);
        }

        //==============================================================================
        /** True while the key panel is up: the plug-in is waiting to be activated. */
        bool isLocked() const noexcept              { return activationPanel != nullptr && activationPanel->isVisible(); }
        bool isDeactivateOpen() const noexcept      { return deactivatePanel != nullptr && deactivatePanel->isVisible(); }

        /** Shows the key panel over the controls, or takes it away once activated. */
        void setLocked (bool locked)
        {
            if (activationPanel == nullptr)
                return;

            if (locked)
                deactivatePanel->setVisible (false);

            if (locked != isLocked())
            {
                if (! locked && activationPanel->hasKeyboardFocus (true))
                    activationPanel->giveAwayKeyboardFocus();

                activationPanel->setVisible (locked);
            }

            updateControlsEnablement();
        }

        /** Shows "Deactivate this computer" over the controls, or takes it away again. */
        void setDeactivateOpen (bool shouldBeOpen)
        {
            if (deactivatePanel == nullptr || shouldBeOpen == isDeactivateOpen() || (shouldBeOpen && isLocked()))
                return;

            if (shouldBeOpen)
                deactivatePanel->reset();
            else if (deactivatePanel->hasKeyboardFocus (true))
            {
                settingsButton.grabKeyboardFocus();
            }

            deactivatePanel->setVisible (shouldBeOpen);
            updateControlsEnablement();
        }

        /** Whatever covers the controls takes every click that would land on them. This keeps
            the keyboard off them as well.
        */
        void updateControlsEnablement()
        {
            controls.setEnabled (! (isLocked() || isDeactivateOpen()));
            updateNoticeVisibility();
        }

        /** Keys come up to here from whichever control has the focus, if it had no use for them. */
        bool keyPressed (const juce::KeyPress& key) override
        {
            const auto mods = key.getModifiers();

            // Anything with Ctrl, Cmd or Alt is left for the host.
            if (mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown())
                return false;

            if (isDeactivateOpen() && key.isKeyCode (juce::KeyPress::escapeKey))
            {
                deactivatePanel->cancel();
                return true;
            }

            return false;
        }

        ui::SettingsButton settingsButton;
        Controls controls;
        std::unique_ptr<ui::ActivationPanel> activationPanel;     // with an activation only
        std::unique_ptr<ui::DeactivatePanel> deactivatePanel;
        std::unique_ptr<ui::UpdateNotice> updateNotice;           // with an update check only
        juce::Component menuLayer;      // the settings menu is shown in here, above everything else

    private:
        bool noticeWanted = false;      // there is an update to tell of

        ui::Skin& skin;
        std::unique_ptr<juce::TooltipWindow> tooltipWindow;                // declared last, so gone first

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Content)
    };
}

//==============================================================================
struct Editor::Impl final : private ui::Preferences::Listener,
                            private licensing::Activation::Listener,
                            private update::UpdateChecker::Listener,
                            private juce::MouseListener
{
    Impl (Editor& owner, std::shared_ptr<licensing::Activation> activationToUse,
          std::shared_ptr<update::UpdateChecker> updateCheckerToUse)
        : editor (owner),
          activation (std::move (activationToUse)),
          updateChecker (std::move (updateCheckerToUse)),
          lookAndFeel (std::make_shared<ui::ProRefLookAndFeel>()),
          content (lookAndFeel->getSkin(), activation, updateChecker != nullptr)
    {
        theme = preferences->getTheme();
        lookAndFeel->setTheme (theme);

        // Setting the look-and-feel after the content has been added tells every child
        // about it, which is when the sliders create their value boxes.
        editor.addAndMakeVisible (content);
        editor.setLookAndFeel (lookAndFeel.get());
        content.themeChanged();

        content.settingsButton.onClick = [this] { showSettingsMenu(); };

        preferences->addListener (this);

        if (activation != nullptr)
        {
            // Opening a window reads the licence again: another host may have activated or
            // deactivated this computer since.
            activation->refresh();
            activation->addListener (this);
            content.setLocked (! activation->isActivated());
        }

        if (updateChecker != nullptr)
        {
            content.updateNotice->onDownload = [this] { updateChecker->openLink(); };
            content.updateNotice->onDismiss = [this] { updateChecker->dismiss(); };

            // Reads the settings again (another window or process may have checked, or dismissed
            // the notice), and asks the store a little later if a check is due.
            updateChecker->addEditor (this);
            content.setUpdateNotice (updateChecker->getNotice());
        }
    }

    ~Impl() override
    {
        preferences->removeListener (this);

        if (activation != nullptr)
            activation->removeListener (this);

        if (updateChecker != nullptr)
            updateChecker->removeEditor (this);

        if (resizeCorner != nullptr)
            resizeCorner->removeMouseListener (this);

        // A menu that is still open belongs to this window: close it now. It is deleted a
        // little later by the message loop, and keeps the look-and-feel alive until then.
        if (content.menuLayer.getNumChildComponents() > 0)
            juce::PopupMenu::dismissAllActiveMenus();

        // Detach the interface before letting go of the look-and-feel, so that nothing in it
        // is asked to restyle itself on the way out.
        editor.removeChildComponent (&content);
        editor.setLookAndFeel (nullptr);
    }

    //==============================================================================
    float getInitialScale() const               { return preferences->getWindowScale(); }

    void setTheme (ThemeId newTheme)
    {
        if (newTheme == theme)
            return;

        theme = newTheme;
        lookAndFeel->setTheme (theme);
        content.themeChanged();
        editor.sendLookAndFeelChange();   // the sliders rebuild their value boxes in the new type
        editor.repaint();
    }

    void setWindowScale (float scale)
    {
        editor.setSize (juce::roundToInt (static_cast<float> (baseWidth) * scale),
                        juce::roundToInt (static_cast<float> (baseHeight) * scale));
    }

    /** Scales the interface to fill the window. If a host forces a different aspect
        ratio the interface is centred and the rest is filled with the panel colour.
    */
    void updateLayout()
    {
        const auto width = static_cast<float> (editor.getWidth());
        const auto height = static_cast<float> (editor.getHeight());

        currentScale = juce::jmax (0.1f, juce::jmin (width / static_cast<float> (baseWidth),
                                                     height / static_cast<float> (baseHeight)));

        const auto offsetX = std::round ((width - static_cast<float> (baseWidth) * currentScale) * 0.5f);
        const auto offsetY = std::round ((height - static_cast<float> (baseHeight) * currentScale) * 0.5f);

        content.setTransform ({});
        content.setBounds (0, 0, baseWidth, baseHeight);
        content.setTransform (juce::AffineTransform::scale (currentScale).translated (offsetX, offsetY));
    }

    bool contentFillsWindow() const
    {
        return std::abs (static_cast<float> (baseWidth) * currentScale - static_cast<float> (editor.getWidth())) < 0.75f
            && std::abs (static_cast<float> (baseHeight) * currentScale - static_cast<float> (editor.getHeight())) < 0.75f;
    }

    /** Watches the corner resizer, so that a size chosen by dragging is remembered. */
    void watchResizeCorner()
    {
        for (auto* child : editor.getChildren())
        {
            if (auto* corner = dynamic_cast<juce::ResizableCornerComponent*> (child))
            {
                resizeCorner = corner;
                corner->addMouseListener (this, false);
                break;
            }
        }
    }

    //==============================================================================
    juce::PopupMenu makeSettingsMenu()
    {
        juce::PopupMenu menu;
        menu.setLookAndFeel (lookAndFeel.get());

        menu.addSectionHeader ("WINDOW SIZE");

        for (size_t i = 0; i < std::size (windowScales); ++i)
            menu.addItem (scaleMenuIdBase + static_cast<int> (i),
                          juce::String (juce::roundToInt (windowScales[i] * 100.0f)) + "%",
                          true, std::abs (currentScale - windowScales[i]) < 0.004f);

        if (activation != nullptr && activation->isActivated())
        {
            menu.addSeparator();
            menu.addSectionHeader ("LICENCE");
            menu.addItem (deactivateMenuId, juce::String::fromUTF8 ("Deactivate this computer\xe2\x80\xa6"),
                          ! activation->isBusy(), false);
        }

        if (updateChecker != nullptr)
        {
            menu.addSeparator();
            menu.addSectionHeader ("UPDATES");
            menu.addItem (checkForUpdatesMenuId, "Check for updates", true, updateChecker->isEnabled());
        }

        menu.addSeparator();
        menu.addItem (aboutMenuId, juce::String ("ProRef ") + PROREF_VERSION_STRING, false, false);

        return menu;
    }

    void showSettingsMenu()
    {
        auto menu = makeSettingsMenu();

        // Shown inside the editor, never as a separate desktop window and never modally.
        // The callback owns a reference to the look-and-feel: the menu may outlive the editor by a moment.
        menu.showMenuAsync (juce::PopupMenu::Options()
                                .withTargetComponent (content.settingsButton)
                                .withTargetScreenArea (content.prepareMenuLayer())
                                .withParentComponent (&content.menuLayer)
                                .withDeletionCheck (content),
                            [safeEditor = juce::Component::SafePointer<Editor> (&editor), keepAlive = lookAndFeel] (int result)
                            {
                                juce::ignoreUnused (keepAlive);

                                if (auto* e = safeEditor.getComponent())
                                    if (e->impl != nullptr)
                                        e->impl->menuFinished (result);
                            });
    }

    void menuFinished (int result)
    {
        if (result >= scaleMenuIdBase && result < scaleMenuIdBase + static_cast<int> (std::size (windowScales)))
        {
            preferences->setWindowScale (windowScales[result - scaleMenuIdBase], true);
        }
        else if (result == deactivateMenuId)
        {
            content.setDeactivateOpen (true);
        }
        else if (result == checkForUpdatesMenuId && updateChecker != nullptr)
        {
            updateChecker->setEnabled (! updateChecker->isEnabled());
        }
    }

    //==============================================================================
    void activationChanged (bool isActivated) override
    {
        content.setLocked (! isActivated);
    }

    void updateNoticeChanged() override
    {
        content.setUpdateNotice (updateChecker->getNotice());
    }

    /** The key field takes the keyboard when the window comes up locked. */
    void focusKeyFieldSoon()
    {
        if (content.activationPanel == nullptr)
            return;

        juce::MessageManager::callAsync ([safeEditor = juce::Component::SafePointer<Editor> (&editor)]
        {
            if (auto* e = safeEditor.getComponent())
                if (e->impl != nullptr && e->impl->content.isLocked())
                    e->impl->content.activationPanel->focusKeyField();
        });
    }

    //==============================================================================
    void themePreferenceChanged (ThemeId newTheme) override         { setTheme (newTheme); }
    void windowScalePreferenceChanged (float scale) override        { setWindowScale (scale); }

    void mouseUp (const juce::MouseEvent&) override
    {
        // The corner resizer was released: remember the size for new windows, without
        // pulling the other open windows along.
        preferences->setWindowScale (currentScale, false);
    }

    //==============================================================================
    Editor& editor;
    juce::SharedResourcePointer<ui::Preferences> preferences;
    std::shared_ptr<licensing::Activation> activation;          // nullptr when none is needed
    std::shared_ptr<update::UpdateChecker> updateChecker;       // nullptr: no update check
    std::shared_ptr<ui::ProRefLookAndFeel> lookAndFeel;
    Content content;
    juce::Component::SafePointer<juce::Component> resizeCorner;

    ThemeId theme = defaultTheme;
    float currentScale = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Impl)
};

//==============================================================================
Editor::Editor (juce::AudioProcessor& p, juce::AudioProcessorValueTreeState& state,
                std::shared_ptr<licensing::Activation> activation,
                std::shared_ptr<update::UpdateChecker> updateChecker)
    : AudioProcessorEditor (p)
{
    JUCE_ASSERT_MESSAGE_THREAD

    // The parameters are not shown yet: the first control arrives with the first module.
    juce::ignoreUnused (state);

    impl = std::make_unique<Impl> (*this, std::move (activation), std::move (updateChecker));

    setOpaque (true);

    const auto limit = [] (int base, float scale) { return juce::roundToInt (static_cast<float> (base) * scale); };

    setResizable (true, true);
    setResizeLimits (limit (baseWidth, ui::Preferences::minWindowScale), limit (baseHeight, ui::Preferences::minWindowScale),
                     limit (baseWidth, ui::Preferences::maxWindowScale), limit (baseHeight, ui::Preferences::maxWindowScale));

    if (auto* limits = getConstrainer())
        limits->setFixedAspectRatio (static_cast<double> (baseWidth) / static_cast<double> (baseHeight));

    impl->watchResizeCorner();
    impl->setWindowScale (impl->getInitialScale());
    impl->updateLayout();
}

Editor::~Editor()
{
    impl.reset();
}

void Editor::applyTheme (ThemeId theme)
{
    impl->setTheme (theme);
}

ThemeId Editor::getTheme() const noexcept
{
    return impl->theme;
}

juce::PopupMenu Editor::createSettingsMenu()
{
    return impl->makeSettingsMenu();
}

void Editor::chooseSettingsMenuItem (int itemId)
{
    impl->menuFinished (itemId);
}

void Editor::paint (juce::Graphics& g)
{
    // The interface covers the window; this only shows if a host imposes another aspect ratio.
    if (impl == nullptr || ! impl->contentFillsWindow())
        g.fillAll (impl != nullptr ? impl->lookAndFeel->getSkin().getTheme().panelBottom : juce::Colours::black);
}

void Editor::resized()
{
    if (impl != nullptr)
        impl->updateLayout();
}

void Editor::parentHierarchyChanged()
{
    // On screen now, perhaps: if the key panel is up, its field takes the keyboard.
    if (impl != nullptr && isShowing())
        impl->focusKeyFieldSoon();
}

void Editor::visibilityChanged()
{
    if (impl != nullptr && isShowing())
        impl->focusKeyFieldSoon();
}

} // namespace proref
