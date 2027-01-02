#define NO_UEFI

#include "gtest/gtest.h"

#include "../src/public_settings.h"
#include "../src/mining/prediction_phase.h"
#include "../src/platform/time.h"

#include <memory>
#include <vector>

static constexpr unsigned int TEST_EPOCH = 241;
// First hour of the epoch, and the hour it ends at. Hour 0 of the series is the start of epoch 0.
static constexpr unsigned int EPOCH_HOUR = PREDICTION_HOURS_PER_EPOCH * TEST_EPOCH;
static constexpr unsigned int END_HOUR = EPOCH_HOUR + PREDICTION_HOURS_PER_EPOCH;
static constexpr unsigned int BASE_HOUR = EPOCH_HOUR;

static m256i key(unsigned long long n)
{
    m256i k = m256i::zero();
    k.m256i_u64[0] = n + 1;
    return k;
}

static long long msAt(unsigned int hour, long long minutes = 0)
{
    return (long long)hour * PREDICTION_MS_PER_HOUR + minutes * 60000;
}

static score_engine::Rating rating(unsigned int error, unsigned int shift)
{
    score_engine::Rating r;
    r.error = error;
    r.shift = shift;
    return r;
}

static std::vector<unsigned char> answersOf(unsigned char value)
{
    return std::vector<unsigned char>(PREDICTION_MAX_HOURS, value);
}

static std::unique_ptr<PredictionPhase> makePhase()
{
    auto phase = std::make_unique<PredictionPhase>();
    phase->reset();
    return phase;
}

// Enters identities first, first + 1, ... as computors in ticks 1000, 1001, ..., each answering `answer` for the first
// hour still open at nowMs.
static void qualifyComputors(PredictionPhase& phase, unsigned int first, unsigned int number, long long nowMs, unsigned char answer)
{
    const std::vector<unsigned char> answers = answersOf(answer);
    for (unsigned int i = 0; i < number; i++)
    {
        const score_engine::Rating r = rating(BPP9000_PREDICTION_THRESHOLD, 0);
        ASSERT_TRUE(phase.needsAnswers(key(first + i), r, true, 0));
        phase.recordSolution(key(first + i), r, 1000 + i, 0, nowMs, BASE_HOUR, true, 0, answers.data());
    }
}

// Enters identities first, first + 1, ... that are not computors in ticks 1000, 1001, ..., with no stake, each answering
// `answer` for the first hour still open at nowMs.
static void qualifyCandidates(PredictionPhase& phase, unsigned int first, unsigned int number, long long nowMs, unsigned char answer)
{
    const std::vector<unsigned char> answers = answersOf(answer);
    for (unsigned int i = 0; i < number; i++)
    {
        const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
        ASSERT_TRUE(phase.needsAnswers(key(first + i), r, false, 0));
        phase.recordSolution(key(first + i), r, 1000 + i, 0, nowMs, BASE_HOUR, false, 0, answers.data());
    }
}

// Index of the answer for an hour in an entry's answer table.
static unsigned int answerIndex(unsigned int hour)
{
    return hour - BASE_HOUR - 1;
}

TEST(TestPredictionPhase, DeadlineIsTheLastInstantForTheHour)
{
    const unsigned int hour = EPOCH_HOUR + 10;
    EXPECT_EQ(PredictionPhase::deadlineMs(hour), msAt(hour) - PREDICTION_DEADLINE_MS - 1);
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(PredictionPhase::deadlineMs(hour)), hour);
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(PredictionPhase::deadlineMs(hour) + 1), hour + 1);
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(PredictionPhase::deadlineMs(hour) - 1), hour);
}

TEST(TestPredictionPhase, DeadlineAtOneHourClosesAtTheStartOfTheHourBefore)
{
    // Predicted hour 11:00: 09:59:59.999 still answers it, 10:00:00.000 is too late.
    const unsigned int hour = EPOCH_HOUR + 11;
    EXPECT_EQ(BPP9000_PREDICTION_DEADLINE_SEC, BTC_FEED_PERIOD_SEC);
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(msAt(hour - 1) - 1), hour);
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(msAt(hour - 1)), hour + 1);
}

TEST(TestPredictionPhase, QualifyingNeedsTheThreshold)
{
    auto phase = makePhase();
    EXPECT_FALSE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 1, 0), false, 0));
    EXPECT_TRUE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), false, 0));
    // The threshold holds in every frame: a later frame does not qualify by itself.
    EXPECT_FALSE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 1, 1), false, 0));
    EXPECT_FALSE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 500, 7), false, 0));
    EXPECT_TRUE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 7), false, 0));
    EXPECT_FALSE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_THRESHOLD + 1, 0), true, 0));
    EXPECT_TRUE(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_THRESHOLD, 0), true, 0));
    // A computor is held to its own threshold, not to the candidate one.
    EXPECT_EQ(phase->needsAnswers(key(1), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 1, 0), true, 0),
        BPP9000_PREDICTION_CANDIDATE_THRESHOLD < BPP9000_PREDICTION_THRESHOLD);
    EXPECT_FALSE(phase->needsAnswers(key(1), rating(score_engine::Rating::INVALID_ERROR, 0), true, 0));
    EXPECT_EQ(phase->count, 0u);
}

TEST(TestPredictionPhase, ACandidateSolutionAboveItsThresholdNeverUpdatesItsAnswers)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const m256i id = key(1000);
    const std::vector<unsigned char> up = answersOf(1);
    ASSERT_TRUE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), false, 0));
    phase->recordSolution(id, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), 1000, 0, nowMs, BASE_HOUR, false, 0, up.data());
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));

    EXPECT_FALSE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 1, 0), false, 0));
    EXPECT_FALSE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD + 1, 9), false, 0));
    EXPECT_TRUE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), false, 0));
}

