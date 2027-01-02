#pragma once
#include "platform/m256.h"
#include "platform/concurrency.h"
#include "platform/time.h"
#include "platform/memory_util.h"
#include "platform/debugging.h"

#include "network_messages/header.h"
#include "network_messages/logging.h"

#include "private_settings.h"
#include "public_settings.h"
#include "system.h"
#include "kangaroo_twelve.h"

#include "platform/virtual_memory.h"
struct Peer;

#define LOG_CONTRACTS (LOG_CONTRACT_ERROR_MESSAGES | LOG_CONTRACT_WARNING_MESSAGES | LOG_CONTRACT_INFO_MESSAGES | LOG_CONTRACT_DEBUG_MESSAGES)

#if LOG_SPECTRUM | LOG_UNIVERSE | LOG_CONTRACTS | LOG_CUSTOM_MESSAGES | LOG_ORACLES | LOG_OC
#define ENABLED_LOGGING 1
#else
#define ENABLED_LOGGING 0
#endif


#ifndef LOG_STATE_DIGEST
#if LOG_SPECTRUM && LOG_UNIVERSE
#define LOG_STATE_DIGEST 1
#else
#define LOG_STATE_DIGEST 0
#endif
#endif

#include "kangaroo_twelve.h"
#ifndef NO_UEFI
#include "common_buffers.h"
#endif

// Logger defines
#define LOG_HEADER_SIZE 26 // 2 bytes epoch + 4 bytes tick + 4 bytes log size/types + 8 bytes log id + 8 bytes log digest

#define QU_TRANSFER 0
#define ASSET_ISSUANCE 1
#define ASSET_OWNERSHIP_CHANGE 2
#define ASSET_POSSESSION_CHANGE 3
#define CONTRACT_ERROR_MESSAGE 4
#define CONTRACT_WARNING_MESSAGE 5
#define CONTRACT_INFORMATION_MESSAGE 6
#define CONTRACT_DEBUG_MESSAGE 7
#define BURNING 8
#define DUST_BURNING 9
#define SPECTRUM_STATS 10
#define ASSET_OWNERSHIP_MANAGING_CONTRACT_CHANGE 11
#define ASSET_POSSESSION_MANAGING_CONTRACT_CHANGE 12
#define CONTRACT_RESERVE_DEDUCTION 13
#define ORACLE_QUERY_STATUS_CHANGE 14
#define ORACLE_SUBSCRIBER_MESSAGE 15
#define OC_INVOCATION_STATUS_CHANGE 16
#define CUSTOM_MESSAGE 255

#define CUSTOM_MESSAGE_OP_START_DISTRIBUTE_DIVIDENDS 6217575821008262227ULL // STA_DDIV
#define CUSTOM_MESSAGE_OP_END_DISTRIBUTE_DIVIDENDS 6217575821008457285ULL //END_DDIV
#define CUSTOM_MESSAGE_OP_START_EPOCH 4850183582582395987ULL // STA_EPOC
#define CUSTOM_MESSAGE_OP_END_EPOCH 4850183582582591045ULL //END_EPOC
#define CUSTOM_MESSAGE_ANT_SOLUTION 6146374810954124865ULL // ANT_SOLU
#define CUSTOM_MESSAGE_PREDICTION_SWITCH 5284784356374958672ULL // PRED_SWI
#define CUSTOM_MESSAGE_PREDICTION_ANSWER 6002807230754542160ULL // PRED_ANS
#define CUSTOM_MESSAGE_PREDICTION_RESULT 6000292647661818448ULL // PRED_RES
#define CUSTOM_MESSAGE_PREDICTION_EVICTION 5284487488235459152ULL // PRED_EVI
/*
* STRUCTS FOR LOGGING
*/
struct QuTransfer
{
    m256i sourcePublicKey;
    m256i destinationPublicKey;
    long long amount;
    char _terminator; // Only data before "_terminator" are logged
};

struct AssetIssuance
{
    m256i issuerPublicKey;
    long long numberOfShares;
    long long managingContractIndex;
    char name[7];
    char numberOfDecimalPlaces;
    char unitOfMeasurement[7];

    char _terminator; // Only data before "_terminator" are logged
};

struct AssetOwnershipChange
{
    m256i sourcePublicKey;
    m256i destinationPublicKey;
    m256i issuerPublicKey;
    long long numberOfShares;
    long long managingContractIndex;
    char name[7];
    char numberOfDecimalPlaces;
    char unitOfMeasurement[7];

    char _terminator; // Only data before "_terminator" are logged
};

struct AssetPossessionChange
{
    m256i sourcePublicKey;
    m256i destinationPublicKey;
    m256i issuerPublicKey;
    long long numberOfShares;
    long long managingContractIndex;
    char name[7];
    char numberOfDecimalPlaces;
    char unitOfMeasurement[7];

    char _terminator; // Only data before "_terminator" are logged
};

struct AssetOwnershipManagingContractChange
{
    m256i ownershipPublicKey;
    m256i issuerPublicKey;
    unsigned int sourceContractIndex;
    unsigned int destinationContractIndex;
    long long numberOfShares;
    char assetName[7];

    char _terminator; // Only data before "_terminator" are logged
};

