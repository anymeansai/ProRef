// The real editor and processor, driven as a user and a host would drive them, with the store
// replaced by a fake transport: typing and pasting a key, Activate, the replies, every open window
// following, deactivating from the settings menu, and windows or plug-ins going away mid-request.

#include "Support.h"

#include "Parameters.h"
#include "PluginProcessor.h"
#include "ui/ActivationPanel.h"
#include "ui/Editor.h"

using namespace activationtest;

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

    /** A plug-in instance with its window open. */
    struct Instance
    {
        explicit Instance (std::shared_ptr<Activation> activation)
            : processor (std::move (activation)),
              editor (dynamic_cast<proref::Editor*> (processor.createEditorAndMakeActive()))
        {
            CHECK (editor != nullptr);
        }

        ~Instance()
        {
            closeWindow();
        }

        void closeWindow()      { editor.reset(); }

        juce::Component* get (const juce::String& id) const     { return editor != nullptr ? find (*editor, id) : nullptr; }

        juce::Component* content() const    { return editor != nullptr ? editor->getChildComponent (0) : nullptr; }
        juce::Component* panel() const      { return get (proref::Editor::activationPanelId); }
        juce::Component* confirm() const    { return get (proref::Editor::deactivatePanelId); }
        juce::TextEditor* field() const     { return dynamic_cast<juce::TextEditor*> (get (proref::ui::ActivationPanel::keyFieldId)); }
        juce::Button* button (const char* id) const     { return dynamic_cast<juce::Button*> (get (id)); }

        bool panelShowing() const           { return panel() != nullptr && panel()->isVisible(); }
        bool confirmShowing() const         { return confirm() != nullptr && confirm()->isVisible(); }

        juce::String status() const
        {
            if (auto* p = dynamic_cast<proref::ui::ActivationPanel*> (panel()))
                return p->getStatus();

            return {};
        }

        bool menuOffersDeactivate()
        {
            const auto menu = editor->createSettingsMenu();

            for (juce::PopupMenu::MenuItemIterator it (menu); it.next();)
                if (it.getItem().itemID == proref::Editor::deactivateMenuItemId)
                    return it.getItem().isEnabled;

            return false;
        }

        /** Types into the key field, one key press at a time, as the keyboard does. */
        void type (const juce::String& text)
        {
            field()->grabKeyboardFocus();

            for (auto c : text)
                field()->keyPressed (juce::KeyPress (static_cast<int> (c), juce::ModifierKeys(), c));

            pump (20);
        }

        void press (int keyCode)
        {
            field()->keyPressed (juce::KeyPress (keyCode));
            pump (20);
        }

        /** Pastes, as the clipboard does: the whole text at the caret at once. */
        void paste (const juce::String& text)
        {
            field()->insertTextAtCaret (text);
            pump (20);
        }

        void click (const char* id)
        {
            button (id)->triggerClick();
            pump (20);
        }

        proref::Processor processor;
        std::unique_ptr<proref::Editor> editor;
    };

    struct Setup
    {
        Setup()
            : transport (std::make_shared<FakeTransport>()),
              activation (std::make_shared<Activation> (testOptions (transport, scratch.file())))
        {
        }

        ScratchFolder scratch;
        std::shared_ptr<FakeTransport> transport;
        std::shared_ptr<Activation> activation;
    };

    const char* const activateId = proref::ui::ActivationPanel::activateButtonId;
    const char* const deactivateId = proref::ui::DeactivatePanel::deactivateButtonId;
    const char* const cancelId = proref::ui::DeactivatePanel::cancelButtonId;
}

