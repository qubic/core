#pragma once

#include "platform/global_var.h"

////////// Public Settings \\\\\\\\\\

//////////////////////////////////////////////////////////////////////////
// Config options for operators

// no need to define AVX512 here anymore, just change the project settings to use the AVX512 version
// random seed is now obtained from spectrumDigests
#define TESTNET
#define MAX_NUMBER_OF_PROCESSORS 32
#define NUMBER_OF_SOLUTION_PROCESSORS 2 // do not increase this, because there may be issues due to too fast ticking
// Maximum number of NUMBER_OF_PREPROCESS_SOLUTION_PROCESSORS can be used for pre-process the mining solution.
// Must not exceed half of NUMBER_OF_SOLUTION_PROCESSORS. Set 0 to disable.
#define NUMBER_OF_PREPROCESS_SOLUTION_PROCESSORS 1

// Number of buffers available for executing contract functions in parallel; having more means reserving a bit more RAM (+1 = +32 MB)
// and less waiting in request processors if there are more parallel contract function requests. The maximum value that may make sense
// is MAX_NUMBER_OF_PROCESSORS - 1.
#define NUMBER_OF_CONTRACT_EXECUTION_BUFFERS 10

#define USE_SCORE_CACHE 1
#define SCORE_CACHE_SIZE 2000000 // the larger the better
#define SCORE_CACHE_COLLISION_RETRIES 20 // number of retries to find entry in cache in case of hash collision

// Persist the ant-colony replay cache (mirror of USE_SCORE_CACHE for the standalone score cache).
#define ANT_USE_SCORE_CACHE 1

// Number of ticks from prior epoch that are kept after seamless epoch transition. These can be requested after transition.
#define TICKS_TO_KEEP_FROM_PRIOR_EPOCH 100

// The tick duration used for timing and scheduling logic.
#define TARGET_TICK_DURATION 7000

// The tick duration used to calculate the size of memory buffers.
// This determines the memory footprint of the application.
#define TICK_DURATION_FOR_ALLOCATION_MS 7000
#define TRANSACTION_SPARSENESS 4

// Number of ticks that are stored in the pending txs pool. This also defines how many ticks in advance a tx can be registered.
#define PENDING_TXS_POOL_NUM_TICKS (1000 * 60 * 10ULL / TICK_DURATION_FOR_ALLOCATION_MS) // 10 minutes

// Below are 2 variables that are used for auto-F5 feature:
#define AUTO_FORCE_NEXT_TICK_THRESHOLD 20ULL // Multiplier of TARGET_TICK_DURATION for the system to detect "F5 case" | set to 0 to disable
                                            // to prevent bad actor causing misalignment.
                                            // depends on actual tick time of the network, operators should set this number randomly in this range [12, 26]
                                            // eg: If AUTO_FORCE_NEXT_TICK_THRESHOLD is 8 and TARGET_TICK_DURATION is 2, then the system will start "auto F5 procedure" after 16 seconds after receveing 451+ votes

#define PROBABILITY_TO_FORCE_EMPTY_TICK 800 // after (AUTO_FORCE_NEXT_TICK_THRESHOLD x TARGET_TICK_DURATION) seconds, the node will start casting F5 randomly every second with this probability
                                            // to prevent bad actor causing misalignment, operators should set this number in this range [700, 900] (aka [7%, 9%])

#define NEXT_TICK_TIMEOUT_THRESHOLD 5ULL // Multiplier of TARGET_TICK_DURATION for the system to discard next tick in tickData.
                                         // This will lead to zero `expectedNextTickTransactionDigest` in consensus

#define PEER_REFRESHING_PERIOD 120000ULL
#if AUTO_FORCE_NEXT_TICK_THRESHOLD != 0
static_assert(NEXT_TICK_TIMEOUT_THRESHOLD < AUTO_FORCE_NEXT_TICK_THRESHOLD, "Timeout threshold must be smaller than auto F5 threshold");
static_assert(AUTO_FORCE_NEXT_TICK_THRESHOLD* TARGET_TICK_DURATION >= PEER_REFRESHING_PERIOD, "AutoF5 threshold must be greater than PEER_REFRESHING_PERIOD");
#endif
// Set START_NETWORK_FROM_SCRATCH to 0 if you start the node for syncing with the already ticking network.
// If this flag is 1, it indicates that the whole network (all 676 IDs) will start from scratch and agree that the very first tick time will be set at (2022-04-13 Wed 12:00:00.000UTC).
// If this flag is 0, the node will try to fetch data of the initial tick of the epoch from other nodes, because the tick's timestamp may differ from (2022-04-13 Wed 12:00:00.000UTC).
// If you restart your node after seamless epoch transition, make sure EPOCH and TICK are set correctly for the currently running epoch.
#define START_NETWORK_FROM_SCRATCH 1

