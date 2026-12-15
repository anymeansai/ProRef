#pragma once

#include "Licence.h"

namespace proref::licensing
{

/** What came back from the store for one request. */
struct Reply
{
    bool reached = false;       // false: no connection, or it timed out (then nothing else is set)
    int status = 0;             // the HTTP status
    juce::String body;          // the body, as text
};

/** What became of a request, as the user is told it. */
enum class Outcome
{
    activated,
    deactivated,
    invalidKey,         // the key failed the local check: nothing was sent
    rejected,           // 403: an invalid key, an unknown one or one for another product (or, deactivating, refused)
    limitReached,       // 409: the key is in use on as many computers as it allows
    offline,            // no connection, or no reply in time
    unverified,         // 200, but without a licence that checks out (the store is not signing, say)
    serverError,        // any other status, or a reply that cannot be read
    noMachineId         // this computer has no ID to tie a licence to
};

struct Result
{
    Outcome outcome = Outcome::serverError;
    int status = 0;
    juce::String message;       // for the user; empty when it worked
    StoredLicence licence;      // after an activation: what to store

    bool succeeded() const noexcept     { return outcome == Outcome::activated || outcome == Outcome::deactivated; }
};

/** The paths on the store. */
inline constexpr const char* activatePath = "/api/activate";
inline constexpr const char* deactivatePath = "/api/deactivate";

/** The request bodies: {"key", "machineId", "productId"} and {"key", "machineId"}. */
juce::String activationRequestBody (const juce::String& key, const juce::String& machineId, const juce::String& productId);
juce::String deactivationRequestBody (const juce::String& key, const juce::String& machineId);

/** The store's reply to an activation, as described in docs/ACTIVATION.md. On a 200 the licence is
    checked as it would be at load, against the key that was sent and this computer's ID.
*/
Result interpretActivationReply (const Reply&, const juce::String& key, const juce::String& machineId,
                                 const LicenceTerms&);

/** The store's reply to a deactivation. It worked on a 200 with "ok": true, or on a 403 whose code is
    "not_active_here" (this computer no longer holds the key); anything else leaves the licence here.
*/
Result interpretDeactivationReply (const Reply&);

/** The messages, for the panel and the tests. */
namespace messages
{
    juce::String invalidKey();
    juce::String offline();
    juce::String serverError (int status);
    juce::String unverified();
    juce::String noMachineId();
    juce::String limitReachedAdvice();
}

} // namespace proref::licensing
