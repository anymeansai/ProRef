// The activation as the plug-in uses it: requests through a fake transport on its worker thread,
// the replies back on the message thread, the licence stored and read back, and what other
// instances (in this process and others) see.

#include "Support.h"

#include "licensing/StoreProtocol.h"

using namespace activationtest;

namespace
{
    struct Fixture
    {
        Fixture()
            : transport (std::make_shared<FakeTransport>()),
              activation (std::make_shared<Activation> (testOptions (transport, scratch.file())))
        {
        }

        /** Activates with the key; returns the result the callback got (or the one returned at once). */
        Result activate (const juce::String& typed)
        {
            std::optional<Result> got;
            const auto immediate = activation->activate (typed, [&got] (const Result& r) { got = r; });

            if (immediate.has_value())
                return *immediate;

            CHECK (pumpUntil ([&got] { return got.has_value(); }));
            return got.value_or (Result {});
        }

        Result deactivate()
        {
            std::optional<Result> got;
            const auto immediate = activation->deactivate ([&got] (const Result& r) { got = r; });

            if (immediate.has_value())
                return *immediate;

            CHECK (pumpUntil ([&got] { return got.has_value(); }));
            return got.value_or (Result {});
        }

        ScratchFolder scratch;
        std::shared_ptr<FakeTransport> transport;
        std::shared_ptr<Activation> activation;
    };
}

PROREF_TEST (activationStartsLockedWithNothingStored)
{
    Fixture f;
    CHECK (! f.activation->isActivated());
    CHECK (f.activation->getKey().isEmpty());
    CHECK (! f.scratch.file().exists());
    CHECK (f.transport->numRequests() == 0);   // nothing is sent until a key is entered
}

PROREF_TEST (activationSendsTheNormalisedKeyAndStoresTheLicence)
{
    Fixture f;
    const auto key = makeKey (30);
    f.transport->push (activatedReply (key, testMachineId()));

    ListenerProbe probe;
    f.activation->addListener (&probe);

    // Typed in lower case, with spaces and a trailing line break.
    const auto result = f.activate ("  " + formatKey (key).toLowerCase().replace ("-", " ") + "\n");
    CHECK (result.outcome == Outcome::activated);
    CHECK (f.activation->isActivated());
    CHECK (f.activation->getKey() == key);
    CHECK (probe.calls == 1 && probe.last);

    // What was sent: one POST of exactly {"key", "machineId", "productId"} to /api/activate.
    const auto requests = f.transport->getRequests();
    CHECK (requests.size() == 1);

    if (requests.size() == 1)
    {
        CHECK (requests[0].url == "https://store.test/api/activate");
        CHECK (requests[0].timeoutMs == 15000);
        CHECK (requests[0].body == activationRequestBody (key, testMachineId(), config::productId));
        CHECK (! requests[0].body.contains ("test computer"));     // the device's own ID is never sent
    }

    // Stored: the key, the token, the licence and the signature, as sent and as received.
    const auto stored = ActivationStore (f.scratch.file()).load();
    CHECK (stored.license == makeLicence (key, testMachineId()));
    CHECK (stored.signature == testKeys().sign (stored.license));
    CHECK (stored.key == key);
    CHECK (stored.token == juce::String::repeatedString ("3f", 32));
    CHECK (checkLicence (stored, testMachineId(), testKeys().terms()) == LicenceProblem::none);

    // The file holds nothing else: no raw device ID, no machine ID other than inside the licence.
    const auto text = f.scratch.file().loadFileAsString();
    CHECK (! text.contains ("test computer"));

    f.activation->removeListener (&probe);
}

