#include "ReferenceLibrary.h"

#include "ReferenceLoader.h"
#include "dsp/Packed.h"

#include <cmath>
#include <limits>

namespace proref::reference
{
namespace
{
    const juce::Identifier slotType { "Slot" };
    const juce::Identifier activeId { "active" };
    const juce::Identifier indexId { "index" };
    const juce::Identifier pathId { "path" };
    const juce::Identifier nameId { "name" };
    const juce::Identifier hashId { "hash" };
    const juce::Identifier durationId { "duration" };
    const juce::Identifier regionStartId { "regionStart" };
    const juce::Identifier regionEndId { "regionEnd" };
    const juce::Identifier profileSecondsId { "profileSeconds" };
    const juce::Identifier integratedId { "integrated" };
    const juce::Identifier rangeId { "range" };
    const juce::Identifier truePeakId { "truePeak" };
    const juce::Identifier spectrumId { "spectrum" };
    const juce::Identifier overviewId { "overview" };
    const juce::Identifier dynamicsId { "dynamics" };
    const juce::Identifier dynamicsStartId { "dynamicsStart" };
    const juce::Identifier dynamicsEndId { "dynamicsEnd" };
    const juce::Identifier stereoId { "stereo" };

    // A region's dynamics as they are saved. Per band: its 201 levels in hundredths of a decibel,
    // the contrast in thousandths, the seconds in tenths and whether it is thin.
    constexpr int valuesPerBand = dsp::ReferenceDynamics::quantilePoints + 3;
    constexpr size_t dynamicsBytes = 2 * static_cast<size_t> (dsp::BandLayout::numBands) * static_cast<size_t> (valuesPerBand);
    constexpr float perDb = 100.0f, perContrast = 1000.0f, perSecond = 10.0f;

    // Where each number can be: what dsp::measureReference() keeps to.
    constexpr int quantileLow = -8000, quantileHigh = 4000;     // -80 to +40 dB
    constexpr int contrastHigh = 10000;                         // 0 to 10

    constexpr float minusInfinity = -std::numeric_limits<float>::infinity();

    bool validSlot (int slot) noexcept { return slot >= 0 && slot < ReferenceLibrary::numSlots; }

    /** A level for the state: minus infinity is written as a very low number, which every reader of
        XML can carry.
    */
    double toStored (double level) { return std::isfinite (level) ? level : -1000.0; }
    double fromStored (double level) { return std::isfinite (level) && level > -999.0 ? level : dsp::minusInfinity; }

    juce::MemoryBlock packSpectrum (const Profile& p)
    {
        // The three curves in decibels, as 16-bit hundredths: 1.5 KB instead of 3 KB of floats.
        juce::MemoryBlock block (3 * dsp::gridPoints * sizeof (std::int16_t));
        auto* out = static_cast<std::int16_t*> (block.getData());

        for (const auto* curve : { &p.mean, &p.low, &p.high })
            for (const auto value : *curve)
                *out++ = static_cast<std::int16_t> (juce::jlimit (-32000, 32000, juce::roundToInt (dsp::powerToDb (value) * 100.0f)));

        return block;
    }

    bool unpackSpectrum (const juce::MemoryBlock& block, Profile& p)
    {
        if (block.getSize() != 3 * dsp::gridPoints * sizeof (std::int16_t))
            return false;

        const auto* in = static_cast<const std::int16_t*> (block.getData());

        for (auto* curve : { &p.mean, &p.low, &p.high })
            for (auto& value : *curve)
                value = std::pow (10.0f, static_cast<float> (*in++) / 1000.0f);

        return true;
    }

    juce::MemoryBlock packOverview (const Overview& o)
    {
        juce::MemoryBlock block (2 * Overview::columns);
        auto* out = static_cast<std::int8_t*> (block.getData());

        for (int i = 0; i < Overview::columns; ++i)
        {
            *out++ = static_cast<std::int8_t> (juce::jlimit (-127, 0, juce::roundToInt (o.minimum[static_cast<size_t> (i)] * 127.0f)));
            *out++ = static_cast<std::int8_t> (juce::jlimit (0, 127, juce::roundToInt (o.maximum[static_cast<size_t> (i)] * 127.0f)));
        }

        return block;
    }

