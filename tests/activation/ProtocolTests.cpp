// The requests the plug-in sends and what it makes of each of the store's replies.

#include "Support.h"

using namespace activationtest;

namespace
{
    const auto key = makeKey (20);
    const auto machine = testMachineId();

    Result activationResult (const Reply& reply)
    {
        return interpretActivationReply (reply, key, machine, testKeys().terms());
    }

    juce::String support()  { return config::supportEmail; }
}

PROREF_TEST (requestBodiesAreTheStoresShape)
{
    const auto activation = juce::JSON::parse (activationRequestBody (key, machine, config::productId));
    CHECK (activation.isObject());
    CHECK (activation.getDynamicObject()->getProperties().size() == 3);
    CHECK (activation["key"].toString() == key);
    CHECK (activation["machineId"].toString() == machine);
    CHECK (activation["productId"].toString() == config::productId);

    const auto deactivation = juce::JSON::parse (deactivationRequestBody (key, machine));
    CHECK (deactivation.isObject());
    CHECK (deactivation.getDynamicObject()->getProperties().size() == 2);
    CHECK (deactivation["key"].toString() == key);
    CHECK (deactivation["machineId"].toString() == machine);

    // One line of JSON, the fields in this order.
    CHECK (activationRequestBody ("K", "M", "P") == R"({"key": "K", "machineId": "M", "productId": "P"})");
    CHECK (deactivationRequestBody ("K", "M") == R"({"key": "K", "machineId": "M"})");
}

PROREF_TEST (replyActivated200Signed)
{
    const auto result = activationResult (activatedReply (key, machine));
    CHECK (result.outcome == Outcome::activated);
    CHECK (result.succeeded());
    CHECK (result.message.isEmpty());
    CHECK (result.licence.key == key);
    CHECK (result.licence.token == juce::String::repeatedString ("3f", 32));
    CHECK (result.licence.license == makeLicence (key, machine));
    CHECK (checkLicence (result.licence, machine, testKeys().terms()) == LicenceProblem::none);

    // The same machine activating again.
    CHECK (activationResult (activatedReply (key, machine, true, testKeys(), true)).outcome == Outcome::activated);

    // The fields in another order, with white space: still the store's JSON.
    const auto license = makeLicence (key, machine);
    const auto spaced = rawReply (200, "{\n  \"signature\" : \"" + testKeys().sign (license) + "\",\n  \"license\": \""
                                           + license + "\", \"ok\" : true }");
    CHECK (activationResult (spaced).outcome == Outcome::activated);
    CHECK (activationResult (spaced).licence.token.isEmpty());
}

PROREF_TEST (replyActivated200ButUnsignedIsAFailure)
{
    // The store has no signing key: license and signature are left out. Not activated.
    const auto result = activationResult (activatedReply (key, machine, false));
    CHECK (result.outcome == Outcome::unverified);
    CHECK (! result.succeeded());
    CHECK (result.message.contains (support()));

    // Signed with another key, or for another computer, product or key: the same.
    const TestKeyPair otherKeys (0x33);
    CHECK (activationResult (activatedReply (key, machine, true, otherKeys)).outcome == Outcome::unverified);
    CHECK (activationResult (activatedReply (makeKey (21), machine)).outcome == Outcome::unverified);
    CHECK (activationResult (activatedReply (key, testMachineId ("elsewhere"))).outcome == Outcome::unverified);

    // Only one of the two, or not strings.
    auto* onlyLicense = new juce::DynamicObject();
    onlyLicense->setProperty ("ok", true);
    onlyLicense->setProperty ("license", makeLicence (key, machine));
    CHECK (activationResult (rawReply (200, jsonOf (juce::var (onlyLicense)))).outcome == Outcome::unverified);

    auto* numbers = new juce::DynamicObject();
    numbers->setProperty ("ok", true);
    numbers->setProperty ("license", 1);
    numbers->setProperty ("signature", 2);
    CHECK (activationResult (rawReply (200, jsonOf (juce::var (numbers)))).outcome == Outcome::unverified);

    // A bad signature.
    const auto license = makeLicence (key, machine);
    auto* badSignature = new juce::DynamicObject();
    badSignature->setProperty ("ok", true);
    badSignature->setProperty ("license", license);
    badSignature->setProperty ("signature", testKeys().sign (license + "x"));
    CHECK (activationResult (rawReply (200, jsonOf (juce::var (badSignature)))).outcome == Outcome::unverified);
}

