// The listening tool: ProRefClips <output folder>
//
// Renders short clips to hear what the plug-in does, through the plug-in itself as a host runs it.
// The music is made here, from oscillators and noise, so that the clips can be given to anybody.
// Every clip is at the same loudness. There are three takes:
//
//   A band with a kick, mixed dull and loose, matched to a finished master of another song, which
//   is brighter and compressed. The mix as it was; the tone alone (Amount 50 % and 100 %); the
//   dynamics alone (40 % and 100 %); both, as a session opens (tone 50 %, dynamics 40 %) and
//   whole; and the reference.
//
//   A chord held from end to end over soft drums, matched to the same chord with drums that hit
//   hard. The dynamics alone, at 40 % and at 100 %. This is the known limit of the dynamics match
//   to listen for: MATCH asks for harder hits, and the held notes, whose level beats, are pushed
//   with them.
//
//   Six seconds of the band. That is enough for the tone and too little for the dynamics: the
//   tool says so, and there is no dynamics clip of it.
//
// Prints how far the mix's tone is from the reference's before and after; for each band how far
// the spread of its levels is from the reference's before and after, and what MATCH found for it
// (the exponent among it, with how sudden each side's moves are, which is what the exponent is
// set by); and the highest and the lowest gain each band was given in each clip.

#include "Parameters.h"
#include "PluginProcessor.h"
#include "dsp/Loudness.h"
#include "engine/DynamicsMatch.h"

