#pragma once

// Prediction phase of a bpp9000 epoch: the queue of identities that predict. Only a solution with at most
// BPP9000_PREDICTION_THRESHOLD errors (computor) or BPP9000_PREDICTION_CANDIDATE_THRESHOLD errors (candidate) answers,
// an identity enters the queue with its first one. Once BPP9000_PREDICTION_SWITCH_COMPUTORS computors have entered,
// every hour after an identity entered is a call. A solution executed in the hour before an hour's deadline answers that
// hour only, a call no solution answered is a failure. The queue is ordered by accuracy, then entry time.
// When the candidate entries are full, a new candidate whose stake is at least BPP9000_PREDICTION_STAKE_STEP above the stake of
// the last candidate evicts it, the evicted stake is lost. Computors stake nothing and are never evicted.
// A candidate needs BPP9000_PREDICTION_MIN_CALLS calls to compete for a seat.

#include "platform/assert.h"
#include "platform/m256.h"
#include "platform/memory.h"
#include "kangaroo_twelve.h"
#include "public_settings.h"
#include "mining/mining.h"
#include "mining/rating.h"

// Hours of an epoch a network can answer: one per frame after the first.
static constexpr unsigned int PREDICTION_MAX_HOURS = (unsigned int)BPP9000_SHIFT_CAP;
static constexpr long long PREDICTION_MS_PER_HOUR = (long long)BTC_FEED_PERIOD_SEC * 1000;
static constexpr long long PREDICTION_DEADLINE_MS = (long long)BPP9000_PREDICTION_DEADLINE_SEC * 1000;
static constexpr unsigned int PREDICTION_HOURS_PER_EPOCH = 24 * 7;
// What a network without an output for the hour answers; never equal to a target.
static constexpr unsigned char PREDICTION_NO_ANSWER = 2;

// Ranking key of an identity that does not compete for a seat, sorts after every other key.
static constexpr unsigned int PREDICTION_NO_RANKING_KEY = 0xFFFFFFFFU;
// The ranking key holds the accuracy as correct * PREDICTION_ACCURACY_ONE / hours.
static constexpr unsigned int PREDICTION_ACCURACY_ONE = 0x10000;
// Entries identities that are not computors can take, the rest is kept for the computors.
static constexpr unsigned int PREDICTION_MAX_CANDIDATES = MAX_NUMBER_OF_MINERS - NUMBER_OF_COMPUTORS;

static_assert(MAX_NUMBER_OF_MINERS > NUMBER_OF_COMPUTORS, "the prediction table must hold every computor");
static_assert(BPP9000_PREDICTION_CANDIDATE_THRESHOLD <= BPP9000_PREDICTION_THRESHOLD,
    "a candidate's solution must not answer with more errors than a computor's");
static_assert(PREDICTION_MAX_HOURS <= 0xFF, "the prediction ranking key holds the counted hours in 8 bits");
static_assert(PREDICTION_MAX_HOURS * PREDICTION_MAX_HOURS < PREDICTION_ACCURACY_ONE,
    "two different accuracies must give two different ranking keys");
static_assert(((PREDICTION_ACCURACY_ONE << 8) | 0xFFU) < PREDICTION_NO_RANKING_KEY, "every ranking key must sort before the key of no seat");
static_assert(BPP9000_PREDICTION_MIN_CALLS >= 1 && BPP9000_PREDICTION_MIN_CALLS <= PREDICTION_MAX_HOURS,
    "a candidate must be able to reach the calls a seat needs");
static_assert(BPP9000_PREDICTION_STAKE_STEP > 0, "a newcomer must stake more than the candidate it evicts");
static_assert(BPP9000_PREDICTION_DEADLINE_SEC <= BTC_FEED_PERIOD_SEC, "the deadline of an hour must not lie before the hour it is compared with");
static_assert(BPP9000_PREDICTION_SWITCH_CLOSE_HOURS < PREDICTION_HOURS_PER_EPOCH, "the switch must be possible in some hour of the epoch");