TEST(TestPredictionPhase, SwitchNeedsEnoughComputors)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS - 1, nowMs, 1);
    EXPECT_FALSE(phase->trySwitch(2000, nowMs, END_HOUR));

    // A candidate qualifies but is not counted for the switch.
    const std::vector<unsigned char> answers = answersOf(1);
    phase->recordSolution(key(5000), rating(100, 3), 1500, 0, nowMs, BASE_HOUR, false, 0, answers.data());
    EXPECT_FALSE(phase->trySwitch(2000, nowMs, END_HOUR));
    EXPECT_FALSE(phase->isSwitched());

    qualifyComputors(*phase, 6000, 1, nowMs, 1);
    EXPECT_EQ(phase->computorsQualified, BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    EXPECT_TRUE(phase->isSwitched());
    EXPECT_EQ(phase->switchFirstHour, PredictionPhase::firstOpenHourAt(nowMs));
    // Only once.
    EXPECT_FALSE(phase->trySwitch(2001, nowMs, END_HOUR));
    EXPECT_EQ(phase->switchTick, 2000u);
}

TEST(TestPredictionPhase, CandidatesLeaveRoomForEveryComputor)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);
    EXPECT_EQ(phase->count, PREDICTION_MAX_CANDIDATES);
    EXPECT_EQ(phase->computorsQualified, 0u);

    // No room for another candidate, a candidate already in still improves.
    EXPECT_FALSE(phase->needsAnswers(key(200000), r, false, 0));
    EXPECT_TRUE(phase->needsAnswers(key(100000), rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD - 1, 0), false, 0));

    // Every computor finds room.
    qualifyComputors(*phase, 0, NUMBER_OF_COMPUTORS, nowMs, 1);
    EXPECT_EQ(phase->count, (unsigned int)MAX_NUMBER_OF_MINERS);
    EXPECT_EQ(phase->computorsQualified, (unsigned int)NUMBER_OF_COMPUTORS);
    EXPECT_TRUE(phase->isValid());
    EXPECT_FALSE(phase->needsAnswers(key(200000), r, false, 0));
}

TEST(TestPredictionPhase, CandidatesFillingTheTableFirstDoNotStopTheSwitch)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);
    EXPECT_FALSE(phase->trySwitch(2000, nowMs, END_HOUR));

    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    EXPECT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    EXPECT_TRUE(phase->isSwitched());
}

TEST(TestPredictionPhase, AFullQueueEvictsTheLastCandidateForABetOneStepAbove)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);

    // Every candidate has accuracy 0, so the latest entry is the last one in the queue order.
    const m256i victim = key(100000 + PREDICTION_MAX_CANDIDATES - 1);
    const int victimIndex = phase->find(victim);
    ASSERT_GE(victimIndex, 0);
    phase->entries[victimIndex].stake = 5 * BPP9000_PREDICTION_STAKE_STEP;

    // One correct call ranks a candidate before every one with accuracy 0, with no stake.
    const m256i ahead = key(100005);
    const int aheadIndex = phase->find(ahead);
    ASSERT_GE(aheadIndex, 0);
    phase->entries[aheadIndex].hours = 1;
    phase->entries[aheadIndex].correct = 1;

    // Only a stake at least one step above the last one's evicts. The score does not count.
    const m256i newcomer = key(200000);
    const long long enough = 6 * BPP9000_PREDICTION_STAKE_STEP;
    EXPECT_FALSE(phase->needsAnswers(newcomer, rating(0, 0), false, enough - 1));
    ASSERT_TRUE(phase->needsAnswers(newcomer, r, false, enough));

    const unsigned int count = phase->count;
    const std::vector<unsigned char> down = answersOf(0);
    PredictionEviction eviction;
    eviction.evicted = false;
    const PredictionEntry& entry = phase->recordSolution(newcomer, r, 900000, 3, nowMs, BASE_HOUR, false, enough, down.data(), &eviction);
    EXPECT_TRUE(eviction.evicted);
    EXPECT_TRUE(eviction.publicKey == victim);
    EXPECT_EQ(eviction.stake, 5 * BPP9000_PREDICTION_STAKE_STEP);
    EXPECT_EQ(phase->count, count);
    EXPECT_EQ(phase->computorsQualified, BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_LT(phase->find(victim), 0);
    EXPECT_EQ(phase->find(newcomer), victimIndex);
    EXPECT_EQ(phase->find(ahead), aheadIndex);

    // The newcomer starts from nothing, with its own stake and entry time.
    EXPECT_EQ(entry.hours, 0);
    EXPECT_EQ(entry.correct, 0);
    EXPECT_FALSE(entry.computor);
    EXPECT_EQ(entry.stake, enough);
    EXPECT_EQ(entry.entryTick, 900000u);
    EXPECT_EQ(entry.entryIndexInTick, 3u);
    EXPECT_EQ(entry.firstHour, PredictionPhase::firstOpenHourAt(nowMs));
    EXPECT_EQ(entry.answers[answerIndex(entry.firstHour)], 0);
    EXPECT_TRUE(phase->isValid());

    // The evicted candidate comes back as a new one, again only by evicting. The newcomer, the latest entry, is now
    // the last one.
    EXPECT_FALSE(phase->needsAnswers(victim, r, false, enough + BPP9000_PREDICTION_STAKE_STEP - 1));
    EXPECT_TRUE(phase->needsAnswers(victim, r, false, enough + BPP9000_PREDICTION_STAKE_STEP));
}

TEST(TestPredictionPhase, TheLowestAccuracyIsEvictedWhateverTheStakes)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);
    for (unsigned int i = 0; i < phase->count; i++)
    {
        phase->entries[i].hours = 100;
        phase->entries[i].correct = 60;
        phase->entries[i].stake = 10 * BPP9000_PREDICTION_STAKE_STEP;
    }

    // An equal accuracy with no stake is not the last one.
    const m256i noStake = key(100008);
    const int noStakeIndex = phase->find(noStake);
    ASSERT_GE(noStakeIndex, 0);
    phase->entries[noStakeIndex].stake = 0;

    // The lowest accuracy, though it entered first: the last one in the queue order.
    const m256i victim = key(100000);
    const int victimIndex = phase->find(victim);
    ASSERT_GE(victimIndex, 0);
    phase->entries[victimIndex].correct = 59;

    const m256i newcomer = key(200000);
    EXPECT_FALSE(phase->needsAnswers(newcomer, r, false, BPP9000_PREDICTION_STAKE_STEP));
    ASSERT_TRUE(phase->needsAnswers(newcomer, r, false, 11 * BPP9000_PREDICTION_STAKE_STEP));

    const std::vector<unsigned char> up = answersOf(1);
    PredictionEviction eviction;
    eviction.evicted = false;
    phase->recordSolution(newcomer, r, 900000, 0, nowMs, BASE_HOUR, false, 11 * BPP9000_PREDICTION_STAKE_STEP, up.data(), &eviction);
    ASSERT_TRUE(eviction.evicted);
    EXPECT_TRUE(eviction.publicKey == victim);
    EXPECT_EQ(eviction.stake, 10 * BPP9000_PREDICTION_STAKE_STEP);
    EXPECT_LT(phase->find(victim), 0);
    EXPECT_EQ(phase->find(newcomer), victimIndex);
    EXPECT_EQ(phase->find(noStake), noStakeIndex);
    EXPECT_TRUE(phase->isValid());
}

