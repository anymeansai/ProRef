#pragma once

// Counts the allocations made on the calling thread while it asks for them, so that "the audio
// thread never allocates" can be measured: switch it on around the calls a host makes on its audio
// thread and check that nothing was counted. Other threads (timers, the message loop) are not
// counted.
//
// What is given back is counted beside it, on its own: freeing waits for a lock as asking does, so
// the audio thread must not do that either, and what was asked for and never given back is lost.

namespace test
{

void countAllocations (bool on) noexcept;
int allocationsCounted() noexcept;
int freesCounted() noexcept;

/** Counts from its construction to its destruction; read count() and frees() in between or
    afterwards. Not one inside another: the inner one's end would stop the outer one's counting.
*/
struct AllocationCount
{
    AllocationCount() noexcept      : before (allocationsCounted()), freedBefore (freesCounted()) { countAllocations (true); }
    ~AllocationCount() noexcept     { countAllocations (false); }

    int count() const noexcept      { return allocationsCounted() - before; }
    int frees() const noexcept      { return freesCounted() - freedBefore; }

    const int before, freedBefore;
};

} // namespace test