// Addons: If you don't know it, leave it 0.
#define ADDON_TX_STATUS_REQUEST 1


//////////////////////////////////////////////////////////////////////////
// Config options that should NOT be changed by operators

#define VERSION_A 1
#define VERSION_B 318
#define VERSION_C 1

// Epoch and initial tick for node startup
#define EPOCH 245
#define TICK 94400000
#define TICK_IS_FIRST_TICK_OF_EPOCH 1 // Set to 0 if the network is restarted during the EPOCH with a new initial TICK

#define ARBITRATOR "MEFKYFCDXDUILCAJKOIKWQAPENJDUHSSYPBRWFOTLALILAYWQFDSITJELLHG"
#define DISPATCHER "DISPAPLNOYSWXCJMZEMFUNCCMMJANGQPYJDSEXZTTBFSUEPYPEKCICADBUCJ"
#define FROZEN_ESCROW "XMGUNWJYLLUUZANFEWJNNIDMXNSDMPOVFAHWOERKDDAWDREZLANHTFJBKMPB" // Receives qus/shares of frozen addresses.

static unsigned short SYSTEM_FILE_NAME[] = L"system";
static unsigned short SYSTEM_END_OF_EPOCH_FILE_NAME[] = L"system.eoe";
static unsigned short SPECTRUM_FILE_NAME[] = L"spectrum.???";
static unsigned short UNIVERSE_FILE_NAME[] = L"universe.???";
static unsigned short SCORE_CACHE_FILE_NAME[] = L"score.???";
static unsigned short CONTRACT_FILE_NAME[] = L"contract????.???";
static unsigned short CONTRACT_EXEC_FEES_ACC_FILE_NAME[] = L"contract_exec_fees_acc.???";
static unsigned short CONTRACT_EXEC_FEES_REC_FILE_NAME[] = L"contract_exec_fees_rec.???";
static unsigned short REVENUE_DATA_END_OF_EPOCH_FILE_NAME[] = L"revenue_data.eoe";
static unsigned short REVENUE_DATA_SNAPSHOT_FILE_NAME[] = L"revenue_data.???";
static unsigned short MULTIDIM_REVENUE_SNAPSHOT_FILE_NAME[] = L"revenue_data_multi.???";
static unsigned short MULTIDIM_REVENUE_END_OF_EPOCH_FILE_NAME[] = L"revenue_data_multi.eoe";
// Ant colony files. The header file carries the meta, the anchor ring and the export set together
static unsigned short ANT_SNAPSHOT_HEADER_FILENAME[] = L"snapshotAntColonyHeader.???";
static unsigned short ANT_SNAPSHOT_RECORDS_FILENAME[] = L"snapshotAntColonyRecords.???";
static unsigned short ANT_SNAPSHOT_POOL_FILENAME[] = L"snapshotAntColonyPool.???";
static unsigned short ANT_COLONY_REPLAY_CACHE_FILENAME[] = L"antColonyReplayCache.???";
static unsigned short ANT_COLONY_SOLUTIONS_EOE_FILENAME[] = L"antColonySolutions.eoe";
static unsigned short ANT_SOL_FLAG_FILE_NAME[] = L"snapshotAntSolutionFlag";

// Neuraxon (even-nonce slot) - reserved for a future algorithm, not yet implemented.
static constexpr unsigned long long NEURAXON_NUMBER_OF_INPUT_NEURONS = 1;
static constexpr unsigned long long NEURAXON_NUMBER_OF_OUTPUT_NEURONS = 1;
static constexpr unsigned long long NEURAXON_NUMBER_OF_TICKS = 1;
static constexpr unsigned long long NEURAXON_NUMBER_OF_NEIGHBORS = 1;
static constexpr unsigned long long NEURAXON_POPULATION_THRESHOLD = 4;
static constexpr unsigned long long NEURAXON_NUMBER_OF_MUTATIONS = 1;
static constexpr unsigned int NEURAXON_SOLUTION_THRESHOLD_DEFAULT = 1;

// bpp9000 (odd-nonce slot) - the active mining algorithm
// Its task data is the BTC price series below. The topology hash is reported to miners and written into
// the export of an epoch's best networks.
static constexpr unsigned char BPP9000_TOPOLOGY_HASH[32] =
    { 0x1d, 0xcc, 0x19, 0x94, 0x1b, 0xb5, 0x25, 0xe8, 0xa8, 0x1f, 0xbd, 0xac, 0x61, 0x2d, 0x3d, 0xa9,
      0x2a, 0xba, 0x06, 0xe8, 0x75, 0x3a, 0xfb, 0x29, 0x74, 0xbc, 0xbe, 0xa6, 0xa6, 0x86, 0xd5, 0xda };