TEST(TestPredictionPhase, ComputorsAreNeverEvicted)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
    qualifyComputors(*phase, 0, NUMBER_OF_COMPUTORS, nowMs, 1);
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);

    // Computors have accuracy 0 and no stake too, still only a candidate can be the last one.
    EXPECT_FALSE(phase->needsAnswers(key(200000), r, false, BPP9000_PREDICTION_STAKE_STEP - 1));

    const std::vector<unsigned char> up = answersOf(1);
    PredictionEviction eviction;
    eviction.evicted = false;
    ASSERT_TRUE(phase->needsAnswers(key(200000), r, false, BPP9000_PREDICTION_STAKE_STEP));
    phase->recordSolution(key(200000), r, 900000, 0, nowMs, BASE_HOUR, false, BPP9000_PREDICTION_STAKE_STEP, up.data(), &eviction);
    ASSERT_TRUE(eviction.evicted);
    EXPECT_FALSE(phase->entries[phase->find(key(200000))].computor);
    for (unsigned int c = 0; c < NUMBER_OF_COMPUTORS; c++)
    {
        EXPECT_GE(phase->find(key(c)), 0) << "computor " << c;
    }
    EXPECT_EQ(phase->computorsQualified, (unsigned int)NUMBER_OF_COMPUTORS);
    EXPECT_TRUE(phase->isValid());
}

TEST(TestPredictionPhase, OfEqualAccuracyTheLaterEntryIsEvicted)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    // Candidate i entered in tick 1000 + i: the last one entered latest.
    qualifyCandidates(*phase, 100000, PREDICTION_MAX_CANDIDATES, nowMs, 1);
    const std::vector<unsigned char> up = answersOf(1);
    const score_engine::Rating r = rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0);
    PredictionEviction eviction;
    eviction.evicted = false;
    phase->recordSolution(key(200000), r, 5000, 0, nowMs, BASE_HOUR, false, BPP9000_PREDICTION_STAKE_STEP, up.data(), &eviction);
    ASSERT_TRUE(eviction.evicted);
    EXPECT_TRUE(eviction.publicKey == key(100000 + PREDICTION_MAX_CANDIDATES - 1));

    // Two candidates that entered in the same latest tick: the later place in the tick goes first, then the earlier one.
    PredictionEntry& earlier = phase->entries[phase->find(key(100010))];
    earlier.entryTick = 900000;
    earlier.entryIndexInTick = 4;
    PredictionEntry& later = phase->entries[phase->find(key(100020))];
    later.entryTick = 900000;
    later.entryIndexInTick = 7;
    eviction.evicted = false;
    phase->recordSolution(key(200001), r, 5001, 0, nowMs, BASE_HOUR, false, BPP9000_PREDICTION_STAKE_STEP, up.data(), &eviction);
    ASSERT_TRUE(eviction.evicted);
    EXPECT_TRUE(eviction.publicKey == key(100020));
    eviction.evicted = false;
    phase->recordSolution(key(200002), r, 5002, 0, nowMs, BASE_HOUR, false, BPP9000_PREDICTION_STAKE_STEP, up.data(), &eviction);
    ASSERT_TRUE(eviction.evicted);
    EXPECT_TRUE(eviction.publicKey == key(100010));
    EXPECT_TRUE(phase->isValid());
}

TEST(TestPredictionPhase, ACandidateStakeGrowsWithEveryAcceptedSolutionAComputorStakesNothing)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const std::vector<unsigned char> up = answersOf(1);
    const m256i candidate = key(100000);
    const m256i computor = key(0);

    phase->recordSolution(candidate, rating(4000, 0), 1000, 2, nowMs, BASE_HOUR, false, 3 * BPP9000_PREDICTION_STAKE_STEP, up.data());
    phase->recordSolution(candidate, rating(4100, 0), 1001, 0, nowMs, BASE_HOUR, false, 0, up.data());
    const PredictionEntry& entry = phase->recordSolution(candidate, rating(3900, 0), 1005, 1, nowMs + PREDICTION_MS_PER_HOUR,
        BASE_HOUR, false, 2 * BPP9000_PREDICTION_STAKE_STEP, up.data());
    EXPECT_EQ(entry.stake, 5 * BPP9000_PREDICTION_STAKE_STEP);
    // Updates and raises keep the entry time.
    EXPECT_EQ(entry.entryTick, 1000u);
    EXPECT_EQ(entry.entryIndexInTick, 2u);
    EXPECT_EQ(entry.solutionTick, 1005u);

    const PredictionEntry& computorEntry = phase->recordSolution(computor, rating(4000, 0), 1002, 0, nowMs, BASE_HOUR, true,
        4 * BPP9000_PREDICTION_STAKE_STEP, up.data());
    EXPECT_EQ(computorEntry.stake, 0);
    EXPECT_TRUE(phase->isValid());
}

TEST(TestPredictionPhase, NoSwitchInTheLastHoursOfTheEpoch)
{
    auto closed = makePhase();
    const long long closedMs = msAt(EPOCH_HOUR + PREDICTION_HOURS_PER_EPOCH - BPP9000_PREDICTION_SWITCH_CLOSE_HOURS);
    qualifyComputors(*closed, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, closedMs, 1);
    EXPECT_FALSE(closed->trySwitch(2000, closedMs, END_HOUR));

    auto open = makePhase();
    const long long openMs = closedMs - 1;
    qualifyComputors(*open, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, openMs, 1);
    EXPECT_TRUE(open->trySwitch(2000, openMs, END_HOUR));
}

