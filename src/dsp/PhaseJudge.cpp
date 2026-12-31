#include "PhaseJudge.h"

#include <algorithm>
#include <cmath>

namespace proref::dsp
{
namespace
{
    // Every value is this project's own, measured on 2215 cases of sound music, wide music, faults
    // and turning angles: with most of them stands what goes wrong without it, or with another.
    // A frame here is a hop, 10.7 ms at 48 kHz.

    // When a range is heard: not 30 dB under the loudest range of the frame, and not 25 dB under
    // its own loudest frame, which falls by 6 dB a second. All of the music that far under is
    // silence: with silence at 50 dB, sound music that follows upside-down music, 36 to 55 dB
    // quieter, is upside down for up to 5.8 s; with this for 1.15 s.
    constexpr double leastInMix = 1.0e-3;
    constexpr double leastOfOwn = 0.00316227766;
    constexpr double levelFallDb = 6.0;

    // A frame weaker by 2.5 dB than the one 11 before it is a tail, in which the channels share
    // little: no vote. With one, songs with their side 10 dB up are turned now and then.
    constexpr int decayFrames = 11;
    constexpr double decay = 0.56234133;

    // How long the averages and the votes last. The whole's votes are fewer, to be found out sooner.
    constexpr double recentSeconds = 0.2;
    constexpr double slowSeconds = 1.0;
    constexpr double rangeVoteSeconds = 4.0;
    constexpr double wholeVoteSeconds = 3.0;

    // Votes before anything is taken on them: 1.6 s (at half a second 15 sound pieces are turned
    // by chance), and before a range can be proven sound.
    constexpr int enoughVotes = 150;
    constexpr int votesForSay = 20;

    // A range is taken where its usual share, which 70 % of its votes lie over (60 % of the
    // whole's), is this much over what counts as a fault. It is let go when its recent share is
    // under this part of the usual: at 0.65 twelve of 168 faulty bands come and go with what
    // passes through them.
    constexpr float rangePart = 0.3f, wholePart = 0.4f;
    constexpr double margin = 0.07;
    constexpr double keptPart = 0.5;
    constexpr double retakenPart = 0.75;

    // Half a second before a range that was let go is taken again. With all the votes to be cast
    // anew, four of 56 repairs are too poor.
    constexpr int votesAfter = 47;

    // The whole is let go under this recent share: neutral. At 0.35 ten more whole faults waver, at
    // 0.2 four more slow turns of the angle cost the mono sum over 0.5 dB.
    constexpr double wholeLetGo = 0.25;

    // A range whose share is this over a second is proven sound, and the whole is not at fault.
    constexpr double sound = -0.5;

    // What lies a quarter turn across may be this part of the share: at most 27 degrees off when
    // a range is taken, 37 when it is let go. With 27 for both, an orchestra whose angle lies near
    // there changes a fifth more often.
    constexpr double standing = 0.5, stillStanding = 0.75;

    // More ranges than this at fault over a sound one: the mix is wide. Without it 21 of 119 wide
    // mixes waver.
    constexpr int widthRanges = 3;

    // At the start of the music the whole is taken sooner, from a quarter of a second, if it is
    // plainly at fault and its angle stands still: under 12 degrees in 8 frames, a third of a turn
    // a second. Without the last, two tones half a hertz apart are taken for a fault.
    constexpr int quickFrom = 24, quickTo = 100;
    constexpr int quickVotes = 10;
    constexpr double quickMargin = 0.1, quickMarginCertain = 0.05, certain = 0.9;
    constexpr int angleFrames = 8;
    constexpr double angleLimit = 0.21255656;       // the tangent of 12 degrees

    // A hit: a fifth of the frame's energy was not there four frames ago, that part is sound, and
    // the frame is less at fault than half; or the frame is as sound as proven sound, new energy or
    // not. Measured without the second: a mix that goes on without its fault, 20 dB quieter, is 4 dB
    // off its level in the first half second, with it 0.7 dB. A hit lasts 16 frames.
    constexpr int riseFrames = 4;
    constexpr double newPart = 0.2;
    constexpr double newSound = -0.3;
    constexpr double settledShare = 0.5;
    constexpr int hitFrames = 16;

    // Hits in the last four seconds before a range stands down: three and a half a second. At that
    // rate a hit is on for more than half of the time; the busiest repair measured has 2.1.
    constexpr double hitSeconds = 4.0;
    constexpr double mostHits = 14.0;

    // Standing down, a range or the whole: four seconds at the second change of mind, twice as long
    // at each one more, up to 64; forgotten when a turn has been held for ten.
    constexpr int waitSeconds = 4;
    constexpr int mostDoublings = 4;
    constexpr int calmSeconds = 10;

