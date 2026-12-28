#define NO_UEFI

#include "gtest/gtest.h"

#if !defined(__AVX512F__)

#include <iostream>

TEST(TestQubicScoreFunction, RequiresAvx512)
{
    std::cout << "[score] skipped: the score engine only runs on AVX-512, build the tests with AVX-512 to run them" << std::endl;
}

#else

#define ENABLE_PROFILING 0

#include "../src/public_settings.h"
#include "../src/mining/score_bpp9000.h"
#include "../src/mining/task_file.h"
#include "../src/score.h"

#include "score_bpp9000_reference.h"
#include "score_params.h"

#include "utils.h"

#include <vector>
#include <array>
#include <tuple>
#include <memory>
#include <string>
#include <fstream>
#include <utility>
#include <thread>
#include <cstring>
#include <chrono>
#include <atomic>
#include <iostream>
#include <cstddef>

using namespace score_params;
using namespace test_utils;

static const std::string TASK_FILE_NAME = "data/example_task_bpp9000.bin";
static const std::string SAMPLES_FILE_NAME = "data/samples_bpp9000.csv";

static const std::string PRODUCTION_TASK_FILE_NAME = "data/bpp9000.task";
static const std::string PRODUCTION_FILE_NAME = "data/gt_production.csv";
static const std::string PRODUCTION_ANT_FILE_NAME = "data/gt_ant_production.csv";
static const std::string PRODUCTION_POSITIVE_FILE_NAME = "data/gt_ant_positive.csv";

// true  = ALSO run the engine-vs-reference cross-check on random tasks, for isolating a divergence.
static bool gCompareReference = true;   // engine vs the scalar reference: the SIMD bit-exactness check

// The engine-vs-reference tests when gCompareReference = true, 0 runs all rows.
static constexpr unsigned long long ENGINE_VS_REFERENCE_SAMPLES = 32;
// Chains of gt_ant_positive.csv to run, 0 runs all chains.
static constexpr unsigned int POSITIVE_SAMPLE_CHAINS = 2;
// Worker threads for the parallel path; min with hardware_concurrency and numSamples. 0 falls back to 1 (serial).
static constexpr unsigned int TEST_NUMBER_OF_THREADS = 4;

// Worker threads for the Bpp9000Profile timing run, pinned so the figure stays comparable.
static constexpr unsigned int MAX_NUMBER_OF_PROFILING_THREADS = 12;
// Chains of gt_ant_production.csv the timing run walks, 0 runs all. A multiple of
// MAX_NUMBER_OF_PROFILING_THREADS keeps every worker loaded to the end.
static constexpr unsigned int PROFILING_NUMBER_OF_CHAINS = 48;

