#include "UpdateProtocol.h"

#include "Version.h"
#include "licensing/LicenseConfig.h"

#include <initializer_list>

namespace proref::update
{
namespace
{
    constexpr int maximumNesting = 8;       // the reply is one flat object: room to spare

    /** True if the brackets in the text, outside its strings, never go deeper than the limit (the JSON
        parser goes down one level of the stack for each, so a reply made of nothing but brackets
        could otherwise run a worker thread's small stack out), and nothing but white space follows
        the bracket that closes the outermost one (juce::JSON stops reading there and would take
        "{...}<html>..." as good JSON).
    */
    bool isOneShallowValue (const juce::String& text, int limit)
    {
        auto depth = 0;
        auto inString = false, escaped = false, closed = false;

        for (auto c : text)
        {
            if (closed)
            {
                if (! juce::CharacterFunctions::isWhitespace (c))
                    return false;
            }
            else if (inString)
            {
                if (escaped)            escaped = false;
                else if (c == '\\')     escaped = true;
                else if (c == '"')      inString = false;
            }
            else if (c == '"')
            {
                inString = true;
            }
            else if (c == '[' || c == '{')
            {
                if (++depth > limit)
                    return false;
            }
            else if (c == ']' || c == '}')
            {
                closed = (--depth == 0);
            }
        }

        return true;
    }

    /** A field that may be missing or null, and is otherwise a string. */
    struct Field
    {
        bool wrongType = false;
        juce::String text;
    };

    Field optionalString (const juce::DynamicObject& object, const char* name)
    {
        Field field;

        if (! object.hasProperty (name))
            return field;

        const auto& value = object.getProperty (name);

        if (value.isString())
            field.text = value.toString();
        else if (! value.isVoid())          // JSON's null
            field.wrongType = true;

        return field;
    }

    bool isInvisibleControl (juce::juce_wchar c) noexcept
    {
        // Zero-width characters and the ones that turn the direction of the text round, which could
        // make a message read differently from what it says.
        return (c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) || (c >= 0x2066 && c <= 0x2069)
            || c == 0xfeff;
    }

    bool isUrlCharacter (juce::juce_wchar c) noexcept
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            return true;

        // RFC 3986's unreserved and reserved characters, and the percent of an escape, less three:
        // '$', because on Linux the link reaches the browser through /bin/sh inside double quotes
        // (juce::Process::openDocument), where "$(...)" would run a command; and '[' and ']', which
        // belong only round an IPv6 address (never allowed here) and can make macOS's NSURL refuse
        // the link, so that Download would do nothing.
        for (const auto* p = "-._~:/?#@!&'()*+,;=%"; *p != 0; ++p)
            if (c == static_cast<juce::juce_wchar> (*p))
                return true;

        return false;
    }

