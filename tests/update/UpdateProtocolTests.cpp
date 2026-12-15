// The update check's pieces on their own: comparing versions, reading the store's reply (good,
// "latestVersion": null, "ok": false, wrong types, missing fields, garbage, a huge body, and the
// live store's own bytes for ProRef), and which links may be opened (this platform's installer only,
// and only to AnyMeans's own places: never the product page in its place).

#include "UpdateSupport.h"

#include "licensing/LicenseConfig.h"

#include <clocale>
#include <cstdio>
#include <string>
#include <utility>

using namespace updatetest;

namespace
{
    Answer interpret (const juce::String& body, Platform platform = Platform::windows)
    {
        return interpretVersionReply (replyWith (200, body), platform);
    }

    bool fails (const juce::String& body)
    {
        return interpret (body).kind == Answer::Kind::failed;
    }

    /** A good reply with one field given as this JSON instead (or left out, if it is empty). */
    juce::String replyWithField (const char* name, const juce::String& json)
    {
        const std::pair<const char*, const char*> fields[] =
        {
            { "ok", "true" },
            { "product", "\"Cr\\u00e8me\"" },
            { "latestVersion", "\"2.0.0\"" },
            { "downloadUrl", "\"https://downloads.anymeansaudio.com/w.exe\"" },
            { "downloadUrlMac", "\"https://dl.anymeansaudio.com/m.pkg\"" },
            { "notesUrl", "\"https://anymeansaudio.com/creme\"" },
            { "message", "null" }
        };

        juce::StringArray parts;

        for (const auto& [field, value] : fields)
        {
            const auto text = juce::String (field) == name ? json : juce::String (value);

            if (text.isNotEmpty())
                parts.add ("\"" + juce::String (field) + "\": " + text);
        }

        return "{" + parts.joinIntoString (", ") + "}";
    }
}

//==============================================================================
PROREF_TEST (updateVersionsCompareAsNumbers)
{
    CHECK (isNewer ("0.10.2", "0.9.9"));
    CHECK (! isNewer ("0.9.9", "0.10.2"));
    CHECK (isNewer ("0.10.2", "0.10.1"));
    CHECK (isNewer ("1.0.0", "0.99.99"));
    CHECK (isNewer ("2.0", "1.9.9"));
    CHECK (isNewer ("1.2.1", "1.2"));           // a missing patch is 0
    CHECK (! isNewer ("1.2", "1.2.0"));
    CHECK (! isNewer ("1.2.0", "1.2"));
    CHECK (! isNewer ("0.1.0", "0.1.0"));
    CHECK (isNewer ("10.0.0", "9.0.0"));        // not compared as text
    CHECK (isNewer ("0.1.10", "0.1.9"));
    CHECK (isNewer (" 0.2.0 ", "0.1.0"));       // spaces around it are allowed

    const auto parsed = parseVersion ("12.34.56");
    CHECK (parsed.has_value() && parsed->majorPart == 12 && parsed->minorPart == 34 && parsed->patchPart == 56);
    CHECK (parseVersion ("007.1").has_value());

    CHECK (isSameRelease ("1.2", "1.2.0"));
    CHECK (isSameRelease ("0.10.2", "0.10.2"));
    CHECK (! isSameRelease ("0.10.2", "0.10.3"));
    CHECK (! isSameRelease ("garbage", "1.0.0"));
}

PROREF_TEST (updateUnparsableVersionsAreNeverNewer)
{
    for (const auto* text : { "", " ", "1", "1.", ".1", "1..2", "1.2.", "1.2.3.4", "v1.2.3", "V1.2", "1.2.3-beta",
                              "1.2.3+build", "1.2.x", "1,2,3", "1. 2.3", "-1.2.3", "1.-2.3", "1234567.0.0", "0.0.9999999",
                              "1e3.0.0", "0x10.0.0", "null", "latest" })
    {
        CHECK_MSG (! parseVersion (text).has_value(), "\"" << text << "\" taken as a version");
        CHECK_MSG (! isNewer (text, "0.0.1"), "\"" << text << "\" is newer");
        CHECK_MSG (! isNewer ("99.0.0", text), "newer than \"" << text << "\"");
    }

    // Digits that are not ASCII ones (full-width) are not digits here.
    CHECK (! parseVersion (juce::String::fromUTF8 ("\xef\xbc\x91.\xef\xbc\x92.\xef\xbc\x93")).has_value());
    CHECK (parseVersion ("999999.999999.999999").has_value());
}