static std::string trim(const std::string& s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
    {
        return "";
    }
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static std::vector<unsigned char> readBinaryFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// samples_bpp9000.csv: header + rows of "seed, publickey, nonce" (each 32-byte hex).
static void loadSamples(std::vector<m256i>& seeds, std::vector<m256i>& pubkeys, std::vector<m256i>& nonces, unsigned long long limit)
{
    auto rows = readCSV(SAMPLES_FILE_NAME);
    ASSERT_GT(rows.size(), 1u) << "missing/empty " << SAMPLES_FILE_NAME;
    unsigned long long n = rows.size() - 1;   // minus header
    if (limit != 0 && n > limit)
    {
        n = limit;
    }
    for (unsigned long long i = 0; i < n; ++i)
    {
        seeds.push_back(hexTo32Bytes(trim(rows[i + 1][0]), 32));
        pubkeys.push_back(hexTo32Bytes(trim(rows[i + 1][1]), 32));
        nonces.push_back(hexTo32Bytes(trim(rows[i + 1][2]), 32));
    }
}

// Build synthetic task
template<typename Cfg>
static void buildSyntheticTask(const unsigned char* pool, std::vector<unsigned char>& topoBlock, std::vector<unsigned char>& dataBlock)
{
    constexpr unsigned long long N = Cfg::numberOfInputNeurons;
    constexpr unsigned long long M = Cfg::numberOfOutputNeurons;
    constexpr unsigned long long T = Cfg::sequenceLength;
    constexpr unsigned long long P = Cfg::populationThreshold;
    constexpr unsigned long long K = Cfg::numberOfNeighbors;

    const unsigned long long need = P * K + (N + M + 1) + T * N + T * M;
    const unsigned long long padded = ((need + 63) / 64) * 64;   // random2 draws multiples of 64
    std::vector<unsigned char> rnd(padded);
    unsigned char taskSeed[32] = {};
    score_engine::random2(taskSeed, pool, rnd.data(), padded);

    unsigned long long off = 0;

    // Each neuron gets K distinct neighbours, none the neuron itself. On a clash, bump +1 mod P (this
    // consumes the same P*K random bytes, so the draw stream stays deterministic).
    std::vector<unsigned int> neighborIndices(P * K);
    for (unsigned long long n = 0; n < P; ++n)
    {
        for (unsigned long long j = 0; j < K; ++j)
        {
            unsigned int cand = (unsigned int)(rnd[off++] % P);
            bool ok = false;
            while (!ok)
            {
                ok = (cand != (unsigned int)n);
                for (unsigned long long p = 0; p < j && ok; ++p)
                {
                    if (neighborIndices[n * K + p] == cand)
                    {
                        ok = false;
                    }
                }
                if (!ok)
                {
                    cand = (unsigned int)((cand + 1) % P);
                }
            }
            neighborIndices[n * K + j] = cand;
        }
    }

    std::vector<char> used(P, 0);
    auto pickDistinct = [&]() -> unsigned int
    {
        unsigned int idx = (unsigned int)(rnd[off++] % P);
        while (used[idx])
        {
            idx = (unsigned int)((idx + 1) % P);
        }
        used[idx] = 1;
        return idx;
    };

    std::vector<unsigned int> inputNeuronIndices(N);
    for (unsigned long long i = 0; i < N; ++i)
    {
        inputNeuronIndices[i] = pickDistinct();
    }
    std::vector<unsigned int> outputNeuronIndices(M);
    for (unsigned long long i = 0; i < M; ++i)
    {
        outputNeuronIndices[i] = pickDistinct();
    }
    unsigned int signalNeuronIndex = pickDistinct();

    topoBlock.resize(score_task_file::topologyBytes((unsigned int)N, (unsigned int)M, (unsigned int)P, (unsigned int)K));
    score_task_file::serializeTopologyBlock((unsigned int)N, (unsigned int)M, (unsigned int)P, (unsigned int)K,
                                      inputNeuronIndices.data(), outputNeuronIndices.data(),
                                      signalNeuronIndex, neighborIndices.data(), topoBlock.data());

    std::vector<unsigned char> inputsTrits(T * N);
    for (unsigned long long i = 0; i < T * N; ++i)
    {
        inputsTrits[i] = (unsigned char)(rnd[off++] % 3);
    }
    std::vector<unsigned char> outputsTrits(T * M);
    for (unsigned long long i = 0; i < T * M; ++i)
    {
        outputsTrits[i] = (unsigned char)(rnd[off++] % 3);
    }

    dataBlock.resize(score_task_file::dataBytes((unsigned int)N, (unsigned int)M, T));
    score_task_file::packDataBlock((unsigned int)N, (unsigned int)M, T, inputsTrits.data(), outputsTrits.data(), dataBlock.data());
}

// Threading helpers: workerThreadCount() picks the thread count; runWorkers() spawns that many threads,
// each running worker(threadIdx, numThreads) on its strided sample slice [threadIdx, +numThreads, ...].
// Runs inline when a single thread is enough.
static unsigned int workerThreadCount(unsigned long long numSamples)
{
    unsigned int hw = std::thread::hardware_concurrency();
    if (hw == 0)
    {
        hw = 1;
    }
    unsigned int requested = (TEST_NUMBER_OF_THREADS == 0) ? 1u : TEST_NUMBER_OF_THREADS;   // 0 falls back to 1 (serial)
    unsigned int chosen = (hw < requested) ? hw : requested;                                // min(hardware_concurrency, requested)
    return (unsigned int)((numSamples < (unsigned long long)chosen) ? numSamples : (unsigned long long)chosen);   // no more than one thread per sample
}

template<typename Worker>
static void runWorkers(unsigned int numThreads, const Worker& worker)
{
    if (numThreads <= 1)
    {
        worker(0u, 1u);
        return;
    }
    std::vector<std::thread> threads;
    for (unsigned int t = 0; t < numThreads; ++t)
    {
        threads.emplace_back(worker, t, numThreads);
    }
    for (auto& th : threads)
    {
        th.join();
    }
}

// Fill `pool` with the random2 pool derived from `seed` (state is a throwaway scratch buffer).
static void generatePool(const m256i& seed, std::vector<unsigned char>& pool)
{
    std::vector<unsigned char> state(score_engine::STATE_SIZE);
    pool.resize(score_engine::POOL_VEC_PADDING_SIZE);
    score_engine::generateRandom2Pool(seed.m256i_u8, state.data(), pool.data());
}

// Pointers to the topology and data blocks inside a task file, for a config's first-T-rows subview.
struct TaskBlocks
{
    const unsigned char* topo;
    const unsigned char* data;
};

template<typename Cfg>
static TaskBlocks taskSubview(const std::vector<unsigned char>& taskBytes)
{
    // The config's N/M must equal the task file's; the data is offset past the topology, sized by the
    // file's own header (so a task written at any population subviews correctly).
    const score_task_file::TaskFileHeader* h = (const score_task_file::TaskFileHeader*)taskBytes.data();
    EXPECT_EQ(h->numInputTrits, (unsigned int)Cfg::numberOfInputNeurons) << "task file N != config N";
    EXPECT_EQ(h->numOutputTrits, (unsigned int)Cfg::numberOfOutputNeurons) << "task file M != config M";
    EXPECT_GE(h->numPairs, (unsigned long long)Cfg::sequenceLength) << "task file T < config T";
#if BPP9000_TASK_HAS_TOPOLOGY
    EXPECT_EQ(h->population, (unsigned int)Cfg::populationThreshold) << "task file P != config P";
    EXPECT_EQ(h->numNeighbors, (unsigned int)Cfg::numberOfNeighbors) << "task file K != config K";
#endif

    const unsigned long long topoBytes = score_task_file::topologyBytes(
        h->numInputTrits, h->numOutputTrits, h->population, h->numNeighbors);
    const unsigned char* topo = taskBytes.data() + sizeof(score_task_file::TaskFileHeader);
    return { topo, topo + topoBytes };
}

// A fresh engine loaded with the task; nullptr (and a recorded failure) if the task is rejected.
template<typename Cfg>
static std::unique_ptr<score_engine::ScoreBpp9000<Cfg>> makeEngine(const unsigned char* topo, const unsigned char* data)
{
    auto engine = std::make_unique<score_engine::ScoreBpp9000<Cfg>>();
    engine->initMemory();
    if (!engine->loadTaskFromMemory(topo, data))
    {
        ADD_FAILURE() << "loadTaskFromMemory failed (T=" << Cfg::sequenceLength << ")";
        return nullptr;
    }
    return engine;
}

// The node's childAnnHash of a network (qubic.cpp folds it into resourceTestingDigest); the childAnnHash
// golden columns hold this value for each row's best network.
template<typename Cfg>
static unsigned int childAnnHash(const typename score_engine::ScoreBpp9000<Cfg>::ANN& ann)
{
    unsigned int hash = 0;
    KangarooTwelve(&ann, sizeof(ann), &hash, sizeof(hash));
    return hash;
}

template<typename Cfg>
static void referenceLoadAnn(score_bpp9000_reference::Miner<Cfg>& ref, const typename score_engine::ScoreBpp9000<Cfg>::ANN& ann)
{
    for (unsigned long long i = 0; i < Cfg::populationThreshold * Cfg::numberOfNeighbors; ++i)
    {
        ref.neighborIndices[i] = ann.neighbor[i];
    }
}

template<typename Cfg>
static void referenceBestAnn(const score_bpp9000_reference::Miner<Cfg>& ref, typename score_engine::ScoreBpp9000<Cfg>::ANN& out)
{
    for (unsigned long long i = 0; i < Cfg::populationThreshold * Cfg::numberOfNeighbors; ++i)
    {
        out.neighbor[i] = (unsigned short)ref.bestNeighborIndices[i];
    }
}

template<typename Cfg>
static score_engine::Rating referenceScoreFromParent(score_bpp9000_reference::Miner<Cfg>& ref,
    const typename score_engine::ScoreBpp9000<Cfg>::ANN& parent, unsigned long long parentShift, unsigned long long limit,
    const m256i& pubkey, const m256i& nonce, const m256i& anchor, typename score_engine::ScoreBpp9000<Cfg>::ANN& outAnn)
{
    using Ref = score_bpp9000_reference::Miner<Cfg>;
    referenceLoadAnn<Cfg>(ref, parent);
    ref.deriveMutationSeeds(pubkey.m256i_u8, nonce.m256i_u8, anchor.m256i_u8);
    const score_engine::Rating rating = ref.computeScoreFromParentShift(parentShift, limit,
        Ref::changesPerStep(nonce.m256i_u8), nonce.m256i_u8[2]);
    referenceBestAnn<Cfg>(ref, outAnn);
    return rating;
}

// ScoreBpp9000 vs the reference on a random task. Used to debug a mismatch.
// Note: each thread's reference owns a full pool, so this path costs ~512MB per thread.
template<typename Cfg>
static void runRefVsEngineConfig(const std::vector<m256i>& seeds, const std::vector<m256i>& pubkeys, const std::vector<m256i>& nonces)
{
    std::vector<unsigned char> enginePool;
    generatePool(seeds[0], enginePool);

    // One task (all samples share the seed -> same task); shared read-only across threads.
    std::vector<unsigned char> topo;
    std::vector<unsigned char> data;
    buildSyntheticTask<Cfg>(enginePool.data(), topo, data);

    runWorkers(workerThreadCount(seeds.size()), [&](unsigned int threadIdx, unsigned int numThreads)
    {
        auto engine = makeEngine<Cfg>(topo.data(), data.data());
        if (!engine)
        {
            return;
        }
        auto ref = std::make_unique<score_bpp9000_reference::Miner<Cfg>>();
        ref->initialize(seeds[0].m256i_u8);   // reference's own pool (own generator), once per thread
        if (!ref->loadTaskFromMemory(topo.data(), data.data()))
        {
            ADD_FAILURE() << "reference loadTaskFromMemory failed";
            return;
        }
        auto engineAnn = std::make_unique<typename score_engine::ScoreBpp9000<Cfg>::ANN>();
        auto refAnn = std::make_unique<typename score_engine::ScoreBpp9000<Cfg>::ANN>();
        for (unsigned long long s = threadIdx; s < seeds.size(); s += numThreads)
        {
            const m256i& n = nonces[s];
            const score_engine::Rating eng = engine->computeScore(pubkeys[s].m256i_u8, n.m256i_u8, enginePool.data());
            const score_engine::Rating r = ref->computeScore(pubkeys[s].m256i_u8, n.m256i_u8);
            EXPECT_EQ(eng.error, r.error) << "sample " << s;
            EXPECT_EQ(eng.shift, r.shift) << "sample " << s;
            EXPECT_EQ(engine->parentRating.error, ref->parentRating.error) << "parent rating, sample " << s;
            EXPECT_EQ(engine->parentRating.shift, ref->parentRating.shift) << "parent rating, sample " << s;
            engine->getBestANN(*engineAnn);
            referenceBestAnn<Cfg>(*ref, *refAnn);
            EXPECT_EQ(memcmp(engineAnn.get(), refAnn.get(), sizeof(*refAnn)), 0) << "best ANN bytes, sample " << s;
        }
    });
}

static void runRefVsEngine(const std::vector<m256i>& seeds, const std::vector<m256i>& pubkeys, const std::vector<m256i>& nonces)
{
    runRefVsEngineConfig<ShortWalkConfig>(seeds, pubkeys, nonces);
}

TEST(TestQubicScoreFunction, Bpp9000ProductionRegression)
{
    auto rows = readCSV(PRODUCTION_FILE_NAME);
    ASSERT_GT(rows.size(), 1u) << "missing/empty " << PRODUCTION_FILE_NAME;

    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    std::vector<unsigned int> golden;       // error
    std::vector<unsigned int> goldenShift;
    std::vector<m256i> uniqueSeeds;         // distinct mining seeds -> one pool each
    std::vector<unsigned int> poolIndex;    // per row: index into uniqueSeeds
    for (unsigned long long i = 1; i < rows.size(); ++i)
    {
        pubkeys.push_back(hexTo32Bytes(trim(rows[i][0]), 32));
        nonces.push_back(hexTo32Bytes(trim(rows[i][1]), 32));
        const m256i seed = hexTo32Bytes(trim(rows[i][2]), 32);
        goldenShift.push_back((unsigned int)std::stoul(trim(rows[i][3])));
        golden.push_back((unsigned int)std::stoul(trim(rows[i][4])));

        unsigned int idx = (unsigned int)uniqueSeeds.size();
        for (unsigned int k = 0; k < uniqueSeeds.size(); ++k)
        {
            if (memcmp(uniqueSeeds[k].m256i_u8, seed.m256i_u8, 32) == 0)
            {
                idx = k;
                break;
            }
        }
        if (idx == uniqueSeeds.size())
        {
            uniqueSeeds.push_back(seed);
        }
        poolIndex.push_back(idx);
    }
    ASSERT_FALSE(pubkeys.empty());

    std::vector<std::vector<unsigned char>> pools(uniqueSeeds.size());
    for (size_t k = 0; k < uniqueSeeds.size(); ++k)
    {
        generatePool(uniqueSeeds[k], pools[k]);
    }

    // The production task
    auto taskBytes = readBinaryFile(PRODUCTION_TASK_FILE_NAME);
    ASSERT_GT(taskBytes.size(), sizeof(score_task_file::TaskFileHeader)) << "missing/short " << PRODUCTION_TASK_FILE_NAME;
    const TaskBlocks tb = taskSubview<ProductionConfig>(taskBytes);

    runWorkers(workerThreadCount(pubkeys.size()), [&](unsigned int threadIdx, unsigned int numThreads)
    {
        auto engine = makeEngine<ProductionConfig>(tb.topo, tb.data);
        if (!engine)
        {
            return;
        }
        for (unsigned long long s = threadIdx; s < pubkeys.size(); s += numThreads)
        {
            const unsigned char* pool = pools[poolIndex[s]].data();
            const score_engine::Rating rating = engine->computeScore(pubkeys[s].m256i_u8, nonces[s].m256i_u8, pool);
            EXPECT_EQ(rating.error, golden[s]) << "gt_production row " << s;
            EXPECT_EQ(rating.shift, goldenShift[s]) << "gt_production row " << s;
        }
    });
}

// One node of an ant lineage: the child's nonce and anchor, with the rating and network hash it owes.
struct AntNode
{
    m256i nonce;
    m256i anchor;
    unsigned int score;
    unsigned int shift;
    unsigned int annHash;
};

// One lineage: depth 0 extends the identity's derived root, depth i extends depth i-1's bestANN.
struct AntChain
{
    m256i pubkey;
    unsigned int poolIndex;
    std::vector<AntNode> nodes;   // indexed by depth
};

// The lineages, one random2 pool per distinct seed, and the production task. task points into
// taskBytes, so a corpus is filled and used in place.
struct AntCorpus
{
    std::vector<AntChain> chains;
    std::vector<std::vector<unsigned char>> pools;
    std::vector<unsigned char> taskBytes;
    TaskBlocks task;
};

// What a chain walk cost.
struct AntWalkStats
{
    unsigned long long calls;
    double totalMs;
};

// Lineages of gt_ant_production.csv, grouped by chain id with node i at depth i.
static void loadAntChains(std::vector<AntChain>& chains, std::vector<m256i>& uniqueSeeds)
{
    auto rows = readCSV(PRODUCTION_ANT_FILE_NAME);
    ASSERT_GT(rows.size(), 1u) << "missing/empty " << PRODUCTION_ANT_FILE_NAME;

    std::vector<int> chainIds;        // chain id per slot, first-seen order

    for (unsigned long long i = 1; i < rows.size(); ++i)
    {
        const int chainId = std::stoi(trim(rows[i][0]));
        const int depth = std::stoi(trim(rows[i][1]));
        const m256i pubkey = hexTo32Bytes(trim(rows[i][2]), 32);
        const m256i seed = hexTo32Bytes(trim(rows[i][5]), 32);

        unsigned int sidx = (unsigned int)uniqueSeeds.size();
        for (unsigned int k = 0; k < uniqueSeeds.size(); ++k)
        {
            if (memcmp(uniqueSeeds[k].m256i_u8, seed.m256i_u8, 32) == 0)
            {
                sidx = k;
                break;
            }
        }
        if (sidx == uniqueSeeds.size())
        {
            uniqueSeeds.push_back(seed);
        }

        size_t cidx = chains.size();
        for (size_t k = 0; k < chainIds.size(); ++k)
        {
            if (chainIds[k] == chainId)
            {
                cidx = k;
                break;
            }
        }
        if (cidx == chains.size())
        {
            chainIds.push_back(chainId);
            AntChain created;
            created.pubkey = pubkey;
            created.poolIndex = sidx;
            chains.push_back(created);
        }

        AntNode node;
        node.nonce = hexTo32Bytes(trim(rows[i][3]), 32);
        node.anchor = hexTo32Bytes(trim(rows[i][4]), 32);
        node.shift = (unsigned int)std::stoul(trim(rows[i][6]));
        node.score = (unsigned int)std::stoul(trim(rows[i][7]));
        ASSERT_GE(rows[i].size(), 9u) << "gt_ant row " << i << " has no childAnnHash";
        node.annHash = (unsigned int)std::stoul(trim(rows[i][8]), nullptr, 16);

        AntChain& chain = chains[cidx];
        if ((size_t)depth >= chain.nodes.size())
        {
            chain.nodes.resize((size_t)depth + 1);
        }
        chain.nodes[(size_t)depth] = node;
    }
}

static void loadAntCorpus(AntCorpus& out)
{
    std::vector<m256i> uniqueSeeds;
    loadAntChains(out.chains, uniqueSeeds);
    ASSERT_FALSE(out.chains.empty());

    out.pools.resize(uniqueSeeds.size());
    for (size_t k = 0; k < uniqueSeeds.size(); ++k)
    {
        generatePool(uniqueSeeds[k], out.pools[k]);
    }

    out.taskBytes = readBinaryFile(PRODUCTION_TASK_FILE_NAME);
    ASSERT_GT(out.taskBytes.size(), sizeof(score_task_file::TaskFileHeader)) << "missing/short " << PRODUCTION_TASK_FILE_NAME;
    out.task = taskSubview<ProductionConfig>(out.taskBytes);
}

// Walks every chain on numThreads workers and checks each node against its golden. Threads across
// chains, a chain is sequential since each node's bestANN is the next depth's parent.
static AntWalkStats runAntChains(const AntCorpus& corpus, unsigned int numThreads)
{
    unsigned int threads = (numThreads == 0) ? 1u : numThreads;
    if ((unsigned long long)threads > corpus.chains.size())
    {
        threads = (unsigned int)corpus.chains.size();
    }
    std::vector<unsigned long long> threadCalls(threads, 0);
    std::vector<double> threadMs(threads, 0.0);

    runWorkers(threads, [&](unsigned int threadIdx, unsigned int nThreads)
    {
        auto engine = makeEngine<ProductionConfig>(corpus.task.topo, corpus.task.data);
        if (!engine)
        {
            return;
        }
        for (size_t ci = threadIdx; ci < corpus.chains.size(); ci += nThreads)
        {
            const AntChain& chain = corpus.chains[ci];
            const unsigned char* pool = corpus.pools[chain.poolIndex].data();

            score_engine::ScoreBpp9000<ProductionConfig>::ANN parent;
            engine->deriveRootANN(chain.pubkey.m256i_u8, pool, parent);   // depth 0's parent = this identity's own root
            unsigned long long parentShift = 0;   // the identity's root sits at frame 0
            for (size_t d = 0; d < chain.nodes.size(); ++d)
            {
                const AntNode& node = chain.nodes[d];

                const auto callStart = std::chrono::steady_clock::now();
                const score_engine::Rating rating = engine->computeScoreFromParent(
                    parent, parentShift, chain.pubkey.m256i_u8, node.nonce.m256i_u8, node.anchor.m256i_u8, pool);
                const auto callEnd = std::chrono::steady_clock::now();

                threadMs[threadIdx] += std::chrono::duration<double, std::milli>(callEnd - callStart).count();
                threadCalls[threadIdx] += 1;

                EXPECT_EQ(rating.error, node.score) << "gt_ant chain " << ci << " depth " << d;
                EXPECT_EQ(rating.shift, node.shift) << "gt_ant chain " << ci << " depth " << d;
                engine->getBestANN(parent);   // this node becomes the next depth's parent
                EXPECT_EQ(childAnnHash<ProductionConfig>(parent), node.annHash) << "gt_ant chain " << ci << " depth " << d;
                parentShift = rating.shift;
            }
        }
    });

    AntWalkStats stats = { 0, 0.0 };
    for (unsigned int t = 0; t < threads; ++t)
    {
        stats.calls += threadCalls[t];
        stats.totalMs += threadMs[t];
    }
    return stats;
}

// Ant-colony score seam (deriveRootANN + computeScoreFromParent)
TEST(TestQubicScoreFunction, Bpp9000AntColonyRegression)
{
    AntCorpus corpus;
    loadAntCorpus(corpus);
    ASSERT_FALSE(corpus.chains.empty());

    runAntChains(corpus, workerThreadCount(corpus.chains.size()));
}

// TestBpp9000, internal score vs the score reference from Qiner
TEST(TestQubicScoreFunction, Bpp9000EngineVsReference)
{
    if (gCompareReference)
    {
        std::vector<m256i> seeds, pubkeys, nonces;
        loadSamples(seeds, pubkeys, nonces, ENGINE_VS_REFERENCE_SAMPLES);

        runRefVsEngine(seeds, pubkeys, nonces);
    }
}

#if ENABLE_PROFILING
// Times the walk the regression checks, on a pinned corpus and thread count so the figure stays
// comparable across kernel changes.
TEST(TestQubicScoreFunction, Bpp9000Profile)
{
    using Cfg = ProductionConfig;

    AntCorpus corpus;
    loadAntCorpus(corpus);
    ASSERT_FALSE(corpus.chains.empty());
    if (PROFILING_NUMBER_OF_CHAINS != 0 && corpus.chains.size() > PROFILING_NUMBER_OF_CHAINS)
    {
        corpus.chains.resize(PROFILING_NUMBER_OF_CHAINS);
    }

    // Discard the scope measurements earlier tests accumulated, so profiling.csv holds only this run.
    gProfilingDataCollector.clear();

    const AntWalkStats stats = runAntChains(corpus, MAX_NUMBER_OF_PROFILING_THREADS);
    ASSERT_GT(stats.calls, 0u);

    std::cout << "[bpp9000 profile] config "
              << Cfg::numberOfInputNeurons << "-" << Cfg::numberOfOutputNeurons << "-" << Cfg::sequenceLength
              << "-" << Cfg::windowWidth << "-" << Cfg::maxNumberOfTicks << "-" << Cfg::numberOfNeighbors
              << "-" << Cfg::populationThreshold << "-" << Cfg::numberOfMutations << "-" << Cfg::solutionThreshold
              << "-" << Cfg::shiftCap
              << " : avg " << (stats.totalMs / (double)stats.calls) << " ms/solution over "
              << stats.calls << " solutions" << std::endl;

    // Dump the PROFILE_NAMED_SCOPE breakdown (per-scope count + avg/min/max microseconds) to profiling.csv.
    gProfilingDataCollector.writeToFile();
    std::cout << "[bpp9000 profile] wrote profiling.csv (scopes: computeScore/score)" << std::endl;
}
#endif

// =============================================================================
// Ant-colony related 

namespace
{
using AntCfg = ProductionConfig;
using AntEngine = score_engine::ScoreBpp9000<AntCfg>;

// Pool + synthetic task + loaded engine. Every ant test starts from one of these.
template<typename Cfg>
struct AntFixtureT
{
    std::vector<unsigned char> pool;
    std::vector<unsigned char> taskBytes;
    std::unique_ptr<score_engine::ScoreBpp9000<Cfg>> engine;
};
using AntFixture = AntFixtureT<AntCfg>;

template<typename Cfg>
static bool makeAntFixtureT(AntFixtureT<Cfg>& f)
{
    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    if (seeds.empty())
    {
        ADD_FAILURE() << "missing/short " << SAMPLES_FILE_NAME;
        return false;
    }
    generatePool(seeds[0], f.pool);

    f.taskBytes = readBinaryFile(TASK_FILE_NAME);
    if (f.taskBytes.size() <= sizeof(score_task_file::TaskFileHeader))
    {
        ADD_FAILURE() << "missing/short " << TASK_FILE_NAME;
        return false;
    }
    const TaskBlocks tb = taskSubview<Cfg>(f.taskBytes);
    f.engine = makeEngine<Cfg>(tb.topo, tb.data);
    if (f.engine == nullptr)
    {
        return false;
    }
    return true;
}

static bool makeAntFixture(AntFixture& f)
{
    return makeAntFixtureT<AntCfg>(f);
}

static m256i makePubkey(unsigned char tag)
{
    m256i k = m256i::zero();
    k.m256i_u8[0] = tag;
    k.m256i_u8[31] = (unsigned char)(tag * 3 + 1);
    return k;
}

// Ant nonce: nonce[1] packs L (bits 0-3) + bits 4-5, nonce[2] = K, bits 4-5 default to 2, the only canonical value.
static m256i makeAntNonce(unsigned char L, unsigned char K, unsigned char tag,
                          unsigned char bits45 = score_engine::BPP9000_MODE_WIRING)
{
    m256i n = m256i::zero();
    n.m256i_u8[0] = (unsigned char)score_engine::AlgoType::Bpp9000;
    n.m256i_u8[1] = (unsigned char)((L & 0x0F) | ((bits45 & 0x03) << 4));
    n.m256i_u8[2] = K;
    n.m256i_u8[3] = tag;
    n.m256i_u8[17] = (unsigned char)(tag ^ 0x5A);
    return n;
}

// Find a nonce whose walk from this parent actually improves on the parent's score. Needed only by
// tests that compare two children of the SAME parent
static bool findImprovingNonce(AntEngine& engine, const AntEngine::ANN& parent, const m256i& pk,
                               const m256i& anchor, const unsigned char* pool, m256i& outNonce)
{
    for (unsigned char tag = 1; tag <= 6; ++tag)
    {
        const m256i n = makeAntNonce(6, 5, (unsigned char)(50 + tag));
        const unsigned int sc = engine.computeScoreFromParent(parent, 0, pk.m256i_u8, n.m256i_u8,
                                                              anchor.m256i_u8, pool).error;
        if (sc != score_engine::INVALID_SCORE_VALUE)
        {
            outNonce = n;
            return true;
        }
    }
    return false;
}
}

// Make sure the score at the full computeScore flow have the same score with
// the engine start directly from the best/final network
TEST(TestQubicScoreAntColony, BestAnnReproducesReturnedScore)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(1);
    const m256i nonce = makeAntNonce(3, 0, 11);

    const unsigned int best = f.engine->computeScore(pk.m256i_u8, nonce.m256i_u8, f.pool.data()).error;
    // Re-score the network the walk kept, taken out and put back through the public form - this also
    // exercises the compact/expand round trip the tree relies on.
    AntEngine::ANN bestAnn;
    f.engine->getBestANN(bestAnn);
    f.engine->expand(bestAnn);
    EXPECT_EQ(f.engine->score(), best);
}

// Make sure the score at the full computeScoreFromParent flow have the same score with
// the engine start directly from the best/final network
TEST(TestQubicScoreAntColony, BestAnnReproducesScoreFromParent)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(2);
    const m256i nonce = makeAntNonce(4, 2, 23);
    const m256i anchor = makePubkey(9);

    AntEngine::ANN root;
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), root);

    const unsigned int childScore = f.engine->computeScoreFromParent(
        root, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data()).error;

    // Re-score the network the walk kept, taken out and put back through the public form - this also
    // exercises the compact/expand round trip the tree relies on.
    AntEngine::ANN bestAnn;
    f.engine->getBestANN(bestAnn);
    f.engine->expand(bestAnn);
    EXPECT_EQ(f.engine->score(), childScore);
}

