// The update check's service on its own, with editors stood in for: when it asks (once a day,
// shortly after an editor opens, never with checking off or under pluginval, one request at a
// time), what it keeps in the settings file, what it shows, and going away mid-request.

#include "UpdateSupport.h"

#include "SettingsFile.h"
#include "licensing/LicenseConfig.h"

#include <juce_audio_processors/juce_audio_processors.h>

using namespace updatetest;

namespace
{
    juce::String builtText (const juce::String& version)
    {
        return juce::String::fromUTF8 ("ProRef ") + version + " is available";
    }
}

//==============================================================================
PROREF_TEST (updateDefaultsAskTheStoreForThisProductOnly)
{
    const auto o = UpdateChecker::defaultOptions();

    CHECK (o.fetcher != nullptr);
    CHECK (o.serverBaseUrl == proref::licensing::config::serverBaseUrl);
    CHECK (o.productId == "prod_VogR9uRJf6XFHl");
    CHECK (o.currentVersion == PROREF_VERSION_STRING);
    CHECK (parseVersion (o.currentVersion).has_value());
    CHECK (o.timeoutMs == 5000);
    CHECK (o.intervalMs == dayMs);
    CHECK (o.delayMs > 0 && o.delayMs <= 3000);
    CHECK (o.settingsFile == proref::settings::file());
    CHECK (o.settingsFile.getFileName() == "ProRef.settings");
    CHECK (o.settingsLockName == proref::settings::lockName);
    CHECK (o.productName == juce::String::fromUTF8 ("ProRef"));
    CHECK (o.platform == thisPlatform());
    CHECK (! o.hostIsPluginval);                            // this is not pluginval
    CHECK (! juce::PluginHostType().isPluginval());
    CHECK (o.clock == nullptr && o.openLink == nullptr);    // the system's clock and the user's browser
}

PROREF_TEST (updateChecksShortlyAfterAnEditorOpensAndOnlyThen)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));
    const auto checker = w.makeChecker();

    // Made (as a plug-in instance is), but no editor yet: nothing is asked, and nothing written.
    settle();
    CHECK (w.fetcher->numRequests() == 0);
    CHECK (! checker->getNotice().has_value());
    CHECK (! w.settingsFile().exists());

    {
        OpenEditor editor (*checker);
        CHECK (w.fetcher->numRequests() == 0);      // not while the window is being made

        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (w.fetcher->numRequests() == 1);
        CHECK (w.fetcher->getUrls().front() == "https://store.test/api/version?product=prod_VogR9uRJf6XFHl");
        CHECK (w.fetcher->getTimeouts().front() == 5000);
        CHECK (editor.probe.calls == 1);

        const auto notice = *checker->getNotice();
        CHECK (notice.version == "2.0.0");
        CHECK (notice.text == builtText ("2.0.0"));
        CHECK (notice.link == "https://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe");
    }

    // The time and the release are in the settings file.
    CHECK (w.stored ("updateLastCheck") == juce::String (w.clock->load()));
    CHECK (w.stored ("updateVersion") == "2.0.0");
    CHECK (w.stored ("updateDownloadUrl") == "https://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe");
    CHECK (w.stored ("checkForUpdates").isEmpty());     // on by default, without being written

    // An editor that closes before the delay is up asks nothing.
    World w2;
    auto o = w2.options();
    o.delayMs = 300;
    const auto slow = w2.makeChecker (o);

    {
        OpenEditor editor (*slow);
        pump (50);
    }

    pump (500);
    CHECK (w2.fetcher->numRequests() == 0);
    CHECK (w2.stored ("updateLastCheck").isEmpty());
}