PROREF_TEST (activationIsKeptAcrossLoadsAndCheckedEachTime)
{
    ScratchFolder scratch;
    const auto key = makeKey (31);

    {
        auto transport = std::make_shared<FakeTransport>();
        transport->push (activatedReply (key, testMachineId()));
        auto activation = std::make_shared<Activation> (testOptions (transport, scratch.file()));
        std::optional<Result> got;
        CHECK (! activation->activate (key, [&got] (const Result& r) { got = r; }).has_value());
        CHECK (pumpUntil ([&got] { return got.has_value(); }));
        CHECK (activation->isActivated());
    }

    // A new load: activated at once, offline (the transport has nothing to answer with).
    auto transport = std::make_shared<FakeTransport>();
    {
        auto reloaded = std::make_shared<Activation> (testOptions (transport, scratch.file()));
        CHECK (reloaded->isActivated());
        CHECK (reloaded->getKey() == key);
        CHECK (transport->numRequests() == 0);
    }

    // The same file on another computer: not activated.
    CHECK (! std::make_shared<Activation> (testOptions (transport, scratch.file(), testMachineId ("other computer")))->isActivated());

    // Under another public key (a build for another store): not activated.
    const TestKeyPair otherKeys (0x44);
    CHECK (! std::make_shared<Activation> (testOptions (transport, scratch.file(), testMachineId(), otherKeys))->isActivated());

    // Any field of the file changed by hand: not activated.
    for (const auto* name : { "key", "license", "signature" })
    {
        ScratchFolder copyFolder;
        scratch.file().copyFileTo (copyFolder.file());

        {
            juce::PropertiesFile::Options options;
            juce::PropertiesFile properties (copyFolder.file(), options);
            const auto value = properties.getValue (name);
            properties.setValue (name, juce::String (name) == "key" ? makeKey (32) : value.replaceSection (20, 1, value.substring (20, 21) == "A" ? "B" : "A"));
            properties.saveIfNeeded();
        }

        CHECK_MSG (! std::make_shared<Activation> (testOptions (transport, copyFolder.file()))->isActivated(), name);
    }

    // The token is the store's business: changing it changes nothing here.
    {
        ScratchFolder copyFolder;
        scratch.file().copyFileTo (copyFolder.file());

        {
            juce::PropertiesFile::Options options;
            juce::PropertiesFile properties (copyFolder.file(), options);
            properties.setValue ("activationToken", "anything");
            properties.saveIfNeeded();
        }

        CHECK (std::make_shared<Activation> (testOptions (transport, copyFolder.file()))->isActivated());
    }

    // A damaged file: not activated, and it can be activated again over it.
    {
        ScratchFolder damagedFolder;
        damagedFolder.file().replaceWithText ("<?xml version=\"1.0\"?><PROPERTIES><VALUE name=\"key\" val");
        auto damaged = std::make_shared<Activation> (testOptions (transport, damagedFolder.file()));
        CHECK (! damaged->isActivated());

        transport->push (activatedReply (key, testMachineId()));
        std::optional<Result> got;
        CHECK (! damaged->activate (key, [&got] (const Result& r) { got = r; }).has_value());
        CHECK (pumpUntil ([&got] { return got.has_value(); }));
        CHECK (damaged->isActivated());
        CHECK (std::make_shared<Activation> (testOptions (transport, damagedFolder.file()))->isActivated());
    }
}

PROREF_TEST (activationLocalCheckSendsNothing)
{
    Fixture f;

    for (const auto& typed : { juce::String(), juce::String ("12345"), makeKey (33).substring (0, 19) + "U",
                               makeKey (33).substring (0, 19) + (makeKey (33).endsWith ("0") ? "1" : "0"),
                               makeKey (33) + "0" })
    {
        const auto result = f.activate (typed);
        CHECK (result.outcome == Outcome::invalidKey);
        CHECK (result.message == invalidKeyText());     // the store's own message
    }

    CHECK (f.transport->numRequests() == 0);
    CHECK (! f.activation->isActivated());
}

