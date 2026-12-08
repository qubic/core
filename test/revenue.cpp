#pragma once

#define NO_UEFI

#include "gtest/gtest.h"

#ifndef contractCount
#define contractCount 1024
#endif

#include "../src/revenue.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>

#ifndef CUSTOM_MINING_SOLUTION_NUM_BIT_PER_COMP
#define CUSTOM_MINING_SOLUTION_NUM_BIT_PER_COMP 10
#endif

unsigned int random(const unsigned int range)
{
    unsigned int value;
    _rdrand32_step(&value);
    return value % range;
}

TEST(TestCoreRevenue, GetQuorumScore)
{
    unsigned long long data[NUMBER_OF_COMPUTORS];

    // Zeros data
    setMem(data, sizeof(data), 0);
    unsigned long long quorumScore = getQuorumScore(data);
    EXPECT_EQ(quorumScore, 1);

    // Constant data
    const unsigned long long CONSTANT_VALUE = random(0xFFFFFFFF);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        data[i] = CONSTANT_VALUE;
    }
    quorumScore = getQuorumScore(data);
    EXPECT_EQ(quorumScore, CONSTANT_VALUE);

    // Generate sort
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        data[i] = random(0xFFFFFFFF);
    }
    quorumScore = getQuorumScore(data);
    std::sort(data, data + NUMBER_OF_COMPUTORS, std::greater<unsigned long long>());
    EXPECT_EQ(quorumScore, data[QUORUM - 1]);
}

TEST(TestCoreRevenue, ComputeRevFactor)
{
    const unsigned long long scaleFactor = 1024;
    unsigned long long data[NUMBER_OF_COMPUTORS];
    unsigned long long dataFactor[NUMBER_OF_COMPUTORS];

    // All zeros. No reveue for alls
    setMem(data, sizeof(data), 0);
    computeRevFactor(data, scaleFactor, dataFactor);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(dataFactor[i], 0);
    }

    // Constant values. Max revenue for all
    const unsigned long long CONSTANT_VALUE = random(0xFFFFFFFF);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        data[i] = CONSTANT_VALUE;
    }
    computeRevFactor(data, scaleFactor, dataFactor);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(dataFactor[i], scaleFactor);
    }

    // General case
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        data[i] = random(0xFFFFFFFF);
    }
    computeRevFactor(data, scaleFactor, dataFactor);
    // Data in range [0, scaleFactor] and quorum get max scale factor
    unsigned long long quorumValue = getQuorumScore(data);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_LE(dataFactor[i], scaleFactor);
        EXPECT_GE(dataFactor[i], 0);
        if (data[i] >= quorumValue)
        {
            EXPECT_EQ(dataFactor[i], scaleFactor);
        }
        else
        {
            EXPECT_LT(dataFactor[i], scaleFactor);
        }
    }

    // One zeros case
    unsigned int zeroPositions = random(NUMBER_OF_COMPUTORS);
    data[zeroPositions] = 0;
    computeRevFactor(data, scaleFactor, dataFactor);
    EXPECT_EQ(dataFactor[zeroPositions], 0);

    // Very small data
    unsigned int smallPosition = random(NUMBER_OF_COMPUTORS);
    data[smallPosition] = 1;
    computeRevFactor(data, scaleFactor, dataFactor);
    EXPECT_EQ(dataFactor[smallPosition], 0);
}

// computeRevFactor must not overflow u64 on the largest possible mining score.
TEST(TestCoreRevenue, RevFactorMiningScoreOverflow)
{
    constexpr unsigned long long S = REVENUE_SCALE;
    constexpr unsigned long long u64Max = 0xFFFFFFFFFFFFFFFFULL;

    // computeRevFactor computes score[i] * scalingThreshold.
    // Max mining score per computor = max shares per phase * reporters * phases per epoch.
    const unsigned long long maxSharesPerPhase = (1ULL << CUSTOM_MINING_SOLUTION_NUM_BIT_PER_COMP) - 1;
    const unsigned long long phaseCycles = MAX_NUMBER_OF_TICKS_PER_EPOCH / (2 * NUMBER_OF_COMPUTORS);
    const unsigned long long maxReporters = NUMBER_OF_COMPUTORS - 1;
    const unsigned long long maxMiningScore = maxSharesPerPhase * maxReporters * phaseCycles;
    EXPECT_LE(maxMiningScore, u64Max / S);
}


