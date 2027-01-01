#include "BandEngine.h"

#include "dsp/StereoSolve.h"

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

    /** True if the stereo half gives a band of this split a side gain: 0 is the linear-phase
        split, 1 the tree. (Written so that a gain that is not a number counts as none.)
    */
    bool movesTheSide (const dsp::StereoProgram& stereo, size_t split) noexcept
    {
        for (const auto& band : stereo.sideDb)
            if (band[split] < 0.0f || band[split] > 0.0f)
                return true;

        return false;
    }

    /** True if a stereo half's gains are ones to play: every gain in it is a number that a side
        gain may be, and one of them is not 0. The audio thread turns each gain into a factor
        without looking at it again, so a gain that is no such number is stopped here. And a
        half whose gains are all 0, given alone, would be a program to play: Low latency would
        then give the tree's bands in my signal's place, for nothing.
    */
    bool hasGainsToPlay (const dsp::StereoProgram& stereo) noexcept
    {
        for (const auto& band : stereo.sideDb)
            for (const auto db : band)
                if (! (db >= dsp::StereoLayout::narrowMaxDb && db <= dsp::StereoLayout::widenMaxDb))
                    return false;

        return movesTheSide (stereo, 0) || movesTheSide (stereo, 1);
    }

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
    sideFrom = sideGoal = 1.0f;
    sideGoalDb = heldSideDb = 0.0f;
    crossLeft = 0;
    position = 0;
}

