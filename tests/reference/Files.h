#pragma once

// Audio files for the tests, written into a folder of their own that is deleted afterwards.

#include "../dsp/Signals.h"

#include <juce_audio_formats/juce_audio_formats.h>

namespace files
{

struct TempFolder
{
    TempFolder()
        : folder (juce::File::getSpecialLocation (juce::File::tempDirectory)
                      .getChildFile ("ProRefTests-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64())))
    {
        folder.createDirectory();
    }

    ~TempFolder() { folder.deleteRecursively(); }

    juce::File file (const juce::String& name) const { return folder.getChildFile (name); }

    juce::File folder;
};

/** Writes a WAV (or, by the extension, FLAC) file of one or two channels, 24 bit. */
inline bool write (const juce::File& file, const signals::Stereo& s, double sampleRate, int channels = 2)
{
    file.deleteFile();

    std::unique_ptr<juce::AudioFormat> format;

    if (file.hasFileExtension ("flac"))
        format = std::make_unique<juce::FlacAudioFormat>();
    else
        format = std::make_unique<juce::WavAudioFormat>();

    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();

    if (stream == nullptr)
        return false;

    const auto options = juce::AudioFormatWriterOptions().withSampleRate (sampleRate).withNumChannels (channels).withBitsPerSample (24);
    auto writer = format->createWriterFor (stream, options);

    if (writer == nullptr)
        return false;

    juce::AudioBuffer<float> buffer (channels, s.size());
    buffer.copyFrom (0, 0, s.left.data(), s.size());

    if (channels > 1)
        buffer.copyFrom (1, 0, s.right.data(), s.size());

    for (int c = 2; c < channels; ++c)
        buffer.copyFrom (c, 0, s.left.data(), s.size());

    return writer->writeFromAudioSampleBuffer (buffer, 0, s.size());
}

} // namespace files