//==============================================================================
PROREF_TEST (updateGoodReplyGivesTheReleaseForThisPlatform)
{
    const auto reply = storeReply ("0.10.2", "https://downloads.anymeansaudio.com/ProRef-0.10.2-Windows.exe",
                                   "https://dl.anymeansaudio.com/ProRef-0.10.2-macOS.pkg", "https://anymeansaudio.com/creme");

    const auto windows = interpretVersionReply (reply, Platform::windows);
    CHECK (windows.kind == Answer::Kind::release);
    CHECK (windows.release.version == "0.10.2");
    CHECK (windows.release.product == juce::String::fromUTF8 ("ProRef"));
    CHECK (windows.release.message.isEmpty());
    CHECK (windows.release.downloadUrl == "https://downloads.anymeansaudio.com/ProRef-0.10.2-Windows.exe");

    const auto mac = interpretVersionReply (reply, Platform::macOS);
    CHECK (mac.kind == Answer::Kind::release);
    CHECK (mac.release.downloadUrl == "https://dl.anymeansaudio.com/ProRef-0.10.2-macOS.pkg");

    // downloadUrl is the Windows installer: a build for another system (Linux) has no installer to
    // open, so no Download button, though the release is still told of.
    const auto linuxBuild = interpretVersionReply (reply, Platform::other);
    CHECK (linuxBuild.kind == Answer::Kind::release);
    CHECK (linuxBuild.release.version == "0.10.2");
    CHECK (linuxBuild.release.downloadUrl.isEmpty());

    // The store's example, word for word (another product's, but the same shape).
    const auto example = interpret (R"({
      "ok": true,
      "product": "ArtFreq",
      "latestVersion": "0.10.2",
      "downloadUrl": "https://downloads.anymeansaudio.com/ArtFreq-0.10.2-Windows.exe",
      "downloadUrlMac": "https://dl.anymeansaudio.com/ArtFreq-0.10.2-macOS.pkg",
      "notesUrl": "https://anymeansaudio.com/artfreq",
      "message": null
    })", Platform::macOS);

    CHECK (example.kind == Answer::Kind::release);
    CHECK (example.release.version == "0.10.2");
    CHECK (example.release.product == "ArtFreq");
    CHECK (example.release.downloadUrl == "https://dl.anymeansaudio.com/ArtFreq-0.10.2-macOS.pkg");

    // A message from the store is shown as it is (on one line); unknown fields are ignored.
    const auto withMessage = interpret (replyWithField ("message", "\"Caf\\u00e9 2 is here:\\nnew Smooth.\"").replace ("{", "{\"extra\": [1, 2], "));
    CHECK (withMessage.kind == Answer::Kind::release);
    CHECK (withMessage.release.message == juce::String::fromUTF8 ("Caf\xc3\xa9 2 is here: new Smooth."));
}

PROREF_TEST (updateNullLatestVersionIsNoRelease)
{
    CHECK (interpretVersionReply (storeReply ("null")).kind == Answer::Kind::noRelease);
    CHECK (interpret (R"({"ok": true, "latestVersion": null})").kind == Answer::Kind::noRelease);

    // A version that cannot be compared is no release either: nothing to tell.
    CHECK (interpretVersionReply (storeReply ("2.0.0-beta")).kind == Answer::Kind::noRelease);
    CHECK (interpretVersionReply (storeReply ("soon")).kind == Answer::Kind::noRelease);
}

