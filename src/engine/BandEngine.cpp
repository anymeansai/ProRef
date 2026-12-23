#include "BandEngine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <utility>

namespace proref::engine
{
namespace
{
    /** What a band is listened to with while there is no program: its level is read against
        full scale, and its gain is exactly nothing.
    */
    const dsp::BandProgram noProgram {};

    /** One sample of what a path gives. `dry` is my signal as that path has it (late, in
        Mastering), `mix` how much of the gains is heard, out of `fade`.

        Nothing heard: my signal as it came, bit for bit. In Mastering the bands add up to my
        signal exactly, so `wet` is only what the gains add to it, and at gains of nothing the
        output is my signal still. In Low latency the bands add up to my signal with its phase
        turned, so `wet` is the bands themselves, and they are crossed with my signal.
    */
    float sampleOf (bool tree, float dry, float wet, int mix, int fade) noexcept
    {
        if (mix <= 0)
            return dry;

        const auto clean = dsp::cleanSample (dry);
        const auto part = static_cast<float> (mix) / static_cast<float> (fade);

        if (! tree)
            return clean + part * wet;

        return mix >= fade ? wet : clean + part * (wet - clean);
    }

    /** Which way a number that moves by one a sample is going. */
    int stepTowards (int goal, int from) noexcept
    {
        return goal > from ? 1 : goal < from ? -1 : 0;
    }
}

//==============================================================================
void BandEngine::Band::reset() noexcept
{
    meter.reset();
    dynamics.reset();
    from = goal = 1.0f;
    goalDb = heldDb = 0.0f;
    crossLeft = 0;
    position = 0;
}

BandEngine::BandEngine()
{
    paths[1].tree = true;

    for (auto& shown : shownDb)
        shown.store (0.0f);
}

BandEngine::~BandEngine()
{
    // Nothing runs any more: what the audio thread held is ours again.
    delete held;

    for (auto* node : retired)
        delete node;
}

int BandEngine::latencyFor (double sampleRate, bool lowLatency) noexcept
{
    return lowLatency ? 0 : dsp::BandLayout::latency (sampleRate);
}

int BandEngine::warmSamplesFor (double sampleRate, bool lowLatency) noexcept
{
    return lowLatency ? 4800 * dsp::rateScale (sampleRate) : dsp::BandLayout::warmSamples (sampleRate);
}

void BandEngine::prepare (double sampleRate, int maxBlockSize)
{
    const juce::ScopedLock sl (giveLock);

    // Audio is not running: the program that was played, and anything on its way here or back,
    // is taken back. Whoever gave it gives it again.
    delete held;
    held = nullptr;
    clearing = false;

    for (auto& node : retired)
    {
        delete node;
        node = nullptr;
    }

    delete handoff.take();
    handoff.collect();

    rate = sampleRate;
    capacity = std::clamp (maxBlockSize, 64, 1024);
    cellSamples = dsp::DynamicsLayout::cellSamples (sampleRate);
    fadeSamples = std::max (1, static_cast<int> (std::lround (sampleRate * fadeSeconds)));
    swapCells = std::max (1, static_cast<int> (std::ceil (fadeSeconds * dsp::DynamicsLayout::cellRate (sampleRate))));

    fir.prepare (sampleRate);
    treeSplit.prepare (sampleRate);

    for (auto& path : paths)
    {
        for (size_t b = 0; b < path.bands.size(); ++b)
        {
            for (size_t c = 0; c < path.buffers[b].size(); ++c)
            {
                path.buffers[b][c].assign (static_cast<size_t> (capacity), 0.0f);
                path.block[b][c] = path.buffers[b][c].data();
            }

            path.bands[b].meter.prepare (cellSamples);
            path.bands[b].dynamics.prepare (sampleRate, static_cast<int> (b));
        }

        for (auto& channel : path.wet)
            channel.assign (static_cast<size_t> (capacity), 0.0f);
    }

    for (auto& channel : late)
        channel.assign (static_cast<size_t> (capacity), 0.0f);

    reset();
}

//==============================================================================
void BandEngine::giveDynamics (std::unique_ptr<dsp::DynamicsProgram> program)
{
    const juce::ScopedLock sl (giveLock);

    // "None" travels as nothing at all, so that the audio thread never looks into a program
    // that is not to be played.
    if (program != nullptr && ! program->valid)
        program.reset();

    handoff.give (std::move (program));
}

void BandEngine::collect()
{
    const juce::ScopedLock sl (giveLock);
    handoff.collect();
}

std::array<float, dsp::BandLayout::numBands> BandEngine::getGainsDb() const noexcept
{
    std::array<float, numBands> gains {};

    for (size_t b = 0; b < gains.size(); ++b)
        gains[b] = shownDb[b].load (std::memory_order_relaxed);

    return gains;
}

//==============================================================================
void BandEngine::handBackRetired() noexcept
{
    for (auto& node : retired)
        if (node != nullptr && handoff.handBack (node))
            node = nullptr;
}

void BandEngine::retire (Handoff::Node* node) noexcept
{
    if (node == nullptr || handoff.handBack (node))
        return;

    // The way back is full: nobody has collected for a long while. It waits here.
    const auto slot = std::find (retired.begin(), retired.end(), nullptr);
    jassert (slot != retired.end());

    if (slot != retired.end())
        *slot = node;
}

void BandEngine::takeProgram() noexcept
{
    handBackRetired();

    // Taking one can send two back before the block is over (a "none" itself, and the program
    // it ends). If there would be nowhere to keep them, what is offered waits.
    if (std::count (retired.begin(), retired.end(), nullptr) < 2)
        return;

    auto* node = handoff.take();

    if (node == nullptr)
        return;

    if (node->value == nullptr)
    {
        // None: the program that is played goes, once it is no longer heard.
        retire (node);
        clearing = held != nullptr;
        return;
    }

    if (held != nullptr)
    {
        // Another program while one is played. Each band goes from the gain it has to the
        // gain the new one gives it over a few cells, in dB: the two may be far apart.
        if (started)
        {
            for (auto& path : paths)
            {
                if (path.state == Path::State::idle)
                    continue;

                for (auto& band : path.bands)
                {
                    band.heldDb = band.goalDb;
                    band.crossLeft = swapCells;
                }
            }
        }

        retire (held);
    }

    // The gain computers are not started again: they have been listening all along, and go on
    // from where they stand (dsp::BandDynamics::listen).
    held = node;
    clearing = false;
}

void BandEngine::letGoIfUnheard() noexcept
{
    if (! clearing)
        return;

    for (const auto& path : paths)
        if (path.state == Path::State::running && path.mix > 0)
            return;

    retire (held);
    held = nullptr;
    clearing = false;
}

//==============================================================================
void BandEngine::start (int index) noexcept
{
    // Its split holds nothing (see leave()), or only my signal as it came (after a locked
    // plug-in): either way its bands are not those of a split that has been running all along
    // until it has been given this much audio.
    auto& path = paths[static_cast<size_t> (index)];
    path.state = Path::State::warming;
    path.warmLeft = warmSamplesFor (rate, path.tree);
    path.mix = path.mixGoal = 0;
}

void BandEngine::leave (int index) noexcept
{
    auto& path = paths[static_cast<size_t> (index)];

    if (path.tree)
        treeSplit.reset();
    else
        fir.reset();

    path.state = Path::State::idle;
    path.warmLeft = 0;
    path.mix = path.mixGoal = 0;

    for (auto& band : path.bands)
        band.reset();
}

void BandEngine::follow (int wanted) noexcept
{
    if (incoming < 0)
    {
        if (wanted != playing)
        {
            // The other Latency Mode. Its split is started beside the one that plays, which
            // goes on playing until the new one's bands are whole.
            incoming = wanted;
            cross = 0;
            crossGoal = fadeSamples;
            start (incoming);
        }

        return;
    }

    if (wanted == incoming)
    {
        crossGoal = fadeSamples;
        return;
    }

    // Back to the mode that was being left. If nothing of the new path has been heard yet it
    // is dropped; else the cross turns round where it stands.
    crossGoal = 0;

    if (cross == 0)
    {
        leave (incoming);
        incoming = -1;
    }
}

void BandEngine::setGoals (bool bypass, const BandControls& controls) noexcept
{
    // (Written so that an Amount that is not a number is none.)
    const auto amount = controls.dynamicsOn && controls.dynamicsAmount > 0.0f ? std::min (controls.dynamicsAmount, 1.0f) : 0.0f;

    if (amount < amountTo || amount > amountTo)
    {
        amountFrom = amountAfter (0);
        amountTo = amount;
        amountPosition = 0;
    }

    // Mastering: with the key off, or an Amount of nothing, the gains are not heard at all, and
    // the output is my signal bit for bit. Low latency: the key and the Amount do not move the
    // mix. They take the Amount to nothing, and with it every gain: the output stays the sum
    // of the bands, which is my signal with its phase turned. Crossing that with my signal
    // itself, as the mix does, makes a dip at each crossover for the length of the fade, and
    // a key that is pressed often must not do that.
    const auto on = held != nullptr && ! clearing && ! bypass;
    paths[0].mixGoal = on && amount > 0.0f ? fadeSamples : 0;
    paths[1].mixGoal = on ? fadeSamples : 0;
}

float BandEngine::amountAfter (int samples) const noexcept
{
    const auto position = amountPosition + samples;

    if (position >= fadeSamples)
        return amountTo;

    return amountFrom + (amountTo - amountFrom) * static_cast<float> (position) / static_cast<float> (fadeSamples);
}

//==============================================================================
void BandEngine::process (float* left, float* right, int numSamples, bool lowLatency, bool bypass, const BandControls& controls) noexcept
{
    if (rate <= 0.0)
        return;

    takeProgram();

    const auto wanted = lowLatency ? 1 : 0;
    const auto fresh = ! started || locked;

    if (locked)
    {
        // The plug-in was locked until now. Only the linear-phase split's delay was kept up,
        // if that: the path that carried the audio starts as one started while audio runs.
        locked = false;
        playing = lockedLowLatency ? 1 : 0;
        start (playing);
    }
    else if (! started)
    {
        // Before any audio there is only silence behind the splits, and their bands are whole
        // from the first sample: a bounce is processed from its first sample.
        playing = wanted;
        paths[static_cast<size_t> (playing)].state = Path::State::running;
    }

    follow (wanted);
    setGoals (bypass, controls);

    if (fresh)
    {
        // Nothing was heard that a jump could be heard against.
        amountFrom = amountTo;
        amountPosition = fadeSamples;
    }

    if (! started)
    {
        auto& path = paths[static_cast<size_t> (playing)];
        path.mix = path.mixGoal;
        started = true;
    }

    letGoIfUnheard();

    // In pieces, each of which ends where something starts or stops (a split is warm, a fade is
    // over): within a piece every fade either runs all the way through or stands still. Where
    // the pieces end depends on the audio's own count of samples alone, so the output is the
    // same whatever the host's block size.
    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (numSamples - done, untilSomethingChanges());
        render (left + done, right + done, count);
        moveOn (count);
        done += count;
    }

