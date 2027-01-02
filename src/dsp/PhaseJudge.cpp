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

    // A hit in the low end is found by what is in phase there, however loud a bass is over it: a
    // fifth of the frame, eight times what it was (at four times, a tone in noise is let through
    // now and then), and eight times as much new as of the fault: a sound in one channel alone
    // brings as much of both. Its first frames leave the low end as it came: with six of them the
    // first 100 ms of a kick lose 0.08 dB in mono on average, with these 0.03.
    constexpr double kickRise = 8.0;
    constexpr double newOverFaulty = 8.0;
    constexpr int shutFrames = 8;

    // Hits in the last four seconds before a range stands down: three and a half a second. At that
    // rate a hit is on for more than half of the time; the busiest repair measured has 2.1.
    constexpr double hitSeconds = 4.0;
    constexpr double mostHits = 14.0;

    // One that says no more than this part of what counts as a fault stands down at a quarter of
    // that. Without it a voice upside down in a wide bed is turned on and off six times a second,
    // a word at a time.
    constexpr double weakPart = 0.9;
    constexpr double mostHitsWhenWeak = 3.5;

    // Standing down, a range or the whole: four seconds at the second change of mind, twice as long
    // at each one more, up to 64; forgotten when a turn has been held for ten.
    constexpr int waitSeconds = 4;
    constexpr int mostDoublings = 4;
    constexpr int calmSeconds = 10;

    // A rest: this many frames in which a part, or the whole, was not heard. A shorter one is a gap
    // between two notes.
    constexpr int restFrames = 24;

    // The music is back when it is heard as before, or when a frame is 10 dB over all that was
    // heard in the twelve frames that ended four frames ago.
    constexpr double louder = 10.0;
    constexpr int onsetFrames = 4;

    // What is remembered is on trial for this many frames of the new music, by their power. Under
    // the first share they plainly say the opposite; at the end of the trial they have to say
    // more than nothing at all. Measured over 1800 returns of nine songs: a whole channel at fault
    // says 0.42 or more after four frames. What a range says is not known as soon: the first
    // frames are cut out of the music, and a loud neighbour spreads into it.
    constexpr int trialFrames = 4, rangeTrialFrames = 12;
    constexpr double plainly = -0.3;
    constexpr double wholeTrialShare = 0.35, rangeTrialShare = 0.1, plainlySound = -0.4;
    constexpr double quietKept = 0.85;
    constexpr double enoughQuiet = 4.0;

    // What spoke against it 15 dB under the music it was decided on was a recording's noise, or
    // another part: 6 to 10 dB more is another trial.
    constexpr double quiet = 0.0316227766;
    constexpr double littleLouder = 4.0;
    constexpr int votesAgainst = 10;

    // What waits is tried, however loud, on a frame that jumps by 10 dB and says this. Without it a
    // song turned down by 40 dB for eight seconds comes back 2.3 dB short in mono; on a jump alone,
    // sixteen more of 284 faults come back to a wrong decision.
    constexpr double backShare = 0.5;

    // Where the music comes back with a kick in phase, the low end's fault is waited for, this many
    // frames of music, until four of them say together that it is there. Without the rule a loop of
    // two seconds that begins with a kick is 10 dB short in mono at each pass; with no end to it,
    // sound music that follows is turned for a moment, seconds later.
    constexpr int backFrames = 4;
    constexpr int backWithin = 150;

    // The low end's angle: the 45 degrees that hold most frames, weighed by what the channels share.
    // Over four seconds they have to hold most of all that is not in phase, and a good part of
    // everything (at 0.3 a kick upside down alone, beside a sound bass, is taken); and over the
    // last half second the same angle.
    constexpr double pi = 3.14159265358979323846;
    constexpr double shortSeconds = 0.5;
    constexpr double mostOfFaulty = 0.55;
    constexpr double partOfAll = 0.36;
    constexpr double sameAngle = 12.0 * pi / 180.0;
    constexpr double besideAngle = 45.0 * pi / 180.0;

    // When the whole is let go, a low end that was turned by itself before stays so if it says this
    // part of what it did then. Without the rule six of 26 songs turned down by 40 dB for eight
    // seconds come back without their low end at the full Amount; at three quarters a whole that is
    // sound and upside down by turns has one change more in half a minute.
    constexpr double stillThere = 0.9;

    // Nearer to agreement than this is in phase.
    constexpr double soundAngle = 40.0 * pi / 180.0;

    // It stands still: under 24 degrees a second, by frames 15 apart (the tangent of 3.84 degrees).
    // Without it a song whose angle goes round is taken on the way, 8.6 dB down in mono for 50 ms.
    constexpr double standsStill = 0.0671;

    // This near to half a turn it is half a turn, as in the ranges over it.
    constexpr double polarity = 7.0 * pi / 180.0;

    // Taken when it leaves this of the mono sum's power: 2 decibels lost at the full Amount, 3.3 at
    // 70 %, a little more than a quarter turn loses.
    constexpr double leftAtNone = 0.094, leftAtAll = 0.631;

    // Let go when so few of the last frames stand at the angle (at 0.25 sound music that follows is
    // still turned after a second), and at once when they stand together at another, which is not in
    // phase: the angle turns.
    constexpr double lowKept = 0.35;
    constexpr double together = 0.85;

    // A turned low end's angle is followed when it is this far off, a third of a degree a hop at
    // most: 28 degrees a second, under 3 cents at 50 Hz.
    constexpr double farOff = 8.0 * pi / 180.0, nearEnough = 1.0 * pi / 180.0;
    constexpr double follow = 0.3 * pi / 180.0;

    // What a frame of the low end has to say before it is turned again after a hit, and what shuts
    // the gate without one. One 15 dB under the loudest has to say half more. With one limit for
    // both an orchestra's low end comes and goes 2.4 times a second.
    constexpr double lowOpens = 0.3, lowShuts = -0.1;
    constexpr double lowOpenQuiet = 0.5;

    inline double wrapped (double x) noexcept
    {
        return x > pi ? x - 2.0 * pi : (x < -pi ? x + 2.0 * pi : x);
    }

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
    loudKept = std::pow (10.0, -0.1 / hopsPerSecond);
    recentBlend = 1.0 - kept (recentSeconds, hopsPerSecond);
    secondBlend = 1.0 - kept (slowSeconds, hopsPerSecond);
    rangeVotesKept = static_cast<float> (kept (rangeVoteSeconds, hopsPerSecond));
    wholeVotesKept = static_cast<float> (kept (wholeVoteSeconds, hopsPerSecond));
    hitsKept = kept (hitSeconds, hopsPerSecond);
    shortVotesKept = kept (shortSeconds, hopsPerSecond);
    reset();
}