BandEngine::BandEngine()
{
    paths[1].tree = true;

    for (auto& shown : shownDb)
        shown.store (0.0f);

    for (auto& shown : shownSideDb)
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
void BandEngine::give (std::unique_ptr<dsp::EngineProgram> program)
{
    const juce::ScopedLock sl (giveLock);

    if (program != nullptr)
    {
        // A stereo half whose gains are not ones to play is no stereo half. (One that does not
        // say it is valid is none as it is: the audio thread reads `valid` before anything else
        // of a half, and nothing else of one that is not.)
        if (! hasGainsToPlay (program->stereo))
            program->stereo = {};

        // "None" travels as nothing at all, so that the audio thread never looks into a program
        // that is not to be played.
        if (! program->valid())
            program.reset();
    }

    handoff.give (std::move (program));
}

void BandEngine::giveDynamics (std::unique_ptr<dsp::DynamicsProgram> program)
{
    if (program == nullptr)
    {
        give (nullptr);
        return;
    }

    auto whole = std::make_unique<dsp::EngineProgram>();
    whole->dynamics = *program;
    give (std::move (whole));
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

std::array<float, dsp::BandLayout::numBands> BandEngine::getSideGainsDb() const noexcept
{
    std::array<float, numBands> gains {};

    for (size_t b = 0; b < gains.size(); ++b)
        gains[b] = shownSideDb[b].load (std::memory_order_relaxed);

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
        // gain the new one gives it over a few cells, in dB: the two may be far apart. Its side
        // gain goes the same way in the same cells, so that one press of MATCH is one swap.
        if (started)
        {
            for (auto& path : paths)
            {
                if (path.state == Path::State::idle)
                    continue;

                for (auto& band : path.bands)
                {
                    band.heldDb = band.goalDb;
                    band.heldSideDb = band.sideGoalDb;
                    band.crossLeft = swapCells;
                }
            }
        }

        retire (held);
    }

    // The gain computers are not started again: they have been listening all along, and go on
    // from where they stand (dsp::BandDynamics::listen).
    const auto first = held == nullptr;
    held = node;
    clearing = false;

    // A program where there was none: nothing of the bands is heard at this moment (a program
    // is only let go once it is not), and they come in over the fade. Their side gains are put
    // where the program has them at once, so that the fade brings in bands that stand still.
    // Left to the next cell's end, each would go there in one cell while the fade has begun.
    if (first && started)
        for (auto& path : paths)
            if (path.state == Path::State::running)
                putSideOnItsGoal (path);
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
    // Its split holds nothing, or (the linear-phase one) only my signal as it came: either way
    // its bands are not those of a split that has been running all along until it has been
    // given this much audio.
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
        fir.forgetBands();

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
    moveTo (dynamicsRamp, amount);

    // The Stereo Amount likewise, and one that is without end is none too: it scales decibels.
    const auto width = controls.stereoOn && std::isfinite (controls.stereoAmount) && controls.stereoAmount > 0.0f
                         ? std::min (controls.stereoAmount, 1.0f) : 0.0f;
    moveTo (stereoRamp, width);

    // Mastering: with both keys off, or Amounts of nothing, the gains are not heard at all, and
    // the output is my signal bit for bit. Each half of the program is heard for itself: the
    // dynamics with their key and Amount, the side gains with theirs, and those only if the
    // linear-phase split's bands have one (the tree's may have where these have none). While
    // one half keeps the bands heard, the other's key and Amount do what they do in Low
    // latency: that half goes and comes over its own Amount's 30 ms, and the mix stays. (So the
    // Dynamics key under side gains that are heard is not the fade it is without them, where
    // the bands are faded against my signal at the same time: for those 30 ms the two are not
    // the same sound. The tests hold each of the two against clicks, in their own cases.)
    // Low latency: the keys and the Amounts do not move the mix. They take the Amounts to
    // nothing, and with them every gain: the output stays the sum of the bands, which is my
    // signal with its phase turned. Crossing that with my signal itself, as the mix does,
    // makes a dip at each crossover for the length of the fade, and a key that is pressed
    // often must not do that.
    const auto on = held != nullptr && ! clearing && ! bypass;
    const auto dynamicsHeard = on && held->value->dynamics.valid && amount > 0.0f;
    const auto stereoHeard = on && held->value->stereo.valid && width > 0.0f && movesTheSide (held->value->stereo, 0);
    paths[0].mixGoal = dynamicsHeard || stereoHeard ? fadeSamples : 0;
    paths[1].mixGoal = on ? fadeSamples : 0;
}

void BandEngine::moveTo (Ramp& ramp, float amount) const noexcept
{
    if (amount < ramp.to || amount > ramp.to)
    {
        // A new Amount: a straight move from where the Amount stands, over the fade.
        ramp.from = amountAfter (ramp, 0);
        ramp.to = amount;
        ramp.position = 0;
    }
}

float BandEngine::amountAfter (const Ramp& ramp, int samples) const noexcept
{
    const auto position = ramp.position + samples;

    if (position >= fadeSamples)
        return ramp.to;

    return ramp.from + (ramp.to - ramp.from) * static_cast<float> (position) / static_cast<float> (fadeSamples);
}

float BandEngine::sideDbFor (const Path& path, size_t b, float amount) const noexcept
{
    // The Amount scales the decibels. With no stereo half, and at an Amount of nothing, the
    // gain is exactly 0 dB, which gainFromDb() makes exactly 1.
    if (held == nullptr || ! held->value->stereo.valid)
        return 0.0f;

    return amount * held->value->stereo.sideDb[b][path.tree ? 1 : 0];
}

void BandEngine::putSideOnItsGoal (Path& path) noexcept
{
    // A path that starts to run has its side gains where they belong from its first sample.
    // Left to the first cell's end, each would go there in one cell, and that move would be
    // heard for as far as the path is crossed in by then. Nothing is taken from the other
    // path: its side gains are the other split's.
    const auto amount = amountAfter (stereoRamp, 0);

    for (size_t b = 0; b < path.bands.size(); ++b)
    {
        auto& band = path.bands[b];
        band.sideGoalDb = band.heldSideDb = sideDbFor (path, b, amount);
        band.sideFrom = band.sideGoal = dsp::gainFromDb (band.sideGoalDb);
    }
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
        for (auto* ramp : { &dynamicsRamp, &stereoRamp })
        {
            ramp->from = ramp->to;
            ramp->position = fadeSamples;
        }
    }

    if (! started)
    {
        auto& path = paths[static_cast<size_t> (playing)];
        path.mix = path.mixGoal;
        putSideOnItsGoal (path);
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

    // Low latency has no use for the linear-phase split's delay, but the plug-in may be locked
    // and its mode changed at any moment: my signal of just before is then there to be heard.
    if (! firRuns)
        fir.processDelayOnly (left, right, count, nullptr, nullptr);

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
    //
    // The side gain is one more term for each band: (side - 1) of the band's side, half of left
    // less right, after the dynamics' gain, added to the left and taken from the right. So in
    // what left and right share it cancels, but for rounding, and at a side gain of exactly 1
    // the term is exactly nothing. It is added in statements of its own, after the dynamics' two
    // as they stood before there was a side gain: written into those two, a compiler that fuses
    // a multiply and an add into one step may round the dynamics' own sum differently, and the
    // output with no stereo match would then not be the bits it was before.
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
            const auto side = band.sideFrom + (band.sideGoal - band.sideFrom) * static_cast<float> (band.position + 1) / length;
            const auto more = gain * (side - 1.0f) * (0.5f * (l[i] - r[i]));
            wetLeft[i] += (gain - own) * l[i];
            wetRight[i] += (gain - own) * r[i];
            wetLeft[i] += more;
            wetRight[i] -= more;
            ++band.position;

            if (band.meter.add (l[i] * l[i] + r[i] * r[i]))
                endCell (path, band, b, i);
        }
    }
}

