#pragma once

// What the update-check tests share: a fake fetcher that answers with the store's reply shapes,
// a clock the tests move, a stand-in for the browser, a scratch settings file, and the options that
// tie them together. Nothing here reaches the network, the browser or the user's own settings.

#include "activation/Support.h"
#include "update/UpdateChecker.h"
#include "update/UpdateProtocol.h"
#include "update/Version.h"

#include <atomic>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace updatetest
{

using namespace proref::update;
using activationtest::pump;
using activationtest::pumpUntil;
using activationtest::ScratchFolder;

inline constexpr juce::int64 hourMs = 60 * 60 * 1000;
inline constexpr juce::int64 dayMs = 24 * hourMs;

/** The version the tests' builds claim to be. */
inline const char* const testCurrentVersion = "1.4.2";

//==============================================================================
inline Response replyWith (int status, const juce::String& body)
{
    Response r;
    r.reached = true;
    r.status = status;
    r.body = body;
    return r;
}

inline Response offline()   { return {}; }

/** The store's reply: 200 {"ok": true, ...}. An empty string leaves a field out; "null" puts null. */
inline Response storeReply (const juce::String& latestVersion,
                            const juce::String& downloadUrl = "https://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe",
                            const juce::String& downloadUrlMac = "https://dl.anymeansaudio.com/ProRef-2.0.0-macOS.pkg",
                            const juce::String& notesUrl = "https://anymeansaudio.com/proref",
                            const juce::String& message = "null",
                            const juce::String& product = juce::String::fromUTF8 ("ProRef"))
{
    auto* body = new juce::DynamicObject();
    body->setProperty ("ok", true);

    const auto set = [body] (const char* name, const juce::String& value)
    {
        if (value == "null")
            body->setProperty (name, juce::var());
        else if (value.isNotEmpty())
            body->setProperty (name, value);
    };

    set ("product", product);
    set ("latestVersion", latestVersion);
    set ("downloadUrl", downloadUrl);
    set ("downloadUrlMac", downloadUrlMac);
    set ("notesUrl", notesUrl);
    set ("message", message);

    return replyWith (200, juce::JSON::toString (juce::var (body), true));
}

//==============================================================================
/** The live store's reply for ProRef, byte for byte as its Worker writes it (handleVersion, in
    anymeans-store): JSON.stringify's compact form, the keys in this order, "ProRef" in raw UTF-8 (not
    escaped), latestVersion "0.1.0", no installers (null: the Worker's DOWNLOAD_URL_CREME and
    DOWNLOAD_URL_PROREF_MAC not set; whether the live store has them set could not be checked from
    here), the product page, and no message.
*/
inline const char* const liveProRefReplyBytes =
    "{\"ok\":true,\"product\":\"ProRef\",\"latestVersion\":\"0.1.0\",\"downloadUrl\":null,\"downloadUrlMac\":null,"
    "\"notesUrl\":\"https://anymeansaudio.com/proref\",\"message\":null}";

/** The same reply with other values, written as the Worker writes it. Each argument is the field's
    JSON as it is sent: "null", or a quoted string ("\"0.2.0\"").
*/
inline juce::String liveProRefBody (const char* latestVersion = "\"0.1.0\"", const char* downloadUrl = "null",
                                   const char* downloadUrlMac = "null", const char* message = "null")
{
    const auto bytes = std::string ("{\"ok\":true,\"product\":\"ProRef\",\"latestVersion\":") + latestVersion
                       + ",\"downloadUrl\":" + downloadUrl + ",\"downloadUrlMac\":" + downloadUrlMac
                       + ",\"notesUrl\":\"https://anymeansaudio.com/proref\",\"message\":" + message + "}";

    return juce::String::fromUTF8 (bytes.data(), static_cast<int> (bytes.size()));
}

/** 200 with a body of the live store's shape (see liveProRefBody). */
inline Response liveProRefReply (const char* latestVersion = "\"0.1.0\"", const char* downloadUrl = "null",
                                const char* downloadUrlMac = "null", const char* message = "null")
{
    return replyWith (200, liveProRefBody (latestVersion, downloadUrl, downloadUrlMac, message));
}

/** The installers a 0.2.0 release would have, on AnyMeans's download hosts, as JSON strings. */
inline const char* const liveWindowsInstaller = "\"https://downloads.anymeansaudio.com/ProRef-0.2.0-Windows.exe\"";
inline const char* const liveMacInstaller = "\"https://dl.anymeansaudio.com/ProRef-0.2.0-macOS.pkg\"";

/** The live store's reply to a product it does not know: 404, word for word. */
inline Response liveUnknownProductReply()
{
    return replyWith (404, R"({"ok":false,"code":"unknown_product","error":"Unknown product"})");
}

/** The version the live store names for ProRef today, the build users have. Tests that need a build
    of that version say so in their options; this build's own version is PROREF_VERSION_STRING.
*/
inline const char* const liveStoreVersion = "0.1.0";

//==============================================================================
/** Answers each request with the next reply in its queue (offline once it is empty), and keeps what
    was asked. Can hold a request until released, to see what happens meanwhile.
*/
class FakeFetcher final : public Fetcher
{
public:
    void push (Response response)
    {
        const juce::ScopedLock sl (lock);
        replies.push_back (std::move (response));
    }

    void hold()
    {
        const juce::ScopedLock sl (lock);
        held = true;
        released.reset();
    }

    void release()
    {
        {
            const juce::ScopedLock sl (lock);
            held = false;
        }

        released.signal();
    }

    Response get (const juce::String& url, int timeoutMs) override
    {
        bool wait = false;

        {
            const juce::ScopedLock sl (lock);
            urls.push_back (url);
            timeouts.push_back (timeoutMs);
            wait = held;
        }

        if (wait)
        {
            waiting = true;
            released.wait (-1);
            waiting = false;
        }

        const juce::ScopedLock sl (lock);

        if (cancelled || replies.empty())
            return offline();

        auto reply = replies.front();
        replies.pop_front();
        return reply;
    }

    void cancel() override
    {
        {
            const juce::ScopedLock sl (lock);
            cancelled = true;
        }

        ++cancels;
        released.signal();
    }

    size_t numRequests() const
    {
        const juce::ScopedLock sl (lock);
        return urls.size();
    }

    std::vector<juce::String> getUrls() const
    {
        const juce::ScopedLock sl (lock);
        return urls;
    }

    std::vector<int> getTimeouts() const
    {
        const juce::ScopedLock sl (lock);
        return timeouts;
    }

    std::atomic<bool> waiting { false };
    std::atomic<int> cancels { 0 };

private:
    juce::CriticalSection lock;
    std::deque<Response> replies;
    std::vector<juce::String> urls;
    std::vector<int> timeouts;
    juce::WaitableEvent released { true };
    bool held = false, cancelled = false;
};

//==============================================================================
/** The clock, the browser and the settings file, shared by every checker a test makes (as if each
    were another process on the same computer).
*/
struct World
{
    World()
        : fetcher (std::make_shared<FakeFetcher>()),
          clock (std::make_shared<std::atomic<juce::int64>> (juce::Time (2026, 11, 9, 12, 0).toMilliseconds())),
          opened (std::make_shared<std::vector<juce::String>>())
    {
    }

    juce::File settingsFile() const     { return scratch.file ("ProRef.settings"); }

    UpdateChecker::Options options (Platform platform = Platform::windows) const
    {
        UpdateChecker::Options o;
        o.fetcher = fetcher;
        o.settingsFile = settingsFile();
        o.settingsLockName = {};
        o.serverBaseUrl = "https://store.test";
        o.productId = proref::licensing::config::productId;
        o.productName = juce::String::fromUTF8 ("ProRef");
        o.currentVersion = testCurrentVersion;
        o.platform = platform;
        o.timeoutMs = 5000;
        o.delayMs = 10;
        o.clock = [c = clock] { return c->load(); };
        o.openLink = [list = opened] (const juce::String& url) { list->push_back (url); return true; };
        return o;
    }

    std::shared_ptr<UpdateChecker> makeChecker (Platform platform = Platform::windows) const
    {
        return std::make_shared<UpdateChecker> (options (platform));
    }

    std::shared_ptr<UpdateChecker> makeChecker (UpdateChecker::Options o) const
    {
        return std::make_shared<UpdateChecker> (std::move (o));
    }

    void advance (juce::int64 ms)       { clock->fetch_add (ms); }

    /** What is in the settings file now, as another process would read it. */
    juce::String stored (const char* key) const
    {
        juce::PropertiesFile file (settingsFile(), juce::PropertiesFile::Options());
        return file.getValue (key);
    }

    ScratchFolder scratch;
    std::shared_ptr<FakeFetcher> fetcher;
    std::shared_ptr<std::atomic<juce::int64>> clock;
    std::shared_ptr<std::vector<juce::String>> opened;
};

//==============================================================================
/** An editor as the checker sees one: counts what it is told. */
struct EditorProbe final : public UpdateChecker::Listener
{
    void updateNoticeChanged() override     { ++calls; }
    int calls = 0;
};

/** Opens an "editor" on the checker for as long as it lives. */
struct OpenEditor
{
    explicit OpenEditor (UpdateChecker& c) : checker (c)    { checker.addEditor (&probe); }
    ~OpenEditor()                                           { checker.removeEditor (&probe); }

    UpdateChecker& checker;
    EditorProbe probe;
};

/** Long enough for a check that is due to have gone out (the tests' delay is 10 ms) and come back. */
inline void settle()
{
    pump (120);
}

} // namespace updatetest