PROREF_TEST (updateReadsTheLiveStoresReplyForProRef)
{
    // The bytes themselves: compact, nothing escaped.
    const std::string bytes (liveProRefReplyBytes);
    CHECK (bytes.find ("\"product\":\"ProRef\"") != std::string::npos);
    CHECK (bytes.find ("\\u") == std::string::npos);
    CHECK (bytes.find (' ') == std::string::npos);
    CHECK (liveProRefBody() == juce::String::fromUTF8 (liveProRefReplyBytes));

    // Today's reply: 0.1.0, no installers, the product page, no message.
    for (const auto platform : { Platform::windows, Platform::macOS, Platform::other })
    {
        const auto today = interpretVersionReply (replyWith (200, juce::String::fromUTF8 (liveProRefReplyBytes)), platform);
        CHECK (today.kind == Answer::Kind::release);
        CHECK (today.release.version == liveStoreVersion);
        CHECK (today.release.product == juce::String::fromUTF8 ("ProRef"));
        CHECK (today.release.product.length() == 6);
        CHECK (today.release.message.isEmpty());
        CHECK (today.release.downloadUrl.isEmpty());                    // null: no link, the page is not one
    }

    // 0.2.0 with its installers: each platform its own.
    const auto release = liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller);
    const auto windows = interpretVersionReply (release, Platform::windows);
    const auto mac = interpretVersionReply (release, Platform::macOS);
    CHECK (windows.kind == Answer::Kind::release && mac.kind == Answer::Kind::release);
    CHECK (windows.release.version == "0.2.0");
    CHECK (windows.release.product == juce::String::fromUTF8 ("ProRef"));
    CHECK (windows.release.downloadUrl == juce::String (liveWindowsInstaller).unquoted());
    CHECK (mac.release.downloadUrl == juce::String (liveMacInstaller).unquoted());

    // A message of "" (a KV override can send one): no message, so the notice builds its own text.
    const auto emptyMessage = interpretVersionReply (liveProRefReply ("\"0.2.0\"", liveWindowsInstaller, liveMacInstaller, "\"\""),
                                                     Platform::windows);
    CHECK (emptyMessage.kind == Answer::Kind::release);
    CHECK (emptyMessage.release.message.isEmpty());

    // Not released (null): nothing to tell.
    CHECK (interpretVersionReply (liveProRefReply ("null")).kind == Answer::Kind::noRelease);

    // A product the store does not know: its 404 is ignored like any failure.
    CHECK (interpretVersionReply (liveUnknownProductReply()).kind == Answer::Kind::failed);

    auto unknownAs200 = liveUnknownProductReply();
    unknownAs200.status = 200;
    CHECK (interpretVersionReply (unknownAs200).kind == Answer::Kind::failed);
}