PROREF_TEST (editorLockedShowsTheKeyPanel)
{
    Setup s;
    Instance i (s.activation);

    CHECK (i.panelShowing());
    CHECK (! i.confirmShowing());

    // The controls are covered and cannot be reached; the header keeps the settings.
    CHECK (! i.get ("controls")->isEnabled());
    CHECK (i.get ("settings")->isVisible());
    CHECK (! i.menuOffersDeactivate());

    // The keys that switch what is heard do nothing either.
    CHECK (! i.content()->keyPressed (juce::KeyPress ('b', juce::ModifierKeys(), 'b')));
    CHECK (i.processor.getState().getRawParameterValue (proref::params::id::listenB)->load() < 0.5f);

    // For a screen reader: the panel, the field, the button and what is said have names.
    CHECK (i.panel()->getTitle() == "Activate ProRef");
    CHECK (i.field()->getTitle() == "Licence key");
    CHECK (i.button (activateId)->getTitle() == "Activate");
    {
        auto handler = dynamic_cast<proref::ui::ActivationPanel*> (i.panel())->createAccessibilityHandler();
        CHECK (handler != nullptr && handler->getRole() == juce::AccessibilityRole::group);
        CHECK (handler != nullptr && handler->getTitle() == i.panel()->getTitle());
    }

    // What the panel says is readable text, the status included.
    i.click (activateId);
    auto spoken = 0;

    for (auto* child : i.panel()->getChildren())
    {
        if (auto* text = dynamic_cast<proref::ui::PanelText*> (child))
        {
            auto handler = text->createAccessibilityHandler();
            CHECK (handler->getRole() == juce::AccessibilityRole::staticText);
            CHECK (handler->getTitle() == text->getText());

            if (text->getText() == "Type or paste your licence key first."
                || text->getText().startsWith ("Activating sends your key")
                || text->getText().contains ("support@anymeansaudio.com"))
                ++spoken;
        }
    }

    CHECK (spoken == 3);
    CHECK (i.field()->getExplicitFocusOrder() == 1);

    // Escape does not take it away.
    i.press (juce::KeyPress::escapeKey);
    CHECK (i.panelShowing());
}

PROREF_TEST (editorKeyFieldFormatsAsTypedOrPasted)
{
    Setup s;
    Instance i (s.activation);
    const auto key = makeKey (60);
    const auto grouped = formatKey (key);

    // Typed: upper case, with the dashes put in.
    i.type (key.substring (0, 5).toLowerCase());
    CHECK (i.field()->getText() == key.substring (0, 5));
    i.type (key.substring (5, 6).toLowerCase());
    CHECK (i.field()->getText() == key.substring (0, 5) + "-" + key.substring (5, 6));

    // Backspace just after a dash takes the dash and the character before it.
    i.field()->setCaretPosition (6);
    i.press (juce::KeyPress::backspaceKey);
    CHECK (i.field()->getText() == key.substring (0, 4) + key.substring (5, 6));
    CHECK (i.field()->getCaretPosition() == 4);

    // Look-alikes are shown as what they are read as.
    i.field()->clear();
    i.type ("oil");
    CHECK (i.field()->getText() == "011");

    // Pasted with spaces, lower case, a line break: the key, grouped. Too long: cut to 20.
    for (const auto& pasted : { " " + grouped.toLowerCase().replace ("-", " ") + " \n", key, grouped, key + "XYZ" })
    {
        i.field()->clear();
        i.paste (pasted);
        CHECK_MSG (i.field()->getText() == grouped, pasted << " -> " << i.field()->getText());
    }

    // A whole line of the purchase email pasted: the key in it, the caret at its end.
    i.field()->clear();
    i.paste ("Your licence key: " + grouped + " (keep this email)");
    CHECK_MSG (i.field()->getText() == grouped, i.field()->getText());
    CHECK (i.field()->getCaretPosition() == grouped.length());

    // Pasted into the middle: the caret stays after what was pasted.
    i.field()->clear();
    i.paste (key.substring (0, 3) + key.substring (8));
    i.field()->setCaretPosition (3);
    i.paste (key.substring (3, 8));
    CHECK (i.field()->getText() == grouped);
    CHECK (i.field()->getCaretPosition() == 9);   // after the 8th character and one dash

    // A whole key pasted over another whole key (the one the store has just turned down, say),
    // wherever the caret is: the pasted key takes its place, rather than the old one being kept
    // because it comes first.
    const auto other = formatKey (makeKey (67));

    for (const auto caret : { grouped.length(), 0, 7 })
    {
        i.field()->clear();
        i.paste (key);
        i.field()->setCaretPosition (caret);
        i.paste (other.toLowerCase().replace ("-", " "));
        CHECK_MSG (i.field()->getText() == other, caret << ": " << i.field()->getText());
        CHECK (i.field()->getCaretPosition() == other.length());
    }

    // And a line of the purchase email pasted over a key with a typo.
    i.field()->clear();
    i.paste (key.substring (0, 19) + (key.endsWith ("0") ? "1" : "0"));
    i.paste ("Your licence key: " + other + "\n");
    CHECK_MSG (i.field()->getText() == other, i.field()->getText());
}

