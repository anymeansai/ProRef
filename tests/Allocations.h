#pragma once

// Counts the allocations made on the calling thread while it asks for them, so that "the audio
// thread never allocates" can be measured: switch it on around the calls a host makes on its audio
// thread and check that nothing was counted. Other threads (timers, the message loop) are not
// counted.

namespace test
{

void countAllocations (bool on) noexcept;
int allocationsCounted() noexcept;

/** Counts from its construction to its destruction; read count() in between or afterwards. */
struct AllocationCount
{
    AllocationCount() noexcept      : before (allocationsCounted()) { countAllocations (true); }
    ~AllocationCount() noexcept     { countAllocations (false); }

    int count() const noexcept      { return allocationsCounted() - before; }

    const int before;
};

} // namespace test