// The outputs collectOutputs() reports for the graded frame miss the targets exactly as often as the rating
// says, and reading a later range of emits gives the same trits as reading them in one call.
TEST(TestQubicScoreAntColony, EmitOutputsAreTheGradedOutputs)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(2);
    const m256i nonce = makeAntNonce(4, 2, 23);
    const m256i anchor = makePubkey(9);

    AntEngine::ANN root;
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), root);
    const score_engine::Rating rating = f.engine->computeScoreFromParent(
        root, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data());
    ASSERT_TRUE(rating.isValid());
    AntEngine::ANN bestAnn;
    f.engine->getBestANN(bestAnn);

    std::vector<unsigned char> all(AntEngine::sequenceLength);
    f.engine->collectOutputs(bestAnn, 0, AntEngine::sequenceLength, all.data());
    unsigned int misses = 0;
    for (unsigned long long i = 0; i < AntEngine::windowWidth; ++i)
    {
        ASSERT_LT(all[rating.shift + i], AntEngine::TRIT_UNKNOWN) << "a graded emit is never UNKNOWN";
        if (all[rating.shift + i] != f.engine->targetOutputs[rating.shift + i])
        {
            misses++;
        }
    }
    EXPECT_EQ(misses, rating.error);

    std::vector<unsigned char> tail(AntEngine::shiftCap);
    f.engine->collectOutputs(bestAnn, AntEngine::windowWidth, AntEngine::shiftCap, tail.data());
    for (unsigned long long i = 0; i < AntEngine::shiftCap; ++i)
    {
        ASSERT_EQ(tail[i], all[AntEngine::windowWidth + i]) << "emit " << (AntEngine::windowWidth + i);
    }

    // The walk still scores the same after the engine was used for the outputs.
    const score_engine::Rating again = f.engine->computeScoreFromParent(
        root, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data());
    EXPECT_EQ(again.error, rating.error);
    EXPECT_EQ(again.shift, rating.shift);
}

// The ANN is exactly the wiring (no padding), a derived root's values are all in range.
TEST(TestQubicScoreAntColony, RootAnnIsInRange)
{
    static_assert(sizeof(AntEngine::ANN)
                      == AntEngine::numberOfLinks * sizeof(unsigned short),
                  "ANN must be the wiring with no padding");

    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(3);
    AntEngine::ANN root;
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), root);

    for (unsigned long long i = 0; i < AntEngine::numberOfLinks; ++i)
    {
        ASSERT_LT(root.neighbor[i], AntCfg::populationThreshold) << "neighbor " << i << " is out of range";
    }
}

// expand() takes the parent's bytes as they are and the tick indexes neurons with the wiring. A parent
// carrying a link out of range is refused before it is scored.
TEST(TestQubicScoreAntColony, OutOfRangeParentAnnIsRejected)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(11);
    const m256i anchor = makePubkey(31);
    const m256i nonce = makeAntNonce(3, 0, 91);

    static AntEngine::ANN parent;
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), parent);
    ASSERT_TRUE(f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data()).isValid()) << "the untouched root must score";

    // The last link, so a scan that stops early is caught.
    const unsigned long long lastLink = AntEngine::numberOfLinks - 1;
    parent.neighbor[lastLink] = (unsigned short)AntCfg::populationThreshold;
    EXPECT_FALSE(f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data()).isValid()) << "a neighbor index out of range was accepted";
}

// expand/compact must be lossless, since every parent read from the tree goes through expand and
// every child written back goes through compact.
TEST(TestQubicScoreAntColony, AnnSurvivesExpandAndCompact)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    AntEngine::ANN original;
    f.engine->deriveRootANN(makePubkey(44).m256i_u8, f.pool.data(), original);

    f.engine->expand(original);
    AntEngine::ANN restored;
    f.engine->compact(restored);

    EXPECT_EQ(memcmp(&restored, &original, sizeof(original)), 0) << "expand/compact is not lossless";
}

// The root is per identity (pubkey over the epoch pool): same pubkey -> same root, different -> different.
TEST(TestQubicScoreAntColony, RootAnnIsDeterministicAndPerIdentity)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pkA = makePubkey(4);
    const m256i pkB = makePubkey(5);

    AntEngine::ANN a1;
    AntEngine::ANN a2;
    AntEngine::ANN b1;

    f.engine->deriveRootANN(pkA.m256i_u8, f.pool.data(), a1);
    f.engine->deriveRootANN(pkB.m256i_u8, f.pool.data(), b1);
    f.engine->deriveRootANN(pkA.m256i_u8, f.pool.data(), a2);

    EXPECT_EQ(memcmp(&a1, &a2, sizeof(a1)), 0) << "root depends on engine state";
    EXPECT_NE(memcmp(&a1, &b1, sizeof(a1)), 0) << "two different pubkeys share a root";
}

// A child is a function of (parent, pubkey, nonce, anchor). Same inputs must give the same score AND
// the same inherited network; a different parent must not give the same child. The second parent is a
// mutated child of the root (built here), not another identity's root.
TEST(TestQubicScoreAntColony, ChildIsDeterministicAndInheritsParent)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i seed = makePubkey(4);
    const m256i pk = makePubkey(6);
    const m256i nonce = makeAntNonce(5, 3, 41);
    const m256i anchor = makePubkey(12);

    AntEngine::ANN parentA;
    f.engine->deriveRootANN(seed.m256i_u8, f.pool.data(), parentA);

    m256i improvingNonce;
    ASSERT_TRUE(findImprovingNonce(*f.engine, parentA, pk, anchor, f.pool.data(), improvingNonce))
        << "no nonce improved on the root, so no distinct second parent can be built";
    f.engine->computeScoreFromParent(parentA, 0, pk.m256i_u8, improvingNonce.m256i_u8, anchor.m256i_u8, f.pool.data());
    AntEngine::ANN parentB;
    f.engine->getBestANN(parentB);
    ASSERT_NE(memcmp(&parentA, &parentB, sizeof(parentA)), 0) << "the mutated child equals the root";

    const unsigned int s1 = f.engine->computeScoreFromParent(
        parentA, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data()).error;
    AntEngine::ANN child1;
    f.engine->getBestANN(child1);

    const unsigned int s2 = f.engine->computeScoreFromParent(
        parentA, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data()).error;

    EXPECT_EQ(s1, s2) << "same inputs gave different scores";
    AntEngine::ANN child2;
    f.engine->getBestANN(child2);
    EXPECT_EQ(memcmp(&child1, &child2, sizeof(child1)), 0) << "same inputs gave a different child network";

    f.engine->computeScoreFromParent(parentB, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, f.pool.data());
    AntEngine::ANN child3;
    f.engine->getBestANN(child3);
    EXPECT_NE(memcmp(&child1, &child3, sizeof(child1)), 0) << "the parent network was not inherited";
}

// The anchor digest is part of the child's walk seed, so the same nonce on the same parent must not
// produce the same child at a different anchor.
TEST(TestQubicScoreAntColony, ChildDependsOnAnchorDigest)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i pk = makePubkey(8);
    const m256i anchorA = makePubkey(20);
    const m256i anchorB = makePubkey(21);

    AntEngine::ANN parent;
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), parent);

    m256i nonce;
    ASSERT_TRUE(findImprovingNonce(*f.engine, parent, pk, anchorA, f.pool.data(), nonce))
        << "no nonce improved on this parent, so bestANN would not move and the comparison below "
           "would be vacuous";

    f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, nonce.m256i_u8, anchorA.m256i_u8, f.pool.data());
    AntEngine::ANN c1;
    f.engine->getBestANN(c1);

    f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, nonce.m256i_u8, anchorB.m256i_u8, f.pool.data());
    AntEngine::ANN c2;
    f.engine->getBestANN(c2);

    EXPECT_NE(memcmp(&c1, &c2, sizeof(c1)), 0) << "anchor digest does not reach the walk";
}

// Non-canonical nonces are refused by the scorer itself, so no caller can score first and check after.
TEST(TestQubicScoreAntColony, NonCanonicalNonceIsRejected)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));

    const m256i seed = makePubkey(4);
    const m256i pk = makePubkey(10);
    const m256i anchor = makePubkey(30);
    AntEngine::ANN parent;
    f.engine->deriveRootANN(seed.m256i_u8, f.pool.data(), parent);

    constexpr unsigned char maxK = (unsigned char)AntCfg::numberOfMutations;
    const m256i good = makeAntNonce(3, 5, 62);

    // A rejected nonce and a timed-out walk
    f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, good.m256i_u8, anchor.m256i_u8, f.pool.data());
    AntEngine::ANN afterA;
    f.engine->getBestANN(afterA);

    // L below range, L above range, wrong algorithm slot, nonce[1] bits 4-5 = 1 and = 3.
    // K-over-max is only testable when numberOfMutations fits in a byte.
    static constexpr bool kOverflowTestable = (AntCfg::numberOfMutations <= 255);
    static constexpr unsigned int numberOfBadNonces = kOverflowTestable ? 6 : 5;
    m256i bad[6];
    bad[0] = makeAntNonce(0, 0, 64);
    bad[1] = makeAntNonce((unsigned char)(score_engine::BPP9000_MAX_CHANGES_PER_STEP + 1), 0, 65);
    bad[2] = makeAntNonce(3, 0, 67);
    bad[2].m256i_u8[0] = (unsigned char)score_engine::AlgoType::Neuraxon;
    bad[3] = makeAntNonce(3, 5, 68, 1);
    bad[4] = makeAntNonce(3, 5, 69, 3);
    if constexpr (kOverflowTestable)
    {
        bad[5] = makeAntNonce(3, (unsigned char)(maxK + 1), 66);
    }

    for (unsigned int i = 0; i < numberOfBadNonces; i++)
    {
        // The bad nonce is early rejected in computeScoreFromParent()
        EXPECT_FALSE(f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, bad[i].m256i_u8,
                     anchor.m256i_u8, f.pool.data()).isValid()) << "non-canonical nonce " << i << " accepted";

        AntEngine::ANN now;
        f.engine->getBestANN(now);
        EXPECT_EQ(memcmp(&now, &afterA, sizeof(now)), 0) << "rejected nonce " << i << " still ran the walk";
    }

    // Now after bad nonces, an improving canonical nonce on the same parent must move bestANN again
    m256i good2;
    ASSERT_TRUE(findImprovingNonce(*f.engine, parent, pk, anchor, f.pool.data(), good2))
        << "no nonce improved on the parent, so the post-rejection walk check would be vacuous";
    f.engine->computeScoreFromParent(parent, 0, pk.m256i_u8, good2.m256i_u8, anchor.m256i_u8, f.pool.data());
    AntEngine::ANN afterB;
    f.engine->getBestANN(afterB);
    EXPECT_NE(memcmp(&afterB, &afterA, sizeof(afterB)), 0) << "canonical nonce was not scored";
}


// L, nonce[1] bits 4-5 and K boundaries of the canonical rule, checked as a pure predicate so no walk is needed.
TEST(TestQubicScoreAntColony, NonceCanonicalRuleBoundaries)
{
    using AntScorer = score_engine::ScoreBpp9000<AntCfg>;
    constexpr unsigned char maxL = (unsigned char)score_engine::BPP9000_MAX_CHANGES_PER_STEP;
    constexpr unsigned char maxK = (unsigned char)AntScorer::numberOfMutations;

    // L in [1, maxL], bits 4-5 = 2, K in [0, maxK] is canonical.
    EXPECT_TRUE(AntScorer::isCanonicalAntNonce(makeAntNonce(1, 0, 70).m256i_u8));
    EXPECT_TRUE(AntScorer::isCanonicalAntNonce(makeAntNonce(maxL, 0, 71).m256i_u8));
    EXPECT_TRUE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, maxK, 72).m256i_u8));
    EXPECT_TRUE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, 0, 74, score_engine::BPP9000_MODE_WIRING).m256i_u8));
    EXPECT_TRUE(AntScorer::isCanonicalStandaloneNonce(makeAntNonce(3, 0, 82, score_engine::BPP9000_MODE_WIRING).m256i_u8));

    // L out of range and bits 4-5 = 0, 1 or 3 are all rejected.
    // K-over-max is only testable when numberOfMutations fits in a byte.
    EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce(0, 0, 75).m256i_u8));
    EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce((unsigned char)(maxL + 1), 0, 76).m256i_u8));
    if constexpr (AntScorer::numberOfMutations <= 255)
    {
        EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, (unsigned char)(maxK + 1), 77).m256i_u8));
    }
    EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, 0, 78, 0).m256i_u8));
    EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, 0, 73, 1).m256i_u8));
    EXPECT_FALSE(AntScorer::isCanonicalAntNonce(makeAntNonce(3, 0, 79, 3).m256i_u8));
    EXPECT_FALSE(AntScorer::isCanonicalStandaloneNonce(makeAntNonce(3, 0, 80, 1).m256i_u8));
    EXPECT_FALSE(AntScorer::isCanonicalStandaloneNonce(makeAntNonce(3, 0, 81, 3).m256i_u8));
}


// ---------------------------------------------------------------------------
// ScoreFunction task targets: handed in with each call, one frame plus one target per hour known at the anchor tick.

// The walk is graded on the targets passed with the call; their count sets the last frame it may reach.
TEST(TestQubicScoreTaskTargets, WalkIsGradedOnTheTargetsHandedIn)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));
    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());

    const unsigned int window = (unsigned int)AntCfg::windowWidth;
    std::vector<unsigned char> targets(f.engine->targetOutputs, f.engine->targetOutputs + AntCfg::sequenceLength);

    auto scoreFunction = std::make_unique<ScoreFunction<1>>();
    scoreFunction->initMemory();
    scoreFunction->initMiningData(seeds[0]);

    const m256i pk = makePubkey(31);
    const m256i nonce = makeAntNonce(3, 0, 33);
    const m256i anchor = makePubkey(32);
    auto wrapperAnn = std::make_unique<AntEngine::ANN>();
    auto engineAnn = std::make_unique<AntEngine::ANN>();
    auto rootAnn = std::make_unique<AntEngine::ANN>();
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), *rootAnn);

    // No targets, and less than one full frame.
    EXPECT_FALSE(scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), 0, pk, nonce, anchor, *wrapperAnn).isValid());
    EXPECT_FALSE(scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), window - 1, pk, nonce, anchor,
        *wrapperAnn).isValid());

    // One frame: the walk stays at frame 0.
    score_engine::Rating wrapperRating = scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), window, pk, nonce,
        anchor, *wrapperAnn);
    score_engine::Rating engineRating = f.engine->computeScoreFromParent(*rootAnn, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data(), 0);
    f.engine->getBestANN(*engineAnn);
    ASSERT_TRUE(wrapperRating.isValid());
    EXPECT_EQ(wrapperRating.error, engineRating.error);
    EXPECT_EQ(wrapperRating.shift, 0u);
    EXPECT_EQ(engineRating.shift, 0u);
    EXPECT_EQ(memcmp(wrapperAnn.get(), engineAnn.get(), sizeof(*engineAnn)), 0);

    // Three more hours.
    wrapperRating = scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), window + 3, pk, nonce, anchor, *wrapperAnn);
    engineRating = f.engine->computeScoreFromParent(*rootAnn, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data(), 3);
    f.engine->getBestANN(*engineAnn);
    ASSERT_TRUE(wrapperRating.isValid());
    EXPECT_EQ(wrapperRating.error, engineRating.error);
    EXPECT_EQ(wrapperRating.shift, engineRating.shift);
    EXPECT_LE(wrapperRating.shift, 3u);
    EXPECT_EQ(memcmp(wrapperAnn.get(), engineAnn.get(), sizeof(*engineAnn)), 0);

    // The limit follows the target count of each call, not the call before.
    wrapperRating = scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), window, pk, nonce, anchor, *wrapperAnn);
    ASSERT_TRUE(wrapperRating.isValid());
    EXPECT_EQ(wrapperRating.shift, 0u);

    // Not more targets than the sequence holds.
    EXPECT_FALSE(scoreFunction->computeAntChildScore(0, nullptr, 0, targets.data(), (unsigned int)AntCfg::sequenceLength + 1,
        pk, nonce, anchor, *wrapperAnn).isValid());
}

