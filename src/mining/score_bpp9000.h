#pragma once

// bpp9000 scorer: every build returns the same Rating and best ANN bytes as test/score_bpp9000_reference.h

#include "score_common.h"
#include "rating.h"
#include "task_file.h"
#include "trit_pack.h"

namespace score_engine
{

static constexpr unsigned int BPP9000_MAX_CHANGES_PER_STEP = 10;

// Rewiring is the only mutation. nonce[1] bits 4-5 must be 2.
static constexpr unsigned char BPP9000_MODE_WIRING = 2;

// Type T when B holds, else type F.
template<bool B, typename T, typename F>
struct PickBpp9000Type
{
    using type = T;
};

template<typename T, typename F>
struct PickBpp9000Type<false, T, F>
{
    using type = F;
};

template<typename Params>
struct ScoreBpp9000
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
    static constexpr unsigned int outputNeuron = 0;

    // The shift advances while the frame error stays <= advanceThreshold.
    static constexpr unsigned int advanceThreshold = BPP9000_ADVANCE_THRESHOLD;

    static constexpr unsigned long long numberOfLinks = populationThreshold * numberOfNeighbors;

    static_assert(numberOfNeighbors == 2, "the LUT index is hardcoded for 2 neighbors");
    static_assert(populationThreshold % 64 == 0, "populationThreshold must be a multiple of 64 so sizeof(RootMaterial) stays a multiple of 64 for the random2 draw");
    static_assert(populationThreshold >= 128, "the engine supports populations of 128 and more only");
    static_assert(numberOfOutputNeurons == 1, "score() grades only output neuron 0");
    static_assert(numberOfWindows >= 1 && numberOfWindows < sequenceLength, "the frame must leave targets after it");
    static_assert(shiftCap >= 1 && shiftCap <= numberOfWindows, "shiftCap must be positive and keep the last frame inside the data");
    static_assert(maxNumberOfTicks > shiftCap + windowWidth, "maxNumberOfTicks must exceed the deepest emit count so all emits can fit");
    static_assert(advanceThreshold < windowWidth, "the advance gate must be reachable inside one frame");
    // The frame-0 floor sits between the advance gate and the frame width.
    static_assert(solutionThreshold > advanceThreshold && solutionThreshold < windowWidth, "the frame-0 floor must admit some root and still reject the worst");
    static_assert(populationThreshold <= 65536, "ANN.neighbor is a 16-bit transfer index");

    static unsigned int changesPerStep(const unsigned char* nonce)
    {
        return nonce[1] & 0x0F;
    }

    // nonce[1]: bits 0-3 = L in [1, BPP9000_MAX_CHANGES_PER_STEP], bits 4-5 = BPP9000_MODE_WIRING, bits 6-7 = 0.
    static bool isCanonicalNonceCommon(const unsigned char* nonce)
    {
        const unsigned int L = nonce[1] & 0x0F;
        const unsigned char mode = (unsigned char)((nonce[1] >> 4) & 0x03);
        return (getAlgoType(nonce) == AlgoType::Bpp9000)
            && (L >= 1)
            && (L <= BPP9000_MAX_CHANGES_PER_STEP)
            && (mode == BPP9000_MODE_WIRING)
            && ((nonce[1] & 0xC0) == 0);
    }

    static bool isCanonicalStandaloneNonce(const unsigned char* nonce)
    {
        return isCanonicalNonceCommon(nonce) && (nonce[2] == 0);
    }

    static bool isCanonicalAntNonce(const unsigned char* nonce)
    {
        return isCanonicalNonceCommon(nonce) && (nonce[2] <= numberOfMutations);
    }

    struct RootMaterial
    {
        unsigned char lut[maxNumberOfNeurons * lutSize];
        unsigned long long wire[numberOfLinks];
    };
    static_assert(sizeof(RootMaterial)
            == maxNumberOfNeurons * lutSize + numberOfLinks * sizeof(unsigned long long),
        "RootMaterial must be padding-free");
    static_assert(sizeof(RootMaterial) % 64 == 0, "root-material draw must be 64-byte aligned for random2");
    static constexpr unsigned long long mutationSeedCount = numberOfMutations * BPP9000_MAX_CHANGES_PER_STEP;
    static constexpr unsigned long long mutationSeedPaddedCount =
        ((mutationSeedCount * sizeof(unsigned long long) + 63) / 64) * 64 / sizeof(unsigned long long);

    // Every neuron starts at UNKNOWN, so a network is its wiring and its LUTs.
    struct ANN
    {
        unsigned short neighbor[numberOfLinks];
        unsigned char lut[maxNumberOfNeurons * lutSize];
    };
    static_assert(sizeof(ANN) == numberOfLinks * sizeof(unsigned short) + maxNumberOfNeurons * lutSize,
        "ANN must be padding-free");

    // Stored wiring indices use only the bits the population needs.
    static constexpr unsigned int neighborIndexBits = bitsToIndex(populationThreshold);

    using StoredNeighbors = PackedIndices<numberOfLinks, neighborIndexBits>;
    using StoredLut = PackedBase3<maxNumberOfNeurons * lutSize>;

    static constexpr unsigned long long storedAnnDataBytes = sizeof(StoredNeighbors) + sizeof(StoredLut);
    // Pads StoredAnn to a multiple of 8 bytes (at least 1) so a struct holding it has no implicit gap.
    static constexpr unsigned long long storedAnnPadBytes = 8 - (storedAnnDataBytes % 8);

    // In-store form: byte arrays only, so alignment 1 and padding-free.
    struct StoredAnn
    {
        StoredNeighbors neighbor;
        StoredLut lut;
        unsigned char padding[storedAnnPadBytes];
    };
    static_assert(sizeof(StoredAnn) == storedAnnDataBytes + storedAnnPadBytes,
        "StoredAnn must be padding-free");
    static_assert(sizeof(StoredAnn) % 8 == 0,
        "StoredAnn must be eight-byte sized so the structs holding it have no implicit gap");

    static void store(const ANN& a, StoredAnn& out)
    {
        out.neighbor.pack(a.neighbor);
        out.lut.pack(a.lut);
        for (unsigned long long i = 0; i < storedAnnPadBytes; ++i)
        {
            out.padding[i] = 0;
        }
    }

    static void load(const StoredAnn& s, ANN& out)
    {
        s.neighbor.unpack(out.neighbor);
        s.lut.unpack(out.lut);
    }

    unsigned char targetOutputs[sequenceLength];

    unsigned int neighborIndices[numberOfLinks];
    unsigned char curLut[maxNumberOfNeurons * lutSize];

    unsigned int prevNeighborIndices[numberOfLinks];
    unsigned char prevLut[maxNumberOfNeurons * lutSize];
    unsigned int bestNeighborIndices[numberOfLinks];
    unsigned char bestLut[maxNumberOfNeurons * lutSize];

    unsigned long long shift = 0;
    // Last frame the walk in progress may reach, at most shiftCap. Set by the entry points.
    unsigned long long shiftLimit = shiftCap;
    // Rating of the network the walk starts from (the parent, the root for a standalone walk) on the
    // walk's own frames, before any mutation.
    Rating parentRating = { Rating::INVALID_ERROR, 0 };

    // Single-network state, one trit per byte.
    unsigned char neuronOut[maxNumberOfNeurons];

    RootMaterial rootMaterial;
    unsigned long long mutationSeed[mutationSeedPaddedCount];

    static constexpr unsigned long long speculationBatchCap = 80;

    void initMemory()
    {
    }

    bool loadTaskFromMemory(const unsigned char* topoBlock, const unsigned char* dataBlock)
    {
        (void)topoBlock;

        const unsigned long long inBytes = score_task_file::packedBytes(numberOfInputNeurons);
        const unsigned long long outBytes = score_task_file::packedBytes(numberOfOutputNeurons);
        const unsigned long long rowBytes = inBytes + outBytes;
        for (unsigned long long t = 0; t < sequenceLength; ++t)
        {
            auto& outTrit = taskOutTrit;
            if (!score_task_file::unpackTrits(dataBlock + t * rowBytes + inBytes, numberOfOutputNeurons, outTrit))
            {
                return false;
            }
            targetOutputs[t] = outTrit[0];
        }
        return true;
    }

    // Replaces the first count targets with the given 0/1 values, one byte per target.
    bool loadTaskTargets(const unsigned char* targets, unsigned long long count)
    {
        if (count > sequenceLength)
        {
            return false;
        }
        copyMem(targetOutputs, targets, count);
        return true;
    }

    // Rejects out-of-range wiring and non-trit LUT bytes: the tick indexes LUTs with them.
    bool validateTopology()
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            if (neighborIndices[i] >= populationThreshold)
            {
                return false;
            }
        }
        for (unsigned long long i = 0; i < maxNumberOfNeurons * lutSize; ++i)
        {
            if (curLut[i] > TRIT_UNKNOWN)
            {
                return false;
            }
        }
        return true;
    }

    // One rewiring per seed: the link moves to a different neuron.
    void mutateWiring(unsigned long long mutationSeed)
    {
        const unsigned long long flatSlot = mutationSeed % numberOfLinks;
        unsigned int target = (unsigned int)((mutationSeed / numberOfLinks) % populationThreshold);
        const unsigned int previous = neighborIndices[flatSlot];
        while (target == previous)
        {
            target = (unsigned int)((target + 1) % populationThreshold);
        }
        neighborIndices[flatSlot] = target;
    }

    void deriveRootMaterial(const unsigned char* seed, const unsigned char* pRandom2Pool)
    {
        auto& rootHash = rootSeedHash;
        KangarooTwelve(seed, 32, rootHash, 32);
        random2(rootHash, pRandom2Pool, (unsigned char*)&rootMaterial, sizeof(rootMaterial));
    }

    void deriveMutationSeeds(
        const unsigned char* publicKey,
        const unsigned char* nonce,
        const unsigned char* anchorTickDigest,
        const unsigned char* pRandom2Pool)
    {
        auto& searchHash = searchSeedHash;
        auto& combined = searchSeedInput;
        copyMem(combined, publicKey, 32);
        copyMem(combined + 32, nonce, 32);
        combined[32] = 0;
        combined[33] = 0;
        combined[34] = 0;
        unsigned int combinedSize = 64;
        if (anchorTickDigest != nullptr)
        {
            copyMem(combined + 64, anchorTickDigest, 32);
            combinedSize = 96;
        }
        KangarooTwelve(combined, combinedSize, searchHash, 32);
        random2(searchHash, pRandom2Pool, (unsigned char*)&mutationSeed, sizeof(mutationSeed));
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

    void compact(ANN& out) const
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            out.neighbor[i] = (unsigned short)neighborIndices[i];
        }
        copyMem(out.lut, curLut, sizeof(out.lut));
    }

    void expand(const ANN& src)
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            neighborIndices[i] = src.neighbor[i];
        }
        copyMem(curLut, src.lut, sizeof(curLut));
    }

    void getBestANN(ANN& out) const
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            out.neighbor[i] = (unsigned short)bestNeighborIndices[i];
        }
        copyMem(out.lut, bestLut, sizeof(out.lut));
    }

    void snapshotPrev()
    {
        copyMem(prevNeighborIndices, neighborIndices, sizeof(prevNeighborIndices));
        copyMem(prevLut, curLut, sizeof(prevLut));
    }

    void rollbackPrev()
    {
        copyMem(neighborIndices, prevNeighborIndices, sizeof(neighborIndices));
        copyMem(curLut, prevLut, sizeof(curLut));
    }

    void snapshotBest()
    {
        copyMem(bestNeighborIndices, neighborIndices, sizeof(bestNeighborIndices));
        copyMem(bestLut, curLut, sizeof(bestLut));
    }

    // The neurons the output neuron depends on through a wiring, marked in tickMark.
    unsigned char tickMark[maxNumberOfNeurons];
    unsigned int tickStack[maxNumberOfNeurons];

    void markCone(const unsigned int* wiring)
    {
        setMem(tickMark, sizeof(tickMark), 0);
        unsigned int sp = 0;
        tickMark[outputNeuron] = 1;
        tickStack[sp++] = outputNeuron;
        while (sp > 0)
        {
            const unsigned int n = tickStack[--sp];
            for (unsigned long long r = 0; r < numberOfNeighbors; ++r)
            {
                const unsigned int src = wiring[n * numberOfNeighbors + r];
                if (!tickMark[src])
                {
                    tickMark[src] = 1;
                    tickStack[sp++] = src;
                }
            }
        }
    }

#ifndef __AVX512F__
    // Single-network tick: the marked neurons in neuron order, each overwriting its trit in neuronOut, so a neuron
    // reads this tick's trit of a lower source and the previous tick's trit of the others.
    // tickRec[i] = s0 | s1 << 16 | LUT << 32 (2 bits per entry) of neuron tickNeuron[i].
    unsigned long long tickRec[maxNumberOfNeurons];
    unsigned short tickNeuron[maxNumberOfNeurons];
    unsigned int tickCount;

    void buildTickList(const unsigned int* wiring)
    {
        markCone(wiring);
        unsigned int k = 0;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                unsigned long long packed = 0;
                for (unsigned long long e = 0; e < lutSize; ++e)
                {
                    packed |= (unsigned long long)(curLut[n * lutSize + e] & 3) << (2 * e);
                }
                const unsigned int* w = wiring + n * numberOfNeighbors;
                tickRec[k] = (unsigned long long)w[0] | ((unsigned long long)w[1] << 16) | (packed << 32);
                tickNeuron[k] = (unsigned short)n;
                ++k;
            }
        }
        tickCount = k;
    }

    // Every neuron UNKNOWN, ticking the given wiring.
    void startTicksFrom(const unsigned int* wiring)
    {
        buildTickList(wiring);
        setMem(neuronOut, sizeof(neuronOut), TRIT_UNKNOWN);
    }

    void startTicks()
    {
        startTicksFrom(neighborIndices);
    }

    void tick()
    {
        const unsigned int count = tickCount;
        for (unsigned int i = 0; i < count; ++i)
        {
            const unsigned long long r = tickRec[i];
            const unsigned int t0 = neuronOut[r & 0xFFFF];
            const unsigned int t1 = neuronOut[(r >> 16) & 0xFFFF];
            neuronOut[tickNeuron[i]] = (unsigned char)((r >> (32 + 2 * (t0 + 3 * t1))) & 3);
        }
    }

    unsigned int tritOf(unsigned int n) const
    {
        return neuronOut[n];
    }
#endif

    // L mutations/step, explore for K steps then exploit, one-step rollback of the network and shift.
    // Runs at most maxSteps steps from s, stopping after the first rejected step if stopOnReject is set. Returns
    // the next step and counts the accepted steps, cur and best follow the walk and best* holds best's network.
    unsigned long long rollSteps(unsigned long long s, unsigned int L, unsigned long long K, Rating& cur, Rating& best,
        bool stopOnReject, unsigned long long maxSteps, unsigned int& acceptedSteps)
    {
        const unsigned long long sEnd = (numberOfMutations - s < maxSteps) ? numberOfMutations : s + maxSteps;
        acceptedSteps = 0;
        while (s < sEnd)
        {
            snapshotPrev();
            const unsigned long long prevShift = shift;

            for (unsigned int i = 0; i < L; ++i)
            {
                mutateWiring(mutationSeed[s * BPP9000_MAX_CHANGES_PER_STEP + i]);
            }

            // An exploit step whose first frame passes this bound is rejected, so its rollout stops there.
            const unsigned int doomBound = (s < K) ? INFINITE_ERROR : ((cur.error > advanceThreshold) ? cur.error : advanceThreshold);
            const Rating r = advanceShift(doomBound);
            bool accepted = false;

            // A timed-out rollout is never accepted.
            if (s < K)
            {
                // Explore (anti-attractor): worse-or-equal error only, records nothing.
                if (r.isValid() && r.errorWorseOrEqual(cur))
                {
                    cur = r;
                    accepted = true;
                }
                else
                {
                    rollbackPrev();
                    shift = prevShift;
                }
            }
            else
            {
                // Exploit: anything no worse than where the walk stands.
                if (r.isValid() && r.isNotWorseThan(cur))
                {
                    cur = r;
                    accepted = true;
                }
                else
                {
                    rollbackPrev();
                    shift = prevShift;
                }

                // Records on the same test as the accept above.
                if (cur.isValid() && cur.isNotWorseThan(best))
                {
                    best = cur;
                    snapshotBest();
                }
            }
            ++s;
            if (accepted)
            {
                ++acceptedSteps;
            }
            else if (stopOnReject)
            {
                break;
            }
        }
        return s;
    }

    // The rest of the walk one step at a time. Returns the best rating, leaving that network in best*.
    Rating rollingStepsFrom(unsigned long long sStart, unsigned int L, unsigned long long K, Rating cur, Rating best)
    {
        unsigned int acceptedSteps = 0;
        rollSteps(sStart, L, K, cur, best, false, numberOfMutations, acceptedSteps);
        shift = best.shift;
        return best;
    }

