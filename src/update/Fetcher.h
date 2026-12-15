#pragma once

#include "UpdateProtocol.h"

#include <memory>

namespace proref::update
{

/** Sends one GET request. The plug-in's own goes over HTTPS with juce::URL; the tests and the
    snapshot tool put a fake one in its place.
*/
class Fetcher
{
public:
    virtual ~Fetcher() = default;

    /** GETs the URL and waits for the reply: at most timeoutMs in all, and no more than
        maximumReplyBytes of it (a longer one counts as not reached). Called on the update check's
        own thread only, never on the audio or message thread.
    */
    virtual Response get (const juce::String& url, int timeoutMs) = 0;

    /** Any thread: a get() that is under way returns as soon as it can, as if offline, and so does
        every later one. Called when the plug-in is going away.
    */
    virtual void cancel() = 0;
};

/** The real thing: juce::WebInputStream, a plain GET with "Accept: application/json", no cookies,
    redirects not followed, and the certificate checked by the system.
*/
std::shared_ptr<Fetcher> makeHttpFetcher();

} // namespace proref::update
