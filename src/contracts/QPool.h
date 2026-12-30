using namespace QPI;

// QPOOL -- vote-governed asset pooling, no admin.
// Ownership: per-acquisition cost basis, never diluted.
// Payouts: one per-holding accumulator, claimed lazily.
// Contract shares: IPO, QX buy, or deposit; one ledger per contract.
// SELL_QX: immediate, never rests on the book.
// BUY_QX: may rest; CancelQxBid reclaims a stale one.
// Secondary market: seat offers, deliberately not vote-gated.
// IPO bidding: budget-only, no quantity or price ceiling.
// IPO settlement: END_EPOCH snapshots, next epoch settles.
// IPO share name: read from chain, never typed by a user.
// BEGIN_EPOCH auto-settles ready IPO holdings; SettleIpo is the manual backup.
// Shared tables: pools x per-pool quota, never cross-fillable.
// IPO bids only fire from user procedures, below SELF_INDEX.

// ---- Capacities (powers of two where a HashMap needs it) ----
// Sized for early adoption, as the core docs recommend: the node re-hashes the whole state in every
// tick QPOOL writes it, so unused capacity costs execution fees. All of it can grow later (EXPAND).
// About 22 MB of state.
constexpr uint64 QPOOL_MAX_POOLS                 = 256;
constexpr uint64 QPOOL_MAX_CONTRIBUTORS_PER_POOL = 64;
constexpr uint64 QPOOL_MAX_HOLDINGS_PER_POOL     = 64;
constexpr uint64 QPOOL_MAX_HOLDINGS              = QPOOL_MAX_POOLS * QPOOL_MAX_HOLDINGS_PER_POOL;
// ---- Per-pool quotas: pools x quota, never cross-pool CAPACITY ----
constexpr uint64 QPOOL_MAX_OFFERS_PER_POOL       = 64;
constexpr uint64 QPOOL_MAX_ADMITTED_PER_POOL     = 128;
constexpr uint64 QPOOL_MAX_OWNERSHIP_PER_POOL    = 256;
// Live vote rows per pool; the shared votes table holds pools x this, so no pool can fill it for the others.
constexpr uint64 QPOOL_MAX_VOTES_PER_POOL        = 256;
// Capped well below the holding quota: deposits can't crowd out buys.
constexpr uint64 QPOOL_MAX_DEPOSITS_PER_POOL     = 32;
constexpr uint64 QPOOL_MAX_IPO_HOLDINGS_PER_POOL = 8;
// Shared tables: pools x quota. Proposals: at most one live proposal per (member, pool) (Propose).
constexpr uint64 QPOOL_MAX_CONTRIBUTIONS         = QPOOL_MAX_POOLS * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
constexpr uint64 QPOOL_MAX_PROPOSALS             = QPOOL_MAX_CONTRIBUTIONS;
constexpr uint64 QPOOL_MAX_OWNERSHIP             = QPOOL_MAX_POOLS * QPOOL_MAX_OWNERSHIP_PER_POOL;
constexpr uint64 QPOOL_MAX_VOTES                 = QPOOL_MAX_POOLS * QPOOL_MAX_VOTES_PER_POOL;
constexpr uint64 QPOOL_MAX_OFFERS                = QPOOL_MAX_POOLS * QPOOL_MAX_OFFERS_PER_POOL;
constexpr uint64 QPOOL_MAX_ADMITTED              = QPOOL_MAX_POOLS * QPOOL_MAX_ADMITTED_PER_POOL;
// Dividend ledgers: one per (payer, token) or paying contract, shared by every pool holding it.
constexpr uint64 QPOOL_MAX_SOURCES               = 2048;
// Soft cap keeps the HashMap fast: no new payer above 75% fill.
constexpr uint64 QPOOL_SOURCE_SOFT_CAP           = QPOOL_MAX_SOURCES - (QPOOL_MAX_SOURCES >> 2);
// Declared token payers (RegisterDividendPayer); independent of whether QPOOL holds the token.
constexpr uint64 QPOOL_MAX_PAYER_DECLARATIONS    = 2048;
// A plain incoming transfer carries only sourceId -- never an assetName (fixed
// system struct) -- so recognising it needs a cheap, bounded lookup rather than
// scanning all MAX_SOURCES ledgers. Real payers rarely manage more than a
// handful of distinct dividend-paying tokens at once; 8 is generous headroom.
constexpr uint64 QPOOL_MAX_TOKENS_PER_PAYER      = 8;
// Matches the core's bidInContractIPO limits exactly.
constexpr uint64 QPOOL_IPO_MAX_QUANTITY          = NUMBER_OF_COMPUTORS;                              // 676 slots in an IPO book
constexpr uint64 QPOOL_IPO_MAX_PRICE             = div<uint64>(MAX_AMOUNT, NUMBER_OF_COMPUTORS); // MAX_AMOUNT / 676 per share
static_assert(QPOOL_IPO_MAX_PRICE * QPOOL_IPO_MAX_QUANTITY <= uint64(MAX_AMOUNT));   // cost stays in QU range
// Smallest IPO bid QPOOL places (price x quantity): Propose, Execute and RebidIpo. Only one IPO target can be
// open per epoch, so the first bid picks it for every pool; the floor stops a dust bid from doing that. It is a
// capital bar, not a cost (a losing bid is refunded). A rebid may go below it only to spend all its free funds.
constexpr uint64 QPOOL_IPO_MIN_BID               = 1000000ULL;
static_assert(QPOOL_IPO_MIN_BID <= QPOOL_IPO_MAX_PRICE * QPOOL_IPO_MAX_QUANTITY);
static_assert((QPOOL_MAX_POOLS & (QPOOL_MAX_POOLS - 1)) == 0);
static_assert((QPOOL_MAX_HOLDINGS & (QPOOL_MAX_HOLDINGS - 1)) == 0);
static_assert((QPOOL_MAX_PROPOSALS & (QPOOL_MAX_PROPOSALS - 1)) == 0);
static_assert((QPOOL_MAX_CONTRIBUTIONS & (QPOOL_MAX_CONTRIBUTIONS - 1)) == 0);
static_assert((QPOOL_MAX_OWNERSHIP & (QPOOL_MAX_OWNERSHIP - 1)) == 0);
static_assert((QPOOL_MAX_OFFERS & (QPOOL_MAX_OFFERS - 1)) == 0);
static_assert((QPOOL_MAX_SOURCES & (QPOOL_MAX_SOURCES - 1)) == 0);
static_assert(QPOOL_SOURCE_SOFT_CAP < QPOOL_MAX_SOURCES);
static_assert((QPOOL_MAX_CONTRIBUTORS_PER_POOL & (QPOOL_MAX_CONTRIBUTORS_PER_POOL - 1)) == 0);
static_assert((QPOOL_MAX_VOTES & (QPOOL_MAX_VOTES - 1)) == 0);
static_assert((QPOOL_MAX_PAYER_DECLARATIONS & (QPOOL_MAX_PAYER_DECLARATIONS - 1)) == 0);
static_assert((QPOOL_MAX_ADMITTED & (QPOOL_MAX_ADMITTED - 1)) == 0);
static_assert(QPOOL_MAX_DEPOSITS_PER_POOL < QPOOL_MAX_HOLDINGS_PER_POOL);        // keeps slots for acquisitions
static_assert(QPOOL_MAX_IPO_HOLDINGS_PER_POOL <= QPOOL_MAX_HOLDINGS_PER_POOL - QPOOL_MAX_DEPOSITS_PER_POOL);   // and for every IPO bid
// A full roster can still complete at least one buy.
static_assert(QPOOL_MAX_OWNERSHIP_PER_POOL >= QPOOL_MAX_CONTRIBUTORS_PER_POOL);
// An offer needs a seat row; can't exceed a pool's seat rows.
static_assert(QPOOL_MAX_OFFERS_PER_POOL <= QPOOL_MAX_OWNERSHIP_PER_POOL);
// Live bid prices per IPO holding; a new 17th price is refused.
constexpr uint64 QPOOL_MAX_IPO_BIDS              = 16;
static_assert((QPOOL_MAX_IPO_BIDS & (QPOOL_MAX_IPO_BIDS - 1)) == 0);
constexpr uint64 QPOOL_MAX_IPO_HOLDINGS          = 512;
static_assert((QPOOL_MAX_IPO_HOLDINGS & (QPOOL_MAX_IPO_HOLDINGS - 1)) == 0);
static_assert(QPOOL_MAX_IPO_HOLDINGS <= QPOOL_MAX_HOLDINGS);
constexpr uint64 QPOOL_MAX_IPO_PRICES            = QPOOL_MAX_IPO_HOLDINGS * QPOOL_MAX_IPO_BIDS;
static_assert((QPOOL_MAX_IPO_PRICES & (QPOOL_MAX_IPO_PRICES - 1)) == 0);
// Live IPO targets at once; bounds END_EPOCH's per-tick work.
constexpr uint64 QPOOL_MAX_IPO_TARGETS           = 8;
static_assert(QPOOL_MAX_IPO_HOLDINGS_PER_POOL >= QPOOL_MAX_IPO_TARGETS);     // one holding per live IPO target
static_assert(QPOOL_MAX_IPO_HOLDINGS_PER_POOL <= QPOOL_MAX_IPO_HOLDINGS);
// One snapshot row per (target, bid price); kept below 80% full.
constexpr uint64 QPOOL_MAX_IPO_SEATS             = 8192;
static_assert((QPOOL_MAX_IPO_SEATS & (QPOOL_MAX_IPO_SEATS - 1)) == 0);
static_assert(QPOOL_MAX_IPO_SEATS * 4 >= QPOOL_MAX_IPO_TARGETS * NUMBER_OF_COMPUTORS * 5);

// ---- Timing ----
// Ticks per epoch, an estimate: mainnet runs slower than 1 tick/sec (epoch 242 was 510,000 ticks). It
// stays below that so the windows, which are fractions of it, end well inside a real epoch.
constexpr uint64 QPOOL_EPOCH_TICKS_ESTIMATE  = 500000ULL;
// Every proposal is voted for a quarter epoch and may be executed in the next quarter. BUY_IPO needs
// that: an IPO takes bids for exactly one epoch, so vote + execute must fit inside it.
constexpr uint64 QPOOL_VOTE_WINDOW       = div<uint64>(QPOOL_EPOCH_TICKS_ESTIMATE, 4ULL);
constexpr uint64 QPOOL_EXECUTE_WINDOW    = div<uint64>(QPOOL_EPOCH_TICKS_ESTIMATE, 4ULL);
constexpr uint64 QPOOL_PROPOSAL_LIFETIME = QPOOL_VOTE_WINDOW + QPOOL_EXECUTE_WINDOW;
static_assert(QPOOL_PROPOSAL_LIFETIME < QPOOL_EPOCH_TICKS_ESTIMATE);
// Anyone may cancel a resting QX order of QPOOL older than this (about 3 days at 1 tick/sec).
constexpr uint64 QPOOL_QX_ORDER_MAX_AGE_TICKS = 259200ULL;
// Resting QX bids per ledger; a full ledger refuses BUY_QX.
constexpr uint64 QPOOL_MAX_QX_ORDERS_PER_LEDGER = 16;
static_assert((QPOOL_MAX_QX_ORDERS_PER_LEDGER & (QPOOL_MAX_QX_ORDERS_PER_LEDGER - 1)) == 0);
// One pool can't take a whole side of a ledger.
constexpr uint64 QPOOL_MAX_QX_ORDERS_PER_POOL_PER_SIDE = 12;
static_assert(QPOOL_MAX_QX_ORDERS_PER_POOL_PER_SIDE <= QPOOL_MAX_QX_ORDERS_PER_LEDGER);
constexpr uint64 QPOOL_QX_READ_PAGES = 5;
constexpr uint64 QPOOL_MAX_RESTING_ASKS = 1024;
constexpr uint64 QPOOL_MAX_RESTING_BIDS = 1024;
static_assert(QPOOL_MAX_RESTING_ASKS + 32 <= QPOOL_QX_READ_PAGES * 256);
static_assert(QPOOL_MAX_RESTING_BIDS + 32 <= QPOOL_QX_READ_PAGES * 256);
// Ticks are 32-bit; a stored expiry is clamped to the max.
constexpr uint64 QPOOL_TICK_LIMIT        = 0xFFFFFFFFULL;

// ---- Vote thresholds (permille of eligible weight) ----
constexpr uint64 QPOOL_QUORUM_PERMILLE  = 500;
static_assert(QPOOL_QUORUM_PERMILLE <= 1000);

// ---- Fees ---------------------------------------------------------------
constexpr uint64 QPOOL_CREATE_POOL_FEE  = 25000000ULL;
// Charged once per (address, pool) on first join via Contribute,
// BuyPosition, or DepositHoldingAsset (creator exempt -- see EnsureMember).
// Stops sybil-flooding a roster, same as CREATE_POOL_FEE stops pool spam.
// 25,000 QU: filling one pool's roster costs 1.6M QU.
constexpr uint64 QPOOL_JOIN_FEE         = 25000ULL;
// Every state-changing procedure that is not paid otherwise (Propose, Vote, Execute, ClaimPayout, ...)
// takes this invocation reward and burns it into QPOOL's execution-fee reserve, also when the call is
// refused. Each such call can change the state, and the node charges QPOOL for its execution time and
// the state digest; a free call would let anyone drain the reserve.
constexpr sint64 QPOOL_ACTION_FEE       = 1000LL;
// Smallest TOKEN dividend QPOOL books (plain transfer or PayDividend). A smaller plain transfer from a
// wallet is handed back and anything else smaller is left untouched, so dust can't force state writes.
constexpr uint64 QPOOL_MIN_DIVIDEND     = 1000ULL;
// While QPOOL's execution-fee reserve is below this, END_EPOCH burns the shareholder part of revenue
// into the reserve instead of distributing it (up to what is missing).
// Starting value; QPOOL's shareholders can change it by vote (state feeReserveTarget).
constexpr sint64 QPOOL_FEE_RESERVE_TARGET = 10000000LL; // 10M QU

// ---- Running (management) fee -------------------------------------------
// Skimmed off every payout (dividends, sales) pre-distribution.
// Not flat per-epoch like MSVAULT, which wipes unpayable vaults.
// Self-funding: never touches principal, only charges on real earnings.
constexpr uint64 QPOOL_MANAGEMENT_PERMILLE = 10; // 1.0% of each payout
// Also on BuyPosition sales: a seat change counts as revenue.
// Taken off the ask price before the seller gets paid.
static_assert(QPOOL_MANAGEMENT_PERMILLE < 1000);

// ---- Revenue split to QPOOL's own 676 IPO shares ------------------------
// Burn funds the contract's own execution fee reserve.
constexpr uint64 QPOOL_REVENUE_SHAREHOLDER_PERMILLE = 300; // 30% to QPOOL's shareholders
constexpr uint64 QPOOL_REVENUE_QTREAT_PERMILLE      = 200; // 20% into QTREAT's dividend fund
constexpr uint64 QPOOL_REVENUE_QPAYHUB_PERMILLE     = 180; // 18% deposited to QPAYHUB
constexpr uint64 QPOOL_REVENUE_QPAYBUY_PERMILLE     = 100; // 10% buy-and-burn QPAY on QSWAP (carried over until it can buy)
constexpr uint64 QPOOL_REVENUE_QDOGEBUY_PERMILLE    = 100; // 10% buy-and-burn QDOGE on QSWAP (carried over until it can buy)
constexpr uint64 QPOOL_REVENUE_DEV_PERMILLE         = 100; // 10% to the dev wallet
// Remaining 2% and all rounding or failed-leg leftovers get burned.
static_assert(QPOOL_REVENUE_SHAREHOLDER_PERMILLE + QPOOL_REVENUE_QTREAT_PERMILLE + QPOOL_REVENUE_QPAYHUB_PERMILLE
    + QPOOL_REVENUE_QPAYBUY_PERMILLE + QPOOL_REVENUE_QDOGEBUY_PERMILLE + QPOOL_REVENUE_DEV_PERMILLE < 1000);
// No minimum: unpayable legs fall through to burn.
// QTREAT: real contract, real mainnet index 30 (verified against qubic/core main @ 2026-10-28).
constexpr uint16 QPOOL_QTREAT_CONTRACT_INDEX = 30;
// QDOGE: Dark Horse Pools token, traded on QSWAP.
constexpr uint64 QPOOL_QDOGE_ASSET_NAME = 297549120593ULL;
// One END_EPOCH buys QDOGE or QPAY for at most 1/100 of its QSWAP pool's QU reserve (about 1% price impact).
constexpr uint64 QPOOL_QSWAP_POOL_SHARE_DIV = 100ULL;
// The swap must return at least this % of what the previous END_EPOCH's reserves would give.
constexpr uint64 QPOOL_QSWAP_REF_MIN_PERCENT = 90ULL;
// QPAYHUB: real contract, real mainnet index 29 (verified against qubic/core main @ 2026-10-28).
constexpr uint16 QPOOL_QPAYHUB_CONTRACT_INDEX = 29;
// ---- QPAY buy-and-burn ----
// Token: issuer QPAYNOWSWZMGHFEAEVJXGZAVSHABAZDDBDIHTEBOPCOGHRGBCYCUZOHCVLXG, name QPAY (1497452625, QPAYHUB's own).
// Bought on QSWAP in END_EPOCH like QDOGE: the pool's price is the price, no ceiling to keep up.
constexpr uint64 QPOOL_QPAY_ASSET_NAME = 1497452625ULL;

// ---- Shareholder votes on settings ----
// Holders of QPOOL's 676 shares can change the fee reserve target (variable 0) by proposal and vote
// (core's default shareholder voting, as QUtil uses). An accepted value takes effect at the END_EPOCH
// that closes the vote.
// The revenue split and the dev wallet are not votable.
constexpr uint64 QPOOL_CONTRACT_ASSET_NAME = 327748112465ULL; // "QPOOL"
constexpr uint32 QPOOL_SHAREHOLDER_PROPOSAL_SLOTS = 8;
constexpr uint32 QPOOL_SHAREHOLDER_VARIABLES = 1;
constexpr sint64 QPOOL_SHAREHOLDER_PROPOSAL_FEE = 1000000LL; // burned into the fee reserve
// Votable range; a proposal outside it is refused, so the reserve can't be voted to nothing.
constexpr sint64 QPOOL_VOTE_RESERVE_MIN       = 5000000LL;       // 5m
constexpr sint64 QPOOL_VOTE_RESERVE_MAX       = 1000000000LL;    // 1b
constexpr sint64 QPOOL_QX_TRANSFER_FEE  = 100LL;
// SELL_QX needs shares under QX's management -- a fee per source.
// Two possible sources (deposits, QSWAP) means at most two fees.
// Minimum proceeds must exceed them so sale never costs pool.
constexpr uint64 QPOOL_QX_SELL_FIXED_COSTS = 2 * uint64(QPOOL_QX_TRANSFER_FEE);
// Dust floor: below this, contribution can't be split pro-rata.
constexpr uint64 QPOOL_MIN_CONTRIBUTION = 10000ULL;
// Smallest part of a seat that can be offered, and the smallest part a partial offer may leave behind.
// A whole seat can always be offered. Keeps dust seats from being cut off and used to fill a pool's offer quota.
constexpr uint64 QPOOL_MIN_OFFER_UNITS  = QPOOL_MIN_CONTRIBUTION;
// Mirrors QSWAP_ADDITIONAL_FEE: below this, SwapExactAssetForQu silently no-ops and refunds.
// Unlike BUY_QSWAP, SELL has no naturally-attached QU to clear floor.
// QPOOL must fund the floor explicitly from its own balance.
constexpr sint64 QPOOL_QSWAP_SELL_FEE   = 100000LL;
// QSWAP keeps the same flat fee out of the QU sent to SwapExactQuForAsset and swaps only the rest, so a
// BUY_QSWAP pays it too. Smallest buy: the fee is at most 10% of it (same bar as the QDOGE buy in END_EPOCH).
constexpr uint64 QPOOL_QSWAP_MIN_BUY    = 10 * uint64(QPOOL_QSWAP_SELL_FEE);

// ---- Proposal kinds ----
constexpr uint64 QPOOL_KIND_BUY_QSWAP   = 1; // atomic swap QU -> asset
constexpr uint64 QPOOL_KIND_BUY_QX      = 2; // bid on QX; unfilled rests, CancelQxBid reclaims it
constexpr uint64 QPOOL_KIND_BUY_IPO     = 3; // bid in a contract IPO
constexpr uint64 QPOOL_KIND_SELL_QSWAP  = 4; // atomic swap asset -> QU
constexpr uint64 QPOOL_KIND_SELL_QX     = 5; // sell now on QX; unfilled rest cancelled, not rested
constexpr uint64 QPOOL_KIND_SELL_QX_LIMIT = 6; // limit sell; bids fill now, rest rests (CancelQxAsk)

// ---- Proposal status ----
constexpr uint64 QPOOL_PROP_OPEN      = 0;
constexpr uint64 QPOOL_PROP_PASSED    = 1;
constexpr uint64 QPOOL_PROP_REJECTED  = 2;
constexpr uint64 QPOOL_PROP_EXECUTED  = 3;
constexpr uint64 QPOOL_PROP_EXPIRED   = 4;
constexpr uint64 QPOOL_PROP_FAILED    = 5;

// ---- External contracts ----
constexpr uint16 QPOOL_QX_CONTRACT_INDEX    = 1;
constexpr uint16 QPOOL_QSWAP_CONTRACT_INDEX = 13;

// ---- Return codes ----
constexpr uint32 QPOOL_OK = 0;
constexpr uint32 QPOOL_ERR_INVALID_INPUT = 1;
constexpr uint32 QPOOL_ERR_CAPACITY = 2;
constexpr uint32 QPOOL_ERR_NOT_FOUND = 3;
constexpr uint32 QPOOL_ERR_NOT_MEMBER = 4;
constexpr uint32 QPOOL_ERR_INSUFFICIENT_FEE = 5;
constexpr uint32 QPOOL_ERR_INSUFFICIENT_BALANCE = 6;
constexpr uint32 QPOOL_ERR_WRONG_STATUS = 7;
constexpr uint32 QPOOL_ERR_WINDOW_OPEN = 8;
constexpr uint32 QPOOL_ERR_WINDOW_CLOSED = 9;
constexpr uint32 QPOOL_ERR_ALREADY_VOTED = 10;
constexpr uint32 QPOOL_ERR_EXTERNAL_CALL = 11;
constexpr uint32 QPOOL_ERR_TRANSFER_FAILED = 12;
constexpr uint32 QPOOL_ERR_NOTHING_OWED = 13;
constexpr uint32 QPOOL_ERR_PRICE_TOO_HIGH = 14;
constexpr uint32 QPOOL_ERR_NO_OFFER = 15;
constexpr uint32 QPOOL_ERR_IPO_REJECTED = 16;
constexpr uint32 QPOOL_ERR_IPO_PRICE_TAKEN = 17;
constexpr uint32 QPOOL_ERR_IPO_NOT_ACTIVE = 18;
constexpr uint32 QPOOL_ERR_PROPOSAL_PENDING = 19;
constexpr uint32 QPOOL_ERR_NOT_ADMITTED = 20;
constexpr uint32 QPOOL_ERR_NOT_AUTHORIZED = 21;
constexpr uint32 QPOOL_ERR_SOURCE_CONFLICT = 22;    // this payer is already bound to a different asset
constexpr uint32 QPOOL_ERR_SETTLEMENT_PENDING = 23; // dividends parked awaiting settlement; unsettled IPO seats can't trade
constexpr uint32 QPOOL_ERR_QX_BID_PENDING = 24;     // BUY_QX/SELL_QX_LIMIT: the ledger already rests the most orders on that side
constexpr uint32 QPOOL_ERR_QX_ONLY = 25;            // contract shares sell only through QX, never swap on QSWAP
constexpr uint32 QPOOL_ERR_CONTRACT_MISMATCH = 26;  // asset name and paying contract's index don't belong together
constexpr uint32 QPOOL_ERR_CONTRACT_NOT_LIVE = 27;  // paying contract doesn't exist, or is still in its IPO
constexpr uint32 QPOOL_ERR_NO_FILL = 28;            // SELL_QX: visible bid book can't pay minimum at limit price
constexpr uint32 QPOOL_ERR_BOOKS_INCONSISTENT = 29; // defence in depth: pool records don't add up; nothing moved
constexpr uint32 QPOOL_ERR_SEAT_LOCKED = 30;        // seat voting in open SELL proposal; locked until it ends
constexpr uint32 QPOOL_ERR_DEPOSIT_AFTER_OPEN = 31; // QU deposited after BUY proposal opened gets no vote here
constexpr uint32 QPOOL_ERR_NAME_UNPROVEN = 32;      // SettleIpo: the ledger is already bound to another share name
constexpr uint32 QPOOL_ERR_IPO_NO_SNAPSHOT = 33;    // SettleIpo: IPO over but END_EPOCH left no snapshot to settle
constexpr uint32 QPOOL_ERR_PRICE_TOO_LOW = 34;      // RebidIpo: book full, price doesn't beat the minimum to win
// BuyPosition: the offer's cost units or the holding's shares changed since the buyer read them.
// Refunded; nothing written.
constexpr uint32 QPOOL_ERR_OFFER_CHANGED = 35;
constexpr uint32 QPOOL_ERR_BUY_TOO_SMALL = 36;       // BUY_QSWAP: (funded) amount below QPOOL_QSWAP_MIN_BUY
constexpr uint32 QPOOL_ERR_NO_PENDING_BID = 37;      // CancelQxBid: no resting bid -- none placed, or fully filled already
// Registry has no (index, name) pair yet for the contract.
// SettleIpo: retry next epoch once BEGIN_EPOCH pairs the name.
// Otherwise: purchase or deposit whose name never paired to index.
constexpr uint32 QPOOL_ERR_NAME_PENDING = 38;
constexpr uint32 QPOOL_ERR_NO_PENDING_ASK = 39;      // CancelQxAsk: no resting ask -- none placed, or fully sold already
constexpr uint32 QPOOL_ERR_SELF_CROSS = 40;          // BUY_QX priced at/above QPOOL's own lowest ask would self-trade
constexpr uint32 QPOOL_ERR_POOL_SLOTS = 41;          // pool already holds max resting orders for this side
constexpr uint32 QPOOL_ERR_DUPLICATE_NAME = 42;      // CreatePool: another active pool already has this exact name
constexpr uint32 QPOOL_ERR_ALREADY_MEMBER = 43;      // JoinPool: invocator already has a Contribution row in this pool
constexpr uint32 QPOOL_ERR_OFFERS_PENDING = 44;      // RescaleHolding: cancel every open offer on this holding first
constexpr uint32 QPOOL_ERR_PAYER_LOCKED = 45;        // RegisterDividendPayer: QPOOL holds this token; its payer can't change now
constexpr uint32 QPOOL_ERR_PROPOSAL_OPEN = 46;       // RescaleHolding: a SELL proposal on this holding may still be voted or executed
constexpr uint32 QPOOL_ERR_IPO_TARGET_BUSY = 47;     // BUY_IPO: QPOOL already bids in another contract's IPO this epoch
constexpr uint32 QPOOL_ERR_IPO_BID_TOO_SMALL = 48;   // BUY_IPO/RebidIpo: price x quantity below QPOOL_IPO_MIN_BID

// ---- Dividend source kinds ----
constexpr uint64 QPOOL_SOURCE_TOKEN    = 0; // QU sent by the asset's issuer (standardTransaction / qpiTransfer)
constexpr uint64 QPOOL_SOURCE_CONTRACT = 1; // qpi.distributeDividends() of a contract whose shares we hold

// ---- Contract shares: assets whose issuer is NULL_ID ----
// Asset alone doesn't reveal which contract pays on it.
// Paying index always comes from the user: holdingId (BUY_QX/BUY_IPO)
// or an explicit input field (DepositHoldingAsset).
// Index-to-name link is PROVEN here, never merely trusted.
// Indices 1..31 check exactly against the mainnet table.
// Higher indices need END_EPOCH/BEGIN_EPOCH's registry pairing, else NAME_PENDING/CONTRACT_MISMATCH.
// IPO bids carry no name at all.
constexpr uint64 QPOOL_KNOWN_CONTRACTS   = 31;
// Protocol caps contracts at 1024; existence bound comes from qpi.ipoBidPrice.
constexpr uint64 QPOOL_MAX_CONTRACT_INDEX = 1023;
constexpr uint64 QPOOL_MAX_ASSET_NAME    = 0xFFFFFFFFFFFFFFULL; // asset names are at most 7 bytes
// Registry of share names past the embedded table (contractNames: name->index,
// indexNames: index->name). Keys come only from the core's finishIPOs(),
// at most one per contract index (second same-named IPO fails).
// So at most 1,023 keys exist; nothing is ever removed.
// 2048 keeps the table at most 50% full worst-case.
constexpr uint64 QPOOL_MAX_CONTRACT_NAMES = 2048;
static_assert((QPOOL_MAX_CONTRACT_NAMES & (QPOOL_MAX_CONTRACT_NAMES - 1)) == 0);
static_assert(QPOOL_MAX_CONTRACT_NAMES >= 2 * QPOOL_MAX_CONTRACT_INDEX);
static_assert(((QPOOL_MAX_CONTRACT_INDEX + 1) & QPOOL_MAX_CONTRACT_INDEX) == 0);        // indexNames has one place per index 0..1023
// Success queue: indices whose IPO filled this epoch's book.
// Filled by END_EPOCH, emptied by the next BEGIN_EPOCH.
// A handful finish per epoch; a 17th refuses epoch's pairing.
constexpr uint64 QPOOL_NAME_QUEUE_CAP = 16;
static_assert((QPOOL_NAME_QUEUE_CAP & (QPOOL_NAME_QUEUE_CAP - 1)) == 0);
// At most 1,023 zero-issuer assets exist (one per contract index).
// A walk still going past QPOOL_NAME_WALK_MAX steps is quarantined.
// A new asset has at most 676 holders (NUMBER_OF_COMPUTORS).
// Per-name holder walk stops after QPOOL_NAME_HOLDERS_MAX records.
constexpr uint64 QPOOL_NAME_WALK_MAX     = QPOOL_MAX_CONTRACT_INDEX + 1;
constexpr uint64 QPOOL_NAME_HOLDERS_MAX  = 1024;
static_assert(QPOOL_NAME_HOLDERS_MAX > NUMBER_OF_COMPUTORS);
// Two or more queued books can share a fingerprint without coincidence.
// Same bidder(s) winning every slot of 2+ targets ending one epoch
// makes identical bidder multisets -- indistinguishable twins where
// any pairing between them is as valid as any other.
// A linear sum (END_EPOCH's qfp, PairNames' newFp) can't tell a
// true twin tie from a coincidental collision of different books,
// so nothing here acts on a matching sum alone.
// Ties resolve only via exact, element-by-element bidder comparison
// (StateData::tieHolderId/tieHolderSlots vs PairNames_locals' own copy).
// QPOOL_TIE_HOLDERS_MAX bounds that comparison's size.
// A book with more distinct bidders than that is left
// quarantined, uncaptured, nothing guessed, counted in nameMismatches.
// Realistic ties are a few whales sweeping a book outright,
// never hundreds of bidders colliding by chance, so the bound
// has real headroom, not sized for NUMBER_OF_COMPUTORS.
// Cost is bounded by QUEUE_CAP^2 * TIE_HOLDERS_MAX^2, independent of computor count.
constexpr uint64 QPOOL_TIE_HOLDERS_MAX   = 32;
// BEGIN_EPOCH auto-settles at most this many IPO holdings per epoch.
// One settlement costs about 2,100 hash-table probes worst-case;
// 32 of them cost about 67,000 (a 20-member pool costs ~150).
// The rest wait for next epoch's BEGIN_EPOCH or a manual SettleIpo.
constexpr uint64 QPOOL_AUTO_SETTLE_MAX   = 32;
static_assert(QPOOL_AUTO_SETTLE_MAX >= 1 && QPOOL_AUTO_SETTLE_MAX <= QPOOL_MAX_IPO_HOLDINGS);

struct QPOOL2 {};

struct QPOOL : public ContractBase
{
    struct Pool
    {
        id creator;
        uint64 poolName;
        uint64 uncommittedTotal; // QU contributed and not yet deployed
        // Sum of costBasis for pool-BOUGHT holdings (not deposited) on books.
        // Grows on acquisition; falls when SettleIpo refunds unwon IPO budget.
        // Or ClaimPayout frees a retired holding. Not a lifetime total.
        uint64 committedTotal;
        uint64 contributorCount;
        uint64 holdingCount;
        // 0 = open, 1 = permissioned (creator curates members).
        // ACCESS CONTROL only, not confidentiality -- all state is public.
        // "Private" controls who may JOIN; can't hide who joined.
        uint64 permissioned;
        uint64 active;
        // ---- this pool's usage of the shared tables (see "Per-pool quotas") ----
        // Each counter updates where its row is added or removed, checked
        // against quota BEFORE the first write of a call that adds a row.
        uint64 offerCount;      // at most QPOOL_MAX_OFFERS_PER_POOL
        uint64 admittedCount;
        uint64 ownershipRows;
        uint64 depositCount;
        uint64 ipoHoldings;
        uint64 voteRows;        // live rows in votes; at most QPOOL_MAX_VOTES_PER_POOL (Vote adds, ReleaseVotes removes)
        // Up to 3 admins (creator-named); operators alone run Execute/RebidIpo/CancelQxBid.
        id admin0; id admin1; id admin2;      // plain fields: QPI Array capacities must be power-of-two
    };

    struct ContribKey
    {
        id member;
        uint64 poolId;
        bool operator==(const ContribKey& o) const { return member == o.member && poolId == o.poolId; }
        bool operator!=(const ContribKey& o) const { return member != o.member || poolId != o.poolId; }
    };

    struct Contribution
    {
        uint64 uncommitted; // withdrawable until deployed
        uint64 committed;   // lifetime QU deployed on this member's behalf
        // QU locked by this member's cast votes; can't withdraw below it.
        // Expires by itself past lockExpiryTick -- no cleanup loop needed.
        uint64 lockedForVotes;
        // This member's roster slot index; set once, never changes.
        uint64 memberIdx;
        // Ticks are 32-bit to keep this record small.
        // When this lock on lockedForVotes began; expired locks restart.
        uint32 lockStartTick;
        uint32 lockExpiryTick;
        // Last deposit tick; money added after a vote opens can't vote on it.
        uint32 lastDepositTick;
        // QU added (deposits, hand-backs) since the last gap longer than a vote window. A vote on a
        // proposal opened at or before lastDepositTick weighs uncommitted - freshQu, so only the new
        // money loses its vote, never what the member already had.
        uint64 freshQu;
    };

    struct Holding
    {
        uint64 poolId;
        Asset asset;
        uint64 shares;
        uint64 costBasis;
        uint128 payoutPerCostX64; // dividends + sale proceeds per QU of cost
        uint64 totalPayouts;
        // 1 = creator-deposited; costBasis is declared seat units, not QU spent.
        uint64 deposited;
        uint64 ipoContractIndex;  // non-zero for an IPO-acquired holding
        // QX: ordered, unconfirmed. IPO: display-only estimate; snapshot decides.
        uint64 pendingShares;
        // ipoAtRisk + ipoAvailable == costBasis while unsettled; budget is the only limit.
        // Highest bid price so far; a price belongs to only one holding.
        uint64 ipoMaxPrice;
        uint64 ipoAtRisk;         // QU in the book, not yet moved back
        uint64 ipoAvailable;
        uint64 active;
        // ---- dividend accounting (see SourceLedger) ----
        // Dividend source is mostly derived (contract index or asset issuer), with
        // one explicit override below for tokens whose real payer isn't their issuer.
        uint128 srcSnapX64;       // SourceLedger.accX64 at this holding's last sync
        uint64 ipoSettled;        // 1 once settled, by BEGIN_EPOCH or SettleIpo
        // Paying contract's index for bought/deposited CONTRACT shares; 0 otherwise.
        uint64 payerIndex;
        // TOKEN holdings only: if set, the identity whose plain incoming transfers
        // should be recognised as this token's dividends, when it differs from the
        // asset's own registered issuer (e.g. a staking contract that pays out
        // dividends on a token it manages but did not itself issue). NULL_ID means
        // "use asset.issuer", the original behaviour. Never affects the real
        // share transfer, which always uses the asset's true issuer.
        id dividendPayer;
        // Seat-row count; a retired holding frees when this hits 0.
        uint32 rows;
        // Serial number distinguishing reused slots; 0 means free.
        uint32 incarnation;
        // Tick the latest SELL proposal on this holding opened (Propose); 0 = none. RescaleHolding
        // waits out that proposal's lifetime instead of scanning every proposal.
        uint64 lastSellOpenTick;
        // Resting QX bid: price, tick placed. 0 = none.
        uint64 qxBidPrice;
        uint64 qxBidTick;
        // Dividends escrowed for unrecognised fills of this bid.
        uint64 qxEscrow;
        // Resting QX ask: shares, price, tick, escrow.
        uint64 askShares;
        uint64 askPrice;
        uint64 askTick;
        uint64 askEscrow;
    };

    struct OwnKey
    {
        id member;
        uint64 holdingId;
        bool operator==(const OwnKey& o) const { return member == o.member && holdingId == o.holdingId; }
        bool operator!=(const OwnKey& o) const { return member != o.member || holdingId != o.holdingId; }
    };

    struct Ownership
    {
        uint64 cost;
        uint128 payoutDebtX64;  // accumulator snapshot at last crystallisation
        uint64 claimable;
        // Seat locked from offer/sale while a cast SELL vote could double-count it.
        uint64 voteLockUntilTick;
    };

    // One ledger per dividend SOURCE (a paying contract or a paying token issuer),
    // shared by every holding of the asset that source pays on.
    struct SourceKey
    {
        id source;      // id(contractIndex,0,0,0) for QPOOL_SOURCE_CONTRACT, the issuer or declared
                         // dividendPayer for QPOOL_SOURCE_TOKEN
        uint64 kind;
        // TOKEN: the specific token's name, so two different tokens from the same
        // source/payer no longer collide into one ledger. CONTRACT: always 0 --
        // a contract index alone is already unambiguous (no "name" to disambiguate).
        uint64 assetName;
        bool operator==(const SourceKey& o) const { return source == o.source && kind == o.kind && assetName == o.assetName; }
        bool operator!=(const SourceKey& o) const { return source != o.source || kind != o.kind || assetName != o.assetName; }
    };

    struct SourceLedger
    {
        uint128 accX64;      // cumulative NET dividend per recognised share, x 2^64
        uint128 accruedX64;  // cumulative net moved into accX64 (QU x 2^64): the solvency ceiling
        uint128 creditedX64; // cumulative amount holdings have synced out of accX64 (never exceeds accruedX64)
        uint64 assetName;    // asset this source is bound to (0 if IPO-only, unsettled)
        uint64 holdings;
        uint64 recognized;   // R: sum(shares) over live holdings
        uint64 unsettled;    // IPO holdings not yet through SettleIpo (CONTRACT kind only)
        uint64 escrow;
        uint64 pendingQx;    // sum(pendingShares) over live QX-bid holdings (TOKEN or CONTRACT kind)
        // QX bids rest in PRIORITY order (qxHold = holding ids).
        // highest limit price first, ties broken by placement order (a new bid goes after equal prices).
        // QX fills highest-price-first; arrivals belong to bids in order (QxWaterfall).
        // pendingQx sums their pendingShares; a bid leaves at 0 (ApplyHolding).
        uint64 qxCount;
        Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> qxHold;
        // Resting asks of this ledger, lowest price first; askTotal sums their shares.
        uint64 askCount;
        Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> askHold;
        uint64 askTotal;
        // Escrow for shares the hook couldn't attribute; ResolveUnresolved splits it.
        uint64 unresolved;
        uint128 unresolvedRateX64;
        // TOKEN: the asset's real issuer (the key's source may be a declared payer). CONTRACT: NULL_ID.
        id issuer;
        // qxArrivals when this ledger's asks were last accounted (or its first ask rested): QX trades
        // filling them since then number at most qxArrivals - askArrivalMark (ReconcileLedgerAsks).
        uint64 askArrivalMark;
    };

    // Small bounded list of TOKEN-kind assetNames currently tracked for one
    // payer identity (the asset's issuer, or its declared dividendPayer
    // override). Lets POST_INCOMING_TRANSFER recognise a plain transfer from
    // that payer when it has exactly one token in flight, without ever
    // scanning the full (up to MAX_SOURCES) sources table. A payer with 2+
    // entries here can't be auto-attributed: its plain transfer from a wallet is
    // handed back (PayDividend names the token); one with 0 is any other arrival.
    struct PayerTokenNames
    {
        uint8 count;
        Array<uint64, QPOOL_MAX_TOKENS_PER_PAYER> names;
    };

    // Declared here (not by their bodies, further down) so earlier _locals
    // structs that reference them -- DepositHoldingAsset_locals, ApplyHolding_locals --
    // see a complete type.
    struct AddPayerAssetName_input { id payer; uint64 assetName; };
    typedef NoData AddPayerAssetName_output;
    struct RemovePayerAssetName_input { id payer; uint64 assetName; };
    typedef NoData RemovePayerAssetName_output;

    // A token's true identity -- issuer-registered, never an override. Keys
    // dividendPayerRegistry (see RegisterDividendPayer): one declared payer
    // per token, settable only by that token's own issuer, consulted once
    // whenever any acquisition path (DepositHoldingAsset, or Propose/Execute's
    // BUY_QX/BUY_QSWAP) creates a NEW holding of it. Replaces threading a
    // dividendPayer parameter through every such path individually.
    struct AssetKey
    {
        id issuer;
        uint64 assetName;
        bool operator==(const AssetKey& o) const { return issuer == o.issuer && assetName == o.assetName; }
        bool operator!=(const AssetKey& o) const { return issuer != o.issuer || assetName != o.assetName; }
    };
    // A token's declared payer counts only once the payer itself has accepted (RegisterDividendPayer).
    struct PayerEntry
    {
        id payer;
        uint64 accepted;     // 1 once the payer has confirmed it pays this token's dividends
    };
    struct ResolveDividendPayer_input { id issuer; uint64 assetName; };
    // NULL_ID: nothing registered -- callers already treat NULL_ID as "use the issuer".
    struct ResolveDividendPayer_output { id payer; };

    struct Proposal
    {
        uint64 poolId;
        uint32 kind;
        // SELL only: holding's incarnation at open time; else 0.
        uint32 holdingTag;
        id proposer;
        Asset asset;
        uint64 quAmount;    // QU to deploy or min proceeds; BUY_IPO's budget
        uint64 shares;      // shares to sell/buy; BUY_IPO: derived opening quantity
        uint64 price;       // QX limit price, or IPO opening price (not a cap)
        uint64 holdingId;   // target holding for sells / allocations
        uint64 yesWeight;
        uint64 noWeight;
        uint64 eligibleWeight; // weight snapshot when the vote opened
        uint64 openTick;
        uint64 status;
    };

    struct OfferKey
    {
        id seller;
        uint64 holdingId;
        bool operator==(const OfferKey& o) const { return seller == o.seller && holdingId == o.holdingId; }
        bool operator!=(const OfferKey& o) const { return seller != o.seller || holdingId != o.holdingId; }
    };

    struct Offer
    {
        uint64 costUnits; // cost basis offered for sale
        uint64 askPrice;  // QU demanded for the whole parcel
        uint64 poolId;    // pool whose offerCount quota this counts against
    };

    struct IpoPriceKey
    {
        uint64 ipoContractIndex;
        uint64 price;
        bool operator==(const IpoPriceKey& o) const { return ipoContractIndex == o.ipoContractIndex && price == o.price; }
        bool operator!=(const IpoPriceKey& o) const { return ipoContractIndex != o.ipoContractIndex || price != o.price; }
    };

    // Bid prices of one unsettled IPO holding; seatsAt is display-only.
    struct IpoBids
    {
        uint64 count;                                 // prices in the list: prices.get(0 .. count - 1)
        uint64 seats;                                 // sum of seatsAt over the list
        Array<uint64, QPOOL_MAX_IPO_BIDS> prices;
        Array<uint64, QPOOL_MAX_IPO_BIDS> seatsAt;
    };

    struct IpoTarget
    {
        uint64 ipoContractIndex; // 0 = free
        uint64 unsettled;
        uint64 bidEpoch;
        uint64 snapshotEpoch;    // epoch of the snapshot; 0 = not taken
        uint64 finalPrice;       // clearing price; 0 = IPO failed
        // QPOOL's seats in the book at the snapshot and their value at QPOOL's own bid prices.
        uint64 liveSeats;
        uint64 liveValue;
        // 1 once BEGIN_EPOCH has checked the snapshot against what actually happened (ReconcileIpoTarget).
        uint64 reconciled;
        // RESERVED for multi-IPO epochs (per-target refund attribution). Unused: always 0, never read, not in
        // any output. Room for per-target counters, so a later multi-IPO upgrade needs less migration (it may
        // still need more, e.g. a per-target refund escrow).
        uint64 reservedRefunded;   // refunds attributed to this target
        uint64 reservedScanSeats;  // QPOOL's seats in this target's book at the last scan
        uint64 reservedScanValue;  // their value at QPOOL's own bid prices
        uint64 reservedScanTick;   // tick of that scan
        uint64 reserved0;
        uint64 reserved1;
    };

    struct IpoSeat
    {
        uint64 shares; // seats won: one share each
        uint64 spent;  // what they cost: shares x finalPrice
    };

    // proposalId != slot: slots are reused, this key never collides.
    struct VoteKey
    {
        id voter;
        uint64 proposalId;
        bool operator==(const VoteKey& o) const { return voter == o.voter && proposalId == o.proposalId; }
        bool operator!=(const VoteKey& o) const { return voter != o.voter || proposalId != o.proposalId; }
    };

    // Lives from Vote until ReleaseVotes; tracks who said yes.
    struct VoteChoice
    {
        uint64 weight;   // QU or seat units the vote counts and locks
        uint64 approve;  // 1 = yes, 0 = no -- only YES is charged by a BUY
    };

    DEFINE_SHAREHOLDER_PROPOSAL_TYPES(QPOOL_SHAREHOLDER_PROPOSAL_SLOTS, QPOOL_CONTRACT_ASSET_NAME);

    struct StateData
    {
        Array<Pool, QPOOL_MAX_POOLS> pools;
        uint64 poolCount;

        // Flattened member roster: pool p owns [p * CONTRIBUTORS_PER_POOL, (p + 1) * CONTRIBUTORS_PER_POOL).
        Array<id, QPOOL_MAX_POOLS * QPOOL_MAX_CONTRIBUTORS_PER_POOL> members;

        HashMap<ContribKey, Contribution, QPOOL_MAX_CONTRIBUTIONS> contributions;
        // (member, poolId) -> 1 for permissioned pools; unused otherwise.
        HashMap<ContribKey, uint64, QPOOL_MAX_ADMITTED> admitted;
        Array<Holding, QPOOL_MAX_HOLDINGS> holdings;
        uint64 holdingCount;        // one more than the highest holding slot ever used
        // Lowest possibly-free holding slot; search starts here, O(1).
        uint64 holdingFreeHint;
        // Holdings ever created; low 32 bits become the next incarnation.
        uint64 holdingSerial;
        HashMap<OwnKey, Ownership, QPOOL_MAX_OWNERSHIP> ownership;
        Array<Proposal, QPOOL_MAX_PROPOSALS> poolProposals;
        uint64 proposalCount;
        HashMap<VoteKey, VoteChoice, QPOOL_MAX_VOTES> votes;
        HashMap<OfferKey, Offer, QPOOL_MAX_OFFERS> offers;
        // payer -> its asset ledger; never names a holding id.
        HashMap<SourceKey, SourceLedger, QPOOL_MAX_SOURCES> sources;
        // TOKEN-kind payer identity -> small list of assetNames tracked for them.
        // Lets an incoming plain transfer (no assetName available) be safely
        // auto-attributed when its sender has exactly one tracked token.
        HashMap<id, PayerTokenNames, QPOOL_MAX_SOURCES> payerAssetNames;
        // Asset -> its declared real dividend payer, settable only by that
        // asset's own issuer (RegisterDividendPayer). Absent means "the
        // issuer pays"; consulted once per NEW holding (DepositHoldingAsset,
        // or Propose/Execute's BUY_QX/BUY_QSWAP), never re-checked afterward.
        HashMap<AssetKey, PayerEntry, QPOOL_MAX_PAYER_DECLARATIONS> dividendPayerRegistry;
        // Registry: IPO share name -> contract index. Written by BEGIN_EPOCH only.
        HashMap<uint64, uint64, QPOOL_MAX_CONTRACT_NAMES> contractNames;
        // (target, price) -> bidding holding; a price belongs to one holding.
        HashMap<IpoPriceKey, uint64, QPOOL_MAX_IPO_PRICES> ipoPrices;
        // holding slot -> its live bid prices (see IpoBids).
        HashMap<uint64, IpoBids, QPOOL_MAX_IPO_HOLDINGS> ipoBids;
        Array<IpoTarget, QPOOL_MAX_IPO_TARGETS> ipoTargets;
        HashMap<IpoPriceKey, IpoSeat, QPOOL_MAX_IPO_SEATS> ipoSeats;
        uint64 dividendEscrowTotal; // sum of SourceLedger.escrow, for accounting checks
        uint64 totalUnownedSwept;   // escrow nobody could claim, moved to revenue when its source emptied

        uint64 totalContributed;
        uint64 totalDeployed;
        uint64 totalPayoutsDistributed;
        uint64 globalUnattributed;
        // QX transfers into QPOOL, lifetime: each QX trade that pays QPOOL is one (ask-fill fee bound).
        uint64 qxArrivals;
        // Pot of unattributed IPO refunds; SettleIpo draws its exact share.
        uint64 ipoRefundEscrow;
        uint64 totalIpoRefunded;
        // ipoRefundEscrow right after END_EPOCH's snapshot, and that epoch. Contracts with a lower index
        // run END_EPOCH after QPOOL and may still bid; their evictions and finishIPOs() refunds arrive
        // after this point, and BEGIN_EPOCH reconciles the snapshot with them (ReconcileIpoTarget).
        uint64 ipoSnapPot;
        uint64 ipoSnapEpoch;
        uint64 ipoReconcileChanged;    // snapshots corrected by the reconciliation, lifetime
        uint64 ipoReconcileFallbacks;  // snapshots that couldn't be checked and were kept as they were

        uint64 pendingRevenue;
        uint64 totalRevenue;
        // Sale fees revenue couldn't cover when they were paid (ChargeFailedSale); END_EPOCH repays it first.
        uint64 revenueDeficit;
        uint64 totalManagementFees;
        uint64 totalDistributedToShareholders;
        uint64 totalBurned;
        uint64 qpayBuyPot;           // QU set aside for the QPAY buy; not revenue, kept until a swap succeeds
        uint64 qpayUnburned;         // QPAY bought by END_EPOCH and not yet burned; retried next epoch
        uint64 totalQpayBought;
        uint64 totalQpayhubDeposited;
        uint64 totalQpaySpent;
        uint64 totalQpayBurned;
        uint64 totalQtreatDeposited;
        uint64 totalQdogeSpent;
        uint64 totalQdogeBought;
        uint64 totalQdogeBurned;
        uint64 qdogeUnburned;        // QDOGE bought by END_EPOCH and not yet burned; retried next epoch
        uint64 qdogeBuyPot;          // QU set aside for the QDOGE buy; not revenue, kept until a swap succeeds
        uint64 totalDevPaid;         // QU paid to the dev wallet
        // QSWAP pool reserves read by the last END_EPOCH, the reference for the next buy (BuyAndBurnOnQswap)
        uint64 qdogeRefQu; uint64 qdogeRefAsset; uint64 qdogeRefEpoch;
        uint64 qpayRefQu; uint64 qpayRefAsset; uint64 qpayRefEpoch;

        // ---- name registry: reverse direction, success queue, bookkeeping ----
        // index -> paired share name; 0 = none. Indices 1..QPOOL_KNOWN_CONTRACTS are embedded.
        Array<uint64, QPOOL_MAX_CONTRACT_INDEX + 1> indexNames;
        // Indices with a just-ended, full IPO book; drained by BEGIN_EPOCH.
        Array<uint64, QPOOL_NAME_QUEUE_CAP> nameQueue;
        Array<uint64, QPOOL_NAME_QUEUE_CAP> nameQueueFp;
        // Distinct bidders per queued book, for resolving fingerprint ties.
        Array<id, QPOOL_NAME_QUEUE_CAP * QPOOL_TIE_HOLDERS_MAX> tieHolderId;
        Array<uint64, QPOOL_NAME_QUEUE_CAP * QPOOL_TIE_HOLDERS_MAX> tieHolderSlots;
        Array<uint64, QPOOL_NAME_QUEUE_CAP> tieHolderCount;
        uint64 nameQueueLen;
        uint64 nameQueueEpoch;       // epoch of last queue fill; idempotent per epoch
        uint64 nameQueueOverflow;    // 1 = queue overflowed; next pairing refuses
        // Zero-issuer names that first appeared at the start of epochNewNamesEpoch (PairNames): only the
        // contracts whose IPO just finished add any. Count > QPOOL_NAME_QUEUE_CAP: not all known.
        Array<uint64, QPOOL_NAME_QUEUE_CAP> epochNewNames;
        uint64 epochNewNamesCount;
        uint64 epochNewNamesEpoch;
        uint64 nameBaselineDone;     // 1 once the first-run name baseline is recorded
        uint64 namePairEpoch;        // epoch of the last successful pairing; 0 = never
        uint64 namePaired;
        uint64 nameMismatches;       // epochs quarantined; nothing paired in them
        uint64 nameLastMismatchEpoch;   // last quarantine's epoch, new-names count, queued count
        uint64 nameLastMismatchNew;
        uint64 nameLastMismatchQueued;

        // ---- BEGIN_EPOCH automatic settlement ----
        uint64 autoSettleEpoch;      // epoch of the last pass; 0 = never
        uint64 autoSettleDone;       // holdings settled that pass
        uint64 autoSettleSkipped;    // holdings refused that pass
        uint64 autoSettleTotal;      // settled by all passes, lifetime
        uint64 autoSettleCursor;     // next pass's start slot in ipoBids

        // ---- resting QX sell orders, all ledgers ----
        uint64 restingAsks;

        // ---- resting QX buy orders, all ledgers ----
        uint64 restingBids;

        // ---- settings QPOOL's shareholders can vote on (QPOOL_SHAREHOLDER_VARIABLES) ----
        ProposalVotingT proposals;
        sint64 feeReserveTarget;     // 0: END_EPOCH refill target (start QPOOL_FEE_RESERVE_TARGET)
    };

    // Shareholder proposals and votes on the settings above: core's default implementation, except that
    // SetShareholderProposal also checks the votable range and SetShareholderVotes refuses non-voters
    // before touching state (it is free, so anyone could otherwise make QPOOL's state dirty every tick).
    typedef ProposalDataYesNo SetShareholderProposal_input;   // = ProposalDataT; spelled out for contract-verify
    typedef uint16 SetShareholderProposal_output;
    PUBLIC_PROCEDURE(SetShareholderProposal)
    {
        if (qpi.invocationReward() < QPOOL_SHAREHOLDER_PROPOSAL_FEE
            || (input.epoch
                && (input.type != ProposalTypes::VariableYesNo
                    || input.data.variableOptions.variable >= QPOOL_SHAREHOLDER_VARIABLES
                    || (input.data.variableOptions.variable == 0
                        && (input.data.variableOptions.value < QPOOL_VOTE_RESERVE_MIN || input.data.variableOptions.value > QPOOL_VOTE_RESERVE_MAX)))))
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output = INVALID_PROPOSAL_INDEX;
            return;
        }
        output = qpi(state.mut().proposals).setProposal(qpi.invocator(), input);
        if (output == INVALID_PROPOSAL_INDEX)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            return;
        }
        qpi.burn(QPOOL_SHAREHOLDER_PROPOSAL_FEE);
        if (qpi.invocationReward() > QPOOL_SHAREHOLDER_PROPOSAL_FEE)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_SHAREHOLDER_PROPOSAL_FEE);
        }
    }

    // The vote itself. Private, so its input can be core's ProposalMultiVoteDataV1: core's
    // IMPLEMENT_SET_SHAREHOLDER_VOTES calls it for votes cast by contracts, and CastShareholderVotes
    // (procedure 65535) for everyone else.
    typedef ProposalMultiVoteDataV1 SetShareholderVotes_input;
    typedef bit SetShareholderVotes_output;
    PRIVATE_PROCEDURE(SetShareholderVotes)
    {
        // Voting is free: any QU sent along goes back.
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        output = 0;
        if (qpi(state.get().proposals).voteIndex(qpi.invocator(), input.proposalIndex) == INVALID_VOTE_INDEX) return;
        output = qpi(state.mut().proposals).vote(qpi.invocator(), input);
    }

public:
    // Procedure 65535, the standard shareholder vote. Same layout as ProposalMultiVoteDataV1, spelled out in
    // types contract-verify allows as input.
    struct CastShareholderVotes_input
    {
        uint16 proposalIndex;
        uint16 proposalType;
        uint32 proposalTick;
        Array<sint64, 8> voteValues;
        Array<uint32, 8> voteCounts;
    };
    typedef bit CastShareholderVotes_output;
    struct CastShareholderVotes_locals { SetShareholderVotes_input vote; };
    PUBLIC_PROCEDURE_WITH_LOCALS(CastShareholderVotes)
    {
        locals.vote.proposalIndex = input.proposalIndex;
        locals.vote.proposalType = input.proposalType;
        locals.vote.proposalTick = input.proposalTick;
        locals.vote.voteValues = input.voteValues;
        locals.vote.voteCounts = input.voteCounts;
        CALL(SetShareholderVotes, locals.vote, output);
    }

    IMPLEMENT_GetShareholderProposal()
    IMPLEMENT_GetShareholderProposalIndices()
    IMPLEMENT_GetShareholderProposalFees(QPOOL_SHAREHOLDER_PROPOSAL_FEE)
    IMPLEMENT_GetShareholderVotes()
    IMPLEMENT_GetShareholderVotingResults()
    IMPLEMENT_SET_SHAREHOLDER_PROPOSAL()
    IMPLEMENT_SET_SHAREHOLDER_VOTES()

    // ======================== I/O structs ========================

    // ---- dividend-source helpers (private) ----
    // Each helper zeroes its own output first; CALL() doesn't.

    // payerIndex: Holding.payerIndex (contract shares that are not an IPO holding).
    struct SourceKeyOf_input { Asset asset; uint64 ipoContractIndex; uint64 payerIndex; id dividendPayer; };
    // contractIndex: the paying contract for a CONTRACT key, 0 for a TOKEN key.
    struct SourceKeyOf_output { SourceKey key; uint32 valid; uint64 contractIndex; };

    // Embedded mainnet table: index <-> asset name (0 = not listed).
    struct KnownContractName_input { uint64 index; };
    struct KnownContractName_output { uint64 name; };
    struct KnownContractIndex_input { uint64 name; };
    struct KnownContractIndex_output { uint64 index; };

    // Share name of contract index: embedded table (1..QPOOL_KNOWN_CONTRACTS) or registry.
    // source: 0 none, 1 table, 2 registry. Read-only, safe anywhere.
    struct NameOfIndex_input { uint64 index; };
    struct NameOfIndex_output { uint64 name; uint64 source; };
    struct NameOfIndex_locals { KnownContractName_input nIn; KnownContractName_output nOut; };

    // Pairing check (table + registry); safe anywhere, even mid-IPO-settlement.
    struct ContractPairKnown_input { uint64 index; uint64 assetName; };
    struct ContractPairKnown_output { uint32 returnCode; };
    struct ContractPairKnown_locals
    {
        KnownContractName_input nIn; KnownContractName_output nOut;
        KnownContractIndex_input iIn; KnownContractIndex_output iOut;
        uint64 mapped;
    };
    // Registration-time pairing check for existing (bought/deposited) shares.
    // IPO holdings register without a name, so nothing to check.
    struct CheckContractPair_input { uint64 index; uint64 assetName; };
    struct CheckContractPair_output { uint32 returnCode; };
    struct CheckContractPair_locals
    {
        ContractPairKnown_input kIn; ContractPairKnown_output kOut;
        sint64 phase;
    };

    // poolId/price only matter when qxBid=1: bid's pool and limit.
    struct CheckSource_input { Asset asset; uint64 ipoContractIndex; uint64 payerIndex; uint64 qxBid; uint64 poolId; uint64 price; id dividendPayer; };
    struct CheckSource_output { uint32 returnCode; };
    struct CheckSource_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        CheckContractPair_input pIn; CheckContractPair_output pOut;
        Holding o; uint64 i; uint64 cnt;
        PayerTokenNames list; uint64 listed;
    };

    struct SyncMath_input { Holding h; SourceLedger led; };
    struct SyncMath_output { uint128 ppc; uint128 snap; uint128 credited; };
    struct SyncMath_locals { uint128 credit; uint128 room; };

    // Read-only half of SyncHolding: holding after pulling its
    // ledger's accrual since last sync; changed=1 if the ledger moved.
    // Writes nothing, so a claim-preview can refuse without dirtying state.
    // key/led only meaningful when changed==1; credited is what synced out.
    struct SyncPreview_input { Holding h; };
    struct SyncPreview_output { Holding h; uint64 changed; uint128 credited; SourceKey key; SourceLedger led; };
    struct SyncPreview_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout;
        SyncMath_input mIn; SyncMath_output mOut;
    };

    struct SyncHolding_input { uint64 holdingId; Holding h; };
    struct SyncHolding_output { Holding h; };
    struct SyncHolding_locals
    {
        SyncPreview_input pIn; SyncPreview_output pOut;
    };

    struct RegisterHolding_input { Holding h; };
    struct RegisterHolding_output { Holding h; uint32 returnCode; };
    struct RegisterHolding_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led; uint64 found;
    };

    struct ApplyHolding_input
    {
        uint64 holdingId; Holding h;      // h: the caller's CURRENT copy; shares/pendingShares are the OLD values
        uint64 newShares; uint64 newPending;
        uint64 markSettled;               // IPO holding: SettleIpo has run
        uint64 claimEscrow;               // QX-bid holding that just recognised fills: take the source's escrow
        uint64 retire;                    // the holding leaves its source
    };
    struct ApplyHolding_output { Holding h; };
    struct ApplyHolding_locals
    {
        uint64 qi; uint64 qj; uint64 qfound; uint64 qamt; uint64 qtot;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        SyncHolding_input sIn; SyncHolding_output sOut;
        uint128 scaled;
        uint64 newShares; uint128 rem; uint64 remQu;
        RemovePayerAssetName_input rmIn; RemovePayerAssetName_output rmOut;
    };

    // assetName: ledger's bound asset (0 = unbound CONTRACT ledger, no win).
    // Input assetName is part of the ledger key for TOKEN sources (0 for CONTRACT).
    struct GetSource_input { id source; uint64 kind; uint64 assetName; };
    struct GetSource_output
    {
        uint32 found; uint64 assetName; uint64 holdings; uint64 recognized; uint64 unsettled;
        uint64 escrow; uint64 pendingQx; uint64 accHigh; uint64 accLow;
        uint64 qxCount; uint64 askCount; uint64 askTotal;   // resting bids listed, resting asks listed, the shares still to sell on the asks
        uint64 unresolved;                                   // escrow parked because QX could not be read (see ResolveUnresolved)
    };
    struct GetSource_locals { SourceKey key; SourceLedger led; };

    // ---- the table of IPO targets (private) ----
    // Where contract `index` sits in ipoTargets (found=1, row); else
    // hasFree=1 and `free` is the first open row. Read-only, O(MAX_IPO_TARGETS).
    struct IpoRowOf_input { uint64 index; };
    struct IpoRowOf_output { uint64 found; uint64 row; uint64 hasFree; uint64 free; };
    struct IpoRowOf_locals { uint64 i; IpoTarget r; };

    // ---- reconciling an IPO holding against the live book (private) ----
    // One pass over target's 676-slot book: QPOOL's slots at each
    // bid price (seatsNow), total (seats), and value at own prices.
    // Read-only, procedures only -- core read locks target's IPO state.
    // Caller must have checked the book's IPO window is open.
    struct IpoSeatsNow_input { uint64 ipoContractIndex; IpoBids bids; };
    struct IpoSeatsNow_output { Array<uint64, QPOOL_MAX_IPO_BIDS> seatsNow; uint64 seats; uint64 value; uint64 live; };
    struct IpoSeatsNow_locals { uint64 i; uint64 k; sint64 price; uint64 n; };

    // IPO snapshot of one target (found=0: no unsettled QPOOL bids).
    // If price!=0: seats won and cost (0 if nothing won).
    struct GetIpoTarget_input { uint64 ipoContractIndex; uint64 price; };
    struct GetIpoTarget_output
    {
        uint32 found; uint64 unsettled; uint64 bidEpoch; uint64 snapshotEpoch; uint64 finalPrice;
        uint64 seats; uint64 spent;
    };
    struct GetIpoTarget_locals { IpoRowOf_input rIn; IpoRowOf_output rOut; IpoTarget row; IpoPriceKey key; IpoSeat seat; };

    // What a rebid bot needs (off-chain book, on-chain accounting). found=0:
    // not an unsettled IPO holding. budget = freeFunds + atRisk.
    // seats = last-reconciled count, possibly stale.
    // freeFunds = ipoAvailable; refills via RebidIpo's reconcile, up to refundPot.
    // atRisk = budget still sitting in book, not moved back.
    // prices/seatsAt: the holding's own bid list.
    struct GetIpoBids_input { uint64 holdingId; };
    struct GetIpoBids_output
    {
        uint32 found; uint64 ipoContractIndex; uint64 budget; uint64 maxPrice; uint64 seats;
        uint64 freeFunds; uint64 atRisk; uint64 refundPot; uint64 count;
        Array<uint64, QPOOL_MAX_IPO_BIDS> prices;
        Array<uint64, QPOOL_MAX_IPO_BIDS> seatsAt;
    };
    struct GetIpoBids_locals { Holding h; IpoBids bids; };

    // Live (not last-reconciled) standing: re-scans the real 676-slot book
    // right now via IpoSeatsNow, the same computation RebidIpo/SettleHolding
    // use internally to self-correct -- but as a pure query, no transaction,
    // no fee. GetIpoBids's `seats`/`atRisk` can be stale the instant a later,
    // higher bid from anyone displaces this holding's slots; this answers
    // "what do I actually hold right now" without needing to submit a RebidIpo
    // just to find out. live=0 once the window has closed (ipoBidPrice stops
    // answering, or the IPO already settled) -- seats/value then fall back to
    // the holding's last-reconciled numbers, same as GetIpoBids.
    struct GetIpoLiveStanding_input { uint64 holdingId; };
    struct GetIpoLiveStanding_output { uint32 found; uint32 live; uint64 seats; uint64 value; };
    struct GetIpoLiveStanding_locals
    {
        Holding h; IpoBids bids; IpoSeatsNow_input snIn; IpoSeatsNow_output snOut;
    };

    // Read-only view of the contract share-name registry (function 10).
    // Global: pairEpoch = last BEGIN_EPOCH that paired a name (0=never).
    // paired = lifetime pairs. queueLength = END_EPOCH's unfilled queue.
    // queueEpoch/overflow = last queue fill epoch and its overflow flag.
    // baselineDone = 1 once the first BEGIN_EPOCH ran.
    // mismatches = count of quarantined epochs.
    // lastMismatch* = that quarantine's epoch, new names found, indices queued.
    // For `index`: name (table 1..QPOOL_KNOWN_CONTRACTS or registry, 0=none), nameSource 0/1/2.
    // For `assetName`: nameState 0=unknown, 1=embedded, 2=paired, 3=known-unpaired.
    struct GetNameRegistry_input { uint64 index; uint64 assetName; };
    struct GetNameRegistry_output
    {
        uint64 pairEpoch; uint64 paired; uint64 queueLength; uint64 queueEpoch; uint64 overflow; uint64 baselineDone;
        uint64 mismatches; uint64 lastMismatchEpoch; uint64 lastMismatchNew; uint64 lastMismatchQueued;
        uint64 name; uint64 nameSource;
        uint64 nameState; uint64 nameIndex;
    };
    struct GetNameRegistry_locals
    {
        NameOfIndex_input nxIn; NameOfIndex_output nxOut;
        KnownContractIndex_input kiIn; KnownContractIndex_output kiOut;
        uint64 mapped;
    };

    // All open seat offers of one pool (function 11; see OfferPosition/BuyPosition).
    // Always the pool's WHOLE book in one call -- bounded by its own
    // MAX_OFFERS_PER_POOL quota, so an indexer can loop pool ids instead of
    // replaying the transaction stream.
    // shares[i] is LIVE share count, the same value BuyPosition's expectedShares
    // needs, so callers can build a BuyPosition call straight from one row.
    struct GetPoolOffers_input { uint64 poolId; };
    struct GetPoolOffers_output
    {
        uint64 count;
        Array<id, QPOOL_MAX_OFFERS_PER_POOL> seller;
        Array<uint64, QPOOL_MAX_OFFERS_PER_POOL> holdingId;
        Array<uint64, QPOOL_MAX_OFFERS_PER_POOL> costUnits;
        Array<uint64, QPOOL_MAX_OFFERS_PER_POOL> askPrice;
        Array<uint64, QPOOL_MAX_OFFERS_PER_POOL> shares;
    };
    struct GetPoolOffers_locals
    {
        sint64 idx; uint64 steps; OfferKey k; Offer o; Holding h;
    };

    // ---- helpers of the immediate QX sale (KIND_SELL_QX) ----

    // What QX's visible bids would pay now for `shares` at >= `limitPrice`:
    // shares taken (sold), QU after QX's fee (net), and how many filled
    // QPOOL's own resting bids (ownTaken -- self to self, nothing leaves books).
    // Read-only; only the first AssetBidOrders window is read.
    // windowFull=1 if shares remain past it; caller then offers only `sold`.
    struct QxBidBook_input { Asset asset; uint64 limitPrice; uint64 shares; };
    struct QxBidBook_output { uint32 returnCode; uint64 sold; uint64 net; uint64 ownTaken; uint64 windowFull; };
    struct QxBidBook_locals
    {
        QX::Fees_input fIn; QX::Fees_output fOut;
        QX::AssetBidOrders_input bIn; QX::AssetBidOrders_output bOut;
        QX::AssetBidOrders_output::Order o;
        uint64 i; uint64 remaining; uint64 take; sint64 gross; sint64 fee; sint64 tradeFee;
    };

    // Shares of `asset` QPOOL still has resting on an ask at `price` (reads QX).
    // `total` is resting at ALL prices -- shares QX reserves away
    // from AddToAskOrder/TransferShareManagementRights, which only take unreserved shares.
    struct QxAskRest_input { Asset asset; uint64 price; };
    struct QxAskRest_output { uint32 returnCode; uint64 rest; uint64 total; };
    struct QxAskRest_locals
    {
        QX::EntityAskOrders_input aIn; QX::EntityAskOrders_output aOut;
        QX::EntityAskOrders_output::Order o;
        uint64 i; uint64 page; uint64 done;
    };

    // Mirror for BIDS: shares QX still lists on QPOOL's resting bids
    // (`rest` at `price`, `total` at all prices). QX decides what's filled.
    // A full 256-order window can't be trusted past its edge; reports EXTERNAL_CALL.
    struct QxBidRest_input { Asset asset; };
    struct QxBidRest_output { uint32 returnCode; uint64 total; };
    struct QxBidRest_locals
    {
        QX::EntityBidOrders_input bIn; QX::EntityBidOrders_output bOut;
        QX::EntityBidOrders_output::Order o;
        uint64 i; uint64 page; uint64 done;
    };

    // Credits sale proceeds to ONE holding that sold, after mgmt fee.
    struct CreditProceeds_input { uint64 holdingId; Holding h; uint64 received; };
    struct CreditProceeds_output { Holding h; uint64 net; };
    struct CreditProceeds_locals { uint128 scaled; uint64 fee; };

    // Restores globalUnattributed to its pre-call value (see UnparkArrivals).
    struct UnparkArrivals_input { uint64 before; };
    typedef NoData UnparkArrivals_output;

    // Charges what a sale that sold nothing cost to revenue (see ChargeFailedSale).
    struct ChargeFailedSale_input { uint64 balBefore; };
    typedef NoData ChargeFailedSale_output;
    struct ChargeFailedSale_locals { Entity ent; uint64 balAfter; uint64 charged; uint64 fromRevenue; };

    // ---- helpers of the BUY refund accounting (BUY_QX and BUY_QSWAP) ----

    // QU refunded by QX/QSWAP: smaller of two independent measures, never over-claimed.
    struct BuyRefund_input { uint64 assigned; uint64 balBefore; uint64 gaBefore; };
    struct BuyRefund_output { uint64 refund; };
    struct BuyRefund_locals { Entity ent; uint64 balAfter; uint64 viaBalance; uint64 viaHook; };

    // Removes a refund from globalUnattributed after it's claimed.
    struct TakeBackRefund_input { uint64 amount; };
    typedef NoData TakeBackRefund_output;

    // ---- resting QX bids: NoteQxBid inserts, QxWaterfall allocates fills ----
    struct NoteQxBid_input { uint64 holdingId; Asset asset; uint64 payerIndex; uint64 price; id dividendPayer; };
    typedef NoData NoteQxBid_output;
    struct NoteQxBid_locals { SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led; Holding o; uint64 pos; uint64 i; };
    struct QxWaterfall_input { SourceLedger led; uint64 unrec; };
    struct QxWaterfall_output { Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> alloc; };
    struct QxWaterfall_locals { Holding o; uint64 i; uint64 left; uint64 take; };
    // Same for asks: sold shares go to askHold, lowest price first.
    struct QxAskWaterfall_input { SourceLedger led; uint64 sold; };
    struct QxAskWaterfall_output { Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> alloc; };
    struct QxAskWaterfall_locals { Holding o; uint64 i; uint64 left; uint64 take; };
    struct ApplyAsk_input { uint64 holdingId; uint64 newAsk; uint64 price; };
    typedef NoData ApplyAsk_output;
    struct ApplyAsk_locals
    {
        Holding h; Holding o; SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        uint64 old; uint64 pos; uint64 i; uint64 j; uint64 found;
    };
    // Resting-bid fills: pending minus what QX still lists. ok=0 if unreadable.
    struct BidFills_input { Asset asset; SourceLedger led; };
    struct BidFills_output { uint64 ok; uint64 fills; };
    struct BidFills_locals
    {
        QxBidRest_input rb; QxBidRest_output rbo; QxAskRest_input ra; QxAskRest_output rao;
        sint64 held; uint64 cap; uint64 unsold; uint64 fills;
    };
    struct ReconcileLedgerQx_input { Asset asset; uint64 payerIndex; uint64 useUnrec; uint64 unrec; id dividendPayer; };
    typedef NoData ReconcileLedgerQx_output;
    struct ReconcileLedgerQx_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        QxWaterfall_input wIn; QxWaterfall_output wOut;
        BidFills_input bfIn; BidFills_output bfOut;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        Holding o; Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> ids; Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> al;
        uint64 n; uint64 i; uint64 u;
    };
    // Worth of n parked shares at the escrow rate.
    struct ParkWorth_input { uint128 rate; uint64 n; };
    struct ParkWorth_output { uint64 qu; };
    // Splits parked escrow against QX's actual books.
    struct ResolveUnresolved_input { Asset asset; uint64 payerIndex; id dividendPayer; };
    typedef NoData ResolveUnresolved_output;
    struct ResolveUnresolved_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        BidFills_input bfIn; BidFills_output bfOut; QxAskRest_input ra; QxAskRest_output rao;
        Holding hq; uint128 scaled;
        ParkWorth_input pwIn; ParkWorth_output pwOut;
        uint64 slice; uint64 fillU; uint64 askU; uint64 bidPart; uint64 askPart; uint64 restPart; uint64 bidGiven; uint64 askGiven;
        uint64 qk; uint64 qhid; uint64 qleft; uint64 qtake; uint64 qpart; uint64 qgiven; uint64 qfirst; uint64 qfirstId;
    };
    // Credits a ledger's sold asks.
    struct ReconcileLedgerAsks_input { Asset asset; uint64 payerIndex; id dividendPayer; };
    typedef NoData ReconcileLedgerAsks_output;
    struct ReconcileLedgerAsks_locals
    {
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        QxAskWaterfall_input wIn; QxAskWaterfall_output wOut;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        Holding o; Holding o2; Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> ids; Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> al;
        ApplyAsk_input aaIn; ApplyAsk_output aaOut; CreditProceeds_input crIn; CreditProceeds_output crOut;
        QX::Fees_input fIn; QX::Fees_output fOut;
        Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> gross; Array<uint64, QPOOL_MAX_QX_ORDERS_PER_LEDGER> give;
        uint64 n; uint64 i; uint64 u;
        uint64 tradeFee; uint64 lv; uint64 j; uint64 lg; uint64 lfee; uint64 lnet; uint64 lgiven; uint64 lfirst; uint64 lfirstSet; uint64 part; uint64 endLevel;
        uint64 potLeft; uint64 takeFromPot; uint64 hid;
        uint64 levels; uint64 arrivals; uint64 trades; uint64 extraLeft; uint64 ls; uint64 e;
        QxAskRest_input restIn; QxAskRest_output restOut;
    };

    // Ledger escrow for a holding, unsynced. forSale=1 excludes resting-ask escrow.
    struct HoldingEscrow_input { Asset asset; uint64 ipoContractIndex; uint64 payerIndex; uint64 forSale; uint64 holdingId; id dividendPayer; };
    struct HoldingEscrow_output { uint64 escrow; };
    struct HoldingEscrow_locals { SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led; Holding o; uint64 i; uint64 earmarked; };

    // ---- roster membership: one Contribution record = one member ----
    // isNew: not a member yet. full: new member, no roster room.
    struct JoinCheck_input { uint64 poolId; id member; };
    struct JoinCheck_output { uint64 isNew; uint64 full; };
    struct JoinCheck_locals { ContribKey key; };

    // fee charged only on real joins; pool is the fresh, persisted copy.
    struct EnsureMember_input { uint64 poolId; id member; uint64 fee; };
    struct EnsureMember_output { uint32 returnCode; Pool pool; };
    struct EnsureMember_locals { ContribKey key; Contribution c; Pool pool; };

    // ---- end of a vote: deletes rows, lifts locks, exactly once each ----
    // which: 0 = every row, 1 = NO rows only (YES rows wait for Execute).
    struct ReleaseVotes_input { uint64 slot; uint64 poolId; uint64 kind; uint64 openTick; uint64 which; };
    typedef NoData ReleaseVotes_output;
    struct ReleaseVotes_locals
    {
        Pool pool; uint64 base; uint64 j; uint64 voteEnd; uint64 released;
        VoteKey vk; VoteChoice v; ContribKey ck; Contribution c;
    };

    struct CreatePool_input { uint64 poolName; uint64 permissioned; };
    struct CreatePool_output { uint32 returnCode; uint64 poolId; };
    struct CreatePool_locals { Pool pool; uint64 i; uint64 freeSlot; };

    struct Contribute_input { uint64 poolId; };
    struct Contribute_output { uint32 returnCode; uint64 uncommitted; };
    struct Contribute_locals
    {
        Pool pool; ContribKey key; Contribution c; uint64 amount; uint64 joinFee;
        JoinCheck_input jcIn; JoinCheck_output jcOut;
        EnsureMember_input emIn; EnsureMember_output emOut;
    };

    // Becomes a member for exactly JOIN_FEE; no contribution required or accepted.
    struct JoinPool_input { uint64 poolId; };
    struct JoinPool_output { uint32 returnCode; };
    struct JoinPool_locals
    {
        Pool pool; ContribKey key;
        JoinCheck_input jcIn; JoinCheck_output jcOut;
        EnsureMember_input emIn; EnsureMember_output emOut;
    };

    struct WithdrawUncommitted_input { uint64 poolId; uint64 amount; };
    struct WithdrawUncommitted_output { uint32 returnCode; uint64 withdrawn; };
    struct WithdrawUncommitted_locals { Pool pool; ContribKey key; Contribution c; uint64 available; uint64 locked; uint64 totalBefore; };

    struct SetAdmission_input { uint64 poolId; id member; uint64 allowed; };
    struct SetAdmission_output { uint32 returnCode; };
    struct SetAdmission_locals { Pool pool; ContribKey key; };

    // ---- operators: the creator and the admins the creator named ----
    struct IsPoolOperator_input { Pool pool; id who; };
    struct IsPoolOperator_output { uint32 yes; };

    // SetPoolAdmins: creator replaces up to 3 admins (NULL_ID clears slot).
    struct SetPoolAdmins_input { uint64 poolId; id admin0; id admin1; id admin2; };
    struct SetPoolAdmins_output { uint32 returnCode; };
    struct SetPoolAdmins_locals { Pool pool; };

    struct SetPermissioned_input { uint64 poolId; uint64 permissioned; };
    struct SetPermissioned_output { uint32 returnCode; };
    struct SetPermissioned_locals { Pool pool; };

    // Closes a pool nobody ever joined; the slot can be reused. Creator only.
    struct CloseEmptyPool_input { uint64 poolId; };
    struct CloseEmptyPool_output { uint32 returnCode; };
    struct CloseEmptyPool_locals { Pool pool; Pool blank; };

    // BUY_IPO: asset must be {NULL_ID,0}; holdingId=target index; quAmount=budget; price=opening bid.
    struct Propose_input
    {
        uint64 poolId; uint64 kind; Asset asset;
        uint64 quAmount; uint64 shares; uint64 price; uint64 holdingId;
    };
    struct Propose_output { uint32 returnCode; uint64 proposalId; };
    struct Propose_locals
    {
        Pool pool; ContribKey key; Contribution c; Proposal p; Holding h;
        uint64 i; uint64 weight; uint64 slotStatus;
        uint64 contractShares; IpoPriceKey ipoKey;
        CheckSource_input srcIn; CheckSource_output srcOut;
        ReleaseVotes_input rvIn; ReleaseVotes_output rvOut;
        IpoRowOf_input rowIn; IpoRowOf_output rowOut;
        ResolveDividendPayer_input rdpIn; ResolveDividendPayer_output rdpOut;
    };

    struct Vote_input { uint64 proposalId; uint64 approve; };
    struct Vote_output { uint32 returnCode; uint64 weight; };
    struct Vote_locals
    {
        Proposal p; VoteKey vk; ContribKey ck; Contribution c;
        OwnKey ok; Ownership own; uint64 weight; uint64 end; Holding h; Pool pool;
    };

    struct Tally_input { uint64 proposalId; };
    struct Tally_output { uint32 returnCode; uint64 status; };
    struct Tally_locals
    {
        Proposal p; uint64 quorum; uint64 cast;
        ReleaseVotes_input rvIn; ReleaseVotes_output rvOut;
    };

    struct Execute_input { uint64 proposalId; };
    // sold: shares that left (SELL). refunded: QU QX/QSWAP handed back (BUY).
    struct Execute_output { uint32 returnCode; uint64 holdingId; uint64 acquired; uint64 proceeds; uint64 sold; uint64 refunded; };
    struct Execute_locals
    {
        IsPoolOperator_input opIn; IsPoolOperator_output opOut;
        Proposal p; Pool pool; Holding h; ContribKey ck; Contribution c;
        OwnKey ok; Ownership own;
        VoteKey vk; VoteChoice voteChoice;
        uint64 i; uint64 base; uint64 share; uint64 assigned; uint64 remaining;
        uint64 newHoldingId; uint64 serial; uint64 filled; uint64 sold; uint64 payerIdx;
        Entity ent; uint64 balBefore; uint64 balAfter; uint64 received;
        sint64 rel; sint64 heldBefore; sint64 heldAfter; sint64 ipoResult; sint64 alreadyManaged; sint64 ipoMinPrice;
        sint64 managedBySelf;
        CheckSource_input srcIn; CheckSource_output srcOut;
        RegisterHolding_input regIn; RegisterHolding_output regOut;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        ResolveDividendPayer_input rdpIn; ResolveDividendPayer_output rdpOut; id resolvedPayer;
        AddPayerAssetName_input addIn; AddPayerAssetName_output addOut;
        // Per-member buy-in; written only after the buy succeeds.
        Array<uint64, QPOOL_MAX_CONTRIBUTORS_PER_POOL> memberShare;
        // Member costs after a partial refund; filled only if any came back.
        Array<uint64, QPOOL_MAX_CONTRIBUTORS_PER_POOL> memberCost;
        BuyRefund_input refIn; BuyRefund_output refOut;
        TakeBackRefund_input tbIn; TakeBackRefund_output tbOut;
        NoteQxBid_input nqIn; NoteQxBid_output nqOut;
        SourceKeyOf_input pkIn; SourceKeyOf_output pkOut; SourceLedger pLed; uint64 u0;
        ReconcileLedgerQx_input rlIn; ReconcileLedgerQx_output rlOut;
        HoldingEscrow_input escIn; HoldingEscrow_output escOut;
        uint64 refund; uint64 spent; uint64 prefix; uint64 cum; uint64 prevCum;
        QSWAP::SwapExactQuForAsset_input swapBuyIn; QSWAP::SwapExactQuForAsset_output swapBuyOut;
        QSWAP::SwapExactAssetForQu_input swapSellIn; QSWAP::SwapExactAssetForQu_output swapSellOut;
        QX::AddToBidOrder_input qxBidIn; QX::AddToBidOrder_output qxBidOut;
        // Named by the contract CALLED, not the transfer's destination.
        QX::TransferShareManagementRights_input xferToQswapIn;
        QX::TransferShareManagementRights_output xferToQswapOut;
        // SELL_QX; same naming rule: named by contract called.
        QSWAP::TransferShareManagementRights_input xferToQxIn;
        QSWAP::TransferShareManagementRights_output xferToQxOut;
        QX::AddToAskOrder_input qxAskIn; QX::AddToAskOrder_output qxAskOut;
        QX::RemoveFromAskOrder_input qxRemIn; QX::RemoveFromAskOrder_output qxRemOut;
        QxBidBook_input bookIn; QxBidBook_output bookOut;
        QxAskRest_input restIn; QxAskRest_output restOut;
        // Ask reconcile, bid fills, pool's ask-side slot count.
        ReconcileLedgerAsks_input raIn; ReconcileLedgerAsks_output raOut; BidFills_input bfIn; BidFills_output bfOut; Holding ho; uint64 cntSlots;
        CreditProceeds_input crIn; CreditProceeds_output crOut;
        UnparkArrivals_input unpIn; UnparkArrivals_output unpOut;
        ChargeFailedSale_input cfIn; ChargeFailedSale_output cfOut;
        sint64 managedQx; sint64 heldQxBefore; sint64 heldQxAfter;
        uint64 fromSelf; uint64 fromQswap; uint64 costs; uint64 rest; uint64 gaBefore;
        uint64 placed; uint64 cancelFailed; uint64 askShares; uint64 soldByHeld; uint32 code;
        // SELL_QX_LIMIT: resting part, QX's asks before the call.
        uint64 resting; uint64 keep; uint64 restBeforeP; uint64 reservedAll; ApplyAsk_input aaIn; ApplyAsk_output aaOut;
        IpoPriceKey ipoKey; uint64 overspent;
        // BUY_IPO target row and holding's bid list.
        IpoRowOf_input rowIn; IpoRowOf_output rowOut; IpoTarget row; uint64 rowIdx; IpoBids bids;
        // BUY sizing: funded amount, order size, scaled minimum-out.
        uint64 yesSum; uint64 quantity; uint64 minOut; uint64 yesCount; uint64 created;
        ReleaseVotes_input rvIn; ReleaseVotes_output rvOut;
    };

    // One seat's claim, shared by ClaimPayout and ClaimPayoutFor. Pays `owner`, never the caller.
    // cleanupOnly: refuse (WRONG_STATUS, nothing written) unless the seat is worthless and its row goes.
    struct ClaimSeat_input { id owner; uint64 holdingId; uint64 cleanupOnly; };
    struct ClaimSeat_output { uint32 returnCode; uint64 paid; };
    struct ClaimSeat_locals
    {
        Holding h; Holding blank; Pool pool; OwnKey ok; Ownership own; OfferKey fk; uint128 pending; uint64 owed;
        uint64 retired; uint64 offerDropped;
        SyncPreview_input pvIn; SyncPreview_output pvOut;
        SyncHolding_input syIn; SyncHolding_output syOut;
    };

    struct ClaimPayout_input { uint64 holdingId; };
    struct ClaimPayout_output { uint32 returnCode; uint64 paid; };
    struct ClaimPayout_locals { ClaimSeat_input csIn; ClaimSeat_output csOut; };

    // Anyone may close another member's worthless seat (retired holding, or cost 0); what it is owed goes
    // to the owner. Frees the slots a member who never claims would hold forever.
    struct ClaimPayoutFor_input { id owner; uint64 holdingId; };
    struct ClaimPayoutFor_output { uint32 returnCode; uint64 paid; };
    struct ClaimPayoutFor_locals { ClaimSeat_input csIn; ClaimSeat_output csOut; };

    struct OfferPosition_input { uint64 holdingId; uint64 costUnits; uint64 askPrice; };
    struct OfferPosition_output { uint32 returnCode; };
    struct OfferPosition_locals { OwnKey ok; Ownership own; OfferKey fk; Offer f; Holding h; Pool pool; uint64 isNew; };

    // Multiplies a holding's costBasis and every member's cost (+ the shared
    // payoutPerCostX64 accumulator and each member's own debt snapshot,
    // inversely, so nobody's actual accrued dividend changes) by `factor`.
    // 10/20 and 1000/2000 are the same real stake -- value-neutral, so any
    // current holder of this holding may call it, not just the creator.
    struct RescaleHolding_input { uint64 holdingId; uint64 factor; };
    struct RescaleHolding_output { uint32 returnCode; uint64 newCostBasis; };
    struct RescaleHolding_locals { Holding h; OwnKey ok; Ownership own; OfferKey fk; uint64 i; uint64 base; Pool pool; uint64 added; };

    struct CancelOffer_input { uint64 holdingId; };
    struct CancelOffer_output { uint32 returnCode; };
    struct CancelOffer_locals { OfferKey fk; Offer f; Pool pool; };

    // expectedCostUnits/expectedShares must match the live offer exactly.
    struct BuyPosition_input { uint64 holdingId; id seller; uint64 expectedCostUnits; uint64 expectedShares; };
    struct BuyPosition_output { uint32 returnCode; uint64 costUnitsBought; };
    struct BuyPosition_locals
    {
        Holding h; Pool pool; OfferKey fk; Offer f;
        OwnKey sellerKey; Ownership sellerOwn; OwnKey buyerKey; Ownership buyerOwn;
        uint128 pending; uint64 buyerExisted; uint64 sellerDropped;
        ContribKey admitKey; uint64 fee; uint64 joinFee;
        SyncHolding_input syIn; SyncHolding_output syOut;
        HoldingEscrow_input escIn; HoldingEscrow_output escOut;
        JoinCheck_input jcIn; JoinCheck_output jcOut;
        EnsureMember_input emIn; EnsureMember_output emOut;
    };

    struct ReconcileHolding_input { uint64 holdingId; };
    struct ReconcileHolding_output { uint32 returnCode; uint64 shares; uint64 pendingShares; uint64 askShares; };
    struct ReconcileHolding_locals
    {
        Holding h;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        ReconcileLedgerQx_input rlIn; ReconcileLedgerQx_output rlOut;
        ReconcileLedgerAsks_input raIn; ReconcileLedgerAsks_output raOut;
        ResolveUnresolved_input rsIn; ResolveUnresolved_output rsOut;
    };

    // RebidIpo: operator-only further bid, bounded by free funds + balance.
    //   bidQuantity     slots bid for (defaulted if quantity was 0)
    //   bidsRegistered  slots the core actually seated
    //   seatsBefore     slots held before this bid
    //   freed           QU moved at-risk -> free by the reconcile
    //   atRisk/available/livePrices  holding state after the call
    struct RebidIpo_input { uint64 holdingId; uint64 price; uint64 quantity; };
    struct RebidIpo_output
    {
        uint32 returnCode; uint64 bidsRegistered; uint64 seatsBefore; uint64 freed; uint64 atRisk; uint64 available; uint64 livePrices;
        uint64 bidQuantity;
    };
    struct RebidIpo_locals
    {
        Pool pool; IsPoolOperator_input opIn; IsPoolOperator_output opOut;
        Holding h; IpoBids bids; IpoBids nb; IpoPriceKey key; IpoTarget row;
        IpoRowOf_input rowIn; IpoRowOf_output rowOut;
        IpoSeatsNow_input snIn; IpoSeatsNow_output snOut;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        Entity ent; uint64 balBefore; uint64 balAfter; uint64 overspent;
        sint64 minPrice; sint64 ipoResult;
        uint64 maxFunds; uint64 shouldBe; uint64 freed; uint64 drawn; uint64 avail; uint64 quantity; uint64 cost;
        uint64 k; uint64 n; uint64 atRisk; uint64 sureValue; uint64 owner; uint64 reuse; uint64 listed; uint64 floorPrice; uint64 added;
    };

    struct DepositHoldingAsset_input
    {
        uint64 poolId; Asset asset; uint64 amount; uint64 seatUnits;
        // Contract shares only: paying contract's index; 0 for everything else.
        uint64 contractIndex;
    };
    struct DepositHoldingAsset_output { uint32 returnCode; uint64 holdingId; };
    struct DepositHoldingAsset_locals
    {
        Pool pool; Holding h; OwnKey ok; Ownership own;
        uint64 newHoldingId; uint64 serial;
        sint64 managed; sint64 xfer;
        CheckSource_input srcIn; CheckSource_output srcOut;
        RegisterHolding_input regIn; RegisterHolding_output regOut;
        JoinCheck_input jcIn; JoinCheck_output jcOut;
        EnsureMember_input emIn; EnsureMember_output emOut;
        AddPayerAssetName_input addIn; AddPayerAssetName_output addOut; id effectivePayer;
        ResolveDividendPayer_input rdpIn; ResolveDividendPayer_output rdpOut; id resolvedPayer;
    };

    // Reclaims shares a refused deposit left under QPOOL's management.
    struct ReleaseManagedShares_input { Asset asset; uint64 amount; uint64 destinationIndex; };
    struct ReleaseManagedShares_output { uint32 returnCode; uint64 released; uint64 feePaid; uint64 requiredFee; };
    struct ReleaseManagedShares_locals { sint64 managed; sint64 rel; };

    // One IPO holding's settlement; same logic for SettleIpo and BEGIN_EPOCH.
    struct SettleHolding_input { uint64 holdingId; };
    struct SettleHolding_output { uint32 returnCode; uint64 shares; uint64 returnedToMembers; };
    struct SettleHolding_locals
    {
        Holding h; Pool pool; ContribKey ck; Contribution c; OwnKey ok; Ownership own;
        uint64 i; uint64 base; uint64 refundEach; uint64 returned; uint64 leftover;
        uint64 fromIpo; uint64 draw; uint64 potUse; uint64 prefix; uint64 cum; uint64 prevCum;
        sint64 held;
        uint128 pending; OfferKey fk;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        NameOfIndex_input nameIn; NameOfIndex_output nameOut;
        uint64 myShare; IpoPriceKey ipoKey; IpoSeat seat;
        IpoRowOf_input rowIn; IpoRowOf_output rowOut; IpoTarget row; uint64 rowIdx;
        IpoBids bids; uint64 j; uint64 seatsWon; uint64 spentOnSeats; uint64 valueOfSeats;
        uint64 dropped; uint64 offersDropped; uint64 freed;      // rows/offers removed; whether the slot freed
    };
    struct SettleIpo_input { uint64 holdingId; };
    struct SettleIpo_output { uint32 returnCode; uint64 shares; uint64 returnedToMembers; };
    struct SettleIpo_locals { SettleHolding_input sIn; SettleHolding_output sOut; };

    struct GetPool_input { uint64 poolId; };
    struct GetPool_output
    {
        uint32 found; id creator; uint64 poolName; uint64 uncommittedTotal;
        uint64 committedTotal; uint64 contributorCount; uint64 holdingCount;
        uint64 permissioned;
        uint64 offerCount; uint64 admittedCount; uint64 ownershipRows; uint64 depositCount; uint64 ipoHoldings;
        id admin0; id admin1; id admin2;      // admins the creator named; with the creator, the pool's operators
    };
    struct GetPool_locals { Pool pool; };

    struct GetMember_input { uint64 poolId; id member; };
    // locked: uncommitted QU backing live votes; 0 once expired.
    struct GetMember_output { uint32 found; uint64 uncommitted; uint64 committed; uint64 locked; };
    struct GetMember_locals { ContribKey key; Contribution c; };

    struct GetHolding_input { uint64 holdingId; };
    // assetName is 0 until the IPO holding is settled (or if it won nothing).
    struct GetHolding_output
    {
        uint32 found; uint64 poolId; id issuer; uint64 assetName;
        uint64 shares; uint64 costBasis; uint64 totalPayouts;
        uint64 pendingShares; uint64 ipoContractIndex; uint64 active;
        uint64 ipoMaxPrice; uint64 ipoAtRisk; uint64 ipoAvailable;
        uint64 deposited;
        uint64 ipoSettled; uint64 sourceEscrow;
        uint64 payerIndex;
        uint64 rows;      // seat rows that exist for the holding
        uint64 qxBidPrice; uint64 qxBidTick;   // resting QX order's price and tick; 0 if none
        uint64 askShares;                       // shares on a resting QX sell
        uint64 askPrice; uint64 askTick;        // that sell's price and tick; 0 if none
    };
    struct GetHolding_locals
    {
        Holding h; SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        SyncMath_input mIn; SyncMath_output mOut;
    };

    struct GetPosition_input { uint64 holdingId; id member; };
    struct GetPosition_output
    {
        uint32 found; uint64 cost; uint64 costBasis; uint64 owed;
        uint64 offeredCostUnits; uint64 askPrice;
        uint64 offeredShares;       // live shares while an offer exists; 0 without one
        uint64 voteLockUntilTick;   // seat locked from sale until this tick
        uint64 holdingAskShares;    // shares on a resting QX sell, separate from offeredShares
    };
    struct GetPosition_locals
    {
        Holding h; OwnKey ok; Ownership own; OfferKey fk; Offer f; uint128 pending;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SyncMath_input mIn; SyncMath_output mOut;
    };

    struct GetProposal_input { uint64 proposalId; };
    struct GetProposal_output
    {
        uint32 found; uint64 poolId; uint64 kind; id proposer;
        id issuer; uint64 assetName; uint64 quAmount; uint64 shares; uint64 price;
        uint64 holdingId; uint64 yesWeight; uint64 noWeight; uint64 eligibleWeight;
        uint64 openTick; uint64 status;
    };
    struct GetProposal_locals { Proposal p; };

    typedef NoData GetStats_input;
    struct GetStats_output
    {
        uint64 poolCount; uint64 holdingCount; uint64 proposalCount;
        uint64 totalContributed; uint64 totalDeployed; uint64 totalPayoutsDistributed;
        uint64 globalUnattributed;
        uint64 ipoRefundEscrow; uint64 totalIpoRefunded;
        uint64 pendingRevenue; uint64 totalRevenue; uint64 totalManagementFees;
        uint64 totalDistributedToShareholders; uint64 totalBurned;
        uint64 dividendEscrowTotal; uint64 totalUnownedSwept;
        uint64 qpayBuyPot; uint64 qpayUnburned; uint64 totalQpayhubDeposited; uint64 totalQpaySpent; uint64 totalQpayBurned;
        // readyUnsettled: IPO holdings ready but not settled; call SettleIpo if nonzero.
        uint64 readyUnsettled; uint64 autoSettleEpoch; uint64 autoSettleDone; uint64 autoSettleSkipped; uint64 autoSettleTotal;
        uint64 restingAsks;      // resting sell orders, all ledgers
        uint64 restingBids;      // resting buy orders, all ledgers
        uint64 totalQtreatDeposited; uint64 totalQdogeSpent; uint64 totalQdogeBought; uint64 totalQdogeBurned;
        uint64 revenueDeficit;   // sale fees revenue couldn't cover yet; repaid before revenue is paid out
        uint64 ipoReconcileChanged; uint64 ipoReconcileFallbacks;
        uint64 qdogeBuyPot; uint64 totalDevPaid; uint64 totalQpayBought;
        // the setting shareholders can vote on, as it stands now
        sint64 feeReserveTarget;
    };
    struct GetStats_locals { IpoTarget row; uint64 t; };

    // ======================== Functions ========================

    // ======================== Dividend source helpers ========================
    // One ledger per payer, not holding; holdings can share asset.
    // Payer names no holding id.
    // Hook is O(1): a per-share accumulator; SyncHolding pulls each slice.
    // Mixed CONTRACT ledgers: bought/deposited shares may only join once every
    // IPO holding has settled (else they'd steal pre-arrival dividends).
    // LAZY-SYNC RULE: any path touching shares/pendingShares/costBasis/payoutPerCostX64
    // must call SyncHolding or ApplyHolding first, keep returned Holding.
    // Never call numberOfShares from the hook or PUBLIC_FUNCTION (deadlock).

    // valid=0 when no source; contractIndex is the paying contract.
    PRIVATE_FUNCTION(ParkWorth)
    {
        output.qu = sadd(smul(input.rate.high, input.n), ((uint128)input.rate.low * (uint128)input.n).high);
    }

    PRIVATE_FUNCTION(SourceKeyOf)
    {
        output.valid = 0;
        output.contractIndex = 0;
        if (input.ipoContractIndex != 0 || input.payerIndex != 0)
        {
            if (input.asset.issuer != NULL_ID) return;
            output.contractIndex = (input.ipoContractIndex != 0) ? input.ipoContractIndex : input.payerIndex;
            output.key.source = id(output.contractIndex, 0, 0, 0);
            output.key.kind = QPOOL_SOURCE_CONTRACT;
            output.key.assetName = 0;
        }
        else
        {
            if (input.asset.issuer == NULL_ID) return;
            // dividendPayer overrides who must send the incoming payment for it to
            // be recognised; the real share transfer always still uses asset.issuer.
            output.key.source = (input.dividendPayer != NULL_ID) ? input.dividendPayer : input.asset.issuer;
            output.key.kind = QPOOL_SOURCE_TOKEN;
            output.key.assetName = input.asset.assetName;
        }
        output.valid = 1;
    }

    // Looks up the declared payer for a token, if any. Called once per NEW
    // holding by every acquisition path (DepositHoldingAsset; Propose/Execute's
    // BUY_QX/BUY_QSWAP) instead of each one taking its own dividendPayer
    // parameter -- the result gets stored onto that holding and never
    // re-resolved afterward (see dividendPayerRegistry's own comment for why
    // a live re-check on every touch would silently corrupt the payout math).
    struct ResolveDividendPayer_locals { AssetKey key; PayerEntry found; };
    PRIVATE_FUNCTION_WITH_LOCALS(ResolveDividendPayer)
    {
        locals.key.issuer = input.issuer;
        locals.key.assetName = input.assetName;
        output.payer = NULL_ID;
        if (state.get().dividendPayerRegistry.get(locals.key, locals.found) && locals.found.accepted != 0)
        {
            output.payer = locals.found.payer;
        }
    }

    // Declares the real dividend payer for a token. Plain transfers carry no asset name, so a payer's
    // transfers are credited to the token it pays for; that is only safe if the payer agreed to it.
    // Two steps:
    //   1. The token's issuer names the payer (the token must exist). payer = NULL_ID or the issuer
    //      itself clears the declaration back to the default ("the issuer pays").
    //   2. The named payer calls with payer = itself to accept, or with payer = NULL_ID to decline.
    // Until accepted, the declaration is ignored. A contract with a lower index than QPOOL (QUTIL, QVAULT,
    // ...) can't call QPOOL, so it can never be a declared payer: its transfers pay many tokens at once.
    // While QPOOL holds the token (a ledger exists under the issuer or the declared payer), the
    // declaration is frozen, so one token never has two ledgers. Takes effect for holdings created
    // afterwards; existing holdings keep the payer they were created with.
    struct RegisterDividendPayer_input { Asset asset; id payer; };
    struct RegisterDividendPayer_output { uint32 returnCode; };
    struct RegisterDividendPayer_locals { AssetKey key; PayerEntry entry; uint64 hasEntry; SourceKey sk; };
    PUBLIC_PROCEDURE_WITH_LOCALS(RegisterDividendPayer)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.asset.issuer == NULL_ID || input.asset.assetName == 0)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.key.issuer = input.asset.issuer;
        locals.key.assetName = input.asset.assetName;
        locals.hasEntry = state.get().dividendPayerRegistry.get(locals.key, locals.entry) ? 1 : 0;

        // Frozen while any ledger of this token exists.
        locals.sk.kind = QPOOL_SOURCE_TOKEN;
        locals.sk.assetName = input.asset.assetName;
        locals.sk.source = input.asset.issuer;
        if (state.get().sources.contains(locals.sk))
        {
            output.returnCode = QPOOL_ERR_PAYER_LOCKED; return;
        }
        if (locals.hasEntry != 0)
        {
            locals.sk.source = locals.entry.payer;
            if (state.get().sources.contains(locals.sk))
            {
                output.returnCode = QPOOL_ERR_PAYER_LOCKED; return;
            }
        }

        if (qpi.invocator() == input.asset.issuer)
        {
            if (!qpi.isAssetIssued(input.asset.issuer, input.asset.assetName))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            if (input.payer == NULL_ID || input.payer == input.asset.issuer)
            {
                if (locals.hasEntry != 0) state.mut().dividendPayerRegistry.removeByKey(locals.key);
                output.returnCode = QPOOL_OK; return;
            }
            if (locals.hasEntry != 0 && locals.entry.payer == input.payer)
            {
                output.returnCode = QPOOL_OK; return;      // already named (and maybe accepted): no change
            }
            locals.entry.payer = input.payer;
            locals.entry.accepted = 0;
            if (state.mut().dividendPayerRegistry.set(locals.key, locals.entry) == NULL_INDEX)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            output.returnCode = QPOOL_OK; return;
        }

        // The named payer accepts or declines.
        if (locals.hasEntry == 0 || locals.entry.payer != qpi.invocator()
            || (input.payer != NULL_ID && input.payer != qpi.invocator()))
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        if (input.payer == NULL_ID)
        {
            state.mut().dividendPayerRegistry.removeByKey(locals.key);
        }
        else if (locals.entry.accepted == 0)
        {
            locals.entry.accepted = 1;
            state.mut().dividendPayerRegistry.set(locals.key, locals.entry);
        }
        output.returnCode = QPOOL_OK;
    }

    // ---- payerAssetNames maintenance (see its declaration for why it exists) ----
    // _input/_output are declared earlier, alongside PayerTokenNames.
    struct AddPayerAssetName_locals { PayerTokenNames list; uint64 i; };

    // Registers assetName under payer, if not already present. CheckSource refuses a new holding
    // before any capital moves when the payer's list has no room, so a full list is only a guard here.
    PRIVATE_PROCEDURE_WITH_LOCALS(AddPayerAssetName)
    {
        if (!state.get().payerAssetNames.get(input.payer, locals.list))
        {
            locals.list.count = 0;
        }
        for (locals.i = 0; locals.i < locals.list.count; locals.i++)
        {
            if (locals.list.names.get(locals.i) == input.assetName) return;      // already tracked
        }
        if (locals.list.count >= QPOOL_MAX_TOKENS_PER_PAYER) return;
        locals.list.names.set(locals.list.count, input.assetName);
        locals.list.count++;
        state.mut().payerAssetNames.set(input.payer, locals.list);
    }

    // _input/_output are declared earlier, alongside PayerTokenNames.
    struct RemovePayerAssetName_locals { PayerTokenNames list; uint64 i; };

    // Mirrors AddPayerAssetName's bookkeeping when a (payer, assetName)'s last
    // holding goes away (see ApplyHolding). Swap-with-last removal, same
    // pattern used elsewhere in this contract for small bounded arrays.
    PRIVATE_PROCEDURE_WITH_LOCALS(RemovePayerAssetName)
    {
        if (!state.get().payerAssetNames.get(input.payer, locals.list)) return;
        for (locals.i = 0; locals.i < locals.list.count; locals.i++)
        {
            if (locals.list.names.get(locals.i) == input.assetName)
            {
                locals.list.count--;
                locals.list.names.set(locals.i, locals.list.names.get(locals.list.count));
                if (locals.list.count == 0)
                {
                    state.mut().payerAssetNames.removeByKey(input.payer);
                }
                else
                {
                    state.mut().payerAssetNames.set(input.payer, locals.list);
                }
                return;
            }
        }
    }

    // Embedded mainnet contract table (explorer.qubic.org, 2026-10-17); a user-input check only.
    PRIVATE_FUNCTION(KnownContractName)
    {
        output.name = 0;
        if (input.index == 1) { output.name = 22609ULL; return; } // QX
        if (input.index == 2) { output.name = 1498567761ULL; return; } // QTRY
        if (input.index == 3) { output.name = 85002843734354ULL; return; } // RANDOM
        if (input.index == 4) { output.name = 327647778129ULL; return; } // QUTIL
        if (input.index == 5) { output.name = 5065805ULL; return; } // MLM
        if (input.index == 6) { output.name = 22605213090009415ULL; return; } // GQMPROP
        if (input.index == 7) { output.name = 79454013577043ULL; return; } // SWATCH
        if (input.index == 8) { output.name = 4604739ULL; return; } // CCF
        if (input.index == 9) { output.name = 336387458385ULL; return; } // QEARN
        if (input.index == 10) { output.name = 92686824592977ULL; return; } // QVAULT
        if (input.index == 11) { output.name = 23727827095802701ULL; return; } // MSVAULT
        if (input.index == 12) { output.name = 1497449041ULL; return; } // QBAY
        if (input.index == 13) { output.name = 344693625681ULL; return; } // QSWAP
        if (input.index == 14) { output.name = 1414745934ULL; return; } // NOST
        if (input.index == 15) { output.name = 374758065233ULL; return; } // QDRAW
        if (input.index == 16) { output.name = 19538ULL; return; } // RL
        if (input.index == 17) { output.name = 293371593297ULL; return; } // QBOND
        if (input.index == 18) { output.name = 5261649ULL; return; } // QIP
        if (input.index == 19) { output.name = 19505638103142993ULL; return; } // QRAFFLE
        if (input.index == 20) { output.name = 1096241745ULL; return; } // QRWA
        if (input.index == 21) { output.name = 5263953ULL; return; } // QRP
        if (input.index == 22) { output.name = 4609105ULL; return; } // QTF
        if (input.index == 23) { output.name = 327580730449ULL; return; } // QDUEL
        if (input.index == 24) { output.name = 297750254928ULL; return; } // PULSE
        if (input.index == 25) { output.name = 86128393998166ULL; return; } // VOTTUN
        if (input.index == 26) { output.name = 87197656241489ULL; return; } // QUSINO
        if (input.index == 27) { output.name = 95998194176837ULL; return; } // ESCROW
        if (input.index == 28) { output.name = 1347897159ULL; return; } // GGWP
        if (input.index == 29) { output.name = 18671117686362193ULL; return; } // QPAYHUB
        if (input.index == 30) { output.name = 92639312630865ULL; return; } // QTREAT
        if (input.index == 31) { output.name = 344894820433ULL; return; } // QPUMP
    }

    PRIVATE_FUNCTION(KnownContractIndex)
    {
        output.index = 0;
        if (input.name == 22609ULL) { output.index = 1; return; } // QX
        if (input.name == 1498567761ULL) { output.index = 2; return; } // QTRY
        if (input.name == 85002843734354ULL) { output.index = 3; return; } // RANDOM
        if (input.name == 327647778129ULL) { output.index = 4; return; } // QUTIL
        if (input.name == 5065805ULL) { output.index = 5; return; } // MLM
        if (input.name == 22605213090009415ULL) { output.index = 6; return; } // GQMPROP
        if (input.name == 79454013577043ULL) { output.index = 7; return; } // SWATCH
        if (input.name == 4604739ULL) { output.index = 8; return; } // CCF
        if (input.name == 336387458385ULL) { output.index = 9; return; } // QEARN
        if (input.name == 92686824592977ULL) { output.index = 10; return; } // QVAULT
        if (input.name == 23727827095802701ULL) { output.index = 11; return; } // MSVAULT
        if (input.name == 1497449041ULL) { output.index = 12; return; } // QBAY
        if (input.name == 344693625681ULL) { output.index = 13; return; } // QSWAP
        if (input.name == 1414745934ULL) { output.index = 14; return; } // NOST
        if (input.name == 374758065233ULL) { output.index = 15; return; } // QDRAW
        if (input.name == 19538ULL) { output.index = 16; return; } // RL
        if (input.name == 293371593297ULL) { output.index = 17; return; } // QBOND
        if (input.name == 5261649ULL) { output.index = 18; return; } // QIP
        if (input.name == 19505638103142993ULL) { output.index = 19; return; } // QRAFFLE
        if (input.name == 1096241745ULL) { output.index = 20; return; } // QRWA
        if (input.name == 5263953ULL) { output.index = 21; return; } // QRP
        if (input.name == 4609105ULL) { output.index = 22; return; } // QTF
        if (input.name == 327580730449ULL) { output.index = 23; return; } // QDUEL
        if (input.name == 297750254928ULL) { output.index = 24; return; } // PULSE
        if (input.name == 86128393998166ULL) { output.index = 25; return; } // VOTTUN
        if (input.name == 87197656241489ULL) { output.index = 26; return; } // QUSINO
        if (input.name == 95998194176837ULL) { output.index = 27; return; } // ESCROW
        if (input.name == 1347897159ULL) { output.index = 28; return; } // GGWP
        if (input.name == 18671117686362193ULL) { output.index = 29; return; } // QPAYHUB
        if (input.name == 92639312630865ULL) { output.index = 30; return; } // QTREAT
        if (input.name == 344894820433ULL) { output.index = 31; return; } // QPUMP
    }

    // Share name of an index: table or registry; 0 = unpaired.
    PRIVATE_FUNCTION_WITH_LOCALS(NameOfIndex)
    {
        output.name = 0;
        output.source = 0;
        if (input.index == 0 || input.index > QPOOL_MAX_CONTRACT_INDEX) return;
        if (input.index <= QPOOL_KNOWN_CONTRACTS)
        {
            locals.nIn.index = input.index;
            CALL(KnownContractName, locals.nIn, locals.nOut);
            output.name = locals.nOut.name;
            if (output.name != 0) output.source = 1;
            return;
        }
        output.name = state.get().indexNames.get(input.index);
        if (output.name != 0) output.source = 2;
    }

    // Is assetName really index's share? Table exact match, or registry pairing.
    PRIVATE_FUNCTION_WITH_LOCALS(ContractPairKnown)
    {
        output.returnCode = QPOOL_OK;
        if (input.index == 0 || input.index == (uint64)SELF_INDEX || input.index > QPOOL_MAX_CONTRACT_INDEX
            || input.assetName == 0 || input.assetName > QPOOL_MAX_ASSET_NAME)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.nIn.index = input.index;
        CALL(KnownContractName, locals.nIn, locals.nOut);
        if (input.index <= QPOOL_KNOWN_CONTRACTS)
        {
            if (locals.nOut.name != input.assetName) output.returnCode = QPOOL_ERR_CONTRACT_MISMATCH;
            return;
        }
        locals.iIn.name = input.assetName;
        CALL(KnownContractIndex, locals.iIn, locals.iOut);
        if (locals.iOut.index != 0)
        {
            output.returnCode = QPOOL_ERR_CONTRACT_MISMATCH; return;      // a listed contract's name
        }
        if (!state.get().contractNames.get(input.assetName, locals.mapped) || locals.mapped == 0)
        {
            output.returnCode = QPOOL_ERR_NAME_PENDING; return;           // not in the registry, or known and never paired
        }
        if (locals.mapped != input.index) output.returnCode = QPOOL_ERR_CONTRACT_MISMATCH;      // paired to another index
    }

    // Confirms the contract isn't mid-IPO. Procedures only, never PUBLIC_FUNCTION.
    PRIVATE_FUNCTION_WITH_LOCALS(CheckContractPair)
    {
        output.returnCode = QPOOL_OK;
        locals.kIn.index = input.index;
        locals.kIn.assetName = input.assetName;
        CALL(ContractPairKnown, locals.kIn, locals.kOut);
        if (locals.kOut.returnCode != QPOOL_OK) { output.returnCode = locals.kOut.returnCode; return; }
        if (input.index <= QPOOL_KNOWN_CONTRACTS) return;
        locals.phase = qpi.ipoBidPrice((uint32)input.index, 0);
        if (locals.phase != -2) output.returnCode = QPOOL_ERR_CONTRACT_NOT_LIVE;
    }

    // Pre-flight before any capital/asset moves. Never call from PUBLIC_FUNCTION.
    PRIVATE_FUNCTION_WITH_LOCALS(CheckSource)
    {
        output.returnCode = QPOOL_OK;
        // Caps resting bids even for a token with no ledger yet.
        if (input.qxBid != 0 && state.get().restingBids >= QPOOL_MAX_RESTING_BIDS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = input.ipoContractIndex;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        // SELF/QX/QSWAP as a token payer would double-book refunds as dividends.
        if (locals.kout.key.kind == QPOOL_SOURCE_TOKEN
            && (locals.kout.key.source == SELF
                || locals.kout.key.source == id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0)
                || locals.kout.key.source == id(QPOOL_QSWAP_CONTRACT_INDEX, 0, 0, 0)))
        {
            output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
        }
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && input.ipoContractIndex == 0)
        {
            // Bought/deposited shares only; IPO holdings have no name to check.
            locals.pIn.index = locals.kout.contractIndex;
            locals.pIn.assetName = input.asset.assetName;
            CALL(CheckContractPair, locals.pIn, locals.pOut);
            if (locals.pOut.returnCode != QPOOL_OK) { output.returnCode = locals.pOut.returnCode; return; }
        }
        // A token must fit in its payer's token list (POST_INCOMING_TRANSFER matches plain transfers by it).
        // A contract payer pays for one token only: its transfers can't be handed back from inside the
        // callback, and a contract with a lower index than QPOOL can't call PayDividend.
        if (locals.kout.key.kind == QPOOL_SOURCE_TOKEN)
        {
            locals.listed = 0;
            locals.list.count = 0;
            if (state.get().payerAssetNames.get(locals.kout.key.source, locals.list))
            {
                for (locals.i = 0; locals.i < locals.list.count && locals.i < QPOOL_MAX_TOKENS_PER_PAYER; locals.i++)
                {
                    if (locals.list.names.get(locals.i) == input.asset.assetName) locals.listed = 1;
                }
            }
            else if (state.get().payerAssetNames.population() >= QPOOL_MAX_SOURCES)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            if (locals.listed == 0)
            {
                if (locals.list.count >= QPOOL_MAX_TOKENS_PER_PAYER)
                {
                    output.returnCode = QPOOL_ERR_CAPACITY; return;
                }
                if (locals.list.count > 0 && qpi.isContractId(locals.kout.key.source))
                {
                    output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
                }
            }
        }
        if (state.get().sources.get(locals.kout.key, locals.led))
        {
            // One payer, one asset. CONTRACT sources stay unbound until settlement.
            if (locals.kout.key.kind == QPOOL_SOURCE_TOKEN)
            {
                if (locals.led.assetName != input.asset.assetName || locals.led.issuer != input.asset.issuer)
                {
                    output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
                }
            }
            else if (locals.led.assetName != 0 && locals.led.assetName != input.asset.assetName)
            {
                output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
            }
            // Parked escrow belongs to the shares it was parked for.
            if (locals.led.unresolved != 0)
            {
                output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
            }
            if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT)
            {
                // Mixes IPO/bought/deposited shares, but never while escrow ownership is ambiguous.
                if (input.ipoContractIndex == 0)
                {
                    if (locals.led.unsettled != 0 || locals.led.assetName == 0)
                    {
                        output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
                    }
                }
                else if (locals.led.pendingQx != 0 || (locals.led.unsettled == 0 && locals.led.escrow != 0))
                {
                    output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
                }
            }
            // Several QX bids may rest per ledger, bounded by cap.
            if (input.qxBid != 0 && locals.led.qxCount >= QPOOL_MAX_QX_ORDERS_PER_LEDGER)
            {
                output.returnCode = QPOOL_ERR_QX_BID_PENDING; return;
            }
            if (input.qxBid != 0 && state.get().restingBids >= QPOOL_MAX_RESTING_BIDS)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            if (input.qxBid != 0)
            {
                // One pool holds at most this many bid-side places.
                locals.cnt = 0;
                for (locals.i = 0; locals.i < locals.led.qxCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
                {
                    locals.o = state.get().holdings.get(locals.led.qxHold.get(locals.i));
                    if (locals.o.poolId == input.poolId) locals.cnt = locals.cnt + 1;
                }
                if (locals.cnt >= QPOOL_MAX_QX_ORDERS_PER_POOL_PER_SIDE)
                {
                    output.returnCode = QPOOL_ERR_POOL_SLOTS; return;
                }
                // QX sees QPOOL as an entity; bid must undercut lowest ask.
                if (locals.led.askCount > 0)
                {
                    locals.o = state.get().holdings.get(locals.led.askHold.get(0));
                    if (input.price >= locals.o.askPrice)
                    {
                        output.returnCode = QPOOL_ERR_SELF_CROSS; return;
                    }
                }
            }
            return;
        }
        if (state.get().sources.population() >= QPOOL_SOURCE_SOFT_CAP)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
    }

    // Shared math for SyncHolding/GetPosition: credit clamped to real inflow.
    PRIVATE_FUNCTION_WITH_LOCALS(SyncMath)
    {
        output.ppc = input.h.payoutPerCostX64;
        output.snap = input.h.srcSnapX64;
        output.credited = uint128(0, 0);
        if (input.led.accX64 > input.h.srcSnapX64)
        {
            if (input.h.shares > 0 && input.h.costBasis > 0)
            {
                locals.credit = (uint128)input.h.shares * (input.led.accX64 - input.h.srcSnapX64);
                if (input.led.accruedX64 > input.led.creditedX64)
                {
                    locals.room = input.led.accruedX64 - input.led.creditedX64;
                }
                else
                {
                    locals.room = uint128(0, 0);
                }
                if (locals.credit > locals.room) locals.credit = locals.room;
                output.ppc = input.h.payoutPerCostX64 + div(locals.credit, (uint128)input.h.costBasis);
                output.credited = locals.credit;
            }
            output.snap = input.led.accX64;
        }
    }

    // What SyncHolding would do, without doing it: see SyncPreview_input.
    PRIVATE_FUNCTION_WITH_LOCALS(SyncPreview)
    {
        output.h = input.h;
        output.changed = 0;
        output.credited = uint128(0, 0);
        locals.kin.asset = input.h.asset;
        locals.kin.ipoContractIndex = input.h.ipoContractIndex;
        locals.kin.payerIndex = input.h.payerIndex;
        locals.kin.dividendPayer = input.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0) return;
        if (!state.get().sources.get(locals.kout.key, output.led)) return;
        output.key = locals.kout.key;
        locals.mIn.h = input.h;
        locals.mIn.led = output.led;
        CALL(SyncMath, locals.mIn, locals.mOut);
        output.h.payoutPerCostX64 = locals.mOut.ppc;
        output.h.srcSnapX64 = locals.mOut.snap;
        output.h.totalPayouts = sadd(input.h.totalPayouts, locals.mOut.credited.high);
        output.credited = locals.mOut.credited;
        // changed=0 when the ledger hasn't moved since last sync.
        output.changed = (locals.mOut.snap == input.h.srcSnapX64) ? 0 : 1;
    }

    // Persists holding+ledger together; no-op if nothing accrued.
    PRIVATE_PROCEDURE_WITH_LOCALS(SyncHolding)
    {
        locals.pIn.h = input.h;
        CALL(SyncPreview, locals.pIn, locals.pOut);
        output.h = locals.pOut.h;
        if (locals.pOut.changed == 0) return;
        if (locals.pOut.credited > uint128(0, 0))
        {
            locals.pOut.led.creditedX64 = locals.pOut.led.creditedX64 + locals.pOut.credited;
            state.mut().sources.set(locals.pOut.key, locals.pOut.led);
        }
        state.mut().holdings.set(input.holdingId, output.h);
    }

    // Enrols a new holding; call after acquisition, before it's written.
    PRIVATE_PROCEDURE_WITH_LOCALS(RegisterHolding)
    {
        output.h = input.h;
        output.returnCode = QPOOL_OK;
        locals.kin.asset = input.h.asset;
        locals.kin.ipoContractIndex = input.h.ipoContractIndex;
        locals.kin.payerIndex = input.h.payerIndex;
        locals.kin.dividendPayer = input.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.found = state.get().sources.get(locals.kout.key, locals.led) ? 1 : 0;
        // Set before any refusal: a holding is never left able to claim the ledger's past payouts.
        if (locals.found != 0) output.h.srcSnapX64 = locals.led.accX64;
        if (locals.found == 0)
        {
            // IPO sources bind at first settlement; TOKEN/bought/deposited bind immediately.
            locals.led.assetName = (input.h.ipoContractIndex != 0) ? 0 : input.h.asset.assetName;
            locals.led.issuer = (locals.kout.key.kind == QPOOL_SOURCE_TOKEN) ? input.h.asset.issuer : NULL_ID;
        }
        else if (locals.kout.key.kind == QPOOL_SOURCE_TOKEN)
        {
            // Same payer and name but another issuer's token: a different asset, never the same ledger.
            if (locals.led.assetName != input.h.asset.assetName || locals.led.issuer != input.h.asset.issuer)
            {
                output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
            }
        }
        else if (locals.led.assetName != 0 && locals.led.assetName != input.h.asset.assetName)
        {
            output.returnCode = QPOOL_ERR_SOURCE_CONFLICT; return;
        }
        else if (input.h.ipoContractIndex == 0 && (locals.led.unsettled != 0 || locals.led.assetName == 0))
        {
            // Bought/deposited shares need all IPO holdings on it settled first.
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }
        locals.led.holdings = locals.led.holdings + 1;
        if (input.h.ipoContractIndex != 0)
        {
            if (input.h.ipoSettled == 0) locals.led.unsettled = locals.led.unsettled + 1;
        }
        else
        {
            locals.led.pendingQx = sadd(locals.led.pendingQx, input.h.pendingShares);
        }
        locals.led.recognized = sadd(locals.led.recognized, input.h.shares);
        output.h.srcSnapX64 = locals.led.accX64;
        if (state.mut().sources.set(locals.kout.key, locals.led) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
    }

    // Choke point for every shares/pendingShares change, settlement, and retirement.
    PRIVATE_PROCEDURE_WITH_LOCALS(ApplyHolding)
    {
        // retire always zeroes shares: a gone holding keeps none recognised.
        locals.newShares = (input.retire != 0) ? 0 : input.newShares;
        locals.sIn.holdingId = input.holdingId;
        locals.sIn.h = input.h;
        CALL(SyncHolding, locals.sIn, locals.sOut);
        output.h = locals.sOut.h;

        locals.kin.asset = input.h.asset;
        locals.kin.ipoContractIndex = input.h.ipoContractIndex;
        locals.kin.payerIndex = input.h.payerIndex;
        locals.kin.dividendPayer = input.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led))
        {
            // Not registered with any ledger (test-only path).
            output.h.shares = locals.newShares;
            output.h.pendingShares = input.newPending;
            if (input.markSettled != 0) output.h.ipoSettled = 1;
            if (input.retire != 0) output.h.active = 0;
            state.mut().holdings.set(input.holdingId, output.h);
            return;
        }

        locals.led.recognized = (locals.led.recognized > output.h.shares)
            ? locals.led.recognized - output.h.shares : 0;
        locals.led.recognized = sadd(locals.led.recognized, locals.newShares);
        if (output.h.ipoContractIndex == 0)
        {
            locals.led.pendingQx = (locals.led.pendingQx > output.h.pendingShares)
                ? locals.led.pendingQx - output.h.pendingShares : 0;
            locals.led.pendingQx = sadd(locals.led.pendingQx, input.newPending);
            // A bid with nothing pending leaves the ledger's resting-bid list.
            if ((input.newPending == 0 || input.retire != 0) && locals.led.qxCount > 0)
            {
                locals.qj = 0;
                locals.qfound = 0;
                for (locals.qi = 0; locals.qi < locals.led.qxCount; locals.qi++)
                {
                    if (locals.led.qxHold.get(locals.qi) == input.holdingId) locals.qfound = 1;
                    else { locals.led.qxHold.set(locals.qj, locals.led.qxHold.get(locals.qi)); locals.qj = locals.qj + 1; }
                }
                if (locals.qfound != 0)
                {
                    locals.led.qxCount = locals.qj;
                    locals.led.qxHold.set(locals.qj, 0);
                    if (state.get().restingBids > 0) state.mut().restingBids = state.get().restingBids - 1;
                }
            }
            if (input.newPending == 0 || input.retire != 0)
            {
                output.h.qxBidPrice = 0;
                output.h.qxBidTick = 0;
            }
        }
        output.h.shares = locals.newShares;
        output.h.pendingShares = input.newPending;
        if (input.markSettled != 0)
        {
            output.h.ipoSettled = 1;
            if (locals.led.unsettled > 0) locals.led.unsettled = locals.led.unsettled - 1;
            // Ledger binds to the name at first settlement winning shares.
            if (locals.newShares > 0 && locals.led.assetName == 0)
            {
                locals.led.assetName = output.h.asset.assetName;
            }
        }
        if (input.retire != 0)
        {
            output.h.active = 0;
            if (locals.led.holdings > 0) locals.led.holdings = locals.led.holdings - 1;
        }
        output.h.srcSnapX64 = locals.led.accX64;

        // Escrow earmarked to this holding's own QX orders (CONTRACT: only once no IPO holding is unsettled).
        // Claimed when the caller says so, and whenever the holding no longer rests any order or retires:
        // an earmark with no order behind it would otherwise stay in escrow forever and block every sale
        // of the asset (HoldingEscrow). A holding without owners passes it to the asset's other holders.
        locals.qtot = sadd(output.h.qxEscrow, output.h.askEscrow);
        if (locals.qtot > 0
            && (input.claimEscrow != 0 || input.retire != 0
                || (output.h.ipoContractIndex == 0 && input.newPending == 0 && output.h.askShares == 0))
            && (locals.kout.key.kind == QPOOL_SOURCE_TOKEN || locals.led.unsettled == 0))
        {
            locals.qamt = (locals.qtot < locals.led.escrow) ? locals.qtot : locals.led.escrow;
            locals.scaled.high = locals.qamt;
            locals.scaled.low = 0;
            if (locals.qamt > 0 && output.h.costBasis > 0)
            {
                output.h.payoutPerCostX64 = output.h.payoutPerCostX64
                    + div(locals.scaled, (uint128)output.h.costBasis);
                output.h.totalPayouts = sadd(output.h.totalPayouts, locals.qamt);
            }
            else if (locals.qamt > 0 && locals.led.recognized > 0)
            {
                locals.led.accX64 = locals.led.accX64 + div(locals.scaled, (uint128)locals.led.recognized);
                locals.led.accruedX64 = locals.led.accruedX64 + locals.scaled;
            }
            else
            {
                locals.qamt = 0;      // nobody to pay: stays in escrow (swept with the ledger)
            }
            state.mut().dividendEscrowTotal = (state.get().dividendEscrowTotal > locals.qamt)
                ? state.get().dividendEscrowTotal - locals.qamt : 0;
            locals.led.escrow = locals.led.escrow - locals.qamt;
            output.h.qxEscrow = 0;
            output.h.askEscrow = 0;
        }
        // IPO escrow releases only when the LAST unsettled holding settles.
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && input.markSettled != 0
            && locals.led.unsettled == 0 && locals.led.recognized > 0 && locals.led.escrow > 0)
        {
            locals.scaled.high = locals.led.escrow;
            locals.scaled.low = 0;
            locals.led.accX64 = locals.led.accX64 + div(locals.scaled, (uint128)locals.led.recognized);
            locals.led.accruedX64 = locals.led.accruedX64 + locals.scaled;
            state.mut().dividendEscrowTotal = (state.get().dividendEscrowTotal > locals.led.escrow)
                ? state.get().dividendEscrowTotal - locals.led.escrow : 0;
            locals.led.escrow = 0;
        }

        if (locals.led.holdings == 0)
        {
            // No holders left: parked escrow becomes revenue, not a dead ledger.
            if (locals.led.escrow > 0)
            {
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.led.escrow);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.led.escrow);
                state.mut().totalUnownedSwept = sadd(state.get().totalUnownedSwept, locals.led.escrow);
                state.mut().dividendEscrowTotal = (state.get().dividendEscrowTotal > locals.led.escrow)
                    ? state.get().dividendEscrowTotal - locals.led.escrow : 0;
                state.mut().totalPayoutsDistributed = (state.get().totalPayoutsDistributed > locals.led.escrow)
                    ? state.get().totalPayoutsDistributed - locals.led.escrow : 0;
            }
            // Uncredited dividend dust also becomes revenue.
            if (locals.led.accruedX64 > locals.led.creditedX64)
            {
                locals.rem = locals.led.accruedX64 - locals.led.creditedX64;
                locals.remQu = locals.rem.high;
                if (locals.remQu > 0)
                {
                    state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.remQu);
                    state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.remQu);
                    state.mut().totalUnownedSwept = sadd(state.get().totalUnownedSwept, locals.remQu);
                    state.mut().totalPayoutsDistributed = (state.get().totalPayoutsDistributed > locals.remQu)
                        ? state.get().totalPayoutsDistributed - locals.remQu : 0;
                }
            }
            // Registry untouched: a name's pairing outlives any one ledger.
            state.mut().sources.removeByKey(locals.kout.key);
            // TOKEN only: this was the last holding naming this (payer, assetName) --
            // drop it from the secondary index too, or a stale entry lingers forever
            // (CONTRACT ledgers were never added to this index; nothing to remove).
            if (locals.kout.key.kind == QPOOL_SOURCE_TOKEN)
            {
                locals.rmIn.payer = locals.kout.key.source;
                locals.rmIn.assetName = locals.kout.key.assetName;
                CALL(RemovePayerAssetName, locals.rmIn, locals.rmOut);
            }
        }
        else
        {
            state.mut().sources.set(locals.kout.key, locals.led);
        }
        state.mut().holdings.set(input.holdingId, output.h);
    }

    // ======================== Immediate QX sale helpers ========================

    // Replays QX's ask-matching without placing anything; exact within one window.
    PRIVATE_FUNCTION_WITH_LOCALS(QxBidBook)
    {
        output.returnCode = QPOOL_OK;
        output.sold = 0;
        output.net = 0;
        output.ownTaken = 0;
        output.windowFull = 0;
        CALL_OTHER_CONTRACT_FUNCTION_E(QX, Fees, locals.fIn, locals.fOut, feeErr);
        if (feeErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
        locals.tradeFee = (sint64)locals.fOut.tradeFee;
        locals.bIn.issuer = input.asset.issuer;
        locals.bIn.assetName = input.asset.assetName;
        locals.bIn.offset = 0;
        CALL_OTHER_CONTRACT_FUNCTION_E(QX, AssetBidOrders, locals.bIn, locals.bOut, bookErr);
        if (bookErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
        locals.remaining = input.shares;
        for (locals.i = 0; locals.i < locals.bOut.orders.capacity() && locals.remaining > 0; locals.i++)
        {
            locals.o = locals.bOut.orders.get(locals.i);
            // List ends at first empty entry; bids sorted best-price-first.
            if (locals.o.numberOfShares <= 0 || locals.o.price <= 0
                || (uint64)locals.o.price < input.limitPrice) break;
            locals.take = ((uint64)locals.o.numberOfShares < locals.remaining)
                ? (uint64)locals.o.numberOfShares : locals.remaining;
            locals.gross = locals.o.price * (sint64)locals.take;
            if (smul(locals.o.price, (sint64)locals.take) >= div<sint64>(INT64_MAX, locals.tradeFee))
            {
                locals.fee = div<sint64>(locals.gross, div<sint64>(1000000000LL, locals.tradeFee)) + 1;
            }
            else
            {
                locals.fee = div<sint64>(locals.gross * locals.tradeFee, 1000000000LL) + 1;
            }
            if (locals.gross > locals.fee) output.net = sadd(output.net, (uint64)(locals.gross - locals.fee));
            output.sold = sadd(output.sold, locals.take);
            if (locals.o.entity == SELF) output.ownTaken = sadd(output.ownTaken, locals.take);
            locals.remaining = locals.remaining - locals.take;
        }
        if (locals.remaining > 0 && locals.i >= locals.bOut.orders.capacity()) output.windowFull = 1;
    }

    // Shares still resting on our asks; self-fills don't count as left.
    PRIVATE_FUNCTION_WITH_LOCALS(QxAskRest)
    {
        output.returnCode = QPOOL_OK;
        output.rest = 0;
        output.total = 0;
        locals.done = 0;
        for (locals.page = 0; locals.page < QPOOL_QX_READ_PAGES && locals.done == 0; locals.page++)
        {
            locals.aIn.entity = SELF;
            locals.aIn.offset = locals.page * 256;
            CALL_OTHER_CONTRACT_FUNCTION_E(QX, EntityAskOrders, locals.aIn, locals.aOut, askErr);
            if (askErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
            for (locals.i = 0; locals.i < locals.aOut.orders.capacity(); locals.i++)
            {
                locals.o = locals.aOut.orders.get(locals.i);
                if (locals.o.numberOfShares <= 0) { locals.done = 1; break; }
                if (locals.o.issuer == input.asset.issuer && locals.o.assetName == input.asset.assetName)
                {
                    output.total = sadd(output.total, (uint64)locals.o.numberOfShares);
                    if (locals.o.price == (sint64)input.price) output.rest = sadd(output.rest, (uint64)locals.o.numberOfShares);
                }
            }
        }
        if (locals.done == 0) output.returnCode = QPOOL_ERR_EXTERNAL_CALL;      // every page full: the read cannot be trusted
    }

    PRIVATE_FUNCTION_WITH_LOCALS(QxBidRest)
    {
        output.returnCode = QPOOL_OK;
        output.total = 0;
        locals.done = 0;
        for (locals.page = 0; locals.page < QPOOL_QX_READ_PAGES && locals.done == 0; locals.page++)
        {
            locals.bIn.entity = SELF;
            locals.bIn.offset = locals.page * 256;
            CALL_OTHER_CONTRACT_FUNCTION_E(QX, EntityBidOrders, locals.bIn, locals.bOut, bidErr);
            if (bidErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
            for (locals.i = 0; locals.i < locals.bOut.orders.capacity(); locals.i++)
            {
                locals.o = locals.bOut.orders.get(locals.i);
                if (locals.o.numberOfShares <= 0) { locals.done = 1; break; }
                if (locals.o.issuer == input.asset.issuer && locals.o.assetName == input.asset.assetName)
                {
                    output.total = sadd(output.total, (uint64)locals.o.numberOfShares);
                }
            }
        }
        if (locals.done == 0) output.returnCode = QPOOL_ERR_EXTERNAL_CALL;
    }

    // Credits sale proceeds to one holding, fee first; call after ApplyHolding.
    PRIVATE_PROCEDURE_WITH_LOCALS(CreditProceeds)
    {
        output.h = input.h;
        output.net = 0;
        if (input.received == 0) return;
        locals.fee = div((uint128)input.received * (uint128)QPOOL_MANAGEMENT_PERMILLE, (uint128)1000ULL).low;
        output.net = input.received - locals.fee;
        if (locals.fee > 0)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.fee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.fee);
            state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
        }
        locals.scaled.high = output.net;
        locals.scaled.low = 0;
        output.h.payoutPerCostX64 = output.h.payoutPerCostX64 + div(locals.scaled, (uint128)output.h.costBasis);
        output.h.totalPayouts = sadd(output.h.totalPayouts, output.net);
        state.mut().holdings.set(input.holdingId, output.h);
        state.mut().totalPayoutsDistributed = sadd(state.get().totalPayoutsDistributed, output.net);
    }

    // A sale that brought in nothing: whatever QPOOL's balance lost since balBefore (hand-over and venue
    // fees) is paid from revenue. What revenue can't cover now is a deficit, repaid from the next revenue
    // (END_EPOCH) before anything is paid out, so the members' money is never used for it.
    PRIVATE_PROCEDURE_WITH_LOCALS(ChargeFailedSale)
    {
        qpi.getEntity(SELF, locals.ent);
        locals.balAfter = (uint64)(locals.ent.incomingAmount - locals.ent.outgoingAmount);
        locals.charged = (input.balBefore > locals.balAfter) ? input.balBefore - locals.balAfter : 0;
        if (locals.charged == 0) return;
        locals.fromRevenue = (state.get().pendingRevenue < locals.charged) ? state.get().pendingRevenue : locals.charged;
        state.mut().pendingRevenue = state.get().pendingRevenue - locals.fromRevenue;
        state.mut().revenueDeficit = sadd(state.get().revenueDeficit, locals.charged - locals.fromRevenue);
    }

    // Mid-sale QX/QSWAP payments land in globalUnattributed; this gives them back out.
    PRIVATE_PROCEDURE(UnparkArrivals)
    {
        if (state.get().globalUnattributed > input.before)
        {
            state.mut().globalUnattributed = input.before;
        }
    }

    // Unused buy QU lands in globalUnattributed; BuyRefund claws it back.
    PRIVATE_FUNCTION_WITH_LOCALS(BuyRefund)
    {
        output.refund = 0;
        qpi.getEntity(SELF, locals.ent);
        locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.viaBalance = (sadd(locals.balAfter, input.assigned) > input.balBefore)
            ? sadd(locals.balAfter, input.assigned) - input.balBefore : 0;
        locals.viaHook = (state.get().globalUnattributed > input.gaBefore)
            ? state.get().globalUnattributed - input.gaBefore : 0;
        output.refund = input.assigned;
        if (locals.viaBalance < output.refund) output.refund = locals.viaBalance;
        if (locals.viaHook < output.refund) output.refund = locals.viaHook;
    }

    // No-op when nothing was refunded.
    PRIVATE_PROCEDURE(TakeBackRefund)
    {
        if (input.amount > 0)
        {
            state.mut().globalUnattributed = (state.get().globalUnattributed > input.amount)
                ? state.get().globalUnattributed - input.amount : 0;
        }
    }

    // Inserts a resting bid: highest price first, then FIFO.
    PRIVATE_PROCEDURE_WITH_LOCALS(NoteQxBid)
    {
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = 0;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led)) return;
        if (locals.led.qxCount >= QPOOL_MAX_QX_ORDERS_PER_LEDGER) return;
        locals.pos = 0;
        for (locals.i = 0; locals.i < locals.led.qxCount; locals.i++)
        {
            locals.o = state.get().holdings.get(locals.led.qxHold.get(locals.i));
            if (locals.o.qxBidPrice >= input.price) locals.pos = locals.i + 1;
        }
        for (locals.i = locals.led.qxCount; locals.i > locals.pos; locals.i--)
        {
            locals.led.qxHold.set(locals.i, locals.led.qxHold.get(locals.i - 1));
        }
        locals.led.qxHold.set(locals.pos, input.holdingId);
        locals.led.qxCount = locals.led.qxCount + 1;
        state.mut().restingBids = sadd(state.get().restingBids, 1ULL);
        state.mut().sources.set(locals.kout.key, locals.led);
    }

    // Updates a resting ask to newAsk shares; lowest-price-first FIFO.
    PRIVATE_PROCEDURE_WITH_LOCALS(ApplyAsk)
    {
        locals.h = state.get().holdings.get(input.holdingId);
        locals.old = locals.h.askShares;
        if (locals.old == input.newAsk) return;
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led))
        {
            locals.h.askShares = input.newAsk;      // test-only: holding not in any ledger
            state.mut().holdings.set(input.holdingId, locals.h);
            return;
        }
        if (locals.old == 0)
        {
            if (locals.led.askCount >= QPOOL_MAX_QX_ORDERS_PER_LEDGER) return;      // (the caller checked room)
            if (locals.led.askCount == 0) locals.led.askArrivalMark = state.get().qxArrivals;
            locals.h.askPrice = input.price;
            locals.h.askTick = (uint64)qpi.tick();
            locals.h.askEscrow = 0;
            locals.h.askShares = input.newAsk;
            locals.pos = 0;
            for (locals.i = 0; locals.i < locals.led.askCount; locals.i++)
            {
                locals.o = state.get().holdings.get(locals.led.askHold.get(locals.i));
                if (locals.o.askPrice <= input.price) locals.pos = locals.i + 1;
            }
            for (locals.i = locals.led.askCount; locals.i > locals.pos; locals.i--)
            {
                locals.led.askHold.set(locals.i, locals.led.askHold.get(locals.i - 1));
            }
            locals.led.askHold.set(locals.pos, input.holdingId);
            locals.led.askCount = locals.led.askCount + 1;
            locals.led.askTotal = sadd(locals.led.askTotal, input.newAsk);
            state.mut().restingAsks = sadd(state.get().restingAsks, 1ULL);
        }
        else
        {
            locals.led.askTotal = (locals.led.askTotal > locals.old) ? locals.led.askTotal - locals.old : 0;
            locals.led.askTotal = sadd(locals.led.askTotal, input.newAsk);
            locals.h.askShares = input.newAsk;
            if (input.newAsk == 0)
            {
                locals.j = 0;
                locals.found = 0;
                for (locals.i = 0; locals.i < locals.led.askCount; locals.i++)
                {
                    if (locals.led.askHold.get(locals.i) == input.holdingId) locals.found = 1;
                    else { locals.led.askHold.set(locals.j, locals.led.askHold.get(locals.i)); locals.j = locals.j + 1; }
                }
                if (locals.found != 0)
                {
                    locals.led.askCount = locals.j;
                    locals.led.askHold.set(locals.j, 0);
                    if (state.get().restingAsks > 0) state.mut().restingAsks = state.get().restingAsks - 1;
                    // Last resting sell gone: leftover fee-bound dust becomes revenue.
                    if (state.get().restingAsks == 0 && state.get().globalUnattributed > 0)
                    {
                        state.mut().pendingRevenue = sadd(state.get().pendingRevenue, state.get().globalUnattributed);
                        state.mut().totalRevenue = sadd(state.get().totalRevenue, state.get().globalUnattributed);
                        state.mut().totalUnownedSwept = sadd(state.get().totalUnownedSwept, state.get().globalUnattributed);
                        state.mut().globalUnattributed = 0;
                    }
                }
                if (locals.led.askCount == 0) locals.led.askTotal = 0;
                locals.h.askPrice = 0;
                locals.h.askTick = 0;
            }
        }
        state.mut().sources.set(locals.kout.key, locals.led);
        state.mut().holdings.set(input.holdingId, locals.h);
    }

    // Allocates silent fills to resting bids in priority order.
    PRIVATE_FUNCTION_WITH_LOCALS(QxWaterfall)
    {
        for (locals.i = 0; locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++) output.alloc.set(locals.i, 0);
        locals.left = input.unrec;
        for (locals.i = 0; locals.i < input.led.qxCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            if (locals.left == 0) break;
            locals.o = state.get().holdings.get(input.led.qxHold.get(locals.i));
            locals.take = (locals.o.pendingShares < locals.left) ? locals.o.pendingShares : locals.left;
            output.alloc.set(locals.i, locals.take);
            locals.left = locals.left - locals.take;
        }
    }

    PRIVATE_FUNCTION_WITH_LOCALS(QxAskWaterfall)
    {
        for (locals.i = 0; locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++) output.alloc.set(locals.i, 0);
        locals.left = input.sold;
        for (locals.i = 0; locals.i < input.led.askCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            if (locals.left == 0) break;
            locals.o = state.get().holdings.get(input.led.askHold.get(locals.i));
            locals.take = (locals.o.askShares < locals.left) ? locals.o.askShares : locals.left;
            output.alloc.set(locals.i, locals.take);
            locals.left = locals.left - locals.take;
        }
    }

    // Splits QX-unreadable escrow: asks, then bid fills, then recognised holders.
    PRIVATE_PROCEDURE_WITH_LOCALS(ResolveUnresolved)
    {
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = 0;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led)) return;
        if (locals.led.unresolved == 0) return;
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && locals.led.unsettled != 0) return;
        locals.slice = (locals.led.unresolved < locals.led.escrow) ? locals.led.unresolved : locals.led.escrow;
        locals.fillU = 0;
        locals.askU = 0;
        if (locals.led.qxCount > 0)
        {
            locals.bfIn.asset = input.asset;
            locals.bfIn.led = locals.led;
            CALL(BidFills, locals.bfIn, locals.bfOut);
            if (locals.bfOut.ok == 0) return;
            locals.fillU = locals.bfOut.fills;
        }
        if (locals.led.askCount > 0)
        {
            locals.ra.asset = input.asset;
            locals.ra.price = 0;
            CALL(QxAskRest, locals.ra, locals.rao);
            if (locals.rao.returnCode != QPOOL_OK) return;
            locals.askU = (locals.rao.total < locals.led.askTotal) ? locals.rao.total : locals.led.askTotal;
        }
        // Asks and fills worth at parked rate, capped by slice.
        locals.pwIn.rate = locals.led.unresolvedRateX64;
        locals.pwIn.n = locals.askU;
        CALL(ParkWorth, locals.pwIn, locals.pwOut);
        locals.askPart = (locals.pwOut.qu < locals.slice) ? locals.pwOut.qu : locals.slice;
        locals.pwIn.n = locals.fillU;
        CALL(ParkWorth, locals.pwIn, locals.pwOut);
        locals.bidPart = (locals.pwOut.qu < locals.slice - locals.askPart) ? locals.pwOut.qu : locals.slice - locals.askPart;
        locals.bidGiven = 0;
        locals.askGiven = 0;
        if (locals.bidPart > 0 && locals.fillU > 0)
        {
            locals.qleft = locals.fillU;
            locals.qgiven = 0;
            locals.qfirst = 0;
            for (locals.qk = 0; locals.qk < locals.led.qxCount && locals.qk < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.qk++)
            {
                if (locals.qleft == 0) break;
                locals.qhid = locals.led.qxHold.get(locals.qk);
                locals.hq = state.get().holdings.get(locals.qhid);
                locals.qtake = (locals.hq.pendingShares < locals.qleft) ? locals.hq.pendingShares : locals.qleft;
                if (locals.qtake == 0) continue;
                locals.qleft = locals.qleft - locals.qtake;
                locals.qpart = div((uint128)locals.bidPart * (uint128)locals.qtake, (uint128)locals.fillU).low;
                locals.hq.qxEscrow = sadd(locals.hq.qxEscrow, locals.qpart);
                locals.qgiven = locals.qgiven + locals.qpart;
                state.mut().holdings.set(locals.qhid, locals.hq);
                if (locals.qfirst == 0) { locals.qfirst = 1; locals.qfirstId = locals.qhid; }
            }
            if (locals.qfirst != 0 && locals.qgiven < locals.bidPart)
            {
                locals.hq = state.get().holdings.get(locals.qfirstId);
                locals.hq.qxEscrow = sadd(locals.hq.qxEscrow, locals.bidPart - locals.qgiven);
                state.mut().holdings.set(locals.qfirstId, locals.hq);
            }
            locals.bidGiven = (locals.qfirst != 0) ? locals.bidPart : 0;
        }
        if (locals.askPart > 0 && locals.askU > 0)
        {
            locals.qleft = locals.askU;
            locals.qgiven = 0;
            locals.qfirst = 0;
            for (locals.qk = 0; locals.qk < locals.led.askCount && locals.qk < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.qk++)
            {
                if (locals.qleft == 0) break;
                locals.qhid = locals.led.askHold.get(locals.led.askCount - 1 - locals.qk);
                locals.hq = state.get().holdings.get(locals.qhid);
                locals.qtake = (locals.hq.askShares < locals.qleft) ? locals.hq.askShares : locals.qleft;
                if (locals.qtake == 0) continue;
                locals.qleft = locals.qleft - locals.qtake;
                locals.qpart = div((uint128)locals.askPart * (uint128)locals.qtake, (uint128)locals.askU).low;
                locals.hq.askEscrow = sadd(locals.hq.askEscrow, locals.qpart);
                locals.qgiven = locals.qgiven + locals.qpart;
                state.mut().holdings.set(locals.qhid, locals.hq);
                if (locals.qfirst == 0) { locals.qfirst = 1; locals.qfirstId = locals.qhid; }
            }
            if (locals.qfirst != 0 && locals.qgiven < locals.askPart)
            {
                locals.hq = state.get().holdings.get(locals.qfirstId);
                locals.hq.askEscrow = sadd(locals.hq.askEscrow, locals.askPart - locals.qgiven);
                state.mut().holdings.set(locals.qfirstId, locals.hq);
            }
            locals.askGiven = (locals.qfirst != 0) ? locals.askPart : 0;
        }
        // Unowed remainder goes to recognised holders, or revenue if none.
        locals.restPart = locals.slice - locals.bidGiven - locals.askGiven;
        if (locals.restPart > 0)
        {
            if (locals.led.recognized > 0)
            {
                locals.scaled.high = locals.restPart;
                locals.scaled.low = 0;
                locals.led.accX64 = locals.led.accX64 + div(locals.scaled, (uint128)locals.led.recognized);
                locals.led.accruedX64 = locals.led.accruedX64 + locals.scaled;
            }
            else
            {
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.restPart);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.restPart);
                state.mut().totalPayoutsDistributed = (state.get().totalPayoutsDistributed > locals.restPart) ? state.get().totalPayoutsDistributed - locals.restPart : 0;
            }
            locals.led.escrow = locals.led.escrow - locals.restPart;
            state.mut().dividendEscrowTotal = (state.get().dividendEscrowTotal > locals.restPart) ? state.get().dividendEscrowTotal - locals.restPart : 0;
        }
        locals.led.unresolved = 0;
        locals.led.unresolvedRateX64 = 0;
        state.mut().sources.set(locals.kout.key, locals.led);
    }

    // Resting-bid fills: bounded by universe holdings and unsold asks.
    PRIVATE_FUNCTION_WITH_LOCALS(BidFills)
    {
        output.ok = 0;
        output.fills = 0;
        locals.rb.asset = input.asset;
        CALL(QxBidRest, locals.rb, locals.rbo);
        if (locals.rbo.returnCode != QPOOL_OK) return;
        locals.held = qpi.numberOfShares(input.asset, AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
        if (locals.held < 0) locals.held = 0;
        locals.cap = ((uint64)locals.held > input.led.recognized) ? (uint64)locals.held - input.led.recognized : 0;
        if (input.led.askCount > 0)
        {
            locals.ra.asset = input.asset;
            locals.ra.price = 0;
            CALL(QxAskRest, locals.ra, locals.rao);
            if (locals.rao.returnCode != QPOOL_OK) return;
            locals.unsold = (locals.rao.total < input.led.askTotal) ? locals.rao.total : input.led.askTotal;
            locals.cap = (locals.cap > locals.unsold) ? locals.cap - locals.unsold : 0;
        }
        locals.fills = (input.led.pendingQx > locals.rbo.total) ? input.led.pendingQx - locals.rbo.total : 0;
        if (locals.fills > locals.cap) locals.fills = locals.cap;
        output.fills = locals.fills;
        output.ok = 1;
    }

    // Credits silent fills to resting bids via ApplyHolding; no-op if none.
    PRIVATE_PROCEDURE_WITH_LOCALS(ReconcileLedgerQx)
    {
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = 0;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led)) return;
        if (locals.led.qxCount == 0) return;
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && locals.led.unsettled != 0) return;
        if (input.useUnrec != 0)
        {
            locals.u = input.unrec;
        }
        else
        {
            locals.bfIn.asset = input.asset;
            locals.bfIn.led = locals.led;
            CALL(BidFills, locals.bfIn, locals.bfOut);
            if (locals.bfOut.ok == 0) return;
            locals.u = locals.bfOut.fills;
        }
        if (locals.u == 0) return;
        locals.wIn.led = locals.led;
        locals.wIn.unrec = locals.u;
        CALL(QxWaterfall, locals.wIn, locals.wOut);
        locals.n = locals.led.qxCount;
        locals.ids = locals.led.qxHold;
        locals.al = locals.wOut.alloc;
        for (locals.i = 0; locals.i < locals.n; locals.i++)
        {
            if (locals.al.get(locals.i) == 0) continue;
            locals.o = state.get().holdings.get(locals.ids.get(locals.i));
            locals.apIn.holdingId = locals.ids.get(locals.i);
            locals.apIn.h = locals.o;
            locals.apIn.newShares = locals.o.shares + locals.al.get(locals.i);
            locals.apIn.newPending = locals.o.pendingShares - locals.al.get(locals.i);
            locals.apIn.markSettled = 0;
            locals.apIn.claimEscrow = 1;
            locals.apIn.retire = 0;
            CALL(ApplyHolding, locals.apIn, locals.apOut);
        }
    }

    // Credits silently-sold asks from globalUnattributed, fee upper-bounded per price level.
    PRIVATE_PROCEDURE_WITH_LOCALS(ReconcileLedgerAsks)
    {
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = 0;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led)) return;
        if (locals.led.askCount == 0) return;
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && locals.led.unsettled != 0) return;
        // Every fill of an ask pays QPOOL through one QX transfer: none since the mark, nothing sold.
        if (state.get().qxArrivals == locals.led.askArrivalMark) return;
        locals.restIn.asset = input.asset;
        locals.restIn.price = 0;
        CALL(QxAskRest, locals.restIn, locals.restOut);
        if (locals.restOut.returnCode != QPOOL_OK) return;
        locals.u = (locals.led.askTotal > locals.restOut.total) ? locals.led.askTotal - locals.restOut.total : 0;
        if (locals.u == 0)
        {
            // Nothing of ours traded since the mark: the QX arrivals since then were someone else's.
            locals.led.askArrivalMark = state.get().qxArrivals;
            state.mut().sources.set(locals.kout.key, locals.led);
            return;
        }
        CALL_OTHER_CONTRACT_FUNCTION_E(QX, Fees, locals.fIn, locals.fOut, feeErr);
        if (feeErr != NoCallError) return;
        locals.tradeFee = (uint64)locals.fOut.tradeFee;
        locals.wIn.led = locals.led;
        locals.wIn.sold = locals.u;
        CALL(QxAskWaterfall, locals.wIn, locals.wOut);
        locals.n = locals.led.askCount;
        locals.ids = locals.led.askHold;
        locals.al = locals.wOut.alloc;
        for (locals.i = 0; locals.i < locals.n && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            locals.o = state.get().holdings.get(locals.ids.get(locals.i));
            locals.gross.set(locals.i, smul(locals.al.get(locals.i), locals.o.askPrice));
            locals.give.set(locals.i, 0);
        }
        // QX charges floor(gross * tradeFee / 1e9) + 1 per matched trade. Summed over a level's trades that
        // is at most floor(levelGross * tradeFee / 1e9) + (trades at the level). Every trade that paid QPOOL
        // arrived as one QX transfer, so the trades behind these fills are at most min(shares sold, QX
        // arrivals since askArrivalMark), and at least one per filled level. Deducting that bound means a
        // ledger is never credited more than its fills paid, so it never draws another's parked QU.
        locals.levels = 0;
        locals.lv = 0;
        for (locals.i = 0; locals.i < locals.n && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            locals.endLevel = 1;
            if (locals.i + 1 < locals.n)
            {
                locals.o = state.get().holdings.get(locals.ids.get(locals.i));
                locals.o2 = state.get().holdings.get(locals.ids.get(locals.i + 1));
                if (locals.o2.askPrice == locals.o.askPrice) locals.endLevel = 0;
            }
            if (locals.endLevel == 0) continue;
            locals.lg = 0;
            for (locals.j = locals.lv; locals.j <= locals.i; locals.j++) locals.lg = sadd(locals.lg, locals.gross.get(locals.j));
            if (locals.lg > 0) locals.levels = locals.levels + 1;
            locals.lv = locals.i + 1;
        }
        locals.arrivals = (state.get().qxArrivals > locals.led.askArrivalMark) ? state.get().qxArrivals - locals.led.askArrivalMark : 0;
        locals.trades = (locals.arrivals < locals.u) ? locals.arrivals : locals.u;
        if (locals.trades < locals.levels) locals.trades = locals.levels;
        locals.extraLeft = locals.trades - locals.levels;
        // Per level: the fee bound, net split by gross proportion.
        locals.lv = 0;
        for (locals.i = 0; locals.i < locals.n && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            locals.endLevel = 1;
            if (locals.i + 1 < locals.n)
            {
                locals.o = state.get().holdings.get(locals.ids.get(locals.i));
                locals.o2 = state.get().holdings.get(locals.ids.get(locals.i + 1));
                if (locals.o2.askPrice == locals.o.askPrice) locals.endLevel = 0;
            }
            if (locals.endLevel == 0) continue;
            locals.lg = 0;
            for (locals.j = locals.lv; locals.j <= locals.i; locals.j++) locals.lg = sadd(locals.lg, locals.gross.get(locals.j));
            if (locals.lg > 0)
            {
                if (locals.tradeFee > 0 && locals.lg >= (uint64)div<sint64>(INT64_MAX, (sint64)locals.tradeFee))
                {
                    locals.lfee = div(locals.lg, (uint64)div<sint64>(1000000000LL, (sint64)locals.tradeFee)) + 1;      // QX's form above ~3e12 QU
                }
                else
                {
                    locals.lfee = div((uint128)locals.lg * (uint128)locals.tradeFee, (uint128)1000000000ULL).low + 1;
                }
                // +1 for each further trade the level may have had (at most one per share sold at it).
                locals.ls = 0;
                for (locals.j = locals.lv; locals.j <= locals.i; locals.j++) locals.ls = sadd(locals.ls, locals.al.get(locals.j));
                locals.e = (locals.ls > 1) ? locals.ls - 1 : 0;
                if (locals.e > locals.extraLeft) locals.e = locals.extraLeft;
                locals.extraLeft = locals.extraLeft - locals.e;
                locals.lfee = sadd(locals.lfee, locals.e);
                locals.lnet = (locals.lg > locals.lfee) ? locals.lg - locals.lfee : 0;
                locals.lgiven = 0;
                locals.lfirstSet = 0;
                for (locals.j = locals.lv; locals.j <= locals.i; locals.j++)
                {
                    if (locals.gross.get(locals.j) == 0) continue;
                    locals.part = div((uint128)locals.lnet * (uint128)locals.gross.get(locals.j), (uint128)locals.lg).low;
                    locals.give.set(locals.j, locals.part);
                    locals.lgiven = locals.lgiven + locals.part;
                    if (locals.lfirstSet == 0) { locals.lfirstSet = 1; locals.lfirst = locals.j; }
                }
                if (locals.lfirstSet != 0 && locals.lgiven < locals.lnet)
                {
                    locals.give.set(locals.lfirst, locals.give.get(locals.lfirst) + (locals.lnet - locals.lgiven));
                }
            }
            locals.lv = locals.i + 1;
        }
        // never more than the counter holds
        locals.potLeft = state.get().globalUnattributed;
        locals.takeFromPot = 0;
        for (locals.i = 0; locals.i < locals.n && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            locals.part = locals.give.get(locals.i);
            if (locals.part > locals.potLeft) locals.part = locals.potLeft;
            locals.give.set(locals.i, locals.part);
            locals.potLeft = locals.potLeft - locals.part;
            locals.takeFromPot = locals.takeFromPot + locals.part;
        }
        if (locals.takeFromPot > 0) state.mut().globalUnattributed = state.get().globalUnattributed - locals.takeFromPot;
        for (locals.i = 0; locals.i < locals.n && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            if (locals.al.get(locals.i) == 0) continue;
            locals.hid = locals.ids.get(locals.i);
            locals.o = state.get().holdings.get(locals.hid);
            locals.aaIn.holdingId = locals.hid;
            locals.aaIn.newAsk = locals.o.askShares - locals.al.get(locals.i);
            locals.aaIn.price = locals.o.askPrice;
            CALL(ApplyAsk, locals.aaIn, locals.aaOut);
            locals.o = state.get().holdings.get(locals.hid);
            locals.apIn.holdingId = locals.hid;
            locals.apIn.h = locals.o;
            locals.apIn.newShares = locals.o.shares;
            locals.apIn.newPending = locals.o.pendingShares;
            locals.apIn.markSettled = 0;
            locals.apIn.claimEscrow = 1;
            locals.apIn.retire = (locals.o.shares == 0 && locals.o.pendingShares == 0 && locals.o.askShares == 0) ? 1 : 0;
            CALL(ApplyHolding, locals.apIn, locals.apOut);
            if (locals.give.get(locals.i) > 0)
            {
                locals.crIn.holdingId = locals.hid;
                locals.crIn.h = locals.apOut.h;
                locals.crIn.received = locals.give.get(locals.i);
                CALL(CreditProceeds, locals.crIn, locals.crOut);
            }
        }
        // Everything QX has filled up to now is accounted for.
        if (state.get().sources.get(locals.kout.key, locals.led))
        {
            locals.led.askArrivalMark = state.get().qxArrivals;
            state.mut().sources.set(locals.kout.key, locals.led);
        }
    }

    // Parked escrow for a holding's source; sales refuse before writing.
    PRIVATE_FUNCTION_WITH_LOCALS(HoldingEscrow)
    {
        output.escrow = 0;
        locals.kin.asset = input.asset;
        locals.kin.ipoContractIndex = input.ipoContractIndex;
        locals.kin.payerIndex = input.payerIndex;
        locals.kin.dividendPayer = input.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid != 0 && state.get().sources.get(locals.kout.key, locals.led))
        {
            output.escrow = locals.led.escrow;
            // Earmarked qxEscrow/askEscrow excluded, except a seat trade counts its own.
            if (locals.led.qxCount > 0 || locals.led.askCount > 0)
            {
                locals.earmarked = 0;
                for (locals.i = 0; locals.i < locals.led.qxCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
                {
                    if (input.forSale == 0 && locals.led.qxHold.get(locals.i) == input.holdingId) continue;
                    locals.o = state.get().holdings.get(locals.led.qxHold.get(locals.i));
                    locals.earmarked = sadd(locals.earmarked, locals.o.qxEscrow);
                }
                for (locals.i = 0; locals.i < locals.led.askCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
                {
                    if (input.forSale == 0 && locals.led.askHold.get(locals.i) == input.holdingId) continue;
                    locals.o = state.get().holdings.get(locals.led.askHold.get(locals.i));
                    locals.earmarked = sadd(locals.earmarked, locals.o.askEscrow);
                }
                output.escrow = (output.escrow > locals.earmarked) ? output.escrow - locals.earmarked : 0;
            }
        }
    }

    PRIVATE_FUNCTION_WITH_LOCALS(IpoRowOf)
    {
        output.found = 0;
        output.row = 0;
        output.hasFree = 0;
        output.free = 0;
        for (locals.i = 0; locals.i < QPOOL_MAX_IPO_TARGETS; locals.i++)
        {
            locals.r = state.get().ipoTargets.get(locals.i);
            if (locals.r.ipoContractIndex == input.index && input.index != 0)
            {
                output.found = 1;
                output.row = locals.i;
                return;
            }
            if (locals.r.ipoContractIndex == 0 && output.hasFree == 0)
            {
                output.hasFree = 1;
                output.free = locals.i;
            }
        }
    }

    // Scans 676 slots for QPOOL's bids; unlisted prices belong elsewhere.
    PRIVATE_FUNCTION_WITH_LOCALS(IpoSeatsNow)
    {
        output.seats = 0;
        output.value = 0;
        output.live = 0;
        for (locals.k = 0; locals.k < QPOOL_MAX_IPO_BIDS; locals.k++) output.seatsNow.set(locals.k, 0);
        locals.n = (input.bids.count < QPOOL_MAX_IPO_BIDS) ? input.bids.count : QPOOL_MAX_IPO_BIDS;
        for (locals.i = 0; locals.i < (uint64)NUMBER_OF_COMPUTORS; locals.i++)
        {
            if (qpi.ipoBidId((uint32)input.ipoContractIndex, (uint32)locals.i) != SELF) continue;
            locals.price = qpi.ipoBidPrice((uint32)input.ipoContractIndex, (uint32)locals.i);
            if (locals.price <= 0) continue;
            for (locals.k = 0; locals.k < locals.n; locals.k++)
            {
                if (input.bids.prices.get(locals.k) != (uint64)locals.price) continue;
                output.seatsNow.set(locals.k, output.seatsNow.get(locals.k) + 1);
                break;
            }
        }
        for (locals.k = 0; locals.k < locals.n; locals.k++)
        {
            output.seats = output.seats + output.seatsNow.get(locals.k);
            output.value = sadd(output.value, smul(output.seatsNow.get(locals.k), input.bids.prices.get(locals.k)));
            if (output.seatsNow.get(locals.k) != 0) output.live = output.live + 1;
        }
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetPool)
    {
        if (input.poolId >= QPOOL_MAX_POOLS) return;
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) return;
        output.found = 1;
        output.creator = locals.pool.creator;
        output.poolName = locals.pool.poolName;
        output.uncommittedTotal = locals.pool.uncommittedTotal;
        output.committedTotal = locals.pool.committedTotal;
        output.contributorCount = locals.pool.contributorCount;
        output.holdingCount = locals.pool.holdingCount;
        output.permissioned = locals.pool.permissioned;
        output.offerCount = locals.pool.offerCount;
        output.admittedCount = locals.pool.admittedCount;
        output.ownershipRows = locals.pool.ownershipRows;
        output.depositCount = locals.pool.depositCount;
        output.admin0 = locals.pool.admin0;
        output.admin1 = locals.pool.admin1;
        output.admin2 = locals.pool.admin2;
        output.ipoHoldings = locals.pool.ipoHoldings;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetMember)
    {
        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        if (!state.get().contributions.get(locals.key, locals.c)) return;
        output.found = 1;
        output.uncommitted = locals.c.uncommitted;
        output.committed = locals.c.committed;
        output.locked = ((uint64)qpi.tick() <= locals.c.lockExpiryTick) ? locals.c.lockedForVotes : 0;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetHolding)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) return;
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0 && locals.h.active == 0) return;
        output.found = 1;
        output.poolId = locals.h.poolId;
        output.issuer = locals.h.asset.issuer;
        output.assetName = locals.h.asset.assetName;
        output.shares = locals.h.shares;
        output.costBasis = locals.h.costBasis;
        output.totalPayouts = locals.h.totalPayouts;
        output.pendingShares = locals.h.pendingShares;
        output.ipoContractIndex = locals.h.ipoContractIndex;
        output.active = locals.h.active;
        output.ipoMaxPrice = locals.h.ipoMaxPrice;
        output.ipoAtRisk = locals.h.ipoAtRisk;
        output.ipoAvailable = locals.h.ipoAvailable;
        output.deposited = locals.h.deposited;
        output.ipoSettled = locals.h.ipoSettled;
        output.payerIndex = locals.h.payerIndex;
        output.rows = locals.h.rows;
        output.askShares = locals.h.askShares;
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid != 0 && state.get().sources.get(locals.kout.key, locals.led))
        {
            output.sourceEscrow = locals.led.escrow;
            // Only the holding with pendingShares owns this ledger's resting bid.
            if (locals.h.pendingShares > 0 && locals.h.ipoContractIndex == 0)
            {
                output.qxBidPrice = locals.h.qxBidPrice;
                output.qxBidTick = locals.h.qxBidTick;
            }
            if (locals.h.askShares > 0)
            {
                output.askPrice = locals.h.askPrice;
                output.askTick = locals.h.askTick;
            }
            // Shows payout as of right now, matching GetPosition/ClaimPayout.
            locals.mIn.h = locals.h;
            locals.mIn.led = locals.led;
            CALL(SyncMath, locals.mIn, locals.mOut);
            output.totalPayouts = sadd(locals.h.totalPayouts, locals.mOut.credited.high);
        }
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetPosition)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) return;
        locals.h = state.get().holdings.get(input.holdingId);
        output.costBasis = locals.h.costBasis;
        output.holdingAskShares = locals.h.askShares;
        locals.ok.member = input.member;
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own)) return;
        output.found = 1;
        output.cost = locals.own.cost;
        output.voteLockUntilTick = locals.own.voteLockUntilTick;
        // Shows what ClaimPayout would pay right now, unsynced dividends included.
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid != 0 && state.get().sources.get(locals.kout.key, locals.mIn.led))
        {
            locals.mIn.h = locals.h;
            CALL(SyncMath, locals.mIn, locals.mOut);
            locals.h.payoutPerCostX64 = locals.mOut.ppc;
        }
        locals.pending = (uint128)locals.own.cost
            * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
        output.owed = sadd(locals.own.claimable, locals.pending.high);
        locals.fk.seller = input.member;
        locals.fk.holdingId = input.holdingId;
        if (state.get().offers.get(locals.fk, locals.f))
        {
            output.offeredCostUnits = locals.f.costUnits;
            output.askPrice = locals.f.askPrice;
            output.offeredShares = locals.h.shares;       // live shares, not a stale copy (BuyPosition_input)
        }
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetProposal)
    {
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) return;
        locals.p = state.get().poolProposals.get(input.proposalId);
        if (locals.p.kind == 0) return;
        output.found = 1;
        output.poolId = locals.p.poolId;
        output.kind = locals.p.kind;
        output.proposer = locals.p.proposer;
        output.issuer = locals.p.asset.issuer;
        output.assetName = locals.p.asset.assetName;
        output.quAmount = locals.p.quAmount;
        output.shares = locals.p.shares;
        output.price = locals.p.price;
        output.holdingId = locals.p.holdingId;
        output.yesWeight = locals.p.yesWeight;
        output.noWeight = locals.p.noWeight;
        output.eligibleWeight = locals.p.eligibleWeight;
        output.openTick = locals.p.openTick;
        output.status = locals.p.status;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetStats)
    {
        output.poolCount = state.get().poolCount;
        output.holdingCount = state.get().holdingCount;
        output.proposalCount = state.get().proposalCount;
        output.totalContributed = state.get().totalContributed;
        output.totalDeployed = state.get().totalDeployed;
        output.totalPayoutsDistributed = state.get().totalPayoutsDistributed;
        output.globalUnattributed = state.get().globalUnattributed;
        output.ipoRefundEscrow = state.get().ipoRefundEscrow;
        output.totalIpoRefunded = state.get().totalIpoRefunded;
        output.pendingRevenue = state.get().pendingRevenue;
        output.totalRevenue = state.get().totalRevenue;
        output.totalManagementFees = state.get().totalManagementFees;
        output.totalDistributedToShareholders = state.get().totalDistributedToShareholders;
        output.totalBurned = state.get().totalBurned;
        output.dividendEscrowTotal = state.get().dividendEscrowTotal;
        output.totalUnownedSwept = state.get().totalUnownedSwept;
        output.qpayBuyPot = state.get().qpayBuyPot;
        output.qpayUnburned = state.get().qpayUnburned;
        output.totalQpayhubDeposited = state.get().totalQpayhubDeposited;
        output.totalQpaySpent = state.get().totalQpaySpent;
        output.totalQpayBurned = state.get().totalQpayBurned;
        // Sums unsettled holdings of targets whose epoch has passed.
        output.readyUnsettled = 0;
        for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
        {
            locals.row = state.get().ipoTargets.get(locals.t);
            if (locals.row.ipoContractIndex != 0 && locals.row.snapshotEpoch != 0 && (uint64)qpi.epoch() > locals.row.snapshotEpoch)
            {
                output.readyUnsettled = sadd(output.readyUnsettled, locals.row.unsettled);
            }
        }
        output.autoSettleEpoch = state.get().autoSettleEpoch;
        output.autoSettleDone = state.get().autoSettleDone;
        output.autoSettleSkipped = state.get().autoSettleSkipped;
        output.autoSettleTotal = state.get().autoSettleTotal;
        output.restingAsks = state.get().restingAsks;
        output.restingBids = state.get().restingBids;
        output.totalQtreatDeposited = state.get().totalQtreatDeposited;
        output.totalQdogeSpent = state.get().totalQdogeSpent;
        output.totalQdogeBought = state.get().totalQdogeBought;
        output.totalQdogeBurned = state.get().totalQdogeBurned;
        output.revenueDeficit = state.get().revenueDeficit;
        output.ipoReconcileChanged = state.get().ipoReconcileChanged;
        output.ipoReconcileFallbacks = state.get().ipoReconcileFallbacks;
        output.qdogeBuyPot = state.get().qdogeBuyPot;
        output.totalDevPaid = state.get().totalDevPaid;
        output.totalQpayBought = state.get().totalQpayBought;
        output.feeReserveTarget = state.get().feeReserveTarget;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetSource)
    {
        locals.key.source = input.source;
        locals.key.kind = input.kind;
        locals.key.assetName = input.assetName;
        if (!state.get().sources.get(locals.key, locals.led)) return;
        output.found = 1;
        output.assetName = locals.led.assetName;
        output.holdings = locals.led.holdings;
        output.recognized = locals.led.recognized;
        output.unsettled = locals.led.unsettled;
        output.escrow = locals.led.escrow;
        output.pendingQx = locals.led.pendingQx;
        output.qxCount = locals.led.qxCount;
        output.askCount = locals.led.askCount;
        output.unresolved = locals.led.unresolved;
        output.askTotal = locals.led.askTotal;
        output.accHigh = locals.led.accX64.high;
        output.accLow = locals.led.accX64.low;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetIpoTarget)
    {
        locals.rIn.index = input.ipoContractIndex;
        CALL(IpoRowOf, locals.rIn, locals.rOut);
        if (locals.rOut.found == 0) return;
        locals.row = state.get().ipoTargets.get(locals.rOut.row);
        output.found = 1;
        output.unsettled = locals.row.unsettled;
        output.bidEpoch = locals.row.bidEpoch;
        output.snapshotEpoch = locals.row.snapshotEpoch;
        output.finalPrice = locals.row.finalPrice;
        if (input.price != 0)
        {
            locals.key.ipoContractIndex = input.ipoContractIndex;
            locals.key.price = input.price;
            if (state.get().ipoSeats.get(locals.key, locals.seat))
            {
                output.seats = locals.seat.shares;
                output.spent = locals.seat.spent;
            }
        }
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetIpoBids)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) return;
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.active == 0 || locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0) return;
        if (!state.get().ipoBids.get(input.holdingId, locals.bids)) return;
        output.found = 1;
        output.ipoContractIndex = locals.h.ipoContractIndex;
        output.budget = locals.h.costBasis;
        output.maxPrice = locals.h.ipoMaxPrice;
        output.seats = locals.bids.seats;
        output.freeFunds = locals.h.ipoAvailable;
        output.atRisk = locals.h.ipoAtRisk;
        output.refundPot = state.get().ipoRefundEscrow;
        output.count = locals.bids.count;
        output.prices = locals.bids.prices;
        output.seatsAt = locals.bids.seatsAt;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetIpoLiveStanding)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) return;
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.active == 0 || locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0) return;
        if (!state.get().ipoBids.get(input.holdingId, locals.bids)) return;
        output.found = 1;
        if (qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, 0) < 0)
        {
            // Window closed (or index invalid) -- no live book left to scan.
            output.live = 0;
            output.seats = locals.bids.seats;
            output.value = locals.h.ipoAtRisk;
            return;
        }
        output.live = 1;
        locals.snIn.ipoContractIndex = locals.h.ipoContractIndex;
        locals.snIn.bids = locals.bids;
        CALL(IpoSeatsNow, locals.snIn, locals.snOut);
        output.seats = locals.snOut.seats;
        output.value = locals.snOut.value;
    }

    // Registry state: pairing progress, index's name, assetName's status.
    PUBLIC_FUNCTION_WITH_LOCALS(GetNameRegistry)
    {
        output.pairEpoch = state.get().namePairEpoch;
        output.paired = state.get().namePaired;
        output.queueLength = state.get().nameQueueLen;
        output.queueEpoch = state.get().nameQueueEpoch;
        output.overflow = state.get().nameQueueOverflow;
        output.baselineDone = state.get().nameBaselineDone;
        output.mismatches = state.get().nameMismatches;
        output.lastMismatchEpoch = state.get().nameLastMismatchEpoch;
        output.lastMismatchNew = state.get().nameLastMismatchNew;
        output.lastMismatchQueued = state.get().nameLastMismatchQueued;
        locals.nxIn.index = input.index;
        CALL(NameOfIndex, locals.nxIn, locals.nxOut);
        output.name = locals.nxOut.name;
        output.nameSource = locals.nxOut.source;
        if (input.assetName == 0 || input.assetName > QPOOL_MAX_ASSET_NAME) return;
        locals.kiIn.name = input.assetName;
        CALL(KnownContractIndex, locals.kiIn, locals.kiOut);
        if (locals.kiOut.index != 0)
        {
            output.nameState = 1;
            output.nameIndex = locals.kiOut.index;
            return;
        }
        if (!state.get().contractNames.get(input.assetName, locals.mapped)) return;
        output.nameState = (locals.mapped != 0) ? 2 : 3;
        output.nameIndex = locals.mapped;
    }

    // Walks occupied offer slots only (nextElementIndex); cost is current population.
    PUBLIC_FUNCTION_WITH_LOCALS(GetPoolOffers)
    {
        output.count = 0;
        locals.idx = state.get().offers.nextElementIndex(NULL_INDEX);
        for (locals.steps = 0; locals.steps < QPOOL_MAX_OFFERS && locals.idx != NULL_INDEX; locals.steps++)
        {
            locals.o = state.get().offers.value(locals.idx);
            if (locals.o.poolId == input.poolId && output.count < QPOOL_MAX_OFFERS_PER_POOL)
            {
                locals.k = state.get().offers.key(locals.idx);
                locals.h = state.get().holdings.get(locals.k.holdingId);
                output.seller.set(output.count, locals.k.seller);
                output.holdingId.set(output.count, locals.k.holdingId);
                output.costUnits.set(output.count, locals.o.costUnits);
                output.askPrice.set(output.count, locals.o.askPrice);
                output.shares.set(output.count, locals.h.shares);
                output.count = output.count + 1;
            }
            locals.idx = state.get().offers.nextElementIndex(locals.idx);
        }
    }

    // ======================== Pool membership ========================
    // Roster membership = a Contribution record; EnsureMember is only writer.

    // Read-only: is member new, is there room? Call before moving anything.
    PRIVATE_FUNCTION_WITH_LOCALS(JoinCheck)
    {
        output.isNew = 0;
        output.full = 0;
        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        if (state.get().contributions.contains(locals.key)) return;
        output.isNew = 1;
        if (state.get().pools.get(input.poolId).contributorCount >= QPOOL_MAX_CONTRIBUTORS_PER_POOL
            || state.get().contributions.population() >= QPOOL_MAX_CONTRIBUTIONS)
        {
            output.full = 1;
        }
    }

    // The only place that adds a member; existing members are untouched.
    PRIVATE_PROCEDURE_WITH_LOCALS(EnsureMember)
    {
        output.returnCode = QPOOL_OK;
        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        locals.pool = state.get().pools.get(input.poolId);
        output.pool = locals.pool;
        if (state.get().contributions.contains(locals.key)) return;
        if (locals.pool.contributorCount >= QPOOL_MAX_CONTRIBUTORS_PER_POOL
            || state.get().contributions.population() >= QPOOL_MAX_CONTRIBUTIONS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.c.uncommitted = 0;
        locals.c.committed = 0;
        locals.c.lockedForVotes = 0;
        locals.c.lockStartTick = 0;
        locals.c.lockExpiryTick = 0;
        locals.c.lastDepositTick = 0;
        locals.c.freshQu = 0;
        locals.c.memberIdx = locals.pool.contributorCount;
        if (state.mut().contributions.set(locals.key, locals.c) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;      // cannot happen after the check above
        }
        state.mut().members.set(input.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL + locals.pool.contributorCount, input.member);
        locals.pool.contributorCount = locals.pool.contributorCount + 1;
        state.mut().pools.set(input.poolId, locals.pool);
        if (input.fee > 0)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, input.fee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, input.fee);
        }
        output.pool = locals.pool;
    }

    // O(roster).
    PRIVATE_PROCEDURE_WITH_LOCALS(ReleaseVotes)
    {
        locals.released = 0;
        locals.pool = state.get().pools.get(input.poolId);
        locals.base = input.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        locals.voteEnd = input.openTick + QPOOL_VOTE_WINDOW;
        locals.vk.proposalId = input.openTick * QPOOL_MAX_PROPOSALS + input.slot;
        for (locals.j = 0; locals.j < locals.pool.contributorCount; locals.j++)
        {
            locals.vk.voter = state.get().members.get(locals.base + locals.j);
            if (!state.get().votes.get(locals.vk, locals.v)) continue;
            if (input.which == 1 && locals.v.approve != 0) continue;
            if (input.kind <= QPOOL_KIND_BUY_IPO)
            {
                locals.ck.member = locals.vk.voter;
                locals.ck.poolId = input.poolId;
                if (state.get().contributions.get(locals.ck, locals.c))
                {
                    // Only the member's own roster slot (never double-release).
                    if (locals.c.memberIdx != locals.j) continue;
                    if ((uint64)locals.c.lockStartTick <= locals.voteEnd && (uint64)qpi.tick() <= locals.c.lockExpiryTick)
                    {
                        locals.c.lockedForVotes = (locals.c.lockedForVotes > locals.v.weight)
                            ? locals.c.lockedForVotes - locals.v.weight : 0;
                        state.mut().contributions.set(locals.ck, locals.c);
                    }
                }
            }
            state.mut().votes.removeByKey(locals.vk);
            locals.released = locals.released + 1;
        }
        if (locals.released > 0)
        {
            locals.pool = state.get().pools.get(input.poolId);
            locals.pool.voteRows = (locals.pool.voteRows > locals.released) ? locals.pool.voteRows - locals.released : 0;
            state.mut().pools.set(input.poolId, locals.pool);
        }
    }

    PUBLIC_PROCEDURE_WITH_LOCALS(CreatePool)
    {
        // Paid in QU only.
        if ((uint64)qpi.invocationReward() < QPOOL_CREATE_POOL_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (input.poolName == 0 || input.permissioned > 1)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // No two active pools may share a name -- confusing otherwise. The same walk finds the lowest free slot.
        locals.freeSlot = QPOOL_MAX_POOLS;
        for (locals.i = 0; locals.i < QPOOL_MAX_POOLS; locals.i++)
        {
            if (state.get().pools.get(locals.i).active == 0)
            {
                if (locals.freeSlot == QPOOL_MAX_POOLS) locals.freeSlot = locals.i;
            }
            else if (state.get().pools.get(locals.i).poolName == input.poolName)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_DUPLICATE_NAME; return;
            }
        }
        locals.i = locals.freeSlot;
        if (locals.i >= QPOOL_MAX_POOLS)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }

        if ((uint64)qpi.invocationReward() > QPOOL_CREATE_POOL_FEE)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - (sint64)QPOOL_CREATE_POOL_FEE);
        }
        state.mut().pendingRevenue = sadd(state.get().pendingRevenue, QPOOL_CREATE_POOL_FEE);
        state.mut().totalRevenue = sadd(state.get().totalRevenue, QPOOL_CREATE_POOL_FEE);

        // A reused slot starts from scratch (locals.pool is still all zero here).
        locals.pool.creator = qpi.invocator();
        locals.pool.poolName = input.poolName;
        locals.pool.permissioned = input.permissioned;
        locals.pool.active = 1;
        state.mut().pools.set(locals.i, locals.pool);
        state.mut().poolCount = state.get().poolCount + 1;

        output.poolId = locals.i;
        output.returnCode = QPOOL_OK;
    }

    // Contributes QU; first contribution joins (pays JOIN_FEE), later ones don't.
    PUBLIC_PROCEDURE_WITH_LOCALS(Contribute)
    {
        if (input.poolId >= QPOOL_MAX_POOLS)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // Is he a member already? (one lookup; read-only)
        locals.jcIn.poolId = input.poolId;
        locals.jcIn.member = qpi.invocator();
        CALL(JoinCheck, locals.jcIn, locals.jcOut);
        // Permissioned pool: non-members need the allow-list; existing members always count.
        if (locals.pool.permissioned != 0 && locals.jcOut.isNew != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.key.member = qpi.invocator();
            locals.key.poolId = input.poolId;
            if (!state.get().admitted.contains(locals.key))
            {
                if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }

        // New members pay JOIN_FEE once; repeat contributions pay nothing.
        locals.joinFee = (locals.jcOut.isNew != 0) ? QPOOL_JOIN_FEE : 0;
        if ((uint64)qpi.invocationReward() < locals.joinFee + QPOOL_MIN_CONTRIBUTION)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // Capacity checked before QU is kept; a full roster refunds.
        if (locals.jcOut.full != 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.amount = (uint64)qpi.invocationReward() - locals.joinFee;

        if (locals.jcOut.isNew != 0)
        {
            locals.emIn.poolId = input.poolId;
            locals.emIn.member = qpi.invocator();
            locals.emIn.fee = locals.joinFee;
            CALL(EnsureMember, locals.emIn, locals.emOut);
            if (locals.emOut.returnCode != QPOOL_OK)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = locals.emOut.returnCode; return;      // cannot happen after JoinCheck; nothing was written
            }
            locals.pool = locals.emOut.pool;
        }
        locals.key.member = qpi.invocator();
        locals.key.poolId = input.poolId;
        state.get().contributions.get(locals.key, locals.c);
        locals.c.uncommitted = sadd(locals.c.uncommitted, locals.amount);
        // Money that arrives now has no vote on a proposal that is open already (see Vote).
        if ((uint64)qpi.tick() - (uint64)locals.c.lastDepositTick > QPOOL_VOTE_WINDOW) locals.c.freshQu = 0;
        locals.c.freshQu = sadd(locals.c.freshQu, locals.amount);
        locals.c.lastDepositTick = qpi.tick();
        state.mut().contributions.set(locals.key, locals.c);
        locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, locals.amount);
        state.mut().pools.set(input.poolId, locals.pool);
        state.mut().totalContributed = sadd(state.get().totalContributed, locals.amount);

        output.uncommitted = locals.c.uncommitted;
        output.returnCode = QPOOL_OK;
    }

    // Joins a pool for just JOIN_FEE, no contribution attached -- Contribute (now
    // always a repeat-member top-up in this path) is the separate, optional next step.
    PUBLIC_PROCEDURE_WITH_LOCALS(JoinPool)
    {
        if (input.poolId >= QPOOL_MAX_POOLS)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        locals.jcIn.poolId = input.poolId;
        locals.jcIn.member = qpi.invocator();
        CALL(JoinCheck, locals.jcIn, locals.jcOut);
        if (locals.jcOut.isNew == 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_ALREADY_MEMBER; return;
        }
        if (locals.pool.permissioned != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.key.member = qpi.invocator();
            locals.key.poolId = input.poolId;
            if (!state.get().admitted.contains(locals.key))
            {
                if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }
        if ((uint64)qpi.invocationReward() < QPOOL_JOIN_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // Capacity checked before QU is kept; a full roster refunds.
        if (locals.jcOut.full != 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.emIn.poolId = input.poolId;
        locals.emIn.member = qpi.invocator();
        locals.emIn.fee = QPOOL_JOIN_FEE;
        CALL(EnsureMember, locals.emIn, locals.emOut);
        if (locals.emOut.returnCode != QPOOL_OK)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = locals.emOut.returnCode; return;      // cannot happen after JoinCheck; nothing was written
        }
        // This procedure takes no contribution -- anything above the fee goes back.
        if ((uint64)qpi.invocationReward() > QPOOL_JOIN_FEE)
        {
            qpi.transfer(qpi.invocator(), (uint64)qpi.invocationReward() - QPOOL_JOIN_FEE);
        }
        output.returnCode = QPOOL_OK;
    }

    // Withdraws uncommitted QU; committed capital exits via the position market.
    PUBLIC_PROCEDURE_WITH_LOCALS(WithdrawUncommitted)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS || input.amount == 0)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        locals.key.member = qpi.invocator();
        locals.key.poolId = input.poolId;
        if (!state.get().contributions.get(locals.key, locals.c))
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }
        if (locals.c.uncommitted < input.amount)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        // Vote-locked QU can't be withdrawn until the vote resolves.
        locals.locked = ((uint64)qpi.tick() <= locals.c.lockExpiryTick) ? locals.c.lockedForVotes : 0;
        locals.available = (locals.c.uncommitted > locals.locked)
            ? locals.c.uncommitted - locals.locked : 0;
        if (locals.available < input.amount)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }

        // Effects before the transfer.
        locals.c.uncommitted = locals.c.uncommitted - input.amount;
        state.mut().contributions.set(locals.key, locals.c);
        locals.totalBefore = locals.pool.uncommittedTotal;
        locals.pool.uncommittedTotal = (locals.pool.uncommittedTotal > input.amount)
            ? locals.pool.uncommittedTotal - input.amount : 0;
        state.mut().pools.set(input.poolId, locals.pool);

        if (qpi.transfer(qpi.invocator(), (sint64)input.amount) < 0)
        {
            // Failed payment restores both records untouched.
            locals.c.uncommitted = locals.c.uncommitted + input.amount;
            state.mut().contributions.set(locals.key, locals.c);
            locals.pool.uncommittedTotal = locals.totalBefore;
            state.mut().pools.set(input.poolId, locals.pool);
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }
        output.withdrawn = input.amount;
        output.returnCode = QPOOL_OK;
    }

    // Creator curates the allow-list; new entrants can't dilute holdings.
    PUBLIC_PROCEDURE_WITH_LOCALS(SetAdmission)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS || input.member == NULL_ID || input.allowed > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        // Only a permissioned pool takes new entries; revoke works regardless.
        if (locals.pool.permissioned == 0 && input.allowed != 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }

        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        if (input.allowed == 0)
        {
            // Revoke blocks future joining only; owned seats are untouched.
            if (!state.get().admitted.contains(locals.key)) { output.returnCode = QPOOL_OK; return; }
            state.mut().admitted.removeByKey(locals.key);
            locals.pool.admittedCount = (locals.pool.admittedCount > 0) ? locals.pool.admittedCount - 1 : 0;
            state.mut().pools.set(input.poolId, locals.pool);
            output.returnCode = QPOOL_OK; return;
        }
        // Already admitted: nothing to change, nothing written.
        if (state.get().admitted.contains(locals.key)) { output.returnCode = QPOOL_OK; return; }
        // Pool's own quota first, then the shared table as defense-in-depth.
        if (locals.pool.admittedCount >= QPOOL_MAX_ADMITTED_PER_POOL
            || state.get().admitted.population() >= QPOOL_MAX_ADMITTED)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        if (state.mut().admitted.set(locals.key, 1) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.pool.admittedCount = locals.pool.admittedCount + 1;
        state.mut().pools.set(input.poolId, locals.pool);
        output.returnCode = QPOOL_OK;
    }

    // Toggles open/permissioned; only gates future joining, never existing seats.
    PUBLIC_PROCEDURE_WITH_LOCALS(SetPermissioned)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS || input.permissioned > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }

        if (locals.pool.permissioned == input.permissioned) { output.returnCode = QPOOL_OK; return; }      // nothing changes: nothing is written
        locals.pool.permissioned = input.permissioned;
        state.mut().pools.set(input.poolId, locals.pool);
        output.returnCode = QPOOL_OK;
    }

    // Frees an untouched pool's slot; fee is not refunded. Creator only.
    PUBLIC_PROCEDURE_WITH_LOCALS(CloseEmptyPool)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }
        if (locals.pool.contributorCount != 0 || locals.pool.holdingCount != 0 || locals.pool.admittedCount != 0
            || locals.pool.uncommittedTotal != 0 || locals.pool.committedTotal != 0
            || locals.pool.offerCount != 0 || locals.pool.ownershipRows != 0 || locals.pool.depositCount != 0
            || locals.pool.ipoHoldings != 0)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        state.mut().pools.set(input.poolId, locals.blank);       // locals start zeroed, so blank pool is all-zero
        state.mut().poolCount = (state.get().poolCount > 0) ? state.get().poolCount - 1 : 0;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Governance ========================

    // BUY votes weigh uncommitted QU; SELL weigh target cost basis.
    PUBLIC_PROCEDURE_WITH_LOCALS(Propose)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS || input.kind < QPOOL_KIND_BUY_QSWAP
            || input.kind > QPOOL_KIND_SELL_QX_LIMIT)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // Only members may propose.
        locals.key.member = qpi.invocator();
        locals.key.poolId = input.poolId;
        if (!state.get().contributions.get(locals.key, locals.c))
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }
        // One live proposal per member/pool (spam guard); used slots form
        // an array prefix, so the scan stops at first free slot.
        for (locals.i = 0; locals.i < QPOOL_MAX_PROPOSALS; locals.i++)
        {
            if (state.get().poolProposals.get(locals.i).kind == 0) break;
            if (state.get().poolProposals.get(locals.i).poolId != input.poolId) continue;
            if (state.get().poolProposals.get(locals.i).proposer != qpi.invocator()) continue;
            locals.slotStatus = state.get().poolProposals.get(locals.i).status;
            if ((locals.slotStatus == QPOOL_PROP_OPEN || locals.slotStatus == QPOOL_PROP_PASSED)
                && (uint64)qpi.tick() - state.get().poolProposals.get(locals.i).openTick <= QPOOL_PROPOSAL_LIFETIME)
            {
                output.returnCode = QPOOL_ERR_PROPOSAL_PENDING; return;
            }
        }

        // Per-kind validation.
        if (input.kind == QPOOL_KIND_BUY_QSWAP || input.kind == QPOOL_KIND_BUY_QX)
        {
            // shares=min-out (anti-sandwich). Contract shares (NULL_ID issuer) are QX-only.
            locals.contractShares = (input.asset.issuer == NULL_ID) ? 1 : 0;
            if (input.quAmount == 0 || input.quAmount > locals.pool.uncommittedTotal
                || input.asset.assetName == 0 || input.shares == 0
                || (locals.contractShares != 0 && input.kind == QPOOL_KIND_BUY_QSWAP)
                || (locals.contractShares == 0 && input.holdingId != 0))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            if (input.kind == QPOOL_KIND_BUY_QX && input.price == 0)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // QSWAP keeps a flat fee per swap: a small buy would mostly pay it. shares (the min-out) is for
            // quAmount - QPOOL_QSWAP_SELL_FEE, the part QSWAP actually swaps.
            if (input.kind == QPOOL_KIND_BUY_QSWAP && input.quAmount < QPOOL_QSWAP_MIN_BUY)
            {
                output.returnCode = QPOOL_ERR_BUY_TOO_SMALL; return;
            }
            // Pre-checks what Execute would refuse, so vote isn't wasted -- using
            // the SAME registry-resolved payer Execute will actually use, so this
            // can't predict success on a key Execute would reject.
            locals.srcIn.dividendPayer = NULL_ID;
            if (locals.contractShares == 0)
            {
                locals.rdpIn.issuer = input.asset.issuer;
                locals.rdpIn.assetName = input.asset.assetName;
                CALL(ResolveDividendPayer, locals.rdpIn, locals.rdpOut);
                locals.srcIn.dividendPayer = locals.rdpOut.payer;
            }
            locals.srcIn.asset = input.asset;
            locals.srcIn.ipoContractIndex = 0;
            locals.srcIn.payerIndex = (locals.contractShares != 0) ? input.holdingId : 0;
            locals.srcIn.qxBid = (input.kind == QPOOL_KIND_BUY_QX) ? 1 : 0;
            locals.srcIn.poolId = input.poolId;
            locals.srcIn.price = input.price;
            CALL(CheckSource, locals.srcIn, locals.srcOut);
            if (locals.srcOut.returnCode != QPOOL_OK)
            {
                output.returnCode = locals.srcOut.returnCode; return;
            }
        }
        else if (input.kind == QPOOL_KIND_BUY_IPO)
        {
            // Target index must be registered after this pool (bidInIPO rule).
            // asset must be all-zero; the share name is read from chain later.
            // shares is a cap: quAmount must equal price*shares exactly, so a pool can bid
            // for fewer shares than its budget would buy. Execute bids
            // min(quAmount, yesSum)/price shares: exactly `shares` when fully funded, fewer
            // under partial funding. What is finally won is settled by the core's IPO
            // clearing and ReconcileIpoTarget, not by this number.
            if (input.price == 0 || input.price > QPOOL_IPO_MAX_PRICE
                || input.holdingId <= (uint64)SELF_INDEX || input.holdingId > QPOOL_MAX_CONTRACT_INDEX
                || input.asset.assetName != 0 || input.asset.issuer != NULL_ID
                || input.shares == 0 || input.shares > QPOOL_IPO_MAX_QUANTITY
                || input.quAmount != smul(input.price, input.shares)
                || input.quAmount > locals.pool.uncommittedTotal)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // Dust bids can't claim the epoch's one IPO target (Execute and RebidIpo check it again).
            if (input.quAmount < QPOOL_IPO_MIN_BID)
            {
                output.returnCode = QPOOL_ERR_IPO_BID_TOO_SMALL; return;
            }
            // Bids attributed by price; can't collide with a live bid (advisory).
            locals.ipoKey.ipoContractIndex = input.holdingId;
            locals.ipoKey.price = input.price;
            if (state.get().ipoPrices.contains(locals.ipoKey))
            {
                output.returnCode = QPOOL_ERR_IPO_PRICE_TAKEN; return;
            }
            // At most MAX_IPO_TARGETS targets can have unsettled holdings; Execute refuses
            // further ones (binding); a row can change while voting (advisory here).
            locals.rowIn.index = input.holdingId;
            CALL(IpoRowOf, locals.rowIn, locals.rowOut);
            if (locals.rowOut.found == 0 && locals.rowOut.hasFree == 0)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            if (state.get().ipoBids.population() >= QPOOL_MAX_IPO_HOLDINGS)      // (advisory too: Execute is binding)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // A pool may have at most MAX_IPO_HOLDINGS_PER_POOL unsettled IPOs,
            // so none can fill the shared table (advisory; Execute binding).
            if (locals.pool.ipoHoldings >= QPOOL_MAX_IPO_HOLDINGS_PER_POOL)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // Target's dividend ledger takes the holding; a full payer table
            // is refused now, not after the vote. No name to check yet --
            // every pool bidding the same IPO gets whatever name the chain issues.
            locals.srcIn.asset = input.asset;
            locals.srcIn.ipoContractIndex = input.holdingId;
            locals.srcIn.payerIndex = 0;
            locals.srcIn.qxBid = 0;
            CALL(CheckSource, locals.srcIn, locals.srcOut);
            if (locals.srcOut.returnCode != QPOOL_OK)
            {
                output.returnCode = locals.srcOut.returnCode; return;
            }
        }
        else
        {
            // Sell: the holding must exist and belong here.
            if (input.holdingId >= QPOOL_MAX_HOLDINGS)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            locals.h = state.get().holdings.get(input.holdingId);
            if (locals.h.active == 0 || locals.h.poolId != input.poolId)
            {
                output.returnCode = QPOOL_ERR_NOT_FOUND; return;
            }
            // Contract shares sell through QX only (QSWAP swaps issuer tokens);
            // cheaper to say so before the vote. Holding's own asset decides.
            if (input.kind == QPOOL_KIND_SELL_QSWAP && locals.h.asset.issuer == NULL_ID)
            {
                output.returnCode = QPOOL_ERR_QX_ONLY; return;
            }
            // quAmount is the MINIMUM acceptable proceeds for a sell.
            // Non-zero stops a passed mandate executing into a near-zero sandwich.
            if (input.shares == 0 || input.shares > locals.h.shares
                || (input.quAmount == 0 && input.kind != QPOOL_KIND_SELL_QX_LIMIT))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // QPOOL pays QSWAP's flat fee + QX's management-rights fee from
            // its own balance on a sale. Minimum proceeds must exceed those
            // fixed costs, or the sale nets nothing while costing other members.
            if (input.kind == QPOOL_KIND_SELL_QSWAP
                && input.quAmount <= (uint64)(QPOOL_QSWAP_SELL_FEE + QPOOL_QX_TRANSFER_FEE))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // SELL_QX: price=floor per share, quAmount=minimum total proceeds now.
            if (input.kind == QPOOL_KIND_SELL_QX
                && (input.price == 0 || input.quAmount <= QPOOL_QX_SELL_FIXED_COSTS
                    || smul(input.price, input.shares) >= (uint64)MAX_AMOUNT))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // SELL_QX_LIMIT: price=limit, shares=size, quAmount must be 0 (no minimum).
            if (input.kind == QPOOL_KIND_SELL_QX_LIMIT
                && (input.price == 0 || input.quAmount != 0
                    || smul(input.price, input.shares) >= (uint64)MAX_AMOUNT))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
        }

        // Finds a free, finished, or expired-but-untallied slot.
        for (locals.i = 0; locals.i < QPOOL_MAX_PROPOSALS; locals.i++)
        {
            if (state.get().poolProposals.get(locals.i).kind == 0) break;
            locals.slotStatus = state.get().poolProposals.get(locals.i).status;
            if (locals.slotStatus == QPOOL_PROP_EXECUTED
                || locals.slotStatus == QPOOL_PROP_REJECTED
                || locals.slotStatus == QPOOL_PROP_EXPIRED
                || locals.slotStatus == QPOOL_PROP_FAILED) break;
            if ((uint64)qpi.tick() - state.get().poolProposals.get(locals.i).openTick > QPOOL_PROPOSAL_LIFETIME) break;
        }
        if (locals.i >= QPOOL_MAX_PROPOSALS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Cleans vote rows of an expired-but-untallied proposal before reuse.
        if (state.get().poolProposals.get(locals.i).kind != 0
            && (state.get().poolProposals.get(locals.i).status == QPOOL_PROP_OPEN
                || state.get().poolProposals.get(locals.i).status == QPOOL_PROP_PASSED))
        {
            locals.rvIn.slot = locals.i;
            locals.rvIn.poolId = state.get().poolProposals.get(locals.i).poolId;
            locals.rvIn.kind = state.get().poolProposals.get(locals.i).kind;
            locals.rvIn.openTick = state.get().poolProposals.get(locals.i).openTick;
            locals.rvIn.which = 0;
            CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
        }
        // Eligible weight snapshot: whoever can vote on this kind.
        if (input.kind <= QPOOL_KIND_BUY_IPO)
        {
            locals.weight = locals.pool.uncommittedTotal;
        }
        else
        {
            locals.weight = state.get().holdings.get(input.holdingId).costBasis;
        }

        locals.p.poolId = input.poolId;
        locals.p.kind = (uint32)input.kind;
        locals.p.proposer = qpi.invocator();
        locals.p.asset = input.asset;
        // Tags the holding's incarnation, so a reused slot can't be mistaken for it.
        if (input.kind > QPOOL_KIND_BUY_IPO)
        {
            locals.p.asset = locals.h.asset;
            locals.p.holdingTag = locals.h.incarnation;
        }
        locals.p.quAmount = input.quAmount;
        locals.p.shares = input.shares;
        locals.p.price = input.price;
        if (input.kind == QPOOL_KIND_BUY_IPO)
        {
            // Derived display quantity, not voted (see Execute).
            locals.p.shares = div(input.quAmount, input.price);
            if (locals.p.shares > QPOOL_IPO_MAX_QUANTITY) locals.p.shares = QPOOL_IPO_MAX_QUANTITY;
        }
        locals.p.holdingId = input.holdingId;
        locals.p.yesWeight = 0;
        locals.p.noWeight = 0;
        locals.p.eligibleWeight = locals.weight;
        locals.p.openTick = qpi.tick();
        locals.p.status = QPOOL_PROP_OPEN;
        state.mut().poolProposals.set(locals.i, locals.p);
        if (input.kind > QPOOL_KIND_BUY_IPO)
        {
            locals.h = state.get().holdings.get(input.holdingId);
            locals.h.lastSellOpenTick = (uint64)qpi.tick();
            state.mut().holdings.set(input.holdingId, locals.h);
        }
        state.mut().proposalCount = state.get().proposalCount + 1;

        output.proposalId = locals.i;
        output.returnCode = QPOOL_OK;
    }

    // One vote per member/proposal. BUY weighs uncommitted QU; SELL weighs seat units.
    PUBLIC_PROCEDURE_WITH_LOCALS(Vote)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.proposalId >= QPOOL_MAX_PROPOSALS || input.approve > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.p = state.get().poolProposals.get(input.proposalId);
        if (locals.p.kind == 0 || locals.p.status != QPOOL_PROP_OPEN)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        if ((uint64)qpi.tick() - locals.p.openTick > QPOOL_VOTE_WINDOW)
        {
            output.returnCode = QPOOL_ERR_WINDOW_CLOSED; return;
        }

        // BUY weight = money at stake; SELL weight = ownership.
        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            locals.ck.member = qpi.invocator();
            locals.ck.poolId = locals.p.poolId;
            if (!state.get().contributions.get(locals.ck, locals.c))
            {
                output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
            }
            // Money added at or after openTick has no vote. freshQu covers everything added
            // in that time (and possibly a little before it), so the weight never exceeds what the member
            // had when the proposal opened.
            locals.weight = locals.c.uncommitted;
            if (locals.c.lastDepositTick >= locals.p.openTick)
            {
                locals.weight = (locals.c.uncommitted > locals.c.freshQu) ? locals.c.uncommitted - locals.c.freshQu : 0;
                if (locals.weight == 0)
                {
                    output.returnCode = QPOOL_ERR_DEPOSIT_AFTER_OPEN; return;
                }
            }
        }
        else
        {
            // Must still be the same holding incarnation the proposal targeted.
            locals.h = state.get().holdings.get(locals.p.holdingId);
            if (locals.h.incarnation != locals.p.holdingTag || locals.h.poolId != locals.p.poolId
                || locals.h.asset.issuer != locals.p.asset.issuer || locals.h.asset.assetName != locals.p.asset.assetName)
            {
                output.returnCode = QPOOL_ERR_NOT_FOUND; return;
            }
            locals.ok.member = qpi.invocator();
            locals.ok.holdingId = locals.p.holdingId;
            if (!state.get().ownership.get(locals.ok, locals.own))
            {
                output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
            }
            locals.weight = locals.own.cost;
        }
        if (locals.weight == 0) { output.returnCode = QPOOL_ERR_NOT_MEMBER; return; }

        // Named by the proposal, not its (reusable) slot.
        locals.vk.voter = qpi.invocator();
        locals.vk.proposalId = locals.p.openTick * QPOOL_MAX_PROPOSALS + input.proposalId;
        if (state.get().votes.contains(locals.vk))
        {
            output.returnCode = QPOOL_ERR_ALREADY_VOTED; return;
        }
        // Defense in depth: votes can never exceed eligibleWeight.
        if (sadd(sadd(locals.p.yesWeight, locals.p.noWeight), locals.weight) > locals.p.eligibleWeight)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }
        // Capacity checked before the first write, so a refusal costs nothing.
        locals.pool = state.get().pools.get(locals.p.poolId);
        if (locals.pool.voteRows >= QPOOL_MAX_VOTES_PER_POOL
            || state.get().votes.population() >= state.get().votes.capacity())
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // A BUY charges only YES voters; weight is what the lock releases.
        if (state.mut().votes.set(locals.vk, VoteChoice{ locals.weight, input.approve }) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;      // cannot happen after the check above
        }
        locals.pool.voteRows = locals.pool.voteRows + 1;
        state.mut().pools.set(locals.p.poolId, locals.pool);

        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            // Locks grow per-vote and sum across proposals; only ever over-blocks, never under.
            locals.end = locals.p.openTick + QPOOL_PROPOSAL_LIFETIME;
            if (locals.end > QPOOL_TICK_LIMIT) locals.end = QPOOL_TICK_LIMIT;
            if ((uint64)qpi.tick() > locals.c.lockExpiryTick)
            {
                locals.c.lockedForVotes = 0;
                locals.c.lockStartTick = qpi.tick();
            }
            locals.c.lockedForVotes = sadd(locals.c.lockedForVotes, locals.weight);
            if (locals.c.lockExpiryTick < locals.end) locals.c.lockExpiryTick = (uint32)locals.end;
            state.mut().contributions.set(locals.ck, locals.c);
        }
        else
        {
            // Locks the seat until this vote can no longer be cast.
            locals.end = locals.p.openTick + QPOOL_VOTE_WINDOW;
            if (locals.own.voteLockUntilTick < locals.end)
            {
                locals.own.voteLockUntilTick = locals.end;
                state.mut().ownership.set(locals.ok, locals.own);
            }
        }

        if (input.approve == 1) locals.p.yesWeight = sadd(locals.p.yesWeight, locals.weight);
        else locals.p.noWeight = sadd(locals.p.noWeight, locals.weight);
        state.mut().poolProposals.set(input.proposalId, locals.p);
        output.weight = locals.weight;
        output.returnCode = QPOOL_OK;
    }

    // Closes the vote after its window; permissionless.
    //   REJECTED: failed quorum/majority, all rows deleted.
    //   PASSED: quorum+majority met; BUY keeps YES rows (payers) until Execute.
    //   EXPIRED: would have passed, but tallied past the execute window too.
    PUBLIC_PROCEDURE_WITH_LOCALS(Tally)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.p = state.get().poolProposals.get(input.proposalId);
        if (locals.p.kind == 0 || locals.p.status != QPOOL_PROP_OPEN)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        if ((uint64)qpi.tick() - locals.p.openTick <= QPOOL_VOTE_WINDOW)
        {
            output.returnCode = QPOOL_ERR_WINDOW_OPEN; return;
        }
        locals.cast = sadd(locals.p.yesWeight, locals.p.noWeight);
        locals.quorum = div((uint128)locals.p.eligibleWeight * (uint128)QPOOL_QUORUM_PERMILLE,
            (uint128)1000ULL).low;
        locals.rvIn.which = 0;
        if (locals.cast < locals.quorum || locals.p.yesWeight <= locals.p.noWeight)
        {
            locals.p.status = QPOOL_PROP_REJECTED;
        }
        else if ((uint64)qpi.tick() - locals.p.openTick > QPOOL_PROPOSAL_LIFETIME)
        {
            locals.p.status = QPOOL_PROP_EXPIRED;
        }
        else
        {
            locals.p.status = QPOOL_PROP_PASSED;
            if (locals.p.kind <= QPOOL_KIND_BUY_IPO) locals.rvIn.which = 1;      // the YES voters stay locked until Execute
        }
        state.mut().poolProposals.set(input.proposalId, locals.p);

        // Deletes unneeded vote rows and lifts locks (ReleaseVotes); bounded
        // by contributorCount (<= QPOOL_MAX_CONTRIBUTORS_PER_POOL).
        if (locals.cast != 0)
        {
            locals.rvIn.slot = input.proposalId;
            locals.rvIn.poolId = locals.p.poolId;
            locals.rvIn.kind = locals.p.kind;
            locals.rvIn.openTick = locals.p.openTick;
            CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
        }

        output.status = locals.p.status;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Operators ========================
    // True when `who` is the creator or a named admin.
    // NULL_ID is never an operator (empty slot = NULL_ID).
    PRIVATE_FUNCTION(IsPoolOperator)
    {
        output.yes = 0;
        if (input.who == NULL_ID) return;
        if (input.who == input.pool.creator || input.who == input.pool.admin0
            || input.who == input.pool.admin1 || input.who == input.pool.admin2) output.yes = 1;
    }

    // Creator replaces the whole admin list; NULL_ID clears a slot.
    // Admin can be any id (member, bot, wallet); roster optional.
    // Refused: non-creator (admins can't name admins), SELF, creator, or duplicate.
    // Effective at once, reversible at once; no-op list writes nothing.
    PUBLIC_PROCEDURE_WITH_LOCALS(SetPoolAdmins)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }
        if (input.admin0 == SELF || input.admin1 == SELF || input.admin2 == SELF
            || input.admin0 == locals.pool.creator || input.admin1 == locals.pool.creator || input.admin2 == locals.pool.creator
            || (input.admin0 != NULL_ID && (input.admin0 == input.admin1 || input.admin0 == input.admin2))
            || (input.admin1 != NULL_ID && input.admin1 == input.admin2))
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        if (locals.pool.admin0 == input.admin0 && locals.pool.admin1 == input.admin1 && locals.pool.admin2 == input.admin2)
        {
            output.returnCode = QPOOL_OK; return;      // nothing changes: nothing is written
        }
        locals.pool.admin0 = input.admin0;
        locals.pool.admin1 = input.admin1;
        locals.pool.admin2 = input.admin2;
        state.mut().pools.set(input.poolId, locals.pool);
        output.returnCode = QPOOL_OK;
    }

    // ======================== Execution ========================

    // Operator-only, inside the execute window; BUY charges only YES voters.
    // IPO bids run here: qpi.bidInIPO refuses during a contract callback.
    PUBLIC_PROCEDURE_WITH_LOCALS(Execute)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.p = state.get().poolProposals.get(input.proposalId);
        if (locals.p.status != QPOOL_PROP_PASSED) { output.returnCode = QPOOL_ERR_WRONG_STATUS; return; }
        if ((uint64)qpi.tick() - locals.p.openTick > QPOOL_PROPOSAL_LIFETIME)
        {
            locals.p.status = QPOOL_PROP_EXPIRED;
            state.mut().poolProposals.set(input.proposalId, locals.p);
            // Expired BUY: its still-recorded YES votes are released.
            if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
            {
                locals.rvIn.slot = input.proposalId;
                locals.rvIn.poolId = locals.p.poolId;
                locals.rvIn.kind = locals.p.kind;
                locals.rvIn.openTick = locals.p.openTick;
                locals.rvIn.which = 0;
                CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
            }
            output.returnCode = QPOOL_ERR_WINDOW_CLOSED; return;
        }
        locals.pool = state.get().pools.get(locals.p.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        // Only operators place orders; expiry itself stays permissionless.
        locals.opIn.pool = locals.pool;
        locals.opIn.who = qpi.invocator();
        CALL(IsPoolOperator, locals.opIn, locals.opOut);
        if (locals.opOut.yes == 0) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }

        // ---------------- BUY paths ----------------
        // Checks, read-only buy-in pass, the one risky call, then writes.
        // QX/QSWAP refunds come back via BuyRefund/globalUnattributed; BUY_IPO via SettleIpo.
        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            // Balance read once; the funded amount must fit in it.
            qpi.getEntity(SELF, locals.ent);
            locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;

            // Cheap refusals first, before the free-slot search and roster pass.
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                // Re-validated too: nothing from Propose is trusted.
                if (locals.p.price == 0 || locals.p.price > QPOOL_IPO_MAX_PRICE
                    || locals.p.holdingId <= (uint64)SELF_INDEX || locals.p.holdingId > QPOOL_MAX_CONTRACT_INDEX
                    || locals.p.asset.assetName != 0 || locals.p.asset.issuer != NULL_ID
                    || locals.p.quAmount < locals.p.price)
                {
                    output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
                }
                // Auction must be live; outside its IPO epoch bid fails.
                if (qpi.ipoBidPrice((uint32)locals.p.holdingId, 0) < 0)
                {
                    output.returnCode = QPOOL_ERR_IPO_REJECTED; return;
                }
                // Price can't collide with a live bid; loser FAILED, not PASSED.
                locals.ipoKey.ipoContractIndex = locals.p.holdingId;
                locals.ipoKey.price = locals.p.price;
                if (state.get().ipoPrices.contains(locals.ipoKey))
                {
                    locals.p.status = QPOOL_PROP_FAILED;
                    state.mut().poolProposals.set(input.proposalId, locals.p);
                    locals.rvIn.slot = input.proposalId;
                    locals.rvIn.poolId = locals.p.poolId;
                    locals.rvIn.kind = locals.p.kind;
                    locals.rvIn.openTick = locals.p.openTick;
                    locals.rvIn.which = 0;
                    CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
                    output.returnCode = QPOOL_ERR_IPO_PRICE_TAKEN; return;
                }
                // Must win a seat now, as RebidIpo must: on a full book a price at or below the lowest seat is
                // refunded in full inside bidInIPO, yet would still open the epoch's one IPO target for nothing.
                // Bids can't be withdrawn, so the lowest seat only rises: the proposal can never succeed (FAILED).
                locals.ipoMinPrice = qpi.ipoBidPrice((uint32)locals.p.holdingId, (uint32)NUMBER_OF_COMPUTORS - 1);
                if (locals.ipoMinPrice > 0 && locals.p.price <= (uint64)locals.ipoMinPrice)
                {
                    locals.p.status = QPOOL_PROP_FAILED;
                    state.mut().poolProposals.set(input.proposalId, locals.p);
                    locals.rvIn.slot = input.proposalId;
                    locals.rvIn.poolId = locals.p.poolId;
                    locals.rvIn.kind = locals.p.kind;
                    locals.rvIn.openTick = locals.p.openTick;
                    locals.rvIn.which = 0;
                    CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
                    output.returnCode = QPOOL_ERR_PRICE_TOO_LOW; return;
                }
                if (state.get().ipoPrices.population() >= QPOOL_MAX_IPO_PRICES
                    || state.get().ipoBids.population() >= QPOOL_MAX_IPO_HOLDINGS)
                {
                    output.returnCode = QPOOL_ERR_CAPACITY; return;
                }
                // Pool's own IPO-holding quota: can't starve other pools' bids.
                if (locals.pool.ipoHoldings >= QPOOL_MAX_IPO_HOLDINGS_PER_POOL)
                {
                    output.returnCode = QPOOL_ERR_CAPACITY; return;
                }
                // Target's snapshot row; a 9th live target refused (bounds work).
                locals.rowIn.index = locals.p.holdingId;
                CALL(IpoRowOf, locals.rowIn, locals.rowOut);
                if (locals.rowOut.found != 0)
                {
                    locals.rowIdx = locals.rowOut.row;
                    locals.row = state.get().ipoTargets.get(locals.rowIdx);
                    if (locals.row.snapshotEpoch != 0)
                    {
                        output.returnCode = QPOOL_ERR_IPO_REJECTED; return;
                    }
                }
                else
                {
                    if (locals.rowOut.hasFree == 0)
                    {
                        output.returnCode = QPOOL_ERR_CAPACITY; return;
                    }
                    // One IPO target per epoch, contract-wide: refunds arriving after the snapshot carry no
                    // target, so they can only be checked against the snapshot when they all belong to one.
                    for (locals.i = 0; locals.i < QPOOL_MAX_IPO_TARGETS; locals.i++)
                    {
                        if (state.get().ipoTargets.get(locals.i).ipoContractIndex != 0
                            && state.get().ipoTargets.get(locals.i).snapshotEpoch == 0)
                        {
                            output.returnCode = QPOOL_ERR_IPO_TARGET_BUSY; return;
                        }
                    }
                    locals.rowIdx = locals.rowOut.free;
                    locals.row.ipoContractIndex = locals.p.holdingId;
                    locals.row.unsettled = 0;
                    locals.row.bidEpoch = qpi.epoch();
                    locals.row.snapshotEpoch = 0;
                    locals.row.finalPrice = 0;
                    locals.row.liveSeats = 0;
                    locals.row.liveValue = 0;
                    locals.row.reconciled = 0;
                    locals.row.reservedRefunded = 0;
                    locals.row.reservedScanSeats = 0;
                    locals.row.reservedScanValue = 0;
                    locals.row.reservedScanTick = 0;
                    locals.row.reserved0 = 0;
                    locals.row.reserved1 = 0;
                }
            }

            // Pool's own holding/seat-row quotas checked before the shared tables.
            if (locals.pool.holdingCount >= QPOOL_MAX_HOLDINGS_PER_POOL
                || locals.pool.ownershipRows >= QPOOL_MAX_OWNERSHIP_PER_POOL)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // Finds a free holding slot; search starts at holdingFreeHint, O(1).
            for (locals.newHoldingId = state.get().holdingFreeHint; locals.newHoldingId < QPOOL_MAX_HOLDINGS; locals.newHoldingId++)
            {
                if (state.get().holdings.get(locals.newHoldingId).costBasis == 0
                    && state.get().holdings.get(locals.newHoldingId).active == 0) break;
            }
            if (locals.newHoldingId >= QPOOL_MAX_HOLDINGS || state.get().ownership.population() >= QPOOL_MAX_OWNERSHIP)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // QX accepts bids on nonexistent assets; refuse before binding payer.
            if (locals.p.kind != QPOOL_KIND_BUY_IPO
                && !qpi.isAssetIssued(locals.p.asset.issuer, locals.p.asset.assetName))
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // Source capacity/binding checked before capital moves; holdingId=paying contract.
            locals.payerIdx = (locals.p.kind == QPOOL_KIND_BUY_QX && locals.p.asset.issuer == NULL_ID)
                ? locals.p.holdingId : 0;
            // Resolved once, reused for the new holding itself further below --
            // same registry DepositHoldingAsset consults, now covering BUY_QX/
            // BUY_QSWAP too (TOKEN-kind only; contract shares never use it).
            locals.resolvedPayer = NULL_ID;
            if (locals.p.asset.issuer != NULL_ID)
            {
                locals.rdpIn.issuer = locals.p.asset.issuer;
                locals.rdpIn.assetName = locals.p.asset.assetName;
                CALL(ResolveDividendPayer, locals.rdpIn, locals.rdpOut);
                locals.resolvedPayer = locals.rdpOut.payer;
            }
            locals.srcIn.asset = locals.p.asset;
            locals.srcIn.ipoContractIndex = (locals.p.kind == QPOOL_KIND_BUY_IPO) ? locals.p.holdingId : 0;
            locals.srcIn.payerIndex = locals.payerIdx;
            locals.srcIn.dividendPayer = locals.resolvedPayer;
            locals.srcIn.qxBid = (locals.p.kind == QPOOL_KIND_BUY_QX) ? 1 : 0;
            locals.srcIn.poolId = locals.p.poolId;
            locals.srcIn.price = locals.p.price;
            CALL(CheckSource, locals.srcIn, locals.srcOut);
            if (locals.srcOut.returnCode != QPOOL_OK)
            {
                output.returnCode = locals.srcOut.returnCode; return;
            }

            // Pass 1 (read-only): YES voters pay, capped by weight/balance.
            locals.base = locals.p.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
            locals.yesSum = 0;
            locals.yesCount = 0;
            locals.vk.proposalId = locals.p.openTick * QPOOL_MAX_PROPOSALS + input.proposalId;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.memberShare.set(locals.i, 0);
                locals.ck.member = state.get().members.get(locals.base + locals.i);
                locals.ck.poolId = locals.p.poolId;
                if (!state.get().contributions.get(locals.ck, locals.c)) continue;
                // Each member charged once, at his own roster slot only.
                if (locals.c.memberIdx != locals.i) continue;
                if (locals.c.uncommitted == 0) continue;
                locals.vk.voter = locals.ck.member;
                if (!state.get().votes.get(locals.vk, locals.voteChoice) || locals.voteChoice.approve == 0) continue;
                locals.share = (locals.voteChoice.weight < locals.c.uncommitted) ? locals.voteChoice.weight : locals.c.uncommitted;
                locals.memberShare.set(locals.i, locals.share);
                locals.yesSum = sadd(locals.yesSum, locals.share);
                if (locals.share != 0) locals.yesCount = locals.yesCount + 1;
            }
            // Funded = min(voted amount, what YES voters can pay).
            locals.assigned = (locals.p.quAmount < locals.yesSum) ? locals.p.quAmount : locals.yesSum;
            // Order size the funded amount buys; swap's min-out scales too.
            if (locals.p.kind == QPOOL_KIND_BUY_QSWAP)
            {
                // Partial funding can shrink the buy below the floor: FAILED like an unfunded buy, so the
                // YES voters' locks and the proposer's slot are released.
                if (locals.assigned < QPOOL_QSWAP_MIN_BUY)
                {
                    locals.p.status = QPOOL_PROP_FAILED;
                    state.mut().poolProposals.set(input.proposalId, locals.p);
                    locals.rvIn.slot = input.proposalId;
                    locals.rvIn.poolId = locals.p.poolId;
                    locals.rvIn.kind = locals.p.kind;
                    locals.rvIn.openTick = locals.p.openTick;
                    locals.rvIn.which = 0;
                    CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
                    output.returnCode = QPOOL_ERR_BUY_TOO_SMALL; return;
                }
                locals.quantity = (locals.p.shares > 0) ? 1 : 0;
                if (locals.quantity != 0)
                {
                    // min-out scales with what QSWAP swaps (funded minus its flat fee), against the vote's
                    // quAmount minus that fee; rounded UP: never a looser price than the vote's.
                    locals.minOut = div((uint128)locals.p.shares * (uint128)(locals.assigned - (uint64)QPOOL_QSWAP_SELL_FEE)
                        + (uint128)(locals.p.quAmount - (uint64)QPOOL_QSWAP_SELL_FEE - 1),
                        (uint128)(locals.p.quAmount - (uint64)QPOOL_QSWAP_SELL_FEE)).low;
                }
            }
            else
            {
                // QX: capped by voted shares. IPO: all-in, capped 676 slots.
                locals.quantity = div(locals.assigned, locals.p.price);
                if (locals.p.kind == QPOOL_KIND_BUY_IPO)
                {
                    if (locals.quantity > QPOOL_IPO_MAX_QUANTITY) locals.quantity = QPOOL_IPO_MAX_QUANTITY;
                }
                else if (locals.quantity > locals.p.shares) locals.quantity = locals.p.shares;
            }
            if (locals.quantity == 0)
            {
                locals.p.status = QPOOL_PROP_FAILED;
                state.mut().poolProposals.set(input.proposalId, locals.p);
                locals.rvIn.slot = input.proposalId;
                locals.rvIn.poolId = locals.p.poolId;
                locals.rvIn.kind = locals.p.kind;
                locals.rvIn.openTick = locals.p.openTick;
                locals.rvIn.which = 0;
                CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // Partial funding can shrink the bid below the floor: FAILED like an unfunded buy, so the
            // YES voters' locks and the proposer's slot are released.
            if (locals.p.kind == QPOOL_KIND_BUY_IPO && smul(locals.p.price, locals.quantity) < QPOOL_IPO_MIN_BID)
            {
                locals.p.status = QPOOL_PROP_FAILED;
                state.mut().poolProposals.set(input.proposalId, locals.p);
                locals.rvIn.slot = input.proposalId;
                locals.rvIn.poolId = locals.p.poolId;
                locals.rvIn.kind = locals.p.kind;
                locals.rvIn.openTick = locals.p.openTick;
                locals.rvIn.which = 0;
                CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
                output.returnCode = QPOOL_ERR_IPO_BID_TOO_SMALL; return;
            }
            // Room for yesCount new seat rows: pool and shared table.
            if (locals.pool.ownershipRows + locals.yesCount > QPOOL_MAX_OWNERSHIP_PER_POOL
                || state.get().ownership.population() + locals.yesCount > QPOOL_MAX_OWNERSHIP)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // The contract must hold what it is about to spend.
            if (locals.assigned > locals.balBefore)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // Defense: charged amount never exceeds mandate or pool total.
            if (locals.assigned > locals.p.quAmount || locals.assigned > locals.pool.uncommittedTotal)
            {
                output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
            }
            // Splits funded pro-rata by running-total rounding; shares sum to funded.
            locals.prefix = 0;
            locals.prevCum = 0;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.prefix = locals.prefix + locals.memberShare.get(locals.i);
                locals.cum = div((uint128)locals.prefix * (uint128)locals.assigned, (uint128)locals.yesSum).low;
                locals.memberShare.set(locals.i, locals.cum - locals.prevCum);
                locals.prevCum = locals.cum;
            }

            // costBasis = assigned for now; BUY_QX/QSWAP corrects once refund known.
            locals.refund = 0;
            locals.spent = locals.assigned;
            locals.h.poolId = locals.p.poolId;
            locals.h.asset = locals.p.asset;
            locals.h.shares = 0;
            locals.h.costBasis = locals.assigned;
            locals.h.payoutPerCostX64 = uint128(0, 0);
            locals.h.totalPayouts = 0;
            locals.h.deposited = 0;
            locals.h.ipoContractIndex = 0;
            locals.h.payerIndex = locals.payerIdx;
            locals.h.dividendPayer = locals.resolvedPayer;
            locals.h.pendingShares = 0;
            locals.h.active = 1;
            locals.h.ipoSettled = 0;
            locals.h.srcSnapX64 = uint128(0, 0);
            // New incarnation for this slot.
            locals.serial = state.get().holdingSerial + 1;
            locals.h.incarnation = (uint32)locals.serial;

            if (locals.p.kind == QPOOL_KIND_BUY_QSWAP)
            {
                locals.heldBefore = qpi.numberOfShares(locals.p.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                locals.swapBuyIn.assetIssuer = locals.p.asset.issuer;
                locals.swapBuyIn.assetName = locals.p.asset.assetName;
                locals.swapBuyIn.assetAmountOutMin = (sint64)locals.minOut;   // slippage bound, scaled to the funded part
                // Refund-accounting baselines, read right before the call.
                qpi.getEntity(SELF, locals.ent);
                locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
                locals.gaBefore = state.get().globalUnattributed;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, SwapExactQuForAsset,
                    locals.swapBuyIn, locals.swapBuyOut, (sint64)locals.assigned, swapErr);
                // A failed call moved and parked nothing.
                if (swapErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
                locals.refIn.assigned = locals.assigned;
                locals.refIn.balBefore = locals.balBefore;
                locals.refIn.gaBefore = locals.gaBefore;
                CALL(BuyRefund, locals.refIn, locals.refOut);
                locals.refund = locals.refOut.refund;
                locals.heldAfter = qpi.numberOfShares(locals.p.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                locals.h.shares = (locals.heldAfter > locals.heldBefore)
                    ? (uint64)(locals.heldAfter - locals.heldBefore) : 0;
                // Zero shares bought: fully refunded, not a stray arrival.
                if (locals.h.shares == 0)
                {
                    locals.tbIn.amount = locals.refund;
                    CALL(TakeBackRefund, locals.tbIn, locals.tbOut);
                    output.refunded = locals.refund;
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }
                output.acquired = locals.h.shares;
            }
            else if (locals.p.kind == QPOOL_KIND_BUY_QX)
            {
                // Immediate fills land now; rest rests as pendingShares until reconciled.
                locals.heldBefore = qpi.numberOfShares(locals.p.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                // Uncredited fills of existing resting bids, measured before new bid.
                locals.u0 = 0;
                locals.pkIn.asset = locals.h.asset;
                locals.pkIn.ipoContractIndex = 0;
                locals.pkIn.payerIndex = locals.h.payerIndex;
                locals.pkIn.dividendPayer = locals.h.dividendPayer;
                CALL(SourceKeyOf, locals.pkIn, locals.pkOut);
                if (locals.pkOut.valid != 0 && state.get().sources.get(locals.pkOut.key, locals.pLed) && locals.pLed.qxCount > 0)
                {
                    // Unreadable book refuses before anything is written.
                    locals.bfIn.asset = locals.h.asset;
                    locals.bfIn.led = locals.pLed;
                    CALL(BidFills, locals.bfIn, locals.bfOut);
                    if (locals.bfOut.ok == 0) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
                    locals.u0 = locals.bfOut.fills;
                }
                locals.qxBidIn.issuer = locals.p.asset.issuer;
                locals.qxBidIn.assetName = locals.p.asset.assetName;
                locals.qxBidIn.price = (sint64)locals.p.price;
                locals.qxBidIn.numberOfShares = (sint64)locals.quantity;      // what the funded part buys at the voted price
                // Refund-accounting baselines, read right before the call.
                qpi.getEntity(SELF, locals.ent);
                locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
                locals.gaBefore = state.get().globalUnattributed;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, AddToBidOrder,
                    locals.qxBidIn, locals.qxBidOut, (sint64)locals.assigned, qxErr);
                // A failed call moved and parked nothing.
                if (qxErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
                locals.refIn.assigned = locals.assigned;
                locals.refIn.balBefore = locals.balBefore;
                locals.refIn.gaBefore = locals.gaBefore;
                CALL(BuyRefund, locals.refIn, locals.refOut);
                locals.refund = locals.refOut.refund;
                // 0 means QX rejected the order and refunded the QU.
                if (locals.qxBidOut.addedNumberOfShares <= 0)
                {
                    locals.tbIn.amount = locals.refund;
                    CALL(TakeBackRefund, locals.tbIn, locals.tbOut);
                    output.refunded = locals.refund;
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }
                locals.heldAfter = qpi.numberOfShares(locals.p.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                locals.filled = (locals.heldAfter > locals.heldBefore)
                    ? (uint64)(locals.heldAfter - locals.heldBefore) : 0;
                if (locals.filled > (uint64)locals.qxBidOut.addedNumberOfShares)
                {
                    locals.filled = (uint64)locals.qxBidOut.addedNumberOfShares;
                }
                locals.h.shares = locals.filled;
                locals.h.pendingShares = (uint64)locals.qxBidOut.addedNumberOfShares - locals.filled;
                output.acquired = locals.h.shares;
            }
            else
            {
                // First bid, all-in at opening price; leftover free funds (RebidIpo).
                locals.h.ipoContractIndex = locals.p.holdingId;
                locals.h.ipoMaxPrice = locals.p.price;
                locals.h.ipoAvailable = locals.assigned;

                locals.share = smul(locals.p.price, locals.quantity);
                if (locals.share > locals.h.ipoAvailable)
                {
                    output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
                }
                // Balance baseline for the spend check below.
                qpi.getEntity(SELF, locals.ent);
                locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
                locals.ipoResult = qpi.bidInIPO((uint32)locals.p.holdingId,
                    (sint64)locals.p.price, (uint32)locals.quantity);
                if (locals.ipoResult < 0) { output.returnCode = QPOOL_ERR_IPO_REJECTED; return; }
                // Full amount deducted on partial fill; unseated refunds via ipoBidRefund.
                locals.h.ipoAtRisk = locals.share;
                locals.h.ipoAvailable = locals.h.ipoAvailable - locals.share;
                locals.h.pendingShares = (uint64)locals.ipoResult;
                // Opening price's seat count; 0 if the book was full.
                locals.bids.count = 1;
                locals.bids.seats = (uint64)locals.ipoResult;
                locals.bids.prices.set(0, locals.p.price);
                locals.bids.seatsAt.set(0, (uint64)locals.ipoResult);
                // Detects (can't prevent) the core overspending other pools' money.
                qpi.getEntity(SELF, locals.ent);
                locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
                if (locals.balBefore > locals.balAfter && locals.balBefore - locals.balAfter > locals.share)
                {
                    locals.overspent = (locals.balBefore - locals.balAfter) - locals.share;
                }
            }

            // Only `spent` was really paid; refund stays with the buyers.
            if (locals.p.kind != QPOOL_KIND_BUY_IPO)
            {
                if (locals.refund >= locals.assigned)
                {
                    locals.tbIn.amount = locals.refund;
                    CALL(TakeBackRefund, locals.tbIn, locals.tbOut);
                    output.refunded = locals.refund;
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }
                locals.spent = locals.assigned - locals.refund;
                if (locals.refund > 0)
                {
                    // Splits spent pro-rata by running-total rounding; sums to spent exactly.
                    locals.prefix = 0;
                    locals.prevCum = 0;
                    for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
                    {
                        locals.prefix = locals.prefix + locals.memberShare.get(locals.i);
                        locals.cum = div((uint128)locals.prefix * (uint128)locals.spent,
                            (uint128)locals.assigned).low;
                        locals.memberCost.set(locals.i, locals.cum - locals.prevCum);
                        locals.prevCum = locals.cum;
                    }
                }
                locals.h.costBasis = locals.spent;
                // Refund leaves the hook's counter; it's not a stray arrival.
                locals.tbIn.amount = locals.refund;
                CALL(TakeBackRefund, locals.tbIn, locals.tbOut);
                output.refunded = locals.refund;
            }

            // TOKEN-kind fills only: register this payer/assetName pair in the
            // secondary index POST_INCOMING_TRANSFER needs (mirrors
            // DepositHoldingAsset's own call). Deliberately ignores a capacity
            // refusal here instead of failing the whole Execute -- unlike a
            // deposit, the shares just bought are already owned/possessed by
            // SELF directly with no depositor to hand them back to via
            // ReleaseManagedShares, so refusing now would strand them for
            // good. Worst case on refusal: this one holding's dividends won't
            // auto-attribute from a future plain transfer; its shares and its
            // real SourceLedger entry (via RegisterHolding below) are unaffected.
            if (locals.h.asset.issuer != NULL_ID)
            {
                locals.addIn.payer = (locals.h.dividendPayer != NULL_ID) ? locals.h.dividendPayer : locals.h.asset.issuer;
                locals.addIn.assetName = locals.h.asset.assetName;
                CALL(AddPayerAssetName, locals.addIn, locals.addOut);
            }

            // From here nothing can fail. Enrolls holding in its ledger.
            if (locals.p.kind == QPOOL_KIND_BUY_QX && locals.u0 > 0)
            {
                locals.rlIn.asset = locals.h.asset;
                locals.rlIn.payerIndex = locals.h.payerIndex;
                locals.rlIn.dividendPayer = locals.h.dividendPayer;
                locals.rlIn.useUnrec = 1;
                locals.rlIn.unrec = locals.u0;
                CALL(ReconcileLedgerQx, locals.rlIn, locals.rlOut);
            }
            locals.regIn.h = locals.h;
            CALL(RegisterHolding, locals.regIn, locals.regOut);
            locals.h = locals.regOut.h;
            // CheckSource vetted the ledger before the buy and nothing between can change it; if it
            // refuses anyway the bought shares can't go back: recorded, caller told books are short.
            if (locals.regOut.returnCode != QPOOL_OK) locals.overspent = 1;
            // Resting remainder: records price/tick for CancelQxBid's age limit.
            if (locals.p.kind == QPOOL_KIND_BUY_QX && locals.h.pendingShares > 0)
            {
                locals.h.qxBidPrice = locals.p.price;
                locals.h.qxBidTick = (uint64)qpi.tick();
                locals.h.qxEscrow = 0;
                locals.nqIn.holdingId = locals.newHoldingId;
                locals.nqIn.asset = locals.h.asset;
                locals.nqIn.payerIndex = locals.h.payerIndex;
                locals.nqIn.dividendPayer = locals.h.dividendPayer;
                locals.nqIn.price = locals.p.price;
                CALL(NoteQxBid, locals.nqIn, locals.nqOut);
            }

            // Pass 2 (writes): moves buy-ins to committed, records seats.
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.share = (locals.refund > 0) ? locals.memberCost.get(locals.i)
                                                   : locals.memberShare.get(locals.i);
                if (locals.share == 0) continue;
                locals.ck.member = state.get().members.get(locals.base + locals.i);
                locals.ck.poolId = locals.p.poolId;
                if (!state.get().contributions.get(locals.ck, locals.c)) continue;
                locals.c.uncommitted = (locals.c.uncommitted > locals.share) ? locals.c.uncommitted - locals.share : 0;
                locals.c.committed = sadd(locals.c.committed, locals.share);
                state.mut().contributions.set(locals.ck, locals.c);

                locals.ok.member = locals.ck.member;
                locals.ok.holdingId = locals.newHoldingId;
                locals.own.cost = locals.share;
                locals.own.payoutDebtX64 = uint128(0, 0);
                locals.own.claimable = 0;
                locals.own.voteLockUntilTick = 0;
                state.mut().ownership.set(locals.ok, locals.own);
                locals.created = locals.created + 1;
            }
            // Mandate carried out: YES voters' locks end, rows deleted.
            locals.rvIn.slot = input.proposalId;
            locals.rvIn.poolId = locals.p.poolId;
            locals.rvIn.kind = locals.p.kind;
            locals.rvIn.openTick = locals.p.openTick;
            locals.rvIn.which = 0;
            CALL(ReleaseVotes, locals.rvIn, locals.rvOut);
            locals.pool.voteRows = state.get().pools.get(locals.p.poolId).voteRows;      // ReleaseVotes changed it
            locals.pool.uncommittedTotal = (locals.pool.uncommittedTotal > locals.spent)
                ? locals.pool.uncommittedTotal - locals.spent : 0;
            locals.pool.committedTotal = sadd(locals.pool.committedTotal, locals.spent);

            locals.h.rows = (uint32)locals.created;
            state.mut().holdings.set(locals.newHoldingId, locals.h);
            state.mut().holdingSerial = locals.serial;
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                // Claims price, records bid list, counts in target+pool quotas.
                state.mut().ipoPrices.set(locals.ipoKey, locals.newHoldingId);
                state.mut().ipoBids.set(locals.newHoldingId, locals.bids);
                locals.row.unsettled = locals.row.unsettled + 1;
                state.mut().ipoTargets.set(locals.rowIdx, locals.row);
                locals.pool.ipoHoldings = locals.pool.ipoHoldings + 1;
            }
            if (locals.newHoldingId >= state.get().holdingCount)
            {
                state.mut().holdingCount = locals.newHoldingId + 1;
            }
            state.mut().holdingFreeHint = locals.newHoldingId + 1;      // first free slot at or after the old hint
            locals.pool.holdingCount = locals.pool.holdingCount + 1;
            locals.pool.ownershipRows = sadd(locals.pool.ownershipRows, locals.created);
            state.mut().pools.set(locals.p.poolId, locals.pool);
            state.mut().totalDeployed = sadd(state.get().totalDeployed, locals.spent);

            output.holdingId = locals.newHoldingId;
        }
        else if (locals.p.kind > QPOOL_KIND_BUY_IPO
            && (state.get().holdings.get(locals.p.holdingId).incarnation != locals.p.holdingTag
                || state.get().holdings.get(locals.p.holdingId).poolId != locals.p.poolId
                || state.get().holdings.get(locals.p.holdingId).asset.issuer != locals.p.asset.issuer
                || state.get().holdings.get(locals.p.holdingId).asset.assetName != locals.p.asset.assetName))
        {
            // ---------------- SELL paths ----------------
            // Refused if the slot's incarnation/pool/asset no longer match the vote.
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        else if (locals.p.kind == QPOOL_KIND_SELL_QSWAP)
        {
            locals.h = state.get().holdings.get(locals.p.holdingId);
            // Contract shares can't sell through QSWAP (defense-in-depth for Propose's check).
            if (locals.h.asset.issuer == NULL_ID)
            {
                output.returnCode = QPOOL_ERR_QX_ONLY; return;
            }
            if (locals.h.active == 0 || locals.h.shares < locals.p.shares)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // Refuses while escrow is pending; stays PASSED, retry after settlement.
            locals.escIn.asset = locals.h.asset;
            locals.escIn.ipoContractIndex = locals.h.ipoContractIndex;
            locals.escIn.payerIndex = locals.h.payerIndex;
            locals.escIn.dividendPayer = locals.h.dividendPayer;
            locals.escIn.forSale = 1;
            CALL(HoldingEscrow, locals.escIn, locals.escOut);
            if (locals.escOut.escrow != 0)
            {
                output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
            }
            qpi.getEntity(SELF, locals.ent);
            locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.heldBefore = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            // QX/QSWAP's mid-call payments land as unattributed; unparked after (UnparkArrivals).
            locals.gaBefore = state.get().globalUnattributed;

            {
                // releaseShares needs QPOOL to already manage the shares.
                // Checks QSWAP/QX/self and transfers from whichever actually holds them.
                locals.alreadyManaged = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false });
                if (locals.alreadyManaged < (sint64)locals.p.shares)
                {
                    locals.managedBySelf = qpi.numberOfShares(locals.h.asset,
                        AssetOwnershipSelect{ SELF, SELF_INDEX, false, false },
                        AssetPossessionSelect{ SELF, SELF_INDEX, false, false });
                    if (locals.managedBySelf >= (sint64)locals.p.shares)
                    {
                        locals.rel = qpi.releaseShares(locals.h.asset, SELF, SELF, (sint64)locals.p.shares,
                            QPOOL_QSWAP_CONTRACT_INDEX, QPOOL_QSWAP_CONTRACT_INDEX, QPOOL_QX_TRANSFER_FEE);
                        if (locals.rel < 0) { output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return; }
                    }
                    else
                    {
                        // Under QX's management: ask QX to hand it to QSWAP.
                        locals.xferToQswapIn.asset = locals.h.asset;
                        locals.xferToQswapIn.numberOfShares = (sint64)locals.p.shares;
                        locals.xferToQswapIn.newManagingContractIndex = QPOOL_QSWAP_CONTRACT_INDEX;
                        INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, TransferShareManagementRights,
                            locals.xferToQswapIn, locals.xferToQswapOut, QPOOL_QX_TRANSFER_FEE, xferQswapErr);
                        if (xferQswapErr != NoCallError
                            || locals.xferToQswapOut.transferredNumberOfShares < (sint64)locals.p.shares)
                        {
                            // QX returns the fee directly; not an unattributed arrival.
                            locals.unpIn.before = locals.gaBefore;
                            CALL(UnparkArrivals, locals.unpIn, locals.unpOut);
                            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
                        }
                    }
                }
                locals.swapSellIn.assetIssuer = locals.h.asset.issuer;
                locals.swapSellIn.assetName = locals.h.asset.assetName;
                locals.swapSellIn.assetAmountIn = (sint64)locals.p.shares;
                locals.swapSellIn.quAmountOutMin = (sint64)locals.p.quAmount; // min proceeds
                // needs invocationReward >= QSWAP_ADDITIONAL_FEE or it silently no-ops.
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, SwapExactAssetForQu,
                    locals.swapSellIn, locals.swapSellOut, QPOOL_QSWAP_SELL_FEE, sellErr);
                // QSWAP's payback (proceeds or refund) is now accounted for, unparked.
                locals.unpIn.before = locals.gaBefore;
                CALL(UnparkArrivals, locals.unpIn, locals.unpOut);
                if (sellErr != NoCallError)
                {
                    // The hand-over fee is spent: it comes out of revenue, not members' money.
                    locals.cfIn.balBefore = locals.balBefore;
                    CALL(ChargeFailedSale, locals.cfIn, locals.cfOut);
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }

                // Reads actual shares sold from universe, not QSWAP's claimed result.
                locals.heldAfter = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                locals.sold = (locals.heldBefore > locals.heldAfter)
                    ? (uint64)(locals.heldBefore - locals.heldAfter) : 0;
                if (locals.sold == 0)
                {
                    locals.cfIn.balBefore = locals.balBefore;
                    CALL(ChargeFailedSale, locals.cfIn, locals.cfOut);
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }
                if (locals.sold > locals.h.shares) locals.sold = locals.h.shares;

                qpi.getEntity(SELF, locals.ent);
                locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
                locals.received = (locals.balAfter > locals.balBefore)
                    ? locals.balAfter - locals.balBefore : 0;

                // ApplyHolding credits dividends first, then shrinks weight, retires if empty.
                locals.apIn.holdingId = locals.p.holdingId;
                locals.apIn.h = locals.h;
                locals.apIn.newShares = locals.h.shares - locals.sold;
                locals.apIn.newPending = locals.h.pendingShares;
                locals.apIn.markSettled = 0;
                locals.apIn.claimEscrow = 0;
                locals.apIn.retire = (locals.apIn.newShares == 0 && locals.h.pendingShares == 0 && locals.h.askShares == 0) ? 1 : 0;
                CALL(ApplyHolding, locals.apIn, locals.apOut);
                locals.h = locals.apOut.h;
                // Fee first, then proceeds credit this holding's accumulator alone.
                locals.crIn.holdingId = locals.p.holdingId;
                locals.crIn.h = locals.h;
                locals.crIn.received = locals.received;
                CALL(CreditProceeds, locals.crIn, locals.crOut);
                locals.h = locals.crOut.h;
                output.proceeds = locals.crOut.net;
                output.sold = locals.sold;
            }
        }
        else if (locals.p.kind == QPOOL_KIND_SELL_QX || locals.p.kind == QPOOL_KIND_SELL_QX_LIMIT)
        {
            // ---------------- SELL_QX: sell now, never leave an ask resting ----------------
            // 1. Checks only, nothing written. 2. Hand to QX, place one ask, cancel the unfilled rest.
            locals.resting = (locals.p.kind == QPOOL_KIND_SELL_QX_LIMIT) ? 1 : 0;
            locals.keep = 0;
            locals.h = state.get().holdings.get(locals.p.holdingId);
            if (locals.h.active == 0 || locals.p.shares == 0 || locals.h.shares < locals.p.shares)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // Resting sell needs a free ask slot, ledger and contract-wide.
            if (locals.resting != 0)
            {
                if (locals.h.askShares != 0) { output.returnCode = QPOOL_ERR_QX_BID_PENDING; return; }
                locals.pkIn.asset = locals.h.asset;
                locals.pkIn.ipoContractIndex = locals.h.ipoContractIndex;
                locals.pkIn.payerIndex = locals.h.payerIndex;
                locals.pkIn.dividendPayer = locals.h.dividendPayer;
                CALL(SourceKeyOf, locals.pkIn, locals.pkOut);
                if (locals.pkOut.valid == 0 || !state.get().sources.get(locals.pkOut.key, locals.pLed))
                {
                    output.returnCode = QPOOL_ERR_NOT_FOUND; return;
                }
                if (locals.pLed.unsettled != 0) { output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return; }
                if (locals.pLed.askCount >= QPOOL_MAX_QX_ORDERS_PER_LEDGER) { output.returnCode = QPOOL_ERR_QX_BID_PENDING; return; }
                // One pool holds at most this many ask-side places.
                locals.cntSlots = 0;
                for (locals.i = 0; locals.i < locals.pLed.askCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
                {
                    locals.ho = state.get().holdings.get(locals.pLed.askHold.get(locals.i));
                    if (locals.ho.poolId == locals.p.poolId) locals.cntSlots = locals.cntSlots + 1;
                }
                if (locals.cntSlots >= QPOOL_MAX_QX_ORDERS_PER_POOL_PER_SIDE) { output.returnCode = QPOOL_ERR_POOL_SLOTS; return; }
                if (state.get().restingAsks >= QPOOL_MAX_RESTING_ASKS) { output.returnCode = QPOOL_ERR_CAPACITY; return; }
            }
            // Re-checked in case a mandate reached here another way.
            if (locals.p.price == 0 || smul(locals.p.price, locals.p.shares) >= (uint64)MAX_AMOUNT)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // Same escrow rule as SELL_QSWAP, read without syncing (would write).
            locals.escIn.asset = locals.h.asset;
            locals.escIn.ipoContractIndex = locals.h.ipoContractIndex;
            locals.escIn.payerIndex = locals.h.payerIndex;
            locals.escIn.dividendPayer = locals.h.dividendPayer;
            locals.escIn.forSale = 1;
            CALL(HoldingEscrow, locals.escIn, locals.escOut);
            if (locals.escOut.escrow != 0)
            {
                output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
            }
            // The shares must exist, whoever manages them.
            locals.heldBefore = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            if (locals.heldBefore < (sint64)locals.p.shares)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // QX needs its own management; shares elsewhere are handed over first.
            locals.managedQx = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false },
                AssetPossessionSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false });
            // Excludes shares reserved by QPOOL's own resting asks at any price.
            locals.restIn.asset = locals.h.asset;
            locals.restIn.price = locals.p.price;
            CALL(QxAskRest, locals.restIn, locals.restOut);
            if (locals.restOut.returnCode != QPOOL_OK)
            {
                output.returnCode = locals.restOut.returnCode; return;
            }
            locals.restBeforeP = locals.restOut.rest;
            locals.reservedAll = locals.restOut.total;
            locals.managedQx = (locals.managedQx > (sint64)locals.reservedAll) ? locals.managedQx - (sint64)locals.reservedAll : 0;
            locals.fromSelf = 0;
            locals.fromQswap = 0;
            locals.costs = 0;
            if (locals.managedQx < (sint64)locals.p.shares)
            {
                locals.remaining = locals.p.shares - (uint64)locals.managedQx;
                locals.managedBySelf = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, SELF_INDEX, false, false },
                    AssetPossessionSelect{ SELF, SELF_INDEX, false, false });
                locals.alreadyManaged = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false });
                if (locals.managedBySelf < 0) locals.managedBySelf = 0;
                if (locals.alreadyManaged < 0) locals.alreadyManaged = 0;
                locals.fromSelf = ((uint64)locals.managedBySelf < locals.remaining)
                    ? (uint64)locals.managedBySelf : locals.remaining;
                locals.fromQswap = locals.remaining - locals.fromSelf;
                if (locals.fromQswap > (uint64)locals.alreadyManaged)
                {
                    // The rest is under some other contract's management: not ours to move.
                    output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
                }
                if (locals.fromSelf > 0) locals.costs = locals.costs + (uint64)QPOOL_QX_TRANSFER_FEE;
                if (locals.fromQswap > 0) locals.costs = locals.costs + (uint64)QPOOL_QX_TRANSFER_FEE;
            }
            // Visible book must meet the minimum now; nothing can change it before the ask.
            locals.bookIn.asset = locals.h.asset;
            locals.bookIn.limitPrice = locals.p.price;
            locals.bookIn.shares = locals.p.shares;
            CALL(QxBidBook, locals.bookIn, locals.bookOut);
            if (locals.bookOut.returnCode != QPOOL_OK)
            {
                output.returnCode = locals.bookOut.returnCode; return;
            }
            if (locals.resting == 0
                && (locals.bookOut.sold == 0 || locals.bookOut.net < locals.p.quAmount
                    || locals.bookOut.net <= locals.costs))
            {
                output.returnCode = QPOOL_ERR_NO_FILL; return;
            }
            // resting sell whose fills don't cover QX's hand-over fee
            // (at most 2x100) draws from QPOOL's own revenue instead.
            // Refused if revenue can't cover it (never leaves books short).
            if (locals.resting != 0 && locals.costs > 0 && locals.bookOut.net <= locals.costs && state.get().pendingRevenue < locals.costs)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
            }
            // resting asks need crediting with fills since last credit
            // BEFORE a new ask joins; sold shares came off front.
            // A cheaper new ask mustn't be handed them.
            if (locals.resting != 0 && locals.pLed.askCount > 0)
            {
                locals.raIn.asset = locals.h.asset;
                locals.raIn.payerIndex = (locals.h.ipoContractIndex != 0) ? locals.h.ipoContractIndex : locals.h.payerIndex;
                locals.raIn.dividendPayer = locals.h.dividendPayer;
                CALL(ReconcileLedgerAsks, locals.raIn, locals.raOut);
                locals.h = state.get().holdings.get(locals.p.holdingId);
            }

            // ---- effects ----
            qpi.getEntity(SELF, locals.ent);
            locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.gaBefore = state.get().globalUnattributed;
            locals.code = QPOOL_OK;
            locals.placed = 0;
            locals.rest = 0;
            locals.sold = 0;
            locals.cancelFailed = 0;

            if (locals.fromSelf > 0)
            {
                locals.rel = qpi.releaseShares(locals.h.asset, SELF, SELF, (sint64)locals.fromSelf,
                    QPOOL_QX_CONTRACT_INDEX, QPOOL_QX_CONTRACT_INDEX, QPOOL_QX_TRANSFER_FEE);
                if (locals.rel < 0) locals.code = QPOOL_ERR_TRANSFER_FAILED;
            }
            if (locals.code == QPOOL_OK && locals.fromQswap > 0)
            {
                locals.xferToQxIn.asset = locals.h.asset;
                locals.xferToQxIn.numberOfShares = (sint64)locals.fromQswap;
                locals.xferToQxIn.newManagingContractIndex = QPOOL_QX_CONTRACT_INDEX;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, TransferShareManagementRights,
                    locals.xferToQxIn, locals.xferToQxOut, QPOOL_QX_TRANSFER_FEE, xferQxErr);
                if (xferQxErr != NoCallError
                    || locals.xferToQxOut.transferredNumberOfShares < (sint64)locals.fromQswap)
                {
                    locals.code = QPOOL_ERR_TRANSFER_FAILED;
                }
            }
            if (locals.code == QPOOL_OK)
            {
                // Places the ask; QX matches resting bids, best price first.
                locals.heldQxBefore = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false });
                // Capped to the replayed window so the replay stays exact.
                locals.askShares = (locals.bookOut.windowFull != 0) ? locals.bookOut.sold : locals.p.shares;
                locals.qxAskIn.issuer = locals.h.asset.issuer;
                locals.qxAskIn.assetName = locals.h.asset.assetName;
                locals.qxAskIn.price = (sint64)locals.p.price;
                locals.qxAskIn.numberOfShares = (sint64)locals.askShares;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, AddToAskOrder,
                    locals.qxAskIn, locals.qxAskOut, 0, qxAskErr);
                // 0 means QX rejected the order; nothing rests.
                if (qxAskErr != NoCallError || locals.qxAskOut.addedNumberOfShares <= 0)
                {
                    locals.code = QPOOL_ERR_EXTERNAL_CALL;
                }
                else
                {
                    locals.placed = 1;
                }
            }
            if (locals.placed != 0)
            {
                // Bounds (not measures) what sold: self-fills don't shrink the pile.
                locals.heldQxAfter = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false });
                locals.soldByHeld = (locals.heldQxBefore > locals.heldQxAfter)
                    ? (uint64)(locals.heldQxBefore - locals.heldQxAfter) : 0;
                // Unfilled part of the ask, per QX's own book.
                locals.restIn.asset = locals.h.asset;
                locals.restIn.price = locals.p.price;
                CALL(QxAskRest, locals.restIn, locals.restOut);
                if (locals.restOut.returnCode == QPOOL_OK)
                {
                    // Only this ask's growth counts, not a prior resting order.
                    locals.rest = (locals.restOut.rest > locals.restBeforeP) ? locals.restOut.rest - locals.restBeforeP : 0;
                }
                else
                {
                    // QX didn't answer (can't happen right after acceptance).
                    locals.rest = (locals.soldByHeld < locals.askShares) ? locals.askShares - locals.soldByHeld : 0;
                }
                if (locals.rest > locals.askShares) locals.rest = locals.askShares;
                // Cancels the unfilled rest so nothing of QPOOL's rests.
                if (locals.rest > 0 && locals.resting == 0)
                {
                    locals.qxRemIn.issuer = locals.h.asset.issuer;
                    locals.qxRemIn.assetName = locals.h.asset.assetName;
                    locals.qxRemIn.price = (sint64)locals.p.price;
                    locals.qxRemIn.numberOfShares = (sint64)locals.rest;
                    INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, RemoveFromAskOrder,
                        locals.qxRemIn, locals.qxRemOut, 0, qxRemErr);
                    if (qxRemErr != NoCallError
                        || locals.qxRemOut.removedNumberOfShares != (sint64)locals.rest)
                    {
                        locals.cancelFailed = 1;
                        // What QX didn't take off its book still rests there: tracked as a resting ask
                        // (as SELL_QX_LIMIT's), so its later fills are credited and shares stay exact.
                        locals.keep = locals.rest;
                        if (qxRemErr == NoCallError && locals.qxRemOut.removedNumberOfShares > 0)
                        {
                            locals.keep = ((uint64)locals.qxRemOut.removedNumberOfShares < locals.rest)
                                ? locals.rest - (uint64)locals.qxRemOut.removedNumberOfShares : 0;
                        }
                    }
                }
                locals.sold = locals.askShares - locals.rest;
                if (locals.resting != 0) locals.keep = locals.rest;      // unfilled part stays on QX's book
                // Capped by evidence: pile shrinkage plus self-fills the replay counted.
                if (locals.sold > sadd(locals.soldByHeld, locals.bookOut.ownTaken))
                {
                    locals.sold = sadd(locals.soldByHeld, locals.bookOut.ownTaken);
                }
            }

            // All calls done: unpark what the hook parked meanwhile.
            locals.unpIn.before = locals.gaBefore;
            CALL(UnparkArrivals, locals.unpIn, locals.unpOut);

            if (locals.sold == 0 && locals.keep == 0)
            {
                // Nothing sold or resting: any hand-over fee spent is paid from revenue.
                locals.cfIn.balBefore = locals.balBefore;
                CALL(ChargeFailedSale, locals.cfIn, locals.cfOut);
                output.returnCode = (locals.code != QPOOL_OK) ? locals.code : QPOOL_ERR_EXTERNAL_CALL;
                return;
            }

            // Something sold: from here sale is recorded whatever else happened.
            qpi.getEntity(SELF, locals.ent);
            locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.received = (locals.balAfter > locals.balBefore) ? locals.balAfter - locals.balBefore : 0;
            // A resting sell's hand-over fee (if any) is paid from revenue.
            if (locals.resting != 0 && locals.received == 0)
            {
                locals.cfIn.balBefore = locals.balBefore;
                CALL(ChargeFailedSale, locals.cfIn, locals.cfOut);
            }
            // Resting part recorded first; the weight change below removes sold+resting.
            if (locals.keep > 0)
            {
                locals.aaIn.holdingId = locals.p.holdingId;
                locals.aaIn.newAsk = locals.keep;
                locals.aaIn.price = locals.p.price;
                CALL(ApplyAsk, locals.aaIn, locals.aaOut);
                locals.h = state.get().holdings.get(locals.p.holdingId);
                if (locals.h.askShares != locals.keep) locals.keep = 0;      // ledger had no room: not tracked
            }
            // ApplyHolding credits earned dividends, shrinks weight, retires if empty.
            locals.apIn.holdingId = locals.p.holdingId;
            locals.apIn.h = locals.h;
            locals.apIn.newShares = locals.h.shares - locals.sold - locals.keep;
            locals.apIn.newPending = locals.h.pendingShares;
            locals.apIn.markSettled = 0;
            locals.apIn.claimEscrow = 0;
            locals.apIn.retire = (locals.apIn.newShares == 0 && locals.h.pendingShares == 0 && locals.h.askShares == 0) ? 1 : 0;
            CALL(ApplyHolding, locals.apIn, locals.apOut);
            locals.h = locals.apOut.h;
            locals.crIn.holdingId = locals.p.holdingId;
            locals.crIn.h = locals.h;
            locals.crIn.received = locals.received;
            CALL(CreditProceeds, locals.crIn, locals.crOut);
            locals.h = locals.crOut.h;
            output.proceeds = locals.crOut.net;
            output.sold = locals.sold;
            if (locals.cancelFailed != 0)
            {
                // Shouldn't happen: sale still recorded, caller told part may rest.
                locals.p.status = QPOOL_PROP_EXECUTED;
                state.mut().poolProposals.set(input.proposalId, locals.p);
                output.returnCode = QPOOL_ERR_EXTERNAL_CALL;
                return;
            }
        }
        else
        {
            // No other kind is ever proposed (Propose).
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }

        locals.p.status = QPOOL_PROP_EXECUTED;
        state.mut().poolProposals.set(input.proposalId, locals.p);
        // Overspent IPO bid still recorded; caller told books are short.
        output.returnCode = (locals.overspent != 0) ? QPOOL_ERR_BOOKS_INCONSISTENT : QPOOL_OK;
    }

    // ======================== CancelQxAsk ========================
    // Reclaims SELL_QX_LIMIT's resting sell (mirror of CancelQxBid; no refund).
    // Operator any time, anyone past max age; credits then cancels.
    struct CancelQxAsk_input { uint64 poolId; uint64 holdingId; };
    // cancelledShares: taken off QX's book. pendingLeft: still resting.
    struct CancelQxAsk_output { uint32 returnCode; uint64 cancelledShares; uint64 pendingLeft; };
    struct CancelQxAsk_locals
    {
        IsPoolOperator_input opIn; IsPoolOperator_output opOut;
        Pool pool; Holding h;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        ReconcileLedgerAsks_input raIn; ReconcileLedgerAsks_output raOut;
        QxAskRest_input restIn; QxAskRest_output restOut;
        QX::RemoveFromAskOrder_input rmIn; QX::RemoveFromAskOrder_output rmOut;
        ApplyAsk_input aaIn; ApplyAsk_output aaOut;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        ResolveUnresolved_input rsIn; ResolveUnresolved_output rsOut;
        uint64 allowed; uint64 n;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(CancelQxAsk)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        output.cancelledShares = 0;
        output.pendingLeft = 0;
        if (input.poolId >= QPOOL_MAX_POOLS || input.holdingId >= QPOOL_MAX_HOLDINGS)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.pool.active == 0 || locals.h.costBasis == 0 || locals.h.active == 0 || locals.h.poolId != input.poolId)
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led))
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        locals.opIn.pool = locals.pool;
        locals.opIn.who = qpi.invocator();
        CALL(IsPoolOperator, locals.opIn, locals.opOut);
        locals.allowed = locals.opOut.yes;
        if (locals.allowed == 0 && locals.h.askShares > 0 && locals.h.askPrice != 0
            && (uint64)qpi.tick() > locals.h.askTick
            && (uint64)qpi.tick() - locals.h.askTick > QPOOL_QX_ORDER_MAX_AGE_TICKS)
        {
            locals.allowed = 1;
        }
        if (locals.allowed == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        if (locals.h.askShares == 0 || locals.led.askCount == 0)
        {
            output.returnCode = QPOOL_ERR_NO_PENDING_ASK; return;
        }
        if (locals.h.askPrice == 0)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }
        // Splits parked escrow before anything else touches the evidence.
        if (locals.led.unresolved > 0)
        {
            locals.rsIn.asset = locals.h.asset;
            locals.rsIn.payerIndex = (locals.h.ipoContractIndex != 0) ? locals.h.ipoContractIndex : locals.h.payerIndex;
            locals.rsIn.dividendPayer = locals.h.dividendPayer;
            CALL(ResolveUnresolved, locals.rsIn, locals.rsOut);
            state.get().sources.get(locals.kout.key, locals.led);
            locals.h = state.get().holdings.get(input.holdingId);
        }
        // Credits already-happened sales to every resting sell first.
        locals.raIn.asset = locals.h.asset;
        locals.raIn.payerIndex = (locals.h.ipoContractIndex != 0) ? locals.h.ipoContractIndex : locals.h.payerIndex;
        locals.raIn.dividendPayer = locals.h.dividendPayer;
        CALL(ReconcileLedgerAsks, locals.raIn, locals.raOut);
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.askShares == 0)
        {
            output.returnCode = QPOOL_ERR_NO_PENDING_ASK; return;      // every share has sold: the credit above booked it
        }
        // Caps at what QX still lists; order may be shared.
        locals.restIn.asset = locals.h.asset;
        locals.restIn.price = locals.h.askPrice;
        CALL(QxAskRest, locals.restIn, locals.restOut);
        if (locals.restOut.returnCode != QPOOL_OK) { output.returnCode = locals.restOut.returnCode; output.pendingLeft = locals.h.askShares; return; }
        locals.n = (locals.restOut.rest < locals.h.askShares) ? locals.restOut.rest : locals.h.askShares;
        if (locals.n == 0)
        {
            output.pendingLeft = locals.h.askShares;
            output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
        }
        locals.rmIn.issuer = locals.h.asset.issuer;
        locals.rmIn.assetName = locals.h.asset.assetName;
        locals.rmIn.price = (sint64)locals.h.askPrice;
        locals.rmIn.numberOfShares = (sint64)locals.n;
        INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, RemoveFromAskOrder, locals.rmIn, locals.rmOut, (sint64)0, rmErr);
        if (rmErr != NoCallError || locals.rmOut.removedNumberOfShares != (sint64)locals.n)
        {
            output.pendingLeft = locals.h.askShares;
            output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
        }
        // Sell shrinks (or leaves the list), shares return via ApplyHolding.
        locals.aaIn.holdingId = input.holdingId;
        locals.aaIn.newAsk = locals.h.askShares - locals.n;
        locals.aaIn.price = locals.h.askPrice;
        CALL(ApplyAsk, locals.aaIn, locals.aaOut);
        locals.h = state.get().holdings.get(input.holdingId);
        locals.apIn.holdingId = input.holdingId;
        locals.apIn.h = locals.h;
        locals.apIn.newShares = locals.h.shares + locals.n;
        locals.apIn.newPending = locals.h.pendingShares;
        locals.apIn.markSettled = 0;
        locals.apIn.claimEscrow = 1;
        locals.apIn.retire = 0;
        CALL(ApplyHolding, locals.apIn, locals.apOut);
        output.cancelledShares = locals.n;
        output.pendingLeft = locals.apOut.h.askShares;
        output.returnCode = QPOOL_OK;
    }

    // Syncs a QX-bid holding's shares; permissionless. IPO uses SettleIpo instead.
    // Unclaimed = universe total minus recognised; capped at pendingShares, idempotent.
    PUBLIC_PROCEDURE_WITH_LOCALS(ReconcileHolding)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0 || locals.h.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led))
        {
            output.returnCode = (locals.h.ipoContractIndex != 0 && locals.h.askShares == 0) ? QPOOL_ERR_WRONG_STATUS : QPOOL_ERR_NOT_FOUND; return;
        }
        // IPO holdings with a resting sell or parked slice reconcile.
        if (locals.h.ipoContractIndex != 0 && locals.h.askShares == 0 && locals.led.unresolved == 0)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        // CONTRACT ledger: QX fills vs IPO shares separate once settled.
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && locals.led.unsettled != 0)
        {
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }

        // Credits all resting bids, priority order, not just this one's.
        if (locals.led.unresolved > 0)
        {
            locals.rsIn.asset = locals.h.asset;
            locals.rsIn.payerIndex = (locals.h.ipoContractIndex != 0) ? locals.h.ipoContractIndex : locals.h.payerIndex;
            locals.rsIn.dividendPayer = locals.h.dividendPayer;
            CALL(ResolveUnresolved, locals.rsIn, locals.rsOut);
        }
        // Credits every resting bid's fills, then every resting ask's sales.
        if ((locals.h.pendingShares > 0 && locals.h.ipoContractIndex == 0) || locals.h.askShares > 0)
        {
            locals.rlIn.asset = locals.h.asset;
            locals.rlIn.payerIndex = (locals.h.ipoContractIndex != 0) ? locals.h.ipoContractIndex : locals.h.payerIndex;
            locals.rlIn.dividendPayer = locals.h.dividendPayer;
            locals.rlIn.useUnrec = 0;
            locals.rlIn.unrec = 0;
            if (locals.led.qxCount > 0) CALL(ReconcileLedgerQx, locals.rlIn, locals.rlOut);
            locals.raIn.asset = locals.h.asset;
            locals.raIn.payerIndex = locals.rlIn.payerIndex;
            locals.raIn.dividendPayer = locals.rlIn.dividendPayer;
            if (locals.led.askCount > 0) CALL(ReconcileLedgerAsks, locals.raIn, locals.raOut);
            locals.h = state.get().holdings.get(input.holdingId);
        }
        output.shares = locals.h.shares;
        output.pendingShares = locals.h.pendingShares;
        output.askShares = locals.h.askShares;
        output.returnCode = QPOOL_OK;
    }

    // ======================== CancelQxBid ========================
    // Reclaims a resting BUY_QX bid.
    // WHO: operator any time, anyone past max age; QU goes to seat owners.
    // WHAT: counts fills first (no-op if full); else asks QX to remove rest.
    // REFUND: split by cost units like SettleIpo; shrinks owner cost pro-rata.
    // Holding retires if empty; slot frees if it never earned.
    struct CancelQxBid_input { uint64 poolId; uint64 holdingId; };
    // cancelledShares: removed from QX. refunded: credited to owners. pendingLeft: still resting.
    struct CancelQxBid_output { uint32 returnCode; uint64 cancelledShares; uint64 refunded; uint64 pendingLeft; };
    struct CancelQxBid_locals
    {
        IsPoolOperator_input opIn; IsPoolOperator_output opOut;
        Pool pool; Holding h; ContribKey ck; Contribution c; OwnKey ok; Ownership own; OfferKey fk;
        SourceKeyOf_input kin; SourceKeyOf_output kout; SourceLedger led;
        ApplyHolding_input apIn; ApplyHolding_output apOut;
        QxWaterfall_input wIn; QxWaterfall_output wOut;
        TakeBackRefund_input tbIn; TakeBackRefund_output tbOut;
        QX::RemoveFromBidOrder_input rmIn; QX::RemoveFromBidOrder_output rmOut;
        Entity ent; uint128 accrued;
        BidFills_input bfIn; BidFills_output bfOut;
        ResolveUnresolved_input rsIn; ResolveUnresolved_output rsOut;
        uint64 allowed; uint64 unclaimed; uint64 newClaim; uint64 pendingNow; uint64 removed;
        uint64 balBefore; uint64 balAfter; uint64 gaBefore; uint64 arrived; uint64 viaHook; uint64 refund;
        uint64 give; uint64 returned; uint64 leftover; uint64 base; uint64 i; uint64 prefix; uint64 cum; uint64 prevCum; uint64 refundEach;
        uint64 dropped; uint64 offersDropped; uint64 freed;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(CancelQxBid)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        output.cancelledShares = 0;
        output.refunded = 0;
        output.pendingLeft = 0;
        // ---- 1. the holding, its pool and its ledger (reads only) ----
        if (input.poolId >= QPOOL_MAX_POOLS || input.holdingId >= QPOOL_MAX_HOLDINGS)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.pool.active == 0 || locals.h.costBasis == 0 || locals.h.active == 0 || locals.h.poolId != input.poolId)
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        if (locals.h.ipoContractIndex != 0)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;      // an IPO holding's pendingShares are seats, not a QX bid
        }
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0 || !state.get().sources.get(locals.kout.key, locals.led))
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // ---- 2. who may cancel ----
        // Operators any time; everyone else once the bid is stale.
        locals.opIn.pool = locals.pool;
        locals.opIn.who = qpi.invocator();
        CALL(IsPoolOperator, locals.opIn, locals.opOut);
        locals.allowed = locals.opOut.yes;
        if (locals.allowed == 0 && locals.h.pendingShares > 0 && locals.h.qxBidPrice != 0
            && (uint64)qpi.tick() > locals.h.qxBidTick
            && (uint64)qpi.tick() - locals.h.qxBidTick > QPOOL_QX_ORDER_MAX_AGE_TICKS)
        {
            locals.allowed = 1;
        }
        if (locals.allowed == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        // ---- 3. what still rests (what ReconcileHolding would credit) ----
        if (locals.h.pendingShares == 0 || locals.led.pendingQx == 0)
        {
            output.returnCode = QPOOL_ERR_NO_PENDING_BID; return;
        }
        // Same CONTRACT-ledger settlement rule as ReconcileHolding.
        if (locals.kout.key.kind == QPOOL_SOURCE_CONTRACT && locals.led.unsettled != 0)
        {
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }
        // Splits parked escrow before anything else touches the evidence.
        if (locals.led.unresolved > 0)
        {
            locals.rsIn.asset = locals.h.asset;
            locals.rsIn.payerIndex = locals.h.payerIndex;
            locals.rsIn.dividendPayer = locals.h.dividendPayer;
            CALL(ResolveUnresolved, locals.rsIn, locals.rsOut);
            state.get().sources.get(locals.kout.key, locals.led);
            locals.h = state.get().holdings.get(input.holdingId);
        }
        // Unreadable book refuses before anything is written.
        locals.bfIn.asset = locals.h.asset;
        locals.bfIn.led = locals.led;
        CALL(BidFills, locals.bfIn, locals.bfOut);
        if (locals.bfOut.ok == 0) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
        locals.unclaimed = locals.bfOut.fills;
        // This bid's fills: what the priority-order waterfall allocates to it.
        locals.wIn.led = locals.led;
        locals.wIn.unrec = locals.unclaimed;
        CALL(QxWaterfall, locals.wIn, locals.wOut);
        locals.newClaim = 0;
        for (locals.i = 0; locals.i < locals.led.qxCount && locals.i < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.i++)
        {
            if (locals.led.qxHold.get(locals.i) == input.holdingId) locals.newClaim = locals.wOut.alloc.get(locals.i);
        }
        locals.pendingNow = locals.h.pendingShares - locals.newClaim;
        if (locals.pendingNow == 0)
        {
            output.returnCode = QPOOL_ERR_NO_PENDING_BID; return;      // every share has filled: ReconcileHolding credits them
        }
        // No recorded price means the books are wrong (Execute always records one).
        if (locals.h.qxBidPrice == 0)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }

        // ---- 4. the call to QX: still no write ----
        qpi.getEntity(SELF, locals.ent);
        locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.gaBefore = state.get().globalUnattributed;
        locals.rmIn.issuer = locals.h.asset.issuer;
        locals.rmIn.assetName = locals.h.asset.assetName;
        locals.rmIn.price = (sint64)locals.h.qxBidPrice;
        locals.rmIn.numberOfShares = (sint64)locals.pendingNow;
        INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, RemoveFromBidOrder,
            locals.rmIn, locals.rmOut, (sint64)0, rmErr);
        locals.removed = 0;
        if (rmErr == NoCallError && locals.rmOut.removedNumberOfShares > 0)
        {
            locals.removed = (uint64)locals.rmOut.removedNumberOfShares;
            if (locals.removed > locals.pendingNow) locals.removed = locals.pendingNow;
        }
        if (locals.removed == 0)
        {
            // Call failed, or QX holds no matching order; nothing moved.
            output.pendingLeft = locals.pendingNow;
            output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
        }
        // QX's payback = min(price x shares, balance rise, hook's parked amount) --
        // books can only err toward leaving QU unowned (BuyRefund-style).
        // It arrived as an ordinary transfer, sitting in globalUnattributed; take it back.
        qpi.getEntity(SELF, locals.ent);
        locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.arrived = (locals.balAfter > locals.balBefore) ? locals.balAfter - locals.balBefore : 0;
        locals.viaHook = (state.get().globalUnattributed > locals.gaBefore) ? state.get().globalUnattributed - locals.gaBefore : 0;
        locals.refund = smul(locals.h.qxBidPrice, locals.removed);
        if (locals.arrived < locals.refund) locals.refund = locals.arrived;
        if (locals.viaHook < locals.refund) locals.refund = locals.viaHook;
        locals.tbIn.amount = locals.refund;
        CALL(TakeBackRefund, locals.tbIn, locals.tbOut);

        // ---- 5. the books: from here on nothing refuses ----
        // Fills credited, bid lowered via the choke point (ApplyHolding): syncs
        // dividends on the old weight first, moves ledger totals, then pays
        // dividends the hook set aside for the new fills (as ReconcileHolding).
        locals.apIn.holdingId = input.holdingId;
        locals.apIn.h = locals.h;
        locals.apIn.newShares = locals.h.shares + locals.newClaim;
        locals.apIn.newPending = locals.pendingNow - locals.removed;
        locals.apIn.markSettled = 0;
        locals.apIn.claimEscrow = (locals.newClaim > 0) ? 1 : 0;
        locals.apIn.retire = 0;
        CALL(ApplyHolding, locals.apIn, locals.apOut);
        locals.h = locals.apOut.h;

        // Refund goes to seat owners.
        // A holding with shares or earnings keeps 1 cost unit.
        locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        locals.give = locals.refund;
        if ((locals.h.shares > 0 || locals.h.totalPayouts > 0) && locals.give >= locals.h.costBasis) locals.give = locals.h.costBasis - 1;
        locals.returned = 0;
        locals.dropped = 0;
        locals.offersDropped = 0;
        if (locals.give > 0)
        {
            locals.prefix = 0;
            locals.prevCum = 0;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ok.member = state.get().members.get(locals.base + locals.i);
                locals.ok.holdingId = input.holdingId;
                if (!state.get().ownership.get(locals.ok, locals.own)) continue;
                if (locals.own.cost == 0) continue;
                // Each member refunded once, at his roster slot (as SettleIpo).
                locals.ck.member = locals.ok.member;
                locals.ck.poolId = locals.h.poolId;
                locals.c.uncommitted = 0; locals.c.committed = 0; locals.c.lockedForVotes = 0;
                locals.c.lockStartTick = 0; locals.c.lockExpiryTick = 0; locals.c.lastDepositTick = 0; locals.c.freshQu = 0;
                locals.c.memberIdx = locals.i;
                if (state.get().contributions.get(locals.ck, locals.c) && locals.c.memberIdx != locals.i) continue;
                // Splits `give` pro-rata by running-total rounding; sums to `give` exactly.
                locals.prefix = locals.prefix + locals.own.cost;
                locals.cum = div((uint128)locals.prefix * (uint128)locals.give, (uint128)locals.h.costBasis).low;
                locals.refundEach = (locals.cum > locals.prevCum) ? locals.cum - locals.prevCum : 0;
                locals.prevCum = locals.cum;
                if (locals.refundEach > locals.own.cost) locals.refundEach = locals.own.cost;
                if (locals.refundEach > locals.give - locals.returned) locals.refundEach = locals.give - locals.returned;
                if (locals.refundEach == 0) continue;

                // Crystallise accrual before cost shrinks, or it re-prices the payout.
                locals.accrued = (uint128)locals.own.cost
                    * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
                locals.own.claimable = sadd(locals.own.claimable, locals.accrued.high);
                locals.own.payoutDebtX64 = locals.h.payoutPerCostX64;
                locals.own.cost = locals.own.cost - locals.refundEach;
                // Offer withdrawn: a shrunk seat would oversell what owner named.
                locals.fk.seller = locals.ok.member;
                locals.fk.holdingId = input.holdingId;
                if (state.get().offers.contains(locals.fk))
                {
                    state.mut().offers.removeByKey(locals.fk);
                    locals.offersDropped = locals.offersDropped + 1;
                }
                if (locals.own.cost == 0 && locals.own.claimable == 0)
                {
                    // Nothing left and nothing owed: the row goes.
                    state.mut().ownership.removeByKey(locals.ok);
                    locals.dropped = locals.dropped + 1;
                }
                else
                {
                    state.mut().ownership.set(locals.ok, locals.own);
                }

                locals.c.uncommitted = sadd(locals.c.uncommitted, locals.refundEach);
                // Handed-back capital is new money for open votes; the member's other money keeps its vote.
                if ((uint64)qpi.tick() - (uint64)locals.c.lastDepositTick > QPOOL_VOTE_WINDOW) locals.c.freshQu = 0;
                locals.c.freshQu = sadd(locals.c.freshQu, locals.refundEach);
                locals.c.lastDepositTick = qpi.tick();
                locals.c.committed = (locals.c.committed > locals.refundEach)
                    ? locals.c.committed - locals.refundEach : 0;
                state.mut().contributions.set(locals.ck, locals.c);
                locals.returned = sadd(locals.returned, locals.refundEach);
            }
            locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, locals.returned);
            locals.pool.committedTotal = (locals.pool.committedTotal > locals.returned)
                ? locals.pool.committedTotal - locals.returned : 0;
            locals.h.costBasis = (locals.h.costBasis > locals.returned)
                ? locals.h.costBasis - locals.returned : 0;
        }
        // Unhandled leftover (rounding, kept unit) belongs to nobody: QPOOL revenue.
        if (locals.refund > locals.returned)
        {
            locals.leftover = locals.refund - locals.returned;
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.leftover);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.leftover);
        }

        // Fully refunded, never earned: clears all seats/offers for reuse.
        locals.freed = 0;
        if (locals.h.costBasis == 0 && locals.h.totalPayouts == 0 && locals.h.shares == 0 && locals.h.pendingShares == 0 && locals.h.askShares == 0)
        {
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ok.member = state.get().members.get(locals.base + locals.i);
                locals.ok.holdingId = input.holdingId;
                if (state.get().ownership.contains(locals.ok))
                {
                    state.mut().ownership.removeByKey(locals.ok);
                    locals.dropped = locals.dropped + 1;
                }
                locals.fk.seller = locals.ok.member;
                locals.fk.holdingId = input.holdingId;
                if (state.get().offers.contains(locals.fk))
                {
                    state.mut().offers.removeByKey(locals.fk);
                    locals.offersDropped = locals.offersDropped + 1;
                }
            }
            locals.freed = 1;
        }
        // Gives back the quota used; a freed holding frees its slot.
        locals.pool.ownershipRows = (locals.pool.ownershipRows > locals.dropped) ? locals.pool.ownershipRows - locals.dropped : 0;
        locals.pool.offerCount = (locals.pool.offerCount > locals.offersDropped) ? locals.pool.offerCount - locals.offersDropped : 0;
        if (locals.freed != 0)
        {
            locals.pool.holdingCount = (locals.pool.holdingCount > 0) ? locals.pool.holdingCount - 1 : 0;
            if (input.holdingId < state.get().holdingFreeHint) state.mut().holdingFreeHint = input.holdingId;
        }
        state.mut().pools.set(locals.h.poolId, locals.pool);
        locals.h.rows = (locals.h.rows > locals.dropped) ? (uint32)(locals.h.rows - locals.dropped) : 0;
        // Freed slot carries no incarnation; no mandate can target it.
        if (locals.freed != 0) locals.h.incarnation = 0;

        if (locals.h.shares == 0 && locals.h.pendingShares == 0 && locals.h.askShares == 0)      // a holding can rest a sell of shares its bid won
        {
            // Nothing left: leaves its ledger like any sold-out holding.
            locals.apIn.holdingId = input.holdingId;
            locals.apIn.h = locals.h;
            locals.apIn.newShares = 0;
            locals.apIn.newPending = 0;
            locals.apIn.markSettled = 0;
            locals.apIn.claimEscrow = 0;
            locals.apIn.retire = 1;
            CALL(ApplyHolding, locals.apIn, locals.apOut);
            locals.h = locals.apOut.h;
        }
        else
        {
            state.mut().holdings.set(input.holdingId, locals.h);
        }

        output.cancelledShares = locals.removed;
        output.refunded = locals.returned;
        output.pendingLeft = locals.h.pendingShares;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Payouts ========================

    // Claims one seat's dividends/proceeds on one holding, paid to input.owner.
    // A worthless row (cost 0, or the holding retired) is cleaned up here too.
    // Nothing-owed on a non-retired holding writes nothing.
    PRIVATE_PROCEDURE_WITH_LOCALS(ClaimSeat)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        locals.ok.member = input.owner;
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own))
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }
        locals.retired = (locals.h.active == 0 && locals.h.ipoAvailable == 0 && locals.h.ipoAtRisk == 0) ? 1 : 0;
        // On someone else's behalf only a seat that is about to go may be touched.
        if (input.cleanupOnly != 0 && locals.retired == 0 && locals.own.cost != 0)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        // Previews what the claim would pay, without writing (SyncPreview).
        locals.pvIn.h = locals.h;
        CALL(SyncPreview, locals.pvIn, locals.pvOut);
        locals.pending = (uint128)locals.own.cost
            * (locals.pvOut.h.payoutPerCostX64 - locals.own.payoutDebtX64);
        locals.owed = sadd(locals.own.claimable, locals.pending.high);
        if (locals.owed == 0 && locals.retired == 0 && locals.own.cost != 0)
        {
            output.returnCode = QPOOL_ERR_NOTHING_OWED; return;
        }
        // Something to do: pulls earnings via SyncHolding (persists both, or neither).
        locals.syIn.holdingId = input.holdingId;
        locals.syIn.h = locals.h;
        CALL(SyncHolding, locals.syIn, locals.syOut);
        locals.h = locals.syOut.h;
        locals.pending = (uint128)locals.own.cost
            * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
        locals.owed = sadd(locals.own.claimable, locals.pending.high);

        if (locals.owed != 0)
        {
            // Effects before the transfer.
            locals.own.payoutDebtX64 = locals.h.payoutPerCostX64;
            locals.own.claimable = 0;
            state.mut().ownership.set(locals.ok, locals.own);

            if (qpi.transfer(input.owner, (sint64)locals.owed) < 0)
            {
                // Failed payment restores the claim; shouldn't happen if books balance.
                locals.own.claimable = locals.owed;
                state.mut().ownership.set(locals.ok, locals.own);
                output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
            }
            output.paid = locals.owed;
        }

        // Paid or nothing owed: a now-worthless seat goes.
        if (locals.retired != 0 || locals.own.cost == 0)
        {
            state.mut().ownership.removeByKey(locals.ok);
            locals.fk.seller = input.owner;
            locals.fk.holdingId = input.holdingId;
            if (state.get().offers.contains(locals.fk))
            {
                state.mut().offers.removeByKey(locals.fk);
                locals.offerDropped = 1;
            }
            locals.pool = state.get().pools.get(locals.h.poolId);
            locals.pool.ownershipRows = (locals.pool.ownershipRows > 0) ? locals.pool.ownershipRows - 1 : 0;
            locals.pool.offerCount = (locals.pool.offerCount >= locals.offerDropped) ? locals.pool.offerCount - locals.offerDropped : 0;
            locals.h.rows = (locals.h.rows > 0) ? locals.h.rows - 1 : 0;
            if (locals.retired != 0 && locals.h.rows == 0)
            {
                // Last seat of a retired holding gone: slot freed, cost leaves committedTotal.
                locals.pool.holdingCount = (locals.pool.holdingCount > 0) ? locals.pool.holdingCount - 1 : 0;
                if (locals.h.deposited != 0) locals.pool.depositCount = (locals.pool.depositCount > 0) ? locals.pool.depositCount - 1 : 0;
                else locals.pool.committedTotal = (locals.pool.committedTotal > locals.h.costBasis) ? locals.pool.committedTotal - locals.h.costBasis : 0;
                if (input.holdingId < state.get().holdingFreeHint) state.mut().holdingFreeHint = input.holdingId;
                state.mut().holdings.set(input.holdingId, locals.blank);
            }
            else
            {
                state.mut().holdings.set(input.holdingId, locals.h);
            }
            state.mut().pools.set(locals.h.poolId, locals.pool);
        }
        output.returnCode = QPOOL_OK;
    }

    // Claims the invocator's own seat.
    PUBLIC_PROCEDURE_WITH_LOCALS(ClaimPayout)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        locals.csIn.owner = qpi.invocator();
        locals.csIn.holdingId = input.holdingId;
        locals.csIn.cleanupOnly = 0;
        CALL(ClaimSeat, locals.csIn, locals.csOut);
        output.returnCode = locals.csOut.returnCode;
        output.paid = locals.csOut.paid;
    }

    // Closes input.owner's worthless seat for them (R2): anyone may call, the caller pays the action fee,
    // anything owed goes to input.owner. A live seat is refused with nothing written.
    PUBLIC_PROCEDURE_WITH_LOCALS(ClaimPayoutFor)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.owner == NULL_ID) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.csIn.owner = input.owner;
        locals.csIn.holdingId = input.holdingId;
        locals.csIn.cleanupOnly = 1;
        CALL(ClaimSeat, locals.csIn, locals.csOut);
        output.returnCode = locals.csOut.returnCode;
        output.paid = locals.csOut.paid;
    }

    // Further IPO bid, operator-only, bounded by money alone (no ceiling/cooldown).
    // 1. Cheap refusals first.
    // 2. One pass over the 676-slot book (IpoSeatsNow) reconciles free funds.
    // 3. Bid, then writes; paid from funds, evictions fund next rebid.
    PUBLIC_PROCEDURE_WITH_LOCALS(RebidIpo)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        // ---- 1. refusals that need only lookups ----
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.price == 0 || input.price > QPOOL_IPO_MAX_PRICE
            || input.quantity > QPOOL_IPO_MAX_QUANTITY)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.active == 0 || locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0)
        {
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }
        // Operator-only bidding; the owner decided the creator (+ admins) runs the auction.
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.opIn.pool = locals.pool;
        locals.opIn.who = qpi.invocator();
        CALL(IsPoolOperator, locals.opIn, locals.opOut);
        if (locals.pool.active == 0 || locals.opOut.yes == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        if (!state.get().ipoBids.get(input.holdingId, locals.bids))
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;      // every unsettled IPO holding has its list
        }
        // Another holding's price is taken; this holding's price is reused.
        locals.key.ipoContractIndex = locals.h.ipoContractIndex;
        locals.key.price = input.price;
        locals.reuse = 0;
        if (state.get().ipoPrices.get(locals.key, locals.owner))
        {
            if (locals.owner != input.holdingId)
            {
                output.returnCode = QPOOL_ERR_IPO_PRICE_TAKEN; return;
            }
            locals.reuse = 1;
        }
        locals.n = (locals.bids.count < QPOOL_MAX_IPO_BIDS) ? locals.bids.count : QPOOL_MAX_IPO_BIDS;
        locals.rowIn.index = locals.h.ipoContractIndex;
        CALL(IpoRowOf, locals.rowIn, locals.rowOut);
        if (locals.rowOut.found == 0)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }
        locals.row = state.get().ipoTargets.get(locals.rowOut.row);
        if (locals.row.snapshotEpoch != 0)
        {
            output.returnCode = QPOOL_ERR_IPO_REJECTED; return;            // the auction has been read for the last time
        }
        // Auction must be running (outside IPO epoch, bidInIPO returns -1).
        if (qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, 0) < 0)
        {
            output.returnCode = QPOOL_ERR_IPO_REJECTED; return;
        }
        // Must win a seat: on full book, above lowest slot.
        // At or below, core refunds fully and registers price.
        locals.minPrice = qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, (uint32)NUMBER_OF_COMPUTORS - 1);
        if (locals.minPrice > 0 && input.price <= (uint64)locals.minPrice)
        {
            output.returnCode = QPOOL_ERR_PRICE_TOO_LOW; return;
        }
        // Upper bound on funds: prices above book's minimum weren't evicted.
        locals.floorPrice = (locals.minPrice > 0) ? (uint64)locals.minPrice : 0;
        locals.sureValue = 0;
        locals.listed = 0;
        for (locals.k = 0; locals.k < locals.n; locals.k++)
        {
            if (locals.bids.prices.get(locals.k) == input.price) locals.listed = 1;
            if (locals.bids.prices.get(locals.k) > locals.floorPrice)
            {
                locals.sureValue = sadd(locals.sureValue, smul(locals.bids.seatsAt.get(locals.k), locals.bids.prices.get(locals.k)));
            }
        }
        if (locals.reuse != locals.listed)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;      // registry and list should always agree on prices
        }
        locals.atRisk = (locals.sureValue <= locals.h.ipoAtRisk) ? locals.h.ipoAtRisk - locals.sureValue : locals.h.ipoAtRisk;
        locals.maxFunds = sadd(locals.h.ipoAvailable, (locals.atRisk < state.get().ipoRefundEscrow) ? locals.atRisk : state.get().ipoRefundEscrow);
        if (smul(input.price, (input.quantity != 0) ? input.quantity : 1) > locals.maxFunds)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;    // can't even pay for the default one seat
        }
        if (locals.reuse == 0 && state.get().ipoPrices.population() >= QPOOL_MAX_IPO_PRICES)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }

        // ---- 2. the reconcile: one pass over the book ----
        locals.snIn.ipoContractIndex = locals.h.ipoContractIndex;
        locals.snIn.bids = locals.bids;
        CALL(IpoSeatsNow, locals.snIn, locals.snOut);
        locals.shouldBe = locals.snOut.value;               // what currently-held slots are worth at their own prices
        if (locals.shouldBe > locals.h.ipoAtRisk)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;      // more is seated than was ever put in: never invent money
        }
        // Seats lost before this call, capped by what the pot holds.
        locals.freed = locals.h.ipoAtRisk - locals.shouldBe;
        locals.drawn = (locals.freed < state.get().ipoRefundEscrow) ? locals.freed : state.get().ipoRefundEscrow;
        locals.avail = sadd(locals.h.ipoAvailable, locals.drawn);      // only money this bid may spend
        // Requested quantity, or max free funds buy (capped at 676).
        locals.quantity = input.quantity;
        if (locals.quantity == 0)
        {
            locals.quantity = div(locals.avail, input.price);
            if (locals.quantity > QPOOL_IPO_MAX_QUANTITY) locals.quantity = QPOOL_IPO_MAX_QUANTITY;
        }
        locals.cost = smul(input.price, locals.quantity);              // price/quantity are within core limits: no wrap
        if (locals.quantity == 0 || locals.cost > locals.avail)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;    // money hasn't come back yet, or asked for too much
        }
        // Same floor as the opening bid, unless the bid already spends every whole seat the free funds buy
        // (or all 676 a book has):
        // a partly outbid small pool can always bid its money again (a rebid never opens a target row).
        if (locals.cost < QPOOL_IPO_MIN_BID && locals.quantity < QPOOL_IPO_MAX_QUANTITY
            && smul(input.price, locals.quantity + 1) <= locals.avail)
        {
            output.returnCode = QPOOL_ERR_IPO_BID_TOO_SMALL; return;
        }
        if (locals.reuse == 0 && locals.snOut.live >= QPOOL_MAX_IPO_BIDS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;                // list is full of live prices
        }
        // Balance below cost means books and physical balance disagree.
        qpi.getEntity(SELF, locals.ent);
        locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        if (locals.cost > locals.balBefore)
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }

        // ---- 3. the bid, then the books ----
        locals.ipoResult = qpi.bidInIPO((uint32)locals.h.ipoContractIndex, (sint64)input.price, (uint32)locals.quantity);
        if (locals.ipoResult < 0)
        {
            output.returnCode = QPOOL_ERR_IPO_REJECTED; return;           // nothing was taken, nothing is written
        }
        // Detects (can't prevent) net loss exceeding cost.
        qpi.getEntity(SELF, locals.ent);
        locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.overspent = 0;
        if (locals.balBefore > locals.balAfter && locals.balBefore - locals.balAfter > locals.cost)
        {
            locals.overspent = (locals.balBefore - locals.balAfter) - locals.cost;
        }
        // Pot as of now; this bid's own refunds aren't counted yet.
        if (locals.drawn > 0)
        {
            state.mut().ipoRefundEscrow = (state.get().ipoRefundEscrow > locals.drawn) ? state.get().ipoRefundEscrow - locals.drawn : 0;
        }
        // Rebuilds the price list: kept prices, plus a new one if seated.
        locals.nb.count = 0;
        locals.nb.seats = 0;
        for (locals.k = 0; locals.k < locals.n; locals.k++)
        {
            locals.added = (locals.reuse != 0 && locals.bids.prices.get(locals.k) == input.price) ? (uint64)locals.ipoResult : 0;
            if (locals.snOut.seatsNow.get(locals.k) == 0 && locals.added == 0)
            {
                locals.key.price = locals.bids.prices.get(locals.k);
                state.mut().ipoPrices.removeByKey(locals.key);
                continue;
            }
            locals.nb.prices.set(locals.nb.count, locals.bids.prices.get(locals.k));
            locals.nb.seatsAt.set(locals.nb.count, locals.snOut.seatsNow.get(locals.k) + locals.added);
            locals.nb.seats = locals.nb.seats + locals.snOut.seatsNow.get(locals.k) + locals.added;
            locals.nb.count = locals.nb.count + 1;
        }
        if (locals.reuse == 0 && locals.ipoResult > 0)
        {
            locals.key.price = input.price;
            locals.nb.prices.set(locals.nb.count, input.price);
            locals.nb.seatsAt.set(locals.nb.count, (uint64)locals.ipoResult);
            locals.nb.seats = locals.nb.seats + (uint64)locals.ipoResult;
            locals.nb.count = locals.nb.count + 1;
            state.mut().ipoPrices.set(locals.key, input.holdingId);
        }
        state.mut().ipoBids.set(input.holdingId, locals.nb);
        // atRisk + available stays == costBasis; seat count is display-only.
        locals.atRisk = (locals.h.ipoAtRisk - locals.drawn) + locals.cost;
        locals.h.ipoAtRisk = locals.atRisk;
        locals.h.ipoAvailable = locals.avail - locals.cost;
        if (locals.ipoResult > 0 && input.price > locals.h.ipoMaxPrice) locals.h.ipoMaxPrice = input.price;
        locals.apIn.holdingId = input.holdingId;
        locals.apIn.h = locals.h;
        locals.apIn.newShares = locals.h.shares;
        locals.apIn.newPending = locals.nb.seats;
        locals.apIn.markSettled = 0;
        locals.apIn.claimEscrow = 0;
        locals.apIn.retire = 0;
        CALL(ApplyHolding, locals.apIn, locals.apOut);
        locals.h = locals.apOut.h;

        output.bidQuantity = locals.quantity;
        output.bidsRegistered = (uint64)locals.ipoResult;
        output.seatsBefore = locals.snOut.seats;
        output.freed = locals.drawn;
        output.atRisk = locals.h.ipoAtRisk;
        output.available = locals.h.ipoAvailable;
        output.livePrices = locals.nb.count;
        output.returnCode = (locals.overspent != 0) ? QPOOL_ERR_BOOKS_INCONSISTENT : QPOOL_OK;
    }

    // One IPO holding's settlement, called by BEGIN_EPOCH and SettleIpo alike.
    // WHEN: once snapshot exists and epoch moved on.
    // WHAT: reads won/spent from snapshot, refunds rest; costBasis = spent.
    // NAME: winning seats needs chain name; NAME_UNPROVEN if shares lacking.
    // REFUND: split by cost units, running-total rounded.
    // A holding with shares is never retired to 0 cost.
    PRIVATE_PROCEDURE_WITH_LOCALS(SettleHolding)
    {
        // Resets output explicitly; BEGIN_EPOCH calls this in a loop.
        output.returnCode = QPOOL_OK;
        output.shares = 0;
        output.returnedToMembers = 0;
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.h = state.get().holdings.get(input.holdingId);
        // ipoSettled makes this single-shot; a second call would double-count.
        if (locals.h.ipoContractIndex == 0 || locals.h.costBasis == 0 || locals.h.ipoSettled != 0)
        {
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }

        // ---- 1. Is the auction over? (positive evidence only, read-only) ----
        locals.rowIn.index = locals.h.ipoContractIndex;
        CALL(IpoRowOf, locals.rowIn, locals.rowOut);
        if (locals.rowOut.found == 0)
        {
            // Should always have a target row (Execute wrote it).
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }
        locals.rowIdx = locals.rowOut.row;
        locals.row = state.get().ipoTargets.get(locals.rowIdx);
        if (locals.row.snapshotEpoch == 0)
        {
            output.returnCode = ((uint64)qpi.epoch() > locals.row.bidEpoch) ? QPOOL_ERR_IPO_NO_SNAPSHOT : QPOOL_ERR_WINDOW_OPEN;
            return;
        }
        if ((uint64)qpi.epoch() <= locals.row.snapshotEpoch || locals.row.reconciled == 0)
        {
            output.returnCode = QPOOL_ERR_WINDOW_OPEN; return;
        }

        // ---- 2. What the holding won and what it is owed, from the snapshot ----
        // Sums seats won, cost at clearing price, and value at own prices.
        if (!state.get().ipoBids.get(input.holdingId, locals.bids))
        {
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;      // every unsettled IPO holding has its list (Execute)
        }
        locals.ipoKey.ipoContractIndex = locals.h.ipoContractIndex;
        locals.seatsWon = 0;
        locals.spentOnSeats = 0;
        locals.valueOfSeats = 0;
        for (locals.j = 0; locals.j < locals.bids.count && locals.j < QPOOL_MAX_IPO_BIDS; locals.j++)
        {
            locals.ipoKey.price = locals.bids.prices.get(locals.j);
            if (!state.get().ipoSeats.get(locals.ipoKey, locals.seat)) continue;
            locals.seatsWon = sadd(locals.seatsWon, locals.seat.shares);
            locals.spentOnSeats = sadd(locals.spentOnSeats, locals.seat.spent);
            locals.valueOfSeats = sadd(locals.valueOfSeats, smul(locals.seat.shares, locals.ipoKey.price));
        }
        locals.seat.shares = locals.seatsWon;
        locals.seat.spent = locals.spentOnSeats;
        if (locals.spentOnSeats > locals.h.ipoAtRisk || locals.valueOfSeats > locals.h.ipoAtRisk || locals.seatsWon > QPOOL_IPO_MAX_QUANTITY)
        {
            // Can't have won/spent more than the holding put in.
            output.returnCode = QPOOL_ERR_BOOKS_INCONSISTENT; return;
        }
        locals.fromIpo = locals.h.ipoAtRisk - locals.spentOnSeats;
        locals.draw = (locals.fromIpo < state.get().ipoRefundEscrow) ? locals.fromIpo : state.get().ipoRefundEscrow;
        locals.leftover = sadd(locals.h.ipoAvailable, locals.draw);

        // ---- 3. The shares: proven by the universe, or not settled at all ----
        locals.kin.asset = locals.h.asset;
        locals.kin.ipoContractIndex = locals.h.ipoContractIndex;
        locals.kin.payerIndex = locals.h.payerIndex;
        locals.kin.dividendPayer = locals.h.dividendPayer;
        CALL(SourceKeyOf, locals.kin, locals.kout);
        if (locals.kout.valid == 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        // Missing ledger (shouldn't happen) reads as zero, never strands the refund.
        locals.led.recognized = 0;
        locals.led.assetName = 0;
        state.get().sources.get(locals.kout.key, locals.led);
        locals.myShare = 0;
        if (locals.seat.shares > 0)
        {
            // Chain-assigned name; none yet means wait.
            locals.nameIn.index = locals.kout.contractIndex;
            CALL(NameOfIndex, locals.nameIn, locals.nameOut);
            if (locals.nameOut.name == 0)
            {
                output.returnCode = QPOOL_ERR_NAME_PENDING; return;
            }
            // Name kept only if everything below succeeds (nothing written yet).
            locals.h.asset.assetName = locals.nameOut.name;
            locals.held = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            if (locals.held < 0) locals.held = 0;
            // Guards against a ledger ever mixing two different asset names.
            if (locals.led.assetName != 0 && locals.led.assetName != locals.h.asset.assetName)
            {
                output.returnCode = QPOOL_ERR_NAME_UNPROVEN; return;
            }
            // Settle at most the shares the universe shows beyond what other holdings already count. A
            // snapshot BEGIN_EPOCH couldn't check may over-count; refusing forever would keep every
            // dividend of this contract in escrow. Seats that never arrived were refunded into the pot,
            // so they are paid back from it at their snapshot cost.
            locals.myShare = locals.seat.shares;
            if ((uint64)locals.held < sadd(locals.led.recognized, locals.seat.shares))
            {
                locals.myShare = ((uint64)locals.held > locals.led.recognized) ? (uint64)locals.held - locals.led.recognized : 0;
                locals.spentOnSeats = div((uint128)locals.spentOnSeats * (uint128)locals.myShare, (uint128)locals.seat.shares).low;
                locals.fromIpo = locals.h.ipoAtRisk - locals.spentOnSeats;
                locals.draw = (locals.fromIpo < state.get().ipoRefundEscrow) ? locals.fromIpo : state.get().ipoRefundEscrow;
                locals.leftover = sadd(locals.h.ipoAvailable, locals.draw);
                locals.seat.shares = locals.myShare;
                locals.seat.spent = locals.spentOnSeats;
            }
        }
        // Holdings with shares keep at least one cost unit.
        if (locals.myShare > 0 && locals.leftover >= locals.h.costBasis) locals.leftover = locals.h.costBasis - 1;

        // ---- 4. Everything is decided; from here on nothing refuses. Hand the money back. ----
        locals.returned = 0;
        if (locals.leftover > 0)
        {
            // Refunds pro-rata; shrinks cost so it keeps matching real spend.
            locals.pool = state.get().pools.get(locals.h.poolId);
            locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
            locals.prefix = 0;
            locals.prevCum = 0;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ok.member = state.get().members.get(locals.base + locals.i);
                locals.ok.holdingId = input.holdingId;
                if (!state.get().ownership.get(locals.ok, locals.own)) continue;
                if (locals.own.cost == 0) continue;
                // Each member refunded once, at his own roster slot (EnsureMember
                // guarantees unique ids). A roster slot missing its record (also
                // impossible via EnsureMember) gets a fresh one at that position.
                locals.ck.member = locals.ok.member;
                locals.ck.poolId = locals.h.poolId;
                locals.c.uncommitted = 0; locals.c.committed = 0; locals.c.lockedForVotes = 0;
                locals.c.lockStartTick = 0; locals.c.lockExpiryTick = 0; locals.c.lastDepositTick = 0; locals.c.freshQu = 0;
                locals.c.memberIdx = locals.i;
                if (state.get().contributions.get(locals.ck, locals.c) && locals.c.memberIdx != locals.i) continue;
                // Running-total rounding: refund(i) = floor(P(i)*leftover/costBasis) -
                // floor(P(i-1)*leftover/costBasis), P(i) = cumulative cost units through i.
                // Sums to leftover when seats sum to costBasis (nothing stranded);
                // each refund within one unit of pro-rata, never above cost.
                locals.prefix = locals.prefix + locals.own.cost;
                locals.cum = div((uint128)locals.prefix * (uint128)locals.leftover, (uint128)locals.h.costBasis).low;
                locals.refundEach = (locals.cum > locals.prevCum) ? locals.cum - locals.prevCum : 0;
                locals.prevCum = locals.cum;
                if (locals.refundEach > locals.own.cost) locals.refundEach = locals.own.cost;
                // Never hands back more than is left; refunds of unique members
                // sum to at most `leftover`, regardless what the cost units say.
                if (locals.refundEach > locals.leftover - locals.returned) locals.refundEach = locals.leftover - locals.returned;
                if (locals.refundEach == 0) continue;

                // Crystallise accrued payout before cost shrinks, or shrink re-prices it.
                locals.pending = (uint128)locals.own.cost
                    * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
                locals.own.claimable = sadd(locals.own.claimable, locals.pending.high);
                locals.own.payoutDebtX64 = locals.h.payoutPerCostX64;
                locals.own.cost = locals.own.cost - locals.refundEach;
                if (locals.own.cost == 0 && locals.own.claimable == 0)
                {
                    // Nothing left and nothing owed: the row (and offer) goes.
                    state.mut().ownership.removeByKey(locals.ok);
                    locals.dropped = locals.dropped + 1;
                    locals.fk.seller = locals.ok.member;
                    locals.fk.holdingId = input.holdingId;
                    if (state.get().offers.contains(locals.fk))
                    {
                        state.mut().offers.removeByKey(locals.fk);
                        locals.offersDropped = locals.offersDropped + 1;
                    }
                }
                else
                {
                    state.mut().ownership.set(locals.ok, locals.own);
                }

                locals.c.uncommitted = sadd(locals.c.uncommitted, locals.refundEach);
                // Handed-back capital is new money for open votes; the member's other money keeps its vote.
                if ((uint64)qpi.tick() - (uint64)locals.c.lastDepositTick > QPOOL_VOTE_WINDOW) locals.c.freshQu = 0;
                locals.c.freshQu = sadd(locals.c.freshQu, locals.refundEach);
                locals.c.lastDepositTick = qpi.tick();
                locals.c.committed = (locals.c.committed > locals.refundEach)
                    ? locals.c.committed - locals.refundEach : 0;
                state.mut().contributions.set(locals.ck, locals.c);
                locals.returned = sadd(locals.returned, locals.refundEach);
            }
            locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, locals.returned);
            locals.pool.committedTotal = (locals.pool.committedTotal > locals.returned)
                ? locals.pool.committedTotal - locals.returned : 0;
            state.mut().pools.set(locals.h.poolId, locals.pool);

            locals.h.costBasis = (locals.h.costBasis > locals.returned)
                ? locals.h.costBasis - locals.returned : 0;
        }
        // Pot's share of the refund: normally all of `draw`.
        locals.potUse = (locals.returned > locals.h.ipoAvailable) ? locals.returned - locals.h.ipoAvailable : 0;
        if (locals.potUse > locals.draw) locals.potUse = locals.draw;
        if (locals.potUse > 0) state.mut().ipoRefundEscrow = state.get().ipoRefundEscrow - locals.potUse;
        locals.h.ipoAvailable = (locals.leftover > locals.returned) ? locals.leftover - locals.returned : 0;
        locals.h.ipoAtRisk = 0;
        locals.h.pendingShares = 0;

        // Fully refunded, never paid: clears all seats/offers for slot reuse.
        if (locals.h.costBasis == 0 && locals.h.totalPayouts == 0)
        {
            locals.pool = state.get().pools.get(locals.h.poolId);
            locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ok.member = state.get().members.get(locals.base + locals.i);
                locals.ok.holdingId = input.holdingId;
                if (state.get().ownership.contains(locals.ok))
                {
                    state.mut().ownership.removeByKey(locals.ok);
                    locals.dropped = locals.dropped + 1;
                }
                locals.fk.seller = locals.ok.member;
                locals.fk.holdingId = input.holdingId;
                if (state.get().offers.contains(locals.fk))
                {
                    state.mut().offers.removeByKey(locals.fk);
                    locals.offersDropped = locals.offersDropped + 1;
                }
            }
            // Slot free again; pool gets its place back.
            locals.freed = 1;
        }

        // Gives back the quota this holding used (fresh read).
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.pool.ownershipRows = (locals.pool.ownershipRows > locals.dropped) ? locals.pool.ownershipRows - locals.dropped : 0;
        locals.pool.offerCount = (locals.pool.offerCount > locals.offersDropped) ? locals.pool.offerCount - locals.offersDropped : 0;
        locals.pool.ipoHoldings = (locals.pool.ipoHoldings > 0) ? locals.pool.ipoHoldings - 1 : 0;
        if (locals.freed != 0)
        {
            locals.pool.holdingCount = (locals.pool.holdingCount > 0) ? locals.pool.holdingCount - 1 : 0;
            if (input.holdingId < state.get().holdingFreeHint) state.mut().holdingFreeHint = input.holdingId;
        }
        state.mut().pools.set(locals.h.poolId, locals.pool);
        locals.h.rows = (locals.h.rows > locals.dropped) ? (uint32)(locals.h.rows - locals.dropped) : 0;
        // Freed slot carries no incarnation; no mandate can target it.
        if (locals.freed != 0) locals.h.incarnation = 0;

        // Settled: bid prices free up, snapshot rows spent, target row decremented.
        for (locals.j = 0; locals.j < locals.bids.count && locals.j < QPOOL_MAX_IPO_BIDS; locals.j++)
        {
            locals.ipoKey.price = locals.bids.prices.get(locals.j);
            state.mut().ipoPrices.removeByKey(locals.ipoKey);
            state.mut().ipoSeats.removeByKey(locals.ipoKey);
        }
        state.mut().ipoBids.removeByKey(input.holdingId);
        locals.row.unsettled = (locals.row.unsettled > 0) ? locals.row.unsettled - 1 : 0;
        if (locals.row.unsettled == 0)
        {
            locals.row.ipoContractIndex = 0;
            locals.row.bidEpoch = 0;
            locals.row.snapshotEpoch = 0;
            locals.row.finalPrice = 0;
            locals.row.liveSeats = 0;
            locals.row.liveValue = 0;
            locals.row.reconciled = 0;
            locals.row.reservedRefunded = 0;
            locals.row.reservedScanSeats = 0;
            locals.row.reservedScanValue = 0;
            locals.row.reservedScanTick = 0;
            locals.row.reserved0 = 0;
            locals.row.reserved1 = 0;
        }
        state.mut().ipoTargets.set(locals.rowIdx, locals.row);

        // ApplyHolding records shares, marks settled, retires if it won nothing.
        locals.apIn.holdingId = input.holdingId;
        locals.apIn.h = locals.h;
        locals.apIn.newShares = locals.myShare;
        locals.apIn.newPending = 0;
        locals.apIn.claimEscrow = 0;
        locals.apIn.markSettled = 1;
        locals.apIn.retire = (locals.myShare == 0) ? 1 : 0;
        CALL(ApplyHolding, locals.apIn, locals.apOut);
        locals.h = locals.apOut.h;

        output.shares = locals.h.shares;
        output.returnedToMembers = locals.returned;
        output.returnCode = QPOOL_OK;
    }

    // Manual settlement backup for BEGIN_EPOCH's automatic pass; same logic (SettleHolding), free.
    PUBLIC_PROCEDURE_WITH_LOCALS(SettleIpo)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        locals.sIn.holdingId = input.holdingId;
        CALL(SettleHolding, locals.sIn, locals.sOut);
        output.returnCode = locals.sOut.returnCode;
        output.shares = locals.sOut.shares;
        output.returnedToMembers = locals.sOut.returnedToMembers;
    }

    // ======================== Syndication ========================

    // Deposits owned asset; depositor gets 100% seats, sellable via OfferPosition.
    // Creator only; no join fee, no QU committed (kept out of committedTotal).
    // Shares must already be under QPOOL's management (QX TransferShareManagementRights first);
    // if refused after that, reclaim with ReleaseManagedShares.
    // Contract shares (NULL_ID issuer) need contractIndex = the paying contract.
    PUBLIC_PROCEDURE_WITH_LOCALS(DepositHoldingAsset)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.poolId >= QPOOL_MAX_POOLS || input.amount == 0 || input.seatUnits == 0
            || input.asset.assetName == 0
            || (input.asset.issuer != NULL_ID && input.contractIndex != 0))
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // Creator only, checked before anything else.
        if (qpi.invocator() != locals.pool.creator)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        // Pool's own quotas: deposits, holding slots, seat rows.
        if (locals.pool.depositCount >= QPOOL_MAX_DEPOSITS_PER_POOL
            || locals.pool.holdingCount >= QPOOL_MAX_HOLDINGS_PER_POOL
            || locals.pool.ownershipRows >= QPOOL_MAX_OWNERSHIP_PER_POOL
            || state.get().ownership.population() >= QPOOL_MAX_OWNERSHIP)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Creator needs a roster slot too if not already a member.
        locals.jcIn.poolId = input.poolId;
        locals.jcIn.member = qpi.invocator();
        CALL(JoinCheck, locals.jcIn, locals.jcOut);
        if (locals.jcOut.full != 0)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        for (locals.newHoldingId = state.get().holdingFreeHint; locals.newHoldingId < QPOOL_MAX_HOLDINGS; locals.newHoldingId++)
        {
            if (state.get().holdings.get(locals.newHoldingId).costBasis == 0
                && state.get().holdings.get(locals.newHoldingId).active == 0) break;
        }
        if (locals.newHoldingId >= QPOOL_MAX_HOLDINGS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Resolved once, reused below (CheckSource, the secondary index, and
        // the new holding itself) -- NULL_ID means no override is registered
        // for this token, same as before this was registry-backed.
        locals.resolvedPayer = NULL_ID;
        if (input.asset.issuer != NULL_ID)
        {
            locals.rdpIn.issuer = input.asset.issuer;
            locals.rdpIn.assetName = input.asset.assetName;
            CALL(ResolveDividendPayer, locals.rdpIn, locals.rdpOut);
            locals.resolvedPayer = locals.rdpOut.payer;
        }
        // Ledger must have room and agree on the asset first.
        locals.srcIn.asset = input.asset;
        locals.srcIn.ipoContractIndex = 0;
        locals.srcIn.payerIndex = input.contractIndex;
        locals.srcIn.dividendPayer = locals.resolvedPayer;
        locals.srcIn.qxBid = 0;
        CALL(CheckSource, locals.srcIn, locals.srcOut);
        if (locals.srcOut.returnCode != QPOOL_OK)
        {
            output.returnCode = locals.srcOut.returnCode; return;
        }
        // CheckSource also checked the payer's token list has room: once the shares belong to QPOOL,
        // ReleaseManagedShares can't give them back.
        locals.effectivePayer = (locals.resolvedPayer != NULL_ID) ? locals.resolvedPayer : input.asset.issuer;
        // The depositor must genuinely hold the shares under SC management.
        locals.managed = qpi.numberOfShares(input.asset,
            AssetOwnershipSelect::byOwner(qpi.invocator()),
            AssetPossessionSelect::byPossessor(qpi.invocator()));
        if (locals.managed < (sint64)input.amount)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        locals.xfer = qpi.transferShareOwnershipAndPossession(
            input.asset.assetName, input.asset.issuer,
            qpi.invocator(), qpi.invocator(), (sint64)input.amount, SELF);
        if (locals.xfer < 0)
        {
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }

        // Enrolls the holding in its ledger first: CheckSource vetted it, but if the ledger refuses
        // anyway the shares go straight back (QPOOL manages them now) and nothing else is written.
        locals.h.poolId = input.poolId;
        locals.h.asset = input.asset;
        locals.h.shares = input.amount;
        locals.h.costBasis = input.seatUnits;
        locals.h.payoutPerCostX64 = uint128(0, 0);
        locals.h.totalPayouts = 0;
        locals.h.deposited = 1;
        locals.h.ipoContractIndex = 0;
        locals.h.payerIndex = input.contractIndex;
        locals.h.dividendPayer = locals.resolvedPayer;
        locals.h.ipoMaxPrice = 0;
        locals.h.ipoAtRisk = 0;
        locals.h.ipoAvailable = 0;
        locals.h.pendingShares = 0;
        locals.h.active = 1;
        locals.h.ipoSettled = 0;
        locals.h.srcSnapX64 = uint128(0, 0);
        locals.h.rows = 1;
        locals.serial = state.get().holdingSerial + 1;           // new incarnation for this slot
        locals.h.incarnation = (uint32)locals.serial;
        locals.regIn.h = locals.h;
        CALL(RegisterHolding, locals.regIn, locals.regOut);
        locals.h = locals.regOut.h;
        if (locals.regOut.returnCode != QPOOL_OK)
        {
            qpi.transferShareOwnershipAndPossession(input.asset.assetName, input.asset.issuer,
                SELF, SELF, (sint64)input.amount, qpi.invocator());
            output.returnCode = locals.regOut.returnCode; return;
        }

        // TOKEN deposits only: register this payer/assetName pair in the secondary
        // index POST_INCOMING_TRANSFER needs. Done after the transfer so a refused
        // deposit never leaves an entry with no holding behind it; room was checked
        // before the transfer, so this can't refuse.
        if (input.asset.issuer != NULL_ID)
        {
            locals.addIn.payer = locals.effectivePayer;
            locals.addIn.assetName = input.asset.assetName;
            CALL(AddPayerAssetName, locals.addIn, locals.addOut);
        }

        // Nothing can fail from here; joins roster, then records holding.
        if (locals.jcOut.isNew != 0)
        {
            locals.emIn.poolId = input.poolId;
            locals.emIn.member = qpi.invocator();
            locals.emIn.fee = 0;
            CALL(EnsureMember, locals.emIn, locals.emOut);
            locals.pool = locals.emOut.pool;
        }

        state.mut().holdings.set(locals.newHoldingId, locals.h);
        state.mut().holdingSerial = locals.serial;
        if (locals.newHoldingId >= state.get().holdingCount)
        {
            state.mut().holdingCount = locals.newHoldingId + 1;
        }
        state.mut().holdingFreeHint = locals.newHoldingId + 1;

        // Depositor starts owning every seat.
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = locals.newHoldingId;
        locals.own.cost = input.seatUnits;
        locals.own.voteLockUntilTick = 0;
        locals.own.payoutDebtX64 = uint128(0, 0);
        locals.own.claimable = 0;
        if (state.mut().ownership.set(locals.ok, locals.own) == NULL_INDEX)
        {
            // Can't happen: room was checked above, nothing added since.
            // If it somehow did, whatever was attached goes back once.
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }

        locals.pool.holdingCount = locals.pool.holdingCount + 1;
        locals.pool.depositCount = locals.pool.depositCount + 1;
        locals.pool.ownershipRows = locals.pool.ownershipRows + 1;
        state.mut().pools.set(input.poolId, locals.pool);

        // Interactions last: QU goes back; deposit costs venue's transfer fee.
        output.holdingId = locals.newHoldingId;
        output.returnCode = QPOOL_OK;
    }

    // Takes back shares you own that this contract manages.
    // Attach destination's fee (QX: its transfer fee); rest comes back.
    // Nothing in contract state is touched -- shares are CALLER's own,
    // so no pool holding can move; owning none refuses by read.
    PUBLIC_PROCEDURE_WITH_LOCALS(ReleaseManagedShares)
    {
        if (input.amount == 0 || input.amount > (uint64)MAX_AMOUNT || input.asset.assetName == 0
            || input.destinationIndex == 0 || input.destinationIndex == (uint64)SELF_INDEX
            || input.destinationIndex > QPOOL_MAX_CONTRACT_INDEX)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // Caller's own shares managed by this contract specifically.
        locals.managed = qpi.numberOfShares(input.asset,
            AssetOwnershipSelect{ qpi.invocator(), (uint16)SELF_INDEX, false, false },
            AssetPossessionSelect{ qpi.invocator(), (uint16)SELF_INDEX, false, false });
        if (locals.managed < (sint64)input.amount)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        locals.rel = qpi.releaseShares(input.asset, qpi.invocator(), qpi.invocator(), (sint64)input.amount,
            (uint16)input.destinationIndex, (uint16)input.destinationIndex, qpi.invocationReward());
        if (locals.rel < 0)
        {
            // Reports the unmet fee; a refusal isn't itself a fee.
            if (locals.rel >= -(sint64)MAX_AMOUNT) output.requiredFee = (uint64)(-locals.rel);
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }
        // Destination took `rel` from the attachment; refunds the rest.
        if (qpi.invocationReward() > locals.rel) qpi.transfer(qpi.invocator(), qpi.invocationReward() - locals.rel);
        output.released = input.amount;
        output.feePaid = (uint64)locals.rel;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Position market (buy-outs) ========================

    // Offers part/all of a position for sale; not vote-gated (exit can't be trapped).
    // Only a worth-something seat (not retired, not an unsettled IPO) can be offered.
    PUBLIC_PROCEDURE_WITH_LOCALS(OfferPosition)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.costUnits == 0 || input.askPrice == 0)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (locals.h.active == 0) { output.returnCode = QPOOL_ERR_WRONG_STATUS; return; }
        if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0) { output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return; }
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own) || locals.own.cost < input.costUnits)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        // The whole seat, or a part of at least QPOOL_MIN_OFFER_UNITS that leaves at least as much.
        if (input.costUnits != locals.own.cost
            && (input.costUnits < QPOOL_MIN_OFFER_UNITS || locals.own.cost - input.costUnits < QPOOL_MIN_OFFER_UNITS))
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // Seat stays with its owner until its vote can't be cast again.
        if ((uint64)qpi.tick() <= locals.own.voteLockUntilTick)
        {
            output.returnCode = QPOOL_ERR_SEAT_LOCKED; return;
        }
        locals.fk.seller = qpi.invocator();
        locals.fk.holdingId = input.holdingId;
        // New offers count against the pool's quota; edits don't.
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.isNew = 1;
        if (state.get().offers.get(locals.fk, locals.f))
        {
            locals.isNew = 0;
            if (locals.f.costUnits == input.costUnits && locals.f.askPrice == input.askPrice)
            {
                output.returnCode = QPOOL_OK; return;            // the offer is already exactly this: nothing to write
            }
        }
        if (locals.isNew != 0
            && (locals.pool.offerCount >= QPOOL_MAX_OFFERS_PER_POOL || state.get().offers.population() >= QPOOL_MAX_OFFERS))
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.f.costUnits = input.costUnits;
        locals.f.askPrice = input.askPrice;
        locals.f.poolId = locals.h.poolId;
        if (state.mut().offers.set(locals.fk, locals.f) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        if (locals.isNew != 0)
        {
            locals.pool.offerCount = locals.pool.offerCount + 1;
            state.mut().pools.set(locals.h.poolId, locals.pool);
        }
        output.returnCode = QPOOL_OK;
    }

    // Any current holder of this holding may rescale it -- it's value-neutral
    // (nobody's real proportional stake moves), so it doesn't need creator
    // permission the way DepositHoldingAsset etc. do. Refuses while any seat
    // offer rests on this holding (its costUnits would go stale at the old
    // scale the instant this runs) -- cancel first, rescale, then re-list.
    // Also refuses while:
    //   - a SELL proposal on this holding is within its lifetime (vote + execute window): its
    //     eligibleWeight and cast votes are at the old scale, so rescaling mid-vote would let a small
    //     holder outvote or lock out the rest;
    //   - a QX bid rests or an IPO is unsettled: those refunds take QU off costBasis, which only
    //     works while cost units are QU.
    PUBLIC_PROCEDURE_WITH_LOCALS(RescaleHolding)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.factor < 2 || input.factor > 1000000)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (locals.h.active == 0) { output.returnCode = QPOOL_ERR_WRONG_STATUS; return; }
        // Overflow guard: costBasis * factor must still fit a uint64.
        if (locals.h.costBasis > div<uint64>(0xFFFFFFFFFFFFFFFFULL, input.factor))
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // Caller must actually hold this holding -- a real holder, not anyone.
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own) || locals.own.cost == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }

        if (locals.h.qxBidPrice != 0 || locals.h.pendingShares != 0
            || (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0))
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        // A SELL proposal on it may still be voted or executed until its lifetime ends.
        if (locals.h.lastSellOpenTick != 0 && (uint64)qpi.tick() - locals.h.lastSellOpenTick <= QPOOL_PROPOSAL_LIFETIME)
        {
            output.returnCode = QPOOL_ERR_PROPOSAL_OPEN; return;
        }

        // Refuse if ANY seat offer rests on this holding, from anyone. Every seller and every row
        // owner is on the pool's roster (EnsureMember; the roster only grows), so it bounds both walks.
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        locals.fk.holdingId = input.holdingId;
        for (locals.i = 0; locals.i < locals.pool.contributorCount && locals.i < QPOOL_MAX_CONTRIBUTORS_PER_POOL; locals.i++)
        {
            locals.fk.seller = state.get().members.get(locals.base + locals.i);
            if (state.get().offers.contains(locals.fk))
            {
                output.returnCode = QPOOL_ERR_OFFERS_PENDING; return;
            }
        }

        // Cost goes up and the payout rate and every member's debt go down by the same factor, so each
        // pending claim cost * (payoutPerCostX64 - payoutDebtX64) stays the same. The rate rounds down
        // and debts round up (never above the new rate): rounding can only shrink a claim, never let
        // members claim more than was credited.
        locals.added = locals.h.costBasis * (input.factor - 1);
        locals.h.costBasis = locals.h.costBasis * input.factor;
        locals.h.payoutPerCostX64 = div(locals.h.payoutPerCostX64, (uint128)input.factor);
        locals.ok.holdingId = input.holdingId;
        for (locals.i = 0; locals.i < locals.pool.contributorCount && locals.i < QPOOL_MAX_CONTRIBUTORS_PER_POOL; locals.i++)
        {
            locals.ok.member = state.get().members.get(locals.base + locals.i);
            if (state.get().ownership.get(locals.ok, locals.own))
            {
                locals.own.cost = locals.own.cost * input.factor;
                locals.own.payoutDebtX64 = div(locals.own.payoutDebtX64 + (uint128)(input.factor - 1), (uint128)input.factor);
                if (locals.own.payoutDebtX64 > locals.h.payoutPerCostX64) locals.own.payoutDebtX64 = locals.h.payoutPerCostX64;
                state.mut().ownership.set(locals.ok, locals.own);
            }
        }
        state.mut().holdings.set(input.holdingId, locals.h);
        // committedTotal sums the costBasis of the pool's bought holdings; keep it in step.
        if (locals.h.deposited == 0)
        {
            locals.pool.committedTotal = sadd(locals.pool.committedTotal, locals.added);
            state.mut().pools.set(locals.h.poolId, locals.pool);
        }

        output.newCostBasis = locals.h.costBasis;
        output.returnCode = QPOOL_OK;
    }

    PUBLIC_PROCEDURE_WITH_LOCALS(CancelOffer)
    {
        // Action fee, burned into the execution-fee reserve even if the call is refused (anti-spam).
        if (qpi.invocationReward() < QPOOL_ACTION_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (qpi.invocationReward() > QPOOL_ACTION_FEE) qpi.transfer(qpi.invocator(), qpi.invocationReward() - QPOOL_ACTION_FEE);
        qpi.burn(QPOOL_ACTION_FEE);
        locals.fk.seller = qpi.invocator();
        locals.fk.holdingId = input.holdingId;
        if (!state.get().offers.get(locals.fk, locals.f)) { output.returnCode = QPOOL_ERR_NO_OFFER; return; }
        state.mut().offers.removeByKey(locals.fk);
        // Frees the quota; pool comes from the offer, not the holding.
        locals.pool = state.get().pools.get(locals.f.poolId);
        locals.pool.offerCount = (locals.pool.offerCount > 0) ? locals.pool.offerCount - 1 : 0;
        state.mut().pools.set(locals.f.poolId, locals.pool);
        output.returnCode = QPOOL_OK;
    }

    // Fills an offer: QU to seller, cost units to buyer; the asset itself never moves.
    // Buyer names both costUnits and price; mismatch on either is OFFER_CHANGED.
    // expectedShares must match live shares too (a sale can't gut backing mid-purchase).
    // All refusals come before the first write, cheapest checks first.
    PUBLIC_PROCEDURE_WITH_LOCALS(BuyPosition)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.seller == NULL_ID
            || input.seller == qpi.invocator() || input.expectedCostUnits == 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.fk.seller = input.seller;
        locals.fk.holdingId = input.holdingId;
        if (!state.get().offers.get(locals.fk, locals.f))
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NO_OFFER; return;
        }
        if (locals.f.costUnits != input.expectedCostUnits)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_OFFER_CHANGED; return;
        }
        if ((uint64)qpi.invocationReward() < locals.f.askPrice)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_PRICE_TOO_HIGH; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // Mirrors OfferPosition's eligibility: retired or unsettled-IPO seats can't fill.
        if (locals.h.active == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }
        // expectedShares must equal shares NOW, so a sale can't gut backing mid-purchase.
        if (locals.h.shares != input.expectedShares)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_OFFER_CHANGED; return;
        }
        // Same guard for resting QX shares: wait until the sell resolves.
        if (locals.h.askShares != 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }
        // Refusals needing only offer/holding/pool/attachment come BEFORE SyncHolding,
        // which writes state whenever the source accrued something new --
        // a refused call must not trigger that write.
        // Escrowed dividends belong to CURRENT owners; a seat change before
        // release would hand them to the buyer (checked via a plain HoldingEscrow read).
        locals.escIn.asset = locals.h.asset;
        locals.escIn.ipoContractIndex = locals.h.ipoContractIndex;
        locals.escIn.payerIndex = locals.h.payerIndex;
        locals.escIn.dividendPayer = locals.h.dividendPayer;
        locals.escIn.forSale = 0;
        locals.escIn.holdingId = input.holdingId;
        CALL(HoldingEscrow, locals.escIn, locals.escOut);
        if (locals.escOut.escrow != 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_SETTLEMENT_PENDING; return;
        }
        // Without this check, buying a seat would be a back door into a
        // permissioned pool: ownership and voting weight with no admission.
        // Members (and the creator) are always admitted regardless of the
        // allow-list, so this only concerns a brand-new buyer (JoinCheck's isNew).
        // Going private never blocks a seat trade between existing members.
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.jcIn.poolId = locals.h.poolId;
        locals.jcIn.member = qpi.invocator();
        CALL(JoinCheck, locals.jcIn, locals.jcOut);
        if (locals.pool.permissioned != 0 && locals.jcOut.isNew != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.admitKey.member = qpi.invocator();
            locals.admitKey.poolId = locals.h.poolId;
            if (!state.get().admitted.contains(locals.admitKey))
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }
        // Every seat owner needs a roster Contribution record: SettleIpo and
        // Execute walk the roster, so an invisible owner would keep full cost
        // while costBasis shrinks, breaking sum(cost) <= costBasis.
        // A new buyer joins below, so refuse first if there's no room,
        // and charge the join fee -- QU beyond the ask price must cover it.
        if (locals.jcOut.full != 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.joinFee = (locals.jcOut.isNew != 0) ? QPOOL_JOIN_FEE : 0;
        if ((uint64)qpi.invocationReward() < locals.f.askPrice + locals.joinFee)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        // Checked before SyncHolding writes, so a refusal costs nothing.
        locals.buyerKey.member = qpi.invocator();
        locals.buyerKey.holdingId = input.holdingId;
        locals.buyerExisted = state.get().ownership.contains(locals.buyerKey) ? 1 : 0;
        if (locals.buyerExisted == 0
            && (locals.pool.ownershipRows >= QPOOL_MAX_OWNERSHIP_PER_POOL || state.get().ownership.population() >= QPOOL_MAX_OWNERSHIP))
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Stale offers drop; a voted-and-locked seat can't change hands yet.
        locals.sellerKey.member = input.seller;
        locals.sellerKey.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.sellerKey, locals.sellerOwn)
            || locals.sellerOwn.cost < locals.f.costUnits)
        {
            // Seller no longer holds it: drops the offer, frees the quota.
            state.mut().offers.removeByKey(locals.fk);
            locals.pool.offerCount = (locals.pool.offerCount > 0) ? locals.pool.offerCount - 1 : 0;
            state.mut().pools.set(locals.h.poolId, locals.pool);
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NO_OFFER; return;
        }
        if ((uint64)qpi.tick() <= locals.sellerOwn.voteLockUntilTick)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_SEAT_LOCKED; return;
        }
        // Syncs first so both sides crystallise against everything earned so far.
        locals.syIn.holdingId = input.holdingId;
        locals.syIn.h = locals.h;
        CALL(SyncHolding, locals.syIn, locals.syOut);
        locals.h = locals.syOut.h;

        locals.buyerOwn.cost = 0;
        locals.buyerOwn.payoutDebtX64 = locals.h.payoutPerCostX64;
        locals.buyerOwn.claimable = 0;
        locals.buyerOwn.voteLockUntilTick = 0;
        locals.buyerExisted = state.get().ownership.get(locals.buyerKey, locals.buyerOwn) ? 1 : 0;      // his row, if any (SyncHolding writes no seat row)

        // Crystallise both sides before moving cost units.
        locals.pending = (uint128)locals.sellerOwn.cost
            * (locals.h.payoutPerCostX64 - locals.sellerOwn.payoutDebtX64);
        locals.sellerOwn.claimable = sadd(locals.sellerOwn.claimable, locals.pending.high);
        locals.sellerOwn.payoutDebtX64 = locals.h.payoutPerCostX64;

        if (locals.buyerExisted != 0)
        {
            locals.pending = (uint128)locals.buyerOwn.cost
                * (locals.h.payoutPerCostX64 - locals.buyerOwn.payoutDebtX64);
            locals.buyerOwn.claimable = sadd(locals.buyerOwn.claimable, locals.pending.high);
        }
        locals.buyerOwn.payoutDebtX64 = locals.h.payoutPerCostX64;

        locals.sellerOwn.cost = locals.sellerOwn.cost - locals.f.costUnits;
        locals.buyerOwn.cost = sadd(locals.buyerOwn.cost, locals.f.costUnits);

        // Effects, then the payment to the seller.
        if (state.mut().ownership.set(locals.buyerKey, locals.buyerOwn) == NULL_INDEX)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Nothing left and nothing owed: seller's row goes too.
        if (locals.sellerOwn.cost == 0 && locals.sellerOwn.claimable == 0)
        {
            state.mut().ownership.removeByKey(locals.sellerKey);
            locals.sellerDropped = 1;
        }
        else
        {
            state.mut().ownership.set(locals.sellerKey, locals.sellerOwn);
        }
        state.mut().offers.removeByKey(locals.fk);

        // New buyer joins the pool (roster + Contribution) and pays the fee.
        if (locals.jcOut.isNew != 0)
        {
            locals.emIn.poolId = locals.h.poolId;
            locals.emIn.member = qpi.invocator();
            locals.emIn.fee = locals.joinFee;
            CALL(EnsureMember, locals.emIn, locals.emOut);
        }
        // Offer gone, buyer's row added, seller's row dropped if emptied.
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.pool.offerCount = (locals.pool.offerCount > 0) ? locals.pool.offerCount - 1 : 0;
        locals.pool.ownershipRows = locals.pool.ownershipRows + (1 - locals.buyerExisted);
        locals.pool.ownershipRows = (locals.pool.ownershipRows > locals.sellerDropped) ? locals.pool.ownershipRows - locals.sellerDropped : 0;
        state.mut().pools.set(locals.h.poolId, locals.pool);
        if (locals.buyerExisted == 0 || locals.sellerDropped != 0)
        {
            locals.h.rows = (uint32)(locals.h.rows + (1 - locals.buyerExisted));
            locals.h.rows = (locals.h.rows > locals.sellerDropped) ? (uint32)(locals.h.rows - locals.sellerDropped) : 0;
            state.mut().holdings.set(input.holdingId, locals.h);
        }

        if ((uint64)qpi.invocationReward() > locals.f.askPrice + locals.joinFee)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - (sint64)(locals.f.askPrice + locals.joinFee));
        }
        // Management fee off the ask price, same bucket as a dividend.
        locals.fee = div((uint128)locals.f.askPrice * (uint128)QPOOL_MANAGEMENT_PERMILLE,
            (uint128)1000ULL).low;
        if (locals.fee > 0)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.fee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.fee);
            state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
        }
        qpi.transfer(input.seller, (sint64)(locals.f.askPrice - locals.fee));

        output.costUnitsBought = locals.f.costUnits;
        output.returnCode = QPOOL_OK;
    }

    REGISTER_USER_FUNCTIONS_AND_PROCEDURES()
    {
        REGISTER_USER_FUNCTION(GetPool, 1);
        REGISTER_USER_FUNCTION(GetMember, 2);
        REGISTER_USER_FUNCTION(GetHolding, 3);
        REGISTER_USER_FUNCTION(GetPosition, 4);
        REGISTER_USER_FUNCTION(GetProposal, 5);
        REGISTER_USER_FUNCTION(GetStats, 6);
        REGISTER_USER_FUNCTION(GetSource, 7);
        REGISTER_USER_FUNCTION(GetIpoTarget, 8);
        REGISTER_USER_FUNCTION(GetIpoBids, 9);
        REGISTER_USER_FUNCTION(GetNameRegistry, 10);
        REGISTER_USER_FUNCTION(GetPoolOffers, 11);
        REGISTER_USER_FUNCTION(GetIpoLiveStanding, 12);

        REGISTER_USER_PROCEDURE(CreatePool, 1);
        REGISTER_USER_PROCEDURE(Contribute, 2);
        REGISTER_USER_PROCEDURE(WithdrawUncommitted, 3);
        REGISTER_USER_PROCEDURE(Propose, 4);
        REGISTER_USER_PROCEDURE(Vote, 5);
        REGISTER_USER_PROCEDURE(Tally, 6);
        REGISTER_USER_PROCEDURE(Execute, 7);
        REGISTER_USER_PROCEDURE(ReconcileHolding, 8);
        REGISTER_USER_PROCEDURE(ClaimPayout, 9);
        REGISTER_USER_PROCEDURE(OfferPosition, 10);
        REGISTER_USER_PROCEDURE(CancelOffer, 11);
        REGISTER_USER_PROCEDURE(BuyPosition, 12);
        REGISTER_USER_PROCEDURE(RebidIpo, 13);
        REGISTER_USER_PROCEDURE(SettleIpo, 14);
        REGISTER_USER_PROCEDURE(DepositHoldingAsset, 15);
        REGISTER_USER_PROCEDURE(SetAdmission, 16);
        REGISTER_USER_PROCEDURE(SetPermissioned, 17);
        REGISTER_USER_PROCEDURE(ReleaseManagedShares, 18);
        REGISTER_USER_PROCEDURE(CloseEmptyPool, 19);
        REGISTER_USER_PROCEDURE(ClaimPayoutFor, 20);
        REGISTER_USER_PROCEDURE(CancelQxBid, 21);
        REGISTER_USER_PROCEDURE(SetPoolAdmins, 22);
        REGISTER_USER_PROCEDURE(CancelQxAsk, 23);
        REGISTER_USER_PROCEDURE(RegisterDividendPayer, 24);
        REGISTER_USER_PROCEDURE(JoinPool, 25);
        REGISTER_USER_PROCEDURE(RescaleHolding, 26);
        REGISTER_USER_PROCEDURE(PayDividend, 27);

        // Core's shareholder voting (REGISTER_SHAREHOLDER_PROPOSAL_VOTING), with CastShareholderVotes at 65535.
        REGISTER_GetShareholderProposalFees();
        REGISTER_GetShareholderProposalIndices();
        REGISTER_GetShareholderProposal();
        REGISTER_GetShareholderVotes();
        REGISTER_GetShareholderVotingResults();
        REGISTER_SetShareholderProposal();
        REGISTER_USER_PROCEDURE(CastShareholderVotes, 65535);
    }

    INITIALIZE()
    {
        // Only the votable setting; no admin key can ever move member funds.
        state.mut().feeReserveTarget = QPOOL_FEE_RESERVE_TARGET;
    }

    // ---- shareholder votes on settings ----
    IMPLEMENT_FinalizeShareholderStateVarProposals()
    {
        switch (input.proposal.data.variableOptions.variable)
        {
        case 0:
            state.mut().feeReserveTarget = input.acceptedValue;
            break;
        }
    }

    // First step of BEGIN_EPOCH; idempotent (queue only grows in END_EPOCH).
    // 1. Walks new zero-issuer names, records as 'known, never paired'.
    // 2. First call ever: just sets the baseline, pairs nothing.
    // 3. Pairs n new names with q queued indices by fingerprint.
    //    A fingerprint tie resolves only via exact bidder-list comparison.
    //    Anything unprovable quarantines whole epoch: nothing paired, nothing lost (GetNameRegistry).
    // 4. Queue emptied regardless of outcome.
    typedef NoData PairNames_input;
    typedef NoData PairNames_output;
    struct PairNames_locals
    {
        AssetIssuanceIterator it; AssetPossessionIterator pit;
        KnownContractIndex_input kIn; KnownContractIndex_output kOut;
        Array<uint64, QPOOL_NAME_QUEUE_CAP> newNames;   // the new names, in the order of the walk
        Array<uint64, QPOOL_NAME_QUEUE_CAP> newFp;      // the fingerprint of the holders of each
        Array<uint64, QPOOL_NAME_QUEUE_CAP> pick;       // the queue position each is paired with
        Array<uint64, QPOOL_NAME_QUEUE_CAP> taken;      // how many names picked each queue position
        // Distinct holders per new name, for tie recovery.
        Array<id, QPOOL_NAME_QUEUE_CAP * QPOOL_TIE_HOLDERS_MAX> newHolderId;
        Array<uint64, QPOOL_NAME_QUEUE_CAP * QPOOL_TIE_HOLDERS_MAX> newHolderShares;
        Array<uint64, QPOOL_NAME_QUEUE_CAP> newDistinct;
        Asset asset;
        uint64 baseline; uint64 steps; uint64 walkEnded; uint64 name; uint64 n; uint64 q; uint64 ok; uint64 structOk;
        uint64 i; uint64 j; uint64 cnt; uint64 hit; uint64 idx; uint64 holders; uint64 fp;
        // per-name holder capture and sum-tie recovery locals
        id holder; uint64 nd; uint64 nk; uint64 nfoundAt; uint64 nbase;
        uint64 rhit; uint64 qbase; uint64 ck; uint64 match; uint64 allMatch; uint64 fullMatch;
    };
    PRIVATE_PROCEDURE_WITH_LOCALS(PairNames)
    {
        locals.baseline = state.get().nameBaselineDone;
        locals.n = 0;
        locals.steps = 0;
        locals.walkEnded = 1;
        for (locals.it.begin(AssetIssuanceSelect::byIssuer(NULL_ID)); !locals.it.reachedEnd(); locals.it.next())
        {
            locals.steps = locals.steps + 1;
            if (locals.steps > QPOOL_NAME_WALK_MAX)
            {
                locals.walkEnded = 0;
                break;
            }
            locals.name = locals.it.assetName();
            locals.kIn.name = locals.name;
            CALL(KnownContractIndex, locals.kIn, locals.kOut);
            if (locals.kOut.index != 0) continue;                                // a name of the embedded table
            if (state.get().contractNames.contains(locals.name)) continue;       // a name the registry knows
            state.mut().contractNames.set(locals.name, 0);                       // new: known, never paired, unless the pairing below says otherwise
            if (locals.baseline == 0) continue;
            if (locals.n < QPOOL_NAME_QUEUE_CAP) locals.newNames.set(locals.n, locals.name);
            locals.n = locals.n + 1;
        }

        if (locals.baseline == 0)
        {
            // First call sets the baseline; any pre-existing queue is distrusted.
            state.mut().nameBaselineDone = 1;
            state.mut().nameQueueLen = 0;
            state.mut().nameQueueOverflow = 0;
            return;
        }

        // Records this epoch's new names once (a restart finds none new), for ReconcileIpoTarget.
        if (state.get().epochNewNamesEpoch != (uint64)qpi.epoch())
        {
            state.mut().epochNewNamesEpoch = (uint64)qpi.epoch();
            state.mut().epochNewNamesCount = (locals.walkEnded != 0 && locals.n <= QPOOL_NAME_QUEUE_CAP) ? locals.n : QPOOL_NAME_QUEUE_CAP + 1;
            for (locals.j = 0; locals.j < locals.n && locals.j < QPOOL_NAME_QUEUE_CAP; locals.j++)
            {
                state.mut().epochNewNames.set(locals.j, locals.newNames.get(locals.j));
            }
        }

        locals.q = state.get().nameQueueLen;
        // Nothing new or queued: idempotent no-op (restart, repeat call).
        if (locals.n == 0 && locals.q == 0 && state.get().nameQueueOverflow == 0 && locals.walkEnded != 0) return;

        locals.ok = 0;
        if (locals.walkEnded != 0 && state.get().nameQueueOverflow == 0
            && locals.n == locals.q && locals.n != 0 && locals.n <= QPOOL_NAME_QUEUE_CAP)
        {
            locals.ok = 1;
            for (locals.j = 0; locals.j < locals.q; locals.j++)
            {
                locals.idx = state.get().nameQueue.get(locals.j);
                if (locals.idx <= QPOOL_KNOWN_CONTRACTS || locals.idx > QPOOL_MAX_CONTRACT_INDEX
                    || state.get().indexNames.get(locals.idx) != 0)
                {
                    locals.ok = 0;                // not an index that can be paired
                }
                locals.taken.set(locals.j, 0);
            }
            locals.structOk = locals.ok;    // snapshot: distinguishes a structural failure from a mere sum tie
            if (locals.n == 1)
            {
                locals.pick.set(0, 0);            // one name, one index: certain
            }
            else if (locals.ok != 0)
            {
                // Fingerprint: sum of shares x K12(holder), matching END_EPOCH's book sum.
                for (locals.i = 0; locals.i < locals.n && locals.ok != 0; locals.i++)
                {
                    locals.fp = 0;
                    locals.holders = 0;
                    locals.nd = 0;
                    locals.nbase = locals.i * QPOOL_TIE_HOLDERS_MAX;
                    locals.asset.issuer = NULL_ID;
                    locals.asset.assetName = locals.newNames.get(locals.i);
                    for (locals.pit.begin(locals.asset, AssetOwnershipSelect::any(), AssetPossessionSelect::any());
                         !locals.pit.reachedEnd(); locals.pit.next())
                    {
                        locals.holders = locals.holders + 1;
                        if (locals.holders > QPOOL_NAME_HOLDERS_MAX)
                        {
                            locals.ok = 0;
                            break;
                        }
                        locals.holder = locals.pit.possessor();
                        locals.fp = locals.fp + (uint64)locals.pit.numberOfPossessedShares() * qpi.K12(locals.holder).u64._0;
                        // Same bounded holder capture as END_EPOCH; only used if this name ties.
                        if (locals.nd <= QPOOL_TIE_HOLDERS_MAX)
                        {
                            locals.nfoundAt = QPOOL_TIE_HOLDERS_MAX;
                            for (locals.nk = 0; locals.nk < locals.nd; locals.nk++)
                            {
                                if (locals.newHolderId.get(locals.nbase + locals.nk) == locals.holder)
                                {
                                    locals.nfoundAt = locals.nk;
                                    break;
                                }
                            }
                            if (locals.nfoundAt < QPOOL_TIE_HOLDERS_MAX)
                            {
                                locals.newHolderShares.set(locals.nbase + locals.nfoundAt,
                                    locals.newHolderShares.get(locals.nbase + locals.nfoundAt) + (uint64)locals.pit.numberOfPossessedShares());
                            }
                            else if (locals.nd < QPOOL_TIE_HOLDERS_MAX)
                            {
                                locals.newHolderId.set(locals.nbase + locals.nd, locals.holder);
                                locals.newHolderShares.set(locals.nbase + locals.nd, (uint64)locals.pit.numberOfPossessedShares());
                                locals.nd = locals.nd + 1;
                            }
                            else
                            {
                                locals.nd = QPOOL_TIE_HOLDERS_MAX + 1;
                            }
                        }
                    }
                    locals.newFp.set(locals.i, locals.fp);
                    locals.newDistinct.set(locals.i, locals.nd);
                }
                // Every name matches exactly one book, and vice versa.
                for (locals.i = 0; locals.i < locals.n && locals.ok != 0; locals.i++)
                {
                    locals.cnt = 0;
                    locals.hit = 0;
                    for (locals.j = 0; locals.j < locals.q; locals.j++)
                    {
                        if (state.get().nameQueueFp.get(locals.j) == locals.newFp.get(locals.i))
                        {
                            locals.cnt = locals.cnt + 1;
                            locals.hit = locals.j;
                        }
                    }
                    if (locals.cnt != 1) locals.ok = 0;
                    locals.pick.set(locals.i, locals.hit);
                    locals.taken.set(locals.hit, locals.taken.get(locals.hit) + 1);
                }
                for (locals.j = 0; locals.j < locals.q && locals.ok != 0; locals.j++)
                {
                    if (locals.taken.get(locals.j) != 1) locals.ok = 0;
                }
            }
        }

        // Tie recovery: proves (never guesses) ties via exact bidder-list comparison.
        // Unprovable cases quarantine the epoch.
        if (locals.ok == 0 && locals.structOk != 0 && locals.n > 1)
        {
            // Picks first unclaimed proven twin, never a last-seen guess --
            // exact by pigeonhole within a genuine cluster.
            for (locals.j = 0; locals.j < locals.q; locals.j++) locals.taken.set(locals.j, 0);
            locals.ok = 1;
            for (locals.i = 0; locals.i < locals.n && locals.ok != 0; locals.i++)
            {
                locals.allMatch = (locals.newDistinct.get(locals.i) <= QPOOL_TIE_HOLDERS_MAX) ? 1 : 0;
                locals.rhit = QPOOL_NAME_QUEUE_CAP;   // sentinel: no free proven twin claimed yet
                for (locals.j = 0; locals.j < locals.q && locals.allMatch != 0; locals.j++)
                {
                    if (state.get().nameQueueFp.get(locals.j) != locals.newFp.get(locals.i)) continue;
                    if (state.get().tieHolderCount.get(locals.j) != locals.newDistinct.get(locals.i))
                    {
                        locals.allMatch = 0;   // sums agree, holder count doesn't: a collision, not a twin
                        break;
                    }
                    locals.nbase = locals.i * QPOOL_TIE_HOLDERS_MAX;
                    locals.qbase = locals.j * QPOOL_TIE_HOLDERS_MAX;
                    locals.fullMatch = 1;
                    for (locals.nk = 0; locals.nk < locals.newDistinct.get(locals.i) && locals.fullMatch != 0; locals.nk++)
                    {
                        locals.holder = locals.newHolderId.get(locals.nbase + locals.nk);
                        locals.match = 0;
                        for (locals.ck = 0; locals.ck < locals.newDistinct.get(locals.i); locals.ck++)
                        {
                            if (state.get().tieHolderId.get(locals.qbase + locals.ck) == locals.holder
                                && state.get().tieHolderSlots.get(locals.qbase + locals.ck) == locals.newHolderShares.get(locals.nbase + locals.nk))
                            {
                                locals.match = 1;
                                break;
                            }
                        }
                        if (locals.match == 0) locals.fullMatch = 0;
                    }
                    if (locals.fullMatch == 0)
                    {
                        locals.allMatch = 0;   // sums agree, holders don't: a collision, refuse this name
                        break;
                    }
                    // Proven twin: claim it if still unclaimed this pass.
                    if (locals.rhit == QPOOL_NAME_QUEUE_CAP && locals.taken.get(locals.j) == 0)
                    {
                        locals.rhit = locals.j;
                    }
                }
                if (locals.allMatch == 0 || locals.rhit == QPOOL_NAME_QUEUE_CAP)
                {
                    locals.ok = 0;
                }
                else
                {
                    locals.pick.set(locals.i, locals.rhit);
                    locals.taken.set(locals.rhit, 1);
                }
            }
        }

        if (locals.ok != 0)
        {
            for (locals.i = 0; locals.i < locals.n; locals.i++)
            {
                locals.idx = state.get().nameQueue.get(locals.pick.get(locals.i));
                locals.name = locals.newNames.get(locals.i);
                state.mut().contractNames.set(locals.name, locals.idx);
                state.mut().indexNames.set(locals.idx, locals.name);
            }
            state.mut().namePaired = sadd(state.get().namePaired, locals.n);
            state.mut().namePairEpoch = (uint64)qpi.epoch();
        }
        else
        {
            state.mut().nameMismatches = sadd(state.get().nameMismatches, 1ULL);
            state.mut().nameLastMismatchEpoch = (uint64)qpi.epoch();
            state.mut().nameLastMismatchNew = locals.n;
            state.mut().nameLastMismatchQueued = locals.q;
        }
        state.mut().nameQueueLen = 0;
        state.mut().nameQueueOverflow = 0;
    }

    // Checks an IPO snapshot against what actually happened, in the first BEGIN_EPOCH after it.
    // Contracts with a lower index run END_EPOCH after QPOOL's snapshot and can still bid: they can
    // outbid QPOOL's lowest seats and raise the clearing price, or fill a book that wasn't full. QPOOL
    // takes only one IPO target per epoch, so every refund that arrived since the snapshot belongs to it:
    //   paid = (QPOOL's seats x their bid prices at the snapshot) - (refunds since the snapshot)
    //   won  = the target's new shares QPOOL holds
    //   clearing price = paid / won
    // Seats priced below the clearing price were outbid, those above it won, and the run at the
    // clearing price keeps the rest. The seat rows are rewritten to match.
    // The target's share name is paired here if PairNames couldn't: the one name new this epoch
    // (epochNewNames) that QPOOL holds shares of -- QPOOL bid in no other IPO, so no other new name
    // can be QPOOL's; shares of older names sent to QPOOL don't count.
    // If the refunds don't add up but the shares are known, the seats are trimmed to them, lowest
    // price first (the node always outbids the lowest seat), so SettleHolding's proof holds and the
    // refund escrow pays out the rest. Only if the shares can't be counted is the snapshot kept.
    // Fallbacks are counted in ipoReconcileFallbacks. Runs once per target (reconciled).
    struct ReconcileIpoTarget_input { uint64 rowIdx; };
    typedef NoData ReconcileIpoTarget_output;
    struct ReconcileIpoTarget_locals
    {
        IpoTarget row; uint64 epoch; uint64 t; uint64 ok; uint64 changed;
        uint64 arrived; uint64 paid; uint64 won; uint64 haveWon; uint64 clear; uint64 above; uint64 atClear;
        NameOfIndex_input nIn; NameOfIndex_output nOut; uint64 name; uint64 candidate; uint64 candidates;
        uint64 nm; uint64 paired; uint64 heldNew; Asset asset; sint64 held;
        Array<uint64, 1024> prices; uint64 n; uint64 j; uint64 k; uint64 tmp; sint64 idx; uint64 steps;
        IpoPriceKey key; IpoSeat seat; uint64 total; uint64 excess; uint64 take;
    };
    PRIVATE_PROCEDURE_WITH_LOCALS(ReconcileIpoTarget)
    {
        if (input.rowIdx >= QPOOL_MAX_IPO_TARGETS) return;
        locals.row = state.get().ipoTargets.get(input.rowIdx);
        if (locals.row.ipoContractIndex == 0 || locals.row.snapshotEpoch == 0 || locals.row.reconciled != 0) return;
        locals.epoch = (uint64)qpi.epoch();
        if (locals.epoch <= locals.row.snapshotEpoch) return;

        // ---- the refunds: belong to this target only if it was the only one snapshotted then and
        // this is the first BEGIN_EPOCH since ----
        locals.ok = (locals.row.snapshotEpoch == state.get().ipoSnapEpoch && locals.epoch == locals.row.snapshotEpoch + 1) ? 1 : 0;
        for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
        {
            if (locals.t != input.rowIdx && state.get().ipoTargets.get(locals.t).ipoContractIndex != 0
                && state.get().ipoTargets.get(locals.t).snapshotEpoch == locals.row.snapshotEpoch)
            {
                locals.ok = 0;
            }
        }
        if (locals.ok != 0 && state.get().ipoRefundEscrow < state.get().ipoSnapPot) locals.ok = 0;
        locals.arrived = (locals.ok != 0) ? state.get().ipoRefundEscrow - state.get().ipoSnapPot : 0;
        if (locals.ok != 0 && locals.arrived > locals.row.liveValue) locals.ok = 0;
        locals.paid = (locals.ok != 0) ? locals.row.liveValue - locals.arrived : 0;

        // ---- the shares: the target's new shares QPOOL holds (pairs the name if not yet paired) ----
        locals.haveWon = 0;
        locals.won = 0;
        locals.nIn.index = locals.row.ipoContractIndex;
        CALL(NameOfIndex, locals.nIn, locals.nOut);
        locals.name = locals.nOut.name;
        if (locals.name == 0 && locals.epoch == locals.row.snapshotEpoch + 1
            && state.get().epochNewNamesEpoch == locals.epoch && state.get().epochNewNamesCount <= QPOOL_NAME_QUEUE_CAP)
        {
            locals.candidates = 0;
            locals.candidate = 0;
            locals.heldNew = 0;
            for (locals.j = 0; locals.j < state.get().epochNewNamesCount; locals.j++)
            {
                locals.nm = state.get().epochNewNames.get(locals.j);
                locals.asset.issuer = NULL_ID;
                locals.asset.assetName = locals.nm;
                if (qpi.numberOfShares(locals.asset, AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF)) <= 0) continue;
                locals.heldNew = locals.heldNew + 1;
                if (state.get().contractNames.get(locals.nm, locals.paired) && locals.paired != 0) continue;   // another contract's
                locals.candidates = locals.candidates + 1;
                locals.candidate = locals.nm;
            }
            if (locals.candidates == 1)
            {
                state.mut().contractNames.set(locals.candidate, locals.row.ipoContractIndex);
                state.mut().indexNames.set(locals.row.ipoContractIndex, locals.candidate);
                state.mut().namePaired = sadd(state.get().namePaired, 1ULL);
                locals.name = locals.candidate;
            }
            else if (locals.heldNew == 0)
            {
                locals.haveWon = 1;          // QPOOL holds no new shares at all: it won nothing (or the IPO failed)
            }
        }
        if (locals.name != 0)
        {
            locals.asset.issuer = NULL_ID;
            locals.asset.assetName = locals.name;
            locals.held = qpi.numberOfShares(locals.asset, AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            locals.won = (locals.held > 0) ? (uint64)locals.held : 0;
            locals.haveWon = 1;
        }

        // ---- this target's seat rows, lowest price first ----
        locals.n = 0;
        locals.idx = state.get().ipoSeats.nextElementIndex(NULL_INDEX);
        for (locals.steps = 0; locals.steps < QPOOL_MAX_IPO_SEATS && locals.idx != NULL_INDEX; locals.steps++)
        {
            locals.key = state.get().ipoSeats.key(locals.idx);
            if (locals.key.ipoContractIndex == locals.row.ipoContractIndex && locals.n < 1024)
            {
                locals.prices.set(locals.n, locals.key.price);
                locals.n = locals.n + 1;
            }
            locals.idx = state.get().ipoSeats.nextElementIndex(locals.idx);
        }
        for (locals.j = 1; locals.j < locals.n; locals.j++)
        {
            locals.tmp = locals.prices.get(locals.j);
            locals.k = locals.j;
            while (locals.k > 0 && locals.prices.get(locals.k - 1) > locals.tmp)
            {
                locals.prices.set(locals.k, locals.prices.get(locals.k - 1));
                locals.k = locals.k - 1;
            }
            locals.prices.set(locals.k, locals.tmp);
        }
        locals.key.ipoContractIndex = locals.row.ipoContractIndex;

        // ---- exact: refunds and shares agree on one clearing price ----
        if (locals.ok != 0 && (locals.haveWon == 0 || locals.won > locals.row.liveSeats || (locals.won == 0 && locals.paid != 0))) locals.ok = 0;
        locals.clear = 0;
        if (locals.ok != 0 && locals.won > 0)
        {
            locals.clear = div(locals.paid, locals.won);
            if (locals.clear == 0 || smul(locals.clear, locals.won) != locals.paid) locals.ok = 0;
        }
        if (locals.ok != 0 && locals.won > 0)
        {
            locals.above = 0;
            locals.atClear = 0;
            for (locals.j = 0; locals.j < locals.n; locals.j++)
            {
                locals.key.price = locals.prices.get(locals.j);
                if (!state.get().ipoSeats.get(locals.key, locals.seat)) continue;
                if (locals.key.price > locals.clear) locals.above = sadd(locals.above, locals.seat.shares);
                else if (locals.key.price == locals.clear) locals.atClear = locals.seat.shares;
            }
            if (locals.above > locals.won || locals.won > sadd(locals.above, locals.atClear)) locals.ok = 0;
        }

        if (locals.ok != 0)
        {
            locals.changed = (locals.won != locals.row.liveSeats || locals.clear != locals.row.finalPrice) ? 1 : 0;
            for (locals.j = 0; locals.j < locals.n; locals.j++)
            {
                locals.key.price = locals.prices.get(locals.j);
                if (!state.get().ipoSeats.get(locals.key, locals.seat)) continue;
                if (locals.won == 0 || locals.key.price < locals.clear)
                {
                    state.mut().ipoSeats.removeByKey(locals.key);         // outbid, or the IPO failed: refunded
                }
                else
                {
                    if (locals.key.price == locals.clear) locals.seat.shares = locals.won - locals.above;
                    if (locals.seat.shares == 0)
                    {
                        state.mut().ipoSeats.removeByKey(locals.key);
                    }
                    else
                    {
                        locals.seat.spent = smul(locals.seat.shares, locals.clear);
                        state.mut().ipoSeats.set(locals.key, locals.seat);
                    }
                }
            }
            locals.row.finalPrice = locals.clear;
            if (locals.changed != 0) state.mut().ipoReconcileChanged = sadd(state.get().ipoReconcileChanged, 1ULL);
        }
        else if (locals.haveWon != 0)
        {
            // ---- refunds don't add up, shares known: trim the seats to the shares, lowest price first ----
            locals.total = 0;
            for (locals.j = 0; locals.j < locals.n; locals.j++)
            {
                locals.key.price = locals.prices.get(locals.j);
                if (state.get().ipoSeats.get(locals.key, locals.seat)) locals.total = sadd(locals.total, locals.seat.shares);
            }
            locals.excess = (locals.total > locals.won) ? locals.total - locals.won : 0;
            // Clearing price: the snapshot's; if the book wasn't full then, the lowest kept seat's price,
            // which is never below the real one (so the refunds handed out never exceed what came back).
            locals.clear = (locals.won > 0) ? locals.row.finalPrice : 0;
            for (locals.j = 0; locals.j < locals.n; locals.j++)
            {
                locals.key.price = locals.prices.get(locals.j);
                if (!state.get().ipoSeats.get(locals.key, locals.seat)) continue;
                locals.take = (locals.excess < locals.seat.shares) ? locals.excess : locals.seat.shares;
                locals.excess = locals.excess - locals.take;
                locals.seat.shares = locals.seat.shares - locals.take;
                if (locals.seat.shares == 0 || locals.won == 0)
                {
                    state.mut().ipoSeats.removeByKey(locals.key);
                    continue;
                }
                if (locals.clear == 0) locals.clear = locals.key.price;       // ascending: the lowest kept
                locals.seat.spent = smul(locals.seat.shares, locals.clear);
                state.mut().ipoSeats.set(locals.key, locals.seat);
            }
            locals.row.finalPrice = locals.clear;
            state.mut().ipoReconcileFallbacks = sadd(state.get().ipoReconcileFallbacks, 1ULL);
        }
        else
        {
            // Shares can't be counted: keeps the snapshot; a book that wasn't full then means the IPO
            // failed and nothing was won.
            if (locals.row.finalPrice == 0)
            {
                for (locals.j = 0; locals.j < locals.n; locals.j++)
                {
                    locals.key.price = locals.prices.get(locals.j);
                    state.mut().ipoSeats.removeByKey(locals.key);
                }
            }
            state.mut().ipoReconcileFallbacks = sadd(state.get().ipoReconcileFallbacks, 1ULL);
        }
        locals.row.reconciled = 1;
        state.mut().ipoTargets.set(input.rowIdx, locals.row);
    }

    // 1. PairNames. 2. ReconcileIpoTarget. 3. Settles ready IPO holdings (snapshot exists, epoch moved on).
    // Up to AUTO_SETTLE_MAX per pass; cursor resumes next epoch.
    // One pass per epoch (idempotent on restart); no QU moves, pure bookkeeping.
    struct BEGIN_EPOCH_locals
    {
        PairNames_input pIn; PairNames_output pOut;
        ReconcileIpoTarget_input rIn; ReconcileIpoTarget_output rOut;
        SettleHolding_input sIn; SettleHolding_output sOut;
        Array<uint64, QPOOL_MAX_IPO_TARGETS> ready;     // per row of ipoTargets: the target's contract index when the row is ready, else 0
        IpoTarget row;
        sint64 idx;
        uint64 epoch; uint64 start; uint64 wrapped; uint64 step; uint64 t; uint64 hid; uint64 target; uint64 isReady;
        uint64 nReady; uint64 done; uint64 skipped; uint64 cursor;
    };
    BEGIN_EPOCH_WITH_LOCALS()
    {
        // ---- 1. The names ----
        CALL(PairNames, locals.pIn, locals.pOut);

        // ---- 2. The IPO snapshots, checked against what actually happened (once per target) ----
        for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
        {
            locals.rIn.rowIdx = locals.t;
            CALL(ReconcileIpoTarget, locals.rIn, locals.rOut);
        }

        // ---- 3. The settlement of the ready IPO holdings ----
        locals.epoch = (uint64)qpi.epoch();
        if (state.get().autoSettleEpoch == locals.epoch) return;          // this epoch's pass has run (a restart): nothing to do
        locals.nReady = 0;
        for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
        {
            locals.row = state.get().ipoTargets.get(locals.t);
            if (locals.row.ipoContractIndex != 0 && locals.row.snapshotEpoch != 0 && locals.epoch > locals.row.snapshotEpoch)
            {
                locals.ready.set(locals.t, locals.row.ipoContractIndex);
                locals.nReady = locals.nReady + 1;
            }
        }
        locals.cursor = state.get().autoSettleCursor;
        if (locals.nReady != 0)
        {
            locals.start = (locals.cursor < QPOOL_MAX_IPO_HOLDINGS) ? locals.cursor : 0;
            // Cursor to table end, then wraps to start back to cursor:
            // every holding visited at most once. (start-1 = NULL_INDEX when
            // start=0, i.e. the first element.) One wrap max, so the bound below never trips.
            locals.idx = state.get().ipoBids.nextElementIndex((sint64)locals.start - 1);
            for (locals.step = 0; locals.step <= QPOOL_MAX_IPO_HOLDINGS; locals.step++)
            {
                if (locals.idx == NULL_INDEX)
                {
                    if (locals.wrapped != 0 || locals.start == 0) break;
                    locals.wrapped = 1;
                    locals.idx = state.get().ipoBids.nextElementIndex(NULL_INDEX);
                    if (locals.idx == NULL_INDEX) break;
                }
                if (locals.wrapped != 0 && (uint64)locals.idx >= locals.start) break;
                locals.hid = state.get().ipoBids.key(locals.idx);
                locals.target = (locals.hid < QPOOL_MAX_HOLDINGS) ? state.get().holdings.get(locals.hid).ipoContractIndex : 0;
                locals.isReady = 0;
                for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
                {
                    if (locals.target != 0 && locals.ready.get(locals.t) == locals.target) locals.isReady = 1;
                }
                if (locals.isReady != 0)
                {
                    locals.sIn.holdingId = locals.hid;
                    CALL(SettleHolding, locals.sIn, locals.sOut);
                    if (locals.sOut.returnCode == QPOOL_OK) locals.done = locals.done + 1;
                    else locals.skipped = locals.skipped + 1;
                    if (locals.done + locals.skipped >= QPOOL_AUTO_SETTLE_MAX)
                    {
                        // the bound of this pass: the next one continues behind this holding
                        locals.cursor = ((uint64)locals.idx + 1 < QPOOL_MAX_IPO_HOLDINGS) ? (uint64)locals.idx + 1 : 0;
                        break;
                    }
                }
                locals.idx = state.get().ipoBids.nextElementIndex(locals.idx);
            }
        }
        state.mut().autoSettleEpoch = locals.epoch;
        state.mut().autoSettleDone = locals.done;
        state.mut().autoSettleSkipped = locals.skipped;
        state.mut().autoSettleTotal = sadd(state.get().autoSettleTotal, locals.done);
        state.mut().autoSettleCursor = locals.cursor;
    }

    // Credits `amount` that arrived for the ledger `key` (POST_INCOMING_TRANSFER, PayDividend).
    // Matched payments split per recognised share; each holding pulls lazily.
    // Escrowed not credited: unsettled IPO sources, unreconciled QX bid fills.
    // credited = 0: no such ledger, or nothing recognised or pending on it (the caller decides).
    // Never call numberOfShares here: may run under universeLock (AssetPossessionIterator takes no lock).
    struct CreditSourceArrival_input { SourceKey key; uint64 amount; };
    struct CreditSourceArrival_output { uint64 credited; };
    struct CreditSourceArrival_locals
    {
        SourceKey key; SourceLedger led; Asset asset; AssetPossessionIterator it;
        uint128 scaled; uint64 fee; uint64 net; uint64 held; uint64 unrec; uint64 att;
        Holding hq; uint64 qhid; uint64 qleft; uint64 qtake; uint64 qpart; uint64 qgiven; uint64 qaside; uint64 qfirst; uint64 qfirstId;
        uint64 qk;
        // Splits unrecognised shares: fillU (bid fills), askU (unsold asks), rest to nobody.
        uint64 fillU; uint64 askU; uint64 bidSlice; uint64 askSlice; uint64 esc; uint64 total; uint64 toRev;
        uint64 parkU; uint64 parkSlice;
        uint64 hkOk; uint64 hkLb; uint64 hkLa;
        QxBidRest_input hkB; QxBidRest_output hkBo; QxAskRest_input hkA; QxAskRest_output hkAo;
    };
    PRIVATE_PROCEDURE_WITH_LOCALS(CreditSourceArrival)
    {
        output.credited = 0;
        if (input.amount == 0) return;
        locals.key = input.key;
        if (!state.get().sources.get(locals.key, locals.led)) return;
        // Unrecognised shares split into bid-fills, ask-unsold, or treated as recognised (donation).
        locals.unrec = 0;
        locals.fillU = 0;
        locals.askU = 0;
        locals.parkU = 0;
        if (locals.led.unsettled == 0 && (locals.led.qxCount > 0 || locals.led.askCount > 0) && locals.led.assetName != 0)
        {
            // TOKEN ledger: the token's real issuer (the key's source may be its declared payer).
            locals.asset.issuer = (locals.key.kind == QPOOL_SOURCE_CONTRACT) ? NULL_ID : locals.led.issuer;
            locals.asset.assetName = locals.led.assetName;
            locals.held = 0;
            for (locals.it.begin(locals.asset, AssetOwnershipSelect::byOwner(SELF),
                     AssetPossessionSelect::byPossessor(SELF));
                 !locals.it.reachedEnd(); locals.it.next())
            {
                locals.held = sadd(locals.held, (uint64)locals.it.numberOfPossessedShares());
            }
            if (locals.held > locals.led.recognized)
            {
                locals.unrec = locals.held - locals.led.recognized;
                locals.hkOk = 1;
                locals.hkLb = 0;
                locals.hkLa = 0;
                if (locals.led.qxCount > 0)
                {
                    locals.hkB.asset = locals.asset;
                    CALL(QxBidRest, locals.hkB, locals.hkBo);
                    if (locals.hkBo.returnCode != QPOOL_OK) locals.hkOk = 0; else locals.hkLb = locals.hkBo.total;
                }
                if (locals.led.askCount > 0)
                {
                    locals.hkA.asset = locals.asset;
                    locals.hkA.price = 0;
                    CALL(QxAskRest, locals.hkA, locals.hkAo);
                    if (locals.hkAo.returnCode != QPOOL_OK) locals.hkOk = 0; else locals.hkLa = locals.hkAo.total;
                }
                if (locals.hkOk != 0)
                {
                    locals.fillU = (locals.led.pendingQx > locals.hkLb) ? locals.led.pendingQx - locals.hkLb : 0;
                    if (locals.fillU > locals.unrec) locals.fillU = locals.unrec;
                    locals.askU = (locals.hkLa < locals.led.askTotal) ? locals.hkLa : locals.led.askTotal;
                    if (locals.askU > locals.unrec - locals.fillU) locals.askU = locals.unrec - locals.fillU;
                }
                else
                {
                    // Unreadable QX: parks the slice (unresolved) instead of guessing; split later.
                    locals.parkU = locals.unrec;
                    locals.fillU = 0;
                    locals.askU = 0;
                }
            }
        }
        // Nothing recognised or pending: not a dividend on our shares.
        if (locals.led.unsettled > 0 || sadd(locals.led.recognized, locals.unrec) > 0)
        {
            // Fee skimmed before the accumulator advances; each arrival rounds independently.
            locals.fee = div(input.amount * QPOOL_MANAGEMENT_PERMILLE, 1000ULL);
            locals.net = input.amount - locals.fee;
            if (locals.fee > 0)
            {
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.fee);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.fee);
                state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
            }
            // Splits net into bidSlice, askSlice, rest (now); unsettled IPO waits.
            locals.toRev = 0;
            locals.parkSlice = 0;
            if (locals.led.unsettled > 0)
            {
                locals.att = 0;
                locals.bidSlice = 0;
                locals.askSlice = 0;
                locals.esc = locals.net;
            }
            else
            {
                locals.total = sadd(locals.led.recognized, locals.unrec);
                locals.bidSlice = (locals.fillU > 0) ? div((uint128)locals.net * (uint128)locals.fillU, (uint128)locals.total).low : 0;
                locals.askSlice = (locals.askU > 0) ? div((uint128)locals.net * (uint128)locals.askU, (uint128)locals.total).low : 0;
                locals.parkSlice = (locals.parkU > 0) ? div((uint128)locals.net * (uint128)locals.parkU, (uint128)locals.total).low : 0;
                locals.att = locals.net - locals.bidSlice - locals.askSlice - locals.parkSlice;
                locals.esc = locals.bidSlice + locals.askSlice + locals.parkSlice;
                if (locals.att > 0 && locals.led.recognized == 0)
                {
                    // No recognised shares: unowed amount becomes QPOOL revenue.
                    locals.toRev = locals.att;
                    locals.att = 0;
                    state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.toRev);
                    state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.toRev);
                }
            }
            if (locals.att > 0)
            {
                locals.scaled.high = locals.att;
                locals.scaled.low = 0;
                locals.led.accX64 = locals.led.accX64 + div(locals.scaled, (uint128)locals.led.recognized);
                locals.led.accruedX64 = locals.led.accruedX64 + locals.scaled;
            }
            if (locals.esc > 0)
            {
                locals.led.escrow = sadd(locals.led.escrow, locals.esc);
                state.mut().dividendEscrowTotal = sadd(state.get().dividendEscrowTotal, locals.esc);
            }
            if (locals.parkSlice > 0)
            {
                locals.led.unresolved = sadd(locals.led.unresolved, locals.parkSlice);
                locals.scaled.high = locals.parkSlice;
                locals.scaled.low = 0;
                locals.led.unresolvedRateX64 = locals.led.unresolvedRateX64 + div(locals.scaled, (uint128)locals.parkU);
            }
            // bidSlice split to resting bids in priority order; sums exactly via remainder-to-first.
            if (locals.led.unsettled == 0 && locals.bidSlice > 0 && locals.fillU > 0 && locals.led.qxCount > 0)
            {
                locals.qaside = locals.bidSlice;
                locals.qleft = locals.fillU;
                locals.qgiven = 0;
                locals.qfirst = 0;
                for (locals.qk = 0; locals.qk < locals.led.qxCount && locals.qk < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.qk++)
                {
                    if (locals.qleft == 0) break;
                    locals.qhid = locals.led.qxHold.get(locals.qk);
                    locals.hq = state.get().holdings.get(locals.qhid);
                    locals.qtake = (locals.hq.pendingShares < locals.qleft) ? locals.hq.pendingShares : locals.qleft;
                    if (locals.qtake == 0) continue;
                    locals.qleft = locals.qleft - locals.qtake;
                    locals.qpart = div((uint128)locals.qaside * (uint128)locals.qtake, (uint128)locals.fillU).low;
                    locals.hq.qxEscrow = sadd(locals.hq.qxEscrow, locals.qpart);
                    locals.qgiven = locals.qgiven + locals.qpart;
                    state.mut().holdings.set(locals.qhid, locals.hq);
                    if (locals.qfirst == 0) { locals.qfirst = 1; locals.qfirstId = locals.qhid; }
                }
                if (locals.qfirst != 0 && locals.qgiven < locals.qaside)
                {
                    locals.hq = state.get().holdings.get(locals.qfirstId);
                    locals.hq.qxEscrow = sadd(locals.hq.qxEscrow, locals.qaside - locals.qgiven);
                    state.mut().holdings.set(locals.qfirstId, locals.hq);
                }
            }
            // askSlice split to resting asks from the back (highest price, unsold first).
            if (locals.led.unsettled == 0 && locals.askSlice > 0 && locals.askU > 0 && locals.led.askCount > 0)
            {
                locals.qaside = locals.askSlice;
                locals.qleft = locals.askU;
                locals.qgiven = 0;
                locals.qfirst = 0;
                for (locals.qk = 0; locals.qk < locals.led.askCount && locals.qk < QPOOL_MAX_QX_ORDERS_PER_LEDGER; locals.qk++)
                {
                    if (locals.qleft == 0) break;
                    locals.qhid = locals.led.askHold.get(locals.led.askCount - 1 - locals.qk);
                    locals.hq = state.get().holdings.get(locals.qhid);
                    locals.qtake = (locals.hq.askShares < locals.qleft) ? locals.hq.askShares : locals.qleft;
                    if (locals.qtake == 0) continue;
                    locals.qleft = locals.qleft - locals.qtake;
                    locals.qpart = div((uint128)locals.qaside * (uint128)locals.qtake, (uint128)locals.askU).low;
                    locals.hq.askEscrow = sadd(locals.hq.askEscrow, locals.qpart);
                    locals.qgiven = locals.qgiven + locals.qpart;
                    state.mut().holdings.set(locals.qhid, locals.hq);
                    if (locals.qfirst == 0) { locals.qfirst = 1; locals.qfirstId = locals.qhid; }
                }
                if (locals.qfirst != 0 && locals.qgiven < locals.qaside)
                {
                    locals.hq = state.get().holdings.get(locals.qfirstId);
                    locals.hq.askEscrow = sadd(locals.hq.askEscrow, locals.qaside - locals.qgiven);
                    state.mut().holdings.set(locals.qfirstId, locals.hq);
                }
            }
            state.mut().sources.set(locals.key, locals.led);
            state.mut().totalPayoutsDistributed =
                sadd(state.get().totalPayoutsDistributed, locals.net - locals.toRev);
            output.credited = 1;
            return;
        }
    }

    // ======================== PayDividend ========================
    // Pays a dividend for one token straight into its ledger. A plain transfer is attributed only
    // when its sender pays for exactly one tracked token; a payer of several tokens names the token
    // here (a plain transfer from such a wallet is handed back). Anyone may pay: the QU goes to the
    // holdings of that token, less the management fee. Refunded if QPOOL tracks none of that token, or
// if it is less than QPOOL_MIN_DIVIDEND.
    struct PayDividend_input { Asset asset; };
    struct PayDividend_output { uint32 returnCode; uint64 paid; };
    struct PayDividend_locals
    {
        ResolveDividendPayer_input rdIn; ResolveDividendPayer_output rdOut; SourceLedger led;
        CreditSourceArrival_input cIn; CreditSourceArrival_output cOut;
    };
    PUBLIC_PROCEDURE_WITH_LOCALS(PayDividend)
    {
        if (qpi.invocationReward() <= 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        if (input.asset.issuer == NULL_ID || input.asset.assetName == 0 || qpi.invocationReward() < (sint64)QPOOL_MIN_DIVIDEND)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        // The token's ledger: under its accepted payer, else its issuer (as SourceKeyOf keys it).
        locals.rdIn.issuer = input.asset.issuer;
        locals.rdIn.assetName = input.asset.assetName;
        CALL(ResolveDividendPayer, locals.rdIn, locals.rdOut);
        locals.cIn.key.source = (locals.rdOut.payer != NULL_ID) ? locals.rdOut.payer : input.asset.issuer;
        locals.cIn.key.kind = QPOOL_SOURCE_TOKEN;
        locals.cIn.key.assetName = input.asset.assetName;
        // Same payer and name but another issuer's token is a different asset: never credited to it.
        if (!state.get().sources.get(locals.cIn.key, locals.led) || locals.led.issuer != input.asset.issuer)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        locals.cIn.amount = (uint64)qpi.invocationReward();
        CALL(CreditSourceArrival, locals.cIn, locals.cOut);
        if (locals.cOut.credited == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOTHING_OWED; return;
        }
        output.paid = (uint64)qpi.invocationReward();
        output.returnCode = QPOOL_OK;
    }

    // Routes incoming QU by {sourceId, amount, type} (CreditSourceArrival credits a matched ledger).
    // A contract's qpi.payDividend() also names the token (input.dividendAsset): that names the ledger,
    // like PayDividend, whoever the paying contract is. The label is the payer's claim, so it only picks
    // which holders get the QU; it never unlocks anything.
    // Unmatched: QX/QSWAP payments park in globalUnattributed, an ambiguous payer's plain transfer is
    // handed back, everything else is revenue.
    // Never call numberOfShares here: runs under universeLock (AssetPossessionIterator takes no lock).
    struct POST_INCOMING_TRANSFER_locals
    {
        SourceKey key; PayerTokenNames payerNames; uint64 tokenMatch; uint64 ambiguous;
        CreditSourceArrival_input cIn; CreditSourceArrival_output cOut;
        ResolveDividendPayer_input rdIn; ResolveDividendPayer_output rdOut; SourceLedger led;
    };
    POST_INCOMING_TRANSFER_WITH_LOCALS()
    {
        // Procedure transactions account for themselves inside the procedure.
        if (input.type == TransferType::procedureTransaction
            || input.type == TransferType::procedureInvocationByOtherContract)
        {
            return;
        }
        if (input.amount <= 0) return;

        // IPO outbid refund carries no identity; pooled, drawn per-holding by SettleIpo.
        if (input.type == TransferType::ipoBidRefund)
        {
            state.mut().ipoRefundEscrow = sadd(state.get().ipoRefundEscrow, (uint64)input.amount);
            state.mut().totalIpoRefunded = sadd(state.get().totalIpoRefunded, (uint64)input.amount);
            return;
        }

        // revenueDonation (and any other zero-sender arrival) is never a dividend.
        if (input.sourceId != NULL_ID)
        {
            locals.key.source = input.sourceId;
            locals.key.kind = (input.type == TransferType::qpiDistributeDividends)
                ? QPOOL_SOURCE_CONTRACT : QPOOL_SOURCE_TOKEN;
            locals.key.assetName = 0;
            locals.tokenMatch = 1;
            // Dust from anyone but QX/QSWAP is never booked: a wallet gets it back, a contract's stays
            // untracked in the balance. Otherwise 1 QU per tick would force a state write each tick.
            if (locals.key.kind == QPOOL_SOURCE_TOKEN && (uint64)input.amount < QPOOL_MIN_DIVIDEND
                && input.sourceId != id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0) && input.sourceId != id(QPOOL_QSWAP_CONTRACT_INDEX, 0, 0, 0))
            {
                if (input.type == TransferType::standardTransaction && !qpi.isContractId(input.sourceId))
                {
                    qpi.transfer(input.sourceId, input.amount);
                }
                return;
            }
            // qpi.payDividend() for a token: its ledger, keyed as PayDividend keys it. A label with no
            // issuer (contract shares) is ignored: CONTRACT ledgers are keyed by the paying contract itself.
            // Not found, or nothing owed on it: revenue (a contract can't be handed QU back in here).
            if (locals.key.kind == QPOOL_SOURCE_TOKEN && input.type == TransferType::qpiTransfer
                && input.dividendAsset.issuer != NULL_ID && input.dividendAsset.assetName != 0
                && input.sourceId != id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0) && input.sourceId != id(QPOOL_QSWAP_CONTRACT_INDEX, 0, 0, 0))
            {
                locals.rdIn.issuer = input.dividendAsset.issuer;
                locals.rdIn.assetName = input.dividendAsset.assetName;
                CALL(ResolveDividendPayer, locals.rdIn, locals.rdOut);
                locals.cIn.key.source = (locals.rdOut.payer != NULL_ID) ? locals.rdOut.payer : input.dividendAsset.issuer;
                locals.cIn.key.kind = QPOOL_SOURCE_TOKEN;
                locals.cIn.key.assetName = input.dividendAsset.assetName;
                // Same payer and name but another issuer's token is a different asset.
                if (state.get().sources.get(locals.cIn.key, locals.led) && locals.led.issuer == input.dividendAsset.issuer)
                {
                    locals.cIn.amount = (uint64)input.amount;
                    CALL(CreditSourceArrival, locals.cIn, locals.cOut);
                    if (locals.cOut.credited != 0) return;
                }
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, (uint64)input.amount);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, (uint64)input.amount);
                return;
            }
            if (locals.key.kind == QPOOL_SOURCE_TOKEN)
            {
                // A plain transfer carries sourceId but never an assetName (fixed system
                // struct). Only safe to attribute it when this payer has exactly one
                // TOKEN ledger tracked right now; 2+ is handed back below rather than
                // guessing which of several tokens it was for (PayDividend names it).
                locals.tokenMatch = 0;
                locals.ambiguous = 0;
                if (state.get().payerAssetNames.get(input.sourceId, locals.payerNames))
                {
                    locals.tokenMatch = (locals.payerNames.count == 1) ? 1 : 0;
                    locals.ambiguous = (locals.payerNames.count > 1) ? 1 : 0;
                }
                if (locals.tokenMatch != 0)
                {
                    locals.key.assetName = locals.payerNames.names.get(0);
                }
            }
            if (locals.tokenMatch != 0)
            {
                locals.cIn.key = locals.key;
                locals.cIn.amount = (uint64)input.amount;
                CALL(CreditSourceArrival, locals.cIn, locals.cOut);
                if (locals.cOut.credited != 0) return;
            }
            // A plain transfer from a wallet that pays for several tracked tokens names none of
            // them: handed back (PayDividend names the token) instead of kept as revenue.
            if (locals.ambiguous != 0 && input.type == TransferType::standardTransaction
                && !qpi.isContractId(input.sourceId))
            {
                qpi.transfer(input.sourceId, input.amount);
                return;
            }
        }
        // No ledger matched: QX/QSWAP mid-call payments park in globalUnattributed,
        // everything else is revenue (one write per arrival, not fixed).
        if (input.type == TransferType::qpiTransfer
            && (input.sourceId == id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0) || input.sourceId == id(QPOOL_QSWAP_CONTRACT_INDEX, 0, 0, 0)))
        {
            state.mut().globalUnattributed = sadd(state.get().globalUnattributed, (uint64)input.amount);
            // Every QX trade that pays QPOOL is one transfer: bounds the trades behind an ask fill.
            if (input.sourceId == id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0)) state.mut().qxArrivals = sadd(state.get().qxArrivals, 1ULL);
        }
        else
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, (uint64)input.amount);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, (uint64)input.amount);
        }
    }

    // Buys input.asset on QSWAP with QU from a pot and burns it; END_EPOCH runs it for QDOGE and QPAY.
    // END_EPOCH's time and the pot are public, so whoever sets the pool's reserves in the last tick (a fresh
    // pool with a few shares and a lot of QU, or a pump) would set both the price and any cap taken from
    // them, and take the pot. So the buy is checked against the reserves the previous END_EPOCH read
    // (input.ref*): no buy without a reading from an earlier epoch, the spend is at most
    // 1/QPOOL_QSWAP_POOL_SHARE_DIV of the smaller of the two QU reserves, and the swap must return at least
    // QPOOL_QSWAP_REF_MIN_PERCENT of what the reference reserves give. A pool opened or pumped in the last
    // tick gets nothing. Left open: a seller who pumps in the last tick of two epochs in a row (and unwinds
    // in between) makes the second buy at the pumped price; it pays two round trips of QSWAP fees for at
    // most 1% of the pool, so it only pays off against a large pot. Price moves beyond the margin just make
    // the pot wait an epoch. QSWAP keeps QSWAP_ADDITIONAL_FEE (QPOOL_QSWAP_SELL_FEE) of the QU sent, so quotes are
    // for the rest; a spend under 10x that fee waits for the next epoch.
    // Never spends more than QPOOL holds beyond input.keep. Also burns input.unburned, shares bought in
    // an earlier epoch whose burn failed. Returns this END_EPOCH's reading (0 if no pool) for the caller
    // to keep as the next reference. The caller books the result.
    struct BuyAndBurnOnQswap_input { Asset asset; uint64 pot; uint64 unburned; uint64 keep; uint64 refQu; uint64 refAsset; uint64 refEpoch; };
    struct BuyAndBurnOnQswap_output { uint64 spent; uint64 bought; uint64 burned; uint64 liveQu; uint64 liveAsset; };
    struct BuyAndBurnOnQswap_locals
    {
        Entity ent; uint64 spend; uint64 bal; uint64 free; uint64 gaBefore; uint64 burnNow; sint64 heldBefore; sint64 heldAfter; sint64 rem;
        uint64 in; uint64 refOut; uint64 minOut; sint64 managedByQswap;
        QSWAP::GetPoolBasicState_input poolIn; QSWAP::GetPoolBasicState_output poolOut;
        QSWAP::QuoteExactQuInput_input quoteIn; QSWAP::QuoteExactQuInput_output quoteOut;
        QSWAP::SwapExactQuForAsset_input swapIn; QSWAP::SwapExactQuForAsset_output swapOut;
        QSWAP::TransferShareManagementRights_input mgIn; QSWAP::TransferShareManagementRights_output mgOut;
        UnparkArrivals_input unpIn; UnparkArrivals_output unpOut;
    };
    PRIVATE_PROCEDURE_WITH_LOCALS(BuyAndBurnOnQswap)
    {
        output.spent = 0; output.bought = 0; output.burned = 0; output.liveQu = 0; output.liveAsset = 0;
        locals.spend = 0;
        locals.poolIn.assetIssuer = input.asset.issuer;
        locals.poolIn.assetName = input.asset.assetName;
        CALL_OTHER_CONTRACT_FUNCTION_E(QSWAP, GetPoolBasicState, locals.poolIn, locals.poolOut, poolErr);
        if (poolErr == NoCallError && locals.poolOut.poolExists != 0
            && locals.poolOut.reservedQuAmount > 0 && locals.poolOut.reservedAssetAmount > 0)
        {
            output.liveQu = (uint64)locals.poolOut.reservedQuAmount;
            output.liveAsset = (uint64)locals.poolOut.reservedAssetAmount;
            if (input.refEpoch != 0 && input.refEpoch < (uint64)qpi.epoch() && input.refQu > 0 && input.refAsset > 0)
            {
                locals.spend = div((input.refQu < output.liveQu) ? input.refQu : output.liveQu, QPOOL_QSWAP_POOL_SHARE_DIV);
                if (locals.spend > input.pot) locals.spend = input.pot;
            }
        }
        qpi.getEntity(SELF, locals.ent);
        locals.bal = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.free = (locals.bal > input.keep) ? locals.bal - input.keep : 0;
        if (locals.spend >= 10 * (uint64)QPOOL_QSWAP_SELL_FEE && locals.spend <= locals.free)
        {
            // Quote first: a dead pool can't silently eat the pot.
            locals.quoteIn.assetIssuer = input.asset.issuer;
            locals.quoteIn.assetName = input.asset.assetName;
            locals.quoteIn.quAmountIn = (sint64)(locals.spend - (uint64)QPOOL_QSWAP_SELL_FEE);
            CALL_OTHER_CONTRACT_FUNCTION_E(QSWAP, QuoteExactQuInput, locals.quoteIn, locals.quoteOut, quoteErr);
            // What the reference reserves give for the same QU (constant product, QSWAP's own fee left out).
            locals.in = locals.spend - (uint64)QPOOL_QSWAP_SELL_FEE;
            locals.refOut = div((uint128)input.refAsset * (uint128)locals.in, (uint128)input.refQu + (uint128)locals.in).low;
            locals.minOut = div((uint128)locals.refOut * (uint128)QPOOL_QSWAP_REF_MIN_PERCENT, (uint128)100ULL).low;
            if (quoteErr == NoCallError && locals.quoteOut.assetAmountOut > 0
                && (uint64)locals.quoteOut.assetAmountOut >= locals.minOut)
            {
                locals.heldBefore = qpi.numberOfShares(input.asset,
                    AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                locals.swapIn.assetIssuer = input.asset.issuer;
                locals.swapIn.assetName = input.asset.assetName;
                // 5% slippage tolerance off the live quote, never under the reference minimum.
                locals.swapIn.assetAmountOutMin = (sint64)div((uint128)(uint64)locals.quoteOut.assetAmountOut * (uint128)95, (uint128)100ULL).low;
                if ((uint64)locals.swapIn.assetAmountOutMin < locals.minOut) locals.swapIn.assetAmountOutMin = (sint64)locals.minOut;
                // A refused swap is refunded by a plain transfer, which the hook parks in
                // globalUnattributed; that QU belongs to the pot again, so it must not stay parked there.
                locals.gaBefore = state.get().globalUnattributed;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, SwapExactQuForAsset,
                    locals.swapIn, locals.swapOut, (sint64)locals.spend, swapErr);
                locals.unpIn.before = locals.gaBefore;
                CALL(UnparkArrivals, locals.unpIn, locals.unpOut);
                if (swapErr == NoCallError)
                {
                    locals.heldAfter = qpi.numberOfShares(input.asset,
                        AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                    // Bought nothing means refunded; the QU stays in the pot.
                    if (locals.heldAfter > locals.heldBefore)
                    {
                        output.bought = (uint64)(locals.heldAfter - locals.heldBefore);
                        output.spent = locals.spend;
                    }
                }
            }
        }

        // Burn what was bought now or in an earlier epoch. QSWAP manages it, and QPOOL can only burn shares
        // it manages itself, so take management of that many first (QSWAP moves all or nothing, so never ask
        // for more than it manages for QPOOL). Never more than the pot bought: pools' shares stay covered.
        locals.burnNow = sadd(input.unburned, output.bought);
        locals.managedByQswap = qpi.numberOfShares(input.asset,
            AssetOwnershipSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false },
            AssetPossessionSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false });
        if (locals.managedByQswap < 0) locals.managedByQswap = 0;
        if (locals.burnNow > (uint64)locals.managedByQswap) locals.burnNow = (uint64)locals.managedByQswap;
        if (locals.burnNow > 0)
        {
            locals.mgIn.asset = input.asset;
            locals.mgIn.numberOfShares = (sint64)locals.burnNow;
            locals.mgIn.newManagingContractIndex = (uint32)SELF_INDEX;
            INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, TransferShareManagementRights,
                locals.mgIn, locals.mgOut, 0, mgErr);
            if (mgErr == NoCallError && locals.mgOut.transferredNumberOfShares > 0)
            {
                locals.rem = qpi.transferShareOwnershipAndPossession(input.asset.assetName, input.asset.issuer,
                    SELF, SELF, locals.mgOut.transferredNumberOfShares, NULL_ID);
                if (locals.rem >= 0) output.burned = (uint64)locals.mgOut.transferredNumberOfShares;
            }
        }
    }

    // Splits revenue to QPOOL's shares; only what leaves is deducted.
    struct END_EPOCH_locals
    {
        Entity ent; uint64 contractBalance; uint64 amount; uint64 repay; sint64 reserve; uint64 missing;
        uint64 shareholderCut; uint64 qpayhubCut; uint64 potCut; uint64 burnCut; uint64 perShare; uint64 paid; uint64 distributed;
        uint64 qtreatCut; uint64 qdogeCut; uint64 devCut; id devWallet;
        BuyAndBurnOnQswap_input bbIn; BuyAndBurnOnQswap_output bbOut;
        // the IPO snapshot
        IpoTarget row; uint64 t; uint64 i; sint64 price; uint64 px; uint64 finalPrice;
        uint64 runPrice; uint64 runCount; uint64 runKnown; IpoPriceKey key; IpoSeat seat;
        // the success queue (names of the shares of IPOs that end now)
        uint64 qi; uint64 qj; uint64 qs; uint64 qlen; uint64 qfp; sint64 qprice;
        // the distinct bidders of the queue position being captured (see QPOOL_TIE_HOLDERS_MAX)
        id qbidder; uint64 qdistinct; uint64 qk; uint64 qfoundAt; uint64 qbase;
    };
    END_EPOCH_WITH_LOCALS()
    {
        // Settings accepted by this epoch's shareholder votes apply from here on.
        CALL(FinalizeShareholderStateVarProposals, input, output);

        state.mut().contributions.cleanupIfNeeded();
        state.mut().ownership.cleanupIfNeeded();
        state.mut().votes.cleanupIfNeeded();
        state.mut().offers.cleanupIfNeeded();
        state.mut().sources.cleanupIfNeeded();
        state.mut().admitted.cleanupIfNeeded();
        state.mut().ipoPrices.cleanupIfNeeded();
        state.mut().ipoBids.cleanupIfNeeded();
        state.mut().payerAssetNames.cleanupIfNeeded();
        state.mut().dividendPayerRegistry.cleanupIfNeeded();
        if (state.get().ipoSeats.needsCleanup()) state.mut().ipoSeats.cleanupIfNeeded();   // (a write only when there is something to compact)

        // ---- IPO snapshot: runs first, independent of the revenue gate below ----
        // QPOOL's seats per bid price and the clearing price (last slot; 0 = book not full) as the book
        // stands now. Contracts with a lower index run END_EPOCH after QPOOL and can still bid, so this
        // is checked against what actually happened in the next BEGIN_EPOCH (ReconcileIpoTarget).
        // A price belongs to exactly one holding.
        for (locals.t = 0; locals.t < QPOOL_MAX_IPO_TARGETS; locals.t++)
        {
            locals.row = state.get().ipoTargets.get(locals.t);
            if (locals.row.ipoContractIndex == 0 || locals.row.snapshotEpoch != 0) continue;
            if (qpi.ipoBidPrice((uint32)locals.row.ipoContractIndex, 0) < 0) continue;
            locals.price = qpi.ipoBidPrice((uint32)locals.row.ipoContractIndex, (uint32)NUMBER_OF_COMPUTORS - 1);
            locals.finalPrice = (locals.price > 0) ? (uint64)locals.price : 0;
            locals.row.liveSeats = 0;
            locals.row.liveValue = 0;
            locals.key.ipoContractIndex = locals.row.ipoContractIndex;
            locals.runPrice = 0;
            locals.runCount = 0;
            locals.runKnown = 0;
            // one extra round (i == 676) closes the last run
            for (locals.i = 0; locals.i <= (uint64)NUMBER_OF_COMPUTORS; locals.i++)
            {
                locals.px = 0;
                if (locals.i < (uint64)NUMBER_OF_COMPUTORS)
                {
                    locals.price = qpi.ipoBidPrice((uint32)locals.row.ipoContractIndex, (uint32)locals.i);
                    if (locals.price > 0) locals.px = (uint64)locals.price;
                }
                if (locals.px != locals.runPrice)
                {
                    if (locals.runCount != 0)
                    {
                        locals.key.price = locals.runPrice;
                        locals.seat.shares = locals.runCount;
                        locals.seat.spent = smul(locals.runCount, locals.finalPrice);
                        state.mut().ipoSeats.set(locals.key, locals.seat);
                        locals.row.liveSeats = sadd(locals.row.liveSeats, locals.runCount);
                        locals.row.liveValue = sadd(locals.row.liveValue, smul(locals.runCount, locals.runPrice));
                    }
                    locals.runPrice = locals.px;
                    locals.runCount = 0;
                    locals.key.price = locals.px;
                    locals.runKnown = (locals.px != 0 && state.get().ipoPrices.contains(locals.key)) ? 1 : 0;
                }
                if (locals.runKnown != 0
                    && qpi.ipoBidId((uint32)locals.row.ipoContractIndex, (uint32)locals.i) == SELF)
                {
                    locals.runCount = locals.runCount + 1;
                }
            }
            locals.row.finalPrice = locals.finalPrice;
            locals.row.snapshotEpoch = qpi.epoch();
            locals.row.reconciled = 0;
            state.mut().ipoTargets.set(locals.t, locals.row);
        }
        // Every refund from here to the next BEGIN_EPOCH belongs to this epoch's (single) IPO target.
        state.mut().ipoSnapPot = state.get().ipoRefundEscrow;
        state.mut().ipoSnapEpoch = (uint64)qpi.epoch();

        // ---- Success queue: indices whose IPO ends now with a full book ----
        // ipoBidPrice: -1 = no contract (scan stops), -2 = not mid-IPO, 0 = book not full.
        // One fill per epoch; overflow sets the flag and refuses this epoch's pairing.
        // Fingerprint = sum of hashed bidders; also captures distinct bidders for tie-proving.
        if (state.get().nameQueueEpoch != (uint64)qpi.epoch())
        {
            state.mut().nameQueueEpoch = (uint64)qpi.epoch();
            if (state.get().nameQueueLen != 0)
            {
                // Should always be emptied by BEGIN_EPOCH; distrusted if not.
                state.mut().nameQueueLen = 0;
                state.mut().nameQueueOverflow = 1;
            }
            locals.qlen = 0;
            for (locals.qi = QPOOL_KNOWN_CONTRACTS + 1; locals.qi <= QPOOL_MAX_CONTRACT_INDEX; locals.qi++)
            {
                locals.qprice = qpi.ipoBidPrice((uint32)locals.qi, (uint32)NUMBER_OF_COMPUTORS - 1);
                if (locals.qprice == -1) break;
                if (locals.qprice <= 0) continue;
                if (locals.qlen >= QPOOL_NAME_QUEUE_CAP)
                {
                    state.mut().nameQueueOverflow = 1;
                    break;
                }
                state.mut().nameQueue.set(locals.qlen, locals.qi);
                locals.qlen = locals.qlen + 1;
            }
            state.mut().nameQueueLen = locals.qlen;
            if (locals.qlen >= 2 && state.get().nameQueueOverflow == 0)
            {
                for (locals.qj = 0; locals.qj < locals.qlen; locals.qj++)
                {
                    locals.qfp = 0;
                    locals.qdistinct = 0;
                    locals.qbase = locals.qj * QPOOL_TIE_HOLDERS_MAX;
                    for (locals.qs = 0; locals.qs < (uint64)NUMBER_OF_COMPUTORS; locals.qs++)
                    {
                        locals.qbidder = qpi.ipoBidId((uint32)state.get().nameQueue.get(locals.qj), (uint32)locals.qs);
                        locals.qfp = locals.qfp + qpi.K12(locals.qbidder).u64._0;
                        // Same bounded distinct-bidder capture; overflow means this tie can't be resolved.
                        if (locals.qdistinct <= QPOOL_TIE_HOLDERS_MAX)
                        {
                            locals.qfoundAt = QPOOL_TIE_HOLDERS_MAX;
                            for (locals.qk = 0; locals.qk < locals.qdistinct; locals.qk++)
                            {
                                if (state.get().tieHolderId.get(locals.qbase + locals.qk) == locals.qbidder)
                                {
                                    locals.qfoundAt = locals.qk;
                                    break;
                                }
                            }
                            if (locals.qfoundAt < QPOOL_TIE_HOLDERS_MAX)
                            {
                                state.mut().tieHolderSlots.set(locals.qbase + locals.qfoundAt,
                                    state.get().tieHolderSlots.get(locals.qbase + locals.qfoundAt) + 1);
                            }
                            else if (locals.qdistinct < QPOOL_TIE_HOLDERS_MAX)
                            {
                                state.mut().tieHolderId.set(locals.qbase + locals.qdistinct, locals.qbidder);
                                state.mut().tieHolderSlots.set(locals.qbase + locals.qdistinct, 1ULL);
                                locals.qdistinct = locals.qdistinct + 1;
                            }
                            else
                            {
                                locals.qdistinct = QPOOL_TIE_HOLDERS_MAX + 1;   // overflow: another distinct bidder, no room left
                            }
                        }
                    }
                    state.mut().nameQueueFp.set(locals.qj, locals.qfp);
                    state.mut().tieHolderCount.set(locals.qj, locals.qdistinct);
                }
            }
        }

        // ---- Revenue split: 30/20/18/10/10/10/2, no minimum ----
        // Sale fees revenue couldn't cover earlier are repaid first: that QU stays in the balance, where
        // it backs the members' money it was taken from.
        if (state.get().revenueDeficit > 0 && state.get().pendingRevenue > 0)
        {
            locals.repay = (state.get().revenueDeficit < state.get().pendingRevenue) ? state.get().revenueDeficit : state.get().pendingRevenue;
            state.mut().revenueDeficit = state.get().revenueDeficit - locals.repay;
            state.mut().pendingRevenue = state.get().pendingRevenue - locals.repay;
        }
        qpi.getEntity(SELF, locals.ent);
        locals.contractBalance = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        // The QPAY and QDOGE pots are earmarked, not revenue; never paid out here.
        locals.contractBalance = (locals.contractBalance > state.get().qpayBuyPot) ? locals.contractBalance - state.get().qpayBuyPot : 0;
        locals.contractBalance = (locals.contractBalance > state.get().qdogeBuyPot) ? locals.contractBalance - state.get().qdogeBuyPot : 0;
        locals.amount = state.get().pendingRevenue;
        if (locals.amount > locals.contractBalance) locals.amount = locals.contractBalance;
        // No early return when amount is 0: pots carried from earlier epochs still get their buy.

        locals.shareholderCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_SHAREHOLDER_PERMILLE, (uint128)1000ULL).low;
        locals.qtreatCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_QTREAT_PERMILLE, (uint128)1000ULL).low;
        locals.qpayhubCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_QPAYHUB_PERMILLE, (uint128)1000ULL).low;
        locals.potCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_QPAYBUY_PERMILLE, (uint128)1000ULL).low;
        locals.qdogeCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_QDOGEBUY_PERMILLE, (uint128)1000ULL).low;
        locals.devCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_DEV_PERMILLE, (uint128)1000ULL).low;
        locals.distributed = 0;
        // A low execution-fee reserve is refilled first: what it misses below the target comes out of the
        // shareholders' part, which the final burn below then sends to the reserve.
        locals.reserve = qpi.queryFeeReserve(SELF_INDEX);
        if (locals.reserve < state.get().feeReserveTarget)
        {
            // The reserve can be negative (fees are charged after the fact). target > reserve, so the exact gap
            // target - reserve is below 2^64 and modular uint64 arithmetic gives it without overflow.
            locals.missing = (uint64)state.get().feeReserveTarget - (uint64)locals.reserve;
            locals.shareholderCut = (locals.shareholderCut > locals.missing) ? locals.shareholderCut - locals.missing : 0;
        }

        // 30%: the holders of QPOOL's 676 shares, floor per share.
        locals.perShare = div(locals.shareholderCut, (uint64)NUMBER_OF_COMPUTORS);
        if (locals.perShare > 0
            && locals.perShare * (uint64)NUMBER_OF_COMPUTORS <= locals.contractBalance
            && qpi.distributeDividends((sint64)locals.perShare))
        {
            locals.paid = locals.perShare * (uint64)NUMBER_OF_COMPUTORS;
            locals.distributed = sadd(locals.distributed, locals.paid);
            locals.contractBalance -= locals.paid;
            state.mut().totalDistributedToShareholders = sadd(state.get().totalDistributedToShareholders, locals.paid);
        }

        // 20%: QTREAT's dividend fund. QTREAT's POST_INCOMING_TRANSFER books a qpiTransfer into dividendFund,
        // the same as its DepositDividends; contract-verify doesn't allow the QTREAT:: scope needed to invoke
        // that (as in QPUMP). QTREAT (index 30) constructs before QPOOL, so it is live here.
        if (locals.qtreatCut > 0 && locals.qtreatCut <= locals.contractBalance
            && qpi.isContractId(id(QPOOL_QTREAT_CONTRACT_INDEX, 0, 0, 0))
            && qpi.transfer(id(QPOOL_QTREAT_CONTRACT_INDEX, 0, 0, 0), (sint64)locals.qtreatCut) >= 0)
        {
            locals.distributed = sadd(locals.distributed, locals.qtreatCut);
            locals.contractBalance -= locals.qtreatCut;
            state.mut().totalQtreatDeposited = sadd(state.get().totalQtreatDeposited, locals.qtreatCut);
        }

        // 18%: plain transfer to QPAYHUB; isContractId guards against sending into a void.
        // Failed legs fall through to the burn, never lost or double-counted.
        if (locals.qpayhubCut > 0 && locals.qpayhubCut <= locals.contractBalance
            && qpi.isContractId(id(QPOOL_QPAYHUB_CONTRACT_INDEX, 0, 0, 0))
            && qpi.transfer(id(QPOOL_QPAYHUB_CONTRACT_INDEX, 0, 0, 0), (sint64)locals.qpayhubCut) >= 0)
        {
            locals.distributed = sadd(locals.distributed, locals.qpayhubCut);
            locals.contractBalance -= locals.qpayhubCut;
            state.mut().totalQpayhubDeposited = sadd(state.get().totalQpayhubDeposited, locals.qpayhubCut);
        }

        // 10%: earmarked for the QPAY buy below, stays in contract balance.
        if (locals.potCut > 0 && locals.potCut <= locals.contractBalance)
        {
            state.mut().qpayBuyPot = sadd(state.get().qpayBuyPot, locals.potCut);
            locals.distributed = sadd(locals.distributed, locals.potCut);
            locals.contractBalance -= locals.potCut;
        }

        // 10%: the dev wallet, BOZZATALHMJDPFHPLHSMAQDFJOXCLTTURQCGPMMNYDPIGJHSPMFYJAJEMEED.
        locals.devWallet = ID(
            _B, _O, _Z, _Z, _A, _T, _A, _L,
            _H, _M, _J, _D, _P, _F, _H, _P,
            _L, _H, _S, _M, _A, _Q, _D, _F,
            _J, _O, _X, _C, _L, _T, _T, _U,
            _R, _Q, _C, _G, _P, _M, _M, _N,
            _Y, _D, _P, _I, _G, _J, _H, _S,
            _P, _M, _F, _Y, _J, _A, _J, _E
        );
        if (locals.devCut > 0 && locals.devCut <= locals.contractBalance
            && qpi.transfer(locals.devWallet, (sint64)locals.devCut) >= 0)
        {
            locals.distributed = sadd(locals.distributed, locals.devCut);
            locals.contractBalance -= locals.devCut;
            state.mut().totalDevPaid = sadd(state.get().totalDevPaid, locals.devCut);
        }

        // 10%: earmarked for the QDOGE buy below. Never burned as QU: if the pot is too small for QSWAP's fee
        // or the swap fails, it waits for the next epoch.
        if (locals.qdogeCut > 0 && locals.qdogeCut <= locals.contractBalance)
        {
            state.mut().qdogeBuyPot = sadd(state.get().qdogeBuyPot, locals.qdogeCut);
            locals.distributed = sadd(locals.distributed, locals.qdogeCut);
            locals.contractBalance -= locals.qdogeCut;
        }

        // Buy and burn QDOGE, then QPAY, on QSWAP from their pots. Each spend leaves the other pot and
        // what revenue still owes in the balance.
        locals.bbIn.asset.issuer = ID(
            _Q, _D, _O, _G, _E, _E, _E, _S,
            _K, _Y, _P, _A, _I, _C, _E, _C,
            _H, _E, _A, _H, _O, _X, _P, _U,
            _L, _E, _O, _A, _D, _T, _K, _G,
            _E, _J, _H, _A, _V, _Y, _P, _F,
            _K, _H, _L, _E, _W, _G, _X, _X,
            _Z, _Q, _U, _G, _I, _G, _M, _B
        );
        locals.bbIn.asset.assetName = QPOOL_QDOGE_ASSET_NAME;
        locals.bbIn.pot = state.get().qdogeBuyPot;
        locals.bbIn.unburned = state.get().qdogeUnburned;
        locals.bbIn.keep = sadd(state.get().qpayBuyPot, state.get().revenueDeficit);
        locals.bbIn.refQu = state.get().qdogeRefQu;
        locals.bbIn.refAsset = state.get().qdogeRefAsset;
        locals.bbIn.refEpoch = state.get().qdogeRefEpoch;
        CALL(BuyAndBurnOnQswap, locals.bbIn, locals.bbOut);
        state.mut().qdogeRefQu = locals.bbOut.liveQu;
        state.mut().qdogeRefAsset = locals.bbOut.liveAsset;
        state.mut().qdogeRefEpoch = (locals.bbOut.liveQu > 0) ? (uint64)qpi.epoch() : 0;
        if (locals.bbOut.bought > 0)
        {
            state.mut().qdogeBuyPot = state.get().qdogeBuyPot - locals.bbOut.spent;
            state.mut().totalQdogeSpent = sadd(state.get().totalQdogeSpent, locals.bbOut.spent);
            state.mut().totalQdogeBought = sadd(state.get().totalQdogeBought, locals.bbOut.bought);
        }
        if (locals.bbOut.bought > 0 || locals.bbOut.burned > 0)
        {
            state.mut().qdogeUnburned = sadd(locals.bbIn.unburned, locals.bbOut.bought) - locals.bbOut.burned;
            state.mut().totalQdogeBurned = sadd(state.get().totalQdogeBurned, locals.bbOut.burned);
        }

        // QPAY token, issuer QPAYNOWSWZMGHFEAEVJXGZAVSHABAZDDBDIHTEBOPCOGHRGBCYCUZOHCVLXG.
        locals.bbIn.asset.issuer = ID(
            _Q, _P, _A, _Y, _N, _O, _W, _S,
            _W, _Z, _M, _G, _H, _F, _E, _A,
            _E, _V, _J, _X, _G, _Z, _A, _V,
            _S, _H, _A, _B, _A, _Z, _D, _D,
            _B, _D, _I, _H, _T, _E, _B, _O,
            _P, _C, _O, _G, _H, _R, _G, _B,
            _C, _Y, _C, _U, _Z, _O, _H, _C
        );
        locals.bbIn.asset.assetName = QPOOL_QPAY_ASSET_NAME;
        locals.bbIn.pot = state.get().qpayBuyPot;
        locals.bbIn.unburned = state.get().qpayUnburned;
        locals.bbIn.keep = sadd(state.get().qdogeBuyPot, state.get().revenueDeficit);
        locals.bbIn.refQu = state.get().qpayRefQu;
        locals.bbIn.refAsset = state.get().qpayRefAsset;
        locals.bbIn.refEpoch = state.get().qpayRefEpoch;
        CALL(BuyAndBurnOnQswap, locals.bbIn, locals.bbOut);
        state.mut().qpayRefQu = locals.bbOut.liveQu;
        state.mut().qpayRefAsset = locals.bbOut.liveAsset;
        state.mut().qpayRefEpoch = (locals.bbOut.liveQu > 0) ? (uint64)qpi.epoch() : 0;
        if (locals.bbOut.bought > 0)
        {
            state.mut().qpayBuyPot = state.get().qpayBuyPot - locals.bbOut.spent;
            state.mut().totalQpaySpent = sadd(state.get().totalQpaySpent, locals.bbOut.spent);
            state.mut().totalQpayBought = sadd(state.get().totalQpayBought, locals.bbOut.bought);
        }
        if (locals.bbOut.bought > 0 || locals.bbOut.burned > 0)
        {
            state.mut().qpayUnburned = sadd(locals.bbIn.unburned, locals.bbOut.bought) - locals.bbOut.burned;
            state.mut().totalQpayBurned = sadd(state.get().totalQpayBurned, locals.bbOut.burned);
        }

        // Remaining 2% and all rounding or failed-leg leftovers (never the QDOGE or QPAY pot) get burned.
        locals.burnCut = locals.amount - locals.distributed;
        if (locals.burnCut > 0 && locals.burnCut <= locals.contractBalance
            && qpi.burn((sint64)locals.burnCut) >= 0)
        {
            locals.distributed = sadd(locals.distributed, locals.burnCut);
            locals.contractBalance -= locals.burnCut;
            state.mut().totalBurned = sadd(state.get().totalBurned, locals.burnCut);
        }

        state.mut().pendingRevenue = state.get().pendingRevenue - locals.distributed;
    }

    // PRE hook on QX TransferShareManagementRights, first step of a deposit.
    // Refuses before shares get stuck undepositable later. For a token handed over by
    // its holder (not QPOOL's own moves), keyed like the deposit will be -- under the token's
    // accepted payer, else its issuer:
    //   - SOURCE_CONFLICT: that ledger is bound to another issuer's token of the same name;
    //   - CAPACITY: a new ledger won't fit (soft cap), or the payer's token list is full.
    // Contract shares (NULL_ID) need ReleaseManagedShares if refused here.
    // No POST hook -- deposit itself records whatever shares actually arrived.
    struct PRE_ACQUIRE_SHARES_locals
    {
        SourceKey key; SourceLedger led; uint64 found;
        ResolveDividendPayer_input rdIn; ResolveDividendPayer_output rdOut;
        PayerTokenNames list; uint64 i; uint64 listed;
    };
    PRE_ACQUIRE_SHARES_WITH_LOCALS()
    {
        output.allowTransfer = true;
        output.requestedFee = 0;
        if (input.asset.issuer != NULL_ID)
        {
            locals.key.source = input.asset.issuer;
            if (input.owner != SELF)
            {
                locals.rdIn.issuer = input.asset.issuer;
                locals.rdIn.assetName = input.asset.assetName;
                CALL(ResolveDividendPayer, locals.rdIn, locals.rdOut);
                if (locals.rdOut.payer != NULL_ID) locals.key.source = locals.rdOut.payer;
            }
            locals.key.kind = QPOOL_SOURCE_TOKEN;
            locals.key.assetName = input.asset.assetName;
            // QPOOL's own shares coming from QSWAP: only BuyAndBurnOnQswap asks for that, and burns them at
            // once, so they need no ledger (a full source table must not stop the burn).
            if (input.owner == SELF && input.otherContractIndex == QPOOL_QSWAP_CONTRACT_INDEX) return;
            locals.found = state.get().sources.get(locals.key, locals.led) ? 1 : 0;
            if (locals.found == 0 && state.get().sources.population() >= QPOOL_SOURCE_SOFT_CAP)
            {
                output.allowTransfer = false;
                return;
            }
            if (input.owner == SELF) return;
            if (locals.found != 0 && locals.led.issuer != input.asset.issuer)
            {
                output.allowTransfer = false;
                return;
            }
            if (state.get().payerAssetNames.get(locals.key.source, locals.list))
            {
                locals.listed = 0;
                for (locals.i = 0; locals.i < locals.list.count && locals.i < QPOOL_MAX_TOKENS_PER_PAYER; locals.i++)
                {
                    if (locals.list.names.get(locals.i) == input.asset.assetName) locals.listed = 1;
                }
                // Same rule as CheckSource: list full, or a contract payer that already pays another token.
                if (locals.listed == 0 && (locals.list.count >= QPOOL_MAX_TOKENS_PER_PAYER
                    || (locals.list.count > 0 && qpi.isContractId(locals.key.source))))
                {
                    output.allowTransfer = false;
                }
            }
        }
    }
};