// Helper: prepare gMultiDimRevenue + gEpochRevenueData inputs, then call computeMultiDimRevenue().
// Each call zeroes both globals first so tests don't leak state between scenarios.
static void runMultiDimRevenue(
    const unsigned long long* txScores,
    const unsigned long long* oracleScores,
    const unsigned long long* dogeScores)
{
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    copyMem(gMultiDimRevenue.txScore, txScores, sizeof(gMultiDimRevenue.txScore));
    copyMem(gEpochRevenueData.oracleScore, oracleScores, sizeof(gEpochRevenueData.oracleScore));
    copyMem(gEpochRevenueData.dogeMiningScore, dogeScores, sizeof(gEpochRevenueData.dogeMiningScore));
    computeMultiDimRevenue();
}

// Multi-dim overflow and extreme value tests at worst-case inputs.
TEST(TestCoreRevenue, MultiDimOverflowExtremeValues)
{
    constexpr unsigned long long S = REVENUE_SCALE;
    constexpr unsigned long long ipc = (unsigned long long)REVENUE_IPC;
    constexpr unsigned long long u64Max = 0xFFFFFFFFFFFFFFFFULL;

    // L2 sumsq: per-dim cap squared, summed across REVENUE_TX_DIM, must fit u64.
    {
        constexpr unsigned long long maxWs = (unsigned long long)NUMBER_OF_TRANSACTIONS_PER_TICK * REVENUE_WINDOW_SIZE;
        EXPECT_EQ(maxWs, 5533696ULL);
        EXPECT_LE(maxWs, u64Max / maxWs);
        EXPECT_LE(maxWs * maxWs, u64Max / REVENUE_TX_DIM);
    }

    // Accumulated txScore per leader: ticks_per_leader * SCALE * SCALE must fit u64 (computeRevFactor headroom).
    {
        constexpr unsigned long long maxAccumTxScore = (unsigned long long)(MAX_NUMBER_OF_TICKS_PER_EPOCH / NUMBER_OF_COMPUTORS) * S;
        EXPECT_LE(maxAccumTxScore, u64Max / S);
    }

    // DOGE softening: ipow(S, K-1) doesn't saturate and irootK64<K> of SCALE^K equals SCALE.
    {
        const unsigned long long sPowKm1 = math_lib::ipow(S, REVENUE_DOGE_K - 1);
        EXPECT_LT(sPowKm1, u64Max);
        EXPECT_LE(S, u64Max / sPowKm1);
        EXPECT_EQ(math_lib::irootK64<REVENUE_DOGE_K>(S * sPowKm1), S);
    }

    // Final numerator IPC * SCALE^3: bound-check each multiply, then verify round-trip and headroom.
    {
        EXPECT_LE(ipc, u64Max / S / S / S);
        constexpr unsigned long long maxNum = ipc * S * S * S;
        EXPECT_EQ(maxNum / (S * S * S), ipc);
        EXPECT_GE(u64Max / maxNum, 11ULL);
    }

    // End-to-end at maximum scores: revenue stays in [0, IPC] and total <= ISSUANCE_RATE.
    {
        unsigned long long maxScores[NUMBER_OF_COMPUTORS];
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
        {
            maxScores[i] = (unsigned long long)(MAX_NUMBER_OF_TICKS_PER_EPOCH / NUMBER_OF_COMPUTORS) * S;
        }
        runMultiDimRevenue(maxScores, maxScores, maxScores);

        long long totalRevenue = 0;
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
        {
            EXPECT_GE(gMultiDimRevenue.revenue[i], 0);
            EXPECT_LE(gMultiDimRevenue.revenue[i], REVENUE_IPC);
            totalRevenue += gMultiDimRevenue.revenue[i];
        }
        EXPECT_LE(totalRevenue, ISSUANCE_RATE);
        EXPECT_GT(totalRevenue, 0LL);
    }
}

