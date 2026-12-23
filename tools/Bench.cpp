// The CPU benchmark: ProRefBench [seconds] [runs]
//
// Runs the plug-in as a host would (blocks of 512, at 48 kHz unless a row says otherwise) and
// reports how much of one core of this machine the audio thread needs: processing time as a
// percentage of the audio's own length, the median of several runs. Exits with 1 if a figure is
// over one and a half times its budget (docs/BUILD_PLAN.md, 5.6), so that a build that became
// slow fails.
//
// Beside the mean stands the worst single block: the slowest call of each run, against the time
// that block lasts, and of those the smallest over the runs (what the code needs at its worst,
// with the machine's own hiccups left out as far as several runs can leave them out). The band
// split works in bursts, so its mean alone does not say whether a block is ever late. The worst
// block is reported and is there to be read: it has no budget and never fails the build. One
// block is a few milliseconds of one run, and on a build machine that other work shares, a
// single hiccup in every run puts it over 100 % with nothing wrong in the code (the row at
// 192 kHz, whose block lasts 2.7 ms, first). A figure near or over 100 % on a quiet machine
// is a drop-out, and is looked into; what fails the build is the mean over its budget.
//
// Each module that is added gets a row of its own here, measured with the others switched off.
// The figures are the audio thread's: the loudness meters and spectra run on another thread, and
// have their row at the foot. What a press of MATCH costs off the audio thread is in a second
// table, in seconds.

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"
#include "dsp/Spectrum.h"
#include "engine/CaptureBuffer.h"

#include "dsp/Dynamic.h"        // tests/dsp: signals whose level moves, and the known compressor

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>

namespace
{
    constexpr double sampleRate = 48000.0;
    constexpr double highRate = 192000.0;
    constexpr int blockSize = 512;
    constexpr double failAt = 1.5;      // times the budget: the build machines are noisy
    constexpr double solveLimitSeconds = 5.0;

    using Clock = std::chrono::steady_clock;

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

    juce::AudioBuffer<float> toBuffer (const signals::Stereo& s)
    {
        juce::AudioBuffer<float> buffer (2, s.size());
        buffer.copyFrom (0, 0, s.left.data(), s.size());
        buffer.copyFrom (1, 0, s.right.data(), s.size());
        return buffer;
    }

    /** The same audio round and round, until it is this long. */
    juce::AudioBuffer<float> repeated (const juce::AudioBuffer<float>& piece, int samples)
    {
        juce::AudioBuffer<float> buffer (2, samples);

        for (int position = 0; position < samples; position += piece.getNumSamples())
            for (int c = 0; c < 2; ++c)
                buffer.copyFrom (c, position, piece, c, 0, std::min (piece.getNumSamples(), samples - position));

        return buffer;
    }

    bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& audio)
    {
        std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
        juce::WavAudioFormat wav;
        const auto writer = stream != nullptr
            ? wav.createWriterFor (stream, juce::AudioFormatWriterOptions().withSampleRate (sampleRate).withNumChannels (2).withBitsPerSample (24))
            : nullptr;

        return writer != nullptr && writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples());
    }

    void set (proref::Processor& p, const char* id, float value)
    {
        if (auto* parameter = p.getState().getParameter (id))
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    }

    /** My mix through the plug-in, far faster than it would play: what is queued for the measuring
        is taken after every block, so that the measuring keeps up here.
    */
    void play (proref::Processor& p, juce::AudioBuffer<float> audio)
    {
        juce::MidiBuffer midi;

        for (int position = 0; position + blockSize <= audio.getNumSamples(); position += blockSize)
        {
            juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(), 2, position, blockSize);
            p.processBlock (block, midi);
            p.getAnalysis().drain();
        }
    }

    double median (std::vector<double> values)
    {
        std::sort (values.begin(), values.end());
        return values[values.size() / 2];
    }

    //==============================================================================
    struct Row
    {
        const char* name;
        double budgetPercent;                       // of one core, for the mean; 0: reported, with no budget
        double rate;
        const juce::AudioBuffer<float>* source;     // what the plug-in is given while it is timed
        bool dynamics;                              // the row is of the dynamics at work: the bands' gains have to be moving
        std::function<void (proref::Processor&)> configure;
    };

    struct Cost
    {
        double percent = 0.0;                       // the median run's mean
        double worstBlockPercent = 0.0;             // the slowest block, in the run where it was fastest, against the time a block lasts
        bool atWork = true;                         // what the row is of was really going on in every run
    };

    Cost costOf (const Row& row, int runs)
    {
        std::vector<double> means, worsts;
        const auto blockSeconds = static_cast<double> (blockSize) / row.rate;
        auto atWork = true;

        for (int run = 0; run < runs; ++run)
        {
            proref::Processor processor;
            processor.setPlayConfigDetails (2, 2, row.rate, blockSize);
            processor.prepareToPlay (row.rate, blockSize);
            row.configure (processor);

            auto audio = *row.source;
            juce::MidiBuffer midi;
            auto slowest = 0.0;
            const auto start = Clock::now();
            auto before = start;

            for (int position = 0; position + blockSize <= audio.getNumSamples(); position += blockSize)
            {
                juce::AudioBuffer<float> block (audio.getArrayOfWritePointers(), 2, position, blockSize);
                processor.processBlock (block, midi);

                const auto now = Clock::now();
                slowest = std::max (slowest, std::chrono::duration<double> (now - before).count());
                before = now;
            }

            const std::chrono::duration<double> taken = Clock::now() - start;
            means.push_back (100.0 * taken.count() / (static_cast<double> (audio.getNumSamples()) / row.rate));
            worsts.push_back (100.0 * slowest / blockSeconds);

            // Bands that are not heard are given exactly no gain; bands at work, never all four.
            if (row.dynamics)
            {
                auto moving = false;

                for (const auto gain : processor.getBands().getGainsDb())
                    moving = moving || gain > 0.0f || gain < 0.0f;

                atWork = atWork && moving;
            }
        }

        Cost cost;
        cost.percent = median (means);
        cost.worstBlockPercent = *std::min_element (worsts.begin(), worsts.end());
        cost.atWork = atWork;
        return cost;
    }
}