struct AssetPossessionManagingContractChange
{
    m256i possessionPublicKey;
    m256i ownershipPublicKey;
    m256i issuerPublicKey;
    unsigned int sourceContractIndex;
    unsigned int destinationContractIndex;
    long long numberOfShares;
    char assetName[7];

    char _terminator; // Only data before "_terminator" are logged
};

struct DummyContractErrorMessage
{
    unsigned int _contractIndex; // Auto-assigned, any previous value will be overwritten
    unsigned int _type; // Assign a random unique (per contract) number to distinguish messages of different types

    // Other data go here

    char _terminator; // Only data before "_terminator" are logged
};

struct DummyContractWarningMessage
{
    unsigned int _contractIndex; // Auto-assigned, any previous value will be overwritten
    unsigned int _type; // Assign a random unique (per contract) number to distinguish messages of different types

    // Other data go here

    char _terminator; // Only data before "_terminator" are logged
};

struct DummyContractInfoMessage
{
    unsigned int _contractIndex; // Auto-assigned, any previous value will be overwritten
    unsigned int _type; // Assign a random unique (per contract) number to distinguish messages of different types

    // Other data go here

    char _terminator; // Only data before "_terminator" are logged
};

struct DummyContractDebugMessage
{
    unsigned int _contractIndex; // Auto-assigned, any previous value will be overwritten
    unsigned int _type; // Assign a random unique (per contract) number to distinguish messages of different types

    // Other data go here

    char _terminator; // Only data before "_terminator" are logged
};

struct DummyCustomMessage
{
    unsigned long long _type; // Assign a random unique number to distinguish messages of different types

    // Other data go here

    char _terminator; // Only data before "_terminator" are logged
};

// On-chain outcome of one ant-colony solution transaction (accepted or rejected),
// identified by its dedup key (sourcePublicKey, parentRef, nonce).
struct AntSolutionLogMessage
{
    unsigned long long _type; // CUSTOM_MESSAGE_ANT_SOLUTION
    m256i sourcePublicKey;
    m256i nonce;
    unsigned int parentTick;
    unsigned int parentSolutionIndexInTick;
    unsigned int anchorTick;
    unsigned int score;
    // ValidityResult of the commit
    unsigned int result;

    char _terminator; // Only data before "_terminator" are logged
};

// The epoch switched to the prediction ranking; hours from firstHour on are counted.
struct PredictionSwitchLogMessage
{
    unsigned long long _type; // CUSTOM_MESSAGE_PREDICTION_SWITCH
    unsigned int computorsQualified;
    unsigned int firstHour;

    char _terminator; // Only data before "_terminator" are logged
};

// The answer of one ranked identity for an hour, logged once the hour's deadline has passed.
struct PredictionAnswerLogMessage
{
    unsigned long long _type; // CUSTOM_MESSAGE_PREDICTION_ANSWER
    m256i publicKey;
    unsigned int hour;
    // The solution whose network gave the answer.
    unsigned int solutionTick;
    unsigned int solutionIndexInTick;
    // 0 = down, 1 = up, 2 = none
    unsigned int answer;

    char _terminator; // Only data before "_terminator" are logged
};

// The outcome of an hour, logged when its price is stored.
struct PredictionResultLogMessage
{
    unsigned long long _type; // CUSTOM_MESSAGE_PREDICTION_RESULT
    unsigned int hour;
    // 0 = down, 1 = up, 2 = no price: the hour is counted for nobody
    unsigned int target;

    char _terminator; // Only data before "_terminator" are logged
};

// A new candidate took the entry of the last candidate of the full prediction queue, the evicted stake is lost.
struct PredictionEvictionLogMessage
{
    unsigned long long _type; // CUSTOM_MESSAGE_PREDICTION_EVICTION
    m256i evictedPublicKey;
    m256i newPublicKey;
    long long evictedStake;
    long long newStake;

    char _terminator; // Only data before "_terminator" are logged
};

struct Burning
{
    m256i sourcePublicKey;
    long long amount;
    unsigned int contractIndexBurnedFor;

    char _terminator; // Only data before "_terminator" are logged
};

// Contains N entites and amounts of dust burns in the memory layout: [N with 2 bytes] | [public key 0] | [amount 0] | [public key 1] | [amount 1] | ... | [public key N-1] | [amount N-1].
// CAUTION: This is a variable-size log type and the full log message content goes boyond the size of this struct!
struct DustBurning
{
    unsigned short numberOfBurns;

    struct Entity
    {
        m256i publicKey;
        unsigned long long amount;
    };
    static_assert(sizeof(Entity) == (sizeof(m256i) + sizeof(unsigned long long)), "Unexpected size");

    unsigned int messageSize() const
    {
        return 2 + numberOfBurns * sizeof(Entity);
    }

    Entity& entity(unsigned short i)
    {
        ASSERT(i < numberOfBurns);
        char* buf = reinterpret_cast<char*>(this);
        return *reinterpret_cast<Entity*>(buf + i * (sizeof(Entity)) + 2);
    }
};

struct SpectrumStats
{
    unsigned long long totalAmount;
    unsigned long long dustThresholdBurnAll;
    unsigned long long dustThresholdBurnHalf;
    unsigned int numberOfEntities;
    unsigned int entityCategoryPopulations[48];
    unsigned int _padding;
};

struct ContractReserveDeduction
{
    unsigned long long deductedAmount;
    long long remainingAmount;
    unsigned int contractIndex;
    unsigned int _padding;
};