// Revenue is in [0, REVENUE_IPC] for every operator under any valid inputs.
TEST(TestCoreRevenue, MultiDimRevenueWithinBounds)
{
    unsigned long long tx[NUMBER_OF_COMPUTORS];
    unsigned long long oracle[NUMBER_OF_COMPUTORS];
    unsigned long long doge[NUMBER_OF_COMPUTORS];
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        tx[i] = (unsigned long long)random(1 << 30) + 1;
        oracle[i] = (unsigned long long)random(1 << 20) + 1;
        doge[i] = (unsigned long long)random(1 << 16) + 1;
    }
    runMultiDimRevenue(tx, oracle, doge);

    long long totalRevenue = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_GE(gMultiDimRevenue.revenue[i], 0);
        EXPECT_LE(gMultiDimRevenue.revenue[i], REVENUE_IPC);
        totalRevenue += gMultiDimRevenue.revenue[i];
    }
    EXPECT_LE(totalRevenue, ISSUANCE_RATE);
    EXPECT_GT(totalRevenue, 0LL);
}

// All-zero scores produce zero revenue and don't crash.
TEST(TestCoreRevenue, MultiDimRevenueAllZeroScores)
{
    unsigned long long zeros[NUMBER_OF_COMPUTORS];
    setMem(zeros, sizeof(zeros), 0);
    runMultiDimRevenue(zeros, zeros, zeros);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.revenue[i], 0);
    }
}

// Holding txScore and oracleScore equal across operators, increasing one operator's
// dogeMiningScore strictly increases their revenue (until cap).
TEST(TestCoreRevenue, MultiDimMonotonicityInDoge)
{
    constexpr unsigned int TARGET = 100;
    unsigned long long tx[NUMBER_OF_COMPUTORS];
    unsigned long long oracle[NUMBER_OF_COMPUTORS];
    unsigned long long doge[NUMBER_OF_COMPUTORS];
    // Constant tx/oracle so factor is uniform; doge varies.
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        tx[i] = 1000000;
        oracle[i] = 1000000;
        doge[i] = 1000000;
    }

    long long prevRevenue = -1;
    // Sweep TARGET's dogeScore upward; require revenue to be non-decreasing.
    for (unsigned long long dogeVal : {1ULL, 100ULL, 10000ULL, 500000ULL, 999999ULL})
    {
        doge[TARGET] = dogeVal;
        runMultiDimRevenue(tx, oracle, doge);
        EXPECT_GE(gMultiDimRevenue.revenue[TARGET], prevRevenue);
        prevRevenue = gMultiDimRevenue.revenue[TARGET];
    }
}

// When factor as cap, the math return value as cap
// (S * (S^(K - 1)))^(1/K) = S
TEST(TestCoreRevenue, MultiDimDogeAtFullCapNoKEffect)
{
    constexpr unsigned long long S = REVENUE_SCALE;
    EXPECT_EQ(math_lib::irootK64<1>(S * math_lib::ipow(S, 0)), S);
    EXPECT_EQ(math_lib::irootK64<2>(S * math_lib::ipow(S, 1)), S);
    EXPECT_EQ(math_lib::irootK64<3>(S * math_lib::ipow(S, 2)), S);
    EXPECT_EQ(math_lib::irootK64<4>(S * math_lib::ipow(S, 3)), S);
}

