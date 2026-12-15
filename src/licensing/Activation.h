#pragma once

#include "ActivationStore.h"
#include "Transport.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

namespace proref::licensing
{

/** Whether this computer is activated, and the two requests that change it.

    One instance serves every plug-in instance in the process (getShared()), so an activation or a
    deactivation reaches all of them at once. Another process's is seen whenever refresh() runs:
    when a plug-in instance is created, when an editor opens, and every few seconds while the key
    panel is showing (refreshIfChanged()).

    Activated means: the stored licence's signature verifies under the store's public key, and the
    licence names this product, the stored key and this computer. That is checked offline whenever
    the licence is read; after activation nothing is ever sent again until the user deactivates.

    Requests run one at a time on a worker thread of this object's own. Their results come back on
    the message thread (MessageManager::callAsync, holding only a weak reference to this object),
    so an editor that closes, or a plug-in that is unloaded, while a request is out is safe: the
    reply is still stored if this object is still there, and dropped if not. The destructor stops
    the request and joins the thread.
*/
class Activation final : public std::enable_shared_from_this<Activation>,
                         private juce::AsyncUpdater
{
public:
    /** Everything the activation depends on. The plug-in's own are defaultOptions(); the tests and
        the snapshot tool pass a fake transport, a file of their own, and a test key pair's public key.
    */
    struct Options
    {
        std::shared_ptr<Transport> transport;
        juce::File file;
        LicenceTerms terms;
        juce::String serverBaseUrl;
        juce::String machineId;
        int timeoutMs = 15000;
    };

    /** The store, its public key, this product, this computer and the per-user file. */
    static Options defaultOptions();

    /** The process's own activation, with the default options, made when first asked for and gone
        when the last plug-in instance lets go of it. Asking again reads the licence again.
    */
    static std::shared_ptr<Activation> getShared();

    explicit Activation (Options);
    ~Activation() override;

    //==============================================================================
    /** Any thread, lock-free: the audio thread asks this every block. */
    bool isActivated() const noexcept               { return activated.load (std::memory_order_acquire); }

    /** The activated key, normalised, or empty. */
    juce::String getKey() const;

    /** Reads the stored licence again and checks it. Any thread. */
    void refresh();

    /** refresh(), but only if the file has changed since it was last read (a cheap check). */
    void refreshIfChanged();

    //==============================================================================
    using Callback = std::function<void (const Result&)>;

    /** Message thread. Normalises and checks the key as typed; if that fails, nothing is sent and
        the result is returned. Otherwise the request is sent and the callback is called later, on
        the message thread, once the reply has been handled (and stored, if it is an activation).
        The callback is not called if this object has gone by then.
    */
    std::optional<Result> activate (const juce::String& typedKey, Callback);

    /** Message thread. Asks the store to free the key from this computer; the licence here is
        deleted only if the store says that it has done so, or that this computer no longer holds it.
        Returns a result at once if this computer is not activated.
    */
    std::optional<Result> deactivate (Callback);

    /** Message thread: whether a request is out. */
    bool isBusy() const noexcept                    { return requestsOut > 0; }

    //==============================================================================
    /** Told on the message thread whenever isActivated() changes. */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void activationChanged (bool isActivated) = 0;
    };

    void addListener (Listener*);
    void removeListener (Listener*);

    const Options& getOptions() const noexcept      { return options; }

private:
    class Worker;

    void setState (const StoredLicence&, bool isValid, const ActivationStore::Stamp&);
    void notifyListeners();
    void send (const juce::String& path, const juce::String& body,
               std::function<Result (const Reply&)> interpret, Callback);
    void finish (const Result&, const Callback&);
    void handleAsyncUpdate() override;

    const Options options;
    ActivationStore store;

    std::atomic<bool> activated { false };
    juce::CriticalSection refreshLock;              // reading or writing the file and taking it as the state
    mutable juce::CriticalSection stateLock;
    StoredLicence current;                          // what was last read or stored (valid or not)
    StoredLicence unsaved;                          // an activation the file could not take (under refreshLock)
    ActivationStore::Stamp lastStamp;
    bool lastToldActivated = false;                 // what the listeners were last told; message thread

    std::unique_ptr<Worker> worker;                 // made for the first request
    int requestsOut = 0;                            // message thread
    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Activation)
};

} // namespace proref::licensing
