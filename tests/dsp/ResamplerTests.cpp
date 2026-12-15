// The sample-rate converter for reference files: a tone comes out as the same tone, in time and at
// the same level; nothing above the new Nyquist frequency folds back; the top of the audio band
// survives.

#include "Signals.h"
#include "TestFramework.h"

#include "dsp/Fft.h"
#include "dsp/Resampler.h"

using namespace proref::dsp;

namespace
{
    std::vector<float> tone (double rate, double frequency, int count)
    {
        std::vector<float> x (static_cast<size_t> (count));

        for (int i = 0; i < count; ++i)
            x[static_cast<size_t> (i)] = static_cast<float> (std::sin (2.0 * signals::pi * frequency * i / rate));

        return x;
    }

    std::vector<float> convert (const std::vector<float>& in, double from, double to)
    {
        Resampler r;
        CHECK (r.prepare (from, to));
        std::vector<float> out (static_cast<size_t> (r.outputLength (static_cast<int> (in.size()))));
        CHECK (r.process (in.data(), static_cast<int> (in.size()), out.data(), static_cast<int> (out.size())));
        return out;
    }

    /** The RMS, in dB, of the difference from the ideal tone, away from the two ends. */
    double errorDb (const std::vector<float>& out, double rate, double frequency, double gain = 1.0)
    {
        const auto ideal = tone (rate, frequency, static_cast<int> (out.size()));
        const auto margin = 2000;
        double sum = 0.0;

        for (size_t i = margin; i + margin < out.size(); ++i)
        {
            const auto d = static_cast<double> (out[i]) - gain * static_cast<double> (ideal[i]);
            sum += d * d;
        }

        return 10.0 * std::log10 (sum / static_cast<double> (out.size() - 2 * margin) + 1.0e-30);
    }

    double rmsDb (const std::vector<float>& x)
    {
        const auto margin = 2000;
        double sum = 0.0;

        for (size_t i = margin; i + margin < x.size(); ++i)
            sum += static_cast<double> (x[i]) * x[i];

        return 10.0 * std::log10 (sum / static_cast<double> (x.size() - 2 * margin) + 1.0e-30);
    }
}

PROREF_TEST (resampledToneIsTheSameToneInTime)
{
    struct Case { double from, to, frequency; };

    const Case cases[] = {
        { 44100.0, 48000.0, 1000.0 },  { 44100.0, 48000.0, 15000.0 },
        { 48000.0, 44100.0, 1000.0 },  { 48000.0, 44100.0, 15000.0 },
        { 44100.0, 96000.0, 5000.0 },  { 96000.0, 48000.0, 10000.0 },
        { 44100.0, 192000.0, 440.0 },  { 192000.0, 44100.0, 12000.0 },
        { 22050.0, 48000.0, 3000.0 },  { 32000.0, 44100.0, 8000.0 },
    };

    for (const auto& c : cases)
    {
        const auto out = convert (tone (c.from, c.frequency, 30000), c.from, c.to);
        CHECK_NEAR (static_cast<double> (out.size()), 30000.0 * c.to / c.from, 1.0);
        CHECK_LESS (errorDb (out, c.to, c.frequency), -95.0);
    }
}

PROREF_TEST (resamplingARateThatIsNotAWholeNumberStillWorks)
{
    const auto out = convert (tone (44100.0, 1000.0, 30000), 44100.0, 47999.5);
    CHECK_LESS (errorDb (out, 47999.5, 1000.0), -80.0);
}