// For a partial DOGE participation (dogeFactor < SCALE), higher K mean softer penalty
// and larger dogeRootScaled
TEST(TestCoreRevenue, MultiDimKSensitivityForDeficient)
{
    constexpr unsigned long long S = REVENUE_SCALE;
    constexpr unsigned long long partialDoge = S / 4;  // 25% of cap

    const unsigned long long rootK1 = math_lib::irootK64<1>(partialDoge * math_lib::ipow(S, 0));
    const unsigned long long rootK2 = math_lib::irootK64<2>(partialDoge * math_lib::ipow(S, 1));
    const unsigned long long rootK3 = math_lib::irootK64<3>(partialDoge * math_lib::ipow(S, 2));
    const unsigned long long rootK4 = math_lib::irootK64<4>(partialDoge * math_lib::ipow(S, 3));

    // All roots must stay in [0, SCALE]: monotone non-decreasing as K grows (softer penalty).
    EXPECT_LE(rootK1, S);
    EXPECT_LE(rootK4, S);
    EXPECT_LT(rootK1, rootK2);  // 256 < ~512
    EXPECT_LT(rootK2, rootK3);  // ~512 < ~645
    EXPECT_LT(rootK3, rootK4);  // ~645 < ~723

    // Specifically: K=1 returns partialDoge unchanged
    EXPECT_EQ(rootK1, partialDoge);
}

static unsigned long long invokeFinalizeTickScore(
    unsigned int tickOffset,
    const unsigned short* observed,
    const unsigned long long* windowSum)
{
    gMultiDimRevenue.initialTick = 0;
    const unsigned int leader = tickOffset % NUMBER_OF_COMPUTORS;
    gMultiDimRevenue.txScore[leader] = 0;
    finalizeTickScore(tickOffset, observed, windowSum);
    return gMultiDimRevenue.txScore[leader];
}

// sumCap == 0 (no expected activity in window), tickScore = SCALE (no-traffic case).
TEST(TestCoreRevenue, FinalizeTickScoreSumCapZero)
{
    unsigned short observed[REVENUE_TX_DIM];
    unsigned long long windowSum[REVENUE_TX_DIM];
    setMem(observed, sizeof(observed), 0);
    setMem(windowSum, sizeof(windowSum), 0);

    EXPECT_EQ(invokeFinalizeTickScore(0, observed, windowSum), REVENUE_SCALE);
}

// windowSum > 0, observed all zero: full deficit on every active dim, tickScore = 0.
TEST(TestCoreRevenue, FinalizeTickScoreFullDeficit)
{
    unsigned short observed[REVENUE_TX_DIM];
    unsigned long long windowSum[REVENUE_TX_DIM];
    setMem(observed, sizeof(observed), 0);
    setMem(windowSum, sizeof(windowSum), 0);

    // Heavy expected activity on the transfer dim (last dim).
    windowSum[REVENUE_TX_DIM - 1] = 5000ULL;

    // Observed is 0 across the board -> deficit == cap on every dim with ws > 0
    EXPECT_EQ(invokeFinalizeTickScore(0, observed, windowSum), 0ULL);
}

// observed[d] * REVENUE_WINDOW_SIZE == windowSum[d] for every dim, tickScore=SCALE.
TEST(TestCoreRevenue, FinalizeTickScorePerfectMatch)
{
    unsigned short observed[REVENUE_TX_DIM];
    unsigned long long windowSum[REVENUE_TX_DIM];
    setMem(observed, sizeof(observed), 0);
    setMem(windowSum, sizeof(windowSum), 0);

    // Pick a non-trivial pattern: a source dim and the transfer dim both active.
    observed[0] = 7;                          // wo = 7 * W
    windowSum[0] = (unsigned long long)REVENUE_WINDOW_SIZE * 7ULL;
    observed[REVENUE_TX_DIM - 1] = 4;         // wo = 4 * W
    windowSum[REVENUE_TX_DIM - 1] = (unsigned long long)REVENUE_WINDOW_SIZE * 4ULL;

    EXPECT_EQ(invokeFinalizeTickScore(0, observed, windowSum), REVENUE_SCALE);
}

