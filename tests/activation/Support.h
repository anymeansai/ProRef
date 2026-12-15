#pragma once

// What the activation tests share: a test-only Ed25519 key pair that signs licences the way the
// store does, a fake transport that answers with the store's reply shapes (docs/ACTIVATION.md),
// valid keys, scratch files and a way to run the message loop until something has happened.
//
// None of this is compiled into the plug-in. The key pair's seed is made up for the tests; the
// plug-in only ever knows the store's public key (licensing/LicenseConfig.h).

#include "TestFramework.h"
#include "licensing/Activation.h"
#include "licensing/LicenseConfig.h"
#include "licensing/LicenseKey.h"
#include "licensing/MachineId.h"

#include "monocypher-ed25519.h"

#include <juce_events/juce_events.h>

#include <deque>
#include <functional>
#include <memory>
#include <vector>

namespace activationtest
{

using namespace proref::licensing;

//==============================================================================
/** A key pair made for the tests from a fixed seed. Signing happens here, in the tests, only. */
struct TestKeyPair
{
    explicit TestKeyPair (std::uint8_t seedByte = 0x5c)
    {
        std::uint8_t seed[32];

        for (size_t i = 0; i < sizeof (seed); ++i)
            seed[i] = static_cast<std::uint8_t> (seedByte + 7 * i);

        crypto_ed25519_key_pair (secretKey, publicKey.data(), seed);   // (wipes the seed)
    }

    SignatureBytes signBytes (const void* message, size_t size) const
    {
        SignatureBytes signature {};
        crypto_ed25519_sign (signature.data(), secretKey, static_cast<const std::uint8_t*> (message), size);
        return signature;
    }

    /** Standard base64 with padding of the signature over the UTF-8 bytes of the text, as the store sends it. */
    juce::String sign (const juce::String& text) const
    {
        const auto signature = signBytes (text.toRawUTF8(), text.getNumBytesAsUTF8());
        return encodeBase64 (signature.data(), signature.size());
    }

    LicenceTerms terms (const juce::String& productId = config::productId) const
    {
        LicenceTerms t;
        t.publicKey = publicKey;
        t.productId = productId;
        return t;
    }

    PublicKey publicKey {};
    std::uint8_t secretKey[64] {};
};

inline const TestKeyPair& testKeys()
{
    static const TestKeyPair keys;
    return keys;
}

//==============================================================================
/** A valid key (its checksum right) whose first fifteen characters come from the seed. */
inline juce::String makeKey (int seed)
{
    juce::String body;
    juce::Random random (static_cast<juce::int64> (seed) * 7919 + 13);

    while (body.length() < keyLength - keyChecksumLength)
        body += juce::String::charToString (static_cast<juce::juce_wchar> (keyAlphabet[random.nextInt (32)]));

    return body + keyChecksum (body);
}

/** This computer, as the tests have it: a well-formed ID that is not the real one. */
inline juce::String testMachineId (const juce::String& name = "test computer")
{
    return machineIdFromDeviceId (name);
}

/** "AMLIC1|<productId>|<KEY>|<machineId>|<time>", as the store signs it. */
inline juce::String makeLicence (const juce::String& key, const juce::String& machineId,
                                 const juce::String& productId = config::productId,
                                 const juce::String& format = "AMLIC1",
                                 const juce::String& time = "2026-11-18T04:34:25.000Z")
{
    return format + "|" + productId + "|" + key + "|" + machineId + "|" + time;
}

inline StoredLicence makeStoredLicence (const juce::String& key, const juce::String& machineId,
                                        const TestKeyPair& keys = testKeys())
{
    StoredLicence licence;
    licence.key = key;
    licence.token = juce::String::repeatedString ("ab", 32);
    licence.license = makeLicence (key, machineId);
    licence.signature = keys.sign (licence.license);
    return licence;
}

//==============================================================================
// The store's replies, in the shapes docs/ACTIVATION.md gives.

inline juce::String jsonOf (const juce::var& value)    { return juce::JSON::toString (value, true); }

/** 200 for /api/activate. With signing off, the store leaves license and signature out. */
inline Reply activatedReply (const juce::String& key, const juce::String& machineId, bool signedByStore = true,
                             const TestKeyPair& keys = testKeys(), bool alreadyActive = false)
{
    auto* body = new juce::DynamicObject();
    body->setProperty ("ok", true);
    body->setProperty ("activationToken", juce::String::repeatedString ("3f", 32));

    if (signedByStore)
    {
        const auto license = makeLicence (key, machineId);
        body->setProperty ("license", license);
        body->setProperty ("signature", keys.sign (license));
    }

    body->setProperty ("activationsUsed", 1);
    body->setProperty ("maxActivations", 1);        // one machine per key
    body->setProperty ("alreadyActive", alreadyActive);

    Reply reply;
    reply.reached = true;
    reply.status = 200;
    reply.body = jsonOf (juce::var (body));
    return reply;
}

/** {"ok": false, "code", "error"} with the given status. */
inline Reply failureReply (int status, const juce::String& code, const juce::String& error)
{
    auto* body = new juce::DynamicObject();
    body->setProperty ("ok", false);
    body->setProperty ("code", code);
    body->setProperty ("error", error);

    Reply reply;
    reply.reached = true;
    reply.status = status;
    reply.body = jsonOf (juce::var (body));
    return reply;
}

/** 200 for /api/deactivate. */
inline Reply deactivatedReply()
{
    Reply reply;
    reply.reached = true;
    reply.status = 200;
    reply.body = R"({"ok":true,"activationsUsed":0,"maxActivations":1})";
    return reply;
}

inline Reply rawReply (int status, const juce::String& body)
{
    Reply reply;
    reply.reached = true;
    reply.status = status;
    reply.body = body;
    return reply;
}

inline Reply offlineReply()     { return {}; }

// The store's texts, word for word from its deployed code (anymeans-store, license.js, 18 Nov 2026).
// The plug-in shows whatever text the store sends.
inline juce::String invalidKeyText()    { return juce::String::fromUTF8 ("That license key isn\xe2\x80\x99t valid \xe2\x80\x94 check for typos and try again."); }
inline juce::String unknownKeyText()    { return invalidKeyText(); }
inline juce::String wrongProductText()  { return "That key is for a different AnyMeans Audio plug-in."; }

// The 409 when the key's machines are all in use. One machine per key is the rule (every product,
// every key, since 18 Nov 2026), and with a limit of one the store says "another machine":
inline juce::String limitTextOneMachine() { return "This key is already active on another machine. Deactivate it there first (or write to support@anymeansaudio.com)."; }
// The store's text for a limit above one, which it sent when the limit was two: still shown as it is.
inline juce::String limitText()         { return "This key is already active on 2 machines. Deactivate it there first (or write to support@anymeansaudio.com)."; }
inline juce::String limitTextWithoutAdvice() { return "This key is already active on 2 machines."; }

//==============================================================================
/** Answers each request with the next reply in its queue (offline once the queue is empty), and
    keeps what was asked. Can hold a request until released, to see what happens meanwhile.
*/
class FakeTransport final : public Transport
{
public:
    struct Request
    {
        juce::String url, body;
        int timeoutMs = 0;
    };

