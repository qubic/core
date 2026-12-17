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
#include <vector>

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
// txScores also feed the per-tick TX factor: every computor leads one tick whose TX factor is min(txScore, REVENUE_SCALE).
static void runMultiDimRevenue(
    const unsigned long long* txScores,
    const unsigned long long* oracleScores,
    const unsigned long long* dogeScores)
{
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    copyMem(gMultiDimRevenue.txScore, txScores, sizeof(gMultiDimRevenue.txScore));
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        gMultiDimRevenue.tickTxFactorCount[i] = 1;
        gMultiDimRevenue.tickTxFactorSum[i] = (txScores[i] < REVENUE_SCALE) ? txScores[i] : REVENUE_SCALE;
    }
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

// A file with fewer ticks keeps the header, the EpochScoreTxFactor block and the per-tick counts.
TEST(TestCoreRevenue, RevenueDataRemapKeepsEpochScoreTxFactor)
{
    constexpr unsigned long long savedTicks = NUMBER_OF_COMPUTORS;
    constexpr unsigned long long fileSize = revenueDataFixedSize + revenueDataPerTickArrays * savedTicks * sizeof(unsigned short);
    auto file = std::make_unique<unsigned char[]>(fileSize);

    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    gEpochRevenueData.initialTick = 1000;
    gEpochRevenueData.epochScoreTxFactor.txFactor[5] = 77;
    gEpochRevenueData.epochScoreTxFactor.revenue[NUMBER_OF_COMPUTORS - 1] = 64;
    copyMem(file.get(), &gEpochRevenueData, revenueDataFixedSize);
    unsigned short* perTick = (unsigned short*)(file.get() + revenueDataFixedSize);
    perTick[10] = 9;                                                // perTickTxCount[10]
    perTick[4 * savedTicks + savedTicks - 1] = 4;                   // perTickTxTickLeaderCount[savedTicks - 1]

    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    EXPECT_TRUE(remapEpochRevenueData(file.get(), fileSize, gEpochRevenueData));
    EXPECT_EQ(gEpochRevenueData.initialTick, 1000U);
    EXPECT_EQ(gEpochRevenueData.epochScoreTxFactor.txFactor[5], 77ULL);
    EXPECT_EQ(gEpochRevenueData.epochScoreTxFactor.revenue[NUMBER_OF_COMPUTORS - 1], 64LL);
    EXPECT_EQ(gEpochRevenueData.perTickTxCount[10], 9);
    EXPECT_EQ(gEpochRevenueData.perTickTxTickLeaderCount[savedTicks - 1], 4);
    EXPECT_EQ(gEpochRevenueData.perTickTxCount[savedTicks + 10], 0);
}

// A full-size revenue data file without the EpochScoreTxFactor block is rejected, not read with shifted arrays.
TEST(TestCoreRevenue, RevenueDataRemapRejectsFileWithoutEpochScoreTxFactor)
{
    constexpr unsigned long long fixedSizeWithoutEpochScoreTxFactor = revenueDataFixedSize - sizeof(EpochScoreTxFactor);
    constexpr unsigned long long fileSize = fixedSizeWithoutEpochScoreTxFactor
        + revenueDataPerTickArrays * MAX_NUMBER_OF_TICKS_PER_EPOCH * sizeof(unsigned short);
    auto file = std::make_unique<unsigned char[]>(fileSize);
    EXPECT_FALSE(remapEpochRevenueData(file.get(), fileSize, gEpochRevenueData));
}

// Window with the first highCount values set to high and the rest to low
static unsigned short quorumBestValueOf(unsigned int highCount, unsigned short high, unsigned short low)
{
    static unsigned short values[REVENUE_FACTOR_WINDOW_SIZE];
    for (unsigned int k = 0; k < REVENUE_FACTOR_WINDOW_SIZE; k++)
    {
        values[k] = (k < highCount) ? high : low;
    }
    return quorumBestValue<REVENUE_FACTOR_WINDOW_SIZE, QUORUM>(values, high > low ? high : low);
}

