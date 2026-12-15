// The real fetcher (juce::WebInputStream) against a small HTTP server inside this test, on the
// loopback address: what it sends, and that a reply that is too long, too slow or never comes is
// given up on in time, and that cancel() stops it at once. Nothing leaves this computer.
//
// Linux only: JUCE's own sockets there take a plain http:// address, which the test server can
// answer. (The plug-in only ever asks for https://, through the system's own HTTP stack on macOS
// and Windows.)

#include "UpdateSupport.h"

#if JUCE_LINUX || JUCE_BSD

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>

using namespace updatetest;

namespace
{
    /** Answers one connection at a time, in the way it is told to. */
    class TestServer final : public juce::Thread
    {
    public:
        enum class Mode { reply, huge, trickle, silent };

        explicit TestServer (Mode modeToUse, juce::String bodyToSend = {})
            : juce::Thread ("ProRef test server"), mode (modeToUse), body (std::move (bodyToSend))
        {
            ok = socket.createListener (0, "127.0.0.1");
            startThread();
        }

        ~TestServer() override
        {
            signalThreadShouldExit();
            socket.close();
            stopThread (5000);
        }

        int getPort() const     { return socket.getBoundPort(); }

        juce::String url (const juce::String& pathAndQuery) const
        {
            return "http://127.0.0.1:" + juce::String (getPort()) + pathAndQuery;
        }

        juce::String getRequest() const
        {
            const juce::ScopedLock sl (lock);
            return request;
        }

        bool ok = false;

    private:
        void run() override
        {
            while (! threadShouldExit())
            {
                std::unique_ptr<juce::StreamingSocket> client (socket.waitForNextConnection());

                if (client == nullptr)
                    return;

                serve (*client);
            }
        }

        void serve (juce::StreamingSocket& client)
        {
            // The request's header, up to the empty line.
            juce::MemoryOutputStream header;
            char c = 0;

            while (! threadShouldExit() && ! header.toString().endsWith ("\r\n\r\n")
                   && client.waitUntilReady (true, 2000) == 1 && client.read (&c, 1, false) == 1)
                header.writeByte (c);

            {
                const juce::ScopedLock sl (lock);
                request = header.toString();
            }

            const auto send = [&client] (const juce::String& text)
            {
                return client.write (text.toRawUTF8(), static_cast<int> (text.getNumBytesAsUTF8())) > 0;
            };

            switch (mode)
            {
                case Mode::reply:
                    send ("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                          + juce::String (static_cast<int> (body.getNumBytesAsUTF8())) + "\r\nConnection: close\r\n\r\n" + body);
                    break;

                case Mode::huge:
                {
                    const auto size = 1024 * 1024;
                    send ("HTTP/1.1 200 OK\r\nContent-Length: " + juce::String (size) + "\r\nConnection: close\r\n\r\n");
                    const juce::String chunk = "{\"ok\": true, \"latestVersion\": \"2.0.0\"}" + juce::String::repeatedString (" ", 4096 - 38);

                    for (int sent = 0; sent < size && ! threadShouldExit(); sent += 4096)
                        if (! send (chunk))
                            break;

                    break;
                }

                case Mode::trickle:
                    // A byte every 50 ms: each read gets something, the whole never ends in time.
                    send ("HTTP/1.1 200 OK\r\nContent-Length: 100000\r\nConnection: close\r\n\r\n");

                    for (int i = 0; i < 400 && ! threadShouldExit(); ++i)
                    {
                        if (! send (" "))
                            break;

                        wait (50);
                    }

                    break;

                case Mode::silent:
                    // Takes the request and never answers.
                    for (int i = 0; i < 200 && ! threadShouldExit(); ++i)
                        wait (50);

                    break;
            }

            client.close();
        }

        const Mode mode;
        const juce::String body;
        juce::StreamingSocket socket;
        juce::CriticalSection lock;
        juce::String request;
    };

    /** JUCE's sockets would go through a proxy for http:// if one were set: not to the test server.
        And the test server writes on after the fetcher has hung up on it, which must not end the tests.
    */
    void noProxy()
    {
        ::unsetenv ("http_proxy");
        std::signal (SIGPIPE, SIG_IGN);
    }