namespace
{
    /** Everything the analysis thread works out, for both sides at once with the window open: two
        loudness meters, two live traces and the long-term spectrum; and the keeping of my mix's
        last minute, which the dynamics match is made from.
    */
    double measuringPercent (const juce::AudioBuffer<float>& source, int runs)
    {
        std::vector<double> results;

        for (int run = 0; run < runs; ++run)
        {
            proref::dsp::LoudnessMeter mine, reference;
            proref::dsp::LiveTrace mineTrace, referenceTrace;
            proref::dsp::LongTermFramer framer;
            proref::engine::CaptureBuffer capture;
            mine.prepare (sampleRate);
            reference.prepare (sampleRate);
            mineTrace.prepare (sampleRate);
            referenceTrace.prepare (sampleRate);
            framer.prepare (sampleRate);
            capture.prepare (sampleRate);
            double sink = 0.0;

            const auto start = Clock::now();

            for (int position = 0; position + blockSize <= source.getNumSamples(); position += blockSize)
            {
                const auto* l = source.getReadPointer (0) + position;
                const auto* r = source.getReadPointer (1) + position;
                mine.process (l, r, blockSize);
                reference.process (r, l, blockSize);
                mineTrace.process (l, r, blockSize);
                referenceTrace.process (r, l, blockSize);
                framer.process (l, r, blockSize, [&sink] (const proref::dsp::GridSpectrum& frame, bool) { sink += frame[100]; });
                capture.write (l, r, blockSize);
            }

            sink += mine.read().integrated + reference.read().integrated + capture.getSeconds();
            const std::chrono::duration<double> taken = Clock::now() - start;
            results.push_back (100.0 * taken.count() / (static_cast<double> (source.getNumSamples()) / sampleRate) + (std::isnan (sink) ? 0.0 : 0.0));
        }

        return median (results);
    }

    /** A press of MATCH with a minute of my mix heard and the reference's levels measured: from
        the press until the dynamics are there, in seconds, all of it on this thread (the
        module's own is stopped first, so that none of the work is done where it is not timed).
        Under zero if no match came of it.
    */
    double solveSeconds (const juce::File& reference, const juce::AudioBuffer<float>& minute, int runs)
    {
        std::vector<double> results;

        for (int run = 0; run < runs; ++run)
        {
            proref::Processor p;
            p.setPlayConfigDetails (2, 2, sampleRate, blockSize);
            p.prepareToPlay (sampleRate, blockSize);
            p.getDynamics().shutdown();
            p.getReferences().load (0, reference);
            p.getReferences().waitUntilLoaded (60000);

            if (! p.getDynamics().measureReference())
                return -1.0;

            play (p, minute);

            const auto start = Clock::now();
            const auto outcome = p.matchNow();
            p.getDynamics().update();
            const std::chrono::duration<double> taken = Clock::now() - start;

            if (outcome != proref::Processor::MatchOutcome::matched || ! p.getDynamics().getView().matched)
                return -1.0;

            results.push_back (taken.count());
        }

        return median (results);
    }