static constexpr unsigned long long BPP9000_NUMBER_OF_INPUT_NEURONS = 18;
static constexpr unsigned long long BPP9000_NUMBER_OF_OUTPUT_NEURONS = 1;
static constexpr unsigned long long BPP9000_POPULATION_THRESHOLD = 128;
static constexpr unsigned long long BPP9000_NUMBER_OF_NEIGHBORS = 2;
static constexpr unsigned long long BPP9000_NUMBER_OF_MUTATIONS = 1000;
static constexpr unsigned long long BPP9000_MAX_NUMBER_OF_TICKS = 100000;
static constexpr unsigned long long BPP9000_SEQUENCE_LENGTH = 24 * 365 + 24 * 7;
static constexpr unsigned long long BPP9000_WINDOW_WIDTH = 24 * 365;
// How far the frame may slide: production predicts one week ahead.
static constexpr unsigned long long BPP9000_SHIFT_CAP = 24 * 7;
#ifdef NO_UEFI
// Test builds use the mainnet gate and threshold: the regression goldens are generated against them.
static constexpr unsigned int BPP9000_ADVANCE_THRESHOLD = 3504;
static constexpr unsigned int BPP9000_SOLUTION_THRESHOLD_DEFAULT = 4350;
#else
static constexpr unsigned int BPP9000_ADVANCE_THRESHOLD = 4400;
static constexpr unsigned int BPP9000_SOLUTION_THRESHOLD_DEFAULT = 5400;
#endif

// Prediction phase. Only a computor's solution with at most this many errors in its frame answers; the first one qualifies the identity.
// 8760 is the whole frame: every accepted solution of a computor answers.
static constexpr unsigned int BPP9000_PREDICTION_THRESHOLD = 8760;
// The same for a candidate's solution.
#ifdef NO_UEFI
// Unit tests: mainnet value.
static constexpr unsigned int BPP9000_PREDICTION_CANDIDATE_THRESHOLD = 4100;
#else
// Testnet: below the result of most first walks, reached after a few dozen walks.
static constexpr unsigned int BPP9000_PREDICTION_CANDIDATE_THRESHOLD = 4200;
#endif
// The epoch switches to the prediction ranking when this many computors have qualified ...
static constexpr unsigned int BPP9000_PREDICTION_SWITCH_COMPUTORS = 1;
// ... unless fewer than this many hours of the epoch are left.
static constexpr unsigned int BPP9000_PREDICTION_SWITCH_CLOSE_HOURS = 24;
// A solution answers an hour if it is executed more than this long before the hour.
#ifdef NO_UEFI
// Unit tests: mainnet value.
static constexpr unsigned int BPP9000_PREDICTION_DEADLINE_SEC = 60 * 60;
#else
// Testnet: the whole 120 s step.
static constexpr unsigned int BPP9000_PREDICTION_DEADLINE_SEC = 120;
#endif
// An identity is ranked by its prediction accuracy once it answered this many hours correctly.
#ifdef NO_UEFI
// Unit tests: mainnet value.
static constexpr unsigned int BPP9000_PREDICTION_MIN_CORRECT = 50;
#else
// Testnet: an epoch has few steps.
static constexpr unsigned int BPP9000_PREDICTION_MIN_CORRECT = 3;
#endif

// BTC price feed: the hourly Binance BTC/USDT price, captured through the Price oracle.
static unsigned short BTC_PRICE_SERIES_FILE_NAME[] = L"btcPriceSeries.???";
static unsigned short BTC_PRICE_SERIES_SNAPSHOT_FILE_NAME[] = L"snapshotBtcPriceSeries.???";
static unsigned short BTC_PRICE_BOOTSTRAP_FILE_NAME[] = L"btc_price_bootstrap.bin";
// K12 of the bootstrap file.
static constexpr unsigned char BTC_PRICE_BOOTSTRAP_HASH[32] =
    { 0x8a, 0x3b, 0x2a, 0xe1, 0x84, 0xd7, 0xeb, 0x0e, 0xf7, 0xe0, 0x1a, 0x45, 0x5a, 0xda, 0x5c, 0x7d,
      0x9c, 0x1c, 0xb3, 0xdb, 0x58, 0xc6, 0xf6, 0xb3, 0xf1, 0xdb, 0x03, 0x27, 0x1b, 0x0a, 0x7d, 0x50 };