PROREF_TEST (updateFailedRepliesAreIgnored)
{
    // Not reached, or not a 200.
    CHECK (interpretVersionReply (offline()).kind == Answer::Kind::failed);

    for (const auto status : { 0, 201, 204, 301, 302, 400, 403, 404, 429, 500, 503 })
    {
        auto reply = storeReply ("2.0.0");
        reply.status = status;
        CHECK_MSG (interpretVersionReply (reply).kind == Answer::Kind::failed, "status " << status);
    }

    // "ok" false, missing, or not the boolean true.
    CHECK (fails (R"({"ok": false, "code": "unknown_product", "error": "No such product."})"));
    CHECK (fails (R"({"ok": false, "latestVersion": "2.0.0"})"));
    CHECK (fails (replyWithField ("ok", "")));
    CHECK (fails (replyWithField ("ok", "\"true\"")));
    CHECK (fails (replyWithField ("ok", "1")));
    CHECK (fails (replyWithField ("ok", "null")));

    // "latestVersion" missing, or of the wrong type.
    CHECK (fails (replyWithField ("latestVersion", "")));
    CHECK (fails (replyWithField ("latestVersion", "2")));
    CHECK (fails (replyWithField ("latestVersion", "2.0")));
    CHECK (fails (replyWithField ("latestVersion", "true")));
    CHECK (fails (replyWithField ("latestVersion", "[\"2.0.0\"]")));
    CHECK (fails (replyWithField ("latestVersion", "{\"version\": \"2.0.0\"}")));

    // The other fields it reads may be missing or null, but not of another type.
    for (const auto* field : { "product", "message", "downloadUrl", "downloadUrlMac" })
    {
        CHECK_MSG (! fails (replyWithField (field, "")), field << " missing");
        CHECK_MSG (! fails (replyWithField (field, "null")), field << " null");

        for (const auto* wrong : { "1", "true", "[]", "{}", "[\"https://anymeansaudio.com\"]" })
            CHECK_MSG (fails (replyWithField (field, wrong)), field << ": " << wrong);
    }

    // "notesUrl" is not read at all, like any field the plug-in has no use for: whatever it holds,
    // the reply is read the same, and it is never the link.
    for (const auto* notes : { "", "null", "\"https://anymeansaudio.com/creme\"", "1", "[]", "{}" })
    {
        const auto answer = interpret (replyWithField ("notesUrl", notes));
        CHECK_MSG (answer.kind == Answer::Kind::release, "notesUrl: " << notes);
        CHECK (answer.release.downloadUrl == "https://downloads.anymeansaudio.com/w.exe");
    }

    // Not JSON, or not an object.
    for (const auto* garbage : { "", " ", "null", "true", "\"2.0.0\"", "[]", "[{\"ok\": true, \"latestVersion\": \"2.0.0\"}]", "{",
                                 "{\"ok\": true, \"latestVersion\": \"2.0.0\"", "<html><body>502 Bad Gateway</body></html>",
                                 "ok=true&latestVersion=2.0.0" })
        CHECK_MSG (fails (garbage), "accepted: " << garbage);

    CHECK (fails (juce::String::fromUTF8 ("\xef\xbb\xbf")));

    // A good object with something after it is not JSON either (juce::JSON would stop at the brace).
    const juce::String good (R"({"ok": true, "latestVersion": "2.0.0"})");
    CHECK (! fails (good + " \r\n\t"));
    CHECK (fails (good + "<html>502</html>"));
    CHECK (fails (good + good));
    CHECK (fails (good + "]"));
    CHECK (fails (good + " x"));

    CHECK (fails (juce::String::repeatedString ("\x01\x02", 500)));
}

PROREF_TEST (updateMissingFieldsLeaveTheReleaseWithoutThem)
{
    const auto bare = interpret (R"({"ok": true, "latestVersion": "2.0.0"})");
    CHECK (bare.kind == Answer::Kind::release);
    CHECK (bare.release.version == "2.0.0");
    CHECK (bare.release.product.isEmpty());
    CHECK (bare.release.message.isEmpty());
    CHECK (bare.release.downloadUrl.isEmpty());

    // Without this platform's installer (missing or null), no link at all: the product page the
    // store also gives is not used in its place, and the other platform's installer is not either.
    for (const auto* missing : { "", "null" })
    {
        const auto windows = interpretVersionReply (storeReply ("2.0.0", missing, "https://dl.anymeansaudio.com/m.pkg",
                                                                "https://anymeansaudio.com/creme"),
                                                    Platform::windows);
        CHECK (windows.kind == Answer::Kind::release);
        CHECK (windows.release.downloadUrl.isEmpty());

        const auto mac = interpretVersionReply (storeReply ("2.0.0", "https://downloads.anymeansaudio.com/w.exe", missing,
                                                            "https://anymeansaudio.com/creme"),
                                                Platform::macOS);
        CHECK (mac.kind == Answer::Kind::release);
        CHECK (mac.release.downloadUrl.isEmpty());
    }
}

