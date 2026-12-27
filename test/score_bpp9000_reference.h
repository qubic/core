#pragma once

#include "../src/mining/score_common.h"
#include "../src/mining/rating.h"
#include "../src/mining/task_file.h"
#include "score_common_reference.h"
#include "kangaroo_twelve.h"

#include <vector>
#include <cstring>

// Independent reference for the bpp9000 autonomous scorer (trits {0,1,2}, 2 = UNKNOWN, no inputs).
namespace score_bpp9000_reference
{

template <typename Params>
struct Miner
{
    static constexpr unsigned long long numberOfInputNeurons = Params::numberOfInputNeurons;
    static constexpr unsigned long long numberOfOutputNeurons = Params::numberOfOutputNeurons;
    static constexpr unsigned long long sequenceLength = Params::sequenceLength;
    static constexpr unsigned long long windowWidth = Params::windowWidth;
    static constexpr unsigned long long maxNumberOfTicks = Params::maxNumberOfTicks;
    static constexpr unsigned long long numberOfNeighbors = Params::numberOfNeighbors;
    static constexpr unsigned long long populationThreshold = Params::populationThreshold;
    static constexpr unsigned long long numberOfMutations = Params::numberOfMutations;
    static constexpr unsigned int solutionThreshold = Params::solutionThreshold;
    static constexpr unsigned long long shiftCap = Params::shiftCap;

    static constexpr unsigned long long maxNumberOfNeurons = populationThreshold;
    static constexpr unsigned long long numberOfWindows = sequenceLength - windowWidth;

    static constexpr unsigned char TRIT_UNKNOWN = 2;
    static constexpr unsigned int INFINITE_ERROR = 0xFFFFFFFFU;
    static constexpr unsigned int INVALID_SCORE_VALUE = 0xFFFFFFFFU;
    static constexpr unsigned long long lutSize = 9;   // 3^numberOfNeighbors, base-3 index t0 + 3*t1
    // The graded neuron. A tick on which it is not UNKNOWN is an emit.
    static constexpr unsigned long long outputNeuron = 0;
    static constexpr unsigned int MAX_CHANGES_PER_STEP = 10;
    static constexpr unsigned char BPP9000_MODE_WIRING = 2;
    static constexpr unsigned long long numberOfLinks = populationThreshold * numberOfNeighbors;
    // shift advances while the frame error stays <= this value.
    static constexpr unsigned int advanceThreshold = BPP9000_ADVANCE_THRESHOLD;

    static_assert(numberOfNeighbors == 2, "the LUT index is hardcoded for 2 neighbors");
    static_assert(numberOfOutputNeurons == 1, "score() grades only output neuron 0");
    static_assert(numberOfWindows >= 1 && numberOfWindows < sequenceLength, "the emit count must be positive and within the target sequence");
    static_assert(maxNumberOfTicks > shiftCap + windowWidth, "maxNumberOfTicks must exceed the deepest emit count so all emits can fit");
    static_assert(shiftCap >= 1 && shiftCap <= numberOfWindows, "shiftCap must keep the last frame inside the data");
    static_assert(populationThreshold <= 65536, "the transfer index is 16-bit");

    // Root material drawn from the pubkey over the epoch pool: trit bytes plus one unsigned long long per link.
    struct RootMaterial
    {
        unsigned char lut[maxNumberOfNeurons * lutSize];
        unsigned long long wire[numberOfLinks];
    };
    static_assert(sizeof(RootMaterial)
            == maxNumberOfNeurons * lutSize + numberOfLinks * sizeof(unsigned long long),
        "RootMaterial must be padding-free");

    static constexpr unsigned long long mutationSeedCount = numberOfMutations * MAX_CHANGES_PER_STEP;
    static constexpr unsigned long long mutationSeedPaddedCount =
        ((mutationSeedCount * sizeof(unsigned long long) + 63) / 64) * 64 / sizeof(unsigned long long);

    std::vector<unsigned char> poolVec;

    unsigned char targetOutputs[sequenceLength];

    // Working state the walk mutates and scores.
    unsigned int neighborIndices[numberOfLinks];
    unsigned char curLut[maxNumberOfNeurons * lutSize];

    unsigned int prevNeighborIndices[numberOfLinks];
    unsigned char prevLut[maxNumberOfNeurons * lutSize];
    unsigned int bestNeighborIndices[numberOfLinks];
    unsigned char bestLut[maxNumberOfNeurons * lutSize];

    // A tick updates the neurons in place in ascending index order, so neuron n reads this tick's
    // values of the neurons below it and the previous tick's values of the others.
    unsigned char neuronOut[maxNumberOfNeurons];

