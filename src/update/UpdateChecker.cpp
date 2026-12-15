#include "UpdateChecker.h"

#include "SettingsFile.h"
#include "Version.h"
#include "licensing/LicenseConfig.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <mutex>

namespace proref::update
{

//==============================================================================
/** One request, on a thread of its own: the GET, and the reply read. */
class UpdateChecker::Request final : public juce::Thread
{
public:
    Request (UpdateChecker& ownerToUse, juce::String urlToGet)
        : juce::Thread ("ProRef update check"), owner (ownerToUse), url (std::move (urlToGet))
    {
    }

    void run() override
    {
        const auto answer = interpretVersionReply (owner.options.fetcher->get (url, owner.options.timeoutMs),
                                                   owner.options.platform);

        {
            const juce::ScopedLock sl (owner.answerLock);
            owner.pendingAnswer = answer;
        }

        owner.triggerAsyncUpdate();
    }

private:
    UpdateChecker& owner;
    const juce::String url;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Request)
};

//==============================================================================
UpdateChecker::Options UpdateChecker::defaultOptions()
{
    Options o;
    o.fetcher = makeHttpFetcher();
    o.settingsFile = settings::file();
    o.settingsLockName = settings::lockName;
    o.serverBaseUrl = licensing::config::serverBaseUrl;
    o.productId = licensing::config::productId;
    o.productName = juce::String::fromUTF8 ("ProRef");
    o.currentVersion = PROREF_VERSION_STRING;
    o.platform = thisPlatform();
    // pluginval loads the plug-in to test it: it is not a user, and its runs must not reach the network.
    o.hostIsPluginval = juce::PluginHostType().isPluginval();
    return o;
}

std::shared_ptr<UpdateChecker> UpdateChecker::getShared()
{
    static std::mutex mutex;
    static std::weak_ptr<UpdateChecker> shared;

    const std::lock_guard<std::mutex> guard (mutex);

    if (auto existing = shared.lock())
        return existing;

    auto made = std::make_shared<UpdateChecker> (defaultOptions());
    shared = made;
    return made;
}

UpdateChecker::UpdateChecker (Options optionsToUse)
    : options (std::move (optionsToUse))
{
    jassert (options.fetcher != nullptr);

    // Nothing is read yet: making a plug-in instance does no work for this at all. The settings file
    // is first read when an editor opens.
}

UpdateChecker::~UpdateChecker()
{
    stopTimer();

    if (request != nullptr)
    {
        // A request that is out returns at once; then the thread has nothing left to do.
        if (request->isThreadRunning())
            options.fetcher->cancel();

        request->stopThread (options.timeoutMs + 5000);
    }

    cancelPendingUpdate();
}

//==============================================================================
juce::int64 UpdateChecker::now() const
{
    return options.clock != nullptr ? options.clock() : juce::Time::currentTimeMillis();
}

UpdateSettings& UpdateChecker::getSettings()
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (settings == nullptr)
        settings = std::make_unique<UpdateSettings> (options.settingsFile, options.settingsLockName);

    return *settings;
}

void UpdateChecker::reload()
{
    state = getSettings().read();
    updateNotice();
}

void UpdateChecker::updateNotice()
{
    std::optional<Notice> shown;
    const auto& release = state.release;

    if (state.enabled
        && isNewer (release.version, options.currentVersion)
        && ! (state.dismissed.isNotEmpty() && isSameRelease (release.version, state.dismissed)))
    {
        Notice n;
        n.version = release.version;
        n.product = release.product.isNotEmpty() ? release.product : options.productName;
        n.message = release.message;
        n.text = n.message.isNotEmpty() ? n.message : n.product + " " + n.version + " is available";
        n.link = release.downloadUrl;     // this platform's installer, or none: no Download button
        shown = n;
    }

    if (shown != notice)
    {
        notice = shown;
        editors.call ([] (Listener& l) { l.updateNoticeChanged(); });
    }
}

//==============================================================================
void UpdateChecker::addEditor (Listener* editor)
{
    JUCE_ASSERT_MESSAGE_THREAD

    editors.add (editor);
    reload();
    scheduleCheck();
}

void UpdateChecker::removeEditor (Listener* editor)
{
    JUCE_ASSERT_MESSAGE_THREAD

    editors.remove (editor);

    if (editors.isEmpty())
        stopTimer();
}

void UpdateChecker::scheduleCheck()
{
    // Shortly after a window has opened, not while it is being made: nothing here holds it up.
    if (state.enabled && ! options.hostIsPluginval && ! requestOut && ! editors.isEmpty()
        && UpdateSettings::isDue (state.lastCheckMs, now(), options.intervalMs))
        startTimer (juce::jmax (1, options.delayMs));
}

void UpdateChecker::timerCallback()
{
    stopTimer();
    checkIfDue();
}

void UpdateChecker::checkIfDue()
{
    if (! state.enabled || options.hostIsPluginval || requestOut || editors.isEmpty())
        return;

    // Claimed in the file, so that no other window or process asks again today.
    if (! getSettings().claimCheckIfDue (now(), options.intervalMs))
    {
        reload();       // someone else has checked (or turned checking off): show what they found
        return;
    }

    reload();

    if (request != nullptr)
        request->stopThread (options.timeoutMs + 5000);     // finished: its answer has been taken

    request = std::make_unique<Request> (*this, versionRequestUrl (options.serverBaseUrl, options.productId));
    requestOut = request->startThread (juce::Thread::Priority::low);    // no thread to be had: no check today
}

void UpdateChecker::handleAsyncUpdate()
{
    std::optional<Answer> answer;

    {
        const juce::ScopedLock sl (answerLock);
        answer.swap (pendingAnswer);
    }

    if (! answer.has_value())
        return;

    requestOut = false;
    answered (*answer);
}

void UpdateChecker::answered (const Answer& answer)
{
    // Turned off while the request was out: it is forgotten.
    if (! state.enabled || answer.kind == Answer::Kind::failed)
        return;

    getSettings().setRelease (answer.kind == Answer::Kind::release ? answer.release : Release {});
    reload();
}

//==============================================================================
void UpdateChecker::dismiss()
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (! notice.has_value())
        return;

    const auto version = notice->version;

    getSettings().setDismissed (version);
    reload();

    // Kept here even if the file did not take it (another process wrote over it, say).
    if (notice.has_value() && isSameRelease (notice->version, version))
    {
        state.dismissed = version;
        updateNotice();
    }
}

bool UpdateChecker::openLink()
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (! notice.has_value() || ! isSafeUrl (notice->link))
        return false;

    if (options.openLink != nullptr)
        return options.openLink (notice->link);

    // The link exactly as checked, in the user's browser (not through juce::URL, which would take it
    // apart and put it back together).
    return juce::Process::openDocument (notice->link, {});
}

void UpdateChecker::setEnabled (bool shouldBeEnabled)
{
    JUCE_ASSERT_MESSAGE_THREAD

    getSettings().setEnabled (shouldBeEnabled);
    reload();

    if (state.enabled != shouldBeEnabled)
    {
        state.enabled = shouldBeEnabled;    // the file could not take it: it holds for this session
        updateNotice();
    }

    if (state.enabled)
        scheduleCheck();
    else
        stopTimer();
}

} // namespace proref::update