    std::shared_ptr<const Overview> unpackOverview (const juce::MemoryBlock& block)
    {
        if (block.getSize() != 2 * Overview::columns)
            return nullptr;

        auto overview = std::make_shared<Overview>();
        overview->minimum.resize (Overview::columns);
        overview->maximum.resize (Overview::columns);
        const auto* in = static_cast<const std::int8_t*> (block.getData());

        for (int i = 0; i < Overview::columns; ++i)
        {
            overview->minimum[static_cast<size_t> (i)] = juce::jlimit (-1.0f, 0.0f, static_cast<float> (*in++) / 127.0f);
            overview->maximum[static_cast<size_t> (i)] = juce::jlimit (0.0f, 1.0f, static_cast<float> (*in++) / 127.0f);
        }

        return overview;
    }
}

const juce::Identifier ReferenceLibrary::stateType { "References" };

juce::String ReferenceLibrary::packDynamics (const dsp::ReferenceDynamics& dynamics)
{
    // What was never measured is nothing: it does not come back as a measurement of zeros.
    if (! dynamics.valid)
        return {};

    dsp::PackedWriter writer (dynamicsBytes / 2);

    for (const auto& band : dynamics.bands)
    {
        for (const auto level : band.quantile)
            writer.add (level, perDb);

        writer.add (band.contrast, perContrast);
        writer.add (band.seconds, perSecond);
        writer.addWhole (band.thin ? 1 : 0);
    }

    return juce::MemoryBlock (writer.getBytes().data(), writer.getBytes().size()).toBase64Encoding();
}

dsp::ReferenceDynamics ReferenceLibrary::unpackDynamics (const juce::String& text)
{
    juce::MemoryBlock block;

    if (! block.fromBase64Encoding (text) || block.getSize() != dynamicsBytes)
        return {};

    dsp::PackedReader reader (block.getData(), block.getSize());
    dsp::ReferenceDynamics dynamics;

    for (auto& band : dynamics.bands)
    {
        // Levels put in order never fall from one to the next (but for the last digit kept).
        auto before = quantileLow;

        for (auto& level : band.quantile)
        {
            const auto whole = reader.next();

            if (whole < quantileLow || whole > quantileHigh || whole < before - 1)
                return {};

            before = whole;
            level = static_cast<float> (whole) / perDb;
        }

        const auto contrast = reader.next();
        const auto seconds = reader.next();
        const auto thin = reader.next();

        if (contrast < 0 || contrast > contrastHigh || seconds < 0 || (thin != 0 && thin != 1))
            return {};

        band.contrast = static_cast<float> (contrast) / perContrast;
        band.seconds = static_cast<float> (seconds) / perSecond;
        band.thin = thin == 1;
    }

    dynamics.valid = true;
    return dynamics;
}

juce::String ReferenceLibrary::packStereo (const dsp::ReferenceStereo& stereo)
{
    if (! stereo.valid)
        return {};

    dsp::PackedWriter writer (static_cast<size_t> (dsp::packedReferenceStereoBytes) / 2);
    dsp::packReferenceStereo (stereo, writer);
    return juce::MemoryBlock (writer.getBytes().data(), writer.getBytes().size()).toBase64Encoding();
}

dsp::ReferenceStereo ReferenceLibrary::unpackStereo (const juce::String& text)
{
    juce::MemoryBlock block;
    dsp::ReferenceStereo stereo;

    if (! block.fromBase64Encoding (text))
        return {};

    dsp::PackedReader reader (block.getData(), block.getSize());
    return dsp::unpackReferenceStereo (reader, stereo) ? stereo : dsp::ReferenceStereo {};
}

ReferenceLibrary::ReferenceLibrary (ReferencePlayer& playerToFeed)
    : juce::Thread ("ProRef reference loader"), player (playerToFeed)
{
}

ReferenceLibrary::~ReferenceLibrary()
{
    signalThreadShouldExit();
    notify();
    stopThread (10000);
    player.setAudio (nullptr, 0, 0);
}

void ReferenceLibrary::setSessionRate (double sampleRate)
{
    const juce::ScopedLock sl (lock);

    if (std::abs (sampleRate - sessionRate) < 1.0e-6)
        return;

    sessionRate = sampleRate;

    // What is in memory is at the old rate: it must not be played at the new one.
    if (slots[static_cast<size_t> (active)].status == Status::ready || slots[static_cast<size_t> (active)].status == Status::loading)
        startLoadingActive();
}

void ReferenceLibrary::load (int slot, const juce::File& file)
{
    if (! validSlot (slot))
        return;

    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[static_cast<size_t> (slot)];
        s = {};
        s.file = file;
        s.name = file.getFileNameWithoutExtension();
        s.status = Status::ready;
        active = slot;
        startLoadingActive();
    }

    sendChangeMessage();
}

