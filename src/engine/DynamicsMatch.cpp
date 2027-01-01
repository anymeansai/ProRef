#include "DynamicsMatch.h"

#include "dsp/Convolver.h"
#include "dsp/EqDesign.h"
#include "dsp/Packed.h"
#include "dsp/PhaseAlign.h"
#include "dsp/Spectrum.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

namespace proref::engine
{
namespace
{
    using Layout = dsp::DynamicsLayout;
    using Note = DynamicsView::Note;

    constexpr int numBands = dsp::BandLayout::numBands;

    // A match as it is saved. Per band: the curve, the two make-ups, the exponent, the two
    // anchors, the two shifts of the EQ, the two distances and whether the band is thin.
    constexpr int valuesPerBand = Layout::curvePoints + 2 * Layout::amountPoints + 1 + 2 + 2 + 2 + 1;
    constexpr size_t packedBytes = 2 * static_cast<size_t> (numBands) * static_cast<size_t> (valuesPerBand);
    constexpr double perDb = 100.0, perExponent = 1000.0;

    // Where each number can be, as the whole numbers that are saved: what the solver keeps to.
    constexpr int curveLow = -1200, curveHigh = 900;        // -12 to +9 dB
    constexpr int makeUpLimit = 1200;                       // 12 dB either way
    constexpr int anchorLow = -12000, anchorHigh = 2000;    // -120 to +20 dBFS
    constexpr int shiftLimit = 2400;                        // the EQ moves a band by 24 dB at the very most
    constexpr int distanceHigh = 6000;                      // 0 to 60 dB
    constexpr int unityExponent = 1000;

    // From one point of the curve to the next, half a decibel on: a slope of 0.20 to 1.55 dB out
    // for each dB in. (The solver keeps to 0.25 and 1.5; each point is then rounded to a
    // hundredth, which moves a slope by up to 0.04.)
    constexpr int stepLow = -40, stepHigh = 27;

    // And no point lies more than half a decibel above the lowest for each decibel it is over
    // it: what lies far under the band is never lifted.
    constexpr int liftPerPoint = 25, liftSlack = 1;

    int hundredths (float db) noexcept
    {
        return static_cast<int> (std::lround (static_cast<double> (db) * perDb));
    }

    /** How much louder the EQ makes each band, in hundredths of a decibel, for the bands of the
        linear-phase split and for the tree's: my spectrum of the match with the EQ's curve on it
        against the same without, each point weighed by how much of it the band lets through
        (and by its frequency: the grid's points lie evenly in octaves, not in hertz).
    */
    std::array<std::array<int, 2>, numBands> eqShiftOf (const ToneState& tone)
    {
        std::array<std::array<int, 2>, numBands> shift {};

        if (! tone.match.valid)
            return shift;

        std::array<std::array<double, 2>, numBands> with {}, without {};

        for (int i = 0; i < dsp::gridPoints; ++i)
        {
            const auto index = static_cast<size_t> (i);
            const auto hz = dsp::gridFrequency (i);
            const auto mine = static_cast<double> (tone.match.mine[index]);
            const auto gain = std::pow (10.0, static_cast<double> (tone.applied[index]) / 10.0);
            const std::array<std::array<double, numBands>, 2> through { dsp::BandLayout::firBands (hz), dsp::BandLayout::treeBands (hz) };

            for (size_t b = 0; b < shift.size(); ++b)
            {
                for (size_t m = 0; m < 2; ++m)
                {
                    const auto weight = hz * through[m][b] * through[m][b];
                    without[b][m] += mine * weight;
                    with[b][m] += mine * gain * weight;
                }
            }
        }

        for (size_t b = 0; b < shift.size(); ++b)
        {
            for (size_t m = 0; m < 2; ++m)
            {
                // (A band with nothing in it is not moved by anything.)
                const auto ratio = without[b][m] > 0.0 ? with[b][m] / without[b][m] : 1.0;

                if (std::isfinite (ratio) && ratio > 0.0)
                    shift[b][m] = std::clamp (static_cast<int> (std::lround (perDb * 10.0 * std::log10 (ratio))), -shiftLimit, shiftLimit);
            }
        }

        return shift;
    }

    /** Where each band stands now, in hundredths of a dBFS: where it stood when the match was
        solved, moved by as much as the EQ has moved the band since.
    */
    std::array<std::array<int, 2>, numBands> anchorsOf (const DynamicsData& data, const ToneState& tone)
    {
        const auto now = eqShiftOf (tone);
        std::array<std::array<int, 2>, numBands> anchors {};

        for (size_t b = 0; b < anchors.size(); ++b)
            for (size_t m = 0; m < 2; ++m)
                anchors[b][m] = std::clamp (hundredths (data.bands[b].program.anchorDb[m]) + now[b][m] - data.eqShift[b][m], anchorLow, anchorHigh);

        return anchors;
    }