PROREF_TEST (updateAsksAtMostOnceADay)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
    }

    // Another window, another instance, another process (a new checker on the same file): not today.
    for (const auto later : { juce::int64 (0), hourMs, 12 * hourMs, dayMs - 60 * 1000 })
    {
        *w.clock = w.clock->load() + later;
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        settle();
        CHECK_MSG (w.fetcher->numRequests() == 1, "asked again after " << later / 1000 << " s");

        // The release found earlier is still shown, without asking.
        CHECK (checker->getNotice().has_value() && checker->getNotice()->version == "2.0.0");
        *w.clock = w.clock->load() - later;
    }

    // A day after the last check: once more.
    w.advance (dayMs);
    w.fetcher->push (storeReply ("2.0.1"));

    {
        const auto checker = w.makeChecker();
        OpenEditor first (*checker);
        OpenEditor second (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value() && checker->getNotice()->version == "2.0.1"; }));
        CHECK (w.fetcher->numRequests() == 2);

        // Opening more windows the same day asks nothing more.
        OpenEditor third (*checker);
        settle();
        CHECK (w.fetcher->numRequests() == 2);
    }
}

PROREF_TEST (updateClockPutBackCountsAsDue)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
    }

    // The clock goes back an hour: the last check is in the future, so it cannot be trusted.
    w.advance (-hourMs);
    w.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 2 && ! checker->isChecking(); }));
        CHECK (w.stored ("updateLastCheck") == juce::String (w.clock->load()));
    }

    // And a time in the file that is not one counts as never.
    juce::PropertiesFile file (w.settingsFile(), juce::PropertiesFile::Options());
    file.setValue ("updateLastCheck", "yesterday");
    CHECK (file.save());

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 3; }));
    }

    CHECK (UpdateSettings::isDue (std::nullopt, 1000, dayMs));
    CHECK (UpdateSettings::isDue (5000, 1000, dayMs));
    CHECK (! UpdateSettings::isDue (1000, 1000, dayMs));
    CHECK (! UpdateSettings::isDue (1000, 1000 + dayMs - 1, dayMs));
    CHECK (UpdateSettings::isDue (1000, 1000 + dayMs, dayMs));
}

PROREF_TEST (updateNothingNewShowsNothing)
{
    for (const auto& reply : { storeReply ("null"), storeReply (testCurrentVersion), storeReply ("1.4.1"), storeReply ("1.4"),
                               storeReply ("0.9.99"), storeReply ("1.4.2-hotfix") })
    {
        World w;
        w.fetcher->push (reply);
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
        settle();
        CHECK_MSG (! checker->getNotice().has_value(), reply.body);
        CHECK (editor.probe.calls == 0);
    }
}

PROREF_TEST (updateFailuresKeepWhatIsKnownAndNullClearsIt)
{
    World w;
    const auto news = juce::String::fromUTF8 ("Big news: ProRef 2 is out.");
    w.fetcher->push (storeReply ("2.0.0", "https://downloads.anymeansaudio.com/w.exe", "https://dl.anymeansaudio.com/m.pkg",
                                 "https://anymeansaudio.com/creme", news));

    const auto checkOnce = [&] (const Response& reply)
    {
        w.advance (dayMs);
        w.fetcher->push (reply);
        const auto before = w.fetcher->numRequests();
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == before + 1 && ! checker->isChecking(); }));
        settle();
        return checker->getNotice();
    };

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (checker->getNotice()->text == news);
    }

    // Offline, a timeout, a server error, garbage, "ok": false, a wrong type: the release stays.
    for (const auto& failure : { offline(), replyWith (500, "Internal Server Error"), replyWith (200, "<html>"),
                                 replyWith (200, R"({"ok": false, "error": "down"})"),
                                 replyWith (200, R"({"ok": true, "latestVersion": 3})"),
                                 replyWith (200, juce::String::repeatedString ("[", 100000)) })
    {
        const auto notice = checkOnce (failure);
        CHECK_MSG (notice.has_value() && notice->version == "2.0.0", failure.body.substring (0, 40));
        CHECK (w.stored ("updateVersion") == "2.0.0");
    }

    // "None" from the store: it is gone.
    CHECK (! checkOnce (storeReply ("null")).has_value());
    CHECK (w.stored ("updateVersion").isEmpty());
    CHECK (w.stored ("updateDownloadUrl").isEmpty());
}