// The QUORUM-th best value: QUORUM values at a level reach it, QUORUM - 1 do not.
TEST(TestCoreRevenue, QuorumBestValue)
{
    EXPECT_EQ(quorumBestValueOf(QUORUM, 7, 3), 7);
    EXPECT_EQ(quorumBestValueOf(QUORUM + 1, 7, 3), 7);
    EXPECT_EQ(quorumBestValueOf(QUORUM - 1, 7, 3), 3);
    EXPECT_EQ(quorumBestValueOf(QUORUM - 1, 7, 0), 0);
    EXPECT_EQ(quorumBestValueOf(REVENUE_FACTOR_WINDOW_SIZE, 5, 5), 5);
    EXPECT_EQ(quorumBestValueOf(0, 0, 0), 0);
    EXPECT_EQ(quorumBestValueOf(QUORUM, 0xFFFF, 0), 0xFFFF);
    EXPECT_EQ(quorumBestValueOf(QUORUM - 1, 0xFFFF, 0xFFFE), 0xFFFE);

    // Pseudo-random windows against a sorted copy, the result does not depend on the order of the values
    // and maxValue may be any value not below the highest one
    static unsigned short values[REVENUE_FACTOR_WINDOW_SIZE];
    const unsigned int ranges[4] = { 2, 10, 1000, 0x10000 };
    unsigned long long state = 0x13198A2E03707344ULL;
    for (unsigned int round = 0; round < 40; round++)
    {
        unsigned short maxValue = 0;
        for (unsigned int k = 0; k < REVENUE_FACTOR_WINDOW_SIZE; k++)
        {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            values[k] = (unsigned short)((unsigned int)(state >> 33) % ranges[round % 4]);
            if (values[k] > maxValue)
            {
                maxValue = values[k];
            }
        }
        std::vector<unsigned short> sorted(values, values + REVENUE_FACTOR_WINDOW_SIZE);
        std::sort(sorted.begin(), sorted.end(), std::greater<unsigned short>());
        EXPECT_EQ((quorumBestValue<REVENUE_FACTOR_WINDOW_SIZE, QUORUM>(values, maxValue)), sorted[QUORUM - 1]);
        EXPECT_EQ((quorumBestValue<REVENUE_FACTOR_WINDOW_SIZE, QUORUM>(values, 0xFFFF)), sorted[QUORUM - 1]);
    }
}

// Other value counts and quorums: of (9, 1, 4, 7, 2) the best is 9, the 3rd best 4, the 5th best 1.
TEST(TestCoreRevenue, QuorumBestValueOtherCountAndQuorum)
{
    const unsigned short values[5] = { 9, 1, 4, 7, 2 };
    EXPECT_EQ((quorumBestValue<5, 1>(values, 9)), 9);
    EXPECT_EQ((quorumBestValue<5, 3>(values, 9)), 4);
    EXPECT_EQ((quorumBestValue<5, 5>(values, 9)), 1);
    // Only the first 3 values: the 2nd best of (9, 1, 4)
    EXPECT_EQ((quorumBestValue<3, 2>(values, 9)), 4);
}

// Feed an epoch of N ticks where every tick has baseValues in dims [0, dimCount), except the listed ticks
struct TickTxFactorOverride
{
    unsigned int tick;
    unsigned int values[3];
};

static void runTickTxFactorEpoch(unsigned int N, unsigned int initialTick, const unsigned int* baseValues, unsigned int dimCount,
    const TickTxFactorOverride* overrides, unsigned int overrideCount)
{
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    gMultiDimRevenue.initialTick = initialTick;
    static unsigned int obs[REVENUE_TX_DIM];
    for (unsigned int t = 0; t < N; t++)
    {
        setMem(obs, sizeof(obs), 0);
        const unsigned int* values = baseValues;
        for (unsigned int o = 0; o < overrideCount; o++)
        {
            if (overrides[o].tick == t)
            {
                values = overrides[o].values;
            }
        }
        for (unsigned int d = 0; d < dimCount; d++)
        {
            obs[d] = values[d];
        }
        revenueOnTick(t, obs);
    }
    scoreEpochEdgeTicks(N);
}