// Over-delivery (observed*W > windowSum) on every dim still caps at SCALE
TEST(TestCoreRevenue, FinalizeTickScoreOverDeliveryNoBonus)
{
    unsigned short observed[REVENUE_TX_DIM];
    unsigned long long windowSum[REVENUE_TX_DIM];
    setMem(observed, sizeof(observed), 0);
    setMem(windowSum, sizeof(windowSum), 0);

    // Active dim with windowSum = a few hundred, but observed*W vastly exceeds it.
    windowSum[REVENUE_TX_DIM - 1] = 100ULL;
    observed[REVENUE_TX_DIM - 1] = 50;
    // Other dims: 0 windowSum + 0 observed, contribute 0 to both sums.

    const unsigned long long score = invokeFinalizeTickScore(0, observed, windowSum);
    EXPECT_EQ(score, REVENUE_SCALE);
    EXPECT_LE(score, REVENUE_SCALE);   // explicit cap guarantee
}

TEST(TestCoreRevenue, RevenueOnTickSlidingWindow)
{
    constexpr unsigned int H = REVENUE_HALF_WINDOW;
    constexpr unsigned int W = REVENUE_WINDOW_SIZE;
    constexpr unsigned int TRANSFER_DIM = REVENUE_TX_DIM - 1;
    constexpr unsigned int TRANSFER_PER_TICK = 3;

    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    gMultiDimRevenue.initialTick = 0;

    unsigned int obs[REVENUE_TX_DIM];

    // Feed 2H ticks, all stored in head buffer, no finalization yet
    for (unsigned int t = 0; t < 2 * H; t++)
    {
        setMem(obs, sizeof(obs), 0);
        obs[TRANSFER_DIM] = TRANSFER_PER_TICK;
        revenueOnTick(t, obs);

        // No interior tick is finalized while tickOffset < 2H, so txScore stays zero everywhere
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
        {
            EXPECT_EQ(gMultiDimRevenue.txScore[i], 0ULL);
        }
    }

    // After 2H ticks, windowSum should equal 2H * TRANSFER_PER_TICK on the transfer dim
    EXPECT_EQ(gMultiDimRevenue.windowSum[TRANSFER_DIM],
              (unsigned long long)(2 * H) * TRANSFER_PER_TICK);

    // tickOffset == 2H finalizes the center tick c = H, txScore[leader-of-H] != 0
    setMem(obs, sizeof(obs), 0);
    obs[TRANSFER_DIM] = TRANSFER_PER_TICK;
    revenueOnTick(2 * H, obs);

    const unsigned int leaderOfH = H % NUMBER_OF_COMPUTORS;
    EXPECT_GT(gMultiDimRevenue.txScore[leaderOfH], 0ULL);
    EXPECT_LE(gMultiDimRevenue.txScore[leaderOfH], REVENUE_SCALE);

    // After feeding 2H+1 = W ticks, windowSum covers the full window
    EXPECT_EQ(gMultiDimRevenue.windowSum[TRANSFER_DIM],
              (unsigned long long)W * TRANSFER_PER_TICK);

    //  tickOffset == W triggers ring slot
    setMem(obs, sizeof(obs), 0);
    obs[TRANSFER_DIM] = TRANSFER_PER_TICK;
    revenueOnTick(W, obs);

    // windowSum on transfer dim stays at W * TRANSFER_PER_TICK because we evicted one entry
    // (the just-written tick-0 value) and added a new identical entry.
    EXPECT_EQ(gMultiDimRevenue.windowSum[TRANSFER_DIM],
              (unsigned long long)W * TRANSFER_PER_TICK);
}