PROREF_TEST (updateDismissedVersionIsNeverShownAgainButANewerOneIs)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w.makeChecker();
        OpenEditor a (*checker);
        OpenEditor b (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (a.probe.calls == 1 && b.probe.calls == 1);

        checker->dismiss();
        CHECK (! checker->getNotice().has_value());
        CHECK (a.probe.calls == 2 && b.probe.calls == 2);   // every window told
        CHECK (w.stored ("updateDismissed") == "2.0.0");
    }

    // Not in a new window, nor a new process, nor after the next check finds it again.
    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        settle();
        CHECK (! checker->getNotice().has_value());
    }

    w.advance (dayMs);
    w.fetcher->push (storeReply ("2.0"));               // the same release, written another way

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 2 && ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
        CHECK (editor.probe.calls == 0);
    }

    // A newer one is.
    w.advance (dayMs);
    w.fetcher->push (storeReply ("2.0.1"));

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (checker->getNotice()->version == "2.0.1");
    }

    // Once this build is that version (it has been installed), nothing is shown.
    auto o = w.options();
    o.currentVersion = "2.0.1";
    const auto updated = w.makeChecker (o);
    OpenEditor editor (*updated);
    settle();
    CHECK (! updated->getNotice().has_value());
}

PROREF_TEST (updateOffSendsNothingAndShowsNothing)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w.makeChecker();
        CHECK (checker->isEnabled());
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));

        // Turned off: the notice goes at once, and it is stored.
        checker->setEnabled (false);
        CHECK (! checker->isEnabled());
        CHECK (! checker->getNotice().has_value());
        CHECK (editor.probe.calls == 2);
        CHECK (w.stored ("checkForUpdates") == "0");
    }

    // Days later, windows opening in any process: nothing is sent.
    for (int day = 1; day <= 3; ++day)
    {
        w.advance (dayMs);
        w.fetcher->push (storeReply ("3.0.0"));
        const auto checker = w.makeChecker();
        OpenEditor a (*checker);
        CHECK (! checker->isEnabled());
        OpenEditor b (*checker);
        settle();
        CHECK (w.fetcher->numRequests() == 1);
        CHECK (! checker->getNotice().has_value());
    }

    // A request that is out when checking is turned off is forgotten when it comes back.
    World w2;
    w2.fetcher->hold();
    w2.fetcher->push (storeReply ("2.0.0"));

    {
        const auto checker = w2.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w2.fetcher->waiting.load(); }));
        checker->setEnabled (false);
        w2.fetcher->release();
        CHECK (pumpUntil ([&] { return ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
        CHECK (w2.stored ("updateVersion").isEmpty());

        // On again: the next check is when it is due (the one that was out counted).
        checker->setEnabled (true);
        CHECK (w2.stored ("checkForUpdates") == "1");
        settle();
        CHECK (w2.fetcher->numRequests() == 1);
    }

    // On again a day later: it asks, shortly.
    w.advance (dayMs);
    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        settle();
        CHECK (w.fetcher->numRequests() == 1);
        checker->setEnabled (true);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 2; }));
    }
}

PROREF_TEST (updateNothingIsSentUnderPluginval)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));

    auto o = w.options();
    o.hostIsPluginval = true;
    const auto checker = w.makeChecker (o);

    OpenEditor a (*checker);
    OpenEditor b (*checker);
    checker->setEnabled (true);
    pump (300);

    CHECK (w.fetcher->numRequests() == 0);
    CHECK (w.stored ("updateLastCheck").isEmpty());
}