#ifdef __AVX512F__

    // Single-network engine: the neurons the output neuron depends on, placed by level, a level ticked in one step.
    // A neuron's level is above the level of each lower source and not below the level of each lower neuron that
    // reads it, and a pass reads every source before it writes, so a neuron reads this tick's trit of a lower source
    // and the previous tick's trit of the others. Within a level positions follow neuron order, so neuron 0 is at
    // position 0.
    static constexpr unsigned long long B = populationThreshold / 64;
    static constexpr unsigned long long PBYTES = populationThreshold / 8;
    static constexpr unsigned long long PWINDOWS = (PBYTES + 127) / 128;
    // Planes are padded to whole 128-byte gather windows, the padding is never selected.
    static constexpr unsigned long long PPADDED = PWINDOWS * 128;
    // Up to 128 neurons the engine keeps one trit byte per position in two registers (NpBytes), above that bit-planes,
    // in registers up to 1024 neurons (NpPlanesInRegisters), else in memory (NpPlanesInMemory).
    static constexpr bool npBytes = (populationThreshold <= 128);
    static constexpr bool npInRegisters = (PWINDOWS == 1);

    // The cone of a wiring: npPos[n] is the position of neuron n, npNeuron[p] the neuron at position p, npLevelEnd[k]
    // the end of the positions of level k, npCount the number of positions.
    unsigned short npPos[maxNumberOfNeurons];
    unsigned short npNeuron[maxNumberOfNeurons];
    unsigned short npLevel[maxNumberOfNeurons];
    unsigned short npFloor[maxNumberOfNeurons];
    unsigned int npLevelEnd[maxNumberOfNeurons + 1];
    unsigned int npCount;

    // Marks the cone of a wiring and sets npLevel of its neurons. Returns the number of levels.
    unsigned int buildTickLevels(const unsigned int* wiring)
    {
        markCone(wiring);
        unsigned int maxLevel = 0;
        setMem(npFloor, sizeof(npFloor), 0);
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (!tickMark[n])
            {
                continue;
            }
            const unsigned int* w = wiring + n * numberOfNeighbors;
            unsigned int level = npFloor[n];
            for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
            {
                if (w[r] < n && (unsigned int)npLevel[w[r]] + 1 > level)
                {
                    level = (unsigned int)npLevel[w[r]] + 1;
                }
            }
            npLevel[n] = (unsigned short)level;
            maxLevel = (level > maxLevel) ? level : maxLevel;
            for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
            {
                if (w[r] > n && npFloor[w[r]] < level)
                {
                    npFloor[w[r]] = (unsigned short)level;
                }
            }
        }
        return maxLevel + 1;
    }

    // Levels and positions of a wiring's cone, then the engine's tables.
    void buildTickPlan(const unsigned int* wiring)
    {
        const unsigned int maxLevel = buildTickLevels(wiring) - 1;

        setMem(npLevelEnd, (maxLevel + 2) * sizeof(npLevelEnd[0]), 0);
        unsigned int count = 0;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                ++npLevelEnd[npLevel[n] + 1];
                ++count;
            }
        }
        npCount = count;
        for (unsigned int k = 1; k <= maxLevel + 1; ++k)
        {
            npLevelEnd[k] += npLevelEnd[k - 1];
        }
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                const unsigned int p = npLevelEnd[npLevel[n]];
                ++npLevelEnd[npLevel[n]];
                npPos[n] = (unsigned short)p;
                npNeuron[p] = (unsigned short)n;
            }
        }
        np.build(*this, wiring, maxLevel + 1);
    }

    // Every position UNKNOWN, ticking the given wiring.
    void startTicksFrom(const unsigned int* wiring)
    {
        buildTickPlan(wiring);
        np.reset();
    }

    void startTicks()
    {
        startTicksFrom(neighborIndices);
    }

    unsigned int tritOf(unsigned int n) const
    {
        if (!tickMark[n])
        {
            return TRIT_UNKNOWN;
        }
        return np.trit(npPos[n]);
    }

    // Byte by byte: c2 ? z : (c1 ? y : x), c1 and c2 all-ones or zero and never both set.
    static inline __m512i select3Bytes(__m512i x, __m512i y, __m512i z, __m512i c1, __m512i c2)
    {
        return _mm512_ternarylogic_epi64(c2, z, _mm512_ternarylogic_epi64(c1, y, x, 0xCA), 0xCA);
    }

    // Trit codes in registers: 0x00, 0xC3, 0x3C for 0, 1, 2. Bits 0-1 and 6-7 say "is 1", bits 2-5 "is 2", so a
    // code and its high nibble shifted down give both tests in each of the bits 0-3.
    static inline __m512i npCodeOf(__m512i trits)
    {
        return _mm512_shuffle_epi8(_mm512_broadcast_i32x4(_mm_set_epi64x(0, 0x3CC300LL)), trits);
    }

    static inline __m512i npTritOf(__m512i codes)
    {
        return _mm512_or_si512(_mm512_and_si512(codes, _mm512_set1_epi8(1)),
            _mm512_and_si512(_mm512_srli_epi16(codes, 2), _mm512_set1_epi8(2)));
    }

    // The trit of position 0, the output neuron.
    static inline unsigned int npTritAt0(__m512i lo)
    {
        const unsigned int code = (unsigned int)_mm_cvtsi128_si32(_mm512_castsi512_si128(lo));
        return (code & 1u) | ((code >> 2) & 2u);
    }

    // Maps the selected nibble of bytesBlock to the new trit's code: bits 2-3 hold the trit plus one when source 0
    // is 2 (else zero), bits 0-1 the trit for source 0 being 1 or 0.
    static inline __m512i npNibbleCodes()
    {
        return _mm512_broadcast_i32x4(_mm_set_epi64x(0x3C3C3C3CC3C3C3C3LL, 0x00000000003CC300LL));
    }

    // The new trit codes of a block's positions from the codes in lo and hi: idx[j] the positions of their sources
    // j, lut their select constants: lut[0..2] by source 1 where the bit's own test of source 0 holds (bits 0-1:
    // source 0 is 1, bits 2-3: source 0 is 2), lut[3..5] where it does not.
    static inline __m512i bytesBlockAt(__m512i idxA, __m512i idxB, const unsigned char (*lut)[64], __m512i lo, __m512i hi,
        __m512i nibbleCodes)
    {
        const __m512i tA = _mm512_permutex2var_epi8(lo, idxA, hi);
        const __m512i tB = _mm512_permutex2var_epi8(lo, idxB, hi);
        const __m512i tB4 = _mm512_srli_epi16(tB, 4);
        const __m512i u0 = _mm512_ternarylogic_epi64(tA, _mm512_loadu_si512((const void*)lut[0]),
            _mm512_loadu_si512((const void*)lut[3]), 0xCA);
        const __m512i u1 = _mm512_ternarylogic_epi64(tA, _mm512_loadu_si512((const void*)lut[1]),
            _mm512_loadu_si512((const void*)lut[4]), 0xCA);
        const __m512i u2 = _mm512_ternarylogic_epi64(tA, _mm512_loadu_si512((const void*)lut[2]),
            _mm512_loadu_si512((const void*)lut[5]), 0xCA);
        return _mm512_shuffle_epi8(nibbleCodes, select3Bytes(u0, u1, u2, tB, tB4));
    }

    static inline __m512i bytesBlock(const unsigned char (*idx)[64], const unsigned char (*lut)[64], __m512i lo, __m512i hi,
        __m512i nibbleCodes)
    {
        return bytesBlockAt(_mm512_loadu_si512((const void*)idx[0]), _mm512_loadu_si512((const void*)idx[1]), lut, lo, hi,
            nibbleCodes);
    }

    // The single-network engines share one interface. build(s, wiring, levels) makes the tables of the cone that
    // buildTickPlan placed, reset() sets every position UNKNOWN, trit(p) and setTrit(p, t) read and write position p.
    // Ticks run on a Regs value: load(regs), then per tick step(regs) with out(regs) the output neuron's trit, and
    // store(regs) to keep the state.

    // Byte engine, up to 128 neurons: state[p] is the trit at position p, in registers a trit is its code byte
    // (npCodeOf). idx[b][j][l] is the position of source j of position 64 * b + l, lut[b] the LUTs of block b as six
    // select constants (bytesBlockAt). Level k writes the positions levelMask[k][b] of block b.
    struct NpBytes
    {
        struct Regs
        {
            __m512i lo;
            __m512i hi;
        };

        unsigned char state[128];
        unsigned char idx[B][numberOfNeighbors][64];
        unsigned char lut[B][6][64];
        unsigned long long levelMask[maxNumberOfNeurons][2];
        unsigned int levels;

        // The tables of a wiring whose cone (s.tickMark) is at the positions s.npPos, the tail plans use them too.
        static void buildTables(const ScoreBpp9000& s, const unsigned int* wiring, unsigned char (*toIdx)[numberOfNeighbors][64],
            unsigned char (*toLut)[6][64])
        {
            setMem(toIdx, B * sizeof(toIdx[0]), 0);
            setMem(toLut, B * sizeof(toLut[0]), 0);
            for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
            {
                if (!s.tickMark[n])
                {
                    continue;
                }
                const unsigned int b = s.npPos[n] >> 6;
                const unsigned int l = s.npPos[n] & 63;
                for (unsigned int j = 0; j < (unsigned int)numberOfNeighbors; ++j)
                {
                    toIdx[b][j][l] = (unsigned char)s.npPos[wiring[n * numberOfNeighbors + j]];
                }
                const unsigned char* neuronLut = s.curLut + n * lutSize;
                for (unsigned int t1 = 0; t1 < 3; ++t1)
                {
                    // Bits 0-1 select on source 1 as 0, 1, 2 and bits 2-3 as 0, 2, 1 (the code's high nibble).
                    const unsigned int swapped = (3u - t1) % 3u;
                    toLut[b][t1][l] |= neuronLut[3 * t1 + 1];
                    toLut[b][swapped][l] |= (unsigned char)((neuronLut[3 * t1 + 2] + 1) << 2);
                    toLut[b][3 + t1][l] = neuronLut[3 * t1];
                }
            }
        }

        void build(const ScoreBpp9000& s, const unsigned int* wiring, unsigned int levelCount)
        {
            unsigned int from = 0;
            for (unsigned int k = 0; k < levelCount; ++k)
            {
                const unsigned int to = s.npLevelEnd[k];
                for (unsigned int b = 0; b < 2; ++b)
                {
                    const unsigned int lo = (from > b * 64) ? ((from < b * 64 + 64) ? from - b * 64 : 64) : 0;
                    const unsigned int hi = (to > b * 64) ? ((to < b * 64 + 64) ? to - b * 64 : 64) : 0;
                    const unsigned long long upTo = (hi == 64) ? ~0ULL : ((1ULL << hi) - 1ULL);
                    const unsigned long long below = (lo == 64) ? ~0ULL : ((1ULL << lo) - 1ULL);
                    levelMask[k][b] = upTo & ~below;
                }
                from = to;
            }
            levels = levelCount;
            buildTables(s, wiring, idx, lut);
        }

        void reset()
        {
            setMem(state, sizeof(state), TRIT_UNKNOWN);
        }

        unsigned int trit(unsigned int p) const
        {
            return state[p];
        }

        void setTrit(unsigned int p, unsigned int t)
        {
            state[p] = (unsigned char)t;
        }

        void load(Regs& regs) const
        {
            regs.lo = npCodeOf(_mm512_loadu_si512((const void*)state));
            regs.hi = npCodeOf(_mm512_loadu_si512((const void*)(state + 64)));
        }

        void store(const Regs& regs)
        {
            _mm512_storeu_si512((void*)state, npTritOf(regs.lo));
            _mm512_storeu_si512((void*)(state + 64), npTritOf(regs.hi));
        }

        // One tick on positions 0..63 in regs.lo and 64..127 in regs.hi, a level at a time: every block of a level
        // reads the trits from before the level.
        void step(Regs& regs) const
        {
            const __m512i nibbleCodes = npNibbleCodes();
            const unsigned int count = levels;
            for (unsigned int k = 0; k < count; ++k)
            {
                const unsigned long long m0 = levelMask[k][0];
                const unsigned long long m1 = levelMask[k][1];
                __m512i o0 = regs.lo;
                __m512i o1 = regs.hi;
                if (m0 != 0)
                {
                    o0 = bytesBlock(idx[0], lut[0], regs.lo, regs.hi, nibbleCodes);
                }
                if (m1 != 0)
                {
                    o1 = bytesBlock(idx[1], lut[1], regs.lo, regs.hi, nibbleCodes);
                }
                regs.lo = _mm512_mask_mov_epi8(regs.lo, (__mmask64)m0, o0);
                regs.hi = _mm512_mask_mov_epi8(regs.hi, (__mmask64)m1, o1);
            }
        }

        // The trit of position 0, the output neuron.
        static unsigned int out(const Regs& regs)
        {
            return npTritAt0(regs.lo);
        }
    };

    // The source bit of each of a block's 64 positions for one slot and plane, one bit per position.
    static inline unsigned long long gatherBits(const unsigned char* pl, const unsigned char* idxBlockSlot,
        const unsigned long long* winBlockSlot, const unsigned char* bitBlockSlot)
    {
        const __m512i idx = _mm512_loadu_si512((const void*)idxBlockSlot);
        __m512i bytes = idx;
        for (unsigned long long w = 0; w < PWINDOWS; ++w)
        {
            bytes = _mm512_mask2_permutex2var_epi8(
                _mm512_loadu_si512((const void*)(pl + w * 128)), bytes,
                (__mmask64)winBlockSlot[w],
                _mm512_loadu_si512((const void*)(pl + w * 128 + 64)));
        }
        return (unsigned long long)_mm512_test_epi8_mask(bytes, _mm512_loadu_si512((const void*)bitBlockSlot));
    }

    // c1 ? z : (c0 ? y : x) bit by bit, c0 and c1 are never both set.
    static inline __m128i select3(__m128i x, __m128i y, __m128i z, __m128i c0, __m128i c1)
    {
        return _mm_ternarylogic_epi64(c1, z, _mm_ternarylogic_epi64(c0, y, x, 0xCA), 0xCA);
    }

    // Bit-plane engines, above 128 neurons: bit p of plane0 / plane1 is bit 0 / bit 1 of the trit at position p. Gather
    // controls per block of 64 positions and slot: source byte in its 128-byte window, window masks, bit. lut[b][e] is
    // entry e of the LUTs of the 64 positions of block b as { plane0 bits, plane1 bits }. Pass k writes the positions
    // passMask[k] of block passBlock[k], a level being one pass per block it covers.
    struct NpPlanes
    {
        unsigned char plane0[PPADDED];
        unsigned char plane1[PPADDED];
        unsigned char idx[B][numberOfNeighbors][64];
        unsigned long long win[B][numberOfNeighbors][PWINDOWS];
        unsigned char bit[B][numberOfNeighbors][64];
        unsigned long long lut[B][lutSize][2];
        unsigned short passBlock[maxNumberOfNeurons + B];
        unsigned long long passMask[maxNumberOfNeurons + B];
        unsigned int passes;

        void build(const ScoreBpp9000& s, const unsigned int* wiring, unsigned int levelCount)
        {
            unsigned int made = 0;
            unsigned int begin = 0;
            for (unsigned int k = 0; k < levelCount; ++k)
            {
                const unsigned int end = s.npLevelEnd[k];
                for (unsigned int b = begin / 64; b * 64 < end; ++b)
                {
                    const unsigned int lo = (begin > b * 64) ? begin - b * 64 : 0;
                    const unsigned int hi = (end < b * 64 + 64) ? end - b * 64 : 64;
                    const unsigned long long upTo = (hi == 64) ? ~0ULL : ((1ULL << hi) - 1ULL);
                    passBlock[made] = (unsigned short)b;
                    passMask[made] = upTo & ~((1ULL << lo) - 1ULL);
                    ++made;
                }
                begin = end;
            }
            passes = made;

            const unsigned int count = s.npCount;
            setMem(win, sizeof(win), 0);
            setMem(lut, sizeof(lut), 0);
            for (unsigned int p = 0; p < (unsigned int)populationThreshold; ++p)
            {
                const unsigned int b = p >> 6;
                const unsigned int l = p & 63;
                for (unsigned int j = 0; j < (unsigned int)numberOfNeighbors; ++j)
                {
                    const unsigned int src = (p < count) ? s.npPos[wiring[s.npNeuron[p] * numberOfNeighbors + j]] : 0;
                    const unsigned int byteIdx = src >> 3;
                    idx[b][j][l] = (unsigned char)(byteIdx & 127);
                    win[b][j][byteIdx / 128] |= 1ULL << l;
                    bit[b][j][l] = (unsigned char)(1u << (src & 7));
                }
                if (p < count)
                {
                    const unsigned int n = s.npNeuron[p];
                    for (unsigned int e = 0; e < (unsigned int)lutSize; ++e)
                    {
                        const unsigned char v = s.curLut[n * lutSize + e];
                        if (v & 1)
                        {
                            lut[b][e][0] |= 1ULL << l;
                        }
                        if (v & 2)
                        {
                            lut[b][e][1] |= 1ULL << l;
                        }
                    }
                }
            }
        }

        // Every position UNKNOWN: plane1 set, plane0 clear, the padding clear.
        void reset()
        {
            setMem(plane0, PPADDED, 0);
            setMem(plane1, PPADDED, 0);
            setMem(plane1, PBYTES, 0xFF);
        }

        unsigned int trit(unsigned int p) const
        {
            return (unsigned int)((plane0[p >> 3] >> (p & 7)) & 1) | ((unsigned int)((plane1[p >> 3] >> (p & 7)) & 1) << 1);
        }

        void setTrit(unsigned int p, unsigned int t)
        {
            const unsigned char m = (unsigned char)(1u << (p & 7));
            const unsigned char b0 = ((t & 1u) != 0) ? m : (unsigned char)0;
            const unsigned char b1 = ((t & 2u) != 0) ? m : (unsigned char)0;
            plane0[p >> 3] = (unsigned char)((plane0[p >> 3] & ~m) | b0);
            plane1[p >> 3] = (unsigned char)((plane1[p >> 3] & ~m) | b1);
        }

        // { plane0, plane1 } of entry t0 + 3 * t1 of each LUT of block b, the source trits given as bit-planes.
        __m128i lutPass(unsigned int b, unsigned long long a0, unsigned long long a1, unsigned long long b0,
            unsigned long long b1) const
        {
            const __m128i* tab = (const __m128i*)(const void*)lut[b];
            const __m128i va0 = _mm_set1_epi64x((long long)a0);
            const __m128i va1 = _mm_set1_epi64x((long long)a1);
            return select3(
                select3(_mm_loadu_si128(tab + 0), _mm_loadu_si128(tab + 1), _mm_loadu_si128(tab + 2), va0, va1),
                select3(_mm_loadu_si128(tab + 3), _mm_loadu_si128(tab + 4), _mm_loadu_si128(tab + 5), va0, va1),
                select3(_mm_loadu_si128(tab + 6), _mm_loadu_si128(tab + 7), _mm_loadu_si128(tab + 8), va0, va1),
                _mm_set1_epi64x((long long)b0), _mm_set1_epi64x((long long)b1));
        }

        void loadRegisters(__m512i& p0lo, __m512i& p0hi, __m512i& p1lo, __m512i& p1hi) const
        {
            p0lo = _mm512_loadu_si512((const void*)plane0);
            p1lo = _mm512_loadu_si512((const void*)plane1);
            p0hi = _mm512_loadu_si512((const void*)(plane0 + 64));
            p1hi = _mm512_loadu_si512((const void*)(plane1 + 64));
        }

        void storeRegisters(__m512i p0lo, __m512i p0hi, __m512i p1lo, __m512i p1hi)
        {
            _mm512_storeu_si512((void*)plane0, p0lo);
            _mm512_storeu_si512((void*)plane1, p1lo);
            _mm512_storeu_si512((void*)(plane0 + 64), p0hi);
            _mm512_storeu_si512((void*)(plane1 + 64), p1hi);
        }

        // One tick on planes held in registers: lo / hi are bytes 0..63 / 64..127 of a plane. Up to 512 neurons the
        // hi bytes are padding, never selected and never written.
        void tickRegisters(__m512i& p0lo, __m512i& p0hi, __m512i& p1lo, __m512i& p1hi) const
        {
            const unsigned int count = passes;
            for (unsigned int k = 0; k < count; ++k)
            {
                const unsigned int b = passBlock[k];
                const unsigned long long lm = passMask[k];
                const __m512i idxA = _mm512_loadu_si512((const void*)idx[b][0]);
                const __m512i idxB = _mm512_loadu_si512((const void*)idx[b][1]);
                const __m512i bitA = _mm512_loadu_si512((const void*)bit[b][0]);
                const __m512i bitB = _mm512_loadu_si512((const void*)bit[b][1]);
                const unsigned long long a0 =
                    (unsigned long long)_mm512_test_epi8_mask(_mm512_permutex2var_epi8(p0lo, idxA, p0hi), bitA);
                const unsigned long long a1 =
                    (unsigned long long)_mm512_test_epi8_mask(_mm512_permutex2var_epi8(p1lo, idxA, p1hi), bitA);
                const unsigned long long b0 =
                    (unsigned long long)_mm512_test_epi8_mask(_mm512_permutex2var_epi8(p0lo, idxB, p0hi), bitB);
                const unsigned long long b1 =
                    (unsigned long long)_mm512_test_epi8_mask(_mm512_permutex2var_epi8(p1lo, idxB, p1hi), bitB);
                const __m128i o = lutPass(b, a0, a1, b0, b1);
                const __m512i o0 = _mm512_broadcastq_epi64(o);
                const __m512i o1 = _mm512_broadcastq_epi64(_mm_unpackhi_epi64(o, o));
                const __m512i mlo = _mm512_maskz_set1_epi64((__mmask8)((b < 8) ? (1u << b) : 0u), (long long)lm);
                const __m512i mhi = _mm512_maskz_set1_epi64((__mmask8)((b >= 8) ? (1u << (b - 8)) : 0u), (long long)lm);
                p0lo = _mm512_ternarylogic_epi64(mlo, o0, p0lo, 0xCA);
                p1lo = _mm512_ternarylogic_epi64(mlo, o1, p1lo, 0xCA);
                p0hi = _mm512_ternarylogic_epi64(mhi, o0, p0hi, 0xCA);
                p1hi = _mm512_ternarylogic_epi64(mhi, o1, p1hi, 0xCA);
            }
        }

        // One tick on the planes in memory.
        void tickMemory()
        {
            const unsigned int count = passes;
            for (unsigned int k = 0; k < count; ++k)
            {
                const unsigned int b = passBlock[k];
                const unsigned long long lm = passMask[k];
                const unsigned long long a0 = gatherBits(plane0, idx[b][0], win[b][0], bit[b][0]);
                const unsigned long long a1 = gatherBits(plane1, idx[b][0], win[b][0], bit[b][0]);
                const unsigned long long b0 = gatherBits(plane0, idx[b][1], win[b][1], bit[b][1]);
                const unsigned long long b1 = gatherBits(plane1, idx[b][1], win[b][1], bit[b][1]);
                const __m128i o = lutPass(b, a0, a1, b0, b1);
                unsigned long long w0;
                unsigned long long w1;
                copyMem(&w0, plane0 + 8 * b, 8);
                copyMem(&w1, plane1 + 8 * b, 8);
                w0 = (w0 & ~lm) | ((unsigned long long)_mm_cvtsi128_si64(o) & lm);
                w1 = (w1 & ~lm) | ((unsigned long long)_mm_cvtsi128_si64(_mm_unpackhi_epi64(o, o)) & lm);
                copyMem(plane0 + 8 * b, &w0, 8);
                copyMem(plane1 + 8 * b, &w1, 8);
            }
        }
    };

    // NpPlanes held in registers during a tick, up to 1024 neurons.
    struct NpPlanesInRegisters : NpPlanes
    {
        struct Regs
        {
            __m512i p0lo;
            __m512i p0hi;
            __m512i p1lo;
            __m512i p1hi;
        };

        void load(Regs& regs) const
        {
            this->loadRegisters(regs.p0lo, regs.p0hi, regs.p1lo, regs.p1hi);
        }

        void store(const Regs& regs)
        {
            this->storeRegisters(regs.p0lo, regs.p0hi, regs.p1lo, regs.p1hi);
        }

        void step(Regs& regs) const
        {
            this->tickRegisters(regs.p0lo, regs.p0hi, regs.p1lo, regs.p1hi);
        }

        // The trit of position 0, the output neuron.
        static unsigned int out(const Regs& regs)
        {
            return ((unsigned int)_mm_cvtsi128_si32(_mm512_castsi512_si128(regs.p0lo)) & 1u)
                | (((unsigned int)_mm_cvtsi128_si32(_mm512_castsi512_si128(regs.p1lo)) & 1u) << 1);
        }
    };

    // NpPlanes ticked in memory, above 1024 neurons, nothing is held in registers.
    struct NpPlanesInMemory : NpPlanes
    {
        struct Regs
        {
        };

        void load(Regs&) const
        {
        }

        void store(const Regs&)
        {
        }

        void step(Regs&)
        {
            this->tickMemory();
        }

        // The trit of position 0, the output neuron.
        unsigned int out(const Regs&) const
        {
            return this->trit(0);
        }
    };

    // The engine of this population.
    using NpEngine = typename PickBpp9000Type<npBytes, NpBytes,
        typename PickBpp9000Type<npInRegisters, NpPlanesInRegisters, NpPlanesInMemory>::type>::type;
    NpEngine np;

    void tick()
    {
        typename NpEngine::Regs regs;
        np.load(regs);
        np.step(regs);
        np.store(regs);
    }

    // Wrong bits of the frame being graded by the single-network engine.
    unsigned char ring[windowWidth];

    // Grades the frame at the current shift, leaving shift alone.
    unsigned int score()
    {
        startTicks();

        unsigned int failures = 0;
        unsigned long long counter = 0;
        unsigned long long ticks = 0;
        while (counter < shift + windowWidth)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                return INFINITE_ERROR;
            }

            tick();

            const unsigned int outTrit = tritOf(outputNeuron);
            if (outTrit != TRIT_UNKNOWN)
            {
                if (counter >= shift && outTrit != targetOutputs[counter])
                {
                    failures++;
                }
                counter++;
            }
        }
        return failures;
    }

    // Scores from the current shift and slides the frame while it is mastered, in one replay from tick 0.
    // A first frame whose wrong count passes doomBound ends the replay with an invalid rating.
    Rating advanceShift(unsigned int doomBound = INFINITE_ERROR)
    {
        startTicks();
        return advanceFrom(0, 0, 0, doomBound);
    }

    // Ticks the single-network engine on from tick startTicks, with startEmits emits so far and the graded bits of
    // the frame from shift in ring and startSum. Returns as advanceShift does.
    Rating advanceFrom(unsigned long long startTicks, unsigned long long startEmits, unsigned int startSum, unsigned int doomBound)
    {
        const unsigned long long f0 = shift;
        unsigned long long emitCount = startEmits;
        unsigned int winSum = startSum;
        unsigned long long ticks = startTicks;
        typename NpEngine::Regs regs;
        np.load(regs);

        for (;;)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                return Rating{ INFINITE_ERROR, (unsigned int)shift };
            }

            np.step(regs);
            const unsigned int outTrit = np.out(regs);
            if (outTrit != TRIT_UNKNOWN)
            {
                const unsigned long long absI = emitCount++;
                if (absI >= f0)
                {
                    const unsigned long long relJ = absI - f0;
                    const unsigned int bit = (outTrit != targetOutputs[absI]) ? 1u : 0u;
                    const unsigned int slot = (unsigned int)(relJ % windowWidth);
                    if (relJ >= windowWidth)
                    {
                        winSum -= ring[slot];
                    }
                    ring[slot] = (unsigned char)bit;
                    winSum += bit;
                    if (relJ < windowWidth && winSum > doomBound)
                    {
                        return Rating{ INFINITE_ERROR, (unsigned int)shift };
                    }
                    if (relJ + 1 >= windowWidth)
                    {
                        const unsigned long long frame = f0 + (relJ + 1 - windowWidth);
                        if (!(winSum <= advanceThreshold && frame < shiftLimit))
                        {
                            shift = frame;
                            return Rating{ winSum, (unsigned int)frame };
                        }
                        // The reference's shift++: a timeout reports the frame being filled.
                        shift = frame + 1;
                    }
                }
            }
        }
    }

    // Mutation-parallel engine: up to 64 walk steps per batch, one per lane, all on one base network. Each step is
    // assumed rejected, steps are resolved in order, and only the accepted one is replayed through mutateWiring().
    static constexpr unsigned int SIMD_LANES = 64;
    static_assert(SIMD_LANES == 64, "a lane mask is one 64-bit word");
    static_assert(populationThreshold <= 65536, "bpRec packs internal row indices into 16-bit fields");

    static constexpr unsigned int SIMD_MAX_FIXUPS = SIMD_LANES * BPP9000_MAX_CHANGES_PER_STEP;
    static_assert(SIMD_MAX_FIXUPS <= 65536, "fix-up windows pack a pool index into 16 bits");

    // A batch with at most npTailLanes lanes left that can change its outcome finishes them on the tail engine (byte
    // engine sizes) or one at a time on the single-network engine, each from its current state.
    static constexpr unsigned int npTailLanes = npBytes ? 6 : 4;
    // An accept batch checks its first undecided lane for a projected timeout every handoffPeriod ticks from
    // handoffStart on.
    static constexpr unsigned long long handoffStart = 4096;
    static constexpr unsigned long long handoffPeriod = 1024;
    static_assert((handoffPeriod & (handoffPeriod - 1)) == 0, "handoffPeriod is a power of two");
    // What acceptFrontier returns once a finished lane ends the batch.
    static constexpr unsigned int batchEnded = 0xFFFFFFFFu;

    // bpLanes[row][l] is lane l's trit of the row's neuron in a 64-lane batch, bpLanes32 the same in a 32-lane batch.
    // Rows in ordNeuron order: the evaluated neurons in neuron order, then the others. A tick computes the evaluated
    // rows in order, each overwriting its trits, so a row reads this tick's trits of the rows before it and the
    // previous tick's trits of the others.
    // Both arrays sit at a 64-byte aligned address inside their raw storage (the engine itself is only 8-byte aligned),
    // so no row load crosses a cache line.
    unsigned char bpLanesRaw[maxNumberOfNeurons * 64 + 64];
    unsigned char bpLanes32Raw[maxNumberOfNeurons * 32 + 64];

    static unsigned char* alignLine(unsigned char* p)
    {
        return (unsigned char*)(((unsigned long long)p + 63ULL) & ~63ULL);
    }

    unsigned char (*bpLanes())[64]
    {
        return (unsigned char (*)[64])(void*)alignLine(bpLanesRaw);
    }

    unsigned char (*bpLanes32())[32]
    {
        return (unsigned char (*)[32])(void*)alignLine(bpLanes32Raw);
    }
    // LUT of each neuron by code = t0 | t1 << 2.
    unsigned char bpTab[maxNumberOfNeurons][16];
    // Base sources of each row as row indices: s0 | s1 << 16.
    unsigned int bpRec[maxNumberOfNeurons];
    unsigned int ordNeuron[maxNumberOfNeurons];
    unsigned int intIdx[maxNumberOfNeurons];
    // laneLive[n]: the batch lanes whose own wiring (base and its fix-ups) reaches the output neuron from neuron n.
    // evalMark[n]: n waits in coneStack while laneLive is built.
    unsigned long long laneLive[maxNumberOfNeurons];
    unsigned char evalMark[maxNumberOfNeurons];
    unsigned int bpEvalRows;

    // Fix-up record, word = mask | offset << 32: the lanes in the 32-bit mask read 32 lanes at the byte offset instead
    // of the base source.
    struct BpFixWord
    {
        unsigned long long word;
    };
    BpFixWord bpFixWords[2 * SIMD_MAX_FIXUPS];
    // Record of evaluated row i: the byte offsets of its base source rows in the lane state, the ends of its fix-up
    // lists in bpFixWords (each list starts where the one before it ends: lanes 0-31 slot 0, lanes 0-31 slot 1, then
    // in a 64-lane batch lanes 32-63 slot 0, lanes 32-63 slot 1), its LUT by code. Up to 256 neurons a record is one
    // cache line and holds the list ends as pointers. Above that, where the records of a tick outgrow the L1 cache with
    // the lane rows, it is half a line and holds them as indices.
    struct BpRowRecLine
    {
        unsigned int offA;
        unsigned int offB;
        const BpFixWord* end[4];
        unsigned char table[16];
        unsigned long long pad;
    };
    struct BpRowRecHalf
    {
        unsigned int offA;
        unsigned int offB;
        unsigned short end[4];
        unsigned char table[16];
    };
    static_assert(sizeof(BpRowRecLine) == 64, "a line record is one cache line");
    static_assert(sizeof(BpRowRecHalf) == 32, "two half-line records per cache line");
    static_assert(2 * SIMD_MAX_FIXUPS <= 65535, "fix-up indices fit 16 bits");
    using BpRowRec = typename PickBpp9000Type<maxNumberOfNeurons <= 256, BpRowRecLine, BpRowRecHalf>::type;

    // Fix-up list end e of a record as a pointer into fix, and the list end of pos records in fix.
    static const BpFixWord* listEnd(const BpFixWord*, const BpFixWord* e)
    {
        return e;
    }

    static const BpFixWord* listEnd(const BpFixWord* fix, unsigned short e)
    {
        return fix + e;
    }

    static void setListEnd(const BpFixWord*& e, const BpFixWord* fix, unsigned int pos)
    {
        e = fix + pos;
    }

    static void setListEnd(unsigned short& e, const BpFixWord*, unsigned int pos)
    {
        e = (unsigned short)pos;
    }
    // The records sit at a 64-byte aligned address inside their raw storage.
    unsigned char bpRowRecRaw[sizeof(BpRowRec) * maxNumberOfNeurons + 64];

    BpRowRec* bpRowRec()
    {
        return (BpRowRec*)(void*)alignLine(bpRowRecRaw);
    }

    const BpRowRec* bpRowRec() const
    {
        return (const BpRowRec*)(const void*)(((unsigned long long)(const void*)bpRowRecRaw + 63ULL) & ~63ULL);
    }

    // Kept lanes as runs of consecutive lanes: run k moves bits from[k].. of a lane mask to bits to[k]..
    struct LaneRuns
    {
        unsigned int from[32];
        unsigned int to[32];
        unsigned long long bits[32];
        unsigned int count;

        void build(unsigned long long keep)
        {
            count = 0;
            unsigned int c = 0;
            unsigned long long m = keep;
            while (m != 0)
            {
                const unsigned int f = (unsigned int)_tzcnt_u64(m);
                const unsigned int len = (unsigned int)_tzcnt_u64(~(m >> f));
                from[count] = f;
                to[count] = c;
                bits[count] = (len >= 64) ? ~0ULL : ((1ULL << len) - 1ULL);
                m &= ~(bits[count] << f);
                c += len;
                ++count;
            }
        }

        unsigned long long pack(unsigned long long w) const
        {
            unsigned long long r = 0;
            for (unsigned int k = 0; k < count; ++k)
            {
                r |= ((w >> from[k]) & bits[k]) << to[k];
            }
            return r;
        }
    };

    // Batch width: 64 lanes (bpLanes) or 32 lanes (bpLanes32), and the lanes the state holds.
    unsigned int bpWidth;
    unsigned int bpLanesHeld;

    // Backward reachability from the output neuron through the base wiring.
    unsigned char cone[maxNumberOfNeurons];
    unsigned int coneStack[maxNumberOfNeurons];
    unsigned int simdWire[maxNumberOfNeurons * numberOfNeighbors];

    // Undo log of folded neutral steps, per-lane step bookkeeping.
    struct UndoEntry
    {
        unsigned int index;
        unsigned int oldValue;
    };
    UndoEntry undoLog[mutationSeedCount];
    unsigned int undoLogLen;
    unsigned int laneUndoMarker[SIMD_LANES];
    unsigned long long laneStepOf[SIMD_LANES];
    unsigned int localTouchIndex[BPP9000_MAX_CHANGES_PER_STEP];
    unsigned int localTouchCount;

    // Lanes in laneMask read altOffset instead of the base source of the link slot.
    struct WireFixup
    {
        unsigned long long laneMask;
        unsigned int altOffset;
        unsigned int slot;
        int next;
    };
    WireFixup wireFixups[SIMD_MAX_FIXUPS];
    int wireFixupHead[numberOfLinks];
    unsigned int numWireFixups;
    unsigned int wireTouchedSlots[SIMD_MAX_FIXUPS];
    unsigned int numWireTouchedSlots;
    unsigned char wireIsDirty[maxNumberOfNeurons];
    unsigned char wireEvalSet[maxNumberOfNeurons];
    unsigned int batchNeighborIndices[numberOfLinks];

    // Per lane: next emit index, frame error, last 64 wrong bits, ringBits keeps older bits for sliding lanes.
    int laneCount[SIMD_LANES];
    unsigned int laneSum[SIMD_LANES];
    unsigned long long laneBits[SIMD_LANES];
    static constexpr unsigned long long ringWords = (shiftCap + windowWidth) / 64 + 1;
    static_assert(windowWidth >= 64, "a sliding lane reads the bit leaving its frame from ringBits");
    unsigned long long ringBits[SIMD_LANES][ringWords];
    unsigned long long slidingLanes;
    // Batch clock tick on which each lane (as the state holds it) started, it times out maxNumberOfTicks ticks later.
    unsigned long long laneBorn[SIMD_LANES];
    // The first batch clock tick on which a running lane can time out.
    unsigned long long bpDeadline;
    // Stuck-lane drops and refills run only with the byte tail engine (npBytes), above 128 neurons they cost more
    // batch work than they save.
    static constexpr bool lanePolicy = npBytes;
    // A refilling reject batch (bpRefill) keeps its lanes once at most refillAt can change its outcome and none is
    // known accepted, and takes the next steps from bpStepCursor in the lanes freed, bpRetired counts the lanes it
    // let go. bpL and bpCurValid are the walk's L and whether cur is valid.
    static constexpr unsigned int refillAt = 56;
    static constexpr unsigned int refillMin = 8;
    bool bpRefill;
    unsigned int bpL;
    bool bpCurValid;
    unsigned long long bpStepCursor;
    unsigned int bpRetired;
    // Batch clock tick of the last refill.
    unsigned long long bpCheckEpoch;
    // Row of each neuron before a refill rebuilds the rows.
    unsigned short refillOldRow[lanePolicy ? maxNumberOfNeurons : 1];

    // A batch stops once its outcome is fixed (batchDecided, acceptDecided).
    bool bpEarlyStop;
    bool bpAcceptMode;
    // A walk's first batch rates the base network in lane 0 and runs every lane until that lane finishes.
    bool bpBasePending;
    unsigned int bpNumLanes;
    unsigned long long bpF0;
    unsigned long long bpScannedLanes;
    unsigned long long bpLaneRange;
    unsigned long long bpExploitLanes;
    unsigned long long bpFinishedLanes;
    unsigned long long bpAcceptLanes;
    unsigned int bpDoomBound;
    Rating bpCur;
    unsigned long long bpK;
    // targetOutputs packed 2 bits each, 16 per word, laneTgt[c] holds the targets of lane c from its next emit index
    // up to the end of its word.
    static constexpr unsigned long long targetWords = sequenceLength / 16 + 2;
    unsigned int targetPack[targetWords];
    unsigned int laneTgt[SIMD_LANES];
    static_assert(shiftCap + windowWidth < 0x7FFFFFFFULL, "emit indices are 32-bit lanes");
    unsigned int laneErr[SIMD_LANES];
    unsigned int laneShift[SIMD_LANES];
    // A 64-lane batch with at most 32 lanes left that can change its outcome continues as a 32-lane batch. Lane c of
    // the 32-lane state is batch lane laneMap[c] while laneMapped is set.
    unsigned int laneMap[32];
    unsigned int bpNumKept;
    bool laneMapped;
    unsigned long long bpExploitKept;
    unsigned long long bpRelevant;
    unsigned int bpNumFix;
    // Value sets, bit t for trit t. vsTab[n][a | b << 3] is the set neuron n's LUT gives for sources in sets a and b.
    // vsRows holds one set per lane of each row, laid out as the batch state.
    unsigned char vsTab[lanePolicy ? maxNumberOfNeurons : 1][64];
    unsigned char vsRows[(lanePolicy ? maxNumberOfNeurons : 1) * 64];
    // A reject batch looks for stuck lanes on the batch clock ticks that are powers of four from stuckCheckStart on,
    // stuckCheckAfterRefill ticks after each refill, and before its tail.
    static constexpr unsigned long long stuckCheckStart = 64;
    static constexpr unsigned long long stuckCheckAfterRefill = 256;

    template<typename F>
    void diffU32(const unsigned int* a, const unsigned int* b, unsigned long long n, F&& onDiff)
    {
        unsigned long long i = 0;
        for (; i + 16 <= n; i += 16)
        {
            const __m512i va = _mm512_loadu_si512((const void*)(a + i));
            const __m512i vb = _mm512_loadu_si512((const void*)(b + i));
            unsigned int mm = (unsigned int)_mm512_cmpneq_epi32_mask(va, vb);
            while (mm)
            {
                const unsigned int bit = (unsigned int)_tzcnt_u32(mm);
                mm &= (mm - 1);
                onDiff(i + bit);
            }
        }
        for (; i < n; ++i)
        {
            if (a[i] != b[i])
            {
                onDiff(i);
            }
        }
    }

    // code = t0 | t1 << 2 of base-3 entry e = t0 + 3 * t1.
    static unsigned int codeOfEntry(unsigned int e)
    {
        return (e % 3) | ((e / 3) << 2);
    }

    void buildCone()
    {
        setMem(cone, sizeof(cone), 0);
        unsigned int sp = 0;
        cone[outputNeuron] = 1;
        coneStack[sp++] = outputNeuron;
        while (sp > 0)
        {
            const unsigned int n = coneStack[--sp];
            for (unsigned long long r = 0; r < numberOfNeighbors; ++r)
            {
                const unsigned int src = neighborIndices[n * numberOfNeighbors + r];
                if (!cone[src])
                {
                    cone[src] = 1;
                    coneStack[sp++] = src;
                }
            }
        }
    }

    // Base wiring and cone, rebuilt per walk and after each accepted rewire.
    void buildSimdWireBase()
    {
        copyMem(simdWire, neighborIndices, sizeof(simdWire));
        setMem(wireFixupHead, sizeof(wireFixupHead), 0xFF);
        setMem(wireIsDirty, sizeof(wireIsDirty), 0);
        numWireTouchedSlots = 0;
        buildCone();
    }

    // LUT tables by code, built once per walk, the LUTs never change.
    void buildBpTab()
    {
        setMem(bpTab, sizeof(bpTab), 0);
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            unsigned char* table = bpTab[n];
            for (unsigned int e = 0; e < lutSize; ++e)
            {
                table[codeOfEntry(e)] = curLut[n * lutSize + e];
            }
        }
    }

    // Set tables by neuron, built once per walk.
    void buildVsTab()
    {
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            const unsigned char* lut = curLut + n * lutSize;
            auto& byRow = vsByRow;
            for (unsigned int y = 0; y < 3; ++y)
            {
                for (unsigned int a = 0; a < 8; ++a)
                {
                    unsigned int s = 0;
                    for (unsigned int x = 0; x < 3; ++x)
                    {
                        if (((a >> x) & 1u) != 0)
                        {
                            s |= 1u << lut[x + 3 * y];
                        }
                    }
                    byRow[y][a] = (unsigned char)s;
                }
            }
            for (unsigned int b = 0; b < 8; ++b)
            {
                for (unsigned int a = 0; a < 8; ++a)
                {
                    unsigned int s = 0;
                    for (unsigned int y = 0; y < 3; ++y)
                    {
                        if (((b >> y) & 1u) != 0)
                        {
                            s |= byRow[y][a];
                        }
                    }
                    vsTab[n][a | (b << 3)] = (unsigned char)s;
                }
            }
        }
    }

    // Rows: the evaluated neurons in neuron order, then the others, their base sources and LUTs.
    void buildOrder(const unsigned char* evalSet)
    {
        unsigned int k = 0;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (evalSet[n])
            {
                ordNeuron[k++] = n;
            }
        }
        bpEvalRows = k;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (!evalSet[n])
            {
                ordNeuron[k++] = n;
            }
        }
        for (unsigned int i = 0; i < (unsigned int)populationThreshold; ++i)
        {
            intIdx[ordNeuron[i]] = i;
        }
        BpRowRec* const recs = bpRowRec();
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            const unsigned int* w = &simdWire[n * numberOfNeighbors];
            bpRec[i] = intIdx[w[0]] | (intIdx[w[1]] << 16);
            for (unsigned int k = 0; k < 16; ++k)
            {
                recs[i].table[k] = (unsigned char)(bpTab[n][k] * 5);
            }
        }
    }

    // laneLive of the evaluated neurons from the batch's base wiring and fix-ups. A lane's trits outside its own cone
    // never reach its output, so its fix-ups there can be left out.
    void buildLaneLive()
    {
        setMem(laneLive, sizeof(laneLive), 0);
        setMem(evalMark, sizeof(evalMark), 0);
        laneLive[outputNeuron] = ~0ULL;
        unsigned int sp = 0;
        coneStack[sp++] = outputNeuron;
        evalMark[outputNeuron] = 1;
        while (sp > 0)
        {
            const unsigned int n = coneStack[--sp];
            evalMark[n] = 0;
            const unsigned long long live = laneLive[n];
            for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
            {
                const unsigned int slot = n * (unsigned int)numberOfNeighbors + r;
                unsigned long long fixed = 0;
                for (int fk = wireFixupHead[slot]; fk >= 0; fk = wireFixups[fk].next)
                {
                    fixed |= wireFixups[fk].laneMask;
                    const unsigned int alt = wireFixups[fk].altOffset;
                    const unsigned long long grown = laneLive[alt] | (wireFixups[fk].laneMask & live);
                    if (grown != laneLive[alt])
                    {
                        laneLive[alt] = grown;
                        if (!evalMark[alt])
                        {
                            evalMark[alt] = 1;
                            coneStack[sp++] = alt;
                        }
                    }
                }
                const unsigned int src = simdWire[slot];
                const unsigned long long grown = laneLive[src] | (live & ~fixed);
                if (grown != laneLive[src])
                {
                    laneLive[src] = grown;
                    if (!evalMark[src])
                    {
                        evalMark[src] = 1;
                        coneStack[sp++] = src;
                    }
                }
            }
        }
    }

    // Lane mask of a fix-up as the batch holds its lanes: through packing when set.
    static unsigned long long fixMaskOf(unsigned long long laneMask, const LaneRuns* packing)
    {
        return (packing == nullptr) ? laneMask : packing->pack(laneMask);
    }

    // Row offsets and fix-up records of the evaluated rows from the batch's fix-ups, for 32-lane rows when packing is
    // set or the batch is 32 wide. Only the lanes of a fix-up live at its neuron (laneLive) take it, a fix-up whose
    // lanes are all gone is left out.
    void buildFixRecords(const LaneRuns* packing)
    {
        const unsigned int stride = (packing != nullptr || bpWidth == 32) ? 32u : 64u;
        const unsigned int halves = stride / 32;
        BpRowRec* const recs = bpRowRec();
        unsigned int pos = 0;
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            BpRowRec& rec = recs[i];
            rec.offA = (bpRec[i] & 0xFFFFu) * stride;
            rec.offB = (bpRec[i] >> 16) * stride;
            for (unsigned int h = 0; h < halves; ++h)
            {
                for (unsigned int r = 0; r < 2; ++r)
                {
                    if (wireIsDirty[n])
                    {
                        const unsigned int slot = n * (unsigned int)numberOfNeighbors + r;
                        for (int fk = wireFixupHead[slot]; fk >= 0; fk = wireFixups[fk].next)
                        {
                            const unsigned long long m = (fixMaskOf(wireFixups[fk].laneMask & laneLive[n], packing) >> (32 * h)) & 0xFFFFFFFFULL;
                            if (m != 0)
                            {
                                const unsigned long long off = intIdx[wireFixups[fk].altOffset] * stride + 32 * h;
                                bpFixWords[pos].word = m | (off << 32);
                                ++pos;
                            }
                        }
                    }
                    setListEnd(rec.end[2 * h + r], bpFixWords, pos);
                }
            }
        }
        bpNumFix = pos;
    }

    // Every lane of every evaluated row starts UNKNOWN.
    void buildBpStartState()
    {
        if (bpWidth == 32)
        {
            setMem(bpLanes32(), (unsigned long long)bpEvalRows * 32, TRIT_UNKNOWN * 5);
            return;
        }
        setMem(bpLanes(), (unsigned long long)bpEvalRows * 64, TRIT_UNKNOWN * 5);
    }

    void undoWiringNeutralsBack(unsigned int marker)
    {
        while (undoLogLen > marker)
        {
            --undoLogLen;
            neighborIndices[undoLog[undoLogLen].index] = undoLog[undoLogLen].oldValue;
        }
    }

    // A step that cannot reach the output neuron ties cur and is folded in without a lane, but only while cur
    // is valid: the walk rejects a tie against an invalid cur.
    // With cumulative set, lane j carries every step of the batch up to its own, none folded, and the base
    // network is restored at the end.
    unsigned int collectWiringDeviations(unsigned long long& stepCursor, unsigned int L, bool curValid, unsigned int firstLane,
        bool cumulative)
    {
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            wireFixupHead[slot] = -1;
            wireIsDirty[slot / numberOfNeighbors] = 0;
        }
        numWireTouchedSlots = 0;
        numWireFixups = 0;
        undoLogLen = 0;
        copyMem(batchNeighborIndices, neighborIndices, sizeof(batchNeighborIndices));
        copyMem(simdWire, neighborIndices, sizeof(simdWire));

        unsigned int pendingTouches = 0;
        unsigned int nLanes = firstLane;
        while (nLanes < bpWidth && stepCursor < numberOfMutations)
        {
            if (numWireFixups + pendingTouches + L > SIMD_MAX_FIXUPS)
            {
                break;
            }
            if (!cumulative)
            {
                snapshotPrev();
            }
            for (unsigned int i = 0; i < L; ++i)
            {
                mutateWiring(mutationSeed[stepCursor * BPP9000_MAX_CHANGES_PER_STEP + i]);
            }

            bool anyInCone = false;
            if (!cumulative)
            {
                localTouchCount = 0;
                diffU32(neighborIndices, prevNeighborIndices, numberOfLinks, [&](unsigned long long flatSlot)
                {
                    localTouchIndex[localTouchCount] = (unsigned int)flatSlot;
                    ++localTouchCount;
                });
                for (unsigned int i = 0; i < localTouchCount; ++i)
                {
                    if (cone[localTouchIndex[i] / (unsigned int)numberOfNeighbors])
                    {
                        anyInCone = true;
                        break;
                    }
                }
            }

            const bool neutral = !cumulative && curValid && !anyInCone;

            if (neutral)
            {
                for (unsigned int i = 0; i < localTouchCount; ++i)
                {
                    undoLog[undoLogLen].index = localTouchIndex[i];
                    undoLog[undoLogLen].oldValue = prevNeighborIndices[localTouchIndex[i]];
                    ++undoLogLen;
                }
                pendingTouches += localTouchCount;
                ++stepCursor;
            }
            else
            {
                laneUndoMarker[nLanes] = undoLogLen;
                laneStepOf[nLanes] = stepCursor;
                const unsigned int j = nLanes;
                diffU32(neighborIndices, batchNeighborIndices, numberOfLinks, [&](unsigned long long flatSlot)
                {
                    const unsigned int altOffset = (unsigned int)neighborIndices[flatSlot];
                    const bool firstTouch = (wireFixupHead[flatSlot] < 0);
                    int k = wireFixupHead[flatSlot];
                    int found = -1;
                    while (k >= 0)
                    {
                        if (wireFixups[k].altOffset == altOffset)
                        {
                            found = k;
                            break;
                        }
                        k = wireFixups[k].next;
                    }
                    if (found >= 0)
                    {
                        wireFixups[found].laneMask |= (1ULL << j);
                    }
                    else if (numWireFixups < SIMD_MAX_FIXUPS)
                    {
                        if (firstTouch)
                        {
                            wireTouchedSlots[numWireTouchedSlots++] = (unsigned int)flatSlot;
                            wireIsDirty[flatSlot / numberOfNeighbors] = 1;
                        }
                        const unsigned int idx = numWireFixups++;
                        wireFixups[idx].altOffset = altOffset;
                        wireFixups[idx].slot = (unsigned int)flatSlot;
                        wireFixups[idx].laneMask = (1ULL << j);
                        wireFixups[idx].next = wireFixupHead[flatSlot];
                        wireFixupHead[flatSlot] = (int)idx;
                    }
                });

                // Slots this step rewrote can hold folded values that no lane has recorded, the next lane adds them.
                pendingTouches = cumulative ? 0u : localTouchCount;
                ++nLanes;
                if (!cumulative)
                {
                    rollbackPrev();
                }
                ++stepCursor;
            }
        }
        if (cumulative)
        {
            copyMem(neighborIndices, batchNeighborIndices, sizeof(batchNeighborIndices));
        }

        buildEvalSet();
        buildOrder(wireEvalSet);
        buildLaneLive();
        buildFixRecords(nullptr);

        buildBpStartState();
        return nLanes;
    }

    // The evaluated set: the base cone and everything a row in the set reads, through the base wiring or a fix-up.
    void buildEvalSet()
    {
        copyMem(wireEvalSet, cone, populationThreshold);
        unsigned int sp = 0;
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            if (cone[n])
            {
                coneStack[sp++] = (unsigned int)n;
            }
        }
        while (sp > 0)
        {
            const unsigned int n = coneStack[--sp];
            const unsigned int flatBase = n * numberOfNeighbors;
            for (unsigned long long r = 0; r < numberOfNeighbors; ++r)
            {
                const unsigned int slot = flatBase + (unsigned int)r;
                const unsigned int src = simdWire[slot];
                if (!wireEvalSet[src])
                {
                    wireEvalSet[src] = 1;
                    coneStack[sp++] = src;
                }
                for (int k = wireFixupHead[slot]; k >= 0; k = wireFixups[k].next)
                {
                    const unsigned int altSrc = wireFixups[k].altOffset;
                    if (!wireEvalSet[altSrc])
                    {
                        wireEvalSet[altSrc] = 1;
                        coneStack[sp++] = altSrc;
                    }
                }
            }
        }
    }

    static __mmask64 laneMaskOf(unsigned int nLanes)
    {
        return (nLanes >= SIMD_LANES) ? ((__mmask64)~0ULL) : (__mmask64)((1ULL << nLanes) - 1ULL);
    }

    static unsigned int bitCount(unsigned long long m)
    {
        const unsigned long long m2 = m - ((m >> 1) & 0x5555555555555555ULL);
        const unsigned long long m4 = (m2 & 0x3333333333333333ULL) + ((m2 >> 2) & 0x3333333333333333ULL);
        const unsigned long long m8 = (m4 + (m4 >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
        return (unsigned int)((m8 * 0x0101010101010101ULL) >> 56);
    }

    unsigned int batchLane(unsigned int c) const
    {
        return laneMapped ? laneMap[c] : c;
    }

    // One tick of emits for all lanes: grade, slide each lane's frame, finish the lanes that stop. Returns false when
    // nothing batchDecided reads changed: no lane finished or began sliding, no lane's sum crossed the doom bound.
    bool processEmits(unsigned long long ctrlPlane1, unsigned long long out0, unsigned long long out1, __mmask64& activeMask, unsigned long long f0)
    {
        const unsigned long long emit = ~ctrlPlane1 & (unsigned long long)activeMask;
        if (!emit)
        {
            return false;
        }
        const __m512i f0v = _mm512_set1_epi32((int)f0);
        const __m512i one = _mm512_set1_epi32(1);
        const __m512i two = _mm512_set1_epi32(2);
        const __m512i low6 = _mm512_set1_epi32(63);
        const __m512i three = _mm512_set1_epi32(3);
        const __m512i low4 = _mm512_set1_epi32(15);
        unsigned long long refill = 0;
        const __m512i lastRel = _mm512_set1_epi32((int)windowWidth - 1);
        const unsigned long long slidingBefore = slidingLanes;
        const __m512i bound = _mm512_set1_epi32((int)bpDoomBound);
        unsigned long long crossed = 0;
        unsigned long long graded = 0;
        unsigned long long wrong = 0;
        unsigned long long full = 0;
        unsigned long long complete = 0;
        for (unsigned int q = 0; q < 4; ++q)
        {
            const __mmask16 e = (__mmask16)(emit >> (16 * q));
            if (!e)
            {
                continue;
            }
            const __m512i cnt = _mm512_loadu_si512((const void*)(laneCount + 16 * q));
            const __mmask16 g = _mm512_mask_cmpge_epi32_mask(e, cnt, f0v);
            const __m512i tgt = _mm512_loadu_si512((const void*)(laneTgt + 16 * q));
            const __m512i target = _mm512_and_si512(tgt, three);
            _mm512_storeu_si512((void*)(laneTgt + 16 * q), _mm512_mask_srli_epi32(tgt, e, tgt, 2));
            const __m512i trit = _mm512_mask_mov_epi32(_mm512_maskz_mov_epi32((__mmask16)(out0 >> (16 * q)), one),
                (__mmask16)(out1 >> (16 * q)), two);
            const __mmask16 w = _mm512_mask_cmpneq_epi32_mask(g, trit, target);
            const __m512i rel = _mm512_sub_epi32(cnt, f0v);
            const __mmask16 fl = _mm512_mask_cmpeq_epi32_mask(g, _mm512_and_si512(rel, low6), low6);
            const __mmask16 cp = _mm512_mask_cmpeq_epi32_mask(g, rel, lastRel);
            const __m512i cntNew = _mm512_mask_add_epi32(cnt, e, cnt, one);
            _mm512_storeu_si512((void*)(laneCount + 16 * q), cntNew);
            refill |= (unsigned long long)_mm512_mask_testn_epi32_mask(e, cntNew, low4) << (16 * q);
            const __m512i sum = _mm512_loadu_si512((const void*)(laneSum + 16 * q));
            const __m512i sumNew = _mm512_mask_add_epi32(sum, (__mmask16)(w & ~(slidingBefore >> (16 * q))), sum, one);
            _mm512_storeu_si512((void*)(laneSum + 16 * q), sumNew);
            crossed |= (unsigned long long)_mm512_mask_cmpgt_epu32_mask(w, sumNew, bound) << (16 * q);
            graded |= (unsigned long long)g << (16 * q);
            wrong |= (unsigned long long)w << (16 * q);
            full |= (unsigned long long)fl << (16 * q);
            complete |= (unsigned long long)cp << (16 * q);
        }
        for (unsigned long long rm = refill; rm; rm &= rm - 1)
        {
            const unsigned int l = (unsigned int)_tzcnt_u64(rm);
            laneTgt[l] = targetPack[(unsigned int)laneCount[l] >> 4];
        }
        if (!graded)
        {
            return false;
        }
        bool changed = (crossed | complete) != 0;
        const __m512i top = _mm512_set1_epi64((long long)0x8000000000000000ULL);
        for (unsigned int m = 0; m < 8; ++m)
        {
            const __mmask8 g8 = (__mmask8)(graded >> (8 * m));
            if (!g8)
            {
                continue;
            }
            __m512i reg = _mm512_loadu_si512((const void*)(laneBits + 8 * m));
            reg = _mm512_mask_srli_epi64(reg, g8, reg, 1);
            reg = _mm512_mask_or_epi64(reg, (__mmask8)(wrong >> (8 * m)), reg, top);
            _mm512_storeu_si512((void*)(laneBits + 8 * m), reg);
        }
        for (unsigned long long fm = full; fm; fm &= fm - 1)
        {
            const unsigned int l = (unsigned int)_tzcnt_u64(fm);
            const unsigned int relJ = (unsigned int)(laneCount[l] - 1 - (int)f0);
            ringBits[l][relJ >> 6] = laneBits[l];
        }
        for (unsigned long long cm = complete; cm; cm &= cm - 1)
        {
            const unsigned int l = (unsigned int)_tzcnt_u64(cm);
            if (laneSum[l] <= advanceThreshold && f0 < shiftLimit)
            {
                slidingLanes |= 1ULL << l;
            }
            else
            {
                finishLane(l, laneSum[l], (unsigned int)f0);
                changed = true;
                activeMask = (__mmask64)(activeMask & ~(1ULL << l));
            }
        }
        for (unsigned long long sm = slidingBefore & graded; sm; sm &= sm - 1)
        {
            const unsigned int l = (unsigned int)_tzcnt_u64(sm);
            const unsigned long long relJ = (unsigned long long)(laneCount[l] - 1 - (int)f0);
            const unsigned long long gone = relJ - windowWidth;
            const unsigned int leaving = (unsigned int)((ringBits[l][gone >> 6] >> (gone & 63)) & 1ULL);
            laneSum[l] = laneSum[l] + (unsigned int)((wrong >> l) & 1ULL) - leaving;
            const unsigned long long frame = f0 + relJ + 1 - windowWidth;
            if (!(laneSum[l] <= advanceThreshold && frame < shiftLimit))
            {
                finishLane(l, laneSum[l], (unsigned int)frame);
                changed = true;
                activeMask = (__mmask64)(activeMask & ~(1ULL << l));
            }
        }
        return changed;
    }

    // The walk's accept test: an explore step (before K) takes an error worse or equal to cur's, an exploit step a
    // rating not worse than cur.
    static bool stepAccepts(const Rating& r, unsigned long long step, unsigned long long K, const Rating& cur)
    {
        return r.isValid() && ((step < K) ? r.errorWorseOrEqual(cur) : r.isNotWorseThan(cur));
    }

    // Finishes batch lane l with an invalid rating.
    void dropLane(unsigned int l)
    {
        laneErr[l] = INFINITE_ERROR;
        laneShift[l] = 0;
        bpFinishedLanes |= 1ULL << l;
    }

    void finishLane(unsigned int c, unsigned int error, unsigned int frame)
    {
        const unsigned int l = batchLane(c);
        laneErr[l] = error;
        laneShift[l] = frame;
        bpFinishedLanes |= 1ULL << l;
        if (stepAccepts(Rating{ error, frame }, laneStepOf[l], bpK, bpCur))
        {
            bpAcceptLanes |= 1ULL << l;
        }
        if (bpBasePending && l == 0)
        {
            settleBase();
        }
    }

    // The base lane of a walk's first batch has finished. A valid rating on the batch's frame is the walk's cur, and
    // the batch goes on with the early-stop rules against it, otherwise the walk rates the base again and every lane
    // runs on.
    void settleBase()
    {
        bpBasePending = false;
        const Rating base{ laneErr[0], laneShift[0] };
        if (!base.isValid() || base.shift != bpF0)
        {
            return;
        }
        bpCur = base;
        bpDoomBound = (base.error > advanceThreshold) ? base.error : advanceThreshold;
        bpAcceptLanes = 0;
        for (unsigned long long fm = bpFinishedLanes & bpLaneRange; fm; fm &= fm - 1)
        {
            const unsigned int j = (unsigned int)_tzcnt_u64(fm);
            if (stepAccepts(Rating{ laneErr[j], laneShift[j] }, laneStepOf[j], bpK, bpCur))
            {
                bpAcceptLanes |= 1ULL << j;
            }
        }
        bpEarlyStop = true;
    }

    // True once every lane before the first accepting one is known rejected, lanes still running get an invalid rating.
    bool batchDecided(__mmask64& activeMask)
    {
        unsigned long long active = (unsigned long long)activeMask;
        const __m512i bound = _mm512_set1_epi32((int)bpDoomBound);
        unsigned long long over = 0;
        for (unsigned int q = 0; q < 4; ++q)
        {
            const __mmask16 a = (__mmask16)(active >> (16 * q));
            if (a)
            {
                over |= (unsigned long long)_mm512_mask_cmpgt_epu32_mask(a, _mm512_loadu_si512((const void*)(laneSum + 16 * q)), bound) << (16 * q);
            }
        }
        unsigned long long doomed = over & bpExploitLanes & ~slidingLanes;
        if (laneMapped)
        {
            // A doomed lane of a compacted batch is rejected, so it finishes now.
            const unsigned long long doomedKept = over & bpExploitKept & ~slidingLanes;
            for (unsigned long long dm = doomedKept; dm; dm &= dm - 1)
            {
                dropLane(laneMap[_tzcnt_u64(dm)]);
            }
            active &= ~doomedKept;
            activeMask = (__mmask64)active;
            doomed = 0;
        }
        const unsigned long long rejected = (bpFinishedLanes & ~bpAcceptLanes) | doomed;
        const unsigned long long open = bpLaneRange & ~rejected;
        if (open != 0 && (bpAcceptLanes & (open & (0ULL - open))) == 0)
        {
            const unsigned long long firstAccept = bpAcceptLanes & (0ULL - bpAcceptLanes);
            if (laneMapped)
            {
                unsigned int below = bpNumKept;
                if (firstAccept != 0)
                {
                    const unsigned int fl = (unsigned int)_tzcnt_u64(firstAccept);
                    below = 0;
                    while (below < bpNumKept && laneMap[below] < fl)
                    {
                        ++below;
                    }
                }
                bpRelevant = active & ((1ULL << below) - 1ULL);
            }
            else
            {
                bpRelevant = active & bpLaneRange & ~doomed & ((firstAccept != 0) ? (firstAccept - 1ULL) : ~0ULL);
            }
            return false;
        }
        for (unsigned long long am = active; am; am &= am - 1)
        {
            const unsigned int l = batchLane((unsigned int)_tzcnt_u64(am));
            laneErr[l] = INFINITE_ERROR;
            laneShift[l] = 0;
        }
        activeMask = 0;
        return true;
    }

    // Takes the finished lanes of an accept batch in step order. Returns the first lane not finished, bpNumLanes when
    // all are, or batchEnded when a lane before that ends the batch.
    unsigned int acceptFrontier() const
    {
        Rating walkCur = bpCur;
        for (unsigned int j = 0; j < bpNumLanes; ++j)
        {
            if (((bpFinishedLanes >> j) & 1ULL) == 0)
            {
                return j;
            }
            const Rating r{ laneErr[j], laneShift[j] };
            if (!stepAccepts(r, laneStepOf[j], bpK, walkCur) || r.shift != bpF0)
            {
                return batchEnded;
            }
            walkCur = r;
        }
        return bpNumLanes;
    }

    // Accept-speculation: decided once the finished lanes, taken in step order, reach a lane that ends the batch.
    bool acceptDecided(__mmask64& activeMask)
    {
        if (bpFinishedLanes == bpScannedLanes)
        {
            return false;
        }
        bpScannedLanes = bpFinishedLanes;
        if (acceptFrontier() != batchEnded)
        {
            return false;
        }
        activeMask = 0;
        return true;
    }

    // An accept batch's first undecided lane, when its emit count so far projects a timeout, is finished alone on the
    // single-network engine from its current state, and the batch goes on without it.
    template<unsigned int LANES>
    void acceptHandoff(__mmask64& activeMask, unsigned long long ticks, const unsigned char (*rows)[LANES])
    {
        const unsigned int f = acceptFrontier();
        if (f >= bpNumLanes)
        {
            return;
        }
        unsigned int c = f;
        if (laneMapped)
        {
            c = 0;
            while (c < bpNumKept && laneMap[c] != f)
            {
                ++c;
            }
            if (c == bpNumKept)
            {
                return;
            }
        }
        if (((((unsigned long long)activeMask) >> c) & 1ULL) == 0)
        {
            return;
        }
        const unsigned long long need = bpF0 + windowWidth;
        if ((unsigned long long)laneCount[c] * maxNumberOfTicks >= need * ticks)
        {
            return;
        }
        finishLaneNP(c, rows, ticks, INFINITE_ERROR, activeMask);
    }

    // Row operations of a batch, one trit byte per lane: Lanes32 holds a row's 32 lanes in a ymm register, Lanes64 a
    // row's 64 lanes as two ymm halves.
    struct Lanes32
    {
        static constexpr unsigned int lanes = 32;
        static constexpr bool wide = false;

        static __m256i load(const unsigned char* p)
        {
            return _mm256_loadu_si256((const __m256i*)(const void*)p);
        }

        // The lanes of the record at w read the row it names in the state at base instead, w moves past the record.
        static __m256i merge(__m256i v, const unsigned char* base, const BpFixWord*& w)
        {
            const unsigned long long x = w->word;
            const __m256i r = _mm256_mask_loadu_epi8(v, (__mmask32)(unsigned int)x, (const void*)(base + (x >> 32)));
            ++w;
            return r;
        }

        // The row's LUT looked up by each lane's code t0 | t1 << 2.
        static __m256i look(__m256i a, __m256i b, __m256i table)
        {
            return _mm256_shuffle_epi8(table, _mm256_ternarylogic_epi32(a, b, _mm256_set1_epi8(0x0C), 0xD8));
        }

        static void store(unsigned char* p, __m256i v)
        {
            _mm256_storeu_si256((__m256i*)(void*)p, v);
        }

        // Bit l of plane0 / plane1 is bit 0 / bit 1 of lane l's trit.
        static void planes(const unsigned char* row, unsigned long long& plane0, unsigned long long& plane1)
        {
            const __m256i v = load(row);
            plane0 = (unsigned long long)(unsigned int)_mm256_test_epi8_mask(v, _mm256_set1_epi8(1));
            plane1 = (unsigned long long)(unsigned int)_mm256_test_epi8_mask(v, _mm256_set1_epi8(2));
        }
    };

    struct Lanes64
    {
        static constexpr unsigned int lanes = 64;
        static constexpr bool wide = true;

        static void planes(const unsigned char* row, unsigned long long& plane0, unsigned long long& plane1)
        {
            unsigned long long lo0;
            unsigned long long lo1;
            unsigned long long hi0;
            unsigned long long hi1;
            Lanes32::planes(row, lo0, lo1);
            Lanes32::planes(row + 32, hi0, hi1);
            plane0 = lo0 | (hi0 << 32);
            plane1 = lo1 | (hi1 << 32);
        }
    };

    // Row rec of a tick on the lane state at base, written to out: from its two source rows with its fix-ups from w
    // on applied (list ends index fix), 32 lanes at a time, w moves past its fix-ups. A row without fix-ups takes one
    // branch.
    template<typename W>
    static void laneRow(unsigned char* base, const BpRowRec* rec, unsigned char* out, const BpFixWord* fix, const BpFixWord*& w)
    {
        const unsigned char* srcA = base + rec->offA;
        const unsigned char* srcB = base + rec->offB;
        // The row's 32-lane halves in order: half h has the fix-up lists end[2h] (source A) and end[2h + 1] (source B).
        if (w == listEnd(fix, rec->end[W::lanes / 16 - 1]))
        {
            const __m256i plain = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)rec->table));
            for (unsigned int h = 0; h < W::lanes; h += 32)
            {
                Lanes32::store(out + h, Lanes32::look(Lanes32::load(srcA + h), Lanes32::load(srcB + h), plain));
            }
            return;
        }
        __m256i table = _mm256_setzero_si256();
        for (unsigned int h = 0; h < W::lanes; h += 32)
        {
            __m256i a = Lanes32::load(srcA + h);
            while (w < listEnd(fix, rec->end[h / 16]))
            {
                a = Lanes32::merge(a, base, w);
            }
            __m256i b = Lanes32::load(srcB + h);
            while (w < listEnd(fix, rec->end[h / 16 + 1]))
            {
                b = Lanes32::merge(b, base, w);
            }
            if (h == 0)
            {
                // The LUT is read once, after the first half's fix-ups.
                table = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)rec->table));
            }
            Lanes32::store(out + h, Lanes32::look(a, b, table));
        }
    }

    // One tick of the batch on the lane state at base: the evaluated rows in order, two per step.
    template<typename W>
    void laneTick(unsigned char* base) const
    {
        const BpRowRec* rec = bpRowRec();
        const BpRowRec* const end = rec + bpEvalRows;
        const BpFixWord* const fix = bpFixWords;
        const BpFixWord* w = fix;
        unsigned char* out = base;
        for (; rec + 1 < end; rec += 2)
        {
            laneRow<W>(base, rec, out, fix, w);
            laneRow<W>(base, rec + 1, out + W::lanes, fix, w);
            out += 2 * W::lanes;
        }
        if (rec < end)
        {
            laneRow<W>(base, rec, out, fix, w);
        }
    }

    // Grows each lane's set of every evaluated row in vsRows, from the lane's trits in state, until no set changes. A
    // set then holds every trit the row's neuron can take on that lane from now on: rows read their sources as laneTick
    // reads them. Rows past the evaluated ones hold every trit, no lane reads them for a row in its own cone.
    template<typename W>
    void growValueSets(const unsigned char (*state)[W::lanes])
    {
        // A row byte holds trit t as t * 5, so bytes 0, 5 and 10 map to the sets of trit 0, 1 and 2.
        const __m256i oneHot = _mm256_broadcastsi128_si256(_mm_setr_epi8(1, 0, 0, 0, 0, 2, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0));
        const __m256i every = _mm256_set1_epi8(7);
        unsigned char* const base = vsRows;
        for (unsigned int i = 0; i < (unsigned int)populationThreshold; ++i)
        {
            unsigned char* row = base + (unsigned long long)i * W::lanes;
            for (unsigned int h = 0; h < W::lanes; h += 32)
            {
                const __m256i v = (i < bpEvalRows) ? _mm256_shuffle_epi8(oneHot, Lanes32::load(state[i] + h)) : every;
                Lanes32::store(row + h, v);
            }
        }
        for (;;)
        {
            __m256i grown = _mm256_setzero_si256();
            const BpRowRec* rec = bpRowRec();
            const BpFixWord* const fix = bpFixWords;
            const BpFixWord* w = fix;
            unsigned char* out = base;
            for (unsigned int i = 0; i < bpEvalRows; ++i)
            {
                const unsigned char* srcA = base + rec->offA;
                const unsigned char* srcB = base + rec->offB;
                const unsigned char* tab = vsTab[ordNeuron[i]];
                const __m256i tabLo = Lanes32::load(tab);
                const __m256i tabHi = Lanes32::load(tab + 32);
                // The row's 32-lane halves in order, as laneRow reads them, a half reads only that half of the rows.
                for (unsigned int h = 0; h < W::lanes; h += 32)
                {
                    __m256i a = Lanes32::load(srcA + h);
                    while (w < listEnd(fix, rec->end[h / 16]))
                    {
                        a = Lanes32::merge(a, base, w);
                    }
                    __m256i b = Lanes32::load(srcB + h);
                    while (w < listEnd(fix, rec->end[h / 16 + 1]))
                    {
                        b = Lanes32::merge(b, base, w);
                    }
                    // Sets are below 8, so a set shifted left by 3 stays inside its byte.
                    const __m256i img = _mm256_permutex2var_epi8(tabLo, _mm256_or_si256(a, _mm256_slli_epi16(b, 3)), tabHi);
                    const __m256i old = Lanes32::load(out + h);
                    grown = _mm256_or_si256(grown, _mm256_andnot_si256(old, img));
                    Lanes32::store(out + h, _mm256_or_si256(old, img));
                }
                ++rec;
                out += W::lanes;
            }
            if (_mm256_testz_si256(grown, grown) != 0)
            {
                break;
            }
        }
    }

    // Targets in [from, to) other than trit t.
    unsigned int targetsOtherThan(unsigned int t, unsigned long long from, unsigned long long to) const
    {
        const __m512i tv = _mm512_set1_epi8((char)t);
        unsigned int n = 0;
        unsigned long long i = from;
        for (; i + 64 <= to; i += 64)
        {
            n += (unsigned int)_mm_popcnt_u64(_mm512_cmpneq_epi8_mask(_mm512_loadu_si512((const void*)(targetOutputs + i)), tv));
        }
        for (; i < to; ++i)
        {
            if (targetOutputs[i] != t)
            {
                ++n;
            }
        }
        return n;
    }

    // Drops the relevant lanes of a reject batch that are stuck: their output can no longer emit, so they time out, or
    // can emit only one trit, which fixes their first frame's wrong count at one the walk rejects. Returns true if it
    // dropped any.
    template<typename W>
    bool dropStuckLanes(__mmask64& activeMask, const unsigned char (*state)[W::lanes])
    {
        const unsigned long long lanes = bpRelevant & (unsigned long long)activeMask & ~slidingLanes;
        if (lanes == 0)
        {
            return false;
        }
        growValueSets<W>(state);
        const unsigned char* out = vsRows + (unsigned long long)intIdx[outputNeuron] * W::lanes;
        unsigned long long can0 = 0;
        unsigned long long can1 = 0;
        for (unsigned int h = 0; h < W::lanes; h += 32)
        {
            const __m256i v = Lanes32::load(out + h);
            can0 |= (unsigned long long)(unsigned int)_mm256_test_epi8_mask(v, _mm256_set1_epi8(1)) << h;
            can1 |= (unsigned long long)(unsigned int)_mm256_test_epi8_mask(v, _mm256_set1_epi8(2)) << h;
        }
        unsigned long long stuck = 0;
        const unsigned long long frameEnd = bpF0 + windowWidth;
        for (unsigned long long m = lanes & ~(can0 & can1); m; m &= m - 1)
        {
            const unsigned int c = (unsigned int)_tzcnt_u64(m);
            bool rejected = true;
            if (((can0 | can1) >> c) & 1ULL)
            {
                const unsigned int t = (((can0 >> c) & 1ULL) != 0) ? 0u : 1u;
                const unsigned long long emits = (unsigned long long)laneCount[c];
                const unsigned long long from = (emits > bpF0) ? emits : bpF0;
                const unsigned int wrong = laneSum[c] + targetsOtherThan(t, from, frameEnd);
                if (laneStepOf[batchLane(c)] >= bpK)
                {
                    rejected = (wrong > bpDoomBound);
                }
                else
                {
                    rejected = (wrong > advanceThreshold && wrong < bpCur.error);
                }
            }
            if (rejected)
            {
                stuck |= 1ULL << c;
                dropLane(batchLane(c));
            }
        }
        activeMask = (__mmask64)((unsigned long long)activeMask & ~stuck);
        return stuck != 0;
    }

    // Tail engine (byte engine sizes): the last lanes of a batch, each on its own wiring in the byte engine, ticked
    // together. Tail lane j is batch lane npTailLane[j]. Its plan cuts a tick into waves, as levels do, but a neuron
    // may run whole ticks behind another: with slot = wave + waves * ticks behind, a neuron's slot is above the slot
    // of each lower source and at most waves above it, and at or below the slot of each higher source and less than
    // waves below it. One period runs the waves in order and moves every neuron on by one tick, the output neuron is
    // never behind, so after each period position 0 holds its next trit. mask[row + w] are the positions of wave w,
    // the first periods leave out the neurons still behind, from row steady on all run. state is the trits by position.
    struct NpTailPlan
    {
        unsigned char idx[npBytes ? B : 1][2][64];
        unsigned char lut[npBytes ? B : 1][6][64];
        unsigned long long mask[npBytes ? maxNumberOfNeurons : 1][2];
        unsigned char state[128];
        unsigned int waves;
        unsigned int row;
        unsigned int steady;
        unsigned int padding;
    };
    NpTailPlan npTail[npTailLanes];
    unsigned int npTailLane[npTailLanes];
    // Frame grading of tail lane j as advanceFrom keeps it: emits so far, wrong bits in the frame, the frame start,
    // the doom bound and the frame's wrong bits by ring slot.
    unsigned long long npTailEmits[npTailLanes];
    unsigned int npTailSum[npTailLanes];
    unsigned long long npTailShift[npTailLanes];
    unsigned int npTailDoom[npTailLanes];
    // Batch clock tick on which tail lane j times out.
    unsigned long long npTailDeadline[npTailLanes];
    unsigned long long npTailRing[npTailLanes][(windowWidth + 63) / 64];

    // Scratch of compactLanes, refillLanes, the tail plan, the tail run and buildVsTab. The tail arrays exist only
    // for the byte engine (npBytes), like NpTailPlan's.
    LaneRuns compactRuns;
    LaneRuns compactBatchRuns;
    unsigned char compactFrom[64];
    unsigned char refillFrom[64];
    unsigned int tailOrder[npTailLanes];
    int tailTrial[npBytes ? maxNumberOfNeurons : 1];
    int tailSlot[npBytes ? maxNumberOfNeurons : 1];
    unsigned char vsByRow[3][8];

    // Slots for the cone of a wiring with fewer waves than its levels (tickMark, npLevel), as far as a few passes
    // find them: slot[n] and the number of waves on return. With the levels as slots the waves are the levels.
    unsigned int solveTailWaves(const unsigned int* wiring, unsigned int levels, int* slot)
    {
        auto& trial = tailTrial;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            slot[n] = (int)npLevel[n];
        }
        unsigned int waves = levels;
        while (waves > 1)
        {
            // Raise slots until every rule holds with one wave less, give up after a few passes.
            const int span = (int)waves - 1;
            copyMem(trial, slot, sizeof(trial));
            bool settled = false;
            for (unsigned int pass = 0; pass < 6 && !settled; ++pass)
            {
                settled = true;
                for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
                {
                    if (!tickMark[n])
                    {
                        continue;
                    }
                    const unsigned int* w = wiring + n * numberOfNeighbors;
                    int own = trial[n];
                    for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
                    {
                        const int need = (w[r] < n) ? (trial[w[r]] + 1) : (trial[w[r]] - span + 1);
                        if (w[r] != n && need > own)
                        {
                            own = need;
                        }
                    }
                    if (own != trial[n])
                    {
                        trial[n] = own;
                        settled = false;
                    }
                    for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
                    {
                        const int need = (w[r] < n) ? (own - span) : own;
                        if (w[r] != n && need > trial[w[r]])
                        {
                            trial[w[r]] = need;
                            settled = false;
                        }
                    }
                }
            }
            if (!settled)
            {
                break;
            }
            copyMem(slot, trial, sizeof(trial));
            waves = (unsigned int)span;
        }
        return waves;
    }

    // The tail plan of a wiring: waves, positions (npPos), tables and masks. Positions follow the waves, starting at
    // the output neuron's, and neuron order within a wave, so the output neuron is at position 0. When the waves can
    // be dealt to the two blocks whole, block 1 starts at position 64 and no wave needs both blocks.
    void buildTailPlan(const unsigned int* wiring, NpTailPlan& t)
    {
        auto& slot = tailSlot;
        const unsigned int levels = buildTickLevels(wiring);
        unsigned int waves = solveTailWaves(wiring, levels, slot);
        int low = slot[outputNeuron];
        int high = slot[outputNeuron];
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                low = (slot[n] < low) ? slot[n] : low;
                high = (slot[n] > high) ? slot[n] : high;
            }
        }
        // The output neuron must not be behind and the start-up periods must fit the masks, else the levels serve.
        if (slot[outputNeuron] - low >= (int)waves || ((unsigned int)(high - low) / waves + 1) * waves > maxNumberOfNeurons)
        {
            for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
            {
                slot[n] = (int)npLevel[n];
            }
            waves = levels;
            low = 0;
            high = (int)levels - 1;
        }
        const unsigned int periods = (unsigned int)(high - low) / waves + 1;
        const unsigned int first = (unsigned int)(slot[outputNeuron] - low);

        // npLevelEnd[k + 1]: the size of the k-th wave from the output neuron's.
        setMem(npLevelEnd, (waves + 1) * sizeof(npLevelEnd[0]), 0);
        unsigned int count = 0;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                ++npLevelEnd[((unsigned int)(slot[n] - low) + waves - first) % waves + 1];
                ++count;
            }
        }
        npCount = count;
        // The waves of block 0 when the blocks are dealt whole waves (the output neuron's among them).
        unsigned int inBlock0 = 0;
        if (count > 64 && waves <= 12)
        {
            for (unsigned int pick = 1; pick < (1u << waves) && inBlock0 == 0; pick += 2)
            {
                unsigned int sum = 0;
                for (unsigned int k = 0; k < waves; ++k)
                {
                    sum += ((pick >> k) & 1u) * npLevelEnd[k + 1];
                }
                if (sum <= 64 && count - sum <= 64)
                {
                    inBlock0 = pick;
                }
            }
        }
        // npLevelEnd[k]: the next free position of the k-th wave.
        unsigned int next0 = 0;
        unsigned int next1 = 64;
        for (unsigned int k = 0; k < waves; ++k)
        {
            const unsigned int size = npLevelEnd[k + 1];
            if (inBlock0 == 0 || ((inBlock0 >> k) & 1u) != 0)
            {
                npLevelEnd[k] = next0;
                next0 += size;
            }
            else
            {
                npLevelEnd[k] = next1;
                next1 += size;
            }
        }
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                const unsigned int k = ((unsigned int)(slot[n] - low) + waves - first) % waves;
                npPos[n] = (unsigned short)npLevelEnd[k];
                ++npLevelEnd[k];
            }
        }
        NpBytes::buildTables(*this, wiring, t.idx, t.lut);

        setMem(t.mask, periods * waves * sizeof(t.mask[0]), 0);
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (!tickMark[n])
            {
                continue;
            }
            const unsigned int s = (unsigned int)(slot[n] - low);
            const unsigned int p = npPos[n];
            for (unsigned int period = s / waves; period < periods; ++period)
            {
                t.mask[period * waves + s % waves][p >> 6] |= 1ULL << (p & 63);
            }
        }
        t.waves = waves;
        t.row = 0;
        t.steady = (periods - 1) * waves;
        t.padding = 0;
    }

    // Builds tail lane j from lane c of the lane rows: the lane's wiring (the batch base and its fix-ups), its plan
    // and the trits of its positions.
    template<unsigned int LANES>
    void loadTailLane(unsigned int j, unsigned int c, const unsigned char (*rows)[LANES])
    {
        const unsigned int l = batchLane(c);
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            for (int k = wireFixupHead[slot]; k >= 0; k = wireFixups[k].next)
            {
                if (((wireFixups[k].laneMask >> l) & 1ULL) != 0)
                {
                    batchNeighborIndices[slot] = wireFixups[k].altOffset;
                }
            }
        }
        NpTailPlan& t = npTail[j];
        buildTailPlan(batchNeighborIndices, t);
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            batchNeighborIndices[slot] = simdWire[slot];
        }
        setMem(t.state, sizeof(t.state), TRIT_UNKNOWN);
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (tickMark[n])
            {
                t.state[npPos[n]] = rows[intIdx[n]][c] & 3;
            }
        }
        npTailLane[j] = c;
        npTailDeadline[j] = laneBorn[c] + maxNumberOfTicks;

        unsigned long long* ringW = npTailRing[j];
        setMem(ringW, sizeof(npTailRing[j]), 0);
        const unsigned long long emits = (unsigned long long)laneCount[c];
        if (emits > bpF0)
        {
            const unsigned long long graded = emits - bpF0;
            const unsigned long long from = (graded > windowWidth) ? (graded - windowWidth) : 0;
            unsigned long long slot = from % windowWidth;
            for (unsigned long long g = from; g < graded; ++g)
            {
                const unsigned long long back = graded - 1 - g;
                const unsigned long long word = (back < 64) ? (laneBits[c] >> (63 - back)) : (ringBits[c][g >> 6] >> (g & 63));
                ringW[slot >> 6] |= (word & 1ULL) << (slot & 63);
                ++slot;
                if (slot == windowWidth)
                {
                    slot = 0;
                }
            }
        }
        npTailEmits[j] = emits;
        npTailSum[j] = laneSum[c];
        npTailShift[j] = bpF0;
        const bool bounded = bpEarlyStop && ((bpExploitLanes >> l) & 1ULL) != 0;
        npTailDoom[j] = bounded ? bpDoomBound : INFINITE_ERROR;
    }

    // Grades emit trit outTrit of tail lane j as advanceFrom does. Returns true and the lane's rating once it stops.
    bool tailEmit(unsigned int j, unsigned int outTrit, Rating& r)
    {
        const unsigned long long f0 = bpF0;
        const unsigned long long absI = npTailEmits[j];
        npTailEmits[j] = absI + 1;
        if (absI < f0)
        {
            return false;
        }
        const unsigned long long relJ = absI - f0;
        const unsigned long long bit = (outTrit != targetOutputs[absI]) ? 1ULL : 0ULL;
        const unsigned long long slot = relJ % windowWidth;
        unsigned long long& w = npTailRing[j][slot >> 6];
        unsigned int winSum = npTailSum[j];
        if (relJ >= windowWidth)
        {
            winSum -= (unsigned int)((w >> (slot & 63)) & 1ULL);
        }
        w = (w & ~(1ULL << (slot & 63))) | (bit << (slot & 63));
        winSum += (unsigned int)bit;
        npTailSum[j] = winSum;
        if (relJ < windowWidth && winSum > npTailDoom[j])
        {
            r = Rating{ INFINITE_ERROR, (unsigned int)npTailShift[j] };
            return true;
        }
        if (relJ + 1 >= windowWidth)
        {
            const unsigned long long frame = f0 + (relJ + 1 - windowWidth);
            if (!(winSum <= advanceThreshold && frame < shiftLimit))
            {
                npTailShift[j] = frame;
                r = Rating{ winSum, (unsigned int)frame };
                return true;
            }
            // The reference's shift++: a timeout reports the frame being filled.
            npTailShift[j] = frame + 1;
        }
        return false;
    }

    // Finishes tail lane j with rating r as finishLaneNP does. Returns true once the batch is decided.
    bool finishTailLane(unsigned int j, const Rating& r, __mmask64& activeMask)
    {
        const unsigned int c = npTailLane[j];
        if (r.shift != bpF0)
        {
            slidingLanes |= 1ULL << c;
        }
        finishLane(c, r.isValid() ? r.error : INFINITE_ERROR, r.isValid() ? r.shift : 0U);
        activeMask = (__mmask64)(((unsigned long long)activeMask) & ~(1ULL << c));
        if (bpEarlyStop && batchDecided(activeMask))
        {
            return true;
        }
        if (bpAcceptMode && acceptDecided(activeMask))
        {
            return true;
        }
        return false;
    }

    // The wave at mask row k of a tail lane on its codes in lo and hi: both blocks read the codes from before the
    // wave. idxA0 and idxB0 are the source positions of block 0.
    static inline void tailWave(const NpTailPlan& t, unsigned int k, __m512i& lo, __m512i& hi, __m512i idxA0, __m512i idxB0,
        __m512i nibbleCodes)
    {
        const unsigned long long m0 = t.mask[k][0];
        const unsigned long long m1 = t.mask[k][1];
        const __m512i before = lo;
        if (m0 != 0)
        {
            lo = _mm512_mask_mov_epi8(before, (__mmask64)m0, bytesBlockAt(idxA0, idxB0, t.lut[0], before, hi, nibbleCodes));
        }
        if (m1 != 0)
        {
            hi = _mm512_mask_mov_epi8(hi, (__mmask64)m1, bytesBlock(t.idx[1], t.lut[1], before, hi, nibbleCodes));
        }
    }

    // tailTicks for a single lane, the common case: the same steps without the idle slots.
    unsigned int tailTicksOne(const unsigned int* order, unsigned long long& ticks, unsigned long long deadline, Rating& r)
    {
        const unsigned int j0 = order[0];
        NpTailPlan& t0 = npTail[j0];
        __m512i lo0 = npCodeOf(_mm512_loadu_si512((const void*)t0.state));
        __m512i hi0 = npCodeOf(_mm512_loadu_si512((const void*)(t0.state + 64)));
        const __m512i a0 = _mm512_loadu_si512((const void*)t0.idx[0][0]);
        const __m512i b0 = _mm512_loadu_si512((const void*)t0.idx[0][1]);
        const __m512i nibbleCodes = npNibbleCodes();
        const unsigned int waves0 = t0.waves;
        unsigned int row0 = t0.row;
        unsigned long long tick = ticks;
        unsigned int place = 1;
        for (;;)
        {
            if (tick + 1 >= deadline)
            {
                break;
            }
            ++tick;
            for (unsigned int k = 0; k < waves0; ++k)
            {
                tailWave(t0, row0 + k, lo0, hi0, a0, b0, nibbleCodes);
            }
            row0 = (row0 < t0.steady) ? (row0 + waves0) : row0;
            const unsigned int out0 = npTritAt0(lo0);
            if (out0 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j0, out0, r);
                if (stopped)
                {
                    place = 0;
                    break;
                }
            }
        }
        ticks = tick;
        t0.row = row0;
        _mm512_storeu_si512((void*)t0.state, npTritOf(lo0));
        _mm512_storeu_si512((void*)(t0.state + 64), npTritOf(hi0));
        return place;
    }

    // Ticks the tail lanes order[0..n-1] together (2 <= n <= npTailLanes), a period each per tick, each graded as the
    // single-network engine grades it, until one stops: returns its place in order and its rating in r, the lanes after
    // it are not yet graded on that tick. Returns n when the next tick would be tick deadline, which it does not run.
    // The lanes' trits are in their plans' state on return, ticks the last tick run. Slots from n on are idle: no waves
    // and every code UNKNOWN, so they never emit, and they are not written back.
    unsigned int tailTicks(unsigned int n, const unsigned int* order, unsigned long long& ticks, unsigned long long deadline, Rating& r)
    {
        static_assert(npTailLanes == 6, "the tail engine's lane count");
        const unsigned int j0 = order[0];
        const unsigned int j1 = order[1];
        const unsigned int j2 = order[(n > 2) ? 2 : 0];
        const unsigned int j3 = order[(n > 3) ? 3 : 0];
        const unsigned int j4 = order[(n > 4) ? 4 : 0];
        const unsigned int j5 = order[(n > 5) ? 5 : 0];
        NpTailPlan& t0 = npTail[j0];
        NpTailPlan& t1 = npTail[j1];
        NpTailPlan& t2 = npTail[j2];
        NpTailPlan& t3 = npTail[j3];
        NpTailPlan& t4 = npTail[j4];
        NpTailPlan& t5 = npTail[j5];
        const __m512i idle = npCodeOf(_mm512_set1_epi8((char)TRIT_UNKNOWN));
        __m512i lo0 = npCodeOf(_mm512_loadu_si512((const void*)t0.state));
        __m512i hi0 = npCodeOf(_mm512_loadu_si512((const void*)(t0.state + 64)));
        __m512i lo1 = npCodeOf(_mm512_loadu_si512((const void*)t1.state));
        __m512i hi1 = npCodeOf(_mm512_loadu_si512((const void*)(t1.state + 64)));
        __m512i lo2 = (n > 2) ? npCodeOf(_mm512_loadu_si512((const void*)t2.state)) : idle;
        __m512i hi2 = (n > 2) ? npCodeOf(_mm512_loadu_si512((const void*)(t2.state + 64))) : idle;
        __m512i lo3 = (n > 3) ? npCodeOf(_mm512_loadu_si512((const void*)t3.state)) : idle;
        __m512i hi3 = (n > 3) ? npCodeOf(_mm512_loadu_si512((const void*)(t3.state + 64))) : idle;
        __m512i lo4 = (n > 4) ? npCodeOf(_mm512_loadu_si512((const void*)t4.state)) : idle;
        __m512i hi4 = (n > 4) ? npCodeOf(_mm512_loadu_si512((const void*)(t4.state + 64))) : idle;
        __m512i lo5 = (n > 5) ? npCodeOf(_mm512_loadu_si512((const void*)t5.state)) : idle;
        __m512i hi5 = (n > 5) ? npCodeOf(_mm512_loadu_si512((const void*)(t5.state + 64))) : idle;
        const __m512i a0 = _mm512_loadu_si512((const void*)t0.idx[0][0]);
        const __m512i b0 = _mm512_loadu_si512((const void*)t0.idx[0][1]);
        const __m512i a1 = _mm512_loadu_si512((const void*)t1.idx[0][0]);
        const __m512i b1 = _mm512_loadu_si512((const void*)t1.idx[0][1]);
        const __m512i a2 = _mm512_loadu_si512((const void*)t2.idx[0][0]);
        const __m512i b2 = _mm512_loadu_si512((const void*)t2.idx[0][1]);
        const __m512i a3 = _mm512_loadu_si512((const void*)t3.idx[0][0]);
        const __m512i b3 = _mm512_loadu_si512((const void*)t3.idx[0][1]);
        const __m512i a4 = _mm512_loadu_si512((const void*)t4.idx[0][0]);
        const __m512i b4 = _mm512_loadu_si512((const void*)t4.idx[0][1]);
        const __m512i a5 = _mm512_loadu_si512((const void*)t5.idx[0][0]);
        const __m512i b5 = _mm512_loadu_si512((const void*)t5.idx[0][1]);
        const __m512i nibbleCodes = npNibbleCodes();
        const unsigned int waves0 = t0.waves;
        const unsigned int waves1 = t1.waves;
        const unsigned int waves2 = (n > 2) ? t2.waves : 0;
        const unsigned int waves3 = (n > 3) ? t3.waves : 0;
        const unsigned int waves4 = (n > 4) ? t4.waves : 0;
        const unsigned int waves5 = (n > 5) ? t5.waves : 0;
        unsigned int waves = waves0;
        waves = (waves1 > waves) ? waves1 : waves;
        waves = (waves2 > waves) ? waves2 : waves;
        waves = (waves3 > waves) ? waves3 : waves;
        waves = (waves4 > waves) ? waves4 : waves;
        waves = (waves5 > waves) ? waves5 : waves;
        unsigned int row0 = t0.row;
        unsigned int row1 = t1.row;
        unsigned int row2 = t2.row;
        unsigned int row3 = t3.row;
        unsigned int row4 = t4.row;
        unsigned int row5 = t5.row;
        unsigned long long tick = ticks;
        unsigned int place = n;
        for (;;)
        {
            if (tick + 1 >= deadline)
            {
                break;
            }
            ++tick;
            for (unsigned int k = 0; k < waves; ++k)
            {
                if (k < waves0)
                {
                    tailWave(t0, row0 + k, lo0, hi0, a0, b0, nibbleCodes);
                }
                if (k < waves1)
                {
                    tailWave(t1, row1 + k, lo1, hi1, a1, b1, nibbleCodes);
                }
                if (k < waves2)
                {
                    tailWave(t2, row2 + k, lo2, hi2, a2, b2, nibbleCodes);
                }
                if (k < waves3)
                {
                    tailWave(t3, row3 + k, lo3, hi3, a3, b3, nibbleCodes);
                }
                if (k < waves4)
                {
                    tailWave(t4, row4 + k, lo4, hi4, a4, b4, nibbleCodes);
                }
                if (k < waves5)
                {
                    tailWave(t5, row5 + k, lo5, hi5, a5, b5, nibbleCodes);
                }
            }
            row0 = (row0 < t0.steady) ? (row0 + waves0) : row0;
            row1 = (row1 < t1.steady) ? (row1 + waves1) : row1;
            row2 = (row2 < t2.steady) ? (row2 + waves2) : row2;
            row3 = (row3 < t3.steady) ? (row3 + waves3) : row3;
            row4 = (row4 < t4.steady) ? (row4 + waves4) : row4;
            row5 = (row5 < t5.steady) ? (row5 + waves5) : row5;
            const unsigned int out0 = npTritAt0(lo0);
            if (out0 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j0, out0, r);
                if (stopped)
                {
                    place = 0;
                    break;
                }
            }
            const unsigned int out1 = npTritAt0(lo1);
            if (out1 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j1, out1, r);
                if (stopped)
                {
                    place = 1;
                    break;
                }
            }
            const unsigned int out2 = npTritAt0(lo2);
            if (out2 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j2, out2, r);
                if (stopped)
                {
                    place = 2;
                    break;
                }
            }
            const unsigned int out3 = npTritAt0(lo3);
            if (out3 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j3, out3, r);
                if (stopped)
                {
                    place = 3;
                    break;
                }
            }
            const unsigned int out4 = npTritAt0(lo4);
            if (out4 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j4, out4, r);
                if (stopped)
                {
                    place = 4;
                    break;
                }
            }
            const unsigned int out5 = npTritAt0(lo5);
            if (out5 != TRIT_UNKNOWN)
            {
                const bool stopped = tailEmit(j5, out5, r);
                if (stopped)
                {
                    place = 5;
                    break;
                }
            }
        }
        ticks = tick;
        t0.row = row0;
        _mm512_storeu_si512((void*)t0.state, npTritOf(lo0));
        _mm512_storeu_si512((void*)(t0.state + 64), npTritOf(hi0));
        t1.row = row1;
        _mm512_storeu_si512((void*)t1.state, npTritOf(lo1));
        _mm512_storeu_si512((void*)(t1.state + 64), npTritOf(hi1));
        if (n > 2)
        {
            t2.row = row2;
            _mm512_storeu_si512((void*)t2.state, npTritOf(lo2));
            _mm512_storeu_si512((void*)(t2.state + 64), npTritOf(hi2));
        }
        if (n > 3)
        {
            t3.row = row3;
            _mm512_storeu_si512((void*)t3.state, npTritOf(lo3));
            _mm512_storeu_si512((void*)(t3.state + 64), npTritOf(hi3));
        }
        if (n > 4)
        {
            t4.row = row4;
            _mm512_storeu_si512((void*)t4.state, npTritOf(lo4));
            _mm512_storeu_si512((void*)(t4.state + 64), npTritOf(hi4));
        }
        if (n > 5)
        {
            t5.row = row5;
            _mm512_storeu_si512((void*)t5.state, npTritOf(lo5));
            _mm512_storeu_si512((void*)(t5.state + 64), npTritOf(hi5));
        }
        return place;
    }

    // Finishes the batch on the tail engine: the lanes in keep go on together from the state after tick ticks, each
    // graded as the single-network engine grades it, and the batch is checked as each one stops, until it is decided.
    // The other running lanes cannot change the outcome and finish with an invalid rating.
    template<unsigned int LANES>
    void runTail(__mmask64& activeMask, unsigned long long keep, const unsigned char (*rows)[LANES], unsigned long long ticks)
    {
        for (unsigned long long dm = (unsigned long long)activeMask & ~keep; dm; dm &= dm - 1)
        {
            dropLane(batchLane((unsigned int)_tzcnt_u64(dm)));
        }
        activeMask = (__mmask64)keep;
        unsigned int n = 0;
        for (unsigned long long km = keep; km; km &= km - 1)
        {
            loadTailLane(n, (unsigned int)_tzcnt_u64(km), rows);
            ++n;
        }
        unsigned int live = (1u << n) - 1u;
        while (live != 0)
        {
            // The lanes whose deadline is the next tick time out, the others run until the earliest deadline left.
            unsigned int due = 0;
            unsigned long long deadline = ~0ULL;
            for (unsigned int j = 0; j < n; ++j)
            {
                if (((live >> j) & 1u) == 0)
                {
                    continue;
                }
                if (npTailDeadline[j] <= ticks + 1)
                {
                    due |= 1u << j;
                }
                else if (npTailDeadline[j] < deadline)
                {
                    deadline = npTailDeadline[j];
                }
            }
            if (due != 0)
            {
                for (unsigned int j = 0; j < n; ++j)
                {
                    if (((due >> j) & 1u) != 0 && ((((unsigned long long)activeMask) >> npTailLane[j]) & 1ULL) != 0)
                    {
                        const bool decided = finishTailLane(j, Rating{ INFINITE_ERROR, (unsigned int)npTailShift[j] }, activeMask);
                        if (decided)
                        {
                            return;
                        }
                    }
                }
                unsigned int stillLive = 0;
                for (unsigned int q = 0; q < n; ++q)
                {
                    stillLive |= (unsigned int)((((unsigned long long)activeMask) >> npTailLane[q]) & 1ULL) << q;
                }
                live &= ~due & stillLive;
                continue;
            }
            auto& order = tailOrder;
            unsigned int count = 0;
            for (unsigned int j = 0; j < n; ++j)
            {
                if (((live >> j) & 1u) != 0)
                {
                    order[count] = j;
                    ++count;
                }
            }
            Rating r;
            unsigned int place;
            if (count == 1)
            {
                place = tailTicksOne(order, ticks, deadline, r);
            }
            else
            {
                place = tailTicks(count, order, ticks, deadline, r);
            }
            // The stopped lane, then this tick's emits of the lanes after it.
            for (unsigned int q = place; q < count; ++q)
            {
                const unsigned int j = order[q];
                bool stopped = true;
                if (q != place)
                {
                    const unsigned int outTrit = npTail[j].state[0];
                    if (((live >> j) & 1u) == 0 || outTrit == TRIT_UNKNOWN)
                    {
                        continue;
                    }
                    stopped = tailEmit(j, outTrit, r);
                }
                if (stopped)
                {
                    const bool decided = finishTailLane(j, r, activeMask);
                    if (decided)
                    {
                        return;
                    }
                    unsigned int stillLive = 0;
                    for (unsigned int i = 0; i < n; ++i)
                    {
                        stillLive |= (unsigned int)((((unsigned long long)activeMask) >> npTailLane[i]) & 1ULL) << i;
                    }
                    live &= stillLive;
                }
            }
        }
        activeMask = 0;
    }

    // Loads lane c of the lane rows into the single-network engine: the lane's wiring (the batch base and its
    // fix-ups), the trits of the evaluated rows, and the graded bits of its frame in ring. Rows outside the evaluated
    // set cannot reach the output on the lane's wiring.
    template<unsigned int LANES>
    void loadLaneNP(unsigned int c, const unsigned char (*rows)[LANES])
    {
        const unsigned int l = batchLane(c);
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            for (int k = wireFixupHead[slot]; k >= 0; k = wireFixups[k].next)
            {
                if (((wireFixups[k].laneMask >> l) & 1ULL) != 0)
                {
                    batchNeighborIndices[slot] = wireFixups[k].altOffset;
                }
            }
        }
        startTicksFrom(batchNeighborIndices);
        // During a batch batchNeighborIndices and simdWire hold the same base wiring.
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            batchNeighborIndices[slot] = simdWire[slot];
        }

        for (unsigned int p = 0; p < npCount; ++p)
        {
            const unsigned int i = intIdx[npNeuron[p]];
            np.setTrit(p, rows[i][c] & 3u);
        }

        const unsigned long long emits = (unsigned long long)laneCount[c];
        if (emits > bpF0)
        {
            const unsigned long long graded = emits - bpF0;
            const unsigned long long from = (graded > windowWidth) ? (graded - windowWidth) : 0;
            unsigned long long slot = from % windowWidth;
            for (unsigned long long j = from; j < graded; ++j)
            {
                const unsigned long long back = graded - 1 - j;
                const unsigned long long word = (back < 64) ? (laneBits[c] >> (63 - back)) : (ringBits[c][j >> 6] >> (j & 63));
                ring[slot] = (unsigned char)(word & 1ULL);
                ++slot;
                if (slot == windowWidth)
                {
                    slot = 0;
                }
            }
        }
    }

    // Finishes lane c on the single-network engine, continued from its state after tick ticks.
    template<unsigned int LANES>
    void finishLaneNP(unsigned int c, const unsigned char (*rows)[LANES], unsigned long long ticks, unsigned int doomBound, __mmask64& activeMask)
    {
        loadLaneNP(c, rows);
        shift = bpF0;
        const Rating r = advanceFrom(ticks - laneBorn[c], (unsigned long long)laneCount[c], laneSum[c], doomBound);
        shift = bpF0;
        if (r.shift != bpF0)
        {
            slidingLanes |= 1ULL << c;
        }
        finishLane(c, r.isValid() ? r.error : INFINITE_ERROR, r.isValid() ? r.shift : 0U);
        activeMask = (__mmask64)(((unsigned long long)activeMask) & ~(1ULL << c));
    }

    // Finishes the batch on the single-network engine: the lanes in keep, in lane order, until the batch is decided.
    // The other running lanes cannot change the outcome and finish with an invalid rating.
    template<unsigned int LANES>
    void finishOnNP(__mmask64& activeMask, unsigned long long keep, const unsigned char (*rows)[LANES], unsigned long long ticks)
    {
        for (unsigned long long dm = (unsigned long long)activeMask & ~keep; dm; dm &= dm - 1)
        {
            dropLane(batchLane((unsigned int)_tzcnt_u64(dm)));
        }
        activeMask = (__mmask64)keep;
        for (unsigned long long km = keep; km; km &= km - 1)
        {
            const unsigned int c = (unsigned int)_tzcnt_u64(km);
            if (((((unsigned long long)activeMask) >> c) & 1ULL) == 0)
            {
                continue;
            }
            const bool bounded = bpEarlyStop && ((bpExploitLanes >> batchLane(c)) & 1ULL) != 0;
            finishLaneNP(c, rows, ticks, bounded ? bpDoomBound : INFINITE_ERROR, activeMask);
            if (bpEarlyStop && batchDecided(activeMask))
            {
                return;
            }
            if (bpAcceptMode && acceptDecided(activeMask))
            {
                return;
            }
        }
        activeMask = 0;
    }

    // Moves the kept lanes (bits of keep, lanes as the state holds them) of the evaluated rows and their bookkeeping
    // to lanes 0.. of bpLanes32, in lane order, and rebuilds the fix-up records for them. The other running lanes
    // cannot change the batch's outcome and finish with an invalid rating.
    void compactLanes(unsigned long long keep, unsigned long long active, bool fromWide)
    {
        LaneRuns& runs = compactRuns;
        runs.build(keep);
        for (unsigned long long dm = active & ~keep; dm; dm &= dm - 1)
        {
            dropLane(batchLane((unsigned int)_tzcnt_u64(dm)));
        }
        // Byte c of from is the lane that moves to lane c, lanes past the kept ones become 0.
        auto& from = compactFrom;
        setMem(from, sizeof(from), 0);
        unsigned int kept = 0;
        for (unsigned long long km = keep; km; km &= km - 1)
        {
            from[kept] = (unsigned char)_tzcnt_u64(km);
            ++kept;
        }
        const unsigned long long keptMask = (kept >= 64) ? ~0ULL : ((1ULL << kept) - 1ULL);
        if (fromWide)
        {
            const __m512i idx = _mm512_loadu_si512((const void*)from);
            for (unsigned int i = 0; i < bpEvalRows; ++i)
            {
                const __m512i v = _mm512_maskz_permutexvar_epi8((__mmask64)keptMask, idx, _mm512_loadu_si512((const void*)bpLanes()[i]));
                _mm256_storeu_si256((__m256i*)(void*)bpLanes32()[i], _mm512_castsi512_si256(v));
            }
        }
        else
        {
            const __m256i idx = _mm256_loadu_si256((const __m256i*)(const void*)from);
            for (unsigned int i = 0; i < bpEvalRows; ++i)
            {
                const __m256i v = _mm256_maskz_permutexvar_epi8((__mmask32)keptMask, idx, _mm256_loadu_si256((const __m256i*)(const void*)bpLanes32()[i]));
                _mm256_storeu_si256((__m256i*)(void*)bpLanes32()[i], v);
            }
        }
        unsigned long long keptBatchLanes = 0;
        unsigned int c = 0;
        for (unsigned long long km = keep; km; km &= km - 1)
        {
            const unsigned int o = (unsigned int)_tzcnt_u64(km);
            const unsigned int b = batchLane(o);
            keptBatchLanes |= 1ULL << b;
            if (o != c)
            {
                laneCount[c] = laneCount[o];
                laneSum[c] = laneSum[o];
                laneBits[c] = laneBits[o];
                laneTgt[c] = laneTgt[o];
                copyMem(ringBits[c], ringBits[o], sizeof(ringBits[0]));
                laneBorn[c] = laneBorn[o];
            }
            laneMap[c] = b;
            ++c;
        }
        slidingLanes = runs.pack(slidingLanes);
        bpExploitKept = runs.pack(laneMapped ? bpExploitKept : bpExploitLanes);
        LaneRuns& batchRuns = compactBatchRuns;
        batchRuns.build(keptBatchLanes);
        buildFixRecords(&batchRuns);
        bpNumKept = c;
        bpLanesHeld = c;
        bpRelevant = laneMaskOf(c);
        laneMapped = true;
    }

    // Lanes whose own tick count reaches maxNumberOfTicks on batch clock tick ticks finish with an invalid rating,
    // bpDeadline moves to the next lane's limit.
    void timeoutDue(__mmask64& activeMask, unsigned long long ticks)
    {
        unsigned long long next = ~0ULL;
        unsigned long long active = (unsigned long long)activeMask;
        for (unsigned long long am = active; am; am &= am - 1)
        {
            const unsigned int c = (unsigned int)_tzcnt_u64(am);
            const unsigned long long due = laneBorn[c] + maxNumberOfTicks;
            if (due <= ticks)
            {
                dropLane(batchLane(c));
                active &= ~(1ULL << c);
            }
            else if (due < next)
            {
                next = due;
            }
        }
        activeMask = (__mmask64)active;
        bpDeadline = next;
    }

    // Fix-ups of the lanes in keep only, moved to lanes 0.. in order, the others are removed, and the touched slots
    // and dirty neurons follow.
    void keepFixups(unsigned long long keep)
    {
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            wireFixupHead[slot] = -1;
            wireIsDirty[slot / numberOfNeighbors] = 0;
        }
        unsigned int count = 0;
        for (unsigned int k = 0; k < numWireFixups; ++k)
        {
            const unsigned long long m = _pext_u64(wireFixups[k].laneMask, keep);
            if (m == 0)
            {
                continue;
            }
            WireFixup& f = wireFixups[count];
            f = wireFixups[k];
            f.laneMask = m;
            f.next = wireFixupHead[f.slot];
            wireFixupHead[f.slot] = (int)count;
            ++count;
        }
        numWireFixups = count;
        unsigned int slots = 0;
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            if (wireFixupHead[slot] >= 0)
            {
                wireTouchedSlots[slots] = slot;
                ++slots;
                wireIsDirty[slot / numberOfNeighbors] = 1;
            }
        }
        numWireTouchedSlots = slots;
    }

    // Adds lanes from nLanes on for the walk's next steps from bpStepCursor, folding neutral steps as
    // collectWiringDeviations does, pendingTouches bounds the fix-ups a lane adds besides its own step's. Returns the
    // lane count.
    unsigned int addRefillLanes(unsigned int nLanes, unsigned int pendingTouches)
    {
        const unsigned int L = bpL;
        while (nLanes < SIMD_LANES && bpStepCursor < numberOfMutations)
        {
            if (numWireFixups + pendingTouches + L > SIMD_MAX_FIXUPS)
            {
                break;
            }
            snapshotPrev();
            for (unsigned int i = 0; i < L; ++i)
            {
                mutateWiring(mutationSeed[bpStepCursor * BPP9000_MAX_CHANGES_PER_STEP + i]);
            }
            localTouchCount = 0;
            diffU32(neighborIndices, prevNeighborIndices, numberOfLinks, [&](unsigned long long flatSlot)
            {
                localTouchIndex[localTouchCount] = (unsigned int)flatSlot;
                ++localTouchCount;
            });
            bool anyInCone = false;
            for (unsigned int i = 0; i < localTouchCount; ++i)
            {
                if (cone[localTouchIndex[i] / (unsigned int)numberOfNeighbors])
                {
                    anyInCone = true;
                    break;
                }
            }
            if (bpCurValid && !anyInCone)
            {
                for (unsigned int i = 0; i < localTouchCount; ++i)
                {
                    undoLog[undoLogLen].index = localTouchIndex[i];
                    undoLog[undoLogLen].oldValue = prevNeighborIndices[localTouchIndex[i]];
                    ++undoLogLen;
                }
                pendingTouches += localTouchCount;
                ++bpStepCursor;
                continue;
            }
            laneUndoMarker[nLanes] = undoLogLen;
            laneStepOf[nLanes] = bpStepCursor;
            const unsigned int j = nLanes;
            diffU32(neighborIndices, batchNeighborIndices, numberOfLinks, [&](unsigned long long flatSlot)
            {
                const unsigned int altOffset = (unsigned int)neighborIndices[flatSlot];
                const bool firstTouch = (wireFixupHead[flatSlot] < 0);
                int k = wireFixupHead[flatSlot];
                int found = -1;
                while (k >= 0)
                {
                    if (wireFixups[k].altOffset == altOffset)
                    {
                        found = k;
                        break;
                    }
                    k = wireFixups[k].next;
                }
                if (found >= 0)
                {
                    wireFixups[found].laneMask |= (1ULL << j);
                }
                else if (numWireFixups < SIMD_MAX_FIXUPS)
                {
                    if (firstTouch)
                    {
                        wireTouchedSlots[numWireTouchedSlots++] = (unsigned int)flatSlot;
                        wireIsDirty[flatSlot / numberOfNeighbors] = 1;
                    }
                    const unsigned int idx = numWireFixups++;
                    wireFixups[idx].altOffset = altOffset;
                    wireFixups[idx].slot = (unsigned int)flatSlot;
                    wireFixups[idx].laneMask = (1ULL << j);
                    wireFixups[idx].next = wireFixupHead[flatSlot];
                    wireFixupHead[flatSlot] = (int)idx;
                }
            });
            pendingTouches = localTouchCount;
            ++nLanes;
            rollbackPrev();
            ++bpStepCursor;
        }
        return nLanes;
    }

    // Refills a 64-lane reject batch on batch clock tick ticks: the lanes in keep (every lane that can change the
    // outcome, none known accepted) move to lanes 0.. in step order with their trits and bookkeeping, the walk's next
    // steps take the lanes after them from UNKNOWN, and the evaluated rows and fix-up records are rebuilt for the new
    // lane set. Returns false, changing nothing, when no step is left.
    bool refillLanes(__mmask64& activeMask, unsigned long long keep, unsigned long long ticks)
    {
        if (bpStepCursor >= numberOfMutations)
        {
            return false;
        }
        unsigned int dirtySlots = 0;
        diffU32(neighborIndices, batchNeighborIndices, numberOfLinks, [&](unsigned long long)
        {
            ++dirtySlots;
        });
        auto& from = refillFrom;
        setMem(from, sizeof(from), 0);
        unsigned int kept = 0;
        for (unsigned long long km = keep; km; km &= km - 1)
        {
            from[kept] = (unsigned char)_tzcnt_u64(km);
            ++kept;
        }
        const __mmask64 keptMask = laneMaskOf(kept);
        const __m512i idx = _mm512_loadu_si512((const void*)from);
        const unsigned int oldEvalRows = bpEvalRows;
        for (unsigned int i = 0; i < oldEvalRows; ++i)
        {
            const __m512i v = _mm512_maskz_permutexvar_epi8(keptMask, idx, _mm512_loadu_si512((const void*)bpLanes()[i]));
            _mm512_storeu_si512((void*)(vsRows + (unsigned long long)i * 64), v);
        }
        for (unsigned int c = 0; c < kept; ++c)
        {
            const unsigned int o = from[c];
            if (o != c)
            {
                laneCount[c] = laneCount[o];
                laneSum[c] = laneSum[o];
                laneBits[c] = laneBits[o];
                laneTgt[c] = laneTgt[o];
                // ringBits holds whole words of the bits graded so far.
                const unsigned long long graded = (laneCount[o] > (int)bpF0) ? (unsigned long long)laneCount[o] - bpF0 : 0;
                copyMem(ringBits[c], ringBits[o], (graded / 64) * sizeof(ringBits[0][0]));
                laneStepOf[c] = laneStepOf[o];
                laneUndoMarker[c] = laneUndoMarker[o];
                laneBorn[c] = laneBorn[o];
            }
        }
        slidingLanes = _pext_u64(slidingLanes, keep);
        keepFixups(keep);
        const unsigned int nLanes = addRefillLanes(kept, dirtySlots);

        for (unsigned int i = 0; i < (unsigned int)populationThreshold; ++i)
        {
            refillOldRow[ordNeuron[i]] = (unsigned short)i;
        }
        buildEvalSet();
        buildOrder(wireEvalSet);
        buildLaneLive();
        buildFixRecords(nullptr);
        const __m512i unknown = _mm512_set1_epi8((char)(TRIT_UNKNOWN * 5));
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned int o = refillOldRow[ordNeuron[i]];
            __m512i v = unknown;
            if (o < oldEvalRows)
            {
                v = _mm512_mask_mov_epi8(unknown, keptMask, _mm512_loadu_si512((const void*)(vsRows + (unsigned long long)o * 64)));
            }
            _mm512_storeu_si512((void*)bpLanes()[i], v);
        }

        unsigned long long exploit = 0;
        unsigned long long next = ~0ULL;
        for (unsigned int c = 0; c < nLanes; ++c)
        {
            if (c >= kept)
            {
                laneCount[c] = 0;
                laneSum[c] = 0;
                laneBits[c] = 0;
                laneTgt[c] = targetPack[0];
                laneBorn[c] = ticks;
            }
            if (laneStepOf[c] >= bpK)
            {
                exploit |= 1ULL << c;
            }
            const unsigned long long due = laneBorn[c] + maxNumberOfTicks;
            next = (due < next) ? due : next;
        }
        bpRetired += bpNumLanes - kept;
        bpNumLanes = nLanes;
        bpLanesHeld = nLanes;
        bpLaneRange = laneMaskOf(nLanes);
        bpExploitLanes = exploit;
        bpFinishedLanes = 0;
        bpAcceptLanes = 0;
        bpRelevant = laneMaskOf(nLanes);
        bpDeadline = next;
        bpCheckEpoch = ticks;
        activeMask = laneMaskOf(nLanes);
        return true;
    }

    // Runs a batch of nLanes lanes, bpWidth wide, from the start state in buffer 0 with frame f0.
    void runBatch(unsigned int nLanes, unsigned long long f0)
    {
        bpF0 = f0;
        laneMapped = false;
        bpRelevant = laneMaskOf(nLanes);
        setMem(laneCount, sizeof(laneCount), 0);
        setMem(laneSum, sizeof(laneSum), 0);
        setMem(laneBits, sizeof(laneBits), 0);
        for (unsigned int l = 0; l < SIMD_LANES; ++l)
        {
            laneTgt[l] = targetPack[0];
        }
        setMem(laneBorn, sizeof(laneBorn), 0);
        bpDeadline = maxNumberOfTicks;
        bpRetired = 0;
        bpCheckEpoch = 0;
        slidingLanes = 0;
        bpFinishedLanes = 0;
        bpAcceptLanes = 0;
        bpLanesHeld = nLanes;
        if (bpWidth == 32)
        {
            runTicks<Lanes32>(laneMaskOf(nLanes), 0, bpLanes32());
        }
        else
        {
            runTicks<Lanes64>(laneMaskOf(nLanes), 0, bpLanes());
        }
    }

    // Ticks the batch from state, which holds the state after tick startTicks, until every lane finishes, times out,
    // or the batch is decided. A 64-lane batch goes on 32 lanes wide once at most 32 lanes can change its outcome,
    // and a batch finishes on the tail engine or the single-network engine once at most npTailLanes lanes can.
    template<typename W>
    void runTicks(__mmask64 active, unsigned long long startTicks, unsigned char (*state)[W::lanes])
    {
        unsigned int io = intIdx[outputNeuron];
        const unsigned long long f0 = bpF0;
        unsigned long long ticks = startTicks;
        bool dirty = true;
        while (active)
        {
            ++ticks;
            if (ticks >= bpDeadline)
            {
                timeoutDue(active, ticks);
                dirty = true;
                if ((unsigned long long)active == 0)
                {
                    break;
                }
            }
            laneTick<W>(state[0]);
            unsigned long long plane0;
            unsigned long long plane1;
            W::planes(state[io], plane0, plane1);
            const bool emitsChanged = processEmits(plane1, plane0, plane1, active, f0);
            if (emitsChanged)
            {
                dirty = true;
            }
            const bool powerOfFour = (ticks & (ticks - 1)) == 0 && (ticks & 0x5555555555555555ULL) != 0;
            const bool checkTick = lanePolicy && bpEarlyStop && ((ticks >= stuckCheckStart && powerOfFour)
                || ticks == bpCheckEpoch + stuckCheckAfterRefill);
            if (checkTick)
            {
                const bool droppedAtCheck = dropStuckLanes<W>(active, state);
                if (droppedAtCheck)
                {
                    dirty = true;
                }
            }
            if (dirty && bpEarlyStop && batchDecided(active))
            {
                break;
            }
            if (bpAcceptMode && (ticks & (handoffPeriod - 1)) == 0 && ticks >= handoffStart)
            {
                acceptHandoff(active, ticks, state);
                dirty = true;
            }
            if (bpAcceptMode && acceptDecided(active))
            {
                break;
            }
            if (!dirty)
            {
                continue;
            }
            dirty = false;
            unsigned long long keep = bpEarlyStop ? bpRelevant : (unsigned long long)active;
            unsigned int kept = bitCount(keep);
            if (lanePolicy && bpEarlyStop && !checkTick && keep != 0 && kept <= npTailLanes)
            {
                const bool dropped = dropStuckLanes<W>(active, state);
                if (dropped)
                {
                    const bool decided = batchDecided(active);
                    if (decided)
                    {
                        break;
                    }
                    keep = bpRelevant;
                    kept = bitCount(keep);
                }
            }
            if (W::wide && bpRefill && !laneMapped && bpAcceptLanes == 0 && keep != 0 && kept <= refillAt)
            {
                const bool refilled = refillLanes(active, keep, ticks);
                if (refilled)
                {
                    // A refill that found room for few new lanes ends the refills of this batch.
                    bpRefill = (bpNumLanes >= kept + refillMin);
                    io = intIdx[outputNeuron];
                    dirty = true;
                    continue;
                }
            }
            if (keep != 0 && kept <= npTailLanes)
            {
                if constexpr (npBytes)
                {
                    runTail(active, keep, state, ticks);
                }
                else
                {
                    finishOnNP(active, keep, state, ticks);
                }
                break;
            }
            if (keep != 0 && (W::wide ? (kept <= 32) : (3 * kept <= 2 * bpLanesHeld)))
            {
                compactLanes(keep, (unsigned long long)active, W::wide);
                runTicks<Lanes32>(laneMaskOf(bpNumKept), ticks, bpLanes32());
                return;
            }
        }
        if (laneMapped)
        {
            unsigned long long sliding = 0;
            for (unsigned long long sm = slidingLanes; sm; sm &= sm - 1)
            {
                sliding |= 1ULL << laneMap[_tzcnt_u64(sm)];
            }
            slidingLanes = sliding;
            laneMapped = false;
        }
    }

    // First lane, in step order, that the walk's accept test takes.
    bool scanForAccept(unsigned int firstLane, unsigned int nLanes, const Rating& cur, unsigned long long K, unsigned int& acceptedLane, Rating& acceptedRating) const
    {
        for (unsigned int j = firstLane; j < nLanes; ++j)
        {
            const Rating r{ laneErr[j], laneShift[j] };
            if (stepAccepts(r, laneStepOf[j], K, cur))
            {
                acceptedLane = j;
                acceptedRating = r;
                return true;
            }
        }
        return false;
    }

    // Accept-speculation batch of bpWidth lanes from step s: lane j carries steps s..s+j, all applied. The lanes
    // are resolved in step order against the rating of the lane before, the first rejected lane or the first
    // accepted lane that moves the frame ends the batch. Returns the next step and counts the accepted lanes.
    unsigned long long acceptBatch(unsigned long long s, unsigned int L, unsigned long long K, Rating& cur, Rating& best,
        unsigned int& acceptedLanes)
    {
        buildSimdWireBase();
        unsigned long long stepCursor = s;
        const unsigned int nLanes = collectWiringDeviations(stepCursor, L, true, 0, true);
        const unsigned long long f0 = shift;
        bpEarlyStop = false;
        bpAcceptMode = true;
        bpBasePending = false;
        bpRefill = false;
        bpNumLanes = nLanes;
        bpScannedLanes = 0;
        bpCur = cur;
        bpK = K;
        bpDoomBound = INFINITE_ERROR;
        bpLaneRange = laneMaskOf(nLanes);
        bpExploitLanes = 0;
        runBatch(nLanes, f0);

        Rating walkCur = cur;
        unsigned int applied = 0;
        int bestNet = -1;
        unsigned long long next = s;
        for (unsigned int j = 0; j < nLanes; ++j)
        {
            const Rating r{ laneErr[j], laneShift[j] };
            const unsigned long long step = laneStepOf[j];
            if (((bpFinishedLanes >> j) & 1ULL) == 0)
            {
                break;
            }
            const bool ok = stepAccepts(r, step, K, walkCur);
            if (ok)
            {
                walkCur = r;
                applied = j + 1;
            }
            if (step >= K && walkCur.isValid() && walkCur.isNotWorseThan(best))
            {
                best = walkCur;
                bestNet = (int)applied;
            }
            next = step + 1;
            if (!ok || r.shift != f0)
            {
                break;
            }
        }

        if (bestNet == 0)
        {
            snapshotBest();
        }
        for (unsigned int j = 0; j < applied; ++j)
        {
            for (unsigned int i = 0; i < L; ++i)
            {
                mutateWiring(mutationSeed[laneStepOf[j] * BPP9000_MAX_CHANGES_PER_STEP + i]);
            }
            if (bestNet == (int)(j + 1))
            {
                snapshotBest();
            }
        }
        cur = walkCur;
        shift = cur.shift;
        acceptedLanes = applied;
        return next;
    }

    // Walk driver. Lane 0 of the first batch rates the unmutated network, best is recorded on every exploit
    // step that ties or beats it, folded neutral steps included. After speculationBatchCap batches the rest
    // of the walk goes one step at a time.
    Rating computeScoreFromCurrentSimd(unsigned int L, unsigned long long K)
    {
        buildBpTab();
        if (lanePolicy)
        {
            buildVsTab();
        }
        setMem(targetPack, sizeof(targetPack), 0);
        for (unsigned long long t = 0; t < sequenceLength; ++t)
        {
            targetPack[t >> 4] |= (unsigned int)targetOutputs[t] << (2 * (t & 15));
        }
        const unsigned long long entryShift = shift;
        snapshotBest();
        Rating cur = Rating::worst();
        Rating best = Rating::worst();
        bool baseInBatch = true;

        unsigned long long s = 0;
        unsigned long long batchesUsed = 0;
        bool wireTablesNeedRebuild = true;
        unsigned int nextWidth = 32;
        // A batch whose first lane is accepted switches to single steps. A run of accepted steps in a row (eight the
        // first time in a walk, two after that) switches to accept-speculation batches, which go back to single
        // steps after a batch that accepts no step. A rejected single step switches back to batches.
        bool stepMode = false;
        bool acceptMode = false;
        bool acceptSeen = false;
        unsigned int acceptWidth = 32;
        constexpr unsigned int firstAcceptRun = 8;
        constexpr unsigned int acceptRun = 2;

        while (s < numberOfMutations)
        {
            if (stepMode)
            {
                unsigned int acceptedSteps = 0;
                const unsigned int run = acceptSeen ? acceptRun : firstAcceptRun;
                s = rollSteps(s, L, K, cur, best, true, run, acceptedSteps);
                stepMode = false;
                acceptMode = (acceptedSteps == run);
                acceptSeen = acceptSeen || acceptMode;
                wireTablesNeedRebuild = true;
                continue;
            }
            if (acceptMode)
            {
                unsigned int acceptedLanes = 0;
                bpWidth = acceptWidth;
                s = acceptBatch(s, L, K, cur, best, acceptedLanes);
                acceptWidth = (acceptedLanes >= 32) ? 64u : 32u;
                wireTablesNeedRebuild = true;
                acceptMode = (acceptedLanes > 0);
                stepMode = !acceptMode;
                continue;
            }
            // Against an invalid cur every explore step is rejected and changes nothing.
            if (!baseInBatch && !cur.isValid() && s < K)
            {
                s = K;
                continue;
            }
            ++batchesUsed;
            if (batchesUsed > speculationBatchCap)
            {
                if (baseInBatch)
                {
                    cur = advanceShift();
                    best = cur;
                    parentRating = cur;
                }
                return rollingStepsFrom(s, L, K, cur, best);
            }

            if (wireTablesNeedRebuild)
            {
                buildSimdWireBase();
                wireTablesNeedRebuild = false;
            }

            const unsigned int firstLane = baseInBatch ? 1u : 0u;
            const bool curValid = baseInBatch || cur.isValid();
            const bool tieAtEntry = baseInBatch || (cur.isValid() && cur.isNotWorseThan(best));
            const unsigned long long batchStart = s;
            const unsigned long long exploitStart = (batchStart > K) ? batchStart : K;

            unsigned long long stepCursor = s;
            bpWidth = nextWidth;
            const unsigned int nLanes = collectWiringDeviations(stepCursor, L, curValid, firstLane, false);
            if (nLanes == 0)
            {
                if (tieAtEntry && stepCursor > exploitStart)
                {
                    best = cur;
                    snapshotBest();
                }
                s = stepCursor;
                continue;
            }

            bpEarlyStop = !baseInBatch;
            bpBasePending = baseInBatch;
            bpRefill = lanePolicy && !baseInBatch;
            bpL = L;
            bpCurValid = curValid;
            bpStepCursor = stepCursor;
            bpNumLanes = nLanes;
            const unsigned long long firstStep = laneStepOf[firstLane];
            bpAcceptMode = false;
            bpCur = cur;
            bpK = K;
            bpDoomBound = (cur.error > advanceThreshold) ? cur.error : advanceThreshold;
            bpLaneRange = laneMaskOf(nLanes) & ~((1ULL << firstLane) - 1ULL);
            bpExploitLanes = 0;
            for (unsigned int j = firstLane; j < nLanes; ++j)
            {
                if (laneStepOf[j] >= K)
                {
                    bpExploitLanes |= 1ULL << j;
                }
            }
            runBatch(nLanes, shift);
            stepCursor = bpStepCursor;
            const unsigned int batchLanes = bpNumLanes;

            if (baseInBatch)
            {
                baseInBatch = false;
                const Rating base{ laneErr[0], laneShift[0] };
                if (!base.isValid() || base.shift != entryShift)
                {
                    undoWiringNeutralsBack(0);
                    shift = entryShift;
                    // A timeout before the first frame completed rates the entry frame.
                    if (!base.isValid() && (slidingLanes & 1ULL) == 0)
                    {
                        cur = Rating{ INFINITE_ERROR, (unsigned int)entryShift };
                    }
                    else
                    {
                        cur = advanceShift();
                    }
                    best = cur;
                    parentRating = cur;
                    continue;
                }
                cur = base;
                best = cur;
                parentRating = cur;
            }

            unsigned int acceptedLane = 0;
            Rating acceptedRating = Rating::worst();
            if (scanForAccept(firstLane, batchLanes, cur, K, acceptedLane, acceptedRating))
            {
                undoWiringNeutralsBack(laneUndoMarker[acceptedLane]);

                const unsigned long long winStep = laneStepOf[acceptedLane];
                nextWidth = (bpRetired == 0 && acceptedLane - firstLane < 32) ? 32u : 64u;
                stepMode = (winStep == firstStep);

                if (tieAtEntry && winStep > exploitStart)
                {
                    best = cur;
                    snapshotBest();
                }

                for (unsigned int i = 0; i < L; ++i)
                {
                    mutateWiring(mutationSeed[winStep * BPP9000_MAX_CHANGES_PER_STEP + i]);
                }
                cur = acceptedRating;
                shift = cur.shift;

                if (winStep >= K && cur.isValid() && cur.isNotWorseThan(best))
                {
                    best = cur;
                    snapshotBest();
                }

                wireTablesNeedRebuild = true;
                s = winStep + 1;
            }
            else
            {
                nextWidth = 64;

                if (tieAtEntry && stepCursor > exploitStart)
                {
                    best = cur;
                    snapshotBest();
                }
                s = stepCursor;
            }
        }

        if (baseInBatch)
        {
            cur = advanceShift();
            best = cur;
            parentRating = cur;
        }
        shift = best.shift;
        return best;
    }

    // A canonical L takes the mutation-parallel walk, anything else the single-network one.
    Rating computeScoreFromCurrent(unsigned int L, unsigned long long K)
    {
        if (L >= 1 && L <= BPP9000_MAX_CHANGES_PER_STEP)
        {
            return computeScoreFromCurrentSimd(L, K);
        }
        Rating cur = advanceShift();
        Rating best = cur;
        parentRating = cur;
        snapshotBest();
        return rollingStepsFrom(0, L, K, cur, best);
    }