struct PredictionEntry
{
    m256i publicKey;
    // Best rating among the identity's answering solutions and the tick it was reached in.
    score_engine::Rating best;
    unsigned int bestTick;
    // First hour that is counted for the identity.
    unsigned int firstHour;
    // The identity's last solution.
    unsigned int solutionTick;
    unsigned int solutionIndexInTick;
    // The solution that put the identity in the queue: its entry time.
    unsigned int entryTick;
    unsigned int entryIndexInTick;
    // QU a candidate staked, 0 for a computor.
    long long stake;
    unsigned short hours;
    unsigned short correct;
    // One answer per hour after the base hour, PREDICTION_NO_ANSWER for an hour no solution answered.
    unsigned char answers[PREDICTION_MAX_HOURS];
    // The identity is a computor of the epoch.
    bool computor;
};

// The candidate a new candidate evicted to take its entry, and the stake it lost.
struct PredictionEviction
{
    bool evicted;
    m256i publicKey;
    long long stake;
};

struct PredictionPhase
{
    unsigned int count;
    unsigned int computorsQualified;
    // 0: before the switch, no hour is counted yet.
    unsigned int switchTick;
    // First hour that is counted at all.
    unsigned int switchFirstHour;
    // First hour that is not closed yet, 0 before the switch.
    unsigned int firstOpenHour;
    // digest() at its last fold into the mining digest.
    unsigned int foldedDigest;
    PredictionEntry entries[MAX_NUMBER_OF_MINERS];

    void reset()
    {
        setMem(this, sizeof(*this), 0);
    }

    bool isSwitched() const
    {
        return switchTick != 0;
    }

    // False for a state no node writes. The loops over the entries rely on count, the ranking key on
    // correct <= hours <= PREDICTION_MAX_HOURS, the stake rules on stakes that are never negative.
    bool isValid() const
    {
        if (count > MAX_NUMBER_OF_MINERS || computorsQualified > count || firstOpenHour < switchFirstHour)
        {
            return false;
        }
        unsigned int computors = 0;
        for (unsigned int i = 0; i < count; i++)
        {
            if ((unsigned int)entries[i].hours > PREDICTION_MAX_HOURS || entries[i].correct > entries[i].hours)
            {
                return false;
            }
            if (entries[i].stake < 0 || (entries[i].computor && entries[i].stake != 0))
            {
                return false;
            }
            if (entries[i].computor)
            {
                computors++;
            }
        }
        return computors == computorsQualified;
    }

    // Time the rules use for a tick: the later of the tick time and the time stamp of the tick data it executes.
    static long long laterTimeMs(long long tickTimeMs, long long tickDataMs)
    {
        if (tickDataMs > tickTimeMs)
        {
            return tickDataMs;
        }
        return tickTimeMs;
    }

    // Last instant a solution may be executed at to answer the hour.
    static long long deadlineMs(unsigned int hour)
    {
        return (long long)hour * PREDICTION_MS_PER_HOUR - PREDICTION_DEADLINE_MS - 1;
    }

    // First hour a solution executed at nowMs answers.
    static unsigned int firstOpenHourAt(long long nowMs)
    {
        return (unsigned int)((nowMs + PREDICTION_DEADLINE_MS) / PREDICTION_MS_PER_HOUR + 1);
    }

    int find(const m256i& publicKey) const
    {
        for (unsigned int i = 0; i < count; i++)
        {
            if (entries[i].publicKey == publicKey)
            {
                return (int)i;
            }
        }
        return -1;
    }

    // Entry time of an identity: the tick of the solution that put it in the queue, then that solution's place in the
    // tick. No two identities share one.
    static unsigned long long entryOrder(const PredictionEntry& entry)
    {
        return ((unsigned long long)entry.entryTick << 32) | entry.entryIndexInTick;
    }

    // True if candidate a is evicted before candidate b, in the queue order: the worse ranking key, then the later entry.
    static bool isEvictedBefore(const PredictionEntry& a, const PredictionEntry& b)
    {
        const unsigned int keyA = rankingKey(a);
        const unsigned int keyB = rankingKey(b);
        if (keyA != keyB)
        {
            return keyA > keyB;
        }
        return entryOrder(a) > entryOrder(b);
    }

    // Entry of the candidate that a new candidate with this stake evicts, -1 if none: the last candidate in the queue
    // order, if the stake is at least BPP9000_PREDICTION_STAKE_STEP above its stake.
    int evictionIndex(long long stake) const
    {
        int last = -1;
        for (unsigned int i = 0; i < count; i++)
        {
            if (entries[i].computor)
            {
                continue;
            }
            if (last < 0 || isEvictedBefore(entries[i], entries[last]))
            {
                last = (int)i;
            }
        }
        if (last >= 0 && stake - entries[last].stake >= BPP9000_PREDICTION_STAKE_STEP)
        {
            return last;
        }
        return -1;
    }