PROREF_TEST (updateOneRequestForManyEditors)
{
    World w;
    w.fetcher->hold();
    w.fetcher->push (storeReply ("2.0.0"));
    const auto checker = w.makeChecker();

    std::vector<std::unique_ptr<OpenEditor>> editors;

    for (int i = 0; i < 5; ++i)
    {
        editors.push_back (std::make_unique<OpenEditor> (*checker));
        pump (3);
    }

    CHECK (pumpUntil ([&] { return w.fetcher->waiting.load(); }));
    CHECK (checker->isChecking());

    // More windows while it is out: still one.
    for (int i = 0; i < 5; ++i)
        editors.push_back (std::make_unique<OpenEditor> (*checker));

    settle();
    CHECK (w.fetcher->numRequests() == 1);

    w.fetcher->release();
    CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
    CHECK (w.fetcher->numRequests() == 1);

    for (const auto& e : editors)
        CHECK (e->probe.calls == 1);

    // Two processes opening a window at the same moment: the first to note the time asks, the other not.
    World both;
    both.fetcher->push (storeReply ("2.0.0"));
    const auto one = both.makeChecker();
    const auto two = both.makeChecker();
    OpenEditor e1 (*one);
    OpenEditor e2 (*two);
    settle();
    CHECK (pumpUntil ([&] { return ! one->isChecking() && ! two->isChecking(); }));
    CHECK (both.fetcher->numRequests() == 1);
}

PROREF_TEST (updateEditorsClosingMidRequestIsSafe)
{
    World w;
    w.fetcher->hold();
    w.fetcher->push (storeReply ("2.0.0"));
    const auto checker = w.makeChecker();

    {
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->waiting.load(); }));
    }

    // Every window is closed; the reply comes in afterwards and is kept.
    w.fetcher->release();
    CHECK (pumpUntil ([&] { return ! checker->isChecking(); }));
    CHECK (w.stored ("updateVersion") == "2.0.0");
    CHECK (checker->getNotice().has_value());

    // The next window shows it without asking again.
    OpenEditor editor (*checker);
    settle();
    CHECK (w.fetcher->numRequests() == 1);
    CHECK (checker->getNotice().has_value());
}

PROREF_TEST (updateUnloadingMidRequestIsSafe)
{
    // Going away while the request waits for the store: it is stopped at once.
    {
        World w;
        w.fetcher->hold();
        auto checker = w.makeChecker();

        {
            OpenEditor editor (*checker);
            CHECK (pumpUntil ([&] { return w.fetcher->waiting.load(); }));
        }

        const auto start = juce::Time::getMillisecondCounter();
        checker.reset();
        CHECK (w.fetcher->cancels.load() == 1);
        CHECK_LESS (static_cast<double> (juce::Time::getMillisecondCounter() - start), 2000.0);
        pump (50);      // anything still queued is dropped
    }

    // Going away after the reply came in but before it was handled on the message thread.
    {
        World w;
        w.fetcher->push (storeReply ("2.0.0"));
        auto checker = w.makeChecker();
        auto editor = std::make_unique<OpenEditor> (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1; }));
        juce::Thread::sleep (50);       // the thread has answered; the message thread has not been run
        editor.reset();
        checker.reset();
        pump (50);
    }

    // Going away with the check still to come.
    {
        World w;
        auto o = w.options();
        o.delayMs = 50;
        auto checker = w.makeChecker (o);
        OpenEditor* editor = new OpenEditor (*checker);
        delete editor;
        checker.reset();
        pump (150);
        CHECK (w.fetcher->numRequests() == 0);
    }
}