    /** Measuring how a reference's levels move over a region of twenty seconds, as the module
        does by itself a moment after the region is chosen: in seconds, on this thread. Under
        zero if it could not be measured.
    */
    double referenceSeconds (const juce::File& reference, int runs)
    {
        std::vector<double> results;

        for (int run = 0; run < runs; ++run)
        {
            proref::Processor p;
            p.setPlayConfigDetails (2, 2, sampleRate, blockSize);
            p.prepareToPlay (sampleRate, blockSize);
            p.getDynamics().shutdown();
            p.getReferences().load (0, reference);
            p.getReferences().waitUntilLoaded (60000);
            p.getReferences().setRegion (0, { 2.0, 22.0 });

            const auto start = Clock::now();
            const auto measured = p.getDynamics().measureReference();
            const std::chrono::duration<double> taken = Clock::now() - start;

            if (! measured)
                return -1.0;

            results.push_back (taken.count());
        }

        return median (results);
    }
}

int main (int argc, char* argv[])
{
    const juce::ScopedJuceInitialiser_GUI gui;

    const auto seconds = argc > 1 ? juce::jlimit (1, 600, juce::String (argv[1]).getIntValue()) : 60;
    const auto runs = argc > 2 ? juce::jlimit (1, 25, juce::String (argv[2]).getIntValue()) : 5;

    const auto tempFile = [] (const char* what)
    {
        return juce::File::getSpecialLocation (juce::File::tempDirectory)
                   .getChildFile ("ProRefBench-" + juce::String (what) + "-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()) + ".wav");
    };

    // A reference for the rows that play one: half a minute of the same kind of noise, as a file.
    const auto referenceFile = tempFile ("reference");

    // For the dynamics: my mix is noise shaped like music whose level steps up and down, and the
    // reference is the same through a 3:1 compressor with its own times in each band, so that
    // every band has dynamics to match. At 192 kHz my mix is the same kind of noise made at that
    // rate; the reference is the same file, which the plug-in brings to the session's rate.
    const auto masterFile = tempFile ("master");
    const auto stepped = dynamic::steppedNoise (24.0, 21, sampleRate);
    const auto mine = toBuffer (stepped);
    const auto mineHigh = toBuffer (dynamic::steppedNoise (24.0, 21, highRate));

    if (! writeWav (referenceFile, programNoise (static_cast<int> (sampleRate) * 30))
        || ! writeWav (masterFile, toBuffer (dynamic::knownCompressor (stepped, 3.0, dynamic::CompressorTimes::perBand(), sampleRate))))
    {
        std::printf ("Could not write the reference files for the benchmark.\n");
        referenceFile.deleteFile();
        masterFile.deleteFile();
        return 1;
    }

    auto failed = false;

    const auto withReference = [&referenceFile] (proref::Processor& p, bool listenToIt)
    {
        p.getReferences().load (0, referenceFile);
        p.getReferences().waitUntilLoaded (60000);

        if (auto* parameter = p.getState().getParameter (proref::params::id::listenB))
            parameter->setValueNotifyingHost (listenToIt ? 1.0f : 0.0f);
    };

    // An EQ match at work, at its whole Amount: my mix is the reference's kind of noise with its
    // top taken away, so that the EQ has a curve to make and is not the plain delay of a flat one.
    // Six seconds of it: too little for the dynamics, which stay as they are without a match.
    const auto withMatch = [&withReference] (proref::Processor& p, bool lowLatency)
    {
        withReference (p, false);
        set (p, proref::params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        set (p, proref::params::id::toneAmount, 100.0f);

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

        play (p, dull);

        if (p.matchNow() != proref::Processor::MatchOutcome::matched || ! (p.getTone().update(), p.getTone().getView().active))
            std::printf ("The benchmark's EQ match was not made: its rows measure a plain delay.\n");
    };

    // A dynamics match at work, at its whole Amount, with the EQ that MATCH made beside it
    // switched off: the four bands, each with its gain moving as the reference's levels do.
    const auto withDynamics = [&masterFile, &failed] (proref::Processor& p, bool lowLatency, const juce::AudioBuffer<float>& heard)
    {
        p.getReferences().load (0, masterFile);
        p.getReferences().waitUntilLoaded (60000);
        set (p, proref::params::id::latencyMode, lowLatency ? 1.0f : 0.0f);
        set (p, proref::params::id::toneOn, 0.0f);
        set (p, proref::params::id::dynamicsAmount, 100.0f);
        play (p, heard);

        const auto outcome = p.matchNow();
        p.getTone().update();
        p.getDynamics().update();

        if (outcome != proref::Processor::MatchOutcome::matched || ! p.getDynamics().getView().matched)
        {
            std::printf ("The benchmark's dynamics match was not made: its rows would measure the bands at rest.\n");
            failed = true;
        }
    };

    const auto source = programNoise (static_cast<int> (sampleRate) * seconds);
    const auto steppedSource = repeated (mine, static_cast<int> (sampleRate) * seconds);
    const auto steppedSourceHigh = repeated (mineHigh, static_cast<int> (highRate) * seconds);

    // The audio thread's share only: the measuring runs on a thread of its own, beside it.
    const Row rows[] = {
        { "No reference", 1.0, sampleRate, &source, false, [] (proref::Processor&) {} },
        { "Reference loaded, listening to A", 1.0, sampleRate, &source, false, [&withReference] (proref::Processor& p) { withReference (p, false); } },
        { "Listening to B (reference, level-matched)", 1.0, sampleRate, &source, false, [&withReference] (proref::Processor& p) { withReference (p, true); } },
        { "EQ match, Mastering (linear phase)", 3.0, sampleRate, &source, false, [&withMatch] (proref::Processor& p) { withMatch (p, false); } },
        { "EQ match, Low latency (minimum phase)", 3.0, sampleRate, &source, false, [&withMatch] (proref::Processor& p) { withMatch (p, true); } },
        { "Dynamics match, Mastering", 4.0, sampleRate, &steppedSource, true, [&withDynamics, &mine] (proref::Processor& p) { withDynamics (p, false, mine); } },
        { "Dynamics match, Low latency", 4.0, sampleRate, &steppedSource, true, [&withDynamics, &mine] (proref::Processor& p) { withDynamics (p, true, mine); } },
        { "Dynamics match, Mastering, at 192 kHz", 0.0, highRate, &steppedSourceHigh, true, [&withDynamics, &mineHigh] (proref::Processor& p) { withDynamics (p, false, mineHigh); } },
    };

    std::printf ("ProRef %s CPU, %d s at %.0f Hz in blocks of %d, median of %d runs, one core\n\n",
                 PROREF_VERSION_STRING, seconds, sampleRate, blockSize, runs);
    std::printf ("| Module | CPU %% | Budget %% | Worst block %% | Result |\n| --- | ---: | ---: | ---: | --- |\n");

    for (const auto& row : rows)
    {
        const auto cost = costOf (row, runs);
        const auto budgeted = row.budgetPercent > 0.0;
        const auto ok = ! budgeted || cost.percent <= row.budgetPercent * failAt;       // the worst block is printed, and decides nothing
        failed = failed || ! ok || ! cost.atWork;
        const auto* result = ! cost.atWork ? "NOT AT WORK" : ! ok ? "OVER" : budgeted ? "ok" : "reported";

        if (budgeted)
            std::printf ("| %s | %.3f | %.1f | %.1f | %s |\n", row.name, cost.percent, row.budgetPercent, cost.worstBlockPercent, result);
        else
            std::printf ("| %s | %.3f | - | %.1f | %s |\n", row.name, cost.percent, cost.worstBlockPercent, result);

        std::fflush (stdout);
    }

    {
        constexpr double budget = 5.0;
        const auto percent = measuringPercent (source, runs);
        const auto ok = percent <= budget * failAt;
        failed = failed || ! ok;
        std::printf ("| Measuring: meters, spectra and the capture (own thread, not audio) | %.3f | %.1f | - | %s |\n", percent, budget, ok ? "ok" : "OVER");
    }

    // What MATCH costs away from the audio thread: nobody waits for it, but it should be there
    // before the next bar.
    std::printf ("\n| Off the audio thread, at %.0f Hz | Seconds | Limit s | Result |\n| --- | ---: | ---: | --- |\n", sampleRate);

    {
        const auto minute = toBuffer (dynamic::steppedNoise (60.0, 22, sampleRate));
        const auto taken = solveSeconds (masterFile, minute, runs);
        const auto ok = taken >= 0.0 && taken <= solveLimitSeconds * failAt;
        failed = failed || ! ok;

        if (taken >= 0.0)
            std::printf ("| Dynamics solve, 60 s of mix, reference measured | %.2f | %.1f | %s |\n", taken, solveLimitSeconds, ok ? "ok" : "OVER");
        else
            std::printf ("| Dynamics solve, 60 s of mix, reference measured | - | %.1f | NO MATCH |\n", solveLimitSeconds);
    }

    {
        const auto taken = referenceSeconds (masterFile, runs);
        failed = failed || taken < 0.0;

        if (taken >= 0.0)
            std::printf ("| Measuring a reference's dynamics, 20 s | %.2f | - | reported |\n", taken);
        else
            std::printf ("| Measuring a reference's dynamics, 20 s | - | - | NOT MEASURED |\n");
    }

    referenceFile.deleteFile();
    masterFile.deleteFile();
    std::fflush (stdout);
    return failed ? 1 : 0;
}
