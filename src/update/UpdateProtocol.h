#pragma once

#include <juce_core/juce_core.h>

#include <optional>

namespace proref::update
{

/** What came back for one request. */
struct Response
{
    bool reached = false;       // false: no connection, cancelled, too slow or too long (then nothing else is set)
    int status = 0;             // the HTTP status
    juce::String body;          // the body, as text
};

/** The path on the store: GET {serverBaseUrl}/api/version?product=<productId>. */
inline constexpr const char* versionPath = "/api/version";

/** The whole request: the store's address and the product ID, nothing else. */
juce::String versionRequestUrl (const juce::String& serverBaseUrl, const juce::String& productId);

/** Replies longer than this are not read. The store's are a few hundred bytes. */
inline constexpr int maximumReplyBytes = 16 * 1024;

/** Which of the store's download links is this computer's: downloadUrlMac on a Mac, downloadUrl elsewhere. */
enum class Platform { macOS, windows, other };     // (not "linux": a macro on some compilers)

Platform thisPlatform() noexcept;

/** The newest release, as the store describes it, made safe to show and to open.

    downloadUrl is the only link the notice ever opens: without it, there is no Download button.
    (The store's "notesUrl", the product's page, is never opened, kept or shown.)
*/
struct Release
{
    juce::String version;       // "0.10.2": a version (see parseVersion)
    juce::String product;       // the store's name for it, one line, or empty
    juce::String message;       // the store's own text for the notice, one line, or empty
    juce::String downloadUrl;   // this platform's installer, if it passes isSafeUrl(), or empty

    bool operator== (const Release& other) const noexcept
    {
        return version == other.version && product == other.product && message == other.message
            && downloadUrl == other.downloadUrl;
    }

    bool operator!= (const Release& other) const noexcept   { return ! operator== (other); }
};

/** What a reply says. */
struct Answer
{
    enum class Kind
    {
        failed,         // offline, a status other than 200, not JSON, "ok" not true, a field of the wrong type...: ignored
        noRelease,      // "latestVersion": null
        release         // "latestVersion" is a version
    };

    Kind kind = Kind::failed;
    Release release;            // with Kind::release
};

/** Reads the store's reply:

        {"ok": true, "product": "ProRef", "latestVersion": "0.10.2" | null,
         "downloadUrl": "https://…", "downloadUrlMac": "https://…", "notesUrl": "https://…", "message": "…" | null}

    It must be a 200 with a JSON object of at most maximumReplyBytes, nested no deeper than a few levels,
    with "ok": true and "latestVersion" present. "latestVersion" must be null or a version; "product",
    "message" and the two download links may be missing or null, and otherwise must be strings. Of the
    links, only this platform's is kept (downloadUrlMac on a Mac, downloadUrl, the Windows installer, on
    Windows; a build for any other system has none), and only if it is a safe one (see isSafeUrl):
    otherwise there is none, and so no Download button. "notesUrl", like any other field, is not read.
*/
Answer interpretVersionReply (const Response&, Platform = thisPlatform());

/** Whether a link from the store may be opened: https://, a host name alone (no user name or
    password, no port), at most maximumUrlLength characters, and only the characters a URL is made of
    (no spaces, no control characters, no quotes, no backslashes, nothing outside ASCII), less '$' (a
    shell would expand it: Linux opens links through /bin/sh) and '[' ']'; every '%' an escape of two
    hex digits, and at most one '#'.

    And it must go to AnyMeans's own site (licensing/LicenseConfig.h), nowhere else: officialDomain
    (anymeansaudio.com) or any subdomain of it, compared in any case (of the letters A to Z, whatever
    the locale), any path.
*/
bool isSafeUrl (const juce::String&);

inline constexpr int maximumUrlLength = 2048;

/** The store's text, made safe to show: one line, runs of white space and control characters made
    single spaces, at most maximumLength characters (cut at a word, with an ellipsis).
*/
juce::String oneLine (const juce::String&, int maximumLength);

inline constexpr int maximumMessageLength = 140;
inline constexpr int maximumProductLength = 40;

} // namespace proref::update
