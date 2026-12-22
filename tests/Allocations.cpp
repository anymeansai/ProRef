#include "Allocations.h"

#include <cstddef>
#include <cstdlib>
#include <new>

// Replacing these operators covers every form of new and delete, the over-aligned ones included.
namespace
{
thread_local bool countingAllocations = false;
thread_local int allocationCount = 0;
thread_local int freeCount = 0;

void* allocate (std::size_t size, std::size_t alignment)
{
    if (countingAllocations)
        ++allocationCount;

    const auto bytes = size > 0 ? size : 1;

    if (alignment <= alignof (std::max_align_t))
        return std::malloc (bytes);

   #if defined (_WIN32)
    return _aligned_malloc (bytes, alignment);
   #else
    void* memory = nullptr;
    return posix_memalign (&memory, alignment, bytes) == 0 ? memory : nullptr;
   #endif
}

void release (void* memory, bool aligned) noexcept
{
    // (Deleting nothing gives nothing back, and is no call into the allocator.)
    if (countingAllocations && memory != nullptr)
        ++freeCount;

   #if defined (_WIN32)
    if (aligned)
    {
        _aligned_free (memory);
        return;
    }
   #else
    (void) aligned;
   #endif

    std::free (memory);
}
} // namespace

// Kept out of line: inlined into a container's own allocation code, GCC sees free() next to
// the standard operator new and warns about a mismatch that is not there.
#if defined (__GNUC__)
 #define PROREF_NOINLINE __attribute__ ((noinline))
#else
 #define PROREF_NOINLINE
#endif

PROREF_NOINLINE void* operator new (std::size_t size)
{
    if (auto* memory = allocate (size, alignof (std::max_align_t)))
        return memory;

    throw std::bad_alloc();
}

PROREF_NOINLINE void* operator new (std::size_t size, std::align_val_t alignment)
{
    if (auto* memory = allocate (size, static_cast<std::size_t> (alignment)))
        return memory;

    throw std::bad_alloc();
}

PROREF_NOINLINE void operator delete (void* memory) noexcept                               { release (memory, false); }
PROREF_NOINLINE void operator delete (void* memory, std::size_t) noexcept                  { release (memory, false); }
PROREF_NOINLINE void operator delete (void* memory, std::align_val_t) noexcept             { release (memory, true); }
PROREF_NOINLINE void operator delete (void* memory, std::size_t, std::align_val_t) noexcept { release (memory, true); }

namespace test
{
void countAllocations (bool on) noexcept    { countingAllocations = on; }
int allocationsCounted() noexcept           { return allocationCount; }
int freesCounted() noexcept                 { return freeCount; }
} // namespace test