PROREF_TEST (resamplingDownLetsNothingFoldBack)
{
    // 30 kHz in a 96 kHz file is above what 44.1 or 48 kHz can hold: it must vanish, not alias.
    CHECK_LESS (rmsDb (convert (tone (96000.0, 30000.0, 60000), 96000.0, 44100.0)), -100.0);
    CHECK_LESS (rmsDb (convert (tone (96000.0, 26000.0, 60000), 96000.0, 48000.0)), -100.0);
    CHECK_LESS (rmsDb (convert (tone (192000.0, 60000.0, 60000), 192000.0, 48000.0)), -100.0);

    // And converting up leaves no image of the tone above the old Nyquist frequency: all that is
    // in the output is the tone itself.
    CHECK_LESS (errorDb (convert (tone (44100.0, 19000.0, 30000), 44100.0, 96000.0), 96000.0, 19000.0), -95.0);
}

PROREF_TEST (resamplingKeepsTheTopOfTheAudioBand)
{
    // Within a hundredth of a decibel to 19 kHz from a 44.1 kHz file, and DC exactly.
    for (const auto frequency : { 1000.0, 10000.0, 17000.0, 19000.0 })
        CHECK_NEAR (rmsDb (convert (tone (44100.0, frequency, 30000), 44100.0, 48000.0)), -3.0103, 0.01);

    std::vector<float> dc (20000, 0.5f);
    const auto out = convert (dc, 44100.0, 48000.0);
    CHECK_NEAR (out[out.size() / 2], 0.5, 1.0e-6);
}

PROREF_TEST (resamplerStopsWhenAsked)
{
    Resampler r;
    CHECK (r.prepare (44100.0, 48000.0));
    CHECK (! r.prepare (0.0, 48000.0));
    CHECK (r.prepare (44100.0, 48000.0));

    const auto in = tone (44100.0, 1000.0, 200000);
    std::vector<float> out (static_cast<size_t> (r.outputLength (static_cast<int> (in.size()))));
    CHECK (! r.process (in.data(), static_cast<int> (in.size()), out.data(), static_cast<int> (out.size()), [] { return true; }));
}

PROREF_TEST (fftAndItsInverse)
{
    for (const auto size : { 64, 4096, 8192, 32768 })
    {
        RealFft fft (size);
        std::vector<float> x (static_cast<size_t> (size)), re (static_cast<size_t> (size / 2 + 1)), im (re.size()), back (x.size()), power (re.size());

        // A cosine on bin 5 and a sine on bin 9: amplitude a gives a / 2 * size in the bin.
        for (int i = 0; i < size; ++i)
            x[static_cast<size_t> (i)] = static_cast<float> (0.5 * std::cos (2.0 * signals::pi * 5.0 * i / size) + 0.25 * std::sin (2.0 * signals::pi * 9.0 * i / size) + 0.125);

        fft.forward (x.data(), re.data(), im.data());
        CHECK_NEAR (re[0] / size, 0.125, 1.0e-5);
        CHECK_NEAR (re[5] / size, 0.25, 1.0e-5);
        CHECK_NEAR (im[5] / size, 0.0, 1.0e-5);
        CHECK_NEAR (re[9] / size, 0.0, 1.0e-5);
        CHECK_NEAR (std::abs (im[9]) / size, 0.125, 1.0e-5);
        CHECK_NEAR (re[7] / size, 0.0, 1.0e-5);

        fft.power (x.data(), power.data());
        CHECK_NEAR (std::sqrt (power[5]) / size, 0.25, 1.0e-5);

        fft.inverse (re.data(), im.data(), back.data());
        double worst = 0.0;

        for (int i = 0; i < size; ++i)
            worst = std::max (worst, static_cast<double> (std::abs (back[static_cast<size_t> (i)] - x[static_cast<size_t> (i)])));

        CHECK_LESS (worst, 1.0e-5);
    }

    // The Nyquist bin.
    RealFft fft (64);
    std::vector<float> x (64), re (33), im (33);

    for (int i = 0; i < 64; ++i)
        x[static_cast<size_t> (i)] = (i % 2 == 0) ? 1.0f : -1.0f;

    fft.forward (x.data(), re.data(), im.data());
    CHECK_NEAR (re[32], 64.0, 1.0e-4);
    CHECK_NEAR (re[16], 0.0, 1.0e-4);
}
