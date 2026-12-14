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
    // Rating of the network the walk starts from (the parent; the root for a standalone walk) on the
    // walk's own frames, before any mutation.
    Rating parentRating = { Rating::INVALID_ERROR, 0 };

    unsigned char neuronOut[maxNumberOfNeurons];
    // 4 spare bytes: the AVX2 gather tick reads 4 bytes per lane.
    unsigned char neuronPrev[maxNumberOfNeurons + 4];

    RootMaterial rootMaterial;
    unsigned long long mutationSeed[mutationSeedPaddedCount];

    static constexpr unsigned long long speculationBatchCap = 80;

    void initMemory()
    {
#ifdef __AVX512F__
        buildHoistedConstants();
#endif
    }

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
        unsigned char rootHash[32];
        KangarooTwelve(seed, 32, rootHash, 32);
        random2(rootHash, pRandom2Pool, (unsigned char*)&rootMaterial, sizeof(rootMaterial));
    }

    void deriveMutationSeeds(
        const unsigned char* publicKey,
        const unsigned char* nonce,
        const unsigned char* anchorTickDigest,
        const unsigned char* pRandom2Pool)
    {
        unsigned char searchHash[32];
        unsigned char combined[96];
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
                // Explore (anti-attractor): worse-or-equal error only; records nothing.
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

    // Neuron-parallel engine: one network, all neurons ticked together as bit-planes, 64 neurons per block.
    static constexpr unsigned long long B = populationThreshold / 64;
    static constexpr unsigned long long PBYTES = populationThreshold / 8;
    static constexpr unsigned long long PWINDOWS = (PBYTES + 127) / 128;
    // Planes are padded to whole 128-byte gather windows; the padding is never selected.
    static constexpr unsigned long long PPADDED = PWINDOWS * 128;
    // The LUT pass works on whole 512-bit vectors of 8 blocks.
    static constexpr unsigned long long BVEC = (B + 7) / 8;
    static_assert(BVEC * 64 <= PPADDED, "the LUT pass stores whole vectors inside the padded planes");

    // Neuron-parallel state: bit n of plane0 / plane1 is bit 0 / bit 1 of neuron n's trit.
    unsigned char plane0[PPADDED];
    unsigned char plane1[PPADDED];

    // Gather controls per block and slot: byte index in its 128-byte window, window masks, bit select.
    unsigned char gIdx[B][numberOfNeighbors][64];
    unsigned long long gWin[B][numberOfNeighbors][PWINDOWS];
    unsigned char gBit[B][numberOfNeighbors][64];

    // Source trits per slot as two bit-planes, and the LUTs as bit-planes: bit n of lutPlanes[e][p] is bit p
    // of entry e of neuron n.
    unsigned long long srcPlanes[numberOfNeighbors][2][BVEC * 8];
    unsigned long long lutPlanes[lutSize][2][BVEC * 8];

    // Wrong bits of the frame being graded; one network, so one ring and one running sum.
    unsigned char ring[windowWidth];

    void buildHoistedConstants()
    {
        setMem(srcPlanes, sizeof(srcPlanes), 0);
    }

    // Rebuilds the gather controls from neighborIndices.
    void buildGatherControls()
    {
        buildGatherControlsFrom(neighborIndices);
    }

    void buildGatherControlsFrom(const unsigned int* wiring)
    {
        for (unsigned long long b = 0; b < B; ++b)
        {
            for (unsigned long long j = 0; j < numberOfNeighbors; ++j)
            {
                for (unsigned long long w = 0; w < PWINDOWS; ++w)
                {
                    gWin[b][j][w] = 0;
                }
                for (unsigned long long l = 0; l < 64; ++l)
                {
                    const unsigned int s = wiring[(b * 64 + l) * numberOfNeighbors + j];
                    const unsigned int byteIdx = s >> 3;
                    const unsigned int win = byteIdx / 128;
                    gIdx[b][j][l] = (unsigned char)(byteIdx & 127);
                    gWin[b][j][win] |= 1ull << l;
                    gBit[b][j][l] = (unsigned char)(1u << (s & 7));
                }
            }
        }
    }

    // Rebuilds the LUT bit-planes from curLut.
    void buildTableArea()
    {
        setMem(lutPlanes, sizeof(lutPlanes), 0);
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            const unsigned long long bit = 1ULL << (n & 63);
            for (unsigned long long e = 0; e < lutSize; ++e)
            {
                const unsigned char v = curLut[n * lutSize + e];
                if (v & 1)
                {
                    lutPlanes[e][0][n >> 6] |= bit;
                }
                if (v & 2)
                {
                    lutPlanes[e][1][n >> 6] |= bit;
                }
            }
        }
    }

    // Every neuron UNKNOWN: plane1 set, plane0 clear, the padding clear.
    void packPlanesUnknown()
    {
        setMem(plane0, PPADDED, 0);
        setMem(plane1, PPADDED, 0);
        setMem(plane1, PBYTES, 0xFF);
    }

    unsigned int getTrit(unsigned int n) const
    {
        const unsigned int b0 = (plane0[n >> 3] >> (n & 7)) & 1u;
        const unsigned int b1 = (plane1[n >> 3] >> (n & 7)) & 1u;
        return b0 | (b1 << 1);
    }

    // The source bit of each of a block's 64 neurons for one slot and plane, one bit per neuron.
    static inline unsigned long long gatherBits(const unsigned char* pl, const unsigned char* idxBlockSlot,
        const unsigned long long* winBlockSlot, const unsigned char* bitBlockSlot)
    {
        const __m512i idx = _mm512_loadu_si512((const void*)idxBlockSlot);
        __m512i bytes;
        if constexpr (PWINDOWS == 1)
        {
            bytes = _mm512_permutex2var_epi8(_mm512_loadu_si512((const void*)pl), idx,
                _mm512_loadu_si512((const void*)(pl + 64)));
        }
        else
        {
            bytes = idx;
            for (unsigned long long w = 0; w < PWINDOWS; ++w)
            {
                bytes = _mm512_mask2_permutex2var_epi8(
                    _mm512_loadu_si512((const void*)(pl + w * 128)), bytes,
                    (__mmask64)winBlockSlot[w],
                    _mm512_loadu_si512((const void*)(pl + w * 128 + 64)));
            }
        }
        return (unsigned long long)_mm512_test_epi8_mask(bytes, _mm512_loadu_si512((const void*)bitBlockSlot));
    }

    // a1 ? z : (a0 ? y : x) bit by bit, a0 and a1 are never both set.
    static inline __m512i select3(__m512i x, __m512i y, __m512i z, __m512i a0, __m512i a1)
    {
        return _mm512_ternarylogic_epi64(a1, z, _mm512_ternarylogic_epi64(a0, y, x, 0xCA), 0xCA);
    }

    static inline __m512i lutPlane(const unsigned long long* lut, unsigned int e)
    {
        return _mm512_loadu_si512((const void*)(lut + (unsigned long long)e * 2 * BVEC * 8));
    }

    // One output plane of 512 neurons: entry t0 + 3 * t1 of each neuron's LUT.
    static inline __m512i lutTree(const unsigned long long* lut, __m512i a0, __m512i a1, __m512i b0, __m512i b1)
    {
        return select3(
            select3(lutPlane(lut, 0), lutPlane(lut, 1), lutPlane(lut, 2), a0, a1),
            select3(lutPlane(lut, 3), lutPlane(lut, 4), lutPlane(lut, 5), a0, a1),
            select3(lutPlane(lut, 6), lutPlane(lut, 7), lutPlane(lut, 8), a0, a1), b0, b1);
    }

    // One tick: pass 1 fetches every neuron's two source trits as bit-planes, pass 2 runs the LUT on the planes.
    void tickBitslice()
    {
        for (unsigned long long b = 0; b < B; ++b)
        {
            for (unsigned long long j = 0; j < numberOfNeighbors; ++j)
            {
                srcPlanes[j][0][b] = gatherBits(plane0, gIdx[b][j], gWin[b][j], gBit[b][j]);
                srcPlanes[j][1][b] = gatherBits(plane1, gIdx[b][j], gWin[b][j], gBit[b][j]);
            }
        }
        for (unsigned long long v = 0; v < BVEC; ++v)
        {
            const __m512i a0 = _mm512_loadu_si512((const void*)(srcPlanes[0][0] + 8 * v));
            const __m512i a1 = _mm512_loadu_si512((const void*)(srcPlanes[0][1] + 8 * v));
            const __m512i b0 = _mm512_loadu_si512((const void*)(srcPlanes[1][0] + 8 * v));
            const __m512i b1 = _mm512_loadu_si512((const void*)(srcPlanes[1][1] + 8 * v));
            _mm512_storeu_si512((void*)(plane0 + 64 * v), lutTree(lutPlanes[0][0] + 8 * v, a0, a1, b0, b1));
            _mm512_storeu_si512((void*)(plane1 + 64 * v), lutTree(lutPlanes[0][1] + 8 * v, a0, a1, b0, b1));
        }
    }

    void startTicks()
    {
        buildGatherControls();
        buildTableArea();
        packPlanesUnknown();
    }

    void tick()
    {
        tickBitslice();
    }

    unsigned int tritOf(unsigned int n) const
    {
        return getTrit(n);
    }

    // Grades the frame at the current shift, leaving shift alone.
    unsigned int score()
    {
        buildGatherControls();
        buildTableArea();
        packPlanesUnknown();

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

            tickBitslice();

            if (getTrit(outputNeuron) != TRIT_UNKNOWN)
            {
                if (counter >= shift && getTrit(outputNeuron) != targetOutputs[counter])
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
        buildGatherControls();
        packPlanesUnknown();
        return advanceFrom(0, 0, 0, doomBound);
    }

    // Ticks the network in plane0/plane1 on from tick startTicks, with startEmits emits so far and the graded bits of
    // the frame from shift in ring and startSum. Returns as advanceShift does.
    Rating advanceFrom(unsigned long long startTicks, unsigned long long startEmits, unsigned int startSum, unsigned int doomBound)
    {
        const unsigned long long f0 = shift;
        unsigned long long emitCount = startEmits;
        unsigned int winSum = startSum;
        unsigned long long ticks = startTicks;

        for (;;)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                return Rating{ INFINITE_ERROR, (unsigned int)shift };
            }

            tickBitslice();

            const unsigned int outTrit = getTrit(outputNeuron);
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
    static_assert(SIMD_LANES == 64, "a bit-plane row is one 64-bit word per plane");
    static_assert(populationThreshold % 4 == 0, "rows are stored four to a 64-byte group");
    static_assert(populationThreshold <= 65536, "bpRec packs internal row indices into 16-bit fields");

    static constexpr unsigned int SIMD_MAX_FIXUPS = SIMD_LANES * BPP9000_MAX_CHANGES_PER_STEP;
    static_assert(SIMD_MAX_FIXUPS <= 65536, "fix-up windows pack a pool index into 16 bits");

    // A batch with at most npTailLanes lanes left that can change its outcome finishes them one at a time on the
    // neuron-parallel engine, each from its current state.
    static constexpr unsigned int npTailLanes = 12;
    // An accept batch checks its first undecided lane for a projected timeout every handoffPeriod ticks from
    // handoffStart on.
    static constexpr unsigned long long handoffStart = 4096;
    static constexpr unsigned long long handoffPeriod = 1024;
    static_assert((handoffPeriod & (handoffPeriod - 1)) == 0, "handoffPeriod is a power of two");
    // What acceptFrontier returns once a finished lane ends the batch.
    static constexpr unsigned int batchEnded = 0xFFFFFFFFu;

    // bpState[buffer][row] = { plane0, plane1 }, bit l = lane l's trit bit; rows in ordNeuron order.
    unsigned long long bpState[2][maxNumberOfNeurons][2];
    unsigned char bpTab[maxNumberOfNeurons][16];
    unsigned char bpTabInt[maxNumberOfNeurons][16];
    // Base sources of each row as row indices: s0 | s1 << 16. bpTab/bpTabInt hold the LUT by code.
    unsigned long long bpRec[maxNumberOfNeurons];
    // The same sources as byte offsets of 64-lane rows: s0 * 16 | s1 * 16 << 16.
    unsigned int bpRecB[maxNumberOfNeurons];
    static_assert(populationThreshold * 16 <= 65536, "bpRecB packs 64-lane row byte offsets into 16-bit fields");
    unsigned int ordNeuron[maxNumberOfNeurons];
    unsigned int intIdx[maxNumberOfNeurons];
    unsigned char evalMark[maxNumberOfNeurons];
    unsigned int bpCleanRows;
    unsigned int bpEvalRows;
    unsigned int bpCleanGroups;
    unsigned int bpEvalGroups;

    // Fix-up shape of a row; rows are sorted by shape so each run takes straight-line code.
    enum : unsigned char
    {
        BP_W1R0 = 0,
        BP_W1R1 = 1,
        BP_WPAD = 2,
        BP_WGEN = 3,
        BP_CLEAN = 4,
        BP_SHAPES = 5
    };
    unsigned char bpNeuronShape[maxNumberOfNeurons];
    unsigned char bpRowShape[maxNumberOfNeurons];
    unsigned int bpRowFix[maxNumberOfNeurons];
    struct BpWireFix
    {
        unsigned long long mask;
        unsigned int alt;
        unsigned int role;
    };
    BpWireFix bpWireFix[2 * SIMD_MAX_FIXUPS];

    static constexpr unsigned char BP_MIXED = 255;
    static constexpr unsigned int BP_MAX_RUNS = 64;
    unsigned char bpRunShape[BP_MAX_RUNS];
    unsigned int bpRunBegin[BP_MAX_RUNS];
    unsigned int bpRunEnd[BP_MAX_RUNS];
    unsigned int bpNumRuns;

    unsigned char bpPermIn[64];
    unsigned char bpPermOut[64];

    // Batch width: 64 lanes (bpState) or 32 lanes (bpState32).
    unsigned int bpWidth;
    unsigned int bpState32[2][maxNumberOfNeurons][2];
    unsigned char bpPermIn32[32];
    unsigned char bpPermOut32[32];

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

    // Lanes in laneMask read altOffset instead of the base source of this slot.
    struct WireFixup
    {
        unsigned int altOffset;
        unsigned long long laneMask;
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

    // Per lane: next emit index, frame error, last 64 wrong bits; ringBits keeps older bits for sliding lanes.
    int laneCount[SIMD_LANES];
    unsigned int laneSum[SIMD_LANES];
    unsigned long long laneBits[SIMD_LANES];
    static constexpr unsigned long long ringWords = (shiftCap + windowWidth) / 64 + 1;
    static_assert(windowWidth >= 64, "a sliding lane reads the bit leaving its frame from ringBits");
    unsigned long long ringBits[SIMD_LANES][ringWords];
    unsigned long long slidingLanes;

    // A batch stops once its outcome is fixed (batchDecided, acceptDecided).
    bool bpEarlyStop;
    bool bpAcceptMode;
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
    // targetOutputs widened to 32 bits for the per-lane gather.
    unsigned int targetDw[sequenceLength];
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

    unsigned long long rowMaskOf(unsigned long long laneMask) const
    {
        return (bpWidth == 32) ? ((laneMask & 0xFFFFFFFFULL) | (laneMask << 32)) : laneMask;
    }

    // code = t0 | t1 << 2 of base-3 entry e = t0 + 3 * t1.
    static unsigned int codeOfEntry(unsigned int e)
    {
        return (e % 3) | ((e / 3) << 2);
    }

    // Transpose and regroup permutations for 64- and 32-lane batches.
    void buildBpConstants()
    {
        const unsigned int base[4] = { 0, 8, 16, 24 };
        for (unsigned int j = 0; j < 8; ++j)
        {
            for (unsigned int k = 0; k < 8; ++k)
            {
                const unsigned int plane = 7 - k;
                bpPermIn[8 * j + k] = (unsigned char)((plane < 4) ? (base[plane] + j) : 32);
            }
        }
        const unsigned int base32[4] = { 0, 4, 8, 12 };
        for (unsigned int j = 0; j < 4; ++j)
        {
            for (unsigned int k = 0; k < 8; ++k)
            {
                const unsigned int plane = 7 - k;
                bpPermIn32[8 * j + k] = (unsigned char)((plane < 4) ? (base32[plane] + j) : 16);
            }
        }
        for (unsigned int slot = 0; slot < 4; ++slot)
        {
            for (unsigned int b = 0; b < 2; ++b)
            {
                for (unsigned int j = 0; j < 4; ++j)
                {
                    bpPermOut32[8 * slot + 4 * b + j] = (unsigned char)(8 * j + 2 * slot + b);
                }
            }
        }
        for (unsigned int s = 0; s < 4; ++s)
        {
            for (unsigned int b = 0; b < 2; ++b)
            {
                for (unsigned int j = 0; j < 8; ++j)
                {
                    bpPermOut[16 * s + 8 * b + j] = (unsigned char)(8 * j + 2 * s + b);
                }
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

    // Row order: clean evaluated rows, then fix-up rows by shape, then rows nothing evaluated reads.
    void buildOrder(const unsigned char* evalSet)
    {
        unsigned int k = 0;
        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            if (evalSet[n] && bpNeuronShape[n] == BP_CLEAN)
            {
                ordNeuron[k++] = n;
            }
        }
        bpCleanRows = k;
        for (unsigned int shape = 0; shape < BP_CLEAN; ++shape)
        {
            for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
            {
                if (evalSet[n] && bpNeuronShape[n] == shape)
                {
                    ordNeuron[k++] = n;
                }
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
        bpCleanGroups = bpCleanRows / 4;
        bpEvalGroups = (bpEvalRows + 3) / 4;

        const unsigned int rows = bpEvalGroups * 4;
        for (unsigned int i = 0; i < rows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            const unsigned int* w = &simdWire[n * numberOfNeighbors];
            bpRec[i] = (unsigned long long)intIdx[w[0]] | ((unsigned long long)intIdx[w[1]] << 16);
            bpRecB[i] = (intIdx[w[0]] << 4) | (intIdx[w[1]] << 20);
            const unsigned int shiftBits = 2 * (i & 3);
            const __m128i t = _mm_loadu_si128((const __m128i*)(const void*)bpTab[n]);
            _mm_storeu_si128((__m128i*)(void*)bpTabInt[i], _mm_sll_epi16(t, _mm_cvtsi32_si128((int)shiftBits)));
        }
        const unsigned int fixStart = bpCleanGroups * 4;
        if (rows > fixStart)
        {
            setMem(bpRowFix + fixStart, (rows - fixStart) * sizeof(bpRowFix[0]), 0);
        }
        for (unsigned int i = fixStart; i < rows; ++i)
        {
            bpRowShape[i] = (i < bpEvalRows) ? bpNeuronShape[ordNeuron[i]] : (unsigned char)BP_CLEAN;
        }
    }

    void buildRuns()
    {
        bpNumRuns = 0;
        for (unsigned int g = bpCleanGroups; g < bpEvalGroups; ++g)
        {
            const unsigned int i0 = g * 4;
            const unsigned char s0 = bpRowShape[i0];
            const bool uniform = (s0 != BP_CLEAN) && bpRowShape[i0 + 1] == s0 && bpRowShape[i0 + 2] == s0 && bpRowShape[i0 + 3] == s0;
            const unsigned char shape = uniform ? s0 : BP_MIXED;
            if (bpNumRuns > 0 && bpRunShape[bpNumRuns - 1] == shape && bpRunEnd[bpNumRuns - 1] == g)
            {
                bpRunEnd[bpNumRuns - 1] = g + 1;
            }
            else if (bpNumRuns < BP_MAX_RUNS)
            {
                bpRunShape[bpNumRuns] = shape;
                bpRunBegin[bpNumRuns] = g;
                bpRunEnd[bpNumRuns] = g + 1;
                ++bpNumRuns;
            }
            else
            {
                bpRunShape[bpNumRuns - 1] = BP_MIXED;
                bpRunEnd[bpNumRuns - 1] = bpEvalGroups;
                break;
            }
        }
    }

    // Every lane of every row starts UNKNOWN.
    void buildBpStartState()
    {
        if (bpWidth == 32)
        {
            for (unsigned long long i = 0; i < populationThreshold; ++i)
            {
                bpState32[0][i][0] = 0U;
                bpState32[0][i][1] = ~0U;
            }
            return;
        }
        for (unsigned long long i = 0; i < populationThreshold; ++i)
        {
            bpState[0][i][0] = 0ULL;
            bpState[0][i][1] = ~0ULL;
        }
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

        for (unsigned int n = 0; n < (unsigned int)populationThreshold; ++n)
        {
            unsigned char shape = BP_CLEAN;
            if (wireIsDirty[n])
            {
                unsigned int cnt[2] = { 0, 0 };
                for (unsigned int r = 0; r < 2; ++r)
                {
                    for (int k = wireFixupHead[n * numberOfNeighbors + r]; k >= 0; k = wireFixups[k].next)
                    {
                        ++cnt[r];
                    }
                }
                const unsigned int total = cnt[0] + cnt[1];
                if (cnt[0] >= 2 || cnt[1] >= 2)
                {
                    shape = BP_WGEN;
                }
                else if (total == 1)
                {
                    shape = (cnt[0] == 1) ? (unsigned char)BP_W1R0 : (unsigned char)BP_W1R1;
                }
                else if (total > 1)
                {
                    shape = BP_WPAD;
                }
            }
            bpNeuronShape[n] = shape;
        }
        buildOrder(wireEvalSet);

        unsigned int pos = 0;
        for (unsigned int i = bpCleanRows; i < bpEvalRows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            const unsigned int start = pos;
            if (bpRowShape[i] == BP_WPAD)
            {
                for (unsigned int r = 0; r < 2; ++r)
                {
                    const int k = wireFixupHead[n * numberOfNeighbors + r];
                    bpWireFix[pos].mask = (k >= 0) ? rowMaskOf(wireFixups[k].laneMask) : 0ULL;
                    bpWireFix[pos].alt = (k >= 0) ? intIdx[wireFixups[k].altOffset] : intIdx[simdWire[n * numberOfNeighbors + r]];
                    bpWireFix[pos].role = r;
                    ++pos;
                }
            }
            else
            {
                for (unsigned int r = 0; r < (unsigned int)numberOfNeighbors; ++r)
                {
                    for (int k = wireFixupHead[n * numberOfNeighbors + r]; k >= 0; k = wireFixups[k].next)
                    {
                        bpWireFix[pos].mask = rowMaskOf(wireFixups[k].laneMask);
                        bpWireFix[pos].alt = intIdx[wireFixups[k].altOffset];
                        bpWireFix[pos].role = r;
                        ++pos;
                    }
                }
            }
            bpRowFix[i] = start | ((pos - start) << 16);
        }
        bpNumFix = pos;
        buildRuns();

        buildBpStartState();
        return nLanes;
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

    // One tick of emits for all lanes: grade, slide each lane's frame, finish the lanes that stop.
    void processEmits(unsigned long long ctrlPlane1, unsigned long long out0, unsigned long long out1, __mmask64& activeMask, unsigned long long f0)
    {
        const unsigned long long emit = ~ctrlPlane1 & (unsigned long long)activeMask;
        if (!emit)
        {
            return;
        }
        const __m512i f0v = _mm512_set1_epi32((int)f0);
        const __m512i one = _mm512_set1_epi32(1);
        const __m512i two = _mm512_set1_epi32(2);
        const __m512i low6 = _mm512_set1_epi32(63);
        const __m512i lastRel = _mm512_set1_epi32((int)windowWidth - 1);
        const unsigned long long slidingBefore = slidingLanes;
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
            const __m512i target = _mm512_mask_i32gather_epi32(_mm512_setzero_si512(), g, cnt, (const void*)targetDw, 4);
            const __m512i trit = _mm512_mask_mov_epi32(_mm512_maskz_mov_epi32((__mmask16)(out0 >> (16 * q)), one),
                (__mmask16)(out1 >> (16 * q)), two);
            const __mmask16 w = _mm512_mask_cmpneq_epi32_mask(g, trit, target);
            const __m512i rel = _mm512_sub_epi32(cnt, f0v);
            const __mmask16 fl = _mm512_mask_cmpeq_epi32_mask(g, _mm512_and_si512(rel, low6), low6);
            const __mmask16 cp = _mm512_mask_cmpeq_epi32_mask(g, rel, lastRel);
            _mm512_storeu_si512((void*)(laneCount + 16 * q), _mm512_mask_add_epi32(cnt, e, cnt, one));
            const __m512i sum = _mm512_loadu_si512((const void*)(laneSum + 16 * q));
            _mm512_storeu_si512((void*)(laneSum + 16 * q), _mm512_mask_add_epi32(sum, (__mmask16)(w & ~(slidingBefore >> (16 * q))), sum, one));
            graded |= (unsigned long long)g << (16 * q);
            wrong |= (unsigned long long)w << (16 * q);
            full |= (unsigned long long)fl << (16 * q);
            complete |= (unsigned long long)cp << (16 * q);
        }
        if (!graded)
        {
            return;
        }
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
                activeMask = (__mmask64)(activeMask & ~(1ULL << l));
            }
        }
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

    void timeoutRemaining(__mmask64& active)
    {
        for (unsigned long long am = (unsigned long long)active; am; am &= am - 1)
        {
            dropLane(batchLane((unsigned int)_tzcnt_u64(am)));
        }
        active = 0;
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
    }

    // True once every lane before the first accepting one is known rejected; lanes still running get an invalid rating.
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
    // neuron-parallel engine from its current state, and the batch goes on without it.
    template<typename Word>
    void acceptHandoff(__mmask64& activeMask, unsigned long long ticks, const Word (*rows)[2])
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

    // Row operations of a batch: Lanes64 holds 64 lanes in zmm registers over bpState, Lanes32 holds 32 lanes in ymm
    // registers over bpState32. One byte per lane: code = t0 | t1 << 2 from the two source rows (bits 4-7 zero). The
    // unused bytes of the input permutation read the zero upper half of ab.
    struct Lanes64
    {
        using Word = unsigned long long;
        using Vec = __m512i;
        static constexpr bool wide = true;

        static Vec load(const unsigned char* p)
        {
            return _mm512_loadu_si512((const void*)p);
        }

        static Vec splat(unsigned long long v)
        {
            return _mm512_set1_epi64((long long)v);
        }

        static Vec row(const Word (*prev)[2], unsigned int r)
        {
            return _mm512_broadcast_i64x2(_mm_loadu_si128((const __m128i*)(const void*)prev[r]));
        }

        static Vec codeOf(__m256i ab, Vec permIn, Vec eyeRev)
        {
            return _mm512_gf2p8affine_epi64_epi8(eyeRev, _mm512_permutexvar_epi8(permIn, _mm512_inserti64x4(_mm512_setzero_si512(), ab, 0)), 0);
        }

        static Vec code(Vec a, Vec b, Vec permIn, Vec eyeRev)
        {
            return codeOf(_mm256_inserti128_si256(_mm512_castsi512_si256(a), _mm512_castsi512_si128(b), 1), permIn, eyeRev);
        }

        // The 16-entry table of a row looked up by each lane's code.
        static Vec look(Vec code, const unsigned char* table)
        {
            return _mm512_shuffle_epi8(_mm512_broadcast_i32x4(_mm_loadu_si128((const __m128i*)(const void*)table)), code);
        }

        // A row without fix-ups, its sources at byte offsets recB & 0xFFFF and recB >> 16.
        static Vec cleanRow(const Word (*prev)[2], unsigned int recB, unsigned long long, const unsigned char* table,
            Vec permIn, Vec eyeRev)
        {
            const unsigned char* base = (const unsigned char*)(const void*)prev;
            const __m256i ab = _mm256_inserti128_si256(_mm256_castsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)(base + (recB & 0xFFFF)))),
                _mm_loadu_si128((const __m128i*)(const void*)(base + (recB >> 16))), 1);
            return look(codeOf(ab, permIn, eyeRev), table);
        }

        // Lanes in f.mask read the alternate source row.
        static Vec merge(const Word (*prev)[2], Vec base, const BpWireFix& f)
        {
            return _mm512_ternarylogic_epi64(splat(f.mask), row(prev, f.alt), base, 0xCA);
        }

        // Four rows' outputs transposed back into bit-planes and stored with one write.
        static void store4(Word (*out)[2], unsigned int i0, Vec o0, Vec o1, Vec o2, Vec o3, Vec permOut, Vec eye)
        {
            const Vec packed = _mm512_or_si512(_mm512_ternarylogic_epi64(o0, o1, o2, 0xFE), o3);
            _mm512_storeu_si512((void*)out[i0], _mm512_permutexvar_epi8(permOut, _mm512_gf2p8affine_epi64_epi8(eye, packed, 0)));
        }
    };

    struct Lanes32
    {
        using Word = unsigned int;
        using Vec = __m256i;
        static constexpr bool wide = false;

        static Vec load(const unsigned char* p)
        {
            return _mm256_loadu_si256((const __m256i*)(const void*)p);
        }

        static Vec splat(unsigned long long v)
        {
            return _mm256_set1_epi64x((long long)v);
        }

        static Vec row(const Word (*prev)[2], unsigned int r)
        {
            return _mm256_broadcastq_epi64(_mm_loadl_epi64((const __m128i*)(const void*)prev[r]));
        }

        static Vec codeOf(__m128i ab, Vec permIn, Vec eyeRev)
        {
            return _mm256_gf2p8affine_epi64_epi8(eyeRev, _mm256_permutexvar_epi8(permIn, _mm256_inserti128_si256(_mm256_setzero_si256(), ab, 0)), 0);
        }

        static Vec code(Vec a, Vec b, Vec permIn, Vec eyeRev)
        {
            return codeOf(_mm_unpacklo_epi64(_mm256_castsi256_si128(a), _mm256_castsi256_si128(b)), permIn, eyeRev);
        }

        static Vec look(Vec code, const unsigned char* table)
        {
            return _mm256_shuffle_epi8(_mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)table)), code);
        }

        // A row without fix-ups, its sources at row indices rec & 0xFFFF and (rec >> 16) & 0xFFFF.
        static Vec cleanRow(const Word (*prev)[2], unsigned int, unsigned long long rec, const unsigned char* table,
            Vec permIn, Vec eyeRev)
        {
            const __m128d lo = _mm_load_sd((const double*)(const void*)prev[(unsigned int)(rec & 0xFFFF)]);
            const __m128i ab = _mm_castpd_si128(_mm_loadh_pd(lo, (const double*)(const void*)prev[(unsigned int)((rec >> 16) & 0xFFFF)]));
            return look(codeOf(ab, permIn, eyeRev), table);
        }

        static Vec merge(const Word (*prev)[2], Vec base, const BpWireFix& f)
        {
            return _mm256_ternarylogic_epi64(splat(f.mask), row(prev, f.alt), base, 0xCA);
        }

        static void store4(Word (*out)[2], unsigned int i0, Vec o0, Vec o1, Vec o2, Vec o3, Vec permOut, Vec eye)
        {
            const Vec packed = _mm256_or_si256(_mm256_ternarylogic_epi64(o0, o1, o2, 0xFE), o3);
            _mm256_storeu_si256((__m256i*)(void*)out[i0], _mm256_permutexvar_epi8(permOut, _mm256_gf2p8affine_epi64_epi8(eye, packed, 0)));
        }
    };

    // Row i from its two source rows with its fix-ups applied. BP_WGEN applies the fix-up list of a row of any shape.
    template<typename W, unsigned int SHAPE>
    typename W::Vec bpFixRow(const typename W::Word (*prev)[2], unsigned int i, typename W::Vec permIn, typename W::Vec eyeRev) const
    {
        const unsigned long long r = bpRec[i];
        const unsigned int fx = bpRowFix[i] & 0xFFFF;
        typename W::Vec a = W::row(prev, (unsigned int)(r & 0xFFFF));
        typename W::Vec b = W::row(prev, (unsigned int)((r >> 16) & 0xFFFF));
        if (SHAPE == BP_W1R0 || SHAPE == BP_WPAD)
        {
            a = W::merge(prev, a, bpWireFix[fx]);
        }
        if (SHAPE == BP_W1R1)
        {
            b = W::merge(prev, b, bpWireFix[fx]);
        }
        if (SHAPE == BP_WPAD)
        {
            b = W::merge(prev, b, bpWireFix[fx + 1]);
        }
        if (SHAPE == BP_WGEN)
        {
            const unsigned int fixEnd = fx + (bpRowFix[i] >> 16);
            for (unsigned int k = fx; k < fixEnd; ++k)
            {
                const BpWireFix& f = bpWireFix[k];
                if (f.role == 0)
                {
                    a = W::merge(prev, a, f);
                }
                else
                {
                    b = W::merge(prev, b, f);
                }
            }
        }
        return W::look(W::code(a, b, permIn, eyeRev), bpTabInt[i]);
    }

    // Groups gBegin..gEnd-1 of four rows each.
    template<typename W, unsigned int SHAPE>
    void bpShapeRun(const typename W::Word (*prev)[2], typename W::Word (*out)[2], unsigned int gBegin, unsigned int gEnd,
        typename W::Vec permIn, typename W::Vec permOut, typename W::Vec eye, typename W::Vec eyeRev) const
    {
        for (unsigned int g = gBegin; g < gEnd; ++g)
        {
            const unsigned int i0 = g * 4;
            const typename W::Vec o0 = bpFixRow<W, SHAPE>(prev, i0 + 0, permIn, eyeRev);
            const typename W::Vec o1 = bpFixRow<W, SHAPE>(prev, i0 + 1, permIn, eyeRev);
            const typename W::Vec o2 = bpFixRow<W, SHAPE>(prev, i0 + 2, permIn, eyeRev);
            const typename W::Vec o3 = bpFixRow<W, SHAPE>(prev, i0 + 3, permIn, eyeRev);
            W::store4(out, i0, o0, o1, o2, o3, permOut, eye);
        }
    }

    // Loads lane c of the lane rows into the neuron-parallel engine: the lane's wiring (the batch base and its
    // fix-ups), the trits of the evaluated rows, and the graded bits of its frame in ring. Rows outside the evaluated
    // set cannot reach the output on the lane's wiring and start UNKNOWN.
    template<typename Word>
    void loadLaneNP(unsigned int c, const Word (*rows)[2])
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
        buildGatherControlsFrom(batchNeighborIndices);
        // During a batch batchNeighborIndices and simdWire hold the same base wiring.
        for (unsigned int i = 0; i < numWireTouchedSlots; ++i)
        {
            const unsigned int slot = wireTouchedSlots[i];
            batchNeighborIndices[slot] = simdWire[slot];
        }

        packPlanesUnknown();
        for (unsigned int i = 0; i < bpEvalRows; ++i)
        {
            const unsigned int n = ordNeuron[i];
            const unsigned char bit = (unsigned char)(1u << (n & 7));
            const unsigned char b0 = (((rows[i][0] >> c) & 1u) != 0) ? bit : (unsigned char)0;
            const unsigned char b1 = (((rows[i][1] >> c) & 1u) != 0) ? bit : (unsigned char)0;
            plane0[n >> 3] = (unsigned char)((plane0[n >> 3] & ~bit) | b0);
            plane1[n >> 3] = (unsigned char)((plane1[n >> 3] & ~bit) | b1);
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

    // Finishes lane c on the neuron-parallel engine, continued from its state after tick ticks.
    template<typename Word>
    void finishLaneNP(unsigned int c, const Word (*rows)[2], unsigned long long ticks, unsigned int doomBound, __mmask64& activeMask)
    {
        loadLaneNP(c, rows);
        shift = bpF0;
        const Rating r = advanceFrom(ticks, (unsigned long long)laneCount[c], laneSum[c], doomBound);
        shift = bpF0;
        if (r.shift != bpF0)
        {
            slidingLanes |= 1ULL << c;
        }
        finishLane(c, r.isValid() ? r.error : INFINITE_ERROR, r.isValid() ? r.shift : 0U);
        activeMask = (__mmask64)(((unsigned long long)activeMask) & ~(1ULL << c));
    }

    // Finishes the batch on the neuron-parallel engine: the lanes in keep, in lane order, until the batch is decided.
    // The other running lanes cannot change the outcome and finish with an invalid rating.
    template<typename Word>
    void finishOnNP(__mmask64& activeMask, unsigned long long keep, const Word (*rows)[2], unsigned long long ticks)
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

    // Kept lanes as runs of consecutive lanes: run k moves bits from[k].. of a lane mask to bits to[k]..
    struct LaneRuns
    {
        unsigned int from[32];
        unsigned int to[32];
        unsigned long long bits[32];
        unsigned int count;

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

    // Moves the kept lanes of the evaluated rows of bpState[srcIdx] and their bookkeeping to lanes 0.. of
    // bpState32[0], in lane order. The other running lanes cannot change the batch's outcome and finish with an
    // invalid rating.
    void compactTo32(unsigned long long keep, unsigned long long active, unsigned int srcIdx)
    {
        LaneRuns runs;
        runs.count = 0;
        unsigned int c = 0;
        unsigned long long m = keep;
        while (m != 0)
        {
            const unsigned int from = (unsigned int)_tzcnt_u64(m);
            const unsigned int len = (unsigned int)_tzcnt_u64(~(m >> from));
            runs.from[runs.count] = from;
            runs.to[runs.count] = c;
            runs.bits[runs.count] = (1ULL << len) - 1ULL;
            m &= ~(runs.bits[runs.count] << from);
            ++runs.count;
            for (unsigned int k = 0; k < len; ++k)
            {
                laneMap[c] = from + k;
                ++c;
            }
        }
        for (unsigned long long dm = active & ~keep; dm; dm &= dm - 1)
        {
            dropLane((unsigned int)_tzcnt_u64(dm));
        }
        const unsigned int rows = bpEvalGroups * 4;
        for (unsigned int i = 0; i < rows; ++i)
        {
            bpState32[0][i][0] = (unsigned int)runs.pack(bpState[srcIdx][i][0]);
            bpState32[0][i][1] = (unsigned int)runs.pack(bpState[srcIdx][i][1]);
        }
        for (unsigned int k = 0; k < bpNumFix; ++k)
        {
            const unsigned long long m32 = runs.pack(bpWireFix[k].mask);
            bpWireFix[k].mask = m32 | (m32 << 32);
        }
        for (unsigned int j = 0; j < c; ++j)
        {
            const unsigned int o = laneMap[j];
            if (o != j)
            {
                laneCount[j] = laneCount[o];
                laneSum[j] = laneSum[o];
                laneBits[j] = laneBits[o];
                copyMem(ringBits[j], ringBits[o], sizeof(ringBits[0]));
            }
        }
        slidingLanes = runs.pack(slidingLanes);
        bpExploitKept = runs.pack(bpExploitLanes);
        bpNumKept = c;
        bpRelevant = laneMaskOf(c);
        laneMapped = true;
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
        slidingLanes = 0;
        bpFinishedLanes = 0;
        bpAcceptLanes = 0;
        if (bpWidth == 32)
        {
            runTicks<Lanes32>(laneMaskOf(nLanes), 0, bpState32, bpPermIn32, bpPermOut32);
        }
        else
        {
            runTicks<Lanes64>(laneMaskOf(nLanes), 0, bpState, bpPermIn, bpPermOut);
        }
    }

    // Ticks the batch from buffer 0 of state, which holds the state after tick startTicks, until every lane finishes,
    // times out, or the batch is decided. A 64-lane batch goes on 32 lanes wide once at most 32 lanes can change its
    // outcome, and a batch finishes on the neuron-parallel engine once at most npTailLanes lanes can.
    template<typename W>
    void runTicks(__mmask64 active, unsigned long long startTicks, typename W::Word (*state)[maxNumberOfNeurons][2],
        const unsigned char* permInBytes, const unsigned char* permOutBytes)
    {
        using Vec = typename W::Vec;
        using Word = typename W::Word;
        const Vec permIn = W::load(permInBytes);
        const Vec permOut = W::load(permOutBytes);
        const Vec eye = W::splat(0x8040201008040201ULL);
        const Vec eyeRev = W::splat(0x0102040810204080ULL);
        const unsigned int cleanGroups = bpCleanGroups;
        const unsigned int numRuns = bpNumRuns;
        const unsigned int io = intIdx[outputNeuron];
        const unsigned long long f0 = bpF0;
        unsigned int prevIdx = 0;
        unsigned int outIdx = 1;
        unsigned long long ticks = startTicks;
        while (active)
        {
            ++ticks;
            if (ticks >= maxNumberOfTicks)
            {
                timeoutRemaining(active);
                break;
            }
            const Word (*prev)[2] = state[prevIdx];
            Word (*out)[2] = state[outIdx];
            for (unsigned int g = 0; g < cleanGroups; ++g)
            {
                const unsigned int* recB = bpRecB + g * 4;
                const unsigned long long* rec = bpRec + g * 4;
                const unsigned char (*tab)[16] = bpTabInt + g * 4;
                const Vec o0 = W::cleanRow(prev, recB[0], rec[0], tab[0], permIn, eyeRev);
                const Vec o1 = W::cleanRow(prev, recB[1], rec[1], tab[1], permIn, eyeRev);
                const Vec o2 = W::cleanRow(prev, recB[2], rec[2], tab[2], permIn, eyeRev);
                const Vec o3 = W::cleanRow(prev, recB[3], rec[3], tab[3], permIn, eyeRev);
                W::store4(out, g * 4, o0, o1, o2, o3, permOut, eye);
            }
            for (unsigned int k = 0; k < numRuns; ++k)
            {
                const unsigned int gb = bpRunBegin[k];
                const unsigned int ge = bpRunEnd[k];
                switch (bpRunShape[k])
                {
                case BP_W1R0: bpShapeRun<W, BP_W1R0>(prev, out, gb, ge, permIn, permOut, eye, eyeRev); break;
                case BP_W1R1: bpShapeRun<W, BP_W1R1>(prev, out, gb, ge, permIn, permOut, eye, eyeRev); break;
                case BP_WPAD: bpShapeRun<W, BP_WPAD>(prev, out, gb, ge, permIn, permOut, eye, eyeRev); break;
                default: bpShapeRun<W, BP_WGEN>(prev, out, gb, ge, permIn, permOut, eye, eyeRev); break;
                }
            }
            processEmits(out[io][1], out[io][0], out[io][1], active, f0);
            if (bpEarlyStop && batchDecided(active))
            {
                break;
            }
            if (bpAcceptMode && (ticks & (handoffPeriod - 1)) == 0 && ticks >= handoffStart)
            {
                acceptHandoff(active, ticks, out);
            }
            if (bpAcceptMode && acceptDecided(active))
            {
                break;
            }
            const unsigned long long keep = bpEarlyStop ? bpRelevant : (unsigned long long)active;
            const unsigned int kept = bitCount(keep);
            if (keep != 0 && kept <= npTailLanes)
            {
                finishOnNP(active, keep, out, ticks);
                break;
            }
            if constexpr (W::wide)
            {
                if (keep != 0 && kept <= 32)
                {
                    compactTo32(keep, (unsigned long long)active, outIdx);
                    runTicks<Lanes32>(laneMaskOf(bpNumKept), ticks, bpState32, bpPermIn32, bpPermOut32);
                    return;
                }
            }
            const unsigned int tmp = prevIdx;
            prevIdx = outIdx;
            outIdx = tmp;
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

    // Walk driver. Lane 0 of the first batch rates the unmutated network; best is recorded on every exploit
    // step that ties or beats it, folded neutral steps included. After speculationBatchCap batches the rest
    // of the walk goes one step at a time.
    Rating computeScoreFromCurrentSimd(unsigned int L, unsigned long long K)
    {
        buildBpConstants();
        buildBpTab();
        for (unsigned long long t = 0; t < sequenceLength; ++t)
        {
            targetDw[t] = targetOutputs[t];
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
            if (scanForAccept(firstLane, nLanes, cur, K, acceptedLane, acceptedRating))
            {
                undoWiringNeutralsBack(laneUndoMarker[acceptedLane]);

                const unsigned long long winStep = laneStepOf[acceptedLane];
                nextWidth = (acceptedLane - firstLane < 32) ? 32u : 64u;
                stepMode = (acceptedLane == firstLane);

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

    // A canonical L takes the mutation-parallel walk, anything else the neuron-parallel one.
    Rating computeScoreFromCurrent(unsigned int L, unsigned long long K)
    {
        buildGatherControls();
        buildTableArea();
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
    // AVX2: one step at a time; score() replays from tick 0 for every frame, like the reference.
    static_assert(numberOfNeighbors == 2 && lutSize == 9, "the AVX2 tick assumes 2 neighbors");
    static_assert(populationThreshold % 16 == 0, "the gather tick walks 16 neurons per iteration");

    // Gather tick: sources one array per slot, LUT 2 bits per entry per neuron.
    unsigned int slotIndex[numberOfNeighbors][maxNumberOfNeurons];
    unsigned long long packedLut[maxNumberOfNeurons];

    void buildGatherCaches()
    {
        for (unsigned long long n = 0; n < populationThreshold; ++n)
        {
            for (unsigned long long j = 0; j < numberOfNeighbors; ++j)
            {
                slotIndex[j][n] = neighborIndices[n * numberOfNeighbors + j];
            }
            unsigned long long packed = 0;
            for (unsigned long long e = 0; e < lutSize; ++e)
            {
                packed |= (unsigned long long)(curLut[n * lutSize + e] & 3) << (2 * e);
            }
            packedLut[n] = packed;
        }
        setMem(neuronPrev + maxNumberOfNeurons, 4, 0);
    }

    // Eight source trits, one per 32-bit lane.
    static __m256i gatherSlot(const unsigned char* prev, const unsigned int* idx)
    {
        const __m256i raw = _mm256_i32gather_epi32((const int*)(const void*)prev,
            _mm256_loadu_si256((const __m256i*)(const void*)idx), 1);
        return _mm256_and_si256(raw, _mm256_set1_epi32(0xFF));
    }

    // 2 * (t0 + 3 * t1): the entry's bit offset inside the neuron's packed word.
    static __m256i lutBitOffset(__m256i t0, __m256i t1)
    {
        const __m256i a = _mm256_add_epi32(t1, _mm256_slli_epi32(t1, 1));
        return _mm256_slli_epi32(_mm256_add_epi32(t0, a), 1);
    }

    // Eight trits, one in the low byte of each 32-bit lane.
    __m256i readPackedLut(unsigned long long n, __m256i offset) const
    {
        const __m256i entryMask = _mm256_set1_epi64x(3);
        const __m256i wordsLo = _mm256_loadu_si256((const __m256i*)(const void*)(packedLut + n));
        const __m256i wordsHi = _mm256_loadu_si256((const __m256i*)(const void*)(packedLut + n + 4));
        const __m256i lo = _mm256_and_si256(_mm256_srlv_epi64(wordsLo,
            _mm256_cvtepu32_epi64(_mm256_castsi256_si128(offset))), entryMask);
        const __m256i hi = _mm256_and_si256(_mm256_srlv_epi64(wordsHi,
            _mm256_cvtepu32_epi64(_mm256_extracti128_si256(offset, 1))), entryMask);
        return _mm256_permutevar8x32_epi32(
            _mm256_blend_epi32(lo, _mm256_slli_epi64(hi, 32), 0xAA),
            _mm256_setr_epi32(0, 2, 4, 6, 1, 3, 5, 7));
    }

    // The low byte of each 32-bit lane, written as eight bytes.
    static void storeEight(unsigned char* out, __m256i v)
    {
        const __m256i pick = _mm256_setr_epi8(
            0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
            0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
        const __m256i packed = _mm256_shuffle_epi8(v, pick);
        _mm_storel_epi64((__m128i*)(void*)out, _mm_unpacklo_epi32(
            _mm256_castsi256_si128(packed), _mm256_extracti128_si256(packed, 1)));
    }

    // One tick over every neuron, 16 at a time.
    void tickGather()
    {
        copyMem(neuronPrev, neuronOut, maxNumberOfNeurons);
        for (unsigned long long n = 0; n < populationThreshold; n += 16)
        {
            const __m256i a0 = gatherSlot(neuronPrev, slotIndex[0] + n);
            const __m256i a1 = gatherSlot(neuronPrev, slotIndex[1] + n);
            const __m256i b0 = gatherSlot(neuronPrev, slotIndex[0] + n + 8);
            const __m256i b1 = gatherSlot(neuronPrev, slotIndex[1] + n + 8);
            storeEight(neuronOut + n, readPackedLut(n, lutBitOffset(a0, a1)));
            storeEight(neuronOut + n + 8, readPackedLut(n + 8, lutBitOffset(b0, b1)));
        }
    }

    void startTicks()
    {
        buildGatherCaches();
        setMem(neuronOut, maxNumberOfNeurons, TRIT_UNKNOWN);
    }

    void tick()
    {
        tickGather();
    }

    unsigned int tritOf(unsigned int n) const
    {
        return neuronOut[n];
    }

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

    // Slides the frame while it is mastered, one score() per frame; stops at shiftLimit.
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