// The walk is graded on the targets of its own call.
TEST(TestQubicScoreTaskTargets, TargetsOfEachCallAreTheOnesGraded)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));
    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());

    const unsigned int window = (unsigned int)AntCfg::windowWidth;
    const std::vector<unsigned char> first(f.engine->targetOutputs, f.engine->targetOutputs + window);
    std::vector<unsigned char> flipped(window);
    for (unsigned int t = 0; t < window; ++t)
    {
        flipped[t] = (first[t] == 0) ? 1 : 0;
    }

    auto scoreFunction = std::make_unique<ScoreFunction<1>>();
    scoreFunction->initMemory();
    scoreFunction->initMiningData(seeds[0]);

    const m256i pk = makePubkey(35);
    const m256i nonce = makeAntNonce(3, 0, 37);
    const m256i anchor = makePubkey(36);
    auto firstAnn = std::make_unique<AntEngine::ANN>();
    auto flippedAnn = std::make_unique<AntEngine::ANN>();
    auto engineAnn = std::make_unique<AntEngine::ANN>();
    auto rootAnn = std::make_unique<AntEngine::ANN>();
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), *rootAnn);

    const score_engine::Rating onFirst = scoreFunction->computeAntChildScore(0, nullptr, 0, first.data(), window, pk, nonce,
        anchor, *firstAnn);
    const score_engine::Rating onFlipped = scoreFunction->computeAntChildScore(0, nullptr, 0, flipped.data(), window, pk,
        nonce, anchor, *flippedAnn);
    ASSERT_TRUE(onFirst.isValid());
    ASSERT_TRUE(onFlipped.isValid());
    EXPECT_NE(onFlipped.error, onFirst.error);

    // Same result as an engine loaded with the flipped targets.
    ASSERT_TRUE(f.engine->loadTaskTargets(flipped.data(), flipped.size()));
    const score_engine::Rating engineRating = f.engine->computeScoreFromParent(*rootAnn, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data(), 0);
    f.engine->getBestANN(*engineAnn);
    EXPECT_EQ(onFlipped.error, engineRating.error);
    EXPECT_EQ(onFlipped.shift, engineRating.shift);
    EXPECT_EQ(memcmp(flippedAnn.get(), engineAnn.get(), sizeof(*engineAnn)), 0);

    // The first targets again give the first result.
    const score_engine::Rating again = scoreFunction->computeAntChildScore(0, nullptr, 0, first.data(), window, pk, nonce,
        anchor, *engineAnn);
    EXPECT_EQ(again.error, onFirst.error);
    EXPECT_EQ(memcmp(firstAnn.get(), engineAnn.get(), sizeof(*engineAnn)), 0);
}

// A stored parent that leaves no error on its frames was stored at frame 0 when one frame was known. One
// hour later its unchanged network holds frame 1 too: ahead of its record, not ahead of itself on that data.
TEST(TestQubicScoreTaskTargets, ChildMustBeatItsStoredParentOnTheSameData)
{
    AntFixture f;
    ASSERT_TRUE(makeAntFixture(f));
    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());

    const unsigned int window = (unsigned int)AntCfg::windowWidth;
    const std::vector<unsigned char> zeroTargets(window + 1, 0);
    auto scoreFunction = std::make_unique<ScoreFunction<1>>();
    scoreFunction->initMemory();
    scoreFunction->initMiningData(seeds[0]);
    ASSERT_TRUE(f.engine->loadTaskTargets(zeroTargets.data(), window + 1));

    // Neurons 1 and 2 hold x and -x, neuron 3 reads both and is 0 from tick 1, the output neuron reads neuron 3
    // on both links. It emits 1 on tick 1, as every neuron starts at UNKNOWN, and 0 on every tick after it, so
    // frame 0 of zero targets has one error and frame 1 none.
    const m256i pk = makePubkey(41);
    const m256i anchor = makePubkey(42);
    const unsigned int output = AntEngine::outputNeuron;
    auto rootAnn = std::make_unique<AntEngine::ANN>();
    f.engine->deriveRootANN(pk.m256i_u8, f.pool.data(), *rootAnn);
    auto parent = std::make_unique<AntEngine::ANN>(*rootAnn);
    parent->neighbor[1 * AntCfg::numberOfNeighbors + 0] = 1;
    parent->neighbor[1 * AntCfg::numberOfNeighbors + 1] = 1;
    parent->neighbor[2 * AntCfg::numberOfNeighbors + 0] = 1;
    parent->neighbor[2 * AntCfg::numberOfNeighbors + 1] = 1;
    parent->neighbor[3 * AntCfg::numberOfNeighbors + 0] = 1;
    parent->neighbor[3 * AntCfg::numberOfNeighbors + 1] = 2;
    parent->neighbor[output * AntCfg::numberOfNeighbors + 0] = 3;
    parent->neighbor[output * AntCfg::numberOfNeighbors + 1] = 3;

    auto childAnn = std::make_unique<AntEngine::ANN>();
    const m256i nonce = makeAntNonce(3, 0, 43);
    const score_engine::Rating onNewHour = f.engine->computeScoreFromParent(*parent, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data(), 1);
    ASSERT_TRUE(onNewHour.isValid());
    EXPECT_EQ(f.engine->parentRating.error, 0u);
    EXPECT_EQ(f.engine->parentRating.shift, 1u);
    EXPECT_TRUE(onNewHour.isBetterThan(score_engine::Rating{ 0, 0 }));
    EXPECT_FALSE(onNewHour.isBetterThan(f.engine->parentRating));
    EXPECT_FALSE(scoreFunction->computeAntChildScore(0, parent.get(), 0, zeroTargets.data(), window + 1, pk, nonce, anchor, *childAnn).isValid());

    // The identity's root handed in as a stored parent can be beaten, and such a child keeps its score.
    bool improved = false;
    for (unsigned char tag = 50; tag < 56 && !improved; ++tag)
    {
        const m256i n = makeAntNonce(3, 0, tag);
        const score_engine::Rating eng = f.engine->computeScoreFromParent(*rootAnn, 0, pk.m256i_u8, n.m256i_u8,
            anchor.m256i_u8, f.pool.data(), 1);
        const score_engine::Rating wrapped = scoreFunction->computeAntChildScore(0, rootAnn.get(), 0, zeroTargets.data(), window + 1, pk, n, anchor,
            *childAnn);
        if (eng.isValid() && eng.isBetterThan(f.engine->parentRating))
        {
            improved = true;
            EXPECT_EQ(wrapped.error, eng.error);
            EXPECT_EQ(wrapped.shift, eng.shift);
        }
        else
        {
            EXPECT_FALSE(wrapped.isValid());
        }
    }
    EXPECT_TRUE(improved) << "no nonce improved on the root";

    // The root is not a stored parent: its child gets the walk's rating whether or not it beats the root.
    const score_engine::Rating rootChild = f.engine->computeScoreFromParent(*rootAnn, 0, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, f.pool.data(), 1);
    const score_engine::Rating wrappedRootChild = scoreFunction->computeAntChildScore(0, nullptr, 0, zeroTargets.data(), window + 1, pk, nonce, anchor,
        *childAnn);
    EXPECT_EQ(wrappedRootChild.error, rootChild.error);
    EXPECT_EQ(wrappedRootChild.shift, rootChild.shift);
}

// ---------------------------------------------------------------------------
// ScoreFunction task queue.

typedef ScoreFunction<1> TaskQueueScoreFunction;

static constexpr unsigned int TASK_QUEUE_PROBE_CAPACITY = 256;

// What the work functions record, so a test can see which tasks ran and what they received.
struct TaskQueueProbe
{
    std::atomic<unsigned int> runCount[TASK_QUEUE_PROBE_CAPACITY];
    std::atomic<unsigned int> altRunCount;
    std::atomic<unsigned int> payloadMismatches;
    std::atomic<unsigned int> started;
    std::atomic<unsigned int> finished;

    void reset()
    {
        for (unsigned int i = 0; i < TASK_QUEUE_PROBE_CAPACITY; i++)
        {
            runCount[i].store(0);
        }
        altRunCount.store(0);
        payloadMismatches.store(0);
        started.store(0);
        finished.store(0);
    }
};

struct TaskQueuePayload
{
    TaskQueueProbe* probe;
    unsigned int id;
    unsigned int patternSize;
    unsigned char pattern[64];
};
static_assert(sizeof(TaskQueuePayload) <= TaskQueueScoreFunction::TASK_PAYLOAD_MAX,
    "TaskQueuePayload must fit one queue slot");

// Bigger than one slot, but starts with a valid payload so a wrongly accepted task records the run
// instead of dereferencing garbage.
struct TaskQueueOversizedPayload
{
    TaskQueuePayload base;
    unsigned char extra[TaskQueueScoreFunction::TASK_PAYLOAD_MAX];
};

static TaskQueueProbe gTaskQueueProbe;
static std::unique_ptr<TaskQueueScoreFunction> gTaskQueueOwner;
static std::atomic<bool> gTaskQueueHelpersStop;

static TaskQueuePayload makeTaskQueuePayload(unsigned int id, unsigned int patternSize = sizeof(TaskQueuePayload::pattern))
{
    TaskQueuePayload task;
    setMem(&task, sizeof(task), 0);
    task.probe = &gTaskQueueProbe;
    task.id = id;
    task.patternSize = patternSize;
    // Fill the pattern with id+i, so it varies by task and by position
    for (unsigned int i = 0; i < patternSize; i++)
    {
        task.pattern[i] = (unsigned char)(id + i);
    }
    return task;
}

// Records the run and checks the payload survived the copy into and out of the queue.
static void countTaskRun(unsigned long long, void* payload)
{
    const TaskQueuePayload* task = (const TaskQueuePayload*)payload;
    if (task->id >= TASK_QUEUE_PROBE_CAPACITY)
    {
        // Surfaces as a failed test rather than a write past runCount.
        task->probe->payloadMismatches.fetch_add(1);
        return;
    }
    if (task->patternSize > sizeof(task->pattern))
    {
        // A scalar that did not survive the copy is itself a mismatch, and it must not be trusted as
        // the loop bound below.
        task->probe->payloadMismatches.fetch_add(1);
        return;
    }
    for (unsigned int i = 0; i < task->patternSize; i++)
    {
        if (task->pattern[i] != (unsigned char)(task->id + i))
        {
            task->probe->payloadMismatches.fetch_add(1);
            break;
        }
    }
    task->probe->runCount[task->id].fetch_add(1);
}

class TestQubicScoreTaskQueue : public ::testing::Test
{
protected:
    void SetUp() override
    {
        if (gTaskQueueOwner.get() == nullptr)
        {
            gTaskQueueOwner.reset(new TaskQueueScoreFunction());
        }
        gTaskQueueOwner->resetTaskQueue();
        gTaskQueueProbe.reset();
        gTaskQueueHelpersStop.store(false);
    }

    TaskQueueScoreFunction& queue()
    {
        return *gTaskQueueOwner;
    }
};

// Task run once. Normal case
TEST_F(TestQubicScoreTaskQueue, EveryTaskRunsExactlyOnce)
{
    const unsigned int taskCount = TASK_QUEUE_PROBE_CAPACITY;
    for (unsigned int i = 0; i < taskCount; i++)
    {
        const TaskQueuePayload task = makeTaskQueuePayload(i);
        EXPECT_TRUE(queue().addTask(countTaskRun, &task, sizeof(task)));
    }

    // Try to process every task in queue until all done
    queue().runUntilDone(0);

    for (unsigned int i = 0; i < taskCount; i++)
    {
        // Each task is expected run once
        EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 1u) << "task " << i;
    }
}

// Mixed mutiple size of tasks
TEST_F(TestQubicScoreTaskQueue, PayloadArrivesIntact)
{
    // Bytes a task of this pattern length hands to addTask.
    const auto taskQueuePayloadBytes = [](unsigned int patternSize) -> unsigned int
    {
        return (unsigned int)offsetof(TaskQueuePayload, pattern) + patternSize;
    };

    const unsigned int patternSizes[] = { 0, sizeof(TaskQueuePayload::pattern) };
    const unsigned int sizeCount = (unsigned int)(sizeof(patternSizes) / sizeof(patternSizes[0]));
    const unsigned int perSize = 4;

    unsigned int id = 0;
    for (unsigned int s = 0; s < sizeCount; s++)
    {
        for (unsigned int i = 0; i < perSize; i++)
        {
            const TaskQueuePayload task = makeTaskQueuePayload(id, patternSizes[s]);
            EXPECT_TRUE(queue().addTask(countTaskRun, &task, taskQueuePayloadBytes(patternSizes[s])));
            id++;
        }
    }

    // Try to process every task in queue until all done
    queue().runUntilDone(0);

    EXPECT_EQ(gTaskQueueProbe.payloadMismatches.load(), 0u);
    for (unsigned int i = 0; i < id; i++)
    {
        EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 1u) << "task " << i;
    }
}

// A payload larger than one slot must be refused, not truncated into the slot or written past it.
TEST_F(TestQubicScoreTaskQueue, OversizedPayloadIsRejected)
{
    TaskQueueOversizedPayload oversized;
    setMem(&oversized, sizeof(oversized), 0);
    oversized.base = makeTaskQueuePayload(0);

    EXPECT_FALSE(queue().addTask(countTaskRun, &oversized, sizeof(oversized)));

    // Nothing was queued, so the drain has nothing to run.
    queue().runUntilDone(0);
    EXPECT_EQ(gTaskQueueProbe.runCount[0].load(), 0u);
}

// The queue is bounded. Filling it until addTask refuses shows where the bound is, and that going
// past it fails instead of writing off the end of the array.
TEST_F(TestQubicScoreTaskQueue, QueueRejectsOverflow)
{
    unsigned long long accepted = 0;
    for (unsigned long long i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK + 16; i++)
    {
        const TaskQueuePayload task = makeTaskQueuePayload(0);
        const bool added = queue().addTask(countTaskRun, &task, sizeof(task));
        if (!added)
        {
            break;
        }
        accepted++;
    }

    EXPECT_EQ(accepted, NUMBER_OF_TRANSACTIONS_PER_TICK);
}

// The drain must return only after every task has finished, including the ones other threads picked
// up. Returning once the last task was merely taken would leave work still running.
TEST_F(TestQubicScoreTaskQueue, DrainWaitsForTasksRunningOnOtherThreads)
{
    // Stays in flight long enough that a drain returning on tasks taken, rather than tasks finished,
    // would be visible.
    const TaskQueueScoreFunction::WorkFunc slowTaskRun = [](unsigned long long, void* payload)
    {
        const TaskQueuePayload* task = (const TaskQueuePayload*)payload;
        task->probe->started.fetch_add(1);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        task->probe->finished.fetch_add(1);
    };

    const unsigned int taskCount = 64;
    const unsigned int helperCount = 4;
    for (unsigned int i = 0; i < taskCount; i++)
    {
        const TaskQueuePayload task = makeTaskQueuePayload(i);
        EXPECT_TRUE(queue().addTask(slowTaskRun, &task, sizeof(task)));
    }

    // Create another threads for process some tasks in queues
    std::vector<std::thread> helpers;
    for (unsigned int t = 0; t < helperCount; t++)
    {
        const unsigned long long helperProcessorNumber = t + 1;
        helpers.emplace_back([helperProcessorNumber]()
        {
            // What a request processor does: keep offering to run queued work until told to stop.
            while (!gTaskQueueHelpersStop.load())
            {
                gTaskQueueOwner->tryProcessOneTask(helperProcessorNumber);
            }
        });
    }

    // Mark the task queue ready and process remained task
    queue().runUntilDone(0);
    const unsigned int finishedOnReturn = gTaskQueueProbe.finished.load();

    gTaskQueueHelpersStop.store(true);
    for (unsigned int t = 0; t < helperCount; t++)
    {
        helpers[t].join();
    }

    // Expect all task are done
    EXPECT_EQ(finishedOnReturn, taskCount);
    EXPECT_EQ(gTaskQueueProbe.started.load(), taskCount);
}

// Tasks are queued before the drain opens the queue. Until it does, a helper must pick up nothing, so
// a half-built batch is never started.
TEST_F(TestQubicScoreTaskQueue, ClosedQueueHandsOutNothing)
{
    const unsigned int taskCount = 8;
    for (unsigned int i = 0; i < taskCount; i++)
    {
        const TaskQueuePayload task = makeTaskQueuePayload(i);
        EXPECT_TRUE(queue().addTask(countTaskRun, &task, sizeof(task)));
    }

    // Try to run many task but no thing run because the queue is not ready
    for (unsigned int i = 0; i < 32; i++)
    {
        queue().tryProcessOneTask(0);
    }
    for (unsigned int i = 0; i < taskCount; i++)
    {
        EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 0u) << "task " << i << " ran before the drain";
    }

    // Process all items
    queue().runUntilDone(0);
    for (unsigned int i = 0; i < taskCount; i++)
    {
        EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 1u) << "task " << i;
    }
}

// Every tick resets the queue and refills it, so a second batch must behave like the first. It will
// not if reset leaves any of the three counters behind.
TEST_F(TestQubicScoreTaskQueue, QueueIsReusableAfterReset)
{
    const unsigned int taskCount = 16;
    for (unsigned int batch = 0; batch < 2; batch++)
    {
        queue().resetTaskQueue();
        gTaskQueueProbe.reset();

        for (unsigned int i = 0; i < taskCount; i++)
        {
            const TaskQueuePayload task = makeTaskQueuePayload(i);
            EXPECT_TRUE(queue().addTask(countTaskRun, &task, sizeof(task)));
        }

        queue().runUntilDone(0);

        for (unsigned int i = 0; i < taskCount; i++)
        {
            EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 1u) << "batch " << batch << " task " << i;
        }
    }
}