struct OracleQueryStatusChange
{
    m256i queryingEntity;
    long long queryId;
    unsigned int interfaceIndex;
    unsigned char type;
    unsigned char status;

    char _terminator; // Only data before "_terminator" are logged
};

struct OracleSubscriberLogMessage
{
    int subscriptionId;
    unsigned int interfaceIndex;
    unsigned int contractIndex;
    unsigned int periodInMilliseconds;    // 0 means unsubscribe
    unsigned long long firstQueryDateAndTime;

    char _terminator; // Only data before "_terminator" are logged
};

struct OcInvocationStatusChange
{
    long long invocationId;
    unsigned int contractIndex;
    unsigned int interfaceIndex;
    unsigned char status;

    char _terminator; // Only data before "_terminator" are logged
};

/*
 * LOGGING IMPLEMENTATION
 * For definition of virtual memory sizes, see private_settings.h
 */
#ifdef NO_UEFI
#define TEXT_LOGS_AS_NUMBER 0
#define TEXT_PMAP_AS_NUMBER 0
#define TEXT_BUF_AS_NUMBER 0
#define TEXT_IMAP_AS_NUMBER 0 
#else
#define TEXT_LOGS_AS_NUMBER 32370064710631532ULL // L"logs"
#define TEXT_PMAP_AS_NUMBER 31525614010564720ULL // L"pmap"
#define TEXT_IMAP_AS_NUMBER 31525614010564713ULL // L"imap"
#define TEXT_BUF_AS_NUMBER 28710885718818914ULL  // L"buff"
#endif

#if LOG_STATE_DIGEST
// On-disk form of the log digest K12 stream in logEventState.db. This is the layout of the XKCP
// KangarooTwelve_Instance that was used before KangarooTwelveStream; it is kept so that saved node
// states stay loadable across the switch, in both directions.
struct K12StreamFileLayout
{
    struct Node
    {
        unsigned char state[200];
        unsigned int rateInBits;
        unsigned char byteIOIndex;
        unsigned char squeezing;
    };
    Node queueNode;
    Node finalNode;
    unsigned long long fixedOutputLength;
    unsigned long long blockNumber;
    unsigned int queueAbsorbedLen;
    int phase;
    int securityLevel;
};
static_assert(sizeof(K12StreamFileLayout) == 448, "logEventState.db layout must not change");
// XKCP KCP_Phases: NOT_INITIALIZED = 0, ABSORBING = 1, FINAL = 2, SQUEEZING = 3
static constexpr int K12_STREAM_FILE_PHASE_ABSORBING = 1;

static void k12StreamToFileLayout(const KangarooTwelveStream& stream, K12StreamFileLayout& file)
{
    setMem(&file, sizeof(file), 0);
    copyMem(file.queueNode.state, stream.queueNode.state, sizeof(file.queueNode.state));
    // XKCP initialized the queue node only when the first leaf started
    file.queueNode.rateInBits = stream.blockNumber ? K12_rateInBytes * 8 : 0;
    if (stream.blockNumber && !stream.queueAbsorbedLen)
    {
        // between two leaves: XKCP left the queue node in squeezed state, with the chaining value read out
        file.queueNode.byteIOIndex = K12_capacityInBytes;
        file.queueNode.squeezing = 1;
    }
    else
    {
        file.queueNode.byteIOIndex = stream.queueNode.byteIOIndex;
    }
    copyMem(file.finalNode.state, stream.finalNode.state, sizeof(file.finalNode.state));
    file.finalNode.rateInBits = K12_rateInBytes * 8;
    file.finalNode.byteIOIndex = stream.finalNode.byteIOIndex;
    file.fixedOutputLength = 32;
    file.blockNumber = stream.blockNumber;
    file.queueAbsorbedLen = stream.queueAbsorbedLen;
    file.phase = K12_STREAM_FILE_PHASE_ABSORBING;
    file.securityLevel = K12_security;
}

static void k12StreamFromFileLayout(const K12StreamFileLayout& file, KangarooTwelveStream& stream)
{
    stream.init();
    copyMem(stream.queueNode.state, file.queueNode.state, sizeof(stream.queueNode.state));
    stream.queueNode.byteIOIndex = file.queueNode.byteIOIndex;
    copyMem(stream.finalNode.state, file.finalNode.state, sizeof(stream.finalNode.state));
    stream.finalNode.byteIOIndex = file.finalNode.byteIOIndex;
    stream.blockNumber = file.blockNumber;
    stream.queueAbsorbedLen = file.queueAbsorbedLen;
}
#endif