PROREF_TEST (updateHugeOrDeepRepliesAreRefused)
{
    // A huge body, even a well-formed one, is refused without being read as JSON.
    const auto padding = juce::String::repeatedString (" ", 2 * 1024 * 1024);
    CHECK (fails ("{\"ok\": true, \"latestVersion\": \"2.0.0\"," + padding + "\"message\": null}"));
    CHECK (fails (juce::String::repeatedString ("A", maximumReplyBytes + 1)));

    // Just under the limit is fine.
    const auto small = "{\"ok\": true, \"latestVersion\": \"2.0.0\", \"pad\": \""
                       + juce::String::repeatedString ("x", maximumReplyBytes - 100) + "\"}";
    CHECK (small.getNumBytesAsUTF8() <= static_cast<size_t> (maximumReplyBytes));
    CHECK (interpret (small).kind == Answer::Kind::release);

    // Brackets nested thousands deep are refused before the parser goes down into them.
    CHECK (fails (juce::String::repeatedString ("[", 10000)));
    CHECK (fails ("{\"ok\": true, \"latestVersion\": \"2.0.0\", \"x\": " + juce::String::repeatedString ("[", 5000)
                  + juce::String::repeatedString ("]", 5000) + "}"));

    // Brackets inside a string are just text.
    CHECK (interpret ("{\"ok\": true, \"latestVersion\": \"2.0.0\", \"message\": \"[[[[[[[[[[[[{{{{{{{{{\"}").kind == Answer::Kind::release);
}

PROREF_TEST (updateServerTextIsMadeSafeToShow)
{
    // One line, single spaces, no control or invisible direction-changing characters.
    const auto messy = interpret (replyWithField ("message", "\"  Caf\\u00e9\\t2.0\\r\\n\\u0007is \\u202eout\\u202c\\u200b now  \""));
    CHECK (messy.release.message == juce::String::fromUTF8 ("Caf\xc3\xa9 2.0 is out now"));

    // A long message is cut at a word, with an ellipsis.
    const auto longText = juce::String::repeatedString ("word ", 100);
    const auto cut = interpret (replyWithField ("message", "\"" + longText + "\""));
    CHECK (cut.release.message.length() <= maximumMessageLength);
    CHECK (cut.release.message.endsWith (juce::String::fromUTF8 ("\xe2\x80\xa6")));
    CHECK (cut.release.message.startsWith ("word word"));

    const auto longProduct = interpret (replyWithField ("product", "\"" + juce::String::repeatedString ("Name", 30) + "\""));
    CHECK (longProduct.release.product.length() <= maximumProductLength);

    // An empty or blank message is no message.
    CHECK (interpret (replyWithField ("message", "\"   \"")).release.message.isEmpty());
}

