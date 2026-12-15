#include "Fetcher.h"

#include <atomic>
#include <thread>

namespace proref::update
{
namespace
{
    class HttpFetcher final : public Fetcher
    {
    public:
        Response get (const juce::String& url, int timeoutMs) override
        {
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;

            // The stream's own time limits apply to each step (connecting, each read), and a read can
            // wait for as long as the server keeps sending a little; this one is for the whole of it.
            // When the time is up, the stream is stopped from here, whatever it is waiting for.
            juce::WaitableEvent finished;
            std::atomic<bool> expired { false };
            std::thread watchdog;

            try
            {
                watchdog = std::thread ([this, &finished, &expired, timeoutMs]
                {
                    if (! finished.wait (timeoutMs))
                    {
                        expired = true;

                        // (On a Mac, stopping the stream cancels an NSURLSessionTask: Objective-C,
                        // on a thread that JUCE did not start and so has no pool of its own.)
                        JUCE_AUTORELEASEPOOL
                        {
                            stopCurrent();
                        }
                    }
                });
            }
            catch (...) {}      // no thread to be had: the stream's own limits and the checks below still apply

            const auto response = fetch (url, timeoutMs, deadline, expired);

            finished.signal();

            if (watchdog.joinable())
                watchdog.join();

            return expired ? Response {} : response;
        }

        void cancel() override
        {
            const juce::ScopedLock sl (lock);
            cancelled = true;

            if (current != nullptr)
                current->cancel();
        }

    private:
        Response fetch (const juce::String& url, int timeoutMs, double deadline, const std::atomic<bool>& expired)
        {
            // A GET: nothing but the address goes out (no cookies, no body).
            juce::WebInputStream stream (juce::URL (url), false);
            stream.withExtraHeaders ("Accept: application/json")
                  .withConnectionTimeout (timeoutMs)
                  .withNumRedirectsToFollow (0);

            {
                const juce::ScopedLock sl (lock);

                if (cancelled || expired)
                    return {};

                current = &stream;
            }

            Response response;
            const auto connected = stream.connect (nullptr);
            response.status = stream.getStatusCode();

            if (connected && response.status > 0 && ! isCancelled())
            {
                juce::MemoryOutputStream body;
                char buffer[4096];
                auto complete = false;

                // The whole reply within the time allowed, and no more of it than a reply can be.
                while (! isCancelled() && ! expired && juce::Time::getMillisecondCounterHiRes() < deadline
                       && body.getDataSize() <= static_cast<size_t> (maximumReplyBytes))
                {
                    if (stream.isExhausted())
                    {
                        complete = true;
                        break;
                    }

                    const auto read = stream.read (buffer, static_cast<int> (sizeof (buffer)));

                    if (read < 0)
                        break;

                    if (read == 0)
                    {
                        complete = stream.isExhausted();
                        break;
                    }

                    body.write (buffer, static_cast<size_t> (read));
                }

                // (A stream that has been stopped says that it is finished: what it has is not the whole.)
                if (complete && body.getDataSize() <= static_cast<size_t> (maximumReplyBytes) && ! isCancelled() && ! expired)
                {
                    response.body = body.toUTF8();
                    response.reached = true;
                }
            }

            {
                const juce::ScopedLock sl (lock);
                current = nullptr;
            }

            if (! response.reached)
                response = {};

            return response;
        }

        void stopCurrent()
        {
            const juce::ScopedLock sl (lock);

            if (current != nullptr)
                current->cancel();
        }

        bool isCancelled() const
        {
            const juce::ScopedLock sl (lock);
            return cancelled;
        }

        juce::CriticalSection lock;
        juce::WebInputStream* current = nullptr;
        bool cancelled = false;
    };
}

std::shared_ptr<Fetcher> makeHttpFetcher()
{
    return std::make_shared<HttpFetcher>();
}

} // namespace proref::update