// From nothing.
void PhaseJudge::begin() noexcept
{
    ranges.fill (Range());
    all = low = Range();
    wholeOn = false;
    longVotes = shortVotes = Angles();
    angle = pi;
    strength = recentAlong = recentAcross = 0.0;
    lowStill = lowTurning = lowLoudest = 0.0;
    following = lowAlone = false;
    lowLeft = 0;
    lowBefore = 0.0f;
    still = turning = 0.0;
    position = 0;
    levels.fill (0.0);
}

void PhaseJudge::reset() noexcept       { recall (memory()); }

PhaseMemory PhaseJudge::memory() const noexcept
{
    PhaseMemory m;
    m.whole = wholeOn ? static_cast<float> (usually (all, wholePart)) : all.kept;

    if (m.whole <= 0.0f)
    {
        for (size_t b = 0; b < numRanges; ++b)
            m.ranges[b] = ranges[b].on ? worth (ranges[b]) : ranges[b].kept;

        m.low = low.on ? worth (low) : low.kept;
        m.lowAngle = static_cast<float> (angle);
    }

    if (remembers())
        m.level = static_cast<float> (all.keptLevel);

    return m;
}

void PhaseJudge::recall (const PhaseMemory& m) noexcept
{
    begin();

    if (! (m.level >= 0.0f && std::isfinite (m.level)))
        return;

    const auto isShare = [] (float share) { return share > 0.0f && share <= 1.0f; };

    if (isShare (m.whole))
        all.kept = m.whole;
    else
    {
        for (size_t b = numLow; b < numRanges; ++b)
            ranges[b].kept = isShare (m.ranges[b]) ? m.ranges[b] : 0.0f;

        // No low end is turned by less.
        if (isShare (m.low) && std::abs (m.lowAngle) >= static_cast<float> (soundAngle) && std::abs (m.lowAngle) <= static_cast<float> (pi) + 1.0e-6f)
        {
            low.kept = m.low;
            angle = static_cast<double> (m.lowAngle);
        }
    }

    if (remembers())
    {
        all.level = all.keptLevel = static_cast<double> (m.level);

        for (auto& r : ranges)
            r.keptLevel = 0.1 * all.keptLevel;

        low.keptLevel = 0.1 * all.keptLevel;
    }
}

bool PhaseJudge::remembers() const noexcept
{
    const auto isKept = [] (const Range& r) { return r.on || r.trial > 0 || r.kept > 0.0f; };
    return wholeOn || isKept (all) || isKept (low) || std::any_of (ranges.begin(), ranges.end(), isKept);
}

double PhaseJudge::lowRecently() const noexcept     { return std::atan2 (recentAcross, recentAlong); }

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

// What is remembered of it.
float PhaseJudge::worth (const Range& r) const noexcept
{
    return static_cast<float> (&r == &low ? strength : usually (r, rangePart));
}