PROREF_TEST (editorActivatesAndEveryWindowFollows)
{
    Setup s;
    Instance a (s.activation);
    Instance b (s.activation);      // another instance in the same process, its window open too
    const auto key = makeKey (61);

    CHECK (a.processor.isLocked() && b.processor.isLocked());

    s.transport->hold();
    s.transport->push (activatedReply (key, testMachineId()));

    a.paste (formatKey (key).toLowerCase());
    a.click (activateId);

    // Checking: said so, the button shows it and cannot be pressed twice; Return does nothing more.
    CHECK (pumpUntil ([&s] { return s.transport->waiting.load(); }));
    CHECK (a.status() == juce::String::fromUTF8 ("Checking your key\xe2\x80\xa6"));
    CHECK (! a.button (activateId)->isEnabled());
    CHECK (a.field()->isReadOnly());
    CHECK (dynamic_cast<proref::ui::ActivationPanel*> (a.panel())->isChecking());

    a.click (activateId);
    a.press (juce::KeyPress::returnKey);
    dynamic_cast<proref::ui::ActivationPanel*> (a.panel())->submit();
    pump (50);
    CHECK (s.transport->numRequests() == 1);
    CHECK (a.processor.isLocked());

    s.transport->release();
    CHECK (pumpUntil ([&a] { return ! a.panelShowing(); }));

    // Both windows have closed their panels, and both instances process.
    CHECK (! b.panelShowing());
    CHECK (! a.processor.isLocked() && ! b.processor.isLocked());
    CHECK (a.get ("controls")->isEnabled() && b.get ("controls")->isEnabled());
    CHECK (a.menuOffersDeactivate() && b.menuOffersDeactivate());

    // A window opened later does not show the panel at all.
    Instance c (s.activation);
    CHECK (! c.panelShowing());
    CHECK (s.transport->numRequests() == 1);
}

PROREF_TEST (editorShowsEveryFailureAndAllowsRetry)
{
    Setup s;
    Instance i (s.activation);
    const auto key = makeKey (62);

    // Nothing typed.
    i.click (activateId);
    CHECK (i.status() == "Type or paste your licence key first.");

    // A typo: caught here, nothing sent.
    i.paste (key.substring (0, 19) + (key.endsWith ("Z") ? "Y" : "Z"));
    i.click (activateId);
    CHECK (i.status() == invalidKeyText());
    CHECK (s.transport->numRequests() == 0);

    const std::pair<Reply, juce::String> failures[] =
    {
        { failureReply (403, "invalid_key", invalidKeyText()), invalidKeyText() },
        { failureReply (403, "unknown_key", unknownKeyText()), unknownKeyText() },
        { failureReply (403, "wrong_product", wrongProductText()), wrongProductText() },
        { failureReply (409, "activation_limit", limitTextOneMachine()), limitTextOneMachine() },
        { failureReply (409, "activation_limit", limitText()), limitText() },
        { failureReply (409, "activation_limit", limitTextWithoutAdvice()),
          limitTextWithoutAdvice() + " Deactivate it on the other computer, or contact support@anymeansaudio.com." },
        { failureReply (400, "bad_request", "Bad request"), messages::serverError (400) },
        { rawReply (500, "Internal Server Error"), messages::serverError (500) },
        { rawReply (404, "Not Found"), messages::serverError (404) },
        { rawReply (405, {}), messages::serverError (405) },
        { offlineReply(), messages::offline() },
        { rawReply (200, "<html>Sign in</html>"), messages::serverError (200) },
        { activatedReply (key, testMachineId(), false), messages::unverified() },
        { activatedReply (key, testMachineId(), true, TestKeyPair (0x66)), messages::unverified() },
    };

    i.field()->clear();
    i.paste (key);

    for (const auto& [reply, expected] : failures)
    {
        s.transport->push (reply);
        const auto before = s.transport->numRequests();
        i.click (activateId);
        CHECK (pumpUntil ([&] { return s.transport->numRequests() == before + 1
                                        && ! dynamic_cast<proref::ui::ActivationPanel*> (i.panel())->isChecking(); }));

        CHECK_MSG (i.status() == expected, reply.status << ": " << i.status());
        CHECK (i.panelShowing());
        CHECK (i.processor.isLocked());
        CHECK (i.button (activateId)->isEnabled());
        CHECK (! i.field()->isReadOnly());
        CHECK (i.field()->getText() == formatKey (key));    // kept, to correct or try again
    }

    // Never locked out.
    s.transport->push (activatedReply (key, testMachineId()));
    i.press (juce::KeyPress::returnKey);
    CHECK (pumpUntil ([&i] { return ! i.panelShowing(); }));
    CHECK (! i.processor.isLocked());
}