// Each task carries its own work function, so one batch can mix kinds. This is what lets a second
// caller share the queue without changing it.
TEST_F(TestQubicScoreTaskQueue, OneBatchCarriesDifferentWorkFunctions)
{
    // A second work function, so a batch can be shown to carry more than one kind of task.
    const TaskQueueScoreFunction::WorkFunc countAltTaskRun = [](unsigned long long, void* payload)
    {
        const TaskQueuePayload* task = (const TaskQueuePayload*)payload;
        task->probe->altRunCount.fetch_add(1);
    };

    const unsigned int pairCount = 32;
    for (unsigned int i = 0; i < pairCount; i++)
    {
        const TaskQueuePayload counted = makeTaskQueuePayload(i);
        EXPECT_TRUE(queue().addTask(countTaskRun, &counted, sizeof(counted)));
        const TaskQueuePayload alt = makeTaskQueuePayload(i);
        EXPECT_TRUE(queue().addTask(countAltTaskRun, &alt, sizeof(alt)));
    }

    queue().runUntilDone(0);

    for (unsigned int i = 0; i < pairCount; i++)
    {
        EXPECT_EQ(gTaskQueueProbe.runCount[i].load(), 1u) << "task " << i;
    }
    EXPECT_EQ(gTaskQueueProbe.altRunCount.load(), pairCount);
}

// =============================================================================
// Agreement with the reference on cases the goldens above do not reach

using TimeoutConfig = score_engine::Bpp9000Params<
    BPP9000_NUMBER_OF_INPUT_NEURONS, BPP9000_NUMBER_OF_OUTPUT_NEURONS, BPP9000_SEQUENCE_LENGTH,
    BPP9000_WINDOW_WIDTH, 2 * BPP9000_WINDOW_WIDTH + 3, BPP9000_NUMBER_OF_NEIGHBORS,
    256, 100, BPP9000_SOLUTION_THRESHOLD_DEFAULT, BPP9000_SHIFT_CAP>;

using Pop256Config = score_engine::Bpp9000Params<
    BPP9000_NUMBER_OF_INPUT_NEURONS, BPP9000_NUMBER_OF_OUTPUT_NEURONS, BPP9000_SEQUENCE_LENGTH,
    BPP9000_WINDOW_WIDTH, BPP9000_MAX_NUMBER_OF_TICKS, BPP9000_NUMBER_OF_NEIGHBORS,
    256, 1000, BPP9000_SOLUTION_THRESHOLD_DEFAULT, BPP9000_SHIFT_CAP>;

// The output neuron reads itself on both links: UNKNOWN -> 1 (2 + 2) and 1 -> UNKNOWN (1 + 1), so
// it emits 1 on every odd tick and frame k needs 2 * (k + windowWidth) - 1 ticks.
template<typename Cfg>
static void setOutputAlternatingOne(typename score_engine::ScoreBpp9000<Cfg>::ANN& ann)
{
    using Engine = score_engine::ScoreBpp9000<Cfg>;
    const unsigned long long output = Engine::outputNeuron;
    for (unsigned long long j = 0; j < Cfg::numberOfNeighbors; ++j)
    {
        ann.neighbor[output * Cfg::numberOfNeighbors + j] = (unsigned short)output;
    }
}

// A walk start that masters frames 0 and 1 and times out in frame 2 must report {INF, 2}, as the reference does.
TEST(TestQubicScoreFunction, Bpp9000TimeoutAfterAdvanceMatchesReference)
{
    using Cfg = TimeoutConfig;
    using Engine = score_engine::ScoreBpp9000<Cfg>;
    using Ref = score_bpp9000_reference::Miner<Cfg>;

    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());
    std::vector<unsigned char> pool;
    generatePool(seeds[0], pool);

    const std::vector<unsigned char> inputs(Cfg::sequenceLength * Cfg::numberOfInputNeurons, 0);
    const std::vector<unsigned char> targets(Cfg::sequenceLength * Cfg::numberOfOutputNeurons, 1);
    std::vector<unsigned char> data(score_task_file::dataBytes((unsigned int)Cfg::numberOfInputNeurons,
        (unsigned int)Cfg::numberOfOutputNeurons, Cfg::sequenceLength));
    score_task_file::packDataBlock((unsigned int)Cfg::numberOfInputNeurons, (unsigned int)Cfg::numberOfOutputNeurons,
        Cfg::sequenceLength, inputs.data(), targets.data(), data.data());

    auto engine = makeEngine<Cfg>(nullptr, data.data());
    ASSERT_TRUE(engine);
    auto ref = std::make_unique<Ref>();
    ref->initialize(seeds[0].m256i_u8);
    ASSERT_TRUE(ref->loadTaskFromMemory(nullptr, data.data()));

    const m256i pk = makePubkey(41);
    const m256i anchor = makePubkey(42);
    auto parent = std::make_unique<Engine::ANN>();
    engine->deriveRootANN(pk.m256i_u8, pool.data(), *parent);
    setOutputAlternatingOne<Cfg>(*parent);

    referenceLoadAnn<Cfg>(*ref, *parent);
    ref->shift = 0;
    const score_engine::Rating start = ref->advanceShift();
    ASSERT_EQ(start.error, Ref::INFINITE_ERROR);
    ASSERT_EQ(start.shift, 2u);
    ASSERT_EQ(ref->shift, 2ull);

    auto engineAnn = std::make_unique<Engine::ANN>();
    auto refAnn = std::make_unique<Engine::ANN>();
    const unsigned char lValues[3] = { 1, 4, 10 };
    const unsigned char kValues[3] = { 0, 7, 100 };
    for (unsigned int li = 0; li < 3; ++li)
    {
        for (unsigned int ki = 0; ki < 3; ++ki)
        {
            const m256i nonce = makeAntNonce(lValues[li], kValues[ki], (unsigned char)(60 + 3 * li + ki));
            const score_engine::Rating eng = engine->computeScoreFromParent(*parent, 0, pk.m256i_u8, nonce.m256i_u8,
                anchor.m256i_u8, pool.data());
            engine->getBestANN(*engineAnn);
            const score_engine::Rating r = referenceScoreFromParent<Cfg>(*ref, *parent, 0, Cfg::shiftCap, pk, nonce, anchor,
                *refAnn);
            if (kValues[ki] == Cfg::numberOfMutations)
            {
                EXPECT_EQ(r.error, Ref::INFINITE_ERROR) << "L " << (int)lValues[li];
                EXPECT_EQ(r.shift, 2u) << "L " << (int)lValues[li];
            }
            EXPECT_EQ(eng.error, r.error) << "L " << (int)lValues[li] << " K " << (int)kValues[ki];
            EXPECT_EQ(eng.shift, r.shift) << "L " << (int)lValues[li] << " K " << (int)kValues[ki];
            EXPECT_EQ(engine->parentRating.error, start.error) << "L " << (int)lValues[li] << " K " << (int)kValues[ki];
            EXPECT_EQ(engine->parentRating.shift, start.shift) << "L " << (int)lValues[li] << " K " << (int)kValues[ki];
            EXPECT_EQ(ref->parentRating.error, start.error);
            EXPECT_EQ(ref->parentRating.shift, start.shift);
            EXPECT_EQ(memcmp(engineAnn.get(), refAnn.get(), sizeof(*refAnn)), 0)
                << "best ANN bytes, L " << (int)lValues[li] << " K " << (int)kValues[ki];
        }
    }
}

using LimitConfig = score_engine::Bpp9000Params<
    BPP9000_NUMBER_OF_INPUT_NEURONS, BPP9000_NUMBER_OF_OUTPUT_NEURONS, BPP9000_SEQUENCE_LENGTH,
    BPP9000_WINDOW_WIDTH, BPP9000_MAX_NUMBER_OF_TICKS, BPP9000_NUMBER_OF_NEIGHBORS,
    256, 100, BPP9000_SOLUTION_THRESHOLD_DEFAULT, BPP9000_SHIFT_CAP>;

// A parent that masters every frame slides to the shift limit and no further. The targets after the
// limit are set to the wrong value, so a walk that read them would stop early or score differently.
TEST(TestQubicScoreFunction, Bpp9000ShiftLimitMatchesReference)
{
    using Cfg = LimitConfig;
    using Engine = score_engine::ScoreBpp9000<Cfg>;
    using Ref = score_bpp9000_reference::Miner<Cfg>;

    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());
    std::vector<unsigned char> pool;
    generatePool(seeds[0], pool);

    const std::vector<unsigned char> inputs(Cfg::sequenceLength * Cfg::numberOfInputNeurons, 0);
    const std::vector<unsigned char> zeroTargets(Cfg::sequenceLength * Cfg::numberOfOutputNeurons, 0);
    std::vector<unsigned char> data(score_task_file::dataBytes((unsigned int)Cfg::numberOfInputNeurons,
        (unsigned int)Cfg::numberOfOutputNeurons, Cfg::sequenceLength));
    score_task_file::packDataBlock((unsigned int)Cfg::numberOfInputNeurons, (unsigned int)Cfg::numberOfOutputNeurons,
        Cfg::sequenceLength, inputs.data(), zeroTargets.data(), data.data());

    auto engine = makeEngine<Cfg>(nullptr, data.data());
    ASSERT_TRUE(engine);
    auto ref = std::make_unique<Ref>();
    ref->initialize(seeds[0].m256i_u8);
    ASSERT_TRUE(ref->loadTaskFromMemory(nullptr, data.data()));

    // Every emit is 1.
    const m256i pk = makePubkey(51);
    const m256i anchor = makePubkey(52);
    auto parent = std::make_unique<Engine::ANN>();
    engine->deriveRootANN(pk.m256i_u8, pool.data(), *parent);
    setOutputAlternatingOne<Cfg>(*parent);

    auto engineAnn = std::make_unique<Engine::ANN>();
    auto refAnn = std::make_unique<Engine::ANN>();
    std::vector<unsigned char> targets(Cfg::sequenceLength);
    const unsigned long long limits[4] = { 0, 1, 37, Cfg::shiftCap };
    const unsigned char kValues[2] = { 0, 7 };
    for (unsigned int li = 0; li < 4; ++li)
    {
        const unsigned long long limit = limits[li];
        const unsigned long long known = Cfg::windowWidth + limit;
        for (unsigned long long t = 0; t < Cfg::sequenceLength; ++t)
        {
            targets[t] = (t < known) ? 1 : 0;
        }
        ASSERT_TRUE(engine->loadTaskTargets(targets.data(), targets.size()));
        memcpy(ref->targetOutputs, targets.data(), targets.size());
        ref->shiftLimit = limit;

        referenceLoadAnn<Cfg>(*ref, *parent);
        ref->shift = 0;
        const score_engine::Rating start = ref->advanceShift();
        ASSERT_EQ(start.error, 0u) << "limit " << limit;
        ASSERT_EQ(start.shift, (unsigned int)limit) << "limit " << limit;

        for (unsigned int ki = 0; ki < 2; ++ki)
        {
            const m256i nonce = makeAntNonce(2, kValues[ki], (unsigned char)(70 + 2 * li + ki));
            const score_engine::Rating eng = engine->computeScoreFromParent(*parent, 0, pk.m256i_u8, nonce.m256i_u8,
                anchor.m256i_u8, pool.data(), limit);
            engine->getBestANN(*engineAnn);
            const score_engine::Rating r = referenceScoreFromParent<Cfg>(*ref, *parent, 0, limit, pk, nonce, anchor, *refAnn);
            EXPECT_LE(eng.shift, (unsigned int)limit) << "limit " << limit;
            EXPECT_EQ(eng.error, r.error) << "limit " << limit << " K " << (int)kValues[ki];
            EXPECT_EQ(eng.shift, r.shift) << "limit " << limit << " K " << (int)kValues[ki];
            EXPECT_EQ(engine->parentRating.error, start.error) << "limit " << limit << " K " << (int)kValues[ki];
            EXPECT_EQ(engine->parentRating.shift, start.shift) << "limit " << limit << " K " << (int)kValues[ki];
            EXPECT_EQ(ref->parentRating.error, start.error);
            EXPECT_EQ(ref->parentRating.shift, start.shift);
            EXPECT_FALSE(eng.isBetterThan(start)) << "a parent with no error left cannot be beaten on its own data";
            EXPECT_EQ(memcmp(engineAnn.get(), refAnn.get(), sizeof(*refAnn)), 0)
                << "best ANN bytes, limit " << limit << " K " << (int)kValues[ki];
        }
    }

    // A walk whose limit is below its shift stops at once.
    engine->expand(*parent);
    engine->shift = 3;
    engine->shiftLimit = 0;
    const score_engine::Rating interrupted = engine->advanceShift();
    EXPECT_EQ(interrupted.shift, 3u);
    EXPECT_EQ(engine->shift, 3ull);

    // A limit above the cap, or a parent already past the limit, cannot be scored.
    const m256i nonce = makeAntNonce(2, 0, 90);
    EXPECT_FALSE(engine->computeScoreFromParent(*parent, 0, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, pool.data(),
        Cfg::shiftCap + 1).isValid());
    EXPECT_FALSE(engine->computeScoreFromParent(*parent, 6, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, pool.data(),
        5).isValid());
    EXPECT_TRUE(engine->computeScoreFromParent(*parent, 5, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, pool.data(),
        5).isValid());

    // A refused walk leaves no parent rating behind from the walk before it.
    EXPECT_TRUE(engine->parentRating.isValid());
    EXPECT_FALSE(engine->computeScoreFromParent(*parent, 6, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, pool.data(),
        5).isValid());
    EXPECT_FALSE(engine->parentRating.isValid());
    EXPECT_EQ(engine->parentRating.shift, 0u);
}