void ReferenceLibrary::clear (int slot)
{
    if (! validSlot (slot))
        return;

    {
        const juce::ScopedLock sl (lock);
        slots[static_cast<size_t> (slot)] = {};

        if (slot == active)
            startLoadingActive();
    }

    sendChangeMessage();
}

void ReferenceLibrary::setActive (int slot)
{
    if (! validSlot (slot))
        return;

    {
        const juce::ScopedLock sl (lock);

        if (slot == active)
            return;

        active = slot;
        startLoadingActive();
    }

    sendChangeMessage();
}

int ReferenceLibrary::getActive() const
{
    const juce::ScopedLock sl (lock);
    return active;
}

ReferenceLibrary::Slot ReferenceLibrary::getSlot (int slot) const
{
    const juce::ScopedLock sl (lock);
    return validSlot (slot) ? slots[static_cast<size_t> (slot)] : Slot {};
}

ReferenceAudio::Ptr ReferenceLibrary::getActiveAudio() const
{
    const juce::ScopedLock sl (lock);
    return activeAudio;
}

ReferenceLibrary::DynamicsTake ReferenceLibrary::getDynamicsTake() const
{
    const juce::ScopedLock sl (lock);
    const auto& s = slots[static_cast<size_t> (active)];

    DynamicsTake take;
    take.slot = active;
    take.status = s.status;
    take.name = s.name;
    take.hash = s.hash;
    take.region = s.region;
    take.audio = activeAudio;

    // What was measured of another region says nothing about this one.
    if (s.dynamics.valid && sameRegion (s.dynamicsRegion, s.region))
    {
        take.dynamics = s.dynamics;
        take.stereo = s.stereo;
    }

    return take;
}

bool ReferenceLibrary::setDynamics (int slot, const juce::String& hash, Region region, const dsp::ReferenceDynamics& dynamics)
{
    if (! validSlot (slot))
        return false;

    // What is kept is what a session saves and loads again, down to the sign of a zero: a match
    // made now and one made after the session is opened again are made from the very same
    // numbers. (What is measured keeps to what can be saved, so nothing else changes here.)
    const auto asSaved = dynamics.valid ? unpackDynamics (packDynamics (dynamics)) : dsp::ReferenceDynamics {};
    jassert (asSaved.valid == dynamics.valid);

    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[static_cast<size_t> (slot)];

        // Measuring takes a moment: the slot may hold another file by now, or none.
        if (s.status == Status::empty || s.hash != hash)
            return false;

        // A width that was kept for another region does not stay beside these.
        if (! (s.dynamics.valid && sameRegion (s.dynamicsRegion, region)))
            s.stereo = {};

        s.dynamics = asSaved.valid ? asSaved : dynamics;
        s.dynamicsRegion = region;
    }

    sendChangeMessage();
    return true;
}

bool ReferenceLibrary::setStereo (int slot, const juce::String& hash, Region region, const dsp::ReferenceStereo& stereo)
{
    if (! validSlot (slot))
        return false;

    // As with the dynamics: what is kept is what a session saves and loads again.
    const auto asSaved = unpackStereo (packStereo (stereo));
    jassert (asSaved.valid == stereo.valid);

    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[static_cast<size_t> (slot)];

        if (s.status == Status::empty || s.hash != hash || ! s.dynamics.valid || ! sameRegion (s.dynamicsRegion, region))
            return false;

        s.stereo = asSaved;
    }

    sendChangeMessage();
    return true;
}

void ReferenceLibrary::setRegion (int slot, Region region)
{
    if (! validSlot (slot))
        return;

    {
        const juce::ScopedLock sl (lock);
        auto& s = slots[static_cast<size_t> (slot)];

        if (s.status == Status::empty)
            return;

        if (slot == active && activeAudio != nullptr)
        {
            s.region = activeAudio->clamp (region);
            updateProfile (slot);
            const auto samples = activeAudio->samplesOf (s.region);
            player.setRegion (samples.first, samples.second);
            publishActive();
        }
        else
        {
            // Not in memory: the region is kept, and measured when the slot is next loaded.
            if (! std::isfinite (region.start) || ! std::isfinite (region.end) || region.start < 0.0 || region.end < 0.0)
                region = {};

            s.region = region;
        }
    }

    sendChangeMessage();
}

void ReferenceLibrary::findLoudest()
{
    Region region;

    {
        const juce::ScopedLock sl (lock);

        if (activeAudio == nullptr)
            return;

        region = activeAudio->loudest (20.0);
    }

    setRegion (getActive(), region);
}

void ReferenceLibrary::updateProfile (int slot)
{
    auto& s = slots[static_cast<size_t> (slot)];

    if (slot == active && activeAudio != nullptr)
        s.profile = activeAudio->profile (s.region);
}