// Serialize gMultiDimRevenue to a byte buffer, zero the global, copy back, verify bit-exact.
TEST(TestCoreRevenue, MultiDimSerializeDeserialize)
{
    // Fill with synthetic but deterministic-looking data.
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    gMultiDimRevenue.initialTick = 0xDEADBEEFu;
    gMultiDimRevenue.totalTicks = REVENUE_WINDOW_SIZE * 2u;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        gMultiDimRevenue.txScore[i] = (unsigned long long)i * 12345ULL;
        gMultiDimRevenue.revenue[i] = (long long)i * 6789LL;
    }
    for (unsigned int d = 0; d < REVENUE_TX_DIM; d++)
    {
        gMultiDimRevenue.windowSum[d] = (unsigned long long)d * 1234ULL;
    }
    // Sprinkle a few ring/head entries to catch layout misalignment.
    gMultiDimRevenue.revenueRing[0] = 11;
    gMultiDimRevenue.revenueRing[REVENUE_WINDOW_SIZE * REVENUE_TX_DIM - 1] = 22;
    gMultiDimRevenue.revenueHead[0] = 33;
    gMultiDimRevenue.revenueHead[2 * REVENUE_HALF_WINDOW * REVENUE_TX_DIM - 1] = 44;

    // Save bytes to heap buffer (struct is ~4 MB).
    auto buf = std::make_unique<unsigned char[]>(sizeof(MultiDimRevenue));
    copyMem(buf.get(), &gMultiDimRevenue, sizeof(gMultiDimRevenue));

    // Wipe global, restore from buffer.
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    copyMem(&gMultiDimRevenue, buf.get(), sizeof(gMultiDimRevenue));

    // Identical check
    EXPECT_EQ(gMultiDimRevenue.initialTick, 0xDEADBEEFu);
    EXPECT_EQ(gMultiDimRevenue.totalTicks, REVENUE_WINDOW_SIZE * 2u);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.txScore[i], (unsigned long long)i * 12345ULL);
        EXPECT_EQ(gMultiDimRevenue.revenue[i], (long long)i * 6789LL);
    }
    EXPECT_EQ((unsigned int)gMultiDimRevenue.revenueRing[0], 11u);
    EXPECT_EQ((unsigned int)gMultiDimRevenue.revenueRing[REVENUE_WINDOW_SIZE * REVENUE_TX_DIM - 1], 22u);
    EXPECT_EQ((unsigned int)gMultiDimRevenue.revenueHead[0], 33u);
    EXPECT_EQ((unsigned int)gMultiDimRevenue.revenueHead[2 * REVENUE_HALF_WINDOW * REVENUE_TX_DIM - 1], 44u);
}

// 100 computors empty in period 0, 230 others in period 1: the epoch-sum factor forgives both, the per-period factor keeps 50%.
TEST(TestCoreRevenue, PeriodTxFactorNoOffsetAcrossPeriods)
{
    constexpr unsigned int GROUP_A = 100;
    constexpr unsigned int GROUP_B = 230;
    constexpr unsigned int TICKS = 64;
    const unsigned int fullPeriodScore = TICKS * (unsigned int)REVENUE_SCALE;

    PeriodTxFactor& periodData = gEpochRevenueData.periodTxFactor;
    setMem(&periodData, sizeof(periodData), 0);
    unsigned long long epochSum[NUMBER_OF_COMPUTORS];
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        const bool inA = i < GROUP_A;
        const bool inB = i >= GROUP_A && i < GROUP_A + GROUP_B;
        periodData.periodTicks[0][i] = TICKS;
        periodData.periodTicks[1][i] = TICKS;
        periodData.periodScore[0][i] = inA ? 0 : fullPeriodScore;
        periodData.periodScore[1][i] = inB ? 0 : fullPeriodScore;
        epochSum[i] = (unsigned long long)periodData.periodScore[0][i] + periodData.periodScore[1][i];
    }

    unsigned long long epochFactor[NUMBER_OF_COMPUTORS];
    computeRevFactor(epochSum, REVENUE_SCALE, epochFactor);
    computePeriodTxFactor();

    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(epochFactor[i], REVENUE_SCALE);
        const bool rest = i >= GROUP_A + GROUP_B;
        EXPECT_EQ(periodData.txFactor[i], rest ? REVENUE_SCALE : REVENUE_SCALE / 2);
    }
}