//==============================================================================
PROREF_TEST (updateOnlySafeHttpsLinksAreKept)
{
    // (The rules for what a link is made of, on AnyMeans's own hosts: where a link may go has a test of its own.)
    for (const auto* good : { "https://anymeansaudio.com/creme", "https://dl.anymeansaudio.com/ProRef-0.10.2-macOS.pkg",
                              "https://downloads.anymeansaudio.com/ProRef%200.10.2.exe?x=1&y=2#top", "https://anymeansaudio.com",
                              "https://cdn.anymeansaudio.com/file.zip", "https://anymeansaudio.com/(1)/~me/a+b,c;d=e!'*@:",
                              "https://dl.anymeansaudio.com/a%2Fb%7e?q=%E2%80%A6#x" })
        CHECK_MSG (isSafeUrl (good), "refused: " << good);

    // Nothing a shell would expand: on Linux the link reaches the browser through /bin/sh, inside
    // double quotes, where "$(...)" and `...` run commands. Nor what macOS's NSURL may refuse.
    for (const auto* bad : { "https://anymeansaudio.com/$(reboot)", "https://anymeansaudio.com/$(rm$IFS-rf$IFS$HOME)",
                             "https://anymeansaudio.com/a$HOME", "https://anymeansaudio.com/`id`", "https://anymeansaudio.com/a[1]",
                             "https://anymeansaudio.com/a%", "https://anymeansaudio.com/a%2", "https://anymeansaudio.com/a%zz",
                             "https://anymeansaudio.com/a%%41", "https://anymeansaudio.com/a#b#c" })
        CHECK_MSG (! isSafeUrl (bad), "accepted: [" << bad << "]");

    // (An empty host, one with no dot or one that ends in '.', such as "https:///path",
    // "https://localhost/x" and "https://anymeansaudio.com./", is never one of AnyMeans's places
    // either, so the location rule refuses them too.)
    for (const auto* bad : { "", "http://anymeansaudio.com/creme", "HTTPS://anymeansaudio.com/creme", "javascript:alert(1)",
                             "file:///etc/passwd", "ftp://anymeansaudio.com/x", "data:text/html,hi", "smb://server/share",
                             "//anymeansaudio.com/creme", "anymeansaudio.com/creme", "https://", "https:///path",
                             " https://anymeansaudio.com/creme", "https://anymeansaudio.com/creme ", "https://anymeansaudio.com/cr eme",
                             "https://anymeansaudio.com/\ncreme", "https://anymeansaudio.com/\tx", "https://anymeansaudio.com/\rx",
                             "https://anymeansaudio.com/a\\b", "https://anymeansaudio.com\\@evil.com",
                             "https://anymeansaudio.com\"onclick", "https://anymeansaudio.com/<script>", "https://user@evil.com/",
                             "https://anymeansaudio.com:pass@evil.com/", "https://user@anymeansaudio.com/", "https://localhost/x",
                             "https://.anymeansaudio.com/", "https://anymeansaudio.com./", "https://-dl.anymeansaudio.com/",
                             "https://dl..anymeansaudio.com/", "https://anymeansaudio.com:/x", "https://anymeansaudio.com:8443/x",
                             "https://anymeansaudio.com:123456/x", "https://anymeansaudio.com:80a/x", "https://[::1]/x",
                             "https://dl_x.anymeansaudio.com/", "https://anymeansaudio.com/{x}", "https://anymeansaudio.com/a|b",
                             "https://anymeansaudio.com/a^b", "https://anymeansaudio.com/`" })
        CHECK_MSG (! isSafeUrl (bad), "accepted: [" << bad << "]");

    CHECK (! isSafeUrl (juce::String::fromUTF8 ("https://anymeans\xc3\xa4udio.com/")));     // not ASCII
    CHECK (! isSafeUrl (juce::String::fromUTF8 ("https://anymeansaudio.com/\xe2\x80\xae")));
    CHECK (! isSafeUrl (juce::String ("https://anymeansaudio.com/") + juce::String::charToString (0x7f)));

    // At most 2048 characters.
    const juce::String base ("https://anymeansaudio.com/");
    CHECK (isSafeUrl (base + juce::String::repeatedString ("a", maximumUrlLength - base.length())));
    CHECK (! isSafeUrl (base + juce::String::repeatedString ("a", maximumUrlLength - base.length() + 1)));
}