TEST(TestPredictionPhase, EpochEndHourIsTheHourOfTheEpochTransition)
{
    EXPECT_EQ(PredictionPhase::epochEndHour(TEST_EPOCH), END_HOUR);
    // Hour 0 is 2022-04-13 12:00 UTC; an epoch ends on day 738570 + epoch * 7 of dayIndex(), at 12:00.
    const int dayOfHourZero = dayIndex(22, 4, 13);
    for (unsigned int epoch = 239; epoch < 244; epoch++)
    {
        const int endDay = 738570 + (int)epoch * 7;
        EXPECT_EQ(PredictionPhase::epochEndHour(epoch), (unsigned int)((endDay - dayOfHourZero) * 24));
    }
}

TEST(TestPredictionPhase, NoSwitchAtOrAfterTheEpochEnd)
{
    // The last tick of an epoch has a tick time at or after the end hour; a late epoch transition has more of them.
    const long long times[] = { msAt(END_HOUR), msAt(END_HOUR) + 1, msAt(END_HOUR, 30), msAt(END_HOUR + 1), msAt(END_HOUR + 200) };
    for (const long long lateMs : times)
    {
        auto phase = makePhase();
        qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, lateMs, 1);
        EXPECT_FALSE(phase->trySwitch(2000, lateMs, END_HOUR));
        EXPECT_FALSE(phase->isSwitched());
    }

    // The same instants are open for the epoch after.
    auto next = makePhase();
    qualifyComputors(*next, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, msAt(END_HOUR), 1);
    EXPECT_TRUE(next->trySwitch(2000, msAt(END_HOUR), PredictionPhase::epochEndHour(TEST_EPOCH + 1)));
}

TEST(TestPredictionPhase, EveryAcceptedSolutionAnswersOnlyTheFirstOpenHour)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const unsigned int open = PredictionPhase::firstOpenHourAt(nowMs);
    const m256i id = key(0);
    const std::vector<unsigned char> up = answersOf(1);
    const std::vector<unsigned char> down = answersOf(0);

    ASSERT_TRUE(phase->needsAnswers(id, rating(3000, 0), true, 0));
    const PredictionEntry& entry = phase->recordSolution(id, rating(3000, 0), 1000, 0, nowMs, BASE_HOUR, true, 0, up.data());
    EXPECT_EQ(entry.answers[answerIndex(open)], 1);
    EXPECT_EQ(entry.answers[answerIndex(open) - 1], PREDICTION_NO_ANSWER);
    EXPECT_EQ(entry.answers[answerIndex(open) + 1], PREDICTION_NO_ANSWER);
    EXPECT_EQ(entry.answers[PREDICTION_MAX_HOURS - 1], PREDICTION_NO_ANSWER);

    // A weaker solution answers too, also before the switch, and the best rating stays.
    ASSERT_TRUE(phase->needsAnswers(id, rating(3200, 0), true, 0));
    phase->recordSolution(id, rating(3200, 0), 1001, 2, nowMs, BASE_HOUR, true, 0, down.data());
    EXPECT_EQ(entry.best.error, 3000u);
    EXPECT_EQ(entry.bestTick, 1000u);
    EXPECT_EQ(entry.solutionTick, 1001u);
    EXPECT_EQ(entry.solutionIndexInTick, 2u);
    EXPECT_EQ(entry.answers[answerIndex(open)], 0);

    qualifyComputors(*phase, 1, BPP9000_PREDICTION_SWITCH_COMPUTORS - 1, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));

    // A better solution an hour later answers the next hour, the hour before keeps its answer.
    ASSERT_TRUE(phase->needsAnswers(id, rating(2900, 0), true, 0));
    phase->recordSolution(id, rating(2900, 0), 2001, 5, nowMs + PREDICTION_MS_PER_HOUR, BASE_HOUR, true, 0, up.data());
    EXPECT_EQ(entry.best.error, 2900u);
    EXPECT_EQ(entry.bestTick, 2001u);
    EXPECT_EQ(entry.answers[answerIndex(open)], 0);
    EXPECT_EQ(entry.answers[answerIndex(open) + 1], 1);
    EXPECT_EQ(entry.answers[answerIndex(open) + 2], PREDICTION_NO_ANSWER);
    EXPECT_EQ(entry.entryTick, 1000u);
    EXPECT_EQ(phase->count, BPP9000_PREDICTION_SWITCH_COMPUTORS);
}

TEST(TestPredictionPhase, ASolutionForAnHourOutsideTheAnswerTableAnswersNothing)
{
    auto phase = makePhase();
    const std::vector<unsigned char> up = answersOf(1);
    // The first open hour is the base hour itself, then the hour after the table.
    const PredictionEntry& early = phase->recordSolution(key(0), rating(3000, 0), 1000, 0, PredictionPhase::deadlineMs(BASE_HOUR),
        BASE_HOUR, true, 0, up.data());
    const PredictionEntry& late = phase->recordSolution(key(1), rating(3000, 0), 1001, 0,
        PredictionPhase::deadlineMs(BASE_HOUR + PREDICTION_MAX_HOURS + 1), BASE_HOUR, true, 0, up.data());
    for (unsigned int i = 0; i < PREDICTION_MAX_HOURS; i++)
    {
        EXPECT_EQ(early.answers[i], PREDICTION_NO_ANSWER);
        EXPECT_EQ(late.answers[i], PREDICTION_NO_ANSWER);
    }
}