    inline double shareOf (double power, double real) noexcept      { return power > 0.0 ? -2.0 * real / power : 0.0; }

    inline float smoothStep (double x) noexcept
    {
        const auto y = static_cast<float> (std::min (1.0, std::max (0.0, x)));
        return y * y * (3.0f - 2.0f * y);
    }

    inline double kept (double seconds, double hopsPerSecond) noexcept      { return std::exp (-1.0 / (seconds * hopsPerSecond)); }
}

//==============================================================================
void PhaseJudge::prepare (double hopsPerSecond) noexcept
{
    hopsInSecond = static_cast<int> (hopsPerSecond);
    levelKept = std::pow (10.0, -levelFallDb / 10.0 / hopsPerSecond);
    recentBlend = 1.0 - kept (recentSeconds, hopsPerSecond);
    secondBlend = 1.0 - kept (slowSeconds, hopsPerSecond);
    rangeVotesKept = static_cast<float> (kept (rangeVoteSeconds, hopsPerSecond));
    wholeVotesKept = static_cast<float> (kept (wholeVoteSeconds, hopsPerSecond));
    hitsKept = kept (hitSeconds, hopsPerSecond);
    reset();
}

void PhaseJudge::reset() noexcept
{
    ranges.fill (Range());
    all = Range();
    wholeOn = false;
    still = turning = 0.0;
    position = silent = 0;
    levels.fill (0.0);
}

double PhaseJudge::side (int range) const noexcept
{
    const auto own = at (range).side;
    return std::abs (own) >= 0.3 ? own : all.side;
}

// What was proven is proven no more. How often it has changed stays.
void PhaseJudge::forget (Range& r) noexcept
{
    r.votes.fill (0.0f);
    r.weight = 0.0f;
    r.counted = r.age = r.hit = r.held = 0;
    r.hits = 0.0;
    r.on = false;
}

// The share that `part` of the votes lie under.
double PhaseJudge::usually (const Range& r, float part) noexcept
{
    const auto wanted = part * r.weight;
    float sum = 0.0f;

    for (int i = 0; i < numCells; ++i)
    {
        sum += r.votes[static_cast<size_t> (i)];

        if (sum >= wanted)
            return (static_cast<double> (i) + 0.5) * 2.0 / numCells - 1.0;
    }

    return 1.0;
}

//==============================================================================
void PhaseJudge::hop (const std::array<PhaseReading, numRanges>& frame, float amount) noexcept
{
    PhaseReading sum;
    double loudest = 0.0;

    for (const auto& f : frame)
    {
        sum.power += f.power;
        sum.real += f.real;
        sum.imaginary += f.imaginary;
        loudest = std::max (loudest, f.power);
    }

    // After a second of silence nothing is proven any more: what follows starts as from a reset. So
    // does music that is suddenly 25 dB over all that was heard: in the pauses of a recording there
    // is its noise, and after a longer one the next phrase would come too late for the quick start.
    if (all.age >= quickTo / 2 && leastOfOwn * sum.power >= levels[static_cast<size_t> (position)])
        reset();

    all.level = std::max (sum.power, all.level * levelKept);
    const auto live = sum.power > 0.0 && sum.power >= leastOfOwn * all.level;
    silent = live ? 0 : silent + 1;

    if (silent >= hopsInSecond)
    {
        reset();
        return;
    }

    const auto before = static_cast<size_t> ((position + numBack - decayFrames) % numBack);
    levels[static_cast<size_t> (position)] = all.level;

    findHits (frame);
    watchAngle (frame, loudest);

    double top = 0.0, shares = 0.0;
    int heard = 0;

    for (size_t b = 0; b < numRanges; ++b)
    {
        auto& r = ranges[b];
        const auto power = frame[b].power;
        r.level = std::max (power, r.level * levelKept);
        top = std::max (top, r.level);

        const auto counts = live && power >= leastInMix * loudest && power >= leastOfOwn * r.level && power >= decay * r.power[before];
        const auto share = shareOf (power, frame[b].real);

        if (counts)
        {
            shares += share;
            ++heard;
        }

        hear (r, frame[b], share, live, counts, rangeVotesKept);
    }

    // The whole's share is its energy's or the ranges' own on average, whichever is higher: one
    // loud wide part does not speak for nine ranges, nor nine quiet ones for the sound.
    hear (all, sum, std::max (shareOf (sum.power, sum.real), heard > 0 ? shares / heard : -1.0),
          live, live && sum.power >= decay * all.power[before], wholeVotesKept);

    position = (position + 1) % numBack;

    if (amount <= 0.0f)
    {
        wholeOn = false;

        for (auto& r : ranges)
        {
            r.on = false;
            r.gate = 1.0f;
        }

        return;
    }

    const auto onAt = 1.0 - 0.5 * static_cast<double> (amount);
    decideWhole (onAt, top);

    // Width is no fault: where more than three ranges lean over a sound low end, the mix is wide.
    int leaning = 0;
    size_t lowestSound = numRanges;

    for (size_t b = 0; b < numRanges; ++b)
        if (hasSay (ranges[b], top) && ranges[b].counted >= votesForSay)
        {
            const auto middle = usually (ranges[b], 0.5f);

            if (middle >= 0.5 * onAt)
                ++leaning;
            else if (middle <= -0.5 * onAt)
                lowestSound = std::min (lowestSound, b);
        }

    for (size_t b = 0; b < numRanges; ++b)
        decideRange (ranges[b], onAt, top, leaning > widthRanges && lowestSound < b);
}

// A hit is energy that was not there four frames ago, sound itself, over something at fault; or a
// frame that is plainly sound, as when the fault has stopped. The turned ranges that lie side by
// side are one fault: what hits one of them hits them all.
void PhaseJudge::findHits (const std::array<PhaseReading, numRanges>& frame) noexcept
{
    const auto before = static_cast<size_t> ((position + numBack - riseFrames) % numBack);

    for (size_t first = 0; first < numRanges;)
    {
        size_t end = first;
        double power = 0.0, real = 0.0;
        bool struckNow = false;

        for (; end < numRanges && (ranges[end].on || ranges[end].leaning); ++end)
        {
            const auto& r = ranges[end];
            const auto& f = frame[end];
            const auto more = f.power - r.power[before];
            power += f.power;
            real += f.real;
            const auto own = shareOf (f.power, f.real);
            const auto isNew = more >= newPart * f.power && own < settledShare && shareOf (more, f.real - r.real[before]) <= newSound;
            struckNow = struckNow || (r.hit <= 1 && r.settled && f.power >= leastInMix * all.level && (isNew || own <= sound));
        }

        if (end == first)
        {
            ranges[first].hit = 0;
            ++first;
        }

        for (; first < end; ++first)
        {
            auto& r = ranges[first];
            r.together = shareOf (power, real);

            if (r.hit > 0)
                --r.hit;

            if (struckNow && r.hit <= 0)
            {
                r.hit = hitFrames;
                r.hits += 1.0;
                r.settled = false;
            }
        }
    }
}

// Two tones a little apart are upside down for a moment, again and again. At the start of the music
// there are no votes to tell that by, but the angle already moves: seen from frame to frame, not
// from its size.
void PhaseJudge::watchAngle (const std::array<PhaseReading, numRanges>& frame, double loudest) noexcept
{
    if (all.age <= 0)
        still = turning = 0.0;

    if (all.age > quickTo)
        return;

    const auto before = static_cast<size_t> ((position + numBack - angleFrames) % numBack);

    for (size_t b = 0; b < numRanges; ++b)
    {
        const auto& f = frame[b];
        const auto& r = ranges[b];
        const auto power = r.power[before];

        if (f.power < leastInMix * loudest || power <= leastInMix * all.level)
            continue;

        const auto scale = 1.0 / (f.power * power);
        still += (f.real * r.real[before] + f.imaginary * r.imaginary[before]) * scale;
        turning += (f.imaginary * r.real[before] - f.real * r.imaginary[before]) * scale;
    }
}

// Remembers the frame and, where the range is heard, takes its vote.
void PhaseJudge::hear (Range& r, const PhaseReading& f, double share, bool live, bool heard, float votesKept) noexcept
{
    const auto now = static_cast<size_t> (position);
    r.power[now] = f.power;
    r.real[now] = f.real;
    r.imaginary[now] = f.imaginary;
    r.share = share;

    if (live)
    {
        ++r.age;
        ++r.unheard;
    }

    if (! heard)
    {
        // A range that has said nothing for two seconds knows nothing of what plays now. To be let
        // go is a change of mind here too: a bass that rests between its notes would come and go
        // with each of them.
        if (r.unheard == 2 * hopsInSecond && &r != &all)
        {
            const auto was = r.on;
            forget (r);

            if (was)
                letGo (r, 0);
        }

        return;
    }

    r.unheard = 0;
    ++r.counted;

    if (r.hit <= 0)
    {
        const auto first = 1.0 / r.counted;
        const auto recentPart = std::max (recentBlend, first), secondPart = std::max (secondBlend, first);
        const auto across = 2.0 * f.imaginary / f.power;
        r.recent += recentPart * (share - r.recent);
        r.second += secondPart * (share - r.second);
        r.side += recentPart * (across - r.side);
        r.quadrature += secondPart * (across - r.quadrature);
        r.settled = r.settled || share >= settledShare;
    }

    for (auto& v : r.votes)
        v *= votesKept;

    const auto cell = std::min (numCells - 1, std::max (0, static_cast<int> ((share + 1.0) * 0.5 * numCells)));
    r.votes[static_cast<size_t> (cell)] += 1.0f;
    r.weight = r.weight * votesKept + 1.0f;
}

// Whether the range is there to be asked.
bool PhaseJudge::hasSay (const Range& r, double top) const noexcept
{
    return r.counted > 0 && r.counted >= std::min (votesForSay, all.counted / 3) && r.level >= leastInMix * top;
}

void PhaseJudge::decideWhole (double onAt, double top) noexcept
{
    double most = -1.0;
    bool any = false, anySound = false;

    for (const auto& r : ranges)
        if (hasSay (r, top))
        {
            any = true;
            most = std::max (most, r.recent);
            anySound = anySound || (r.counted >= votesForSay && r.second <= sound);
        }

    if (all.wait > 0)
        --all.wait;

    if (! wholeOn)
    {
        const auto quick = all.age >= quickFrom && all.age <= quickTo && all.counted >= quickVotes
                            && all.recent >= onAt + (most >= certain ? quickMarginCertain : quickMargin)
                            && std::abs (turning) <= angleLimit * still;
        const auto proven = all.counted >= enoughVotes && all.recent >= onAt && usually (all, wholePart) >= onAt + margin;

        wholeOn = any && ! anySound && all.wait == 0 && (quick || proven);
        return;
    }

    if (++all.held >= calmSeconds * hopsInSecond)
        all.changes = 0;

    if (all.recent < wholeLetGo)
    {
        // Neutral: nobody is at fault. The music goes on, so there is no quick start again. The
        // whole stands down like a range, and the ranges with it: a drum solo on the border is
        // else turned round and back every three seconds for as long as it plays.
        forget (all);
        all.age = quickTo + 1;
        letGoWhole();

        for (auto& r : ranges)
        {
            forget (r);
            r.wait = std::max (r.wait, all.wait);
        }
    }
    else if (anySound)
    {
        // One range proven sound: the ranges stand for themselves from here, those that have votes
        // enough to be taken alone.
        forget (all);
        letGoWhole();

        for (auto& r : ranges)
            r.on = r.counted >= enoughVotes && r.recent >= onAt && usually (r, wholePart) >= onAt;
    }
}

void PhaseJudge::letGoWhole() noexcept
{
    wholeOn = false;
    letGo (all, 0);
}

void PhaseJudge::letGo (Range& r, int waitAtLeast) noexcept
{
    r.on = false;
    r.held = 0;
    r.wait = std::max (waitAtLeast, r.changes > 0 ? (waitSeconds * hopsInSecond) << std::min (mostDoublings, r.changes - 1) : 0);
    ++r.changes;
}

void PhaseJudge::decideRange (Range& r, double onAt, double top, bool width) noexcept
{
    r.hits *= hitsKept;

    if (r.wait > 0)
        --r.wait;

    if (wholeOn)
    {
        r.on = false;
        r.gate = 1.0f;
        return;
    }

    // A polarity fault stands at half a turn: what lies across it is small.
    const auto stands = std::abs (r.quadrature) <= (r.on ? stillStanding : standing) * std::abs (r.second);
    const auto usual = usually (r, rangePart);
    r.leaning = r.counted >= enoughVotes && usual >= onAt;

    if (r.on)
    {
        if (++r.held >= calmSeconds * hopsInSecond)
            r.changes = 0;

        const auto everHit = r.hits > mostHits;

        if (everHit || ! stands)
        {
            forget (r);
            letGo (r, everHit ? waitSeconds * hopsInSecond : 0);
        }
        else if (r.recent < std::max (keptPart * usual, 0.5 * onAt))
        {
            r.counted = std::min (r.counted, enoughVotes - votesAfter);
            letGo (r, 0);
        }
    }
    else
    {
        r.on = r.counted >= enoughVotes && r.unheard == 0 && r.hit <= 0 && r.wait == 0 && stands && ! width
                && r.level >= leastInMix * top && r.second >= onAt
                && r.recent >= std::max (onAt, retakenPart * usual) && usual >= onAt + margin;
    }

    // Once a hit has shut the gate, it stays shut for as long as the frames are sound: sound music
    // that begins after a fault is not turned while the range finds out.
    const auto share = std::min (r.share, r.together);
    const auto gated = r.on && (r.hit > 0 || (r.gate < 1.0f && share <= 0.0));
    r.gate = gated ? smoothStep (share / (0.5 * onAt)) : 1.0f;
}

} // namespace proref::dsp