PROREF_TEST (editorDeactivatesFromTheMenu)
{
    Setup s;
    const auto key = makeKey (63);
    s.transport->push (activatedReply (key, testMachineId()));
    std::optional<Result> got;
    CHECK (! s.activation->activate (key, [&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));

    Instance i (s.activation);
    CHECK (! i.panelShowing());
    CHECK (i.menuOffersDeactivate());

    // The confirmation, over the controls; Cancel (or Escape) goes back.
    i.editor->chooseSettingsMenuItem (proref::Editor::deactivateMenuItemId);
    CHECK (i.confirmShowing());
    CHECK (! i.get ("controls")->isEnabled());
    CHECK (i.confirm()->getDescription().contains ("frees your licence key for another computer"));
    CHECK (i.confirm()->getDescription().contains ("locks"));

    i.click (cancelId);
    CHECK (! i.confirmShowing());
    CHECK (i.get ("controls")->isEnabled());

    i.editor->chooseSettingsMenuItem (proref::Editor::deactivateMenuItemId);
    i.content()->keyPressed (juce::KeyPress (juce::KeyPress::escapeKey));
    CHECK (! i.confirmShowing());

    // Refused, or offline: the reason is shown and it stays activated.
    auto* confirm = dynamic_cast<proref::ui::DeactivatePanel*> (i.confirm());

    for (const auto& [reply, expected] : { std::pair (offlineReply(), messages::offline()),
                                           std::pair (rawReply (500, "oops"), messages::serverError (500)),
                                           std::pair (failureReply (403, "invalid_key", invalidKeyText()), invalidKeyText()) })
    {
        i.editor->chooseSettingsMenuItem (proref::Editor::deactivateMenuItemId);
        s.transport->push (reply);
        const auto before = s.transport->numRequests();
        i.click (deactivateId);
        CHECK (pumpUntil ([&] { return s.transport->numRequests() == before + 1 && ! confirm->isDeactivating(); }));
        CHECK_MSG (confirm->getStatus() == expected, confirm->getStatus());
        CHECK (i.confirmShowing());
        CHECK (s.activation->isActivated());
        CHECK (! i.processor.isLocked());
        i.click (cancelId);
    }

    // While the request is out: the button shows it, nothing can be pressed twice, it cannot be cancelled.
    i.editor->chooseSettingsMenuItem (proref::Editor::deactivateMenuItemId);
    s.transport->hold();
    s.transport->push (deactivatedReply());
    const auto before = s.transport->numRequests();
    i.click (deactivateId);
    CHECK (pumpUntil ([&s] { return s.transport->waiting.load(); }));
    CHECK (confirm->isDeactivating());
    CHECK (! i.button (deactivateId)->isEnabled());
    CHECK (! i.button (cancelId)->isEnabled());
    i.content()->keyPressed (juce::KeyPress (juce::KeyPress::escapeKey));
    i.click (deactivateId);
    CHECK (i.confirmShowing());
    CHECK (! i.menuOffersDeactivate());       // greyed out while the request is out

    s.transport->release();
    CHECK (pumpUntil ([&i] { return i.panelShowing(); }));
    CHECK (s.transport->numRequests() == before + 1);
    CHECK (! i.confirmShowing());
    CHECK (i.processor.isLocked());
    CHECK (! s.activation->isActivated());
    CHECK (! i.menuOffersDeactivate());
    CHECK (ActivationStore (s.scratch.file()).load().license.isEmpty());

    // And the key can be entered again.
    s.transport->push (activatedReply (key, testMachineId()));
    i.paste (key);
    i.click (activateId);
    CHECK (pumpUntil ([&i] { return ! i.panelShowing(); }));
}

PROREF_TEST (editorSeesAnotherProcessesActivation)
{
    Setup s;
    Instance i (s.activation);
    CHECK (i.panelShowing());

    // Another host activates this computer: the panel showing here notices within a few seconds.
    auto otherTransport = std::make_shared<FakeTransport>();
    auto other = std::make_shared<Activation> (testOptions (otherTransport, s.scratch.file()));
    const auto key = makeKey (64);
    otherTransport->push (activatedReply (key, testMachineId()));
    std::optional<Result> got;
    CHECK (! other->activate (key, [&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));

    const auto started = juce::Time::getMillisecondCounter();
    CHECK (pumpUntil ([&i] { return ! i.panelShowing(); }, 4000));
    CHECK_LESS (juce::Time::getMillisecondCounter() - started, 3000u);
    CHECK (! i.processor.isLocked());

    // The other host deactivates: seen the next time a window opens.
    otherTransport->push (deactivatedReply());
    got.reset();
    CHECK (! other->deactivate ([&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (! i.processor.isLocked());

    i.closeWindow();
    Instance reopened (s.activation);
    CHECK (reopened.panelShowing());
    CHECK (i.processor.isLocked() && reopened.processor.isLocked());
    CHECK (s.transport->numRequests() == 0);
}

PROREF_TEST (editorClosedMidRequestIsSafe)
{
    Setup s;
    const auto key = makeKey (65);
    s.transport->hold();
    s.transport->push (activatedReply (key, testMachineId()));

    Instance i (s.activation);
    i.paste (key);
    i.click (activateId);
    CHECK (pumpUntil ([&s] { return s.transport->waiting.load(); }));

    // The window closes while the store is still answering: the reply is still kept.
    i.closeWindow();
    s.transport->release();
    CHECK (pumpUntil ([&i] { return ! i.processor.isLocked(); }));
    CHECK (s.activation->isActivated());
    CHECK (ActivationStore (s.scratch.file()).load().key == key);
}

PROREF_TEST (pluginUnloadedMidRequestIsSafe)
{
    ScratchFolder scratch;
    auto transport = std::make_shared<FakeTransport>();
    transport->hold();
    transport->push (activatedReply (makeKey (66), testMachineId()));

    {
        auto instance = std::make_unique<Instance> (std::make_shared<Activation> (testOptions (transport, scratch.file())));
        instance->paste (makeKey (66));
        instance->click (activateId);
        CHECK (pumpUntil ([&transport] { return transport->waiting.load(); }));

        // The host deletes the window and the plug-in: the request is stopped, the thread joined.
        const auto started = juce::Time::getMillisecondCounterHiRes();
        instance.reset();
        CHECK_LESS (juce::Time::getMillisecondCounterHiRes() - started, 2000.0);
    }

    CHECK (transport->cancels == 1);
    pump (100);
    CHECK (! scratch.file().exists());
}

PROREF_TEST (editorFollowsTheThemesAndSizes)
{
    Setup s;
    Instance i (s.activation);

    for (int theme = 0; theme < proref::numThemes; ++theme)
    {
        i.editor->applyTheme (static_cast<proref::ThemeId> (theme));

        for (const auto scale : { 0.75f, 1.0f, 1.25f, 1.5f, 2.0f })
        {
            i.editor->setSize (juce::roundToInt (proref::Editor::baseWidth * scale), juce::roundToInt (proref::Editor::baseHeight * scale));

            // The panel covers the controls exactly, with everything inside it.
            CHECK (i.panel()->getBounds() == i.get ("controls")->getBounds());

            for (auto* child : i.panel()->getChildren())
                CHECK_MSG (i.panel()->getLocalBounds().contains (child->getBounds()), child->getComponentID() << " " << child->getBounds().toString());

            // Rendered without trouble.
            const auto image = i.editor->createComponentSnapshot (i.editor->getLocalBounds(), true, 1.0f);
            CHECK (image.getWidth() == i.editor->getWidth());
        }
    }
}