void ReferenceLibrary::publishActive()
{
    const auto& s = slots[static_cast<size_t> (active)];
    const auto usable = s.profile.valid && (s.status == Status::ready || s.status == Status::offline || s.status == Status::loading);

    activeLoudness.store (usable && std::isfinite (s.profile.integrated) ? static_cast<float> (s.profile.integrated) : minusInfinity, std::memory_order_release);
    activeTruePeak.store (usable && std::isfinite (s.profile.truePeak) ? static_cast<float> (s.profile.truePeak) : minusInfinity, std::memory_order_release);
}

void ReferenceLibrary::startLoadingActive()
{
    // Whatever was in memory belongs to another slot, file or rate.
    activeAudio = nullptr;
    player.setAudio (nullptr, 0, 0);

    auto& s = slots[static_cast<size_t> (active)];
    ++wanted;
    wantedFile = juce::File();

    if (s.status == Status::loading)
        s.status = Status::ready;

    if (s.status == Status::ready || s.status == Status::offline)
    {
        if (! s.file.existsAsFile())
        {
            s.status = Status::offline;
        }
        else
        {
            s.status = Status::loading;

            if (sessionRate > 0.0)
            {
                wantedFile = s.file;
                wantedRate = sessionRate;
                busy.store (true);

                if (! isThreadRunning())
                    startThread (juce::Thread::Priority::low);

                notify();
            }
        }
    }

    publishActive();
}

void ReferenceLibrary::run()
{
    while (! threadShouldExit())
    {
        juce::File file;
        double rate = 0.0;
        int generation = 0;

        {
            const juce::ScopedLock sl (lock);
            generation = wanted.load();

            if (generation != loaded)
            {
                file = wantedFile;
                rate = wantedRate;
                loaded = generation;
            }
        }

        if (file == juce::File())
        {
            {
                const juce::ScopedLock sl (lock);

                if (wanted.load() == loaded)
                    busy.store (false);
            }

            player.collectGarbage();
            wait (500);
            continue;
        }

        auto result = loadReference (file, rate, [this, generation] { return threadShouldExit() || wanted.load() != generation; });

        {
            const juce::ScopedLock sl (lock);

            if (wanted.load() != generation)
                continue;       // something else is wanted by now

            auto& s = slots[static_cast<size_t> (active)];

            if (result.audio != nullptr)
            {
                activeAudio = result.audio;
                s.status = Status::ready;
                s.message.clear();

                // Another file than the one that was measured (it was changed on the disk, or
                // the session names one that is not the one it was saved with): how its levels
                // move is not known yet.
                if (result.hash != s.hash)
                {
                    s.dynamics = {};
                    s.stereo = {};
                    s.dynamicsRegion = {};
                }

                s.hash = result.hash;
                s.duration = activeAudio->getDuration();
                s.region = activeAudio->clamp (s.region);
                s.overview = std::make_shared<const Overview> (activeAudio->getOverview());
                updateProfile (active);

                const auto samples = activeAudio->samplesOf (s.region);
                player.setAudio (activeAudio, samples.first, samples.second);
            }
            else if (! result.stopped)
            {
                s.status = file.existsAsFile() ? Status::failed : Status::offline;
                s.message = result.error;
            }

            publishActive();
            busy.store (false);
        }

        sendChangeMessage();
    }
}

bool ReferenceLibrary::waitUntilLoaded (int timeoutMs) const
{
    const auto deadline = juce::Time::getMillisecondCounter() + static_cast<juce::uint32> (timeoutMs);

    while (busy.load())
    {
        if (juce::Time::getMillisecondCounter() > deadline)
            return false;

        juce::Thread::sleep (5);
    }

    return true;
}