TEST(TestPredictionPhase, AComputorSolutionAboveTheThresholdNeverAnswers)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    const m256i id = key(0);
    const std::vector<unsigned char> up = answersOf(1);

    ASSERT_TRUE(phase->needsAnswers(id, rating(3000, 0), true, 0));
    phase->recordSolution(id, rating(3000, 0), 1000, 0, nowMs, BASE_HOUR, true, 0, up.data());

    // Before the switch: a later frame is the better rating, but not with too many errors in that frame.
    EXPECT_FALSE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_THRESHOLD + 1, 2), true, 0));
    EXPECT_TRUE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_THRESHOLD, 2), true, 0));

    qualifyComputors(*phase, 1, BPP9000_PREDICTION_SWITCH_COMPUTORS - 1, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));

    // After the switch: neither a first-frame solution nor a later-frame one above the threshold answers.
    EXPECT_FALSE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_THRESHOLD + 1, 0), true, 0));
    EXPECT_FALSE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_THRESHOLD + 1, 9), true, 0));
    EXPECT_FALSE(phase->needsAnswers(id, rating(score_engine::Rating::INVALID_ERROR, 0), true, 0));
    EXPECT_TRUE(phase->needsAnswers(id, rating(BPP9000_PREDICTION_THRESHOLD, 0), true, 0));

    // The refused solutions left the entry as it was.
    const int index = phase->find(id);
    ASSERT_GE(index, 0);
    EXPECT_EQ(phase->entries[index].best.error, 3000u);
    EXPECT_EQ(phase->entries[index].solutionTick, 1000u);
    EXPECT_EQ(phase->entries[index].answers[answerIndex(PredictionPhase::firstOpenHourAt(nowMs))], 1);
}

TEST(TestPredictionPhase, SolutionAfterTheDeadlineAnswersTheNextHour)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long earlyMs = PredictionPhase::deadlineMs(hour);
    const unsigned int identities = BPP9000_PREDICTION_SWITCH_COMPUTORS + 3;
    qualifyComputors(*phase, 0, identities, earlyMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, earlyMs, END_HOUR));
    EXPECT_EQ(phase->switchFirstHour, hour);

    // One instant late for `hour`: the answer for it stays, the solution answers the next hour.
    const std::vector<unsigned char> down = answersOf(0);
    const PredictionEntry& entry = phase->recordSolution(key(0), rating(100, 0), 2001, 0, earlyMs + 1, BASE_HOUR, true, 0, down.data());
    EXPECT_EQ(entry.answers[answerIndex(hour)], 1);
    EXPECT_EQ(entry.answers[answerIndex(hour + 1)], 0);

    EXPECT_EQ(phase->countHour(hour, BASE_HOUR, 1), identities);
    EXPECT_EQ(entry.hours, 1);
    EXPECT_EQ(entry.correct, 1);
    EXPECT_EQ(phase->countHour(hour + 1, BASE_HOUR, 1), identities);
    EXPECT_EQ(entry.hours, 2);
    EXPECT_EQ(entry.correct, 1);
    // An identity that sent no solution for the next hour fails it.
    EXPECT_EQ(phase->entries[1].hours, 2);
    EXPECT_EQ(phase->entries[1].correct, 1);
}

TEST(TestPredictionPhase, HoursBeforeTheSwitchOrBeforeQualifyingAreNotCounted)
{
    auto phase = makePhase();
    const unsigned int switchHour = EPOCH_HOUR + 6;
    const long long switchMs = PredictionPhase::deadlineMs(switchHour);

    // Nothing is counted before the switch.
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS - 1, switchMs, 1);
    EXPECT_EQ(phase->countHour(switchHour, BASE_HOUR, 1), 0u);

    qualifyComputors(*phase, 1000, 1, switchMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, switchMs, END_HOUR));
    // The hour before the first counted one.
    EXPECT_EQ(phase->countHour(switchHour - 1, BASE_HOUR, 1), 0u);

    // A late identity is counted from the first hour its own deadline allows.
    const unsigned int lateHour = switchHour + 3;
    const std::vector<unsigned char> up = answersOf(1);
    const m256i late = key(9000);
    ASSERT_TRUE(phase->needsAnswers(late, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), false, 0));
    const PredictionEntry& lateEntry = phase->recordSolution(late, rating(BPP9000_PREDICTION_CANDIDATE_THRESHOLD, 0), 2100, 0,
        PredictionPhase::deadlineMs(lateHour), BASE_HOUR, false, 0, up.data());
    EXPECT_FALSE(phase->participatesIn(lateEntry, lateHour - 1));
    EXPECT_TRUE(phase->participatesIn(lateEntry, lateHour));

    EXPECT_EQ(phase->countHour(switchHour, BASE_HOUR, 1), BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_EQ(lateEntry.hours, 0);
    EXPECT_EQ(phase->countHour(lateHour, BASE_HOUR, 0), BPP9000_PREDICTION_SWITCH_COMPUTORS + 1);
    EXPECT_EQ(lateEntry.hours, 1);
    EXPECT_EQ(lateEntry.correct, 0);

    // Hours outside the epoch's range are counted for nobody.
    EXPECT_EQ(phase->countHour(BASE_HOUR, BASE_HOUR, 1), 0u);
    EXPECT_EQ(phase->countHour(BASE_HOUR + PREDICTION_MAX_HOURS + 1, BASE_HOUR, 1), 0u);
}

TEST(TestPredictionPhase, HoursBetweenQualifyingAndTheSwitchAreNotCounted)
{
    auto phase = makePhase();
    const unsigned int earlyHour = EPOCH_HOUR + 3;
    const unsigned int switchHour = EPOCH_HOUR + 9;
    const std::vector<unsigned char> up = answersOf(1);

    // One identity qualifies six hours before the switch.
    const m256i early = key(7000);
    const PredictionEntry& earlyEntry = phase->recordSolution(early, rating(BPP9000_PREDICTION_THRESHOLD, 0), 1900, 0,
        PredictionPhase::deadlineMs(earlyHour), BASE_HOUR, true, 0, up.data());
    EXPECT_EQ(earlyEntry.firstHour, earlyHour);
    EXPECT_EQ(phase->computorsQualified, 1u);

    const long long switchMs = PredictionPhase::deadlineMs(switchHour);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS - 1, switchMs, 1);
    EXPECT_EQ(phase->computorsQualified, BPP9000_PREDICTION_SWITCH_COMPUTORS);
    ASSERT_TRUE(phase->trySwitch(2000, switchMs, END_HOUR));
    EXPECT_EQ(phase->switchFirstHour, switchHour);

    for (unsigned int hour = earlyHour; hour < switchHour; hour++)
    {
        EXPECT_FALSE(phase->participatesIn(earlyEntry, hour));
        EXPECT_EQ(phase->countHour(hour, BASE_HOUR, 1), 0u);
    }
    EXPECT_EQ(earlyEntry.hours, 0);
    // The early solution answered its own hour only, the first counted hour needs a solution of its own.
    EXPECT_EQ(phase->countHour(switchHour, BASE_HOUR, 1), BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_EQ(earlyEntry.hours, 1);
    EXPECT_EQ(earlyEntry.correct, 0);
}

