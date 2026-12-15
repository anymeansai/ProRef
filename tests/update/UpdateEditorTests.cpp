// The update notice in the real editor and processor, with the store replaced by a fake fetcher:
// shown in every open window, Download and dismiss, hidden under the licence panels,
// clear of every control at every window size, reachable by keyboard and screen reader, and the
// settings menu's "Check for updates".

#include "UpdateSupport.h"

#include "PluginProcessor.h"
#include "SettingsFile.h"
#include "ui/ActivationPanel.h"
#include "ui/Editor.h"
#include "ui/UpdateNotice.h"

using namespace updatetest;

namespace
{
    juce::Component* find (juce::Component& root, const juce::String& id)
    {
        if (root.getComponentID() == id)
            return &root;

        for (auto* child : root.getChildren())
            if (auto* found = find (*child, id))
                return found;

        return nullptr;
    }

    /** A plug-in instance with its window open, using the given update check (and activation). */
    struct Window
    {
        explicit Window (std::shared_ptr<UpdateChecker> checker,
                         std::shared_ptr<proref::licensing::Activation> activation = nullptr)
            : processor (std::move (activation), std::move (checker)),
              editor (dynamic_cast<proref::Editor*> (processor.createEditorAndMakeActive()))
        {
            CHECK (editor != nullptr);
        }

        ~Window()   { editor.reset(); }

        juce::Component* get (const juce::String& id) const     { return editor != nullptr ? find (*editor, id) : nullptr; }
        juce::Component* content() const                       { return editor->getChildComponent (0); }

        proref::ui::UpdateNotice* notice() const
        {
            return dynamic_cast<proref::ui::UpdateNotice*> (get (proref::Editor::updateNoticeId));
        }

        bool noticeShowing() const          { return notice() != nullptr && notice()->isVisible(); }
        juce::Button* download() const      { return dynamic_cast<juce::Button*> (get (proref::ui::UpdateNotice::downloadButtonId)); }
        juce::Button* dismiss() const       { return dynamic_cast<juce::Button*> (get (proref::ui::UpdateNotice::dismissButtonId)); }

        void click (juce::Button* button)
        {
            CHECK (button != nullptr);

            if (button != nullptr)
                button->triggerClick();

            pump (20);
        }

        /** The settings menu's "Check for updates": whether it is there, and ticked. */
        std::pair<bool, bool> checkForUpdatesItem()
        {
            const auto menu = editor->createSettingsMenu();

            for (juce::PopupMenu::MenuItemIterator it (menu); it.next();)
                if (it.getItem().itemID == proref::Editor::checkForUpdatesMenuItemId)
                    return { true, it.getItem().isTicked };

            return { false, false };
        }

        proref::Processor processor;
        std::unique_ptr<proref::Editor> editor;
    };

    /** The window's controls, everything a user can press or turn (in the content's coordinates). */
    std::vector<juce::Component*> controlsOf (Window& w)
    {
        std::vector<juce::Component*> found;

        for (const auto* id : { "settings" })
            if (auto* c = w.get (id))
                found.push_back (c);

        return found;
    }

    juce::Rectangle<int> inContent (Window& w, juce::Component& c)
    {
        return w.content()->getLocalArea (&c, c.getLocalBounds());
    }
}

//==============================================================================
PROREF_TEST (updateNoticeShowsInEveryWindowAndDismissesInAll)
{
    World world;
    world.fetcher->hold();
    world.fetcher->push (storeReply ("2.0.0"));
    const auto checker = world.makeChecker();

    Window a (checker), b (checker), c (checker);

    CHECK (a.notice() != nullptr);
    CHECK (! a.noticeShowing() && ! b.noticeShowing());     // nothing to tell yet

    CHECK (pumpUntil ([&] { return world.fetcher->waiting.load(); }));
    CHECK (world.fetcher->numRequests() == 1);              // three windows, one request
    world.fetcher->release();

    CHECK (pumpUntil ([&] { return a.noticeShowing() && b.noticeShowing() && c.noticeShowing(); }));
    CHECK (a.notice()->getText() == juce::String::fromUTF8 ("ProRef 2.0.0 is available"));
    CHECK (a.notice()->getShownText() == a.notice()->getText());
    CHECK (a.download() != nullptr && a.download()->isVisible());

    // A window opened later shows it at once, without asking.
    {
        Window d (checker);
        CHECK (d.noticeShowing());
        settle();
        CHECK (world.fetcher->numRequests() == 1);
    }

    // Download opens this platform's link in the browser, and leaves the notice where it is.
    a.click (a.download());
    CHECK (world.opened->size() == 1 && world.opened->front() == "https://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe");
    CHECK (a.noticeShowing());

    // Dismissed in one window: gone from all of them.
    b.click (b.dismiss());
    CHECK (! a.noticeShowing() && ! b.noticeShowing() && ! c.noticeShowing());
    CHECK (world.stored ("updateDismissed") == "2.0.0");

    // And from a window opened afterwards, in this process or another.
    Window e (world.makeChecker());
    settle();
    CHECK (! e.noticeShowing());
}