PROREF_TEST (activationFailuresLeaveItLockedAndCanBeRetried)
{
    Fixture f;
    const auto key = makeKey (34);

    const std::pair<Reply, Outcome> failures[] =
    {
        { failureReply (403, "invalid_key", invalidKeyText()), Outcome::rejected },
        { failureReply (403, "wrong_product", wrongProductText()), Outcome::rejected },
        { failureReply (409, "activation_limit", limitTextOneMachine()), Outcome::limitReached },
        { failureReply (409, "activation_limit", limitText()), Outcome::limitReached },
        { failureReply (400, "bad_request", "Bad request"), Outcome::serverError },
        { rawReply (500, "Internal Server Error"), Outcome::serverError },
        { offlineReply(), Outcome::offline },
        { rawReply (200, "<html>portal</html>"), Outcome::serverError },
        { activatedReply (key, testMachineId(), false), Outcome::unverified },
        { activatedReply (key, testMachineId(), true, TestKeyPair (0x55)), Outcome::unverified },
    };

    for (const auto& [reply, expected] : failures)
    {
        f.transport->push (reply);
        const auto result = f.activate (key);
        CHECK_MSG (result.outcome == expected, reply.status << " " << reply.body);
        CHECK (result.message.isNotEmpty());
        CHECK (! f.activation->isActivated());
        CHECK (! f.activation->isBusy());
        CHECK (ActivationStore (f.scratch.file()).load().license.isEmpty());
    }

    // Never locked out: the next try works.
    f.transport->push (activatedReply (key, testMachineId()));
    CHECK (f.activate (key).outcome == Outcome::activated);
    CHECK (f.activation->isActivated());
}