PROREF_TEST (updateKeepsTheOtherSettingsInTheFile)
{
    World w;

    // The look and the window size, as Preferences stores them.
    {
        juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
        file.setValue ("theme", "ember");
        file.setValue ("windowScale", "1.250");
        CHECK (file.save());
    }

    w.fetcher->push (storeReply ("2.0.0"));
    const auto checker = w.makeChecker();

    {
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        checker->dismiss();
        checker->setEnabled (false);
    }

    CHECK (w.stored ("theme") == "ember");
    CHECK (w.stored ("windowScale") == "1.250");
    CHECK (w.stored ("updateDismissed") == "2.0.0");
    CHECK (w.stored ("checkForUpdates") == "0");

    // Another writer in between (Preferences, another process): both its value and the update's stay.
    {
        juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
        file.setValue ("windowScale", "1.500");
        CHECK (file.save());
    }

    checker->setEnabled (true);
    CHECK (w.stored ("windowScale") == "1.500");
    CHECK (w.stored ("checkForUpdates") == "1");
    CHECK (w.stored ("updateDismissed") == "2.0.0");

    // Values in the file that are not safe are not used: a link that is not https, a version that is
    // not one. (An earlier build's "updateNotesUrl" is not read at all.)
    {
        juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
        file.setValue ("updateVersion", "9.0.0");
        file.setValue ("updateDownloadUrl", "file:///Applications/Calculator.app");
        file.setValue ("updateNotesUrl", "javascript:alert(1)");
        file.setValue ("updateDismissed", "");
        CHECK (file.save());
    }

    const auto reread = w.makeChecker();
    OpenEditor editor (*reread);
    CHECK (reread->getNotice().has_value());
    CHECK (reread->getNotice()->link.isEmpty());
    CHECK (! reread->openLink());
    CHECK (w.opened->empty());

    {
        juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
        file.setValue ("updateVersion", "9.0.0; rm -rf /");
        CHECK (file.save());
    }

    const auto rereadAgain = w.makeChecker();
    OpenEditor another (*rereadAgain);
    CHECK (! rereadAgain->getNotice().has_value());
}

PROREF_TEST (updateNeverShowsOrOpensALinkToAnywhereButAnyMeans)
{
    // A store reply whose installer for this platform goes elsewhere: no link at all. The product
    // page the store also gives is not opened in its place, and is not kept.
    for (const auto* elsewhere : { "https://evil.example.com/ProRef-2.0.0-Windows.exe",
                                   "https://github.com/anymeansai/ProRef-plug-in/releases/download/v2.0.0/ProRef-2.0.0-Windows.exe",
                                   "http://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe" })
    {
        World w;
        w.fetcher->push (storeReply ("2.0.0", elsewhere, "https://dl.anymeansaudio.com/ProRef-2.0.0-macOS.pkg",
                                     "https://anymeansaudio.com/creme"));

        {
            const auto checker = w.makeChecker();
            OpenEditor editor (*checker);
            CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
            CHECK (checker->getNotice()->text == builtText ("2.0.0"));
            CHECK_MSG (checker->getNotice()->link.isEmpty(), elsewhere);
            CHECK (! checker->openLink());
            CHECK (w.opened->empty());
        }

        CHECK (w.stored ("updateVersion") == "2.0.0");
        CHECK (w.stored ("updateDownloadUrl").isEmpty());
        CHECK (w.stored ("updateNotesUrl").isEmpty());          // never written
    }

    // Links to elsewhere written into the settings file (by hand, or by anything else) are checked
    // again when read back: one that goes elsewhere is neither shown nor opened.
    World w;

    for (const auto* download : { "https://evil.example.com/ProRef-9.0.0-Windows.exe", "https://anymeansaudio.com.evil.com/ProRef.exe",
                                  "https://github.com/anymeansai/ProRef-plug-in/releases/download/v9.0.0/ProRef.exe" })
    {
        {
            juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
            file.setValue ("updateVersion", "9.0.0");
            file.setValue ("updateDownloadUrl", download);
            CHECK (file.save());
        }

        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (checker->getNotice().has_value() && checker->getNotice()->version == "9.0.0");
        CHECK_MSG (checker->getNotice()->link.isEmpty(), download);
        CHECK (! checker->openLink());
        CHECK (w.opened->empty());
    }
}