PROREF_TEST (updateNoticeTextAndDownloadFollowTheReply)
{
    // The store's own message, and no safe link: no Download button.
    World world;
    world.fetcher->push (storeReply ("2.1.0", "http://downloads.anymeansaudio.com/x.exe", "", "ftp://anymeansaudio.com/",
                                     juce::String::fromUTF8 ("ProRef 2.1 is out \xe2\x80\x94 new zones")));
    const auto checker = world.makeChecker();
    Window w (checker);

    CHECK (pumpUntil ([&] { return w.noticeShowing(); }));
    CHECK (w.notice()->getText() == juce::String::fromUTF8 ("ProRef 2.1 is out \xe2\x80\x94 new zones"));
    CHECK (w.download() != nullptr && ! w.download()->isVisible());
    CHECK (w.dismiss()->isVisible());
    CHECK (! checker->openLink());
    CHECK (world.opened->empty());

    // A long one is cut short to fit, the whole of it in the tooltip and the title.
    World longWorld;
    const auto longText = juce::String::repeatedString ("A very long announcement from the store ", 4).trim();
    longWorld.fetcher->push (storeReply ("12.345.6789", "https://downloads.anymeansaudio.com/x.exe", "", "", longText,
                                         juce::String::repeatedString ("Product", 6)));
    Window l (longWorld.makeChecker());

    CHECK (pumpUntil ([&] { return l.noticeShowing(); }));
    auto* n = l.notice();
    CHECK (n->getShownText() != n->getText());
    CHECK (n->getShownText().endsWith (juce::String::fromUTF8 ("\xe2\x80\xa6")));
    CHECK (n->getTooltip() == n->getText());
    CHECK (n->getTitle() == n->getText());
    CHECK (n->getWidth() <= 420);

    // Without a message, a long name gives way: the version is always seen.
    World longName;
    longName.fetcher->push (storeReply ("12.345.6789", "https://downloads.anymeansaudio.com/x.exe", "", "", "null",
                                        juce::String::fromUTF8 ("ProRef Professional Mastering Edition")));
    Window ln (longName.makeChecker());

    CHECK (pumpUntil ([&] { return ln.noticeShowing(); }));
    auto* named = ln.notice();
    CHECK (named->getText() == juce::String::fromUTF8 ("ProRef Professional Mastering Edition 12.345.6789 is available"));
    CHECK (named->getShownText() != named->getText());
    CHECK (named->getShownText().startsWith (juce::String::fromUTF8 ("ProRef P")));
    CHECK (named->getShownText().endsWith (juce::String::fromUTF8 ("\xe2\x80\xa6 12.345.6789 is available")));
    CHECK (named->getTooltip() == named->getText());

    // At 75 % the window is smaller, the notice's layout is the same: the same text is shown.
    ln.editor->setSize (juce::roundToInt (proref::Editor::baseWidth * 0.75f), juce::roundToInt (proref::Editor::baseHeight * 0.75f));
    pump (10);
    CHECK (named->getShownText().endsWith ("12.345.6789 is available"));
}