    double millisecondsFor (const std::function<void()>& work)
    {
        const auto start = juce::Time::getMillisecondCounterHiRes();
        work();
        return juce::Time::getMillisecondCounterHiRes() - start;
    }
}

//==============================================================================
PROREF_TEST (updateFetcherSendsAPlainGetAndReadsTheReply)
{
    noProxy();
    const juce::String reply = R"({"ok": true, "product": "ProRef", "latestVersion": "2.0.0", "message": null})";
    TestServer server (TestServer::Mode::reply, reply);
    CHECK (server.ok);

    const auto fetcher = makeHttpFetcher();
    const auto response = fetcher->get (versionRequestUrl (server.url ({}), "prod_VogR9uRJf6XFHl"), 5000);

    CHECK (response.reached);
    CHECK (response.status == 200);
    CHECK (response.body == reply);
    CHECK (interpretVersionReply (response).kind == Answer::Kind::release);

    // A GET of the path and the product, with nothing else of the user's in it: no body, no cookie.
    const auto request = server.getRequest();
    CHECK (request.startsWith ("GET /api/version?product=prod_VogR9uRJf6XFHl HTTP/1."));
    CHECK (request.containsIgnoreCase ("Accept: application/json"));
    CHECK (! request.containsIgnoreCase ("Cookie:"));
    CHECK (! request.containsIgnoreCase ("Content-Length:"));
    CHECK (! request.containsIgnoreCase ("Authorization:"));
}

PROREF_TEST (updateFetcherReadsTheLiveStoresBytes)
{
    // The live store's reply for ProRef, byte for byte (Content-Type: application/json, no charset,
    // "ProRef" in raw UTF-8): read as UTF-8, the accent comes through whole.
    noProxy();
    const auto body = juce::String::fromUTF8 (liveProRefReplyBytes);
    TestServer server (TestServer::Mode::reply, body);
    CHECK (server.ok);

    const auto response = makeHttpFetcher()->get (versionRequestUrl (server.url ({}), "prod_VogR9uRJf6XFHl"), 5000);

    CHECK (response.reached);
    CHECK (response.status == 200);
    CHECK (response.body == body);
    CHECK (std::string (response.body.toRawUTF8()) == liveProRefReplyBytes);

    const auto answer = interpretVersionReply (response, Platform::windows);
    CHECK (answer.kind == Answer::Kind::release);
    CHECK (answer.release.product == juce::String::fromUTF8 ("ProRef"));
    CHECK (answer.release.version == liveStoreVersion);
    CHECK (answer.release.downloadUrl.isEmpty());
}

PROREF_TEST (updateFetcherGivesUpOnHugeSlowAndSilentReplies)
{
    noProxy();
    const auto fetcher = makeHttpFetcher();

    {
        // More than a reply can be: not taken, and not all read.
        TestServer server (TestServer::Mode::huge);
        Response response;
        const auto ms = millisecondsFor ([&] { response = fetcher->get (server.url ("/api/version?product=x"), 2000); });
        CHECK (! response.reached);
        CHECK (response.body.isEmpty());
        CHECK_LESS (ms, 2500.0);
    }

    {
        // Trickling in for ever: given up on when the time allowed is up, whatever each read gets.
        TestServer server (TestServer::Mode::trickle);
        Response response;
        const auto ms = millisecondsFor ([&] { response = fetcher->get (server.url ("/api/version?product=x"), 600); });
        CHECK (! response.reached);
        CHECK_LESS (ms, 1500.0);
    }

    {
        // No answer at all.
        TestServer server (TestServer::Mode::silent);
        Response response;
        const auto ms = millisecondsFor ([&] { response = fetcher->get (server.url ("/api/version?product=x"), 600); });
        CHECK (! response.reached);
        CHECK_LESS (ms, 1500.0);
    }

    {
        // Nobody there.
        juce::StreamingSocket closed;
        CHECK (closed.createListener (0, "127.0.0.1"));
        const auto port = closed.getBoundPort();
        closed.close();

        const auto response = fetcher->get ("http://127.0.0.1:" + juce::String (port) + "/api/version", 600);
        CHECK (! response.reached);
    }
}

PROREF_TEST (updateFetcherCancelStopsARequestAtOnce)
{
    noProxy();
    TestServer server (TestServer::Mode::silent);
    const auto fetcher = makeHttpFetcher();

    std::atomic<bool> done { false };
    Response response;
    response.reached = true;

    std::thread request ([&]
    {
        response = fetcher->get (server.url ("/api/version?product=x"), 20000);
        done = true;
    });

    juce::Thread::sleep (300);
    CHECK (! done.load());

    const auto ms = millisecondsFor ([&]
    {
        fetcher->cancel();
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 5000.0;

        while (! done.load() && juce::Time::getMillisecondCounterHiRes() < deadline)
            juce::Thread::sleep (5);
    });

    request.join();
    CHECK (! response.reached);
    CHECK_LESS (ms, 2000.0);

    // And every later request returns at once, as if offline.
    const auto later = millisecondsFor ([&] { CHECK (! fetcher->get (server.url ("/"), 20000).reached); });
    CHECK_LESS (later, 100.0);
}

#endif