TEST(TestPredictionPhase, FirstAndLastHourOfTheAnswerTableAreCounted)
{
    auto phase = makePhase();
    // Up for the first and the last hour, down for the hours between.
    std::vector<unsigned char> answers = answersOf(0);
    answers[0] = 1;
    answers[PREDICTION_MAX_HOURS - 1] = 1;
    const long long nowMs = PredictionPhase::deadlineMs(BASE_HOUR + 1);
    const m256i first = key(0);
    for (unsigned int i = 0; i < BPP9000_PREDICTION_SWITCH_COMPUTORS; i++)
    {
        phase->recordSolution(key(i), rating(BPP9000_PREDICTION_THRESHOLD, 0), 1000 + i, 0, nowMs, BASE_HOUR, true, 0, answers.data());
    }
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    ASSERT_EQ(phase->switchFirstHour, BASE_HOUR + 1);
    const PredictionEntry& entry = phase->entries[phase->find(first)];

    EXPECT_EQ(phase->countHour(BASE_HOUR + 1, BASE_HOUR, 1), BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_EQ(entry.hours, 1);
    EXPECT_EQ(entry.correct, 1);
    // No solution answered the second hour: a failure.
    EXPECT_EQ(phase->countHour(BASE_HOUR + 2, BASE_HOUR, 1), BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_EQ(entry.hours, 2);
    EXPECT_EQ(entry.correct, 1);
    // A solution in the hour before the last hour's deadline answers it.
    phase->recordSolution(first, rating(BPP9000_PREDICTION_THRESHOLD, 0), 3000, 0, PredictionPhase::deadlineMs(BASE_HOUR + PREDICTION_MAX_HOURS),
        BASE_HOUR, true, 0, answers.data());
    EXPECT_EQ(phase->countHour(BASE_HOUR + PREDICTION_MAX_HOURS, BASE_HOUR, 1), BPP9000_PREDICTION_SWITCH_COMPUTORS);
    EXPECT_EQ(entry.hours, 3);
    EXPECT_EQ(entry.correct, 2);
}

TEST(TestPredictionPhase, ALoadedStateWithATooLargeCountIsNotValid)
{
    auto phase = makePhase();
    EXPECT_TRUE(phase->isValid());
    phase->count = MAX_NUMBER_OF_MINERS;
    EXPECT_TRUE(phase->isValid());
    phase->count = MAX_NUMBER_OF_MINERS + 1;
    EXPECT_FALSE(phase->isValid());
    phase->count = 0xFFFFFFFFU;
    EXPECT_FALSE(phase->isValid());
}

TEST(TestPredictionPhase, ALoadedStateWithCountersNoNodeWritesIsNotValid)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long nowMs = PredictionPhase::deadlineMs(hour);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS + 3, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    phase->countHour(hour, BASE_HOUR, 1);
    unsigned int closed = 0;
    ASSERT_TRUE(phase->closeNextHour(nowMs + 1, closed));
    EXPECT_TRUE(phase->isValid());

    PredictionEntry& entry = phase->entries[3];
    // More correct hours than counted hours.
    entry.correct = 2;
    EXPECT_FALSE(phase->isValid());
    entry.correct = 1;
    EXPECT_TRUE(phase->isValid());

    // The most hours an epoch can count, and one more. Above 255 correct hours the ranking key would wrap.
    entry.hours = (unsigned short)PREDICTION_MAX_HOURS;
    entry.correct = (unsigned short)PREDICTION_MAX_HOURS;
    EXPECT_TRUE(phase->isValid());
    entry.hours = (unsigned short)(PREDICTION_MAX_HOURS + 1);
    EXPECT_FALSE(phase->isValid());
    entry.hours = 1;
    entry.correct = 1;

    // An entry past count is not looked at.
    phase->entries[phase->count].correct = 5;
    EXPECT_TRUE(phase->isValid());

    phase->computorsQualified = phase->count + 1;
    EXPECT_FALSE(phase->isValid());
    phase->computorsQualified = phase->count;

    // The computor flags must add up to computorsQualified.
    entry.computor = false;
    EXPECT_FALSE(phase->isValid());
    entry.computor = true;
    EXPECT_TRUE(phase->isValid());

    // A computor stakes nothing, a stake is never negative.
    entry.stake = 1;
    EXPECT_FALSE(phase->isValid());
    entry.stake = 0;
    EXPECT_TRUE(phase->isValid());
    phase->entries[0].computor = false;
    phase->computorsQualified--;
    phase->entries[0].stake = BPP9000_PREDICTION_STAKE_STEP;
    EXPECT_TRUE(phase->isValid());
    phase->entries[0].stake = -1;
    EXPECT_FALSE(phase->isValid());
    phase->entries[0].stake = 0;
    phase->entries[0].computor = true;
    phase->computorsQualified++;
    EXPECT_TRUE(phase->isValid());

    phase->firstOpenHour = phase->switchFirstHour - 1;
    EXPECT_FALSE(phase->isValid());
}

TEST(TestPredictionPhase, PredictionTickTimeIsTheLaterOfTickTimeAndStamp)
{
    EXPECT_EQ(PredictionPhase::laterTimeMs(1000, 5000), 5000);
    EXPECT_EQ(PredictionPhase::laterTimeMs(5000, 1000), 5000);
    EXPECT_EQ(PredictionPhase::laterTimeMs(5000, 5000), 5000);
    EXPECT_EQ(PredictionPhase::laterTimeMs(5000, 0), 5000);
}

// A tick's time is the stamp of the tick data before it. After a stall the first tick whose content was chosen
// after the stall still has a tick time from before it.
TEST(TestPredictionPhase, ASolutionChosenAfterAStallIsTimedByItsTickData)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long tickTimeMs = PredictionPhase::deadlineMs(hour) - 60000;
    const long long tickDataMs = tickTimeMs + 30 * 60000;
    ASSERT_EQ(PredictionPhase::firstOpenHourAt(tickTimeMs), hour);

    const std::vector<unsigned char> up = answersOf(1);
    const PredictionEntry& entry = phase->recordSolution(key(0), rating(BPP9000_PREDICTION_THRESHOLD, 0), 1000, 0,
        PredictionPhase::laterTimeMs(tickTimeMs, tickDataMs), BASE_HOUR, true, 0, up.data());
    EXPECT_EQ(entry.firstHour, hour + 1);
    EXPECT_EQ(entry.answers[hour - BASE_HOUR - 1], PREDICTION_NO_ANSWER);
    EXPECT_EQ(entry.answers[hour - BASE_HOUR], 1);

    // A stamp set back by the tick's leader does not move the prediction tick time before the tick time.
    EXPECT_EQ(PredictionPhase::firstOpenHourAt(PredictionPhase::laterTimeMs(tickDataMs, tickTimeMs)), hour + 1);
}