// Lowest hour a free feed query may ask for.
static constexpr unsigned int BTC_FEED_MIN_HOUR = 31388;
// The leader of every BTC_FEED_SLOT_PERIOD-th tick may send one free feed query.
static constexpr unsigned int BTC_FEED_SLOT_PERIOD = 5;
// Feed timing: step of the series, wait before an hour is queried, pause after a failed attempt, and the
// time of failed attempts after which the previous price is reused.
#ifdef NO_UEFI
// Unit tests: mainnet values.
static constexpr unsigned int BTC_FEED_PERIOD_SEC = 3600;
static constexpr unsigned int BTC_FEED_QUERY_DELAY_SEC = 300;
static constexpr unsigned int BTC_FEED_RETRY_BACKOFF_SEC = 300;
static constexpr unsigned int BTC_FEED_GIVE_UP_SEC = 24 * 60 * 60;
#else
// Testnet: 2 minute steps, so a short epoch still gets new ones.
static constexpr unsigned int BTC_FEED_PERIOD_SEC = 120;
static constexpr unsigned int BTC_FEED_QUERY_DELAY_SEC = 60;
static constexpr unsigned int BTC_FEED_RETRY_BACKOFF_SEC = 60;
static constexpr unsigned int BTC_FEED_GIVE_UP_SEC = 10 * 60;
#endif
static constexpr unsigned int BTC_FEED_QUERY_TIMEOUT_MS = 120000;

// Ant colony: a solution must be published within this many ticks of the anchor its walk seeded from.
static constexpr unsigned int ANT_PUBLISH_WINDOW_TICKS = 1600;

// Per-parent child cap: a parent accepts at most this many children - a miner's parallel branches
// off one node. 0 means unbound (no cap). A child's score must still strictly beat its parent's.
// A child over the cap is rejected without a refund, so miners should stop submitting to a full parent.
static constexpr unsigned int ANT_MAX_CHILDREN_PER_PARENT = 0;

// Ant colony: tree nodes recorded per epoch; one per accepted solution.
// Testnet: 524288 solutions per epoch.
static constexpr unsigned int ANT_MAX_NODES_PER_EPOCH = 1u << 19;

// The epoch starts with the smaller store and grows it in this tick. The limit decides which nodes can be
// parents, so every node must switch in the same tick.
// Testnet: a store that the miners fill well before the switch.
static constexpr unsigned int ANT_STORE_EXTENSION_TICK = TICK + 4000;
static constexpr unsigned int ANT_MAX_NODES_BEFORE_EXTENSION = 100;

// Ant colony: replay-cache entries, scores this node already computed so a restart does not
// recompute them. Node-local, not consensus; a miss only costs time.
// Testnet: 32768 solutions, 303.8 MiB.
static constexpr unsigned int ANT_REPLAY_CACHE_SIZE = 1u << 15;
static_assert((ANT_REPLAY_CACHE_SIZE & (ANT_REPLAY_CACHE_SIZE - 1)) == 0,
    "ANT_REPLAY_CACHE_SIZE must be a power of two, the slot index masks with it");

// Multipler of score
static constexpr unsigned int NEURAXON_SOLUTION_MULTIPLER = 1;
static constexpr unsigned int BPP9000_SOLUTION_MULTIPLER = 1;

static constexpr long long NEURON_VALUE_LIMIT = 1LL;

#define SOLUTION_SECURITY_DEPOSIT 1000000

// Signing difficulty
#define TARGET_TICK_VOTE_SIGNATURE 0x0000134BU // ~869,430 signing operations per ID

// include commonly needed definitions
#include "network_messages/common_def.h"

#define TESTNET_EPOCH_DURATION 6000

#define MAX_NUMBER_OF_TICKS_PER_EPOCH (((TESTNET_EPOCH_DURATION + NUMBER_OF_COMPUTORS - 1) / NUMBER_OF_COMPUTORS) * NUMBER_OF_COMPUTORS) // this has to be % NUMBER_OF_COMPUTORS == 0 for snapshot saving/loading to work properly
#define FIRST_TICK_TRANSACTION_OFFSET sizeof(unsigned long long)
#define MAX_TRANSACTION_SIZE (MAX_INPUT_SIZE + sizeof(Transaction) + SIGNATURE_SIZE)

// Total length of the DOGE share-counter broadcast cycle, in ticks.
// Every DOGE_BROADCAST_CYCLE ticks the packed 10-bit share counts are broadcast and the counter is reset.
#define DOGE_BROADCAST_CYCLE (2 * NUMBER_OF_COMPUTORS + 1)

#define STACK_SIZE 4194304
#define TRACK_MAX_STACK_BUFFER_SIZE

// Multipliers to convert from raw contract execution time to contract execution fee.
// Use values like (numerator 1, denominator 10) for division by 10.
GLOBAL_VAR_DECL unsigned long long executionTimeMultiplierNumerator GLOBAL_VAR_INIT(1ULL);
GLOBAL_VAR_DECL unsigned long long executionTimeMultiplierDenominator GLOBAL_VAR_INIT(1ULL);