    bool isHexDigit (char c) noexcept
    {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    /** Every '%' starts an escape of two hex digits, and there is at most one '#': a link that every
        system's URL parser takes as it is. (Only for text already known to be ASCII.)
    */
    bool isWellFormed (const char* url) noexcept
    {
        auto fragments = 0;

        for (const auto* p = url; *p != 0; ++p)
        {
            if (*p == '%' && ! (isHexDigit (p[1]) && isHexDigit (p[2])))    // (a 0 ends the test at p[1])
                return false;

            if (*p == '#' && ++fragments > 1)
                return false;
        }

        return true;
    }

    bool isHostCharacter (juce::juce_wchar c) noexcept
    {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    }

    /** The text with 'A' to 'Z' made lower case and nothing else changed, whatever the locale.
        (juce::String's toLowerCase and ...IgnoreCase go through the C library's towlower and
        towupper, which follow the host's locale: in a Turkish or Azerbaijani one, 'I' becomes a
        dotless 'ı', and "ANYMEANSAUDIO.COM" would no longer be anymeansaudio.com.)
    */
    juce::String asciiLowerCase (const juce::String& text)
    {
        juce::String lower;
        lower.preallocateBytes (text.getNumBytesAsUTF8());

        for (auto c : text)
            lower += (c >= 'A' && c <= 'Z') ? static_cast<juce::juce_wchar> (c - 'A' + 'a') : c;

        return lower;
    }

    /** Whether a link's host is AnyMeans's own site (licensing/LicenseConfig.h) or a subdomain of
        it, in any case. (The host is a well-formed one, which is checked first.)
    */
    bool isOfficialHost (const juce::String& host)
    {
        // Compared in any case (ASCII only: see asciiLowerCase).
        const auto name = asciiLowerCase (host);
        const auto domain = asciiLowerCase (licensing::config::officialDomain);

        return name == domain || name.endsWith ("." + domain);
    }
}

//==============================================================================
juce::String versionRequestUrl (const juce::String& serverBaseUrl, const juce::String& productId)
{
    return juce::URL (serverBaseUrl + versionPath).withParameter ("product", productId).toString (true);
}

Platform thisPlatform() noexcept
{
   #if JUCE_MAC
    return Platform::macOS;
   #elif JUCE_WINDOWS
    return Platform::windows;
   #else
    return Platform::other;
   #endif
}

//==============================================================================
bool isSafeUrl (const juce::String& url)
{
    constexpr int schemeLength = 8;     // "https://"

    if (url.length() > maximumUrlLength || ! url.startsWith ("https://"))
        return false;

    for (auto c : url)
        if (! isUrlCharacter (c))
            return false;

    if (! isWellFormed (url.toRawUTF8()))
        return false;

    const auto rest = url.substring (schemeLength);
    const auto hostEnd = rest.indexOfAnyOf ("/?#");
    const auto host = hostEnd < 0 ? rest : rest.substring (0, hostEnd);

    // A host name alone: no "user:password@" in front of it, which could make a link look as if it
    // went somewhere it does not, and no port (AnyMeans's places need none).
    if (host.containsAnyOf ("@:"))
        return false;

    // (An empty host, one with no dot and one that ends in '.' can be none of AnyMeans's places
    // either, so isOfficialHost would refuse them too: those three tests are a second line, in
    // case the places in LicenseConfig.h are ever changed.)
    if (host.isEmpty() || ! host.containsChar ('.') || host.startsWithChar ('.') || host.endsWithChar ('.')
        || host.startsWithChar ('-') || host.contains (".."))
        return false;

    for (auto c : host)
        if (! isHostCharacter (c))
            return false;

    return isOfficialHost (host);
}

juce::String oneLine (const juce::String& text, int maximumLength)
{
    juce::String clean;

    for (auto c : text)
    {
        if (isInvisibleControl (c))
            continue;

        clean += juce::String::charToString (juce::CharacterFunctions::isWhitespace (c) || c < 0x20 || (c >= 0x7f && c < 0xa0)
                                                 ? static_cast<juce::juce_wchar> (' ') : c);
    }

    clean = clean.trim();

    while (clean.contains ("  "))
        clean = clean.replace ("  ", " ");

    if (clean.length() > maximumLength)
    {
        clean = clean.substring (0, maximumLength - 1);

        if (const auto space = clean.lastIndexOfChar (' '); space > maximumLength / 2)
            clean = clean.substring (0, space);

        clean = clean.trimEnd() + juce::String::fromUTF8 ("\xe2\x80\xa6");
    }

    return clean;
}

//==============================================================================
Answer interpretVersionReply (const Response& response, Platform platform)
{
    const Answer failed;

    if (! response.reached || response.status != 200
        || response.body.getNumBytesAsUTF8() > static_cast<size_t> (maximumReplyBytes)
        || ! isOneShallowValue (response.body, maximumNesting))
        return failed;

    juce::var parsed;

    if (! juce::JSON::parse (response.body, parsed).wasOk() || ! parsed.isObject())
        return failed;

    const auto* object = parsed.getDynamicObject();

    if (object == nullptr)
        return failed;

    const auto& ok = object->getProperty ("ok");

    if (! ok.isBool() || ! static_cast<bool> (ok) || ! object->hasProperty ("latestVersion"))
        return failed;

    const auto& latest = object->getProperty ("latestVersion");

    if (! latest.isVoid() && ! latest.isString())
        return failed;

    const auto product = optionalString (*object, "product");
    const auto message = optionalString (*object, "message");
    const auto download = optionalString (*object, "downloadUrl");
    const auto downloadMac = optionalString (*object, "downloadUrlMac");

    for (const auto* field : { &product, &message, &download, &downloadMac })
        if (field->wrongType)
            return failed;

    Answer answer;
    answer.kind = Answer::Kind::noRelease;

    // No release yet, or a number that cannot be compared with this one's: nothing to tell.
    if (latest.isVoid() || ! parseVersion (latest.toString()).has_value())
        return answer;

    // This platform's installer, and nothing in its place: no link, no Download button. downloadUrl
    // is the Windows installer, so a build for any other system (Linux) has none.
    const Field none;
    const auto& link = platform == Platform::macOS ? downloadMac
                     : platform == Platform::windows ? download
                     : none;

    answer.kind = Answer::Kind::release;
    answer.release.version = latest.toString().trim();
    answer.release.product = oneLine (product.text, maximumProductLength);
    answer.release.message = oneLine (message.text, maximumMessageLength);
    answer.release.downloadUrl = isSafeUrl (link.text) ? link.text : juce::String();
    return answer;
}

} // namespace proref::update