#include "dsp/Dynamic.h"
#include "dsp/Measure.h"
#include "reference/Files.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace
{
    constexpr double rate = 48000.0;
    constexpr int blockSize = 512;
    constexpr int renderBlockSize = 32;     // a cell of the bands' gains: every gain a band is given is seen
    constexpr double twoPi = 2.0 * signals::pi;
    constexpr double clipSeconds = 8.0;

    using dynamic::numBands;
    using Gains = std::array<float, numBands>;
    using Note = proref::engine::DynamicsView::Note;

    struct Song
    {
        double bpm;
        int roots[4];           // a bar each, as MIDI notes
        int third;              // 3 for minor, 4 for major
        std::uint32_t seed;
        double loose;           // 0: every note played as hard as the last; 1: unevenly, as a rough take is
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

        // How hard one note is played: as written, or anywhere within so many dB of that. Worked
        // out from the note's own number, so that the noise the drums are made of is the same
        // noise however loosely the song is played.
        const auto played = [&song] (int index, std::uint32_t voice, double rangeDb)
        {
            auto h = static_cast<std::uint32_t> (index) * 2654435761u + voice * 40503u + song.seed * 69069u;
            h ^= h >> 15;
            h *= 2246822519u;
            h ^= h >> 13;
            const auto unit = static_cast<double> (h & 0xffffu) / 65535.0;
            return std::pow (10.0, song.loose * rangeDb * (2.0 * unit - 1.0) / 20.0);
        };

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
            const auto wholeBeat = static_cast<int> (beats);
            const auto eighth = static_cast<int> (beats * 2.0);

            // Kick: a sine that falls, on every beat.
            kickPhase += (45.0 + 110.0 * std::exp (-inBeat * 35.0)) / rate;
            const auto kick = 0.85 * played (wholeBeat, 0, 5.0) * std::sin (twoPi * kickPhase) * std::exp (-inBeat * 7.0);

            // Snare: noise and a short tone, on two and four.
            const auto noise = white (random);
            snareLow = snareKeep * snareLow + (1.0 - snareKeep) * noise;
            const auto snare = (beatInBar % 2 == 1)
                                   ? played (wholeBeat, 1, 6.0)
                                         * (0.34 * (noise - snareLow) * std::exp (-inBeat * 18.0) + 0.26 * std::sin (twoPi * 190.0 * inBeat) * std::exp (-inBeat * 26.0))
                                   : 0.0;

            // Hat: the top of the noise, on the eighths.
            const auto hiss = white (random);
            hatLow = hatKeep * hatLow + (1.0 - hatKeep) * hiss;
            const auto hat = 0.13 * played (eighth, 2, 7.0) * (hiss - hatLow) * std::exp (-inEighth * 55.0);

            // Bass: a saw with its top taken away, an eighth at a time.
            bassPhase += hertz (root) / rate;
            bassLow = bassKeep * bassLow + (1.0 - bassKeep) * saw (bassPhase);
            const auto bass = 0.55 * played (eighth, 3, 6.0) * bassLow * (0.35 + 0.65 * std::exp (-inEighth * 5.0));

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
            const auto pluck = 0.16 * played (sixteenth, 4, 6.0) * pluckLow * std::exp (-inSixteenth * 22.0);
            const auto pan = (sixteenth % 2 == 0) ? 0.3 : 0.7;

            // A loose take's chords swell and sink, slowly: about 4 dB either way.
            const auto swell = std::pow (10.0, song.loose * 4.0 * std::sin (twoPi * t / 5.3) / 20.0);

            const auto centre = kick + snare + bass;
            out.left[static_cast<size_t> (i)] = static_cast<float> (centre + 0.8 * hat + 1.6 * swell * padLower[0] + (1.0 - pan) * 2.0 * pluck);
            out.right[static_cast<size_t> (i)] = static_cast<float> (centre + 1.1 * hat + 1.6 * swell * padLower[1] + pan * 2.0 * pluck);
        }

        return out;
    }

    /** A chord held from end to end, with drums under it: four notes, each two saws a little
        apart, so that their sum beats as held notes do; a kick on every beat, a snare on two and
        four, a hat on the eighths. `drums` says how hard the drums hit.
    */
    signals::Stereo heldChord (double seconds, double drums, std::uint32_t seed)
    {
        signals::Stereo out;
        const auto count = static_cast<int> (rate * seconds);
        out.left.resize (static_cast<size_t> (count));
        out.right.resize (static_cast<size_t> (count));

        std::mt19937 random (seed);
        std::uniform_real_distribution<double> white (-1.0, 1.0);

        const auto beat = 60.0 / 120.0;
        const auto onePole = [] (double cutoff) { return std::exp (-twoPi * cutoff / rate); };
        const auto saw = [] (double phase) { return 2.0 * (phase - std::floor (phase)) - 1.0; };

        const int notes[4] = { 45, 52, 57, 61 };        // A, E, A, C sharp
        double phase[8] = {}, low[2] = {}, lower[2] = {};
        auto kickPhase = 0.0, snareLow = 0.0, hatLow = 0.0;
        const auto padKeep = onePole (3200.0), snareKeep = onePole (1400.0), hatKeep = onePole (7000.0);

        for (int i = 0; i < count; ++i)
        {
            const auto beats = (i / rate) / beat;
            const auto inBeat = (beats - std::floor (beats)) * beat;
            const auto beatInBar = static_cast<int> (beats) % 4;
            const auto inEighth = (beats * 2.0 - std::floor (beats * 2.0)) * beat * 0.5;

            // The chord: the two saws of a note lean to one side each, and both are on both.
            double pad[2] = {};

            for (int n = 0; n < 4; ++n)
            {
                for (int voice = 0; voice < 2; ++voice)
                {
                    auto& p = phase[n * 2 + voice];
                    p += hertz (notes[n]) * (voice == 0 ? 0.9975 : 1.0025) / rate;
                    const auto x = 0.07 * saw (p);
                    pad[0] += (voice == 0 ? 0.65 : 0.35) * x;
                    pad[1] += (voice == 0 ? 0.35 : 0.65) * x;
                }
            }

            for (int side = 0; side < 2; ++side)
            {
                low[side] = padKeep * low[side] + (1.0 - padKeep) * pad[side];
                lower[side] = padKeep * lower[side] + (1.0 - padKeep) * low[side];
            }

            kickPhase += (45.0 + 110.0 * std::exp (-inBeat * 35.0)) / rate;
            const auto kick = 0.6 * std::sin (twoPi * kickPhase) * std::exp (-inBeat * 7.0);

            const auto noise = white (random);
            snareLow = snareKeep * snareLow + (1.0 - snareKeep) * noise;
            const auto snare = (beatInBar % 2 == 1)
                                   ? 0.3 * (noise - snareLow) * std::exp (-inBeat * 18.0) + 0.22 * std::sin (twoPi * 190.0 * inBeat) * std::exp (-inBeat * 26.0)
                                   : 0.0;

            const auto hiss = white (random);
            hatLow = hatKeep * hatLow + (1.0 - hatKeep) * hiss;
            const auto hat = 0.1 * (hiss - hatLow) * std::exp (-inEighth * 55.0);

            const auto centre = drums * (kick + snare);
            out.left[static_cast<size_t> (i)] = static_cast<float> (centre + drums * 0.8 * hat + 2.2 * lower[0]);
            out.right[static_cast<size_t> (i)] = static_cast<float> (centre + drums * 1.1 * hat + 2.2 * lower[1]);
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

    void set (proref::Processor& processor, const char* id, float value)
    {
        if (auto* parameter = processor.getState().getParameter (id))
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
    }

    //==============================================================================
    /** What the modules are set to for one clip. */
    struct Settings
    {
        bool tone;
        float toneAmount;
        bool dynamics;
        float dynamicsAmount;
    };

    /** One mix through the plug-in at one setting. */
    struct Render
    {
        signals::Stereo whole;          // all of it, in step with what went in
        signals::Stereo clip;           // its last seconds, for listening
        Gains highest {}, lowest {};    // the gain each band was given within the clip, in dB
    };

    /** One mix in a plug-in of its own: the reference loaded, the mix heard, MATCH pressed. */
    struct Take
    {
        Take (const signals::Stereo& mixToUse, const juce::File& referenceFile, double clipLength)
            : mix (mixToUse),
              clipSamples ((static_cast<int> (rate * clipLength) / blockSize) * blockSize)
        {
            processor.setPlayConfigDetails (2, 2, rate, blockSize);
            processor.prepareToPlay (rate, blockSize);
            processor.getReferences().load (0, referenceFile);
            loaded = processor.getReferences().waitUntilLoaded (60000);

            if (! loaded)
                return;

            // My mix is heard, as a host plays it, with the measuring keeping up.
            auto heard = mix;
            juce::MidiBuffer midi;

            for (int start = 0; start + blockSize <= heard.size(); start += blockSize)
            {
                float* channels[2] = { heard.left.data() + start, heard.right.data() + start };
                juce::AudioBuffer<float> block (channels, 2, blockSize);
                processor.processBlock (block, midi);
                processor.getAnalysis().drain();
            }

            heardSeconds = processor.getAnalysis().getRawCapture().getSeconds();

            // MATCH. The EQ is there at once; the dynamics are solved on a thread of their own,
            // and here they are finished before anything is rendered.
            toneMatched = processor.matchNow() == proref::Processor::MatchOutcome::matched;
            processor.getTone().update();
            processor.getDynamics().update();
            dynamics = processor.getDynamics().getView();
            solvedFromSeconds = processor.getDynamics().getData().mineSeconds;

            latency = processor.getLatencySamples();
            processor.setNonRealtime (true);        // a bounce: the controls are used as they are, block by block
        }

        Render render (const Settings& settings)
        {
            set (processor, proref::params::id::toneOn, settings.tone ? 1.0f : 0.0f);
            set (processor, proref::params::id::toneAmount, settings.toneAmount);
            set (processor, proref::params::id::dynamicsOn, settings.dynamics ? 1.0f : 0.0f);
            set (processor, proref::params::id::dynamicsAmount, settings.dynamicsAmount);
            processor.getTone().update();
            processor.getDynamics().update();       // the bands follow the EQ as it is now
            processor.reset();

            auto audio = mix;
            audio.left.resize (audio.left.size() + static_cast<size_t> (latency + renderBlockSize), 0.0f);
            audio.right.resize (audio.right.size() + static_cast<size_t> (latency + renderBlockSize), 0.0f);

            // The clip is the mix's last seconds: the plug-in has long settled by then.
            const auto clipFrom = mix.size() - clipSamples + latency;
            const auto clipTo = mix.size() + latency;

            Render result;
            result.highest.fill (-1000.0f);
            result.lowest.fill (1000.0f);
            juce::MidiBuffer midi;

            for (int start = 0; start + renderBlockSize <= audio.size(); start += renderBlockSize)
            {
                float* channels[2] = { audio.left.data() + start, audio.right.data() + start };
                juce::AudioBuffer<float> block (channels, 2, renderBlockSize);
                processor.processBlock (block, midi);

                if (start + renderBlockSize > clipFrom && start < clipTo)
                {
                    const auto gains = processor.getBands().getGainsDb();

                    for (size_t b = 0; b < gains.size(); ++b)
                    {
                        result.highest[b] = std::max (result.highest[b], gains[b]);
                        result.lowest[b] = std::min (result.lowest[b], gains[b]);
                    }
                }
            }

            result.whole = part (audio, latency, mix.size());
            result.clip = part (audio, clipFrom, clipSamples);
            return result;
        }

        signals::Stereo before() const      { return part (mix, mix.size() - clipSamples, clipSamples); }

        /** Why MATCH made no dynamics match of this mix, in plain words. */
        std::string whyNoDynamics() const
        {
            char text[160] = {};

            switch (dynamics.note)
            {
                case Note::needsMyMix:
                    std::snprintf (text, sizeof (text), "MATCH had %.1f s of this mix that sounds, and the dynamics need %.0f s",
                                   heardSeconds, proref::engine::DynamicsMatch::minimumSeconds);
                    break;

                case Note::needsReferenceAudio:     std::snprintf (text, sizeof (text), "the reference's file is not there to be measured"); break;
                case Note::needsLongerReference:    std::snprintf (text, sizeof (text), "the reference's region holds too little sound for the dynamics"); break;
                case Note::none:                    std::snprintf (text, sizeof (text), "the solver gave no answer and no reason"); break;
            }

            return text;
        }

        signals::Stereo mix;
        int clipSamples;
        proref::Processor processor;
        proref::engine::DynamicsView dynamics;
        double heardSeconds = 0.0;          // of the mix that sounds, as the plug-in kept it
        double solvedFromSeconds = 0.0;     // of those, how much the dynamics were solved from
        int latency = 0;
        bool loaded = false, toneMatched = false;
    };

    //==============================================================================
    /** A clip to write, and what there is to say about it. */
    struct Clip
    {
        std::string name;
        signals::Stereo audio;
        bool hasGains = false;
        Gains highest {}, lowest {};
    };

    Clip plain (const char* name, signals::Stereo audio)
    {
        Clip clip;
        clip.name = name;
        clip.audio = std::move (audio);
        return clip;
    }

    Clip rendered (const char* name, const Render& render, bool dynamicsHeard)
    {
        Clip clip;
        clip.name = name;
        clip.audio = render.clip;
        clip.hasGains = dynamicsHeard;
        clip.highest = render.highest;
        clip.lowest = render.lowest;
        return clip;
    }

    /** How far the spread of each band's levels is from the reference's, in dB. */
    std::array<double, numBands> spreadGap (const signals::Stereo& signal, const std::array<dynamic::Levels, numBands>& reference)
    {
        const auto levels = dynamic::bandLevels (signal, rate);
        std::array<double, numBands> gap {};

        for (size_t b = 0; b < gap.size(); ++b)
            gap[b] = dynamic::distance (levels[b], reference[b]);

        return gap;
    }

    void printBands (const char* what, const std::array<double, numBands>& values)
    {
        std::printf ("  %-34s %7.2f %7.2f %7.2f %7.2f\n", what, values[0], values[1], values[2], values[3]);
    }

    /** How sudden the moves of each band of a file are: the figure MATCH sets the exponent by,
        measured by the plug-in itself, as it measures a reference. (Under about a half in the
        low band, and less further up, a band counts as having no hits of its own.)
    */
    std::array<double, numBands> suddenness (const juce::File& file)
    {
        std::array<double, numBands> contrast {};

        proref::Processor processor;
        processor.setPlayConfigDetails (2, 2, rate, blockSize);
        processor.prepareToPlay (rate, blockSize);
        processor.getReferences().load (0, file);

        if (processor.getReferences().waitUntilLoaded (60000) && processor.getDynamics().measureReference())
        {
            const auto measured = processor.getReferences().getSlot (0).dynamics;

            for (size_t b = 0; b < contrast.size(); ++b)
                contrast[b] = static_cast<double> (measured.bands[b].contrast);
        }

        return contrast;
    }

    /** What MATCH found for each band of a take, and what it went by. */
    void printSolution (const Take& take, const juce::File& mixFile, const juce::File& referenceFile)
    {
        std::array<double, numBands> exponent {}, lowest {}, highest {}, before {}, after {};

        for (size_t b = 0; b < exponent.size(); ++b)
        {
            const auto& band = take.dynamics.bands[b];
            exponent[b] = static_cast<double> (band.program.exponent);
            lowest[b] = static_cast<double> (proref::dsp::DynamicsLayout::exponentMin (static_cast<int> (b)));
            highest[b] = static_cast<double> (proref::dsp::DynamicsLayout::exponentMax (static_cast<int> (b)));
            before[b] = static_cast<double> (band.distanceBefore);
            after[b] = static_cast<double> (band.distanceAfter);
        }

        std::printf ("  from %.1f s of the mix\n", take.solvedFromSeconds);
        std::printf ("  %-34s %7s %7s %7s %7s\n", "", "band 1", "band 2", "band 3", "band 4");
        printBands ("exponent (1: hits as they are)", exponent);
        printBands ("  the least it can be", lowest);
        printBands ("  the most it can be", highest);
        printBands ("the solver's distance before, dB", before);
        printBands ("the solver's distance after, dB", after);
        printBands ("how sudden my mix's moves are", suddenness (mixFile));
        printBands ("how sudden the reference's are", suddenness (referenceFile));

        for (size_t b = 0; b < take.dynamics.bands.size(); ++b)
        {
            const auto number = static_cast<int> (b) + 1;

            if (take.dynamics.bands[b].thin)
                std::printf ("  band %d had too little sound to go on, and is left as it is\n", number);
            else if (exponent[b] > highest[b] - 0.005)
                std::printf ("  band %d: the exponent is at its limit. Its hits are made as much harder as MATCH may, and what is held in it moves with them\n", number);
            else if (exponent[b] < lowest[b] + 0.005)
                std::printf ("  band %d: the exponent is at its limit. Its hits are made as much softer as MATCH may\n", number);
        }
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

    // My mix: muddy and dull, quiet, and played unevenly: no two notes as hard as each other.
    // Twenty-four seconds of it, the same four bars.
    auto mine = band ({ 120.0, { 33, 33, 29, 31 }, 3, 11, 1.0 }, 24.0);
    filter (mine, measure::Biquad::shelf (rate, 4500.0, -8.0, true));
    filter (mine, measure::Biquad::bell (rate, 300.0, 0.8, 4.5));
    filter (mine, measure::Biquad::shelf (rate, 70.0, -3.0, false));
    signals::scale (mine, 0.35 / peakOf (mine));

    // The reference: another song, finished: open at the top, full at the bottom, each of its
    // four bands held together by a compressor of 4:1, and loud.
    auto reference = band ({ 104.0, { 31, 36, 28, 33 }, 4, 23, 0.0 }, 24.0);
    filter (reference, measure::Biquad::shelf (rate, 8000.0, 2.5, true));
    filter (reference, measure::Biquad::shelf (rate, 90.0, 1.5, false));
    reference = dynamic::knownCompressor (reference, 4.0, dynamic::CompressorTimes::perBand(), rate);
    signals::scale (reference, 1.6 / peakOf (reference));

    for (auto* channel : { &reference.left, &reference.right })
        for (auto& x : *channel)
            x = 0.89f * std::tanh (x);

    // The held chord: over soft drums in my mix; in its reference the same drums hit about
    // 17 dB harder against the chord, which takes MATCH to the limit of what it asks of the
    // hits in the chord's own band.
    auto chord = heldChord (24.0, 0.8, 31);
    signals::scale (chord, 0.35 / peakOf (chord));
    auto chordReference = heldChord (24.0, 6.0, 37);
    signals::scale (chordReference, 0.8 / peakOf (chordReference));

    files::TempFolder temp;
    const auto referenceFile = temp.file ("Reference.wav");
    const auto chordReferenceFile = temp.file ("Chord reference.wav");
    const auto mineFile = temp.file ("Mine.wav");
    const auto chordFile = temp.file ("Chord.wav");

    if (! files::write (referenceFile, reference, rate) || ! files::write (chordReferenceFile, chordReference, rate)
        || ! files::write (mineFile, mine, rate) || ! files::write (chordFile, chord, rate))
    {
        std::printf ("Could not write the takes.\n");
        return 1;
    }

    std::vector<Clip> clips;
    auto ok = true;

    //==============================================================================
    // The band.
    Take bandTake (mine, referenceFile, clipSeconds);

    if (! bandTake.loaded || ! bandTake.toneMatched)
    {
        std::printf ("The band: MATCH was not made.\n");
        return 1;
    }

    if (! bandTake.dynamics.matched)
    {
        std::printf ("The band: no dynamics match: %s.\n", bandTake.whyNoDynamics().c_str());
        return 1;
    }

    const auto toneHalf = bandTake.render ({ true, 50.0f, false, 40.0f });
    const auto toneWhole = bandTake.render ({ true, 100.0f, false, 40.0f });
    const auto dynamicsSome = bandTake.render ({ false, 50.0f, true, 40.0f });
    const auto dynamicsWhole = bandTake.render ({ false, 50.0f, true, 100.0f });
    const auto bothAsOpened = bandTake.render ({ true, 50.0f, true, 40.0f });
    const auto bothWhole = bandTake.render ({ true, 100.0f, true, 100.0f });

    const auto tourFirst = clips.size();
    clips.push_back (plain ("1-my-mix-before.wav", bandTake.before()));
    clips.push_back (rendered ("2-tone-50.wav", toneHalf, false));
    clips.push_back (rendered ("3-tone-100.wav", toneWhole, false));
    clips.push_back (rendered ("4-dynamics-40.wav", dynamicsSome, true));
    clips.push_back (rendered ("5-dynamics-100.wav", dynamicsWhole, true));
    const auto tourSecond = clips.size();
    clips.push_back (rendered ("6-tone-50-dynamics-40.wav", bothAsOpened, true));
    clips.push_back (rendered ("7-tone-100-dynamics-100.wav", bothWhole, true));
    const auto tourThird = clips.size();
    clips.push_back (plain ("8-reference.wav", part (reference, reference.size() - bandTake.clipSamples, bandTake.clipSamples)));

    //==============================================================================
    // The held chord with drums: the dynamics alone.
    Take chordTake (chord, chordReferenceFile, clipSeconds);

    if (! chordTake.loaded || ! chordTake.toneMatched)
    {
        std::printf ("The held chord: MATCH was not made.\n");
        return 1;
    }

    if (! chordTake.dynamics.matched)
    {
        std::printf ("The held chord: no dynamics match: %s.\n", chordTake.whyNoDynamics().c_str());
        return 1;
    }

    const auto chordSome = chordTake.render ({ false, 50.0f, true, 40.0f });
    const auto chordWhole = chordTake.render ({ false, 50.0f, true, 100.0f });

    clips.push_back (plain ("chord-1-before.wav", chordTake.before()));
    clips.push_back (rendered ("chord-2-dynamics-40.wav", chordSome, true));
    clips.push_back (rendered ("chord-3-dynamics-100.wav", chordWhole, true));
    clips.push_back (plain ("chord-4-reference.wav", part (chordReference, chordReference.size() - chordTake.clipSamples, chordTake.clipSamples)));

    //==============================================================================
    // Six seconds of the band: the tone is matched, and the dynamics say what they are short of.
    Take shortTake (part (mine, 0, static_cast<int> (rate * 6.0)), referenceFile, 4.0);
    std::string shortReason;

    if (! shortTake.loaded || ! shortTake.toneMatched)
    {
        std::printf ("The short take: MATCH was not made.\n");
        return 1;
    }

    clips.push_back (plain ("short-1-before.wav", shortTake.before()));
    clips.push_back (rendered ("short-2-tone-50.wav", shortTake.render ({ true, 50.0f, false, 40.0f }), false));

    if (shortTake.dynamics.matched)
    {
        // Not what six seconds are expected to give; if they do, the clip is made like any other.
        clips.push_back (rendered ("short-3-tone-50-dynamics-40.wav", shortTake.render ({ true, 50.0f, true, 40.0f }), true));
    }
    else
    {
        shortReason = shortTake.whyNoDynamics();
    }

    //==============================================================================
    // What can be measured of it, before the clips are brought to one loudness.
    const auto referenceShape = measure::longTerm (reference, rate);
    const auto gapBefore = toneGapDb (measure::longTerm (clips[tourFirst].audio, rate), referenceShape);
    const auto gapHalf = toneGapDb (measure::longTerm (toneHalf.clip, rate), referenceShape);
    const auto gapWhole = toneGapDb (measure::longTerm (toneWhole.clip, rate), referenceShape);
    const auto gapBothWhole = toneGapDb (measure::longTerm (bothWhole.clip, rate), referenceShape);

    const auto referenceLevels = dynamic::bandLevels (reference, rate);
    const auto chordReferenceLevels = dynamic::bandLevels (chordReference, rate);

    // All at one loudness, the loudest that leaves every clip clear of full scale.
    auto level = -14.0;

    for (const auto& clip : clips)
        level = std::min (level, loudnessOf (clip.audio) + 20.0 * std::log10 (0.89 / peakOf (clip.audio)));

    for (auto& clip : clips)
    {
        signals::scale (clip.audio, std::pow (10.0, (level - loudnessOf (clip.audio)) / 20.0));
        fadeEnds (clip.audio);
    }

    // One file to play from end to end: before, after as a session opens, the reference.
    signals::Stereo gap;
    gap.left.assign (static_cast<size_t> (rate * 0.6), 0.0f);
    gap.right = gap.left;

    auto tour = clips[tourFirst].audio;
    tour.append (gap);
    tour.append (clips[tourSecond].audio);
    tour.append (gap);
    tour.append (clips[tourThird].audio);
    clips.insert (clips.begin(), plain ("before-after-reference.wav", tour));

    for (const auto& clip : clips)
    {
        const auto file = folder.getChildFile (juce::String (clip.name));
        const auto written = files::write (file, clip.audio, rate);
        ok = ok && written;
        std::printf ("%s  %.1f s  %s\n", written ? "wrote" : "FAILED", clip.audio.size() / rate, file.getFullPathName().toRawUTF8());
    }

    if (! shortReason.empty())
        std::printf ("no dynamics clip of the short take: %s.\n", shortReason.c_str());

    std::printf ("\nEvery clip at %.1f LUFS.\n", level);

    std::printf ("\nThe band. Distance from the reference's tonal balance (RMS over third-octave bands, 40 Hz to 16 kHz):\n");
    std::printf ("  my mix before                      %.2f dB\n", gapBefore);
    std::printf ("  tone, Amount 50                    %.2f dB\n", gapHalf);
    std::printf ("  tone, Amount 100                   %.2f dB\n", gapWhole);
    std::printf ("  tone 100 and dynamics 100          %.2f dB\n", gapBothWhole);

    std::printf ("\nThe band. Distance from the spread of the reference's levels, band by band, over the whole mix\n"
                 "(RMS of the difference from the 5th to the 95th hundredth of the levels, in dB):\n");
    std::printf ("  %-34s %7s %7s %7s %7s\n", "", "band 1", "band 2", "band 3", "band 4");
    printBands ("my mix before", spreadGap (mine, referenceLevels));
    printBands ("dynamics alone, Amount 40", spreadGap (dynamicsSome.whole, referenceLevels));
    printBands ("dynamics alone, Amount 100", spreadGap (dynamicsWhole.whole, referenceLevels));
    printBands ("tone 50 alone", spreadGap (toneHalf.whole, referenceLevels));
    printBands ("tone 50 and dynamics 40", spreadGap (bothAsOpened.whole, referenceLevels));
    printBands ("tone 100 alone", spreadGap (toneWhole.whole, referenceLevels));
    printBands ("tone 100 and dynamics 100", spreadGap (bothWhole.whole, referenceLevels));

    std::printf ("\nThe band. What MATCH found (band 1 is the kick's):\n");
    printSolution (bandTake, mineFile, referenceFile);

    std::printf ("\nThe held chord with drums. Distance from the spread of its reference's levels, band by band:\n");
    std::printf ("  %-34s %7s %7s %7s %7s\n", "", "band 1", "band 2", "band 3", "band 4");
    printBands ("my mix before", spreadGap (chord, chordReferenceLevels));
    printBands ("dynamics alone, Amount 40", spreadGap (chordSome.whole, chordReferenceLevels));
    printBands ("dynamics alone, Amount 100", spreadGap (chordWhole.whole, chordReferenceLevels));

    std::printf ("\nThe held chord with drums. What MATCH found:\n");
    printSolution (chordTake, chordFile, chordReferenceFile);

    std::printf ("\nThe gain each band was given within each clip, highest and lowest, in dB:\n");
    std::printf ("  %-34s %15s %15s %15s %15s\n", "", "band 1", "band 2", "band 3", "band 4");

    for (const auto& clip : clips)
        if (clip.hasGains)
            std::printf ("  %-34s %+7.2f %+7.2f %+7.2f %+7.2f %+7.2f %+7.2f %+7.2f %+7.2f\n", clip.name.c_str(),
                         static_cast<double> (clip.highest[0]), static_cast<double> (clip.lowest[0]),
                         static_cast<double> (clip.highest[1]), static_cast<double> (clip.lowest[1]),
                         static_cast<double> (clip.highest[2]), static_cast<double> (clip.lowest[2]),
                         static_cast<double> (clip.highest[3]), static_cast<double> (clip.lowest[3]));

    return ok ? 0 : 1;
}