    /** The side gains as the band engine takes them, [band][split], where the solver's answer has
        [split][band]. No stereo half at all where the answer is that nothing is to be done:
        the band engine would take one of all zeros for none anyway, and what the view says
        (StereoView::matched) is then what is played.
    */
    dsp::StereoProgram stereoProgramOf (const dsp::StereoSolution& solution)
    {
        dsp::StereoProgram program;

        if (! solution.valid || ! solution.atWork())
            return program;

        program.valid = true;

        for (size_t split = 0; split < solution.bands.size(); ++split)
            for (size_t band = 0; band < solution.bands[split].size(); ++band)
                program.sideDb[band][split] = solution.bands[split][band].sideDb;

        return program;
    }

    /** My mix on its way to the solver through the EQ of the press, if there is one: in place, and
        in step with itself again. What the EQ puts out first is from before my mix began, by as
        much as the EQ is late: that is left out, and finish() puts in as much silence after the
        end to bring out the rest. What the writers get is then my mix from its first sample to
        its last, and exactly as long: the EQ takes nothing off a capture that is only just long
        enough.
    */
    class ThroughTheEq
    {
    public:
        /** `kernelToUse` may be nullptr: no EQ. It has to outlive this. */
        ThroughTheEq (const dsp::ConvolverKernel* kernelToUse, std::initializer_list<dsp::SeriesWriter*> writersToFill)
            : kernel (kernelToUse), late (kernelToUse != nullptr ? kernelToUse->getLatency() : 0), toDiscard (late), writers (writersToFill)
        {
            if (kernel != nullptr)
            {
                convolver.prepare (kernel->getLength(), late);
                convolver.setKernel (kernel);
            }
        }

        void push (float* left, float* right, int numSamples)
        {
            if (kernel != nullptr)
                convolver.process (left, right, nullptr, nullptr, numSamples);

            const auto skip = std::min (numSamples, toDiscard);
            toDiscard -= skip;

            for (auto* writer : writers)
                writer->push (left + skip, right + skip, numSamples - skip);
        }

        /** After the last push. The two buffers hold `capacity` samples each, and are written over. */
        void finish (float* left, float* right, int capacity)
        {
            for (auto remaining = late; remaining > 0;)
            {
                const auto numSamples = std::min (capacity, remaining);
                std::fill_n (left, numSamples, 0.0f);
                std::fill_n (right, numSamples, 0.0f);
                push (left, right, numSamples);
                remaining -= numSamples;
            }

            for (auto* writer : writers)
                writer->finish();
        }

    private:
        const dsp::ConvolverKernel* kernel;
        dsp::Convolver convolver;
        const int late;
        int toDiscard;
        const std::vector<dsp::SeriesWriter*> writers;

        JUCE_DECLARE_NON_COPYABLE (ThroughTheEq)
    };

    /** Lets go of my mix when a job is over, whichever way it ends, unless that was done before. */
    struct HeldCapture
    {
        HeldCapture (CaptureBuffer& bufferToRelease, const CaptureBuffer::Hold& holdToRelease)
            : buffer (bufferToRelease), hold (holdToRelease)
        {
        }

        ~HeldCapture()  { release(); }

        void release()
        {
            if (! std::exchange (released, true))
                buffer.release (hold);
        }

        CaptureBuffer& buffer;
        const CaptureBuffer::Hold hold;
        bool released = false;