// The node's tick time rule: the next tick takes the stamp of this tick's data if it is later, else 1 ms more.
TEST(TestPredictionPhase, PredictionTickTimeNeverRunsBackwards)
{
    // Stamps of consecutive ticks: steady, set back, missing (0), a stall, set back again.
    const long long stamps[] = { 1000, 2000, 1500, 0, 0, 900000, 2500, 901000, 0, 902000 };
    long long tickTimeMs = 500;
    long long previousTimeMs = 0;
    for (const long long stampMs : stamps)
    {
        const long long timeMs = PredictionPhase::laterTimeMs(tickTimeMs, stampMs);
        EXPECT_GE(timeMs, previousTimeMs);
        EXPECT_GE(timeMs, tickTimeMs);
        previousTimeMs = timeMs;
        if (stampMs > tickTimeMs)
        {
            tickTimeMs = stampMs;
        }
        else
        {
            tickTimeMs = tickTimeMs + 1;
        }
    }
}

TEST(TestPredictionPhase, NoAnswerIsNeverCorrect)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long nowMs = PredictionPhase::deadlineMs(hour);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, PREDICTION_NO_ANSWER);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    phase->countHour(hour, BASE_HOUR, 0);
    phase->countHour(hour + 1, BASE_HOUR, 1);
    EXPECT_EQ(phase->entries[0].hours, 2);
    EXPECT_EQ(phase->entries[0].correct, 0);
}

static PredictionEntry counted(unsigned int hours, unsigned int correct, bool computor = false)
{
    PredictionEntry entry;
    setMem(&entry, sizeof(entry), 0);
    entry.hours = (unsigned short)hours;
    entry.correct = (unsigned short)correct;
    entry.computor = computor;
    return entry;
}

TEST(TestPredictionPhase, EveryIdentityHasAnAccuracyFromItsFirstCall)
{
    // No call is accuracy 0, below every identity with a correct call, however few calls it has.
    EXPECT_EQ(PredictionPhase::accuracy(counted(0, 0)), 0u);
    EXPECT_EQ(PredictionPhase::accuracy(counted(1, 1)), PREDICTION_ACCURACY_ONE);
    EXPECT_EQ(PredictionPhase::accuracy(counted(4, 1)), PREDICTION_ACCURACY_ONE / 4);
    EXPECT_LT(PredictionPhase::rankingKey(counted(1, 1)), PredictionPhase::rankingKey(counted(100, 60)));
    EXPECT_LT(PredictionPhase::rankingKey(counted(PREDICTION_MAX_HOURS, 1)), PredictionPhase::rankingKey(counted(0, 0)));
    // Of two with accuracy 0 the one with more calls entered earlier and ranks first.
    EXPECT_LT(PredictionPhase::rankingKey(counted(5, 0)), PredictionPhase::rankingKey(counted(0, 0)));
    EXPECT_LT(PredictionPhase::rankingKey(counted(0, 0)), PREDICTION_NO_RANKING_KEY);
}

TEST(TestPredictionPhase, ACandidateNeedsTheMinimumOfCallsToCompeteForASeat)
{
    const unsigned int minCalls = BPP9000_PREDICTION_MIN_CALLS;
    EXPECT_EQ(PredictionPhase::seatKey(counted(minCalls - 1, minCalls - 1)), PREDICTION_NO_RANKING_KEY);
    EXPECT_EQ(PredictionPhase::seatKey(counted(minCalls, 0)), PredictionPhase::rankingKey(counted(minCalls, 0)));
    EXPECT_EQ(PredictionPhase::seatKey(counted(PREDICTION_MAX_HOURS, 90)), PredictionPhase::rankingKey(counted(PREDICTION_MAX_HOURS, 90)));
    // A computor competes with any number of calls.
    EXPECT_EQ(PredictionPhase::seatKey(counted(0, 0, true)), PredictionPhase::rankingKey(counted(0, 0, true)));
    EXPECT_EQ(PredictionPhase::seatKey(counted(3, 3, true)), PredictionPhase::rankingKey(counted(3, 3, true)));
}