    // True if an accepted solution with this stake has an entry in the queue, its own or a new one, its answers are needed
    // then. A solution with more errors in its frame than BPP9000_PREDICTION_THRESHOLD (computor) or
    // BPP9000_PREDICTION_CANDIDATE_THRESHOLD (candidate) never answers, at any shift.
    // A new identity that is not a computor finds room while fewer than PREDICTION_MAX_CANDIDATES are in, else only
    // by evicting a candidate.
    bool needsAnswers(const m256i& publicKey, const score_engine::Rating& rating, bool isComputor, long long stake) const
    {
        const unsigned int threshold = isComputor ? BPP9000_PREDICTION_THRESHOLD : BPP9000_PREDICTION_CANDIDATE_THRESHOLD;
        if (rating.error > threshold)
        {
            return false;
        }
        if (find(publicKey) >= 0)
        {
            return true;
        }
        if (isComputor)
        {
            return count < MAX_NUMBER_OF_MINERS;
        }
        return count - computorsQualified < PREDICTION_MAX_CANDIDATES || evictionIndex(stake) >= 0;
    }

    // Records an accepted solution needsAnswers() agreed to. answers: the network's answer for each hour after baseHour,
    // the solution answers the first hour still open and no other. stake: QU above the deposit, added to a candidate's stake.
    // A new candidate that evicts a candidate reports it in eviction.
    PredictionEntry& recordSolution(const m256i& publicKey, const score_engine::Rating& rating, unsigned int tick, unsigned int solutionIndexInTick,
        long long nowMs, unsigned int baseHour, bool isComputor, long long stake, const unsigned char* answers,
        PredictionEviction* eviction = nullptr)
    {
        const unsigned int firstHour = firstOpenHourAt(nowMs);
        int index = find(publicKey);
        if (index < 0)
        {
            if (isComputor || count - computorsQualified < PREDICTION_MAX_CANDIDATES)
            {
                index = (int)count;
                count++;
                if (isComputor)
                {
                    computorsQualified++;
                }
            }
            else
            {
                index = evictionIndex(stake);
                ASSERT(index >= 0);
                if (eviction)
                {
                    eviction->evicted = true;
                    eviction->publicKey = entries[index].publicKey;
                    eviction->stake = entries[index].stake;
                }
            }
            PredictionEntry& created = entries[index];
            created.publicKey = publicKey;
            created.best = rating;
            created.bestTick = tick;
            created.firstHour = firstHour;
            created.entryTick = tick;
            created.entryIndexInTick = solutionIndexInTick;
            created.stake = 0;
            created.hours = 0;
            created.correct = 0;
            created.computor = isComputor;
            setMem(created.answers, sizeof(created.answers), PREDICTION_NO_ANSWER);
        }

        PredictionEntry& entry = entries[index];
        if (rating.isBetterThan(entry.best))
        {
            entry.best = rating;
            entry.bestTick = tick;
        }
        entry.solutionTick = tick;
        entry.solutionIndexInTick = solutionIndexInTick;
        if (!entry.computor)
        {
            entry.stake += stake;
        }

        // An hour whose deadline has passed keeps the answer it has.
        if (firstHour > baseHour && firstHour - baseHour <= PREDICTION_MAX_HOURS)
        {
            const unsigned int answerIndex = firstHour - baseHour - 1;
            entry.answers[answerIndex] = answers[answerIndex];
        }
        return entry;
    }

    // Hour an epoch ends at: Wednesday 12:00 UTC, the time the epoch transition waits for.
    static unsigned int epochEndHour(unsigned int epoch)
    {
        return (epoch + 1) * PREDICTION_HOURS_PER_EPOCH;
    }