// Etalon (3, 3, 3) with a tick at (4, 2, 2): min vector (3, 2, 2), sqrt(9 + 4 + 4) / sqrt(27) = 79.3% for that tick,
// every other tick is full.
// The first 3 low ticks are an interior tick and the first and the last tick with a TX factor, each with another leader.
// The other 4 are the ticks next to those and the first and the last tick of the epoch: no TX factor, nothing changes.
TEST(TestCoreRevenue, TickTxFactorMinVectorAgainstEtalon)
{
    constexpr unsigned int N = 4 * NUMBER_OF_COMPUTORS + 100;
    constexpr unsigned int initialTick = 1000;
    constexpr unsigned int firstTick = REVENUE_FACTOR_WINDOW_BEFORE;
    constexpr unsigned int lastTick = N - (REVENUE_FACTOR_WINDOW_SIZE - REVENUE_FACTOR_WINDOW_BEFORE);
    const unsigned int base[3] = { 3, 3, 3 };
    const TickTxFactorOverride low[7] = { { 2 * NUMBER_OF_COMPUTORS + 7, { 4, 2, 2 } }, { firstTick, { 4, 2, 2 } }, { lastTick, { 4, 2, 2 } },
        { firstTick - 1, { 4, 2, 2 } }, { lastTick + 1, { 4, 2, 2 } }, { 0, { 4, 2, 2 } }, { N - 1, { 4, 2, 2 } } };
    const unsigned long long lowFactor = math_lib::irootK64<2>(17ULL * REVENUE_SCALE * REVENUE_SCALE / 27ULL);
    EXPECT_EQ(lowFactor, 812ULL);
    runTickTxFactorEpoch(N, initialTick, base, 3, low, 7);
    unsigned long long ticks = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        const unsigned long long led = gMultiDimRevenue.tickTxFactorCount[i];
        ticks += led;
        EXPECT_TRUE(led == 3 || led == 4);
        unsigned long long expectedSum = led * REVENUE_SCALE;
        for (unsigned int c = 0; c < 3; c++)
        {
            if (i == (initialTick + low[c].tick) % NUMBER_OF_COMPUTORS)
            {
                expectedSum = (led - 1) * REVENUE_SCALE + lowFactor;
            }
        }
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorSum[i], expectedSum);
    }
    EXPECT_EQ(ticks, (unsigned long long)(N - (REVENUE_FACTOR_WINDOW_SIZE - 1)));
}

// Etalon (100, 100) with one tick at (100, 50): sqrt(100^2 + 50^2) / sqrt(2 * 100^2) = 79.0%. A tick above the etalon
// values in every dimension and a tick equal to them are full, an empty tick gets 0.
TEST(TestCoreRevenue, TickTxFactorExamples)
{
    // Every computor leads 3 ticks with a TX factor
    constexpr unsigned int N = 3 * NUMBER_OF_COMPUTORS + REVENUE_FACTOR_WINDOW_SIZE - 1;
    const unsigned int base[2] = { 100, 100 };
    const TickTxFactorOverride overrides[3] = { { 900, { 100, 50 } }, { 1000, { 500, 101 } }, { 1100, { 0, 0 } } };
    runTickTxFactorEpoch(N, 0, base, 2, overrides, 3);
    const unsigned long long halfFactor = math_lib::irootK64<2>(12500ULL * REVENUE_SCALE * REVENUE_SCALE / 20000ULL);
    EXPECT_EQ(halfFactor, 809ULL);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorCount[i], 3ULL);
        unsigned long long expectedSum = 3 * REVENUE_SCALE;
        if (i == 900 % NUMBER_OF_COMPUTORS)
        {
            expectedSum = 2 * REVENUE_SCALE + halfFactor;
        }
        if (i == 1100 % NUMBER_OF_COMPUTORS)
        {
            expectedSum = 2 * REVENUE_SCALE;
        }
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorSum[i], expectedSum);
    }
}