// Every pair of records with at least one call: the keys must order them as the exact fractions do.
TEST(TestPredictionPhase, RankingKeyOrdersByAccuracyThenCountedHours)
{
    std::vector<PredictionEntry> entries;
    std::vector<unsigned int> keys;
    for (unsigned int hours = 1; hours <= PREDICTION_MAX_HOURS; hours++)
    {
        for (unsigned int correct = 0; correct <= hours; correct++)
        {
            entries.push_back(counted(hours, correct));
            keys.push_back(PredictionPhase::rankingKey(entries.back()));
        }
    }
    ASSERT_GT(entries.size(), 14000u);

    unsigned long long wrong = 0;
    for (size_t i = 0; i < entries.size(); i++)
    {
        const PredictionEntry& a = entries[i];
        const unsigned int keyA = keys[i];
        for (size_t j = 0; j < entries.size(); j++)
        {
            const PredictionEntry& b = entries[j];
            const unsigned int keyB = keys[j];
            const unsigned int left = (unsigned int)a.correct * (unsigned int)b.hours;
            const unsigned int right = (unsigned int)b.correct * (unsigned int)a.hours;
            bool aFirst = false;
            bool bFirst = false;
            if (left != right)
            {
                aFirst = left > right;
                bFirst = !aFirst;
            }
            else if (a.hours != b.hours)
            {
                aFirst = a.hours > b.hours;
                bFirst = !aFirst;
            }
            if ((keyA < keyB) != aFirst || (keyB < keyA) != bFirst)
            {
                wrong++;
            }
        }
    }
    EXPECT_EQ(wrong, 0u);
}

TEST(TestPredictionPhase, RankingKeyValues)
{
    // 54 of 72 before 60 of 90; at the same accuracy 81 of 108 before 54 of 72.
    EXPECT_LT(PredictionPhase::rankingKey(counted(72, 54)), PredictionPhase::rankingKey(counted(90, 60)));
    EXPECT_LT(PredictionPhase::rankingKey(counted(108, 81)), PredictionPhase::rankingKey(counted(72, 54)));
    // A record with no wrong call is before every record with a wrong one.
    EXPECT_LT(PredictionPhase::rankingKey(counted(1, 1)), PredictionPhase::rankingKey(counted(PREDICTION_MAX_HOURS, PREDICTION_MAX_HOURS - 1)));
    // Every key is below the key of no seat, also the worst one: no call.
    EXPECT_EQ(PredictionPhase::rankingKey(counted(0, 0)), (PREDICTION_ACCURACY_ONE << 8) | 0xFFU);
    EXPECT_LT(PredictionPhase::rankingKey(counted(0, 0)), PREDICTION_NO_RANKING_KEY);
    // The best possible key: every hour of the epoch right.
    EXPECT_EQ(PredictionPhase::rankingKey(counted(PREDICTION_MAX_HOURS, PREDICTION_MAX_HOURS)), 0xFFU - PREDICTION_MAX_HOURS);
}

TEST(TestPredictionPhase, ClosesEachHourOnceAfterItsDeadline)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long nowMs = PredictionPhase::deadlineMs(hour);
    unsigned int closed = 0;
    EXPECT_FALSE(phase->closeNextHour(nowMs + 1, closed));

    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    EXPECT_FALSE(phase->closeNextHour(nowMs, closed));
    EXPECT_TRUE(phase->closeNextHour(nowMs + 1, closed));
    EXPECT_EQ(closed, hour);
    EXPECT_FALSE(phase->closeNextHour(nowMs + 1, closed));

    // Two deadlines passed since: both are closed, in order.
    const long long laterMs = PredictionPhase::deadlineMs(hour + 2) + 1;
    EXPECT_TRUE(phase->closeNextHour(laterMs, closed));
    EXPECT_EQ(closed, hour + 1);
    EXPECT_TRUE(phase->closeNextHour(laterMs, closed));
    EXPECT_EQ(closed, hour + 2);
    EXPECT_FALSE(phase->closeNextHour(laterMs, closed));
}

TEST(TestPredictionPhase, DigestFollowsTheCounts)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long nowMs = PredictionPhase::deadlineMs(hour);
    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));

    auto copy = std::make_unique<PredictionPhase>();
    copyMem(copy.get(), phase.get(), sizeof(PredictionPhase));
    EXPECT_EQ(copy->digest(), phase->digest());

    phase->countHour(hour, BASE_HOUR, 1);
    copy->countHour(hour, BASE_HOUR, 0);
    EXPECT_NE(copy->digest(), phase->digest());
}

TEST(TestPredictionPhase, DigestFollowsTheStakesAndTheEntryTimes)
{
    auto phase = makePhase();
    const long long nowMs = msAt(EPOCH_HOUR + 5);
    qualifyCandidates(*phase, 100000, 3, nowMs, 1);

    auto copy = std::make_unique<PredictionPhase>();
    copyMem(copy.get(), phase.get(), sizeof(PredictionPhase));
    copy->entries[1].stake += BPP9000_PREDICTION_STAKE_STEP;
    EXPECT_NE(copy->digest(), phase->digest());

    copyMem(copy.get(), phase.get(), sizeof(PredictionPhase));
    copy->entries[1].entryIndexInTick++;
    EXPECT_NE(copy->digest(), phase->digest());

    copyMem(copy.get(), phase.get(), sizeof(PredictionPhase));
    copy->entries[1].entryTick++;
    EXPECT_NE(copy->digest(), phase->digest());
}

TEST(TestPredictionPhase, FoldKeepsTheDigestItReturned)
{
    auto phase = makePhase();
    const unsigned int hour = EPOCH_HOUR + 6;
    const long long nowMs = PredictionPhase::deadlineMs(hour);
    EXPECT_EQ(phase->foldedDigest, 0u);

    qualifyComputors(*phase, 0, BPP9000_PREDICTION_SWITCH_COMPUTORS, nowMs, 1);
    ASSERT_TRUE(phase->trySwitch(2000, nowMs, END_HOUR));
    EXPECT_EQ(phase->foldedDigest, 0u);

    const unsigned int atSwitch = phase->digest();
    EXPECT_EQ(phase->updateFoldedDigest(), atSwitch);
    EXPECT_EQ(phase->foldedDigest, atSwitch);
    // the kept value is not an input of the digest
    EXPECT_EQ(phase->digest(), atSwitch);

    // it stays until the next fold
    phase->countHour(hour, BASE_HOUR, 1);
    EXPECT_NE(phase->digest(), atSwitch);
    EXPECT_EQ(phase->foldedDigest, atSwitch);
    const unsigned int afterHour = phase->updateFoldedDigest();
    EXPECT_EQ(afterHour, phase->digest());
    EXPECT_EQ(phase->foldedDigest, afterHour);

    phase->reset();
    EXPECT_EQ(phase->foldedDigest, 0u);
}