// A parent that stops before the limit, and a parent whose shift is the limit.
TEST(TestQubicScoreFunction, Bpp9000ParentBelowTheLimitMatchesReference)
{
    using Cfg = LimitConfig;
    using Engine = score_engine::ScoreBpp9000<Cfg>;
    using Ref = score_bpp9000_reference::Miner<Cfg>;

    std::vector<m256i> seeds;
    std::vector<m256i> pubkeys;
    std::vector<m256i> nonces;
    loadSamples(seeds, pubkeys, nonces, 1);
    ASSERT_FALSE(seeds.empty());
    std::vector<unsigned char> pool;
    generatePool(seeds[0], pool);

    const unsigned int gate = (unsigned int)BPP9000_ADVANCE_THRESHOLD;
    const unsigned long long firstWrong = Cfg::shiftCap + 1;
    ASSERT_LT(firstWrong + gate, Cfg::windowWidth);
    // An output of 1 has gate - 2 errors on frame 0, and one more with each later hour.
    const std::vector<unsigned char> inputs(Cfg::sequenceLength * Cfg::numberOfInputNeurons, 0);
    std::vector<unsigned char> targets(Cfg::sequenceLength, 1);
    for (unsigned long long t = firstWrong; t < firstWrong + gate - 2; ++t)
    {
        targets[t] = 0;
    }
    for (unsigned long long t = Cfg::windowWidth; t < Cfg::sequenceLength; ++t)
    {
        targets[t] = 0;
    }
    std::vector<unsigned char> data(score_task_file::dataBytes((unsigned int)Cfg::numberOfInputNeurons,
        (unsigned int)Cfg::numberOfOutputNeurons, Cfg::sequenceLength));
    score_task_file::packDataBlock((unsigned int)Cfg::numberOfInputNeurons, (unsigned int)Cfg::numberOfOutputNeurons,
        Cfg::sequenceLength, inputs.data(), targets.data(), data.data());

    auto engine = makeEngine<Cfg>(nullptr, data.data());
    ASSERT_TRUE(engine);
    auto ref = std::make_unique<Ref>();
    ref->initialize(seeds[0].m256i_u8);
    ASSERT_TRUE(ref->loadTaskFromMemory(nullptr, data.data()));

    // Every emit is 1.
    const m256i pk = makePubkey(53);
    const m256i anchor = makePubkey(54);
    auto parent = std::make_unique<Engine::ANN>();
    engine->deriveRootANN(pk.m256i_u8, pool.data(), *parent);
    setOutputAlternatingOne<Cfg>(*parent);

    // Frames 0 to 2 hold; frame 3 is one error over the gate.
    const unsigned long long limit = 37;
    referenceLoadAnn<Cfg>(*ref, *parent);
    ref->shiftLimit = limit;
    ref->shift = 0;
    const score_engine::Rating start = ref->advanceShift();
    ASSERT_EQ(start.shift, 3u);
    ASSERT_EQ(start.error, gate + 1);

    auto engineAnn = std::make_unique<Engine::ANN>();
    auto refAnn = std::make_unique<Engine::ANN>();
    const unsigned char kValues[2] = { 0, 7 };
    for (unsigned int ki = 0; ki < 2; ++ki)
    {
        const m256i nonce = makeAntNonce(2, kValues[ki], (unsigned char)(92 + ki));
        const score_engine::Rating eng = engine->computeScoreFromParent(*parent, 0, pk.m256i_u8, nonce.m256i_u8,
            anchor.m256i_u8, pool.data(), limit);
        engine->getBestANN(*engineAnn);
        const score_engine::Rating r = referenceScoreFromParent<Cfg>(*ref, *parent, 0, limit, pk, nonce, anchor, *refAnn);
        EXPECT_EQ(eng.error, r.error) << "K " << (int)kValues[ki];
        EXPECT_EQ(eng.shift, r.shift) << "K " << (int)kValues[ki];
        EXPECT_LE(eng.shift, (unsigned int)limit) << "K " << (int)kValues[ki];
        EXPECT_EQ(engine->parentRating.error, start.error) << "K " << (int)kValues[ki];
        EXPECT_EQ(engine->parentRating.shift, start.shift) << "K " << (int)kValues[ki];
        EXPECT_EQ(ref->parentRating.error, start.error);
        EXPECT_EQ(ref->parentRating.shift, start.shift);
        EXPECT_EQ(memcmp(engineAnn.get(), refAnn.get(), sizeof(*refAnn)), 0) << "best ANN bytes, K " << (int)kValues[ki];
    }

    // The parent's shift is the limit: the walk stays on frame 2.
    const m256i nonce = makeAntNonce(2, 0, 94);
    const score_engine::Rating engAtLimit = engine->computeScoreFromParent(*parent, 2, pk.m256i_u8, nonce.m256i_u8,
        anchor.m256i_u8, pool.data(), 2);
    engine->getBestANN(*engineAnn);
    const score_engine::Rating refAtLimit = referenceScoreFromParent<Cfg>(*ref, *parent, 2, 2, pk, nonce, anchor, *refAnn);
    ASSERT_TRUE(engAtLimit.isValid());
    EXPECT_EQ(engAtLimit.error, refAtLimit.error);
    EXPECT_EQ(engAtLimit.shift, 2u);
    EXPECT_EQ(refAtLimit.shift, 2u);
    EXPECT_EQ(engine->parentRating.error, gate);
    EXPECT_EQ(engine->parentRating.shift, 2u);
    EXPECT_EQ(ref->parentRating.error, gate);
    EXPECT_EQ(ref->parentRating.shift, 2u);
    EXPECT_EQ(memcmp(engineAnn.get(), refAnn.get(), sizeof(*refAnn)), 0);

    // Refused by both.
    EXPECT_FALSE(referenceScoreFromParent<Cfg>(*ref, *parent, 0, Cfg::shiftCap + 1, pk, nonce, anchor, *refAnn).isValid());
    EXPECT_FALSE(referenceScoreFromParent<Cfg>(*ref, *parent, 6, 5, pk, nonce, anchor, *refAnn).isValid());
    EXPECT_FALSE(ref->parentRating.isValid());
    EXPECT_FALSE(engine->computeScoreFromParent(*parent, 6, pk.m256i_u8, nonce.m256i_u8, anchor.m256i_u8, pool.data(),
        5).isValid());
}

// Population 256: the kernels above the production population, against the reference.
TEST(TestQubicScoreFunction, Bpp9000EngineVsReferencePop256)
{
    if (gCompareReference)
    {
        std::vector<m256i> seeds;
        std::vector<m256i> pubkeys;
        std::vector<m256i> nonces;
        loadSamples(seeds, pubkeys, nonces, ENGINE_VS_REFERENCE_SAMPLES);
        runRefVsEngineConfig<Pop256Config>(seeds, pubkeys, nonces);
    }
}

// Walks from positive parents on the production task: error, shift and a hash of the best ANN bytes.
TEST(TestQubicScoreFunction, Bpp9000PositiveSampleRegression)
{
    using Engine = score_engine::ScoreBpp9000<ProductionConfig>;

    struct PositiveRow
    {
        unsigned long long chainStart;
        int parent;
        m256i pubkey;
        m256i nonce;
        m256i anchor;
        unsigned int shift;
        unsigned int score;
        unsigned int annHash;
    };

    const auto csv = readCSV(PRODUCTION_POSITIVE_FILE_NAME);
    ASSERT_GT(csv.size(), 1u) << "missing/empty " << PRODUCTION_POSITIVE_FILE_NAME;
    const m256i seed = hexTo32Bytes(trim(csv[1][6]), 32);

    std::vector<PositiveRow> rows;
    unsigned int chainCount = 0;
    for (unsigned long long i = 1; i < csv.size(); ++i)
    {
        const bool newChain = (i == 1) || (trim(csv[i][0]) != trim(csv[i - 1][0]));
        if (newChain)
        {
            if (POSITIVE_SAMPLE_CHAINS != 0 && chainCount == POSITIVE_SAMPLE_CHAINS)
            {
                break;
            }
            ++chainCount;
        }
        PositiveRow r;
        r.chainStart = newChain ? rows.size() : rows.back().chainStart;
        ASSERT_EQ(std::stoull(trim(csv[i][1])), rows.size() - r.chainStart) << "gt_ant_positive row " << i;
        r.parent = std::stoi(trim(csv[i][2]));
        r.pubkey = hexTo32Bytes(trim(csv[i][3]), 32);
        r.nonce = hexTo32Bytes(trim(csv[i][4]), 32);
        r.anchor = hexTo32Bytes(trim(csv[i][5]), 32);
        r.shift = (unsigned int)std::stoul(trim(csv[i][7]));
        r.score = (unsigned int)std::stoul(trim(csv[i][8]));
        r.annHash = (unsigned int)std::stoul(trim(csv[i][9]), nullptr, 16);
        rows.push_back(r);
    }
    ASSERT_FALSE(rows.empty());

    std::vector<char> isParent(rows.size(), 0);
    for (const PositiveRow& r : rows)
    {
        if (r.parent >= 0)
        {
            isParent[r.chainStart + (unsigned long long)r.parent] = 1;
        }
    }

    std::vector<unsigned char> pool;
    generatePool(seed, pool);
    const auto taskBytes = readBinaryFile(PRODUCTION_TASK_FILE_NAME);
    ASSERT_GT(taskBytes.size(), sizeof(score_task_file::TaskFileHeader)) << "missing/short " << PRODUCTION_TASK_FILE_NAME;
    const TaskBlocks tb = taskSubview<ProductionConfig>(taskBytes);

    std::vector<std::unique_ptr<Engine::ANN>> parentAnn(rows.size());
    for (unsigned long long k = 0; k < rows.size(); ++k)
    {
        if (isParent[k])
        {
            parentAnn[k] = std::make_unique<Engine::ANN>();
        }
    }
    std::vector<score_engine::Rating> results(rows.size(), score_engine::Rating::worst());
    std::vector<unsigned int> hashes(rows.size(), 0);

    const auto scoreRow = [&](Engine& engine, Engine::ANN& scratch, unsigned long long k)
    {
        const PositiveRow& r = rows[k];
        const Engine::ANN* parent = &scratch;
        unsigned long long parentShift = 0;
        if (r.parent < 0)
        {
            engine.deriveRootANN(r.pubkey.m256i_u8, pool.data(), scratch);
        }
        else
        {
            const unsigned long long p = r.chainStart + (unsigned long long)r.parent;
            parent = parentAnn[p].get();
            parentShift = results[p].shift;
        }
        results[k] = engine.computeScoreFromParent(*parent, parentShift, r.pubkey.m256i_u8, r.nonce.m256i_u8,
            r.anchor.m256i_u8, pool.data());
        Engine::ANN& best = isParent[k] ? *parentAnn[k] : scratch;
        engine.getBestANN(best);
        hashes[k] = childAnnHash<ProductionConfig>(best);
    };

    std::vector<unsigned long long> chainStarts;
    for (unsigned long long k = 0; k < rows.size(); ++k)
    {
        if (rows[k].chainStart == k)
        {
            chainStarts.push_back(k);
        }
    }
    chainStarts.push_back(rows.size());
    const unsigned long long numChains = chainStarts.size() - 1;

    runWorkers(workerThreadCount(numChains), [&](unsigned int threadIdx, unsigned int numThreads)
    {
        auto engine = makeEngine<ProductionConfig>(tb.topo, tb.data);
        if (!engine)
        {
            return;
        }
        auto scratch = std::make_unique<Engine::ANN>();
        for (unsigned long long c = threadIdx; c < numChains; c += numThreads)
        {
            for (unsigned long long k = chainStarts[c]; k < chainStarts[c + 1]; ++k)
            {
                if (isParent[k])
                {
                    scoreRow(*engine, *scratch, k);
                }
            }
        }
    });

    std::vector<unsigned long long> leaves;
    for (unsigned long long k = 0; k < rows.size(); ++k)
    {
        if (!isParent[k])
        {
            leaves.push_back(k);
        }
    }
    runWorkers(workerThreadCount(leaves.size()), [&](unsigned int threadIdx, unsigned int numThreads)
    {
        auto engine = makeEngine<ProductionConfig>(tb.topo, tb.data);
        if (!engine)
        {
            return;
        }
        auto scratch = std::make_unique<Engine::ANN>();
        for (unsigned long long i = threadIdx; i < leaves.size(); i += numThreads)
        {
            scoreRow(*engine, *scratch, leaves[i]);
        }
    });

    for (unsigned long long k = 0; k < rows.size(); ++k)
    {
        EXPECT_EQ(results[k].error, rows[k].score) << "gt_ant_positive row " << k;
        EXPECT_EQ(results[k].shift, rows[k].shift) << "gt_ant_positive row " << k;
        EXPECT_EQ(hashes[k], rows[k].annHash) << "gt_ant_positive row " << k;
    }
}

// Walks from small-cone parents: neuron 0 depends on only c neurons, so most rewires miss its cone and the batches
// fold many neutral steps, running the fix-up list close to SIMD_MAX_FIXUPS. No walk here slides a frame.

using TableEngine = score_engine::ScoreBpp9000<ShortWalkConfig>;

static_assert(TableEngine::populationThreshold == 128, "the tables below are for 128 neurons");
static_assert(TableEngine::numberOfMutations == 1000, "the tables below are for 1000 mutations");
static_assert(TableEngine::advanceThreshold == 3504, "the tables below are for advance threshold 3504");
static_assert(TableEngine::sequenceLength == 8928 && TableEngine::windowWidth == 8760,
    "the tables below are for 8928 targets and a frame of 8760");
static_assert(TableEngine::shiftCap == 168 && TableEngine::maxNumberOfTicks == 100000,
    "the tables below are for shift cap 168 and 100000 ticks");

static constexpr unsigned int CONE_INVALID = score_engine::Rating::INVALID_ERROR;