PROREF_TEST (updateLinksGoOnlyToAnyMeansOwnPlaces)
{
    // AnyMeans's site or any subdomain of it, any path.
    for (const auto* official : { "https://anymeansaudio.com/creme", "https://anymeansaudio.com", "https://anymeansaudio.com/",
                                  "https://dl.anymeansaudio.com/ProRef-2.0.0-macOS.pkg",
                                  "https://downloads.anymeansaudio.com/ProRef-2.0.0-Windows.exe",
                                  "https://eu.dl.anymeansaudio.com/x.zip", "https://AnyMeansAudio.COM/creme",
                                  "https://DL.ANYMEANSAUDIO.COM/ProRef.pkg", "https://anymeansaudio.com/a%2Fb?c=%20#d" })
        CHECK_MSG (isSafeUrl (official), "refused: " << official);

    // Anywhere else, however much like them it looks.
    for (const auto* elsewhere : { "https://anymeansaudio.com.evil.com/creme", "https://evilanymeansaudio.com/creme",
                                   "https://anymeansaudio.co/creme", "https://anymeansaudio.com:443/creme",
                                   "https://dl.anymeansaudio.com:8443/ProRef.pkg", "https://xn--anymeansudio-xyz.com/creme",
                                   "https://anymeansaudio.com@evil.com/", "https://evil.com/anymeansaudio.com",
                                   "https://evil.com/?https://anymeansaudio.com", "https://evil.com#.anymeansaudio.com",
                                   "https://store.anymeansaudio.com.example.net/creme", "https://example.com/ProRef.exe",
                                   // Not GitHub either, not even ProRef's own Releases page.
                                   "https://github.com/anymeansai/ProRef-plug-in/releases",
                                   "https://github.com/anymeansai/ProRef-plug-in/releases/latest",
                                   "https://github.com/anymeansai/ProRef-plug-in/releases/download/v0.2.0/ProRef-0.2.0-macOS.pkg",
                                   "https://GitHub.com/AnyMeansAI/creme-plug-in/releases/latest",
                                   "https://github.com/anymeansai/ProRef-plug-in/releasesX",
                                   "https://github.com/anymeansai/ProRef-plug-in/releases-evil",
                                   "https://github.com/anymeansai/ProRef-plug-in/releases.evil",
                                   "https://github.com/anymeansai/ProRef-plug-in", "https://github.com/anymeansai/ProRef-plug-in/issues",
                                   "https://github.com/anymeansai/Other", "https://github.com/anymeansai/Other/releases",
                                   "https://github.com/evil", "https://github.com/evil/ProRef-plug-in/releases",
                                   "https://github.com", "https://github.com/", "https://github.com?/anymeansai/ProRef-plug-in/releases",
                                   "https://github.com#/anymeansai/ProRef-plug-in/releases",
                                   "https://github.com:443/anymeansai/ProRef-plug-in/releases",
                                   "https://gist.github.com/anymeansai/ProRef-plug-in/releases",
                                   "https://www.github.com/anymeansai/ProRef-plug-in/releases",
                                   "https://github.com.evil.com/anymeansai/ProRef-plug-in/releases",
                                   "https://objects.githubusercontent.com/github-production-release-asset/1/ProRef.pkg",
                                   "https://raw.githubusercontent.com/anymeansai/ProRef-plug-in/main/ProRef.pkg",
                                   "https://anymeansai.github.io/ProRef-plug-in/releases" })
        CHECK_MSG (! isSafeUrl (elsewhere), "accepted: " << elsewhere);

    // An installer from anywhere else is left out, and nothing takes its place, not even AnyMeans's
    // own product page: no link (and the notice has no Download button).
    for (const auto platform : { Platform::windows, Platform::macOS })
    {
        const auto none = interpretVersionReply (storeReply ("2.0.0", "https://evil.example.com/ProRef-2.0.0-Windows.exe",
                                                             "https://github.com/anymeansai/Other/releases/download/v2/ProRef.pkg",
                                                             "https://anymeansaudio.com/creme"),
                                                 platform);
        CHECK (none.kind == Answer::Kind::release);
        CHECK (none.release.downloadUrl.isEmpty());
    }

    const auto lookalike = interpretVersionReply (storeReply ("2.0.0", "https://anymeansaudio.com.evil.com/ProRef.exe",
                                                              "https://dl.anymeansaudio.com/ProRef.pkg",
                                                              "https://github.com/anymeansai/ProRef-plug-in/releases"),
                                                  Platform::windows);
    CHECK (lookalike.kind == Answer::Kind::release);
    CHECK (lookalike.release.downloadUrl.isEmpty());

    // An installer on GitHub, even ProRef's own Releases, is not AnyMeans's site either: no link at all.
    for (const auto platform : { Platform::windows, Platform::macOS })
    {
        const auto fromGitHub = interpretVersionReply (storeReply ("2.0.0",
                                                                   "https://github.com/anymeansai/ProRef-plug-in/releases/download/v2.0.0/ProRef-2.0.0-Windows.exe",
                                                                   "https://github.com/anymeansai/ProRef-plug-in/releases/download/v2.0.0/ProRef-2.0.0-macOS.pkg",
                                                                   "https://anymeansaudio.com/creme"),
                                                       platform);
        CHECK (fromGitHub.kind == Answer::Kind::release);
        CHECK (fromGitHub.release.downloadUrl.isEmpty());
    }
}