// finalizeTickScore files each tick under its period, counted from the epoch's first tick; an excluded tick only counts for txScore.
TEST(TestCoreRevenue, PeriodTxFactorAccumulatesPerPeriod)
{
    unsigned short observed[REVENUE_TX_DIM];
    unsigned long long windowSum[REVENUE_TX_DIM];
    setMem(observed, sizeof(observed), 0);
    setMem(windowSum, sizeof(windowSum), 0);
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    PeriodTxFactor& periodData = gEpochRevenueData.periodTxFactor;
    setMem(&periodData, sizeof(periodData), 0);

    gMultiDimRevenue.initialTick = 1000;
    const unsigned int leaderLast = (gMultiDimRevenue.initialTick + REVENUE_PERIOD_TICKS - 1) % NUMBER_OF_COMPUTORS;
    const unsigned int leaderNext = (gMultiDimRevenue.initialTick + REVENUE_PERIOD_TICKS) % NUMBER_OF_COMPUTORS;
    const unsigned int leaderExcluded = (leaderNext + 1) % NUMBER_OF_COMPUTORS;
    finalizeTickScore(REVENUE_PERIOD_TICKS - 1, observed, windowSum);
    finalizeTickScore(REVENUE_PERIOD_TICKS, observed, windowSum);
    finalizeTickScore(REVENUE_PERIOD_TICKS + 1, observed, windowSum, false);

    EXPECT_EQ(periodData.periodTicks[0][leaderLast], 1U);
    EXPECT_EQ(periodData.periodScore[0][leaderLast], (unsigned int)REVENUE_SCALE);
    EXPECT_EQ(periodData.periodTicks[1][leaderNext], 1U);
    EXPECT_EQ(periodData.periodScore[1][leaderNext], (unsigned int)REVENUE_SCALE);
    EXPECT_EQ(periodData.periodTicks[0][leaderNext], 0U);
    EXPECT_EQ(periodData.periodTicks[1][leaderExcluded], 0U);
    EXPECT_EQ(gMultiDimRevenue.txScore[leaderExcluded], REVENUE_SCALE);
}

// Epoch of 3 rounds + 100 ticks starting mid-round: the per-period factor counts 3 ticks for every leader, txScore all ticks.
TEST(TestCoreRevenue, PeriodTxFactorLeavesOutLastIncompleteRound)
{
    constexpr unsigned int N = 3 * NUMBER_OF_COMPUTORS + 100;
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    PeriodTxFactor& periodData = gEpochRevenueData.periodTxFactor;
    setMem(&periodData, sizeof(periodData), 0);
    gMultiDimRevenue.initialTick = 1000;
    unsigned int obs[REVENUE_TX_DIM];
    setMem(obs, sizeof(obs), 0);
    for (unsigned int t = 0; t < N; t++)
    {
        revenueOnTick(t, obs);
    }
    scoreEpochEdgeTicks(N);

    unsigned int extraTickLeaders = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(periodData.periodTicks[0][i], 3U);
        EXPECT_EQ(periodData.periodScore[0][i], 3 * (unsigned int)REVENUE_SCALE);
        if (gMultiDimRevenue.txScore[i] == 4 * REVENUE_SCALE)
        {
            extraTickLeaders++;
        }
    }
    EXPECT_EQ(extraTickLeaders, 100U);
}

// A partial period ranks only its own leaders: bar = (10 * 451 / 676) = 6th highest; no ticks gives 0.
TEST(TestCoreRevenue, PeriodTxFactorPartialPeriod)
{
    PeriodTxFactor& periodData = gEpochRevenueData.periodTxFactor;
    setMem(&periodData, sizeof(periodData), 0);
    for (unsigned int i = 0; i < 10; i++)
    {
        periodData.periodTicks[0][i] = 1;
        periodData.periodScore[0][i] = (10 - i) * 100;
    }
    computePeriodTxFactor();

    for (unsigned int i = 0; i < 6; i++)
    {
        EXPECT_EQ(periodData.txFactor[i], REVENUE_SCALE);
    }
    EXPECT_EQ(periodData.txFactor[6], REVENUE_SCALE * 400 / 500);
    EXPECT_EQ(periodData.txFactor[9], REVENUE_SCALE * 100 / 500);
    EXPECT_EQ(periodData.txFactor[10], 0ULL);
}