//==============================================================================
void PhaseJudge::hop (const std::array<PhaseReading, numRanges>& frame, const PhaseReading& lowEnd, float amount) noexcept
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

    // With nothing to remember, a second of silence is a new beginning, and so is music that is
    // suddenly 25 dB over all that was heard: in the pauses of a recording there is its noise.
    if (! remembers() && all.age >= quickTo / 2 && leastOfOwn * sum.power >= levels[static_cast<size_t> (position)])
        begin();

    all.atOnce = false;
    const auto keeps = remembers();
    const auto back = listen (all, sum.power, shareOf (sum.power, sum.real), true, keeps);
    const auto live = sum.power > 0.0 && all.resting == 0;

    if (! keeps && all.resting >= hopsInSecond)
    {
        begin();
        return;
    }

    if (wholeOn ? back != Return::none : waits (all, sum))
    {
        startTrial (all);
        cameQuietly = back == Return::quietly;
    }

    const auto before = static_cast<size_t> ((position + numBack - decayFrames) % numBack);
    levels[static_cast<size_t> (position)] = all.level;

    const auto lowNow = fromAngle (lowEnd);

    const auto attend = [&] (Range& r, const PhaseReading& f)
    {
        r.atOnce = false;
        listen (r, f.power, shareOf (f.power, f.real), live && f.power >= leastInMix * loudest, r.on || r.kept > 0.0f);

        if (r.on ? back != Return::none : (! wholeOn && (waits (r, f) || isBack (r, f))))
        {
            // With the music's return nothing that counts has spoken against it yet.
            if (r.on || f.power > louder * lastLoudest (r))
                r.enough = 0.0;

            if (! r.on)
                take (r);

            startTrial (r);
        }
    };

    for (size_t b = 0; b < numRanges; ++b)
        attend (ranges[b], frame[b]);

    attend (low, lowNow);

    if (lowLeft > 0 && low.kept > 0.0f && live && --lowLeft == 0)
        low.kept = 0.0f;

    if (! wholeOn && lowIsBack (lowEnd))
    {
        take (low);
        startTrial (low);
        low.on = low.atOnce = true;
    }

    findHits (frame, lowEnd);
    watchAngle (frame, loudest);

    const auto isHeard = [&] (const Range& r, double power)
    {
        return live && power >= leastInMix * loudest && power >= leastOfOwn * r.level && power >= decay * r.power[before];
    };

    double top = 0.0, shares = 0.0;
    int heard = 0;

    for (size_t b = 0; b < numRanges; ++b)
    {
        auto& r = ranges[b];
        const auto power = frame[b].power;
        top = std::max (top, r.level);

        const auto counts = isHeard (r, power);
        const auto share = shareOf (power, frame[b].real);

        if (counts)
        {
            shares += share;
            ++heard;
        }

        hear (r, frame[b], share, live, counts, rangeVotesKept);
    }

    {
        const auto counts = isHeard (low, lowEnd.power);
        hear (low, lowNow, shareOf (lowNow.power, lowNow.real), live, counts, rangeVotesKept);

        low.real[static_cast<size_t> (position)] = lowEnd.real;
        low.imaginary[static_cast<size_t> (position)] = lowEnd.imaginary;

        if (counts)
            hearLow (lowEnd);
    }

    // The whole's share is its energy's or the ranges' own on average, whichever is higher: one
    // loud wide part does not speak for nine ranges, nor nine quiet ones for the sound.
    hear (all, sum, std::max (shareOf (sum.power, sum.real), heard > 0 ? shares / heard : -1.0),
          live, live && sum.power >= decay * all.power[before], wholeVotesKept);

    position = (position + 1) % numBack;

    if (amount <= 0.0f)
    {
        begin();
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

    if (remembers() && all.resting == 0 && all.trial == 0 && all.kept <= 0.0f && all.level > quiet * all.keptLevel)
        all.keptLevel = all.level;

    decideLow (onAt, leftAtNone + (leftAtAll - leftAtNone) * static_cast<double> (amount), lowEnd.power, top);

    // The ranges on trial speak together.
    double trialShare = 0.0, trialPower = 0.0;

    for (const auto& r : ranges)
        if (r.trial > 0)
        {
            trialShare += r.trialShare;
            trialPower += r.trialPower;
        }

    for (size_t b = 0; b < numRanges; ++b)
        decideRange (ranges[b], onAt, top, b < numLow || (leaning > widthRanges && lowestSound < b), trialPower > 0.0 ? trialShare / trialPower : 0.0);
}

