// The CPU benchmark: ProRefBench [seconds] [runs]
//
// Runs the plug-in over program-like noise as a host would (48 kHz, blocks of 512) and reports how
// much of one core of this machine the audio thread needs: processing time as a percentage of the
// audio's own length, the median of several runs. Exits with 1 if a figure is over one and a half
// times its budget (docs/BUILD_PLAN.md, 5.6), so that a build that became slow fails.
//
// Each module that is added gets a row of its own here, measured with the others switched off.
// The figures are the audio thread's: the loudness meters and spectra run on another thread.

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"
#include "dsp/Spectrum.h"

#include <juce_audio_formats/juce_audio_formats.h>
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

namespace
{
    /** Everything the analysis thread works out, for both sides at once with the window open: two
        loudness meters, two live traces and the long-term spectrum.
    */
    double measuringPercent (const juce::AudioBuffer<float>& source, int runs)
    {
        std::vector<double> results;

        for (int run = 0; run < runs; ++run)
        {
            proref::dsp::LoudnessMeter mine, reference;
            proref::dsp::LiveTrace mineTrace, referenceTrace;
            proref::dsp::LongTermFramer framer;
            mine.prepare (sampleRate);
            reference.prepare (sampleRate);
            mineTrace.prepare (sampleRate);
            referenceTrace.prepare (sampleRate);
            framer.prepare (sampleRate);
            double sink = 0.0;

            const auto start = std::chrono::steady_clock::now();

            for (int position = 0; position + blockSize <= source.getNumSamples(); position += blockSize)
            {
                const auto* l = source.getReadPointer (0) + position;
                const auto* r = source.getReadPointer (1) + position;
                mine.process (l, r, blockSize);
                reference.process (r, l, blockSize);
                mineTrace.process (l, r, blockSize);
                referenceTrace.process (r, l, blockSize);
                framer.process (l, r, blockSize, [&sink] (const proref::dsp::GridSpectrum& frame, bool) { sink += frame[100]; });
            }

            sink += mine.read().integrated + reference.read().integrated;
            const std::chrono::duration<double> taken = std::chrono::steady_clock::now() - start;
            results.push_back (100.0 * taken.count() / (static_cast<double> (source.getNumSamples()) / sampleRate) + (std::isnan (sink) ? 0.0 : 0.0));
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

    // A reference for the rows that play one: half a minute of the same kind of noise, as a file.
    const auto referenceFile = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                   .getChildFile ("ProRefBench-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()) + ".wav");

    {
        const auto audio = programNoise (static_cast<int> (sampleRate) * 30);
        std::unique_ptr<juce::OutputStream> stream = referenceFile.createOutputStream();
        juce::WavAudioFormat wav;
        const auto writer = stream != nullptr
            ? wav.createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (sampleRate).withNumChannels (2).withBitsPerSample (24))
            : nullptr;

        if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
        {
            std::printf ("Could not write the reference file for the benchmark.\n");
            return 1;
        }
    }

    const auto withReference = [&referenceFile] (proref::Processor& p, bool listenToIt)
    {
        p.getReferences().load (0, referenceFile);
        p.getReferences().waitUntilLoaded (60000);

        if (auto* parameter = p.getState().getParameter (proref::params::id::listenB))
            parameter->setValueNotifyingHost (listenToIt ? 1.0f : 0.0f);
    };

    // An EQ match at work, at its whole Amount: my mix is the reference's kind of noise with its
    // top taken away, so that the EQ has a curve to make and is not the plain delay of a flat one.
    const auto withMatch = [&withReference] (proref::Processor& p, bool lowLatency)
    {
        withReference (p, false);

        const auto set = [&p] (const char* id, float value)
        {
            if (auto* parameter = p.getState().getParameter (id))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
        };

        set (proref::params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        set (proref::params::id::toneAmount, 100.0f);

        auto dull = programNoise (static_cast<int> (sampleRate) * 6);
        const auto keep = static_cast<float> (std::exp (-2.0 * 3.14159265358979 * 1500.0 / sampleRate));

        for (int c = 0; c < 2; ++c)
        {
            auto* samples = dull.getWritePointer (c);
            auto state = 0.0f;

            for (int i = 0; i < dull.getNumSamples(); ++i)
            {
                state = keep * state + (1.0f - keep) * samples[i];
                samples[i] = 0.3f * samples[i] + 1.6f * state;
            }
        }

        juce::MidiBuffer midi;

        for (int position = 0; position + blockSize <= dull.getNumSamples(); position += blockSize)
        {
            juce::AudioBuffer<float> block (dull.getArrayOfWritePointers(), 2, position, blockSize);
            p.processBlock (block, midi);
            p.getAnalysis().drain();        // far faster than it would play: the measuring keeps up here
        }

        if (p.matchNow() != proref::Processor::MatchOutcome::matched || ! (p.getTone().update(), p.getTone().getView().active))
            std::printf ("The benchmark's EQ match was not made: its rows measure a plain delay.\n");
    };

    // The audio thread's share only: the measuring runs on a thread of its own, beside it.
    const Row rows[] = {
        { "No reference", 1.0, [] (proref::Processor&) {} },
        { "Reference loaded, listening to A", 1.0, [&withReference] (proref::Processor& p) { withReference (p, false); } },
        { "Listening to B (reference, level-matched)", 1.0, [&withReference] (proref::Processor& p) { withReference (p, true); } },
        { "EQ match, Mastering (linear phase)", 3.0, [&withMatch] (proref::Processor& p) { withMatch (p, false); } },
        { "EQ match, Low latency (minimum phase)", 3.0, [&withMatch] (proref::Processor& p) { withMatch (p, true); } },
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

    {
        constexpr double budget = 5.0;
        const auto percent = measuringPercent (source, runs);
        const auto ok = percent <= budget * failAt;
        failed = failed || ! ok;
        std::printf ("| Measuring: meters and spectra (own thread, not audio) | %.3f | %.1f | %s |\n", percent, budget, ok ? "ok" : "OVER");
    }

    referenceFile.deleteFile();
    std::fflush (stdout);
    return failed ? 1 : 0;
}