// A partial period of 676 + 500 ticks: 500 leaders lead 2 ticks, 176 lead 1; all perfect leaders get full.
TEST(TestCoreRevenue, PeriodTxFactorUnequalLedTicks)
{
    constexpr unsigned int TWO_TICK_LEADERS = 500;
    PeriodTxFactor& periodData = gEpochRevenueData.periodTxFactor;
    setMem(&periodData, sizeof(periodData), 0);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        const unsigned int ticks = (i < TWO_TICK_LEADERS) ? 2 : 1;
        periodData.periodTicks[0][i] = ticks;
        periodData.periodScore[0][i] = ticks * (unsigned int)REVENUE_SCALE;
    }
    periodData.periodScore[0][NUMBER_OF_COMPUTORS - 1] = (unsigned int)REVENUE_SCALE / 2;
    computePeriodTxFactor();

    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS - 1; i++)
    {
        EXPECT_EQ(periodData.txFactor[i], REVENUE_SCALE);
    }
    EXPECT_EQ(periodData.txFactor[NUMBER_OF_COMPUTORS - 1], REVENUE_SCALE / 2);
}

// A full-size revenue data file without the PeriodTxFactor block is rejected, not read with shifted arrays.
TEST(TestCoreRevenue, RevenueDataRemapRejectsFileWithoutPeriodTxFactor)
{
    constexpr unsigned long long fixedSizeWithoutPeriodTxFactor = 8 + 2ULL * NUMBER_OF_COMPUTORS * sizeof(unsigned long long);
    constexpr unsigned long long fileSize = fixedSizeWithoutPeriodTxFactor
        + revenueDataPerTickArrays * MAX_NUMBER_OF_TICKS_PER_EPOCH * sizeof(unsigned short);
    auto file = std::make_unique<unsigned char[]>(fileSize);
    EXPECT_FALSE(remapEpochRevenueData(file.get(), fileSize, gEpochRevenueData));
}

// A file with fewer ticks keeps the header, the PeriodTxFactor block and the per-tick counts.
TEST(TestCoreRevenue, RevenueDataRemapKeepsPeriodTxFactor)
{
    constexpr unsigned long long savedTicks = NUMBER_OF_COMPUTORS;
    constexpr unsigned long long fileSize = revenueDataFixedSize + revenueDataPerTickArrays * savedTicks * sizeof(unsigned short);
    auto file = std::make_unique<unsigned char[]>(fileSize);

    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    gEpochRevenueData.initialTick = 1000;
    gEpochRevenueData.periodTxFactor.periodScore[3][5] = 77;
    gEpochRevenueData.periodTxFactor.periodTicks[REVENUE_MAX_PERIODS - 1][NUMBER_OF_COMPUTORS - 1] = 64;
    copyMem(file.get(), &gEpochRevenueData, revenueDataFixedSize);
    unsigned short* perTick = (unsigned short*)(file.get() + revenueDataFixedSize);
    perTick[10] = 9;                                                // perTickTxCount[10]
    perTick[4 * savedTicks + savedTicks - 1] = 4;                   // perTickTxTickLeaderCount[savedTicks - 1]

    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    EXPECT_TRUE(remapEpochRevenueData(file.get(), fileSize, gEpochRevenueData));
    EXPECT_EQ(gEpochRevenueData.initialTick, 1000U);
    EXPECT_EQ(gEpochRevenueData.periodTxFactor.periodScore[3][5], 77U);
    EXPECT_EQ(gEpochRevenueData.periodTxFactor.periodTicks[REVENUE_MAX_PERIODS - 1][NUMBER_OF_COMPUTORS - 1], 64U);
    EXPECT_EQ(gEpochRevenueData.perTickTxCount[10], 9);
    EXPECT_EQ(gEpochRevenueData.perTickTxTickLeaderCount[savedTicks - 1], 4);
    EXPECT_EQ(gEpochRevenueData.perTickTxCount[savedTicks + 10], 0);
}