// Task targets, one bit each, bit j of byte i is target 8 * i + j.
static const unsigned char coneTargetBits[1116] = {
    0x12, 0x7c, 0x9f, 0xca, 0xad, 0x42, 0x05, 0xe5, 0x27, 0x73, 0xb6, 0x2d, 0x3a, 0xea, 0x3e, 0x1f,
    0xf4, 0x6c, 0xb4, 0x00, 0xa8, 0xd0, 0x52, 0xb6, 0x18, 0xe5, 0xf2, 0xff, 0x23, 0x25, 0x52, 0xa7,
    0x5a, 0x03, 0x7e, 0xc9, 0x0c, 0x70, 0x7f, 0xab, 0x51, 0xa3, 0x65, 0xba, 0x76, 0x29, 0xcb, 0xc5,
    0xe9, 0xea, 0x86, 0xaa, 0x56, 0x67, 0x3f, 0xb9, 0x0d, 0xbb, 0x94, 0x22, 0xa7, 0xcf, 0x57, 0x94,
    0x2a, 0x05, 0x50, 0x76, 0x21, 0xdc, 0x6e, 0x51, 0x45, 0x4f, 0x17, 0xcf, 0x5e, 0x03, 0x44, 0x2d,
    0x6e, 0xde, 0x65, 0xe5, 0x35, 0xa6, 0xcf, 0x0f, 0xa1, 0xb6, 0x34, 0x47, 0xf0, 0x19, 0x4c, 0x81,
    0xb9, 0x70, 0x24, 0xd6, 0x62, 0x17, 0x21, 0x2f, 0xe3, 0x5e, 0x16, 0xc4, 0x3b, 0x13, 0x29, 0xc3,
    0x3d, 0xf2, 0x42, 0x95, 0x97, 0xc5, 0x60, 0xea, 0xfe, 0x92, 0xf3, 0x39, 0x64, 0xd8, 0xd9, 0xe4,
    0x75, 0x45, 0x51, 0xdb, 0x64, 0xb1, 0x51, 0x93, 0x4b, 0xda, 0x15, 0xa5, 0x94, 0xb1, 0x29, 0x1d,
    0x45, 0x59, 0x7c, 0x73, 0xd7, 0xf5, 0x8a, 0x9b, 0x6f, 0xbd, 0x9f, 0xf0, 0x1b, 0x4f, 0x95, 0x64,
    0x10, 0x6f, 0x70, 0x85, 0x89, 0x93, 0xcc, 0x1c, 0x23, 0x23, 0x98, 0x75, 0x43, 0x33, 0x00, 0xfd,
    0x56, 0x8f, 0xe9, 0x3e, 0x35, 0xc7, 0x4d, 0x5a, 0xdf, 0x29, 0x96, 0xa2, 0x17, 0xf9, 0x8b, 0x6f,
    0x1b, 0x66, 0x3c, 0xd9, 0x3b, 0x63, 0x2a, 0x7a, 0xae, 0x44, 0x24, 0xca, 0x2b, 0x45, 0x1c, 0xdf,
    0xc3, 0x32, 0xd1, 0xcc, 0x6e, 0x21, 0x21, 0xba, 0xdb, 0xdf, 0xb2, 0x83, 0xdd, 0x1d, 0x4e, 0xa8,
    0xc9, 0x65, 0x45, 0x13, 0xd2, 0xa0, 0xf6, 0x96, 0x75, 0x72, 0xd2, 0x34, 0xcd, 0x89, 0xb3, 0x9a,
    0x2e, 0xc3, 0x93, 0xf3, 0xde, 0x7c, 0xbe, 0x72, 0xd3, 0x98, 0xb5, 0x85, 0x79, 0x02, 0xcd, 0xe7,
    0x20, 0x9b, 0x80, 0x04, 0x39, 0x84, 0x18, 0xd7, 0xab, 0x21, 0x2b, 0x19, 0x2e, 0xd2, 0xab, 0x71,
    0x4a, 0xe9, 0xf9, 0x84, 0xcb, 0x50, 0x7a, 0xd2, 0xdd, 0x1d, 0x59, 0xa1, 0x6b, 0x8c, 0x21, 0x54,
    0xc1, 0x3b, 0x39, 0x49, 0x56, 0x88, 0x78, 0xd9, 0x1d, 0x18, 0xa5, 0x0e, 0xed, 0xd3, 0x45, 0x7c,
    0x7c, 0x8b, 0xa6, 0xa1, 0xd1, 0xaa, 0xae, 0xc3, 0xdf, 0x09, 0x18, 0xa3, 0xe6, 0x96, 0x39, 0xcd,
    0x49, 0x11, 0xa4, 0x13, 0xdf, 0x19, 0x99, 0x09, 0xa8, 0xcc, 0x9b, 0x28, 0xc4, 0x51, 0x7d, 0x53,
    0xee, 0xc8, 0x29, 0x09, 0xff, 0x66, 0x74, 0xa5, 0xa6, 0x31, 0x68, 0xb5, 0xe2, 0x10, 0x17, 0xfe,
    0x2f, 0xf7, 0xe4, 0xa4, 0xc3, 0x8e, 0x65, 0xcd, 0xdb, 0xef, 0xd2, 0xa4, 0xae, 0x49, 0x4a, 0x7c,
    0x84, 0x19, 0x2c, 0x8d, 0x7a, 0x88, 0x33, 0x2e, 0x68, 0xf3, 0xe8, 0x16, 0xba, 0xe7, 0xf1, 0x7a,
    0x79, 0x12, 0x45, 0x37, 0x89, 0x5a, 0xac, 0x27, 0xd3, 0xe4, 0x9a, 0x2c, 0xe9, 0xd7, 0x07, 0x18,
    0x4f, 0x9a, 0x8a, 0xcc, 0xed, 0x23, 0x53, 0x04, 0x2e, 0x24, 0xcd, 0x5a, 0xf8, 0x78, 0xd0, 0xf4,
    0xf5, 0x89, 0x65, 0x65, 0x3a, 0xbe, 0xf6, 0x46, 0x4d, 0x63, 0xd0, 0xb1, 0x91, 0x8f, 0xa6, 0x04,
    0x0f, 0x8d, 0xa7, 0x75, 0x6d, 0x4c, 0xcc, 0xd9, 0xa1, 0xdc, 0x8e, 0xd9, 0xb2, 0x27, 0x18, 0x8f,
    0x43, 0x53, 0x2c, 0x3c, 0x1e, 0xce, 0xf4, 0x75, 0x70, 0x68, 0xfd, 0x11, 0x7f, 0xa7, 0xc5, 0xe1,
    0x90, 0xce, 0x2d, 0xd0, 0xbe, 0x77, 0xa9, 0x36, 0x5f, 0x2f, 0x2d, 0xee, 0x12, 0xa6, 0xe7, 0x7f,
    0x20, 0x4d, 0x4e, 0xa6, 0x2a, 0xc8, 0xa0, 0xb8, 0x01, 0x6c, 0xe7, 0x78, 0x88, 0x06, 0xbb, 0x1a,
    0xba, 0x71, 0xfd, 0xb4, 0x8e, 0x06, 0x00, 0xd7, 0x4e, 0x64, 0xdc, 0x86, 0x01, 0xf9, 0xf1, 0x4e,
    0x4c, 0xb1, 0x45, 0xe8, 0x9c, 0x8e, 0x28, 0x3b, 0x18, 0x2f, 0xb5, 0xab, 0xec, 0xf2, 0x9e, 0x4f,
    0x63, 0x22, 0x0e, 0xaf, 0xd1, 0xac, 0x77, 0x64, 0xb1, 0xf8, 0x07, 0xf2, 0x44, 0xc6, 0xc4, 0x54,
    0xd4, 0x49, 0xff, 0xf2, 0x96, 0xb9, 0x91, 0x0f, 0xb5, 0x81, 0xb9, 0x26, 0xaf, 0xe4, 0x31, 0x3e,
    0x3d, 0x47, 0x50, 0xd6, 0x7e, 0x9b, 0xf3, 0x38, 0xcf, 0x36, 0xab, 0xe2, 0x59, 0x9f, 0x99, 0x07,
    0xb5, 0x81, 0x57, 0x6f, 0x3e, 0x4b, 0x5f, 0x88, 0x2c, 0x08, 0xdf, 0xb9, 0xbc, 0xf5, 0x8a, 0x9a,
    0x71, 0x9b, 0x1d, 0x0b, 0x7d, 0x17, 0x43, 0xe6, 0xc2, 0x78, 0x82, 0x76, 0x18, 0x79, 0xf5, 0x2f,
    0x6b, 0x88, 0x66, 0xf7, 0xc1, 0x64, 0x41, 0x48, 0xd7, 0x7e, 0x8e, 0x5b, 0x96, 0x1b, 0xfa, 0x31,
    0x92, 0x4c, 0x56, 0xd6, 0x8c, 0x71, 0xa7, 0x28, 0xfd, 0x2e, 0xc9, 0x10, 0x0a, 0x2d, 0xc8, 0x4e,
    0x85, 0xb8, 0x57, 0xca, 0x9b, 0x72, 0xd4, 0x38, 0x9a, 0x93, 0x6b, 0x50, 0x75, 0x31, 0xf0, 0x57,
    0x27, 0x6c, 0x15, 0x19, 0xd8, 0x29, 0xa9, 0xa6, 0x6c, 0x76, 0xab, 0x70, 0xa2, 0x6b, 0x6e, 0x6e,
    0xe2, 0xd7, 0xed, 0x02, 0x25, 0x73, 0x37, 0x86, 0xb9, 0xc9, 0xaa, 0x20, 0xcf, 0x52, 0x3d, 0x18,
    0x6a, 0x9b, 0xa8, 0x0f, 0x8d, 0x9e, 0xa2, 0xad, 0x51, 0x10, 0x9b, 0x53, 0x79, 0x49, 0x58, 0xc1,
    0x6b, 0x4d, 0x01, 0x7b, 0x03, 0xad, 0x30, 0x5d, 0xab, 0x3e, 0x8c, 0xff, 0x8d, 0xad, 0x2a, 0x79,
    0x04, 0xcf, 0x14, 0xce, 0x64, 0xc4, 0x81, 0xf2, 0x0b, 0xf4, 0x2c, 0x63, 0xa7, 0x31, 0xad, 0x62,
    0x33, 0x8d, 0xc0, 0x0d, 0x3b, 0x7b, 0xcc, 0xae, 0xe3, 0x1e, 0xda, 0xd3, 0x57, 0x2e, 0xf3, 0x25,
    0x12, 0xbc, 0x98, 0x2f, 0x76, 0x1c, 0x70, 0x35, 0x92, 0xf5, 0x1a, 0xb9, 0xe7, 0xf6, 0x2d, 0xcf,
    0xd9, 0xa1, 0x1d, 0x1f, 0x65, 0x5f, 0x5e, 0xe8, 0x2d, 0x33, 0x40, 0x34, 0x8f, 0x39, 0xcb, 0xc8,
    0x92, 0xf8, 0x58, 0xf6, 0x18, 0x72, 0x4d, 0x31, 0x84, 0x16, 0x5a, 0xfc, 0x56, 0x98, 0x99, 0xaf,
    0x09, 0x52, 0x62, 0xb2, 0xa1, 0xdd, 0xf9, 0x0c, 0x4b, 0x72, 0x62, 0xf5, 0xfe, 0xc4, 0x35, 0xe5,
    0x00, 0x36, 0xcf, 0xd9, 0xf5, 0x7e, 0xa3, 0x5d, 0x67, 0x86, 0xfb, 0x26, 0x1c, 0x18, 0x75, 0x0b,
    0x96, 0x78, 0xb3, 0xdf, 0x82, 0x8c, 0x0f, 0x9c, 0xab, 0x83, 0x51, 0x0c, 0x0f, 0xbd, 0x98, 0x1e,
    0x20, 0x8a, 0x8f, 0x31, 0x1f, 0xe5, 0xae, 0x61, 0xd8, 0x07, 0x80, 0x74, 0x3b, 0xfa, 0x00, 0x43,
    0xa3, 0x8b, 0xd2, 0x07, 0x56, 0x9b, 0xb5, 0x27, 0x55, 0x45, 0xf3, 0x23, 0x3f, 0x34, 0x2a, 0x60,
    0x6f, 0x12, 0x4d, 0x38, 0xc2, 0xbb, 0xf2, 0xf1, 0xb9, 0x89, 0x1a, 0xdd, 0x0e, 0xf3, 0xf8, 0x5d,
    0xb6, 0x3d, 0xd3, 0x01, 0xe9, 0x9b, 0x30, 0x7b, 0x0c, 0x99, 0x72, 0xa0, 0xf8, 0x8d, 0x34, 0xf7,
    0xcf, 0xc2, 0x6a, 0x6f, 0x04, 0x43, 0x80, 0xb4, 0x55, 0x25, 0x24, 0x6a, 0x27, 0xfd, 0x62, 0xac,
    0x16, 0xb1, 0x5f, 0xb0, 0x1f, 0xc1, 0xaa, 0x3b, 0xdd, 0xf6, 0xa6, 0x6e, 0xd5, 0xad, 0xa2, 0x26,
    0x62, 0x95, 0x17, 0xb9, 0xb7, 0x2a, 0x34, 0xa3, 0xe0, 0xb4, 0x53, 0x5a, 0x31, 0xd2, 0x29, 0xe9,
    0x76, 0xa1, 0x38, 0xd0, 0xcb, 0x22, 0x63, 0x2d, 0xd8, 0x4b, 0x04, 0xb4, 0x1c, 0xba, 0x58, 0x31,
    0xb4, 0xa2, 0x8f, 0x5d, 0x3f, 0x53, 0xf6, 0x0b, 0x0a, 0xcb, 0xa9, 0x79, 0xd6, 0xf3, 0xeb, 0xc3,
    0x43, 0x9e, 0x5a, 0x2e, 0xc8, 0x54, 0xda, 0xe5, 0x99, 0x24, 0xf1, 0x30, 0xbb, 0x36, 0x77, 0xb3,
    0x1b, 0x55, 0x35, 0x63, 0x49, 0xa8, 0x23, 0x46, 0xe5, 0x26, 0x35, 0x89, 0x26, 0xca, 0x4f, 0xfb,
    0x83, 0x1d, 0xe6, 0xce, 0x22, 0x7b, 0xd1, 0x27, 0x08, 0x53, 0x5f, 0x3b, 0xa9, 0xab, 0xae, 0x4a,
    0xd6, 0x40, 0x18, 0x82, 0xeb, 0x09, 0x72, 0xb3, 0x67, 0x72, 0x61, 0x3f, 0x34, 0xea, 0x53, 0x98,
    0xfe, 0xb3, 0x2e, 0x3f, 0x14, 0xeb, 0xd4, 0xe9, 0x66, 0xed, 0x2d, 0xa8, 0x40, 0xc7, 0xd2, 0x24,
    0xcf, 0x37, 0x63, 0x7c, 0x13, 0xbb, 0x19, 0xad, 0xd5, 0x61, 0x55, 0xa2, 0x36, 0xf0, 0x0f, 0x60,
    0xb1, 0xe5, 0x79, 0x70, 0x73, 0x17, 0x9a, 0x91, 0x65, 0x75, 0xb4, 0xa3, 0xb4, 0x83, 0xa9, 0xfa,
    0x5c, 0x33, 0xc9, 0x63, 0x67, 0x23, 0x2c, 0x2f, 0x7e, 0x62, 0x16, 0xf4
};

struct ConeWalkExpect
{
    unsigned int error;
    unsigned int shift;
    unsigned int parentError;
    unsigned int parentShift;
    unsigned int annHash;
};

struct FixupWalk
{
    unsigned int seed;
    unsigned int cone;
    unsigned int changesPerStep;
    unsigned int exploreSteps;
    unsigned long long limit;
    unsigned long long parentShift;
    ConeWalkExpect expected;
};

static const FixupWalk fixupWalks[] = {
    {   862, 1,  7, 118, 168, 1, { 4240, 1, 4343, 1, 0xb4a03833u } },
    {   908, 1, 10,  56, 168, 2, { 4230, 2, 4344, 2, 0x321ebc34u } },
    {  5447, 1,  4, 217,   3, 2, { 4232, 2, 4344, 2, 0x02f162cdu } },
    {  6411, 1,  9, 213,   3, 0, { 4252, 0, 4344, 0, 0x3f28802cu } },
    { 15251, 1,  6, 178,   3, 2, { 4231, 2, 4344, 2, 0xafafbcfcu } },
    {   431, 2,  6,  43,   3, 2, { 4254, 2, 4344, 2, 0x265b6691u } },
    {   665, 2,  9, 193,   3, 2, { 4238, 2, 4416, 2, 0x3a4e8885u } },
    {   886, 2,  8, 250, 168, 1, { 4240, 1, 4343, 1, 0xb6a0f761u } },
    {   935, 2,  9, 150,   3, 2, { 4245, 2, 4344, 2, 0x62b5867fu } },
    {  1058, 2,  9, 150, 168, 2, { 4249, 2, 4344, 2, 0xa73cd6e2u } },
    {  1559, 2,  4,  39,   3, 2, { 4233, 2, 4416, 2, 0x7693f58fu } },
    {  1735, 2,  9, 146,   3, 1, { 4235, 1, 4343, 1, 0x10f8fd0bu } },
    {  2197, 2,  3,   9,   3, 1, { 4223, 1, 4343, 1, 0x7e63cbc0u } },
    {  2457, 2,  2,  91,   3, 0, { 4225, 0, 4344, 0, 0x6ce438c7u } },
    {    85, 4,  9, 105,   3, 1, { 4224, 1, 4367, 1, 0xcf6d2dccu } },
    {   136, 4,  9, 236, 168, 1, { 4242, 1, 4328, 1, 0x1a52ffc7u } },
    {   300, 4,  5, 237, 168, 0, { 4250, 0, 4390, 0, 0x324fc047u } },
    {   373, 4, 10,  93,   3, 1, { 4216, 1, 4433, 1, 0x3e4b9f0cu } },
    {   772, 4,  6, 232, 168, 1, { 4239, 1, 4248, 1, 0x14723273u } },
    {  1146, 4,  8, 170, 168, 0, { 4203, 0, 4391, 0, 0xc5eead78u } },
    {  1213, 4, 10, 102,   3, 1, { 4262, 1, 4349, 1, 0x6021fb51u } },
    {  1294, 4, 10, 114, 168, 1, { 4233, 1, 4416, 1, 0x5c1549cdu } },
    {  2132, 4,  8, 148, 168, 2, { 4211, 2, 4344, 2, 0x65a4b89au } },
    {  2527, 4, 10,  80,   3, 1, { 4219, 1, 4343, 1, 0x54280cfbu } },
    {  2812, 4,  3, 106, 168, 1, { 4179, 1, 4395, 1, 0x3b9ebdc9u } },
    {  2954, 4,  3, 125, 168, 2, { 4203, 2, 4392, 2, 0x5f40708cu } },
    {  3126, 4,  4,  25, 168, 0, { 4247, 0, 4384, 0, 0x2d1f783au } },
    {  3175, 4,  2, 181,   3, 1, { 4271, 1, 4417, 1, 0xce17d2c6u } },
    {  3416, 4,  7, 244, 168, 2, { 4219, 2, 4344, 2, 0xca1ef1abu } },
    {  3853, 4,  8, 164,   3, 1, { 4207, 1, 4289, 1, 0x1d868a0bu } },
    {  4048, 4, 10,  34, 168, 1, { 4243, 1, 4329, 1, 0xccc0afdeu } },
    {  4286, 4,  8, 134, 168, 2, { 4200, 2, 4372, 2, 0xea7d390cu } },
    {  4527, 4, 10, 197,   3, 0, { 4229, 0, 4416, 0, 0x0c033d0bu } },
    {  4669, 4, 10, 216,   3, 1, { 4199, 1, 4267, 1, 0xd6180535u } },
    {  4801, 4, 10, 104,   3, 1, { 4245, 1, 4417, 1, 0x5e9f3842u } },
    {  4869, 4,  9,  23,   3, 0, { 4228, 0, 4344, 0, 0x4e30ba8cu } },
    {  4928, 4,  7,  54, 168, 2, { 4244, 2, 4400, 2, 0x0261323au } },
    {  5411, 4,  7, 168,   3, 2, { 4234, 2, 4288, 2, 0x6cd3b4f7u } },
    {  5549, 4,  7, 237,   3, 2, { 4256, 2, 4288, 2, 0xb743e054u } },
    {  5723, 4,  6, 113,   3, 2, { 4234, 2, 4434, 2, 0x8c243678u } },
    {   574, 8,  2,  77, 168, 1, { 4232, 1, 4385, 1, 0xc799c1a6u } },
    {  3686, 8, 10, 134, 168, 2, { 4234, 2, 4398, 2, 0xfa820c42u } },
    {  4251, 8, 10, 248,   3, 0, { 4248, 0, 4417, 0, 0xc09de8a0u } },
    {  4261, 8,  7, 123,   3, 1, { 4225, 1, 4449, 1, 0xe566e99au } },
    {  5024, 8,  7,  69, 168, 2, { 4224, 2, 4357, 2, 0xcbd805fcu } },
    {  7104, 8,  5, 211, 168, 0, { 4236, 0, 4373, 0, 0x6df9a8c8u } },
    {  7779, 8,  9, 232,   3, 0, { 4242, 0, 4353, 0, 0x84263bebu } },
    {  8880, 8,  9,  53, 168, 0, { 4239, 0, 4345, 0, 0xef8adf8du } }
};

struct ConeCase
{
    unsigned int index;
    unsigned int cone;
    unsigned int changesPerStep;
    ConeWalkExpect expected[2];
};