PROREF_TEST (updateOldSettingsNotesLinkIsIgnored)
{
    // A settings file from an earlier build, which kept the product page as "updateNotesUrl" and
    // opened it when there was no installer: the page is not read, so there is no link, no Download
    // button, and Download opens nothing.
    World w;

    const auto writeOld = [&] (const char* download)
    {
        juce::PropertiesFile file (w.settingsFile(), proref::settings::fileOptions());
        file.setValue ("updateVersion", "9.0.0");
        file.setValue ("updateProduct", juce::String::fromUTF8 ("ProRef"));
        file.setValue ("updateDownloadUrl", download);
        file.setValue ("updateNotesUrl", "https://anymeansaudio.com/creme");
        CHECK (file.save());
    };

    for (const auto* noInstaller : { "", "javascript:alert(1)", "https://github.com/anymeansai/ProRef-plug-in/releases" })
    {
        writeOld (noInstaller);

        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (checker->getNotice().has_value() && checker->getNotice()->version == "9.0.0");
        CHECK (checker->getNotice()->text == builtText ("9.0.0"));
        CHECK_MSG (checker->getNotice()->link.isEmpty(), "installer: " << noInstaller);
        CHECK (! checker->openLink());
        CHECK (w.opened->empty());
    }

    // With an installer beside it, Download opens the installer, as it would without the page.
    writeOld ("https://downloads.anymeansaudio.com/ProRef-9.0.0-Windows.exe");

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (checker->getNotice().has_value());
        CHECK (checker->getNotice()->link == "https://downloads.anymeansaudio.com/ProRef-9.0.0-Windows.exe");
        CHECK (checker->openLink());
        CHECK (w.opened->size() == 1 && w.opened->front() == "https://downloads.anymeansaudio.com/ProRef-9.0.0-Windows.exe");
    }

    // The next reply from the store replaces the release; the old key is left alone, and still unread.
    w.opened->clear();
    w.advance (dayMs);
    w.fetcher->push (storeReply ("9.0.1", "null", "null"));

    {
        const auto checker = w.makeChecker();
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value() && checker->getNotice()->version == "9.0.1"; }));
        CHECK (checker->getNotice()->link.isEmpty());
        CHECK (! checker->openLink());
        CHECK (w.opened->empty());
    }

    CHECK (w.stored ("updateDownloadUrl").isEmpty());
}