void BandEngine::endCell (const Path& path, Band& band, size_t b, int sample) noexcept
{
    // A program may hold a stereo half alone: the dynamics then go on listening as they do
    // with no program at all, and their gain is exactly nothing.
    const auto& program = held != nullptr && held->value->dynamics.valid ? held->value->dynamics.bands[b] : noProgram;
    auto db = band.dynamics.advance (band.meter.up, band.meter.down, program, amountAfter (dynamicsRamp, sample + 1), path.tree);

    // The side gain does not move with the music: it is the program's number for this band in
    // this split, as far as the Stereo Amount says.
    auto sideDb = sideDbFor (path, b, amountAfter (stereoRamp, sample + 1));

    if (band.crossLeft > 0)
    {
        // A new program is taking over from the one before.
        --band.crossLeft;

        if (band.crossLeft > 0)
        {
            db = band.heldDb + (db - band.heldDb) * static_cast<float> (swapCells - band.crossLeft) / static_cast<float> (swapCells);
            sideDb = band.heldSideDb + (sideDb - band.heldSideDb) * static_cast<float> (swapCells - band.crossLeft) / static_cast<float> (swapCells);
        }
    }

    band.from = band.goal;
    band.goalDb = db;
    band.goal = dsp::gainFromDb (db);
    band.sideFrom = band.sideGoal;
    band.sideGoalDb = sideDb;
    band.sideGoal = dsp::gainFromDb (sideDb);
    band.position = 0;
}

void BandEngine::moveOn (int count) noexcept
{
    dynamicsRamp.position = std::min (fadeSamples, dynamicsRamp.position + count);
    stereoRamp.position = std::min (fadeSamples, stereoRamp.position + count);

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

        putSideOnItsGoal (path);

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

    // The side gains are the playing path's: the other path's, on the way from one mode to the
    // other, are another split's and take their place when that path plays.
    const auto& now = paths[static_cast<size_t> (playing)];
    const auto heard = now.state == Path::State::running && now.mix > 0;

    for (size_t b = 0; b < shownSideDb.size(); ++b)
        shownSideDb[b].store (heard ? now.bands[b].sideGoalDb : 0.0f, std::memory_order_relaxed);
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

        // The tree is not given anything while the plug-in is locked: left standing, it would
        // come back with audio from before in it. The linear-phase split's delay goes on.
        treeSplit.reset();
        incoming = -1;
        cross = crossGoal = 0;

        for (auto& shown : shownDb)
            shown.store (0.0f, std::memory_order_relaxed);

        for (auto& shown : shownSideDb)
            shown.store (0.0f, std::memory_order_relaxed);

        locked = true;
        lockedLowLatency = lowLatency;
        started = true;
    }

    // (In Low latency my signal passes at once, and is only kept: see render().)
    fir.processDelayOnly (left, right, numSamples, lowLatency ? nullptr : left, lowLatency ? nullptr : right);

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
    dynamicsRamp = { 0.0f, 0.0f, fadeSamples };
    stereoRamp = { 0.0f, 0.0f, fadeSamples };
    started = false;
    locked = false;

    for (auto& shown : shownDb)
        shown.store (0.0f, std::memory_order_relaxed);

    for (auto& shown : shownSideDb)
        shown.store (0.0f, std::memory_order_relaxed);
}

} // namespace proref::engine