static const ConeCase coneCases[] = {
    { 16,  4,  1, { { 4224, 1, 4417, 1, 0xadc7b2b5u }, { 4220, 1, 4224, 1, 0x19816e0eu } } },
    { 24,  8,  1, { { 4234, 0, 4388, 0, 0x2b20da71u }, { 4203, 0, 4234, 0, 0x7a4ee52fu } } },
    { 27,  8, 10, { { 4217, 0, 4388, 0, 0xf3f52b25u }, { 4217, 0, 4217, 0, 0xf3f52b25u } } },
    { 28,  8,  1, { { 4241, 1, 4399, 1, 0x7beb4b18u }, { 4241, 1, 4241, 1, 0x7beb4b18u } } },
    { 31,  8, 10, { { 4221, 1, 4378, 1, 0x26fb7048u }, { 4221, 1, 4221, 1, 0x26fb7048u } } },
    { 40, 16,  1, { { 4220, 1, 4351, 1, 0x8db30e1eu }, { 4207, 1, 4220, 1, 0xbbf47a86u } } },
    { 43, 16, 10, { { 4219, 1, 4438, 1, 0x2aec634du }, { 4205, 1, 4219, 1, 0xd1ca3fb0u } } },
    { 52, 64,  1, { { 4244, 1, 4340, 1, 0xbc29a127u }, { 4237, 1, 4244, 1, 0xb9c0dee1u } } },
    { 55, 64, 10, { { 4249, 1, 4358, 1, 0xe7b21b5du }, { 4242, 1, 4249, 1, 0xc6b5fa64u } } }
};

static unsigned int coneLcg(unsigned int s)
{
    return s * 1664525u + 1013904223u;
}

static void coneFill(unsigned char* b, unsigned int n, unsigned int s)
{
    for (unsigned int i = 0; i < n; ++i)
    {
        s = coneLcg(s);
        b[i] = (unsigned char)(s >> 24);
    }
}

static void coneNonce(unsigned char* nonce, unsigned int s)
{
    coneFill(nonce, 32, s);
    nonce[0] = (unsigned char)score_engine::AlgoType::Bpp9000;
    nonce[1] = (unsigned char)(((nonce[1] % 10) + 1) | (score_engine::BPP9000_MODE_WIRING << 4));
    nonce[2] = (unsigned char)(nonce[2] % (TableEngine::numberOfMutations + 1));
}

// Neurons 0..c-1 form a closed loop so neuron 0 depends on exactly c of them.
static void coneParent(TableEngine::ANN& a, unsigned int c, unsigned int seed)
{
    const unsigned int population = (unsigned int)TableEngine::populationThreshold;
    unsigned int s = seed;
    for (unsigned int n = 0; n < population; ++n)
    {
        for (unsigned int r = 0; r < 2; ++r)
        {
            s = coneLcg(s);
            const unsigned int span = (n < c) ? c : population;
            a.neighbor[n * 2 + r] = (unsigned short)((s >> 16) % span);
        }
        if (n < c)
        {
            a.neighbor[n * 2] = (unsigned short)((n + 1) % c);
        }
    }
}

struct ConeFixture
{
    std::vector<unsigned char> targets;
    std::vector<unsigned char> pool;
    std::unique_ptr<TableEngine> engine;
};

static bool makeConeFixture(ConeFixture& f)
{
    f.targets.resize(TableEngine::sequenceLength);
    unsigned int ones = 0;
    for (unsigned long long i = 0; i < f.targets.size(); ++i)
    {
        f.targets[i] = (unsigned char)((coneTargetBits[i >> 3] >> (i & 7)) & 1u);
        ones += f.targets[i];
    }
    if (ones != 4502u)
    {
        ADD_FAILURE() << "coneTargetBits changed, the tables are void";
        return false;
    }
    m256i miningSeed = m256i::zero();
    coneFill(miningSeed.m256i_u8, 32, 7);
    generatePool(miningSeed, f.pool);
    f.engine = std::make_unique<TableEngine>();
    f.engine->initMemory();
    return f.engine->loadTaskTargets(f.targets.data(), f.targets.size());
}

template<typename Cfg>
static void expectConeWalk(const score_engine::ScoreBpp9000<Cfg>& engine, const score_engine::Rating& r,
    const typename score_engine::ScoreBpp9000<Cfg>::ANN& best, const ConeWalkExpect& e, const std::string& where)
{
    ASSERT_EQ(r.error, e.error) << where;
    ASSERT_EQ(r.shift, e.shift) << where;
    ASSERT_EQ(engine.parentRating.error, e.parentError) << where;
    ASSERT_EQ(engine.parentRating.shift, e.parentShift) << where;
    ASSERT_EQ(childAnnHash<Cfg>(best), e.annHash) << where;
}

TEST(TestQubicScoreFunction, Bpp9000FixupReserveSmallCone)
{
    ConeFixture f;
    ASSERT_TRUE(makeConeFixture(f));

    auto parent = std::make_unique<TableEngine::ANN>();
    auto best = std::make_unique<TableEngine::ANN>();
    for (const FixupWalk& w : fixupWalks)
    {
        coneParent(*parent, w.cone, w.seed * 7919u + w.cone * 131u);
        unsigned char publicKey[32];
        unsigned char nonce[32];
        unsigned char anchor[32];
        coneFill(publicKey, 32, w.seed ^ 0x5a5a0000u);
        coneNonce(nonce, w.seed * 2654435761u + w.cone);
        coneFill(anchor, 32, w.seed + 0x77770000u);
        ASSERT_EQ((unsigned int)(nonce[1] & 15u), w.changesPerStep) << "seed " << w.seed;
        ASSERT_EQ((unsigned int)nonce[2], w.exploreSteps) << "seed " << w.seed;

        const score_engine::Rating r = f.engine->computeScoreFromParent(*parent, w.parentShift, publicKey, nonce,
            anchor, f.pool.data(), w.limit);
        f.engine->getBestANN(*best);
        expectConeWalk(*f.engine, r, *best, w.expected, "seed " + std::to_string(w.seed));
    }
}

TEST(TestQubicScoreFunction, Bpp9000SmallConeAgainstTable)
{
    ConeFixture f;
    ASSERT_TRUE(makeConeFixture(f));

    auto parent = std::make_unique<TableEngine::ANN>();
    auto best = std::make_unique<TableEngine::ANN>();
    for (const ConeCase& k : coneCases)
    {
        coneParent(*parent, k.cone, 7000u + k.index);
        unsigned char publicKey[32];
        coneFill(publicKey, 32, 7500u + k.index);
        const unsigned long long limit = (k.index % 2 == 0) ? TableEngine::shiftCap : 3;
        unsigned long long parentShift = k.index % 3;
        for (unsigned int d = 0; d < 2; ++d)
        {
            unsigned char nonce[32];
            unsigned char anchor[32];
            coneNonce(nonce, 8000u + k.index * 16u + d);
            nonce[1] = (unsigned char)(k.changesPerStep | (score_engine::BPP9000_MODE_WIRING << 4));
            coneFill(anchor, 32, 9000u + k.index * 16u + d);

            const score_engine::Rating r = f.engine->computeScoreFromParent(*parent, parentShift, publicKey, nonce,
                anchor, f.pool.data(), limit);
            f.engine->getBestANN(*best);
            expectConeWalk(*f.engine, r, *best, k.expected[d],
                "case " + std::to_string(k.index) + " walk " + std::to_string(d));

            *parent = *best;
            parentShift = r.shift;
        }
    }
}

// Walks from parents whose children mostly time out, slide frames or can never emit, for the timeout, slide and
// stuck-lane code of the batch, tail and handoff paths. Every walk runs on the cone fixture's pool.

static_assert(TimeoutConfig::populationThreshold == 256 && TimeoutConfig::numberOfMutations == 100
    && TimeoutConfig::maxNumberOfTicks == 2 * TimeoutConfig::windowWidth + 3, "the table below is for this TimeoutConfig");

static constexpr unsigned int DEGENERATE_ANT_CONFIG = 0;
static constexpr unsigned int DEGENERATE_TIMEOUT_CONFIG = 1;

static constexpr unsigned int DEGENERATE_CANCEL = 0;
static constexpr unsigned int DEGENERATE_GROUPS = 1;

static constexpr unsigned int TARGETS_ZERO = 0;
static constexpr unsigned int TARGETS_ONE = 1;
static constexpr unsigned int TARGETS_CONE = 2;

struct DegenerateWalk
{
    unsigned int config;
    unsigned int family;
    unsigned int variant;
    unsigned int cone;
    unsigned int targets;
    unsigned int seed;
    unsigned int changesPerStep;
    unsigned int exploreSteps;
    unsigned long long limit;
    unsigned long long parentShift;
    ConeWalkExpect expected;
};

static const DegenerateWalk degenerateWalks[] = {
    { DEGENERATE_ANT_CONFIG,     DEGENERATE_CANCEL, 3,   0, TARGETS_ONE,  4066791052u, 10,  40, 168,   1, { 0, 168, CONE_INVALID, 1, 0xc1cb65deu } },
    { DEGENERATE_ANT_CONFIG,     DEGENERATE_CANCEL, 2,   0, TARGETS_ZERO, 2056478760u,  1,  40,   3,   0, { 0, 3, 0, 3, 0xa5bcbfc2u } },
    { DEGENERATE_ANT_CONFIG,     DEGENERATE_GROUPS, 0,  64, TARGETS_ONE,  2529854353u,  3, 255, 168, 168, { 4231, 168, 8760, 168, 0x10d37e41u } },
    { DEGENERATE_ANT_CONFIG,     DEGENERATE_GROUPS, 2,  16, TARGETS_ONE,  3346624893u,  4,   0,   3,   0, { 4235, 0, CONE_INVALID, 0, 0x3cdb2d80u } },
    { DEGENERATE_TIMEOUT_CONFIG, DEGENERATE_CANCEL, 2,   0, TARGETS_CONE, 2160707933u,  2,   0, 168,   1, { 4343, 1, 4417, 1, 0x8dcd8b3fu } },
};

template<typename Cfg>
static void setLinks(typename score_engine::ScoreBpp9000<Cfg>::ANN& a, unsigned int n, unsigned int x, unsigned int y)
{
    static_assert(Cfg::numberOfNeighbors == 2, "two links per neuron");
    a.neighbor[n * 2] = (unsigned short)x;
    a.neighbor[n * 2 + 1] = (unsigned short)y;
}

// Neuron 0 is the output, every link not set here is drawn from seed over the whole population.
// CANCEL: neuron 2 reads neuron 1 twice (-x) and neuron 3 reads 1 and 2 (x - x), so neuron 3 is 0 from tick 1 whatever
// neuron 1 reads. Neurons 4 and 5 read each other twice and hold 1 and 2, in variants 2 and 3 every neuron from 6 on
// reads 3 and 5 and holds 2. The output reads neuron 3 twice (variants 0 and 2: 1, then 0 forever) or 5 and 3
// (variants 1 and 3: 1, then never again).
// GROUPS: the low group 1 .. lowEnd - 1 reads the high group lowEnd .. cone - 1 and the high group reads the low group,
// so the low group holds 1 and the high group 2 from tick 1, and a link moved within its group keeps that. The output
// reads a low and a high neuron (variant 0: 1, then 0 forever), two high ones (variant 1: 1 on every tick) or two low
// ones (variant 2: 1, then never again).
template<typename Cfg>
static void degenerateParent(typename score_engine::ScoreBpp9000<Cfg>::ANN& a, unsigned int family, unsigned int variant,
    unsigned int cone, unsigned int seed)
{
    const unsigned int population = (unsigned int)Cfg::populationThreshold;
    unsigned int s = seed;
    for (unsigned int i = 0; i < population * 2; ++i)
    {
        s = coneLcg(s);
        a.neighbor[i] = (unsigned short)((s >> 16) % population);
    }
    if (family == DEGENERATE_CANCEL)
    {
        setLinks<Cfg>(a, 2, 1, 1);
        setLinks<Cfg>(a, 3, 1, 2);
        setLinks<Cfg>(a, 4, 5, 5);
        setLinks<Cfg>(a, 5, 4, 4);
        if (variant >= 2)
        {
            for (unsigned int n = 6; n < population; ++n)
            {
                setLinks<Cfg>(a, n, 3, 5);
            }
        }
        const unsigned int first = (variant % 2 == 0) ? 3u : 5u;
        setLinks<Cfg>(a, 0, first, 3);
    }
    else if (family == DEGENERATE_GROUPS)
    {
        const unsigned int lowEnd = (cone + 1) / 2;
        unsigned int pick[4];
        for (unsigned int n = 1; n < cone; ++n)
        {
            for (unsigned int r = 0; r < 2; ++r)
            {
                s = coneLcg(s);
                const unsigned int d = s >> 16;
                const unsigned int source = (n < lowEnd) ? lowEnd + d % (cone - lowEnd) : 1 + d % (lowEnd - 1);
                a.neighbor[n * 2 + r] = (unsigned short)source;
            }
        }
        for (unsigned int k = 0; k < 4; ++k)
        {
            s = coneLcg(s);
            const unsigned int d = s >> 16;
            pick[k] = (k < 2) ? 1 + d % (lowEnd - 1) : lowEnd + d % (cone - lowEnd);
        }
        if (variant == 0)
        {
            setLinks<Cfg>(a, 0, pick[0], pick[2]);
        }
        else if (variant == 1)
        {
            setLinks<Cfg>(a, 0, pick[2], pick[3]);
        }
        else
        {
            setLinks<Cfg>(a, 0, pick[0], pick[1]);
        }
    }
}

static void degenerateTargets(unsigned int kind, const std::vector<unsigned char>& coneTargets, std::vector<unsigned char>& out)
{
    for (unsigned long long i = 0; i < out.size(); ++i)
    {
        if (kind == TARGETS_ZERO)
        {
            out[i] = 0;
        }
        else if (kind == TARGETS_ONE)
        {
            out[i] = 1;
        }
        else if (kind == TARGETS_CONE)
        {
            out[i] = coneTargets[i];
        }
    }
}

static void degenerateWalkInputs(const DegenerateWalk& w, unsigned char* publicKey, unsigned char* nonce, unsigned char* anchor)
{
    coneFill(publicKey, 32, w.seed ^ 0x3c3c0000u);
    coneFill(nonce, 32, w.seed * 2654435761u + 17u);
    nonce[0] = (unsigned char)score_engine::AlgoType::Bpp9000;
    nonce[1] = (unsigned char)(w.changesPerStep | (score_engine::BPP9000_MODE_WIRING << 4));
    nonce[2] = (unsigned char)w.exploreSteps;
    coneFill(anchor, 32, w.seed + 0x55550000u);
}

template<typename Cfg>
static score_engine::Rating runDegenerateWalk(score_engine::ScoreBpp9000<Cfg>& engine, const DegenerateWalk& w,
    const ConeFixture& f, typename score_engine::ScoreBpp9000<Cfg>::ANN& parent)
{
    std::vector<unsigned char> targets(Cfg::sequenceLength);
    degenerateTargets(w.targets, f.targets, targets);
    const bool loaded = engine.loadTaskTargets(targets.data(), targets.size());
    EXPECT_TRUE(loaded) << "seed " << w.seed;
    degenerateParent<Cfg>(parent, w.family, w.variant, w.cone, w.seed);
    unsigned char publicKey[32];
    unsigned char nonce[32];
    unsigned char anchor[32];
    degenerateWalkInputs(w, publicKey, nonce, anchor);
    return engine.computeScoreFromParent(parent, w.parentShift, publicKey, nonce, anchor, f.pool.data(), w.limit);
}

template<typename Cfg>
static void checkDegenerateWalks(unsigned int config, const ConeFixture& f)
{
    using Engine = score_engine::ScoreBpp9000<Cfg>;
    auto engine = std::make_unique<Engine>();
    engine->initMemory();
    auto parent = std::make_unique<typename Engine::ANN>();
    auto best = std::make_unique<typename Engine::ANN>();
    for (unsigned long long i = 0; i < sizeof(degenerateWalks) / sizeof(degenerateWalks[0]); ++i)
    {
        const DegenerateWalk& w = degenerateWalks[i];
        if (w.config != config)
        {
            continue;
        }
        const score_engine::Rating r = runDegenerateWalk<Cfg>(*engine, w, f, *parent);
        engine->getBestANN(*best);
        expectConeWalk<Cfg>(*engine, r, *best, w.expected, "row " + std::to_string(i));
    }
}

TEST(TestQubicScoreFunction, Bpp9000DegenerateChildrenAgainstTable)
{
    ConeFixture f;
    ASSERT_TRUE(makeConeFixture(f));
    checkDegenerateWalks<ShortWalkConfig>(DEGENERATE_ANT_CONFIG, f);
    checkDegenerateWalks<TimeoutConfig>(DEGENERATE_TIMEOUT_CONFIG, f);
}

#endif
