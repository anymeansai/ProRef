#include "ReferenceLoader.h"

#include "dsp/Resampler.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_cryptography/juce_cryptography.h>

namespace proref::reference
{
namespace
{
    juce::AudioFormatManager& formats()
    {
        // WAV, AIFF, FLAC and Ogg Vorbis everywhere; MP3 and AAC through the system's own decoders
        // on macOS and Windows. Only ever used under the lock below.
        static juce::AudioFormatManager manager;
        static bool registered = false;

        if (! registered)
        {
            manager.registerBasicFormats();
            registered = true;
        }

        return manager;
    }

    juce::CriticalSection& formatsLock()
    {
        static juce::CriticalSection lock;
        return lock;
    }
}

juce::String referenceFilePatterns()
{
    const juce::ScopedLock sl (formatsLock());
    return formats().getWildcardForAllFormats();
}

bool looksLikeAudioFile (const juce::File& file)
{
    const juce::ScopedLock sl (formatsLock());
    return formats().findFormatForFileExtension (file.getFileExtension()) != nullptr;
}

LoadResult loadReference (const juce::File& file, double sessionRate, const std::function<bool()>& shouldStop)
{
    LoadResult result;
    const auto stop = [&shouldStop] { return shouldStop != nullptr && shouldStop(); };
    const auto stopped = [&result] { result.stopped = true; result.audio = nullptr; return result; };

    if (! file.existsAsFile())
    {
        result.error = "The file is missing.";
        return result;
    }

    std::unique_ptr<juce::AudioFormatReader> reader;

    {
        const juce::ScopedLock sl (formatsLock());
        reader.reset (formats().createReaderFor (file));
    }

    if (reader == nullptr)
    {
        result.error = "This file cannot be read as audio.";
        return result;
    }

    if (reader->numChannels < 1 || reader->numChannels > 2)
    {
        result.error = "Only mono and stereo files can be used.";
        return result;
    }

    if (reader->lengthInSamples <= 0 || ! (reader->sampleRate > 0.0))
    {
        result.error = "This file has no audio in it.";
        return result;
    }

    if (static_cast<double> (reader->lengthInSamples) / reader->sampleRate > maximumReferenceSeconds)
    {
        result.error = "This file is longer than 20 minutes.";
        return result;
    }

    // Decode, a chunk at a time so that a stop is noticed.
    const auto fileLength = static_cast<int> (reader->lengthInSamples);
    juce::AudioBuffer<float> decoded (2, fileLength);
    decoded.clear();

    for (int start = 0; start < fileLength;)
    {
        if (stop())
            return stopped();

        const auto count = std::min (1 << 16, fileLength - start);

        if (! reader->read (&decoded, start, count, start, true, true))
        {
            result.error = "This file could not be read to its end.";
            return result;
        }

        start += count;
    }

    if (reader->numChannels == 1)
        decoded.copyFrom (1, 0, decoded, 0, 0, fileLength);

    const auto fileRate = reader->sampleRate;
    reader.reset();

    // Anything that is not a number would poison every measurement: such samples become silence.
    for (int c = 0; c < 2; ++c)
    {
        auto* samples = decoded.getWritePointer (c);

        for (int i = 0; i < fileLength; ++i)
            if (! std::isfinite (samples[i]))
                samples[i] = 0.0f;
    }

    // To the session's rate.
    juce::AudioBuffer<float> audio;

    if (std::abs (fileRate - sessionRate) < 1.0e-6)
    {
        audio = std::move (decoded);
    }
    else
    {
        dsp::Resampler resampler;

        if (! resampler.prepare (fileRate, sessionRate))
        {
            result.error = "This file's sample rate cannot be converted.";
            return result;
        }

        const auto length = resampler.outputLength (fileLength);
        audio.setSize (2, length);

        for (int c = 0; c < 2; ++c)
            if (! resampler.process (decoded.getReadPointer (c), fileLength, audio.getWritePointer (c), length, shouldStop))
                return stopped();
    }

    if (audio.getNumSamples() < 2)
    {
        result.error = "This file has no audio in it.";
        return result;
    }

    result.audio = ReferenceAudio::create (std::move (audio), sessionRate, shouldStop);

    if (result.audio == nullptr)
        return stopped();

    // The hash of the file's bytes: what says, later, whether the file at this path is still the same one.
    {
        juce::FileInputStream stream (file);

        if (stream.openedOk())
            result.hash = juce::SHA256 (stream).toHexString();
    }

    return result;
}

} // namespace proref::reference
