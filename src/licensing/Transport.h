#pragma once

#include "StoreProtocol.h"

#include <memory>

namespace proref::licensing
{

/** Sends one request to the store. The plug-in's own goes over HTTPS with juce::URL; the tests
    and the snapshot tool put a fake one in its place.
*/
class Transport
{
public:
    virtual ~Transport() = default;

    /** POSTs a JSON body and waits for the reply, or until timeoutMs passes without one.
        Called on the activation's worker thread only, never on the audio or message thread.
    */
    virtual Reply post (const juce::String& url, const juce::String& jsonBody, int timeoutMs) = 0;

    /** Any thread: a post() that is under way returns as soon as it can, as if offline, and so
        does every later one. Called when the plug-in is going away.
    */
    virtual void cancel() = 0;
};

/** The real thing: juce::WebInputStream, POST with "Content-Type: application/json", the status
    code read, redirects not followed, and the certificate checked by the system.
*/
std::shared_ptr<Transport> makeHttpTransport();

} // namespace proref::licensing