class qLogger
{
public:
    struct BlobInfo
    {
        long long startIndex;
        long long length;
    };
    struct TickBlobInfo
    {
        long long fromLogId[LOG_TX_PER_TICK];
        long long length[LOG_TX_PER_TICK];
    };

private:
    inline static VirtualMemory<char, TEXT_BUF_AS_NUMBER, TEXT_LOGS_AS_NUMBER, LOG_BUFFER_PAGE_SIZE, VM_NUM_CACHE_PAGE> logBuffer;
    inline static VirtualMemory<BlobInfo, TEXT_PMAP_AS_NUMBER, TEXT_LOGS_AS_NUMBER, PMAP_LOG_PAGE_SIZE, VM_NUM_CACHE_PAGE> mapLogIdToBufferIndex;
    inline static VirtualMemory<TickBlobInfo, TEXT_IMAP_AS_NUMBER, TEXT_LOGS_AS_NUMBER, IMAP_LOG_PAGE_SIZE, VM_NUM_CACHE_PAGE> mapTxToLogId;
    inline static TickBlobInfo currentTickTxToId;
    inline static char responseBuffers[MAX_NUMBER_OF_PROCESSORS][RequestResponseHeader::max_size];

#if LOG_STATE_DIGEST
    // Digests of log data:
    // d(i) = K12(concat(d(i-1), log(spectrum), log(universe))
    // custom log from smart contracts are not included in the digest computation
    inline static m256i digests[MAX_NUMBER_OF_TICKS_PER_EPOCH];
    inline static KangarooTwelveStream k12;

    // Framing of logEventState.db
    static constexpr unsigned long long logStateVmSize = (LOG_BUFFER_PAGE_SIZE * sizeof(char) + 16)
        + (PMAP_LOG_PAGE_SIZE * sizeof(BlobInfo) + 16)
        + (IMAP_LOG_PAGE_SIZE * sizeof(TickBlobInfo) + 16);
    static constexpr unsigned long long logStateTailSize = sizeof(K12StreamFileLayout) + 8 + 8 + 4 + 4 + 4 + 4;
    static constexpr unsigned long long logStateBufferSize = LOG_BUFFER_PAGE_SIZE + PMAP_LOG_PAGE_SIZE * sizeof(BlobInfo)
        + IMAP_LOG_PAGE_SIZE * sizeof(TickBlobInfo) + sizeof(digests) + 600;
#endif

    inline static unsigned long long logBufferTail;
    inline static unsigned long long logId;
    inline static unsigned int tickBegin; // initial tick of the epoch
    inline static unsigned int lastUpdatedTick; // tick number that the system has generated all log
    inline static unsigned int currentTxId;
    inline static unsigned int currentTick;
    inline static bool isPausing;

    static unsigned long long getLogId(const char* ptr)
    {
        // first 10 bytes are: epoch(2) + tick(4)+ size/type(4)
        // next 8 bytes are logId
        return *((unsigned long long*)(ptr + 10));
    }

    static unsigned long long getLogDigest(const char* ptr)
    {
        // first 18 bytes are: epoch(2) + tick(4)+ size/type(4) + logid(8)
        // next 8 bytes are logdigest
        return *((unsigned long long*)(ptr + 18));
    }

    static unsigned int getLogSize(const char* ptr)
    {
        // first 6 bytes are: epoch(2) + tick(4)
        // next 4 bytes are size&type
        unsigned int sizeAndType = *((unsigned int*)(ptr + 6));

        return sizeAndType & 0xFFFFFF; // last 24 bits are message size
    }

    // verify the log event with digests
    static bool verifyLog(const char* ptr, unsigned long long logId)
    {
#if ENABLED_LOGGING
        if (getLogId(ptr) != logId)
        {
            return false;
        }
        unsigned int msgSize = getLogSize(ptr);
        if (msgSize >= RequestResponseHeader::max_size)
        {
            // invalid size
            return false;
        }
#endif
        return true;
    }

    static void logMessage(unsigned int messageSize, unsigned char messageType, const void* message)
    {
#if ENABLED_LOGGING
        if (isPausing) return;
        char buffer[LOG_HEADER_SIZE];
        tx.addLogId();
        logBuf.set(logId, logBufferTail, LOG_HEADER_SIZE + messageSize);
        *((unsigned short*)(buffer)) = system.epoch;
        *((unsigned int*)(buffer + 2)) = system.tick;
        *((unsigned int*)(buffer + 6)) = messageSize | (messageType << 24);
        *((unsigned long long*)(buffer + 10)) = logId++;
        unsigned long long logDigest = 0;
        KangarooTwelve(message, messageSize, &logDigest, 8);
        *((unsigned long long*)(buffer + 18)) = logDigest;
        logBufferTail += LOG_HEADER_SIZE + messageSize;
        logBuffer.appendMany(buffer, LOG_HEADER_SIZE);
        logBuffer.appendMany((char*)message, messageSize);
#if LOG_STATE_DIGEST
        if (messageType == QU_TRANSFER || messageType == ASSET_ISSUANCE || messageType == ASSET_OWNERSHIP_CHANGE || messageType == ASSET_POSSESSION_CHANGE ||
            messageType == BURNING || messageType == DUST_BURNING || messageType == SPECTRUM_STATS || messageType == ASSET_OWNERSHIP_MANAGING_CONTRACT_CHANGE ||
            messageType == ASSET_POSSESSION_MANAGING_CONTRACT_CHANGE)
        {
            k12.update(message, messageSize);
        }
#endif
#endif
    }
public:
    // 5 special txs for 5 special events in qubic
    static constexpr unsigned int SC_INITIALIZE_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 0;
    static constexpr unsigned int SC_BEGIN_EPOCH_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 1;
    static constexpr unsigned int SC_BEGIN_TICK_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 2;
    static constexpr unsigned int SC_END_TICK_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 3;
    static constexpr unsigned int SC_END_EPOCH_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 4;
    static constexpr unsigned int SC_NOTIFICATION_TX = NUMBER_OF_TRANSACTIONS_PER_TICK + 5;

#if ENABLED_LOGGING
    // Struct to map log buffer from log id    
    static struct mapLogIdToBuffer
    {
        static bool init()
        {
            return mapLogIdToBufferIndex.init() && logBuffer.init();
        }

