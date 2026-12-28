#pragma once

// bpp9000 scorer: every build returns the same Rating and best ANN bytes as test/score_bpp9000_reference.h

#include "score_common.h"
#include "rating.h"
#include "task_file.h"
#include "trit_pack.h"

#ifndef __AVX512F__
#error "The bpp9000 score engine requires AVX-512 (F, BW, DQ, VL and VBMI)."
#endif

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
        unsigned long long wire[numberOfLinks];
    };
    static_assert(sizeof(RootMaterial)
            == numberOfLinks * sizeof(unsigned long long),
        "RootMaterial must be padding-free");
    static_assert(sizeof(RootMaterial) % 64 == 0, "root-material draw must be 64-byte aligned for random2");
    static constexpr unsigned long long mutationSeedCount = numberOfMutations * BPP9000_MAX_CHANGES_PER_STEP;
    static constexpr unsigned long long mutationSeedPaddedCount =
        ((mutationSeedCount * sizeof(unsigned long long) + 63) / 64) * 64 / sizeof(unsigned long long);

    // Every neuron starts at UNKNOWN and computes the same function, so a network is its wiring.
    struct ANN
    {
        unsigned short neighbor[numberOfLinks];
    };
    static_assert(sizeof(ANN) == numberOfLinks * sizeof(unsigned short),
        "ANN must be padding-free");

    // Stored wiring indices use only the bits the population needs.
    static constexpr unsigned int neighborIndexBits = bitsToIndex(populationThreshold);

    using StoredNeighbors = PackedIndices<numberOfLinks, neighborIndexBits>;

    static constexpr unsigned long long storedAnnDataBytes = sizeof(StoredNeighbors);
    // Pads StoredAnn to a multiple of 8 bytes (at least 1) so a struct holding it has no implicit gap.
    static constexpr unsigned long long storedAnnPadBytes = 8 - (storedAnnDataBytes % 8);

    // In-store form: byte arrays only, so alignment 1 and padding-free.
    struct StoredAnn
    {
        StoredNeighbors neighbor;
        unsigned char padding[storedAnnPadBytes];
    };
    static_assert(sizeof(StoredAnn) == storedAnnDataBytes + storedAnnPadBytes,
        "StoredAnn must be padding-free");
    static_assert(sizeof(StoredAnn) % 8 == 0,
        "StoredAnn must be eight-byte sized so the structs holding it have no implicit gap");

    static void store(const ANN& a, StoredAnn& out)
    {
        out.neighbor.pack(a.neighbor);
        for (unsigned long long i = 0; i < storedAnnPadBytes; ++i)
        {
            out.padding[i] = 0;
        }
    }

    static void load(const StoredAnn& s, ANN& out)
    {
        s.neighbor.unpack(out.neighbor);
    }

    unsigned char targetOutputs[sequenceLength];

    unsigned int neighborIndices[numberOfLinks];
    // Every neuron's LUT, the same function for all neurons, set by setNeuronLuts() when a network is loaded.
    unsigned char curLut[maxNumberOfNeurons * lutSize];

    unsigned int prevNeighborIndices[numberOfLinks];
    unsigned int bestNeighborIndices[numberOfLinks];

    unsigned long long shift = 0;
    // Last frame the walk in progress may reach, at most shiftCap. Set by the entry points.
    unsigned long long shiftLimit = shiftCap;
    // Rating of the network the walk starts from (the parent, the root for a standalone walk) on the
    // walk's own frames, before any mutation.
    Rating parentRating = { Rating::INVALID_ERROR, 0 };

    RootMaterial rootMaterial;
    unsigned long long mutationSeed[mutationSeedPaddedCount];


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

    // Rejects out-of-range wiring: the tick indexes neurons with it.
    bool validateTopology()
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            if (neighborIndices[i] >= populationThreshold)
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

    // Entry a + 3 * b of every neuron's LUT, a the trit of source 0 and b of source 1.
    void setNeuronLuts()
    {
        for (unsigned long long n = 0; n < maxNumberOfNeurons; ++n)
        {
            for (unsigned int b = 0; b < 3; ++b)
            {
                for (unsigned int a = 0; a < 3; ++a)
                {
                    curLut[n * lutSize + a + 3 * b] = (unsigned char)((0b000100100000100100100100U >> ((a << 1U) | (b << 3U))) & 3U); // Same as "(a + b) % 3"
                }
            }
        }
    }

    void applyRootMaterial()
    {
        setNeuronLuts();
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
    }

    void expand(const ANN& src)
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            neighborIndices[i] = src.neighbor[i];
        }
        setNeuronLuts();
    }

    void getBestANN(ANN& out) const
    {
        for (unsigned long long i = 0; i < numberOfLinks; ++i)
        {
            out.neighbor[i] = (unsigned short)bestNeighborIndices[i];
        }
    }

    void snapshotPrev()
    {
        copyMem(prevNeighborIndices, neighborIndices, sizeof(prevNeighborIndices));
    }

    void rollbackPrev()
    {
        copyMem(neighborIndices, prevNeighborIndices, sizeof(neighborIndices));
    }

    void snapshotBest()
    {
        copyMem(bestNeighborIndices, neighborIndices, sizeof(bestNeighborIndices));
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

    // bpLanes[row][l] is lane l's trit of the row's neuron in a 64-lane batch, bpLanes32 the same in a 32-lane batch.
    // Rows in ordNeuron order: the evaluated neurons in neuron order, then the others. A tick computes the evaluated
    // rows in order, each overwriting its trits, so a row reads this tick's trits of the rows before it and the
    // previous tick's trits of the others.
    // Both arrays sit at a 64-byte aligned address inside their raw storage (the engine itself is only 8-byte aligned),
    // so no row load crosses a cache line.
    unsigned char bpLanesRaw[maxNumberOfNeurons * 64 + 64];
    unsigned char bpLanes32Raw[maxNumberOfNeurons * 32 + 64];

    // Byte codes of trits 0, 1, 2: the GFNI product of the codes of a and b is the code of (a + b) % 3.
    static constexpr unsigned char laneCode0 = 0x01;
    static constexpr unsigned char laneCode1 = 0xBC;
    static constexpr unsigned char laneCode2 = 0xBD;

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
    // Evaluated row: byte offsets of its base source rows, then the ends of its fix-up lists as byte offsets into
    // bpFixWords: lanes 0-31 slot 0, lanes 0-31 slot 1, lanes 32-63 slot 0, lanes 32-63 slot 1.
    struct BpRowRec
    {
        unsigned int offA;
        unsigned int offB;
        unsigned short end[4];
    };
    static_assert(sizeof(BpRowRec) == 16, "four records per cache line");
    static_assert(2 * SIMD_MAX_FIXUPS * sizeof(BpFixWord) <= 65535, "fix-up list ends fit 16 bits");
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

    // Batch width: 64 or 32 lanes.
    unsigned int bpWidth;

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

    static_assert(shiftCap + windowWidth < 0x7FFFFFFFULL, "emit indices and shifts fit 32 bits");
    unsigned int bpNumFix;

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
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            const unsigned int* w = &simdWire[n * numberOfNeighbors];
            bpRec[i] = intIdx[w[0]] | (intIdx[w[1]] << 16);
        }
    }

    // laneLive from the batch's base wiring and fix-ups. coneStack is a ring of the neurons still waiting.
    void buildLaneLive()
    {
        setMem(laneLive, sizeof(laneLive), 0);
        setMem(evalMark, sizeof(evalMark), 0);
        laneLive[outputNeuron] = ~0ULL;
        coneStack[0] = outputNeuron;
        evalMark[outputNeuron] = 1;
        unsigned int head = 0;
        unsigned int tail = 1;
        unsigned int waiting = 1;
        while (waiting > 0)
        {
            const unsigned int n = coneStack[head];
            head = (head + 1 == (unsigned int)populationThreshold) ? 0 : head + 1;
            --waiting;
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
                            coneStack[tail] = alt;
                            tail = (tail + 1 == (unsigned int)populationThreshold) ? 0 : tail + 1;
                            ++waiting;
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
                        coneStack[tail] = src;
                        tail = (tail + 1 == (unsigned int)populationThreshold) ? 0 : tail + 1;
                        ++waiting;
                    }
                }
            }
        }
    }

    // Row records of the batch. A fix-up keeps only the lanes live at its neuron, it never reaches the others' output.
    void buildFixRecords()
    {
        const unsigned int stride = (bpWidth == 32) ? 32u : 64u;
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
                            const unsigned long long m = ((wireFixups[fk].laneMask & laneLive[n]) >> (32 * h)) & 0xFFFFFFFFULL;
                            if (m != 0)
                            {
                                const unsigned long long off = intIdx[wireFixups[fk].altOffset] * stride + 32 * h;
                                bpFixWords[pos].word = m | (off << 32);
                                ++pos;
                            }
                        }
                    }
                    rec.end[2 * h + r] = (unsigned short)(pos * sizeof(BpFixWord));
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
            setMem(bpLanes32(), (unsigned long long)bpEvalRows * 32, laneCode2);
            return;
        }
        setMem(bpLanes(), (unsigned long long)bpEvalRows * 64, laneCode2);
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
        buildFixRecords();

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

    // The walk's accept test: an explore step (before K) takes an error worse or equal to cur's, an exploit step a
    // rating not worse than cur.
    static bool stepAccepts(const Rating& r, unsigned long long step, unsigned long long K, const Rating& cur)
    {
        return r.isValid() && ((step < K) ? r.errorWorseOrEqual(cur) : r.isNotWorseThan(cur));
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

        // The lanes of the record at fix + w read the row it names, w moves past the record.
        static __m256i merge(__m256i v, const unsigned char* base, const unsigned char* fix, unsigned long long& w)
        {
            const unsigned long long x = ((const BpFixWord*)(const void*)(fix + w))->word;
            const __m256i r = _mm256_mask_loadu_epi8(v, (__mmask32)(unsigned int)x, (const void*)(base + (x >> 32)));
            w += sizeof(BpFixWord);
            return r;
        }

        // (a + b) % 3 by lane.
        static __m256i look(__m256i a, __m256i b)
        {
            return _mm256_gf2p8mul_epi8(a, b);
        }

        static void store(unsigned char* p, __m256i v)
        {
            _mm256_storeu_si256((__m256i*)(void*)p, v);
        }

        // Bit l of plane0 / plane1 is bit 0 / bit 1 of lane l's trit.
        static void planes(const unsigned char* row, unsigned long long& plane0, unsigned long long& plane1)
        {
            const __m256i v = load(row);
            plane0 = (unsigned long long)(unsigned int)_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8((char)laneCode1));
            plane1 = (unsigned long long)(unsigned int)_mm256_cmpeq_epi8_mask(v, _mm256_set1_epi8((char)laneCode2));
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

    // One row of a tick, written to out. Its fix-ups start at byte offset w of fix, w moves past them.
    template<typename W>
    static void laneRow(unsigned char* base, const BpRowRec* rec, unsigned char* out, const unsigned char* fix, unsigned long long& w)
    {
        const unsigned char* srcA = base + rec->offA;
        const unsigned char* srcB = base + rec->offB;
        // The row's 32-lane halves in order: half h has the fix-up lists end[2h] (source A) and end[2h + 1] (source B).
        // The last end is read once: the stores to out may alias the record.
        const unsigned long long last = rec->end[W::lanes / 16 - 1];
        if (w == last)
        {
            for (unsigned int h = 0; h < W::lanes; h += 32)
            {
                Lanes32::store(out + h, Lanes32::look(Lanes32::load(srcA + h), Lanes32::load(srcB + h)));
            }
            return;
        }
        for (unsigned int h = 0; h < W::lanes; h += 32)
        {
            __m256i a = Lanes32::load(srcA + h);
            while (w < rec->end[h / 16])
            {
                a = Lanes32::merge(a, base, fix, w);
            }
            __m256i b = Lanes32::load(srcB + h);
            const unsigned long long endB = (h + 32 == W::lanes) ? last : rec->end[h / 16 + 1];
            while (w < endB)
            {
                b = Lanes32::merge(b, base, fix, w);
            }
            Lanes32::store(out + h, Lanes32::look(a, b));
        }
    }

    // One tick of the batch on the lane state at base: the evaluated rows in order, two per step.
    template<typename W>
    void laneTick(unsigned char* base) const
    {
        const BpRowRec* rec = bpRowRec();
        const BpRowRec* const end = rec + bpEvalRows;
        const unsigned char* const fix = (const unsigned char*)(const void*)bpFixWords;
        unsigned long long w = 0;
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

    // Rating by linear recurrence: a network is linear over GF(3), so its output trits S follow a recurrence Q of
    // length L, at most the size of the output's cone. The first ticks give the shortest Q, then S = N / Q:
    //   N = Q S mod x^L, U = 1 / Q = Q(x)^2 U(x^3), A = N Q^2, S = A(x) U(x^3)
    // S interleaves the bits of W_r = A_r U, A_r being the terms of A with exponent r mod 3.
    // Trit planes: bit k of plane 0 is set when term k is 1, of plane 1 when it is 2. Swapping the planes negates.
    static constexpr unsigned long long lrsTicks = maxNumberOfTicks - 1;   // ticks 1..lrsTicks may run
    static constexpr unsigned long long lrsWords = ((lrsTicks + 511) / 512) * 8 + 8;
    static constexpr unsigned long long lrsPrefixMax = 2 * populationThreshold;
    static constexpr unsigned long long lrsGuard = ((lrsPrefixMax / 64 + 2 + 7) / 8) * 8 + 8;
    static constexpr unsigned long long lrsCoefWords = populationThreshold / 64 + 1;
    static constexpr unsigned long long lrsYMax = (((lrsTicks + 2) / 3 + 511) / 512) * 8 + 40;   // words U and W_r may reach
    static constexpr unsigned long long lrsThirdWords = ((lrsYMax / 3 + 1 + 7) / 8) * 8 + 8;
    static constexpr unsigned long long lrsFirstBits = 16384;
    static constexpr unsigned long long lrsCopyWords = lrsGuard + lrsYMax + 8;
    static constexpr unsigned long long lrsPolyWords = lrsGuard + ((3 * populationThreshold + 511) / 512) * 8 + 16;
    static constexpr unsigned long long lrsPrefixWords = ((lrsPrefixMax + 511) / 512) * 8;
    static constexpr unsigned long long lrsSmallWords = lrsGuard + lrsPrefixWords + ((2 * lrsCoefWords + 7) / 8) * 8 + 16;
    static constexpr unsigned long long lrsSquareTaps = (2 * populationThreshold) / 3 + 2;
    static_assert(lrsPrefixMax % 64 == 0, "the simulated ticks fill whole words");
    static_assert(lrsWords * 64 >= lrsTicks + 512, "the sequence words cover every tick");

    struct LrsTap
    {
        unsigned short e;     // exponent
        unsigned short neg;   // 0: +x^e, 1: -x^e
    };

    unsigned long long lrsU[2][8][lrsCopyWords];   // [plane][bits shifted up][word]
    unsigned long long lrsQ[2][8][lrsSmallWords];
    unsigned long long lrsP[2][8][lrsSmallWords];   // simulated prefix of S
    unsigned long long lrsS[2][3 * lrsYMax + 8];
    unsigned long long lrsQ2[2][8][lrsPolyWords];   // Q^2
    unsigned long long lrsA[2][lrsPolyWords];
    unsigned long long lrsW[3][2][32];   // one step, up to four chunks
    unsigned long long lrsV[3][2][lrsThirdWords + 8];
    unsigned long long lrsE[lrsWords + 8];   // emitted trits, bit set for 1
    unsigned long long lrsTgt[sequenceLength / 64 + 2];
    unsigned long long lrsTgtBad[sequenceLength / 64 + 2];
    unsigned long long lrsC[2][lrsCoefWords];
    unsigned long long lrsB[2][lrsCoefWords];
    unsigned long long lrsR[2][lrsCoefWords];
    unsigned long long lrsProd[2][lrsPrefixWords + 8];
    LrsTap lrsTapQ[populationThreshold + 2];
    LrsTap lrsTapQ2[3][lrsSquareTaps];
    LrsTap lrsTapN[populationThreshold + 2];
    LrsTap lrsTapA[3][populationThreshold + 2];
    unsigned int lrsTapACount[3];
    unsigned int lrsTapQCount;
    unsigned int lrsTapQ2Count[3];
    unsigned int lrsTapNCount;
    unsigned int lrsL;
    unsigned long long lrsULen;   // valid bits of U
    unsigned long long lrsUCopied;   // valid words of its shifted copies
    unsigned long long lrsYWords;   // computed words of each W_r
    unsigned long long lrsSDone;   // words of S scanned for emits
    unsigned long long lrsEmits;
    unsigned long long lrsLastTicks;   // ticks the previous rating used
    unsigned long long bpOutPlane[2][lrsPrefixMax];   // per tick: lanes whose output trit is 1 / 2
    unsigned short laneCone[SIMD_LANES];   // cone size of each lane
    unsigned int bpSimTicks;
    unsigned int bpMostCone;   // largest laneCone
    unsigned int bpRateLanes;
    unsigned short laneTerms[SIMD_LANES];   // terms used for each lane's recurrence
    unsigned long long lrsGroupRaw[6 * lrsCoefWords * 8 + 8];   // see lrsGroupRow
    unsigned long long lrsGL[8];
    unsigned int lrsGroup;   // group in lrsGroupRaw, ~0 for none

    static inline void lrsAdd(unsigned long long& lo, unsigned long long& hi, unsigned long long bLo, unsigned long long bHi)
    {
        const unsigned long long t = (lo | bHi) ^ (hi | bLo);
        const unsigned long long nLo = (hi | bHi) ^ t;
        const unsigned long long nHi = (lo | bLo) ^ t;
        lo = nLo;
        hi = nHi;
    }

    static inline void lrsAddV(__m512i& lo, __m512i& hi, __m512i bLo, __m512i bHi)
    {
        const __m512i t = _mm512_xor_si512(_mm512_or_si512(lo, bHi), _mm512_or_si512(hi, bLo));
        const __m512i nLo = _mm512_xor_si512(_mm512_or_si512(hi, bHi), t);
        const __m512i nHi = _mm512_xor_si512(_mm512_or_si512(lo, bLo), t);
        lo = nLo;
        hi = nHi;
    }

    // Copy b is copy 0 shifted up by b bits, made for the words from (rounded down to 8) to upTo.
    static void lrsMakeCopies(unsigned long long* base, unsigned long long stride, unsigned long long from, unsigned long long upTo)
    {
        for (unsigned long long w = from & ~7ULL; w < upTo; w += 8)
        {
            for (unsigned int p = 0; p < 2; ++p)
            {
                unsigned long long* u = base + (p * 8) * stride + lrsGuard + w;
                const __m512i a = _mm512_loadu_si512((const void*)u);
                const __m512i a1 = _mm512_loadu_si512((const void*)(u - 1));
                for (unsigned int b = 1; b < 8; ++b)
                {
                    const __m512i up = _mm512_sll_epi64(a, _mm_cvtsi32_si128((int)b));
                    const __m512i carry = _mm512_srl_epi64(a1, _mm_cvtsi32_si128((int)(64 - b)));
                    _mm512_storeu_si512((void*)(u + b * stride), _mm512_or_si512(up, carry));
                }
            }
        }
    }

    // The planes of +-x^e * source, swapped to negate.
    static inline void lrsTapPlanes(const unsigned long long* base, unsigned long long stride, const LrsTap& tap,
        long long byteBase, const char*& pLo, const char*& pHi)
    {
        const unsigned int e = tap.e;
        const unsigned int b = e & 7;
        const long long off = byteBase - (long long)(e >> 3);
        pLo = (const char*)(const void*)(base + (tap.neg * 8 + b) * stride) + off;
        pHi = (const char*)(const void*)(base + ((tap.neg ^ 1) * 8 + b) * stride) + off;
    }

    // Words [wi, wi + 8) of the sum of +-x^e * source over the taps, sorted by e. Taps from srcBits on only add terms
    // past the valid ones.
    static void lrsAccum1(const unsigned long long* base, unsigned long long stride, unsigned long long wi, const LrsTap* taps,
        unsigned int count, unsigned long long srcBits, unsigned long long* outLo, unsigned long long* outHi)
    {
        __m512i aLo = _mm512_setzero_si512();
        __m512i aHi = _mm512_setzero_si512();
        const long long byteBase = (long long)(lrsGuard + wi) * 8;
        for (unsigned int i = 0; i < count; ++i)
        {
            if (taps[i].e >= srcBits)
            {
                break;
            }
            const char* pLo;
            const char* pHi;
            lrsTapPlanes(base, stride, taps[i], byteBase, pLo, pHi);
            lrsAddV(aLo, aHi, _mm512_loadu_si512((const void*)pLo), _mm512_loadu_si512((const void*)pHi));
        }
        _mm512_storeu_si512((void*)outLo, aLo);
        _mm512_storeu_si512((void*)outHi, aHi);
    }

    // The same for words [wi, wi + 32).
    static void lrsAccum4(const unsigned long long* base, unsigned long long stride, unsigned long long wi, const LrsTap* taps,
        unsigned int count, unsigned long long srcBits, unsigned long long* outLo, unsigned long long* outHi)
    {
        __m512i lo0 = _mm512_setzero_si512();
        __m512i hi0 = _mm512_setzero_si512();
        __m512i lo1 = _mm512_setzero_si512();
        __m512i hi1 = _mm512_setzero_si512();
        __m512i lo2 = _mm512_setzero_si512();
        __m512i hi2 = _mm512_setzero_si512();
        __m512i lo3 = _mm512_setzero_si512();
        __m512i hi3 = _mm512_setzero_si512();
        const long long byteBase = (long long)(lrsGuard + wi) * 8;
        for (unsigned int i = 0; i < count; ++i)
        {
            if (taps[i].e >= srcBits)
            {
                break;
            }
            const char* pLo;
            const char* pHi;
            lrsTapPlanes(base, stride, taps[i], byteBase, pLo, pHi);
            lrsAddV(lo0, hi0, _mm512_loadu_si512((const void*)pLo), _mm512_loadu_si512((const void*)pHi));
            lrsAddV(lo1, hi1, _mm512_loadu_si512((const void*)(pLo + 64)), _mm512_loadu_si512((const void*)(pHi + 64)));
            lrsAddV(lo2, hi2, _mm512_loadu_si512((const void*)(pLo + 128)), _mm512_loadu_si512((const void*)(pHi + 128)));
            lrsAddV(lo3, hi3, _mm512_loadu_si512((const void*)(pLo + 192)), _mm512_loadu_si512((const void*)(pHi + 192)));
        }
        _mm512_storeu_si512((void*)outLo, lo0);
        _mm512_storeu_si512((void*)outHi, hi0);
        _mm512_storeu_si512((void*)(outLo + 8), lo1);
        _mm512_storeu_si512((void*)(outHi + 8), hi1);
        _mm512_storeu_si512((void*)(outLo + 16), lo2);
        _mm512_storeu_si512((void*)(outHi + 16), hi2);
        _mm512_storeu_si512((void*)(outLo + 24), lo3);
        _mm512_storeu_si512((void*)(outHi + 24), hi3);
    }

    // Chunks [0, chunks) of the sum.
    static void lrsAccumRange(const unsigned long long* base, unsigned long long stride, unsigned long long chunks, const LrsTap* taps,
        unsigned int count, unsigned long long srcBits, unsigned long long* outLo, unsigned long long* outHi)
    {
        unsigned long long c = 0;
        while (c + 4 <= chunks)
        {
            lrsAccum4(base, stride, c * 8, taps, count, srcBits, outLo + c * 8, outHi + c * 8);
            c += 4;
        }
        while (c < chunks)
        {
            lrsAccum1(base, stride, c * 8, taps, count, srcBits, outLo + c * 8, outHi + c * 8);
            ++c;
        }
    }

    void lrsCopiesOfU(unsigned long long upTo)
    {
        lrsMakeCopies(&lrsU[0][0][0], lrsCopyWords, lrsUCopied, upTo);
        unsigned long long valid = lrsULen / 64;
        if (valid > upTo)
        {
            valid = upTo;
        }
        if (valid > lrsUCopied)
        {
            lrsUCopied = valid;
        }
    }

    // Bit 3 k + r of out is bit k of v_r.
    static void lrsInterleave3(const unsigned long long* v0, const unsigned long long* v1, const unsigned long long* v2,
        unsigned long long* out, unsigned long long words)
    {
        constexpr unsigned long long m0 = 0x9249249249249249ULL;
        constexpr unsigned long long m1 = 0x2492492492492492ULL;
        constexpr unsigned long long m2 = 0x4924924924924924ULL;
        for (unsigned long long j = 0; j < words; ++j)
        {
            const unsigned long long a = v0[j];
            const unsigned long long b = v1[j];
            const unsigned long long c = v2[j];
            out[3 * j + 0] = _pdep_u64(a, m0) | _pdep_u64(b, m1) | _pdep_u64(c, m2);
            out[3 * j + 1] = _pdep_u64(a >> 22, m2) | _pdep_u64(b >> 21, m0) | _pdep_u64(c >> 21, m1);
            out[3 * j + 2] = _pdep_u64(a >> 43, m1) | _pdep_u64(b >> 43, m2) | _pdep_u64(c >> 42, m0);
        }
    }

    // Taps of a polynomial split by exponent mod 3, exponent i as i / 3.
    template<unsigned long long M>
    static void lrsSplitTaps(const unsigned long long* lo, const unsigned long long* hi, unsigned int bits, LrsTap (&taps)[3][M],
        unsigned int* counts)
    {
        counts[0] = 0;
        counts[1] = 0;
        counts[2] = 0;
        for (unsigned int w = 0; w * 64 < bits; ++w)
        {
            unsigned long long m = lo[w] | hi[w];
            if (w * 64 + 64 > bits)
            {
                m &= (1ULL << (bits - w * 64)) - 1;
            }
            while (m != 0)
            {
                const unsigned int k = (unsigned int)_tzcnt_u64(m);
                m &= m - 1;
                const unsigned int i = w * 64 + k;
                const unsigned int r = i % 3;
                LrsTap& tap = taps[r][counts[r]];
                ++counts[r];
                tap.e = (unsigned short)(i / 3);
                tap.neg = (unsigned short)(((lo[w] >> k) & 1) ? 0 : 1);
            }
        }
    }

    // Extends U to outBits <= 3 lrsULen bits: U(x) = Q(x)^2 U(x^3).
    void lrsTripleU(unsigned long long outBits)
    {
        const unsigned long long vBits = (outBits + 2) / 3;
        const unsigned long long vWords = (vBits + 63) / 64;
        const unsigned long long vChunks = (vWords + 7) / 8;
        lrsCopiesOfU(vChunks * 8);
        for (unsigned int r = 0; r < 3; ++r)
        {
            lrsAccumRange(&lrsU[0][0][0], lrsCopyWords, vChunks, lrsTapQ2[r], lrsTapQ2Count[r], lrsULen, lrsV[r][0], lrsV[r][1]);
        }
        for (unsigned int p = 0; p < 2; ++p)
        {
            lrsInterleave3(lrsV[0][p], lrsV[1][p], lrsV[2][p], lrsU[p][0] + lrsGuard, vWords);
        }
        lrsULen = outBits;
    }

    // Extends U to at least bits bits.
    void lrsGrowU(unsigned long long bits)
    {
        while (lrsULen < bits)
        {
            unsigned long long next = bits;
            unsigned long long down = (next + 2) / 3;
            while (down > lrsULen)
            {
                next = down;
                down = (next + 2) / 3;
            }
            lrsTripleU(next);
        }
    }

    // The taps of C, and lrsProd = C times the prefix.
    void lrsQTapsAndProduct(unsigned int cw, unsigned int prefixChunks)
    {
        lrsTapQCount = 0;
        for (unsigned int w = 0; w < cw; ++w)
        {
            unsigned long long m = lrsC[0][w] | lrsC[1][w];
            while (m != 0)
            {
                const unsigned int k = (unsigned int)_tzcnt_u64(m);
                m &= m - 1;
                LrsTap& tap = lrsTapQ[lrsTapQCount];
                ++lrsTapQCount;
                tap.e = (unsigned short)(w * 64 + k);
                tap.neg = (unsigned short)(((lrsC[0][w] >> k) & 1) ? 0 : 1);
            }
        }
        for (unsigned int c = 0; c < prefixChunks; ++c)
        {
            lrsAccum1(&lrsP[0][0][0], lrsSmallWords, c * 8, lrsTapQ, lrsTapQCount, ~0ULL, lrsProd[0] + c * 8, lrsProd[1] + c * 8);
        }
    }

    bool lrsProductZero(unsigned int from, unsigned int to) const
    {
        for (unsigned int w = from >> 6; w * 64 < to; ++w)
        {
            unsigned long long m = lrsProd[0][w] | lrsProd[1][w];
            if (w == (from >> 6))
            {
                m &= ~0ULL << (from & 63);
            }
            if (w * 64 + 64 > to)
            {
                m &= (1ULL << (to - w * 64)) - 1;
            }
            if (m != 0)
            {
                return false;
            }
        }
        return true;
    }

    // The shortest recurrence C of the prefix in lrsP. Leaves C, its taps and lrsProd, returns its length L.
    unsigned int lrsShortestRecurrenceWide(unsigned int terms, unsigned int cw, unsigned int prefixChunks)
    {
        const unsigned long long* sLo = lrsP[0][0] + lrsGuard;
        const unsigned long long* sHi = lrsP[1][0] + lrsGuard;
        for (unsigned int w = 0; w < lrsCoefWords; ++w)
        {
            lrsC[0][w] = 0;
            lrsC[1][w] = 0;
            lrsB[0][w] = 0;
            lrsB[1][w] = 0;
            lrsR[0][w] = 0;
            lrsR[1][w] = 0;
        }
        lrsC[0][0] = 1;
        lrsB[0][0] = 2;   // x B with B = 1
        unsigned int L = 0;
        unsigned int bInv = 1;
        bool settled = false;
        unsigned int zeroRun = 0;
        unsigned int triedL = ~0U;
        for (unsigned int n = 0; n < terms; ++n)
        {
            for (unsigned int k = 1; k < cw; ++k)
            {
                const unsigned int w = cw - k;
                lrsR[0][w] = (lrsR[0][w] << 1) | (lrsR[0][w - 1] >> 63);
                lrsR[1][w] = (lrsR[1][w] << 1) | (lrsR[1][w - 1] >> 63);
            }
            lrsR[0][0] = (lrsR[0][0] << 1) | ((sLo[n >> 6] >> (n & 63)) & 1);
            lrsR[1][0] = (lrsR[1][0] << 1) | ((sHi[n >> 6] >> (n & 63)) & 1);
            unsigned int p1 = 0;
            unsigned int p2 = 0;
            for (unsigned int w = 0; w < cw; ++w)
            {
                p1 += (unsigned int)_mm_popcnt_u64((lrsC[0][w] & lrsR[0][w]) | (lrsC[1][w] & lrsR[1][w]));
                p2 += (unsigned int)_mm_popcnt_u64((lrsC[0][w] & lrsR[1][w]) | (lrsC[1][w] & lrsR[0][w]));
            }
            const unsigned int d = (p1 + 2 * p2) % 3;
            ++zeroRun;
            if (d != 0)
            {
                zeroRun = 0;
                const unsigned int f = (d * bInv) % 3;      // d / b
                const unsigned int pa = (f == 2) ? 0 : 1;   // C -= f B
                if (2 * L <= n)
                {
                    for (unsigned int w = 0; w < cw; ++w)
                    {
                        const unsigned long long oldLo = lrsC[0][w];
                        const unsigned long long oldHi = lrsC[1][w];
                        lrsAdd(lrsC[0][w], lrsC[1][w], lrsB[pa][w], lrsB[pa ^ 1][w]);
                        lrsB[0][w] = oldLo;
                        lrsB[1][w] = oldHi;
                    }
                    L = n + 1 - L;
                    bInv = d;
                }
                else
                {
                    for (unsigned int w = 0; w < cw; ++w)
                    {
                        lrsAdd(lrsC[0][w], lrsC[1][w], lrsB[pa][w], lrsB[pa ^ 1][w]);
                    }
                }
            }
            for (unsigned int k = 1; k < cw; ++k)
            {
                const unsigned int w = cw - k;
                lrsB[0][w] = (lrsB[0][w] << 1) | (lrsB[0][w - 1] >> 63);
                lrsB[1][w] = (lrsB[1][w] << 1) | (lrsB[1][w - 1] >> 63);
            }
            lrsB[0][0] <<= 1;
            lrsB[1][0] <<= 1;
            if (zeroRun >= 8 && triedL != L && n + 16 < terms)
            {
                triedL = L;
                lrsQTapsAndProduct(cw, prefixChunks);
                if (lrsProductZero(L, terms))
                {
                    settled = true;
                    break;
                }
            }
        }
        if (!settled)
        {
            lrsQTapsAndProduct(cw, prefixChunks);
        }
        return L;
    }

    // The same for CW words, without a branch on the discrepancy.
    template<unsigned int CW>
    unsigned int lrsShortestRecurrenceRegs(unsigned int terms, unsigned int prefixChunks)
    {
        const unsigned long long* sLo = lrsP[0][0] + lrsGuard;
        const unsigned long long* sHi = lrsP[1][0] + lrsGuard;
        unsigned long long c0[CW];
        unsigned long long c1[CW];
        unsigned long long b0[CW];
        unsigned long long b1[CW];
        unsigned long long r0[CW];
        unsigned long long r1[CW];
        for (unsigned int w = 0; w < CW; ++w)
        {
            c0[w] = 0;
            c1[w] = 0;
            b0[w] = 0;
            b1[w] = 0;
            r0[w] = 0;
            r1[w] = 0;
        }
        c0[0] = 1;
        b0[0] = 2;   // x B with B = 1
        unsigned long long L = 0;
        unsigned long long bInv = 1;
        unsigned long long zeroRun = 0;
        unsigned long long triedL = ~0ULL;
        for (unsigned int n = 0; n < terms; ++n)
        {
            for (unsigned int k = 1; k < CW; ++k)
            {
                const unsigned int w = CW - k;
                r0[w] = (r0[w] << 1) | (r0[w - 1] >> 63);
                r1[w] = (r1[w] << 1) | (r1[w - 1] >> 63);
            }
            r0[0] = (r0[0] << 1) | ((sLo[n >> 6] >> (n & 63)) & 1);
            r1[0] = (r1[0] << 1) | ((sHi[n >> 6] >> (n & 63)) & 1);
            unsigned long long p1 = 0;
            unsigned long long p2 = 0;
            for (unsigned int w = 0; w < CW; ++w)
            {
                p1 += _mm_popcnt_u64((c0[w] & r0[w]) | (c1[w] & r1[w]));
                p2 += _mm_popcnt_u64((c0[w] & r1[w]) | (c1[w] & r0[w]));
            }
            const unsigned long long d = (p1 + 2 * p2) % 3;
            const unsigned long long f = (d * bInv) % 3;                   // d / b
            const unsigned long long nz = 0ULL - (unsigned long long)(d != 0);
            const unsigned long long neg = 0ULL - (unsigned long long)(f == 1);   // C -= f B
            const unsigned long long lc = nz & (0ULL - (unsigned long long)(2 * L <= n));
            for (unsigned int w = 0; w < CW; ++w)
            {
                const unsigned long long oldLo = c0[w];
                const unsigned long long oldHi = c1[w];
                const unsigned long long aLo = ((b0[w] & ~neg) | (b1[w] & neg)) & nz;
                const unsigned long long aHi = ((b1[w] & ~neg) | (b0[w] & neg)) & nz;
                lrsAdd(c0[w], c1[w], aLo, aHi);
                b0[w] = (oldLo & lc) | (b0[w] & ~lc);
                b1[w] = (oldHi & lc) | (b1[w] & ~lc);
            }
            L = (lc & (n + 1 - L)) | (~lc & L);
            bInv = (lc & d) | (~lc & bInv);
            zeroRun = ~nz & (zeroRun + 1);
            for (unsigned int k = 1; k < CW; ++k)
            {
                const unsigned int w = CW - k;
                b0[w] = (b0[w] << 1) | (b0[w - 1] >> 63);
                b1[w] = (b1[w] << 1) | (b1[w - 1] >> 63);
            }
            b0[0] <<= 1;
            b1[0] <<= 1;
            if (zeroRun >= 8 && triedL != L && n + 16 < terms)
            {
                triedL = L;
                for (unsigned int w = 0; w < CW; ++w)
                {
                    lrsC[0][w] = c0[w];
                    lrsC[1][w] = c1[w];
                }
                lrsQTapsAndProduct(CW, prefixChunks);
                if (lrsProductZero((unsigned int)L, terms))
                {
                    return (unsigned int)L;
                }
            }
        }
        for (unsigned int w = 0; w < CW; ++w)
        {
            lrsC[0][w] = c0[w];
            lrsC[1][w] = c1[w];
        }
        lrsQTapsAndProduct(CW, prefixChunks);
        return (unsigned int)L;
    }

    // The recurrence of the prefix, terms being twice an upper bound of L. After eight zero discrepancies in a row the
    // rest is tried at once: C fits the prefix when C times the prefix is zero on [L, terms).
    void lrsRecurrence(unsigned int terms)
    {
        const unsigned int cw = terms / 128 + 1;
        const unsigned int prefixChunks = (terms + 511) / 512;
        lrsMakeCopies(&lrsP[0][0][0], lrsSmallWords, 0, prefixChunks * 8);
        unsigned int L = 0;
        if (cw == 1)
        {
            L = lrsShortestRecurrenceRegs<1>(terms, prefixChunks);
        }
        else if (cw == 2)
        {
            L = lrsShortestRecurrenceRegs<2>(terms, prefixChunks);
        }
        else if (cw == 3)
        {
            L = lrsShortestRecurrenceRegs<3>(terms, prefixChunks);
        }
        else
        {
            L = lrsShortestRecurrenceWide(terms, cw, prefixChunks);
        }
        lrsPolynomials(L, cw);
    }

    // The taps of N, Q^2 and A from Q = C and lrsProd.
    void lrsPolynomials(unsigned int L, unsigned int cw)
    {
        lrsL = L;

        // N: the product's terms below L.
        lrsTapNCount = 0;
        for (unsigned int w = 0; w * 64 < L; ++w)
        {
            unsigned long long m = lrsProd[0][w] | lrsProd[1][w];
            if (w * 64 + 64 > L)
            {
                m &= (1ULL << (L - w * 64)) - 1;
            }
            while (m != 0)
            {
                const unsigned int k = (unsigned int)_tzcnt_u64(m);
                m &= m - 1;
                LrsTap& tap = lrsTapN[lrsTapNCount];
                ++lrsTapNCount;
                tap.e = (unsigned short)(w * 64 + k);
                tap.neg = (unsigned short)(((lrsProd[0][w] >> k) & 1) ? 0 : 1);
            }
        }

        // Q^2 and A = N Q^2, their taps split by exponent mod 3.
        const unsigned int squareChunks = (2 * L + 1 + 511) / 512;
        const unsigned int aChunks = (3 * L + 511) / 512;
        const unsigned long long smallWords = lrsSmallWords - lrsGuard;
        for (unsigned long long w = 0; w < smallWords; ++w)
        {
            lrsQ[0][0][lrsGuard + w] = (w < cw) ? lrsC[0][w] : 0;
            lrsQ[1][0][lrsGuard + w] = (w < cw) ? lrsC[1][w] : 0;
        }
        lrsMakeCopies(&lrsQ[0][0][0], lrsSmallWords, 0, squareChunks * 8);
        setMem(lrsQ2[0][0] + lrsGuard, (lrsPolyWords - lrsGuard) * 8, 0);
        setMem(lrsQ2[1][0] + lrsGuard, (lrsPolyWords - lrsGuard) * 8, 0);
        for (unsigned int c = 0; c < squareChunks; ++c)
        {
            lrsAccum1(&lrsQ[0][0][0], lrsSmallWords, c * 8, lrsTapQ, lrsTapQCount, ~0ULL, lrsQ2[0][0] + lrsGuard + c * 8,
                lrsQ2[1][0] + lrsGuard + c * 8);
        }
        lrsSplitTaps(lrsQ2[0][0] + lrsGuard, lrsQ2[1][0] + lrsGuard, 2 * L + 1, lrsTapQ2, lrsTapQ2Count);
        lrsMakeCopies(&lrsQ2[0][0][0], lrsPolyWords, 0, aChunks * 8);
        for (unsigned int c = 0; c < aChunks; ++c)
        {
            lrsAccum1(&lrsQ2[0][0][0], lrsPolyWords, c * 8, lrsTapN, lrsTapNCount, ~0ULL, lrsA[0] + c * 8, lrsA[1] + c * 8);
        }
        lrsSplitTaps(lrsA[0], lrsA[1], 3 * L, lrsTapA, lrsTapACount);
    }

    // lrsTgtBad marks the targets no emit can match.
    void lrsLoadTargets()
    {
        setMem(lrsTgt, sizeof(lrsTgt), 0);
        setMem(lrsTgtBad, sizeof(lrsTgtBad), 0);
        for (unsigned long long k = 0; k < sequenceLength; ++k)
        {
            if (targetOutputs[k] == 1)
            {
                lrsTgt[k >> 6] |= 1ULL << (k & 63);
            }
            else if (targetOutputs[k] != 0)
            {
                lrsTgtBad[k >> 6] |= 1ULL << (k & 63);
            }
        }
    }

    // The first output trits of a lane as the prefix, lrsP copy 0.
    void lrsLoadPrefix(unsigned int lane, unsigned int terms)
    {
        const __m512i sel = _mm512_set1_epi64((long long)(1ULL << lane));
        const unsigned int words = (terms + 63) / 64;
        const unsigned int end = ((terms + 511) / 512) * 8;
        for (unsigned int p = 0; p < 2; ++p)
        {
            unsigned long long* s = lrsP[p][0] + lrsGuard;
            // The words past terms in the last chunk are zero.
            _mm512_storeu_si512((void*)(s + end - 8), _mm512_setzero_si512());
            for (unsigned int w = 0; w < words; ++w)
            {
                unsigned long long m = 0;
                for (unsigned int k = 0; k < 8; ++k)
                {
                    const __m512i v = _mm512_loadu_si512((const void*)&bpOutPlane[p][w * 64 + 8 * k]);
                    m |= (unsigned long long)_mm512_test_epi64_mask(v, sel) << (8 * k);
                }
                if (w * 64 + 64 > terms)
                {
                    m &= (1ULL << (terms - w * 64)) - 1;
                }
                s[w] = m;
            }
        }
    }

    // The words before every shifted copy read as zero.
    void lrsClearGuards()
    {
        for (unsigned int p = 0; p < 2; ++p)
        {
            for (unsigned int b = 0; b < 8; ++b)
            {
                setMem(lrsU[p][b], lrsGuard * 8, 0);
                setMem(lrsQ[p][b], lrsGuard * 8, 0);
                setMem(lrsP[p][b], lrsGuard * 8, 0);
                setMem(lrsQ2[p][b], lrsGuard * 8, 0);
            }
        }
    }

    // The next chunk of the W_r and S, or four when the previous rating needed that many.
    void lrsStepW()
    {
        const bool four = (lrsYWords + 32) * 192 <= lrsLastTicks - lrsLastTicks / 32;
        const unsigned long long yEnd = lrsYWords + (four ? 32 : 8);
        if (yEnd * 64 > lrsULen)
        {
            unsigned long long nb = (lrsULen < 4096) ? lrsULen * 3 : ((lrsULen + lrsULen / 8 + 511) / 512) * 512;
            if (nb < yEnd * 64)
            {
                nb = yEnd * 64;
            }
            if (nb > lrsYMax * 64)
            {
                nb = lrsYMax * 64;
            }
            lrsGrowU(nb);
        }
        lrsCopiesOfU(yEnd);
        for (unsigned int r = 0; r < 3; ++r)
        {
            if (four)
            {
                lrsAccum4(&lrsU[0][0][0], lrsCopyWords, lrsYWords, lrsTapA[r], lrsTapACount[r], ~0ULL, lrsW[r][0], lrsW[r][1]);
            }
            else
            {
                lrsAccum1(&lrsU[0][0][0], lrsCopyWords, lrsYWords, lrsTapA[r], lrsTapACount[r], ~0ULL, lrsW[r][0], lrsW[r][1]);
            }
        }
        for (unsigned int p = 0; p < 2; ++p)
        {
            lrsInterleave3(lrsW[0][p], lrsW[1][p], lrsW[2][p], lrsS[p] + 3 * lrsYWords, yEnd - lrsYWords);
        }
        lrsYWords = yEnd;
    }

    // At least need emits in lrsE, false on a timeout.
    bool lrsEnsure(unsigned long long need)
    {
        while (lrsEmits < need)
        {
            if (lrsSDone * 64 >= lrsTicks)
            {
                return false;
            }
            if (lrsSDone == 3 * lrsYWords)
            {
                lrsStepW();
            }
            unsigned long long pos = lrsEmits;
            unsigned long long done = lrsSDone;
            unsigned long long open = lrsE[pos >> 6];
            while (done < 3 * lrsYWords && pos < need)
            {
                const unsigned long long base = done * 64;
                if (base >= lrsTicks)
                {
                    break;
                }
                unsigned long long valid = ~0ULL;
                if (base + 64 > lrsTicks)
                {
                    valid = (1ULL << (lrsTicks - base)) - 1;
                }
                const unsigned long long mask = ~lrsS[1][done] & valid;
                const unsigned long long bits = _pext_u64(lrsS[0][done], mask);
                const unsigned int cnt = (unsigned int)_mm_popcnt_u64(mask);
                const unsigned int off = (unsigned int)(pos & 63);
                open |= bits << off;
                if (off + cnt >= 64)
                {
                    lrsE[pos >> 6] = open;
                    open = (off != 0) ? (bits >> (64 - off)) : 0;
                }
                pos += cnt;
                ++done;
            }
            lrsE[pos >> 6] = open;
            lrsEmits = pos;
            lrsSDone = done;
        }
        return true;
    }

    unsigned int lrsMismatch(unsigned long long k) const
    {
        const unsigned long long w = (lrsE[k >> 6] ^ lrsTgt[k >> 6]) | lrsTgtBad[k >> 6];
        return (unsigned int)((w >> (k & 63)) & 1);
    }

    // Rates a lane from frame startShift as advanceShift rates its network.
    Rating rateLane(unsigned int lane, unsigned long long startShift)
    {
        // A shortest recurrence of the prefix, of length L, fits all of S when L + c <= terms, c being the lane's cone
        // size. 2 c terms are always enough.
        const unsigned int c = laneCone[lane];
        if (lrsGroup != lane / 8)
        {
            lrsGroupRecurrences(lane / 8);
        }
        const unsigned int terms = laneTerms[lane];
        const unsigned int L = (unsigned int)lrsGL[lane % 8];
        if (L + c <= terms)
        {
            const unsigned int cw = terms / 128 + 1;
            for (unsigned int w = 0; w < cw; ++w)
            {
                lrsC[0][w] = lrsGroupRow(0, 0)[w][lane % 8];
                lrsC[1][w] = lrsGroupRow(0, 1)[w][lane % 8];
            }
            lrsLoadPrefix(lane, terms);
            const unsigned int prefixChunks = (terms + 511) / 512;
            lrsMakeCopies(&lrsP[0][0][0], lrsSmallWords, 0, prefixChunks * 8);
            lrsQTapsAndProduct(cw, prefixChunks);
            lrsPolynomials(L, cw);
        }
        else
        {
            simulateTo(2 * bpMostCone);
            lrsLoadPrefix(lane, 2 * c);
            lrsRecurrence(2 * c);
        }
        lrsU[0][0][lrsGuard] = 1;
        lrsU[1][0][lrsGuard] = 0;
        lrsULen = 1;
        lrsUCopied = 0;
        unsigned long long first = lrsFirstBits;
        if (lrsLastTicks != 0)
        {
            first = lrsLastTicks + lrsLastTicks / 32 + 256;
        }
        first = (((first + 2) / 3 + 511) / 512) * 512;
        if (first > lrsYMax * 64)
        {
            first = lrsYMax * 64;
        }
        lrsGrowU(first);
        lrsYWords = 0;
        lrsSDone = 0;
        lrsEmits = 0;
        lrsE[0] = 0;

        const Rating r = rateFrames(startShift);
        lrsLastTicks = lrsSDone * 64;
        return r;
    }

    Rating rateFrames(unsigned long long startShift)
    {
        unsigned long long at = startShift;
        if (!lrsEnsure(at + windowWidth))
        {
            return Rating{ INFINITE_ERROR, (unsigned int)at };
        }
        unsigned int err = 0;
        const unsigned long long a = at;
        const unsigned long long b = at + windowWidth;
        for (unsigned long long w = a >> 6; w <= (b - 1) >> 6; ++w)
        {
            unsigned long long x = (lrsE[w] ^ lrsTgt[w]) | lrsTgtBad[w];
            if (w == (a >> 6))
            {
                x &= ~0ULL << (a & 63);
            }
            if (w == ((b - 1) >> 6) && (b & 63) != 0)
            {
                x &= (1ULL << (b & 63)) - 1;
            }
            err += (unsigned int)_mm_popcnt_u64(x);
        }
        for (;;)
        {
            if (err > advanceThreshold || at >= shiftLimit)
            {
                return Rating{ err, (unsigned int)at };
            }
            ++at;
            if (!lrsEnsure(at + windowWidth))
            {
                return Rating{ INFINITE_ERROR, (unsigned int)at };
            }
            err = err - lrsMismatch(at - 1) + lrsMismatch(at + windowWidth - 1);
        }
    }

    // Plane p of C, B or R (which = 0, 1, 2) of eight lanes: word w of lane k at [w][k], 64-byte aligned rows.
    unsigned long long (*lrsGroupRow(unsigned int which, unsigned int p))[8]
    {
        unsigned long long (*base)[8] = (unsigned long long (*)[8])(void*)alignLine((unsigned char*)(void*)lrsGroupRaw);
        return base + (which * 2 + p) * lrsCoefWords;
    }

    // Bit counts of the bytes of x.
    static inline __m512i lrsByteCounts(__m512i x)
    {
        const __m512i table = _mm512_broadcast_i32x4(_mm_setr_epi8(0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4));
        const __m512i nibble = _mm512_set1_epi8(15);
        const __m512i lo = _mm512_and_si512(x, nibble);
        const __m512i hi = _mm512_and_si512(_mm512_srli_epi16(x, 4), nibble);
        return _mm512_add_epi8(_mm512_shuffle_epi8(table, lo), _mm512_shuffle_epi8(table, hi));
    }

    // Shifts eight lanes of cw words up by one bit, in enters at bit 0.
    static void lrsShiftLanes(unsigned long long (*a)[8], unsigned int cw, __m512i in)
    {
        for (unsigned int k = 1; k < cw; ++k)
        {
            const unsigned int w = cw - k;
            const __m512i hi = _mm512_load_si512((const void*)a[w]);
            const __m512i lo = _mm512_load_si512((const void*)a[w - 1]);
            _mm512_store_si512((void*)a[w], _mm512_or_si512(_mm512_slli_epi64(hi, 1), _mm512_srli_epi64(lo, 63)));
        }
        const __m512i w0 = _mm512_load_si512((const void*)a[0]);
        _mm512_store_si512((void*)a[0], _mm512_or_si512(_mm512_slli_epi64(w0, 1), in));
    }

    // lrsGroupRecurrences for at most two words, in registers.
    void lrsGroupRecurrences2(const __m512i terms, const __m512i laneBit, unsigned int most)
    {
        const __m512i zero = _mm512_setzero_si512();
        const __m512i one = _mm512_set1_epi64(1);
        const __m512i third = _mm512_set1_epi64(21846);
        __m512i c0a = one;
        __m512i c0b = zero;
        __m512i c1a = zero;
        __m512i c1b = zero;
        __m512i b0a = _mm512_set1_epi64(2);   // x B with B = 1
        __m512i b0b = zero;
        __m512i b1a = zero;
        __m512i b1b = zero;
        __m512i r0a = zero;
        __m512i r0b = zero;
        __m512i r1a = zero;
        __m512i r1b = zero;
        __m512i L = zero;
        __m512i bInv = one;
        for (unsigned int n = 0; n < most; ++n)
        {
            const __m512i nv = _mm512_set1_epi64((long long)n);
            const __mmask8 active = _mm512_cmplt_epu64_mask(nv, terms);
            const __m512i in0 = _mm512_and_si512(_mm512_srlv_epi64(_mm512_set1_epi64((long long)bpOutPlane[0][n]), laneBit), one);
            const __m512i in1 = _mm512_and_si512(_mm512_srlv_epi64(_mm512_set1_epi64((long long)bpOutPlane[1][n]), laneBit), one);
            r0b = _mm512_or_si512(_mm512_slli_epi64(r0b, 1), _mm512_srli_epi64(r0a, 63));
            r0a = _mm512_or_si512(_mm512_slli_epi64(r0a, 1), in0);
            r1b = _mm512_or_si512(_mm512_slli_epi64(r1b, 1), _mm512_srli_epi64(r1a, 63));
            r1a = _mm512_or_si512(_mm512_slli_epi64(r1a, 1), in1);
            // The products that are 1, and those that are 2.
            const __m512i x1a = _mm512_ternarylogic_epi64(_mm512_and_si512(c0a, r0a), c1a, r1a, 0xF8);
            const __m512i x1b = _mm512_ternarylogic_epi64(_mm512_and_si512(c0b, r0b), c1b, r1b, 0xF8);
            const __m512i x2a = _mm512_ternarylogic_epi64(_mm512_and_si512(c0a, r1a), c1a, r0a, 0xF8);
            const __m512i x2b = _mm512_ternarylogic_epi64(_mm512_and_si512(c0b, r1b), c1b, r0b, 0xF8);
            const __m512i p1 = _mm512_sad_epu8(_mm512_add_epi8(lrsByteCounts(x1a), lrsByteCounts(x1b)), zero);
            const __m512i p2 = _mm512_sad_epu8(_mm512_add_epi8(lrsByteCounts(x2a), lrsByteCounts(x2b)), zero);
            const __m512i x = _mm512_add_epi64(p1, _mm512_add_epi64(p2, p2));
            const __m512i q = _mm512_srli_epi64(_mm512_mul_epu32(x, third), 16);
            const __m512i d = _mm512_sub_epi64(x, _mm512_add_epi64(q, _mm512_add_epi64(q, q)));
            const __mmask8 nz = (__mmask8)(_mm512_cmpneq_epu64_mask(d, zero) & active);
            const __mmask8 neg = _mm512_cmpeq_epu64_mask(d, bInv);   // C -= B, else C += B
            const __mmask8 lc = (__mmask8)(nz & _mm512_cmple_epu64_mask(_mm512_add_epi64(L, L), nv));
            __m512i n0a = c0a;
            __m512i n1a = c1a;
            lrsAddV(n0a, n1a, _mm512_mask_blend_epi64(neg, b0a, b1a), _mm512_mask_blend_epi64(neg, b1a, b0a));
            __m512i n0b = c0b;
            __m512i n1b = c1b;
            lrsAddV(n0b, n1b, _mm512_mask_blend_epi64(neg, b0b, b1b), _mm512_mask_blend_epi64(neg, b1b, b0b));
            b0a = _mm512_mask_mov_epi64(b0a, lc, c0a);
            b1a = _mm512_mask_mov_epi64(b1a, lc, c1a);
            b0b = _mm512_mask_mov_epi64(b0b, lc, c0b);
            b1b = _mm512_mask_mov_epi64(b1b, lc, c1b);
            c0a = _mm512_mask_mov_epi64(c0a, nz, n0a);
            c1a = _mm512_mask_mov_epi64(c1a, nz, n1a);
            c0b = _mm512_mask_mov_epi64(c0b, nz, n0b);
            c1b = _mm512_mask_mov_epi64(c1b, nz, n1b);
            L = _mm512_mask_sub_epi64(L, lc, _mm512_set1_epi64((long long)n + 1), L);
            bInv = _mm512_mask_mov_epi64(bInv, lc, d);
            b0b = _mm512_or_si512(_mm512_slli_epi64(b0b, 1), _mm512_srli_epi64(b0a, 63));
            b0a = _mm512_slli_epi64(b0a, 1);
            b1b = _mm512_or_si512(_mm512_slli_epi64(b1b, 1), _mm512_srli_epi64(b1a, 63));
            b1a = _mm512_slli_epi64(b1a, 1);
        }
        _mm512_store_si512((void*)lrsGroupRow(0, 0)[0], c0a);
        _mm512_store_si512((void*)lrsGroupRow(0, 0)[1], c0b);
        _mm512_store_si512((void*)lrsGroupRow(0, 1)[0], c1a);
        _mm512_store_si512((void*)lrsGroupRow(0, 1)[1], c1b);
        _mm512_storeu_si512((void*)lrsGL, L);
    }

    // The shortest recurrences of lanes 8 g .. 8 g + 7, each over twice its cone in terms, at most the simulated ticks.
    void lrsGroupRecurrences(unsigned int g)
    {
        unsigned long long (*const gc0)[8] = lrsGroupRow(0, 0);
        unsigned long long (*const gc1)[8] = lrsGroupRow(0, 1);
        unsigned long long (*const gb0)[8] = lrsGroupRow(1, 0);
        unsigned long long (*const gb1)[8] = lrsGroupRow(1, 1);
        unsigned long long (*const gr0)[8] = lrsGroupRow(2, 0);
        unsigned long long (*const gr1)[8] = lrsGroupRow(2, 1);
        unsigned long long termsOf[8];
        unsigned int most = 0;
        for (unsigned int k = 0; k < 8; ++k)
        {
            const unsigned int lane = 8 * g + k;
            unsigned int t = 0;
            if (lane < bpRateLanes)
            {
                t = 2u * laneCone[lane];
                if (t > bpSimTicks)
                {
                    t = bpSimTicks;
                }
                laneTerms[lane] = (unsigned short)t;
            }
            termsOf[k] = t;
            if (t > most)
            {
                most = t;
            }
        }
        const unsigned int cw = most / 128 + 1;
        const __m512i terms = _mm512_loadu_si512((const void*)termsOf);
        const __m512i laneBit = _mm512_add_epi64(_mm512_set1_epi64((long long)(8 * g)), _mm512_set_epi64(7, 6, 5, 4, 3, 2, 1, 0));
        lrsGroup = g;
        if (cw <= 2 && lrsCoefWords >= 2)
        {
            lrsGroupRecurrences2(terms, laneBit, most);
            return;
        }
        const __m512i zero = _mm512_setzero_si512();
        for (unsigned int p = 0; p < 2; ++p)
        {
            for (unsigned int w = 0; w < cw; ++w)
            {
                _mm512_store_si512((void*)lrsGroupRow(0, p)[w], zero);
                _mm512_store_si512((void*)lrsGroupRow(1, p)[w], zero);
                _mm512_store_si512((void*)lrsGroupRow(2, p)[w], zero);
            }
        }
        const __m512i one = _mm512_set1_epi64(1);
        _mm512_store_si512((void*)gc0[0], one);
        _mm512_store_si512((void*)gb0[0], _mm512_set1_epi64(2));   // x B with B = 1
        const __m512i third = _mm512_set1_epi64(21846);
        __m512i L = zero;
        __m512i bInv = one;
        for (unsigned int n = 0; n < most; ++n)
        {
            const __m512i nv = _mm512_set1_epi64((long long)n);
            const __mmask8 active = _mm512_cmplt_epu64_mask(nv, terms);
            const __m512i in0 = _mm512_and_si512(_mm512_srlv_epi64(_mm512_set1_epi64((long long)bpOutPlane[0][n]), laneBit), one);
            const __m512i in1 = _mm512_and_si512(_mm512_srlv_epi64(_mm512_set1_epi64((long long)bpOutPlane[1][n]), laneBit), one);
            lrsShiftLanes(gr0, cw, in0);
            lrsShiftLanes(gr1, cw, in1);
            __m512i acc1 = zero;
            __m512i acc2 = zero;
            for (unsigned int w = 0; w < cw; ++w)
            {
                const __m512i c0 = _mm512_load_si512((const void*)gc0[w]);
                const __m512i c1 = _mm512_load_si512((const void*)gc1[w]);
                const __m512i r0 = _mm512_load_si512((const void*)gr0[w]);
                const __m512i r1 = _mm512_load_si512((const void*)gr1[w]);
                // The products that are 1, and those that are 2.
                const __m512i x1 = _mm512_ternarylogic_epi64(_mm512_and_si512(c0, r0), c1, r1, 0xF8);
                const __m512i x2 = _mm512_ternarylogic_epi64(_mm512_and_si512(c0, r1), c1, r0, 0xF8);
                acc1 = _mm512_add_epi8(acc1, lrsByteCounts(x1));
                acc2 = _mm512_add_epi8(acc2, lrsByteCounts(x2));
            }
            const __m512i p1 = _mm512_sad_epu8(acc1, zero);
            const __m512i p2 = _mm512_sad_epu8(acc2, zero);
            const __m512i x = _mm512_add_epi64(p1, _mm512_add_epi64(p2, p2));
            const __m512i q = _mm512_srli_epi64(_mm512_mul_epu32(x, third), 16);
            const __m512i d = _mm512_sub_epi64(x, _mm512_add_epi64(q, _mm512_add_epi64(q, q)));
            const __mmask8 nz = (__mmask8)(_mm512_cmpneq_epu64_mask(d, zero) & active);
            const __mmask8 neg = _mm512_cmpeq_epu64_mask(d, bInv);   // C -= B, else C += B
            const __mmask8 lc = (__mmask8)(nz & _mm512_cmple_epu64_mask(_mm512_add_epi64(L, L), nv));
            for (unsigned int w = 0; w < cw; ++w)
            {
                const __m512i c0 = _mm512_load_si512((const void*)gc0[w]);
                const __m512i c1 = _mm512_load_si512((const void*)gc1[w]);
                const __m512i b0 = _mm512_load_si512((const void*)gb0[w]);
                const __m512i b1 = _mm512_load_si512((const void*)gb1[w]);
                __m512i n0 = c0;
                __m512i n1 = c1;
                lrsAddV(n0, n1, _mm512_mask_blend_epi64(neg, b0, b1), _mm512_mask_blend_epi64(neg, b1, b0));
                _mm512_store_si512((void*)gc0[w], _mm512_mask_mov_epi64(c0, nz, n0));
                _mm512_store_si512((void*)gc1[w], _mm512_mask_mov_epi64(c1, nz, n1));
                _mm512_store_si512((void*)gb0[w], _mm512_mask_mov_epi64(b0, lc, c0));
                _mm512_store_si512((void*)gb1[w], _mm512_mask_mov_epi64(b1, lc, c1));
            }
            L = _mm512_mask_sub_epi64(L, lc, _mm512_set1_epi64((long long)n + 1), L);
            bInv = _mm512_mask_mov_epi64(bInv, lc, d);
            lrsShiftLanes(gb0, cw, zero);
            lrsShiftLanes(gb1, cw, zero);
        }
        _mm512_storeu_si512((void*)lrsGL, L);
        lrsGroup = g;
    }

    void countLaneCones(unsigned int nLanes)
    {
        __m512i c0 = _mm512_setzero_si512();
        __m512i c1 = _mm512_setzero_si512();
        const __m512i one = _mm512_set1_epi16(1);
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned long long m = laneLive[ordNeuron[i]];
            c0 = _mm512_mask_add_epi16(c0, (__mmask32)(m & 0xFFFFFFFFULL), c0, one);
            c1 = _mm512_mask_add_epi16(c1, (__mmask32)(m >> 32), c1, one);
        }
        _mm512_storeu_si512((void*)laneCone, c0);
        _mm512_storeu_si512((void*)(laneCone + 32), c1);
        unsigned int most = 1;
        for (unsigned int j = 0; j < nLanes; ++j)
        {
            if (laneCone[j] > most)
            {
                most = laneCone[j];
            }
        }
        bpMostCone = most;
    }

    // Ticks [from, to) of the batch, recording every lane's output trit.
    template<typename W>
    void simulateLanes(unsigned char (*state)[W::lanes], unsigned int from, unsigned int to)
    {
        const unsigned int io = intIdx[outputNeuron];
        for (unsigned int t = from; t < to; ++t)
        {
            laneTick<W>(state[0]);
            unsigned long long plane0;
            unsigned long long plane1;
            W::planes(state[io], plane0, plane1);
            bpOutPlane[0][t] = plane0;
            bpOutPlane[1][t] = plane1;
        }
    }

    void simulateTo(unsigned int to)
    {
        if (bpWidth == 32)
        {
            simulateLanes<Lanes32>(bpLanes32(), bpSimTicks, to);
        }
        else
        {
            simulateLanes<Lanes64>(bpLanes(), bpSimTicks, to);
        }
        bpSimTicks = to;
    }

    // A lane needs L + c terms (see rateLane) and L is about c / 2, so 1.5 times the largest cone is simulated first.
    void simulateBatch(unsigned int nLanes)
    {
        countLaneCones(nLanes);
        bpRateLanes = nLanes;
        lrsGroup = ~0U;
        bpSimTicks = 0;
        unsigned int first = bpMostCone + bpMostCone / 2 + 16;
        if (first > 2 * bpMostCone)
        {
            first = 2 * bpMostCone;
        }
        simulateTo(first);
    }

    // A batch holds up to bpWidth children of the current network, one per step, rated in step order until one is
    // accepted. Lane 0 of the first batch rates the unmutated network. Folded steps are ties, best records them too.
    Rating computeScoreFromCurrentSimd(unsigned int L, unsigned long long K)
    {
        lrsLoadTargets();
        lrsClearGuards();
        lrsLastTicks = 0;
        const unsigned long long entryShift = shift;
        snapshotBest();
        Rating cur = Rating::worst();
        Rating best = Rating::worst();
        bool baseInBatch = true;

        unsigned long long s = 0;
        bool wireTablesNeedRebuild = true;
        unsigned int nextWidth = 32;

        while (s < numberOfMutations)
        {
            // Against an invalid cur every explore step is rejected and changes nothing.
            if (!baseInBatch && !cur.isValid() && s < K)
            {
                s = K;
                continue;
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
            simulateBatch(nLanes);

            if (baseInBatch)
            {
                baseInBatch = false;
                const Rating base = rateLane(0, entryShift);
                cur = base;
                best = cur;
                parentRating = cur;
                shift = cur.shift;
                // Folded steps tie a valid cur only: the batch is built again.
                if (!base.isValid())
                {
                    undoWiringNeutralsBack(0);
                    continue;
                }
            }

            bool accepted = false;
            unsigned int acceptedLane = 0;
            Rating acceptedRating = Rating::worst();
            for (unsigned int j = firstLane; j < nLanes; ++j)
            {
                const Rating r = rateLane(j, shift);
                if (stepAccepts(r, laneStepOf[j], K, cur))
                {
                    accepted = true;
                    acceptedLane = j;
                    acceptedRating = r;
                    break;
                }
            }

            if (accepted)
            {
                undoWiringNeutralsBack(laneUndoMarker[acceptedLane]);

                const unsigned long long winStep = laneStepOf[acceptedLane];
                nextWidth = 32;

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