    // Rolling-frame position; every score() grades [shift, shift + windowWidth).
    unsigned long long shift = 0;
    // Last frame a walk may reach; the frames after it have no targets yet.
    unsigned long long shiftLimit = shiftCap;
    // Rating of the network the walk starts from (the parent; the root for a standalone walk) on the
    // walk's own frames, before any mutation.
    score_engine::Rating parentRating = { score_engine::Rating::INVALID_ERROR, 0 };

    RootMaterial rootMaterial;
    unsigned long long mutationSeed[mutationSeedPaddedCount];

    // Build the pool from the mining seed (once, before scoring).
    void initialize(const unsigned char miningSeed[32])
    {
        poolVec.resize(score_reference::POOL_VEC_PADDING_SIZE);
        score_reference::generateRandom2Pool(miningSeed, poolVec.data());
    }

    // The network is derived, so only the target output column of each data row is read here.
    bool loadTaskFromMemory(const unsigned char* topoBlock, const unsigned char* dataBlock)
    {
        (void)topoBlock;

        const unsigned long long inBytes = score_task_file::packedBytes(numberOfInputNeurons);
        const unsigned long long outBytes = score_task_file::packedBytes(numberOfOutputNeurons);
        const unsigned long long rowBytes = inBytes + outBytes;
        for (unsigned long long t = 0; t < sequenceLength; ++t)
        {
            unsigned char outTrit[numberOfOutputNeurons];
            if (!score_task_file::unpackTrits(dataBlock + t * rowBytes + inBytes, numberOfOutputNeurons, outTrit))
            {
                return false;
            }
            targetOutputs[t] = outTrit[0];
        }
        return true;
    }

    // Autonomous rollout from every neuron at UNKNOWN, a tick on which the output neuron is not UNKNOWN is a
    // graded emit, timeout at maxNumberOfTicks.
    unsigned int score()
    {
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            neuronOut[n] = TRIT_UNKNOWN;
        }

        unsigned int failures = 0;
        unsigned long long counter = 0;
        unsigned long long ticks = 0;
        while (counter < shift + windowWidth)
        {
            if (++ticks >= maxNumberOfTicks)
            {
                return INFINITE_ERROR;
            }

            for (unsigned long long n = 0; n < populationThreshold; ++n)
            {
                const unsigned long long t0 = neuronOut[neighborIndices[n * numberOfNeighbors + 0]];
                const unsigned long long t1 = neuronOut[neighborIndices[n * numberOfNeighbors + 1]];
                neuronOut[n] = curLut[n * lutSize + (t0 + 3 * t1)];
            }

            if (neuronOut[outputNeuron] != TRIT_UNKNOWN)
            {
                if (counter >= shift && neuronOut[outputNeuron] != targetOutputs[counter])
                {
                    failures++;
                }
                counter++;
            }
        }
        return failures;
    }

    // One rewiring per seed: the link moves to a different neuron.
    void mutateWiring(unsigned long long seed)
    {
        const unsigned long long flatSlot = seed % numberOfLinks;
        unsigned int target = (unsigned int)((seed / numberOfLinks) % populationThreshold);
        const unsigned int previous = neighborIndices[flatSlot];
        while (target == previous)
        {
            target = (unsigned int)((target + 1) % populationThreshold);
        }
        neighborIndices[flatSlot] = target;
    }

    void deriveRootMaterial(const unsigned char* seed)
    {
        unsigned char rootHash[32];
        KangarooTwelve(seed, 32, rootHash, 32);
        score_reference::random2(rootHash, poolVec.data(), (unsigned char*)&rootMaterial, sizeof(rootMaterial));
    }

    void deriveMutationSeeds(const unsigned char* publicKey, const unsigned char* nonce, const unsigned char* anchorTickDigest)
    {
        unsigned char searchHash[32];
        unsigned char combined[96];
        memcpy(combined, publicKey, 32);
        memcpy(combined + 32, nonce, 32);
        combined[32] = 0;
        combined[33] = 0;
        combined[34] = 0;
        unsigned int combinedSize = 64;
        if (anchorTickDigest != nullptr)
        {
            memcpy(combined + 64, anchorTickDigest, 32);
            combinedSize = 96;
        }
        KangarooTwelve(combined, combinedSize, searchHash, 32);
        score_reference::random2(searchHash, poolVec.data(), (unsigned char*)&mutationSeed, sizeof(mutationSeed));
    }