        static void deinit()
        {
            mapLogIdToBufferIndex.deinit();
            logBuffer.deinit();
        }

        static long long getIndex(unsigned long long logId)
        {
            char buf[LOG_HEADER_SIZE];
            setMem(buf, sizeof(buf), 0);
            BlobInfo res = mapLogIdToBufferIndex[logId];
            logBuffer.getMany(buf, res.startIndex, LOG_HEADER_SIZE);
            if (verifyLog(buf, logId))
            {
                return res.startIndex;
            }
            return -1;
        }

        static BlobInfo getBlobInfo(unsigned long long logId)
        {
            char buf[LOG_HEADER_SIZE];
            setMem(buf, sizeof(buf), 0);
            BlobInfo res = mapLogIdToBufferIndex[logId];
            logBuffer.getMany(buf, res.startIndex, LOG_HEADER_SIZE);
            if (verifyLog(buf, logId))
            {
                return res;
            }
            return BlobInfo{ -1,-1 };
        }

        static void set(unsigned long long logId, long long index, long long length)
        {
            ASSERT(logId == mapLogIdToBufferIndex.size());
            BlobInfo res;
            res.startIndex = index;
            res.length = length;
            mapLogIdToBufferIndex.append(res);
        }

        static void get(char* dst, unsigned long long logId)
        {
            BlobInfo bi = logBuf.getBlobInfo(logId);
            logBuffer.getMany((char*)dst, bi.startIndex, bi.length);
        }

        static void getMany(char* dst, unsigned long long offset, unsigned long long numItems)
        {
            logBuffer.getMany((char*)dst, offset, numItems);
        }
    } logBuf;
    // Struct to map log id ranges from tx hash
    static struct mapTxToLogIdAccess
    {
        static bool init()
        {
            return mapTxToLogId.init();
        }

        static void deinit()
        {
            mapTxToLogId.deinit();
        }

        // return the logID ranges of a tx hash
        static BlobInfo getLogIdInfo(unsigned long long processorNumber, unsigned int tick, unsigned int txId)
        {
            unsigned long long tickOffset = tick - tickBegin;
            if (tickOffset < MAX_NUMBER_OF_TICKS_PER_EPOCH && txId < LOG_TX_PER_TICK && tick <= lastUpdatedTick)
            {
                TickBlobInfo* res = (TickBlobInfo * )responseBuffers[processorNumber];
                {
                    for (int i = 0; i < LOG_TX_PER_TICK; i++)
                    {
                        res->fromLogId[i] = -1;
                        res->length[i] = -1;
                    }
                }
                unsigned long long sz = mapTxToLogId.getMany(res, tickOffset, 1); // bypass MSVC compiler (auto optimize to memcpy and memset)
                ASSERT(sz != 0);
                BlobInfo result = { res->fromLogId[txId], res->length[txId] };
                return result;
            }
            return BlobInfo{ -1,-1 };
        }

        static void getTickLogIdInfo(TickBlobInfo* output, const unsigned int tick)
        {
            unsigned long long tickOffset = tick - tickBegin;
            for (int i = 0; i < LOG_TX_PER_TICK; i++)
            {
                output->fromLogId[i] = -1;
                output->length[i] = -1;
            }
            if (tickOffset < MAX_NUMBER_OF_TICKS_PER_EPOCH && tick <= lastUpdatedTick)
            {
                mapTxToLogId.getOne(tickOffset, output);
            }
            return;
        }

        static void _registerNewTx(const unsigned int tick, const unsigned int txId)
        {
            if (currentTick != tick || currentTxId != txId)
            {
                currentTick = tick;
                currentTxId = txId;
            }
        }

        static void addLogId()
        {
            unsigned long long offsetTick = currentTick - tickBegin;
            ASSERT(offsetTick < MAX_NUMBER_OF_TICKS_PER_EPOCH);
            ASSERT(currentTxId < LOG_TX_PER_TICK);
            if (offsetTick < MAX_NUMBER_OF_TICKS_PER_EPOCH && currentTxId < LOG_TX_PER_TICK)
            {
                auto& startIndex = currentTickTxToId.fromLogId[currentTxId];
                auto& length = currentTickTxToId.length[currentTxId];
                if (startIndex == -1)
                {
                    startIndex = logId;
                    length = 1;
                }
                else
                {
                    ASSERT(startIndex != -1);
                    length++;
                }
            }
        }

        static void cleanCurrentTickTxToId()
        {
            for (int i = 0; i < LOG_TX_PER_TICK; i++)
            {
                currentTickTxToId.fromLogId[i] = -1;
                currentTickTxToId.length[i] = -1;
            }
        }

        static void _commit()
        {
            mapTxToLogId.append(currentTickTxToId);
        }

        static void commitAndCleanCurrentTxToLogId()
        {
            _commit();
            cleanCurrentTickTxToId();
        }
    } tx;
#endif

    static void registerNewTx(const unsigned int tick, const unsigned int txId)
    {
#if ENABLED_LOGGING
        tx._registerNewTx(tick, txId);
#endif
    }

