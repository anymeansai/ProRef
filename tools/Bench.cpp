// The CPU benchmark: ProRefBench [seconds] [runs]
//
// Runs the plug-in over program-like noise as a host would (48 kHz, blocks of 512) and reports how
// much of one core of this machine the audio thread needs: processing time as a percentage of the
// audio's own length, the median of several runs. Exits with 1 if a figure is over one and a half
// times its budget (docs/BUILD_PLAN.md, 5.6), so that a build that became slow fails.
//
// Each module that is added gets a row of its own here, measured with the others switched off.

#include "PluginProcessor.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <vector>

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 512;
    constexpr double failAt = 1.5;      // times the budget: the build machines are noisy

    /** Pink-ish noise with the level moving, in stereo with some width: nearer to music than white
        noise is, for the modules whose work depends on the signal.
    */
    juce::AudioBuffer<float> programNoise (int samples)
    {
        juce::AudioBuffer<float> buffer (2, samples);
        juce::Random random (20261215);
        float low[2] = { 0.0f, 0.0f };

        for (int i = 0; i < samples; ++i)
        {
            const auto common = 2.0f * random.nextFloat() - 1.0f;
            const auto swell = 0.35f + 0.25f * std::sin (static_cast<float> (i) * 2.0f * juce::MathConstants<float>::pi * 0.5f / static_cast<float> (sampleRate));

            for (int c = 0; c < 2; ++c)
            {
                const auto own = 2.0f * random.nextFloat() - 1.0f;
                const auto white = 0.75f * common + 0.25f * own;
                low[c] += 0.08f * (white - low[c]);
                buffer.setSample (c, i, swell * (0.6f * low[c] * 4.0f + 0.4f * white));
            }
        }

        return buffer;
    }

    struct Row
    {
        const char* name;
        double budgetPercent;
        std::function<void (proref::Processor&)> configure;
    };

    double medianPercent (const Row& row, const juce::AudioBuffer<float>& source, int runs)
    {
        std::vector<double> results;

        for (int run = 0; run < runs; ++run)
        {
            proref::Processor processor;
            processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
            processor.prepareToPlay (sampleRate, blockSize);
            row.configure (processor);

            auto audio = source;
            juce::MidiBuffer midi;
            const auto start = std::chrono::steady_clock::now();

            for (int position = 0; position + blockSize <= audio.getNumSamples(); position += blockSize)
            {
                juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(), 2, position, blockSize);
                processor.processBlock (block, midi);
            }

            const std::chrono::duration<double> taken = std::chrono::steady_clock::now() - start;
            results.push_back (100.0 * taken.count() / (static_cast<double> (audio.getNumSamples()) / sampleRate));
        }

        std::sort (results.begin(), results.end());
        return results[results.size() / 2];
    }
}

int main (int argc, char* argv[])
{
    const juce::ScopedJuceInitialiser_GUI gui;

    const auto seconds = argc > 1 ? juce::jlimit (1, 600, juce::String (argv[1]).getIntValue()) : 60;
    const auto runs = argc > 2 ? juce::jlimit (1, 25, juce::String (argv[2]).getIntValue()) : 5;

    const Row rows[] = {
        { "Shell (pass-through)", 0.5, [] (proref::Processor&) {} },
    };

    const auto source = programNoise (static_cast<int> (sampleRate) * seconds);
    auto failed = false;

    std::printf ("ProRef %s CPU, %d s at %.0f Hz in blocks of %d, median of %d runs, one core\n\n",
                 PROREF_VERSION_STRING, seconds, sampleRate, blockSize, runs);
    std::printf ("| Module | CPU %% | Budget %% | Result |\n| --- | ---: | ---: | --- |\n");

    for (const auto& row : rows)
    {
        const auto percent = medianPercent (row, source, runs);
        const auto ok = percent <= row.budgetPercent * failAt;
        failed = failed || ! ok;
        std::printf ("| %s | %.3f | %.1f | %s |\n", row.name, percent, row.budgetPercent, ok ? "ok" : "OVER");
    }

    std::fflush (stdout);
    return failed ? 1 : 0;
}