PROREF_TEST (replyActivated200UnreadableIsAServerError)
{
    // A 200 that is not the store's {"ok": true}: a captive portal's sign-in page, an empty body,
    // "ok" missing or false or not a boolean.
    for (const auto& body : { juce::String ("<html><body>Sign in to the hotel Wi-Fi</body></html>"),
                              juce::String(), juce::String ("null"), juce::String ("[]"), juce::String ("\"ok\""),
                              juce::String ("{\"license\":\"x\"}"), juce::String ("{\"ok\":false}"),
                              juce::String ("{\"ok\":\"true\"}"), juce::String ("{\"ok\":1}"), juce::String ("{\"ok\":true") })
    {
        const auto result = activationResult (rawReply (200, body));
        CHECK_MSG (result.outcome == Outcome::serverError, body);
        CHECK (result.status == 200);
        CHECK (result.message == messages::serverError (200));
    }

    CHECK (messages::serverError (200) == "Something went wrong (code 200). Try again, or contact " + support() + ".");
}

PROREF_TEST (reply403ShowsTheStoresText)
{
    for (const auto& [code, text] : { std::pair ("invalid_key", invalidKeyText()),
                                      std::pair ("unknown_key", unknownKeyText()),
                                      std::pair ("wrong_product", wrongProductText()) })
    {
        const auto result = activationResult (failureReply (403, code, text));
        CHECK (result.outcome == Outcome::rejected);
        CHECK (result.status == 403);
        CHECK_MSG (result.message == text, result.message);
    }

    // Without text, the plug-in's own; text without a full stop gets one.
    CHECK (activationResult (failureReply (403, "invalid_key", {})).message
           == juce::String::fromUTF8 ("That key isn\xe2\x80\x99t valid for this product."));
    CHECK (activationResult (failureReply (403, "invalid_key", "Nope")).message == "Nope.");

    // The store's text is shown on one line and cut to a sensible length.
    const auto noisy = activationResult (failureReply (403, "invalid_key", "Bad\nkey\t\tthere"));
    CHECK (noisy.message == "Bad key there.");

    const auto longText = activationResult (failureReply (403, "invalid_key", juce::String::repeatedString ("word ", 100)));
    CHECK (longText.message.length() <= 202);
    CHECK (longText.message.endsWith (juce::String::fromUTF8 ("\xe2\x80\xa6")));

    // A 403 that is not the store's (a firewall's page): says nothing about the key.
    const auto firewall = activationResult (rawReply (403, "<html>Access denied | Cloudflare</html>"));
    CHECK (firewall.outcome == Outcome::serverError);
    CHECK (firewall.message == messages::serverError (403));
}