juce::ValueTree ReferenceLibrary::toState() const
{
    const juce::ScopedLock sl (lock);
    juce::ValueTree tree (stateType);
    tree.setProperty (activeId, active, nullptr);

    for (int i = 0; i < numSlots; ++i)
    {
        const auto& s = slots[static_cast<size_t> (i)];

        if (s.status == Status::empty)
            continue;

        juce::ValueTree slot (slotType);
        slot.setProperty (indexId, i, nullptr);
        slot.setProperty (pathId, s.file.getFullPathName(), nullptr);
        slot.setProperty (nameId, s.name, nullptr);
        slot.setProperty (hashId, s.hash, nullptr);
        slot.setProperty (durationId, s.duration, nullptr);
        slot.setProperty (regionStartId, s.region.start, nullptr);
        slot.setProperty (regionEndId, s.region.end, nullptr);

        if (s.profile.valid)
        {
            slot.setProperty (profileSecondsId, s.profile.seconds, nullptr);
            slot.setProperty (integratedId, toStored (s.profile.integrated), nullptr);
            slot.setProperty (rangeId, s.profile.range, nullptr);
            slot.setProperty (truePeakId, toStored (s.profile.truePeak), nullptr);
            slot.setProperty (spectrumId, packSpectrum (s.profile).toBase64Encoding(), nullptr);
        }

        if (s.overview != nullptr && ! s.overview->isEmpty())
            slot.setProperty (overviewId, packOverview (*s.overview).toBase64Encoding(), nullptr);

        // How the region's levels move, and which region that was: a reference whose file has
        // gone missing can then still be matched to in its dynamics.
        if (s.dynamics.valid)
        {
            slot.setProperty (dynamicsId, packDynamics (s.dynamics), nullptr);
            slot.setProperty (dynamicsStartId, s.dynamicsRegion.start, nullptr);
            slot.setProperty (dynamicsEndId, s.dynamicsRegion.end, nullptr);

            // And how wide it is, under a name of its own: the dynamics' text stays what it was.
            if (s.stereo.valid)
                slot.setProperty (stereoId, packStereo (s.stereo), nullptr);
        }

        tree.appendChild (slot, nullptr);
    }

    return tree;
}

void ReferenceLibrary::fromState (const juce::ValueTree& tree)
{
    {
        const juce::ScopedLock sl (lock);

        for (auto& s : slots)
            s = {};

        active = 0;

        if (tree.hasType (stateType))
        {
            active = juce::jlimit (0, numSlots - 1, static_cast<int> (tree.getProperty (activeId, 0)));

            for (const auto& child : tree)
            {
                const auto index = static_cast<int> (child.getProperty (indexId, -1));
                const auto path = child.getProperty (pathId).toString();

                if (! child.hasType (slotType) || ! validSlot (index) || path.isEmpty() || ! juce::File::isAbsolutePath (path))
                    continue;

                auto& s = slots[static_cast<size_t> (index)];
                s.file = juce::File (path);
                s.name = child.getProperty (nameId, s.file.getFileNameWithoutExtension()).toString().substring (0, 256);
                s.hash = child.getProperty (hashId).toString().substring (0, 64);

                const auto finite = [&child] (const juce::Identifier& id, double fallback)
                {
                    const auto value = static_cast<double> (child.getProperty (id, fallback));
                    return std::isfinite (value) ? value : fallback;
                };

                s.duration = juce::jlimit (0.0, maximumReferenceSeconds, finite (durationId, 0.0));
                s.region.start = juce::jlimit (0.0, maximumReferenceSeconds, finite (regionStartId, 0.0));
                s.region.end = juce::jlimit (0.0, maximumReferenceSeconds, finite (regionEndId, 0.0));

                juce::MemoryBlock block;

                if (block.fromBase64Encoding (child.getProperty (spectrumId).toString()) && unpackSpectrum (block, s.profile))
                {
                    s.profile.valid = true;
                    s.profile.seconds = juce::jlimit (0.0, maximumReferenceSeconds, finite (profileSecondsId, 0.0));
                    s.profile.integrated = fromStored (finite (integratedId, -1000.0));
                    s.profile.range = juce::jlimit (0.0, 100.0, finite (rangeId, 0.0));
                    s.profile.truePeak = fromStored (finite (truePeakId, -1000.0));
                }

                block.reset();

                if (block.fromBase64Encoding (child.getProperty (overviewId).toString()))
                    s.overview = unpackOverview (block);

                // Anything wrong with the dynamics loses them alone: they are measured again
                // when the file is next in memory.
                const auto dynamics = unpackDynamics (child.getProperty (dynamicsId).toString());
                const Region measured { finite (dynamicsStartId, -1.0), finite (dynamicsEndId, -1.0) };

                if (dynamics.valid && measured.start >= 0.0 && measured.start <= maximumReferenceSeconds
                    && measured.end >= 0.0 && measured.end <= maximumReferenceSeconds)
                {
                    s.dynamics = dynamics;
                    s.dynamicsRegion = measured;

                    // The same for the width, which is of that region too: a session saved
                    // before there was a stereo match has none, and neither has a damaged one.
                    s.stereo = unpackStereo (child.getProperty (stereoId).toString());
                }

                s.status = s.file.existsAsFile() ? Status::ready : Status::offline;
            }
        }

        startLoadingActive();
    }

    sendChangeMessage();
}

} // namespace proref::reference