    publish();
    blockCount.fetch_add (1, std::memory_order_relaxed);
    handBackRetired();
}

int BandEngine::untilSomethingChanges() const noexcept
{
    auto samples = capacity;

    for (const auto& path : paths)
    {
        if (path.state == Path::State::warming)
            samples = std::min (samples, path.warmLeft);
        else if (path.state == Path::State::running && path.mix != path.mixGoal)
            samples = std::min (samples, std::abs (path.mixGoal - path.mix));
    }

    if (incoming >= 0 && paths[static_cast<size_t> (incoming)].state == Path::State::running && cross != crossGoal)
        samples = std::min (samples, std::abs (crossGoal - cross));

    return std::max (1, samples);
}

void BandEngine::render (float* left, float* right, int count) noexcept
{
    auto& linear = paths[0];
    auto& low = paths[1];
    const auto firRuns = linear.state != Path::State::idle;
    const auto treeRuns = low.state != Path::State::idle;

    // The tree first: it reads my signal before the other split puts the late one in its place.
    if (treeRuns)
        treeSplit.process (left, right, count, low.block);

    std::array<const float*, 2> dry { left, right };        // my signal as it came: Low latency's
    std::array<const float*, 2> delayed { left, right };    // and as late as the linear-phase split: Mastering's

    if (firRuns && treeRuns)
    {
        fir.process (left, right, count, late[0].data(), late[1].data(), linear.block);
        delayed = { late[0].data(), late[1].data() };
    }
    else if (firRuns)
    {
        fir.process (left, right, count, left, right, linear.block);
    }

    for (auto& path : paths)
        if (path.state == Path::State::running)
            play (path, count);

    const auto& now = paths[static_cast<size_t> (playing)];
    const auto* next = incoming >= 0 && paths[static_cast<size_t> (incoming)].state == Path::State::running
                         ? &paths[static_cast<size_t> (incoming)] : nullptr;

    // Most of the time nothing is heard of the gains, and my signal is already where it goes.
    if (next == nullptr && ! isHeard (now) && (now.tree || ! treeRuns))
        return;

    const auto nowStep = now.state == Path::State::running ? stepTowards (now.mixGoal, now.mix) : 0;
    const auto nextStep = next != nullptr ? stepTowards (next->mixGoal, next->mix) : 0;
    const auto crossStep = next != nullptr ? stepTowards (crossGoal, cross) : 0;
    const std::array<float*, 2> output { left, right };

    for (size_t c = 0; c < output.size(); ++c)
    {
        auto* out = output[c];
        const auto* nowDry = now.tree ? dry[c] : delayed[c];
        const auto* nowWet = now.wet[c].data();

        if (next == nullptr)
        {
            for (int i = 0; i < count; ++i)
                out[i] = sampleOf (now.tree, nowDry[i], nowWet[i], now.mix + nowStep * (i + 1), fadeSamples);

            continue;
        }

        // Both modes at once, on the way from one to the other.
        const auto* nextDry = next->tree ? dry[c] : delayed[c];
        const auto* nextWet = next->wet[c].data();

        for (int i = 0; i < count; ++i)
        {
            const auto position = cross + crossStep * (i + 1);
            auto sample = sampleOf (now.tree, nowDry[i], nowWet[i], now.mix + nowStep * (i + 1), fadeSamples);

            if (position > 0)
            {
                const auto other = sampleOf (next->tree, nextDry[i], nextWet[i], next->mix + nextStep * (i + 1), fadeSamples);
                sample = position >= fadeSamples ? other
                                                 : sample + static_cast<float> (position) / static_cast<float> (fadeSamples) * (other - sample);
            }

            out[i] = sample;
        }
    }
}