    void push (Reply reply)
    {
        const juce::ScopedLock sl (lock);
        replies.push_back (std::move (reply));
    }

    /** While held, a request waits (until release(), or cancel(), which makes it offline). */
    void hold()
    {
        const juce::ScopedLock sl (lock);
        held = true;
        released.reset();
    }

    void release()
    {
        {
            const juce::ScopedLock sl (lock);
            held = false;
        }

        released.signal();
    }

    Reply post (const juce::String& url, const juce::String& jsonBody, int timeoutMs) override
    {
        bool wait = false;

        {
            const juce::ScopedLock sl (lock);
            requests.push_back ({ url, jsonBody, timeoutMs });
            wait = held;
        }

        if (wait)
        {
            waiting = true;
            released.wait (-1);
            waiting = false;
        }

        const juce::ScopedLock sl (lock);

        if (cancelled || replies.empty())
            return offlineReply();

        auto reply = replies.front();
        replies.pop_front();
        return reply;
    }

    void cancel() override
    {
        {
            const juce::ScopedLock sl (lock);
            cancelled = true;
        }

        ++cancels;
        released.signal();
    }

    std::vector<Request> getRequests() const
    {
        const juce::ScopedLock sl (lock);
        return requests;
    }

    size_t numRequests() const
    {
        const juce::ScopedLock sl (lock);
        return requests.size();
    }

    std::atomic<bool> waiting { false };
    std::atomic<int> cancels { 0 };

private:
    juce::CriticalSection lock;
    std::deque<Reply> replies;
    std::vector<Request> requests;
    juce::WaitableEvent released { true };
    bool held = false, cancelled = false;
};

//==============================================================================
/** A folder of its own for one test, deleted afterwards. */
struct ScratchFolder
{
    ScratchFolder()
        : folder (juce::File::getSpecialLocation (juce::File::tempDirectory)
                      .getNonexistentChildFile ("proref-activation-test", "", false))
    {
        folder.createDirectory();
    }

    ~ScratchFolder()    { folder.deleteRecursively(); }

    juce::File file (const juce::String& name = "ProRef.activation") const   { return folder.getChildFile (name); }

    juce::File folder;
};

/** The options for a test's activation: the fake transport, a scratch file, the test key pair. */
inline Activation::Options testOptions (std::shared_ptr<Transport> transport, const juce::File& file,
                                        const juce::String& machineId = testMachineId(),
                                        const TestKeyPair& keys = testKeys())
{
    Activation::Options options;
    options.transport = std::move (transport);
    options.file = file;
    options.terms = keys.terms();
    options.serverBaseUrl = "https://store.test";
    options.machineId = machineId;
    options.timeoutMs = 15000;
    return options;
}

//==============================================================================
/** Runs the message loop until the condition holds or the time is up. True if it holds. */
inline bool pumpUntil (const std::function<bool()>& condition, int timeoutMs = 5000)
{
    const auto end = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (timeoutMs);

    while (! condition())
    {
        if (juce::Time::getMillisecondCounter() > end)
            return false;

        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    }

    return true;
}

inline void pump (int milliseconds)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil (milliseconds);
}

/** Counts what an activation tells its listeners. */
struct ListenerProbe final : public Activation::Listener
{
    void activationChanged (bool isActivated) override
    {
        ++calls;
        last = isActivated;
    }

    int calls = 0;
    bool last = false;
};

} // namespace activationtest
