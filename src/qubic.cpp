#define SINGLE_COMPILE_UNIT

// #define INCLUDE_CONTRACT_TEST_EXAMPLES


// contract_def.h needs to be included first to make sure that contracts have minimal access
#include "contract_core/contract_def.h"
#include "contract_core/contract_exec.h"

#include <lib/platform_common/qintrin.h>

#include "network_messages/all.h"

#include "private_settings.h"
#include "public_settings.h"



////////// C++ helpers \\\\\\\\\\

#include "platform/m256.h"
#include "platform/concurrency.h"
#include "platform/concurrency_impl.h"
// TODO: Use "long long" instead of "int" for DB indices


#include <lib/platform_efi/uefi.h>
#include <lib/platform_common/processor.h>
#include <lib/platform_common/compiler_optimization.h>
#include "platform/time.h"
#include "platform/file_io.h"
#include "platform/time_stamp_counter.h"
#include "platform/memory_util.h"
#include "platform/profiling.h"

#include "platform/custom_stack.h"

#include "text_output.h"

#include "kangaroo_twelve.h"
#include "four_q.h"
#include "score.h"

#include "network_core/tcp4.h"
#include "network_core/peers.h"

#include "system.h"
#include "qpi/impl/qpi_system_impl.h"

#include "assets/assets.h"
#include "assets/net_msg_impl.h"
#include "qpi/impl/qpi_assets_impl.h"

#include "spectrum/spectrum.h"
#include "qpi/impl/qpi_spectrum_impl.h"

#include "logging/logging.h"
#include "logging/net_msg_impl.h"

#include "ticking/ticking.h"
#include "ticking/tick_storage.h"
#include "ticking/pending_txs_pool.h"
#include "qpi/impl/qpi_ticking_impl.h"
#include "vote_counter.h"
#include "ticking/execution_fee_report_collector.h"
#include "ticking/stable_computor_index.h"
#include "network_messages/execution_fees.h"

#include "contract_core/ipo.h"
#include "qpi/impl/qpi_ipo_impl.h"

#include "addons/tx_status_request.h"

#include "files/files.h"
#include "mining/mining.h"
#include "mining/custom_qubic_mining_storage.h"
#include "mining/ant_colony/ant_colony_bpp9000.h"

#include "oracle_core/oracle_engine.h"
#include "oracle_core/net_msg_impl.h"
#include "oracle_core/snapshot_files.h"
#include "mining/ant_colony/ant_pending_solutions.h"
#include "mining/ant_colony/ant_tick_solutions.h"
#include "oracle_core/oracle_interfaces_def.h"
#include "qpi/impl/qpi_oracle_impl.h"

#include "oc_core/oc_engine.h"
#include "oc_core/oc_interfaces_def.h"
#include "oc_core/snapshot_files.h"
#include "qpi/impl/qpi_oc_impl.h"

#include "qpi/impl/qpi_mining_impl.h"
#include "revenue.h"
#include "mining/price_feed.h"
#include "mining/prediction_phase.h"

#if USE_PARALLEL_SIGN_VOTES
#include "optimizations/opt_parallel_sign_votes.h"
#endif
#if USE_PARALLEL_K12_LEAVES
#include "optimizations/opt_parallel_k12_leaves.h"
#endif

////////// Qubic \\\\\\\\\\

#define CONTRACT_STATES_DEPTH 10 // Is derived from MAX_NUMBER_OF_CONTRACTS (=N)
#define TICK_REQUESTING_PERIOD 500ULL
#define MAX_NUMBER_EPOCH 1000ULL
#define NUMBER_OF_MINER_SOLUTION_FLAGS 0x100000000
#define NUMBER_OF_ANT_SOLUTION_FLAGS 0x100000000
#define MAX_MESSAGE_PAYLOAD_SIZE MAX_TRANSACTION_SIZE
#define MAX_UNIVERSE_SIZE 1073741824
#define MESSAGE_DISSEMINATION_THRESHOLD 1000000000
#define PORT 21841
#define SYSTEM_DATA_SAVING_PERIOD 300000ULL
#define TICK_TRANSACTIONS_PUBLICATION_OFFSET 2 // Must be only 2
#define MIN_MINING_SOLUTIONS_PUBLICATION_OFFSET 3 // Must be 3+
#define ORACLE_REPLY_COMMIT_PUBLICATION_OFFSET 4
#define ORACLE_REPLY_REVEAL_PUBLICATION_OFFSET 3
#define OC_AUTH_SIGNATURE_PUBLICATION_OFFSET 3 // Must be 3+: tick data for T+2 is already crafted during processTick(T)
static_assert(OC_AUTH_RESCHEDULE_TICKS > OC_AUTH_SIGNATURE_PUBLICATION_OFFSET,
    "A retry must not fire before the previous attempt's target tick has executed.");
static_assert(OC_AUTH_RESCHEDULE_TICKS + OC_AUTH_SIGNATURE_PUBLICATION_OFFSET < OC_INVOCATION_TIMEOUT_DEFAULT_TICKS,
    "The first retry must be able to execute before the invocation times out.");
#define TIME_ACCURACY 5000
constexpr unsigned long long TARGET_MAINTHREAD_LOOP_DURATION = 30; // mcs, it is the target duration of the main thread loop
constexpr unsigned int COMMON_BUFFERS_COUNT = 2;


struct Processor : public CustomStack
{
    enum Type { Unused = 0, RequestProcessor, TickProcessor, ContractProcessor };
    Type type;
    EFI_EVENT event;
    Peer* peer;
    void* buffer;
};




static volatile int shutDownNode = 0;
static volatile unsigned char mainAuxStatus = 0;
static volatile unsigned char isVirtualMachine = 0; // indicate that it is running on VM, to avoid running some functions for BM  (for testing and developing purposes)
static volatile bool forceRefreshPeerList = false;
static volatile bool forceNextTick = false;
static volatile bool forceSwitchEpoch = false;
static volatile char criticalSituation = 0;
static volatile bool systemMustBeSaved = false, spectrumMustBeSaved = false, universeMustBeSaved = false, computerMustBeSaved = false;
static volatile bool btcPriceSeriesMustBeSaved = false;

static int misalignedState = 0;

static volatile unsigned char epochTransitionState = 0;
static volatile unsigned char epochTransitionCleanMemoryFlag = 1;
static volatile long epochTransitionWaitingRequestProcessors = 0;

// data closely related to system
static int solutionPublicationTicks[MAX_NUMBER_OF_SOLUTIONS]; // scheduled tick to broadcast solution, -1 means already broadcasted, -2 means obsolete solution
#define SOLUTION_RECORDED_FLAG -1
#define SOLUTION_OBSOLETE_FLAG -2

static unsigned long long faultyComputorFlags[(NUMBER_OF_COMPUTORS + 63) / 64];
static unsigned int gTickNumberOfComputors = 0, gTickTotalNumberOfComputors = 0, gFutureTickTotalNumberOfComputors = 0;
static unsigned int nextTickTransactionsSemaphore = 0, numberOfNextTickTransactions = 0, numberOfKnownNextTickTransactions = 0;
static unsigned short numberOfOwnComputorIndices;
static unsigned short ownComputorIndices[computorSeedsCount];
static unsigned short ownComputorIndicesMapping[computorSeedsCount];

static VoteCounter voteCounter;
static ExecutionFeeReportCollector executionFeeReportCollector;
static TickData nextTickData;
static PendingTxsPool pendingTxsPool;

static m256i uniqueNextTickTransactionDigests[NUMBER_OF_COMPUTORS];
static unsigned int uniqueNextTickTransactionDigestCounters[NUMBER_OF_COMPUTORS];

static unsigned int resourceTestingDigest = 0;

static unsigned int numberOfTransactions = 0;

static unsigned long long mainLoopNumerator = 0, mainLoopDenominator = 0;
static volatile unsigned char contractProcessorState = 0;
static unsigned int contractProcessorPhase;
static const Transaction* contractProcessorTransaction = 0; // does not have signature in some cases, see notifyContractOfIncomingTransfer()
static int contractProcessorTransactionMoneyflew = 0;
static unsigned char contractProcessorPostIncomingTransferType = 0;
static const UserProcedureRegistry::UserProcedureData* contractProcessorUserProcedureNotificationProc = 0;
static const void* contractProcessorUserProcedureNotificationInput = 0;
static EFI_EVENT contractProcessorEvent;
static m256i contractStateDigests[MAX_NUMBER_OF_CONTRACTS * 2 - 1];
const unsigned long long contractStateDigestsSizeInBytes = sizeof(contractStateDigests);

// targetNextTickDataDigestIsKnown == true signals that we need to fetch TickData (update the version in this node)
// targetNextTickDataDigestIsKnown == false means there is no consensus on next tick data yet
static bool targetNextTickDataDigestIsKnown = false;
static m256i targetNextTickDataDigest;
static m256i lastExpectedTickTransactionDigest;
static KangarooTwelveStream txBodyDigestStream;
// rdtsc (timestamp) of ticks
static unsigned long long tickTicks[11];

static unsigned int numberOfProcessors = 0;
static Processor processors[MAX_NUMBER_OF_PROCESSORS];

// Variables for tracking the detail of processors(CPU core) and function, this is useful for resource management and debugging
static unsigned long long tickProcessorIDs[MAX_NUMBER_OF_PROCESSORS]; // a list of proc id that run function tickProcessor
static unsigned long long requestProcessorIDs[MAX_NUMBER_OF_PROCESSORS]; // a list of proc id that run function requestProcessor
static unsigned long long contractProcessorIDs[MAX_NUMBER_OF_PROCESSORS]; // a list of proc id that run function contractProcessor

static unsigned long long solutionProcessorIDs[MAX_NUMBER_OF_PROCESSORS]; // a list of proc id that will process solution
static bool solutionProcessorFlags[MAX_NUMBER_OF_PROCESSORS]; // flag array to indicate that whether a procId should help processing solutions or not
static bool preprocessSolutionFlags[MAX_NUMBER_OF_PROCESSORS]; // subset of solution processors for pre-computing scores at broadcast time
static_assert(
    NUMBER_OF_PREPROCESS_SOLUTION_PROCESSORS <= NUMBER_OF_SOLUTION_PROCESSORS / 2,
    "NUMBER_OF_PREPROCESS_SOLUTION_PROCESSORS must not exceed half of NUMBER_OF_SOLUTION_PROCESSORS");

static int nTickProcessorIDs = 0;
static int nRequestProcessorIDs = 0;
static int nContractProcessorIDs = 0;
static int nSolutionProcessorIDs = 0;

static ScoreFunction<
    NUMBER_OF_SOLUTION_PROCESSORS
> * score = nullptr;
// K12 of the epoch's first frame of task targets.
static m256i gBpp9000TaskDataHash;
// Scratch of setBpp9000TaskDataHash().
static unsigned char gBpp9000FirstFrameTargets[BPP9000_WINDOW_WIDTH];

// The payload is the { publicKey, miningSeed, nonce }
static_assert(3 * sizeof(m256i) <= ScoreFunction<NUMBER_OF_SOLUTION_PROCESSORS>::TASK_PAYLOAD_MAX,
    "A legacy solution must fit the task queue payload");

static void scoreLegacySolutionTask(unsigned long long processorNumber, void* payload)
{
    const m256i* data = (const m256i*)payload;
    (*score)(processorNumber, data[0], data[1], data[2]);
}

static volatile char solutionsLock = 0;
static unsigned long long* minerSolutionFlags = NULL;
static unsigned long long* gAntSolutionFlags = NULL;
static volatile m256i minerPublicKeys[MAX_NUMBER_OF_MINERS + 1];
static volatile unsigned int minerScores[MAX_NUMBER_OF_MINERS + 1];
// PredictionPhase::seatKey() of each miner, PREDICTION_NO_RANKING_KEY while it does not compete for a seat
static volatile unsigned int minerPredictionKeys[MAX_NUMBER_OF_MINERS + 1];
// PredictionPhase::entryOrder() of each miner, the ranking tie-breaker. NO_ENTRY_ORDER for a candidate without an entry
// in the prediction queue, 0 for a computor without one, so it keeps its seat against every candidate that does not compete.
static volatile unsigned long long minerEntryOrders[MAX_NUMBER_OF_MINERS + 1];
static volatile unsigned int numberOfMiners = NUMBER_OF_COMPUTORS;
static m256i competitorPublicKeys[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
static unsigned int competitorScores[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
static unsigned int competitorPredictionKeys[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
static unsigned long long competitorEntryOrders[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
static bool competitorComputorStatuses[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
// The 225 worst current computors, copied out of the competitor list for its merge
static m256i worstComputorPublicKeys[NUMBER_OF_COMPUTORS - QUORUM];
static unsigned int worstComputorScores[NUMBER_OF_COMPUTORS - QUORUM];
static unsigned int worstComputorPredictionKeys[NUMBER_OF_COMPUTORS - QUORUM];
static unsigned long long worstComputorEntryOrders[NUMBER_OF_COMPUTORS - QUORUM];
static constexpr unsigned int NO_MINER_SCORE = 0xFFFFFFFFU;
static constexpr unsigned long long NO_ENTRY_ORDER = 0xFFFFFFFFFFFFFFFFULL;
static unsigned int minimumComputorScore = NO_MINER_SCORE;
static unsigned int minimumCandidateScore = NO_MINER_SCORE;
static int solutionThreshold[MAX_NUMBER_EPOCH][score_engine::AlgoType::MaxAlgoCount];
static unsigned long long solutionTotalExecutionTicks = 0;
static unsigned long long K12MeasurementsCount = 0;
static unsigned long long K12MeasurementsSum = 0;
static volatile char minerScoreArrayLock = 0;
// Per-processor response buffers of the ranking special commands
static SpecialCommandGetMiningScoreRanking<MAX_NUMBER_OF_MINERS> gMiningScoreRankingResponseBuffer[MAX_NUMBER_OF_PROCESSORS];
static SpecialCommandGetPredictionRanking<MAX_NUMBER_OF_MINERS> gPredictionRankingResponseBuffer[MAX_NUMBER_OF_PROCESSORS];
// SPECIAL_COMMAND_GET_MINING_SCORE_WITH_PREDICTION_RANKING: the response, a copy of the prediction entries and an
// index of the copy by public key.
static constexpr unsigned int PREDICTION_RANKING_INDEX_SIZE = 2 * MAX_NUMBER_OF_MINERS;
static constexpr unsigned short PREDICTION_RANKING_INDEX_EMPTY = 0xFFFF;
static_assert((PREDICTION_RANKING_INDEX_SIZE & (PREDICTION_RANKING_INDEX_SIZE - 1)) == 0, "the index size must be a power of 2");
static_assert(MAX_NUMBER_OF_MINERS < PREDICTION_RANKING_INDEX_EMPTY, "an entry position must lie below the empty mark");
struct MiningScoreWithPredictionRankingBuffers
{
    SpecialCommandGetMiningScoreWithPredictionRanking<MAX_NUMBER_OF_MINERS> response;
    SpecialCommandGetPredictionRanking<MAX_NUMBER_OF_MINERS>::Entry predictionEntries[MAX_NUMBER_OF_MINERS];
    unsigned short predictionIndex[PREDICTION_RANKING_INDEX_SIZE];
};
static MiningScoreWithPredictionRankingBuffers gMiningScoreWithPredictionRankingBuffers[MAX_NUMBER_OF_PROCESSORS];
static constexpr unsigned int gScoreMultiplier[score_engine::AlgoType::MaxAlgoCount] =
{
    NEURAXON_SOLUTION_MULTIPLER,   // Neuraxon (reserved)
    BPP9000_SOLUTION_MULTIPLER     // Bpp9000
};
// Bpp9000's score is a raw error count consumed directly by the minimum-is-best ranking; scaling it
// serves no purpose and a large multiplier would overflow the ranking score. Pin it to 1.
static_assert(BPP9000_SOLUTION_MULTIPLER == 1, "Bpp9000 error score is ranked by minimum; its multiplier must be 1");

// Active solution threshold for an algorithm
static int getSolutionThreshold(score_engine::AlgoType selectedAlgo)
{
    if (selectedAlgo >= score_engine::AlgoType::MaxAlgoCount)
    {
        return 0;
    }
    return (system.epoch < MAX_NUMBER_EPOCH)
        ? solutionThreshold[system.epoch][selectedAlgo]
        : score_engine::DEFAUL_SOLUTION_THRESHOLD[selectedAlgo];
}
static bool setBpp9000TaskDataHash();
static void foldAppendedBtcPricePoint();
static void foldBtcPriceSeriesIntoMiningDigest();

static AntColonyBpp9000T gAntColony;
static AntPendingSolutions gAntPendingSolutions;
// Of the tick being processed: which solution transactions are superseded by a later one of the same sender.
static AntTickSolutions<NUMBER_OF_TRANSACTIONS_PER_TICK> gAntTickSolutions;
static AntColonyBpp9000T::Ann gAntParentAnnScratch[MAX_NUMBER_OF_PROCESSORS];
static AntColonyBpp9000T::Ann gAntChildAnnScratch[MAX_NUMBER_OF_PROCESSORS];
// Task targets of the solution a processor is scoring, one byte per hour.
static unsigned char gAntTaskTargets[MAX_NUMBER_OF_PROCESSORS][BPP9000_SEQUENCE_LENGTH];

static PredictionPhase gPredictionPhase;
// The tick processor holds it while it changes the entries, a request or an operator command while it reads them.
static volatile char gPredictionPhaseLock = 0;
// Tick processor only: answers of the solution being committed.
static unsigned char gPredictionAnswers[PREDICTION_MAX_HOURS];

// Fills this processor's buffer with the targets of a solution anchored at anchorTick.
// Returns the count, 0 without a price series.
static unsigned int antTaskTargetsAt(unsigned long long processorNumber, unsigned int anchorTick)
{
    unsigned int shiftLimit = 0;
    unsigned int baseHour = 0;
    return gBtcPriceFeed.taskDataAt(anchorTick, gAntTaskTargets[processorNumber], (unsigned int)BPP9000_SEQUENCE_LENGTH,
        shiftLimit, baseHour);
}

#ifndef NDEBUG
static constexpr unsigned int ANT_DEBUG_PRINTS_PER_EPOCH = 512;
static unsigned int gAntDebugPrintBudget = ANT_DEBUG_PRINTS_PER_EPOCH;
static bool antDebugCanPrint()
{
    if (gAntDebugPrintBudget == 0)
    {
        return false;
    }
    gAntDebugPrintBudget--;
    if (gAntDebugPrintBudget == 0)
    {
        logToConsole(L"[ant-colony] debug print budget exhausted, silent until next epoch");
    }
    return true;
}
#endif

static void antDebugLine(const CHAR16* text)
{
#ifndef NDEBUG
    if (antDebugCanPrint())
    {
        logToConsole(text);
    }
#endif
}

static void antDebugPoolDrop(const CHAR16* reason, const AntSolutionBroadcastPayload& payload)
{
#ifndef NDEBUG
    if (!antDebugCanPrint())
    {
        return;
    }
    CHAR16 msg[256];
    setText(msg, L"[ant-colony] pool drop ");
    appendText(msg, reason);
    appendText(msg, L": parent=");
    appendNumber(msg, payload.parentTick, FALSE);
    appendText(msg, L"/");
    appendNumber(msg, payload.parentSolutionIndexInTick, FALSE);
    appendText(msg, L" anchor=");
    appendNumber(msg, payload.anchorTick, FALSE);
    appendText(msg, L" nonce0=");
    appendNumber(msg, payload.nonce.m256i_u64[0], FALSE);
    logToConsole(msg);
#endif
}

static void antDebugPending(const CHAR16* outcome, const AntPendingSolution& entry, unsigned int targetTick)
{
#ifndef NDEBUG
    if (!antDebugCanPrint())
    {
        return;
    }
    CHAR16 msg[256];
    setText(msg, L"[ant-colony] ");
    appendText(msg, outcome);
    appendText(msg, L": parent=");
    appendNumber(msg, entry.parentRef.tick, FALSE);
    appendText(msg, L"/");
    appendNumber(msg, entry.parentRef.solutionIndexInTick, FALSE);
    appendText(msg, L" anchor=");
    appendNumber(msg, entry.anchorTick, FALSE);
    appendText(msg, L" shift=");
    appendNumber(msg, entry.rating.shift, FALSE);
    appendText(msg, L" score=");
    appendNumber(msg, entry.rating.error, FALSE);
    appendText(msg, L" target=");
    appendNumber(msg, targetTick, FALSE);
    logToConsole(msg);
#endif
}

static void antDebugAccepted(const AntColonyMiningSolutionTransaction* transaction, unsigned int score,
    unsigned int depth, unsigned int transactionIndex, ValidityResult result)
{
#ifndef NDEBUG
    if (result != ValidityResult::Valid && result != ValidityResult::ValidNotStored)
    {
        return;
    }
    if (!antDebugCanPrint())
    {
        return;
    }
    CHAR16 msg[256];
    setText(msg, L"[ant-colony] accepted: tick=");
    appendNumber(msg, system.tick, FALSE);
    appendText(msg, L" idx=");
    appendNumber(msg, transactionIndex, FALSE);
    appendText(msg, L" score=");
    appendNumber(msg, score, FALSE);
    appendText(msg, L" depth=");
    appendNumber(msg, depth, FALSE);
    appendText(msg, L" stored=");
    appendNumber(msg, (result == ValidityResult::Valid) ? 1 : 0, FALSE);
    logToConsole(msg);
#endif
}

// Pre-scored ant solutions for the current tick, indexed by TRANSACTION index. Each transaction is
// enqueued at most once, so no two workers ever write the same slot and no lock is needed
static bool gAntScoredReady[NUMBER_OF_TRANSACTIONS_PER_TICK];
static score_engine::Rating gAntScoredRating[NUMBER_OF_TRANSACTIONS_PER_TICK];
static AntColonyBpp9000T::Ann gAntScoredAnn[NUMBER_OF_TRANSACTIONS_PER_TICK];

// Enqueued per ant solution transaction. 80 bytes, inside ScoreFunction::TASK_PAYLOAD_MAX.
struct AntScoreTaskPayload
{
    m256i pubkey;
    m256i nonce;
    SolutionRef parentRef;
    unsigned int anchorTick;
    unsigned int txIdx;
};
static_assert(sizeof(AntScoreTaskPayload) <= 128, "ant score payload must fit TASK_PAYLOAD_MAX");

// The cache is keyed by what the score is a function of, not by where the inputs were found. A
// parent named by position and an anchor named by tick number both depend on this node already
// holding the same tree, which is exactly what a node replaying after a restart is still building.
static AntColonyBpp9000T::ReplayKey makeAntReplayKey(const m256i& pubkey, const m256i& nonce,
    const AntColonyBpp9000T::Ann* parentAnn, unsigned int parentShift, const m256i& anchorDigest)
{
    AntColonyBpp9000T::ReplayKey key;
    key.pubkey = pubkey;
    key.nonce = nonce;
    key.parentAnnHash = m256i::zero();   // a child of the root has no parent network to name
    if (parentAnn != nullptr)
    {
        m256i annDigest;
        KangarooTwelve(parentAnn, sizeof(*parentAnn), &annDigest, sizeof(annDigest));
        unsigned char preimage[sizeof(annDigest) + sizeof(parentShift)];
        copyMem(preimage, &annDigest, sizeof(annDigest));
        copyMem(preimage + sizeof(annDigest), &parentShift, sizeof(parentShift));
        KangarooTwelve(preimage, sizeof(preimage), &key.parentAnnHash, sizeof(key.parentAnnHash));
    }
    key.anchorDigest = anchorDigest;
    return key;
}

// Score one ant solution ahead of the transaction loop, on whichever processor drains the queue.
static void scoreAntSolutionTask(unsigned long long processorNumber, void* payload)
{
    const AntScoreTaskPayload* task = (const AntScoreTaskPayload*)payload;

    const AntSolutionRecord* parentRec = nullptr;
    if (gAntColony.tryGetParent(task->parentRef, &parentRec) != ValidityResult::Valid)
    {
        return;
    }

    m256i anchorDigest;
    if (!gAntColony.getAnchorDigest(task->anchorTick, anchorDigest))
    {
        return;
    }

    const AntColonyBpp9000T::Ann* parentAnn = nullptr;
    if (parentRec != nullptr)
    {
        if (!gAntColony.annOfNonRoot(*parentRec, gAntParentAnnScratch[processorNumber]))
        {
            return;
        }
        parentAnn = &gAntParentAnnScratch[processorNumber];
    }

    const AntColonyBpp9000T::ReplayKey replayKey =
        makeAntReplayKey(task->pubkey, task->nonce, parentAnn,
            (parentRec != nullptr) ? parentRec->shift : 0u, anchorDigest);

    // Check in the cache first if this sol was computed
    // A root parent sits at frame 0.
    const unsigned int parentShift = (parentRec != nullptr) ? parentRec->shift : 0u;
    if (!gAntColony.tryGetReplayScore(replayKey, gAntScoredRating[task->txIdx], gAntScoredAnn[task->txIdx]))
    {
        // Straight into this transaction's own result slot, so nothing is copied afterwards.
        const unsigned int targetCount = antTaskTargetsAt(processorNumber, task->anchorTick);
        if (targetCount == 0)
        {
            return;
        }
        gAntScoredRating[task->txIdx] = score->computeAntChildScore(
            processorNumber, parentAnn, parentShift, gAntTaskTargets[processorNumber], targetCount, task->pubkey, task->nonce,
            anchorDigest, gAntScoredAnn[task->txIdx]);
        gAntColony.putReplayScore(replayKey, gAntScoredRating[task->txIdx], gAntScoredAnn[task->txIdx]);
    }

    // Last, so the transaction loop never sees a slot whose score or network is half written.
    gAntScoredReady[task->txIdx] = true;
}

// The two independent bits an ant solution occupies in gAntSolutionFlags. Hashed over the same
// triple AntDedupKey uses, so "seen" and "already in the tree" agree on what counts as one solution.
// Bytes are laid out explicitly rather than hashing a struct, so no padding can make the digest
// differ between compilers.
static void computeAntSolutionFlagIndices(const m256i& pubkey, const m256i& nonce,
    const SolutionRef& parentRef, unsigned int* outFlagIndices)
{
    unsigned char preimage[sizeof(m256i) + sizeof(m256i) + sizeof(SolutionRef)];
    copyMem(preimage, &pubkey, sizeof(pubkey));
    copyMem(preimage + sizeof(pubkey), &nonce, sizeof(nonce));
    copyMem(preimage + sizeof(pubkey) + sizeof(nonce), &parentRef, sizeof(parentRef));
    KangarooTwelve(preimage, sizeof(preimage), outFlagIndices, 2 * sizeof(unsigned int));
}

// Seen means BOTH bits are set, matching the legacy filter: one bit alone is a collision with some
// other solution, and requiring two drops the false-positive rate from ~N/2^32 to ~N^2/2^64.
static bool isAntSolutionSeen(const unsigned int* flagIndices)
{
    return (gAntSolutionFlags[flagIndices[0] >> 6] & (1ULL << (flagIndices[0] & 63)))
        && (gAntSolutionFlags[flagIndices[1] >> 6] & (1ULL << (flagIndices[1] & 63)));
}

static void markAntSolutionSeen(const unsigned int* flagIndices)
{
    gAntSolutionFlags[flagIndices[0] >> 6] |= (1ULL << (flagIndices[0] & 63));
    gAntSolutionFlags[flagIndices[1] >> 6] |= (1ULL << (flagIndices[1] & 63));
}

// The anchor digest a solution's mutation walk seeds from, K12(tick || transactionDigest)
static void computeAntAnchorDigest(unsigned int tick, const m256i& transactionDigest, m256i& out)
{
    unsigned char preimage[sizeof(unsigned int) + sizeof(m256i)];
    copyMem(preimage, &tick, sizeof(tick));
    copyMem(preimage + sizeof(tick), &transactionDigest, sizeof(transactionDigest));
    KangarooTwelve(preimage, sizeof(preimage), &out, sizeof(out));
}

// A pool miner's solution, arriving over BroadcastMessage
static void queueAntSolution(unsigned long long processorNumber, const m256i& computorPublicKey,
    const AntSolutionBroadcastPayload& payload)
{
    gAntPendingSolutions.noteReceived();

    // A non-canonical nonce is rejected by the scorer without producing a score, so the transaction
    // would forfeit the deposit with nothing to show. The computor pays that, not the miner.
    if (!score_engine::ScoreEngineT::isCanonicalAntNonce(payload.nonce.m256i_u8))
    {
        antDebugPoolDrop(L"nonCanonical", payload);
        gAntPendingSolutions.noteDroppedNonCanonical();
        return;
    }

    // The same bits the commit path checks before RejectReplay, so a hit here is a solution this
    // node has already processed on-chain - publishing it again would forfeit the deposit. The
    // filter is restored from the snapshot, so unlike this buffer the check survives a restart.
    const SolutionRef parentRef = { payload.parentTick, payload.parentSolutionIndexInTick };
    unsigned int seenFlagIndices[2];
    computeAntSolutionFlagIndices(computorPublicKey, payload.nonce, parentRef, seenFlagIndices);
    if (isAntSolutionSeen(seenFlagIndices))
    {
        gAntPendingSolutions.noteDroppedDuplicate();
        return;
    }

    // An anchor in the future is malformed, and one the ring no longer holds cannot be scored.
    m256i anchorDigest;
    if (payload.anchorTick > system.tick
        || system.tick - payload.anchorTick > ANT_PUBLISH_WINDOW_TICKS
        || !gAntColony.getAnchorDigest(payload.anchorTick, anchorDigest))
    {
        antDebugPoolDrop(L"badAnchor", payload);
        gAntPendingSolutions.noteDroppedBadAnchor();
        return;
    }

    const AntSolutionRecord* parentRec = nullptr;
    if (gAntColony.tryGetParent(parentRef, &parentRec) != ValidityResult::Valid)
    {
        antDebugPoolDrop(L"parentUnknown", payload);
        gAntPendingSolutions.noteDroppedParentUnknown();
        return;
    }

    const score_engine::ScoreBpp9000T::ANN* parentAnn = nullptr;
    if (parentRec != nullptr)
    {
        if (!gAntColony.annOfNonRoot(*parentRec, gAntParentAnnScratch[processorNumber]))
        {
            antDebugPoolDrop(L"parentUnknown", payload);
        gAntPendingSolutions.noteDroppedParentUnknown();
            return;
        }
        parentAnn = &gAntParentAnnScratch[processorNumber];
    }

    // Building the key is far cheaper than a miss, so the cache is consulted first.
    const AntColonyBpp9000T::ReplayKey replayKey =
        makeAntReplayKey(computorPublicKey, payload.nonce, parentAnn,
            (parentRec != nullptr) ? parentRec->shift : 0u, anchorDigest);
    score_engine::Rating childRating = score_engine::Rating::worst();
    // A root parent sits at frame 0.
    const unsigned int parentShift = (parentRec != nullptr) ? parentRec->shift : 0u;
    if (!gAntColony.tryGetReplayScore(replayKey, childRating, gAntChildAnnScratch[processorNumber]))
    {
        const unsigned int targetCount = antTaskTargetsAt(processorNumber, payload.anchorTick);
        if (targetCount != 0)
        {
            childRating = score->computeAntChildScore(processorNumber, parentAnn, parentShift,
                gAntTaskTargets[processorNumber], targetCount, computorPublicKey,
                payload.nonce, anchorDigest, gAntChildAnnScratch[processorNumber]);
            // Cached whatever the outcome: a timed-out network scores invalid, and the walk is
            // deterministic, so the cached rejection stays right - without the entry the same doomed
            // solution costs a full walk again on every path that sees it.
            gAntColony.putReplayScore(replayKey, childRating, gAntChildAnnScratch[processorNumber]);
        }
    }
    if (!childRating.isValid())
    {
        antDebugPoolDrop(L"unscorable", payload);
        gAntPendingSolutions.noteDroppedUnscorable();
        return;
    }

    // The sender's own number, checked where it can still prevent work rather than merely be counted.
    if (payload.claimedScore != childRating.error)
    {
        antDebugPoolDrop(L"claimMismatch", payload);
        gAntPendingSolutions.noteClaimMismatch();
        return;
    }

    // The child count only grows, so passing now is not a promise it will pass at publication - the
    // publisher re-checks. Failing now is final enough to refuse the slot.
    const unsigned int childCount = gAntColony.childCountForQuery(parentRef, computorPublicKey);
    const ChildCandidate candidate{ computorPublicKey, childRating, payload.anchorTick, system.tick };
    if (AntColonyBpp9000T::validateChild(candidate, parentRec, childCount,
        gAntColony.errorThreshold()) != ValidityResult::Valid)
    {
        antDebugPoolDrop(L"unacceptable", payload);
        gAntPendingSolutions.noteDroppedUnacceptable();
        return;
    }

    gAntPendingSolutions.add(computorPublicKey, parentRef, payload.anchorTick, childRating,
        payload.nonce, payload.stake);
}

// Reseed the colony for a new epoch. The root seed is score->currentRandomSeed, the epoch-start
// spectrum digest
static void antColonyBeginEpoch()
{
#ifndef NDEBUG
    gAntDebugPrintBudget = ANT_DEBUG_PRINTS_PER_EPOCH;
#endif
    gAntPendingSolutions.reset();
    gAntColony.beginEpoch(score->currentRandomSeed, system.initialTick);
    gAntColony.setErrorThreshold((unsigned int)getSolutionThreshold(score_engine::AlgoType::Bpp9000));

    // Every identity's root derives from this one value, so a node that seeded differently builds a
    // different forest and diverges. Logged as an identity so operators can compare it across nodes
    // by eye at epoch start, which is cheaper than finding out from a digest split later.
#ifndef NDEBUG
    CHAR16 digestChars[60 + 1];
    getIdentity(gAntColony.rootSeed().m256i_u8, digestChars, true);
    CHAR16 msg[128];
    setText(msg, L"[ant-colony] Root seed = ");
    appendText(msg, digestChars);
    addDebugMessage(msg);
#endif
}

// DOGE merged-mining shares
static volatile char gDogeMiningSharesCountLock = 0;
static unsigned int gDogeMiningSharesCount[NUMBER_OF_COMPUTORS] = { 0 };
static CustomMiningSharesCounter gDogeMiningSharesCounter;

static CustomQubicMiningStorage customQubicMiningStorage;

// variables and declare for persisting state
static volatile int requestPersistingNodeState = 0;
static volatile int persistingNodeStateTickProcWaiting = 0;
static m256i initialRandomSeedFromPersistingState;
static bool loadMiningSeedFromFile = false;
static bool loadAllNodeStateFromFile = false;
#if TICK_STORAGE_AUTOSAVE_MODE
static unsigned int nextPersistingNodeStateTick = 0;
struct
{
    Tick etalonTick;
    m256i minerPublicKeys[MAX_NUMBER_OF_MINERS + 1];
    unsigned int minerScores[MAX_NUMBER_OF_MINERS + 1];
    unsigned long long minerEntryOrders[MAX_NUMBER_OF_MINERS + 1];
    m256i competitorPublicKeys[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
    unsigned int competitorScores[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
    unsigned long long competitorEntryOrders[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
    bool competitorComputorStatuses[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
    m256i currentRandomSeed;    
    int solutionPublicationTicks[MAX_NUMBER_OF_SOLUTIONS];
    unsigned long long faultyComputorFlags[(NUMBER_OF_COMPUTORS + 63) / 64];
    unsigned char voteCounterData[VoteCounter::VoteCounterDataSize];
    BroadcastComputors broadcastedComputors;
    unsigned int resourceTestingDigest;
    unsigned int numberOfMiners;
    unsigned int numberOfTransactions;
    unsigned char dogeMiningSharesCounterData[CustomMiningSharesCounter::_customMiningSolutionCounterDataSize];
    PredictionPhase predictionPhase;
    unsigned int minerPredictionKeys[MAX_NUMBER_OF_MINERS + 1];
    unsigned int competitorPredictionKeys[(NUMBER_OF_COMPUTORS - QUORUM) * 2];
} nodeStateBuffer;
#endif
static bool saveContractStateFiles(CHAR16* directory = NULL);
static bool saveContractExecFeeFiles(CHAR16* directory = NULL, bool saveAccumulatedTime = false);
static bool saveSystem(CHAR16* directory = NULL);
static bool loadContractStateFiles(CHAR16* directory = NULL, bool forceLoadFromFile = false);
static bool loadContractExecFeeFiles(CHAR16* directory = NULL, bool loadAccumulatedTime = false);

#if ENABLED_LOGGING
#define PAUSE_BEFORE_CLEAR_MEMORY 1 // Requiring operators to press F10 to clear memory (before switching epoch)
#else
#define PAUSE_BEFORE_CLEAR_MEMORY 0
#endif

BroadcastFutureTickData broadcastedFutureTickData;

static struct
{
    Transaction transaction;
    unsigned char data[VOTE_COUNTER_DATA_SIZE_IN_BYTES];
    m256i dataLock;
    unsigned char signature[SIGNATURE_SIZE];
} voteCounterPayload;

static ExecutionFeeReportPayload executionFeeReportPayload;

static struct
{
    RequestResponseHeader header;
} requestedComputors;

static struct
{
    RequestResponseHeader header;
    RequestQuorumTick requestQuorumTick;
} requestedQuorumTick;

static struct
{
    RequestResponseHeader header;
    RequestTickData requestTickData;
} requestedTickData;

static struct
{
    RequestResponseHeader header;
    RequestTickTransactions requestedTickTransactions;
} requestedTickTransactions;
// Guards concurrent access to requestedTickTransactions between the tickProcessor thread
// (which updates .tick and .transactionFlags in prepareNextTickTransactions() and tickProcessor())
// and the main thread (which reads them and dispatches the request via pushToAny/pushToAnyFullNode).
static volatile char requestedTickTransactionsLock = 0;

static struct {
    unsigned char day;
    unsigned char hour;
    unsigned char minute;
    unsigned char second;
} threadTimeCheckin[MAX_NUMBER_OF_PROCESSORS];

static struct {
    unsigned int tick;
    unsigned long long clock;
    unsigned long long lastTryClock; // last time it rolling the dice
} emptyTickResolver;

static struct {
    static constexpr unsigned long long MAX_WAITING_TIME = 60000; // time to trigger resending tick votes
    unsigned int lastTick;
    unsigned int lastTickMode; // 0 AUX - 1 MAIN
    unsigned long long lastCheck;
} autoResendTickVotes;

// Handled by the tick processor. Auto-resend (60 s) only re-sends stored votes; a manual reissue
// (F9, SPECIAL_COMMAND_REISSUE_VOTE) also creates the first vote if none was sent for this tick.
static volatile int resendTickVotesRequested = 0;
static volatile int manualTickVotesReissueRequested = 0;

static void logToConsole(const CHAR16* message)
{
    if (consoleLoggingLevel == 0)
    {
        return;
    }

    timestampedMessage[0] = (utcTime.Year % 100) / 10 + L'0';
    timestampedMessage[1] = utcTime.Year % 10 + L'0';
    timestampedMessage[2] = utcTime.Month / 10 + L'0';
    timestampedMessage[3] = utcTime.Month % 10 + L'0';
    timestampedMessage[4] = utcTime.Day / 10 + L'0';
    timestampedMessage[5] = utcTime.Day % 10 + L'0';
    timestampedMessage[6] = utcTime.Hour / 10 + L'0';
    timestampedMessage[7] = utcTime.Hour % 10 + L'0';
    timestampedMessage[8] = utcTime.Minute / 10 + L'0';
    timestampedMessage[9] = utcTime.Minute % 10 + L'0';
    timestampedMessage[10] = utcTime.Second / 10 + L'0';
    timestampedMessage[11] = utcTime.Second % 10 + L'0';
    timestampedMessage[12] = ' ';
    timestampedMessage[13] = 0;

    appendNumber(timestampedMessage, gTickNumberOfComputors / 100, FALSE);
    appendNumber(timestampedMessage, (gTickNumberOfComputors % 100) / 10, FALSE);
    appendNumber(timestampedMessage, gTickNumberOfComputors % 10, FALSE);
    appendText(timestampedMessage, L":");
    appendNumber(timestampedMessage, (gTickTotalNumberOfComputors - gTickNumberOfComputors) / 100, FALSE);
    appendNumber(timestampedMessage, ((gTickTotalNumberOfComputors - gTickNumberOfComputors) % 100) / 10, FALSE);
    appendNumber(timestampedMessage, (gTickTotalNumberOfComputors - gTickNumberOfComputors) % 10, FALSE);
    appendText(timestampedMessage, L"(");
    appendNumber(timestampedMessage, gFutureTickTotalNumberOfComputors / 100, FALSE);
    appendNumber(timestampedMessage, (gFutureTickTotalNumberOfComputors % 100) / 10, FALSE);
    appendNumber(timestampedMessage, gFutureTickTotalNumberOfComputors % 10, FALSE);
    appendText(timestampedMessage, L").");
    appendNumber(timestampedMessage, system.tick, FALSE);
    appendText(timestampedMessage, L".");
    appendNumber(timestampedMessage, system.epoch, FALSE);
    appendText(timestampedMessage, L" ");

    appendText(timestampedMessage, message);
    appendText(timestampedMessage, L"\r\n");

#ifdef NDEBUG
    outputStringToConsole(timestampedMessage);
#else
    bool logAsDebugMessage = epochTransitionState
                                || system.tick - system.initialTick < 3
                                || system.tick % 10 == 0
                                || misalignedState == 2
                                || forceLogToConsoleAsAddDebugMessage
        ;
    if (logAsDebugMessage)
        addDebugMessage(timestampedMessage);
    else
        outputStringToConsole(timestampedMessage);
#endif
}


static inline bool isMainMode()
{
    return (mainAuxStatus & 1) == 1;
}

// NOTE: this function doesn't work well on a few CPUs, some bits will be flipped after calling this. It's probably microcode bug.
static void enableAVX()
{
    __writecr4(__readcr4() | 0x40000);
    _xsetbv(_XCR_XFEATURE_ENABLED_MASK, _xgetbv(_XCR_XFEATURE_ENABLED_MASK) | (7
#ifdef __AVX512F__
        | 224
#endif
        ));
}

// Should only be called from tick processor to avoid concurrent state changes, which can cause race conditions as detailed in FIXME below.
static void getComputerDigest(m256i& digest)
{
    PROFILE_SCOPE();

    unsigned int digestIndex;
    for (digestIndex = 0; digestIndex < MAX_NUMBER_OF_CONTRACTS; digestIndex++)
    {
        if (contractStateChangeFlags[digestIndex >> 6] & (1ULL << (digestIndex & 63)))
        {
            const unsigned long long size = digestIndex < contractCount ? contractDescriptions[digestIndex].stateSize : 0;
            if (!size)
            {
                contractStateDigests[digestIndex] = m256i::zero();
            }
            else
            {
                // FIXME: We may have a race condition here if a digest is computed here by thread A, the state is changed
                // + contractStateChangeFlags set afterwards by thread B and contractStateChangeFlags cleared below below
                // by thread A. We then have a changed state but a cleared contractStateChangeFlags flag leading to wrong
                // digest.
                // This is currently avoided by calling getComputerDigest() from tick processor only (and in non-concurrent init)
                contractStateLock[digestIndex].acquireRead();

                const unsigned long long startTime = __rdtsc();
#if USE_PARALLEL_K12_LEAVES
                if (size >= PARALLEL_K12_LEAVES_MIN_STATE_SIZE)
                {
                    parallelK12Leaves.digest(contractStates[digestIndex], size, &contractStateDigests[digestIndex]);
                }
                else
#endif
                {
                    KangarooTwelve(contractStates[digestIndex], (unsigned int)size, &contractStateDigests[digestIndex], 32);
                }
                const unsigned long long executionTime = __rdtsc() - startTime;

                contractStateLock[digestIndex].releaseRead();

                // K12 of state is included in contract execution time
                _interlockedadd64(&contractTotalExecutionTime[digestIndex], executionTime);
                // do not charge contract 0 state digest computation,
                // only charge execution time if contract is already constructed/not in IPO
                // TODO: enable this after adding proper tracking of contract state writes
                //if (digestIndex > 0 && system.epoch >= contractDescriptions[digestIndex].constructionEpoch)
                //{
                //    executionTimeAccumulator.addTime(digestIndex, executionTime);
                //}

                // Gather data for comparing different versions of K12
                if (K12MeasurementsCount < 500)
                {
                    K12MeasurementsSum += executionTime;
                    K12MeasurementsCount++;
                }
            }
        }
    }
    unsigned int previousLevelBeginning = 0;
    unsigned int numberOfLeafs = MAX_NUMBER_OF_CONTRACTS;
    while (numberOfLeafs > 1)
    {
        for (unsigned int i = 0; i < numberOfLeafs; i += 2)
        {
            if (contractStateChangeFlags[i >> 6] & (3ULL << (i & 63)))
            {
                KangarooTwelve64To32(&contractStateDigests[previousLevelBeginning + i], &contractStateDigests[digestIndex]);
                contractStateChangeFlags[i >> 6] &= ~(3ULL << (i & 63));
                contractStateChangeFlags[i >> 7] |= (1ULL << ((i >> 1) & 63));
            }
            digestIndex++;
        }
        previousLevelBeginning += numberOfLeafs;
        numberOfLeafs >>= 1;
    }
    contractStateChangeFlags[0] = 0;

    digest = contractStateDigests[(MAX_NUMBER_OF_CONTRACTS * 2 - 1) - 1];
}


static void processExchangePublicPeers(Peer* peer, RequestResponseHeader* header)
{
    if (!peer->exchangedPublicPeers)
    {
        peer->exchangedPublicPeers = TRUE; // A race condition is possible

        // Set isHandshaked if sExchangePublicPeers was received on outgoing connection
        if (peer->address.u32)
        {
            for (unsigned int j = 0; j < numberOfPublicPeers; j++)
            {
                if (peer->address == publicPeers[j].address)
                {
                    publicPeers[j].isHandshaked = true;

                    break;
                }
            }
        }
    }

    if (!header->checkPayloadSize(sizeof(ExchangePublicPeers)))
        return;
    ExchangePublicPeers* request = header->getPayload<ExchangePublicPeers>();
    for (unsigned int j = 0; j < NUMBER_OF_EXCHANGED_PEERS && numberOfPublicPeers < MAX_NUMBER_OF_PUBLIC_PEERS; j++)
    {
        if (!listOfPeersIsStatic)
        {
            addPublicPeer(request->peers[j]);
        }
    }
}

static void processBroadcastMessage(const unsigned long long processorNumber, RequestResponseHeader* header)
{
    BroadcastMessage* request = header->getPayload<BroadcastMessage>();
    if (header->size() <= sizeof(RequestResponseHeader) + sizeof(BroadcastMessage) + MAX_MESSAGE_PAYLOAD_SIZE + SIGNATURE_SIZE
        && header->size() >= sizeof(RequestResponseHeader) + sizeof(BroadcastMessage) + SIGNATURE_SIZE
        && !isZero(request->sourcePublicKey))
    {
        const unsigned int messageSize = header->size() - sizeof(RequestResponseHeader);
        bool ok = true;
        m256i digest;
        KangarooTwelve(request, messageSize - SIGNATURE_SIZE, &digest, sizeof(digest));
        if (verify(request->sourcePublicKey.m256i_u8, digest.m256i_u8, (((const unsigned char*)request) + (messageSize - SIGNATURE_SIZE))))
        {

            // Balance checking
            bool hasEnoughBalance = false;
            const int spectrumIndex = ::spectrumIndex(request->sourcePublicKey);
            if (spectrumIndex >= 0 && energy(spectrumIndex) >= MESSAGE_DISSEMINATION_THRESHOLD)
            {
                hasEnoughBalance = true;
            }

            // Broadcast message if balance is enough or this message has been signed by a computor
            if ((hasEnoughBalance || computorIndex(request->sourcePublicKey) >=0 || request->sourcePublicKey == dispatcherPublicKey) && header->isDejavuZero())
            {
                enqueueResponse(NULL, header);
            }

            if (!isZero(request->destinationPublicKey))
            {
                for (unsigned int i = 0; i < computorSeedsCount; i++)
                {
                    if (request->destinationPublicKey == computorPublicKeys[i])
                    {
                        const unsigned int messagePayloadSize = messageSize - sizeof(BroadcastMessage) - SIGNATURE_SIZE;
                        if (messagePayloadSize)
                        {
                            unsigned char sharedKeyAndGammingNonce[64];
                            // sourcePublicKey != computorPublicKeys
                            if (request->sourcePublicKey != computorPublicKeys[i])
                            {
                                // Signing pubkey is not in the computor list. Only process if it has enough QUS
                                if (!hasEnoughBalance)
                                {
                                    ok = false;
                                }
                                else
                                {
                                    // it is an un-encrypted message, all zeros for first 32 bytes sharedKey
                                    setMem(sharedKeyAndGammingNonce, 32, 0);
                                }
                            }
                            else
                            {
                                // sourcePublicKey == computorPublicKeys, it is an encrypted message, get sharedKey.
                                if (!getSharedKey(computorPrivateKeys[i].m256i_u8, request->sourcePublicKey.m256i_u8, sharedKeyAndGammingNonce))
                                {
                                    ok = false;
                                }
                            }

                            if (ok)
                            {
                                copyMem(&sharedKeyAndGammingNonce[32], &request->gammingNonce, 32);
                                unsigned char gammingKey[32];
                                KangarooTwelve64To32(sharedKeyAndGammingNonce, gammingKey);
                                setMem(sharedKeyAndGammingNonce, 32, 0); // Zero the shared key in case stack content could be leaked later
                                unsigned char gamma[MAX_MESSAGE_PAYLOAD_SIZE];
                                KangarooTwelve(gammingKey, sizeof(gammingKey), gamma, messagePayloadSize);
                                for (unsigned int j = 0; j < messagePayloadSize; j++)
                                {
                                    ((unsigned char*)request)[sizeof(BroadcastMessage) + j] ^= gamma[j];
                                }

                                switch (gammingKey[0])
                                {
                                case MESSAGE_TYPE_SOLUTION:
                                {
                                    if (messagePayloadSize >= 32 + 32 + 4)
                                    {

                                        const m256i& solution_miningSeed = *(m256i*)((unsigned char*)request + sizeof(BroadcastMessage));
                                        const m256i& solution_nonce = *(m256i*)((unsigned char*)request + sizeof(BroadcastMessage) + 32);
                                        // standalone mining disabled for bpp9000
                                        if (score_engine::getAlgoType(solution_nonce.m256i_u8) == score_engine::AlgoType::Bpp9000)
                                        {
                                            break;
                                        }

                                        const unsigned int solution_claimedScore = *(unsigned int*)((unsigned char*)request + sizeof(BroadcastMessage) + 64);
                                        unsigned int k;
                                        for (k = 0; k < system.numberOfSolutions; k++)
                                        {
                                            if (solution_nonce == system.solutions[k].nonce
                                                && solution_miningSeed == system.solutions[k].miningSeed
                                                && request->destinationPublicKey == system.solutions[k].computorPublicKey)
                                            {
                                                break;
                                            }
                                        }
                                        if (k == system.numberOfSolutions)
                                        {
                                            unsigned int solutionScore = (*score)(processorNumber, request->destinationPublicKey, solution_miningSeed, solution_nonce);
                                            score_engine::AlgoType selectedAlgo = score_engine::getAlgoType(solution_nonce.m256i_u8);
                                            const int threshold = getSolutionThreshold(selectedAlgo);
                                            if (system.numberOfSolutions < MAX_NUMBER_OF_SOLUTIONS
                                                && solution_claimedScore == solutionScore
                                                && score->isValidScore(solutionScore, selectedAlgo)
                                                && score->isGoodScore(solutionScore, threshold, selectedAlgo))
                                            {
                                                ACQUIRE(solutionsLock);

                                                for (k = 0; k < system.numberOfSolutions; k++)
                                                {
                                                    if (solution_nonce == system.solutions[k].nonce
                                                        && solution_miningSeed == system.solutions[k].miningSeed
                                                        && request->destinationPublicKey == system.solutions[k].computorPublicKey)
                                                    {
                                                        break;
                                                    }
                                                }
                                                if (k == system.numberOfSolutions)
                                                {
                                                    system.solutions[system.numberOfSolutions].computorPublicKey = request->destinationPublicKey;
                                                    system.solutions[system.numberOfSolutions].miningSeed = solution_miningSeed;
                                                    system.solutions[system.numberOfSolutions].nonce = solution_nonce;
                                                    system.solutions[system.numberOfSolutions++].score = solutionScore;
                                                }

                                                RELEASE(solutionsLock);
                                            }
                                        }
                                    }
                                }
                                break;

                                case MESSAGE_TYPE_ANT_SOLUTION:
                                {
                                    // Exact sizes, not a minimum: the payload with a stake, or the one without, which
                                    // stakes nothing. Only the identity itself may spend its QU on a stake.
                                    if (messagePayloadSize == sizeof(AntSolutionBroadcastPayload)
                                        || messagePayloadSize == ANT_SOLUTION_PAYLOAD_SIZE_WITHOUT_STAKE)
                                    {
                                        AntSolutionBroadcastPayload payload;
                                        setMem(&payload, sizeof(payload), 0);
                                        copyMem(&payload, (unsigned char*)request + sizeof(BroadcastMessage), messagePayloadSize);
                                        if (request->sourcePublicKey != request->destinationPublicKey || payload.stake < 0)
                                        {
                                            payload.stake = 0;
                                        }
                                        queueAntSolution(processorNumber, request->destinationPublicKey, payload);
                                    }
                                }
                                break;
                                }
                            }
                        }

                        break;
                    }
                }
            }
        }
    }
}

static void processBroadcastComputors(Peer* peer, RequestResponseHeader* header)
{
    // TODO: tighten back to checkPayloadSize once external tools send canonical size.
    if (!header->checkPayloadSizeMinMax(sizeof(BroadcastComputors), sizeof(BroadcastComputors) + 4))
        return;
    BroadcastComputors* request = header->getPayload<BroadcastComputors>();

    // Only accept computor list from current epoch (important in seamless epoch transition if this node is
    // lagging behind the others that already switched epoch).
    if (request->computors.epoch == system.epoch && request->computors.epoch > broadcastedComputors.computors.epoch)
    {
        // Verify that all addresses are non-zeroes. Otherwise, discard it even if ARB broadcasted it.
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
        {
            if (isZero(request->computors.publicKeys[i]))
            {
                return;
            }
        }

        // Verify that list is signed by Arbitrator
        unsigned char digest[32];
        KangarooTwelve(request, sizeof(BroadcastComputors) - SIGNATURE_SIZE, digest, sizeof(digest));
        if (verify((unsigned char*)&arbitratorPublicKey, digest, request->computors.signature))
        {
            if (header->isDejavuZero())
            {
                enqueueResponse(NULL, header);
            }

            // Copy computor list. epoch is the flag the tick processor gates on without a lock, so
            // copy publicKeys + signature first and publish epoch last
            copyMem(broadcastedComputors.computors.publicKeys, request->computors.publicKeys,
                sizeof(broadcastedComputors.computors.publicKeys) + sizeof(broadcastedComputors.computors.signature));
            broadcastedComputors.computors.epoch = request->computors.epoch;

            // Update ownComputorIndices and minerPublicKeys
            if (request->computors.epoch == system.epoch)
            {
                ACQUIRE(minerScoreArrayLock);
                numberOfOwnComputorIndices = 0;
                for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
                {
                    minerPublicKeys[i] = request->computors.publicKeys[i];

                    for (unsigned int j = 0; j < computorSeedsCount; j++)
                    {
                        if (request->computors.publicKeys[i] == computorPublicKeys[j])
                        {
                            ownComputorIndices[numberOfOwnComputorIndices] = i;
                            ownComputorIndicesMapping[numberOfOwnComputorIndices++] = j;

                            break;
                        }
                    }
                }
                RELEASE(minerScoreArrayLock);
            }
        }
    }
}

static bool verifyTickVoteSignature(const unsigned char* publicKey, const unsigned char* messageDigest, const unsigned char* signature, const bool curveVerify = true)
{
    unsigned int score = _byteswap_ulong(((unsigned int*)signature)[0]);
    if (score > TARGET_TICK_VOTE_SIGNATURE) return false;
    if (curveVerify)
    {
        if (!verify(publicKey, messageDigest, signature)) return false;
    }
    return true;
}

static void processBroadcastTick(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(BroadcastTick)))
        return;
    BroadcastTick* request = header->getPayload<BroadcastTick>();
    if (request->tick.computorIndex < NUMBER_OF_COMPUTORS
        && request->tick.epoch == system.epoch
        && request->tick.tick >= system.tick
        && ts.tickInCurrentEpochStorage(request->tick.tick)
        && request->tick.month >= 1 && request->tick.month <= 12
        && request->tick.day >= 1 && request->tick.day <= ((request->tick.month == 1 || request->tick.month == 3 || request->tick.month == 5 || request->tick.month == 7 || request->tick.month == 8 || request->tick.month == 10 || request->tick.month == 12) ? 31 : ((request->tick.month == 4 || request->tick.month == 6 || request->tick.month == 9 || request->tick.month == 11) ? 30 : ((request->tick.year & 3) ? 28 : 29)))
        && request->tick.hour <= 23
        && request->tick.minute <= 59
        && request->tick.second <= 59
        && request->tick.millisecond <= 999)
    {
        unsigned char digest[32];
        request->tick.computorIndex ^= BroadcastTick::type();
        KangarooTwelve(&request->tick, sizeof(Tick) - SIGNATURE_SIZE, digest, sizeof(digest));
        request->tick.computorIndex ^= BroadcastTick::type();
        const bool verifyFourQCurve = true;
        if (verifyTickVoteSignature(broadcastedComputors.computors.publicKeys[request->tick.computorIndex].m256i_u8, digest, request->tick.signature, verifyFourQCurve))
        {
            if (header->isDejavuZero())
            {
                enqueueResponse(NULL, header);
            }

            ts.ticks.acquireLock(request->tick.computorIndex);

            // Find element in tick storage and check if contains data (epoch is set to 0 on init)
            Tick* tsTick = ts.ticks.getByTickInCurrentEpoch(request->tick.tick) + request->tick.computorIndex;
            if (tsTick->epoch == system.epoch)
            {
                // Check if the sent tick matches the tick in tick storage
                if (*((unsigned long long*)&request->tick.millisecond) != *((unsigned long long*)&tsTick->millisecond)
                    || request->tick.prevSpectrumDigest != tsTick->prevSpectrumDigest
                    || request->tick.prevUniverseDigest != tsTick->prevUniverseDigest
                    || request->tick.prevComputerDigest != tsTick->prevComputerDigest
                    || request->tick.saltedSpectrumDigest != tsTick->saltedSpectrumDigest
                    || request->tick.saltedUniverseDigest != tsTick->saltedUniverseDigest
                    || request->tick.saltedComputerDigest != tsTick->saltedComputerDigest
                    || request->tick.transactionDigest != tsTick->transactionDigest
                    || request->tick.saltedTransactionBodyDigest != tsTick->saltedTransactionBodyDigest
                    || request->tick.expectedNextTickTransactionDigest != tsTick->expectedNextTickTransactionDigest)
                {
                    faultyComputorFlags[request->tick.computorIndex >> 6] |= (1ULL << (request->tick.computorIndex & 63));
                }
            }
            else
            {
                // hot fix: only accept "empty" votes for stuck tick 85371950
                bool isOk = true;
                if (request->tick.tick == 85371950)
                {
                    // only accept zero transactionDigest
                    if (!isZero(request->tick.transactionDigest))
                    {
                        isOk = false;
                    }
                }
                if (isOk)
                {
                    // Copy the sent tick to the tick storage
                    copyMem(tsTick, &request->tick, sizeof(Tick));
                    peer->lastActiveTick = max(peer->lastActiveTick, peer->getDejavuTick(header->dejavu()));
                }
            }

            ts.ticks.releaseLock(request->tick.computorIndex);
        }
    }
}

static void processBroadcastFutureTickData(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(BroadcastFutureTickData)))
        return;
    BroadcastFutureTickData* request = header->getPayload<BroadcastFutureTickData>();
    if (request->tickData.epoch == system.epoch
        && request->tickData.tick > system.tick
        && ts.tickInCurrentEpochStorage(request->tickData.tick)
        && request->tickData.tick % NUMBER_OF_COMPUTORS == request->tickData.computorIndex
        && request->tickData.month >= 1 && request->tickData.month <= 12
        && request->tickData.day >= 1 && request->tickData.day <= ((request->tickData.month == 1 || request->tickData.month == 3 || request->tickData.month == 5 || request->tickData.month == 7 || request->tickData.month == 8 || request->tickData.month == 10 || request->tickData.month == 12) ? 31 : ((request->tickData.month == 4 || request->tickData.month == 6 || request->tickData.month == 9 || request->tickData.month == 11) ? 30 : ((request->tickData.year & 3) ? 28 : 29)))
        && request->tickData.hour <= 23
        && request->tickData.minute <= 59
        && request->tickData.second <= 59
        && request->tickData.millisecond <= 999
        && ms(request->tickData.year, request->tickData.month, request->tickData.day, request->tickData.hour, request->tickData.minute, request->tickData.second, request->tickData.millisecond) <= ms(utcTime.Year - 2000, utcTime.Month, utcTime.Day, utcTime.Hour, utcTime.Minute, utcTime.Second, utcTime.Nanosecond / 1000000) + TIME_ACCURACY)
    {
        bool ok = true;
        for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK && ok; i++)
        {
            if (!isZero(request->tickData.transactionDigests[i]))
            {
                // Check if same transactionDigest is present twice
                for (unsigned int j = 0; j < i; j++)
                {
                    if (request->tickData.transactionDigests[i] == request->tickData.transactionDigests[j])
                    {
                        ok = false;

                        break;
                    }
                }
            }
        }
        if (ok)
        {
            unsigned char digest[32];
            request->tickData.computorIndex ^= BroadcastFutureTickData::type();
            KangarooTwelve(&request->tickData, sizeof(TickData) - SIGNATURE_SIZE, digest, sizeof(digest));
            request->tickData.computorIndex ^= BroadcastFutureTickData::type();
            if (verify(broadcastedComputors.computors.publicKeys[request->tickData.computorIndex].m256i_u8, digest, request->tickData.signature))
            {
                if (header->isDejavuZero())
                {
                    enqueueResponse(NULL, header);
                }

#if !defined(NDEBUG) && 1
                unsigned int txCount = 0;
                for (unsigned int transactionIndex = 0; transactionIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; transactionIndex++)
                {
                    if (!isZero(request->tickData.transactionDigests[transactionIndex]))
                    {
                        txCount++;
                    }
                }
                CHAR16 dbgMsg1[200];
                setText(dbgMsg1, L"processBroadcastFutureTickData(), current tick ");
                appendNumber(dbgMsg1, system.tick, FALSE);
                appendText(dbgMsg1, ", tickData.tick ");
                appendNumber(dbgMsg1, request->tickData.tick, FALSE);
                appendText(dbgMsg1, ", tx count ");
                appendNumber(dbgMsg1, txCount, FALSE);
                addDebugMessage(dbgMsg1);
#endif

                ts.tickData.acquireLock();
                TickData& td = ts.tickData.getByTickInCurrentEpoch(request->tickData.tick);
                if (td.epoch != INVALIDATED_TICK_DATA)
                {
                    if (request->tickData.tick == system.tick + 1 && targetNextTickDataDigestIsKnown)
                    {
                        if (!isZero(targetNextTickDataDigest))
                        {
                            unsigned char digest[32];
                            KangarooTwelve(&request->tickData, sizeof(TickData), digest, 32);
                            if (digest == targetNextTickDataDigest)
                            {
                                copyMem(&td, &request->tickData, sizeof(TickData));
                                peer->lastActiveTick = max(peer->lastActiveTick, peer->getDejavuTick(header->dejavu()));
                            }
                        }
                    }
                    else
                    {
                        if (td.epoch == system.epoch)
                        {
                            // Tick data already available. Mark computor as faulty if the data that was sent differs.
                            if (*((unsigned long long*) & request->tickData.millisecond) != *((unsigned long long*) & td.millisecond))
                            {
                                faultyComputorFlags[request->tickData.computorIndex >> 6] |= (1ULL << (request->tickData.computorIndex & 63));
                            }
                            else
                            {
                                for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK; i++)
                                {
                                    if (request->tickData.transactionDigests[i] != td.transactionDigests[i])
                                    {
                                        faultyComputorFlags[request->tickData.computorIndex >> 6] |= (1ULL << (request->tickData.computorIndex & 63));

                                        break;
                                    }
                                }
                            }
                        }
                        else
                        {
                            copyMem(&td, &request->tickData, sizeof(TickData));
                            peer->lastActiveTick = max(peer->lastActiveTick, peer->getDejavuTick(header->dejavu()));
                        }
                    }
                }
                ts.tickData.releaseLock();
            }
        }
    }
}

static void processBroadcastTransaction(Peer* peer, RequestResponseHeader* header, unsigned long long processorNumber)
{
    Transaction* request = header->getPayload<Transaction>();
    const unsigned int transactionSize = request->totalSize();

#if !defined(NDEBUG) && 1
    // TODO: remove this debug code when the OM pipeline is fully stable
    CHAR16 dbgMsg[200];
    setText(dbgMsg, L"processBroadcastTransaction(), tick ");
    appendNumber(dbgMsg, system.tick, FALSE);
#endif

    if (request->checkValidity() && transactionSize == header->size() - sizeof(RequestResponseHeader))
    {
#if !defined(NDEBUG) && 1
        appendText(dbgMsg, L" valid");
#endif
        unsigned char digest[32];
        KangarooTwelve(request, transactionSize - SIGNATURE_SIZE, digest, sizeof(digest));
        if (verify(request->sourcePublicKey.m256i_u8, digest, request->signaturePtr()))
        {
#if !defined(NDEBUG) && 1
            appendText(dbgMsg, L" verified");
#endif
            if (header->isDejavuZero())
            {
                enqueueResponse(NULL, header);
            }

            pendingTxsPool.add(request);

            unsigned int tickIndex = ts.tickToIndexCurrentEpoch(request->tick);
            ts.tickData.acquireLock();
            if (request->tick == system.tick + 1
                && ts.tickData[tickIndex].epoch == system.epoch)
            {
                KangarooTwelve(request, transactionSize, digest, sizeof(digest));
                auto* tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);
                for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK; i++)
                {
                    if (digest == ts.tickData[tickIndex].transactionDigests[i])
                    {
                        ts.tickTransactions.acquireLock();
                        if (!tsReqTickTransactionOffsets[i])
                        {
                            if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch)
                            {
                                tsReqTickTransactionOffsets[i] = ts.nextTickTransactionOffset;
                                copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), request, transactionSize);
                                ts.nextTickTransactionOffset += transactionSize;
                            }
                        }
                        ts.tickTransactions.releaseLock();
                        break;
                    }
                }
            }
            ts.tickData.releaseLock();

            // Pre-compute score for mining solution transactions to populate the scoreCache.
            // This hides computation latency: the solution is published ~3 ticks before execution,
            // so all 676 Computors get a cache HIT during processTickTransactionSolution().
            // Only designated solution processors do this to avoid starving request processing.
            // The deposit and balance of must be >= MiningSolutionTransaction::minAmount() to be proccessed
            if (preprocessSolutionFlags[processorNumber]
                && MiningSolutionTransaction::isSolutionTransaction(request))
            {
                const int spectrumIdx = spectrumIndex(request->sourcePublicKey);
                if (spectrumIdx >= 0 && energy(spectrumIdx) >= MiningSolutionTransaction::minAmount())
                {
                    const m256i& solutionMiningSeed = *(m256i*)request->inputPtr();
                    const m256i& solutionNonce = *(m256i*)(request->inputPtr() + 32);
                    (*score)(processorNumber, request->sourcePublicKey, solutionMiningSeed, solutionNonce);
                }
            }

            // Same latency hiding for ant solution transactions, we do simple check first then the last
            // is the score engine that where the heavy load stay
            if (preprocessSolutionFlags[processorNumber]
                && AntColonyMiningSolutionTransaction::isSolutionTransaction(request))
            {
                const AntColonyMiningSolutionTransaction* antTx = (const AntColonyMiningSolutionTransaction*)request;
                const SolutionRef preParentRef = { antTx->parentTick, antTx->parentSolutionIndexInTick };
                unsigned int preFlagIndices[2];
                computeAntSolutionFlagIndices(antTx->sourcePublicKey, antTx->nonce, preParentRef, preFlagIndices);
                const int spectrumIdx = spectrumIndex(antTx->sourcePublicKey);
                if (spectrumIdx >= 0
                    && energy(spectrumIdx) >= AntColonyMiningSolutionTransaction::minAmount()
                    && !isAntSolutionSeen(preFlagIndices)
                    && score_engine::ScoreEngineT::isCanonicalAntNonce(antTx->nonce.m256i_u8))
                {
                    const AntSolutionRecord* preParentRec = nullptr;
                    m256i preAnchorDigest;
                    if (gAntColony.tryGetParent(preParentRef, &preParentRec) == ValidityResult::Valid
                        && gAntColony.getAnchorDigest(antTx->anchorTick, preAnchorDigest))
                    {
                        const AntColonyBpp9000T::Ann* preParentAnn = nullptr;
                        bool preParentOk = true;
                        if (preParentRec != nullptr)
                        {
                            preParentOk = gAntColony.annOfNonRoot(*preParentRec, gAntParentAnnScratch[processorNumber]);
                            preParentAnn = &gAntParentAnnScratch[processorNumber];
                        }
                        if (preParentOk)
                        {
                            const AntColonyBpp9000T::ReplayKey preKey = makeAntReplayKey(
                                antTx->sourcePublicKey, antTx->nonce, preParentAnn,
                                (preParentRec != nullptr) ? preParentRec->shift : 0u, preAnchorDigest);
                            score_engine::Rating preRating = score_engine::Rating::worst();
                            const unsigned int preParentShift =
                                (preParentRec != nullptr) ? preParentRec->shift : 0u;
                            if (!gAntColony.tryGetReplayScore(preKey, preRating, gAntChildAnnScratch[processorNumber]))
                            {
                                const unsigned int preTargetCount = antTaskTargetsAt(processorNumber, antTx->anchorTick);
                                if (preTargetCount != 0)
                                {
                                    preRating = score->computeAntChildScore(processorNumber, preParentAnn,
                                        preParentShift, gAntTaskTargets[processorNumber], preTargetCount,
                                        antTx->sourcePublicKey, antTx->nonce, preAnchorDigest,
                                        gAntChildAnnScratch[processorNumber]);
                                    // cache this score so later can skip the heavy score computation,
                                    // invalid ones included
                                    gAntColony.putReplayScore(preKey, preRating, gAntChildAnnScratch[processorNumber]);
                                }
                            }
                        }
                    }
                }
            }

            // shortcut: oracle reply reveal transactions are analyzed immediately after receiving them (before execution of the tx),
            // in order to minimize the number of reveal transaction (one per oracle query is enough, so no reveal tx is generated
            // after one has been seen)
            if (isZero(request->destinationPublicKey) && request->inputType == OracleReplyRevealTransactionPrefix::transactionType())
            {
#if !defined(NDEBUG) && 1
                appendText(dbgMsg, L" reveal");
                addDebugMessage(dbgMsg);
#endif
                oracleEngine.announceExpectedRevealTransaction((OracleReplyRevealTransactionPrefix*)request);
            }

            if (isZero(request->destinationPublicKey) && request->inputType == OracleReplyCommitTransactionPrefix::transactionType())
            {
#if !defined(NDEBUG) && 0
                appendText(dbgMsg, L" commit");
                addDebugMessage(dbgMsg);
#endif
            }
        }
    }

#if !defined(NDEBUG) && 0
    addDebugMessage(dbgMsg);
#endif
}

static void processRequestComputors(Peer* peer, RequestResponseHeader* header)
{
    if (broadcastedComputors.computors.epoch)
    {
        enqueueResponse(peer, sizeof(broadcastedComputors), BroadcastComputors::type(), header->dejavu(), &broadcastedComputors);
    }
    else
    {
        enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
    }
}

/**
 * Sends Tick data for computors *not* marked in request->voteFlags (0 = requester wants the tick of this computer).
 * Shuffles order, ends with EndResponse.
 */
static void processRequestQuorumTick(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestQuorumTick)))
        return;
    RequestQuorumTick* request = header->getPayload<RequestQuorumTick>();

    unsigned short tickEpoch = 0;
    const Tick* tsCompTicks;
    if (ts.tickInCurrentEpochStorage(request->quorumTick.tick))
    {
        tickEpoch = system.epoch;
        tsCompTicks = ts.ticks.getByTickInCurrentEpoch(request->quorumTick.tick);
    }
    else if (ts.tickInPreviousEpochStorage(request->quorumTick.tick))
    {
        tickEpoch = system.epoch - 1;
        tsCompTicks = ts.ticks.getByTickInPreviousEpoch(request->quorumTick.tick);
    }

    if (tickEpoch != 0)
    {
        // Send Tick struct data from tick storage as requested by tick and voteFlags in request->quorumTick.
        // The order of the computors is randomized using a Fisher–Yates shuffle
        // Todo: This function may be optimized by moving the checking of voteFlags in the first loop, reducing the number of calls to random().
        unsigned short computorIndices[NUMBER_OF_COMPUTORS];
        unsigned short numberOfComputorIndices;
        for (numberOfComputorIndices = 0; numberOfComputorIndices < NUMBER_OF_COMPUTORS; numberOfComputorIndices++)
        {
            computorIndices[numberOfComputorIndices] = numberOfComputorIndices;
        }
        while (numberOfComputorIndices)
        {
            const unsigned short index = random(numberOfComputorIndices);

            if (!(request->quorumTick.voteFlags[computorIndices[index] >> 3] & (1 << (computorIndices[index] & 7))))
            {
                // Todo: We should acquire ts.ticks lock here if tick >= system.tick
                const Tick* tsTick = tsCompTicks + computorIndices[index];
                if (tsTick->epoch == tickEpoch)
                {
                    ts.ticks.acquireLock(computorIndices[index]);
                    enqueueResponse(peer, sizeof(Tick), BroadcastTick::type(), header->dejavu(), tsTick);
                    ts.ticks.releaseLock(computorIndices[index]);
                }
            }

            computorIndices[index] = computorIndices[--numberOfComputorIndices];
        }
    }
    enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
}

static void processRequestTickData(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestTickData)))
        return;
    RequestTickData* request = header->getPayload<RequestTickData>();
    TickData* td = ts.tickData.getByTickIfNotEmpty(request->requestedTickData.tick);
    if (td)
    {
        enqueueResponse(peer, sizeof(TickData), BroadcastFutureTickData::type(), header->dejavu(), td);
    }
    else
    {
        enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
    }
}

static void processRequestTickTransactions(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestTickTransactions)))
        return;
    RequestTickTransactions* request = header->getPayload<RequestTickTransactions>();

    unsigned short tickEpoch = 0;
    const unsigned long long* tsReqTickTransactionOffsets;
    if (ts.tickInCurrentEpochStorage(request->tick))
    {
        tickEpoch = system.epoch;
        tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickInCurrentEpoch(request->tick);
    }
    else if (ts.tickInPreviousEpochStorage(request->tick))
    {
        tickEpoch = system.epoch - 1;
        tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickInPreviousEpoch(request->tick);
    }

    if (tickEpoch != 0)
    {
        unsigned int tickTransactionIndices[NUMBER_OF_TRANSACTIONS_PER_TICK];
        unsigned int numberOfTickTransactions;
        for (numberOfTickTransactions = 0; numberOfTickTransactions < NUMBER_OF_TRANSACTIONS_PER_TICK; numberOfTickTransactions++)
        {
            tickTransactionIndices[numberOfTickTransactions] = numberOfTickTransactions;
        }
        while (numberOfTickTransactions)
        {
            const unsigned int index = random(numberOfTickTransactions);

            if (!(request->transactionFlags[tickTransactionIndices[index] >> 3] & (1 << (tickTransactionIndices[index] & 7))))
            {
                unsigned long long tickTransactionOffset = tsReqTickTransactionOffsets[tickTransactionIndices[index]];
                if (tickTransactionOffset)
                {
                    const Transaction* transaction = ts.tickTransactions(tickTransactionOffset);
                    if (transaction->tick == request->tick && transaction->checkValidity())
                    {
                        enqueueResponse(peer, transaction->totalSize(), BROADCAST_TRANSACTION, header->dejavu(), (void*)transaction);
                    }
                    else
                    {
                        // tick storage messed up -> indicates bug such as buffer overflow
#if !defined(NDEBUG)
                        CHAR16 dbgMsg[200];
                        setText(dbgMsg, L"Invalid transaction found in processRequestTickTransactions(), tick ");
                        appendNumber(dbgMsg, request->tick, FALSE);
                        addDebugMessage(dbgMsg);
                        ts.checkStateConsistencyWithAssert();
#endif
                    }
                }
            }

            tickTransactionIndices[index] = tickTransactionIndices[--numberOfTickTransactions];
        }
    }
    enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
}

static void processRequestTransactionInfo(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestTransactionInfo)))
        return;
    RequestTransactionInfo* request = header->getPayload<RequestTransactionInfo>();
    const Transaction* transaction = ts.transactionsDigestAccess.findTransaction(request->txDigest);
    if (transaction)
    {
        enqueueResponse(peer, transaction->totalSize(), BROADCAST_TRANSACTION, header->dejavu(), (void*)transaction);
    }
    else
    {
        enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
    }
}

static void processRequestCurrentTickInfo(Peer* peer, RequestResponseHeader* header)
{
    RespondCurrentTickInfo currentTickInfo;

    if (broadcastedComputors.computors.epoch)
    {
        unsigned long long tickDuration = (__rdtsc() - tickTicks[sizeof(tickTicks) / sizeof(tickTicks[0]) - 1]) / frequency;
        if (tickDuration > 0xFFFF)
        {
            tickDuration = 0xFFFF;
        }
        currentTickInfo.tickDuration = (unsigned short)tickDuration;

        currentTickInfo.epoch = system.epoch;
        currentTickInfo.tick = system.tick;
        currentTickInfo.numberOfAlignedVotes = gTickNumberOfComputors;
        currentTickInfo.numberOfMisalignedVotes = (gTickTotalNumberOfComputors - gTickNumberOfComputors);
        currentTickInfo.initialTick = system.initialTick;
    }
    else
    {
        setMem(&currentTickInfo, sizeof(RespondCurrentTickInfo), 0);
    }

    enqueueResponse(peer, sizeof(currentTickInfo), RespondCurrentTickInfo::type(), header->dejavu(), &currentTickInfo);
}

static void processResponseCurrentTickInfo(Peer* peer, RequestResponseHeader* header)
{
    if (header->size() == sizeof(RequestResponseHeader) + sizeof(RespondCurrentTickInfo))
    {
        RespondCurrentTickInfo currentTickInfo = *(header->getPayload<RespondCurrentTickInfo>());
        // avoid malformed data
        if (currentTickInfo.initialTick == system.initialTick
            && currentTickInfo.epoch == system.epoch 
            && currentTickInfo.tick < system.initialTick + MAX_NUMBER_OF_TICKS_PER_EPOCH
            && currentTickInfo.tick >= system.initialTick)
        {
            // TODO: reserved handler for future use when we are able to verify CurrentTickInfo
        }
    }
}

static void processRequestEntity(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestEntity)))
        return;
    RequestEntity* request = header->getPayload<RequestEntity>();

    RespondEntity respondedEntity;
    respondedEntity.entity.publicKey = request->publicKey;
    // Inside spectrumIndex already have acquire/release lock
    respondedEntity.spectrumIndex = spectrumIndex(respondedEntity.entity.publicKey);
    respondedEntity.tick = system.tick;
    if (respondedEntity.spectrumIndex < 0)
    {
        respondedEntity.entity.incomingAmount = 0;
        respondedEntity.entity.outgoingAmount = 0;
        respondedEntity.entity.numberOfIncomingTransfers = 0;
        respondedEntity.entity.numberOfOutgoingTransfers = 0;
        respondedEntity.entity.latestIncomingTransferTick = 0;
        respondedEntity.entity.latestOutgoingTransferTick = 0;

        setMem(respondedEntity.siblings, sizeof(respondedEntity.siblings), 0);
    }
    else
    {
        copyMem(&respondedEntity.entity, &spectrum[respondedEntity.spectrumIndex], sizeof(EntityRecord));
        ACQUIRE(spectrumLock);
        getSiblings<SPECTRUM_DEPTH>(respondedEntity.spectrumIndex, spectrumDigests, respondedEntity.siblings);
        RELEASE(spectrumLock);
    }


    enqueueResponse(peer, sizeof(respondedEntity), RespondEntity::type(), header->dejavu(), &respondedEntity);
}

static void processRequestActiveIPOs(Peer* peer, RequestResponseHeader* header)
{
    RespondActiveIPO response;
    for (unsigned int contractIndex = 1; contractIndex < contractCount; ++contractIndex)
    {
        if (system.epoch == contractDescriptions[contractIndex].constructionEpoch - 1) // IPO happens in the epoch before construction
        {
            response.contractIndex = contractIndex;
            copyMem(response.assetName, contractDescriptions[contractIndex].assetName, 8);
            enqueueResponse(peer, sizeof(RespondActiveIPO), RespondActiveIPO::type(), header->dejavu(), &response);
        }
    }
    enqueueResponse(peer, 0, EndResponse::type(), header->dejavu(), NULL);
}

static void processRequestContractIPO(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestContractIPO)))
        return;
    RequestContractIPO* request = header->getPayload<RequestContractIPO>();

    RespondContractIPO respondContractIPO;
    respondContractIPO.contractIndex = request->contractIndex;
    respondContractIPO.tick = system.tick;
    if (request->contractIndex >= contractCount
        || system.epoch != (contractDescriptions[request->contractIndex].constructionEpoch - 1))
    {
        setMem(respondContractIPO.publicKeys, sizeof(respondContractIPO.publicKeys), 0);
        setMem(respondContractIPO.prices, sizeof(respondContractIPO.prices), 0);
    }
    else
    {
        contractStateLock[request->contractIndex].acquireRead();
        IPO* ipo = (IPO*)contractStates[request->contractIndex];
        copyMem(respondContractIPO.publicKeys, ipo->publicKeys, sizeof(respondContractIPO.publicKeys));
        copyMem(respondContractIPO.prices, ipo->prices, sizeof(respondContractIPO.prices));
        contractStateLock[request->contractIndex].releaseRead();
    }

    enqueueResponse(peer, sizeof(respondContractIPO), RespondContractIPO::type(), header->dejavu(), &respondContractIPO);
}

static void processRequestContractFunction(Peer* peer, const unsigned long long processorNumber, RequestResponseHeader* header)
{
    // TODO: Invoked function may enter endless loop, so a timeout (and restart) is required for request processing threads

    RequestContractFunction* request = header->getPayload<RequestContractFunction>();
    if (header->size() != sizeof(RequestResponseHeader) + sizeof(RequestContractFunction) + request->inputSize
        || !request->contractIndex || request->contractIndex >= contractCount
        || system.epoch < contractDescriptions[request->contractIndex].constructionEpoch
        || !contractUserFunctions[request->contractIndex][request->inputType])
    {
        enqueueResponse(peer, 0, RespondContractFunction::type(), header->dejavu(), NULL);
    }
    else
    {
        QpiContextUserFunctionCall qpiContext(request->contractIndex);
        auto errorCode = qpiContext.call(request->inputType, (((unsigned char*)request) + sizeof(RequestContractFunction)), request->inputSize);
        if (errorCode == NoContractError)
        {
            // success: respond with function output
            enqueueResponse(peer, qpiContext.outputSize, RespondContractFunction::type(), header->dejavu(), qpiContext.outputBuffer);
        }
        else
        {
            // error: respond with empty output, send TryAgain if the function was stopped to resolve a potential
            // deadlock
            unsigned char type = RespondContractFunction::type();
            if (errorCode == ContractErrorStoppedToResolveDeadlock)
                type = TryAgain::type();
            enqueueResponse(peer, 0, type, header->dejavu(), NULL);
        }
    }
}

// One response buffer per processor
static AntIdentityTreeResponse gAntIdentityTreeResponseBuffer[MAX_NUMBER_OF_PROCESSORS];

struct AntParentAnnResponse
{
    RespondAntParentAnnHeader header;
    AntColonyBpp9000T::Ann ann;
};
static_assert(sizeof(AntParentAnnResponse)
    == sizeof(RespondAntParentAnnHeader) + sizeof(AntColonyBpp9000T::Ann),
    "AntParentAnnResponse must have no padding between the header and the network");
static AntParentAnnResponse gAntParentAnnResponseBuffer[MAX_NUMBER_OF_PROCESSORS];

// Request the phase of the prediction ranking. Read without the lock: in the tick of a switch or of a
// counted hour the fields can be from two moments of that tick.
static void processRequestPredictionPhase(Peer* peer, RequestResponseHeader* header)
{
    RespondPredictionPhase respond;

    respond.switchTick = gPredictionPhase.switchTick;
    respond.switchFirstHour = gPredictionPhase.switchFirstHour;
    respond.computorsQualified = gPredictionPhase.computorsQualified;
    respond.foldedDigest = gPredictionPhase.foldedDigest;
    respond.threshold = BPP9000_PREDICTION_THRESHOLD;
    respond.deadlineSeconds = BPP9000_PREDICTION_DEADLINE_SEC;

    enqueueResponse(peer, sizeof(respond), RespondPredictionPhase::type(), header->dejavu(), &respond);
}

static_assert(PREDICTION_IDENTITY_ANSWERS == PREDICTION_MAX_HOURS, "the response holds every answer of an identity");

// Request the prediction state of one identity. An identity that has not qualified gets firstHour 0.
static void processRequestPredictionIdentity(Peer* peer, RequestResponseHeader* header)
{
    if (!header->checkPayloadSize(sizeof(RequestPredictionIdentity)))
    {
        return;
    }
    const RequestPredictionIdentity* request = header->getPayload<RequestPredictionIdentity>();
    const m256i publicKey = request->publicKey;

    RespondPredictionIdentity respond;
    setMem(&respond, sizeof(respond), 0);
    setMem(respond.answers, sizeof(respond.answers), PREDICTION_NO_ANSWER);
    respond.baseHour = gBtcPriceFeed.image.baseHour;

    ACQUIRE(gPredictionPhaseLock);
    const int index = gPredictionPhase.find(publicKey);
    if (index >= 0)
    {
        const PredictionEntry& entry = gPredictionPhase.entries[index];
        respond.firstHour = entry.firstHour;
        respond.hours = entry.hours;
        respond.correct = entry.correct;
        respond.solutionTick = entry.solutionTick;
        respond.solutionIndexInTick = entry.solutionIndexInTick;
        copyMem(respond.answers, entry.answers, sizeof(respond.answers));
    }
    RELEASE(gPredictionPhaseLock);

    enqueueResponse(peer, sizeof(respond), RespondPredictionIdentity::type(), header->dejavu(), &respond);
}

// Request ant colony in epoch contex
static void processRequestAntEpochContext(Peer* peer, RequestResponseHeader* header)
{
    RespondAntEpochContext respond;
    setMem(&respond, sizeof(respond), 0);

    respond.spectrumDigest = gAntColony.rootSeed();
    respond.threshold = gAntColony.errorThreshold();
    respond.freshnessWindow = ANT_PUBLISH_WINDOW_TICKS;
    respond.solutionCount = gAntColony.solutionCount();
    respond.freeAnnSlotsCount = gAntColony.freeAnnSlotsCount(system.tick);
    respond.maxChildrenPerParent = ANT_MAX_CHILDREN_PER_PARENT;
    respond.epoch = system.epoch;
    respond.topologyHash = *(const m256i*)BPP9000_TOPOLOGY_HASH;
    respond.dataHash = gBpp9000TaskDataHash;

    enqueueResponse(peer, sizeof(respond), RespondAntEpochContext::type(), header->dejavu(), &respond);
}

// The parents ONE identity can branch from, each with the bar a child of it must beat. Scoped by
// pubkey: a child must name a parent in its own tree, so an unscoped answer would be mostly nodes the
// caller can never use.
//
// Paged, because the store holds millions and a response is one datagram - the cursor is a record
// index, and ANT_IDENTITY_TREE_SCAN_BUDGET caps how far one request may scan, so a caller cannot
// walk the whole store in a single call. Sweeping a full store therefore costs many requests; the
// alternative, walking the identity's tree through the head maps, needs a resumable cursor that does
// not fit a record index, and the scan is cache-friendly where a chain walk is not.
//
// Operator-signed
static void processRequestAntIdentityTree(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
    {
        return;
    }
    if (header->size() != sizeof(RequestResponseHeader) + sizeof(RequestAntIdentityTree) + SIGNATURE_SIZE)
    {
        return;
    }
    const RequestAntIdentityTree* request = header->getPayload<RequestAntIdentityTree>();

    // Signature check
    unsigned char digest[32];
    KangarooTwelve(request, header->size() - sizeof(RequestResponseHeader) - SIGNATURE_SIZE, digest, sizeof(digest));
    if (!verify(operatorPublicKey.m256i_u8, digest, ((const unsigned char*)header + (header->size() - SIGNATURE_SIZE))))
    {
        antDebugLine(L"[ant-colony] query signature rejected");
        return;
    }

    AntIdentityTreeResponse& response = gAntIdentityTreeResponseBuffer[processorNumber];
    setMem(&response, sizeof(response), 0);
    response.header.itemSize = (unsigned int)sizeof(AntIdentityTreeNode);

    const unsigned int total = gAntColony.solutionCount();

    unsigned int idx = request->fromIndex;
    unsigned int scanned = 0;
    while (idx < total
        && response.header.count < ANT_IDENTITY_TREE_NODES_PER_RESPONSE
        && scanned < ANT_IDENTITY_TREE_SCAN_BUDGET)
    {
        const AntSolutionRecord* rec = gAntColony.recordAt(idx);
        if (rec == nullptr)
        {
            break;
        }
        scanned++;
        if (!(rec->pubkey == request->pubkey))
        {
            idx++;
            continue;
        }

        AntIdentityTreeNode& item = response.items[response.header.count];
        item.selfTick = rec->selfRef.tick;
        item.selfSolutionIndexInTick = rec->selfRef.solutionIndexInTick;
        item.parentTick = rec->parentRef.tick;
        item.parentSolutionIndexInTick = rec->parentRef.solutionIndexInTick;
        item.score = rec->score;
        item.shift = rec->shift;
        item.childCount = gAntColony.childCountForQuery(rec->selfRef, rec->pubkey);
        item.anchorTick = rec->anchorTick;
        item.depth = rec->depth;
        response.header.count++;
        idx++;
    }

    // Zero means the caller reached the end of what this node holds, per the protocol.
    response.header.nextIndex = (idx < total) ? idx : 0;

    enqueueResponse(peer,
        (unsigned int)sizeof(response.header) + response.header.count * (unsigned int)sizeof(AntIdentityTreeNode),
        RespondAntIdentityTreeHeader::type(), header->dejavu(), &response);
}

// One stored node's network, for the pool that is about to mine a child of it
static void processRequestAntParentAnn(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
    {
        return;
    }
    if (header->size() != sizeof(RequestResponseHeader) + sizeof(RequestAntParentAnn) + SIGNATURE_SIZE)
    {
        return;
    }
    const RequestAntParentAnn* request = header->getPayload<RequestAntParentAnn>();

    // Signature check
    unsigned char digest[32];
    KangarooTwelve(request, header->size() - sizeof(RequestResponseHeader) - SIGNATURE_SIZE, digest, sizeof(digest));
    if (!verify(operatorPublicKey.m256i_u8, digest, ((const unsigned char*)header + (header->size() - SIGNATURE_SIZE))))
    {
        antDebugLine(L"[ant-colony] query signature rejected");
        return;
    }

    AntParentAnnResponse& response = gAntParentAnnResponseBuffer[processorNumber];
    setMem(&response, sizeof(response), 0);
    response.header.parentRefTick = request->parentRefTick;
    response.header.parentRefSolutionIndexInTick = request->parentRefSolutionIndexInTick;

    const SolutionRef ref = { request->parentRefTick, request->parentRefSolutionIndexInTick };
    if (ref.isRoot())
    {
        // Roots are never stored; the miner derives its own from the epoch context's seed.
        response.header.status = ANT_PARENT_ANN_STATUS_IS_ROOT;
        enqueueResponse(peer, sizeof(response.header), RespondAntParentAnnHeader::type(), header->dejavu(), &response);
        return;
    }

    const AntSolutionRecord* rec = nullptr;
    const ValidityResult parentResult = gAntColony.tryGetParent(ref, &rec);
    bool annLoaded = false;
    if (parentResult == ValidityResult::Valid && rec != nullptr)
    {
        annLoaded = gAntColony.annOfNonRoot(*rec, response.ann);
    }
    if (!annLoaded)
    {
        response.header.status = ANT_PARENT_ANN_STATUS_NOT_FOUND;
        enqueueResponse(peer, sizeof(response.header), RespondAntParentAnnHeader::type(), header->dejavu(), &response);
        return;
    }

    response.header.status = ANT_PARENT_ANN_STATUS_OK;
    response.header.annSizeBytes = (unsigned int)sizeof(response.ann);
    enqueueResponse(peer, (unsigned int)(sizeof(response.header) + sizeof(response.ann)),
        RespondAntParentAnnHeader::type(), header->dejavu(), &response);
}

static void processRequestSystemInfo(Peer* peer, RequestResponseHeader* header)
{
    RespondSystemInfo respondedSystemInfo;

    respondedSystemInfo.version = system.version;
    respondedSystemInfo.epoch = system.epoch;
    respondedSystemInfo.tick = system.tick;
    respondedSystemInfo.initialTick = system.initialTick;
    respondedSystemInfo.latestCreatedTick = system.latestCreatedTick;

    respondedSystemInfo.initialMillisecond = system.initialMillisecond;
    respondedSystemInfo.initialSecond = system.initialSecond;
    respondedSystemInfo.initialMinute = system.initialMinute;
    respondedSystemInfo.initialHour = system.initialHour;
    respondedSystemInfo.initialDay = system.initialDay;
    respondedSystemInfo.initialMonth = system.initialMonth;
    respondedSystemInfo.initialYear = system.initialYear;

    respondedSystemInfo.numberOfEntities = spectrumInfo.numberOfEntities;
    respondedSystemInfo.numberOfTransactions = numberOfTransactions;

    respondedSystemInfo.randomMiningSeed = score->currentRandomSeed;
    respondedSystemInfo.solutionThreshold = (system.epoch < MAX_NUMBER_EPOCH) ? solutionThreshold[system.epoch][score_engine::AlgoType::Bpp9000] : BPP9000_SOLUTION_THRESHOLD_DEFAULT;
    respondedSystemInfo.solutionAdditionalThreshold = (system.epoch < MAX_NUMBER_EPOCH) ? solutionThreshold[system.epoch][score_engine::AlgoType::Neuraxon] : NEURAXON_SOLUTION_THRESHOLD_DEFAULT;

    respondedSystemInfo.totalSpectrumAmount = spectrumInfo.totalAmount;
    respondedSystemInfo.currentEntityBalanceDustThreshold = (dustThresholdBurnAll > dustThresholdBurnHalf) ? dustThresholdBurnAll : dustThresholdBurnHalf;

    respondedSystemInfo.targetTickVoteSignature = TARGET_TICK_VOTE_SIGNATURE;

    if (broadcastedComputors.computors.epoch != 0)
    {
        copyMem(&respondedSystemInfo.computorPacketSignature, broadcastedComputors.computors.signature, 8);
    }
    else
    {
        respondedSystemInfo.computorPacketSignature = 0;
    }
    
    enqueueResponse(peer, sizeof(respondedSystemInfo), RespondSystemInfo::type(), header->dejavu(), &respondedSystemInfo);
}

// Per-processor revenue response buffers
static RespondRevenueData gRevenueDataResponseBuffer[MAX_NUMBER_OF_PROCESSORS];

// Returns the current (approximate) raw per-computor revenue scores and per-tick TX factor so a consumer can compute
// revenue without reprocessing transactions. No ranking is done here
static void processRequestRevenueData(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
    {
        return;
    }
    RespondRevenueData& response = gRevenueDataResponseBuffer[processorNumber];

    response.tick = system.tick;
    response.dogeK = (unsigned short)REVENUE_DOGE_K;
    response.ipc = REVENUE_IPC;

    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        response.txScore[i] = gMultiDimRevenue.txScore[i];
        response.oracleScore[i] = oracleEngine.getRevenuePointUnsafe(i);
        response.dogeScore[i] = gDogeMiningSharesCounter.getSharesCount(i);
        const unsigned long long ticks = gMultiDimRevenue.tickTxFactorCount[i];
        response.tickTxFactor[i] = ticks ? gMultiDimRevenue.tickTxFactorSum[i] / ticks : 0;
    }

    enqueueResponse(peer, sizeof(response), RespondRevenueData::type(), header->dejavu(), &response);
}

// Per-processor BTC price series response buffers
static RespondPriceSeries gPriceSeriesResponseBuffer[MAX_NUMBER_OF_PROCESSORS];
static RespondBpp9000TaskData gBpp9000TaskDataResponseBuffer[MAX_NUMBER_OF_PROCESSORS];
static_assert(BPP9000_TASK_DATA_MAX_TARGETS == BPP9000_SEQUENCE_LENGTH, "the task data message must hold every target");

// Task data of an anchor tick: shift limit and targets.
static void processRequestBpp9000TaskData(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
    {
        return;
    }
    if (header->size() != sizeof(RequestResponseHeader) + sizeof(RequestBpp9000TaskData))
    {
        return;
    }
    const RequestBpp9000TaskData* request = header->getPayload<RequestBpp9000TaskData>();
    RespondBpp9000TaskData& response = gBpp9000TaskDataResponseBuffer[processorNumber];
    setMem(&response, RESPOND_BPP9000_TASK_DATA_HEADER_SIZE, 0);
    response.tick = system.tick;
    response.anchorTick = request->anchorTick;
    response.epoch = system.epoch;

    // Every tick before the anchor tick must be processed, or an hour stored in one of them is missed.
    unsigned int targetCount = 0;
    if (request->anchorTick >= system.initialTick && request->anchorTick <= system.tick)
    {
        unsigned int shiftLimit = 0;
        unsigned int baseHour = 0;
        // The first frame is fixed for the epoch.
        if (gBtcPriceFeed.taskTailAt(request->anchorTick, response.targets + BPP9000_WINDOW_WIDTH, shiftLimit, baseHour))
        {
            copyMem(response.targets, gBpp9000FirstFrameTargets, BPP9000_WINDOW_WIDTH);
            targetCount = (unsigned int)BPP9000_WINDOW_WIDTH + shiftLimit;
            response.valid = 1;
            response.baseHour = baseHour;
            response.shiftLimit = shiftLimit;
        }
    }

    enqueueResponse(peer, RESPOND_BPP9000_TASK_DATA_HEADER_SIZE + targetCount, RespondBpp9000TaskData::type(), header->dejavu(), &response);
}

// State of the BTC price series and a page of points from the requested hour.
static void processRequestPriceSeries(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
    {
        return;
    }
    if (header->size() != sizeof(RequestResponseHeader) + sizeof(RequestPriceSeries))
    {
        return;
    }
    const RequestPriceSeries* request = header->getPayload<RequestPriceSeries>();
    RespondPriceSeries& response = gPriceSeriesResponseBuffer[processorNumber];

    unsigned int requestedCount = request->count;
    if (requestedCount > PRICE_SERIES_MAX_POINTS_PER_RESPONSE)
    {
        requestedCount = PRICE_SERIES_MAX_POINTS_PER_RESPONSE;
    }

    ACQUIRE(gBtcPriceFeed.lock);
    response.tick = system.tick;
    response.epoch = system.epoch;
    response.synced = gBtcPriceFeed.synced ? 1 : 0;
    response.bound = gBtcPriceFeed.isBound() ? 1 : 0;
    response.source = gBtcPriceFeed.image.kind;
    response.nextHour = gBtcPriceFeed.image.nextHour;
    response.baseHour = gBtcPriceFeed.image.baseHour;
    response.failedAttempts = gBtcPriceFeed.image.failedAttempts;
    response.firstFailMs = gBtcPriceFeed.image.firstFailMs;
    response.lastFailMs = gBtcPriceFeed.image.lastFailMs;
    copyMem(response.seriesDigest, gBtcPriceFeed.seriesDigest, sizeof(response.seriesDigest));
    response.numSuccess = gBtcPriceFeed.numSuccess;
    response.numTimeout = gBtcPriceFeed.numTimeout;
    response.numUnresolvable = gBtcPriceFeed.numUnresolvable;
    response.numInvalidReply = gBtcPriceFeed.numInvalidReply;
    response.numStartFailed = gBtcPriceFeed.numStartFailed;
    response.numFilled = gBtcPriceFeed.numFilled;
    response.count = 0;
    for (unsigned int i = 0; i < requestedCount; i++)
    {
        const unsigned int hour = request->fromHour + i;
        if (hour >= gBtcPriceFeed.image.nextHour)
        {
            break;
        }
        const BtcPricePoint* point = gBtcPriceFeed.findPoint(hour);
        if (point)
        {
            RespondPriceSeriesPoint& out = response.points[response.count];
            out.hour = point->hour;
            out.appendTick = point->appendTick;
            out.flags = point->flags;
            out.priceE8 = point->priceE8;
            response.count++;
        }
    }
    RELEASE(gBtcPriceFeed.lock);

    const unsigned int responseSize = RESPOND_PRICE_SERIES_HEADER_SIZE + response.count * sizeof(RespondPriceSeriesPoint);
    enqueueResponse(peer, responseSize, RespondPriceSeries::type(), header->dejavu(), &response);
}

// Hardcoded doge dispatcher public key (identity: XPILPIJYHRBTACMMIRSJLIZWCXDBHWVEOTZBQFBXWEUXDZGGDEKDQPIEQKQK)
static const unsigned char dogeDispatcherPubkey[32] = {
    0x25, 0x98, 0x6d, 0x38, 0xa6, 0x3d, 0xd6, 0x45,
    0x0c, 0x07, 0x34, 0xd8, 0xaa, 0x47, 0x95, 0x27,
    0xd7, 0x2c, 0x0f, 0x9b, 0x3a, 0x86, 0x0a, 0xa8,
    0x9e, 0x9f, 0xb1, 0xf3, 0xfd, 0x3d, 0x1f, 0x95
};

// Process a doge custom mining task broadcast (type 68).
// Verifies the signature against the hardcoded doge dispatcher public key and relays if valid.
static void processBroadcastCustomMiningTask(RequestResponseHeader* header)
{
    if (!header->isDejavuZero())
        return;
    const unsigned int messageSize = header->size() - sizeof(RequestResponseHeader);
    if (messageSize < sizeof(CustomQubicMiningTask) + SIGNATURE_SIZE)
        return;
    const unsigned char* payload = (const unsigned char*)header->getPayload<void>();
    m256i digest;
    KangarooTwelve(payload, messageSize - SIGNATURE_SIZE, &digest, sizeof(digest));
    if (verify(dogeDispatcherPubkey, digest.m256i_u8, payload + (messageSize - SIGNATURE_SIZE)))
    {
        enqueueResponse(NULL, header);
        customQubicMiningStorage.addTask(reinterpret_cast<const CustomQubicMiningTask*>(payload), messageSize - SIGNATURE_SIZE);
        ATOMIC_INC64(gDogeMiningStats.phaseV2.tasks);
    }
}

// Process a doge custom mining solution broadcast (type 69).
// Verifies the signature against the sender's public key (first 32 bytes of payload)
// and relays if the sender is a computor or has enough balance.
static void processBroadcastCustomMiningSolution(RequestResponseHeader* header)
{
    if (!header->isDejavuZero())
        return;
    const unsigned int messageSize = header->size() - sizeof(RequestResponseHeader);
    if (messageSize < sizeof(CustomQubicMiningSolution) + SIGNATURE_SIZE)
        return;
    const auto* payload = reinterpret_cast<const unsigned char*>(header->getPayload<void>());

    m256i digest;
    KangarooTwelve(payload, messageSize - SIGNATURE_SIZE, &digest, sizeof(digest));

    const auto* sol = reinterpret_cast<const CustomQubicMiningSolution*>(payload);
    const auto* sourcePublicKey = reinterpret_cast<const m256i*>(sol->sourcePublicKey);
    if (verify(sourcePublicKey->m256i_u8, digest.m256i_u8, payload + (messageSize - SIGNATURE_SIZE)))
    {
        // Only relay and process if the sender is a computor or has enough balance to prevent spam.
        if (computorIndex(*sourcePublicKey) < 0
            && (::spectrumIndex(*sourcePublicKey) < 0 || energy(::spectrumIndex(*sourcePublicKey)) < MESSAGE_DISSEMINATION_THRESHOLD))
            return;

        // Broadcast the solution to peers.
        enqueueResponse(NULL, header);

        if (sol->customMiningType == CustomMiningType::DOGE)
        {
            if (messageSize - SIGNATURE_SIZE < sizeof(CustomQubicMiningSolution) + sizeof(QubicDogeMiningSolution))
                return;

            const auto* dogeSol = reinterpret_cast<const QubicDogeMiningSolution*>(payload + sizeof(CustomQubicMiningSolution));
            unsigned int compIdFromEN2 = 0;
            // Comp id is encoded in first 4 bytes of extraNonce2 (big endian byte order).
            for (int i = 0; i < 4; ++i)
                compIdFromEN2 = (compIdFromEN2 << 8) | dogeSol->extraNonce2[i];
            compIdFromEN2 %= NUMBER_OF_COMPUTORS;

            // Check if the solution is from own comp pool -> if yes, query oracle.
            for (unsigned int i = 0; i < computorSeedsCount; ++i)
            {
                if (computorIndex(computorPublicKeys[i]) == compIdFromEN2)
                {
                    // Check if the solution is added successfully (active task, no duplicate) before sending oracle query.
                    CustomQubicMiningStorage::StoredDogeMiningTask task;
                    ATOMIC_INC64(gDogeMiningStats.phaseV2.shares);
                    if (customQubicMiningStorage.addSolution(sol, messageSize - SIGNATURE_SIZE, reinterpret_cast<unsigned char*>(&task)) < 0)
                    {
                        ATOMIC_INC64(gDogeMiningStats.phaseV2.duplicated);
                        return;
                    }

                    unsigned char buffer[sizeof(OracleUserQueryTransactionPrefix)
                        + sizeof(OI::DogeShareValidation::OracleQuery) + SIGNATURE_SIZE];

                    auto* tx = reinterpret_cast<OracleUserQueryTransactionPrefix*>(buffer);
                    tx->sourcePublicKey = computorPublicKeys[i];
                    tx->destinationPublicKey = m256i::zero();
                    tx->amount = 0;
                    tx->tick = system.tick + CustomQubicMiningStorage::scheduleOracleQueryTickOffset;
                    tx->inputType = OracleUserQueryTransactionPrefix::transactionType();
                    tx->inputSize = OracleUserQueryTransactionPrefix::minInputSize() + sizeof(OI::DogeShareValidation::OracleQuery);
                    tx->oracleInterfaceIndex = OI::DogeShareValidation::oracleInterfaceIndex;
                    tx->timeoutMilliseconds = 30000;

                    auto* queryData = reinterpret_cast<OI::DogeShareValidation::OracleQuery*>(buffer + sizeof(OracleUserQueryTransactionPrefix));
                    queryData->jobId = task.jobId;
                    copyMem(&queryData->solutionTime, dogeSol->nTime, 4);
                    copyMem(&queryData->solutionNonce, dogeSol->nonce, 4);
                    copyMem(&queryData->solutionExtraNonce2, dogeSol->extraNonce2, 8);
                    copyMem(&queryData->target, task.dispatcherTarget, 32);
                    copyMem(&queryData->taskPartialHeaderVersion, task.version, 4);
                    copyMem(&queryData->taskPartialHeaderDifficultyNBits, task.nBits, 4);
                    copyMem(&queryData->taskPartialHeaderPrevBlockHash, task.prevHash, 32);
                    queryData->extraNonce1NumBytes = task.extraNonce1NumBytes;
                    queryData->coinbase1NumBytes = task.coinbase1NumBytes;
                    queryData->coinbase2NumBytes = task.coinbase2NumBytes;
                    queryData->numMerkleBranches = task.numMerkleBranches;
                    copyMemory(queryData->additionalData, task.additionalData);

                    customQubicMiningStorage.addOracleQuery(tx, task.jobId);

                    if (isMainMode()) // only main node should send oracle queries
                    {
                        KangarooTwelve(buffer, sizeof(Transaction) + tx->inputSize, digest.m256i_u8, sizeof(digest));
                        sign(computorSubseeds[i].m256i_u8, computorPublicKeys[i].m256i_u8, digest.m256i_u8, tx->signaturePtr());
                        enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
                    }

                    break;
                }
            }
        }
    }
}

static void processSpecialCommand(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header)
{
    SpecialCommand* request = header->getPayload<SpecialCommand>();
    if (header->size() >= sizeof(RequestResponseHeader) + sizeof(SpecialCommand) + SIGNATURE_SIZE
        && (request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF) > system.latestOperatorNonce)
    {
        unsigned char digest[32];
        KangarooTwelve(request, header->size() - sizeof(RequestResponseHeader) - SIGNATURE_SIZE, digest, sizeof(digest));
        if (verify(operatorPublicKey.m256i_u8, digest, ((const unsigned char*)header + (header->size() - SIGNATURE_SIZE))))
        {
            system.latestOperatorNonce = request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF;

            switch (request->everIncreasingNonceAndCommandType >> 56)
            {
            case SPECIAL_COMMAND_SHUT_DOWN:
            {
                shutDownNode = 1;
            }
            break;

            case SPECIAL_COMMAND_SET_SOLUTION_THRESHOLD_REQUEST:
            {
                SpecialCommandSetSolutionThresholdRequestAndResponse* _request = header->getPayload<SpecialCommandSetSolutionThresholdRequestAndResponse>();
                // can only set future epoch
                if (_request->epoch > system.epoch && _request->epoch < MAX_NUMBER_EPOCH)
                {
                    if (_request->algoType == score_engine::AlgoType::Neuraxon)
                    {
                        solutionThreshold[_request->epoch][score_engine::AlgoType::Neuraxon] = _request->threshold;
                    }
                    else if (_request->algoType == score_engine::AlgoType::Bpp9000)
                    {
                        solutionThreshold[_request->epoch][score_engine::AlgoType::Bpp9000] = _request->threshold;
                    }
                    else // unknown algo, don't do anything
                    {

                    }
                }
                SpecialCommandSetSolutionThresholdRequestAndResponse response;
                response.everIncreasingNonceAndCommandType = _request->everIncreasingNonceAndCommandType;
                response.epoch = _request->epoch;
                response.algoType = _request->algoType;
                if (_request->algoType == score_engine::AlgoType::Neuraxon)
                {
                    response.threshold = (_request->epoch < MAX_NUMBER_EPOCH) ? solutionThreshold[_request->epoch][score_engine::AlgoType::Neuraxon] : NEURAXON_SOLUTION_THRESHOLD_DEFAULT;
                }
                else if (_request->algoType == score_engine::AlgoType::Bpp9000)
                {
                    response.threshold = (_request->epoch < MAX_NUMBER_EPOCH) ? solutionThreshold[_request->epoch][score_engine::AlgoType::Bpp9000] : BPP9000_SOLUTION_THRESHOLD_DEFAULT;
                }
                else // unknown algo, respond with an invalid number
                {
                    response.algoType = -1;
                }

                enqueueResponse(peer, sizeof(SpecialCommandSetSolutionThresholdRequestAndResponse), SpecialCommand::type(), header->dejavu(), &response);
            }
            break;
            case SPECIAL_COMMAND_TOGGLE_MAIN_MODE_REQUEST:
            {
                SpecialCommandToggleMainModeRequestAndResponse* _request = header->getPayload<SpecialCommandToggleMainModeRequestAndResponse>();
                if (requestPersistingNodeState == 1 || persistingNodeStateTickProcWaiting == 1)
                {
                    //logToConsole(L"Unable to switch mode because node is saving states.");
                }
                else
                {
                    mainAuxStatus = _request->mainModeFlag;                    
                }
                enqueueResponse(peer, sizeof(SpecialCommandToggleMainModeRequestAndResponse), SpecialCommand::type(), header->dejavu(), _request);
            }
            break;
            case SPECIAL_COMMAND_REFRESH_PEER_LIST:
            {
                forceRefreshPeerList = true;
                enqueueResponse(peer, sizeof(SpecialCommand), SpecialCommand::type(), header->dejavu(), request); // echo back to indicate success
            }
            break;
            case SPECIAL_COMMAND_FORCE_NEXT_TICK:
            {
                forceNextTick = true;
                enqueueResponse(peer, sizeof(SpecialCommand), SpecialCommand::type(), header->dejavu(), request); // echo back to indicate success
            }
            break;
            case SPECIAL_COMMAND_REISSUE_VOTE:
            {
                ATOMIC_STORE32(manualTickVotesReissueRequested, 1);
                enqueueResponse(peer, sizeof(SpecialCommand), SpecialCommand::type(), header->dejavu(), request); // echo back to indicate success
            }
            break;
            case SPECIAL_COMMAND_SEND_TIME:
            {
                // set time
                SpecialCommandSendTime* _request = header->getPayload<SpecialCommandSendTime>();
                EFI_TIME newTime;
                copyMem(&newTime, &_request->utcTime, sizeof(_request->utcTime)); // caution: response.utcTime is subset of newTime (smaller size)
                newTime.TimeZone = 0;
                newTime.Daylight = 0;
                EFI_STATUS status = rs->SetTime(&newTime);
#ifndef NDEBUG
                if (status != EFI_SUCCESS)
                {
                    addDebugMessage(L"SetTime() SPECIAL_COMMAND_SEND_TIME failed");
                }
#endif
            }
            // this has no break by intention, because SPECIAL_COMMAND_SEND_TIME responds the same way as SPECIAL_COMMAND_QUERY_TIME
            case SPECIAL_COMMAND_QUERY_TIME:
            {
                // send back current time
                // We don't call updateTime() here, because:
                // - calling it on non-main processor can cause unexpected behavior (very rare but observed)
                // - frequency of calling updateTime() in main processor is high compared to the granularity of utcTime
                //   (1 second, because nanoseconds are not provided on the platforms tested so far)
                SpecialCommandSendTime response;
                response.everIncreasingNonceAndCommandType = (request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF) | (SPECIAL_COMMAND_SEND_TIME << 56);
                copyMem(&response.utcTime, &utcTime, sizeof(response.utcTime)); // caution: response.utcTime is subset of global utcTime (smaller size)
                enqueueResponse(peer, sizeof(SpecialCommandSendTime), SpecialCommand::type(), header->dejavu(), &response);
            }
            break;
            case SPECIAL_COMMAND_GET_MINING_SCORE_RANKING:
            {
                if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
                {
                    break;
                }
                SpecialCommandGetMiningScoreRanking<MAX_NUMBER_OF_MINERS>& response = gMiningScoreRankingResponseBuffer[processorNumber];
                response.everIncreasingNonceAndCommandType =
                    (request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF) | (SPECIAL_COMMAND_GET_MINING_SCORE_RANKING << 56);

                ACQUIRE(minerScoreArrayLock);
                response.numberOfRankings = numberOfMiners;
                for (unsigned int i = 0; i < response.numberOfRankings; ++i)
                {
                    response.rankings[i].minerPublicKey = minerPublicKeys[i];
                    response.rankings[i].minerScore = minerScores[i];
                }
                RELEASE(minerScoreArrayLock);
                enqueueResponse(peer,
                    sizeof(response.everIncreasingNonceAndCommandType)
                    + sizeof(response.numberOfRankings)
                    + sizeof(response.rankings[0]) * response.numberOfRankings,
                    SpecialCommand::type(),
                    header->dejavu(),
                    &response);
            }
            break;

            case SPECIAL_COMMAND_GET_PREDICTION_RANKING:
            {
                if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
                {
                    break;
                }
                SpecialCommandGetPredictionRanking<MAX_NUMBER_OF_MINERS>& response = gPredictionRankingResponseBuffer[processorNumber];
                response.everIncreasingNonceAndCommandType =
                    (request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF) | (SPECIAL_COMMAND_GET_PREDICTION_RANKING << 56);

                ACQUIRE(gPredictionPhaseLock);
                response.switchTick = gPredictionPhase.switchTick;
                response.numberOfEntries = gPredictionPhase.count;
                for (unsigned int i = 0; i < response.numberOfEntries; ++i)
                {
                    const PredictionEntry& entry = gPredictionPhase.entries[i];
                    response.entries[i].publicKey = entry.publicKey;
                    response.entries[i].firstHour = entry.firstHour;
                    response.entries[i].hours = entry.hours;
                    response.entries[i].correct = entry.correct;
                    response.entries[i].predictionKey = PredictionPhase::rankingKey(entry);
                }
                RELEASE(gPredictionPhaseLock);
                enqueueResponse(peer,
                    sizeof(response.everIncreasingNonceAndCommandType)
                    + sizeof(response.switchTick)
                    + sizeof(response.numberOfEntries)
                    + sizeof(response.entries[0]) * response.numberOfEntries,
                    SpecialCommand::type(),
                    header->dejavu(),
                    &response);
            }
            break;

            case SPECIAL_COMMAND_GET_MINING_SCORE_WITH_PREDICTION_RANKING:
            {
                if (processorNumber >= MAX_NUMBER_OF_PROCESSORS)
                {
                    break;
                }
                MiningScoreWithPredictionRankingBuffers& buffers = gMiningScoreWithPredictionRankingBuffers[processorNumber];
                SpecialCommandGetMiningScoreWithPredictionRanking<MAX_NUMBER_OF_MINERS>& response = buffers.response;
                response.everIncreasingNonceAndCommandType =
                    (request->everIncreasingNonceAndCommandType & 0xFFFFFFFFFFFFFF) | (SPECIAL_COMMAND_GET_MINING_SCORE_WITH_PREDICTION_RANKING << 56);
                response.minCorrect = 0;

                ACQUIRE(minerScoreArrayLock);
                response.numberOfEntries = numberOfMiners;
                for (unsigned int i = 0; i < response.numberOfEntries; ++i)
                {
                    response.entries[i].publicKey = minerPublicKeys[i];
                    response.entries[i].score = minerScores[i];
                    response.entries[i].predictionKey = minerPredictionKeys[i];
                }
                RELEASE(minerScoreArrayLock);

                // The prediction state is copied in one read and matched to the rows without holding a lock of the
                // tick processor.
                ACQUIRE(gPredictionPhaseLock);
                response.switchTick = gPredictionPhase.switchTick;
                const unsigned int numberOfQualified = gPredictionPhase.count;
                for (unsigned int i = 0; i < numberOfQualified; ++i)
                {
                    const PredictionEntry& entry = gPredictionPhase.entries[i];
                    buffers.predictionEntries[i].publicKey = entry.publicKey;
                    buffers.predictionEntries[i].firstHour = entry.firstHour;
                    buffers.predictionEntries[i].hours = entry.hours;
                    buffers.predictionEntries[i].correct = entry.correct;
                }
                RELEASE(gPredictionPhaseLock);
                response.numberOfQualified = numberOfQualified;

                setMem(buffers.predictionIndex, sizeof(buffers.predictionIndex), 0xFF);
                for (unsigned int i = 0; i < numberOfQualified; ++i)
                {
                    const m256i publicKey = buffers.predictionEntries[i].publicKey;
                    unsigned int slot = publicKey.m256i_u32[0] & (PREDICTION_RANKING_INDEX_SIZE - 1);
                    while (buffers.predictionIndex[slot] != PREDICTION_RANKING_INDEX_EMPTY)
                    {
                        slot = (slot + 1) & (PREDICTION_RANKING_INDEX_SIZE - 1);
                    }
                    buffers.predictionIndex[slot] = (unsigned short)i;
                }

                // A miner without a prediction entry has not qualified. A row without a solution has no entry.
                for (unsigned int i = 0; i < response.numberOfEntries; ++i)
                {
                    const m256i publicKey = response.entries[i].publicKey;
                    unsigned int firstHour = 0;
                    unsigned int hours = 0;
                    unsigned int correct = 0;
                    if (response.entries[i].score != NO_MINER_SCORE)
                    {
                        unsigned int slot = publicKey.m256i_u32[0] & (PREDICTION_RANKING_INDEX_SIZE - 1);
                        while (buffers.predictionIndex[slot] != PREDICTION_RANKING_INDEX_EMPTY)
                        {
                            const unsigned int index = buffers.predictionIndex[slot];
                            const m256i entryPublicKey = buffers.predictionEntries[index].publicKey;
                            if (entryPublicKey == publicKey)
                            {
                                firstHour = buffers.predictionEntries[index].firstHour;
                                hours = buffers.predictionEntries[index].hours;
                                correct = buffers.predictionEntries[index].correct;
                                break;
                            }
                            slot = (slot + 1) & (PREDICTION_RANKING_INDEX_SIZE - 1);
                        }
                    }
                    response.entries[i].firstHour = firstHour;
                    response.entries[i].hours = hours;
                    response.entries[i].correct = correct;
                }
                enqueueResponse(peer,
                    sizeof(response.everIncreasingNonceAndCommandType)
                    + sizeof(response.switchTick)
                    + sizeof(response.minCorrect)
                    + sizeof(response.numberOfQualified)
                    + sizeof(response.numberOfEntries)
                    + sizeof(response.entries[0]) * response.numberOfEntries,
                    SpecialCommand::type(),
                    header->dejavu(),
                    &response);
            }
            break;

            case SPECIAL_COMMAND_FORCE_SWITCH_EPOCH:
            {
                forceSwitchEpoch = true;
                enqueueResponse(peer, sizeof(SpecialCommand), SpecialCommand::type(), header->dejavu(), request); // echo back to indicate success
            }
            break;

            case SPECIAL_COMMAND_CONTINUE_SWITCH_EPOCH:
            {
                epochTransitionCleanMemoryFlag = 1;
                enqueueResponse(peer, sizeof(SpecialCommand), SpecialCommand::type(), header->dejavu(), request); // echo back to indicate success
            }
            break;

            case SPECIAL_COMMAND_SET_CONSOLE_LOGGING_MODE:
            {
                const auto* _request = header->getPayload<SpecialCommandSetConsoleLoggingModeRequestAndResponse>();
                consoleLoggingLevel = _request->loggingMode;
                enqueueResponse(peer, sizeof(SpecialCommandSetConsoleLoggingModeRequestAndResponse), SpecialCommand::type(), header->dejavu(), _request);
            }
            break;

            case SPECIAL_COMMAND_SAVE_SNAPSHOT:
            {
                SpecialCommandSaveSnapshotRequestAndResponse response;
                response.everIncreasingNonceAndCommandType = request->everIncreasingNonceAndCommandType;
                response.status = SpecialCommandSaveSnapshotRequestAndResponse::UNKNOWN_FAILURE;
                response.currentTick = 0;

#if TICK_STORAGE_AUTOSAVE_MODE
                if (requestPersistingNodeState)
                {
                    response.status = SpecialCommandSaveSnapshotRequestAndResponse::SAVING_IN_PROGRESS;
                }
                else
                {
                    ATOMIC_STORE32(requestPersistingNodeState, 1);
                    response.currentTick = system.tick;
                    response.status = SpecialCommandSaveSnapshotRequestAndResponse::SAVING_TRIGGERED;
                }
#else
                response.status = SpecialCommandSaveSnapshotRequestAndResponse::REMOTE_SAVE_MODE_DISABLED;
#endif
                enqueueResponse(peer, sizeof(SpecialCommandSaveSnapshotRequestAndResponse), SpecialCommand::type(), header->dejavu(), &response);
            }
            break;

            case SPECIAL_COMMAND_SET_EXECUTION_FEE_MULTIPLIER:
            {
                const auto* _request = header->getPayload<SpecialCommandExecutionFeeMultiplierRequestAndResponse>();
                executionTimeMultiplierNumerator = _request->multiplierNumerator;
                executionTimeMultiplierDenominator = _request->multiplierDenominator;
                enqueueResponse(peer, sizeof(SpecialCommandExecutionFeeMultiplierRequestAndResponse), SpecialCommand::type(), header->dejavu(), _request);
            }
            break;

            case SPECIAL_COMMAND_GET_EXECUTION_FEE_MULTIPLIER:
            {
                SpecialCommandExecutionFeeMultiplierRequestAndResponse response;
                response.everIncreasingNonceAndCommandType = request->everIncreasingNonceAndCommandType;
                response.multiplierNumerator = executionTimeMultiplierNumerator;
                response.multiplierDenominator = executionTimeMultiplierDenominator;
                enqueueResponse(peer, sizeof(SpecialCommandExecutionFeeMultiplierRequestAndResponse), SpecialCommand::type(), header->dejavu(), &response);
            }
            break;

            }
        }
    }
}

static void processOracleMachineReply(Peer* peer, RequestResponseHeader* header)
{
    // Ignore message from non oracle machine node
    if (!peer->isOracleMachineNode())
    {
        return;
    }

    auto* msg = header->getPayload<OracleMachineReply>();
    if (header->size() >= sizeof(RequestResponseHeader) + sizeof(OracleMachineReply))
    {
        oracleEngine.processOracleMachineReply(msg, header->getPayloadSize());
        peer->lastOMActivityTime = __rdtsc();
    }
}

// a tracker to detect if a thread is crashed
static void checkinTime(unsigned long long processorNumber)
{
    threadTimeCheckin[processorNumber].second = utcTime.Second;
    threadTimeCheckin[processorNumber].minute = utcTime.Minute;
    threadTimeCheckin[processorNumber].hour = utcTime.Hour;
    threadTimeCheckin[processorNumber].day = utcTime.Day;
}

static void setNewMiningSeed()
{
    score->initMiningData(spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1]);
}

// resetPhase: if true, force a mining-seed rotation even when not at the regular rotation boundary.
static void checkAndSwitchMiningPhase(short tickEpoch, TimeDate tickDate, bool resetPhase)
{
    // One shared random2 pool per epoch, the mining seed is set once at epoch begin (from the epoch-start
    // spectrum digest) and stays fixed for the whole epoch
    if (resetPhase)
    {
        setNewMiningSeed();
        antColonyBeginEpoch();
    }

    // Roll DOGE per-phase stats at broadcast-cycle boundaries (display only).
    if (getTickInDogeBroadcastCycle() == 0)
    {
        gDogeMiningStats.phaseResetAndEpochAccumulate();
    }
}

// Updates the global numberTickTransactions based on the tick data in the tick storage.
static void updateNumberOfTickTransactions()
{
    const unsigned int tickIndex = ts.tickToIndexCurrentEpoch(system.tick);
    
    ts.tickData.acquireLock();
    if (ts.tickData[tickIndex].epoch == 0 || ts.tickData[tickIndex].epoch == INVALIDATED_TICK_DATA)
    {
        numberTickTransactions = -1;
    }
    else
    {
        numberTickTransactions = 0;
        for (unsigned int transactionIndex = 0; transactionIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; transactionIndex++)
        {
            if (!isZero(ts.tickData[tickIndex].transactionDigests[transactionIndex]))
            {
                numberTickTransactions++;
            }
        }
    }
    ts.tickData.releaseLock();
}

// Disabling the optimizer for requestProcessor() is a workaround introduced to solve an issue
// that has been observed in testnets/2024-11-23-release-227-qvault.
// In this test, the processors calling requestProcessor() were stuck before entering the function.
// Probably, this was caused by a bug in the optimizer, because disabling the optimizer solved the
// problem.
OPTIMIZE_OFF()
static void requestProcessor(void* ProcedureArgument)
{
    enableAVX();

    const unsigned long long processorNumber = getRunningProcessorID();

    Processor* processor = (Processor*)ProcedureArgument;
    RequestResponseHeader* header = (RequestResponseHeader*)processor->buffer;
    while (!shutDownNode)
    {
        checkinTime(processorNumber);
        // in epoch transition, wait here
        if (epochTransitionState)
        {
            _InterlockedIncrement(&epochTransitionWaitingRequestProcessors);
            BEGIN_WAIT_WHILE(epochTransitionState)
            {
                {
                    // to avoid potential overflow: consume the queue without processing requests
                    ACQUIRE(requestQueueTailLock);
                    if (requestQueueElementTail == requestQueueElementHead)
                    {
                        RELEASE(requestQueueTailLock);
                    }
                    else
                    {
                        {
                            RequestResponseHeader* requestHeader = (RequestResponseHeader*)&requestQueueBuffer[requestQueueElements[requestQueueElementTail].offset];
                            copyMem(header, requestHeader, requestHeader->size());
                            requestQueueBufferTail += requestHeader->size();
                        }

                        Peer* peer = requestQueueElements[requestQueueElementTail].peer;

                        if (requestQueueBufferTail > REQUEST_QUEUE_BUFFER_SIZE - BUFFER_SIZE)
                        {
                            requestQueueBufferTail = 0;
                        }
                        requestQueueElementTail++;
                        RELEASE(requestQueueTailLock);
                    }
                }
            }
            END_WAIT_WHILE();
            _InterlockedDecrement(&epochTransitionWaitingRequestProcessors);
        }

#if USE_PARALLEL_SIGN_VOTES
        // Pull pending signTickVote tasks dispatched by broadcastTickVotes().
        // Cheap fast-path when nothing pending, otherwise loop until pool empty.
        while (parallelSignVotes.tryProcessOne())
        {
        }
#endif
#if USE_PARALLEL_K12_LEAVES
        // Hash K12 leaves of large contract states dispatched by getComputerDigest().
        while (parallelK12Leaves.tryProcessOne())
        {
        }
#endif

        // try to compute a solution if any is queued and this thread is assigned to compute solution
        if (solutionProcessorFlags[processorNumber])
        {
            PROFILE_NAMED_SCOPE("requestProcessor(): solution processing");
            score->tryProcessOneTask(processorNumber);
        }
        
        if (requestQueueElementTail == requestQueueElementHead)
        {
            _mm_pause();
        }
        else
        {
            ACQUIRE(requestQueueTailLock);

            if (requestQueueElementTail == requestQueueElementHead)
            {
                RELEASE(requestQueueTailLock);
            }
            else
            {
                PROFILE_NAMED_SCOPE("requestProcessor(): request processing");
                const unsigned long long beginningTick = __rdtsc();

                {
                    RequestResponseHeader* requestHeader = (RequestResponseHeader*)&requestQueueBuffer[requestQueueElements[requestQueueElementTail].offset];
                    copyMem(header, requestHeader, requestHeader->size());
                    requestQueueBufferTail += requestHeader->size();
                }

                Peer* peer = requestQueueElements[requestQueueElementTail].peer;

                if (requestQueueBufferTail > REQUEST_QUEUE_BUFFER_SIZE - BUFFER_SIZE)
                {
                    requestQueueBufferTail = 0;
                }
                requestQueueElementTail++;

                RELEASE(requestQueueTailLock);
                switch (header->type())
                {
                case ExchangePublicPeers::type():
                {
                    processExchangePublicPeers(peer, header);
                }
                break;

                case BroadcastMessage::type():
                {
                    processBroadcastMessage(processorNumber, header);
                }
                break;

                case BroadcastComputors::type():
                {
                    processBroadcastComputors(peer, header);
                }
                break;

                case BroadcastTick::type():
                {
                    processBroadcastTick(peer, header);
                }
                break;

                case BroadcastFutureTickData::type():
                {
                    processBroadcastFutureTickData(peer, header);
                }
                break;

                case BROADCAST_TRANSACTION:
                {
                    processBroadcastTransaction(peer, header, processorNumber);
                }
                break;

                case RequestComputors::type():
                {
                    processRequestComputors(peer, header);
                }
                break;

                case RequestQuorumTick::type():
                {
                    processRequestQuorumTick(peer, header);
                }
                break;

                case RequestTickData::type():
                {
                    processRequestTickData(peer, header);
                }
                break;

                case RequestTickTransactions::type():
                {
                    processRequestTickTransactions(peer, header);
                }
                break;

                case RequestTransactionInfo::type():
                {
                    processRequestTransactionInfo(peer, header);
                }
                break;

                case RequestCurrentTickInfo::type():
                {
                    processRequestCurrentTickInfo(peer, header);
                }
                break;

                case RespondCurrentTickInfo::type():
                {
                    processResponseCurrentTickInfo(peer, header);
                }
                break;

                case RequestEntity::type():
                {
                    processRequestEntity(peer, header);
                }
                break;

                case RequestActiveIPOs::type():
                {
                    processRequestActiveIPOs(peer, header);
                }
                break;

                case RequestContractIPO::type():
                {
                    processRequestContractIPO(peer, header);
                }
                break;

                case RequestIssuedAssets::type():
                {
                    processRequestIssuedAssets(peer, header);
                }
                break;

                case RequestOwnedAssets::type():
                {
                    processRequestOwnedAssets(peer, header);
                }
                break;

                case RequestPossessedAssets::type():
                {
                    processRequestPossessedAssets(peer, header);
                }
                break;

                case RequestContractFunction::type():
                {
                    processRequestContractFunction(peer, processorNumber, header);
                }
                break;

                case RequestLog::type():
                {
                    logger.processRequestLog(processorNumber, peer, header);
                }
                break;

                case RequestLogIdRangeFromTx::type():
                {
                    logger.processRequestTxLogInfo(processorNumber, peer, header);
                }
                break;

                case RequestAllLogIdRangesFromTick::type():
                {
                    logger.processRequestTickTxLogInfo(processorNumber, peer, header);
                }
                break;

                case RequestPruningLog::type():
                {
                    logger.processRequestPrunePageFile(peer, header);
                }
                break;

                case RequestLogStateDigest::type():
                {
                    logger.processRequestGetLogDigest(peer, header);
                }
                break;

                case RequestSystemInfo::type():
                {
                    processRequestSystemInfo(peer, header);
                }
                break;

                case RequestRevenueData::type():
                {
                    processRequestRevenueData(processorNumber, peer, header);
                }
                break;

                case RequestPriceSeries::type():
                {
                    processRequestPriceSeries(processorNumber, peer, header);
                }
                break;

                case RequestBpp9000TaskData::type():
                {
                    processRequestBpp9000TaskData(processorNumber, peer, header);
                }
                break;

                case RequestAssets::type():
                {
                    processRequestAssets(peer, header);
                }
                break;

                case CustomQubicMiningTask::type():
                {
                    processBroadcastCustomMiningTask(header);
                }
                break;

                case CustomQubicMiningSolution::type():
                {
                    processBroadcastCustomMiningSolution(header);
                }
                break;

                case SpecialCommand::type():
                {
                    processSpecialCommand(processorNumber, peer, header);
                }
                break;

                case OracleMachineReply::type():
                {
                    processOracleMachineReply(peer, header);
                }
                break;

                case RequestOracleData::type():
                {
                    oracleEngine.processRequestOracleData(peer, header);
                }
                break;

                case RequestPredictionPhase::type():
                {
                    processRequestPredictionPhase(peer, header);
                }
                break;

                case RequestPredictionIdentity::type():
                {
                    processRequestPredictionIdentity(peer, header);
                }
                break;

                case RequestAntEpochContext::type():
                {
                    processRequestAntEpochContext(peer, header);
                }
                break;

                case RequestAntIdentityTree::type():
                {
                    processRequestAntIdentityTree(processorNumber, peer, header);
                }
                break;

                case RequestAntParentAnn::type():
                {
                    processRequestAntParentAnn(processorNumber, peer, header);
                }
                break;

#if ADDON_TX_STATUS_REQUEST
                /* qli: process RequestTxStatus message */
                case RequestTxStatus::type():
                {
                    processRequestConfirmedTx(processorNumber, peer, header);
                }
                break;
#endif

                }

                queueProcessingNumerator += __rdtsc() - beginningTick;
                queueProcessingDenominator++;

                _InterlockedIncrement64(&numberOfProcessedRequests);
            }
        }
    }
}
OPTIMIZE_ON()

static void contractProcessor(void*)
{
    enableAVX();

    PROFILE_SCOPE();

    const unsigned long long processorNumber = getRunningProcessorID();

    unsigned int executedContractIndex;
    switch (contractProcessorPhase)
    {
    case INITIALIZE:
    {
        for (executedContractIndex = 1; executedContractIndex < contractCount; executedContractIndex++)
        {
            if (system.epoch == contractDescriptions[executedContractIndex].constructionEpoch
                && system.epoch < contractDescriptions[executedContractIndex].destructionEpoch)
            {
                // INITIALIZE is called right after IPO, hence no check for executionFeeReserve is needed.
                // A failed IPO is indicated by a contractError and INITIALIZE is not executed.

                // Check if contract is in an error state
                if (contractError[executedContractIndex] != NoContractError)
                {
                    // Skip execution - contract is in error state
                    continue;
                }

                setMem(contractStates[executedContractIndex], contractDescriptions[executedContractIndex].stateSize, 0);
                __markContractStateDirty(executedContractIndex);
                QpiContextSystemProcedureCall qpiContext(executedContractIndex, INITIALIZE);
                qpiContext.call();
            }
        }
    }
    break;

    case BEGIN_EPOCH:
    {
        for (executedContractIndex = 1; executedContractIndex < contractCount; executedContractIndex++)
        {
            if (system.epoch >= contractDescriptions[executedContractIndex].constructionEpoch
                && system.epoch < contractDescriptions[executedContractIndex].destructionEpoch)
            {
                // BEGIN_EPOCH runs even with a non-positive executionFeeReserve
                // to keep SC in a valid state.

                // Check if contract is in an error state
                if (contractError[executedContractIndex] != NoContractError)
                {
                    // Skip execution - contract is in error state
                    continue;
                }

                QpiContextSystemProcedureCall qpiContext(executedContractIndex, BEGIN_EPOCH);
                qpiContext.call();
            }
        }
    }
    break;

    case BEGIN_TICK:
    {
        for (executedContractIndex = 1; executedContractIndex < contractCount; executedContractIndex++)
        {
            if (system.epoch >= contractDescriptions[executedContractIndex].constructionEpoch
                && system.epoch < contractDescriptions[executedContractIndex].destructionEpoch)
            {
                // Check if contract has sufficient execution fee reserve before executing
                if (getContractFeeReserve(executedContractIndex) <= 0)
                {
                    // Skip execution - contract has insufficient fees
                    continue;
                }
                // Check if contract is in an error state
                if (contractError[executedContractIndex] != NoContractError)
                {
                    // Skip execution - contract is in error state
                    continue;
                }

                QpiContextSystemProcedureCall qpiContext(executedContractIndex, BEGIN_TICK);
                qpiContext.call();
            }
        }
    }
    break;

    case END_TICK:
    {
        for (executedContractIndex = contractCount; executedContractIndex-- > 1; )
        {
            if (system.epoch >= contractDescriptions[executedContractIndex].constructionEpoch
                && system.epoch < contractDescriptions[executedContractIndex].destructionEpoch)
            {
                // Check if contract has sufficient execution fee reserve before executing
                if (getContractFeeReserve(executedContractIndex) <= 0)
                {
                    // Skip execution - contract has insufficient fees
                    continue;
                }
                // Check if contract is in an error state
                if (contractError[executedContractIndex] != NoContractError)
                {
                    // Skip execution - contract is in error state
                    continue;
                }

                QpiContextSystemProcedureCall qpiContext(executedContractIndex, END_TICK);
                qpiContext.call();
            }
        }
    }
    break;

    case END_EPOCH:
    {
        for (executedContractIndex = contractCount; executedContractIndex-- > 1; )
        {
            if (system.epoch >= contractDescriptions[executedContractIndex].constructionEpoch
                && system.epoch < contractDescriptions[executedContractIndex].destructionEpoch)
            {
                // END_EPOCH runs even with a non-positive executionFeeReserve
                // to keep SC in a valid state.

                // Check if contract is in an error state
                if (contractError[executedContractIndex] != NoContractError)
                {
                    // Skip execution - contract is in error state
                    continue;
                }

                QpiContextSystemProcedureCall qpiContext(executedContractIndex, END_EPOCH);
                qpiContext.call();
            }
        }
    }
    break;

    // TODO: rename to invoke (with option to have amount)
    case USER_PROCEDURE_CALL:
    case POST_INCOMING_TRANSFER:
    {
        const Transaction* transaction = contractProcessorTransaction;
        ASSERT(transaction && transaction->checkValidity());

        ASSERT(transaction->destinationPublicKey.m256i_u64[0] < contractCount);
        ASSERT(transaction->destinationPublicKey.m256i_u64[1] == 0);
        ASSERT(transaction->destinationPublicKey.m256i_u64[2] == 0);
        ASSERT(transaction->destinationPublicKey.m256i_u64[3] == 0);

        unsigned int contractIndex = (unsigned int)transaction->destinationPublicKey.m256i_u64[0];
        ASSERT(system.epoch >= contractDescriptions[contractIndex].constructionEpoch);
        ASSERT(system.epoch < contractDescriptions[contractIndex].destructionEpoch);

        if (transaction->amount > 0 && contractSystemProcedures[contractIndex][POST_INCOMING_TRANSFER])
        {
            // Run callback system procedure POST_INCOMING_TRANSFER
            const unsigned char type = contractProcessorPostIncomingTransferType;
            if (contractProcessorPhase == USER_PROCEDURE_CALL)
            {
                ASSERT(type == QPI::TransferType::procedureTransaction);
            }
            else
            {
                ASSERT(
                    type == QPI::TransferType::standardTransaction
                    || type == QPI::TransferType::revenueDonation
                    || type == QPI::TransferType::ipoBidRefund
                );
            }

            QpiContextSystemProcedureCall qpiContext(contractIndex, POST_INCOMING_TRANSFER);
            QPI::PostIncomingTransfer_input input{ transaction->sourcePublicKey, transaction->amount, type };
            qpiContext.call(input);
        }

        if (contractProcessorPhase == USER_PROCEDURE_CALL)
        {
            // Run user procedure
            ASSERT(contractUserProcedures[contractIndex][transaction->inputType]);

            QpiContextUserProcedureCall qpiContext(contractIndex, transaction->sourcePublicKey, transaction->amount);
            qpiContext.call(transaction->inputType, transaction->inputPtr(), transaction->inputSize);

            if (contractActionTracker.getOverallQuTransferBalance(transaction->sourcePublicKey) == 0)
                contractProcessorTransactionMoneyflew = 0;
            else
                contractProcessorTransactionMoneyflew = 1;
        }

        contractProcessorTransaction = 0;
    }
    break;

    case USER_PROCEDURE_NOTIFICATION_CALL:
    {
        const auto* notification = contractProcessorUserProcedureNotificationProc;
        ASSERT(notification && notification->procedure);
        ASSERT(notification->inputSize <= MAX_INPUT_SIZE);
        ASSERT(notification->localsSize <= MAX_SIZE_OF_CONTRACT_LOCALS);
        ASSERT(contractProcessorUserProcedureNotificationInput);

        QpiContextUserProcedureNotificationCall qpiContext(*notification);
        qpiContext.call(contractProcessorUserProcedureNotificationInput);

        contractProcessorUserProcedureNotificationProc = 0;
        contractProcessorUserProcedureNotificationInput = 0;
    }
    break;
    }

    if (!isVirtualMachine)
    {
        // at the moment, this can only apply on BM
        // Set state to inactive, signaling end of contractProcessor() execution before contractProcessorShutdownCallback()
        // for reducing waiting time in tick processor.
        contractProcessorState = 0;
    }
}

// Notify dest of incoming transfer if dest is a contract.
// CAUTION: Cannot be called from contract processor or main processor! If called from QPI functions, it will get stuck.
static void notifyContractOfIncomingTransfer(const m256i& source, const m256i& dest, long long amount, unsigned char type)
{
    // Only notify if amount > 0 and dest is contract
    if (amount <= 0 || !isPublicKeyOfContract(dest))
        return;

    // Also don't run contract processor if the callback isn't implemented in the dest contract
    if (!contractSystemProcedures[dest.u64._0][POST_INCOMING_TRANSFER])
        return;

    ASSERT(type == QPI::TransferType::revenueDonation || type == QPI::TransferType::ipoBidRefund);

    // Caution: Transaction has no signature, because it is a pseudo-transaction just used to hand over information to
    // the contract processor.
    Transaction tx;
    tx.sourcePublicKey = source;
    tx.destinationPublicKey = dest;
    tx.amount = amount;
    tx.tick = system.tick;
    tx.inputType = 0;
    tx.inputSize = 0;

    contractProcessorTransaction = &tx;
    contractProcessorPostIncomingTransferType = type;
    contractProcessorPhase = POST_INCOMING_TRANSFER;
    contractProcessorState = 1;
    WAIT_WHILE(contractProcessorState);
}


static void processTickTransactionContractIPO(const Transaction* transaction, const int spectrumIndex, const unsigned int contractIndex)
{
    PROFILE_SCOPE();

    ASSERT(nextTickData.epoch == system.epoch);
    ASSERT(transaction != nullptr);
    ASSERT(transaction->checkValidity());
    ASSERT(transaction->tick == system.tick);
    ASSERT(!transaction->amount && transaction->inputSize == sizeof(ContractIPOBid));
    ASSERT(spectrumIndex >= 0);
    ASSERT(contractIndex < contractCount);
    ASSERT(system.epoch == (contractDescriptions[contractIndex].constructionEpoch - 1));

    ContractIPOBid* contractIPOBid = (ContractIPOBid*)transaction->inputPtr();
    bidInContractIPO(contractIPOBid->price, contractIPOBid->quantity, transaction->sourcePublicKey, spectrumIndex, contractIndex);
}

// Return if money flew
static bool processTickTransactionContractProcedure(const Transaction* transaction, const int spectrumIndex, const unsigned int contractIndex)
{
    PROFILE_SCOPE();

    ASSERT(nextTickData.epoch == system.epoch);
    ASSERT(transaction != nullptr);
    ASSERT(transaction->checkValidity());
    ASSERT(transaction->tick == system.tick);
    ASSERT(spectrumIndex >= 0);
    ASSERT(contractIndex < contractCount);
    ASSERT(system.epoch >= contractDescriptions[contractIndex].constructionEpoch);
    ASSERT(system.epoch < contractDescriptions[contractIndex].destructionEpoch);

    if (contractUserProcedures[contractIndex][transaction->inputType])
    {
        // Run user procedure call of transaction in contract processor
        // and wait for completion
        // With USER_PROCEDURE_CALL, contract processor also notifies the contract
        // of the incoming transfer if the invocation reward = amount > 0.
        contractProcessorTransaction = transaction;
        contractProcessorPostIncomingTransferType = QPI::TransferType::procedureTransaction;
        contractProcessorPhase = USER_PROCEDURE_CALL;
        contractProcessorState = 1;
        WAIT_WHILE(contractProcessorState);

        return contractProcessorTransactionMoneyflew;
    }
    else if (transaction->amount > 0)
    {
        // Transaction sending qu to contract without invoking registered user procedure:
        // Run POST_INCOMING_TRANSFER notification in contract processor and wait for completion.
        contractProcessorTransaction = transaction;
        contractProcessorPostIncomingTransferType = QPI::TransferType::standardTransaction;
        contractProcessorPhase = POST_INCOMING_TRANSFER;
        contractProcessorState = 1;
        WAIT_WHILE(contractProcessorState);
    }

    // if transaction tries to invoke non-registered procedure, transaction amount is not reimbursed
    return transaction->amount > 0;
}

// Ranking order of miners and competitors: the smaller prediction key ranks first, so a miner that competes for a
// seat ranks before every one that does not, and on equal key the earlier entry in the prediction queue ranks first.
// The score does not count. Returns true if entry A ranks below entry B.
static bool ranksBelow(unsigned int predictionKeyA, unsigned long long entryOrderA,
    unsigned int predictionKeyB, unsigned long long entryOrderB)
{
    if (predictionKeyA != predictionKeyB)
    {
        return predictionKeyA > predictionKeyB;
    }
    return entryOrderA > entryOrderB;
}

// Tick-processor only. The score of an entry only ever improves and is kept for display. The entry's prediction key
// and entry order become the given ones, better or worse.
static void updateMinerRankingAndFutureComputors(
    const m256i& sourcePublicKey,
    unsigned int newScore,
    unsigned int newPredictionKey,
    unsigned long long newEntryOrder)
{
    ACQUIRE(minerScoreArrayLock);
    bool minerEntryChanged = false;
    unsigned int minerIndex;
    for (minerIndex = 0; minerIndex < numberOfMiners; minerIndex++)
    {
        if (sourcePublicKey == minerPublicKeys[minerIndex])
        {
            if (newScore < minerScores[minerIndex])
            {
                minerScores[minerIndex] = newScore;
            }
            if (minerPredictionKeys[minerIndex] != newPredictionKey || minerEntryOrders[minerIndex] != newEntryOrder)
            {
                minerPredictionKeys[minerIndex] = newPredictionKey;
                minerEntryOrders[minerIndex] = newEntryOrder;
                minerEntryChanged = true;
            }

            break;
        }
    }
    if (minerIndex == numberOfMiners)
    {
        if (numberOfMiners < MAX_NUMBER_OF_MINERS)
        {
            minerPublicKeys[numberOfMiners] = sourcePublicKey;
            minerEntryOrders[numberOfMiners] = newEntryOrder;
            minerPredictionKeys[numberOfMiners] = newPredictionKey;
            minerScores[numberOfMiners++] = newScore;
            minerEntryChanged = true;
        }
        else
        {
            // The table is full. Entries beyond the computor block are kept sorted, so the
            // worst-ranked one sits at the end and is replaced only if the newcomer outranks it.
            const unsigned int worstIndex = numberOfMiners - 1;
            if (ranksBelow(minerPredictionKeys[worstIndex], minerEntryOrders[worstIndex], newPredictionKey, newEntryOrder))
            {
                minerPublicKeys[worstIndex] = sourcePublicKey;
                minerPredictionKeys[worstIndex] = newPredictionKey;
                minerScores[worstIndex] = newScore;
                minerEntryOrders[worstIndex] = newEntryOrder;
                minerIndex = worstIndex;
                minerEntryChanged = true;
            }
        }
    }

    if (minerEntryChanged)
    {
        const m256i tmpPublicKey = minerPublicKeys[minerIndex];
        const unsigned int tmpScore = minerScores[minerIndex];
        const unsigned int tmpPredictionKey = minerPredictionKeys[minerIndex];
        const unsigned long long tmpEntryOrder = minerEntryOrders[minerIndex];
        while (minerIndex > (unsigned int)(minerIndex < NUMBER_OF_COMPUTORS ? 0 : NUMBER_OF_COMPUTORS)
            && ranksBelow(minerPredictionKeys[minerIndex - 1], minerEntryOrders[minerIndex - 1],
                minerPredictionKeys[minerIndex], minerEntryOrders[minerIndex]))
        {
            minerPublicKeys[minerIndex] = minerPublicKeys[minerIndex - 1];
            minerScores[minerIndex] = minerScores[minerIndex - 1];
            minerPredictionKeys[minerIndex] = minerPredictionKeys[minerIndex - 1];
            minerEntryOrders[minerIndex] = minerEntryOrders[minerIndex - 1];
            minerPublicKeys[--minerIndex] = tmpPublicKey;
            minerScores[minerIndex] = tmpScore;
            minerPredictionKeys[minerIndex] = tmpPredictionKey;
            minerEntryOrders[minerIndex] = tmpEntryOrder;
        }
        // A prediction key can get worse, so the entry may also have to move towards the end of its block.
        const unsigned int lastIndexOfBlock = (minerIndex < NUMBER_OF_COMPUTORS ? NUMBER_OF_COMPUTORS : numberOfMiners) - 1;
        while (minerIndex < lastIndexOfBlock
            && ranksBelow(minerPredictionKeys[minerIndex], minerEntryOrders[minerIndex],
                minerPredictionKeys[minerIndex + 1], minerEntryOrders[minerIndex + 1]))
        {
            minerPublicKeys[minerIndex] = minerPublicKeys[minerIndex + 1];
            minerScores[minerIndex] = minerScores[minerIndex + 1];
            minerPredictionKeys[minerIndex] = minerPredictionKeys[minerIndex + 1];
            minerEntryOrders[minerIndex] = minerEntryOrders[minerIndex + 1];
            minerIndex++;
            minerPublicKeys[minerIndex] = tmpPublicKey;
            minerScores[minerIndex] = tmpScore;
            minerPredictionKeys[minerIndex] = tmpPredictionKey;
            minerEntryOrders[minerIndex] = tmpEntryOrder;
        }
    }

    // combine 225 worst current computors with 225 best candidates
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS - QUORUM; i++)
    {
        competitorPublicKeys[i] = minerPublicKeys[QUORUM + i];
        competitorScores[i] = minerScores[QUORUM + i];
        competitorPredictionKeys[i] = minerPredictionKeys[QUORUM + i];
        competitorEntryOrders[i] = minerEntryOrders[QUORUM + i];
        competitorComputorStatuses[i] = true;

        if (NUMBER_OF_COMPUTORS + i < numberOfMiners)
        {
            competitorPublicKeys[i + (NUMBER_OF_COMPUTORS - QUORUM)] = minerPublicKeys[NUMBER_OF_COMPUTORS + i];
            competitorScores[i + (NUMBER_OF_COMPUTORS - QUORUM)] = minerScores[NUMBER_OF_COMPUTORS + i];
            competitorPredictionKeys[i + (NUMBER_OF_COMPUTORS - QUORUM)] = minerPredictionKeys[NUMBER_OF_COMPUTORS + i];
            competitorEntryOrders[i + (NUMBER_OF_COMPUTORS - QUORUM)] = minerEntryOrders[NUMBER_OF_COMPUTORS + i];
        }
        else
        {
            competitorScores[i + (NUMBER_OF_COMPUTORS - QUORUM)] = NO_MINER_SCORE;
            competitorPredictionKeys[i + (NUMBER_OF_COMPUTORS - QUORUM)] = PREDICTION_NO_RANKING_KEY;
            competitorEntryOrders[i + (NUMBER_OF_COMPUTORS - QUORUM)] = NO_ENTRY_ORDER;
        }
        competitorComputorStatuses[i + (NUMBER_OF_COMPUTORS - QUORUM)] = false;
    }
    RELEASE(minerScoreArrayLock);

    // Both halves are sorted: the computor block and the candidate block of the miner ranking stay sorted, and the
    // filler entries rank below every candidate. Merging the halves sorts the list -> top 225 have computors and
    // candidates which are the best from that subset. Of a computor and a candidate that rank equal, the computor
    // comes first.
    copyMem(worstComputorPublicKeys, competitorPublicKeys, sizeof(worstComputorPublicKeys));
    copyMem(worstComputorScores, competitorScores, sizeof(worstComputorScores));
    copyMem(worstComputorPredictionKeys, competitorPredictionKeys, sizeof(worstComputorPredictionKeys));
    copyMem(worstComputorEntryOrders, competitorEntryOrders, sizeof(worstComputorEntryOrders));
    unsigned int computorPosition = 0;
    unsigned int candidatePosition = NUMBER_OF_COMPUTORS - QUORUM;
    for (unsigned int i = 0; i < (NUMBER_OF_COMPUTORS - QUORUM) * 2; i++)
    {
        bool takeCandidate = (computorPosition == NUMBER_OF_COMPUTORS - QUORUM);
        if (!takeCandidate && candidatePosition < (NUMBER_OF_COMPUTORS - QUORUM) * 2)
        {
            takeCandidate = ranksBelow(worstComputorPredictionKeys[computorPosition], worstComputorEntryOrders[computorPosition],
                competitorPredictionKeys[candidatePosition], competitorEntryOrders[candidatePosition]);
        }
        if (takeCandidate)
        {
            competitorPublicKeys[i] = competitorPublicKeys[candidatePosition];
            competitorScores[i] = competitorScores[candidatePosition];
            competitorPredictionKeys[i] = competitorPredictionKeys[candidatePosition];
            competitorEntryOrders[i] = competitorEntryOrders[candidatePosition];
            competitorComputorStatuses[i] = false;
            candidatePosition++;
        }
        else
        {
            competitorPublicKeys[i] = worstComputorPublicKeys[computorPosition];
            competitorScores[i] = worstComputorScores[computorPosition];
            competitorPredictionKeys[i] = worstComputorPredictionKeys[computorPosition];
            competitorEntryOrders[i] = worstComputorEntryOrders[computorPosition];
            competitorComputorStatuses[i] = true;
            computorPosition++;
        }
    }

    minimumComputorScore = competitorScores[NUMBER_OF_COMPUTORS - QUORUM - 1];

    unsigned char candidateCounter = 0;
    for (unsigned int i = 0; i < (NUMBER_OF_COMPUTORS - QUORUM) * 2; i++)
    {
        if (!competitorComputorStatuses[i])
        {
            minimumCandidateScore = competitorScores[i];
            candidateCounter++;
        }
    }
    if (candidateCounter < NUMBER_OF_COMPUTORS - QUORUM)
    {
        minimumCandidateScore = minimumComputorScore;
    }

    ACQUIRE(minerScoreArrayLock);
    for (unsigned int i = 0; i < QUORUM; i++)
    {
        system.futureComputors[i] = minerPublicKeys[i];
    }
    RELEASE(minerScoreArrayLock);

    for (unsigned int i = QUORUM; i < NUMBER_OF_COMPUTORS; i++)
    {
        system.futureComputors[i] = competitorPublicKeys[i - QUORUM];
    }
}

// Seat key and entry order of an identity: those of its entry in the prediction queue, else those of a miner without one.
static void getSeatKeyAndEntryOrder(const m256i& publicKey, unsigned int& seatKey, unsigned long long& entryOrder)
{
    seatKey = PREDICTION_NO_RANKING_KEY;
    entryOrder = (computorIndex(publicKey) >= 0) ? 0 : NO_ENTRY_ORDER;
    ACQUIRE(gPredictionPhaseLock);
    const int index = gPredictionPhase.find(publicKey);
    if (index >= 0)
    {
        seatKey = PredictionPhase::seatKey(gPredictionPhase.entries[index]);
        entryOrder = PredictionPhase::entryOrder(gPredictionPhase.entries[index]);
    }
    RELEASE(gPredictionPhaseLock);
}

// Tick processor only. The digest kept by the last PredictionPhase::updateFoldedDigest() enters the mining digest.
static void foldPredictionDigest()
{
    resourceTestingDigest ^= gPredictionPhase.foldedDigest;
    KangarooTwelve(&resourceTestingDigest, sizeof(resourceTestingDigest), &resourceTestingDigest, sizeof(resourceTestingDigest));
}

// Tick processor only. The epoch has switched and the switch enters the mining digest. No ranking entry
// changes here: no hour is counted yet.
static void applyPredictionSwitch()
{
    foldPredictionDigest();

    PredictionSwitchLogMessage logMsg;
    logMsg._type = CUSTOM_MESSAGE_PREDICTION_SWITCH;
    logMsg.computorsQualified = gPredictionPhase.computorsQualified;
    logMsg.firstHour = gPredictionPhase.switchFirstHour;
    logger.logCustomMessage(logMsg);
}

// Time the prediction rules use for the tick that executes tickData: the later of the tick time and the
// time stamp of tickData. The tick time alone is the stamp of the tick data before it.
static bool getPredictionTickTimeMs(const TickData& tickData, long long& nowMs)
{
    if (!btcFeedTimeToMs(QPI::DateAndTime::now(), nowMs))
    {
        return false;
    }
    if (tickData.epoch == system.epoch)
    {
        const QPI::DateAndTime stamp((unsigned int)tickData.year + 2000U, tickData.month, tickData.day,
            tickData.hour, tickData.minute, tickData.second, tickData.millisecond);
        long long stampMs = 0;
        if (btcFeedTimeToMs(stamp, stampMs))
        {
            nowMs = PredictionPhase::laterTimeMs(nowMs, stampMs);
        }
    }
    return true;
}

// An hour closes when its deadline has passed: no later solution can change its answers.
// Logs the final answers of every hour that closes in this tick. Tick processor only, before the tick's transactions.
static void closePredictionHours()
{
    long long nowMs = 0;
    if (!getPredictionTickTimeMs(nextTickData, nowMs))
    {
        return;
    }
    const unsigned int baseHour = gBtcPriceFeed.image.baseHour;
    unsigned int hour = 0;
    while (gPredictionPhase.closeNextHour(nowMs, hour))
    {
        if (hour <= baseHour || hour - baseHour > PREDICTION_MAX_HOURS)
        {
            continue;
        }
        for (unsigned int i = 0; i < gPredictionPhase.count; i++)
        {
            const PredictionEntry& entry = gPredictionPhase.entries[i];
            if (gPredictionPhase.participatesIn(entry, hour))
            {
                PredictionAnswerLogMessage logMsg;
                logMsg._type = CUSTOM_MESSAGE_PREDICTION_ANSWER;
                logMsg.publicKey = entry.publicKey;
                logMsg.hour = hour;
                logMsg.solutionTick = entry.solutionTick;
                logMsg.solutionIndexInTick = entry.solutionIndexInTick;
                logMsg.answer = entry.answers[hour - baseHour - 1];
                logger.logCustomMessage(logMsg);
            }
        }
    }
}

// The price of an hour has arrived: its target is up or down against the hour before.
// Checks every answer for the hour against the target and updates each identity's counts, the ranking and the mining digest.
// A filled hour has no price of its own and is counted for nobody. Tick processor only.
static void applyPredictionTarget()
{
    if (!gPredictionPhase.isSwitched())
    {
        return;
    }
    const unsigned int hour = gBtcPriceFeed.image.nextHour - 1;
    const BtcPricePoint* point = gBtcPriceFeed.findPoint(hour);
    const BtcPricePoint* previous = gBtcPriceFeed.findPoint(hour - 1);
    if (!point || !previous)
    {
        return;
    }

    PredictionResultLogMessage logMsg;
    logMsg._type = CUSTOM_MESSAGE_PREDICTION_RESULT;
    logMsg.hour = hour;
    logMsg.target = PREDICTION_NO_ANSWER;
    if ((point->flags & BTC_PRICE_FLAG_FILLED) == 0)
    {
        const unsigned char target = (btcFeedPriceUsdt(point->priceE8) >= btcFeedPriceUsdt(previous->priceE8)) ? 1 : 0;
        logMsg.target = target;
        ACQUIRE(gPredictionPhaseLock);
        const unsigned int counted = gPredictionPhase.countHour(hour, gBtcPriceFeed.image.baseHour, target);
        if (counted != 0)
        {
            gPredictionPhase.updateFoldedDigest();
        }
        RELEASE(gPredictionPhaseLock);
        if (counted != 0)
        {
            for (unsigned int i = 0; i < gPredictionPhase.count; i++)
            {
                const PredictionEntry& entry = gPredictionPhase.entries[i];
                if (gPredictionPhase.participatesIn(entry, hour))
                {
                    updateMinerRankingAndFutureComputors(entry.publicKey, entry.best.rankingKey(),
                        PredictionPhase::seatKey(entry), PredictionPhase::entryOrder(entry));
                }
            }
            foldPredictionDigest();
        }
    }
    logger.registerNewTx(system.tick, logger.SC_NOTIFICATION_TX);
    logger.logCustomMessage(logMsg);
}

static void processTickTransactionSolution(const MiningSolutionTransaction* transaction, const unsigned long long processorNumber)
{
    PROFILE_SCOPE();

    ASSERT(nextTickData.epoch == system.epoch);
    ASSERT(transaction != nullptr);
    ASSERT(transaction->checkValidity());
    ASSERT(transaction->tick == system.tick);
    ASSERT(isZero(transaction->destinationPublicKey));
    ASSERT(transaction->amount >=MiningSolutionTransaction::minAmount()
            && transaction->inputSize == MiningSolutionTransaction::minInputSize()
            && transaction->inputType == MiningSolutionTransaction::transactionType());
    // Standalone mining is disabled; bpp9000 is mined through the ant colony only.
    if (score_engine::getAlgoType(transaction->nonce.m256i_u8) == score_engine::AlgoType::Bpp9000)
    {
        return;
    }

    m256i data[3] = { transaction->sourcePublicKey, transaction->miningSeed, transaction->nonce };
    static_assert(sizeof(data) == 3 * 32, "Unexpected array size");
    unsigned int flagIndices[2];
    KangarooTwelve(data, sizeof(data), flagIndices, sizeof(flagIndices));
    // Two independent flag checks to reduce false-positive collision probability from ~N/2^32 to ~N^2/2^64
    if (!(minerSolutionFlags[flagIndices[0] >> 6] & (1ULL << (flagIndices[0] & 63)))
        || !(minerSolutionFlags[flagIndices[1] >> 6] & (1ULL << (flagIndices[1] & 63))))
    {
        minerSolutionFlags[flagIndices[0] >> 6] |= (1ULL << (flagIndices[0] & 63));
        minerSolutionFlags[flagIndices[1] >> 6] |= (1ULL << (flagIndices[1] & 63));

        unsigned int solutionScore = (*::score)(processorNumber, transaction->sourcePublicKey, transaction->miningSeed, transaction->nonce);
        score_engine::AlgoType selectedAlgo = score_engine::getAlgoType(transaction->nonce.m256i_u8);
        if (score->isValidScore(solutionScore, selectedAlgo))
        {
            resourceTestingDigest ^= solutionScore;
            KangarooTwelve(&resourceTestingDigest, sizeof(resourceTestingDigest), &resourceTestingDigest, sizeof(resourceTestingDigest));
            const int threshold = getSolutionThreshold(selectedAlgo);
            // The deposit is only returned when the miner's claimed score matches the one computed
            if (transaction->score == solutionScore
                && score->isGoodScore(solutionScore, threshold, selectedAlgo))
            {
                // Solution deposit return
                {
                    increaseEnergy(transaction->sourcePublicKey, transaction->amount);

                    const QuTransfer quTransfer = { m256i::zero(), transaction->sourcePublicKey, transaction->amount };
                    logger.logQuTransfer(quTransfer);
                }

                for (unsigned int i = 0; i < computorSeedsCount; i++)
                {
                    if (transaction->sourcePublicKey == computorPublicKeys[i])
                    {
                        ACQUIRE(solutionsLock);

                        unsigned int j;
                        for (j = 0; j < system.numberOfSolutions; j++)
                        {
                            if (transaction->nonce == system.solutions[j].nonce
                                && transaction->miningSeed == system.solutions[j].miningSeed
                                && transaction->sourcePublicKey == system.solutions[j].computorPublicKey)
                            {
                                solutionPublicationTicks[j] = SOLUTION_RECORDED_FLAG;

                                break;
                            }
                        }
                        if (j == system.numberOfSolutions
                            && system.numberOfSolutions < MAX_NUMBER_OF_SOLUTIONS)
                        {
                            system.solutions[system.numberOfSolutions].computorPublicKey = transaction->sourcePublicKey;
                            system.solutions[system.numberOfSolutions].miningSeed = transaction->miningSeed;
                            system.solutions[system.numberOfSolutions].nonce = transaction->nonce;
                            system.solutions[system.numberOfSolutions].score = solutionScore;
                            solutionPublicationTicks[system.numberOfSolutions++] = SOLUTION_RECORDED_FLAG;
                        }

                        RELEASE(solutionsLock);

                        break;
                    }
                }

                // The miner keeps its best rating for display. A standalone solution carries no reach, so it rates at
                // frame 0. It does not enter the prediction queue.
                const score_engine::Rating standaloneRating = { solutionScore, 0 };
                const unsigned int newScore = standaloneRating.rankingKey();
                unsigned int seatKey = PREDICTION_NO_RANKING_KEY;
                unsigned long long entryOrder = NO_ENTRY_ORDER;
                getSeatKeyAndEntryOrder(transaction->sourcePublicKey, seatKey, entryOrder);
                updateMinerRankingAndFutureComputors(transaction->sourcePublicKey, newScore, seatKey, entryOrder);
            }
        }
    }
    else
    {
        for (unsigned int i = 0; i < computorSeedsCount; i++)
        {
            if (transaction->sourcePublicKey == computorPublicKeys[i])
            {
                ACQUIRE(solutionsLock);

                unsigned int j;
                for (j = 0; j < system.numberOfSolutions; j++)
                {
                    if (transaction->nonce == system.solutions[j].nonce
                        && transaction->miningSeed == system.solutions[j].miningSeed
                        && transaction->sourcePublicKey == system.solutions[j].computorPublicKey)
                    {
                        solutionPublicationTicks[j] = SOLUTION_RECORDED_FLAG;

                        break;
                    }
                }
                if (j == system.numberOfSolutions
                    && system.numberOfSolutions < MAX_NUMBER_OF_SOLUTIONS)
                {
                    system.solutions[system.numberOfSolutions].computorPublicKey = transaction->sourcePublicKey;
                    system.solutions[system.numberOfSolutions].miningSeed = transaction->miningSeed;
                    system.solutions[system.numberOfSolutions].nonce = transaction->nonce;
                    system.solutions[system.numberOfSolutions].score = transaction->score;
                    solutionPublicationTicks[system.numberOfSolutions++] = SOLUTION_RECORDED_FLAG;
                }

                RELEASE(solutionsLock);

                break;
            }
        }
    }
}

// One ant solution: resolve its parent, score the child against it, and commit. Every rejection
// forfeits the deposit by simply not refunding it
// One line per ant solution transaction, whatever became of it. The body follows the logger's own
// convention: compiled out with LOG_CUSTOM_MESSAGES, so a build without qlogging pays nothing here.
static void logAntSolutionOutcome(const AntColonyMiningSolutionTransaction* transaction,
    unsigned int score, ValidityResult result)
{
#if LOG_CUSTOM_MESSAGES
    AntSolutionLogMessage logMsg;
    logMsg._type = CUSTOM_MESSAGE_ANT_SOLUTION;
    logMsg.sourcePublicKey = transaction->sourcePublicKey;
    logMsg.nonce = transaction->nonce;
    logMsg.parentTick = transaction->parentTick;
    logMsg.parentSolutionIndexInTick = transaction->parentSolutionIndexInTick;
    logMsg.anchorTick = transaction->anchorTick;
    logMsg.score = score;
    logMsg.result = (unsigned int)result;
    logger.logCustomMessage(logMsg);
#endif
}

static void processTickTransactionAntColonySolution(
    const AntColonyMiningSolutionTransaction* transaction,
    unsigned int transactionIndex,
    const unsigned long long processorNumber)
{
    AntColonyBpp9000T::Ann& parentAnnScratch = gAntParentAnnScratch[processorNumber];
    AntColonyBpp9000T::Ann& childAnnScratch = gAntChildAnnScratch[processorNumber];

    const SolutionRef parentRef = { transaction->parentTick, transaction->parentSolutionIndexInTick };

    // Already looked at, accepted or not. Marked BEFORE the walk below, so one solution costs at
    // most one walk for the whole epoch - _dedup alone would only cover the accepted ones.
    unsigned int antFlagIndices[2];
    computeAntSolutionFlagIndices(transaction->sourcePublicKey, transaction->nonce, parentRef, antFlagIndices);
    if (isAntSolutionSeen(antFlagIndices))
    {
        gAntColony.recordReject(ValidityResult::RejectReplay);
        logAntSolutionOutcome(transaction, 0, ValidityResult::RejectReplay);
        return;
    }
    markAntSolutionSeen(antFlagIndices);

    // Reject a parent ref into the current or a later tick: a real parent is always on-chain from an
    // earlier tick. Root is exempt, it is derived rather than stored.
    if (!parentRef.isRoot() && parentRef.tick >= system.tick)
    {
        gAntColony.recordReject(ValidityResult::RejectParentNotRegistered);
        logAntSolutionOutcome(transaction, 0, ValidityResult::RejectParentNotRegistered);
        return;
    }

    const AntSolutionRecord* parentRec = nullptr;
    ValidityResult result = gAntColony.tryGetParent(parentRef, &parentRec);
    if (result != ValidityResult::Valid)
    {
        gAntColony.recordReject(result);
        logAntSolutionOutcome(transaction, 0, result);
        return;
    }

    // The anchor digest seeds the child's mutation walk, so an anchor the ring no longer holds cannot
    // be scored
    m256i anchorDigest;
    if (!gAntColony.getAnchorDigest(transaction->anchorTick, anchorDigest))
    {
        gAntColony.recordReject(ValidityResult::RejectStale);
        logAntSolutionOutcome(transaction, 0, ValidityResult::RejectStale);
        return;
    }

    score_engine::Rating childRating = score_engine::Rating::worst();
    const AntColonyBpp9000T::Ann* childAnn;
    if (gAntScoredReady[transactionIndex])
    {
        childRating = gAntScoredRating[transactionIndex];
        childAnn = &gAntScoredAnn[transactionIndex];
    }
    else
    {
        // A null parent record means root, the scorer derives the identity's own root from its
        // public key, since roots are never stored and so cannot be handed in.
        const AntColonyBpp9000T::Ann* parentAnn = nullptr;
        if (parentRec != nullptr)
        {
            if (!gAntColony.annOfNonRoot(*parentRec, parentAnnScratch))
            {
                gAntColony.recordReject(ValidityResult::RejectParentNotRegistered);
                logAntSolutionOutcome(transaction, 0, ValidityResult::RejectParentNotRegistered);
                return;
            }
            parentAnn = &parentAnnScratch;
        }

        // Same cache the async path uses. Reached when the pre-scan did not enqueue this one or the
        // queue did not drain in time, which is exactly the catch-up case the cache exists for.
        const AntColonyBpp9000T::ReplayKey replayKey =
            makeAntReplayKey(transaction->sourcePublicKey, transaction->nonce, parentAnn,
                (parentRec != nullptr) ? parentRec->shift : 0u, anchorDigest);
        // A root parent sits at frame 0.
        const unsigned int parentShift = (parentRec != nullptr) ? parentRec->shift : 0u;
        if (!gAntColony.tryGetReplayScore(replayKey, childRating, childAnnScratch))
        {
            // Without the price series the node cannot score and leaves consensus on this tick.
            const unsigned int targetCount = antTaskTargetsAt(processorNumber, transaction->anchorTick);
            if (targetCount != 0)
            {
                childRating = score->computeAntChildScore(
                    processorNumber, parentAnn, parentShift, gAntTaskTargets[processorNumber], targetCount,
                    transaction->sourcePublicKey, transaction->nonce, anchorDigest, childAnnScratch);
                gAntColony.putReplayScore(replayKey, childRating, childAnnScratch);
            }
        }
        childAnn = &childAnnScratch;
    }

    // No score: the nonce was refused, the walk timed out, the child's data does not reach its parent's
    // shift, or the child does not beat its parent rated on that data. All are counted under this one result.
    if (!childRating.isValid())
    {
        gAntColony.recordReject(ValidityResult::RejectNonCanonicalNonce);
        logAntSolutionOutcome(transaction, 0, ValidityResult::RejectNonCanonicalNonce);
        return;
    }

    // Keep previous behavior, we fold both good and bad score into resource testing digest
    unsigned int childAnnHash;
    KangarooTwelve(childAnn, sizeof(*childAnn), &childAnnHash, sizeof(childAnnHash));
    resourceTestingDigest ^= childRating.digestValue();
    resourceTestingDigest ^= childAnnHash;
    KangarooTwelve(&resourceTestingDigest, sizeof(resourceTestingDigest), &resourceTestingDigest, sizeof(resourceTestingDigest));

    const AntCommitInput in = {
        transaction->sourcePublicKey,
        transaction->nonce,
        parentRef,
        { system.tick, transactionIndex },                        // selfRef, ABSOLUTE tick
        transaction->anchorTick,                                  // ABSOLUTE
        system.tick };                                            // publishTick, ABSOLUTE (== selfRef.tick)
    // Seeing this transaction execute, that mean those solution is recognized on-chain, mark them as recorded
    for (unsigned int ownIdx = 0; ownIdx < computorSeedsCount; ownIdx++)
    {
        if (transaction->sourcePublicKey == computorPublicKeys[ownIdx])
        {
            gAntPendingSolutions.markRecorded(transaction->sourcePublicKey, parentRef, transaction->nonce);
            break;
        }
    }

    result = gAntColony.commit(in, parentRec, childRating, *childAnn, childAnnHash);
    logAntSolutionOutcome(transaction, childRating.error, result);
    antDebugAccepted(transaction, childRating.error, (parentRec != nullptr) ? (parentRec->depth + 1) : 1, transactionIndex, result);
    // ValidNotStored is the store being full: the solution passed every rule and only missed a slot,
    // so it earns its refund and its ranking exactly like a stored one
    if (result != ValidityResult::Valid && result != ValidityResult::ValidNotStored)
    {
        return;   // commit() counted this one itself
    }

    // Refund AND ranking, for a valid solution whether or not it improved this miner's best and whether or not the store
    // had room for it. A candidate in the prediction queue gets the deposit back, the QU above it are added to its stake.
    // A computor, and a candidate the full queue does not take, get the whole amount back.
    if (transaction->claimedScore == childRating.error)
    {
        const bool isComputor = (computorIndex(transaction->sourcePublicKey) >= 0);
        long long stake = 0;
        if (!isComputor && transaction->amount > AntColonyMiningSolutionTransaction::minAmount())
        {
            stake = transaction->amount - AntColonyMiningSolutionTransaction::minAmount();
        }
        const unsigned int newScore = childRating.rankingKey();
        bool switchedNow = false;
        bool inQueue = false;
        unsigned int seatKey = PREDICTION_NO_RANKING_KEY;
        unsigned long long entryOrder = isComputor ? 0 : NO_ENTRY_ORDER;
        long long nowMs = 0;
        PredictionEviction eviction;
        eviction.evicted = false;
        if (getPredictionTickTimeMs(nextTickData, nowMs)
            && gPredictionPhase.needsAnswers(transaction->sourcePublicKey, childRating, isComputor, stake))
        {
            score->computeAntAnswers(processorNumber, *childAnn, gPredictionAnswers);
            ACQUIRE(gPredictionPhaseLock);
            const PredictionEntry& entry = gPredictionPhase.recordSolution(
                transaction->sourcePublicKey, childRating, system.tick, transactionIndex, nowMs,
                gBtcPriceFeed.image.baseHour, isComputor, stake, gPredictionAnswers, &eviction);
            inQueue = true;
            seatKey = PredictionPhase::seatKey(entry);
            entryOrder = PredictionPhase::entryOrder(entry);
            switchedNow = gPredictionPhase.trySwitch(system.tick, nowMs, PredictionPhase::epochEndHour(system.epoch));
            if (switchedNow)
            {
                gPredictionPhase.updateFoldedDigest();
            }
            RELEASE(gPredictionPhaseLock);
        }
        else
        {
            // Not recorded, an identity already in the queue keeps its place there.
            getSeatKeyAndEntryOrder(transaction->sourcePublicKey, seatKey, entryOrder);
        }

        const long long refund = inQueue ? transaction->amount - stake : transaction->amount;
        increaseEnergy(transaction->sourcePublicKey, refund);
        const QuTransfer quTransfer = { m256i::zero(), transaction->sourcePublicKey, refund };
        logger.logQuTransfer(quTransfer);

        // The evicted candidate left the queue and lost its stake, so it no longer competes for a seat. Its score
        // stays: NO_MINER_SCORE never improves it.
        if (eviction.evicted)
        {
            PredictionEvictionLogMessage logMsg;
            logMsg._type = CUSTOM_MESSAGE_PREDICTION_EVICTION;
            logMsg.evictedPublicKey = eviction.publicKey;
            logMsg.newPublicKey = transaction->sourcePublicKey;
            logMsg.evictedStake = eviction.stake;
            logMsg.newStake = stake;
            logger.logCustomMessage(logMsg);
            updateMinerRankingAndFutureComputors(eviction.publicKey, NO_MINER_SCORE, PREDICTION_NO_RANKING_KEY, NO_ENTRY_ORDER);
        }
        updateMinerRankingAndFutureComputors(transaction->sourcePublicKey, newScore, seatKey, entryOrder);
        if (switchedNow)
        {
            applyPredictionSwitch();
        }
    }
}

static void processTickTransaction(const Transaction* transaction, unsigned int transactionIndex, unsigned long long processorNumber)
{
    PROFILE_SCOPE();

    ASSERT(nextTickData.epoch == system.epoch);
    ASSERT(transaction != nullptr);
    ASSERT(transaction->checkValidity());
    ASSERT(transaction->tick == system.tick);

    const m256i& transactionDigest = nextTickData.transactionDigests[transactionIndex];
    const m256i& dataLock = nextTickData.timelock;

    // Reject transactions whose source is a smart-contract address ({contractIndex, 0, 0, 0}).
    // No legitimate keypair maps to such an address, so it can never be a real signer. Some of
    // these addresses are even low-order FourQ points whose signatures are forgeable (e.g. the
    // QX contract address {1,0,0,0} is the identity point), which would let an attacker move
    // funds "from" a contract. Never process such a transaction.
    if (isPublicKeyOfContract(transaction->sourcePublicKey))
    {
        return;
    }

    if (system.tick >= FREEZE_FROM_TICK
        && isFrozenAddress(transaction->sourcePublicKey))
    {
        return;
    }

    // Record the tx with digest
    ts.transactionsDigestAccess.acquireLock();
    ts.transactionsDigestAccess.insertTransaction(transactionDigest, transaction);
    ts.transactionsDigestAccess.releaseLock();

#if !defined(NDEBUG)
    if (isZero(transaction->destinationPublicKey))
    {
        CHAR16 dbgMsg[200];
        /*
        if (transaction->inputType == OracleReplyCommitTransactionPrefix::transactionType())
        {
            setText(dbgMsg, L"OracleReplyCommitTransaction found in processTickTransaction(), tick ");
            appendNumber(dbgMsg, system.tick, FALSE);
            addDebugMessage(dbgMsg);
        }
        */
        if (transaction->inputType == OracleReplyRevealTransactionPrefix::transactionType())
        {
            setText(dbgMsg, L"OracleReplyRevealTransaction found in processTickTransaction(), tick ");
            appendNumber(dbgMsg, system.tick, FALSE);
            addDebugMessage(dbgMsg);
        }
    }
#endif

    const int spectrumIndex = ::spectrumIndex(transaction->sourcePublicKey);
    if (spectrumIndex >= 0)
    {
        numberOfTransactions++;
        bool moneyFlew = false;
#if ADDON_TX_STATUS_REQUEST
        txStatusData.tickTxIndexStart[system.tick - system.initialTick + 1] = numberOfTransactions; // qli: part of tx_status_request add-on
#endif
        if (decreaseEnergy(spectrumIndex, transaction->amount))
        {
            increaseEnergy(transaction->destinationPublicKey, transaction->amount);
            {
                const QuTransfer quTransfer = { transaction->sourcePublicKey , transaction->destinationPublicKey , transaction->amount };
                logger.logQuTransfer(quTransfer);
            }
            if (transaction->amount)
            {
                moneyFlew = true;
            }

            if (isZero(transaction->destinationPublicKey))
            {
                // Destination is system
                switch (transaction->inputType)
                {
                case VOTE_COUNTER_INPUT_TYPE:
                {
                    voteCounter.processTransactionData(transaction, dataLock);
                }
                break;

                case FileHeaderTransaction::transactionType():
                {
                    if (transaction->amount >= FileFragmentTransactionPrefix::minAmount()
                        && transaction->inputSize >= FileFragmentTransactionPrefix::minInputSize())
                    {
                        // Do nothing
                    }
                }
                break;

                case FileFragmentTransactionPrefix::transactionType():
                {
                    if (transaction->amount >= FileFragmentTransactionPrefix::minAmount()
                        && transaction->inputSize >= FileFragmentTransactionPrefix::minInputSize())
                    {
                        // Do nothing
                    }
                }
                break;

                case FileTrailerTransaction::transactionType():
                {
                    if (transaction->amount >= FileFragmentTransactionPrefix::minAmount()
                        && transaction->inputSize >= FileFragmentTransactionPrefix::minInputSize())
                    {
                        // Do nothing
                    }
                }
                break;

                case MiningSolutionTransaction::transactionType():
                {
                    if (transaction->amount >= MiningSolutionTransaction::minAmount()
                        && transaction->inputSize >= MiningSolutionTransaction::minInputSize())
                    {
                        processTickTransactionSolution((MiningSolutionTransaction*)transaction, processorNumber);
                    }
                }
                break;

                case AntColonyMiningSolutionTransaction::transactionType():
                {
                    // Exact inputSize, not >=: the payload is fixed and a longer one is not a
                    // forward-compatible variant, it is a different transaction.
                    if (transaction->amount >= AntColonyMiningSolutionTransaction::minAmount()
                        && transaction->inputSize == AntColonyMiningSolutionTransaction::minInputSize())
                    {
                        if (gAntTickSolutions.isSuperseded(transactionIndex))
                        {
                            // The sender has another solution later in this tick, and only that one counts.
                            // This one is not looked at: the deposit goes back and it may be sent again.
                            increaseEnergy(transaction->sourcePublicKey, transaction->amount);
                            const QuTransfer quTransfer = { m256i::zero(), transaction->sourcePublicKey, transaction->amount };
                            logger.logQuTransfer(quTransfer);
                            gAntColony.recordReject(ValidityResult::SkippedSupersededInTick);
                            logAntSolutionOutcome((AntColonyMiningSolutionTransaction*)transaction, 0,
                                ValidityResult::SkippedSupersededInTick);
                        }
                        else
                        {
                            processTickTransactionAntColonySolution(
                                (AntColonyMiningSolutionTransaction*)transaction, transactionIndex, processorNumber);
                        }
                    }
                }
                break;

                case OracleReplyCommitTransactionPrefix::transactionType():
                {
                    oracleEngine.processOracleReplyCommitTransaction((OracleReplyCommitTransactionPrefix*)transaction);
                }
                break;

                case OracleReplyRevealTransactionPrefix::transactionType():
                {
                    oracleEngine.processOracleReplyRevealTransaction((OracleReplyRevealTransactionPrefix*)transaction, transactionIndex);
                }
                break;

                case OcAuthSignatureTransactionPrefix::transactionType():
                {
                    ocEngine.processOcAuthSignatureTransaction((OcAuthSignatureTransactionPrefix*)transaction);
                }
                break;

                case OracleUserQueryTransactionPrefix::transactionType():
                {
                    // check for special cases
                    const auto* queryTx = (const OracleUserQueryTransactionPrefix*)transaction;
                    bool forceZeroFee = false;
                    if (queryTx->oracleInterfaceIndex == OI::DogeShareValidation::oracleInterfaceIndex)
                    {
                        // doge share validation query does not cost fees for computors
                        forceZeroFee = computorIndex(queryTx->sourcePublicKey) >= 0;
                    }

                    // the first BTC price query of the tick leader in a slot tick does not cost fees
                    bool freeBtcFeedQuery = false;
                    unsigned int btcFeedHour = 0;
                    if (isFreeBtcFeedQuery(transaction, system.tick, broadcastedComputors.computors.publicKeys[system.tick % NUMBER_OF_COMPUTORS], QPI::DateAndTime::now(), btcFeedHour))
                    {
                        freeBtcFeedQuery = gBtcPriceFeed.consumeFreeQuerySlot(system.tick);
                        forceZeroFee = freeBtcFeedQuery;
                    }

                    // start user query
                    int64_t queryId = oracleEngine.startUserQuery(queryTx, transactionIndex, forceZeroFee);
                    const bool error = queryId < 0;

                    if (freeBtcFeedQuery)
                    {
                        if (error)
                        {
                            gBtcPriceFeed.onQueryStartFailed();
                        }
                        else
                        {
                            gBtcPriceFeed.onQueryStarted(queryId, btcFeedHour);
                        }
                    }

                    if (queryTx->oracleInterfaceIndex == OI::DogeShareValidation::oracleInterfaceIndex)
                    {
                        if (error)
                        {
                            // The query was included in the tick but could not be started, not necessary to try again.
                            customQubicMiningStorage.removeOracleQuery((const OracleUserQueryTransactionPrefix*)transaction);
                        }
                        else
                        {
                            customQubicMiningStorage.markOracleQueryStarted((const OracleUserQueryTransactionPrefix*)transaction, queryId);
                        }
                    }

                    if (error && transaction->amount)
                    {
                        oracleEngine.refundFees(transaction->sourcePublicKey, transaction->amount);
                        moneyFlew = false;
                    }
                }
                break;

                case DogeMiningShareTransaction::transactionType():
                {
                    gDogeMiningSharesCounter.processTransactionData(transaction, dataLock);
                }
                break;

                case EXECUTION_FEE_REPORT_INPUT_TYPE:
                {
                    executionFeeReportCollector.processTransactionData(transaction, dataLock);
                }
                break;

                }
            }
            else
            {
                // Destination is a contract or any other entity.
                // Contracts are identified by their index stored in the first 64 bits of the id, all
                // other bits are zeroed. However, the max number of contracts is limited to 2^32 - 1,
                // only 32 bits are used for the contract index.
                if (isPublicKeyOfContract(transaction->destinationPublicKey))
                {
                    unsigned int contractIndex = (unsigned int)transaction->destinationPublicKey.m256i_u64[0];
                    // Contract transactions
                    if (system.epoch == (contractDescriptions[contractIndex].constructionEpoch - 1))
                    {
                        // IPO
                        if (!transaction->amount
                            && transaction->inputSize == sizeof(ContractIPOBid))
                        {
                            processTickTransactionContractIPO(transaction, spectrumIndex, contractIndex);
                        }
                    }
                    else if (system.epoch >= contractDescriptions[contractIndex].constructionEpoch
                        && system.epoch < contractDescriptions[contractIndex].destructionEpoch)
                    {
                        // Check if contract has sufficient execution fee reserve and is not in an error state
                        if (getContractFeeReserve(contractIndex) <= 0 || contractError[contractIndex] != NoContractError)
                        {
                            // Contract has insufficient execution fees or is in error state - refund transaction amount
                            if (transaction->amount > 0)
                            {
                                int destIndex = ::spectrumIndex(transaction->destinationPublicKey);
                                if (destIndex >= 0)
                                {
                                    decreaseEnergy(destIndex, transaction->amount);
                                    increaseEnergy(transaction->sourcePublicKey, transaction->amount);

                                    const QuTransfer quTransfer = { transaction->destinationPublicKey, transaction->sourcePublicKey, transaction->amount };
                                    logger.logQuTransfer(quTransfer);
                                }
                            }
                            moneyFlew = false;
                        }
                        else
                        {
                            // Regular contract procedure invocation
                            moneyFlew = processTickTransactionContractProcedure(transaction, spectrumIndex, contractIndex);
                        }
                    }
                }
            }
        }

#if ADDON_TX_STATUS_REQUEST
        saveConfirmedTx(numberOfTransactions - 1, moneyFlew, system.tick, transactionDigest); // qli: save tx
#endif
    }
}

static void makeAndBroadcastTickVotesTransaction(int i, BroadcastFutureTickData& td, int txSlot)
{
    PROFILE_NAMED_SCOPE("processTick(): broadcast vote counter tx");
    ASSERT(txSlot < NUMBER_OF_TRANSACTIONS_PER_TICK);
    auto& payload = voteCounterPayload; // note: not thread-safe
    payload.transaction.sourcePublicKey = computorPublicKeys[ownComputorIndicesMapping[i]];
    payload.transaction.destinationPublicKey = m256i::zero();
    payload.transaction.amount = 0;
    payload.transaction.tick = system.tick + TICK_VOTE_COUNTER_PUBLICATION_OFFSET;
    payload.transaction.inputType = VOTE_COUNTER_INPUT_TYPE;
    payload.transaction.inputSize = sizeof(payload.data) + sizeof(payload.dataLock);
    voteCounter.compressNewVotesPacket(system.tick - 675, system.tick + 1, ownComputorIndices[i], payload.data);
    payload.dataLock = td.tickData.timelock;
    unsigned char digest[32];
    KangarooTwelve(&payload.transaction, sizeof(payload.transaction) + sizeof(payload.data) + sizeof(payload.dataLock), digest, sizeof(digest));
    sign(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8, digest, payload.signature);
    enqueueResponse(NULL, sizeof(payload), BROADCAST_TRANSACTION, 0, &payload);

    // copy the content of this vote packet to local memory
    unsigned int tickIndex = ts.tickToIndexCurrentEpoch(td.tickData.tick);
    unsigned int transactionSize = sizeof(voteCounterPayload);
    KangarooTwelve(&payload, transactionSize, digest, sizeof(digest));
    auto* tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);
    if (txSlot < NUMBER_OF_TRANSACTIONS_PER_TICK) // valid slot
    {
        // TODO: refactor function add transaction to txStorage
        ts.tickTransactions.acquireLock();
        if (!tsReqTickTransactionOffsets[txSlot]) // not yet have value
        {
            if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch) //have enough space
            {
                td.tickData.transactionDigests[txSlot] = m256i(digest);
                tsReqTickTransactionOffsets[txSlot] = ts.nextTickTransactionOffset;
                copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), &payload, transactionSize);
                ts.nextTickTransactionOffset += transactionSize;
            }
        }
        ts.tickTransactions.releaseLock();
    }
}

// Generic mining share broadcast helper.
// Takes the broadcast buffer + counter by reference so it can be reused for
// any CustomMiningSharesCounter-based pipeline (DOGE today; future mining types tomorrow).
static bool makeAndBroadcastCustomMiningTransaction(
    BroadcastCustomMiningTransaction* broadcastTxBuffer,
    CustomMiningSharesCounter& sharesCounter,
    int i,
    BroadcastFutureTickData& td,
    int txSlot)
{
    if (!broadcastTxBuffer[i].isBroadcasted)
    {
        broadcastTxBuffer[i].isBroadcasted = true;
        auto& payload = broadcastTxBuffer[i].payload;
        if (sharesCounter.isEmptyPacket(payload.packedScore) == false)
        {
            payload.transaction.tick = system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET;
            payload.dataLock = td.tickData.timelock;
            unsigned char digest[32];
            KangarooTwelve(&payload.transaction, sizeof(payload.transaction) + sizeof(payload.packedScore) + sizeof(payload.dataLock), digest, sizeof(digest));
            sign(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8, digest, payload.signature);
            enqueueResponse(NULL, sizeof(payload), BROADCAST_TRANSACTION, 0, &payload);

            unsigned int tickIndex = ts.tickToIndexCurrentEpoch(td.tickData.tick);
            unsigned int transactionSize = sizeof(payload);
            KangarooTwelve(&payload, transactionSize, digest, sizeof(digest));
            auto* tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);
            if (txSlot < NUMBER_OF_TRANSACTIONS_PER_TICK)
            {
                ts.tickTransactions.acquireLock();
                if (!tsReqTickTransactionOffsets[txSlot])
                {
                    if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch)
                    {
                        td.tickData.transactionDigests[txSlot] = m256i(digest);
                        tsReqTickTransactionOffsets[txSlot] = ts.nextTickTransactionOffset;
                        copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), &payload, transactionSize);
                        ts.nextTickTransactionOffset += transactionSize;
                    }
                }
                ts.tickTransactions.releaseLock();
            }
            return true;
        }
    }
    return false;
}

// Puts this tick leader's BTC price query into its tick as transaction txSlot. True if it was stored.
static bool makeAndBroadcastBtcPriceQueryTransaction(int i, BroadcastFutureTickData& td, int txSlot)
{
    const m256i& leaderKey = computorPublicKeys[ownComputorIndicesMapping[i]];
    unsigned int hour = 0;
    if (!gBtcPriceFeed.shouldSend(td.tickData.tick, QPI::DateAndTime::now(), hour)
        || spectrumIndex(leaderKey) < 0)
    {
        return false;
    }

    OI::Price::OracleQuery query;
    if (!btcFeedMakeQuery(hour, query))
    {
        return false;
    }

    unsigned char buffer[sizeof(OracleUserQueryTransactionPrefix) + sizeof(OI::Price::OracleQuery) + SIGNATURE_SIZE];
    auto* tx = reinterpret_cast<OracleUserQueryTransactionPrefix*>(buffer);
    tx->sourcePublicKey = leaderKey;
    tx->destinationPublicKey = m256i::zero();
    tx->amount = 0;
    tx->tick = td.tickData.tick;
    tx->inputType = OracleUserQueryTransactionPrefix::transactionType();
    tx->inputSize = OracleUserQueryTransactionPrefix::minInputSize() + sizeof(OI::Price::OracleQuery);
    tx->oracleInterfaceIndex = OI::Price::oracleInterfaceIndex;
    tx->timeoutMilliseconds = BTC_FEED_QUERY_TIMEOUT_MS;
    copyMem(buffer + sizeof(OracleUserQueryTransactionPrefix), &query, sizeof(query));

    unsigned char digest[32];
    KangarooTwelve(buffer, sizeof(Transaction) + tx->inputSize, digest, sizeof(digest));
    sign(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, leaderKey.m256i_u8, digest, tx->signaturePtr());

    const unsigned int transactionSize = tx->totalSize();
    KangarooTwelve(buffer, transactionSize, digest, sizeof(digest));
    bool inserted = false;
    auto* tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(ts.tickToIndexCurrentEpoch(td.tickData.tick));
    ts.tickTransactions.acquireLock();
    if (!tsReqTickTransactionOffsets[txSlot]
        && ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch)
    {
        td.tickData.transactionDigests[txSlot] = m256i(digest);
        tsReqTickTransactionOffsets[txSlot] = ts.nextTickTransactionOffset;
        copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), buffer, transactionSize);
        ts.nextTickTransactionOffset += transactionSize;
        inserted = true;
    }
    ts.tickTransactions.releaseLock();

    if (inserted)
    {
        enqueueResponse(NULL, transactionSize, BROADCAST_TRANSACTION, 0, buffer);
    }
    return inserted;
}

// Main thread only. Reports the series state on the console.
static void logBtcPriceSeries(const CHAR16* what)
{
    CHAR16 text[160];
    setText(text, what);
    appendText(text, L" next hour ");
    appendNumber(text, gBtcPriceFeed.image.nextHour, FALSE);
    appendText(text, L", base hour ");
    appendNumber(text, gBtcPriceFeed.image.baseHour, FALSE);
    appendText(text, L", digest ");
    appendNumber(text, *((unsigned int*)gBtcPriceFeed.seriesDigest), FALSE);
    appendText(text, L", source ");
    appendNumber(text, gBtcPriceFeed.image.kind, FALSE);
    logToConsole(text);
}

// Main thread only. Writes btcPriceSeries.<fileEpoch>; without a usable series removes a stale file of that name.
static void saveBtcPriceSeries(unsigned int kind, unsigned int fileEpoch, unsigned int tick)
{
    addEpochToFileName(BTC_PRICE_SERIES_FILE_NAME, sizeof(BTC_PRICE_SERIES_FILE_NAME) / sizeof(BTC_PRICE_SERIES_FILE_NAME[0]), (short)fileEpoch);
    if (!gBtcPriceFeed.synced)
    {
        removeFile(NULL, BTC_PRICE_SERIES_FILE_NAME);
        logToConsole(L"BTC price series is not synced, no file written");
        return;
    }
    if (btcFeedSaveImageFile(BTC_PRICE_SERIES_FILE_NAME, NULL, gBtcPriceFeed, gBtcPriceFeedIoBuffer.image, kind, system.epoch, tick))
    {
        logBtcPriceSeries(L"BTC price series saved,");
    }
    else
    {
        logToConsole(L"Failed to save BTC price series!");
    }
}

// Main thread only, at node start. Loads the series this start may use: the switch file or the bootstrap
// for a new epoch, the F6 file after a mid-epoch restart.
static void loadBtcPriceSeries()
{
    gBtcPriceFeed.reset();
    if (system.tick != system.initialTick)
    {
        logToConsole(L"BTC price series not loaded: node does not start at the initial tick");
        return;
    }

    const bool tickIsFirstTickOfEpoch = (TICK_IS_FIRST_TICK_OF_EPOCH != 0);
    BtcPriceImage& buffer = gBtcPriceFeedIoBuffer.image;
    addEpochToFileName(BTC_PRICE_SERIES_FILE_NAME, sizeof(BTC_PRICE_SERIES_FILE_NAME) / sizeof(BTC_PRICE_SERIES_FILE_NAME[0]), (short)system.epoch);
    if (btcFeedLoadImageFile(BTC_PRICE_SERIES_FILE_NAME, NULL, buffer)
        && buffer.kind != BTC_PRICE_KIND_BOOTSTRAP
        && btcFeedImageIsAcceptable(buffer, system.epoch, system.initialTick, tickIsFirstTickOfEpoch))
    {
        gBtcPriceFeed.adoptImage(buffer);
    }
    else if (tickIsFirstTickOfEpoch && btcFeedLoadImageFile(BTC_PRICE_BOOTSTRAP_FILE_NAME, NULL, buffer))
    {
        unsigned char fileHash[32];
        KangarooTwelve(&buffer, sizeof(buffer), fileHash, sizeof(fileHash));
        if (compareMem(fileHash, BTC_PRICE_BOOTSTRAP_HASH, sizeof(fileHash)) == 0
            && buffer.kind == BTC_PRICE_KIND_BOOTSTRAP
            && btcFeedImageIsAcceptable(buffer, system.epoch, system.initialTick, tickIsFirstTickOfEpoch))
        {
            gBtcPriceFeed.adoptImage(buffer);
        }
    }

    if (gBtcPriceFeed.synced)
    {
        logBtcPriceSeries(L"BTC price series loaded,");
    }
    else
    {
        logToConsole(L"BTC price series NOT loaded: no usable file for this start, the feed is idle on this node");
    }
}

static bool makeAndBroadcastExecutionFeeTransaction(int i, BroadcastFutureTickData& td, int txSlot)
{
    PROFILE_NAMED_SCOPE("processTick(): broadcast execution fee tx");
    ASSERT(txSlot < NUMBER_OF_TRANSACTIONS_PER_TICK);

    auto& payload = executionFeeReportPayload;
    payload.transaction.sourcePublicKey = computorPublicKeys[ownComputorIndicesMapping[i]];
    payload.transaction.destinationPublicKey = m256i::zero();
    payload.transaction.amount = 0;
    payload.transaction.tick = system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET;
    payload.transaction.inputType = ExecutionFeeReportTransactionPrefix::transactionType();

    // Build the payload with contract execution times
    executionTimeAccumulator.acquireLock();
    unsigned int entryCount = buildExecutionFeeReportPayload(
        payload,
        executionTimeAccumulator.getPrevPhaseAccumulatedTimes(),
        (system.tick / NUMBER_OF_COMPUTORS) - 1,
        executionTimeMultiplierNumerator,
        executionTimeMultiplierDenominator
    );
    executionTimeAccumulator.releaseLock();

    // Return if no contract was executed during last phase
    if (entryCount == 0)
    {
        return false;
    }

    // Set datalock at the end of the compacted payload
    m256i* datalockPtr = (m256i*)(payload.transaction.inputPtr() + payload.transaction.inputSize - sizeof(m256i));
    *datalockPtr = td.tickData.timelock;

    // Calculate the correct position of the signature as this is a variable length package
    unsigned char* signaturePtr = ((unsigned char*)datalockPtr) + sizeof(ExecutionFeeReportTransactionPostfix::dataLock);

    unsigned char digest[32];
    unsigned int sizeToHash =  sizeof(Transaction) + payload.transaction.inputSize;
    KangarooTwelve(&payload, sizeToHash,  digest, sizeof(digest));
    sign(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8, digest, signaturePtr);

    // Broadcast ExecutionFeeReport
    unsigned int transactionSize = sizeToHash + sizeof(ExecutionFeeReportTransactionPostfix::signature);
    enqueueResponse(NULL, transactionSize, BROADCAST_TRANSACTION, 0, &payload);

    // Copy the content of this exectuion fee report to local memory
    unsigned int tickIndex = ts.tickToIndexCurrentEpoch(td.tickData.tick);
    KangarooTwelve(&payload, transactionSize, digest, sizeof(digest));
    auto* tsReqTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);
    if (txSlot < NUMBER_OF_TRANSACTIONS_PER_TICK) // valid slot
    {
        // TODO: refactor function add transaction to txStorage
        ts.tickTransactions.acquireLock();
        if (!tsReqTickTransactionOffsets[txSlot]) // not yet have value
        {
            if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch) //have enough space
            {
                td.tickData.transactionDigests[txSlot] = m256i(digest);
                tsReqTickTransactionOffsets[txSlot] = ts.nextTickTransactionOffset;
                copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), &payload, transactionSize);
                ts.nextTickTransactionOffset += transactionSize;
            }
        }
        ts.tickTransactions.releaseLock();
    }
    return true;
}

OPTIMIZE_OFF()

// Publish at most one queued ant solution for computor i, retrying anything whose transaction never
// landed. Mirrors the legacy solution publisher: the tick the transaction is targeted at is also the
// deadline to see it on-chain, so missing it is what triggers the retry.
static void publishAntSolutionFor(unsigned long long processorNumber, unsigned int computorIndex)
{
    AntPendingSolution entry;
    const unsigned int idx = gAntPendingSolutions.selectForPublish(
        computorPublicKeys[computorIndex], system.tick, entry);
    if (idx == AntPendingSolutions::NO_ENTRY)
    {
        return;
    }

    // Skip a solution the chain has already processed
    unsigned int seenFlagIndices[2];
    computeAntSolutionFlagIndices(entry.computorPublicKey, entry.nonce, entry.parentRef, seenFlagIndices);
    if (isAntSolutionSeen(seenFlagIndices))
    {
        gAntPendingSolutions.markObsoleteGateRejected(idx);
        antDebugPending(L"retire seen", entry, 0);
        return;
    }

    const AntSolutionRecord* parentRec = nullptr;
    if (gAntColony.tryGetParent(entry.parentRef, &parentRec) != ValidityResult::Valid)
    {
        gAntPendingSolutions.markObsoleteParentGone(idx);
        antDebugPending(L"retire parentGone", entry, 0);
        return;
    }

    m256i anchorDigest;
    if (!gAntColony.getAnchorDigest(entry.anchorTick, anchorDigest))
    {
        // The ring no longer holds it, so this node could not score the transaction it is about to
        // publish - and neither could anyone else.
        gAntPendingSolutions.markObsoleteExpired(idx);
        antDebugPending(L"retire expired", entry, 0);
        return;
    }

    // Last point before the node signs with its own computor key and funds the deposit from its own
    // balance. The commit path forfeits the deposit on a non-canonical nonce, and a check this cheap
    // belongs on both sides of the queue.
    if (!score_engine::ScoreEngineT::isCanonicalAntNonce(entry.nonce.m256i_u8))
    {
        gAntPendingSolutions.markObsoleteGateRejected(idx);
        antDebugPending(L"retire gateRejected", entry, 0);
        return;
    }

    // The score was computed at receipt, on a request processor, and the entry has
    // carried it since.
    // Judged at the tick the transaction will EXECUTE in, not the current one, so this gate sees
    // what commit will see - a solution at the window boundary now would commit stale.
    const unsigned int publishTick = system.tick + MIN_MINING_SOLUTIONS_PUBLICATION_OFFSET;
    const unsigned int childCount = gAntColony.childCountForQuery(entry.parentRef,
        entry.computorPublicKey);
    const ChildCandidate candidate{ entry.computorPublicKey, entry.rating, entry.anchorTick, publishTick };
    if (AntColonyBpp9000T::validateChild(candidate, parentRec, childCount,
        gAntColony.errorThreshold()) != ValidityResult::Valid)
    {
        gAntPendingSolutions.markObsoleteGateRejected(idx);
        antDebugPending(L"retire gateRejected", entry, 0);
        return;
    }

    // The stake rides above the deposit if the balance covers both, else the solution goes out with the deposit alone.
    long long amount = AntColonyMiningSolutionTransaction::minAmount();
    if (entry.stake > 0)
    {
        const int spectrumIndex = ::spectrumIndex(computorPublicKeys[computorIndex]);
        if (spectrumIndex >= 0 && energy(spectrumIndex) - amount >= entry.stake)
        {
            amount += entry.stake;
        }
    }

    AntColonyMiningSolutionTransaction payload;
    setMem(&payload, sizeof(payload), 0);
    payload.sourcePublicKey = computorPublicKeys[computorIndex];
    payload.destinationPublicKey = m256i::zero();
    payload.amount = amount;
    payload.tick = publishTick;
    payload.inputType = AntColonyMiningSolutionTransaction::transactionType();
    payload.inputSize = AntColonyMiningSolutionTransaction::minInputSize();
    payload.parentTick = entry.parentRef.tick;
    payload.parentSolutionIndexInTick = entry.parentRef.solutionIndexInTick;
    payload.anchorTick = entry.anchorTick;
    payload.claimedScore = entry.rating.error;
    payload.nonce = entry.nonce;

    unsigned char digest[32];
    KangarooTwelve(&payload, sizeof(Transaction) + AntColonyMiningSolutionTransaction::minInputSize(),
        digest, sizeof(digest));
    sign(computorSubseeds[computorIndex].m256i_u8, computorPublicKeys[computorIndex].m256i_u8,
        digest, payload.signature);

    enqueueResponse(NULL, sizeof(payload), BROADCAST_TRANSACTION, 0, &payload);
    gAntPendingSolutions.markScheduled(idx, (int)payload.tick);
    antDebugPending(L"published", entry, payload.tick);
}

// Move all qus and shares of frozen addresses to FROZEN_ESCROW. Run once, in tick FREEZE_FROM_TICK after BEGIN_TICK.
static void transferFrozenAssetsToEscrow()
{
    for (unsigned long long i = 0; i < FROZEN_ADDRESSES_CAPACITY; i++)
    {
        const m256i frozen = gFrozenAddresses[i];
        if (isZero(frozen))
        {
            continue;
        }

        const int spectrumIndex = ::spectrumIndex(frozen);
        if (spectrumIndex >= 0)
        {
            const long long amount = energy(spectrumIndex);
            if (amount > 0 && decreaseEnergy(spectrumIndex, amount))
            {
                increaseEnergy(frozenEscrowPublicKey, amount);
                const QuTransfer quTransfer = { frozen, frozenEscrowPublicKey, amount };
                logger.logQuTransfer(quTransfer);
            }
        }

        ACQUIRE(universeLock);
        unsigned int possessionIndex = frozen.m256i_u32[0] & (ASSETS_CAPACITY - 1);
        while (assets[possessionIndex].varStruct.possession.type != EMPTY)
        {
            const auto& possession = assets[possessionIndex].varStruct.possession;
            if (possession.type == POSSESSION && possession.publicKey == frozen && possession.numberOfShares > 0
                && assets[possession.ownershipIndex].varStruct.ownership.publicKey == frozen)
            {
                int destinationOwnershipIndex, destinationPossessionIndex;
                transferShareOwnershipAndPossession((int)possession.ownershipIndex, (int)possessionIndex, frozenEscrowPublicKey, possession.numberOfShares,
                    &destinationOwnershipIndex, &destinationPossessionIndex, false);
            }
            possessionIndex = (possessionIndex + 1) & (ASSETS_CAPACITY - 1);
        }
        RELEASE(universeLock);
    }
}

static void processTick(unsigned long long processorNumber)
{
    PROFILE_SCOPE();
    updateNumberOfTickTransactions();

    if (system.tick > system.initialTick)
    {
        etalonTick.prevResourceTestingDigest = resourceTestingDigest;
        etalonTick.prevSpectrumDigest = spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1];
        getUniverseDigest(etalonTick.prevUniverseDigest);
        getComputerDigest(etalonTick.prevComputerDigest);
        etalonTick.prevTransactionBodyDigest = etalonTick.saltedTransactionBodyDigest;
    }
    else if (system.tick == system.initialTick) // the first tick of an epoch
    {
        // RULE: prevDigests of tick T are the digests of tick T-1, so epoch number doesn't matter.
        // For seamless transition, spectrum and universe and computer have been changed after endEpoch event
        // (miner rewards, IPO finalizing, contract endEpoch procedures,...)
        // Here we still let prevDigests == digests of the last tick of last epoch
        // so that lite client can verify the state of spectrum

#if START_NETWORK_FROM_SCRATCH // only update it if the whole network starts from scratch
        // everything starts from files, there is no previous tick of the last epoch
        // thus, prevDigests are the digests of the files
        if (system.epoch == EPOCH)
        {
            etalonTick.prevResourceTestingDigest = resourceTestingDigest;
            etalonTick.prevSpectrumDigest = spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1];
            getUniverseDigest(etalonTick.prevUniverseDigest);
            getComputerDigest(etalonTick.prevComputerDigest);
            etalonTick.prevTransactionBodyDigest = 0;
        }
#endif
    }
    else
    {
        // it should never go here
    }

    // Ensure to only call INITIALIZE and BEGIN_EPOCH once per epoch:
    // system.initialTick usually is the first tick of the epoch, except when the network is restarted
    // from scratch with a new TICK (which shall be indicated by TICK_IS_FIRST_TICK_OF_EPOCH == 0).
    // However, after seamless epoch transition (system.epoch > EPOCH), system.initialTick is the first
    // tick of the epoch in any case.
    if (system.tick == system.initialTick && (TICK_IS_FIRST_TICK_OF_EPOCH || system.epoch > EPOCH))
    {
        {
            // this is the very first logging event of the epoch
            // hint message for 3rd party services the start of the epoch
            logger.registerNewTx(system.tick, logger.SC_INITIALIZE_TX);
            DummyCustomMessage dcm{ CUSTOM_MESSAGE_OP_START_EPOCH };
            logger.logCustomMessage(dcm);
        }
        PROFILE_NAMED_SCOPE_BEGIN("processTick(): INITIALIZE");        
        contractProcessorPhase = INITIALIZE;
        contractProcessorState = 1;
        WAIT_WHILE(contractProcessorState);
        PROFILE_SCOPE_END();

        PROFILE_NAMED_SCOPE_BEGIN("processTick(): BEGIN_EPOCH");
        logger.registerNewTx(system.tick, logger.SC_BEGIN_EPOCH_TX);
        contractProcessorPhase = BEGIN_EPOCH;
        contractProcessorState = 1;
        WAIT_WHILE(contractProcessorState);
        PROFILE_SCOPE_END();
    }

    PROFILE_NAMED_SCOPE_BEGIN("processTick(): BEGIN_TICK");
    logger.registerNewTx(system.tick, logger.SC_BEGIN_TICK_TX);
    contractProcessorPhase = BEGIN_TICK;
    contractProcessorState = 1;
    WAIT_WHILE(contractProcessorState);
    PROFILE_SCOPE_END();

    if (system.tick == FREEZE_FROM_TICK)
    {
        transferFrozenAssetsToEscrow();
    }

    unsigned int tickIndex = ts.tickToIndexCurrentEpoch(system.tick);
    ts.tickData.acquireLock();
    copyMem(&nextTickData, &ts.tickData[tickIndex], sizeof(TickData));
    ts.tickData.releaseLock();

    closePredictionHours();

    unsigned long long solutionProcessStartTick = __rdtsc(); // for tracking the time processing solutions
    if (nextTickData.epoch == system.epoch)
    {
        auto* tsCurrentTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);
#if ADDON_TX_STATUS_REQUEST
        txStatusData.tickTxIndexStart[system.tick - system.initialTick] = numberOfTransactions; // qli: part of tx_status_request add-on
#endif
        // One solution per sender per tick: find the superseded ones before any is queued for scoring or executed.
        gAntTickSolutions.reset();
        for (unsigned int transactionIndex = 0; transactionIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; transactionIndex++)
        {
            if (!isZero(nextTickData.transactionDigests[transactionIndex]) && tsCurrentTickTransactionOffsets[transactionIndex])
            {
                const Transaction* transaction = ts.tickTransactions(tsCurrentTickTransactionOffsets[transactionIndex]);
                if (AntColonyMiningSolutionTransaction::isSolutionTransaction(transaction))
                {
                    gAntTickSolutions.add(transaction->sourcePublicKey, transactionIndex);
                }
            }
        }
        PROFILE_NAMED_SCOPE_BEGIN("processTick(): pre-scan solutions");
        // reset solution task queue
        score->resetTaskQueue();
        // Only the gate needs clearing; the score and the network are written before it is set.
        setMem(gAntScoredReady, sizeof(gAntScoredReady), 0);
        // pre-scan any solution tx and add them to solution task queue
        for (unsigned int transactionIndex = 0; transactionIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; transactionIndex++)
        {
            if (!isZero(nextTickData.transactionDigests[transactionIndex]))
            {
                if (tsCurrentTickTransactionOffsets[transactionIndex])
                {
                    Transaction* transaction = ts.tickTransactions(tsCurrentTickTransactionOffsets[transactionIndex]);
                    ASSERT(transaction->checkValidity());
                    ASSERT(transaction->tick == system.tick);
                    const int spectrumIndex = ::spectrumIndex(transaction->sourcePublicKey);
                    if (spectrumIndex >= 0)
                    {
                        // Solution transactions
                        if (isZero(transaction->destinationPublicKey)
                            && transaction->amount >= MiningSolutionTransaction::minAmount()
                            && transaction->inputType == MiningSolutionTransaction::transactionType())
                        {
                            if (transaction->inputSize == MiningSolutionTransaction::minInputSize())
                            {
                                const m256i& solution_miningSeed = *(m256i*)transaction->inputPtr();
                                const m256i& solution_nonce = *(m256i*)(transaction->inputPtr() + 32);
                                m256i data[3] = { transaction->sourcePublicKey, solution_miningSeed, solution_nonce };
                                static_assert(sizeof(data) == 3 * 32, "Unexpected array size");
                                unsigned int flagIndices[2];
                                KangarooTwelve(data, sizeof(data), flagIndices, sizeof(flagIndices));
                                if (!(minerSolutionFlags[flagIndices[0] >> 6] & (1ULL << (flagIndices[0] & 63)))
                                    || !(minerSolutionFlags[flagIndices[1] >> 6] & (1ULL << (flagIndices[1] & 63))))
                                {
                                    score->addTask(scoreLegacySolutionTask, data, sizeof(data));
                                }
                            }
                        }
                        // Ant solutions ride the same async queue
                        else if (isZero(transaction->destinationPublicKey)
                            && transaction->amount >= AntColonyMiningSolutionTransaction::minAmount()
                            && transaction->inputType == AntColonyMiningSolutionTransaction::transactionType()
                            && transaction->inputSize == AntColonyMiningSolutionTransaction::minInputSize())
                        {
                            const AntColonyMiningSolutionTransaction* antTx =
                                (const AntColonyMiningSolutionTransaction*)transaction;
                            AntScoreTaskPayload task;
                            task.pubkey = antTx->sourcePublicKey;
                            task.nonce = antTx->nonce;
                            task.parentRef.tick = antTx->parentTick;
                            task.parentRef.solutionIndexInTick = antTx->parentSolutionIndexInTick;
                            task.anchorTick = antTx->anchorTick;
                            task.txIdx = transactionIndex;
                            // Skip anything this node has already looked at, accepted or not
                            unsigned int antFlagIndices[2];
                            computeAntSolutionFlagIndices(task.pubkey, task.nonce, task.parentRef, antFlagIndices);
                            if (!gAntTickSolutions.isSuperseded(transactionIndex) && !isAntSolutionSeen(antFlagIndices))
                            {
                                score->addTask(scoreAntSolutionTask, &task, sizeof(task));
                            }
                        }
                    }
                }
            }
        }
        PROFILE_SCOPE_END();

        {
            // Process solutions in this tick and store in cache. In parallel, request processors call
            // score->tryProcessOneTask() from their idle path to speed this up.
            PROFILE_NAMED_SCOPE("processTick(): process solutions");
            score->runUntilDone(processorNumber);
        }
        solutionTotalExecutionTicks = __rdtsc() - solutionProcessStartTick; // for tracking the time processing solutions

        // Process all transaction of the tick
        PROFILE_NAMED_SCOPE_BEGIN("processTick(): process transactions");
        unsigned int nTickLeaderTx = 0;
        unsigned int nProtocolTx = 0;
        unsigned int nContractTx = 0;
        unsigned int nOtherTx = 0;
        setMem(gTxObservation, sizeof(gTxObservation), 0);

        const m256i& tickLeaderKey = broadcastedComputors.computors.publicKeys[system.tick % NUMBER_OF_COMPUTORS];
        for (unsigned int transactionIndex = 0; transactionIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; transactionIndex++)
        {
            if (!isZero(nextTickData.transactionDigests[transactionIndex]))
            {
                if (tsCurrentTickTransactionOffsets[transactionIndex])
                {
                    Transaction* transaction = ts.tickTransactions(tsCurrentTickTransactionOffsets[transactionIndex]);
                    logger.registerNewTx(transaction->tick, transactionIndex);
                    processTickTransaction(transaction, transactionIndex, processorNumber);

                    // Multi-dim revenue: categorize this tx into the REVENUE_TX_DIM observation
                    if (isZero(transaction->destinationPublicKey))
                    {
                        const int srcIdx = computorIndex(transaction->sourcePublicKey);
                        if (srcIdx >= 0)
                        {
                            // [0,676) source-computor
                            gTxObservation[srcIdx]++;
                        }
                        else
                        {
                            // non-computor service -> transfer
                            gTxObservation[REVENUE_TX_DIM - 1]++;
                        }
                    }
                    else if (isPublicKeyOfContract(transaction->destinationPublicKey))
                    {
                        const unsigned int cidx = (unsigned int)transaction->destinationPublicKey.u64._0;
                        // [676, 676+contractCount)
                        gTxObservation[NUMBER_OF_COMPUTORS + cidx]++;
                    }
                    else
                    {
                        // user-to-user txs, other txs
                        gTxObservation[REVENUE_TX_DIM - 1]++;                    
                    }

                    if (transaction->sourcePublicKey == tickLeaderKey)
                    {
                        nTickLeaderTx++;
                    }
                    else if (isZero(transaction->destinationPublicKey))
                    {
                        nProtocolTx++;
                    }
                    else
                    {
                        if (isPublicKeyOfContract(transaction->destinationPublicKey))
                        {
                            nContractTx++;
                        }
                        else
                        {
                            nOtherTx++;
                        }
                    }
                }
                else
                {
                    while (true)
                    {
                        criticalSituation = 1;
                    }
                }
            }
        }
        // Record per-tick TX counts for offline revenue analysis (counted here where TX bodies are guaranteed present)
        {
            unsigned int tickOffset = system.tick - system.initialTick;
            if (tickOffset < MAX_NUMBER_OF_TICKS_PER_EPOCH)
            {
                gEpochRevenueData.perTickTxTickLeaderCount[tickOffset] = (unsigned short)nTickLeaderTx;
                gEpochRevenueData.perTickTxCount[tickOffset] = (unsigned short)(nProtocolTx + nContractTx + nOtherTx);
                gEpochRevenueData.perTickProtocolTxCount[tickOffset] = (unsigned short)nProtocolTx;
                gEpochRevenueData.perTickContractTxCount[tickOffset] = (unsigned short)nContractTx;
                gEpochRevenueData.perTickOtherTxCount[tickOffset] = (unsigned short)nOtherTx;

                revenueOnTick(tickOffset, gTxObservation);
            }
        }
        PROFILE_SCOPE_END();

        // Ant colony anchor for this non-empty tick, K12(tick || transactionDigest)
        {
            m256i anchorTxDigest;
            KangarooTwelve(&nextTickData, sizeof(TickData), &anchorTxDigest, 32);
            m256i anchorDigest;
            computeAntAnchorDigest(system.tick, anchorTxDigest, anchorDigest);
            gAntColony.recordAnchorDigest(system.tick, anchorDigest);
        }
    }
    else
    {
        // No tick data for this tick. Score it with a zero observation so that the centered tick at
        // tickOffset - REVENUE_HALF_WINDOW is finalized and the ring slot holds this tick's own data.
        const unsigned int tickOffset = system.tick - system.initialTick;
        if (tickOffset < MAX_NUMBER_OF_TICKS_PER_EPOCH)
        {
            setMem(gTxObservation, sizeof(gTxObservation), 0);
            revenueOnTick(tickOffset, gTxObservation);
        }
    }

    // Resend own oracle queries for share validation if they were scheduled for but not included in this tick.
    int currentQueryIndex = customQubicMiningStorage.getNextScheduledQueryIndexForTick(CustomMiningType::DOGE, /*currentQueryIndex=*/-1, system.tick);
    while (currentQueryIndex >= 0)
    {
        CustomQubicMiningStorage::OracleQueryInfo queryInfo = customQubicMiningStorage.getOracleQueryInfo(CustomMiningType::DOGE, currentQueryIndex);
        
        // Check if task is still active before rescheduling (revenue points can only be counted for active tasks).
        if (!customQubicMiningStorage.containsTask(CustomMiningType::DOGE, queryInfo.taskId))
        {
            customQubicMiningStorage.removeOracleQuery(CustomMiningType::DOGE, currentQueryIndex);
            currentQueryIndex = customQubicMiningStorage.getNextScheduledQueryIndexForTick(CustomMiningType::DOGE, currentQueryIndex, system.tick);
            continue;
        }

        for (unsigned int i = 0; i < computorSeedsCount; ++i)
        {
            if (computorPublicKeys[i] == queryInfo.sourcePublicKey)
            {
                unsigned int newScheduledTick = system.tick + CustomQubicMiningStorage::scheduleOracleQueryTickOffset;

                unsigned char buffer[sizeof(OracleUserQueryTransactionPrefix)
                    + sizeof(OI::DogeShareValidation::OracleQuery) + SIGNATURE_SIZE];

                auto* tx = reinterpret_cast<OracleUserQueryTransactionPrefix*>(buffer);
                tx->sourcePublicKey = computorPublicKeys[i];
                tx->destinationPublicKey = m256i::zero();
                tx->amount = 0;
                tx->tick = newScheduledTick;
                tx->inputType = OracleUserQueryTransactionPrefix::transactionType();
                tx->inputSize = OracleUserQueryTransactionPrefix::minInputSize() + sizeof(OI::DogeShareValidation::OracleQuery);
                tx->oracleInterfaceIndex = OI::DogeShareValidation::oracleInterfaceIndex;
                tx->timeoutMilliseconds = 30000;
                unsigned char* queryData = buffer + sizeof(OracleUserQueryTransactionPrefix);

                if (customQubicMiningStorage.getTypeSpecificOracleQuery(CustomMiningType::DOGE, currentQueryIndex, queryData))
                {
                    if (isMainMode()) // only main node should send oracle queries
                    {
                        // Sign and send tx
                        m256i digest;
                        KangarooTwelve(tx, sizeof(Transaction) + tx->inputSize, digest.m256i_u8, sizeof(digest));
                        sign(computorSubseeds[i].m256i_u8, computorPublicKeys[i].m256i_u8, digest.m256i_u8, tx->signaturePtr());
                        enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
                    }
                    customQubicMiningStorage.updateOracleQueryScheduledTick(CustomMiningType::DOGE, currentQueryIndex, newScheduledTick);
                }

                break;
            }
        }
        currentQueryIndex = customQubicMiningStorage.getNextScheduledQueryIndexForTick(CustomMiningType::DOGE, currentQueryIndex, system.tick);
    }

    // Generate subscription queries (may create queries that immediately timeout if the network was stuck)
    oracleEngine.generateSubscriptionQueries();

    // Check for oracle query timeouts (may schedule notification)
    oracleEngine.processTimeouts();

    // Check for OC invocation timeouts (PENDING_AUTH -> TIMEOUT)
    ocEngine.processTimeouts();

    // Push any newly AUTHORIZED bundles to configured OC machine peers
    ocEngine.deliverAuthorizedInvocations();

    // Notify contracts about successfully obtained oracle replies and about errors (using contract processor)
    const OracleNotificationData* oracleNotification = oracleEngine.getNotification();
    while (oracleNotification)
    {
        PROFILE_NAMED_SCOPE("processTick(): run oracle contract notification");
        logger.registerNewTx(system.tick, logger.SC_NOTIFICATION_TX);
        contractProcessorUserProcedureNotificationProc = userProcedureRegistry->get(oracleNotification->procedureId);
        contractProcessorUserProcedureNotificationInput = oracleNotification->inputBuffer;
        ASSERT(contractProcessorUserProcedureNotificationProc);
        ASSERT(contractProcessorUserProcedureNotificationProc->contractIndex == oracleNotification->contractIndex);
        ASSERT(contractProcessorUserProcedureNotificationProc->inputSize == oracleNotification->inputSize);
        ASSERT(contractProcessorUserProcedureNotificationInput);
        contractProcessorPhase = USER_PROCEDURE_NOTIFICATION_CALL;
        contractProcessorState = 1;
        WAIT_WHILE(contractProcessorState);

        oracleNotification = oracleEngine.getNotification();
    }

    // Process finished oracle user queries (doge mining share validation replies)
    const OracleQueryMetadata* finishedUserQuery = oracleEngine.getFinishedUserQuery();
    while (finishedUserQuery)
    {
        if (gBtcPriceFeed.isBound() && finishedUserQuery->queryId == gBtcPriceFeed.boundQueryId)
        {
            // The BTC price query for the next missing hour has finished.
            OI::Price::OracleReply priceReply;
            setMem(&priceReply, sizeof(priceReply), 0);
            bool replyOk = false;
            if (finishedUserQuery->status == ORACLE_QUERY_STATUS_SUCCESS)
            {
                replyOk = oracleEngine.getOracleReply(finishedUserQuery->queryId, &priceReply, sizeof(priceReply));
            }
            const unsigned int nextHourBefore = gBtcPriceFeed.image.nextHour;
            gBtcPriceFeed.onQueryFinished(finishedUserQuery->queryId, finishedUserQuery->status, replyOk,
                priceReply.numerator, priceReply.denominator, QPI::DateAndTime::now(), system.tick);
            if (gBtcPriceFeed.image.nextHour != nextHourBefore)
            {
                foldAppendedBtcPricePoint();
                applyPredictionTarget();
            }
        }
        else if (finishedUserQuery->interfaceIndex == OI::DogeShareValidation::oracleInterfaceIndex)
        {
            // Look up query tx to get query data.
            ASSERT(finishedUserQuery->type == ORACLE_QUERY_TYPE_USER_QUERY);
            ASSERT(ts.tickInCurrentEpochStorage(finishedUserQuery->queryTick));
            const uint64_t* tsTickTransactionOffsets
                = ts.tickTransactionOffsets.getByTickInCurrentEpoch(finishedUserQuery->queryTick);
            const uint32_t txSlotInTickData = finishedUserQuery->typeVar.user.queryTxIndex;
            ASSERT(txSlotInTickData < NUMBER_OF_TRANSACTIONS_PER_TICK);
            const auto* prevTx = (OracleUserQueryTransactionPrefix*)ts.tickTransactions.ptr(
                tsTickTransactionOffsets[txSlotInTickData]);
            ASSERT(finishedUserQuery->interfaceIndex == prevTx->oracleInterfaceIndex);
            if (prevTx->inputSize
                == OracleUserQueryTransactionPrefix::minInputSize() + sizeof(OI::DogeShareValidation::OracleQuery))
            {
                OI::DogeShareValidation::OracleReply reply;
                if (finishedUserQuery->status == ORACLE_QUERY_STATUS_SUCCESS
                    && oracleEngine.getOracleReply(finishedUserQuery->queryId, &reply, sizeof(reply)))
                {
                    // Oracle query was successful, remove from storage.
                    customQubicMiningStorage.removeOracleQuery(finishedUserQuery->interfaceIndex, finishedUserQuery->queryId);

                    // Oracle reply is available
                    if (reply.isValid)
                    {
                        // Share is valid: Count rev points if this share belongs to an active task (i.e. still contained
                        // in the customQubicMiningStorage) and this solution has not been counted before.
                        const auto* queryData = reinterpret_cast<const OI::DogeShareValidation::OracleQuery*>(prevTx->inputPtr() + OracleUserQueryTransactionPrefix::minInputSize());
                        unsigned char solutionBuffer[16];
                        copyMem(solutionBuffer, &queryData->solutionTime, 4);
                        copyMem(solutionBuffer + 4, &queryData->solutionNonce, 4);
                        copyMem(solutionBuffer + 8, &queryData->solutionExtraNonce2, 8);
                        m256i solutionHash;
                        KangarooTwelve(solutionBuffer, 16, solutionHash.m256i_u8, sizeof(solutionHash));
                        if (customQubicMiningStorage.countSolutionForRevenue(CustomMiningType::DOGE, queryData->jobId, solutionHash))
                        {
                            // TODO: Verify that the task description in the query matches the task description in the storage to decline revenue
                            // for comps tampering with the task description in their query. Not sure how likely this is to happen.
                            
                            ATOMIC_INC64(gDogeMiningStats.phaseV2.valid);
                            if (reply.compIndex < NUMBER_OF_COMPUTORS)
                            {
                                ACQUIRE(gDogeMiningSharesCountLock);
                                gDogeMiningSharesCount[reply.compIndex]++;
                                RELEASE(gDogeMiningSharesCountLock);
                            }
                        }
                    }
                    else
                    {
                        ATOMIC_INC64(gDogeMiningStats.phaseV2.invalid);
                    }
                }
                else
                {
                    // Oracle query failed -> resend user query tx if it is from own comp pool
                    for (unsigned int i = 0; i < computorSeedsCount; ++i)
                    {
                        if (computorPublicKeys[i] == prevTx->sourcePublicKey)
                        {
                            unsigned int newScheduledTick = system.tick + CustomQubicMiningStorage::scheduleOracleQueryTickOffset;
                            if (customQubicMiningStorage.increaseOracleQueryFailCounterAndReschedule(finishedUserQuery->interfaceIndex, finishedUserQuery->queryId, newScheduledTick)) // true if the fail counter could be increased without hitting max
                            {
                                if (isMainMode()) // only main node should send oracle queries
                                {
                                    // Copy and update tx
                                    __ScopedScratchpad scratchpad(MAX_TRANSACTION_SIZE, /*initZero=*/false);
                                    auto* tx = (OracleUserQueryTransactionPrefix*)scratchpad.ptr;
                                    const uint64_t txSizeWithoutSignature = sizeof(OracleUserQueryTransactionPrefix)
                                        + sizeof(OI::DogeShareValidation::OracleQuery);
                                    copyMem(tx, prevTx, txSizeWithoutSignature);
                                    tx->tick = newScheduledTick;

                                    // Sign and send tx
                                    m256i digest;
                                    KangarooTwelve(tx, sizeof(Transaction) + prevTx->inputSize, digest.m256i_u8, sizeof(digest));
                                    sign(computorSubseeds[i].m256i_u8, computorPublicKeys[i].m256i_u8, digest.m256i_u8, tx->signaturePtr());
                                    enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }
        finishedUserQuery = oracleEngine.getFinishedUserQuery();
    }

    // A bound BTC price query ends in the loop above; if it is not running here the node missed its result.
    if (gBtcPriceFeed.isBound())
    {
        gBtcPriceFeed.checkBoundQuery(oracleEngine.getOracleQueryStatus(gBtcPriceFeed.boundQueryId));
    }

    // The last executionFeeReport for the previous phase is published by comp <NUMBER_OF_COMPUTORS - 1> (0-indexed) in the last tick t1 of the
    // previous phase (t1 % NUMBER_OF_COMPUTORS == NUMBER_OF_COMPUTORS - 1) for inclusion in tick t2 = t1 + TICK_TRANSACTIONS_PUBLICATION_OFFSET.
    // Tick t2 corresponds to tick <TICK_TRANSACTIONS_PUBLICATION_OFFSET - 1> of the current phase.
    if (system.tick % NUMBER_OF_COMPUTORS == TICK_TRANSACTIONS_PUBLICATION_OFFSET - 1)
    {
        executionFeeReportCollector.processReports();
    }

    PROFILE_NAMED_SCOPE_BEGIN("processTick(): END_TICK");
    logger.registerNewTx(system.tick, logger.SC_END_TICK_TX);
    contractProcessorPhase = END_TICK;
    contractProcessorState = 1;
    WAIT_WHILE(contractProcessorState);
    PROFILE_SCOPE_END();

    getSpectrumDigest(etalonTick.saltedSpectrumDigest);
    getUniverseDigest(etalonTick.saltedUniverseDigest);
    getComputerDigest(etalonTick.saltedComputerDigest);

#if !defined(NDEBUG) && 1
    {
        CHAR16 dbgMsg[500];
        setText(dbgMsg, L"pending tx: tick/count");
        for (unsigned int i = system.tick; i < system.tick + ORACLE_REPLY_COMMIT_PUBLICATION_OFFSET; ++i)
        {
            appendText(dbgMsg, " ");
            appendNumber(dbgMsg, i, FALSE);
            appendText(dbgMsg, "/");
            appendNumber(dbgMsg, pendingTxsPool.getNumberOfPendingTickTxs(i), FALSE);
        }
        addDebugMessage(dbgMsg);
    }
#endif

    // prepare custom mining shares packet ONCE
    if (isMainMode())
    {
        // At the start of each DOGE broadcast cycle.
        // Also skip the begining of the epoch, because the no thing to do
        if (getTickInDogeBroadcastCycle() == 0)
        {
            PROFILE_NAMED_SCOPE("processTick(): prepare custom mining shares tx");
            // Prepare DOGE mining share broadcast TX (one per own computor; buffer only — send deferred)
            long long dogeMiningCountOverflow = 0;
            for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
            {
                ACQUIRE(gDogeMiningSharesCountLock);
                for (int k = 0; k < NUMBER_OF_COMPUTORS; k++)
                {
                    if (gDogeMiningSharesCount[k] > CUSTOM_MINING_SOLUTION_SHARES_COUNT_MAX_VAL)
                    {
                        if (gDogeMiningSharesCount[k] > dogeMiningCountOverflow)
                        {
                            dogeMiningCountOverflow = gDogeMiningSharesCount[k];
                        }
                        gDogeMiningSharesCount[k] = CUSTOM_MINING_SOLUTION_SHARES_COUNT_MAX_VAL;
                    }
                }
                gDogeMiningSharesCounter.registerNewShareCount(gDogeMiningSharesCount);
                RELEASE(gDogeMiningSharesCountLock);

                auto& dogePayload = gDogeMiningBroadcastTxBuffer[i].payload;
                dogePayload.transaction.sourcePublicKey = computorPublicKeys[ownComputorIndicesMapping[i]];
                dogePayload.transaction.destinationPublicKey = m256i::zero();
                dogePayload.transaction.amount = 0;
                dogePayload.transaction.tick = 0;
                dogePayload.transaction.inputType = DogeMiningShareTransaction::transactionType();
                dogePayload.transaction.inputSize = sizeof(dogePayload.packedScore) + sizeof(dogePayload.dataLock);
                gDogeMiningSharesCounter.compressNewSharesPacket(ownComputorIndices[i], dogePayload.packedScore);
                gDogeMiningBroadcastTxBuffer[i].isBroadcasted = false;
            }

            // Keep the max of overflow case
            ATOMIC_MAX64(gDogeMiningStats.maxOverflowShareCount, dogeMiningCountOverflow);

            // Reset the phase counter
            ACQUIRE(gDogeMiningSharesCountLock);
            setMem(gDogeMiningSharesCount, sizeof(gDogeMiningSharesCount), 0);
            RELEASE(gDogeMiningSharesCountLock);
        }
    }

    // If node is MAIN and has ID of tickleader for system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET,
    // prepare tickData and enqueue it
    for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
    {
        if ((system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET) % NUMBER_OF_COMPUTORS == ownComputorIndices[i])
        {
            if (system.tick > system.latestLedTick)
            {
                if (isMainMode())
                {
                    PROFILE_NAMED_SCOPE("processTick(): tick leader tick data construction");

                    // This is the tick leader in MAIN mode -> construct future tick data (selecting transactions to
                    // include into tick)
                    broadcastedFutureTickData.tickData.computorIndex = ownComputorIndices[i] ^ BroadcastFutureTickData::type(); // We XOR almost all packets with their type value to make sure an entity cannot be tricked into signing one thing while actually signing something else
                    broadcastedFutureTickData.tickData.epoch = system.epoch;
                    broadcastedFutureTickData.tickData.tick = system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET;

                    broadcastedFutureTickData.tickData.millisecond = utcTime.Nanosecond / 1000000;
                    broadcastedFutureTickData.tickData.second = utcTime.Second;
                    broadcastedFutureTickData.tickData.minute = utcTime.Minute;
                    broadcastedFutureTickData.tickData.hour = utcTime.Hour;
                    broadcastedFutureTickData.tickData.day = utcTime.Day;
                    broadcastedFutureTickData.tickData.month = utcTime.Month;
                    broadcastedFutureTickData.tickData.year = utcTime.Year - 2000;

                    m256i timelockPreimage[3];
                    static_assert(sizeof(timelockPreimage) == 3 * 32, "Unexpected array size");
                    timelockPreimage[0] = etalonTick.saltedSpectrumDigest;
                    timelockPreimage[1] = etalonTick.saltedUniverseDigest;
                    timelockPreimage[2] = etalonTick.saltedComputerDigest;
                    KangarooTwelve(timelockPreimage, sizeof(timelockPreimage), &broadcastedFutureTickData.tickData.timelock, sizeof(broadcastedFutureTickData.tickData.timelock));

                    unsigned int nextTxIndex = 0;
                    {
                        // insert & broadcast the BTC price query first, so it is started before pool transactions
                        if (makeAndBroadcastBtcPriceQueryTransaction(i, broadcastedFutureTickData, nextTxIndex))
                        {
                            nextTxIndex++;
                        }
                    }
                    unsigned int numPendingTickTxs = pendingTxsPool.getNumberOfPendingTickTxs(system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET);
                    pendingTxsPool.acquireLock();
                    for (unsigned int tx = 0; tx < numPendingTickTxs; ++tx)
                    {
// #if !defined(NDEBUG) && !defined(NO_UEFI)
//                         addDebugMessage(L"pendingTxsPool.get() call in processTick()");
// #endif
                        const Transaction* pendingTransaction = pendingTxsPool.getTx(system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET, tx);
                        if (pendingTransaction)
                        {
                            ASSERT(pendingTransaction->checkValidity());
                            const unsigned int transactionSize = pendingTransaction->totalSize();
                            ts.tickTransactions.acquireLock();
                            if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch)
                            {
                                ts.tickTransactionOffsets(pendingTransaction->tick, nextTxIndex) = ts.nextTickTransactionOffset;
                                copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), (void*)pendingTransaction, transactionSize);
                                const m256i* digest = pendingTxsPool.getDigest(system.tick + TICK_TRANSACTIONS_PUBLICATION_OFFSET, tx);
                                // digest should always be != nullptr because pendingTransaction != nullptr
                                ASSERT(digest);
                                broadcastedFutureTickData.tickData.transactionDigests[nextTxIndex] = digest ? *digest : m256i::zero();
                                ts.nextTickTransactionOffset += transactionSize;
                                nextTxIndex++;
                            }
                            ts.tickTransactions.releaseLock();
                        }
                        else
                        {
                            break;
                        }
                    }
                    pendingTxsPool.releaseLock();

                    {
                        // insert & broadcast vote counter tx
                        makeAndBroadcastTickVotesTransaction(i, broadcastedFutureTickData, nextTxIndex++);
                    }
                    {
                        // insert & broadcast DOGE mining score packet
                        if (makeAndBroadcastCustomMiningTransaction(gDogeMiningBroadcastTxBuffer, gDogeMiningSharesCounter, i, broadcastedFutureTickData, nextTxIndex))
                        {
                            nextTxIndex++;
                        }
                    }
                    {
                        // include execution fees tx for phase n - 1
                        if (makeAndBroadcastExecutionFeeTransaction(i, broadcastedFutureTickData, nextTxIndex))
                        {
                            nextTxIndex++;
                        }
                    }

                    for (; nextTxIndex < NUMBER_OF_TRANSACTIONS_PER_TICK; ++nextTxIndex)
                    {
                        broadcastedFutureTickData.tickData.transactionDigests[nextTxIndex] = m256i::zero();
                    }

                    setMem(broadcastedFutureTickData.tickData.contractFees, sizeof(broadcastedFutureTickData.tickData.contractFees), 0);

                    unsigned char digest[32];
                    KangarooTwelve(&broadcastedFutureTickData.tickData, sizeof(TickData) - SIGNATURE_SIZE, digest, sizeof(digest));
                    broadcastedFutureTickData.tickData.computorIndex ^= BroadcastFutureTickData::type();
                    sign(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8, digest, broadcastedFutureTickData.tickData.signature);

                    enqueueResponse(NULL, sizeof(broadcastedFutureTickData), BroadcastFutureTickData::type(), 0, &broadcastedFutureTickData);
                }

                system.latestLedTick = system.tick;
            }

            break;
        }
    }

    // Publish oracle reply commit and reveal transactions
    if (isMainMode())
    {
        unsigned char digest[32];
        void* txBuffer = commonBuffers.acquireBuffer(MAX_TRANSACTION_SIZE);
        {
            PROFILE_NAMED_SCOPE("processTick(): broadcast oracle reply transactions");
            const auto txTick = system.tick + ORACLE_REPLY_COMMIT_PUBLICATION_OFFSET;
            auto* tx = (OracleReplyCommitTransactionPrefix*)txBuffer;
            unsigned int txCount = 0;
            for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
            {
                const auto ownCompIdx = ownComputorIndicesMapping[i];
                const auto overallCompIdx = ownComputorIndices[i];
                unsigned int retCode = 0;
                do
                {
                    // create reply commit transaction in tx (without signature), returning:
                    // - 0 if no tx was created (no need to send reply commits)
                    // - UINT32_MAX if we all pending reply commits fitted into this one tx
                    // - otherwise, an index value that has to be passed to the next call for building another tx
                    retCode = oracleEngine.getReplyCommitTransaction(tx, overallCompIdx, txTick, retCode);
                    if (!retCode)
                        break;

                    // sign and broadcast tx
                    KangarooTwelve(tx, sizeof(Transaction) + tx->inputSize, digest, sizeof(digest));
                    sign(computorSubseeds[ownCompIdx].m256i_u8, computorPublicKeys[ownCompIdx].m256i_u8, digest, tx->signaturePtr());
                    enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
                    ++txCount;
                }
                while (retCode != UINT32_MAX);
            }

#if !defined(NDEBUG)
            if (txCount)
            {
                CHAR16 dbgMsg[300];
                setText(dbgMsg, L"oracleEngine.getReplyCommitTransaction(), tick ");
                appendNumber(dbgMsg, system.tick, FALSE);
                appendText(dbgMsg, ", txScheduleTick ");
                appendNumber(dbgMsg, txTick, FALSE);
                for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
                {
                    if (txTick % NUMBER_OF_COMPUTORS == ownComputorIndices[i])
                    {
                        appendText(dbgMsg, " (I am tick leader)");
                    }
                }
                appendText(dbgMsg, ", total number of tx ");
                appendNumber(dbgMsg, txCount, FALSE);
                appendText(dbgMsg, ", last tx queryId");
                unsigned short commitCount = tx->inputSize / sizeof(OracleReplyCommitTransactionItem);
                auto* commits = reinterpret_cast<OracleReplyCommitTransactionItem*>(tx->inputPtr());
                for (unsigned short i = 0; i < commitCount; ++i)
                {
                    appendText(dbgMsg, " ");
                    appendNumber(dbgMsg, commits[i].queryId, FALSE);
                }
                addDebugMessage(dbgMsg);
            }
#endif
        }

        {
            PROFILE_NAMED_SCOPE("processTick(): broadcast oracle reveal transactions");
            auto* tx = (OracleReplyRevealTransactionPrefix*)txBuffer;
            const auto txTick = system.tick + ORACLE_REPLY_REVEAL_PUBLICATION_OFFSET;
            const auto ownCompIdx = ownComputorIndicesMapping[0];
            const auto overallCompIdx = ownComputorIndices[0];
            // create reply reveal transaction in tx (without signature), returning:
            // - 0 if no tx was created (no need to send reply commits)
            // - otherwise, an index value that has to be passed to the next call for building another tx
            unsigned int retCode = 0;
            while ((retCode = oracleEngine.getReplyRevealTransaction(tx, overallCompIdx, txTick, retCode)) != 0)
            {
                // sign and broadcast tx
                KangarooTwelve(tx, sizeof(Transaction) + tx->inputSize, digest, sizeof(digest));
                sign(computorSubseeds[ownCompIdx].m256i_u8, computorPublicKeys[ownCompIdx].m256i_u8, digest, tx->signaturePtr());
                enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
            }
        }

        // Publish OcAuthSignatureTransactions for any new PENDING_AUTH invocations
        {
            PROFILE_NAMED_SCOPE("processTick(): broadcast OC auth signature transactions");
            const auto txTick = system.tick + OC_AUTH_SIGNATURE_PUBLICATION_OFFSET;
            auto* tx = (OcAuthSignatureTransactionPrefix*)txBuffer;
            for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
            {
                const auto ownCompIdx = ownComputorIndicesMapping[i];
                const auto overallCompIdx = ownComputorIndices[i];
                unsigned int retCode = 0;
                do
                {
                    retCode = ocEngine.getAuthSignatureTransaction(tx, overallCompIdx, txTick, retCode);
                    if (!retCode)
                        break;

                    // Sign each item individually with the computor's key (per-item signature
                    // over the canonical auth message). The engine left item.signature zeroed.
                    const unsigned short itemCount = *(const unsigned short*)tx->inputPtr();
                    auto* items = reinterpret_cast<OcAuthSignatureItem*>(tx->inputPtr() + 2 * sizeof(unsigned short));
                    m256i itemHash;
                    for (unsigned short itemIdx = 0; itemIdx < itemCount; ++itemIdx)
                    {
                        OcEngine::computeOcAuthMessageHash(
                            items[itemIdx].epoch,
                            items[itemIdx].interfaceIndex,
                            items[itemIdx].invocationId,
                            items[itemIdx].paramsDigest,
                            itemHash);
                        sign(
                            computorSubseeds[ownCompIdx].m256i_u8,
                            computorPublicKeys[ownCompIdx].m256i_u8,
                            (const unsigned char*)&itemHash,
                            items[itemIdx].signature);
                    }

                    // Sign and broadcast outer tx
                    KangarooTwelve(tx, sizeof(Transaction) + tx->inputSize, digest, sizeof(digest));
                    sign(computorSubseeds[ownCompIdx].m256i_u8, computorPublicKeys[ownCompIdx].m256i_u8, digest, tx->signaturePtr());
                    enqueueResponse(NULL, tx->totalSize(), BROADCAST_TRANSACTION, 0, tx);
                }
                while (retCode != UINT32_MAX);
            }
        }

        commonBuffers.releaseBuffer(txBuffer);
    }

    if (isMainMode())
    {
        // Publish solutions that were sent via BroadcastMessage as MiningSolutionTransaction
        PROFILE_NAMED_SCOPE("processTick(): broadcast solutions as tx (from BroadcastMessage)");
        for (unsigned int i = 0; i < computorSeedsCount; i++)
        {
            int solutionIndexToPublish = -1;

            // Select solution to publish as tx (and mark solutions as obsolete, whose mining seed does not match).
            // Primarily, consider solutions of the computor i that were already selected for tx before.
            unsigned int j;
            for (j = 0; j < system.numberOfSolutions; j++)
            {
                // solutionPublicationTicks[j] > 0 means the solution has already been selected for creating tx
                // but has neither been RECORDED (successfully processed by tx) nor marked OBSOLETE (outdated mining seed)
                if (solutionPublicationTicks[j] > 0
                    && system.solutions[j].computorPublicKey == computorPublicKeys[i])
                {
                    // Only consider this sol if the scheduled tick has passed already (tx not successful)
                    if (solutionPublicationTicks[j] <= (int)system.tick)
                    {
                        if (system.solutions[j].miningSeed == score->currentRandomSeed)
                        {
                            solutionIndexToPublish = j;
                            break;
                        }
                        else
                        {
                            solutionPublicationTicks[j] = SOLUTION_OBSOLETE_FLAG;
                        }
                    }
                }
            }
            // Secondarily, if no solution has been selected above, consider new solutions without previous tx
            if (j == system.numberOfSolutions)
            {
                for (j = 0; j < system.numberOfSolutions; j++)
                {
                    if (!solutionPublicationTicks[j]
                        && system.solutions[j].computorPublicKey == computorPublicKeys[i])
                    {
                        if (system.solutions[j].miningSeed == score->currentRandomSeed)
                        {
                            solutionIndexToPublish = j;
                            break;
                        }
                        else
                        {
                            solutionPublicationTicks[j] = SOLUTION_OBSOLETE_FLAG;
                        }
                    }
                }
            }

            if (solutionIndexToPublish >= 0)
            {
                // Compute tick offset, when to publish solution
                unsigned int publishingTickOffset = MIN_MINING_SOLUTIONS_PUBLICATION_OFFSET;

                // Prepare, sign, and broadcast the solution transaction
                MiningSolutionTransaction payload;
                payload.sourcePublicKey = computorPublicKeys[i];
                payload.destinationPublicKey = m256i::zero();
                payload.amount = MiningSolutionTransaction::minAmount();
                solutionPublicationTicks[solutionIndexToPublish] = payload.tick = system.tick + publishingTickOffset;
                payload.inputType = MiningSolutionTransaction::transactionType();
                payload.inputSize = MiningSolutionTransaction::minInputSize();
                payload.miningSeed = system.solutions[solutionIndexToPublish].miningSeed;
                payload.nonce = system.solutions[solutionIndexToPublish].nonce;
                payload.score = system.solutions[solutionIndexToPublish].score;
                payload.reserved = 0;

                unsigned char digest[32];
                KangarooTwelve(&payload, sizeof(Transaction) + MiningSolutionTransaction::minInputSize(), digest, sizeof(digest));
                sign(computorSubseeds[i].m256i_u8, computorPublicKeys[i].m256i_u8, digest, payload.signature);

                enqueueResponse(NULL, sizeof(payload), BROADCAST_TRANSACTION, 0, &payload);
            }

            // Re-publish the solutions that are not on chain
            publishAntSolutionFor(processorNumber, i);
        }
    }

#ifndef NDEBUG
    // Check that continuous updating of spectrum info is consistent with counting from scratch
    SpectrumInfo si;
    updateSpectrumInfo(si);
    if (si.numberOfEntities != spectrumInfo.numberOfEntities || si.totalAmount != spectrumInfo.totalAmount)
    {
        addDebugMessage(L"BUG DETECTED: Spectrum info of continuous updating is inconsistent with counting from scratch!");
    }
#endif

    // Update entity category populations and dust thresholds each 8 ticks
    if ((system.tick & 7) == 0)
        updateAndAnalzeEntityCategoryPopulations();
    logger.updateTick(system.tick);
}

OPTIMIZE_ON()

static void resetCustomMining()
{
    gDogeMiningSharesCounter.init();
    setMem(gDogeMiningSharesCount, sizeof(gDogeMiningSharesCount), 0);

    for (int i = 0; i < NUMBER_OF_COMPUTORS; ++i)
    {
        // Initialize the broadcast transaction buffer. Assume the all previous is broadcasted.
        gDogeMiningBroadcastTxBuffer[i].isBroadcasted = true;
    }

    // Clear all data of epoch
    gDogeMiningStats.epochReset();
}

static void beginEpoch()
{
    // This version doesn't support migration from contract IPO to contract operation!

    numberOfOwnComputorIndices = 0;

    broadcastedComputors.computors.epoch = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        broadcastedComputors.computors.publicKeys[i].setRandomValue();
    }
    setMem(&broadcastedComputors.computors.signature, sizeof(broadcastedComputors.computors.signature), 0);

#ifndef NDEBUG
    ts.checkStateConsistencyWithAssert();
    pendingTxsPool.checkStateConsistencyWithAssert();
#endif
    ts.beginEpoch(system.initialTick);
    pendingTxsPool.beginEpoch(system.initialTick);
    oracleEngine.beginEpoch();
    ocEngine.beginEpoch();
    voteCounter.init();
#ifndef NDEBUG
    ts.checkStateConsistencyWithAssert();
    pendingTxsPool.checkStateConsistencyWithAssert();
#endif
#if ADDON_TX_STATUS_REQUEST
    beginEpochTxStatusRequestAddOn(system.initialTick);
#endif

    setMem(solutionPublicationTicks, sizeof(solutionPublicationTicks), 0);
    setMem(faultyComputorFlags, sizeof(faultyComputorFlags), 0);

    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';

    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';

    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';

    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';

    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';

    score->initMemory();
    score->resetTaskQueue();
    setMem(minerSolutionFlags, NUMBER_OF_MINER_SOLUTION_FLAGS / 8, 0);
    setMem(gAntSolutionFlags, NUMBER_OF_ANT_SOLUTION_FLAGS / 8, 0);
    setMem((void*)minerPublicKeys, sizeof(minerPublicKeys), 0);
    setMem((void*)minerScores, sizeof(minerScores), 0xFF);
    setMem((void*)minerPredictionKeys, sizeof(minerPredictionKeys), 0xFF);
    setMem((void*)minerEntryOrders, sizeof(minerEntryOrders), 0);
    numberOfMiners = NUMBER_OF_COMPUTORS;
    setMem(competitorPublicKeys, sizeof(competitorPublicKeys), 0);
    setMem(competitorScores, sizeof(competitorScores), 0xFF);
    setMem(competitorPredictionKeys, sizeof(competitorPredictionKeys), 0xFF);
    setMem(competitorEntryOrders, sizeof(competitorEntryOrders), 0);
    setMem(competitorComputorStatuses, sizeof(competitorComputorStatuses), 0);
    ACQUIRE(gPredictionPhaseLock);
    gPredictionPhase.reset();
    RELEASE(gPredictionPhaseLock);
    minimumComputorScore = NO_MINER_SCORE;
    minimumCandidateScore = NO_MINER_SCORE;

    if (system.epoch < MAX_NUMBER_EPOCH && !score_engine::checkAlgoThreshold(solutionThreshold[system.epoch][score_engine::AlgoType::Bpp9000], score_engine::AlgoType::Bpp9000))
    {
        solutionThreshold[system.epoch][score_engine::AlgoType::Bpp9000] = BPP9000_SOLUTION_THRESHOLD_DEFAULT;
    }
    // Neuraxon slot is reserved (not minable); keep its threshold slot at the placeholder default.
    if (system.epoch < MAX_NUMBER_EPOCH)
    {
        solutionThreshold[system.epoch][score_engine::AlgoType::Neuraxon] = NEURAXON_SOLUTION_THRESHOLD_DEFAULT;
    }

    system.latestOperatorNonce = 0;
    system.numberOfSolutions = 0;
    setMem(system.solutions, sizeof(system.solutions), 0);
    setMem(system.futureComputors, sizeof(system.futureComputors), 0);

    resetCustomMining();
    setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    setMem(&gMultiDimRevenue, sizeof(gMultiDimRevenue), 0);
    // interior ticks finalized in revenueOnTick() depend on initialTick being correct all epoch.
    gMultiDimRevenue.initialTick = system.initialTick;

    // Reset resource testing digest at beginning of the epoch
    // there are many global variables that were init at declaration, may need to re-check all of them again
    resourceTestingDigest = 0;

    numberOfTransactions = 0;
#if TICK_STORAGE_AUTOSAVE_MODE
    ts.initMetaData(system.epoch); // for save/load state
#endif

    logger.reset(system.initialTick);

}


// called by tickProcessor() after system.tick has been incremented
static void endEpoch()
{
    logger.registerNewTx(system.tick, logger.SC_END_EPOCH_TX);
    contractProcessorPhase = END_EPOCH;
    contractProcessorState = 1;
    WAIT_WHILE(contractProcessorState);

    // treating endEpoch as a tick, start updating etalonTick:
    // this is the last tick of an epoch, should we set prevResourceTestingDigest to zero? nodes that start from scratch (for the new epoch)
    // would be unable to compute this value(!?)
    etalonTick.prevResourceTestingDigest = resourceTestingDigest;
    etalonTick.prevSpectrumDigest = spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1];
    getUniverseDigest(etalonTick.prevUniverseDigest);
    getComputerDigest(etalonTick.prevComputerDigest);
    etalonTick.prevTransactionBodyDigest = etalonTick.saltedTransactionBodyDigest;

    // Handle IPO
    finishIPOs();

    system.initialMillisecond = etalonTick.millisecond;
    system.initialSecond = etalonTick.second;
    system.initialMinute = etalonTick.minute;
    system.initialHour = etalonTick.hour;
    system.initialDay = etalonTick.day;
    system.initialMonth = etalonTick.month;
    system.initialYear = etalonTick.year;


    // Only issue qus if the max supply is not yet reached
    if (spectrumInfo.totalAmount + ISSUANCE_RATE <= MAX_SUPPLY)
    {

        // Collect DOGE mining scores
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
        {
            gEpochRevenueData.dogeMiningScore[i] = gDogeMiningSharesCounter.getSharesCount(i);
        }

        // Per-tick TX counts already recorded during processTick()
        gEpochRevenueData.initialTick = system.initialTick;
        gEpochRevenueData.totalTicks = system.tick - system.initialTick;

        // Fetch oracle revenue points (accumulated during epoch, reset at beginEpoch)
        {
            OracleRevenuePoints oracleRevPoints;
            oracleEngine.getRevenuePoints(oracleRevPoints);
            copyMemory(gEpochRevenueData.oracleScore, oracleRevPoints.computorRevPoints);
        }

        // Multi-dimension revenue paid to computors
        gMultiDimRevenue.totalTicks = system.tick - system.initialTick;
        computeMultiDimRevenue();

        // Get revenue donation data by calling contract GQMPROP::GetRevenueDonation()
        QpiContextUserFunctionCall qpiContext(GQMPROP::__contract_index);
        qpiContext.call(5, "", 0);
        ASSERT(qpiContext.outputSize == sizeof(GQMPROP::RevenueDonationT));
        const GQMPROP::RevenueDonationT* emissionDist = (GQMPROP::RevenueDonationT*)qpiContext.outputBuffer;

        // Compute revenue of computors and arbitrator
        long long arbitratorRevenue = ISSUANCE_RATE;
        constexpr long long issuancePerComputor = ISSUANCE_RATE / NUMBER_OF_COMPUTORS;
        for (unsigned int computorIndex = 0; computorIndex < NUMBER_OF_COMPUTORS; computorIndex++)
        {
            // Compute initial computor revenue, reducing arbitrator revenue
            long long revenue = gMultiDimRevenue.revenue[computorIndex];
            arbitratorRevenue -= revenue;

            // Reduce computor revenue based on revenue donation table agreed on by quorum
            for (unsigned long long i = 0; i < emissionDist->capacity(); ++i)
            {
                const GQMPROP::RevenueDonationEntry& rdEntry = emissionDist->get(i);
                if (isZero(rdEntry.destinationPublicKey))
                {
                    // There are no gaps in the table, so first empty entry means we are done
                    break;
                }
                if (rdEntry.millionthAmount > 0 && rdEntry.millionthAmount <= 1000000 && system.epoch >= rdEntry.firstEpoch)
                {
                    // Compute donation and update revenue
                    const long long donation = revenue * rdEntry.millionthAmount / 1000000;
                    revenue -= donation;

                    // Generate revenue donation
                    increaseEnergy(rdEntry.destinationPublicKey, donation);
                    const QuTransfer quTransfer = { m256i::zero(), rdEntry.destinationPublicKey, donation };
                    logger.logQuTransfer(quTransfer);
                    if (revenue)
                    {
                        notifyContractOfIncomingTransfer(m256i::zero(), rdEntry.destinationPublicKey, donation, QPI::TransferType::revenueDonation);
                    }
                }
            }

            // Generate computor revenue
            increaseEnergy(broadcastedComputors.computors.publicKeys[computorIndex], revenue);
            const QuTransfer quTransfer = { m256i::zero(), broadcastedComputors.computors.publicKeys[computorIndex], revenue };
            logger.logQuTransfer(quTransfer);
        }
        emissionDist = nullptr; qpiContext.freeBuffer(); // Free buffer holding revenue donation table, because we don't need it anymore

        // Generate arbitrator revenue
        increaseEnergy(arbitratorPublicKey, arbitratorRevenue);
        const QuTransfer quTransfer = { m256i::zero(), arbitratorPublicKey, arbitratorRevenue };
        logger.logQuTransfer(quTransfer);
    }

    // Stakes of the candidates still in the prediction queue go back to them.
    for (unsigned int i = 0; i < gPredictionPhase.count; i++)
    {
        const PredictionEntry& entry = gPredictionPhase.entries[i];
        if (!entry.computor && entry.stake > 0)
        {
            increaseEnergy(entry.publicKey, entry.stake);
            const QuTransfer quTransfer = { m256i::zero(), entry.publicKey, entry.stake };
            logger.logQuTransfer(quTransfer);
        }
    }

    // Reorganize spectrum hash map (also updates spectrumInfo)
    {
        ACQUIRE(spectrumLock);

        reorganizeSpectrum();

        RELEASE(spectrumLock);
    }

    assetsEndEpoch();
    {
        // this is the last logging event of the epoch
        // a hint message for 3rd party services the end of the epoch
        DummyCustomMessage dcm{ CUSTOM_MESSAGE_OP_END_EPOCH };
        logger.logCustomMessage(dcm);
    }
    logger.updateTick(system.tick);
#if PAUSE_BEFORE_CLEAR_MEMORY
    // re-open request processors for other services to query
    epochTransitionState = 0;
    WAIT_WHILE(epochTransitionWaitingRequestProcessors != 0);

    epochTransitionCleanMemoryFlag = 0;
    WAIT_WHILE(epochTransitionCleanMemoryFlag == 0); // wait until operator flip this flag to 1 to continue the beginEpoch procedures

    // close all request processors
    epochTransitionState = 1;
    WAIT_WHILE(epochTransitionWaitingRequestProcessors < nRequestProcessorIDs);
#endif

    system.epoch++;
    system.initialTick = system.tick;

    mainAuxStatus = ((mainAuxStatus & 1) << 1) | ((mainAuxStatus & 2) >> 1);
}


#if !START_NETWORK_FROM_SCRATCH

static bool haveSamePrevDigestsAndTime(const Tick& A, const Tick& B)
{
    return A.prevComputerDigest == B.prevComputerDigest &&
        A.prevResourceTestingDigest == B.prevResourceTestingDigest &&
        A.prevTransactionBodyDigest == B.prevTransactionBodyDigest &&
        A.prevSpectrumDigest == B.prevSpectrumDigest &&
        A.prevUniverseDigest == B.prevUniverseDigest &&
        *((unsigned long long*) & A.millisecond) == *((unsigned long long*) & B.millisecond);
}

// Try to pull quorum tick and update the etalonTick to correct timeStamp and digests.
// A corner case: this function can't get initial time+digests if more than 451 ID failed to switch the epoch.
// In this case, START_NETWORK_FROM_SCRATCH must be 1 to boot the network from scratch again, ie: first tick timestamp: 2022-04-13 12:00:00 UTC.
// On the first tick of an epoch after seamless transition, it contains the prevDigests of the last tick of last epoch, which can't be obtained
// by a node that starts from scratch.
static void initializeFirstTick()
{
    unsigned int uniqueVoteIndex[NUMBER_OF_COMPUTORS];
    int uniqueVoteCount[NUMBER_OF_COMPUTORS];
    int uniqueCount = 0;
    const unsigned int firstTickIndex = ts.tickToIndexCurrentEpoch(system.initialTick);
    while (!shutDownNode)
    {
        if (broadcastedComputors.computors.epoch == system.epoch)
        {
            // group ticks with same digest+timestamp and count votes (how many are in each group)
            setMem(uniqueVoteIndex, sizeof(uniqueVoteIndex), 0);
            setMem(uniqueVoteCount, sizeof(uniqueVoteCount), 0);
            uniqueCount = 0;

            const Tick* tsCompTicks = ts.ticks.getByTickIndex(firstTickIndex);
            for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
            {
                ts.ticks.acquireLock(i);
                const Tick* tick = &tsCompTicks[i];
                if (tick->epoch == system.epoch)
                {
                    // compare tick with all ticks with unique digest+timestamp that we have found before
                    int unique_idx = -1;
                    for (int j = 0; j < uniqueCount; j++) {
                        ts.ticks.acquireLock(uniqueVoteIndex[j]);
                        const Tick* unique = &tsCompTicks[uniqueVoteIndex[j]];
                        if (haveSamePrevDigestsAndTime(*unique , *tick))
                        {
                            unique_idx = j;
                            ts.ticks.releaseLock(uniqueVoteIndex[j]);
                            break;
                        }
                        ts.ticks.releaseLock(uniqueVoteIndex[j]);
                    }

                    if (unique_idx == -1)
                    {
                        // tick is not in array of unique votes -> add and init counter to 1
                        uniqueVoteIndex[uniqueCount] = i;
                        uniqueVoteCount[uniqueCount] = 1;
                        uniqueCount++;
                    }
                    else
                    {
                        // tick already is in array of unique ticks -> increment counter
                        uniqueVoteCount[unique_idx]++;
                    }
                }

                ts.ticks.releaseLock(i);
            }

            // if we have groups...
            if (uniqueCount > 0)
            {
                // find group with most votes
                int maxUniqueVoteCountIndex = 0;
                for (int i = 1; i < uniqueCount; i++)
                {
                    if (uniqueVoteCount[i] > uniqueVoteCount[maxUniqueVoteCountIndex])
                    {
                        maxUniqueVoteCountIndex = i;
                    }
                }
                
                int numberOfVote = uniqueVoteCount[maxUniqueVoteCountIndex];

                // accept the tick with most votes if it has more than 1/3 of quorum
                if (numberOfVote >= NUMBER_OF_COMPUTORS - QUORUM)
                {
                    ts.ticks.acquireLock(uniqueVoteIndex[maxUniqueVoteCountIndex]);
                    const Tick* unique = &tsCompTicks[uniqueVoteIndex[maxUniqueVoteCountIndex]];
                    ts.ticks.releaseLock(uniqueVoteIndex[maxUniqueVoteCountIndex]);
                    *((unsigned long long*) & etalonTick.millisecond) = *((unsigned long long*) & unique->millisecond);
                    etalonTick.prevComputerDigest = unique->prevComputerDigest;
                    etalonTick.prevResourceTestingDigest = unique->prevResourceTestingDigest;
                    etalonTick.prevSpectrumDigest = unique->prevSpectrumDigest;
                    etalonTick.prevUniverseDigest = unique->prevUniverseDigest;
                    etalonTick.prevTransactionBodyDigest = unique->prevTransactionBodyDigest;
                    return;
                }
            }
        }
        _mm_pause();
    }
}
#endif

#if TICK_STORAGE_AUTOSAVE_MODE

// Invalid snapshot data
static bool invalidateNodeStates(CHAR16* directory)
{
    return ts.saveInvalidateData(system.epoch, directory);
}

// can only called from main thread
static bool saveAllNodeStates()
{
    PROFILE_SCOPE();

#if !defined(NDEBUG)
    forceLogToConsoleAsAddDebugMessage = true;
#endif

    CHAR16 directory[16];
    setText(directory, L"ep");
    appendNumber(directory, system.epoch, false);

    logToConsole(L"Start saving node states from main thread");

    // Mark current snapshot metadata as invalid at the beginning.
    // Any reasons make the valid metadata can not be overwritten at the final step will keep this invalid file
    // and make the loadAllNodeStates see this saving as an invalid save.
    if (!invalidateNodeStates(directory))
    {
        logToConsole(L"Failed to init snapshot metadata");
        return false;
    }

    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 4] = L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 3] = L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 2] = L'0';
    setText(message, L"Saving spectrum to ");
    appendText(message, directory); appendText(message, L"/");
    appendText(message, SPECTRUM_FILE_NAME);
    logToConsole(message);
    if (!saveSpectrum(SPECTRUM_FILE_NAME, directory))
    {
        logToConsole(L"Failed to save spectrum");
        return false;
    }

    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 4] = L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 3] = L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 2] = L'0';
    setText(message, L"Saving universe to ");
    appendText(message, directory); appendText(message, L"/");
    appendText(message, UNIVERSE_FILE_NAME);
    logToConsole(message);
    if (!saveUniverse(UNIVERSE_FILE_NAME, directory))
    {
        logToConsole(L"Failed to save universe");
        return false;
    }
    if (!saveSnapshotUniverseIndex(L"snapshotUniverseIndex", directory))
        return false;

    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 2] = L'0';

    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 2] = L'0';

    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 2] = L'0';

    setText(message, L"Saving computer files");
    logToConsole(message);
    if (!saveContractStateFiles(directory))
    {
        logToConsole(L"Failed to save contract state files");
        return false;
    }
    if (!saveContractExecFeeFiles(directory, /*saveAccumulatedTime=*/true))
    {
        logToConsole(L"Failed to save contract execution fee files");
        return false;
    }

    setText(message, L"Saving system to system.snp");
    logToConsole(message);

    static unsigned short SYSTEM_SNAPSHOT_FILE_NAME[] = L"system.snp";
    long long savedSize = save(SYSTEM_SNAPSHOT_FILE_NAME, sizeof(system), (unsigned char*)&system, directory);
    if (savedSize != sizeof(system))
    {
        logToConsole(L"Failed to save system");
        return false;
    }
    
    score->saveScoreCache(system.epoch, directory);
    gAntColony.saveReplayCache(system.epoch, directory);
    
    copyMem(&nodeStateBuffer.etalonTick, &etalonTick, sizeof(etalonTick));
    copyMem(nodeStateBuffer.minerPublicKeys, (void*)minerPublicKeys, sizeof(minerPublicKeys));
    copyMem(nodeStateBuffer.minerScores, (void*)minerScores, sizeof(minerScores));
    copyMem(nodeStateBuffer.minerEntryOrders, (void*)minerEntryOrders, sizeof(minerEntryOrders));
    copyMem(nodeStateBuffer.competitorPublicKeys, (void*)competitorPublicKeys, sizeof(competitorPublicKeys));
    copyMem(nodeStateBuffer.competitorScores, (void*)competitorScores, sizeof(competitorScores));
    copyMem(&nodeStateBuffer.predictionPhase, &gPredictionPhase, sizeof(gPredictionPhase));
    copyMem(nodeStateBuffer.minerPredictionKeys, (void*)minerPredictionKeys, sizeof(minerPredictionKeys));
    copyMem(nodeStateBuffer.competitorPredictionKeys, (void*)competitorPredictionKeys, sizeof(competitorPredictionKeys));
    copyMem(nodeStateBuffer.competitorEntryOrders, (void*)competitorEntryOrders, sizeof(competitorEntryOrders));
    copyMem(nodeStateBuffer.competitorComputorStatuses, (void*)competitorComputorStatuses, sizeof(competitorComputorStatuses));
    copyMem(nodeStateBuffer.solutionPublicationTicks, (void*)solutionPublicationTicks, sizeof(solutionPublicationTicks));
    copyMem(nodeStateBuffer.faultyComputorFlags, (void*)faultyComputorFlags, sizeof(faultyComputorFlags));
    copyMem(&nodeStateBuffer.broadcastedComputors, (void*)&broadcastedComputors, sizeof(broadcastedComputors));
    copyMem(&nodeStateBuffer.resourceTestingDigest, &resourceTestingDigest, sizeof(resourceTestingDigest));
    nodeStateBuffer.currentRandomSeed = score->currentRandomSeed;
    nodeStateBuffer.numberOfMiners = numberOfMiners;
    nodeStateBuffer.numberOfTransactions = numberOfTransactions;    
    voteCounter.saveAllDataToArray(nodeStateBuffer.voteCounterData);
    gDogeMiningSharesCounter.saveAllDataToArray(nodeStateBuffer.dogeMiningSharesCounterData);

    CHAR16 NODE_STATE_FILE_NAME[] = L"snapshotNodeMiningState";
    savedSize = save(NODE_STATE_FILE_NAME, sizeof(nodeStateBuffer), (unsigned char*)&nodeStateBuffer, directory);
    logToConsole(L"Saving mining states");
    if (savedSize != sizeof(nodeStateBuffer))
    {
        logToConsole(L"Failed to save etalon tick and other states");
        return false;
    }

    // Save per-tick TX counts for offline revenue analysis (recorded during processTick)
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';
    savedSize = save(REVENUE_DATA_SNAPSHOT_FILE_NAME, sizeof(gEpochRevenueData), (unsigned char*)&gEpochRevenueData, directory);
    if (savedSize != sizeof(gEpochRevenueData))
    {
        logToConsole(L"Failed to save revenue data snapshot");
        return false;
    }

    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';
    savedSize = save(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME, sizeof(gMultiDimRevenue), (unsigned char*)&gMultiDimRevenue, directory);
    if (savedSize != sizeof(gMultiDimRevenue)) 
    {
        logToConsole(L"Failed to save multidim revenue");
        return false; 
    }

    CHAR16 SPECTRUM_DIGEST_FILE_NAME[] = L"snapshotSpectrumDigest";
    savedSize = save(SPECTRUM_DIGEST_FILE_NAME, spectrumDigestsSizeInByte, (unsigned char*)spectrumDigests, directory);
    logToConsole(L"Saving spectrum digests");
    if (savedSize != spectrumDigestsSizeInByte)
    {
        logToConsole(L"Failed to save spectrum digest");
        return false;
    }

    CHAR16 UNIVERSE_DIGEST_FILE_NAME[] = L"snapshotUniverseDigest";
    savedSize = save(UNIVERSE_DIGEST_FILE_NAME, assetDigestsSizeInBytes, (unsigned char*)assetDigests, directory);
    logToConsole(L"Saving universe digests");
    if (savedSize != assetDigestsSizeInBytes)
    {
        logToConsole(L"Failed to save universe digest");
        return false;
    }

    CHAR16 COMPUTER_DIGEST_FILE_NAME[] = L"snapshotComputerDigest";
    savedSize = save(COMPUTER_DIGEST_FILE_NAME, contractStateDigestsSizeInBytes, (unsigned char*)contractStateDigests, directory);
    logToConsole(L"Saving computer digests");
    if (savedSize != contractStateDigestsSizeInBytes)
    {
        logToConsole(L"Failed to save computer digest");
        return false;
    }

    CHAR16 MINER_SOL_FLAG_FILE_NAME[] = L"snapshotMinerSolutionFlag";
    logToConsole(L"Saving miner solution flags");
    savedSize = save(MINER_SOL_FLAG_FILE_NAME, NUMBER_OF_MINER_SOLUTION_FLAGS / 8, (unsigned char*)minerSolutionFlags, directory);
    if (savedSize != NUMBER_OF_MINER_SOLUTION_FLAGS / 8)
    {
        logToConsole(L"Failed to save miner solution flag");
        return false;
    }

    logToConsole(L"Saving ant solution flags");
    savedSize = save(ANT_SOL_FLAG_FILE_NAME, NUMBER_OF_ANT_SOLUTION_FLAGS / 8, (unsigned char*)gAntSolutionFlags, directory);
    if (savedSize != NUMBER_OF_ANT_SOLUTION_FLAGS / 8)
    {
        logToConsole(L"Failed to save ant solution flag");
        return false;
    }

    // Before the tick storage, whose metadata marks the snapshot valid: a valid snapshot always holds
    // the price series of its own tick.
    addEpochToFileName(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME, sizeof(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME) / sizeof(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME[0]), system.epoch);
    if (!btcFeedSaveSnapshotFile(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME, directory, gBtcPriceFeed, gBtcPriceFeedIoBuffer, system.epoch, system.tick))
    {
        logToConsole(L"Failed to save BTC price series snapshot");
        return false;
    }

    setText(message, L"Saving tick storage ");
    logToConsole(message);
    if (ts.trySaveToFile(system.epoch, system.tick, directory) != 0)
    {
        logToConsole(L"Failed to save tick storage");
        return false;
    }

#if !defined(NDEBUG)
    oracleEngine.checkStateConsistencyWithAssert();
#endif
    if (!gAntColony.saveSnapshot(system.epoch, directory, system.initialTick))
    {
        return false;
    }

    if (!oracleEngine.saveSnapshot(system.epoch, directory))
    {
        return false;
    }

    if (!ocEngine.saveSnapshot(system.epoch, directory))
    {
        return false;
    }

#if ADDON_TX_STATUS_REQUEST
    if (!saveStateTxStatus(numberOfTransactions, directory))
    {
        logToConsole(L"Failed to save tx status");
        return false;
    }
#endif
#if ENABLED_LOGGING
    logger.saveCurrentLoggingStates(directory);
#endif

#if !defined(NDEBUG)
    forceLogToConsoleAsAddDebugMessage = false;
#endif

    return true;
}

static bool loadAllNodeStates()
{
#if !defined(NDEBUG)
    forceLogToConsoleAsAddDebugMessage = true;
#endif

    CHAR16 directory[16];
    setText(directory, L"ep");
    appendNumber(directory, system.epoch, false);

    // No directory of all saved states. Start from scratch
    if (!checkDir(directory))
    {
        logToConsole(L"Not find epoch snapshot directory. Skip using node states snapshot.");
        return false;
    }
    else
    {
        logToConsole(L"Found epoch snapshot directory. Using node states snapshot.");
    }

#if ENABLED_LOGGING
    // Reject an unusable logging state here: returning false after node state has been loaded
    // would leave it partially applied
    {
        unsigned long long savedDigestsSz;
        if (!logger.checkLastLoggingStates(directory, savedDigestsSz))
        {
            logToConsole(L"Skip using node states snapshot.");
            return false;
        }
    }
#endif

    // The same for the BTC price series: a snapshot without a usable one cannot be used.
    addEpochToFileName(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME, sizeof(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME) / sizeof(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME[0]), system.epoch);
    if (!btcFeedReadSnapshotFile(BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME, directory, gBtcPriceFeedIoBuffer, system.epoch))
    {
        logToConsole(L"No usable BTC price series snapshot. Skip using node states snapshot.");
        return false;
    }

    // The same for the ant colony.
    if (!gAntColony.checkSnapshotVersion(system.epoch, directory))
    {
        logToConsole(L"No usable ant colony snapshot. Skip using node states snapshot.");
        return false;
    }

    if (ts.tryLoadFromFile(system.epoch, directory) != 0)
    {
        logToConsole(L"Failed to load tick storage");
        return false;
    }
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 4] = L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 3] = L'0';
    SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 2] = L'0';
    if (!loadSpectrum(SPECTRUM_FILE_NAME, directory))
    {
        logToConsole(L"Failed to load spectrum");
        return false;
    }

    // When loading from a snapshot, the universe index lists must not be rebuilt, because this may change the
    // order of asset iteration and lead to misalignment. Instead, the original index must be saved/loaded.
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 4] = L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 3] = L'0';
    UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 2] = L'0';
    if (!loadUniverse(UNIVERSE_FILE_NAME, directory, /*rebuildIndexLists=*/false))
    {
        logToConsole(L"Failed to load universe");
        return false;
    }
    if (!loadSnapshotUniverseIndex(L"snapshotUniverseIndex", directory))
        return false;

    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 2] = L'0';

    if (!loadContractStateFiles(directory, /*forceLoadFromFile=*/true))
    {
        logToConsole(L"Failed to load contract state files");
        return false;
    }

    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_EXEC_FEES_ACC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_ACC_FILE_NAME[0]) - 2] = L'0';

    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 4] = L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 3] = L'0';
    CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 2] = L'0';

    if (!loadContractExecFeeFiles(directory, /*loadAccumulatedTime=*/true))
    {
        logToConsole(L"Failed to load contract execution fee files");
        return false;
    }

    CHAR16 NODE_STATE_FILE_NAME[] = L"snapshotNodeMiningState";
    long long loadedSize = load(NODE_STATE_FILE_NAME, sizeof(nodeStateBuffer), (unsigned char*)&nodeStateBuffer, directory);
    if (loadedSize != sizeof(nodeStateBuffer))
    {
        logToConsole(L"Failed to load mining state");
        return false;
    }
    if (!nodeStateBuffer.predictionPhase.isValid())
    {
        logToConsole(L"Damaged prediction state in the mining state");
        return false;
    }
    if (nodeStateBuffer.numberOfMiners > MAX_NUMBER_OF_MINERS)
    {
        logToConsole(L"Damaged miner count in the mining state");
        return false;
    }
    copyMem(&etalonTick, &nodeStateBuffer.etalonTick, sizeof(etalonTick));
    copyMem((void*)minerPublicKeys, nodeStateBuffer.minerPublicKeys, sizeof(minerPublicKeys));
    copyMem((void*)minerScores, nodeStateBuffer.minerScores, sizeof(minerScores));
    copyMem((void*)minerEntryOrders, nodeStateBuffer.minerEntryOrders, sizeof(minerEntryOrders));
    copyMem((void*)competitorPublicKeys, nodeStateBuffer.competitorPublicKeys, sizeof(competitorPublicKeys));
    copyMem((void*)competitorScores, nodeStateBuffer.competitorScores, sizeof(competitorScores));
    copyMem(&gPredictionPhase, &nodeStateBuffer.predictionPhase, sizeof(gPredictionPhase));
    copyMem((void*)minerPredictionKeys, nodeStateBuffer.minerPredictionKeys, sizeof(minerPredictionKeys));
    copyMem((void*)competitorPredictionKeys, nodeStateBuffer.competitorPredictionKeys, sizeof(competitorPredictionKeys));
    copyMem((void*)competitorEntryOrders, nodeStateBuffer.competitorEntryOrders, sizeof(competitorEntryOrders));
    copyMem((void*)competitorComputorStatuses, nodeStateBuffer.competitorComputorStatuses, sizeof(competitorComputorStatuses));
    copyMem((void*)solutionPublicationTicks, nodeStateBuffer.solutionPublicationTicks, sizeof(solutionPublicationTicks));
    copyMem((void*)faultyComputorFlags, nodeStateBuffer.faultyComputorFlags, sizeof(faultyComputorFlags));
    copyMem((void*)&broadcastedComputors, &nodeStateBuffer.broadcastedComputors, sizeof(broadcastedComputors));
    copyMem(&resourceTestingDigest, &nodeStateBuffer.resourceTestingDigest, sizeof(resourceTestingDigest));
    numberOfMiners = nodeStateBuffer.numberOfMiners;
    initialRandomSeedFromPersistingState = nodeStateBuffer.currentRandomSeed;
    numberOfTransactions = nodeStateBuffer.numberOfTransactions;
    loadMiningSeedFromFile = true;
    voteCounter.loadAllDataFromArray(nodeStateBuffer.voteCounterData);
    gDogeMiningSharesCounter.loadAllDataFromArray(nodeStateBuffer.dogeMiningSharesCounterData);

    // Load per-tick TX counts for offline revenue analysis
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    REVENUE_DATA_SNAPSHOT_FILE_NAME[sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME) / sizeof(REVENUE_DATA_SNAPSHOT_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';
    const long long revenueFileSize = getFileSize(REVENUE_DATA_SNAPSHOT_FILE_NAME, directory);
    bool revenueDataLoaded = false;
    if (revenueFileSize == (long long)sizeof(gEpochRevenueData))
    {
        revenueDataLoaded = load(REVENUE_DATA_SNAPSHOT_FILE_NAME, sizeof(gEpochRevenueData), (unsigned char*)&gEpochRevenueData, directory)
            == (long long)sizeof(gEpochRevenueData);
    }
    else if (revenueFileSize > 0 && revenueFileSize <= (long long)defaultCommonBuffersSize)
    {
        // Saved with a different MAX_NUMBER_OF_TICKS_PER_EPOCH
        __ScopedScratchpad scratchpad(revenueFileSize, /*initZero=*/false);
        revenueDataLoaded = scratchpad.ptr
            && load(REVENUE_DATA_SNAPSHOT_FILE_NAME, revenueFileSize, (unsigned char*)scratchpad.ptr, directory) == revenueFileSize
            && remapEpochRevenueData((unsigned char*)scratchpad.ptr, revenueFileSize, gEpochRevenueData);
    }
    if (!revenueDataLoaded)
    {
        // Analysis data only; the revenue inputs in it are refilled at epoch end.
        // Zero marks the per-tick counts of this epoch as invalid for analysis.
        logToConsole(L"Revenue data snapshot load/remap failed (analysis data only), zeroing");
        setMem(&gEpochRevenueData, sizeof(gEpochRevenueData), 0);
    }

    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 4] = system.epoch / 100 + L'0';
    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 3] = (system.epoch % 100) / 10 + L'0';
    MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME) / sizeof(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[0]) - 2] = system.epoch % 10 + L'0';
    long long mdSize = load(MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME, sizeof(gMultiDimRevenue), (unsigned char*)&gMultiDimRevenue, directory);
    if (mdSize != sizeof(gMultiDimRevenue))
    {
        logToConsole(L"Failed to load multi dim revenue snapshot");
        return false;
    }

    // update own computor indices
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        for (unsigned int j = 0; j < computorSeedsCount; j++)
        {
            if (broadcastedComputors.computors.publicKeys[i] == computorPublicKeys[j])
            {
                ownComputorIndices[numberOfOwnComputorIndices] = i;
                ownComputorIndicesMapping[numberOfOwnComputorIndices++] = j;

                break;
            }
        }
    }

    static unsigned short SYSTEM_SNAPSHOT_FILE_NAME[] = L"system.snp";
    loadedSize = load(SYSTEM_SNAPSHOT_FILE_NAME, sizeof(system), (unsigned char*)&system, directory);
    if (loadedSize != sizeof(system))
    {
        logToConsole(L"Failed to load system");
        return false;
    }

    setMem(assetChangeFlags, ASSETS_CAPACITY / 8, 0);
    setMem(spectrumChangeFlags, sizeof(spectrumChangeFlags), 0);
    CHAR16 SPECTRUM_DIGEST_FILE_NAME[] = L"snapshotSpectrumDigest";
    loadedSize = load(SPECTRUM_DIGEST_FILE_NAME, spectrumDigestsSizeInByte, (unsigned char*)spectrumDigests, directory);
    logToConsole(L"Loading spectrum digests");
    if (loadedSize != spectrumDigestsSizeInByte)
    {
        logToConsole(L"Failed to load spectrum digest");
        return false;
    }

    CHAR16 UNIVERSE_DIGEST_FILE_NAME[] = L"snapshotUniverseDigest";
    loadedSize = load(UNIVERSE_DIGEST_FILE_NAME, assetDigestsSizeInBytes, (unsigned char*)assetDigests, directory);
    logToConsole(L"Loading universe digests");
    if (loadedSize != assetDigestsSizeInBytes)
    {
        logToConsole(L"Failed to load universe digest");
        return false;
    }

    CHAR16 COMPUTER_DIGEST_FILE_NAME[] = L"snapshotComputerDigest";
    loadedSize = load(COMPUTER_DIGEST_FILE_NAME, contractStateDigestsSizeInBytes, (unsigned char*)contractStateDigests, directory);
    logToConsole(L"Loading computer digests");
    if (loadedSize != contractStateDigestsSizeInBytes)
    {
        logToConsole(L"Failed to load computer digest");
        return false;
    }

    CHAR16 MINER_SOL_FLAG_FILE_NAME[] = L"snapshotMinerSolutionFlag";
    logToConsole(L"Loading miner solution flags");
    loadedSize = load(MINER_SOL_FLAG_FILE_NAME, NUMBER_OF_MINER_SOLUTION_FLAGS / 8, (unsigned char*)minerSolutionFlags, directory);
    if (loadedSize != NUMBER_OF_MINER_SOLUTION_FLAGS / 8)
    {
        logToConsole(L"Failed to load miner solution flag");
        return false;
    }

    logToConsole(L"Loading ant solution flags");
    loadedSize = load(ANT_SOL_FLAG_FILE_NAME, NUMBER_OF_ANT_SOLUTION_FLAGS / 8, (unsigned char*)gAntSolutionFlags, directory);
    if (loadedSize != NUMBER_OF_ANT_SOLUTION_FLAGS / 8)
    {
        logToConsole(L"Failed to load ant solution flag");
        return false;
    }

    // initialRandomSeedFromPersistingState, not score->currentRandomSeed, the scorer is not reseeded
    // until initialize() finishes, so this is the only restored copy available here.
    if (!gAntColony.loadSnapshot(system.epoch, directory,
        initialRandomSeedFromPersistingState,
        (unsigned int)getSolutionThreshold(score_engine::AlgoType::Bpp9000),
        system.initialTick))
    {
        return false;
    }
#ifndef NDEBUG
    {
        CHAR16 dbg[128];
        setText(dbg, L"[ant-colony] snapshot loaded, solutions=");
        appendNumber(dbg, gAntColony.solutionCount(), FALSE);
        logToConsole(dbg);
    }
#endif

    if (!oracleEngine.loadSnapshot(system.epoch, directory))
    {
        return false;
    }

    if (!ocEngine.loadSnapshot(system.epoch, directory))
    {
        return false;
    }
#if !defined(NDEBUG)
    oracleEngine.checkStateConsistencyWithAssert();
#endif

    // Read and checked at the start of the load
    if (!btcFeedAdoptSnapshot(gBtcPriceFeed, gBtcPriceFeedIoBuffer, system.tick))
    {
        logToConsole(L"Failed to load BTC price series snapshot");
        return false;
    }
    logBtcPriceSeries(L"BTC price series loaded,");

#if ADDON_TX_STATUS_REQUEST
    if (!loadStateTxStatus(numberOfTransactions, directory))
    {
        logToConsole(L"Failed to load tx status");
        return false;
    }
#endif

#if ENABLED_LOGGING
    logToConsole(L"Loading old logger...");
    if (!logger.loadLastLoggingStates(directory))
    {
        logToConsole(L"Failed to load logging state, discarding snapshot");
        return false;
    }
#endif

#if !defined(NDEBUG)
    forceLogToConsoleAsAddDebugMessage = false;
#endif

    return true;
}

#endif

// Count the number of future tick vote (system.tick + 1) and then update it to gFutureTickTotalNumberOfComputors
static void updateFutureTickCount()
{
    const unsigned int nextTick = system.tick + 1;
    const unsigned int nextTickIndex = ts.tickToIndexCurrentEpoch(nextTick);
    const Tick* tsCompTicks = ts.ticks.getByTickIndex(nextTickIndex);
    unsigned int futureTickTotalNumberOfComputors = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        if (tsCompTicks[i].epoch == system.epoch)
        {
            futureTickTotalNumberOfComputors++;
        }
    }
    gFutureTickTotalNumberOfComputors = futureTickTotalNumberOfComputors;
}

// find next tick data digest from next tick votes
// Scan all tick votes of the next tick (system.tick + 1):
// if there are 451+ (QUORUM) votes agree on the same transactionDigest - or 226+ (VETO) votes agree on empty tick
// then next tick digest is known (from the point of view of the node) - targetNextTickDataDigest
static void findNextTickDataDigestFromNextTickVotes()
{
    const unsigned int nextTick = system.tick + 1;
    const unsigned int nextTickIndex = ts.tickToIndexCurrentEpoch(nextTick);
    const Tick* tsCompTicks = ts.ticks.getByTickIndex(nextTickIndex);
    unsigned int numberOfEmptyNextTickTransactionDigest = 0;
    unsigned int numberOfUniqueNextTickTransactionDigests = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        if (tsCompTicks[i].epoch == system.epoch)
        {
            unsigned int j;
            for (j = 0; j < numberOfUniqueNextTickTransactionDigests; j++)
            {
                if (tsCompTicks[i].transactionDigest == uniqueNextTickTransactionDigests[j])
                {
                    break;
                }
            }
            if (j == numberOfUniqueNextTickTransactionDigests)
            {
                uniqueNextTickTransactionDigests[numberOfUniqueNextTickTransactionDigests] = tsCompTicks[i].transactionDigest;
                uniqueNextTickTransactionDigestCounters[numberOfUniqueNextTickTransactionDigests++] = 1;
            }
            else
            {
                uniqueNextTickTransactionDigestCounters[j]++;
            }

            if (isZero(tsCompTicks[i].transactionDigest))
            {
                numberOfEmptyNextTickTransactionDigest++;
            }
        }
    }
    unsigned int mostPopularUniqueNextTickTransactionDigestIndex = 0, totalUniqueNextTickTransactionDigestCounter = uniqueNextTickTransactionDigestCounters[0];
    for (unsigned int i = 1; i < numberOfUniqueNextTickTransactionDigests; i++)
    {
        if (uniqueNextTickTransactionDigestCounters[i] > uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex])
        {
            mostPopularUniqueNextTickTransactionDigestIndex = i;
        }
        totalUniqueNextTickTransactionDigestCounter += uniqueNextTickTransactionDigestCounters[i];
    }
    if (uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex] >= QUORUM)
    {
        targetNextTickDataDigest = uniqueNextTickTransactionDigests[mostPopularUniqueNextTickTransactionDigestIndex];
        targetNextTickDataDigestIsKnown = true;
    }
    else
    {
        if (numberOfEmptyNextTickTransactionDigest > NUMBER_OF_COMPUTORS - QUORUM
            || uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex] + (NUMBER_OF_COMPUTORS - totalUniqueNextTickTransactionDigestCounter) < QUORUM)
        {
            // Create empty tick
            targetNextTickDataDigest = m256i::zero();
            targetNextTickDataDigestIsKnown = true;
        }
    }
}

// working the same as findNextTickDataDigestFromNextTickVotes
// but it will scan current tick (system.tick) votes, instead of next tick
static void findNextTickDataDigestFromCurrentTickVotes()
{
    const unsigned int currentTickIndex = ts.tickToIndexCurrentEpoch(system.tick);
    const Tick* tsCompTicks = ts.ticks.getByTickIndex(currentTickIndex);
    unsigned int numberOfEmptyNextTickTransactionDigest = 0;
    unsigned int numberOfUniqueNextTickTransactionDigests = 0;
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        if (tsCompTicks[i].epoch == system.epoch)
        {
            unsigned int j;
            for (j = 0; j < numberOfUniqueNextTickTransactionDigests; j++)
            {
                if (tsCompTicks[i].expectedNextTickTransactionDigest == uniqueNextTickTransactionDigests[j])
                {
                    break;
                }
            }
            if (j == numberOfUniqueNextTickTransactionDigests)
            {
                uniqueNextTickTransactionDigests[numberOfUniqueNextTickTransactionDigests] = tsCompTicks[i].expectedNextTickTransactionDigest;
                uniqueNextTickTransactionDigestCounters[numberOfUniqueNextTickTransactionDigests++] = 1;
            }
            else
            {
                uniqueNextTickTransactionDigestCounters[j]++;
            }

            if (isZero(tsCompTicks[i].expectedNextTickTransactionDigest))
            {
                numberOfEmptyNextTickTransactionDigest++;
            }
        }
    }
    if (numberOfUniqueNextTickTransactionDigests)
    {
        unsigned int mostPopularUniqueNextTickTransactionDigestIndex = 0, totalUniqueNextTickTransactionDigestCounter = uniqueNextTickTransactionDigestCounters[0];
        for (unsigned int i = 1; i < numberOfUniqueNextTickTransactionDigests; i++)
        {
            if (uniqueNextTickTransactionDigestCounters[i] > uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex])
            {
                mostPopularUniqueNextTickTransactionDigestIndex = i;
            }
            totalUniqueNextTickTransactionDigestCounter += uniqueNextTickTransactionDigestCounters[i];
        }
        if (uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex] >= QUORUM)
        {
            targetNextTickDataDigest = uniqueNextTickTransactionDigests[mostPopularUniqueNextTickTransactionDigestIndex];
            targetNextTickDataDigestIsKnown = true;
        }
        else
        {
            if (numberOfEmptyNextTickTransactionDigest > NUMBER_OF_COMPUTORS - QUORUM
                || uniqueNextTickTransactionDigestCounters[mostPopularUniqueNextTickTransactionDigestIndex] + (NUMBER_OF_COMPUTORS - totalUniqueNextTickTransactionDigestCounter) < QUORUM)
            {
                targetNextTickDataDigest = m256i::zero();
                targetNextTickDataDigestIsKnown = true;
            }
        }
    }
}

// return number of current tick vote
static unsigned int countCurrentTickVote()
{
    const unsigned int currentTickIndex = ts.tickToIndexCurrentEpoch(system.tick);
    unsigned int tickTotalNumberOfComputors = 0;
    const Tick* tsCompTicks = ts.ticks.getByTickIndex(currentTickIndex);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        ts.ticks.acquireLock(i);

        if (tsCompTicks[i].epoch == system.epoch)
        {
            tickTotalNumberOfComputors++;
        }

        ts.ticks.releaseLock(i);
    }
    return tickTotalNumberOfComputors;
}

// This function scans through all transactions digest in next tickData
// and look for those txs in local memory (pending txs and tickstorage). If a transaction doesn't exist, it will try to update requestedTickTransactions
// The main loop (MAIN thread) will try to fetch missing txs based on the data inside requestedTickTransactions.
// This function also counts numberOfNextTickTransactions and numberOfKnownNextTickTransactions for checking if all tx are in tick tx storage.
// Current code assumes the limits:
// - 1 tx per source publickey per tick
// - 128 txs per computor publickey per tick
// Note requestedTickTransactions.transactionFlags are set to 0 for tx we want to request and 1 for tx we are not interested in
static void prepareNextTickTransactions()
{
    const unsigned int nextTick = system.tick + 1;
    const unsigned int nextTickIndex = ts.tickToIndexCurrentEpoch(nextTick);

    nextTickTransactionsSemaphore = 1; // signal a flag for displaying on the console log


    // unknownTransactions is set to 1 if a transaction is missing in the local storage
    unsigned long long unknownTransactions[NUMBER_OF_TRANSACTIONS_PER_TICK / 64];
    setMem(unknownTransactions, sizeof(unknownTransactions), 0);
    const auto* tsNextTickTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(nextTickIndex);
    
    // This function maybe called multiple times per tick due to lack of data (txs or votes)
    // Here we do a simple pre scan to check txs via tsNextTickTransactionOffsets (already processed - aka already copying from pendingTransaction array to tickTransaction)
    // Mark all transaction that are not in the tickStorage as missing
    for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK; i++)
    {
        if (!isZero(nextTickData.transactionDigests[i]))
        {
            numberOfNextTickTransactions++;

            ts.tickTransactions.acquireLock();

            if (tsNextTickTransactionOffsets[i])
            {
                const Transaction* transaction = ts.tickTransactions(tsNextTickTransactionOffsets[i]);
                ASSERT(transaction->checkValidity());
                ASSERT(transaction->tick == nextTick);
                unsigned char digest[32];
                KangarooTwelve(transaction, transaction->totalSize(), digest, sizeof(digest));
                if (digest == nextTickData.transactionDigests[i])
                {
                    numberOfKnownNextTickTransactions++;
                }
                else
                {
                    unknownTransactions[i >> 6] |= (1ULL << (i & 63));
                }
            }
            else
            {
                unknownTransactions[i >> 6] |= (1ULL << (i & 63));
            }
            ts.tickTransactions.releaseLock();
        }
    }

    if (numberOfKnownNextTickTransactions != numberOfNextTickTransactions)
    {
        // Checks if any of the missing transactions is available in the pending transaction pool and remove unknownTransaction flag if found

        unsigned int numPendingTickTxs = pendingTxsPool.getNumberOfPendingTickTxs(nextTick);
        pendingTxsPool.acquireLock();
        for (unsigned int i = 0; i < numPendingTickTxs; ++i)
        {
// #if !defined(NDEBUG) && !defined(NO_UEFI)
//             addDebugMessage(L"pendingTxsPool.get() call in prepareNextTickTransactions()");
// #endif
            Transaction* pendingTransaction = pendingTxsPool.getTx(nextTick, i);
            if (pendingTransaction)
            {
                ASSERT(pendingTransaction->checkValidity());
                auto* tsPendingTransactionOffsets = ts.tickTransactionOffsets.getByTickInCurrentEpoch(pendingTransaction->tick);

                const m256i* digest = pendingTxsPool.getDigest(nextTick, i);
                if (digest)
                {
                    for (unsigned int j = 0; j < NUMBER_OF_TRANSACTIONS_PER_TICK; j++)
                    {
                        if (unknownTransactions[j >> 6] & (1ULL << (j & 63)))
                        {
                            if (*digest == nextTickData.transactionDigests[j])
                            {
                                ts.tickTransactions.acquireLock();
                                // write tx to tick tx storage, no matter if tsNextTickTransactionOffsets[i] is 0 (new tx)
                                // or not (tx with digest that doesn't match tickData needs to be overwritten)
                                {
                                    const unsigned int transactionSize = pendingTransaction->totalSize();
                                    if (ts.nextTickTransactionOffset + transactionSize <= ts.tickTransactions.storageSpaceCurrentEpoch)
                                    {
                                        tsPendingTransactionOffsets[j] = ts.nextTickTransactionOffset;
                                        copyMem(ts.tickTransactions(ts.nextTickTransactionOffset), pendingTransaction, transactionSize);
                                        ts.nextTickTransactionOffset += transactionSize;

                                        numberOfKnownNextTickTransactions++;
                                    }
                                }
                                ts.tickTransactions.releaseLock();

                                unknownTransactions[j >> 6] &= ~(1ULL << (j & 63));

                                break;         
                            }
                        }
                    }
                }
            }
        }
        pendingTxsPool.releaseLock();

        // At this point unknownTransactions is set to 1 for all transactions that are unknown
        // Update requestedTickTransactions the list of txs that not exist in memory so the MAIN loop can try to fetch them from peers
        // We prepare the transactionFlags so that missing transactions are set to 0 (initialized to all 1)
        // As processNextTickTransactions returns tx for which the flag ist set to 0 (tx with flag set to 1 are not returned)

        // We check if the last tickTransactionRequest it already sent
        // Lock guards .tick and .transactionFlags against concurrent reads/writes from the main thread.
        LockGuard guard(requestedTickTransactionsLock);
        if (requestedTickTransactions.requestedTickTransactions.tick == 0)
        {
            // Initialize transactionFlags to one so that by default we do not request any transaction
            setMem(requestedTickTransactions.requestedTickTransactions.transactionFlags, sizeof(requestedTickTransactions.requestedTickTransactions.transactionFlags), 0xff);
            for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK; i++)
            {
                if (unknownTransactions[i >> 6] & (1ULL << (i & 63)))
                {
                    requestedTickTransactions.requestedTickTransactions.transactionFlags[i >> 3] &= ~(1 << (i & 7));
                }
            }
        }
    }
    nextTickTransactionsSemaphore = 0;
}


// Computes the digest of all tx bodies of a certain tick and saves it in etalonTick (4 bytes)
// This function can only be called by tickProcessor
static void computeTxBodyDigestBase(const int tick)
{
    ASSERT(nextTickData.epoch == system.epoch); // nextTickData need to be valid

    txBodyDigestStream.init();

    const unsigned int tickIndex = ts.tickToIndexCurrentEpoch(tick);
    const auto* tsTransactionOffsets = ts.tickTransactionOffsets.getByTickIndex(tickIndex);

    for (unsigned int i = 0; i < NUMBER_OF_TRANSACTIONS_PER_TICK; i++)
    {
        if (!isZero(nextTickData.transactionDigests[i]))
        {
            // TODO: Optimization to check: We have the ts locked for the whole K12_Update.
            //       It might be worth to copy the transaction and release lock before update the K12 state.
            // TODO: Here we check each Tx against the nextTickData again (before we did it in prepareNextTickTransactions
            //       Might be worth to do only do it once.
            ts.tickTransactions.acquireLock();

            if (tsTransactionOffsets[i]) {
                const Transaction* transaction = ts.tickTransactions(tsTransactionOffsets[i]);

                if (transaction->checkValidity() && transaction->tick == tick) {
                    unsigned char digest[32];
                    KangarooTwelve(transaction, transaction->totalSize(), digest, sizeof(digest));
                    if (digest == nextTickData.transactionDigests[i])
                    {
                        txBodyDigestStream.update(transaction, transaction->totalSize());
                    }
                }
#if !defined(NDEBUG)
                else
                {
                    setText(message, L"txBodyDigest: Transaction verification failed");
                    addDebugMessage(message);
                }
#endif
            }

            ts.tickTransactions.releaseLock();
        }
    }

    // the tx body digest is the first 4 bytes of the K12 output
    unsigned char txBodyDigest[32];
    txBodyDigestStream.finalize(txBodyDigest);
    copyMem(&etalonTick.saltedTransactionBodyDigest, txBodyDigest, sizeof(etalonTick.saltedTransactionBodyDigest));
}

// special procedure to sign the tick vote
static void signTickVote(const unsigned char* subseed, const unsigned char* publicKey, const unsigned char* messageDigest, unsigned char* signature)
{
    PROFILE_SCOPE();

    signWithRandomK_incremental(subseed, publicKey, messageDigest, signature, TARGET_TICK_VOTE_SIGNATURE);
    return;
}

#if USE_PARALLEL_SIGN_VOTES
// Racing variant for parallelSignVotes straggler-racing. Same mandatory PoW (signWithRandomK + verify until
// score <= TARGET_TICK_VOTE_SIGNATURE), but writes into the caller's scratch buffer and BAILS the moment
// `done` is observed set — i.e. another core already produced a valid signature for this same index.
// Returns true with a valid signature in outSig, or false if it bailed. The pool's processTask() commits
// outSig into the real slot only if it wins the done-CAS, so concurrent racers on one index never tear the
// signature and exactly one valid signature is kept. Any valid signature is consensus-acceptable,
// so racing different random K across cores is safe.
static bool signTickVoteRacing(const unsigned char* subseed, const unsigned char* publicKey, const unsigned char* messageDigest, unsigned char* outSig, volatile int* done)
{
    PROFILE_SCOPE();

    if (*done) return false; // skip starting if another core already won
    signWithRandomK_incremental(subseed, publicKey, messageDigest, outSig, TARGET_TICK_VOTE_SIGNATURE, done);
    return true;
}
#endif

// Signed votes of the latest created tick, re-sent unchanged by resendStoredTickVotes()
static BroadcastTick perIndexBroadcastTick[NUMBER_OF_COMPUTORS];
static unsigned int storedTickVotesCount = 0;
static unsigned int storedTickVotesTick = 0;
static unsigned short storedTickVotesEpoch = 0;

// broadcast all tickVotes from all IDs in this node
static void broadcastTickVotes()
{
#if USE_PARALLEL_SIGN_VOTES
    // Parallelize the per-own-index signing across the request-processor pool.
    // Phase 1 (prepare BroadcastTick + per-index K12 hashing) and
    // Phase 3 (enqueueResponse) stay sequential on the ticker;
    // Phase 2 (signTickVote) is dispatched as independent tasks.
    // Each task writes to its own perIndexBroadcastTick[i].signature so workers don't race.
    static unsigned char perIndexDigest[NUMBER_OF_COMPUTORS][32];

    const unsigned int n = numberOfOwnComputorIndices;

    // Phase 1: prepare data for each index (sequential, cheap K12 hashes).
    for (unsigned int i = 0; i < n; i++)
    {
        BroadcastTick& bt = perIndexBroadcastTick[i];
        copyMem(&bt.tick, &etalonTick, sizeof(Tick));
        bt.tick.computorIndex = ownComputorIndices[i] ^ BroadcastTick::type();
        bt.tick.epoch = system.epoch;
        m256i saltedData[2];
        saltedData[0] = computorPublicKeys[ownComputorIndicesMapping[i]];
        saltedData[1].m256i_u32[0] = resourceTestingDigest;
        KangarooTwelve(saltedData, 32 + sizeof(resourceTestingDigest), &bt.tick.saltedResourceTestingDigest, sizeof(bt.tick.saltedResourceTestingDigest));

        saltedData[1] = etalonTick.saltedSpectrumDigest;
        KangarooTwelve64To32(saltedData, &bt.tick.saltedSpectrumDigest);

        saltedData[1] = etalonTick.saltedUniverseDigest;
        KangarooTwelve64To32(saltedData, &bt.tick.saltedUniverseDigest);

        saltedData[1] = etalonTick.saltedComputerDigest;
        KangarooTwelve64To32(saltedData, &bt.tick.saltedComputerDigest);

        saltedData[1] = m256i::zero();
        saltedData[1].m256i_u32[0] = etalonTick.saltedTransactionBodyDigest;
        KangarooTwelve(saltedData, 32 + sizeof(etalonTick.saltedTransactionBodyDigest), &bt.tick.saltedTransactionBodyDigest, sizeof(bt.tick.saltedTransactionBodyDigest));

        KangarooTwelve(&bt.tick, sizeof(Tick) - SIGNATURE_SIZE, perIndexDigest[i], 32);
        bt.tick.computorIndex ^= BroadcastTick::type();

        // Wire up this task: sign(subseed, publicKey, digest) -> signature
        parallelSignVotes.tasks[i].subseed = computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8;
        parallelSignVotes.tasks[i].publicKey = computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8;
        parallelSignVotes.tasks[i].messageDigest = perIndexDigest[i];
        parallelSignVotes.tasks[i].signature = bt.tick.signature;
    }

    // Phase 2: dispatch all signing work to the request-processor pool.
    if (n > 0)
    {
        parallelSignVotes.dispatchAll((int)n);
        parallelSignVotes.waitAll();
    }

    // Phase 3: enqueue broadcast for each prepared+signed BroadcastTick.
    for (unsigned int i = 0; i < n; i++)
    {
        enqueueResponse(NULL, sizeof(BroadcastTick), BroadcastTick::type(), 0, &perIndexBroadcastTick[i]);
        // NOTE: here we don't copy these votes to memory, instead we wait other nodes echoing these votes back because:
        // - if own votes don't get echoed back, that indicates this node has internet/topo issue, and need to reissue vote (F9)
        // - all votes need to be processed in a single place of code (for further handling)
        // - all votes are treated equally (own votes and their votes)
    }
#else
    const unsigned int n = numberOfOwnComputorIndices;
    BroadcastTick broadcastTick;
    copyMem(&broadcastTick.tick, &etalonTick, sizeof(Tick));
    for (unsigned int i = 0; i < n; i++)
    {
        broadcastTick.tick.computorIndex = ownComputorIndices[i] ^ BroadcastTick::type();
        broadcastTick.tick.epoch = system.epoch;
        m256i saltedData[2];
        saltedData[0] = computorPublicKeys[ownComputorIndicesMapping[i]];
        saltedData[1].m256i_u32[0] = resourceTestingDigest;
        KangarooTwelve(saltedData, 32 + sizeof(resourceTestingDigest), &broadcastTick.tick.saltedResourceTestingDigest, sizeof(broadcastTick.tick.saltedResourceTestingDigest));

        saltedData[1] = etalonTick.saltedSpectrumDigest;
        KangarooTwelve64To32(saltedData, &broadcastTick.tick.saltedSpectrumDigest);

        saltedData[1] = etalonTick.saltedUniverseDigest;
        KangarooTwelve64To32(saltedData, &broadcastTick.tick.saltedUniverseDigest);

        saltedData[1] = etalonTick.saltedComputerDigest;
        KangarooTwelve64To32(saltedData, &broadcastTick.tick.saltedComputerDigest);

        saltedData[1] = m256i::zero();
        saltedData[1].m256i_u32[0] = etalonTick.saltedTransactionBodyDigest;
        KangarooTwelve(saltedData, 32 + sizeof(etalonTick.saltedTransactionBodyDigest), &broadcastTick.tick.saltedTransactionBodyDigest, sizeof(broadcastTick.tick.saltedTransactionBodyDigest));

        unsigned char digest[32];
        KangarooTwelve(&broadcastTick.tick, sizeof(Tick) - SIGNATURE_SIZE, digest, sizeof(digest));
        broadcastTick.tick.computorIndex ^= BroadcastTick::type();
        signTickVote(computorSubseeds[ownComputorIndicesMapping[i]].m256i_u8, computorPublicKeys[ownComputorIndicesMapping[i]].m256i_u8, digest, broadcastTick.tick.signature);
        copyMem(&perIndexBroadcastTick[i], &broadcastTick, sizeof(broadcastTick));


        enqueueResponse(NULL, sizeof(broadcastTick), BroadcastTick::type(), 0, &broadcastTick);
        // NOTE: here we don't copy these votes to memory, instead we wait other nodes echoing these votes back because:
        // - if own votes don't get echoed back, that indicates this node has internet/topo issue, and need to reissue vote (F9)
        // - all votes need to be processed in a single place of code (for further handling)
        // - all votes are treated equally (own votes and their votes)
    }
#endif
    storedTickVotesCount = n;
    storedTickVotesTick = system.tick;
    storedTickVotesEpoch = system.epoch;
}

static bool haveStoredTickVotes()
{
    return storedTickVotesTick == system.tick && storedTickVotesEpoch == system.epoch;
}

// Re-send the votes of the current tick unchanged. A rebuilt vote can differ from the first one (e.g. in
// expectedNextTickTransactionDigest after a timeout discard) and receivers keep only the first one.
// Returns false if no votes of the current tick are stored. Tick processor only.
static bool resendStoredTickVotes()
{
    if (!haveStoredTickVotes())
    {
        return false;
    }
    if (isMainMode())
    {
        for (unsigned int i = 0; i < storedTickVotesCount; i++)
        {
            enqueueResponse(NULL, sizeof(BroadcastTick), BroadcastTick::type(), 0, &perIndexBroadcastTick[i]);
        }
    }
    return true;
}

// count the votes of current tick (system.tick) and compare it with etalonTick
// tickNumberOfComputors: total number of votes that have matched digests with this node states
// tickTotalNumberOfComputors: total number of received votes
// NOTE: this doesn't compare expectedNextTickTransactionDigest
static void updateVotesCount(unsigned int& tickNumberOfComputors, unsigned int& tickTotalNumberOfComputors)
{
    const unsigned int currentTickIndex = ts.tickToIndexCurrentEpoch(system.tick);
    const Tick* tsCompTicks = ts.ticks.getByTickIndex(currentTickIndex);
    for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        ts.ticks.acquireLock(i);

        const Tick* tick = &tsCompTicks[i];
        if (tick->epoch == system.epoch)
        {
            tickTotalNumberOfComputors++;

            if (*((unsigned long long*) & tick->millisecond) == *((unsigned long long*) & etalonTick.millisecond)
                && tick->prevSpectrumDigest == etalonTick.prevSpectrumDigest
                && tick->prevUniverseDigest == etalonTick.prevUniverseDigest
                && tick->prevComputerDigest == etalonTick.prevComputerDigest
                && tick->transactionDigest == etalonTick.transactionDigest)
            {
                m256i saltedData[2];
                m256i saltedDigest;
                saltedData[0] = broadcastedComputors.computors.publicKeys[tick->computorIndex];
                saltedData[1].m256i_u32[0] = resourceTestingDigest;
                KangarooTwelve(saltedData, 32 + sizeof(resourceTestingDigest), &saltedDigest, sizeof(resourceTestingDigest));
                if (tick->saltedResourceTestingDigest == saltedDigest.m256i_u32[0])
                {
                    saltedData[1] = etalonTick.saltedSpectrumDigest;
                    KangarooTwelve64To32(saltedData, &saltedDigest);
                    if (tick->saltedSpectrumDigest == saltedDigest)
                    {
                        saltedData[1] = etalonTick.saltedUniverseDigest;
                        KangarooTwelve64To32(saltedData, &saltedDigest);
                        if (tick->saltedUniverseDigest == saltedDigest)
                        {
                            saltedData[1] = etalonTick.saltedComputerDigest;
                            KangarooTwelve64To32(saltedData, &saltedDigest);
                            if (tick->saltedComputerDigest == saltedDigest)
                            {
                                // expectedNextTickTransactionDigest and txBodyDigest is ignored to find consensus of current tick
                                tickNumberOfComputors++;

                                // Vote of a node is only counting if txBodyDigest is matching with the version of the node
                                if (!isZero(etalonTick.expectedNextTickTransactionDigest))
                                {
                                    saltedData[1] = m256i::zero();
                                    saltedData[1].m256i_u32[0] = etalonTick.saltedTransactionBodyDigest;
                                    KangarooTwelve(saltedData, 32 + sizeof(etalonTick.saltedTransactionBodyDigest), &saltedDigest, sizeof(etalonTick.saltedTransactionBodyDigest));
                                    if(tick->saltedTransactionBodyDigest == saltedDigest.m256i_u32[0])
                                    {
                                        // to avoid submitting invalid votes (eg: all zeroes with valid signature)
                                        // only count votes that matched etalonTick
                                        voteCounter.registerNewVote(tick->tick, tick->computorIndex);
                                    }
                                }
                                else // If expectedNextTickTransactionDigest changes to to empty due to time-out,
                                     // we count votes anyway, otherwise we may end up with no or very few votes
                                {
                                    voteCounter.registerNewVote(tick->tick, tick->computorIndex);
                                }
                            }
                        }
                    }
                }
            }
        }
        ts.ticks.releaseLock(i);
    }
}

// try to resend tick votes if local system.tick gets stuck for too long
static void tryResendTickVotes()
{
    if (autoResendTickVotes.lastTick != system.tick)
    {
        autoResendTickVotes.lastTick = system.tick;
        autoResendTickVotes.lastTickMode = isMainMode() ? 1 : 0;
        autoResendTickVotes.lastCheck = __rdtsc();
    }
    else
    {
        unsigned long long elapsed = (__rdtsc() - autoResendTickVotes.lastCheck) * 1000 / frequency; //millisec
        // Resend vote from this node when:
        // - timeout
        // - on the last tick, this node was in MAIN mode
        if (elapsed >= autoResendTickVotes.MAX_WAITING_TIME && (autoResendTickVotes.lastTickMode == 1))
        {
            ATOMIC_STORE32(resendTickVotesRequested, 1);
            autoResendTickVotes.lastCheck = __rdtsc();
        }
    }
}

// try forcing next tick to be empty after certain amount of time
static void tryForceEmptyNextTick()
{
    if (!targetNextTickDataDigestIsKnown)
    {
        // auto f5 logic:
        // if these conditions are met:
        // - this node is on MAIN mode
        // - not reach consensus for next tick digest => (!targetNextTickDataDigestIsKnown)
        // - 451+ votes agree on the current tick (prev digests, tick data) | aka: gTickNumberOfComputors >= QUORUM
        // - the network was stuck for a certain time, (10x of target tick duration by default)
        // then:
        // - randomly (8% chance) force next tick to be empty every sec
        // This will force the node to set: 
        // (1) currentTick.expectedNextTickTransactionDigest  = 0
        // (2) nextTick.transactionDigest = 0 - it invalidates ts.tickData, no way to recover
        if ((isMainMode()) && (AUTO_FORCE_NEXT_TICK_THRESHOLD != 0))
        {
            if (emptyTickResolver.tick != system.tick)
            {
                emptyTickResolver.tick = system.tick;
                emptyTickResolver.clock = __rdtsc();
            }
            else
            {
                if (__rdtsc() - emptyTickResolver.clock > frequency * TARGET_TICK_DURATION * AUTO_FORCE_NEXT_TICK_THRESHOLD / 1000)
                {
                    if (__rdtsc() - emptyTickResolver.lastTryClock > frequency)
                    {
                        unsigned int randNumber = random(10000);
                        if (randNumber < PROBABILITY_TO_FORCE_EMPTY_TICK)
                        {

                            forceNextTick = true; // auto-F5
#if !defined(NDEBUG)
                            {
                                CHAR16 dbgMsg[200];
                                setText(dbgMsg, L"Consensus: activated auto-F5 at tick ");
                                appendNumber(dbgMsg, system.tick, true);
                                addDebugMessage(dbgMsg);
                            }                            
#endif
                        }
                        emptyTickResolver.lastTryClock = __rdtsc();
                    }
                }
            }
        }

        if (forceNextTick)
        {
            targetNextTickDataDigest = m256i::zero();
            targetNextTickDataDigestIsKnown = true;
        }
    }
    forceNextTick = false;
}

static bool isTickTimeOut()
{
    return (__rdtsc() - tickTicks[sizeof(tickTicks) / sizeof(tickTicks[0]) - 1] > TARGET_TICK_DURATION * NEXT_TICK_TIMEOUT_THRESHOLD * frequency / 1000);
}

// Disabling the optimizer for tickProcessor() is a workaround introduced to solve an issue
// that has been observed in testnets/2025-04-30-profiling.
// In this test, the processor calling tickProcessor() was stuck before entering the function.
// Probably, this was caused by a bug in the optimizer, because disabling the optimizer solved the
// problem.
OPTIMIZE_OFF()
static void tickProcessor(void*)
{
    enableAVX();
    const unsigned long long processorNumber = getRunningProcessorID();

#if !START_NETWORK_FROM_SCRATCH
    // only init first tick if it doesn't load all node states from file
    if (!loadAllNodeStateFromFile)
    {
        initializeFirstTick();
    }
#endif

    loadAllNodeStateFromFile = false;
    unsigned int latestProcessedTick = 0;
    unsigned long long lastInitialTickVotesResend = 0;
    while (!shutDownNode)
    {
        PROFILE_NAMED_SCOPE("tickProcessor(): loop iteration");

        checkinTime(processorNumber);

        const unsigned long long curTimeTick = __rdtsc();
        const unsigned int nextTick = system.tick + 1;

        if (broadcastedComputors.computors.epoch == system.epoch
            && ts.tickInCurrentEpochStorage(nextTick))
        {
            const unsigned int currentTickIndex = ts.tickToIndexCurrentEpoch(system.tick);
            const unsigned int nextTickIndex = ts.tickToIndexCurrentEpoch(nextTick);

            updateFutureTickCount();

            if (system.tick > latestProcessedTick)
            {
                // State persist: if it can reach to this point that means we already have all necessary data to process tick `system.tick`
                // thus, pausing here and doing the state persisting is the best choice.
                if (requestPersistingNodeState)
                {
                    persistingNodeStateTickProcWaiting = 1;
                    WAIT_WHILE(requestPersistingNodeState);
                    persistingNodeStateTickProcWaiting = 0;
                }
                processTick(processorNumber);
                latestProcessedTick = system.tick;
            }

            // read and clear the requests (ATOMIC_STORE32 returns the previous value)
            const bool manualReissue = ATOMIC_STORE32(manualTickVotesReissueRequested, 0);
            const bool autoResend = ATOMIC_STORE32(resendTickVotesRequested, 0);
            if (manualReissue || autoResend)
            {
                // Only a manual reissue may create a vote (none sent for this tick yet, e.g. AUX when it was created),
                // never the auto-resend: after a MAIN/AUX handover that could add a second, different vote.
                if (!resendStoredTickVotes() && manualReissue && system.latestCreatedTick >= system.tick)
                {
                    system.latestCreatedTick = system.tick - 1;
                }
            }

            // While on the initial tick, re-send the stored votes once per second (frequency = TSC ticks per second)
            if (system.tick == system.initialTick && curTimeTick - lastInitialTickVotesResend >= frequency)
            {
                lastInitialTickVotesResend = curTimeTick;
                resendStoredTickVotes();
            }

            if (gFutureTickTotalNumberOfComputors > NUMBER_OF_COMPUTORS - QUORUM)
            {
                findNextTickDataDigestFromNextTickVotes();
            }

            if (!targetNextTickDataDigestIsKnown)
            {
                findNextTickDataDigestFromCurrentTickVotes();
            }

            ts.tickData.acquireLock();
            copyMem(&nextTickData, &ts.tickData[nextTickIndex], sizeof(TickData));
            ts.tickData.releaseLock();

            // This time lock ensures tickData is crafted 2 ticks "ago"
            if (nextTickData.epoch == system.epoch)
            {
                m256i timelockPreimage[3];
                timelockPreimage[0] = etalonTick.prevSpectrumDigest;
                timelockPreimage[1] = etalonTick.prevUniverseDigest;
                timelockPreimage[2] = etalonTick.prevComputerDigest;
                m256i timelock;
                KangarooTwelve(timelockPreimage, sizeof(timelockPreimage), &timelock, sizeof(timelock));
                if (nextTickData.timelock != timelock)
                {
                    ts.tickData.acquireLock();
                    ts.tickData[nextTickIndex].epoch = 0;
                    ts.tickData.releaseLock();
                    nextTickData.epoch = 0;
                }
            }

            bool tickDataSuits; // a flag to tell if tickData is suitable to be included with this node states
            if (!targetNextTickDataDigestIsKnown) // Next tick digest is still unknown
            {
                if (nextTickData.epoch != system.epoch // tick data is valid (not yet invalidated)
                    && gFutureTickTotalNumberOfComputors <= NUMBER_OF_COMPUTORS - QUORUM // future tick vote less than 225
                    && __rdtsc() - tickTicks[sizeof(tickTicks) / sizeof(tickTicks[0]) - 1] < TARGET_TICK_DURATION * frequency / 1000) // tick duration not exceed TARGET_TICK_DURATION
                {
                    tickDataSuits = false;
                }
                else
                {
                    tickDataSuits = true;
                }
            }
            else
            {
                if (isZero(targetNextTickDataDigest))
                {
                    // if target next tickdata digest is zero(empty tick) then invalidate the tickData in tickStorage
                    ts.tickData.acquireLock();
                    ts.tickData[nextTickIndex].epoch = INVALIDATED_TICK_DATA; // invalidate it and also tell request processor to not update it again
                    ts.tickData.releaseLock();
                    nextTickData.epoch = 0;
                    tickDataSuits = true;
                }
                else
                {
                    // Non-empty tick
                    if (nextTickData.epoch != system.epoch)
                    {
                        // not yet received or malformed next tick data
                        // or the tick data has been discarded because of timeout
                        tickDataSuits = false;
                    }
                    else
                    {
                        KangarooTwelve(&nextTickData, sizeof(TickData), &etalonTick.expectedNextTickTransactionDigest, 32);
                        tickDataSuits = (etalonTick.expectedNextTickTransactionDigest == targetNextTickDataDigest); // make sure the digests are matched
                    }
                }
            }

            // operator opt to force this node to switch to new epoch
            // this can fix the problem of weak nodes getting stuck and can't automatically switch to new epoch
            // due to lack of TRANSACTION data. Below is the explanation:
            // Assume the network is on transition state, usually we would have 2 set, set A: nodes that successfully
            // switched the epoch. And set B: nodes that stuck at the last tick of epoch, cannot switch to new epoch.
            // Let say set A is at (epoch E, tick N) and set B is at (epoch E-1, tick N-1)
            // Problem with current logic & implementation: set B would never switch to new epoch if operators not pressing F7.
            // (1) Because of the protocol design, when both set A & B are at epoch E-1, they receive tickData for tickN that is still marked at epoch E-1 (ie: tickData[N].epoch == E-1)
            // (2) All transactions on tickData[N] are also marked as epoch E-1 (ie: tickData[N].transaction[i].epoch == E-1)
            // (3) When set A successfully switch to epoch E, they clear that tick data of tick N and all relevant transactions, because they are invalid (wrong epoch number). Tick N and tick N+1 will be empty on new epoch.
            // (4) set B either can't get tickData of tick N or can't get all transactions of tick N, thus they will get stuck
            // (*) a node needs to know data and transactions of next tick to continue processing
            // From (1) (2) (3) (4) => operators of "stuck" nodes must press F7 on this case.
            // In other words, here is the explanation in timeline:
            //  - at (epoch E-1, tick N-2), tick leader issues tick data for tick N that's still on epoch E-1
            //  - at (epoch E-1, tick N-1), network decides to switch epoch. Thus, tickData for (epoch E-1, tick N) is invalid, because tick N is on epoch E.
            //  - Fast (internet) nodes that get all the data before tick N-1 can switch the epoch, then invalidate and clear tick N data
            //  - Slow (internet) nodes failed to get the data. Thus, they get stuck and constantly querying other nodes around.
            // [TODO] possible solutions:
            // Since we know the first and second ticks of new epoch are always empty, we can pre-check tickData here if it reaches the transition point,
            // then we can ignore the checking of next tick data/txs and go directly to epoch transition procedure.
            if (forceSwitchEpoch)
            {
                nextTickData.epoch = 0;
                setMem(nextTickData.transactionDigests, NUMBER_OF_TRANSACTIONS_PER_TICK * sizeof(m256i), 0);
                // first and second tick of an epoch are always empty tick
                targetNextTickDataDigest = m256i::zero();
                targetNextTickDataDigestIsKnown = true;
                tickDataSuits = true;
            }

            // hot fix: force tick 85371950 to be empty
            if (system.tick == 85371949)
            {
                // ignore next tick (85371950)
                targetNextTickDataDigest = m256i::zero();
                targetNextTickDataDigestIsKnown = true;
            }

            if (!tickDataSuits)
            {
                // if we have problem regarding lacking of tickData, then wait for MAIN loop to fetch those missing data
                // Here only need to update the stats and rerun the loop again
                gTickNumberOfComputors = 0;
                gTickTotalNumberOfComputors = countCurrentTickVote();
            }
            else
            {
                // tickData is suitable to be included (either non-empty or empty), now we need to verify all transactions in that tickData
                // The node needs to have all of transactions data
                numberOfNextTickTransactions = 0;
                numberOfKnownNextTickTransactions = 0;

                if (nextTickData.epoch == system.epoch)
                {
                    prepareNextTickTransactions();
                }

                if (numberOfKnownNextTickTransactions != numberOfNextTickTransactions)
                {
                    if (!targetNextTickDataDigestIsKnown
                        && isTickTimeOut())
                    {
                        // If we don't have enough txs data for the next tick, and current/next tick votes not reach quorum
                        // and tick duration exceed 5*TARGET_TICK_DURATION, then it will temporarily discard next tickData, that will lead to zero expectedNextTickTransactionDigest
                        // That doesn't mean next tick has to be empty. Node is still waiting for votes from others to reach quorum
                        // and "refresh" this tickData again
                        // [dkat]: should we add a flag here to discard it once? Is updating ts.tickData needed?
                        ts.tickData.acquireLock();
                        ts.tickData[nextTickIndex].epoch = 0;
                        ts.tickData.releaseLock();
                        nextTickData.epoch = 0;

                        numberOfNextTickTransactions = 0;
                        numberOfKnownNextTickTransactions = 0;

#if !defined(NDEBUG)
                        {
                            CHAR16 dbgMsg[200];
                            setText(dbgMsg, L"Consensus: TIMEOUT at tick ");
                            appendNumber(dbgMsg, system.tick, true);
                            addDebugMessage(dbgMsg);
                        }
#endif
                    }
                }

                if (numberOfKnownNextTickTransactions != numberOfNextTickTransactions)
                {
                    LockGuard guard(requestedTickTransactionsLock);
                    requestedTickTransactions.requestedTickTransactions.tick = nextTick;
                }
                else
                {
                    // This node has all required transactions
                    {
                        LockGuard guard(requestedTickTransactionsLock);
                        requestedTickTransactions.requestedTickTransactions.tick = 0;
                    }

                    if (ts.tickData[currentTickIndex].epoch == system.epoch)
                    {
                        KangarooTwelve(&ts.tickData[currentTickIndex], sizeof(TickData), &etalonTick.transactionDigest, 32);
                    }
                    else
                    {
                        etalonTick.transactionDigest = m256i::zero();
                        etalonTick.prevTransactionBodyDigest = 0;
                    }

                    if (nextTickData.epoch == system.epoch)
                    {
                        if (!targetNextTickDataDigestIsKnown)
                        {
                            // if this node is faster than most, targetNextTickDataDigest is unknown at this point because of lack of votes
                            // Thus, expectedNextTickTransactionDigest it not updated yet
                            // If targetNextTickDataDigest is known, expectedNextTickTransactionDigest is set above already.
                            KangarooTwelve(&nextTickData, sizeof(TickData), &etalonTick.expectedNextTickTransactionDigest, 32);
                        }

                        // Compute the txBodyDigest if expectedNextTickTransactionDigest changed
                        if (lastExpectedTickTransactionDigest != etalonTick.expectedNextTickTransactionDigest)
                        {
                            computeTxBodyDigestBase(nextTick);
                            lastExpectedTickTransactionDigest = etalonTick.expectedNextTickTransactionDigest;
                        }
                    }
                    else
                    {
                        etalonTick.expectedNextTickTransactionDigest = m256i::zero();
                        etalonTick.saltedTransactionBodyDigest = 0;
                        lastExpectedTickTransactionDigest = etalonTick.expectedNextTickTransactionDigest;
                    }


                    const bool createVotes = (system.tick == system.initialTick)
                        ? (!haveStoredTickVotes() || storedTickVotesCount != numberOfOwnComputorIndices)
                        : (system.tick > system.latestCreatedTick);
                    if (createVotes)
                    {
                        if (isMainMode())
                        {
                            broadcastTickVotes();
                        }

                        if (system.tick != system.initialTick)
                        {
                            system.latestCreatedTick = system.tick;
                        }
                    }

                    unsigned int tickNumberOfComputors = 0, tickTotalNumberOfComputors = 0;
                    updateVotesCount(tickNumberOfComputors, tickTotalNumberOfComputors);

                    gTickNumberOfComputors = tickNumberOfComputors;
                    gTickTotalNumberOfComputors = tickTotalNumberOfComputors;

                    if (tickNumberOfComputors >= QUORUM)
                    {
                        tryForceEmptyNextTick();

                        if (targetNextTickDataDigestIsKnown)
                        {
                            tickDataSuits = false;
                            if (isZero(targetNextTickDataDigest))
                            {
                                // Empty tick
                                ts.tickData.acquireLock();
                                ts.tickData[nextTickIndex].epoch = INVALIDATED_TICK_DATA;
                                ts.tickData.releaseLock();
                                nextTickData.epoch = 0;
                                tickDataSuits = true;
                            }
                            else
                            {
                                if (nextTickData.epoch != system.epoch)
                                {
                                    tickDataSuits = false;
                                }
                                else
                                {
                                    KangarooTwelve(&nextTickData, sizeof(TickData), &etalonTick.expectedNextTickTransactionDigest, 32);
                                    tickDataSuits = (etalonTick.expectedNextTickTransactionDigest == targetNextTickDataDigest);
                                }
                            }
                            if (tickDataSuits)
                            {
                                const int dayIndex = ::dayIndex(etalonTick.year, etalonTick.month, etalonTick.day);
                                if ((dayIndex == 738570 + system.epoch * 7 && etalonTick.hour >= 12)
                                    || dayIndex > 738570 + system.epoch * 7)
                                {
                                    // start seamless epoch transition
                                    epochTransitionState = 1;
                                    forceSwitchEpoch = false;
                                }
                                else
                                {
                                    // update etalonTick
                                    etalonTick.tick++;
                                    ts.tickData.acquireLock();
                                    const TickData& td = ts.tickData[currentTickIndex];
                                    if (td.epoch == system.epoch
                                        && (td.year > etalonTick.year
                                            || (td.year == etalonTick.year && (td.month > etalonTick.month
                                                || (td.month == etalonTick.month && (td.day > etalonTick.day
                                                    || (td.day == etalonTick.day && (td.hour > etalonTick.hour
                                                        || (td.hour == etalonTick.hour && (td.minute > etalonTick.minute
                                                            || (td.minute == etalonTick.minute && (td.second > etalonTick.second
                                                                || (td.second == etalonTick.second && td.millisecond > etalonTick.millisecond)))))))))))))
                                    {
                                        etalonTick.millisecond = td.millisecond;
                                        etalonTick.second = td.second;
                                        etalonTick.minute = td.minute;
                                        etalonTick.hour = td.hour;
                                        etalonTick.day = td.day;
                                        etalonTick.month = td.month;
                                        etalonTick.year = td.year;
                                    }
                                    else
                                    {
                                        if (++etalonTick.millisecond > 999)
                                        {
                                            etalonTick.millisecond = 0;

                                            if (++etalonTick.second > 59)
                                            {
                                                etalonTick.second = 0;

                                                if (++etalonTick.minute > 59)
                                                {
                                                    etalonTick.minute = 0;

                                                    if (++etalonTick.hour > 23)
                                                    {
                                                        etalonTick.hour = 0;

                                                        if (++etalonTick.day > ((etalonTick.month == 1 || etalonTick.month == 3 || etalonTick.month == 5 || etalonTick.month == 7 || etalonTick.month == 8 || etalonTick.month == 10 || etalonTick.month == 12) ? 31 : ((etalonTick.month == 4 || etalonTick.month == 6 || etalonTick.month == 9 || etalonTick.month == 11) ? 30 : ((etalonTick.year & 3) ? 28 : 29))))
                                                        {
                                                            etalonTick.day = 1;

                                                            if (++etalonTick.month > 12)
                                                            {
                                                                etalonTick.month = 1;

                                                                ++etalonTick.year;
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                    ts.tickData.releaseLock();
                                }

                                system.tick++;

                                pendingTxsPool.incrementFirstStoredTick();

                                if (system.tick % NUMBER_OF_COMPUTORS == 0)
                                {
                                    executionTimeAccumulator.startNewAccumulation();
                                }

                                bool isBeginEpoch = false;
                                if (epochTransitionState == 1)
                                {

                                    // wait until all request processors are in waiting state
                                    WAIT_WHILE(epochTransitionWaitingRequestProcessors < nRequestProcessorIDs);

                                    // end current epoch
                                    endEpoch();

                                    // Save the file of revenue. This blocking save can be called from any thread
                                    // Per-tick TX counts, oracle and DOGE scores, for offline analysis
                                    asyncSave(REVENUE_DATA_END_OF_EPOCH_FILE_NAME, sizeof(gEpochRevenueData), (unsigned char*)&gEpochRevenueData);
                                    // Multi-dim revenue state and the paid per-computor revenue
                                    asyncSave(MULTIDIM_REVENUE_END_OF_EPOCH_FILE_NAME, sizeof(gMultiDimRevenue), (unsigned char*)&gMultiDimRevenue);
                                    // The epoch's best networks, for offline extraction
#ifndef NDEBUG
                                    {
                                        CHAR16 dbg[768];
                                        setText(dbg, L"[ant-colony] epoch end: ");
                                        gAntColony.stats().appendLog(dbg);
                                        logToConsole(dbg);
                                    }
#endif
                                    gAntColony.exportBestSolutions(system.epoch, NULL, gBpp9000TaskDataHash.m256i_u8);

                                    // Reorder futureComputors so requalifying computors keep their index
                                    // This is needed for correct execution fee reporting across epoch boundaries
                                    static_assert(defaultCommonBuffersSize >= stableComputorIndexBufferSize(), "commonBuffers too small for stable computor index");
                                    void* reorgBuffer = commonBuffers.acquireBuffer(stableComputorIndexBufferSize());
                                    ASSERT(reorgBuffer);
                                    calculateStableComputorIndex(system.futureComputors, broadcastedComputors.computors.publicKeys, reorgBuffer);
                                    commonBuffers.releaseBuffer(reorgBuffer);

                                    // instruct main loop to save system and wait until it is done
                                    systemMustBeSaved = true;
                                    WAIT_WHILE(systemMustBeSaved);
                                    epochTransitionState = 2;

                                    beginEpoch();
                                    isBeginEpoch = true;

                                    // beginEpoch() reset the oracle engine and dropped a running BTC price query
                                    gBtcPriceFeed.onEpochSwitch();
                                    foldBtcPriceSeriesIntoMiningDigest();

                                    // the new epoch's first frame ends at the base hour that was just moved
                                    if (!setBpp9000TaskDataHash())
                                    {
                                        ASSERT(false);
                                    }

                                    // Some debug checks that we are ready for the next epoch
                                    ASSERT(system.numberOfSolutions == 0);
                                    ASSERT(numberOfMiners == NUMBER_OF_COMPUTORS);
                                    ASSERT(isZero(system.solutions, sizeof(system.solutions)));
                                    ASSERT(isZero(solutionPublicationTicks, sizeof(solutionPublicationTicks)));
                                    ASSERT(isZero(minerSolutionFlags, NUMBER_OF_MINER_SOLUTION_FLAGS / 8));
                                    ASSERT(minerScores[0] == NO_MINER_SCORE && minerScores[MAX_NUMBER_OF_MINERS] == NO_MINER_SCORE);
                                    ASSERT(minerPredictionKeys[0] == PREDICTION_NO_RANKING_KEY && competitorPredictionKeys[0] == PREDICTION_NO_RANKING_KEY);
                                    ASSERT(isZero((void*)minerEntryOrders, sizeof(minerEntryOrders)));
                                    ASSERT(isZero((void*)minerPublicKeys, sizeof(minerPublicKeys)));
                                    ASSERT(competitorScores[0] == NO_MINER_SCORE);
                                    ASSERT(isZero(competitorEntryOrders, sizeof(competitorEntryOrders)));
                                    ASSERT(isZero(competitorPublicKeys, sizeof(competitorPublicKeys)));
                                    ASSERT(isZero(competitorComputorStatuses, sizeof(competitorComputorStatuses)));
                                    ASSERT(minimumComputorScore == NO_MINER_SCORE && minimumCandidateScore == NO_MINER_SCORE);

                                    // instruct main loop to save files and wait until it is done
                                    spectrumMustBeSaved = true;
                                    universeMustBeSaved = true;
                                    computerMustBeSaved = true;
                                    btcPriceSeriesMustBeSaved = true;
                                    WAIT_WHILE(computerMustBeSaved || universeMustBeSaved || spectrumMustBeSaved || btcPriceSeriesMustBeSaved);

                                    // update etalon tick
                                    etalonTick.epoch++;
                                    etalonTick.tick++;
                                    etalonTick.saltedSpectrumDigest = spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1];
                                    getUniverseDigest(etalonTick.saltedUniverseDigest);
                                    getComputerDigest(etalonTick.saltedComputerDigest);

                                    epochTransitionState = 0;
                                }
                                ASSERT(epochTransitionWaitingRequestProcessors >= 0 && epochTransitionWaitingRequestProcessors <= nRequestProcessorIDs);

                                short tickEpoch = 0;
                                TimeDate currentTickDate;
                                ts.tickData.acquireLock();
                                const TickData& td = ts.tickData[currentTickIndex];
                                currentTickDate.millisecond = td.millisecond;
                                currentTickDate.second = td.second;
                                currentTickDate.minute = td.minute;
                                currentTickDate.hour = td.hour;
                                currentTickDate.day = td.day;
                                currentTickDate.month = td.month;
                                currentTickDate.year = td.year;
                                tickEpoch = td.epoch == system.epoch ? system.epoch : 0;
                                ts.tickData.releaseLock();

                                checkAndSwitchMiningPhase(tickEpoch, currentTickDate, isBeginEpoch);

                                gTickNumberOfComputors = 0;
                                gTickTotalNumberOfComputors = 0;
                                targetNextTickDataDigestIsKnown = false;
                                numberOfNextTickTransactions = 0;
                                numberOfKnownNextTickTransactions = 0;

                                for (unsigned int i = 0; i < sizeof(tickTicks) / sizeof(tickTicks[0]) - 1; i++)
                                {
                                    tickTicks[i] = tickTicks[i + 1];
                                }
                                tickTicks[sizeof(tickTicks) / sizeof(tickTicks[0]) - 1] = __rdtsc();
                            }
                        }
                    }
                }
            }
        }
        tickerLoopNumerator += __rdtsc() - curTimeTick;
        tickerLoopDenominator++;
    }
}
OPTIMIZE_ON()

static void emptyCallback(EFI_EVENT Event, void* Context)
{
}

static void shutdownCallback(EFI_EVENT Event, void* Context)
{
    closeEvent(Event);
}

// Required on timeout of callback processor
static void contractProcessorShutdownCallback(EFI_EVENT Event, void* Context)
{
    closeEvent(Event);
    if (isVirtualMachine)
    {
        // This must be called on VM
        contractProcessorState = 0;
    }
    // Timeout is disabled so far, because timeout recovery is not implemented yet.
    // So `contractProcessorState = 0` has been moved to the end of contractProcessor() to prevent unnecessary delay
    // in the tick processor, waiting for contract processor to finish.
    //contractProcessorState = 0;

    // TODO: If timeout is enabled, a solution is needed that properly handles both cases, regular end and timeout of
    // contractProcessor(). It also must prevent race conditions between different contract processor runs, because
    // the time between leaving contractProcessor() and entering contractProcessorShutdownCallback() is very high.
    // So the shutdown callback may be executed during the following contract processor run.
    // The reason of the delay probably is that the event callback execution is triggered by a timer. Test results
    // suggest that the timer interval is 0.1 second.
}

// directory: source directory to load the file. Default: NULL - load from root dir /
// forceLoadFromFile: when loading node states from file, we want to make sure it load from file and ignore constructionEpoch == system.epoch case
static bool loadContractStateFiles(CHAR16* directory, bool forceLoadFromFile)
{
    // Make sure you define all contracts that are allowed to be padded automatically in contract_def.h

    logToConsole(L"Loading contract files ...");
    for (unsigned int contractIndex = 0; contractIndex < contractCount; contractIndex++)
    {
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 9] = contractIndex / 1000 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 8] = (contractIndex % 1000) / 100 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 7] = (contractIndex % 100) / 10 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 6] = contractIndex % 10 + L'0';

        setText(message, L" -> ");
        appendText(message, CONTRACT_FILE_NAME);

        if (contractDescriptions[contractIndex].constructionEpoch == system.epoch && !forceLoadFromFile)
        {
            setMem(contractStates[contractIndex], contractDescriptions[contractIndex].stateSize, 0);
            appendText(message, L" not loaded but initialized with zeros for construction");
            logToConsole(message);
        }
        else
        {
            long long fileSizeOnDisk = getFileSize(CONTRACT_FILE_NAME, directory); 
            if (fileSizeOnDisk == contractDescriptions[contractIndex].stateSize)
            {
                long long loadedSize = load(CONTRACT_FILE_NAME, contractDescriptions[contractIndex].stateSize, contractStates[contractIndex], directory);
                if (loadedSize != contractDescriptions[contractIndex].stateSize)
                {
                    appendText(message, L" cannot be read successfully");
                    logToConsole(message);
                    return false;
                }
            }
            else
            {
                if (system.epoch < contractDescriptions[contractIndex].constructionEpoch && contractDescriptions[contractIndex].stateSize >= sizeof(IPO))
                {
                    setMem(contractStates[contractIndex], contractDescriptions[contractIndex].stateSize, 0);
                    appendText(message, L" not loaded but initialized with zeros for IPO");
                }
                else
                {
                    // Check if this contract is allowed to have an automatic state change this epoch
                    bool stateChangeAllowed = false;
                    ContractStateChangeType changeType;
                    for (unsigned int i = 0; i < contractStateChangeCount; i++)
                    {
                        if (contractStateChangeInfos[i].contractIndex == contractIndex
                            && contractStateChangeInfos[i].changeEpoch == system.epoch)
                        {
                            stateChangeAllowed = true;
                            changeType = contractStateChangeInfos[i].changeType;
                            break;
                        }
                    }

                    if (stateChangeAllowed)
                    {
                        if (changeType == RESET)
                        {
                            // Reset the entire state buffer with new size.
                            setMem(contractStates[contractIndex], contractDescriptions[contractIndex].stateSize, 0);
                            appendText(message, L" state reset to all 0 as requested");
                            logToConsole(message);
                            continue; // continue to next contract
                        }
                        else if (changeType == PADDING)
                        {
                            if (fileSizeOnDisk > 0 && (unsigned long long)fileSizeOnDisk < contractDescriptions[contractIndex].stateSize)
                            {
                                // Zero the entire buffer, then load the smaller file into the front
                                setMem(contractStates[contractIndex], contractDescriptions[contractIndex].stateSize, 0);
                                long long reloadedSize = load(CONTRACT_FILE_NAME, (unsigned long long)fileSizeOnDisk, contractStates[contractIndex], directory);
                                if (reloadedSize == fileSizeOnDisk)
                                {
                                    appendText(message, L" WARNING: undersized file (");
                                    appendNumber(message, (unsigned long long)fileSizeOnDisk, FALSE);
                                    appendText(message, L" < ");
                                    appendNumber(message, contractDescriptions[contractIndex].stateSize, FALSE);
                                    appendText(message, L" bytes), zero-padded");
                                    logToConsole(message);
                                    continue; // continue to next contract
                                }
                                // Reload also failed — fall through to error
                            }
                        }
                        else if (changeType == MIGRATE)
                        {
                            if (fileSizeOnDisk == contractMigrateOldStateSizes[contractIndex])
                            {
                                __ScopedScratchpad scratchpad(fileSizeOnDisk, /*initZero=*/false);
                                if (scratchpad.ptr)
                                {
                                    long long reloadedSize = load(CONTRACT_FILE_NAME, (unsigned long long)fileSizeOnDisk, reinterpret_cast<unsigned char*>(scratchpad.ptr), directory);
                                    if (reloadedSize == fileSizeOnDisk && contractMigrateProcedures[contractIndex])
                                    {
                                        // Zero the entire state before calling MIGRATE
                                        setMem(contractStates[contractIndex], contractDescriptions[contractIndex].stateSize, 0);
                                        QpiContextMigrateProcedureCall ctx(contractIndex);
                                        if (ctx.call(/*oldState=*/scratchpad.ptr) == NoContractError)
                                        {
                                            appendText(message, L" state migration succeeded");
                                            logToConsole(message);
                                            continue; // migration succeeded, continue to next contract
                                        }
                                        else
                                        {
                                            // migration failed
                                            appendText(message, L" attempted state migration failed -");
                                            logToConsole(message);
                                            // fall through to error
                                        }
                                    }
                                }
                            }
                            // else fall through to error
                        }
                    }

                    appendText(message, L" cannot be read successfully");
                    logToConsole(message);
                    return false;
                }
            }
            logToConsole(message);
        }
    }
    
    logToConsole(L"All contract files successfully loaded or initialized.");

    return true;
}

static bool loadContractExecFeeFiles(CHAR16* directory, bool loadAccumulatedTime)
{
    logToConsole(L"Loading contract execution fee files...");

    if (!executionFeeReportCollector.loadFromFile(CONTRACT_EXEC_FEES_REC_FILE_NAME, directory))
        return false;

    if (loadAccumulatedTime && !executionTimeAccumulator.loadFromFile(CONTRACT_EXEC_FEES_ACC_FILE_NAME, directory))
        return false;

    logToConsole(loadAccumulatedTime ? L"Received fee reports and accumulated execution times successfully loaded." 
        : L"Received fee reports successfully loaded.");

    return true;
}

static bool saveContractStateFiles(CHAR16* directory)
{
    logToConsole(L"Saving contract files...");

    unsigned long long beginningTick = __rdtsc();

    unsigned long long totalSize = 0;
    long long savedSize = 0;

    for (unsigned int contractIndex = 0; contractIndex < contractCount; contractIndex++)
    {
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 9] = contractIndex / 1000 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 8] = (contractIndex % 1000) / 100 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 7] = (contractIndex % 100) / 10 + L'0';
        CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 6] = contractIndex % 10 + L'0';
        contractStateLock[contractIndex].acquireRead();
        savedSize = save(CONTRACT_FILE_NAME, contractDescriptions[contractIndex].stateSize, contractStates[contractIndex], directory);
        contractStateLock[contractIndex].releaseRead();
        totalSize += savedSize;
        if (savedSize != contractDescriptions[contractIndex].stateSize)
        {
            return false;
        }
    }

    setNumber(message, totalSize, TRUE);
    appendText(message, L" bytes of the contract state files are saved (");
    appendNumber(message, (__rdtsc() - beginningTick) * 1000000 / frequency, TRUE);
    appendText(message, L" microseconds).");
    logToConsole(message);

    return true;
}

static bool saveContractExecFeeFiles(CHAR16* directory, bool saveAccumulatedTime)
{
    logToConsole(L"Saving contract execution fee files...");

    unsigned long long beginningTick = __rdtsc();

    if (!executionFeeReportCollector.saveToFile(CONTRACT_EXEC_FEES_REC_FILE_NAME, directory))
        return false;

    if (saveAccumulatedTime && !executionTimeAccumulator.saveToFile(CONTRACT_EXEC_FEES_ACC_FILE_NAME, directory))
        return false;

    setText(message, saveAccumulatedTime ? L"Received fee reports and accumulated execution times are saved ("
        : L"Received fee reports are saved (");
    appendNumber(message, (__rdtsc() - beginningTick) * 1000000 / frequency, TRUE);
    appendText(message, L" microseconds).");
    logToConsole(message);

    return true;
}

static bool saveSystem(CHAR16* directory)
{
    logToConsole(L"Saving system file...");

    const unsigned long long beginningTick = __rdtsc();
    CHAR16* fn = (epochTransitionState == 1) ? SYSTEM_END_OF_EPOCH_FILE_NAME : SYSTEM_FILE_NAME;
    long long savedSize = save(fn, sizeof(system), (unsigned char*)&system, directory);
    if (savedSize == sizeof(system))
    {
        setNumber(message, savedSize, TRUE);
        appendText(message, L" bytes of the system data are saved (");
        appendNumber(message, (__rdtsc() - beginningTick) * 1000000 / frequency, TRUE);
        appendText(message, L" microseconds).");
        logToConsole(message);
        return true;
    }
    return false;
}

// Hashes the first frame of the epoch's task targets. False without a price series.
static bool setBpp9000TaskDataHash()
{
    const unsigned int count = gBtcPriceFeed.buildTaskTargets(gBpp9000FirstFrameTargets, (unsigned int)BPP9000_WINDOW_WIDTH);
    if (count != BPP9000_WINDOW_WIDTH)
    {
        gBpp9000TaskDataHash = m256i::zero();
        return false;
    }
    KangarooTwelve(gBpp9000FirstFrameTargets, (unsigned int)BPP9000_WINDOW_WIDTH, &gBpp9000TaskDataHash, sizeof(gBpp9000TaskDataHash));
    return true;
}

// Tick processor only. The hour just appended enters the mining digest.
static void foldAppendedBtcPricePoint()
{
    const BtcPricePoint* point = gBtcPriceFeed.findPoint(gBtcPriceFeed.image.nextHour - 1);
    if (point)
    {
        unsigned int pointDigest = 0;
        KangarooTwelve(point, sizeof(BtcPricePoint), &pointDigest, sizeof(pointDigest));
        resourceTestingDigest ^= pointDigest;
        KangarooTwelve(&resourceTestingDigest, sizeof(resourceTestingDigest), &resourceTestingDigest, sizeof(resourceTestingDigest));
    }
}

// Folds the series state into the mining digest at the epoch switch and at a start from files (a snapshot's
// digest already holds it). A node with another series differs in its first vote.
static void foldBtcPriceSeriesIntoMiningDigest()
{
    unsigned int stateDigest = 0;
    if (gBtcPriceFeed.stateDigest(stateDigest))
    {
        resourceTestingDigest ^= stateDigest;
        KangarooTwelve(&resourceTestingDigest, sizeof(resourceTestingDigest), &resourceTestingDigest, sizeof(resourceTestingDigest));
    }
}

static bool initialize()
{
    enableAVX();

#if defined (__AVX512F__)
    initAVX512FourQConstants();
#endif

    // Precalc for vote signing: build G's eccadd-precomp once (needs FourQ constants above)
    initIncrementalSignG();

    if (!initSpecialEntities())
        return false;

    initTimeStampCounter();

#ifdef ENABLE_PROFILING
    if (!gProfilingDataCollector.init(1024))
    {
        logToConsole(L"gProfilingDataCollector.init() failed!");
        return false;
    }
#endif

#if USE_PARALLEL_SIGN_VOTES
    // Register the per-index worker for the sign-vote task pool.
    // Request processors pick up tasks during broadcastTickVotes().
    parallelSignVotes.init(&signTickVoteRacing);
#endif

    setMem(&tickTicks, sizeof(tickTicks), 0);

    setMem(processors, sizeof(processors), 0);
    setMem(peers, sizeof(peers), 0);
    setMem(publicPeers, sizeof(publicPeers), 0);

    requestedComputors.header.setSize<sizeof(requestedComputors)>();
    requestedComputors.header.setType(RequestComputors::type());
    requestedQuorumTick.header.setSize<sizeof(requestedQuorumTick)>();
    requestedQuorumTick.header.setType(RequestQuorumTick::type());
    requestedTickData.header.setSize<sizeof(requestedTickData)>();
    requestedTickData.header.setType(RequestTickData::type());
    requestedTickTransactions.header.setSize<sizeof(requestedTickTransactions)>();
    requestedTickTransactions.header.setType(RequestTickTransactions::type());
    requestedTickTransactions.requestedTickTransactions.tick = 0;

    if (!initFilesystem())
        return false;

    EFI_STATUS status;
    {
        if (!ts.init())
            return false;

        if (!pendingTxsPool.init())
            return false;        

        setMem(spectrumChangeFlags, sizeof(spectrumChangeFlags), 0);

        if (!initSpectrum())
            return false;

        if (!commonBuffers.init(COMMON_BUFFERS_COUNT))
            return false;

        if (!initAssets())
            return false;

        initContractExec();
        executionFeeReportCollector.init();
        for (unsigned int contractIndex = 0; contractIndex < contractCount; contractIndex++)
        {
            unsigned long long size = contractDescriptions[contractIndex].stateSize;
            if (!allocPoolWithErrorLog(L"contractStates",  size, (void**)&contractStates[contractIndex], __LINE__))
            {
                return false;
            }
        }
#if USE_PARALLEL_K12_LEAVES
        {
            unsigned long long maxStateSize = 0;
            for (unsigned int contractIndex = 0; contractIndex < contractCount; contractIndex++)
            {
                if (contractDescriptions[contractIndex].stateSize > maxStateSize)
                {
                    maxStateSize = contractDescriptions[contractIndex].stateSize;
                }
            }
            void* chainingValueBuffer = nullptr;
            if (!allocPoolWithErrorLog(L"parallelK12Leaves", ParallelK12LeafTasks::chainingValueBufferSize(maxStateSize), &chainingValueBuffer, __LINE__))
            {
                return false;
            }
            parallelK12Leaves.init((unsigned char*)chainingValueBuffer, maxStateSize);
        }
#endif

        if (!allocPoolWithErrorLog(L"score", sizeof(*score), (void**)&score, __LINE__))
        {
            return false;
        }
        setMem(score, sizeof(*score), 0);

        if (!allocPoolWithErrorLog(L"score", sizeof(*score_qpi), (void**)&score_qpi, __LINE__))
        {
            return false;
        }
        setMem(score_qpi, sizeof(*score_qpi), 0);

        if (!gAntPendingSolutions.init())
        {
            return false;
        }
        if (!gAntColony.init())
        {
            return false;
        }
        if (!gAntTickSolutions.init())
        {
            return false;
        }

        setMem(&solutionThreshold[0][0], sizeof(int) * MAX_NUMBER_EPOCH * score_engine::AlgoType::MaxAlgoCount, 0);
        if (!allocPoolWithErrorLog(L"minserSolutionFlag", NUMBER_OF_MINER_SOLUTION_FLAGS / 8, (void**)&minerSolutionFlags, __LINE__))
        {
            return false;
        }
        if (!allocPoolWithErrorLog(L"antSolutionFlag", NUMBER_OF_ANT_SOLUTION_FLAGS / 8, (void**)&gAntSolutionFlags, __LINE__))
        {
            return false;
        }

        if (!customQubicMiningStorage.init())
        {
            return false;
        }

        if (!logger.initLogging())
        {
            return false;
        }

        if (!OI::initOracleInterfaces())
        {
            logToConsole(L"initOracleInterfaces() failed! Not all interfaces are properly defined!");
            return false;
        }
        if (!oracleEngine.init(broadcastedComputors.computors.publicKeys))
            return false;

        if (!OCI::initOcInterfaces())
        {
            logToConsole(L"initOcInterfaces() failed! Not all interfaces are properly defined!");
            return false;
        }
        if (!ocEngine.init(broadcastedComputors.computors.publicKeys))
            return false;

#if ADDON_TX_STATUS_REQUEST
        if (!initTxStatusRequestAddOn())
        {
            logToConsole(L"initTxStatusRequestAddOn() failed!");
            return false;
        }
#endif

        logToConsole(L"Loading system file ...");
        setMem(&system, sizeof(system), 0);
        load(SYSTEM_FILE_NAME, sizeof(system), (unsigned char*)&system);
        system.version = VERSION_B;
        system.epoch = EPOCH;
        system.initialMillisecond = 0;
        system.initialSecond = 0;
        system.initialMinute = 0;
        system.initialHour = 12;
        system.initialDay = 13;
        system.initialMonth = 4;
        system.initialYear = 22;
        if (system.epoch == EPOCH)
        {
            system.initialTick = TICK;
        }
        system.tick = system.initialTick;

        lastExpectedTickTransactionDigest = m256i::zero();

        beginEpoch();

        // contract functions and procedures need to be initialized before loading to enable the use of contract MIGRATE procedures
        initializeContracts();

#if TICK_STORAGE_AUTOSAVE_MODE
        bool canLoadFromFile = loadAllNodeStates();

        // loading might have changed system.tick, so restart pendingTxsPool 
        pendingTxsPool.beginEpoch(system.tick);
#else
        bool canLoadFromFile = false;
#endif

        // if failed to load snapshot, load all data and init variables from scratch
        if (!canLoadFromFile)
        {
            etalonTick.epoch = system.epoch;
            etalonTick.tick = system.initialTick;
            etalonTick.millisecond = system.initialMillisecond;
            etalonTick.second = system.initialSecond;
            etalonTick.minute = system.initialMinute;
            etalonTick.hour = system.initialHour;
            etalonTick.day = system.initialDay;
            etalonTick.month = system.initialMonth;
            etalonTick.year = system.initialYear;

            loadBtcPriceSeries();
            foldBtcPriceSeriesIntoMiningDigest();

            loadSpectrum();

#ifdef INCLUDE_CONTRACT_TEST_EXAMPLES
            increaseEnergy(id(TESTEXC_CONTRACT_INDEX, 0, 0, 0), 100000000llu);
#endif

            {
                const unsigned long long beginningTick = __rdtsc();

                // compute spectrum digest
                unsigned int digestIndex;
                for (digestIndex = 0; digestIndex < SPECTRUM_CAPACITY; digestIndex++)
                {
                    KangarooTwelve64To32(&spectrum[digestIndex], &spectrumDigests[digestIndex]);
                }
                unsigned int previousLevelBeginning = 0;
                unsigned int numberOfLeafs = SPECTRUM_CAPACITY;
                while (numberOfLeafs > 1)
                {
                    for (unsigned int i = 0; i < numberOfLeafs; i += 2)
                    {
                        KangarooTwelve64To32(&spectrumDigests[previousLevelBeginning + i], &spectrumDigests[digestIndex++]);
                    }

                    previousLevelBeginning += numberOfLeafs;
                    numberOfLeafs >>= 1;
                }

                setNumber(message, SPECTRUM_CAPACITY * sizeof(EntityRecord), TRUE);
                appendText(message, L" bytes of the spectrum data are hashed (");
                appendNumber(message, (__rdtsc() - beginningTick) * 1000000 / frequency, TRUE);
                appendText(message, L" microseconds).");
                logToConsole(message);

                CHAR16 digestChars[60 + 1];
                getIdentity((unsigned char*)&spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1], digestChars, true);
                updateSpectrumInfo();

                setNumber(message, spectrumInfo.totalAmount, TRUE);
                appendText(message, L" qus in ");
                appendNumber(message, spectrumInfo.numberOfEntities, TRUE);
                appendText(message, L" entities (digest = ");
                appendText(message, digestChars);
                appendText(message, L").");
                logToConsole(message);
            }
            logToConsole(L"Loading universe file ...");
            if (!loadUniverse())
                return false;
            m256i universeDigest;
            {
                setText(message, L"Universe digest = ");
                getUniverseDigest(universeDigest);
                CHAR16 digestChars[60 + 1];
                getIdentity(universeDigest.m256i_u8, digestChars, true);
                appendText(message, digestChars);
                appendText(message, L".");
                logToConsole(message);
            }
            if (!loadContractStateFiles())
                return false;
#if !START_NETWORK_FROM_SCRATCH
            if (!loadContractExecFeeFiles())
                return false;
#endif

#ifdef INCLUDE_CONTRACT_TEST_EXAMPLES
            // fill execution fee reserves for test contracts
            setContractFeeReserve(TESTEXA_CONTRACT_INDEX, 100000000000);
            setContractFeeReserve(TESTEXB_CONTRACT_INDEX, 100000000000);
            setContractFeeReserve(TESTEXC_CONTRACT_INDEX, 100000000000);
            setContractFeeReserve(TESTEXD_CONTRACT_INDEX, 100000000000);
#endif

            m256i computerDigest;
            {
                setText(message, L"Computer digest = ");
                getComputerDigest(computerDigest);
                CHAR16 digestChars[60 + 1];
                getIdentity(computerDigest.m256i_u8, digestChars, true);
                appendText(message, digestChars);
                appendText(message, L".");
                logToConsole(message);
            }

            // initialize salted digests of etalonTick, otherwise F2 key would output invalid digests
            // before ticking begins
            etalonTick.saltedSpectrumDigest = spectrumDigests[(SPECTRUM_CAPACITY * 2 - 1) - 1];
            etalonTick.saltedUniverseDigest = universeDigest;
            etalonTick.saltedComputerDigest = computerDigest;
        }
        else
        {
            loadAllNodeStateFromFile = true;
            logToConsole(L"Loaded node state from snapshot, if you want to start from scratch please delete all snapshot files.");
        }
    }

    // universe needs to be initialized before initializing contract errors
    initializeContractErrors();

    if (loadMiningSeedFromFile)
    {
        score->initMiningData(initialRandomSeedFromPersistingState);
        loadMiningSeedFromFile = false;;
        // Skipped entirely when a snapshot was restored
        if (!loadAllNodeStateFromFile)
        {
            antColonyBeginEpoch();
        }
    }
    else
    {
        short tickEpoch = -1;
        TimeDate tickDate;
        setMem((void*)&tickDate, sizeof(TimeDate), 0);
        checkAndSwitchMiningPhase(tickEpoch, tickDate, true);
    }
    score->loadScoreCache(system.epoch);

    // After the branch above, never before: both paths can call antColonyBeginEpoch(), which clears
    // the cache. A memo, not state - absence or any load failure just means the solutions get
    // computed honestly.
    gAntColony.loadReplayCache(system.epoch, NULL);
#ifndef NDEBUG
    {
        CHAR16 dbg[128];
        setText(dbg, L"[ant-colony] replay cache loaded, occupancy=");
        appendNumber(dbg, gAntColony.replayCacheOccupancy(), FALSE);
        logToConsole(dbg);
    }
#endif

    // The bpp9000 task data is the BTC price series loaded above
    if (!setBpp9000TaskDataHash())
    {
        logToConsole(L"BTC price series missing - node cannot verify mining solutions.");
        return false;
    }

    logToConsole(L"Allocating buffers ...");
    if ((!allocPoolWithErrorLog(L"dejavu0", 536870912, (void**)&dejavu0, __LINE__)) ||
        (!allocPoolWithErrorLog(L"dejavu1", 536870912, (void**)&dejavu1, __LINE__)))
    {
        return false;
    }
    setMem((void*)dejavu0, 536870912, 0);
    setMem((void*)dejavu1, 536870912, 0);

    if ((!allocPoolWithErrorLog(L"requestQueueBuffer", REQUEST_QUEUE_BUFFER_SIZE, (void**)&requestQueueBuffer, __LINE__)) ||
        (!allocPoolWithErrorLog(L"respondQueueBuffer", RESPONSE_QUEUE_BUFFER_SIZE, (void**)&responseQueueBuffer, __LINE__)))
    {
        return false;
    }

    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
    {
        peers[i].receiveData.FragmentCount = 1;
        peers[i].transmitData.FragmentCount = 1;

        if ((!allocPoolWithErrorLog(L"receiveBuffer", BUFFER_SIZE, &peers[i].receiveBuffer, __LINE__))  ||
            (!allocPoolWithErrorLog(L"FragmentBuffer", BUFFER_SIZE, &peers[i].transmitData.FragmentTable[0].FragmentBuffer, __LINE__)) ||
            (!allocPoolWithErrorLog(L"dataToTransmit", BUFFER_SIZE, (void**)&peers[i].dataToTransmit, __LINE__)))
        {
            return false;
        }

        if ((status = createEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, emptyCallback, NULL, &peers[i].connectAcceptToken.CompletionToken.Event))
            || (status = createEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, emptyCallback, NULL, &peers[i].receiveToken.CompletionToken.Event))
            || (status = createEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, emptyCallback, NULL, &peers[i].transmitToken.CompletionToken.Event)))
        {
            logStatusToConsole(L"EFI_BOOT_SERVICES.CreateEvent() fails", status, __LINE__);

            return false;
        }
        peers[i].connectAcceptToken.CompletionToken.Status = -1;
        peers[i].receiveToken.CompletionToken.Status = -1;
        peers[i].receiveToken.Packet.RxData = &peers[i].receiveData;
        peers[i].transmitToken.CompletionToken.Status = -1;
        peers[i].transmitToken.Packet.TxData = &peers[i].transmitData;

        // Init the connection type as 
        if (i < NUMBER_OF_OUTGOING_CONNECTIONS)
        {
            peers[i].isIncommingConnection = FALSE;
        }
        else
        {
            peers[i].isIncommingConnection = TRUE;
        }
    }

    // add knownPublicPeers to list of peers (all with verified status)
    logToConsole(L"Populating publicPeers ...");
    for (unsigned int i = 0; i < sizeof(knownPublicPeers) / sizeof(knownPublicPeers[0]) && numberOfPublicPeers < MAX_NUMBER_OF_PUBLIC_PEERS; i++)
    {
        const IPv4Address& peer_ip = *reinterpret_cast<const IPv4Address*>(knownPublicPeers[i]);
        addPublicPeer(peer_ip);
        if (numberOfPublicPeers > 0)
        {
            publicPeers[numberOfPublicPeers - 1].isHandshaked = true;
            publicPeers[numberOfPublicPeers - 1].isFullnode = true;
        }
    }
    if (numberOfPublicPeers < 4)
    {
        setText(message, L"WARNING: Only ");
        appendNumber(message, numberOfPublicPeers, FALSE);
        appendText(message, L" knownPublicPeers were given. It is recommendended to enter at least 4!");
        logToConsole(message);
    }

    if (NUMBER_OF_OM_NODE_CONNECTIONS > 0)
    {
        logToConsole(L"Populating oracle machine node ...");
        numberOfOMPeers = 0;
        for (unsigned int i = 0; i < NUMBER_OF_OM_NODE_CONNECTIONS; i++)
        {
            const IPv4Address& peer_ip = *reinterpret_cast<const IPv4Address*>(oracleMachineIPs[i]);
            copyMem(&omIPv4Address[numberOfOMPeers++], &peer_ip, sizeof(IPv4Address));
        }
    }

    if (NUMBER_OF_OC_MACHINE_CONNECTIONS > 0)
    {
        logToConsole(L"Populating OC machine node ...");
        numberOfOcPeers = 0;
        for (unsigned int i = 0; i < NUMBER_OF_OC_MACHINE_CONNECTIONS; i++)
        {
            const IPv4Address& peer_ip = *reinterpret_cast<const IPv4Address*>(ocMachineIPs[i]);
            copyMem(&ocIPv4Address[numberOfOcPeers++], &peer_ip, sizeof(IPv4Address));
        }
    }

    logToConsole(L"Init TCP...");
    if (!initTcp4(PORT))
        return false;
    

    auto& addr = nodeAddress.Addr;
    if ((!addr[0]) || (addr[0] == 127) || (addr[0] == 10)
        || (addr[0] == 172 && addr[1] >= 16 && addr[1] <= 31)
        || (addr[0] == 192 && addr[1] == 168) || (addr[0] == 255))
    {
        logToConsole(L"Detected node running on virtual machine");
        isVirtualMachine = 1;
    }
    else
    {
        logToConsole(L"Detected node running on Bare Metal");
        isVirtualMachine = 0;
    }

    emptyTickResolver.clock = 0;
    emptyTickResolver.tick = 0;
    emptyTickResolver.lastTryClock = 0;

    return true;
}

static void deinitialize()
{
    deinitTcp4();

    deinitSpecialEntities();

    if (root)
    {
        root->Close(root);
    }

    deinitAssets();
    deinitSpectrum();
    commonBuffers.deinit();

    logger.deinitLogging();

    deInitFileSystem();

#if ADDON_TX_STATUS_REQUEST
    deinitTxStatusRequestAddOn();
#endif

    oracleEngine.deinit();
    ocEngine.deinit();

    customQubicMiningStorage.deinit();

    deinitContractExec();
    for (unsigned int contractIndex = 0; contractIndex < contractCount; contractIndex++)
    {
        if (contractStates[contractIndex])
        {
            freePool(contractStates[contractIndex]);
        }
    }

    ts.deinit();

    pendingTxsPool.deinit();

    gAntPendingSolutions.deinit();
    gAntColony.deinit();
    gAntTickSolutions.deinit();

#if USE_PARALLEL_K12_LEAVES
    if (parallelK12Leaves.chainingValueBuffer)
    {
        freePool(parallelK12Leaves.chainingValueBuffer);
    }
#endif
    if (score)
    {
        freePool(score);
    }
    if (minerSolutionFlags)
    {
        freePool(minerSolutionFlags);
    }
    if (gAntSolutionFlags)
    {
        freePool(gAntSolutionFlags);
    }

    if (dejavu0)
    {
        freePool((void*)dejavu0);
    }
    if (dejavu1)
    {
        freePool((void*)dejavu1);
    }

    if (requestQueueBuffer)
    {
        freePool(requestQueueBuffer);
    }
    if (responseQueueBuffer)
    {
        freePool(responseQueueBuffer);
    }

    for (unsigned int processorIndex = 0; processorIndex < MAX_NUMBER_OF_PROCESSORS; processorIndex++)
    {
        if (processors[processorIndex].buffer)
        {
            freePool(processors[processorIndex].buffer);
        }
    }

    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
    {
        if (peers[i].receiveBuffer)
        {
            freePool(peers[i].receiveBuffer);
        }
        if (peers[i].transmitData.FragmentTable[0].FragmentBuffer)
        {
            freePool(peers[i].transmitData.FragmentTable[0].FragmentBuffer);
        }
        if (peers[i].dataToTransmit)
        {
            freePool(peers[i].dataToTransmit);

            closeEvent(peers[i].connectAcceptToken.CompletionToken.Event);
            closeEvent(peers[i].receiveToken.CompletionToken.Event);
            closeEvent(peers[i].transmitToken.CompletionToken.Event);
        }
    }
}

static void logInfo()
{
    if (consoleLoggingLevel == 0)
    {
        return;
    }

    unsigned long long numberOfWaitingBytes = 0;

    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
    {
        if (peers[i].tcp4Protocol)
        {
            numberOfWaitingBytes += peers[i].dataToTransmitSize;
        }
    }

    unsigned int numberOfHandshakedPublicPeers = 0;
    unsigned int numberOfFullnodePublicPeers = 0;

    for (unsigned int i = 0; i < numberOfPublicPeers; i++)
    {
        if (publicPeers[i].isHandshaked)
        {
            numberOfHandshakedPublicPeers++;
        }

        if (publicPeers[i].isFullnode)
        {
            numberOfFullnodePublicPeers++;
        }
    }

    setText(message, L"[+");
    appendNumber(message, numberOfProcessedRequests - prevNumberOfProcessedRequests, TRUE);
    appendText(message, L" -");
    appendNumber(message, numberOfDiscardedRequests - prevNumberOfDiscardedRequests, TRUE);
    appendText(message, L" *");
    appendNumber(message, numberOfDuplicateRequests - prevNumberOfDuplicateRequests, TRUE);
    appendText(message, L" /");
    appendNumber(message, numberOfDisseminatedRequests - prevNumberOfDisseminatedRequests, TRUE);
    appendText(message, L"] ");

    unsigned int numberOfConnectingSlots = 0, numberOfConnectedSlots = 0;
    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
    {
        if (peers[i].tcp4Protocol)
        {
            if (!peers[i].isConnectedAccepted)
            {
                numberOfConnectingSlots++;
            }
            else
            {
                numberOfConnectedSlots++;
            }
        }
    }
    appendNumber(message, numberOfConnectingSlots, FALSE);
    appendText(message, L"|");
    appendNumber(message, numberOfConnectedSlots, FALSE);

    appendText(message, L" ");
    appendNumber(message, numberOfHandshakedPublicPeers, TRUE);
    appendText(message, L"/");
    appendNumber(message, numberOfFullnodePublicPeers, TRUE);
    appendText(message, L"/");    
    appendNumber(message, numberOfPublicPeers, TRUE);
    appendText(message, listOfPeersIsStatic ? L" Static" : L" Dynamic");
    appendText(message, L" (+");
    appendNumber(message, numberOfReceivedBytes - prevNumberOfReceivedBytes, TRUE);
    appendText(message, L" -");
    appendNumber(message, numberOfTransmittedBytes - prevNumberOfTransmittedBytes, TRUE);
    appendText(message, L" ..."); appendNumber(message, numberOfWaitingBytes, TRUE);
    appendText(message, L").");
#if USE_SCORE_CACHE
    appendText(message, L" Score cache: Hit ");
    appendNumber(message, score->scoreCache.hitCount(), TRUE);
    appendText(message, L" | Collision ");
    appendNumber(message, score->scoreCache.collisionCount(), TRUE);
    appendText(message, L" | Miss ");
    appendNumber(message, score->scoreCache.missCount(), TRUE);
#endif
    logToConsole(message);
    prevNumberOfProcessedRequests = numberOfProcessedRequests;
    prevNumberOfDiscardedRequests = numberOfDiscardedRequests;
    prevNumberOfDuplicateRequests = numberOfDuplicateRequests;
    prevNumberOfDisseminatedRequests = numberOfDisseminatedRequests;
    prevNumberOfReceivedBytes = numberOfReceivedBytes;
    prevNumberOfTransmittedBytes = numberOfTransmittedBytes;

    setNumber(message, numberOfProcessors - 2, TRUE);

    appendText(message, L" | Tick = ");
    unsigned long long tickDuration = (tickTicks[sizeof(tickTicks) / sizeof(tickTicks[0]) - 1] - tickTicks[0]) / (sizeof(tickTicks) / sizeof(tickTicks[0]) - 1);
    appendNumber(message, tickDuration / frequency, FALSE);
    appendText(message, L".");
    appendNumber(message, (tickDuration % frequency) * 10 / frequency, FALSE);
    appendText(message, L" s");
    

    if (consoleLoggingLevel < 2)
    {
        logToConsole(message);
        return;
    }

    appendText(message, L" | Indices = ");
    if (!numberOfOwnComputorIndices)
    {
        appendText(message, L"?.");
    }
    else
    {
        const CHAR16 alphabet[26][2] = { L"A", L"B", L"C", L"D", L"E", L"F", L"G", L"H", L"I", L"J", L"K", L"L", L"M", L"N", L"O", L"P", L"Q", L"R", L"S", L"T", L"U", L"V", L"W", L"X", L"Y", L"Z" };
        for (unsigned int i = 0; i < numberOfOwnComputorIndices; i++)
        {
            appendText(message, alphabet[ownComputorIndices[i] / 26]);
            appendText(message, alphabet[ownComputorIndices[i] % 26]);
            if (i < (unsigned int)(numberOfOwnComputorIndices - 1))
            {
                appendText(message, L"+");
            }
            else
            {
                appendText(message, L".");
            }
        }
    }
    logToConsole(message);

    if (nextTickTransactionsSemaphore)
    {
        setText(message, L"?");
    }
    else
    {
        setNumber(message, numberOfKnownNextTickTransactions, TRUE);
    }
    appendText(message, L"/");
    if (nextTickTransactionsSemaphore)
    {
        appendText(message, L"?");
    }
    else
    {
        appendNumber(message, numberOfNextTickTransactions, TRUE);
    }
    appendText(message, L" next tick transactions are known. ");
    const TickData& td = ts.tickData.getByTickInCurrentEpoch(system.tick + 1);
    if (td.epoch == system.epoch)
    {
        appendText(message, L"(");
        appendNumber(message, td.year / 10, FALSE);
        appendNumber(message, td.year % 10, FALSE);
        appendText(message, L".");
        appendNumber(message, td.month / 10, FALSE);
        appendNumber(message, td.month % 10, FALSE);
        appendText(message, L".");
        appendNumber(message, td.day / 10, FALSE);
        appendNumber(message, td.day % 10, FALSE);
        appendText(message, L" ");
        appendNumber(message, td.hour / 10, FALSE);
        appendNumber(message, td.hour % 10, FALSE);
        appendText(message, L":");
        appendNumber(message, td.minute / 10, FALSE);
        appendNumber(message, td.minute % 10, FALSE);
        appendText(message, L":");
        appendNumber(message, td.second / 10, FALSE);
        appendNumber(message, td.second % 10, FALSE);
        appendText(message, L".");
        appendNumber(message, td.millisecond / 100, FALSE);
        appendNumber(message, (td.millisecond % 100) / 10, FALSE);
        appendNumber(message, td.millisecond % 10, FALSE);
        appendText(message, L".) ");
    }
    appendNumber(message, pendingTxsPool.getTotalNumberOfPendingTxs(system.tick), TRUE);
    appendText(message, L" pending transactions.");
    logToConsole(message);

    unsigned int filledRequestQueueBufferSize = (requestQueueBufferHead >= requestQueueBufferTail) ? (requestQueueBufferHead - requestQueueBufferTail) : (REQUEST_QUEUE_BUFFER_SIZE - (requestQueueBufferTail - requestQueueBufferHead));
    unsigned int filledResponseQueueBufferSize = (responseQueueBufferHead >= responseQueueBufferTail) ? (responseQueueBufferHead - responseQueueBufferTail) : (RESPONSE_QUEUE_BUFFER_SIZE - (responseQueueBufferTail - responseQueueBufferHead));
    unsigned int filledRequestQueueLength = (requestQueueElementHead >= requestQueueElementTail) ? (requestQueueElementHead - requestQueueElementTail) : (REQUEST_QUEUE_LENGTH - (requestQueueElementTail - requestQueueElementHead));
    unsigned int filledResponseQueueLength = (responseQueueElementHead >= responseQueueElementTail) ? (responseQueueElementHead - responseQueueElementTail) : (RESPONSE_QUEUE_LENGTH - (responseQueueElementTail - responseQueueElementHead));
    setNumber(message, filledRequestQueueBufferSize, TRUE);
    appendText(message, L" (");
    appendNumber(message, filledRequestQueueLength, TRUE);
    appendText(message, L") :: ");
    appendNumber(message, filledResponseQueueBufferSize, TRUE);
    appendText(message, L" (");
    appendNumber(message, filledResponseQueueLength, TRUE);
    appendText(message, L") | Average processing time = ");
    if (queueProcessingDenominator)
    {
        appendNumber(message, (queueProcessingNumerator / queueProcessingDenominator) * 1000000 / frequency, TRUE);
    }
    else
    {
        appendText(message, L"?");
    }
    appendText(message, L" mcs | Total Qx execution time = ");
    appendNumber(message, contractTotalExecutionTime[QX_CONTRACT_INDEX] * 1000 / frequency, TRUE);
    appendText(message, L" ms | Solution process time = ");
    appendNumber(message, solutionTotalExecutionTicks * 1000 / frequency, TRUE);
    appendText(message, L" ms | Spectrum reorg time = ");
    appendNumber(message, spectrumReorgTotalExecutionTicks * 1000 / frequency, TRUE);
    appendText(message, L" ms.");
    logToConsole(message);

    // Log infomation about custom mining
    setText(message, L"CustomMining: ");

    long long customMiningShareMaxOFCount = ATOMIC_LOAD64(gDogeMiningStats.maxOverflowShareCount);
    long long customMiningSharesMaxCollision = ATOMIC_LOAD64(gDogeMiningStats.maxCollisionShareCount);
    appendText(message, L" Overflow: ");
    appendNumber(message, customMiningShareMaxOFCount, false);
    appendText(message, L" | Collision: ");
    appendNumber(message, customMiningSharesMaxCollision, false);
    appendText(message, L".");

    logToConsole(message);

    oracleEngine.logStatus();
    ocEngine.logStatus();

    // OC machine connectivity + delivery outcome (sent/dropped counted in pushToOcMachineNodes)
    unsigned int numberOfConnectedOcPeers = 0;
    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
    {
        if (peers[i].isOcMachineNode() && peers[i].tcp4Protocol && peers[i].isConnectedAccepted && !peers[i].isClosing)
        {
            numberOfConnectedOcPeers++;
        }
    }
    setText(message, L"OC machines: ");
    appendNumber(message, numberOfConnectedOcPeers, FALSE);
    appendText(message, L"/");
    appendNumber(message, numberOfOcPeers, FALSE);
    appendText(message, L" connected; invocations sent ");
    appendNumber(message, numberOfOcInvocationsSent, FALSE);
    appendText(message, L", dropped ");
    appendNumber(message, numberOfOcInvocationsDropped, FALSE);
    logToConsole(message);
}

static void logHealthStatus()
{
    setText(message, (isMainMode()) ? L"MAIN" : L"aux");
    appendText(message, L"&");
    appendText(message, (mainAuxStatus & 2) ? L"MAIN" : L"aux");
    logToConsole(message);

    // print statuses of thread
    // this accepts a small error when switching day to first day of the next month
    bool allThreadsAreGood = true;
    setText(message, L"Thread status: ");
    for (int i = 0; i < nTickProcessorIDs; i++)
    {
        unsigned long long tid = tickProcessorIDs[i];
        long long diffInSecond = 86400 * (utcTime.Day - threadTimeCheckin[tid].day) + 3600 * (utcTime.Hour - threadTimeCheckin[tid].hour)
            + 60 * (utcTime.Minute - threadTimeCheckin[tid].minute) + (utcTime.Second - threadTimeCheckin[tid].second);
        if (diffInSecond > 120) // if they don't check in in 2 minutes, we can assume the thread is already crashed
        {
            allThreadsAreGood = false;
            appendText(message, L"Tick Processor #");
            appendNumber(message, tid, false);
            appendText(message, L" is not responsive | ");
        }
    }

    for (int i = 0; i < nRequestProcessorIDs; i++)
    {
        unsigned long long tid = requestProcessorIDs[i];
        long long diffInSecond = 86400 * (utcTime.Day - threadTimeCheckin[tid].day) + 3600 * (utcTime.Hour - threadTimeCheckin[tid].hour)
            + 60 * (utcTime.Minute - threadTimeCheckin[tid].minute) + (utcTime.Second - threadTimeCheckin[tid].second);
        if (diffInSecond > 120) // if they don't check in in 2 minutes, we can assume the thread is already crashed
        {
            allThreadsAreGood = false;
            appendText(message, L"Request Processor #");
            appendNumber(message, tid, false);
            appendText(message, L" is not responsive | ");
        }
    }
    if (allThreadsAreGood)
    {
        appendText(message, L"All threads are healthy.");
    }
    logToConsole(message);

    // Print used function call stack size
    setText(message, L"Function call stack usage: ");
    unsigned int maxStackUsageTick = 0;
    unsigned int maxStackUsageContract = 0;
    unsigned int maxStackUsageRequest = 0;
    for (int i = 0; i < MAX_NUMBER_OF_PROCESSORS; i++)
    {
        const Processor& processor = processors[i];
        unsigned int used = processor.maxStackUsed();
        switch (processor.type)
        {
        case Processor::TickProcessor:
            if (maxStackUsageTick < used)
                maxStackUsageTick = used;
            break;
        case Processor::ContractProcessor:
            if (maxStackUsageContract < used)
                maxStackUsageContract = used;
            break;
        case Processor::RequestProcessor:
            if (maxStackUsageRequest < used)
                maxStackUsageRequest = used;
            break;
        }
    }
    appendText(message, L"Contract Processor ");
    appendNumber(message, maxStackUsageContract, TRUE);
    appendText(message, L" | Tick Processor ");
    appendNumber(message, maxStackUsageTick, TRUE);
    appendText(message, L" | Request Processor ");
    appendNumber(message, maxStackUsageRequest, TRUE);
    appendText(message, L" | Capacity ");
    appendNumber(message, STACK_SIZE, TRUE);
    logToConsole(message);
    if (maxStackUsageContract > STACK_SIZE / 2 || maxStackUsageTick > STACK_SIZE / 2 || maxStackUsageRequest > STACK_SIZE / 2)
    {
        logToConsole(L"WARNING: Developers should increase stack size!");
    }

    setText(message, L"Contract status: ");
    bool anyContractError = false;
    for (int i = 0; i < contractCount; i++)
    {
        if (contractError[i])
        {
            if (anyContractError)
                appendText(message, L" | ");
            anyContractError = true;
            appendText(message, L"Contract #");
            appendNumber(message, i, FALSE);
            appendText(message, L": ");
            const CHAR16* errorMsg = nullptr;
            switch (contractError[i])
            {
            // The alloc failures can be fixed by increasing the size of ContractLocalsStack
            case ContractErrorAllocInputOutputFailed: errorMsg = L"AllocInputOutputFailed"; break;
            case ContractErrorAllocLocalsFailed: errorMsg = L"AllocLocalsFailed"; break;
            case ContractErrorAllocContextOtherFunctionCallFailed: errorMsg = L"AllocContextOtherFunctionCallFailed"; break;
            case ContractErrorAllocContextOtherProcedureCallFailed: errorMsg = L"AllocContextOtherProcedureCallFailed"; break;
            // TooManyActions can be fixed by calling less actions or increasing the size of ContractActionTracker
            case ContractErrorTooManyActions: errorMsg = L"TooManyActions"; break;
            // Timeout requires to remove endless loop, speed-up code, or change the timeout
            case ContractErrorTimeout: errorMsg = L"Timeout"; break;
            case ContractErrorIPOFailed: errorMsg = L"IPO failed"; break;
            }
            if (errorMsg)
                appendText(message, errorMsg);
            else
                appendNumber(message, contractError[i], FALSE);
        }
    }
    if (!anyContractError)
    {
        appendText(message, L"all healthy");
    }
    logToConsole(message);

    // Print info about stack buffers used to run contracts
    setText(message, L"Contract stack buffer usage: ");
    for (int i = 0; i < NUMBER_OF_CONTRACT_EXECUTION_BUFFERS; ++i)
    {
        appendText(message, L"buf ");
        appendNumber(message, i, FALSE);
        if (contractLocalsStackLock[i])
            appendText(message, L" (locked)");
        appendText(message, L" current ");
        appendNumber(message, contractLocalsStack[i].size(), TRUE);
#ifdef TRACK_MAX_STACK_BUFFER_SIZE
        appendText(message, L", max ");
        appendNumber(message, contractLocalsStack[i].maxSizeObserved(), TRUE);
        appendText(message, L", failed alloc ");
        appendNumber(message, contractLocalsStack[i].failedAllocAttempts(), TRUE);
#endif
        appendText(message, L" | ");
    }
    appendText(message, L"capacity per buf ");
    appendNumber(message, contractLocalsStack[0].capacity(), TRUE);
    appendText(message, L" | max processors waiting ");
    appendNumber(message, contractLocalsStackLockWaitingCountMax, TRUE);
    logToConsole(message);

    setText(message, L"Common buffers: invalid release ");
    appendNumber(message, commonBuffers.getInvalidReleaseCount(), FALSE);
    appendText(message, L", max waiting processors ");
    appendNumber(message, commonBuffers.getMaxWaitingProcessorCount(), FALSE);
    logToConsole(message);

    setText(message, L"Connections:");
    for (int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; ++i)
    {
        unsigned long long connectionStatusIndicator = (unsigned long long)peers[i].tcp4Protocol;
        if (connectionStatusIndicator > 1)
        {
            appendText(message, L" [");
            appendIPv4Address(message, peers[i].address);
            appendText(message, L":");
            appendText(message, peers[i].isIncommingConnection ? L"i" : L"o");
            if (peers[i].isClosing)
            {
                appendText(message, L"c");
            }
            if (peers[i].isReceiving)
            {
                appendText(message, L"r");
            }
            if (peers[i].isTransmitting)
            {
                appendText(message, L"t");
                appendNumber(message, peers[i].dataToTransmitSize, FALSE);
            }
            appendText(message, L"]");
        }
    }
    logToConsole(message);
}

static void processKeyPresses()
{
    EFI_INPUT_KEY key;
    if (!st->ConIn->ReadKeyStroke(st->ConIn, &key))
    {

        
        // map normal key strokes or execute actions
        switch (key.UnicodeChar) {
            /*
            * maps the key.ScanCode to the pause key
            * on some mainboards the PAUSE key does real pause and on Apple is no PAUSE key
            */
        case L'p':
            key.ScanCode = 0x48; // map to pause key; action defined below
            break;
            /*
            * Just prints QUBIC QUBIC QUBIC QUBIC QUBIC to the screen
            * An example how to use other keys and directly return to not continue with the ScanCode
            * Uncomment it for testing
            */
            // case L'q':
            // setText(message, L"QUBIC QUBIC QUBIC QUBIC QUBIC");
            // logToConsole(message);
            // return;
        }


        switch (key.ScanCode)
        {
        /*
        *
        * F2 Key
        * By pressing the F2 Key the node will display the current status.
        * The status includes:
        * Version, faulty Computors, Last Tick Date,
        * Digest of spectrum, universe, and computer, number of transactions and solutions processed
        */
        case 0x0C:
        {
#ifndef NDEBUG
            forceLogToConsoleAsAddDebugMessage = true;
#endif

            setText(message, L"Qubic ");
            appendQubicVersion(message);
            appendText(message, L".");
            logToConsole(message);

            unsigned int numberOfFaultyComputors = 0;
            for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
            {
                if (faultyComputorFlags[i >> 6] & (1ULL << (i & 63)))
                {
                    getIdentity(broadcastedComputors.computors.publicKeys[i].m256i_u8, message, false);
                    appendText(message, L" = ");
                    long long amount = 0;
                    const int spectrumIndex = ::spectrumIndex(broadcastedComputors.computors.publicKeys[i]);
                    if (spectrumIndex >= 0)
                    {
                        amount = energy(spectrumIndex);
                    }
                    appendNumber(message, amount, TRUE);
                    appendText(message, L" qus");
                    logToConsole(message);

                    numberOfFaultyComputors++;
                }
            }
            setNumber(message, numberOfFaultyComputors, TRUE);
            appendText(message, L" faulty computors.");
            logToConsole(message);

            setText(message, L"Tick time was set to ");
            appendNumber(message, etalonTick.year / 10, FALSE);
            appendNumber(message, etalonTick.year % 10, FALSE);
            appendText(message, L".");
            appendNumber(message, etalonTick.month / 10, FALSE);
            appendNumber(message, etalonTick.month % 10, FALSE);
            appendText(message, L".");
            appendNumber(message, etalonTick.day / 10, FALSE);
            appendNumber(message, etalonTick.day % 10, FALSE);
            appendText(message, L" ");
            appendNumber(message, etalonTick.hour / 10, FALSE);
            appendNumber(message, etalonTick.hour % 10, FALSE);
            appendText(message, L":");
            appendNumber(message, etalonTick.minute / 10, FALSE);
            appendNumber(message, etalonTick.minute % 10, FALSE);
            appendText(message, L":");
            appendNumber(message, etalonTick.second / 10, FALSE);
            appendNumber(message, etalonTick.second % 10, FALSE);
            appendText(message, L".");
            appendNumber(message, etalonTick.millisecond / 100, FALSE);
            appendNumber(message, etalonTick.millisecond % 100 / 10, FALSE);
            appendNumber(message, etalonTick.millisecond % 10, FALSE);
            appendText(message, L".");
            logToConsole(message);

            CHAR16 digestChars[60 + 1];
            getIdentity(etalonTick.saltedSpectrumDigest.m256i_u8, digestChars, true);

            setNumber(message, spectrumInfo.totalAmount, TRUE);
            appendText(message, L" qus in ");
            appendNumber(message, spectrumInfo.numberOfEntities, TRUE);
            appendText(message, L" entities (digest = ");
            appendText(message, digestChars);
            appendText(message, L"); ");
            appendNumber(message, numberOfTransactions, TRUE);
            appendText(message, L" transactions.");
            logToConsole(message);

            setText(message, L"Universe digest = ");
            getIdentity(etalonTick.saltedUniverseDigest.m256i_u8, digestChars, true);
            appendText(message, digestChars);
            appendText(message, L".");
            logToConsole(message);

            setText(message, L"Computer digest = ");
            getIdentity(etalonTick.saltedComputerDigest.m256i_u8, digestChars, true);
            appendText(message, digestChars);
            appendText(message, L".");
            logToConsole(message);

            setText(message, L"TxBody digest = ");
            appendNumber(message, etalonTick.saltedTransactionBodyDigest, false);
            appendText(message, L".");
            logToConsole(message);

            setText(message, L"resourceTestingDigest = ");
            appendNumber(message, resourceTestingDigest, false);
            appendText(message, L".");
            logToConsole(message);

            unsigned int numberOfPublishedSolutions = 0, numberOfRecordedSolutions = 0, numberOfObsoleteSolutions = 0;
            for (unsigned int i = 0; i < system.numberOfSolutions; i++)
            {
                if (solutionPublicationTicks[i])
                {
                    numberOfPublishedSolutions++;

                    if (solutionPublicationTicks[i] == SOLUTION_RECORDED_FLAG)
                    {
                        numberOfRecordedSolutions++;
                    }
                    else if (solutionPublicationTicks[i] == SOLUTION_OBSOLETE_FLAG)
                    {
                        numberOfObsoleteSolutions++;
                    }
                }
            }
            setNumber(message, numberOfRecordedSolutions, TRUE);
            appendText(message, L"/");
            appendNumber(message, numberOfPublishedSolutions, TRUE);
            appendText(message, L"/");
            appendNumber(message, numberOfObsoleteSolutions, TRUE);
            appendText(message, L"/");            
            appendNumber(message, system.numberOfSolutions, TRUE);
            appendText(message, L" solutions.");
            logToConsole(message);

            logHealthStatus();

            setText(message, L"Entity balance dust threshold: ");
            appendNumber(message, (dustThresholdBurnAll > dustThresholdBurnHalf) ? dustThresholdBurnAll : dustThresholdBurnHalf, TRUE);
            logToConsole(message);

#if TICK_STORAGE_AUTOSAVE_MODE
#if TICK_STORAGE_AUTOSAVE_MODE == 2
            setText(message, L"Auto-save disabled, use F8 key to trigger save");
#else
            setText(message, L"Auto-save enabled in AUX mode: every ");
            appendNumber(message, TICK_STORAGE_AUTOSAVE_TICK_PERIOD, FALSE);
            appendText(message, L" ticks, next at tick ");
            appendNumber(message, nextPersistingNodeStateTick, FALSE);
#endif
            logToConsole(message);
#endif

            setText(message, L"Average K12 duration of state digests is ");
            appendNumber(message, QPI::div(K12MeasurementsSum, K12MeasurementsCount), TRUE);
            appendText(message, L" ticks.");
            logToConsole(message);

#ifndef NDEBUG
            forceLogToConsoleAsAddDebugMessage = false;
#endif
        }
        break;

        /*
        *
        * F3 Key
        * By Pressing the F3 Key the node will display the current state of the mining race
        * You can see which of your ID's is at which position.
        */
        case 0x0D:
        {
            unsigned int numberOfScoredMiners = 0;
            for (unsigned int i = 0; i < numberOfMiners; i++)
            {
                if (minerScores[i] != NO_MINER_SCORE)
                {
                    numberOfScoredMiners++;
                }
            }
            setNumber(message, numberOfMiners, TRUE);
            appendText(message, L" miners, ");
            appendNumber(message, numberOfScoredMiners, TRUE);
            appendText(message, L" scored (best error = ");
            appendNumber(message, minerScores[0], TRUE);
            appendText(message, L", worst computor error = ");
            appendNumber(message, minimumComputorScore, TRUE);
            appendText(message, L", worst candidate error = ");
            appendNumber(message, minimumCandidateScore, TRUE);
            appendText(message, L").");
            logToConsole(message);

            setText(message, L"DogeMining: ");
            gDogeMiningStats.appendLog(message);
            logToConsole(message);

            setText(message, L"AntColony: ");
            gAntColony.stats().appendLog(message);
            appendText(message, L" | replay cache ");
            appendNumber(message, gAntColony.replayCacheOccupancy(), TRUE);
            logToConsole(message);

            AntPendingSolutions::Stats pending;
            unsigned int pendingCount = 0;
            gAntPendingSolutions.getStats(pending, pendingCount);
            setText(message, L"AntPool: queued ");
            appendNumber(message, pendingCount, TRUE);
            appendText(message, L" | received ");
            appendNumber(message, pending.received, TRUE);
            appendText(message, L" | published ");
            appendNumber(message, pending.published, TRUE);
            appendText(message, L" | recorded ");
            appendNumber(message, pending.recorded, TRUE);
            appendText(message, L" | dropped: nonCanonical ");
            appendNumber(message, pending.droppedNonCanonical, TRUE);
            appendText(message, L", badAnchor ");
            appendNumber(message, pending.droppedBadAnchor, TRUE);
            appendText(message, L", parentUnknown ");
            appendNumber(message, pending.droppedParentUnknown, TRUE);
            appendText(message, L", unscorable ");
            appendNumber(message, pending.droppedUnscorable, TRUE);
            appendText(message, L", unacceptable ");
            appendNumber(message, pending.droppedUnacceptable, TRUE);
            appendText(message, L", duplicate ");
            appendNumber(message, pending.droppedDuplicate, TRUE);
            appendText(message, L", full ");
            appendNumber(message, pending.droppedFull, TRUE);
            appendText(message, L" | obsolete: parentGone ");
            appendNumber(message, pending.obsoleteParentGone, TRUE);
            appendText(message, L", expired ");
            appendNumber(message, pending.obsoleteExpired, TRUE);
            appendText(message, L", gateRejected ");
            appendNumber(message, pending.obsoleteGateRejected, TRUE);
            appendText(message, L" | claim mismatch ");
            appendNumber(message, pending.claimMismatch, TRUE);
            logToConsole(message);
        }
        break;

        /*
        * F4 Key
        * By Pressing the F4 Key the node will drop all currently active connections.
        * This forces the node to reconnect to known peers and can help to recover stuck situations.
        */
        case 0x0E:
        {
            logToConsole(L"Pressed F4 key");
            closeAllPeers();
        }
        break;

        /*
        * F5 Key
        * By Pressing the F5 Key the node will issue new votes for it's COMPUTORS.
        * By issuing new "empty" votes a tick can by bypassed if there is no consensus. (to few computors which voted)
        */
        case 0x0F:
        {
            logToConsole(L"Pressed F5 key");
            forceNextTick = true;
        }
        break;

        /*
        * F6 Key
        * By Pressing the F6 Key the current state of Qubic is saved to the disk.
        * The files generated will be appended by .000
        */
        case 0x10:
        {
            logToConsole(L"Pressed F6 key");
            SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 4] = L'0';
            SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 3] = L'0';
            SPECTRUM_FILE_NAME[sizeof(SPECTRUM_FILE_NAME) / sizeof(SPECTRUM_FILE_NAME[0]) - 2] = L'0';
            saveSpectrum();

            UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 4] = L'0';
            UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 3] = L'0';
            UNIVERSE_FILE_NAME[sizeof(UNIVERSE_FILE_NAME) / sizeof(UNIVERSE_FILE_NAME[0]) - 2] = L'0';
            saveUniverse();

            CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 4] = L'0';
            CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 3] = L'0';
            CONTRACT_FILE_NAME[sizeof(CONTRACT_FILE_NAME) / sizeof(CONTRACT_FILE_NAME[0]) - 2] = L'0';

            saveContractStateFiles();

            CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 4] = L'0';
            CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 3] = L'0';
            CONTRACT_EXEC_FEES_REC_FILE_NAME[sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME) / sizeof(CONTRACT_EXEC_FEES_REC_FILE_NAME[0]) - 2] = L'0';

            saveContractExecFeeFiles();

            saveBtcPriceSeries(BTC_PRICE_KIND_F6, 0, system.tick);

#ifdef ENABLE_PROFILING
            gProfilingDataCollector.writeToFile();
#endif
        }
        break;

        /*
        * F7 Key
        * Force switching epoch
        * By pressing F7 key, next tick digest will be zeroes to fix a corner case where weak nodes cannot get through new epoch
        * due to missing data. This flag will be reset only when the seamless transition procedure happen.
        */
        case 0x11:
        {
            logToConsole(L"Pressed F7 key");
            forceSwitchEpoch = true;
        }
        break;

        /*
        * F8 Key
        * Takes a snapshot of tick storage and save it to disk
        */
        case 0x12:
        {
            logToConsole(L"Pressed F8 key");
#if TICK_STORAGE_AUTOSAVE_MODE
            ATOMIC_STORE32(requestPersistingNodeState, 1);
#else
            logToConsole(L"Manual trigger saving snapshot is disabled.");
#endif
        }
        break;

        /*
        * F9 Key
        * By Pressing the F9 Key the Node resends the issued votes for its Computors (unchanged, see resendStoredTickVotes()),
        * or creates them if this node has not sent votes for the current tick yet (e.g. it was AUX until now).
        */
        case 0x13:
        {
            logToConsole(L"Pressed F9 key");
            ATOMIC_STORE32(manualTickVotesReissueRequested, 1);
        }
        break;

        /*
        * F10 Key
        * By Pressing the F10 Key epochTransitionCleanMemoryFlag is set to 1
        * Allowing the node to clean memory and continue switching to new epoch
        */
        case 0x14:
        {
            logToConsole(L"Pressed F10 key: epochTransitionCleanMemoryFlag => 1");
            epochTransitionCleanMemoryFlag = 1;
        }
        break;

        /*
        * F11 Key
        * By Pressing the F11 Key the node can switch between static and dynamic network mode
        * static: incoming connections are blocked and peer list will not be altered
        * dynamic: all connections are open, peers are added and removed dynamically
        */
        case 0x15:
        {
            listOfPeersIsStatic = !listOfPeersIsStatic;
        }
        break;

        /*
        * F12 Key
        * By Pressing the F12 Key the node can switch between aux&aux, aux&MAIN, MAIN&aux, and MAIN&MAIN mode.
        * MAIN: the node is issuing ticks and participate as "COMPUTOR" in the network
        * aux: the node is running without participating active as "COMPUTOR" in the network
        * Upon epoch change aux&aux, and MAIN&MAIN statuses are retained, aux&MAIN, and MAIN&aux are reverted.
        * !! IMPORTANT !! only one MAIN instance per COMPUTOR is allowed.
        */
        case 0x16:
        {
            if (requestPersistingNodeState == 1 || persistingNodeStateTickProcWaiting == 1)
            {
                logToConsole(L"Unable to switch mode because node is saving states.");
            }
            else
            {
                mainAuxStatus = (mainAuxStatus + 1) & 3;
                setText(message, (isMainMode()) ? L"MAIN" : L"aux");
                appendText(message, L"&");
                appendText(message, (mainAuxStatus & 2) ? L"MAIN" : L"aux");
                logToConsole(message);
            }
        }
        break;

        /*
        * ESC Key
        * By Pressing the ESC Key the node will stop
        */
        case 0x17:
        {
            shutDownNode = 1;
        }
        break;

        /*
        * PAUSE key
        * By pressing the PAUSE key you can cycle through the log output verbosity level
        */
        case 0x48:
        {
            consoleLoggingLevel = (consoleLoggingLevel + 1) % 3;
        }
        break;
        }
    }
}

EFI_STATUS efi_main(EFI_HANDLE imageHandle, EFI_SYSTEM_TABLE* systemTable)
{
    ih = imageHandle;
    st = systemTable;
    rs = st->RuntimeServices;
    bs = st->BootServices;

    bs->SetWatchdogTimer(0, 0, 0, NULL);

    initTime();

    st->ConOut->ClearScreen(st->ConOut);
    setText(message, L"Qubic ");
    appendQubicVersion(message);
    appendText(message, L" is launched.");
    logToConsole(message);

    if (initialize())
    {
        logToConsole(L"Setting up multiprocessing ...");

        #if !defined(NDEBUG)
        // Set flag to false BEFORE starting any processors to avoid race condition
        debugLogOnlyMainProcessorRunning = false;
        #endif

        unsigned int computingProcessorNumber;
        EFI_GUID mpServiceProtocolGuid = EFI_MP_SERVICES_PROTOCOL_GUID;
        bs->LocateProtocol(&mpServiceProtocolGuid, NULL, (void**)&mpServicesProtocol);
        unsigned long long numberOfAllProcessors, numberOfEnabledProcessors;
        mpServicesProtocol->GetNumberOfProcessors(mpServicesProtocol, &numberOfAllProcessors, &numberOfEnabledProcessors);
        mpServicesProtocol->WhoAmI(mpServicesProtocol, &mainThreadProcessorID); // get the proc Id of main thread (for later use)

        registerAsynFileIO(mpServicesProtocol);
        
        // Initialize resource management
        // ASSUMPTION: - each processor (CPU core) is bound to different functional thread.
        //             - there are potentially 2+ tick processors in the future
        // procId is guaranteed lower than MAX_NUMBER_OF_PROCESSORS (https://github.com/tianocore/edk2/blob/master/MdePkg/Include/Protocol/MpService.h#L615)
        // First part: tick processors always process solutions         
        nTickProcessorIDs = 0;
        nRequestProcessorIDs = 0;
        nContractProcessorIDs = 0;
        nSolutionProcessorIDs = 0;
        
        for (int i = 0; i < MAX_NUMBER_OF_PROCESSORS; i++)
        {
            solutionProcessorFlags[i] = false;
            preprocessSolutionFlags[i] = false;
        }

        for (unsigned int i = 0; i < numberOfAllProcessors && numberOfProcessors < MAX_NUMBER_OF_PROCESSORS; i++)
        {
            EFI_PROCESSOR_INFORMATION processorInformation;
            mpServicesProtocol->GetProcessorInfo(mpServicesProtocol, i, &processorInformation);
            if (processorInformation.StatusFlag == (PROCESSOR_ENABLED_BIT | PROCESSOR_HEALTH_STATUS_BIT))
            {
                if (!allocPoolWithErrorLog(L"processor[i]", BUFFER_SIZE, &processors[numberOfProcessors].buffer, __LINE__))
                {
                    numberOfProcessors = 0;

                    break;
                }
                if (!processors[numberOfProcessors].alloc(STACK_SIZE))
                {
                    logToConsole(L"Failed to allocate stack for processor!");
                    numberOfProcessors = 0;
                    break;
                }

                if (numberOfProcessors == 2)
                {
                    processors[numberOfProcessors].type = Processor::ContractProcessor;
                    processors[numberOfProcessors].setupFunction(contractProcessor, 0);
                    computingProcessorNumber = numberOfProcessors;
                    contractProcessorIDs[nContractProcessorIDs++] = i;
                }
                else
                {
                    if (numberOfProcessors == 1)
                    {
                        processors[numberOfProcessors].type = Processor::TickProcessor;
                        processors[numberOfProcessors].setupFunction(tickProcessor, &processors[numberOfProcessors]);
                        tickProcessorIDs[nTickProcessorIDs++] = i;
                    }
                    else
                    {
                        processors[numberOfProcessors].type = Processor::RequestProcessor;
                        processors[numberOfProcessors].setupFunction(requestProcessor, &processors[numberOfProcessors]);
                        requestProcessorIDs[nRequestProcessorIDs++] = i;
                    }

                    createEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, shutdownCallback, NULL, &processors[numberOfProcessors].event);
                    mpServicesProtocol->StartupThisAP(mpServicesProtocol, Processor::runFunction, i, processors[numberOfProcessors].event, 0, &processors[numberOfProcessors], NULL);

                    if (!solutionProcessorFlags[i % NUMBER_OF_SOLUTION_PROCESSORS]
                        && !solutionProcessorFlags[i])
                    {
                        solutionProcessorFlags[i % NUMBER_OF_SOLUTION_PROCESSORS] = true;
                        solutionProcessorFlags[i] = true;
                        if (nSolutionProcessorIDs < NUMBER_OF_PREPROCESS_SOLUTION_PROCESSORS)
                        {
                            preprocessSolutionFlags[i] = true;
                        }
                        solutionProcessorIDs[nSolutionProcessorIDs++] = i;
                    }
                }
                numberOfProcessors++;
            }
        }
        if (numberOfProcessors < 3)
        {
            logToConsole(L"At least 4 healthy enabled processors are required! Exiting...");
        }
        else
        {
            setNumber(message, 1 + numberOfProcessors, TRUE);
            appendText(message, L"/");
            appendNumber(message, numberOfAllProcessors, TRUE);
            appendText(message, L" processors are being used.");
            logToConsole(message);

            setText(message, L"Main: Processor #");
            appendNumber(message, mainThreadProcessorID, false);
            logToConsole(message);

            setText(message, L"Tick processors: ");
            for (int i = 0; i < nTickProcessorIDs; i++)
            {
                appendText(message, L"Processor #");
                appendNumber(message, tickProcessorIDs[i], false);
                if (i != nTickProcessorIDs -1) appendText(message, L" | ");
            }
            logToConsole(message);

            setText(message, L"Request processors: ");
            for (int i = 0; i < nRequestProcessorIDs; i++)
            {
                appendText(message, L"Processor #");
                appendNumber(message, requestProcessorIDs[i], false);
                if (i != nRequestProcessorIDs - 1) appendText(message, L" | ");
            }
            logToConsole(message);

            setText(message, L"Solution processors: ");
            for (int i = 0; i < nSolutionProcessorIDs; i++)
            {
                appendText(message, L"Processor #");
                appendNumber(message, solutionProcessorIDs[i], false);
                if (i != nSolutionProcessorIDs - 1) appendText(message, L" | ");
            }
            logToConsole(message);

            if (NUMBER_OF_SOLUTION_PROCESSORS * 2 > numberOfProcessors)
            {
                logToConsole(L"WARNING: NUMBER_OF_SOLUTION_PROCESSORS should not be greater than half of the total processor number!");
            }

            // -----------------------------------------------------
            // Main loop
            unsigned int salt;
            _rdrand32_step(&salt);

#if TICK_STORAGE_AUTOSAVE_MODE == 1
            // Use random tick offset to reduce risk of several nodes doing auto-save in parallel (which can lead to bad topology and misalignment)
            nextPersistingNodeStateTick = system.tick + random(TICK_STORAGE_AUTOSAVE_TICK_PERIOD) + TICK_STORAGE_AUTOSAVE_TICK_PERIOD / 10;
#endif
            
            unsigned long long clockTick = 0, systemDataSavingTick = 0, loggingTick = 0, peerRefreshingTick = 0, tickRequestingTick = 0;
            unsigned int tickRequestingIndicator = 0, futureTickRequestingIndicator = 0;
            autoResendTickVotes.lastTick = system.initialTick;
            autoResendTickVotes.lastCheck = __rdtsc();
            logToConsole(L"Init complete! Entering main loop ...");
            while (!shutDownNode)
            {
                if (criticalSituation == 1)
                {
                    logToConsole(L"CRITICAL SITUATION #1!!!");
                }
                if (ts.nextTickTransactionOffset + MAX_TRANSACTION_SIZE > ts.tickTransactions.storageSpaceCurrentEpoch)
                {
                    logToConsole(L"Transaction storage is full!!!");
                }

                const unsigned long long curTimeTick = __rdtsc();

                if (curTimeTick - clockTick >= (frequency >> 1))
                {
                    clockTick = curTimeTick;

                    PROFILE_NAMED_SCOPE("main loop: updateTime()");
                    updateTime();

                    // Report a stalled scorer from the main thread. Anything other than ScoreStatusOk means the
                    // node cannot verify mining solutions; add a case per new status kind.
                    switch (score->getLastStatus())
                    {
                    case ScoreStatusOk:
                        break;
                    default:
                        logToConsole(L"ERROR: score engine not ready - node cannot verify mining solutions.");
                        break;
                    }
                    if (!gBtcPriceFeed.synced)
                    {
                        logToConsole(L"ERROR: BTC price series lost - node cannot verify mining solutions.");
                    }
                }

                if (contractProcessorState == 1)
                {
                    contractProcessorState = 2;
                    createEvent(EVT_NOTIFY_SIGNAL, TPL_NOTIFY, contractProcessorShutdownCallback, NULL, &contractProcessorEvent);
                    mpServicesProtocol->StartupThisAP(mpServicesProtocol, Processor::runFunction, contractProcessorIDs[0], contractProcessorEvent, MAX_CONTRACT_ITERATION_DURATION * 1000, &processors[computingProcessorNumber], NULL);
                }
                /*if (!computationProcessorState && (computation || __computation))
                {
                    numberOfAllSCs++;
                    computationProcessorState = 1;
                    createEvent(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, shutdownCallback, NULL, &computationProcessorEvent);
                    if (status = mpServicesProtocol->StartupThisAP(mpServicesProtocol, computationProcessor, computingProcessorNumber, computationProcessorEvent, MAX_CONTRACT_ITERATION_DURATION * 1000, NULL, NULL))
                    {
                        numberOfNonLaunchedSCs++;
                        logStatusToConsole(L"EFI_MP_SERVICES_PROTOCOL.StartupThisAP() fails", status, __LINE__);
                    }
                }*/
                peerTcp4Protocol->Poll(peerTcp4Protocol);

                for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
                {
                    // handle new connections. For Oracle Machine and OC machine, not need the ExchangePublicPeers
                    if (peerConnectionNewlyEstablished(i) && !peers[i].isOracleMachineNode() && !peers[i].isOcMachineNode())
                    {
                        // new connection established:
                        // prepare and send ExchangePublicPeers message
                        ExchangePublicPeers* request = (ExchangePublicPeers*)&peers[i].dataToTransmit[sizeof(RequestResponseHeader)];
                        bool noVerifiedPublicPeers = true;
                        // Only check non-private peers for handshake status
                        for (unsigned int k = NUMBER_OF_PRIVATE_IP; k < numberOfPublicPeers; k++)
                        {
                            if (publicPeers[k].isHandshaked /*&& publicPeers[k].isFullnode*/)
                            {
                                noVerifiedPublicPeers = false;

                                break;
                            }
                        }
                        for (unsigned int j = 0; j < NUMBER_OF_EXCHANGED_PEERS; j++)
                        {
                            if (noVerifiedPublicPeers)
                            {
                                // no verified public peers -> send 0.0.0.0
                                request->peers[j].u32 = 0;
                            }
                            else
                            {
                                if (NUMBER_OF_PRIVATE_IP < numberOfPublicPeers)
                                {
                                    // randomly select verified public peers and discard private IPs
                                    // first NUMBER_OF_PRIVATE_IP ips are same on both array publicPeers and knownPublicPeers
                                    const unsigned int publicPeerIndex = NUMBER_OF_PRIVATE_IP + random(numberOfPublicPeers - NUMBER_OF_PRIVATE_IP);
                                    // share the peer if it's not our private IPs and is handshaked
                                    if (publicPeers[publicPeerIndex].isHandshaked)
                                    {
                                        request->peers[j] = publicPeers[publicPeerIndex].address;
                                    }
                                    else
                                    {
                                        j--;
                                    }
                                }
                                else
                                {
                                    request->peers[j].u32 = 0;
                                }
                            }
                        }

                        RequestResponseHeader* requestHeader = (RequestResponseHeader*)peers[i].dataToTransmit;
                        requestHeader->setSize<sizeof(RequestResponseHeader) + sizeof(ExchangePublicPeers)>();
                        requestHeader->randomizeDejavu();
                        requestHeader->setType(ExchangePublicPeers::type());
                        peers[i].dataToTransmitSize = requestHeader->size();
                        _InterlockedIncrement64(&numberOfDisseminatedRequests);

                        // send RequestComputors message at beginning of epoch
                        if (!broadcastedComputors.computors.epoch
                            || broadcastedComputors.computors.epoch != system.epoch)
                        {
                            requestedComputors.header.randomizeDejavu();
                            copyMem(&peers[i].dataToTransmit[peers[i].dataToTransmitSize], &requestedComputors, requestedComputors.header.size());
                            peers[i].dataToTransmitSize += requestedComputors.header.size();
                            _InterlockedIncrement64(&numberOfDisseminatedRequests);
                        }
                    }

                    // receive and transmit on active connections
                    peerReceiveAndTransmit(i, salt);

                    // reconnect if this peer slot has no active connection
                    peerReconnectIfInactive(i, PORT);

                    if (peers[i].isOracleMachineNode())
                    {
                        if (ORACLE_MACHINE_CONNECTION_TIMEOUT_SECS > 0
                            && peers[i].connectionStartTime > 0
                            && peers[i].isConnectingAccepting
                            && ((__rdtsc() - peers[i].connectionStartTime) / frequency > ORACLE_MACHINE_CONNECTION_TIMEOUT_SECS))
                        {
                            closePeer(&peers[i], ORACLE_MACHINE_GRACEFUL_CLOSE_RETRIES);
                        }

                        // inactivity timeout between 1 and 2 minutes (depending on peer index to reduce risk of
                        // all OM node connections being closed simultaneously)
                        const unsigned long long OM_INACTIVITY_TIMEOUT_SECS = 120 - (i % 5) * 15;
                        if (peers[i].isConnectedAccepted &&
                            !peers[i].isClosing &&
                            peers[i].lastOMActivityTime > 0 &&
                            ((__rdtsc() - peers[i].lastOMActivityTime) / frequency > OM_INACTIVITY_TIMEOUT_SECS))
                        {
                            closePeer(&peers[i], ORACLE_MACHINE_GRACEFUL_CLOSE_RETRIES);
                        }
                    }
                    else if (peers[i].isOcMachineNode())
                    {
                        // Mirror the OM connection lifecycle handling for OC machine peers.
                        if (OC_MACHINE_CONNECTION_TIMEOUT_SECS > 0
                            && peers[i].connectionStartTime > 0
                            && peers[i].isConnectingAccepting
                            && ((__rdtsc() - peers[i].connectionStartTime) / frequency > OC_MACHINE_CONNECTION_TIMEOUT_SECS))
                        {
                            closePeer(&peers[i], OC_MACHINE_GRACEFUL_CLOSE_RETRIES);
                        }

                        const unsigned long long OC_INACTIVITY_TIMEOUT_SECS = 120 - (i % 5) * 15;
                        if (peers[i].isConnectedAccepted &&
                            !peers[i].isClosing &&
                            peers[i].lastOcActivityTime > 0 &&
                            ((__rdtsc() - peers[i].lastOcActivityTime) / frequency > OC_INACTIVITY_TIMEOUT_SECS))
                        {
                            closePeer(&peers[i], OC_MACHINE_GRACEFUL_CLOSE_RETRIES);
                        }
                    }

                }

#if !TICK_STORAGE_AUTOSAVE_MODE
                // Only save system + score cache + ant replay cache to file regularly here if on AUX
                // and snapshot auto-save is disabled
                if ((!isMainMode())
                    && curTimeTick - systemDataSavingTick >= SYSTEM_DATA_SAVING_PERIOD * frequency / 1000)
                {
                    systemDataSavingTick = curTimeTick;

                    saveSystem();
                    score->saveScoreCache(system.epoch);
                    gAntColony.saveReplayCache(system.epoch, NULL);
                }
#endif
                tryResendTickVotes();

                if (curTimeTick - peerRefreshingTick >= PEER_REFRESHING_PERIOD * frequency / 1000)
                {
                    peerRefreshingTick = curTimeTick;

                    unsigned short suitablePeerIndices[NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS];
                    setMem(suitablePeerIndices, sizeof(suitablePeerIndices), 0);
                    unsigned short numberOfSuitablePeers = 0;
                    for (unsigned int i = 0; i < NUMBER_OF_OUTGOING_CONNECTIONS + NUMBER_OF_INCOMING_CONNECTIONS; i++)
                    {
                        if (peers[i].tcp4Protocol && peers[i].isConnectedAccepted && !peers[i].isClosing)
                        {
                            // Skip FullNode and OM nodes
                            if (!peers[i].isFullNode() && !peers[i].isOMNode)
                            {
                                suitablePeerIndices[numberOfSuitablePeers++] = i;
                            }
                        }
                    }

                    // disconnect 25% of current connections that are not **active fullnode**
                    for (unsigned short i = 0; i < numberOfSuitablePeers / 4; i++)
                    {
                        closePeer(&peers[suitablePeerIndices[random(numberOfSuitablePeers)]]);
                    }
                    logToConsole(L"Refreshed connection...");
                }

                if (curTimeTick - tickRequestingTick >= TICK_REQUESTING_PERIOD * frequency / 1000
                    && ts.tickInCurrentEpochStorage(system.tick + 1)
                    && !epochTransitionState)
                {
                    // Request ticks
                    tickRequestingTick = curTimeTick;
#if TICK_STORAGE_AUTOSAVE_MODE
                    const bool isNewTick = system.tick >= ts.getPreloadTick();
                    const bool isNewTickPlus1 = system.tick + 1 >= ts.getPreloadTick();
                    const bool isNewTickPlus2 = system.tick + 2 >= ts.getPreloadTick();
#else
                    const bool isNewTick = true;
                    const bool isNewTickPlus1 = true;
                    const bool isNewTickPlus2 = true;
#endif
                    if (tickRequestingIndicator == gTickTotalNumberOfComputors
                        && isNewTick)
                    {
                        requestedQuorumTick.header.randomizeDejavu();
                        requestedQuorumTick.requestQuorumTick.quorumTick.tick = system.tick;
                        setMem(&requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags, sizeof(requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags), 0);
                        const Tick* tsCompTicks = ts.ticks.getByTickInCurrentEpoch(system.tick);
                        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
                        {
                            if (tsCompTicks[i].epoch == system.epoch)
                            {
                                requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags[i >> 3] |= (1 << (i & 7));
                            }
                        }
                        pushToAny(&requestedQuorumTick.header);
                        pushToAnyFullNode(&requestedQuorumTick.header);
                    }
                    tickRequestingIndicator = gTickTotalNumberOfComputors;
                    if (futureTickRequestingIndicator == gFutureTickTotalNumberOfComputors
                        && isNewTickPlus1)
                    {
                        requestedQuorumTick.header.randomizeDejavu();
                        requestedQuorumTick.requestQuorumTick.quorumTick.tick = system.tick + 1;
                        setMem(&requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags, sizeof(requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags), 0);
                        const Tick* tsCompTicks = ts.ticks.getByTickInCurrentEpoch(system.tick + 1);
                        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; i++)
                        {
                            if (tsCompTicks[i].epoch == system.epoch)
                            {
                                requestedQuorumTick.requestQuorumTick.quorumTick.voteFlags[i >> 3] |= (1 << (i & 7));
                            }
                        }
                        pushToAny(&requestedQuorumTick.header);
                        pushToAnyFullNode(&requestedQuorumTick.header);
                    }
                    futureTickRequestingIndicator = gFutureTickTotalNumberOfComputors;

                    if ((ts.tickData[system.tick + 1 - system.initialTick].epoch != system.epoch
                        || targetNextTickDataDigestIsKnown)
                        && isNewTickPlus1)
                    {
                        // Request tick data of next tick when it is not stored yet or should be updated,
                        // for example because next tick data digest of the quorum differs from the one of this node.
                        // targetNextTickDataDigestIsKnown == true signals that we need to fetch TickData
                        // targetNextTickDataDigestIsKnown == false means there is no consensus on next tick data yet
                        requestedTickData.header.randomizeDejavu();
                        requestedTickData.requestTickData.requestedTickData.tick = system.tick + 1;
                        pushToAny(&requestedTickData.header);
                        pushToAnyFullNode(&requestedTickData.header);
                    }
                    if (ts.tickData[system.tick + 2 - system.initialTick].epoch != system.epoch && isNewTickPlus2)
                    {
                        requestedTickData.header.randomizeDejavu();
                        requestedTickData.requestTickData.requestedTickData.tick = system.tick + 2;
                        pushToAny(&requestedTickData.header);
                        pushToAnyFullNode(&requestedTickData.header);
                    }

                    {
                        // Hold the lock for the entire block: pushToAny/pushToAnyFullNode copyMem the
                        // struct contents (including transactionFlags) into peer TX buffers, so the
                        // tickProcessor thread must not be mutating it during the copy.
                        LockGuard guard(requestedTickTransactionsLock);
                        if (requestedTickTransactions.requestedTickTransactions.tick)
                        {
                            requestedTickTransactions.header.randomizeDejavu();
                            pushToAny(&requestedTickTransactions.header);
                            pushToAnyFullNode(&requestedTickTransactions.header);

                            requestedTickTransactions.requestedTickTransactions.tick = 0;
                        }
                    }
                }

                // Add messages from response queue to sending buffer
                const unsigned short responseQueueElementHead = ::responseQueueElementHead;
                if (responseQueueElementTail != responseQueueElementHead)
                {
                    while (responseQueueElementTail != responseQueueElementHead)
                    {
                        RequestResponseHeader* responseHeader = (RequestResponseHeader*)&responseQueueBuffer[responseQueueElements[responseQueueElementTail].offset];
                        if (responseQueueElements[responseQueueElementTail].peer == 0)
                        {
                            pushToSeveral(responseHeader);
                        }
                        else if (responseQueueElements[responseQueueElementTail].peer == (Peer*)1)
                        {
                            pushToOracleMachineNodes(responseHeader);
                        }
                        else if (responseQueueElements[responseQueueElementTail].peer == (Peer*)2)
                        {
                            pushToOcMachineNodes(responseHeader);
                        }
                        else
                        {
                            push(responseQueueElements[responseQueueElementTail].peer, responseHeader);
                        }
                        responseQueueBufferTail += responseHeader->size();
                        if (responseQueueBufferTail > RESPONSE_QUEUE_BUFFER_SIZE - BUFFER_SIZE)
                        {
                            responseQueueBufferTail = 0;
                        }
                        // TODO: Place a fence
                        responseQueueElementTail++;
                    }
                }

                if (systemMustBeSaved)
                {
                    systemDataSavingTick = curTimeTick; // set last save tick to avoid overwrite in main loop
                    saveSystem();
                    systemMustBeSaved = false;
                }
                if (spectrumMustBeSaved)
                {
                    saveSpectrum();
                    spectrumMustBeSaved = false;
                }
                if (universeMustBeSaved)
                {
                    saveUniverse();
                    universeMustBeSaved = false;
                }
                if (computerMustBeSaved)
                {
                    saveContractStateFiles();
                    saveContractExecFeeFiles();
                    computerMustBeSaved = false;
                }
                if (btcPriceSeriesMustBeSaved)
                {
                    saveBtcPriceSeries(BTC_PRICE_KIND_SWITCH, system.epoch, system.initialTick);
                    btcPriceSeriesMustBeSaved = false;
                }

                if (forceRefreshPeerList)
                {
                    forceRefreshPeerList = false;
                    closeAllPeers();
                }

                processKeyPresses();

#if TICK_STORAGE_AUTOSAVE_MODE
#if TICK_STORAGE_AUTOSAVE_MODE == 1
                bool nextAutoSaveTickUpdated = false;
                if (isMainMode())
                {
                    // MAIN mode: update auto-save schedule (only run save when switched to AUX mode)
                    while (system.tick >= nextPersistingNodeStateTick)
                    {
                        nextPersistingNodeStateTick += TICK_STORAGE_AUTOSAVE_TICK_PERIOD;
                        nextAutoSaveTickUpdated = true;
                    }
                }
                else
                {
                    // AUX mode
                    if (system.tick > ts.getPreloadTick()) // check the last saved tick
                    {
                        // Start auto save if nextAutoSaveTick == system.tick (or if the main loop has missed nextAutoSaveTick)
                        if (system.tick >= nextPersistingNodeStateTick)
                        {
                            ATOMIC_STORE32(requestPersistingNodeState, 1);
                            while (system.tick >= nextPersistingNodeStateTick)
                            {
                                nextPersistingNodeStateTick += TICK_STORAGE_AUTOSAVE_TICK_PERIOD;
                            }
                            nextAutoSaveTickUpdated = true;
                        }
                    }
                }
#endif
                if (requestPersistingNodeState == 1 && persistingNodeStateTickProcWaiting == 1)
                {
                    // Saving node state takes a lot of time -> Close peer connections before to signal that
                    // the peers should connect to another node.
                    closeAllPeers(true);

                    logToConsole(L"Saving node state...");
                    saveAllNodeStates();
#ifdef ENABLE_PROFILING
                    gProfilingDataCollector.writeToFile();
#endif
                    ATOMIC_STORE32(requestPersistingNodeState, 0);
                    logToConsole(L"Complete saving all node states");
                }
#if TICK_STORAGE_AUTOSAVE_MODE == 1
                if (nextAutoSaveTickUpdated)
                {
                    setText(message, L"Auto-save in AUX mode scheduled for tick ");
                    appendNumber(message, nextPersistingNodeStateTick, FALSE);
                    logToConsole(message);
                }
#endif
#endif

                if (curTimeTick - loggingTick >= frequency)
                {
                    loggingTick = curTimeTick;

                    logInfo();

                    if (mainLoopDenominator)
                    {
                        setText(message, L"Main loop duration = ");
                        appendNumber(message, (mainLoopNumerator / mainLoopDenominator) * 1000000 / frequency, TRUE);
                        appendText(message, L" mcs.");
                        logToConsole(message);
                    }
                    mainLoopNumerator = 0;
                    mainLoopDenominator = 0;

                    if (tickerLoopDenominator)
                    {
                        setText(message, L"Ticker loop duration = ");
                        appendNumber(message, (tickerLoopNumerator / tickerLoopDenominator) * 1000000 / frequency, TRUE);
                        appendText(message, L" microseconds. Latest created tick = ");
                        appendNumber(message, system.latestCreatedTick, TRUE);
                        appendText(message, L".");
                        logToConsole(message);
                    }
                    tickerLoopNumerator = 0;
                    tickerLoopDenominator = 0;

                    // output if misalignment happened
                    if (gTickTotalNumberOfComputors - gTickNumberOfComputors >= QUORUM && numberOfKnownNextTickTransactions == numberOfNextTickTransactions)
                    {
                        if (misalignedState == 0)
                        {
                            // misaligned state detected the first time
                            misalignedState = 1;
                        }
                        else if (misalignedState == 1)
                        {
                            // state persisting for at least a second -> also log to debug.log
                            misalignedState = 2;
                        }
                        logToConsole(L"MISALIGNED STATE DETECTED");
                        if (misalignedState == 2)
                        {
                            // print health status and stop repeated logging to debug.log
                            logHealthStatus();
                            misalignedState = 3;
                        }
                    }
                    else
                    {
                        misalignedState = 0;
                    }

#if PAUSE_BEFORE_CLEAR_MEMORY
                    if (epochTransitionCleanMemoryFlag == 0)
                    {
                        logToConsole(L"Please press F10 to clear all memory on RAM and continue epoch transition procedure!");
                    }
#endif

#if !defined(NDEBUG)
                    if (system.tick % 1000 == 0)
                    {
                        logHealthStatus();
                    }
#endif
                }
                else
                {
                    mainLoopNumerator += __rdtsc() - curTimeTick;
                    mainLoopDenominator++;
                }

#if !defined(NDEBUG)
                printDebugMessages();
#endif
                // Flush the file system. Only flush one item at a time to avoid the main loop stay too long
                // Even if the time is not satisfied, when still flush at least some items to make sure the save/load not stuck forever
                // TODO: profile the read/write speed of the file system at the begining and adjust the number of items to flush
                int remainedItem = 1;
                do
                {
                    remainedItem = flushAsyncFileIOBuffer(1);
                }
                while (remainedItem > 0 && ((__rdtsc() - curTimeTick) * 1000000 / frequency < TARGET_MAINTHREAD_LOOP_DURATION));
            }

            saveSystem();
            score->saveScoreCache(system.epoch);
            gAntColony.saveReplayCache(system.epoch, NULL);
#ifdef ENABLE_PROFILING
            gProfilingDataCollector.writeToFile();
#endif

            setText(message, L"Qubic ");
            appendQubicVersion(message);
            appendText(message, L" is shut down.");
            logToConsole(message);
        }
    }
    else
    {
        logToConsole(L"Initialization fails!");
    }

    deinitialize();

    bs->Stall(1000000);
    if (!shutDownNode)
    {
        st->ConIn->Reset(st->ConIn, FALSE);
        unsigned long long eventIndex;
        bs->WaitForEvent(1, &st->ConIn->WaitForKey, &eventIndex);
    }

    return EFI_SUCCESS;
}