PROREF_TEST (updateOfficialLinksAreKnownInEveryLocale)
{
    // A host that calls setlocale (LC_ALL, "") (Qt and GTK hosts on Linux do) in a Turkish or
    // Azerbaijani locale makes the C library's case functions turn 'I' into a dotless 'ı' and 'i' into
    // 'İ', so a comparison "in any case" made with them no longer finds "DL.ANYMEANSAUDIO.COM" to be
    // dl.anymeansaudio.com.
    // Where such a locale is installed, the same links must be kept, and the same ones refused.
    const std::string before (std::setlocale (LC_CTYPE, nullptr));
    auto tried = 0;

    for (const auto* locale : { "tr_TR.UTF-8", "tr_TR.utf8", "az_AZ.UTF-8", "az_AZ.utf8" })
    {
        if (std::setlocale (LC_CTYPE, locale) == nullptr)
            continue;

        ++tried;

        for (const auto* official : { "https://DL.ANYMEANSAUDIO.COM/ProRef.pkg", "https://AnyMeansAudio.COM/creme",
                                      "https://ANYMEANSAUDIO.COM/CREME", "https://dl.anymeansaudio.com/ProRef.pkg",
                                      "https://Downloads.AnyMeansAudio.Com/ProRef-Windows.exe" })
            CHECK_MSG (isSafeUrl (official), "refused in " << locale << ": " << official);

        for (const auto* elsewhere : { "https://GITHUB.COM/ANYMEANSAI/CREME-PLUG-IN/RELEASES", "https://EVIL.COM/anymeansaudio.com",
                                       "https://ANYMEANSAUDIO.COM.EVIL.COM/creme", "https://EVILANYMEANSAUDIO.COM/creme" })
            CHECK_MSG (! isSafeUrl (elsewhere), "accepted in " << locale << ": " << elsewhere);
    }

    std::setlocale (LC_CTYPE, before.c_str());

    if (tried == 0)
        std::printf ("    note: no Turkish or Azerbaijani locale here, so upper-case links in one were not tried\n");
}

PROREF_TEST (updateUnsafeInstallerLinksGiveNoLink)
{
    // This platform's installer is not https: no link, though the product page is a good one.
    const auto windows = interpretVersionReply (storeReply ("2.0.0", "http://downloads.anymeansaudio.com/ProRef.exe",
                                                            "https://dl.anymeansaudio.com/m.pkg", "https://anymeansaudio.com/creme"),
                                                Platform::windows);
    CHECK (windows.kind == Answer::Kind::release);
    CHECK (windows.release.downloadUrl.isEmpty());

    const auto mac = interpretVersionReply (storeReply ("2.0.0", "https://downloads.anymeansaudio.com/w.exe", "javascript:alert(1)",
                                                        "https://anymeansaudio.com/creme"),
                                            Platform::macOS);
    CHECK (mac.kind == Answer::Kind::release);
    CHECK (mac.release.downloadUrl.isEmpty());
}

PROREF_TEST (updateRequestGoesToTheStoresOneAddress)
{
    // The request itself: the store's address and the product, nothing else.
    CHECK (versionRequestUrl ("https://store.anymeansaudio.com", "prod_VogR9uRJf6XFHl")
           == "https://store.anymeansaudio.com/api/version?product=prod_VogR9uRJf6XFHl");

    // And the plug-in's own: the one store address, for this product.
    CHECK (juce::String (proref::licensing::config::serverBaseUrl) == "https://store.anymeansaudio.com");
    CHECK (versionRequestUrl (proref::licensing::config::serverBaseUrl, proref::licensing::config::productId)
           == "https://store.anymeansaudio.com/api/version?product=prod_VogR9uRJf6XFHl");
}