    static bool initLogging()
    {
#if ENABLED_LOGGING
        if (!logBuf.init())
        {
            return false;
        }

        if (!tx.init())
        {
            return false;
        }

        reset(0);
#endif
        return true;
    }

    static void deinitLogging()
    {
#if ENABLED_LOGGING
        logBuf.deinit();
        tx.deinit();
#endif
    }

    static void reset(unsigned int _tickBegin)
    {
#if ENABLED_LOGGING
        logBuf.init();
        tx.init();
        logBufferTail = 0;
        logId = 0;
        lastUpdatedTick = 0;
        tickBegin = _tickBegin;
        tx.cleanCurrentTickTxToId();
#if LOG_STATE_DIGEST
        k12.init();
        m256i zeroHash = m256i::zero();
        k12.update(zeroHash.m256i_u8, 32); // init tick, feed zero hash
#endif
        isPausing = false;
#endif
    }

#if LOG_STATE_DIGEST
    // Digest of the logged state up to and including _tick; valid once updateTick(_tick) has run
    static const m256i& getStateDigest(unsigned int _tick)
    {
        return digests[_tick - tickBegin];
    }
#endif

    // updateTick is called right after _tick is processed
    static void updateTick(unsigned int _tick)
    {
#if ENABLED_LOGGING
        ASSERT((_tick == lastUpdatedTick + 1) || (_tick == tickBegin));
        ASSERT(_tick >= tickBegin);
#if LOG_STATE_DIGEST
        unsigned long long index = _tick - tickBegin;
        k12.finalize(digests[index].m256i_u8);
        k12.init(); // init new k12
        k12.update(digests[index].m256i_u8, 32); // feed the prev hash back to this
#endif
        tx.commitAndCleanCurrentTxToLogId();
        ASSERT(mapTxToLogId.size() == (_tick - tickBegin + 1));
        lastUpdatedTick = _tick;
        isPausing = false;
#endif
    }
    
#ifdef NO_UEFI
#else

    // This function is part of save/load feature and can only be called from main thread
    bool saveCurrentLoggingStates(CHAR16* dir)
    {
#if ENABLED_LOGGING
        constexpr auto bufferSize = LOG_BUFFER_PAGE_SIZE + PMAP_LOG_PAGE_SIZE * sizeof(BlobInfo) + IMAP_LOG_PAGE_SIZE * sizeof(TickBlobInfo)
            + sizeof(digests) + 600;
        static_assert(defaultCommonBuffersSize >= bufferSize, "commonBuffer size is too small");
        __ScopedScratchpad scratchpad(bufferSize, /*initZero=*/false);
        ASSERT(scratchpad.ptr);
        unsigned char* buffer = (unsigned char*)scratchpad.ptr;
        unsigned long long writeSz = 0;
        // copy currentPage of log buffer ~ 100MiB
        unsigned long long sz = logBuffer.dumpVMState(buffer);
        buffer += sz;
        writeSz += sz;

        // copy current page of mapLogIdToBufferIndex ~ 80MiB
        sz = mapLogIdToBufferIndex.dumpVMState(buffer);
        buffer += sz;
        writeSz += sz;

        // mapTxToLogId ~ 150MiB
        sz = mapTxToLogId.dumpVMState(buffer);
        buffer += sz;
        writeSz += sz;

        // copy digests ~ 13MiB
        copyMem(buffer, digests, sizeof(digests));
        buffer += sizeof(digests);
        writeSz += sizeof(digests);

        // copy k12 stream in its on-disk layout
        K12StreamFileLayout k12File;
        k12StreamToFileLayout(k12, k12File);
        copyMem(buffer, &k12File, sizeof(k12File));
        buffer += sizeof(k12File);
        writeSz += sizeof(k12File);

        // copy variables
        *((unsigned long long*)buffer) = logBufferTail; buffer += 8;
        *((unsigned long long*)buffer) = logId; buffer += 8;
        *((unsigned int*)buffer) = tickBegin; buffer += 4;
        *((unsigned int*)buffer) = lastUpdatedTick; buffer += 4;
        *((unsigned int*)buffer) = currentTxId; buffer += 4;
        *((unsigned int*)buffer) = currentTick; buffer += 4;
        writeSz += 8 + 8 + 4 + 4 + 4 + 4;
        buffer = (unsigned char*)scratchpad.ptr; // reset back to original pos
        sz = save(L"logEventState.db", writeSz, buffer, dir);
        if (sz != writeSz)
        {
            logToConsole(L"Failed to save logging event data!");
            return false;
        }
#endif
        return true;
    }

    // Checks the saved logging state without reading it, so that an unusable file can be rejected
    // before any node state has been loaded
    bool checkLastLoggingStates(CHAR16* dir, unsigned long long& savedDigestsSz)
    {
        savedDigestsSz = 0;
#if ENABLED_LOGGING
        CHAR16 fileName[] = L"logEventState.db";
        const long long fileSz = getFileSize(fileName, dir);
        if (fileSz <= 0 || (unsigned long long)fileSz > logStateBufferSize)
        {
            logToConsole(L"[1] Failed to load logging events: missing or oversized file");
            return false;
        }
        if ((unsigned long long)fileSz < logStateVmSize + logStateTailSize)
        {
            logToConsole(L"[2] Failed to load logging events: file too small");
            return false;
        }
        // digests length follows MAX_NUMBER_OF_TICKS_PER_EPOCH, so take it from the file, not from sizeof
        savedDigestsSz = (unsigned long long)fileSz - logStateVmSize - logStateTailSize;
        if (savedDigestsSz % sizeof(digests[0])
            || (savedDigestsSz / sizeof(digests[0])) % NUMBER_OF_COMPUTORS)
        {
            logToConsole(L"[3] Failed to load logging events: bad digests section");
            return false;
        }
#endif
        return true;
    }

