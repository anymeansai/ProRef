// The listening tool: ProRefClips <output folder>
//
// Renders short clips to hear what the plug-in does, through the plug-in itself as a host runs it:
// a dull mix, the same mix after MATCH to a brighter reference (at an Amount of 50 % and of
// 100 %), and the reference, all at the same loudness. The music is made here, from oscillators
// and noise, so that the clips can be given to anybody. Prints how far the mix's spectrum is from
// the reference's before and after.

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"

#include "dsp/Measure.h"
#include "reference/Files.h"

#include <cmath>
#include <cstdio>
#include <random>

namespace
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;
    constexpr double twoPi = 2.0 * signals::pi;

    struct Song
    {
        double bpm;
        int roots[4];           // a bar each, as MIDI notes
        int third;              // 3 for minor, 4 for major
        std::uint32_t seed;
    };

    double hertz (int note)
    {
        return 440.0 * std::pow (2.0, (note - 69) / 12.0);
    }

    /** A band of drums, bass, chords and a plucked line: four bars, over and over. */
    signals::Stereo band (const Song& song, double seconds)
    {
        signals::Stereo out;
        const auto count = static_cast<int> (rate * seconds);
        out.left.resize (static_cast<size_t> (count));
        out.right.resize (static_cast<size_t> (count));

        std::mt19937 random (song.seed);
        std::uniform_real_distribution<double> white (-1.0, 1.0);

        const auto beat = 60.0 / song.bpm;
        const auto onePole = [] (double cutoff) { return std::exp (-twoPi * cutoff / rate); };
        const auto saw = [] (double phase) { return 2.0 * (phase - std::floor (phase)) - 1.0; };

        auto kickPhase = 0.0, bassPhase = 0.0, bassLow = 0.0;
        auto snareLow = 0.0, hatLow = 0.0;
        double padPhase[6] = {}, padLow[2] = {}, padLower[2] = {};
        auto pluckPhase = 0.0, pluckLow = 0.0;
        const auto bassKeep = onePole (420.0), snareKeep = onePole (1400.0), hatKeep = onePole (7000.0);
        const auto padKeep = onePole (2600.0), pluckKeep = onePole (5200.0);

        for (int i = 0; i < count; ++i)
        {
            const auto t = i / rate;
            const auto beats = t / beat;
            const auto bar = static_cast<int> (beats / 4.0) % 4;
            const auto inBeat = (beats - std::floor (beats)) * beat;               // seconds since the beat
            const auto beatInBar = static_cast<int> (beats) % 4;
            const auto inEighth = (beats * 2.0 - std::floor (beats * 2.0)) * beat * 0.5;
            const auto sixteenth = static_cast<int> (beats * 4.0);
            const auto inSixteenth = (beats * 4.0 - std::floor (beats * 4.0)) * beat * 0.25;
            const auto root = song.roots[bar];

            // Kick: a sine that falls, on every beat.
            kickPhase += (45.0 + 110.0 * std::exp (-inBeat * 35.0)) / rate;
            const auto kick = 0.85 * std::sin (twoPi * kickPhase) * std::exp (-inBeat * 7.0);

            // Snare: noise and a short tone, on two and four.
            const auto noise = white (random);
            snareLow = snareKeep * snareLow + (1.0 - snareKeep) * noise;
            const auto snare = (beatInBar % 2 == 1)
                                   ? 0.34 * (noise - snareLow) * std::exp (-inBeat * 18.0) + 0.26 * std::sin (twoPi * 190.0 * inBeat) * std::exp (-inBeat * 26.0)
                                   : 0.0;

            // Hat: the top of the noise, on the eighths.
            const auto hiss = white (random);
            hatLow = hatKeep * hatLow + (1.0 - hatKeep) * hiss;
            const auto hat = 0.13 * (hiss - hatLow) * std::exp (-inEighth * 55.0);

            // Bass: a saw with its top taken away, an eighth at a time.
            bassPhase += hertz (root) / rate;
            bassLow = bassKeep * bassLow + (1.0 - bassKeep) * saw (bassPhase);
            const auto bass = 0.55 * bassLow * (0.35 + 0.65 * std::exp (-inEighth * 5.0));

            // Chords: three notes, two saws each, a little apart on the two sides.
            const int notes[3] = { root + 24, root + 24 + song.third, root + 31 };
            double pad[2] = {};

            for (int n = 0; n < 3; ++n)
            {
                for (int side = 0; side < 2; ++side)
                {
                    auto& phase = padPhase[n * 2 + side];
                    phase += hertz (notes[n]) * (side == 0 ? 0.9965 : 1.0035) / rate;
                    pad[side] += 0.075 * saw (phase);
                }
            }

            for (int side = 0; side < 2; ++side)
            {
                padLow[side] = padKeep * padLow[side] + (1.0 - padKeep) * pad[side];
                padLower[side] = padKeep * padLower[side] + (1.0 - padKeep) * padLow[side];
            }

            // A plucked line: the chord's notes in turn, an octave up, from side to side.
            const int steps[8] = { 0, 2, 1, 2, 0, 1, 2, 1 };
            pluckPhase += hertz (notes[steps[sixteenth % 8]] + 12) / rate;
            pluckLow = pluckKeep * pluckLow + (1.0 - pluckKeep) * saw (pluckPhase);
            const auto pluck = 0.16 * pluckLow * std::exp (-inSixteenth * 22.0);
            const auto pan = (sixteenth % 2 == 0) ? 0.3 : 0.7;

            const auto centre = kick + snare + bass;
            out.left[static_cast<size_t> (i)] = static_cast<float> (centre + 0.8 * hat + 1.6 * padLower[0] + (1.0 - pan) * 2.0 * pluck);
            out.right[static_cast<size_t> (i)] = static_cast<float> (centre + 1.1 * hat + 1.6 * padLower[1] + pan * 2.0 * pluck);
        }

        return out;
    }

    void filter (signals::Stereo& s, const measure::Biquad& section)
    {
        section.process (s.left);
        section.process (s.right);
    }

    double peakOf (const signals::Stereo& s)
    {
        auto peak = 0.0f;

        for (int i = 0; i < s.size(); ++i)
            peak = std::max ({ peak, std::abs (s.left[static_cast<size_t> (i)]), std::abs (s.right[static_cast<size_t> (i)]) });

        return peak;
    }

    double loudnessOf (const signals::Stereo& s)
    {
        proref::dsp::LoudnessMeter meter;
        meter.prepare (rate);
        meter.process (s.left.data(), s.right.data(), s.size());
        return meter.read().integrated;
    }

    signals::Stereo part (const signals::Stereo& s, int from, int count)
    {
        signals::Stereo out;
        out.left.assign (s.left.begin() + from, s.left.begin() + from + count);
        out.right.assign (s.right.begin() + from, s.right.begin() + from + count);
        return out;
    }

    /** A few milliseconds in and out, so that a clip neither starts nor ends with a click. */
    void fadeEnds (signals::Stereo& s)
    {
        const auto length = static_cast<int> (rate * 0.02);

        for (int i = 0; i < length && i < s.size(); ++i)
        {
            const auto gain = static_cast<float> (i) / static_cast<float> (length);

            for (auto* channel : { &s.left, &s.right })
            {
                (*channel)[static_cast<size_t> (i)] *= gain;
                (*channel)[static_cast<size_t> (s.size() - 1 - i)] *= gain;
            }
        }
    }

    /** How far apart two spectra are in tonal balance between 40 Hz and 16 kHz: the RMS of the
        difference in dB, third-octave band by third-octave band, once their levels are the same.
    */
    double toneGapDb (const proref::dsp::GridSpectrum& a, const proref::dsp::GridSpectrum& b)
    {
        const auto band = [] (const proref::dsp::GridSpectrum& s, double centre)
        {
            auto sum = 0.0;
            const auto from = measure::pointAt (centre * std::pow (2.0, -1.0 / 6.0));
            const auto to = measure::pointAt (centre * std::pow (2.0, 1.0 / 6.0));

            for (int i = from; i <= to; ++i)
                sum += s[static_cast<size_t> (i)];

            return 10.0 * std::log10 (std::max (1.0e-20, sum / (to - from + 1)));
        };

        std::vector<double> difference;

        for (auto centre = 40.0; centre <= 16000.0; centre *= std::pow (2.0, 1.0 / 3.0))
            difference.push_back (band (a, centre) - band (b, centre));

        auto mean = 0.0;

        for (const auto d : difference)
            mean += d / static_cast<double> (difference.size());

        auto sum = 0.0;

        for (const auto d : difference)
            sum += (d - mean) * (d - mean);

        return std::sqrt (sum / static_cast<double> (difference.size()));
    }

    /** Plays audio through the plug-in in blocks, as a host does; what comes out, as late as it comes. */
    signals::Stereo through (proref::Processor& processor, const signals::Stereo& in, bool measuring)
    {
        signals::Stereo out = in;
        juce::MidiBuffer midi;

        for (int start = 0; start + blockSize <= in.size(); start += blockSize)
        {
            float* channels[2] = { out.left.data() + start, out.right.data() + start };
            juce::AudioBuffer<float> block (channels, 2, blockSize);
            processor.processBlock (block, midi);

            if (measuring)
                processor.getAnalysis().drain();
        }

        return out;
    }
}

