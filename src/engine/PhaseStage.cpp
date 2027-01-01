#include "PhaseStage.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>

namespace proref::engine
{

int PhaseStage::latencyFor (double sampleRate, bool lowLatency) noexcept
{
    return lowLatency ? 0 : dsp::PhaseLayout::latency (sampleRate);
}

void PhaseStage::prepare (double sampleRate, int maxBlockSize)
{
    rate = sampleRate;
    capacity = std::max (64, maxBlockSize);
    late = dsp::PhaseLayout::latency (sampleRate);
    fadeSamples = std::max (1, static_cast<int> (std::lround (sampleRate * fadeSeconds)));
    module.prepare (sampleRate, maxBlockSize);

    auto length = size_t { 1 };

    while (length < static_cast<size_t> (late) + static_cast<size_t> (capacity))
        length *= 2;

    ringMask = static_cast<std::uint32_t> (length - 1);
    writePosition = 0;

    for (size_t c = 0; c < 2; ++c)
    {
        ring[c].assign (length, 0.0f);
        dry[c].assign (static_cast<size_t> (capacity), 0.0f);
        repaired[c].assign (static_cast<size_t> (capacity), 0.0f);
    }

    reset();
}

void PhaseStage::reset() noexcept
{
    module.reset();
    fed = 0;
    dryHeld = false;
    running = false;
    warmLeft = 0;
    cross = crossGoal = 0;
    besideLate = false;
    started = false;
    locked = false;
}

//==============================================================================
void PhaseStage::start (bool besideTheLateSignal) noexcept
{
    // Afresh: what the module holds is from before, and would be heard as an echo of it. Once
    // it has been given as much audio as it is late, all it puts out is from this side.
    module.reset();
    running = true;
    warmLeft = late;
    cross = 0;
    crossGoal = fadeSamples;
    besideLate = besideTheLateSignal;
}

void PhaseStage::follow (bool lowLatency) noexcept
{
    if (! lowLatency)
    {
        if (! running)
            start (false);

        crossGoal = fadeSamples;
        return;
    }

    // (Unlocked a moment ago, with my late signal still beside the module: that is no way out to
    // Low latency. The module is crossed in first, and left from there.)
    if (! running || besideLate)
        return;

    crossGoal = 0;

    if (cross == 0)
        running = false;
}

int PhaseStage::untilSomethingChanges() const noexcept
{
    if (! running)
        return capacity;

    if (warmLeft > 0)
        return std::min (capacity, warmLeft);

    return cross == crossGoal ? capacity : std::min (capacity, std::abs (crossGoal - cross));
}

void PhaseStage::process (float* left, float* right, int numSamples, bool lowLatency, bool bypass, const PhaseControls& controls) noexcept
{
    if (rate <= 0.0)
        return;

    module.setOn (controls.on && ! bypass);
    module.setAmount (controls.amount);

    if (! started)
    {
        // Nothing was heard that a jump could be heard against: the mode as it is, at once.
        started = true;
        running = ! lowLatency;
        cross = crossGoal = running ? fadeSamples : 0;
    }
    else if (locked && ! lockedLowLatency)
    {
        // The plug-in was locked until now, and what was heard was my late signal.
        start (true);
    }

    locked = false;
    const auto fits = numSamples <= capacity;

    // In pieces, each of which ends where something starts or stops, so that the output is the
    // same whatever the host's block size.
    for (int done = 0; done < numSamples;)
    {
        follow (lowLatency);
        const auto count = std::min (numSamples - done, untilSomethingChanges());
        render (left + done, right + done, count, fits ? done : 0);
        moveOn (count);
        done += count;
    }

    dryHeld = fits;
}

void PhaseStage::render (float* left, float* right, int count, int place) noexcept
{
    const std::array<float*, 2> output { left, right };

    if (! running)
    {
        keep (left, right, count);

        for (size_t c = 0; c < output.size(); ++c)
            std::copy (output[c], output[c] + count, dry[c].data() + place);

        return;
    }

    delay (left, right, count, place);

    if (cross == fadeSamples && crossGoal == fadeSamples)
    {
        module.process (left, right, count);
        return;
    }

    for (size_t c = 0; c < output.size(); ++c)
        std::copy (output[c], output[c] + count, repaired[c].data());

    module.process (repaired[0].data(), repaired[1].data(), count);
    const auto step = warmLeft > 0 ? 0 : crossGoal > cross ? 1 : -1;

    for (size_t c = 0; c < output.size(); ++c)
    {
        auto* out = output[c];
        auto* came = dry[c].data() + place;

        // Beside the module is what is heard without it: my late signal after a lock, my signal
        // as it comes when the mode changes.
        if (besideLate)
            std::copy (came, came + count, out);
        else if (warmLeft > 0)
            std::copy (out, out + count, came);

        if (warmLeft > 0)
            continue;

        const auto* wanted = repaired[c].data();

        for (int i = 0; i < count; ++i)
        {
            const auto position = cross + step * (i + 1);

            if (position >= fadeSamples)
                out[i] = wanted[i];
            else if (position > 0)
                out[i] += static_cast<float> (position) / static_cast<float> (fadeSamples) * (wanted[i] - out[i]);
        }
    }
}

void PhaseStage::moveOn (int count) noexcept
{
    if (! running)
        return;

    if (warmLeft > 0)
    {
        warmLeft -= count;
        return;
    }

    if (cross < crossGoal)
        cross += count;
    else if (cross > crossGoal)
        cross -= count;

    if (cross == fadeSamples)
        besideLate = false;
}

void PhaseStage::keep (const float* left, const float* right, int count) noexcept
{
    const std::array<const float*, 2> input { left, right };

    for (size_t c = 0; c < input.size(); ++c)
        for (int i = 0; i < count; ++i)
            ring[c][(writePosition + static_cast<std::uint32_t> (i)) & ringMask] = input[c][i];

    writePosition += static_cast<std::uint32_t> (count);
    fed = std::min (late, fed + count);
}

void PhaseStage::delay (const float* left, const float* right, int count, int place) noexcept
{
    // (What the ring holds from before prepare() or reset() is not heard again.)
    const auto silent = std::min (count, late - fed);
    const auto from = writePosition - static_cast<std::uint32_t> (late);
    keep (left, right, count);

    for (size_t c = 0; c < dry.size(); ++c)
    {
        auto* out = dry[c].data() + place;
        std::fill (out, out + silent, 0.0f);

        for (int i = silent; i < count; ++i)
            out[i] = ring[c][(from + static_cast<std::uint32_t> (i)) & ringMask];
    }
}

void PhaseStage::processLocked (float* left, float* right, int numSamples, bool lowLatency) noexcept
{
    if (rate <= 0.0)
        return;

    if (! locked || lockedLowLatency != lowLatency)
    {
        // Whatever the module was doing is over, at once. The delay goes on: it was kept up.
        running = false;
        warmLeft = 0;
        cross = crossGoal = 0;
        besideLate = false;
        started = true;
        locked = true;
        lockedLowLatency = lowLatency;
    }

    dryHeld = false;

    for (int done = 0; done < numSamples; done += capacity)
    {
        const auto count = std::min (numSamples - done, capacity);

        if (lowLatency)
        {
            keep (left + done, right + done, count);
            continue;
        }

        delay (left + done, right + done, count, 0);
        std::copy (dry[0].data(), dry[0].data() + count, left + done);
        std::copy (dry[1].data(), dry[1].data() + count, right + done);
    }
}

} // namespace proref::engine