// A dimension with a non-zero value in fewer than QUORUM ticks of the window has etalon 0: a tick without it stays full.
TEST(TestCoreRevenue, TickTxFactorZeroEtalon)
{
    // Every computor leads 3 ticks with a TX factor
    constexpr unsigned int N = 3 * NUMBER_OF_COMPUTORS + REVENUE_FACTOR_WINDOW_SIZE - 1;
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    static unsigned int obs[REVENUE_TX_DIM];
    for (unsigned int t = 0; t < N; t++)
    {
        setMem(obs, sizeof(obs), 0);
        // Leaders 0 .. QUORUM - 2 send it: QUORUM - 1 non-zero values in every window
        obs[REVENUE_TX_DIM - 1] = (t % NUMBER_OF_COMPUTORS < QUORUM - 1) ? 5 : 0;
        revenueOnTick(t, obs);
    }
    scoreEpochEdgeTicks(N);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorCount[i], 3ULL);
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorSum[i], 3 * REVENUE_SCALE);
    }

    // One more sender: QUORUM non-zero values, the etalon is 5 and the leaders without it get 0
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    for (unsigned int t = 0; t < N; t++)
    {
        setMem(obs, sizeof(obs), 0);
        obs[REVENUE_TX_DIM - 1] = (t % NUMBER_OF_COMPUTORS < QUORUM) ? 5 : 0;
        revenueOnTick(t, obs);
    }
    scoreEpochEdgeTicks(N);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorCount[i], 3ULL);
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorSum[i], (i < QUORUM) ? 3 * REVENUE_SCALE : 0ULL);
    }
}

// Pseudo-random epoch against a direct implementation: sort each dimension's window, take the QUORUM-th best value.
// The ticks whose window does not lie inside the epoch are excluded.
static void checkTickTxFactorAgainstDirectComputation(unsigned int N)
{
    constexpr unsigned int initialTick = 12345;
    constexpr unsigned int usedDims = 5;
    const unsigned int dims[usedDims] = { 3, NUMBER_OF_COMPUTORS - 1, NUMBER_OF_COMPUTORS, NUMBER_OF_COMPUTORS + 3, REVENUE_TX_DIM - 1 };
    // Chance in percent of a non-zero value and the highest value, per used dimension
    const unsigned int chance[usedDims] = { 20, 67, 80, 66, 95 };
    const unsigned int highest[usedDims] = { 1, 1, 3, 2, 40 };

    std::vector<std::vector<unsigned int>> values(N, std::vector<unsigned int>(usedDims, 0));
    unsigned long long state = 0x243F6A8885A308D3ULL;
    for (unsigned int t = 0; t < N; t++)
    {
        for (unsigned int j = 0; j < usedDims; j++)
        {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            const unsigned int roll = (unsigned int)(state >> 33) % 100;
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            const unsigned int value = 1 + (unsigned int)(state >> 33) % highest[j];
            // Every 50th tick is empty
            values[t][j] = (roll < chance[j] && t % 50 != 49) ? value : 0;
        }
    }

    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    gMultiDimRevenue.initialTick = initialTick;
    static unsigned int obs[REVENUE_TX_DIM];
    for (unsigned int t = 0; t < N; t++)
    {
        setMem(obs, sizeof(obs), 0);
        for (unsigned int j = 0; j < usedDims; j++)
        {
            obs[dims[j]] = values[t][j];
        }
        revenueOnTick(t, obs);
    }
    scoreEpochEdgeTicks(N);

    std::vector<unsigned long long> sum(NUMBER_OF_COMPUTORS, 0);
    std::vector<unsigned long long> count(NUMBER_OF_COMPUTORS, 0);
    unsigned int lowTicks = 0;
    for (unsigned int t = REVENUE_FACTOR_WINDOW_BEFORE; t - REVENUE_FACTOR_WINDOW_BEFORE + REVENUE_FACTOR_WINDOW_SIZE <= N; t++)
    {
        unsigned long long minLengthSq = 0;
        unsigned long long etalonLengthSq = 0;
        for (unsigned int j = 0; j < usedDims; j++)
        {
            std::vector<unsigned int> window;
            for (unsigned int k = 0; k < REVENUE_FACTOR_WINDOW_SIZE; k++)
            {
                window.push_back(values[t - REVENUE_FACTOR_WINDOW_BEFORE + k][j]);
            }
            std::sort(window.begin(), window.end(), std::greater<unsigned int>());
            const unsigned long long etalon = window[QUORUM - 1];
            const unsigned long long minValue = std::min<unsigned long long>(values[t][j], etalon);
            minLengthSq += minValue * minValue;
            etalonLengthSq += etalon * etalon;
        }
        unsigned long long factor = REVENUE_SCALE;
        if (etalonLengthSq)
        {
            factor = math_lib::irootK64<2>(minLengthSq * REVENUE_SCALE * REVENUE_SCALE / etalonLengthSq);
        }
        if (factor < REVENUE_SCALE)
        {
            lowTicks++;
        }
        sum[(initialTick + t) % NUMBER_OF_COMPUTORS] += factor;
        count[(initialTick + t) % NUMBER_OF_COMPUTORS]++;
    }
    EXPECT_GT(lowTicks, 100U);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorSum[i], sum[i]);
        EXPECT_EQ(gMultiDimRevenue.tickTxFactorCount[i], count[i]);
    }
}