    // Switches the epoch to counting hours if enough computors have entered the queue and more than
    // BPP9000_PREDICTION_SWITCH_CLOSE_HOURS hours are left before endHour. True if it switched now.
    // The last tick of an epoch has a tick time at or after endHour, so it never switches.
    bool trySwitch(unsigned int tick, long long nowMs, unsigned int endHour)
    {
        if (isSwitched() || computorsQualified < BPP9000_PREDICTION_SWITCH_COMPUTORS)
        {
            return false;
        }
        const unsigned long long hour = (unsigned long long)(nowMs / PREDICTION_MS_PER_HOUR);
        if (hour + BPP9000_PREDICTION_SWITCH_CLOSE_HOURS >= endHour)
        {
            return false;
        }
        switchTick = tick;
        switchFirstHour = firstOpenHourAt(nowMs);
        firstOpenHour = switchFirstHour;
        return true;
    }

    // True if the identity takes part in the hour: the hour's deadline lies after the switch and after the identity entered.
    bool participatesIn(const PredictionEntry& entry, unsigned int hour) const
    {
        return isSwitched() && hour >= switchFirstHour && hour >= entry.firstHour;
    }

    // Accuracy of an identity: correct calls * PREDICTION_ACCURACY_ONE / calls, 0 without a call.
    static unsigned int accuracy(const PredictionEntry& entry)
    {
        if (entry.hours == 0)
        {
            return 0;
        }
        return (unsigned int)entry.correct * PREDICTION_ACCURACY_ONE / entry.hours;
    }

    // Ranking key of an identity in the queue, lower is better: higher accuracy, then more counted hours, which is
    // the earlier entry since every hour after an identity's entry is counted for it.
    static unsigned int rankingKey(const PredictionEntry& entry)
    {
        return ((PREDICTION_ACCURACY_ONE - accuracy(entry)) << 8) | (0xFFU - entry.hours);
    }

    // Key an identity competes for a seat with: its ranking key, PREDICTION_NO_RANKING_KEY for a candidate with fewer
    // than BPP9000_PREDICTION_MIN_CALLS calls.
    static unsigned int seatKey(const PredictionEntry& entry)
    {
        if (!entry.computor && entry.hours < BPP9000_PREDICTION_MIN_CALLS)
        {
            return PREDICTION_NO_RANKING_KEY;
        }
        return rankingKey(entry);
    }

    // Counts an hour whose target is known. Returns how many identities it was counted for.
    unsigned int countHour(unsigned int hour, unsigned int baseHour, unsigned char target)
    {
        if (hour <= baseHour || hour - baseHour > PREDICTION_MAX_HOURS)
        {
            return 0;
        }
        const unsigned int answerIndex = hour - baseHour - 1;
        unsigned int counted = 0;
        for (unsigned int i = 0; i < count; i++)
        {
            PredictionEntry& entry = entries[i];
            if (participatesIn(entry, hour))
            {
                entry.hours++;
                if (entry.answers[answerIndex] == target)
                {
                    entry.correct++;
                }
                counted++;
            }
        }
        return counted;
    }

    // Closes the first open hour if its deadline has passed. True if it closed one; hour is that hour.
    bool closeNextHour(long long nowMs, unsigned int& hour)
    {
        if (!isSwitched() || nowMs <= deadlineMs(firstOpenHour))
        {
            return false;
        }
        hour = firstOpenHour;
        firstOpenHour++;
        return true;
    }

    // Digest of what the ranking and the stakes depend on.
    unsigned int digest() const
    {
        KangarooTwelveStream stream;
        stream.init();
        stream.update(&switchTick, sizeof(switchTick));
        stream.update(&switchFirstHour, sizeof(switchFirstHour));
        for (unsigned int i = 0; i < count; i++)
        {
            const PredictionEntry& entry = entries[i];
            stream.update(&entry.publicKey, sizeof(entry.publicKey));
            stream.update(&entry.hours, sizeof(entry.hours));
            stream.update(&entry.correct, sizeof(entry.correct));
            stream.update(&entry.entryTick, sizeof(entry.entryTick));
            stream.update(&entry.entryIndexInTick, sizeof(entry.entryIndexInTick));
            stream.update(&entry.stake, sizeof(entry.stake));
        }
        unsigned char streamDigest[32];
        stream.finalize(streamDigest);
        unsigned int result = 0;
        copyMem(&result, streamDigest, sizeof(result));
        return result;
    }

    // Keeps digest() as the digest to fold into the mining digest now.
    unsigned int updateFoldedDigest()
    {
        foldedDigest = digest();
        return foldedDigest;
    }
};