        JUCE_DECLARE_NON_COPYABLE (HeldCapture)
    };
}

//==============================================================================
float DynamicsMatch::phaseAsKept (float percent) noexcept
{
    // (Written so that a setting that is not a number is none.)
    return percent > 0.0f ? static_cast<float> (std::lround (10.0f * std::min (percent, 100.0f))) / 10.0f : 0.0f;
}

juce::String DynamicsMatch::phaseToText (float percent)
{
    return percent < 0.0f ? juce::String ("unknown") : juce::String (phaseAsKept (percent), 1);
}

float DynamicsMatch::phaseFromText (const juce::String& text)
{
    if (text.isEmpty() || ! text.containsOnly ("0123456789.") || ! text.containsAnyOf ("0123456789") || text.indexOfChar ('.') != text.lastIndexOfChar ('.'))
        return phaseNotKnown;

    const auto percent = text.getDoubleValue();
    return percent <= 100.0 ? phaseAsKept (static_cast<float> (percent)) : phaseNotKnown;
}

//==============================================================================
juce::String DynamicsMatch::pack (const DynamicsData& data)
{
    if (! data.valid)
        return {};

    dsp::PackedWriter writer (packedBytes / 2);

    for (size_t b = 0; b < data.bands.size(); ++b)
    {
        const auto& band = data.bands[b];
        const auto& program = band.program;

        for (const auto gain : program.curve)
            writer.add (gain, perDb);

        for (const auto& makeUp : program.makeUp)
            for (const auto gain : makeUp)
                writer.add (gain, perDb);

        writer.add (program.exponent, perExponent);
        writer.add (program.anchorDb[0], perDb);
        writer.add (program.anchorDb[1], perDb);
        writer.addWhole (data.eqShift[b][0]);
        writer.addWhole (data.eqShift[b][1]);
        writer.add (band.distanceBefore, perDb);
        writer.add (band.distanceAfter, perDb);
        writer.addWhole (band.thin ? 1 : 0);
    }

    return juce::MemoryBlock (writer.getBytes().data(), writer.getBytes().size()).toBase64Encoding();
}

DynamicsData DynamicsMatch::unpack (const juce::String& text)
{
    juce::MemoryBlock block;

    if (! block.fromBase64Encoding (text) || block.getSize() != packedBytes)
        return {};

    dsp::PackedReader reader (block.getData(), block.getSize());
    DynamicsData data;
    auto solved = 0;

    // What is read here goes to the audio thread as it is: every number has to be one that the
    // solver could have put there, or none of it is used.
    for (size_t b = 0; b < data.bands.size(); ++b)
    {
        auto& band = data.bands[b];
        auto& program = band.program;
        auto atUnity = true;
        auto before = 0;

        for (int i = 0; i < Layout::curvePoints; ++i)
        {
            const auto whole = reader.next();

            if (whole < curveLow || whole > curveHigh || whole > liftPerPoint * i + liftSlack)
                return {};

            if (i > 0 && (whole - before < stepLow || whole - before > stepHigh))
                return {};

            before = whole;
            atUnity = atUnity && whole == 0;
            program.curve[static_cast<size_t> (i)] = static_cast<float> (whole) / static_cast<float> (perDb);
        }

        for (auto& makeUp : program.makeUp)
        {
            for (size_t a = 0; a < makeUp.size(); ++a)
            {
                const auto whole = reader.next();

                // At an Amount of nothing the make-up is exactly nothing: only then is the
                // band exactly as it came.
                if (whole < -makeUpLimit || whole > makeUpLimit || (a == 0 && whole != 0))
                    return {};

                atUnity = atUnity && whole == 0;
                makeUp[a] = static_cast<float> (whole) / static_cast<float> (perDb);
            }
        }

        const auto exponent = reader.next();
        const auto lowest = static_cast<int> (std::lround (static_cast<double> (Layout::exponentMin (static_cast<int> (b))) * perExponent));
        const auto highest = static_cast<int> (std::lround (static_cast<double> (Layout::exponentMax (static_cast<int> (b))) * perExponent));

        if (exponent < lowest || exponent > highest)
            return {};

        atUnity = atUnity && exponent == unityExponent;
        program.exponent = static_cast<float> (exponent) / static_cast<float> (perExponent);

        for (auto& anchor : program.anchorDb)
        {
            const auto whole = reader.next();

            if (whole < anchorLow || whole > anchorHigh)
                return {};

            anchor = static_cast<float> (whole) / static_cast<float> (perDb);
        }

        for (auto& shift : data.eqShift[b])
        {
            shift = reader.next();

            if (shift < -shiftLimit || shift > shiftLimit)
                return {};
        }

        const auto distanceBefore = reader.next();
        const auto distanceAfter = reader.next();
        const auto thin = reader.next();

        if (distanceBefore < 0 || distanceBefore > distanceHigh || distanceAfter < 0 || distanceAfter > distanceHigh)
            return {};

        // A band there was too little of is left exactly as it is.
        if ((thin != 0 && thin != 1) || (thin == 1 && ! atUnity))
            return {};

        band.distanceBefore = static_cast<float> (distanceBefore) / static_cast<float> (perDb);
        band.distanceAfter = static_cast<float> (distanceAfter) / static_cast<float> (perDb);
        band.thin = thin == 1;
        solved += band.thin ? 0 : 1;
    }

    // With every band left as it is there is no match to speak of.
    data.valid = solved > 0;
    return data.valid ? data : DynamicsData {};
}

juce::String DynamicsMatch::packStereo (const dsp::StereoSolution& stereo)
{
    // What never was a stereo match is nothing: it does not come back as one of all zeros.
    if (! stereo.valid && stereo.note == dsp::StereoNote::none)
        return {};

    dsp::PackedWriter writer (static_cast<size_t> (dsp::packedStereoBytes) / 2);
    dsp::packStereo (stereo, writer);
    return juce::MemoryBlock (writer.getBytes().data(), writer.getBytes().size()).toBase64Encoding();
}

dsp::StereoSolution DynamicsMatch::unpackStereo (const juce::String& text)
{
    juce::MemoryBlock block;
    dsp::StereoSolution stereo;

    if (! block.fromBase64Encoding (text))
        return {};

    // (dsp::unpackStereo looks at every number: the gains read here go to the audio thread.)
    dsp::PackedReader reader (block.getData(), block.getSize());
    return dsp::unpackStereo (reader, stereo) ? stereo : dsp::StereoSolution {};
}

//==============================================================================
DynamicsMatch::DynamicsMatch (BandEngine& engineToFeed, CaptureBuffer& captureToRead,
                              std::function<ToneState()> toneReader,
                              std::function<ReferenceTake()> referenceReader,
                              std::function<void (const ReferenceTake&, const ReferenceMeasures&)> referenceKeeper)
    : juce::Thread ("ProRef dynamics"),
      engine (engineToFeed),
      capture (captureToRead),
      readTone (std::move (toneReader)),
      readReference (std::move (referenceReader)),
      keepReference (std::move (referenceKeeper))
{
}

DynamicsMatch::~DynamicsMatch()
{
    shutdown();
}

void DynamicsMatch::shutdown()
{
    Job dropped;

    {
        const juce::ScopedLock sl (dataLock);
        cancel (dropped);
    }

    if (dropped.active)
        capture.release (dropped.hold);

    // A solve that was running has been told to stop, and does within a few milliseconds.
    signalThreadShouldExit();
    notify();
    stopThread (20000);
}

void DynamicsMatch::prepare (double newSampleRate)
{
    Job dropped;
    auto gone = false;

    {
        const juce::ScopedLock sl (dataLock);

        // A press of MATCH that has still to be answered gets its answer here: my mix as it
        // was captured is gone, so there are no dynamics to be had for it, as when too little
        // of it had sounded. The EQ is that press's already: dynamics of another reference or
        // region do not stay beside it, to be played and saved as a pair that nobody pressed.
        const auto unanswered = view.solving;
        cancel (dropped);
        gone = unanswered && forget (Note::needsMyMix, askedHash, askedRegion);

        sampleRate = newSampleRate;
        ++dataSerial;       // the band engine has given up its program: it is made again
    }

    if (dropped.active)
        capture.release (dropped.hold);

    if (! isThreadRunning())
        startThread (juce::Thread::Priority::low);

    notify();

    if (gone && onDataChange != nullptr)
        onDataChange();
}

//==============================================================================
void DynamicsMatch::cancel (Job& dropped)
{
    // Whoever is at work on a job sees that the number has moved on, and lets go of it.
    ++cancelSerial;
    dropped = std::exchange (pending, Job {});
    parked = false;

    if (std::exchange (view.solving, false))
        ++view.revision;
}

bool DynamicsMatch::isCancelled (const Job& job) const noexcept
{
    return cancelSerial.load() != job.serial;
}

void DynamicsMatch::showData()
{
    view.matched = data.valid;
    view.bands = data.bands;
    view.referenceName = data.valid ? data.referenceName : juce::String();
    view.phasePercent = data.valid ? data.phasePercent : 0.0f;

    // The stereo match of the same press. "Matched" is said of what the band engine is given
    // (see stereoProgramOf): an answer of all zeros is no match to play, and its note and its
    // bands say why. Dynamics with no stereo match beside them (a session saved before there
    // was one, or a half that could not be read) have no answer at all: `solved` says which.
    view.stereo = {};

    if (data.valid)
    {
        view.stereo.matched = data.stereo.valid && data.stereo.atWork();
        view.stereo.solved = data.stereo.valid;
        view.stereo.note = data.stereo.note;
        view.stereo.bands = data.stereo.bands;
    }

    ++view.revision;
}

bool DynamicsMatch::forget (Note note, const juce::String& hash, reference::Region region)
{
    view.solving = false;
    view.note = note;

    if (note != Note::none)
        ++view.noteSerial;

    // The EQ has just been matched to this reference and region. Dynamics that were matched to
    // the same go on playing; any others belong to another match, and go.
    const auto gone = data.valid && ! (data.referenceHash == hash && reference::sameRegion (data.region, region));

    if (gone)
    {
        data = {};
        ++dataSerial;
    }

    showData();
    return gone;
}

void DynamicsMatch::startMatch (const juce::String& referenceName, const juce::String& referenceHash, reference::Region region, float phasePercent)
{
    // My mix is held still from this moment, and the EQ is the one of this moment: what is
    // solved is what was heard when MATCH was pressed, however long the solving takes.
    Job job;
    job.active = true;
    job.name = referenceName;
    job.hash = referenceHash;
    job.region = region;
    job.phase = phaseAsKept (phasePercent);
    job.tone = readTone();
    job.hold = capture.freeze();

    Job dropped;

    {
        const juce::ScopedLock sl (dataLock);
        cancel (dropped);
        job.serial = cancelSerial.load();
        askedHash = job.hash;
        askedRegion = job.region;
        pending = std::move (job);
        view.solving = true;
        view.note = Note::none;
        ++view.revision;
    }

    if (dropped.active)
        capture.release (dropped.hold);

    notify();
}

void DynamicsMatch::cannotMatch (Note note, const juce::String& referenceHash, reference::Region region)
{
    Job dropped;

    {
        const juce::ScopedLock sl (dataLock);
        cancel (dropped);
        forget (note, referenceHash, region);
    }

    if (dropped.active)
        capture.release (dropped.hold);

    notify();
}

void DynamicsMatch::clearMatch()
{
    setData ({});
}

void DynamicsMatch::setData (const DynamicsData& newData)
{
    Job dropped;

    {
        const juce::ScopedLock sl (dataLock);
        cancel (dropped);

        // A stereo match stands beside its dynamics or not at all: the window's "matched" and
        // CLEAR MATCH go by the dynamics, and one left alone would play with nothing to show
        // or clear it.
        jassert (newData.valid || ! (newData.stereo.valid || newData.stereo.note != dsp::StereoNote::none));
        data = newData.valid ? newData : DynamicsData {};
        ++dataSerial;
        view.note = Note::none;
        showData();
    }

    if (dropped.active)
        capture.release (dropped.hold);

    notify();
}

DynamicsData DynamicsMatch::getData() const
{
    const juce::ScopedLock sl (dataLock);
    return data;
}

DynamicsData DynamicsMatch::getDataForState() const
{
    const juce::ScopedLock sl (dataLock);

    // (The press may be waiting here or be in the solver's hands: the view knows of both.)
    if (view.solving && ! (data.referenceHash == askedHash && reference::sameRegion (data.region, askedRegion)))
        return {};

    return data;
}

DynamicsView DynamicsMatch::getView() const
{
    const juce::ScopedLock sl (dataLock);
    return view;
}

bool DynamicsMatch::waitForAnswer (int milliseconds)
{
    // Before the first prepare() the module's thread does not run, and nobody would answer:
    // the caller does what there is to do (at no sample rate that is not a solve).
    if (! isThreadRunning())
        update();

    const auto deadline = juce::Time::getMillisecondCounterHiRes() + static_cast<double> (milliseconds);

    for (;;)
    {
        {
            const juce::ScopedLock sl (dataLock);

            if (! view.solving)
                return true;

            // (Between two looks at its file the job is in the thread's hands for a moment:
            // then this looks once more, and finds it put back.)
            if (parked)
                return false;
        }

        if (juce::Time::getMillisecondCounterHiRes() >= deadline)
            return false;

        juce::Thread::sleep (2);
    }
}

//==============================================================================
void DynamicsMatch::update()
{
    // (As on the module's own thread: the same audio has to give the same answer on either.)
    const juce::ScopedNoDenormals noDenormals;

    ++waiting;
    const juce::ScopedLock sl (solveLock);
    --waiting;

    runJob();
    giveProgram();
}

bool DynamicsMatch::measureReference()
{
    const juce::ScopedNoDenormals noDenormals;

    ++waiting;
    const juce::ScopedLock sl (solveLock);
    --waiting;

    const auto take = readReference();

    if (take.dynamics.valid && take.stereo.valid)
        return true;

    // (Without the file in memory nothing can be measured: dynamics that were kept by a
    // session saved before there was a stereo match are known all the same.)
    if (take.audio == nullptr)
        return take.dynamics.valid;

    keepReference (take, measure (take, ! take.dynamics.valid, nullptr));
    return readReference().dynamics.valid;
}

void DynamicsMatch::run()
{
    // Numbers too small to matter are nothing, here as on the audio thread: a filter dying away
    // into them would otherwise take many times as long over each sample.
    const juce::ScopedNoDenormals noDenormals;

    while (! threadShouldExit())
    {
        {
            const juce::ScopedLock sl (solveLock);

            if (! runJob())
                measureAhead();

            giveProgram();
        }

        wait (15);
    }
}

//==============================================================================
ReferenceMeasures DynamicsMatch::measure (const ReferenceTake& take, bool withDynamics, const std::function<bool()>& shouldStop)
{
    // The region as it is in memory, with nothing done to it, in one pass through the bands of
    // both splits: how its levels move is read from the linear-phase bands, how wide it is from
    // both, since the two splits cut the bands a little differently.
    const auto& audio = *take.audio;
    const auto range = audio.samplesOf (take.region);
    const auto* left = audio.getChannel (0);
    const auto* right = audio.getChannel (1);
    const auto seconds = static_cast<double> (range.second - range.first) / audio.getSampleRate();

    auto fir = std::make_unique<dsp::SeriesWriter>();
    auto tree = std::make_unique<dsp::SeriesWriter>();
    fir->prepare (audio.getSampleRate(), seconds, dsp::SeriesWriter::Split::fir, dsp::StereoWanted::sums);
    tree->prepare (audio.getSampleRate(), seconds, dsp::SeriesWriter::Split::tree, dsp::StereoWanted::sums);

    for (int start = range.first; start < range.second; start += CaptureBuffer::maxRead)
    {
        if (shouldStop != nullptr && shouldStop())
            return {};

        const auto count = std::min (CaptureBuffer::maxRead, range.second - start);
        fir->push (left + start, right + start, count);
        tree->push (left + start, right + start, count);
    }

    fir->finish();
    tree->finish();

    // (dsp::measureReferenceStereo marks what it gives as valid: by that the callers tell a
    // pass that ran to its end from one that was stopped.)
    ReferenceMeasures measured;
    measured.hasDynamics = withDynamics;

    if (withDynamics)
        measured.dynamics = dsp::measureReference (fir->series);

    const auto firCells = dsp::countedCells (fir->series);
    const auto treeCells = dsp::countedCells (tree->series, fir->series);
    measured.stereo = dsp::measureReferenceStereo (dsp::measureStereo (fir->stereo, firCells, fir->series.cellRate),
                                                   dsp::measureStereo (tree->stereo, treeCells, tree->series.cellRate),
                                                   fir->stereo.input);
    return measured;
}

void DynamicsMatch::measureAhead()
{
    // A reference is measured once it has been left alone for a moment: while a region's handle
    // is being dragged, or one slot after another is tried, nothing is measured for nothing.
    const auto take = readReference();
    const auto same = take.slot == watchedSlot && take.hash == watchedHash && take.region == watchedRegion;

    watchedSlot = take.slot;
    watchedHash = take.hash;
    watchedRegion = take.region;

    // (A slot of a session saved before there was a stereo match has its dynamics and no
    // width: the width is measured then, and the dynamics stay as they are kept.)
    if (take.audio == nullptr || (take.dynamics.valid && take.stereo.valid))
    {
        watchedPolls = 0;
        return;
    }

    watchedPolls = same ? std::min (watchedPolls + 1, settledPolls) : 1;

    if (watchedPolls < settledPolls)
        return;

    // It makes way for anything else: a press of MATCH, a caller that waits for this thread, a
    // reference that is no longer the one being measured. It starts again at the next poll if
    // the reference is still there.
    const auto serial = cancelSerial.load();

    const auto measured = measure (take, ! take.dynamics.valid, [this, &take, serial]
    {
        if (threadShouldExit() || waiting.load() > 0 || cancelSerial.load() != serial)
            return true;

        {
            const juce::ScopedLock sl (dataLock);

            if (pending.active)
                return true;
        }

        const auto now = readReference();
        return now.slot != take.slot || now.hash != take.hash || now.region != take.region || now.audio != take.audio;
    });

    if (measured.stereo.valid)
        keepReference (take, measured);
}

//==============================================================================
bool DynamicsMatch::readMine (const Job& job, double rate, dsp::SeriesWriter& fir, dsp::SeriesWriter& tree)
{
    const auto count = job.hold.count;
    const auto seconds = static_cast<double> (count) / rate;

    // (With each band's sums of mid and side, and the cross sums between the bands: what the
    // stereo match of the same press is solved from.)
    fir.prepare (rate, seconds, dsp::SeriesWriter::Split::fir, dsp::StereoWanted::sumsAndCross);
    tree.prepare (rate, seconds, dsp::SeriesWriter::Split::tree, dsp::StereoWanted::sumsAndCross);

    // The bands come after the EQ: they are given my mix as the EQ of the press makes it. The
    // linear-phase EQ, whichever latency mode plays: the two are the same in level, and this
    // one can be put back in step with my mix exactly.
    std::unique_ptr<dsp::ConvolverKernel> kernel;

    if (job.tone.match.valid && job.tone.settings.on)
    {
        dsp::EqDesigner designer (rate);
        std::vector<float> taps;
        dsp::GridCurve response {};

        if (makeToneTaps (job.tone.match, job.tone.settings, dsp::EqPhase::linear, designer, taps, response))
        {
            dsp::ConvolverKernel::Builder builder;
            kernel = builder.build (taps.data(), designer.getLength(), designer.getLatency (dsp::EqPhase::linear));
        }
    }

    using Chunk = std::array<std::vector<float>, 2>;
    const auto empty = std::vector<float> (static_cast<size_t> (CaptureBuffer::maxRead), 0.0f);
    Chunk chunk { empty, empty };

    // My mix from the sample at `from` to the one before `to`, a chunk at a time. False if it
    // cannot be read any more, or need not be.
    const auto read = [&] (std::int64_t from, std::int64_t to, const auto& take)
    {
        for (auto offset = from; offset < to;)
        {
            const auto numSamples = static_cast<int> (std::min (static_cast<std::int64_t> (CaptureBuffer::maxRead), to - offset));

            if (isCancelled (job) || ! capture.read (job.hold, offset, chunk[0].data(), chunk[1].data(), numSamples))
                return false;

            take (numSamples);
            offset += numSamples;
        }

        return true;
    };

    // Phase off: both splits' bands get the same.
    if (job.phase <= 0.0f)
    {
        ThroughTheEq both (kernel.get(), { &fir, &tree });

        if (! read (0, count, [&] (int numSamples) { both.push (chunk[0].data(), chunk[1].data(), numSamples); }))
            return false;

        both.finish (chunk[0].data(), chunk[1].data(), CaptureBuffer::maxRead);
        return true;
    }

    // Phase on: in Mastering the bands stand behind the phase repair, and get my mix as a repair
    // of the solver's own puts it out, at the setting of the press. First it hears the start of
    // my mix without anybody listening (see phaseLeadIn), and goes on from there.
    dsp::PhaseAlign repair;
    repair.prepare (rate, CaptureBuffer::maxRead);
    repair.setOn (true);
    repair.setAmount (0.01f * job.phase);

    if (! read (0, std::min (count, static_cast<std::int64_t> (std::llround (phaseLeadIn * rate))),
                [&] (int numSamples) { repair.process (chunk[0].data(), chunk[1].data(), numSamples); }))
        return false;

    ThroughTheEq mastering (kernel.get(), { &fir }), lowLatency (kernel.get(), { &tree });
    Chunk repaired { empty, empty };

    // (What it puts out first is still the end of what nobody listened to, by as much as it is
    // late: that is left out here, before the EQ, and brought out of it at the other end.)
    auto toDiscard = repair.latency();

    const auto throughTheRepair = [&] (int numSamples)
    {
        repair.process (repaired[0].data(), repaired[1].data(), numSamples);
        const auto skip = std::min (numSamples, toDiscard);
        toDiscard -= skip;
        mastering.push (repaired[0].data() + skip, repaired[1].data() + skip, numSamples - skip);
    };

    if (! read (0, count, [&] (int numSamples)
        {
            for (size_t c = 0; c < repaired.size(); ++c)
                std::copy_n (chunk[c].data(), numSamples, repaired[c].data());

            throughTheRepair (numSamples);
            lowLatency.push (chunk[0].data(), chunk[1].data(), numSamples);
        }))
        return false;

    for (auto remaining = repair.latency(); remaining > 0;)
    {
        const auto numSamples = std::min (CaptureBuffer::maxRead, remaining);

        for (auto& channel : repaired)
            std::fill_n (channel.data(), numSamples, 0.0f);

        throughTheRepair (numSamples);
        remaining -= numSamples;
    }

    mastering.finish (repaired[0].data(), repaired[1].data(), CaptureBuffer::maxRead);
    lowLatency.finish (chunk[0].data(), chunk[1].data(), CaptureBuffer::maxRead);
    return true;
}

bool DynamicsMatch::runJob()
{
    Job job;
    auto rate = 0.0;

    {
        const juce::ScopedLock sl (dataLock);

        if (! pending.active)
            return false;

        job = std::exchange (pending, Job {});
        parked = false;
        rate = sampleRate;
    }

    // From here the job is in these hands alone, and so is my mix that it holds still.
    HeldCapture held (capture, job.hold);
    const auto stop = [this, &job] { return isCancelled (job); };

    // The reference as it is now. If it is no longer the one MATCH was pressed for (another
    // slot, another file, another region), what would be solved belongs to nothing.
    const auto take = readReference();

    if (isCancelled (job))
    {
        abandon (job);
        return true;
    }

    if (take.hash != job.hash || ! reference::sameRegion (take.region, job.region))
    {
        fail (job, Note::none);
        return true;
    }

    // How its levels move and how wide it is: as measured before, or measured now in one pass,
    // or not to be had.
    auto reference = take.dynamics;
    auto referenceStereo = take.stereo;
    auto stereoNeedsTheFile = false;

    if (! reference.valid || ! referenceStereo.valid)
    {
        if (take.audio != nullptr)
        {
            // (Dynamics that are kept stay as they are kept: the width alone is measured.)
            const auto measured = measure (take, ! reference.valid, stop);

            if (! measured.stereo.valid)
            {
                abandon (job);
                return true;
            }

            keepReference (take, measured);
            referenceStereo = measured.stereo;

            if (measured.hasDynamics)
                reference = measured.dynamics;
        }
        else if (take.loading)
        {
            // Its file is still being read. The job waits for that, with my mix held: it is
            // tried again at the thread's next poll. (A caller of update() does not wait.) So
            // does a job that lacks the width alone: both halves then come together.
            auto waits = false;

            {
                const juce::ScopedLock sl (dataLock);

                if (! isCancelled (job) && ! pending.active)
                {
                    pending = job;
                    parked = true;      // whoever waits for the answer is told not to
                    waits = true;
                }
            }

            if (waits)
                held.released = true;       // the hold goes on with the job
            else
                abandon (job);

            return true;
        }
        else if (! reference.valid)
        {
            fail (job, Note::needsReferenceAudio);
            return true;
        }
        else
        {
            // The file is gone, and how wide it is has not been measured (a session saved before
            // there was a stereo match): the dynamics are matched, and the stereo match says
            // what it lacks.
            stereoNeedsTheFile = true;
        }
    }

    // My mix as it was captured, as the two splits' bands hear it after the EQ.
    auto fir = std::make_unique<dsp::SeriesWriter>();
    auto tree = std::make_unique<dsp::SeriesWriter>();

    // If it cannot be read, it was let go by a host preparing again, and whoever did that is
    // on the way to cancel the job. The press is answered here already, as prepare() answers
    // it: no dynamics for want of my mix, and none of another reference left beside its EQ.
    if (rate <= 0.0 || ! readMine (job, rate, *fir, *tree))
    {
        fail (job, Note::needsMyMix);
        return true;
    }

    // It has been read: the capture goes on while the solving is done.
    held.release();

    const auto solution = dsp::solveDynamics (fir->series, tree->series, reference, stop);

    if (isCancelled (job))
    {
        abandon (job);
        return true;
    }

    if (! solution.valid)
    {
        fail (job, solution.mineThin ? Note::needsMyMix : Note::needsLongerReference);
        return true;
    }

    // The stereo match, from the same reading of my mix: how wide each band is over the
    // stretches that count for the dynamics, and the side gains with which what comes out
    // reads as the reference does.
    dsp::StereoSolution stereo;

    if (stereoNeedsTheFile)
    {
        stereo.note = dsp::StereoNote::needsTheFile;
    }
    else
    {
        const auto firCells = dsp::countedCells (fir->series);
        const auto treeCells = dsp::countedCells (tree->series, fir->series);
        stereo = dsp::solveStereo (dsp::measureStereo (fir->stereo, firCells, fir->series.cellRate),
                                   dsp::measureStereo (tree->stereo, treeCells, tree->series.cellRate),
                                   referenceStereo);
    }

    DynamicsData solved;
    solved.valid = true;
    solved.eqShift = eqShiftOf (job.tone);
    solved.mineSeconds = static_cast<double> (job.hold.count) / rate;
    solved.referenceName = job.name;
    solved.referenceHash = job.hash;
    solved.region = job.region;
    solved.phasePercent = job.phase;

    for (size_t b = 0; b < solved.bands.size(); ++b)
        solved.bands[b] = solution.bands[b];

    // What is kept is the match as a session saves it and loads it again: the very same numbers,
    // down to the sign of a zero, and without the seconds, which are not saved. What plays now
    // is then what plays when the session comes back. (The solver keeps to what can be saved.
    // Were one of its numbers ever outside that, the match would play today and be missing
    // from the session tomorrow: that is a fault to hear of here, not there.)
    if (const auto asSaved = unpack (pack (solved)); asSaved.valid)
    {
        solved.bands = asSaved.bands;
    }
    else
    {
        jassertfalse;

        for (auto& band : solved.bands)
            band.seconds = 0.0f;
    }

    // The same for the stereo match. An answer that a session could not hold is not kept at
    // all: none is shown, none is played and none is saved.
    solved.stereo = unpackStereo (packStereo (stereo));
    jassert (solved.stereo.valid == stereo.valid && solved.stereo.note == stereo.note);

    // Both halves are kept at once, or neither: a press that was cancelled leaves nothing.
    {
        const juce::ScopedLock sl (dataLock);

        if (isCancelled (job))
            return true;

        data = solved;
        ++dataSerial;
        view.solving = false;
        view.note = Note::none;
        showData();
    }

    if (onDataChange != nullptr)
        onDataChange();

    return true;
}

void DynamicsMatch::fail (const Job& job, Note note)
{
    auto gone = false;

    {
        const juce::ScopedLock sl (dataLock);

        // (A job that was cancelled meanwhile has nothing to say any more.)
        if (! isCancelled (job))
            gone = forget (note, job.hash, job.region);
    }

    if (gone && onDataChange != nullptr)
        onDataChange();
}

void DynamicsMatch::abandon (const Job& job)
{
    const juce::ScopedLock sl (dataLock);

    // Whoever cancelled it has seen to the view. If nobody did, it only stops.
    if (! isCancelled (job) && std::exchange (view.solving, false))
        ++view.revision;
}

//==============================================================================
void DynamicsMatch::giveProgram()
{
    DynamicsData copy;
    auto serial = 0;

    {
        const juce::ScopedLock sl (dataLock);

        // Before the first prepare() there is no band engine to speak of: prepare() asks for
        // the program itself.
        if (sampleRate <= 0.0)
            return;

        // (Nothing to play, and the band engine knows: the common case costs nothing.)
        if (! data.valid && given.anything && ! given.valid && given.dataSerial == dataSerial)
            return;

        copy = data;
        serial = dataSerial;
    }

    if (! copy.valid)
    {
        engine.give (nullptr);
        given = {};
        given.anything = true;
        given.dataSerial = serial;
        return;
    }

    // Where each band stands depends on the EQ as it is now.
    const auto tone = readTone();
    const auto sameMatch = given.anything && given.valid && given.dataSerial == serial;

    if (sameMatch && given.toneRevision == tone.revision)
        return;

    // Another EQ. The program is given again only if that makes it another program: a small
    // move of the EQ does not reach a hundredth of a decibel in any band, and a program that
    // is the same is not worth a swap.
    const auto anchors = anchorsOf (copy, tone);
    given.toneRevision = tone.revision;

    if (sameMatch && given.anchors == anchors)
        return;

    // One program with both halves of the press, from the one read of the match above: they
    // arrive together and take over together.
    auto program = std::make_unique<dsp::EngineProgram>();
    program->dynamics.valid = true;

    for (size_t b = 0; b < program->dynamics.bands.size(); ++b)
    {
        program->dynamics.bands[b] = copy.bands[b].program;

        for (size_t m = 0; m < 2; ++m)
            program->dynamics.bands[b].anchorDb[m] = static_cast<float> (anchors[b][m]) / static_cast<float> (perDb);
    }

    program->stereo = stereoProgramOf (copy.stereo);
    engine.give (std::move (program));
    given.anything = true;
    given.valid = true;
    given.dataSerial = serial;
    given.anchors = anchors;
}

} // namespace proref::engine