PROREF_TEST (reply409ShowsTheStoresTextAndTheAdvice)
{
    // One machine per key: the store's text today, word for word, is the message shown. It already
    // names the support address, so the advice is not added.
    const auto oneMachine = activationResult (failureReply (409, "activation_limit", limitTextOneMachine()));
    CHECK (oneMachine.outcome == Outcome::limitReached);
    CHECK (oneMachine.status == 409);
    CHECK (oneMachine.message == limitTextOneMachine());
    CHECK (oneMachine.message == "This key is already active on another machine. Deactivate it there first "
                                 "(or write to support@anymeansaudio.com).");

    // Exactly as the store sends it (compact JSON, from JSON.stringify).
    const auto raw = activationResult (rawReply (409, "{\"ok\":false,\"code\":\"activation_limit\",\"error\":\"This key is already "
                                                      "active on another machine. Deactivate it there first (or write to "
                                                      "support@anymeansaudio.com).\"}"));
    CHECK (raw.outcome == Outcome::limitReached);
    CHECK (raw.message == limitTextOneMachine());

    // The plug-in shows whatever the store says: its text for a higher limit too, as it is.
    const auto result = activationResult (failureReply (409, "activation_limit", limitText()));
    CHECK (result.outcome == Outcome::limitReached);
    CHECK (result.status == 409);
    CHECK (result.message == limitText());

    // A text without it gets the advice.
    CHECK (activationResult (failureReply (409, "activation_limit", limitTextWithoutAdvice())).message
           == limitTextWithoutAdvice() + " Deactivate it on the other computer, or contact " + support() + ".");

    CHECK (activationResult (failureReply (409, "activation_limit", {})).message.endsWith (messages::limitReachedAdvice()));
    CHECK (activationResult (rawReply (409, "Conflict")).outcome == Outcome::serverError);
}

PROREF_TEST (replyOtherStatusesAreServerErrors)
{
    for (const auto status : { 400, 404, 405, 500, 502, 503, 301, 302, 201, 204 })
    {
        for (const auto& reply : { failureReply (status, "bad_request", "Bad request"), rawReply (status, "oops"), rawReply (status, {}) })
        {
            const auto result = activationResult (reply);
            CHECK_MSG (result.outcome == Outcome::serverError, status);
            CHECK (result.status == status);
            CHECK (result.message == "Something went wrong (code " + juce::String (status) + "). Try again, or contact " + support() + ".");
        }
    }

    const auto tooMany = activationResult (rawReply (429, "{\"ok\":false,\"code\":\"rate_limited\",\"error\":\"Slow down\"}"));
    CHECK (tooMany.outcome == Outcome::serverError);
    CHECK (tooMany.message == "Something went wrong (code 429). Try again, or contact " + support() + ". Too many attempts; wait a minute.");
}

PROREF_TEST (replyOfflineOrTimedOut)
{
    const auto result = activationResult (offlineReply());
    CHECK (result.outcome == Outcome::offline);
    CHECK (result.message == juce::String::fromUTF8 ("Couldn\xe2\x80\x99t reach the server \xe2\x80\x94 check your connection and try again."));
    CHECK (interpretDeactivationReply (offlineReply()).outcome == Outcome::offline);
}

PROREF_TEST (replyDeactivation)
{
    CHECK (interpretDeactivationReply (deactivatedReply()).outcome == Outcome::deactivated);

    // This computer no longer holds the key: there is nothing left to free.
    CHECK (interpretDeactivationReply (failureReply (403, "not_active_here", "This computer isn't activated with that key."))
               .outcome == Outcome::deactivated);

    // Any other refusal leaves the licence here, with the store's text.
    const auto refused = interpretDeactivationReply (failureReply (403, "invalid_key", invalidKeyText()));
    CHECK (refused.outcome == Outcome::rejected);
    CHECK (refused.message == invalidKeyText());

    for (const auto& reply : { rawReply (200, "<html>portal</html>"), rawReply (200, "{\"ok\":false}"), rawReply (200, {}),
                               rawReply (403, "<html>Access denied</html>"), rawReply (403, "{\"ok\":false,\"code\":\"x\"}"),
                               failureReply (400, "bad_request", "Bad request"), rawReply (500, "oops"), rawReply (404, {}) })
    {
        const auto result = interpretDeactivationReply (reply);
        CHECK_MSG (! result.succeeded(), reply.status << " " << reply.body);
        CHECK (result.outcome == Outcome::serverError);
        CHECK (result.message == messages::serverError (reply.status));
    }
}