    // This function is part of save/load feature and can only be called from main thread
    bool loadLastLoggingStates(CHAR16* dir)
    {
#if ENABLED_LOGGING
        static_assert(defaultCommonBuffersSize >= logStateBufferSize, "commonBuffer size is too small");
        unsigned long long savedDigestsSz = 0;
        if (!checkLastLoggingStates(dir, savedDigestsSz))
        {
            return false;
        }
        __ScopedScratchpad scratchpad(logStateBufferSize, /*initZero=*/false);
        unsigned char* buffer = (unsigned char*)scratchpad.ptr;
        ASSERT(scratchpad.ptr);
        CHAR16 fileName[] = L"logEventState.db";
        const unsigned long long fileSz = logStateVmSize + savedDigestsSz + logStateTailSize;
        unsigned long long sz = load(fileName, fileSz, buffer, dir);
        if (fileSz != sz)
        {
            // failed to load
            logToConsole(L"[4] Failed to load logging events: short read");
            return false;
        }

        unsigned long long readSz = 0;
        // copy currentPage of log buffer ~ 100MiB
        sz = logBuffer.loadVMState(buffer);
        buffer += sz;
        readSz += sz;

        // copy current page of mapLogIdToBufferIndex ~ 80MiB
        sz = mapLogIdToBufferIndex.loadVMState(buffer);
        buffer += sz;
        readSz += sz;

        // mapTxToLogId ~ 150MiB
        sz = mapTxToLogId.loadVMState(buffer);
        buffer += sz;
        readSz += sz;

        ASSERT(readSz == logStateVmSize);
        const unsigned long long copyDigestsSz = savedDigestsSz < sizeof(digests) ? savedDigestsSz : sizeof(digests);
        copyMem(digests, buffer, copyDigestsSz);
        setMem((unsigned char*)digests + copyDigestsSz, sizeof(digests) - copyDigestsSz, 0);
        buffer += savedDigestsSz;
        readSz += savedDigestsSz;

        // copy k12 stream from its on-disk layout
        K12StreamFileLayout k12File;
        copyMem(&k12File, buffer, sizeof(k12File));
        k12StreamFromFileLayout(k12File, k12);
        buffer += sizeof(k12File);
        readSz += sizeof(k12File);

        // copy variables
        logBufferTail = *((unsigned long long*)buffer); buffer += 8;
        logId = *((unsigned long long*)buffer); buffer += 8;
        tickBegin = *((unsigned int*)buffer); buffer += 4;
        lastUpdatedTick = *((unsigned int*)buffer); buffer += 4;
        currentTxId = *((unsigned int*)buffer); buffer += 4;
        currentTick = *((unsigned int*)buffer);
#endif
        return true;
    }

#endif

    template <typename T>
    void logQuTransfer(T message)
    {
#if LOG_SPECTRUM
        logMessage(offsetof(T, _terminator), QU_TRANSFER, &message);
#endif
    }

    template <typename T>
    void logAssetIssuance(T message)
    {
#if LOG_UNIVERSE
        logMessage(offsetof(T, _terminator), ASSET_ISSUANCE, &message);
#endif
    }

    template <typename T>
    void logAssetOwnershipChange(T message)
    {
#if LOG_UNIVERSE
        logMessage(offsetof(T, _terminator), ASSET_OWNERSHIP_CHANGE, &message);
#endif
    }

    template <typename T>
    void logAssetPossessionChange(T message)
    {
#if LOG_UNIVERSE
        logMessage(offsetof(T, _terminator), ASSET_POSSESSION_CHANGE, &message);
#endif
    }

    template <typename T>
    void logAssetOwnershipManagingContractChange(const T& message)
    {
#if LOG_UNIVERSE
        logMessage(offsetof(T, _terminator), ASSET_OWNERSHIP_MANAGING_CONTRACT_CHANGE, &message);
#endif
    }

    template <typename T>
    void logAssetPossessionManagingContractChange(const T& message)
    {
#if LOG_UNIVERSE
        logMessage(offsetof(T, _terminator), ASSET_POSSESSION_MANAGING_CONTRACT_CHANGE, &message);
#endif
    }

    template <typename T>
    void __logContractErrorMessage(unsigned int contractIndex, T& message)
    {
        static_assert(offsetof(T, _terminator) >= 8, "Invalid contract error message structure");

#if LOG_CONTRACT_ERROR_MESSAGES
        * ((unsigned int*)&message) = contractIndex;
        logMessage(offsetof(T, _terminator), CONTRACT_ERROR_MESSAGE, &message);
#endif

        // In order to keep state changes consistent independently of (a) whether logging is enabled and
        // (b) potential compiler optimizes, set contractIndex to 0 after logging
        * ((unsigned int*)&message) = 0;
    }