//==============================================================================
PROREF_TEST (updateLiveStoreReplyForProRef)
{
    const auto makeBuild = [] (World& w, const char* version, Platform platform)
    {
        auto o = w.options (platform);
        o.currentVersion = version;
        return w.makeChecker (o);
    };

    // Today's reply (0.1.0), to a build of 0.1.0: nothing to show, and nothing is.
    {
        World w;
        w.fetcher->push (replyWith (200, juce::String::fromUTF8 (liveProRefReplyBytes)));
        const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
        CHECK (editor.probe.calls == 0);
        CHECK (w.stored ("updateVersion") == liveStoreVersion);    // known, and not newer
    }

    // Nor to this build, whatever its version (it is at least the one the store names).
    {
        CHECK (parseVersion (PROREF_VERSION_STRING).has_value());
        CHECK (! isNewer (liveStoreVersion, PROREF_VERSION_STRING));

        World w;
        w.fetcher->push (replyWith (200, juce::String::fromUTF8 (liveProRefReplyBytes)));
        const auto checker = makeBuild (w, PROREF_VERSION_STRING, thisPlatform());
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
    }

    // 0.2.0 with its installers, to a build of 0.1.0: "ProRef 0.2.0 is available", the accent intact,
    // and Download opens this platform's installer.
    for (const auto& [platform, installer] : { std::pair (Platform::windows, liveWindowsInstaller),
                                               std::pair (Platform::macOS, liveMacInstaller) })
    {
        World w;
        w.fetcher->push (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller));
        const auto checker = makeBuild (w, liveStoreVersion, platform);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));

        const auto notice = *checker->getNotice();
        CHECK (notice.version == "0.2.0");
        CHECK (notice.product == juce::String::fromUTF8 ("ProRef"));
        CHECK (notice.text == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
        CHECK (notice.text.toRawUTF8() == std::string ("ProRef 0.2.0 is available"));
        CHECK (notice.message.isEmpty());
        CHECK (notice.link == juce::String (installer).unquoted());

        CHECK (checker->openLink());
        CHECK (w.opened->size() == 1 && w.opened->front() == juce::String (installer).unquoted());

        // Kept as it came, the accent too, for the next window.
        CHECK (w.stored ("updateProduct") == juce::String::fromUTF8 ("ProRef"));
        const auto again = makeBuild (w, liveStoreVersion, platform);
        OpenEditor another (*again);
        CHECK (again->getNotice().has_value() && again->getNotice()->text == notice.text);
    }

    // 0.2.0 announced before its installers are up (null, as today): the notice, without a link.
    {
        World w;
        w.fetcher->push (liveProRefReply ("\"0.2.0\""));
        const auto checker = makeBuild (w, liveStoreVersion, Platform::macOS);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (checker->getNotice()->text == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
        CHECK (checker->getNotice()->link.isEmpty());
        CHECK (! checker->openLink());
        CHECK (w.opened->empty());
    }

    // 0.2.0 with both installers, to a build for a system the store has none for (Linux): the notice,
    // without a link. The Windows installer is never offered in its place.
    {
        World w;
        w.fetcher->push (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller));
        const auto checker = makeBuild (w, liveStoreVersion, Platform::other);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (checker->getNotice()->text == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
        CHECK (checker->getNotice()->link.isEmpty());
        CHECK (w.stored ("updateDownloadUrl").isEmpty());
        CHECK (! checker->openLink());
        CHECK (w.opened->empty());
    }

    // A message of "" (a KV override can send one): the notice's own text.
    {
        World w;
        w.fetcher->push (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller, "\"\""));
        const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        CHECK (checker->getNotice()->message.isEmpty());
        CHECK (checker->getNotice()->text == juce::String::fromUTF8 ("ProRef 0.2.0 is available"));
    }

    // Not released (null): nothing, and nothing kept.
    {
        World w;
        w.fetcher->push (liveProRefReply ("null"));
        const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
        CHECK (w.stored ("updateVersion").isEmpty());
    }

    // The store's 404 for a product it does not know: ignored, as every failure is. Nothing is shown
    // or kept, and what was known before stays.
    {
        World w;
        w.fetcher->push (liveUnknownProductReply());
        const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 1 && ! checker->isChecking(); }));
        settle();
        CHECK (! checker->getNotice().has_value());
        CHECK (w.stored ("updateVersion").isEmpty());
        CHECK (w.stored ("updateLastCheck").isNotEmpty());      // and not asked again today
    }

    {
        World w;
        w.fetcher->push (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller));

        {
            const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
            OpenEditor editor (*checker);
            CHECK (pumpUntil ([&] { return checker->getNotice().has_value(); }));
        }

        w.advance (dayMs);
        w.fetcher->push (liveUnknownProductReply());
        const auto checker = makeBuild (w, liveStoreVersion, Platform::windows);
        OpenEditor editor (*checker);
        CHECK (pumpUntil ([&] { return w.fetcher->numRequests() == 2 && ! checker->isChecking(); }));
        settle();
        CHECK (checker->getNotice().has_value() && checker->getNotice()->version == "0.2.0");
        CHECK (checker->getNotice()->link == juce::String (liveWindowsInstaller).unquoted());
    }
}

PROREF_TEST (updateOpensOnlyTheNoticesSafeLink)
{
    World w;
    w.fetcher->push (storeReply ("2.0.0"));
    const auto mac = w.makeChecker (Platform::macOS);
    OpenEditor editor (*mac);
    CHECK (pumpUntil ([&] { return mac->getNotice().has_value(); }));

    CHECK (mac->openLink());
    CHECK (w.opened->size() == 1 && w.opened->front() == "https://dl.anymeansaudio.com/ProRef-2.0.0-macOS.pkg");

    // Without a notice, nothing is opened.
    mac->dismiss();
    CHECK (! mac->openLink());
    CHECK (w.opened->size() == 1);
}