TEST(TestCoreRevenue, TickTxFactorMatchesDirectComputation)
{
    checkTickTxFactorAgainstDirectComputation(2 * NUMBER_OF_COMPUTORS + 137);
    checkTickTxFactorAgainstDirectComputation(3 * NUMBER_OF_COMPUTORS + 311);
}

// Paid revenue follows REVENUE_PAY_TICK_TX_FACTOR: the sum of the TX factors of the ticks led divided by the number of
// such ticks, or the epoch-score TX factor
// (txScore against the 451st-highest). The epoch-score TX factor and its revenue are saved either way.
TEST(TestCoreRevenue, PaidRevenueFollowsTxFactorSwitch)
{
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        // Mean TX factor: REVENUE_SCALE / 2 for the first half, 3/4 for the rest
        gMultiDimRevenue.tickTxFactorCount[i] = 100;
        gMultiDimRevenue.tickTxFactorSum[i] = (i < NUMBER_OF_COMPUTORS / 2) ? 50 * REVENUE_SCALE : 75 * REVENUE_SCALE;
        // Epoch score: 1 of 4 computors at half of the others
        gMultiDimRevenue.txScore[i] = (i % 4 == 0) ? 500 : 1000;
    }
    // No ticks led: no TX factor
    gMultiDimRevenue.tickTxFactorCount[7] = 0;
    gMultiDimRevenue.tickTxFactorSum[7] = 0;
    computeMultiDimRevenue();

    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        long long tickRevenue = (i < NUMBER_OF_COMPUTORS / 2) ? REVENUE_IPC / 2 : REVENUE_IPC * 3 / 4;
        if (i == 7)
        {
            tickRevenue = 0;
        }
        const long long epochScoreRevenue = (i % 4 == 0) ? REVENUE_IPC / 2 : REVENUE_IPC;
        EXPECT_EQ(gMultiDimRevenue.revenue[i], REVENUE_PAY_TICK_TX_FACTOR ? tickRevenue : epochScoreRevenue);
        EXPECT_EQ(gEpochRevenueData.epochScoreTxFactor.txFactor[i], (i % 4 == 0) ? REVENUE_SCALE / 2 : REVENUE_SCALE);
        EXPECT_EQ(gEpochRevenueData.epochScoreTxFactor.revenue[i], epochScoreRevenue);
    }
}