    template <typename T>
    void __logContractWarningMessage(unsigned int contractIndex, T& message)
    {
        static_assert(offsetof(T, _terminator) >= 8, "Invalid contract warning message structure");

#if LOG_CONTRACT_WARNING_MESSAGES
        * ((unsigned int*)&message) = contractIndex;
        logMessage(offsetof(T, _terminator), CONTRACT_WARNING_MESSAGE, &message);
#endif

        // In order to keep state changes consistent independently of (a) whether logging is enabled and
        // (b) potential compiler optimizes, set contractIndex to 0 after logging
        * ((unsigned int*)&message) = 0;
    }

    template <typename T>
    void __logContractInfoMessage(unsigned int contractIndex, T& message)
    {
        static_assert(offsetof(T, _terminator) >= 8, "Invalid contract info message structure");

#if LOG_CONTRACT_INFO_MESSAGES
        * ((unsigned int*)&message) = contractIndex;
        logMessage(offsetof(T, _terminator), CONTRACT_INFORMATION_MESSAGE, &message);
#endif

        // In order to keep state changes consistent independently of (a) whether logging is enabled and
        // (b) potential compiler optimizes, set contractIndex to 0 after logging
        * ((unsigned int*)&message) = 0;
    }

    template <typename T>
    void __logContractDebugMessage(unsigned int contractIndex, T& message)
    {
        static_assert(offsetof(T, _terminator) >= 8, "Invalid contract debug message structure");

#if LOG_CONTRACT_DEBUG_MESSAGES
        * ((unsigned int*)&message) = contractIndex;
        logMessage(offsetof(T, _terminator), CONTRACT_DEBUG_MESSAGE, &message);
#endif

        // In order to keep state changes consistent independently of (a) whether logging is enabled and
        // (b) potential compiler optimizes, set contractIndex to 0 after logging
        * ((unsigned int*)&message) = 0;
    }

    template <typename T>
    void logBurning(T message)
    {
#if LOG_SPECTRUM
        logMessage(offsetof(T, _terminator), BURNING, &message);
#endif
    }

    void logDustBurning(const DustBurning* message)
    {
#if LOG_SPECTRUM
        logMessage(message->messageSize(), DUST_BURNING, message);
#endif
    }

    void logSpectrumStats(const SpectrumStats& message)
    {
#if LOG_SPECTRUM
        logMessage(sizeof(SpectrumStats), SPECTRUM_STATS, &message);
#endif
    }

    void logContractReserveDeduction(const ContractReserveDeduction& message)
    {
#if LOG_SPECTRUM
        logMessage(sizeof(ContractReserveDeduction), CONTRACT_RESERVE_DEDUCTION, &message);
#endif
    }

    void logOracleQueryStatusChange(const OracleQueryStatusChange& message)
    {
#if LOG_ORACLES
        logMessage(offsetof(OracleQueryStatusChange, _terminator), ORACLE_QUERY_STATUS_CHANGE, &message);
#endif
    }

    void logOracleSubscriber(const OracleSubscriberLogMessage& message)
    {
#if LOG_ORACLES
        logMessage(offsetof(OracleSubscriberLogMessage, _terminator), ORACLE_SUBSCRIBER_MESSAGE, &message);
#endif
    }

    void logOcInvocationStatusChange(const OcInvocationStatusChange& message)
    {
#if LOG_OC
        logMessage(offsetof(OcInvocationStatusChange, _terminator), OC_INVOCATION_STATUS_CHANGE, &message);
#endif
    }

    template <typename T>
    void logCustomMessage(T message)
    {
        static_assert(offsetof(T, _terminator) >= 8, "Invalid custom message structure");

#if LOG_CUSTOM_MESSAGES
        logMessage(offsetof(T, _terminator), CUSTOM_MESSAGE, &message);
#endif
    }

    void pause()
    {
        isPausing = true;
    }

    void resume()
    {
        isPausing = false;
    }

    // get logging content from log ID
    static void processRequestLog(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header);

    // convert from tx id to log ID
    static void processRequestTxLogInfo(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header);

    // get all log ID (mapping to tx id) from a tick
    static void processRequestTickTxLogInfo(unsigned long long processorNumber, Peer* peer, RequestResponseHeader* header);

    // prune unused page files to save disk storage
    static void processRequestPrunePageFile(Peer* peer, RequestResponseHeader* header);

    // get log state digest
    static void processRequestGetLogDigest(Peer* peer, RequestResponseHeader* header);
};

GLOBAL_VAR_DECL qLogger logger;

// For smartcontract logging
template <typename T>
static void __logContractDebugMessage(unsigned int size, T& msg)
{
    logger.__logContractDebugMessage(size, msg);
}
template <typename T>
static void __logContractErrorMessage(unsigned int size, T& msg)
{
    logger.__logContractErrorMessage(size, msg);
}
template <typename T>
static void __logContractInfoMessage(unsigned int size, T& msg)
{
    logger.__logContractInfoMessage(size, msg);
}
template <typename T>
static void __logContractWarningMessage(unsigned int size, T& msg)
{
    logger.__logContractWarningMessage(size, msg);
}

static void __pauseLogMessage()
{
    logger.pause();
}

static void __resumeLogMessage()
{
    logger.resume();
}