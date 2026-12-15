#pragma once

// Test signals, shared by the DSP tests.

#include <cmath>
#include <cstdint>
#include <vector>

namespace signals
{

inline constexpr double pi = 3.14159265358979323846;

struct Stereo
{
    std::vector<float> left, right;

    int size() const { return static_cast<int> (left.size()); }

    void append (const Stereo& other)
    {
        left.insert (left.end(), other.left.begin(), other.left.end());
        right.insert (right.end(), other.right.begin(), other.right.end());
    }
};

inline double dbToGain (double db) { return std::pow (10.0, db / 20.0); }

/** A sine in both channels, in phase, of this peak level. */
inline Stereo sine (double sampleRate, double frequency, double peakDb, double seconds, double phase = 0.0)
{
    Stereo s;
    const auto count = static_cast<int> (std::lround (sampleRate * seconds));
    const auto gain = dbToGain (peakDb);
    s.left.resize (static_cast<size_t> (count));

    for (int i = 0; i < count; ++i)
        s.left[static_cast<size_t> (i)] = static_cast<float> (gain * std::sin (2.0 * pi * frequency * i / sampleRate + phase));

    s.right = s.left;
    return s;
}

/** White noise, the two channels independent, uniform in +-peak. Always the same for one seed. */
inline Stereo noise (int count, std::uint32_t seed, double peak = 0.5)
{
    Stereo s;
    s.left.resize (static_cast<size_t> (count));
    s.right.resize (static_cast<size_t> (count));
    std::uint32_t state = seed * 2654435761u + 12345u;

    const auto next = [&state]
    {
        state = state * 1664525u + 1013904223u;
        return static_cast<double> (state >> 8) / 8388608.0 - 1.0;
    };

    for (int i = 0; i < count; ++i)
    {
        s.left[static_cast<size_t> (i)] = static_cast<float> (peak * next());
        s.right[static_cast<size_t> (i)] = static_cast<float> (peak * next());
    }

    return s;
}

inline void scale (Stereo& s, double gain)
{
    for (auto& x : s.left)  x = static_cast<float> (x * gain);
    for (auto& x : s.right) x = static_cast<float> (x * gain);
}

} // namespace signals