void BandEngine::play (Path& path, int count) noexcept
{
    // The same for every band, and the same as the solver's own playing of a program
    // (docs/BUILD_PLAN.md, 2.7): a sample is given the gain of its place on the straight line
    // across its cell, then counted into the cell's power, and the cell that it completes
    // says where the line across the next cell goes.
    if (! isHeard (path))
    {
        // Only listened to: the gains are kept up, and nothing is made with them.
        for (size_t b = 0; b < path.bands.size(); ++b)
        {
            auto& band = path.bands[b];
            const auto* l = path.block[b][0];
            const auto* r = path.block[b][1];

            for (int i = 0; i < count; ++i)
            {
                ++band.position;

                if (band.meter.add (l[i] * l[i] + r[i] * r[i]))
                    endCell (path, band, b, i);
            }
        }

        return;
    }

    // Mastering adds up only what the gains change, (gain - 1) of each band: my signal itself
    // is added to that as it came, with nothing rounded. Low latency adds up the bands.
    const auto own = path.tree ? 0.0f : 1.0f;
    const auto length = static_cast<float> (cellSamples);
    auto* wetLeft = path.wet[0].data();
    auto* wetRight = path.wet[1].data();
    std::fill (wetLeft, wetLeft + count, 0.0f);
    std::fill (wetRight, wetRight + count, 0.0f);

    for (size_t b = 0; b < path.bands.size(); ++b)
    {
        auto& band = path.bands[b];
        const auto* l = path.block[b][0];
        const auto* r = path.block[b][1];

        for (int i = 0; i < count; ++i)
        {
            const auto gain = band.from + (band.goal - band.from) * static_cast<float> (band.position + 1) / length;
            wetLeft[i] += (gain - own) * l[i];
            wetRight[i] += (gain - own) * r[i];
            ++band.position;

            if (band.meter.add (l[i] * l[i] + r[i] * r[i]))
                endCell (path, band, b, i);
        }
    }
}