int main (int argc, char* argv[])
{
    const juce::ScopedJuceInitialiser_GUI gui;

    if (argc < 2)
    {
        std::printf ("usage: ProRefClips <output folder>\n");
        return 2;
    }

    const juce::File folder (juce::File::getCurrentWorkingDirectory().getChildFile (juce::String::fromUTF8 (argv[1])));
    folder.createDirectory();

    constexpr double clipSeconds = 8.0;
    const auto clipSamples = (static_cast<int> (rate * clipSeconds) / blockSize) * blockSize;

    // My mix: muddy and dull, and quiet. Twenty-four seconds of it, the same four bars.
    auto mine = band ({ 120.0, { 33, 33, 29, 31 }, 3, 11 }, 24.0);
    filter (mine, measure::Biquad::shelf (rate, 4500.0, -8.0, true));
    filter (mine, measure::Biquad::bell (rate, 300.0, 0.8, 4.5));
    filter (mine, measure::Biquad::shelf (rate, 70.0, -3.0, false));
    signals::scale (mine, 0.35 / peakOf (mine));

    // The reference: another song, finished: open at the top, full at the bottom, and loud.
    auto reference = band ({ 104.0, { 31, 36, 28, 33 }, 4, 23 }, 24.0);
    filter (reference, measure::Biquad::shelf (rate, 8000.0, 2.5, true));
    filter (reference, measure::Biquad::shelf (rate, 90.0, 1.5, false));
    signals::scale (reference, 1.6 / peakOf (reference));

    for (auto* channel : { &reference.left, &reference.right })
        for (auto& x : *channel)
            x = 0.89f * std::tanh (x);

    files::TempFolder temp;
    const auto referenceFile = temp.file ("Reference.wav");

    if (! files::write (referenceFile, reference, rate))
    {
        std::printf ("Could not write the reference.\n");
        return 1;
    }

    // The plug-in: the reference in slot 1, my mix played, MATCH.
    proref::Processor processor;
    processor.setPlayConfigDetails (2, 2, rate, blockSize);
    processor.prepareToPlay (rate, blockSize);
    processor.getReferences().load (0, referenceFile);

    if (! processor.getReferences().waitUntilLoaded (60000))
    {
        std::printf ("The reference did not load.\n");
        return 1;
    }

    const auto set = [&processor] (const char* id, float value)
    {
        if (auto* parameter = processor.getState().getParameter (id))
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    };

    through (processor, mine, true);

    // These clips are the EQ match alone, as they were made for: the dynamics that MATCH now
    // makes as well are switched off, which in the Mastering mode leaves the sound exactly as
    // the EQ puts it out.
    set (proref::params::id::dynamicsOn, 0.0f);

    if (processor.matchNow() != proref::Processor::MatchOutcome::matched)
    {
        std::printf ("MATCH was not made.\n");
        return 1;
    }

    const auto latency = processor.getLatencySamples();
    processor.setNonRealtime (true);        // a bounce: the controls are used as they are, block by block

    const auto render = [&] (float amount)
    {
        set (proref::params::id::toneAmount, amount);
        processor.reset();

        // The clip is the last eight seconds: the plug-in has long settled by then.
        auto in = mine;
        in.left.resize (in.left.size() + static_cast<size_t> (latency + blockSize), 0.0f);
        in.right.resize (in.right.size() + static_cast<size_t> (latency + blockSize), 0.0f);
        const auto out = through (processor, in, false);
        return part (out, mine.size() - clipSamples + latency, clipSamples);
    };

    auto before = part (mine, mine.size() - clipSamples, clipSamples);
    auto half = render (50.0f);
    auto whole = render (100.0f);
    auto target = part (reference, reference.size() - clipSamples, clipSamples);

    // How near the reference's shape my mix is, before and after.
    const auto referenceShape = measure::longTerm (reference, rate);
    const auto gapBefore = toneGapDb (measure::longTerm (before, rate), referenceShape);
    const auto gapHalf = toneGapDb (measure::longTerm (half, rate), referenceShape);
    const auto gapWhole = toneGapDb (measure::longTerm (whole, rate), referenceShape);

    // All at one loudness, the loudest that leaves every clip clear of full scale.
    signals::Stereo* clips[] = { &before, &half, &whole, &target };
    auto level = -14.0;

    for (auto* clip : clips)
        level = std::min (level, loudnessOf (*clip) + 20.0 * std::log10 (0.89 / peakOf (*clip)));

    for (auto* clip : clips)
    {
        signals::scale (*clip, std::pow (10.0, (level - loudnessOf (*clip)) / 20.0));
        fadeEnds (*clip);
    }

    // One file to play from end to end: before, after, the reference.
    signals::Stereo gap;
    gap.left.assign (static_cast<size_t> (rate * 0.6), 0.0f);
    gap.right = gap.left;

    auto tour = before;
    tour.append (gap);
    tour.append (half);
    tour.append (gap);
    tour.append (target);

    const std::pair<const char*, const signals::Stereo*> outputs[] = {
        { "before-after-reference.wav", &tour },
        { "1-my-mix-before.wav", &before },
        { "2-my-mix-matched-50.wav", &half },
        { "3-my-mix-matched-100.wav", &whole },
        { "4-reference.wav", &target },
    };

    auto ok = true;

    for (const auto& output : outputs)
    {
        const auto file = folder.getChildFile (output.first);
        const auto written = files::write (file, *output.second, rate);
        ok = ok && written;
        std::printf ("%s  %.1f s  %s\n", written ? "wrote" : "FAILED", output.second->size() / rate, file.getFullPathName().toRawUTF8());
    }

    std::printf ("\nEvery clip at %.1f LUFS.\n", level);
    std::printf ("Distance from the reference's tonal balance (RMS over third-octave bands, 40 Hz to 16 kHz):\n");
    std::printf ("  my mix before        %.2f dB\n", gapBefore);
    std::printf ("  matched, Amount 50   %.2f dB\n", gapHalf);
    std::printf ("  matched, Amount 100  %.2f dB\n", gapWhole);

    return ok ? 0 : 1;
}
