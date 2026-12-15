#pragma once

#include <array>
#include <atomic>
#include <utility>

namespace proref::engine
{

/** Hands objects to the audio thread and takes them back, without the audio thread ever
    allocating, freeing or waiting.

    One thread at a time gives (guard it with a lock if several might); the audio thread takes.
    What is given is wrapped in a node made by the giver. The audio thread swaps the newest node
    in when it is ready, and hands each node it has finished with back through a queue; the
    giver frees those the next time it gives, or when asked to collect.
*/
template <typename Value>
class RealtimeHandoff
{
public:
    struct Node
    {
        Value value;
    };

    RealtimeHandoff() = default;

    ~RealtimeHandoff()
    {
        delete pending.exchange (nullptr);
        collect();
    }

    /** Giver: offers a new value, replacing one the audio thread has not taken yet. */
    void give (Value value)
    {
        collect();
        delete pending.exchange (new Node { std::move (value) });
    }

    /** Giver: frees what the audio thread has handed back. */
    void collect()
    {
        auto read = readIndex.load (std::memory_order_relaxed);
        const auto write = writeIndex.load (std::memory_order_acquire);

        while (read != write)
        {
            delete returned[read % capacity];
            ++read;
        }

        readIndex.store (read, std::memory_order_release);
    }

    /** Audio thread: the newest node offered since the last call, or nullptr. The caller owns it
        until it hands it back.
    */
    Node* take() noexcept
    {
        return pending.exchange (nullptr, std::memory_order_acq_rel);
    }

    /** Audio thread: hands a node back to be freed. Returns false, leaving the node with the
        caller, if the giver has not collected for so long that the queue is full.
    */
    bool handBack (Node* node) noexcept
    {
        if (node == nullptr)
            return true;

        const auto write = writeIndex.load (std::memory_order_relaxed);

        if (write - readIndex.load (std::memory_order_acquire) >= capacity)
            return false;

        returned[write % capacity] = node;
        writeIndex.store (write + 1, std::memory_order_release);
        return true;
    }

private:
    static constexpr unsigned capacity = 64;

    std::atomic<Node*> pending { nullptr };
    std::array<Node*, capacity> returned {};
    std::atomic<unsigned> readIndex { 0 }, writeIndex { 0 };
};

} // namespace proref::engine
