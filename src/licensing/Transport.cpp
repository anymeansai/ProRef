#include "Transport.h"

namespace proref::licensing
{
namespace
{
    constexpr int maximumReplyBytes = 64 * 1024;     // the store's replies are a few hundred bytes

    class HttpTransport final : public Transport
    {
    public:
        Reply post (const juce::String& url, const juce::String& jsonBody, int timeoutMs) override
        {
            juce::WebInputStream stream (juce::URL (url).withPOSTData (jsonBody), true);
            stream.withExtraHeaders ("Content-Type: application/json\r\nAccept: application/json")
                  .withConnectionTimeout (timeoutMs)
                  .withNumRedirectsToFollow (0);

            {
                const juce::ScopedLock sl (lock);

                if (cancelled)
                    return {};

                current = &stream;
            }

            Reply reply;
            const auto connected = stream.connect (nullptr);
            reply.status = stream.getStatusCode();

            if (connected && reply.status > 0 && ! isCancelled())
            {
                juce::MemoryOutputStream body;
                body.writeFromInputStream (stream, maximumReplyBytes);
                reply.body = body.toUTF8();
                reply.reached = ! isCancelled();
            }

            {
                const juce::ScopedLock sl (lock);
                current = nullptr;
            }

            if (! reply.reached)
                reply = {};

            return reply;
        }

        void cancel() override
        {
            const juce::ScopedLock sl (lock);
            cancelled = true;

            if (current != nullptr)
                current->cancel();
        }

    private:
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

std::shared_ptr<Transport> makeHttpTransport()
{
    return std::make_shared<HttpTransport>();
}

} // namespace proref::licensing