PROREF_TEST (updateDownloadIsThisPlatformsInstallerOrNothing)
{
    // A build of the version the live store names, told of 0.2.0 in the store's own bytes.
    const auto buildOf = [] (World& world, Platform platform)
    {
        auto o = world.options (platform);
        o.currentVersion = liveStoreVersion;
        return world.makeChecker (o);
    };

    // With its installers: DOWNLOAD, opening this platform's.
    for (const auto& [platform, installer] : { std::pair (Platform::windows, liveWindowsInstaller),
                                               std::pair (Platform::macOS, liveMacInstaller) })
    {
        World world;
        world.fetcher->push (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller));
        Window w (buildOf (world, platform));

        CHECK (pumpUntil ([&] { return w.noticeShowing(); }));
        CHECK (w.notice()->getText() == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
        CHECK (w.notice()->getShownText() == w.notice()->getText());
        CHECK (w.download() != nullptr && w.download()->isVisible());

        w.click (w.download());
        CHECK (world.opened->size() == 1 && world.opened->front() == juce::String (installer).unquoted());
    }

    // No installer for this platform: null (the store's reply today), refused, or on GitHub. The
    // notice, with no DOWNLOAD; the product page the store also sends is not opened in its place.
    struct Case { const char* windows; const char* mac; };

    for (const auto& c : { Case { "null", "null" },
                           Case { "\"http://downloads.anymeansaudio.com/ProRef-0.2.0-Windows.exe\"", "\"javascript:alert(1)\"" },
                           Case { "\"https://evil.example.com/ProRef-0.2.0-Windows.exe\"", "\"https://anymeansaudio.com.evil.com/ProRef.pkg\"" },
                           Case { "\"https://github.com/anymeansai/ProRef-plug-in/releases/download/v0.2.0/ProRef-0.2.0-Windows.exe\"",
                                  "\"https://github.com/anymeansai/ProRef-plug-in/releases/download/v0.2.0/ProRef-0.2.0-macOS.pkg\"" } })
    {
        for (const auto platform : { Platform::windows, Platform::macOS })
        {
            World world;
            world.fetcher->push (liveProRefReply ("\"0.2.0\"", c.windows, c.mac));
            const auto checker = buildOf (world, platform);
            Window w (checker);

            CHECK (pumpUntil ([&] { return w.noticeShowing(); }));
            CHECK (w.notice()->getText() == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
            CHECK_MSG (w.download() != nullptr && ! w.download()->isVisible(), c.windows << " " << c.mac);
            CHECK (w.dismiss()->isVisible());

            // Even pressed (it cannot be, hidden), and asked directly: nothing is opened.
            w.click (w.download());
            CHECK (! checker->openLink());
            CHECK (world.opened->empty());
        }
    }

    // A settings file from an earlier build that kept the product page ("updateNotesUrl") beside a
    // release with no installer: no DOWNLOAD, nothing opened.
    World old;
    {
        juce::PropertiesFile file (old.settingsFile(), proref::settings::fileOptions());
        file.setValue ("updateVersion", "0.2.0");
        file.setValue ("updateProduct", juce::String::fromUTF8 ("ProRef"));
        file.setValue ("updateDownloadUrl", "");
        file.setValue ("updateNotesUrl", "https://anymeansaudio.com/creme");
        file.setValue ("updateLastCheck", juce::String (old.clock->load()));
        CHECK (file.save());
    }

    const auto checker = buildOf (old, Platform::windows);
    Window w (checker);
    CHECK (w.noticeShowing());
    CHECK (w.download() != nullptr && ! w.download()->isVisible());
    w.click (w.download());
    CHECK (! checker->openLink());
    CHECK (old.opened->empty());
    settle();
    CHECK (old.fetcher->numRequests() == 0);        // checked today already: nothing asked
}

PROREF_TEST (updateNoticeHidesUnderTheLicencePanels)
{
    World world;
    world.fetcher->push (storeReply ("2.0.0"));
    const auto checker = world.makeChecker();
    Window w (checker);
    CHECK (pumpUntil ([&] { return w.noticeShowing(); }));

    // Locked (waiting for a licence key): under the key panel. Activated: the confirmation that
    // deactivates covers it too.
    ScratchFolder scratch;
    const auto transport = std::make_shared<activationtest::FakeTransport>();
    const auto activation = std::make_shared<proref::licensing::Activation> (activationtest::testOptions (transport, scratch.file()));

    {
        Window locked (checker, activation);
        CHECK (locked.get (proref::Editor::activationPanelId)->isVisible());
        CHECK (checker->getNotice().has_value());
        CHECK (! locked.noticeShowing());
    }

    const auto key = activationtest::makeKey (3);
    activationtest::ActivationStore (scratch.file()).save (activationtest::makeStoredLicence (key, activationtest::testMachineId()));
    activation->refresh();
    CHECK (activation->isActivated());

    Window activated (checker, activation);
    CHECK (activated.noticeShowing());
    activated.editor->chooseSettingsMenuItem (proref::Editor::deactivateMenuItemId);
    CHECK (activated.get (proref::Editor::deactivatePanelId)->isVisible());
    CHECK (! activated.noticeShowing());
    activated.click (dynamic_cast<juce::Button*> (activated.get (proref::ui::DeactivatePanel::cancelButtonId)));
    CHECK (activated.noticeShowing());
}

PROREF_TEST (updateNoticeCoversNoControlAtAnySize)
{
    for (const auto& [message, link] : { std::pair (juce::String ("null"), juce::String ("https://downloads.anymeansaudio.com/w.exe")),
                                         std::pair (juce::String::repeatedString ("Long text ", 30), juce::String ("https://downloads.anymeansaudio.com/w.exe")),
                                         std::pair (juce::String ("Short"), juce::String()) })
    {
        World world;
        world.fetcher->push (storeReply ("2.0.0", link, "", "", message));
        Window w (world.makeChecker());
        CHECK (pumpUntil ([&] { return w.noticeShowing(); }));

        for (const auto scale : { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f })
        {
            w.editor->setSize (juce::roundToInt (proref::Editor::baseWidth * scale), juce::roundToInt (proref::Editor::baseHeight * scale));
            pump (10);

            auto* notice = w.notice();
            const auto area = inContent (w, *notice);

            // Inside the window, with a margin, and in the free strip at its foot.
            CHECK (w.content()->getLocalBounds().reduced (6).contains (area));
            CHECK (area.getY() >= proref::Editor::baseHeight - 48);

            for (auto* control : controlsOf (w))
                CHECK_MSG (! area.intersects (inContent (w, *control)),
                           "the notice covers " << control->getComponentID() << " at " << scale);

            // Clear of the window's resize corner (in the window's coordinates).
            for (auto* child : w.editor->getChildren())
                if (dynamic_cast<juce::ResizableCornerComponent*> (child) != nullptr)
                    CHECK_MSG (! w.editor->getLocalArea (notice, notice->getLocalBounds()).intersects (child->getBounds()),
                               "the resize corner at " << scale);

            // A click lands on the buttons themselves: nothing lies over them. (As in a host, the
            // window is visible; here it is not on the screen.)
            w.editor->setVisible (true);

            for (auto* button : { static_cast<juce::Component*> (w.download()), static_cast<juce::Component*> (w.dismiss()) })
            {
                if (! button->isVisible())
                    continue;

                const auto centre = w.editor->getLocalPoint (button, button->getLocalBounds().getCentre());
                auto* hit = w.editor->getComponentAt (centre);
                CHECK_MSG (hit == button, button->getComponentID() << " is not what is clicked at " << scale << ": "
                                          << (hit != nullptr ? typeid (*hit).name() + juce::String (" ") + hit->getComponentID() : juce::String ("nothing"))
                                          << " at " << centre.toString());
            }
        }
    }
}

PROREF_TEST (updateNoticeIsReachableByKeyboardAndScreenReader)
{
    World world;
    world.fetcher->push (storeReply ("2.0.0"));
    const auto checker = world.makeChecker();
    Window w (checker);
    CHECK (pumpUntil ([&] { return w.noticeShowing(); }));

    auto* notice = w.notice();
    auto* download = w.download();
    auto* dismiss = w.dismiss();

    // In the Tab order of the window, after the controls.
    const auto traverser = w.content()->createKeyboardFocusTraverser();
    const auto order = traverser->getAllComponents (w.content());
    const auto at = [&order] (juce::Component* c) { return std::find (order.begin(), order.end(), c) - order.begin(); };

    CHECK (std::find (order.begin(), order.end(), download) != order.end());
    CHECK (std::find (order.begin(), order.end(), dismiss) != order.end());
    CHECK (at (download) < at (dismiss));
    CHECK (at (w.get ("settings")) < at (download));
    CHECK (download->getWantsKeyboardFocus() && dismiss->getWantsKeyboardFocus());

    // A screen reader is given the text, and two buttons with names. (The window is not on screen
    // here, so the handlers are made as the screen reader would have them made.)
    const auto handlerFor = [] (juce::Component& c) { return c.createAccessibilityHandler(); };
    const auto noticeHandler = handlerFor (*notice);
    const auto downloadHandler = handlerFor (*download);
    const auto dismissHandler = handlerFor (*dismiss);

    CHECK (noticeHandler->getRole() == juce::AccessibilityRole::group);
    CHECK (noticeHandler->getTitle() == juce::String::fromUTF8 ("ProRef 2.0.0 is available"));
    CHECK (downloadHandler->getRole() == juce::AccessibilityRole::button);
    CHECK (dismissHandler->getRole() == juce::AccessibilityRole::button);
    CHECK (downloadHandler->getTitle() == "Download");
    CHECK (dismissHandler->getTitle() == "Dismiss");
    CHECK (downloadHandler->getHelp().isNotEmpty() && dismissHandler->getHelp().isNotEmpty());

    // Pressing them as a screen reader (or Return on the focused button) does: Download, then Dismiss.
    CHECK (downloadHandler->getActions().contains (juce::AccessibilityActionType::press));
    downloadHandler->getActions().invoke (juce::AccessibilityActionType::press);
    pump (20);
    CHECK (world.opened->size() == 1);
    CHECK (w.noticeShowing());

    CHECK (static_cast<juce::Component*> (download)->keyPressed (juce::KeyPress (juce::KeyPress::returnKey)));
    pump (20);
    CHECK (world.opened->size() == 2);

    dismissHandler->getActions().invoke (juce::AccessibilityActionType::press);
    pump (20);
    CHECK (! w.noticeShowing());

    // Hidden, it is out of the Tab order.
    const auto after = traverser->getAllComponents (w.content());
    CHECK (std::find (after.begin(), after.end(), download) == after.end());
}

PROREF_TEST (updateSettingsMenuTurnsTheCheckOffAndOn)
{
    World world;
    world.fetcher->push (storeReply ("2.0.0"));
    const auto checker = world.makeChecker();
    Window a (checker), b (checker);
    CHECK (pumpUntil ([&] { return a.noticeShowing() && b.noticeShowing(); }));

    CHECK (a.checkForUpdatesItem() == std::pair (true, true));

    a.editor->chooseSettingsMenuItem (proref::Editor::checkForUpdatesMenuItemId);
    CHECK (! checker->isEnabled());
    CHECK (a.checkForUpdatesItem() == std::pair (true, false));
    CHECK (b.checkForUpdatesItem() == std::pair (true, false));
    CHECK (! a.noticeShowing() && ! b.noticeShowing());
    CHECK (world.stored ("checkForUpdates") == "0");

    // Off, nothing is sent, whatever the day.
    world.advance (2 * dayMs);
    world.fetcher->push (storeReply ("3.0.0"));
    Window c (world.makeChecker());
    CHECK (c.checkForUpdatesItem() == std::pair (true, false));
    settle();
    CHECK (world.fetcher->numRequests() == 1);

    // On again: the notice it knew of comes back, and a check that is due goes out.
    b.editor->chooseSettingsMenuItem (proref::Editor::checkForUpdatesMenuItemId);
    CHECK (checker->isEnabled());
    CHECK (a.noticeShowing() && b.noticeShowing());
    CHECK (pumpUntil ([&] { return world.fetcher->numRequests() == 2 && ! checker->isChecking(); }));
    CHECK (pumpUntil ([&] { return a.notice()->getText().contains ("3.0.0"); }));

    // A window without an update check (the tests', the snapshot tool's) has neither the item nor a notice.
    Window none (nullptr);
    CHECK (none.checkForUpdatesItem().first == false);
    CHECK (none.notice() == nullptr);
}

PROREF_TEST (updateClosingWindowsAndUnloadingMidRequestIsSafe)
{
    World world;
    world.fetcher->hold();
    world.fetcher->push (storeReply ("2.0.0"));
    auto checker = world.makeChecker();

    // Windows closed while the request is out: the reply is kept for the next one.
    {
        Window a (checker), b (checker);
        CHECK (pumpUntil ([&] { return world.fetcher->waiting.load(); }));
    }

    world.fetcher->release();
    CHECK (pumpUntil ([&] { return ! checker->isChecking(); }));

    {
        Window again (checker);
        CHECK (again.noticeShowing());
    }

    // The plug-in unloaded while a request is out (window still open as the instance goes): the
    // request is stopped, the thread joined, nothing is left to call back.
    World unload;
    unload.fetcher->hold();
    auto shared = unload.makeChecker();

    {
        auto instance = std::make_unique<Window> (shared);
        CHECK (pumpUntil ([&] { return unload.fetcher->waiting.load(); }));
        shared.reset();             // only the instance holds it now
        instance.reset();           // window, then processor, then the check
    }

    CHECK (unload.fetcher->cancels.load() == 1);
    pump (50);
}
