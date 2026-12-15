#pragma once

#include "Fetcher.h"
#include "UpdateSettings.h"

#include <juce_events/juce_events.h>

#include <functional>
#include <memory>
#include <optional>

namespace proref::update
{

/** Asks the store, at most once a day, whether a newer ProRef is out, and tells the open windows.

    One instance serves every plug-in instance in the process (getShared()); the plug-in gets it from
    createPluginFilter() only. The tests and the snapshot tool make their own, with a fake fetcher
    and a scratch settings file, and a plug-in made without one (Processor's default) never asks.

    How it goes: an editor that opens adds itself (addEditor). A little later (Options::delayMs), if
    an editor is still open, checking is on, the host is not pluginval and the last check was a day
    or more ago (or is in the future: the clock was put back), the time is noted in the settings
    file, so that no other window or process asks again today, and one GET goes out on this object's
    own thread, with a 5 s limit. Only one is ever out. The reply comes back on the message thread:
    a release is kept in the settings file, "none" clears it, and anything else (offline, a bad
    reply) changes nothing. Every editor then shows the notice, if there is one: a release newer than
    this build that has not been dismissed. Dismissing it hides it in every window, for good (for
    that version). Between checks the release kept in the file is shown, without asking again.

    The destructor stops a request that is out and waits for its thread; a reply that comes after
    that, or after the last editor has closed, is safe (it is stored if this object is still there).
    Everything but the request itself happens on the message thread.
*/
class UpdateChecker final : private juce::AsyncUpdater,
                            private juce::Timer
{
public:
    struct Options
    {
        std::shared_ptr<Fetcher> fetcher;
        juce::File settingsFile;
        juce::String settingsLockName;              // empty: no lock between processes
        juce::String serverBaseUrl;
        juce::String productId;
        juce::String productName;                   // in the notice when the store gives no name: "ProRef"
        juce::String currentVersion;                // this build's: PROREF_VERSION_STRING, the CMake project's version
        Platform platform = thisPlatform();
        int timeoutMs = 5000;
        int delayMs = 1500;                         // after an editor opens
        juce::int64 intervalMs = 24 * 60 * 60 * 1000;
        bool hostIsPluginval = false;               // then nothing is ever sent
        std::function<juce::int64()> clock;         // milliseconds since 1970; the system's when empty
        std::function<bool (const juce::String&)> openLink;     // the user's browser when empty
    };

    /** The store, this product and version, this platform, the per-user settings file, the real
        fetcher, and whether the host is pluginval.
    */
    static Options defaultOptions();

    /** The process's own, with the default options: made when first asked for, gone when the last
        plug-in instance lets go of it.
    */
    static std::shared_ptr<UpdateChecker> getShared();

    explicit UpdateChecker (Options);
    ~UpdateChecker() override;

    //==============================================================================
    /** What the windows show. */
    struct Notice
    {
        juce::String version;       // "0.10.2"
        juce::String product;       // the store's name for it, or Options::productName: "ProRef"
        juce::String message;       // the store's own text, or empty
        juce::String text;          // the message, or "<product> <version> is available"
        juce::String link;          // this platform's installer, what Download opens, or empty: no Download button

        bool operator== (const Notice& other) const noexcept
        {
            return version == other.version && product == other.product && message == other.message
                && text == other.text && link == other.link;
        }

        bool operator!= (const Notice& other) const noexcept    { return ! operator== (other); }
    };

    /** The update to show, if any. */
    std::optional<Notice> getNotice() const         { return notice; }

    /** Hides the notice in every window, and for good for this version (a newer one is shown). */
    void dismiss();

    /** Opens the notice's link in the browser. False if there is none, or it could not be opened. */
    bool openLink();

    /** "Check for updates" in the settings menu. Off, nothing is ever sent and nothing is shown.
        (As stored when an editor last opened: until then, on.)
    */
    bool isEnabled() const noexcept                 { return state.enabled; }
    void setEnabled (bool);

    /** Whether a request is out. */
    bool isChecking() const noexcept                { return requestOut; }

    //==============================================================================
    /** An open editor. Told on the message thread whenever getNotice() changes. */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void updateNoticeChanged() = 0;
    };

    /** An editor has opened: reads the settings file again (another window or process may have
        checked, dismissed or turned checking off), and checks shortly if a check is due.
    */
    void addEditor (Listener*);
    void removeEditor (Listener*);

    const Options& getOptions() const noexcept      { return options; }

private:
    class Request;

    juce::int64 now() const;
    UpdateSettings& getSettings();
    void reload();
    void updateNotice();
    void scheduleCheck();
    void checkIfDue();
    void timerCallback() override;
    void handleAsyncUpdate() override;
    void answered (const Answer&);

    const Options options;
    std::unique_ptr<UpdateSettings> settings;       // made when an editor first opens
    UpdateState state;
    std::optional<Notice> notice;

    std::unique_ptr<Request> request;               // the request's thread, kept until the next one
    bool requestOut = false;                        // message thread

    juce::CriticalSection answerLock;
    std::optional<Answer> pendingAnswer;            // from the request's thread, under answerLock

    juce::ListenerList<Listener> editors;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (UpdateChecker)
};

} // namespace proref::update