#else
    // Without AVX-512: one step at a time, score() replays from tick 0 for every frame, like the reference.

    // Emits shift + windowWidth outputs and grades [shift, shift + windowWidth). Times out at maxNumberOfTicks.
    unsigned int score()
    {
        return scoreBounded(INFINITE_ERROR);
    }

    // score() that stops with INFINITE_ERROR once the wrong count passes doomBound.
    unsigned int scoreBounded(unsigned int doomBound)
    {
        startTicks();

        unsigned int failures = 0;
        unsigned long long counter = 0;
        unsigned long long ticks = 0;
        while (counter < shift + windowWidth)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                return INFINITE_ERROR;
            }

            tick();

            if (tritOf(outputNeuron) != TRIT_UNKNOWN)
            {
                if (counter >= shift && tritOf(outputNeuron) != targetOutputs[counter])
                {
                    failures++;
                    if (failures > doomBound)
                    {
                        return INFINITE_ERROR;
                    }
                }
                counter++;
            }
        }
        return failures;
    }

    // Slides the frame while it is mastered, one score() per frame, stops at shiftLimit.
    // A first frame whose wrong count passes doomBound ends with an invalid rating.
    Rating advanceShift(unsigned int doomBound = INFINITE_ERROR)
    {
        unsigned int bound = doomBound;
        for (;;)
        {
            const unsigned int frameError = scoreBounded(bound);
            bound = INFINITE_ERROR;
            if (frameError > advanceThreshold)
            {
                return Rating{ frameError, (unsigned int)shift };
            }
            // Stop at the limit.
            if (shift >= shiftLimit)
            {
                return Rating{ frameError, (unsigned int)shift };
            }
            shift++;
        }
    }

    Rating computeScoreFromCurrent(unsigned int L, unsigned long long K)
    {
        Rating cur = advanceShift();
        Rating best = cur;
        parentRating = cur;
        snapshotBest();
        return rollingStepsFrom(0, L, K, cur, best);
    }