void BandEngine::endCell (const Path& path, Band& band, size_t b, int sample) noexcept
{
    const auto& program = held != nullptr ? held->value->bands[b] : noProgram;
    auto db = band.dynamics.advance (band.meter.up, band.meter.down, program, amountAfter (sample + 1), path.tree);

    if (band.crossLeft > 0)
    {
        // A new program is taking over from the one before.
        --band.crossLeft;

        if (band.crossLeft > 0)
            db = band.heldDb + (db - band.heldDb) * static_cast<float> (swapCells - band.crossLeft) / static_cast<float> (swapCells);
    }

    band.from = band.goal;
    band.goalDb = db;
    band.goal = dsp::gainFromDb (db);
    band.position = 0;
}

void BandEngine::moveOn (int count) noexcept
{
    amountPosition = std::min (fadeSamples, amountPosition + count);

    // The fades of what was running in these samples.
    for (auto& path : paths)
        if (path.state == Path::State::running)
            path.mix += std::clamp (path.mixGoal - path.mix, -count, count);

    if (incoming >= 0 && paths[static_cast<size_t> (incoming)].state == Path::State::running)
        cross += std::clamp (crossGoal - cross, -count, count);

    // A split that is warm now: its bands are whole from the next sample on.
    for (const auto index : { playing, incoming })
    {
        if (index < 0 || paths[static_cast<size_t> (index)].state != Path::State::warming)
            continue;

        auto& path = paths[static_cast<size_t> (index)];
        path.warmLeft -= count;

        if (path.warmLeft > 0)
            continue;

        const auto& source = paths[static_cast<size_t> (playing)];
        path.state = Path::State::running;

        if (index == incoming && source.state == Path::State::running)
        {
            // The other mode's gain computers have heard this same music all along. The new
            // path's go on from where those stand, each band at the gain it has there, and
            // do not start again from nothing: started afresh they would take the first cell
            // they hear for how the band has always been, and play the next second wrong.
            for (size_t b = 0; b < path.bands.size(); ++b)
            {
                auto& band = path.bands[b];
                const auto& other = source.bands[b];
                band.dynamics = other.dynamics;
                band.from = other.from + (other.goal - other.from) * static_cast<float> (other.position) / static_cast<float> (cellSamples);
                band.goal = other.goal;
                band.goalDb = other.goalDb;
                band.heldDb = other.heldDb;
                band.crossLeft = other.crossLeft;
                band.position = 0;
                band.meter.reset();
            }
        }
        else
        {
            // There is nothing to go on from: the plug-in was locked, and nothing listened.
            for (auto& band : path.bands)
                band.reset();
        }

        // The incoming path is not heard yet, so its gains may be in full at once. The one that
        // plays is heard: its gains come in over the fade.
        path.mix = index == incoming ? path.mixGoal : 0;
    }

    // The way from one mode to the other is over, or the way back.
    if (incoming >= 0 && paths[static_cast<size_t> (incoming)].state == Path::State::running)
    {
        if (cross >= fadeSamples && crossGoal >= fadeSamples)
        {
            leave (playing);
            playing = incoming;
            incoming = -1;
            cross = crossGoal = 0;
        }
        else if (cross <= 0 && crossGoal <= 0)
        {
            leave (incoming);
            incoming = -1;
        }
    }

    letGoIfUnheard();
}