// A hit is energy that was not there four frames ago, sound itself, over something at fault; or a
// frame that is plainly sound, as when the fault has stopped. The turned ranges that lie side by
// side are one fault: what hits one of them hits them all.
void PhaseJudge::findHits (const std::array<PhaseReading, numRanges>& frame, const PhaseReading& lowEnd) noexcept
{
    const auto before = static_cast<size_t> ((position + numBack - riseFrames) % numBack);

    const auto isStruck = [&] (const Range& r, const PhaseReading& f)
    {
        const auto more = f.power - r.power[before];
        const auto own = shareOf (f.power, f.real);
        const auto isNew = more >= newPart * f.power && own < settledShare && shareOf (more, f.real - r.real[before]) <= newSound;
        return r.hit <= 1 && r.settled && f.power >= leastInMix * all.level && (isNew || own <= sound);
    };

    // A kick is heard under a louder bass by what is in phase.
    const auto lowIsStruck = [&]
    {
        const auto now = partsOf (lowEnd), then = partsOf ({ low.power[before], low.real[before], low.imaginary[before] });
        const auto more = now.sound - then.sound;
        return low.hit <= 1 && lowEnd.power >= leastInMix * all.level && more >= newPart * (now.sound + now.faulty)
                && more >= newOverFaulty * (now.faulty - then.faulty) && now.sound >= kickRise * then.sound;
    };

    const auto strike = [] (Range& r, bool struckNow)
    {
        if (r.hit > 0)
            --r.hit;

        if (struckNow && r.hit <= 0)
        {
            r.hit = hitFrames;
            r.hits += 1.0;
            r.settled = false;
        }
    };

    // What hits the turned low end hits the turned ranges over it, but not the other way round.
    strike (low, lowIsStruck());
    const auto lowStruck = low.on && low.hit == hitFrames;

    for (size_t first = 0; first < numRanges;)
    {
        size_t end = first;
        double power = 0.0, real = 0.0;
        bool struckNow = lowStruck && first <= numLow;

        for (; end < numRanges && (ranges[end].on || ranges[end].leaning); ++end)
        {
            power += frame[end].power;
            real += frame[end].real;
            struckNow = struckNow || isStruck (ranges[end], frame[end]);
        }

        if (end == first)
        {
            ranges[first].hit = 0;
            ++first;
        }

        for (; first < end; ++first)
        {
            ranges[first].together = shareOf (power, real);
            strike (ranges[first], struckNow);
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

    if (r.trial > 0)
    {
        r.trialShare += share * f.power;
        r.trialPower += f.power;
        r.trialPeak = std::max (r.trialPeak, f.power);
    }

    if (! heard)
    {
        // A range that has said nothing for two seconds knows nothing of what plays now. What was
        // decided on it waits for its return.
        if (r.unheard == 2 * hopsInSecond && ! r.on && &r != &all)
            forget (r);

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

    // The look-ahead is as long as the trial: nothing of the new music is turned, or left, before
    // it is known.
    if (all.trial > 0)
    {
        if (all.trial++ < trialFrames)
            return;

        all.trial = 0;
        const auto fits = all.trialShare >= wholeTrialShare * all.trialPower;
        const auto peak = all.trialPeak;

        if (fits != wholeOn)
        {
            if (fits)
            {
                for (auto& r : ranges)
                    forget (r);

                forget (low);
                take (all);
            }
            else
            {
                // Another music: from nothing, but for what may still come back louder.
                const auto usual = static_cast<float> (usually (all, wholePart));
                const auto level = all.keptLevel;
                begin();
                all.kept = usual;
                all.keptLevel = level;
                all.level = peak;
            }

            // Quiet music that was there before it was heard is turned back step by step.
            wholeOn = fits;
            all.atOnce = ! cameQuietly;
        }

        if (! fits)
            all.enough = littleLouder * peak;

        return;
    }

    if (all.resting > 0)
        return;

    if (! wholeOn)
    {
        const auto quick = all.age >= quickFrom && all.age <= quickTo && all.counted >= quickVotes
                            && all.recent >= onAt + (most >= certain ? quickMarginCertain : quickMargin)
                            && std::abs (turning) <= angleLimit * still;
        const auto proven = all.counted >= enoughVotes && all.recent >= onAt && usually (all, wholePart) >= onAt + margin;

        wholeOn = any && ! anySound && all.wait == 0 && (quick || proven);

        if (wholeOn)
        {
            all.kept = 0.0f;
            lowBefore = low.on ? worth (low) : 0.0f;
        }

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

        if (! low.on)
        {
            forget (low);
            low.wait = std::max (low.wait, all.wait);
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

// A low end that was turned by itself before goes on so, if it still stands at its angle: that is
// its own fault, whatever the rest of the mix says.
void PhaseJudge::letGoWhole() noexcept
{
    wholeOn = false;
    letGo (all, 0);

    const auto size = std::sqrt (recentAlong * recentAlong + recentAcross * recentAcross);

    if (lowBefore > 0.0f && size >= stillThere * static_cast<double> (lowBefore) && std::abs (wrapped (lowRecently() - angle)) <= sameAngle)
    {
        low.kept = lowBefore;
        take (low);
        low.on = true;
    }

    lowBefore = 0.0f;
}

// The loudest of the twelve frames that ended four frames ago.
double PhaseJudge::lastLoudest (const Range& r) const noexcept
{
    double most = 0.0;

    for (int i = onsetFrames; i < numBack; ++i)
        most = std::max (most, r.power[static_cast<size_t> ((position + numBack - i) % numBack)]);

    return most;
}

// Whether the music comes back to a range, or to the whole, with this frame.
PhaseJudge::Return PhaseJudge::listen (Range& r, double power, double share, bool heard, bool keeps) noexcept
{
    const auto rested = r.resting >= restFrames;
    const auto level = std::max (power, r.level * levelKept);
    ++r.since;

    if (heard && power >= leastOfOwn * level)
    {
        r.level = level;
        r.resting = 0;
        r.quietShare = r.quietFrames = 0.0;
        return rested ? Return::music : Return::none;
    }

    // In a rest the level stands still: how long it lasts says nothing of what comes after it.
    if (! keeps)
        r.level = level;

    // A tail says nothing.
    const auto counts = power >= decay * r.power[static_cast<size_t> ((position + numBack - decayFrames) % numBack)];
    r.quietShare = quietKept * r.quietShare + (counts ? share : 0.0);
    r.quietFrames = quietKept * r.quietFrames + (counts ? 1.0 : 0.0);
    ++r.resting;

    if (! keeps || ! rested || ! heard || power <= 0.0)
        return Return::none;

    const auto isSound = r.quietFrames >= enoughQuiet && r.quietShare <= plainly * r.quietFrames;
    const auto onset = power > (&r == &all ? littleLouder : louder) * lastLoudest (r);

    if (! isSound && ! onset)
        return Return::none;

    r.level = power;
    r.resting = 0;
    r.quietShare = r.quietFrames = 0.0;
    return onset ? Return::music : Return::quietly;
}

void PhaseJudge::startTrial (Range& r) noexcept
{
    r.trial = 1;
    r.trialShare = r.trialPower = r.trialPeak = 0.0;
    r.since = 0;
    r.hit = 0;
    r.settled = true;
}

// The turn ends with the music it does not fit. What spoke against it, or was heard in its place,
// may have been a recording's noise: then it waits for louder music. Else half a second of votes
// that say the same as before are enough.
void PhaseJudge::suspend (Range& r) noexcept
{
    const auto usual = worth (r);
    const auto peak = r.trialPeak, share = r.trialPower > 0.0 ? r.trialShare / r.trialPower : 0.0;
    const auto waits = peak < quiet * r.keptLevel;
    r.since = r.trial = 0;
    r.atOnce = true;
    r.on = false;

    // A kick in phase that comes back with the music is as loud as the bass, and hides it.
    const auto isHidden = &r == &low && ! waits && (lowLeft > 0 || r.enough <= 0.0);

    if (&r == &low)
        lowLeft = ! isHidden ? 0 : (lowLeft > 0 ? lowLeft : backWithin);

    if (waits || isHidden)
    {
        forget (r);
        r.kept = usual;
        r.enough = std::max ((&r == &low ? 1.0 : littleLouder) * peak, quiet * r.keptLevel);
        return;
    }

    const auto less = static_cast<float> (votesAfter) / std::max (1.0f, r.weight);

    for (auto& v : r.votes)
        v *= less;

    if (&r == &low)
    {
        longVotes.fade (static_cast<double> (less));
        shortVotes = Angles();
    }

    r.weight *= less;
    r.counted = enoughVotes - votesAfter;
    r.recent = r.second = share;
    r.held = 0;
}

// Whether what waits is to be tried on this frame.
bool PhaseJudge::waits (Range& r, const PhaseReading& f) const noexcept
{
    if (r.kept <= 0.0f || r.trial > 0 || f.power <= r.enough || (&r == &low && lowLeft > 0))
        return false;

    // A tenth of a second of plainly sound music that gets this loud: that is what plays now. Where
    // the louder frame says something else, or is quiet too, it was the hiss of a break.
    if (&r != &low && r.counted >= votesAgainst && r.recent <= plainly && shareOf (f.power, f.real) <= plainly && f.power >= quiet * r.keptLevel)
        r.kept = 0.0f;

    return r.kept > 0.0f;
}

// Or comes back no louder than what was heard without it, as after eight seconds turned down by
// 40 dB: with a jump, and at fault.
bool PhaseJudge::isBack (const Range& r, const PhaseReading& f) const noexcept
{
    return r.kept > 0.0f && r.trial == 0 && f.power > louder * lastLoudest (r) && shareOf (f.power, f.real) >= backShare;
}

// The bass that a kick has hidden: it is there with four frames that say so together, and the
// look-ahead has not let the first of them out yet.
bool PhaseJudge::lowIsBack (const PhaseReading& f) const noexcept
{
    if (low.kept <= 0.0f || lowLeft <= 0)
        return false;

    auto sum = f;

    for (int i = 1; i < backFrames; ++i)
    {
        const auto b = static_cast<size_t> ((position + numBack - i) % numBack);
        sum.power += low.power[b];
        sum.real += low.real[b];
        sum.imaginary += low.imaginary[b];
    }

    const auto now = fromAngle (sum);
    return sum.power >= quiet * low.keptLevel && shareOf (now.power, now.real) >= backShare;
}

// What waited is decided again, on the votes it had.
void PhaseJudge::take (Range& r) noexcept
{
    forget (r);
    r.votes[static_cast<size_t> (std::min (numCells - 1, static_cast<int> ((r.kept + 1.0f) * 0.5f * numCells)))] = static_cast<float> (enoughVotes);
    r.weight = static_cast<float> (enoughVotes);
    r.counted = enoughVotes;
    r.age = quickTo + 1;
    r.recent = r.second = static_cast<double> (r.kept);
    r.side = r.quadrature = 0.0;
    r.settled = true;

    if (&r == &low)
    {
        strength = static_cast<double> (r.kept);
        longVotes = shortVotes = Angles();
        longVotes.put (angle, strength, enoughVotes);
        shortVotes.put (angle, strength, votesAfter);
        recentAlong = strength * std::cos (angle);
        recentAcross = strength * std::sin (angle);
    }

    r.kept = 0.0f;
}

void PhaseJudge::letGo (Range& r, int waitAtLeast) noexcept
{
    r.on = false;
    r.held = 0;

    // What does not fit the music after a rest was no change of mind.
    if (r.since < hopsInSecond)
        return;

    r.wait = std::max (waitAtLeast, r.changes > 0 ? (waitSeconds * hopsInSecond) << std::min (mostDoublings, r.changes - 1) : 0);
    ++r.changes;
}

// A frame passes for a range, or for the low end. Whether it is its own to decide: while the whole
// is turned, nothing is.
bool PhaseJudge::goesAlone (Range& r) const noexcept
{
    r.hits *= hitsKept;

    if (r.wait > 0)
        --r.wait;

    if (! wholeOn)
        return true;

    r.on = r.leaning = false;
    r.gate = 1.0f;
    return false;
}

void PhaseJudge::decideRange (Range& r, double onAt, double top, bool width, double inTrial) noexcept
{
    const auto usual = usually (r, rangePart);

    if (! goesAlone (r))
        return;

    r.leaning = r.counted >= enoughVotes && usual >= onAt;

    if (r.on || r.trial > 0)
        goOn (r, onAt, inTrial);
    else if (! width && mayTake (r, top) && std::abs (r.quadrature) <= standing * std::abs (r.second) && r.second >= onAt
              && r.recent >= std::max (onAt, retakenPart * usual) && usual >= onAt + margin)
    {
        r.on = true;
        r.kept = 0.0f;
    }

    setGate (r, onAt);
}

bool PhaseJudge::mayTake (const Range& r, double top) const noexcept
{
    return ! wholeOn && r.counted >= enoughVotes && r.unheard == 0 && r.hit <= 0 && r.wait == 0 && r.level >= leastInMix * top;
}

// Whether what is turned stays so.
void PhaseJudge::goOn (Range& r, double onAt, double inTrial) noexcept
{
    if (r.trial > 0)
    {
        // On or off with what the first frames say so far. The look-ahead holds three of them back.
        const auto frames = r.trial++;
        const auto mayBe = frames == trialFrames || (r.on && frames < rangeTrialFrames);
        const auto fits = inTrial > (mayBe ? plainlySound : rangeTrialShare);

        if (frames >= trialFrames && fits != r.on)
        {
            r.on = fits;
            r.atOnce = true;
        }

        if (frames >= rangeTrialFrames)
        {
            r.trial = 0;

            if (! r.on)
                suspend (r);
        }

        return;
    }

    if (r.resting > 0)
    {
        // The music has played without it for two seconds: it waits, and what little is there is not
        // turned.
        if (r.unheard >= 2 * hopsInSecond)
        {
            r.trialPeak = lastLoudest (r);
            suspend (r);
        }

        return;
    }

    r.keptLevel = r.level;

    if (++r.held >= calmSeconds * hopsInSecond)
        r.changes = 0;

    if (&r == &low)
    {
        keepLow();
        return;
    }

    // Beside the turned low end the hits are the kick's: they say nothing of this fault.
    const auto isWeak = usually (r, rangePart) < weakPart * onAt && ! (low.on && &r == &ranges[numLow]);
    const auto everHit = r.hits > (isWeak ? mostHitsWhenWeak : mostHits);

    if (everHit || std::abs (r.quadrature) > stillStanding * std::abs (r.second))
    {
        forget (r);
        letGo (r, everHit ? waitSeconds * hopsInSecond : 0);
    }
    else if (r.recent < std::max (keptPart * usually (r, rangePart), 0.5 * onAt))
    {
        r.counted = std::min (r.counted, enoughVotes - votesAfter);
        letGo (r, 0);
    }
}

// Once a hit has shut the gate, it stays shut for as long as the frames are sound: sound music that
// begins after a fault is not turned while the range finds out.
void PhaseJudge::setGate (Range& r, double onAt) noexcept
{
    const auto share = std::min (r.share, r.together);
    const auto gated = r.on && (r.hit > 0 || (r.gate < 1.0f && share <= 0.0));
    r.gate = gated ? smoothStep (share / (0.5 * onAt)) : 1.0f;
}

//==============================================================================
// Two sounds, one at the angle and one in phase, each as loud on both sides, are told apart by the
// sums alone: with C = L conj R and the angle a, the one at it has (P - 2 Re C) / (2 - 2 cos a) and
// the other the same with C e^(-j a) in the place of C. Nothing of what they do to each other is
// left in it.
PhaseJudge::Two PhaseJudge::partsOf (const PhaseReading& f) const noexcept
{
    const auto c = std::cos (angle), s = std::sin (angle);
    const auto scale = 0.5 / (1.0 - c);
    return { std::max (0.0, (f.power - 2.0 * f.real) * scale), std::max (0.0, (f.power - 2.0 * (f.real * c + f.imaginary * s)) * scale) };
}

// The low end seen from its angle: what lies there reads like the upside down, what is in phase
// like the sound, whatever the angle is, and where a turn gains no more than it loses, nothing.
PhaseReading PhaseJudge::fromAngle (const PhaseReading& f) const noexcept
{
    const auto parts = partsOf (f);
    const auto both = parts.faulty + parts.sound;

    PhaseReading r;
    r.power = f.power;
    r.real = both > 0.0 ? 0.5 * f.power * (parts.sound - parts.faulty) / both : 0.0;
    r.imaginary = f.imaginary * std::cos (angle) - f.real * std::sin (angle);
    return r;
}

void PhaseJudge::Angles::fade (double kept) noexcept
{
    for (auto* v : { &votes, &along, &across })
        for (auto& c : *v)
            c *= kept;
}

void PhaseJudge::Angles::add (double x, double y, double kept) noexcept
{
    fade (kept);
    const auto c = static_cast<size_t> (std::min (cells - 1, static_cast<int> ((std::atan2 (y, x) / pi + 1.0) * 0.5 * cells)));
    votes[c] += 1.0;
    along[c] += x;
    across[c] += y;
}

void PhaseJudge::Angles::put (double a, double strong, double frames) noexcept
{
    const auto c = static_cast<size_t> (std::min (cells - 1, static_cast<int> ((a / pi + 1.0) * 0.5 * cells)));
    votes[c] = frames;
    along[c] = frames * strong * std::cos (a);
    across[c] = frames * strong * std::sin (a);
}

PhaseJudge::Angles::Peak PhaseJudge::Angles::peak() const noexcept
{
    double most = 0.0, frames = 0.0, x = 0.0, y = 0.0, everything = 0.0, inPhase = 0.0;

    for (int i = 0; i < cells; ++i)
    {
        double n = 0.0, a = 0.0, b = 0.0;

        for (int j = i + cells - 1; j <= i + cells + 1; ++j)
        {
            const auto c = static_cast<size_t> (j % cells);
            n += votes[c];
            a += along[c];
            b += across[c];
        }

        const auto own = votes[static_cast<size_t> (i)];
        everything += own;

        if (std::abs ((2.0 * (i + 0.5) / cells - 1.0) * pi) <= soundAngle)
            inPhase += own;
        else if (std::sqrt (a * a + b * b) > most)
        {
            most = std::sqrt (a * a + b * b);
            frames = n;
            x = a;
            y = b;
        }
    }

    if (most <= 0.0)
        return {};

    return { std::atan2 (y, x), most / frames, most / everything, most / (everything - inPhase) };
}

double PhaseJudge::Angles::near (double a, double& off) const noexcept
{
    double x = 0.0, y = 0.0, everything = 0.0;

    for (int i = 0; i < cells; ++i)
    {
        const auto c = static_cast<size_t> (i);
        everything += votes[c];

        if (std::abs (wrapped ((2.0 * (i + 0.5) / cells - 1.0) * pi - a)) <= besideAngle)
        {
            x += along[c];
            y += across[c];
        }
    }

    off = x * x + y * y > 0.0 ? wrapped (std::atan2 (y, x) - a) : 0.0;
    return everything > 0.0 ? std::sqrt (x * x + y * y) / everything : 0.0;
}

void PhaseJudge::hearLow (const PhaseReading& f) noexcept
{
    if (low.counted <= 1)
        longVotes = shortVotes = Angles();

    const auto x = 2.0 * f.real / f.power, y = 2.0 * f.imaginary / f.power;
    longVotes.add (x, y, static_cast<double> (rangeVotesKept));

    // A hit's first frames say nothing of what lies under it.
    if (low.hit <= hitFrames - shutFrames)
        shortVotes.add (x, y, shortVotesKept);

    const auto part = std::max (recentBlend, 1.0 / low.counted);
    recentAlong += part * (x - recentAlong);
    recentAcross += part * (y - recentAcross);

    // How fast the angle goes: from frames a sixth of a second apart, both of them at fault.
    const auto before = static_cast<size_t> ((position + 1) % numBack);
    const auto power = low.power[before];

    if (power > leastInMix * low.level)
    {
        const auto a = 2.0 * low.real[before] / power, b = 2.0 * low.imaginary[before] / power;
        const auto along = x * a + y * b, across = y * a - x * b;

        if (std::abs (across) <= along && std::abs (std::atan2 (y, x)) > soundAngle)
        {
            lowStill = shortVotesKept * lowStill + along;
            lowTurning = shortVotesKept * lowTurning + across;
        }
    }
}

void PhaseJudge::decideLow (double onAt, double leftAt, double power, double top) noexcept
{
    if (! goesAlone (low))
    {
        lowAlone = false;
        return;
    }

    if (low.on || low.trial > 0)
        goOn (low, 0.0, low.trialPower > 0.0 ? low.trialShare / low.trialPower : 0.0);
    else if (mayTake (low, top) && low.hits <= mostHits)
    {
        const auto found = longVotes.peak(), now = shortVotes.peak();
        const auto left = (1.0 + found.strength * std::cos (found.angle)) / (1.0 + found.strength);

        if (found.strength >= onAt && left <= leftAt && found.ofAll >= partOfAll && found.ofFaulty >= mostOfFaulty
             && now.ofAll >= partOfAll && std::abs (wrapped (now.angle - found.angle)) <= sameAngle
             && std::abs (lowTurning) <= standsStill * lowStill)
        {
            angle = pi - std::abs (found.angle) <= polarity ? pi : found.angle;
            low.kept = static_cast<float> (found.strength);
            take (low);
            low.on = true;
        }
    }

    lowAlone = lowAlone || low.on;

    if (low.on && low.trial == 0)
        lowLeft = 0;

    // Where a frame holds more of what is sound than of the fault, a turn costs more than it wins:
    // a kick goes through as it came. The first frames of one do so whatever lies under it.
    if (! low.on)
    {
        // Let go by itself, the turn goes back: what is in phase as it came ends it at once.
        const auto now = static_cast<size_t> ((position + numBack - 1) % numBack);
        low.gate = lowAlone && 2.0 * low.real[now] > lowOpens * low.power[now] ? 0.0f : 1.0f;
    }
    else if (low.hit > hitFrames - shutFrames)
        low.gate = 0.0f;
    else if (power >= leastOfOwn * low.level)
    {
        const auto share = low.share - (power >= quiet * low.level ? 0.0 : lowOpenQuiet);

        if (share >= lowOpens || share <= lowShuts)
            low.gate = share >= lowOpens ? 1.0f : 0.0f;
    }
}

// Whether the turned low end stays so, and by what angle.
void PhaseJudge::keepLow() noexcept
{
    lowLoudest = std::max (low.power[static_cast<size_t> ((position + numBack - 1) % numBack)], lowLoudest * loudKept);
    double off = 0.0;
    const auto there = shortVotes.near (angle, off);
    const auto size = std::sqrt (recentAlong * recentAlong + recentAcross * recentAcross);
    const auto recently = std::atan2 (recentAcross, recentAlong);
    const auto everHit = low.hits > mostHits;
    const auto turns = size >= together && std::abs (wrapped (recently - angle)) > besideAngle && std::abs (recently) > soundAngle;

    // What plays without the bass is not the low end's fault gone: the turn waits for it.
    const auto peak = lastLoudest (low);

    if (there < lowKept && peak < quiet * lowLoudest)
    {
        low.keptLevel = lowLoudest;
        low.trialPeak = peak;
        suspend (low);
        return;
    }

    if (everHit || turns || there < lowKept || std::abs (angle) < soundAngle)
    {
        low.counted = std::min (low.counted, enoughVotes - votesAfter);
        letGo (low, everHit ? waitSeconds * hopsInSecond : 0);
        return;
    }

    if (there < partOfAll || low.hit > 0)
        return;

    // Followed slowly, and not for a little.
    auto to = wrapped (angle + off);

    if (pi - std::abs (to) <= polarity)
        to = pi;

    off = wrapped (to - angle);
    following = std::abs (off) > (following ? nearEnough : farOff);

    if (following)
        angle = wrapped (angle + std::min (follow, std::max (-follow, off)));
}

} // namespace proref::dsp
