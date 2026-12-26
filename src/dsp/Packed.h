#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

/** Numbers as a session keeps them: whole numbers of 16 bits in a row, each with its low byte
    first, so that a session saved on one machine reads the same on every other.

    A level in decibels is kept as hundredths, an exponent as thousandths: what the solver rounds
    its answers to, so that nothing is lost on the way in or out.
*/
namespace proref::dsp
{

class PackedWriter
{
public:
    explicit PackedWriter (size_t numValues)    { bytes.reserve (2 * numValues); }

    /** A value as the whole number of `perUnit`ths nearest to it (100: hundredths). What does not
        fit is held at the nearest that does; what is not a number is kept as 0.
    */
    void add (double value, double perUnit)
    {
        addWhole (std::isfinite (value) ? static_cast<int> (std::lround (std::clamp (value * perUnit, -32768.0, 32767.0))) : 0);
    }

    void addWhole (int whole)
    {
        // (Through an unsigned number: what a negative one turns into is then the same everywhere.)
        const auto held = static_cast<std::uint32_t> (std::clamp (whole, -32768, 32767));
        bytes.push_back (static_cast<std::uint8_t> (held & 0xffu));
        bytes.push_back (static_cast<std::uint8_t> ((held >> 8) & 0xffu));
    }

    const std::vector<std::uint8_t>& getBytes() const noexcept    { return bytes; }

private:
    std::vector<std::uint8_t> bytes;
};

class PackedReader
{
public:
    PackedReader (const void* data, size_t numBytes) noexcept
        : bytes (static_cast<const std::uint8_t*> (data)), size (numBytes)
    {
    }

    /** The next whole number, and 0 once there are no more. */
    int next() noexcept
    {
        if (position + 2 > size)
            return 0;

        const auto held = static_cast<int> (bytes[position]) + 256 * static_cast<int> (bytes[position + 1]);
        position += 2;
        return held >= 32768 ? held - 65536 : held;
    }

    /** The next value: its whole number over `perUnit`. */
    float next (float perUnit) noexcept          { return static_cast<float> (next()) / perUnit; }

    /** How many bytes are still to be read. */
    size_t remaining() const noexcept            { return size - position; }

private:
    const std::uint8_t* bytes;
    size_t size;
    size_t position = 0;
};

} // namespace proref::dsp