void BandEngine::publish() noexcept
{
    const auto shownOf = [this] (const Path& path, size_t b)
    {
        return path.state == Path::State::running ? static_cast<float> (path.mix) / static_cast<float> (fadeSamples) * path.bands[b].goalDb
                                                  : 0.0f;
    };

    for (size_t b = 0; b < shownDb.size(); ++b)
    {
        auto db = shownOf (paths[static_cast<size_t> (playing)], b);

        if (incoming >= 0)
            db += static_cast<float> (cross) / static_cast<float> (fadeSamples) * (shownOf (paths[static_cast<size_t> (incoming)], b) - db);

        shownDb[b].store (db, std::memory_order_relaxed);
    }
}

//==============================================================================
void BandEngine::processLocked (float* left, float* right, int numSamples, bool lowLatency) noexcept
{
    if (rate <= 0.0)
        return;

    if (! locked || lockedLowLatency != lowLatency)
    {
        // Whatever the bands were doing is over, at once: a locked plug-in is its input, as
        // late as the Latency Mode says, and nothing else.
        for (auto& path : paths)
        {
            path.state = Path::State::idle;
            path.warmLeft = 0;
            path.mix = path.mixGoal = 0;

            for (auto& band : path.bands)
                band.reset();
        }

        // The tree is not given anything while the plug-in is locked, and in Low latency the
        // linear-phase split is not either: a split that is left standing would come back
        // with audio from before in it.
        treeSplit.reset();

        if (lowLatency)
            fir.reset();

        incoming = -1;
        cross = crossGoal = 0;

        for (auto& shown : shownDb)
            shown.store (0.0f, std::memory_order_relaxed);

        locked = true;
        lockedLowLatency = lowLatency;
        started = true;
    }

    if (! lowLatency)
        fir.processDelayOnly (left, right, numSamples, left, right);

    blockCount.fetch_add (1, std::memory_order_relaxed);
    handBackRetired();
}

void BandEngine::reset() noexcept
{
    fir.reset();
    treeSplit.reset();

    for (auto& path : paths)
    {
        path.state = Path::State::idle;
        path.warmLeft = 0;
        path.mix = path.mixGoal = 0;

        for (auto& band : path.bands)
            band.reset();
    }

    playing = 0;
    incoming = -1;
    cross = crossGoal = 0;
    amountFrom = amountTo = 0.0f;
    amountPosition = fadeSamples;
    started = false;
    locked = false;

    for (auto& shown : shownDb)
        shown.store (0.0f, std::memory_order_relaxed);
}

} // namespace proref::engine
