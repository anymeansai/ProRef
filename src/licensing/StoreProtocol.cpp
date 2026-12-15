#include "StoreProtocol.h"

#include "LicenseConfig.h"

namespace proref::licensing
{
namespace
{
    constexpr int maximumServerTextLength = 200;     // characters of the store's own message that are shown

    juce::String support()
    {
        return juce::String (config::supportEmail);
    }

    /** The store's own JSON reply, or an empty var if the body is not a JSON object. */
    juce::var parseReply (const juce::String& body)
    {
        juce::var parsed;

        if (juce::JSON::parse (body, parsed).wasOk() && parsed.isObject())
            return parsed;

        return {};
    }

    bool isTrue (const juce::var& value)    { return value.isBool() && static_cast<bool> (value); }
    bool isFalse (const juce::var& value)   { return value.isBool() && ! static_cast<bool> (value); }

    juce::String stringProperty (const juce::var& object, const char* name)
    {
        const auto value = object.getProperty (name, {});
        return value.isString() ? value.toString() : juce::String();
    }

    /** The store's message, made safe to show: one line, of a sensible length. */
    juce::String serverText (const juce::var& reply)
    {
        auto text = stringProperty (reply, "error");
        juce::String clean;

        for (auto c : text)
            clean += juce::String::charToString (juce::CharacterFunctions::isWhitespace (c) || c < 0x20 || c == 0x7f ? ' ' : c);

        clean = clean.trim();

        while (clean.contains ("  "))
            clean = clean.replace ("  ", " ");

        if (clean.length() > maximumServerTextLength)
        {
            clean = clean.substring (0, maximumServerTextLength);

            if (const auto space = clean.lastIndexOfChar (' '); space > maximumServerTextLength / 2)
                clean = clean.substring (0, space);

            clean = clean.trimEnd() + juce::String::fromUTF8 ("\xe2\x80\xa6");
        }

        return clean;
    }

    /** A failure the store itself reported: {"ok": false, "code", "error"}. */
    bool isStoreFailure (const juce::var& reply)
    {
        return reply.isObject() && isFalse (reply.getProperty ("ok", {}));
    }

    Result failure (Outcome outcome, int status, const juce::String& message)
    {
        Result result;
        result.outcome = outcome;
        result.status = status;
        result.message = message;
        return result;
    }

    Result serverFailure (int status)
    {
        return failure (Outcome::serverError, status, messages::serverError (status));
    }

    juce::String withFullStop (const juce::String& text)
    {
        const auto last = text.getLastCharacter();
        return last == '.' || last == '!' || last == '?' || last == 0x2026 ? text : text + ".";
    }
}

//==============================================================================
namespace messages
{
    juce::String invalidKey()
    {
        // The store's own wording.
        return juce::String::fromUTF8 ("That license key isn\xe2\x80\x99t valid \xe2\x80\x94 check for typos and try again.");
    }

    juce::String offline()
    {
        return juce::String::fromUTF8 ("Couldn\xe2\x80\x99t reach the server \xe2\x80\x94 check your connection and try again.");
    }

    juce::String serverError (int status)
    {
        const auto message = "Something went wrong (code " + juce::String (status) + "). Try again, or contact " + support() + ".";

        // Rate limited: the same message, and what to do about it (docs/TODO.md).
        return status == 429 ? message + " Too many attempts; wait a minute." : message;
    }

    juce::String unverified()
    {
        return juce::String::fromUTF8 ("The licence from the server couldn\xe2\x80\x99t be checked. Try again, or contact ")
               + support() + ".";
    }

    juce::String noMachineId()
    {
        return juce::String::fromUTF8 ("This computer\xe2\x80\x99s ID couldn\xe2\x80\x99t be read. Contact ") + support() + ".";
    }

    juce::String limitReachedAdvice()
    {
        return "Deactivate it on the other computer, or contact " + support() + ".";
    }
}

//==============================================================================
juce::String activationRequestBody (const juce::String& key, const juce::String& machineId, const juce::String& productId)
{
    auto* body = new juce::DynamicObject();
    body->setProperty ("key", key);
    body->setProperty ("machineId", machineId);
    body->setProperty ("productId", productId);
    return juce::JSON::toString (juce::var (body), true);
}

juce::String deactivationRequestBody (const juce::String& key, const juce::String& machineId)
{
    auto* body = new juce::DynamicObject();
    body->setProperty ("key", key);
    body->setProperty ("machineId", machineId);
    return juce::JSON::toString (juce::var (body), true);
}

//==============================================================================
Result interpretActivationReply (const Reply& reply, const juce::String& key, const juce::String& machineId,
                                 const LicenceTerms& terms)
{
    if (! reply.reached)
        return failure (Outcome::offline, 0, messages::offline());

    const auto status = reply.status;
    const auto parsed = parseReply (reply.body);

    if (status == 200)
    {
        // A 200 that is not the store's {"ok": true} (a captive portal's page, say) is not an activation.
        if (! (parsed.isObject() && isTrue (parsed.getProperty ("ok", {}))))
            return serverFailure (status);

        const auto license = parsed.getProperty ("license", {});
        const auto signature = parsed.getProperty ("signature", {});

        // Without a signed licence (the store has no signing key) this computer is not activated.
        if (! license.isString() || ! signature.isString()
            || checkLicence (license.toString(), signature.toString(), key, machineId, terms) != LicenceProblem::none)
            return failure (Outcome::unverified, status, messages::unverified());

        Result result;
        result.outcome = Outcome::activated;
        result.status = status;
        result.licence.key = key;
        result.licence.token = stringProperty (parsed, "activationToken");
        result.licence.license = license.toString();
        result.licence.signature = signature.toString();
        return result;
    }

    // The store's own refusals carry text to show. The same statuses from anything else (a
    // firewall's page, say) say nothing about the key.
    if ((status == 403 || status == 409) && isStoreFailure (parsed))
    {
        const auto text = serverText (parsed);

        if (status == 403)
            return failure (Outcome::rejected, status,
                            text.isNotEmpty() ? withFullStop (text) : juce::String::fromUTF8 ("That key isn\xe2\x80\x99t valid for this product."));

        // The store's own text already says what to do (it names the support address); add the
        // advice only when it does not, so the message never says it twice.
        if (text.containsIgnoreCase (support()))
            return failure (Outcome::limitReached, status, withFullStop (text));

        return failure (Outcome::limitReached, status,
                        (text.isNotEmpty() ? withFullStop (text) : juce::String ("This key is already active on as many computers as it allows."))
                            + " " + messages::limitReachedAdvice());
    }

    return serverFailure (status);
}

Result interpretDeactivationReply (const Reply& reply)
{
    if (! reply.reached)
        return failure (Outcome::offline, 0, messages::offline());

    const auto status = reply.status;
    const auto parsed = parseReply (reply.body);

    const auto done = [status]
    {
        Result result;
        result.outcome = Outcome::deactivated;
        result.status = status;
        return result;
    };

    if (status == 200 && parsed.isObject() && isTrue (parsed.getProperty ("ok", {})))
        return done();

    if (status == 403 && isStoreFailure (parsed))
    {
        // This computer no longer holds the key: there is nothing left to free.
        if (stringProperty (parsed, "code") == "not_active_here")
            return done();

        if (const auto text = serverText (parsed); text.isNotEmpty())
            return failure (Outcome::rejected, status, withFullStop (text));
    }

    return serverFailure (status);
}

} // namespace proref::licensing