PROREF_TEST (activationThatCannotBeSavedHoldsForTheSession)
{
    // The licence file cannot be written (a folder is in its way, as a read-only profile would be).
    ScratchFolder scratch;
    const auto file = scratch.file();
    file.createDirectory();

    auto transport = std::make_shared<FakeTransport>();
    auto activation = std::make_shared<Activation> (testOptions (transport, file));
    const auto key = makeKey (40);
    transport->push (activatedReply (key, testMachineId()));

    std::optional<Result> got;
    CHECK (! activation->activate (key, [&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (got.has_value() && got->outcome == Outcome::activated);
    CHECK (activation->isActivated());

    // Another instance is made, or a window opens: the licence is read again, and the activation
    // that could not be saved still holds while this process keeps it.
    activation->refresh();
    CHECK (activation->isActivated());
    CHECK (activation->getKey() == key);

    // Deactivating still asks the store, and on its say-so locks.
    transport->push (deactivatedReply());
    got.reset();
    CHECK (! activation->deactivate ([&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (! activation->isActivated());
    activation->refresh();
    CHECK (! activation->isActivated());

    // A new process has nothing to go on: locked.
    CHECK (! std::make_shared<Activation> (testOptions (transport, file))->isActivated());
}

PROREF_TEST (activationWithoutAMachineId)
{
    ScratchFolder scratch;
    auto transport = std::make_shared<FakeTransport>();
    auto activation = std::make_shared<Activation> (testOptions (transport, scratch.file(), {}));

    const auto result = activation->activate (makeKey (35), [] (const Result&) {});
    CHECK (result.has_value() && result->outcome == Outcome::noMachineId);
    CHECK (transport->numRequests() == 0);
}

PROREF_TEST (deactivationDeletesTheLicenceOnlyWhenTheStoreSaysSo)
{
    const auto key = makeKey (36);

    const auto activated = [&key] (Fixture& f)
    {
        f.transport->push (activatedReply (key, testMachineId()));
        CHECK (f.activate (key).outcome == Outcome::activated);
    };

    // 200: deleted, locked.
    {
        Fixture f;
        activated (f);
        f.transport->push (deactivatedReply());
        ListenerProbe probe;
        f.activation->addListener (&probe);

        CHECK (f.deactivate().outcome == Outcome::deactivated);
        CHECK (! f.activation->isActivated());
        CHECK (probe.calls == 1 && ! probe.last);
        CHECK (ActivationStore (f.scratch.file()).load() == StoredLicence {});

        // What was sent: exactly {"key", "machineId"} to /api/deactivate.
        const auto requests = f.transport->getRequests();
        CHECK (requests.size() == 2 && requests.back().url == "https://store.test/api/deactivate");
        CHECK (requests.back().body == deactivationRequestBody (key, testMachineId()));

        f.activation->removeListener (&probe);

        // And it stays that way at the next load.
        CHECK (! std::make_shared<Activation> (testOptions (f.transport, f.scratch.file()))->isActivated());
    }

    // 403 not_active_here: the store no longer has this computer; deleted too.
    {
        Fixture f;
        activated (f);
        f.transport->push (failureReply (403, "not_active_here", "This computer doesn't hold that key."));
        CHECK (f.deactivate().outcome == Outcome::deactivated);
        CHECK (! f.activation->isActivated());
        CHECK (ActivationStore (f.scratch.file()).load().license.isEmpty());
    }

    // Anything else: kept, still activated, with the reason.
    for (const auto& reply : { offlineReply(), rawReply (500, "oops"), failureReply (403, "invalid_key", invalidKeyText()),
                               failureReply (400, "bad_request", "Bad request"), rawReply (200, "<html>portal</html>"),
                               rawReply (403, "<html>denied</html>") })
    {
        Fixture f;
        activated (f);
        const auto before = ActivationStore (f.scratch.file()).load();

        f.transport->push (reply);
        const auto result = f.deactivate();
        CHECK_MSG (! result.succeeded(), reply.status << " " << reply.body);
        CHECK (result.message.isNotEmpty());
        CHECK (f.activation->isActivated());
        CHECK (ActivationStore (f.scratch.file()).load() == before);
    }

    // Not activated: nothing to send.
    {
        Fixture f;
        CHECK (f.deactivate().outcome == Outcome::deactivated);
        CHECK (f.transport->numRequests() == 0);
    }
}

PROREF_TEST (activationIsSeenByOtherInstancesAndProcesses)
{
    // Two activations on one file stand for two processes (each has its own).
    ScratchFolder scratch;
    const auto key = makeKey (37);
    auto transportA = std::make_shared<FakeTransport>();
    auto transportB = std::make_shared<FakeTransport>();
    auto a = std::make_shared<Activation> (testOptions (transportA, scratch.file()));
    auto b = std::make_shared<Activation> (testOptions (transportB, scratch.file()));

    ListenerProbe probeB;
    b->addListener (&probeB);

    transportA->push (activatedReply (key, testMachineId()));
    std::optional<Result> got;
    CHECK (! a->activate (key, [&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (a->isActivated());

    // B reads the file only when it looks again: when an editor opens (refresh) or the panel polls.
    CHECK (! b->isActivated());
    b->refreshIfChanged();
    CHECK (b->isActivated());
    CHECK (probeB.calls == 1 && probeB.last);

    // Nothing changed since: looking again reads nothing.
    b->refreshIfChanged();
    CHECK (probeB.calls == 1);

    // Deactivated in A: B sees it at its next look.
    transportA->push (deactivatedReply());
    got.reset();
    CHECK (! a->deactivate ([&got] (const Result& r) { got = r; }).has_value());
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    b->refresh();
    CHECK (! b->isActivated());
    CHECK (probeB.calls == 2 && ! probeB.last);

    b->removeListener (&probeB);
    CHECK (transportB->numRequests() == 0);
}

PROREF_TEST (activationRequestsAreOneAtATimeAndOffTheMessageThread)
{
    Fixture f;
    const auto key = makeKey (38);
    f.transport->hold();
    f.transport->push (activatedReply (key, testMachineId()));

    std::optional<Result> got;
    const auto started = juce::Time::getMillisecondCounterHiRes();
    CHECK (! f.activation->activate (key, [&got] (const Result& r) { got = r; }).has_value());
    CHECK (juce::Time::getMillisecondCounterHiRes() - started < 100.0);     // the message thread is not kept waiting

    CHECK (f.activation->isBusy());
    CHECK (pumpUntil ([&f] { return f.transport->waiting.load(); }));
    pump (50);
    CHECK (! got.has_value());
    CHECK (! f.activation->isActivated());

    f.transport->release();
    CHECK (pumpUntil ([&got] { return got.has_value(); }));
    CHECK (got.has_value() && got->outcome == Outcome::activated);
    CHECK (! f.activation->isBusy());
}

PROREF_TEST (activationGoneMidRequestIsSafe)
{
    // The plug-in is unloaded while a request is out: the destructor stops the request (as the
    // real transport's cancel() does) and joins the thread, well within the timeout. The reply,
    // and the callback, are dropped.
    ScratchFolder scratch;
    auto transport = std::make_shared<FakeTransport>();
    transport->hold();
    transport->push (activatedReply (makeKey (39), testMachineId()));

    auto called = std::make_shared<bool> (false);

    {
        auto activation = std::make_shared<Activation> (testOptions (transport, scratch.file()));
        CHECK (! activation->activate (makeKey (39), [called] (const Result&) { *called = true; }).has_value());
        CHECK (pumpUntil ([&transport] { return transport->waiting.load(); }));

        const auto started = juce::Time::getMillisecondCounterHiRes();
        activation.reset();
        CHECK (juce::Time::getMillisecondCounterHiRes() - started < 2000.0);
    }

    CHECK (transport->cancels == 1);
    pump (100);
    CHECK (! *called);
    CHECK (! scratch.file().exists());

    // A reply that has already been posted to the message thread when the activation goes: dropped too.
    {
        auto transport2 = std::make_shared<FakeTransport>();
        transport2->push (activatedReply (makeKey (39), testMachineId()));
        auto activation = std::make_shared<Activation> (testOptions (transport2, scratch.file()));
        CHECK (! activation->activate (makeKey (39), [called] (const Result&) { *called = true; }).has_value());

        // Wait for the worker to have answered, without running the message loop.
        const auto end = juce::Time::getMillisecondCounter() + 2000;
        while (transport2->numRequests() == 0 && juce::Time::getMillisecondCounter() < end)
            juce::Thread::sleep (2);
        juce::Thread::sleep (50);

        activation.reset();
        pump (100);
        CHECK (! *called);
    }
}

PROREF_TEST (activationTheDefaultsAreTheStores)
{
    // Only looked at, never used: no file is read and nothing is sent.
    const auto options = Activation::defaultOptions();

    // The store's one address, for activating and deactivating alike.
    CHECK (options.serverBaseUrl == "https://store.anymeansaudio.com");
    CHECK (options.serverBaseUrl.startsWith ("https://"));
    CHECK (options.serverBaseUrl + activatePath == "https://store.anymeansaudio.com/api/activate");
    CHECK (options.serverBaseUrl + deactivatePath == "https://store.anymeansaudio.com/api/deactivate");
    CHECK (options.terms.productId == "prod_VogR9uRJf6XFHl");
    CHECK (juce::String::toHexString (options.terms.publicKey.data(), 32, 0)
           == "7acdbd078095b8d36a9c91dfaa2166c820fbb382bc71d8659bfd1153231e2307");
    CHECK (options.timeoutMs == 15000);
    CHECK (options.transport != nullptr);
    CHECK (options.machineId == thisMachineId());
    CHECK (juce::String (config::supportEmail) == "support@anymeansaudio.com");

    // Beside the interface's preferences, under the user's own folder, never a DAW project.
    CHECK (options.file.getFileName() == "ProRef.activation");
    CHECK (options.file.getParentDirectory().getFileName() == "Anymeans");
    CHECK (options.file.isAChildOf (juce::File::getSpecialLocation (juce::File::userHomeDirectory)));
}

PROREF_TEST (machineIdIsAnonymousAndStable)
{
    const auto id = thisMachineId();

    // The system gives this computer an ID (JUCE's own tests expect one everywhere).
    CHECK (isWellFormedMachineId (id));
    CHECK (id == thisMachineId());
    CHECK (id == machineIdFromDeviceId (juce::SystemStats::getUniqueDeviceID()));
    CHECK (! id.containsIgnoreCase (juce::SystemStats::getUniqueDeviceID()));

    // SHA-256 of "AnyMeans:" + the device ID, lower-case hex (worked out independently with Python's hashlib).
    CHECK (machineIdFromDeviceId ("ABC") == "8add5916f7b7c65460de5e83bc9cbedbfd4f46aaa6e1d8c569d0e8acdbe95e7c");
    CHECK (machineIdFromDeviceId (juce::String::fromUTF8 ("caf\xc3\xa9")) == "a22ba1d9415ca5510b9e95e4caaa3ec382e1bd512df825111f383a239a5ca9f5");
    CHECK (machineIdFromDeviceId ("ABC") != machineIdFromDeviceId ("ABD"));
    CHECK (machineIdFromDeviceId ({}).isEmpty());
    CHECK (machineIdFromDeviceId ("  ").isEmpty());

    CHECK (! isWellFormedMachineId (id.substring (1)));
    CHECK (! isWellFormedMachineId ("g" + id.substring (1)));
}