#endif

    // Scratch of the seed derivations and the task loader.
    unsigned char rootSeedHash[32];
    unsigned char searchSeedHash[32];
    unsigned char searchSeedInput[96];
    unsigned char taskOutTrit[numberOfOutputNeurons];

    // Output trit of emits [first, first + count) of a network, replayed from tick 0.
    // An emit the network does not reach within maxNumberOfTicks stays TRIT_UNKNOWN, and so does every emit of a
    // network that validateTopology rejects.
    void collectOutputs(const ANN& ann, unsigned long long first, unsigned long long count, unsigned char* outputs)
    {
        setMem(outputs, count, TRIT_UNKNOWN);
        expand(ann);
        if (!validateTopology())
        {
            return;
        }
        startTicks();

        unsigned long long counter = 0;
        unsigned long long ticks = 0;
        while (counter < first + count)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                return;
            }

            tick();

            if (tritOf(outputNeuron) != TRIT_UNKNOWN)
            {
                if (counter >= first)
                {
                    outputs[counter - first] = (unsigned char)tritOf(outputNeuron);
                }
                counter++;
            }
        }
    }

    // Standalone: root from the pubkey, walk with K = 0. A non-canonical nonce rates worst.
    Rating computeScore(
        const unsigned char* publicKey,
        const unsigned char* nonce,
        const unsigned char* pRandom2Pool)
    {
        if (!isCanonicalStandaloneNonce(nonce))
        {
            parentRating = Rating::worst();
            return Rating::worst();
        }
        const unsigned int L = changesPerStep(nonce);

        deriveRootMaterial(publicKey, pRandom2Pool);
        deriveMutationSeeds(publicKey, nonce, nullptr, pRandom2Pool);
        applyRootMaterial();

        shift = 0;
        shiftLimit = shiftCap;
        return computeScoreFromCurrent(L, 0);
    }

    void deriveRootANN(const unsigned char* rootSeed, const unsigned char* pRandom2Pool, ANN& out)
    {
        deriveRootMaterial(rootSeed, pRandom2Pool);
        applyRootMaterial();
        compact(out);
    }

    // Ant colony: walk the child from its parent's network and shift, with the child's own seeds.
    // The frame slides no further than limit, the last frame whose targets are loaded.
    Rating computeScoreFromParent(
        const ANN& parentANN,
        unsigned long long parentShift,
        const unsigned char* publicKey,
        const unsigned char* nonce,
        const unsigned char* anchorTickDigest,
        const unsigned char* pRandom2Pool,
        unsigned long long limit = shiftCap)
    {
        parentRating = Rating::worst();
        if (!isCanonicalAntNonce(nonce) || limit > shiftCap || parentShift > limit)
        {
            return Rating::worst();
        }
        shiftLimit = limit;

        expand(parentANN);
        if (!validateTopology())
        {
            return Rating::worst();
        }
        deriveMutationSeeds(publicKey, nonce, anchorTickDigest, pRandom2Pool);

        const unsigned int L = changesPerStep(nonce);
        const unsigned long long K = nonce[2];

        shift = parentShift;
        return computeScoreFromCurrent(L, K);
    }

    int getLastOutput(unsigned char* requestedOutput, int requestedSizeInBytes)
    {
        return 0;
    }
};

}
