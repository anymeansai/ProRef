#include "Activation.h"

#include "LicenseConfig.h"
#include "LicenseKey.h"
#include "MachineId.h"

#include <deque>
#include <mutex>

namespace proref::licensing
{

//==============================================================================
/** Runs the requests, one after the other. */
class Activation::Worker final : public juce::Thread
{
public:
    Worker() : juce::Thread ("ProRef licence") {}

    void add (std::function<void()> job)
    {
        {
            const juce::ScopedLock sl (lock);
            jobs.push_back (std::move (job));
        }

        notify();
    }

    void run() override
    {
        while (! threadShouldExit())
        {
            std::function<void()> job;

            {
                const juce::ScopedLock sl (lock);

                if (! jobs.empty())
                {
                    job = std::move (jobs.front());
                    jobs.pop_front();
                }
            }

            if (job != nullptr)
                job();
            else
                wait (-1);
        }
    }

private:
    juce::CriticalSection lock;
    std::deque<std::function<void()>> jobs;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Worker)
};

//==============================================================================
Activation::Options Activation::defaultOptions()
{
    const auto publicKey = publicKeyFromHex (config::publicKeyHex);
    jassert (publicKey.has_value());

    Options o;
    o.transport = makeHttpTransport();
    o.file = ActivationStore::defaultFile();
    o.terms.publicKey = publicKey.value_or (PublicKey {});
    o.terms.productId = config::productId;
    o.serverBaseUrl = config::serverBaseUrl;
    o.machineId = thisMachineId();
    return o;
}

std::shared_ptr<Activation> Activation::getShared()
{
    static std::mutex mutex;
    static std::weak_ptr<Activation> shared;

    const std::lock_guard<std::mutex> guard (mutex);

    if (auto existing = shared.lock())
    {
        existing->refresh();     // every new instance checks the licence again
        return existing;
    }

    auto made = std::make_shared<Activation> (defaultOptions());
    shared = made;
    return made;
}

Activation::Activation (Options optionsToUse)
    : options (std::move (optionsToUse)),
      store (options.file)
{
    jassert (options.transport != nullptr);

    refresh();
    lastToldActivated = isActivated();
    cancelPendingUpdate();
}

Activation::~Activation()
{
    cancelPendingUpdate();

    if (worker != nullptr)
    {
        // A request that is out returns at once; the thread then has nothing left to do.
        options.transport->cancel();
        worker->stopThread (options.timeoutMs + 5000);
    }
}

//==============================================================================
juce::String Activation::getKey() const
{
    const juce::ScopedLock sl (stateLock);
    return isActivated() ? current.key : juce::String();
}

void Activation::refresh()
{
    {
        // One reading at a time, so that an older one never lands after a newer one.
        const juce::ScopedLock rl (refreshLock);

        const auto stamp = store.getStamp();      // before reading: a change in between is read next time
        auto stored = store.load();
        auto valid = checkLicence (stored, options.machineId, options.terms) == LicenceProblem::none;

        // An activation that could not be written to the file holds for as long as this object does.
        if (! valid && unsaved.license.isNotEmpty()
            && checkLicence (unsaved, options.machineId, options.terms) == LicenceProblem::none)
        {
            stored = unsaved;
            valid = true;
        }

        setState (stored, valid, stamp);
    }

    notifyListeners();
}

void Activation::refreshIfChanged()
{
    ActivationStore::Stamp last;

    {
        const juce::ScopedLock sl (stateLock);
        last = lastStamp;
    }

    if (store.getStamp() != last)
        refresh();
}

void Activation::setState (const StoredLicence& licence, bool isValid, const ActivationStore::Stamp& stamp)
{
    const juce::ScopedLock sl (stateLock);
    current = licence;
    lastStamp = stamp;
    activated.store (isValid, std::memory_order_release);
}

void Activation::notifyListeners()
{
    // The listeners are told on the message thread: at once if this is it.
    triggerAsyncUpdate();

    if (juce::MessageManager::existsAndIsCurrentThread())
        handleUpdateNowIfNeeded();
}

void Activation::handleAsyncUpdate()
{
    const auto now = isActivated();

    if (now != lastToldActivated)
    {
        lastToldActivated = now;
        listeners.call ([now] (Listener& l) { l.activationChanged (now); });
    }
}

void Activation::addListener (Listener* listener)       { listeners.add (listener); }
void Activation::removeListener (Listener* listener)    { listeners.remove (listener); }

//==============================================================================
std::optional<Result> Activation::activate (const juce::String& typedKey, Callback callback)
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto key = normaliseKey (typedKey);

    if (checkKey (key) != KeyProblem::none)
    {
        Result result;
        result.outcome = Outcome::invalidKey;
        result.message = messages::invalidKey();
        return result;
    }

    if (! isWellFormedMachineId (options.machineId))
    {
        Result result;
        result.outcome = Outcome::noMachineId;
        result.message = messages::noMachineId();
        return result;
    }

    const auto machineId = options.machineId;
    const auto terms = options.terms;

    send (activatePath, activationRequestBody (key, machineId, terms.productId),
          [key, machineId, terms] (const Reply& reply) { return interpretActivationReply (reply, key, machineId, terms); },
          std::move (callback));

    return std::nullopt;
}

std::optional<Result> Activation::deactivate (Callback callback)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (! isActivated())
    {
        Result result;
        result.outcome = Outcome::deactivated;
        return result;
    }

    send (deactivatePath, deactivationRequestBody (getKey(), options.machineId),
          [] (const Reply& reply) { return interpretDeactivationReply (reply); },
          std::move (callback));

    return std::nullopt;
}

void Activation::send (const juce::String& path, const juce::String& body,
                       std::function<Result (const Reply&)> interpretReply, Callback onFinished)
{
    // The results find their way back through a weak reference: this must be owned by a shared_ptr.
    auto weak = weak_from_this();
    jassert (! weak.expired());

    if (worker == nullptr)
    {
        worker = std::make_unique<Worker>();
        worker->startThread();
    }

    ++requestsOut;

    worker->add ([weak, transport = options.transport, url = options.serverBaseUrl + path, body,
                  timeout = options.timeoutMs, interpret = std::move (interpretReply), callback = std::move (onFinished)]
    {
        const auto result = interpret (transport->post (url, body, timeout));

        juce::MessageManager::callAsync ([weak, result, callback]
        {
            if (const auto self = weak.lock())
                self->finish (result, callback);
        });
    });
}

void Activation::finish (const Result& result, const Callback& callback)
{
    JUCE_ASSERT_MESSAGE_THREAD

    requestsOut = juce::jmax (0, requestsOut - 1);

    if (result.outcome == Outcome::activated)
    {
        {
            // If the file cannot be written (a read-only profile, say), this computer is still
            // activated for as long as this object lives: refresh() keeps to it.
            const juce::ScopedLock rl (refreshLock);
            unsaved = store.save (result.licence) ? StoredLicence {} : result.licence;
            setState (result.licence, true, store.getStamp());
        }

        notifyListeners();
    }
    else if (result.outcome == Outcome::deactivated)
    {
        {
            const juce::ScopedLock rl (refreshLock);
            unsaved = {};
            store.clear();
            setState ({}, false, store.getStamp());
        }

        notifyListeners();
    }

    if (callback != nullptr)
        callback (result);
}

} // namespace proref::licensing