    void applyRootMaterial()
    {
        for (unsigned long long i = 0; i < maxNumberOfNeurons * lutSize; ++i)
        {
            curLut[i] = (unsigned char)(rootMaterial.lut[i] % 3);
        }
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            neighborIndices[i] = (unsigned int)(rootMaterial.wire[i] % populationThreshold);
        }
    }

    void snapshotPrev()
    {
        memcpy(prevNeighborIndices, neighborIndices, sizeof(prevNeighborIndices));
        memcpy(prevLut, curLut, sizeof(prevLut));
    }

    void rollbackPrev()
    {
        memcpy(neighborIndices, prevNeighborIndices, sizeof(neighborIndices));
        memcpy(curLut, prevLut, sizeof(curLut));
    }

    void snapshotBest()
    {
        memcpy(bestNeighborIndices, neighborIndices, sizeof(bestNeighborIndices));
        memcpy(bestLut, curLut, sizeof(bestLut));
    }

    // nonce[1] layout: bits 0-3 = L in [1, MAX_CHANGES_PER_STEP], bits 4-5 = BPP9000_MODE_WIRING, bits 6-7 = 0.
    static unsigned int changesPerStep(const unsigned char* nonce)
    {
        return nonce[1] & 0x0F;
    }

    static bool isCanonicalNonceCommon(const unsigned char* nonce)
    {
        const unsigned int L = nonce[1] & 0x0F;
        const unsigned char mode = (unsigned char)((nonce[1] >> 4) & 0x03);
        return (nonce[0] == score_engine::AlgoType::Bpp9000)
            && (L >= 1)
            && (L <= MAX_CHANGES_PER_STEP)
            && (mode == BPP9000_MODE_WIRING)
            && ((nonce[1] & 0xC0) == 0);
    }

    static bool isCanonicalStandaloneNonce(const unsigned char* nonce)
    {
        return isCanonicalNonceCommon(nonce) && (nonce[2] == 0);
    }

    // Slides the frame while this fixed network holds it; stops when it cannot, or at shiftLimit.
    score_engine::Rating advanceShift()
    {
        for (;;)
        {
            const unsigned int frameError = score();
            if (frameError > advanceThreshold)
            {
                return score_engine::Rating{ frameError, (unsigned int)shift };
            }
            if (shift >= shiftLimit)
            {
                return score_engine::Rating{ frameError, (unsigned int)shift };
            }
            shift++;
        }
    }

    // Anti-attractor walk: L mutations/step, explore for K steps then exploit, one-step rollback of the
    // network and the shift. Explore compares error and records nothing; exploit compares the rating.
    // Returns the committed rating, leaving that network in best*.
    score_engine::Rating computeScoreFromCurrent(unsigned int L, unsigned long long K)
    {
        score_engine::Rating cur = advanceShift();
        score_engine::Rating best = cur;
        parentRating = cur;
        snapshotBest();

        for (unsigned long long s = 0; s < numberOfMutations; ++s)
        {
            snapshotPrev();
            const unsigned long long prevShift = shift;

            for (unsigned int i = 0; i < L; ++i)
            {
                mutateWiring(mutationSeed[s * MAX_CHANGES_PER_STEP + i]);
            }

            const score_engine::Rating r = advanceShift();

            // A timed-out rollout is never accepted, in either phase.
            if (s < K)
            {
                // Anti-attractor: takes only a worse-or-equal error, and records nothing.
                if (r.isValid() && r.errorWorseOrEqual(cur))
                {
                    cur = r;
                }
                else
                {
                    rollbackPrev();
                    shift = prevShift;
                }
            }
            else
            {
                // Takes anything no worse than where the walk stands.
                if (r.isValid() && r.isNotWorseThan(cur))
                {
                    cur = r;
                }
                else
                {
                    rollbackPrev();
                    shift = prevShift;
                }

                // Records on the same keep-if-not-worse test as the accept above.
                if (cur.isValid() && cur.isNotWorseThan(best))
                {
                    best = cur;
                    snapshotBest();
                }
            }
        }

        shift = best.shift;
        return best;
    }

    // Ant colony walk from the parent in cur*. No score if limit > shiftCap or parentShift > limit.
    score_engine::Rating computeScoreFromParentShift(unsigned long long parentShift, unsigned long long limit, unsigned int L,
        unsigned long long K)
    {
        parentRating = score_engine::Rating::worst();
        if (limit > shiftCap || parentShift > limit)
        {
            return score_engine::Rating::worst();
        }
        shiftLimit = limit;
        shift = parentShift;
        return computeScoreFromCurrent(L, K);
    }

    // Standalone: root from the pubkey, walk with K = 0 (no explore). A non-canonical nonce rates worst.
    score_engine::Rating computeScore(const unsigned char* publicKey, const unsigned char* nonce)
    {
        if (!isCanonicalStandaloneNonce(nonce))
        {
            parentRating = score_engine::Rating::worst();
            return score_engine::Rating::worst();
        }
        const unsigned int L = changesPerStep(nonce);

        deriveRootMaterial(publicKey);
        deriveMutationSeeds(publicKey, nonce, nullptr);
        applyRootMaterial();

        shift = 0;   // standalone has no parent, so the frame starts at the first window
        shiftLimit = shiftCap;
        return computeScoreFromCurrent(L, 0);
    }
};

}
