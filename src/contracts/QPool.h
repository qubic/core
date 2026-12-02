using namespace QPI;

// QPOOL -- vote-governed asset pooling.
//
// Users create a pool and contribute QU. The pool acquires dividend-paying
// assets by vote (QSWAP swap, QX bid order, or contract IPO bid) and disposes
// of them by vote (QSWAP swap or QX ask order). Every pool action is decided by
// a weighted vote of the members whose money is at stake; there is no admin
// that can move funds.
//
// OWNERSHIP MODEL -- per acquisition, not pool-wide
//   Contributions sit as `uncommitted` QU until a passed acquisition deploys
//   them. At that moment each contributor's share of the deployed QU is written
//   as their permanent `cost` in that holding. Later contributions therefore
//   fund only later acquisitions and never dilute an existing holding's
//   payouts. This sidesteps NAV valuation entirely: nothing has to be priced to
//   decide who is owed what.
//
//   `Holding.costBasis` is the ownership DENOMINATOR, never a valuation. It is
//   fixed for the life of the holding (an IPO holding's is fixed once SettleIpo
//   has returned the unspent budget). Shares may fall to zero through partial
//   sales without disturbing anyone's fraction.
//
// PAYOUTS -- one accumulator for dividends and sale proceeds
//   Both are QU arriving against a holding, so both advance the same
//   `payoutPerCostX64` accumulator. A member's entitlement is
//   cost * (payoutPerCostX64 - payoutDebtX64), claimed per holding. No loop
//   over members is ever needed to distribute.
//
// SECONDARY MARKET -- buy-outs
//   A member may offer all or part of a position in one holding at a price they
//   set; anyone may fill it. QU goes to the seller and the cost units transfer
//   to the buyer, so the asset itself is untouched -- the seat changes hands.
//   Exits are deliberately NOT vote-gated: requiring pool approval to leave
//   would let a majority trap a member.
//
// INTEGRATION CONSTRAINTS (verified against qpi_ipo_impl.h)
//   qpi.bidInIPO returns -1 if called while a contract callback is running, so
//   IPO bids can never fire from END_EPOCH. All execution is therefore done by
//   user procedures. bidInIPO also requires
//   SELF_INDEX < IPOContractIndex, so a pool can only bid on IPOs of contracts
//   deployed AFTER it, and only during constructionEpoch - 1.
//
// EXECUTION MODEL
//   Execute writes nothing until the venue call has succeeded, and measures
//   what happened from the contract's own balance and share count. QX orders
//   are immediate-or-cancel, so no QU or shares are ever left in the QX book
//   where the contract could not account for them. A failed call leaves the
//   proposal PASSED and every member's money untouched.
//
//   IPO refunds carry no identity, so only one IPO holding (contract-wide)
//   may have bids or an unsettled result at a time. Its refunds sit in an
//   escrow that belongs to it alone, and it is settled exactly once: by
//   SettleIpo, or at the latest in BEGIN_EPOCH right after the auction, so
//   the new contract's first dividends already find it settled.
//
//   Only a member who voted YES may execute a passed proposal, and only as a
//   user (not through another contract): an immediate-or-cancel order fills
//   what the market offers at that moment, so the people who want the trade
//   choose the moment. Expiring a lapsed proposal is open to anyone.
//
//   No procedure runs while Execute is calling QX, QSWAP or the IPO: another
//   contract paid during that call (a QX seller, an outbid IPO bidder) could
//   otherwise call back into QPOOL while Execute holds state it has read but
//   not yet written. Everything else pays out last, after its own writes.
//
//   Votes lock what backs them until the proposal is final (rejected,
//   executed or expired): uncommitted QU for buy votes, seats for sell votes.
//   A member may have QPOOL_MAX_LIVE_VOTES_PER_MEMBER such votes per pool, so
//   no pool can take more than its share of the vote records.
//
// KNOWN LIMITS (by design)
//   - Joining an open pool costs QPOOL_JOIN_FEE per address (by Contribute
//     or by buying a first seat), so a roster of 256 can still be filled by
//     someone willing to pay for it; use a permissioned pool where that
//     matters.
//   - Anyone may deposit into an open pool. Deposits can take at most
//     QPOOL_MAX_DEPOSITS_PER_POOL of its holding slots, so buys always keep
//     the rest.
//   - Holding slots are kept while members still have cost in them, so
//     QPOOL_MAX_HOLDINGS bounds the number of holdings over the contract's
//     life, not just at one time.
//   - Payouts are attributed by payer. An issuer with several assets pays
//     into one chain, split by share count across all of them. QU that QUtil
//     pays out (DistributeQuToShareholders, SendToMany) is attributed to the
//     transaction's originator, so it reaches the members when the issuer
//     runs the distribution. QPOOL cannot see which asset QUtil paid for:
//     if someone else runs it, the QU becomes revenue, or, if that someone
//     issued another asset QPOOL holds, goes to that issuer's holdings.
//   - A QX order is immediate-or-cancel: it fills what the book holds at the
//     voted price when a YES voter executes it, and any fill completes the
//     proposal.
//   - An IPO proposal must name the target's share asset correctly; members
//     must check it before voting. With a wrong name the holding gets no
//     shares at settlement (it can only take shares no other holding owns),
//     though the contract's dividends still reach the members.
//   - Governance is by cost-weighted majority. Members who hold a majority
//     of a holding's cost can vote to sell it at any price, including into
//     their own bid; members who abstain from a buy are charged for it pro
//     rata. Join pools whose majority you trust, vote NO on what you do not
//     want, or leave via the position market.
//   - Only one IPO holding can have money in an auction at a time. It keeps
//     that role while it holds a seat; a later IPO buy can take over only
//     once it has been outbid everywhere.
//   - Ownership records, holding slots linked to a payer and open offers are
//     lifetime capacities (offers do not expire; owners cancel them).

// ---- Capacities (powers of two where a HashMap needs it) ----
constexpr uint64 QPOOL_MAX_POOLS                 = 1024;
constexpr uint64 QPOOL_MAX_CONTRIBUTORS_PER_POOL = 256;
constexpr uint64 QPOOL_MAX_HOLDINGS              = 131072; // = MAX_POOLS * MAX_HOLDINGS_PER_POOL
constexpr uint64 QPOOL_MAX_HOLDINGS_PER_POOL     = 128;
// A live proposal is capped at one per (member, pool) pair (see Propose's
// own "one live proposal per member per pool" guard), so the number of
// proposals that could ever be simultaneously open is bounded by the number
// of (pool, member) pairs that can exist -- exactly QPOOL_MAX_CONTRIBUTIONS.
// Setting the cap any lower risks a busy, many-pool contract genuinely
// running out of proposal slots under legitimate concurrent load (not just
// reclaimable-by-waiting congestion); this ceiling makes that structurally
// impossible.
constexpr uint64 QPOOL_MAX_PROPOSALS             = 262144; // = MAX_CONTRIBUTIONS
constexpr uint64 QPOOL_MAX_CONTRIBUTIONS         = 262144; // (pool, member) records = MAX_POOLS * MAX_CONTRIBUTORS_PER_POOL
constexpr uint64 QPOOL_MAX_OWNERSHIP             = 524288; // (holding, member) records
constexpr uint64 QPOOL_MAX_OFFERS                = 32768;  // open position offers
constexpr uint64 QPOOL_MAX_SOURCES               = 16384;  // payout source -> holding
// Votes on proposals that are not final yet, per member and pool. Every voter
// has a (pool, member) record, so the vote map can never fill up and no pool
// can crowd another out of it.
constexpr uint64 QPOOL_MAX_LIVE_VOTES_PER_MEMBER = 4;
constexpr uint64 QPOOL_MAX_VOTES                 = 1048576; // = MAX_CONTRIBUTIONS * MAX_LIVE_VOTES_PER_MEMBER
// Admission entries per permissioned pool: one per possible roster seat, so
// the shared admission map can never fill up either.
constexpr uint64 QPOOL_MAX_ADMITTED_PER_POOL     = 256;
// Live deposited holdings per pool. Deposits need no vote, so they may take
// only part of the pool's holding slots; buys always keep the rest.
constexpr uint64 QPOOL_MAX_DEPOSITS_PER_POOL     = 32;
static_assert(QPOOL_MAX_VOTES == QPOOL_MAX_CONTRIBUTIONS * QPOOL_MAX_LIVE_VOTES_PER_MEMBER);
static_assert(QPOOL_MAX_POOLS * QPOOL_MAX_ADMITTED_PER_POOL <= QPOOL_MAX_CONTRIBUTIONS);
static_assert(QPOOL_MAX_DEPOSITS_PER_POOL < QPOOL_MAX_HOLDINGS_PER_POOL);
static_assert((QPOOL_MAX_VOTES & (QPOOL_MAX_VOTES - 1)) == 0);
static_assert((QPOOL_MAX_POOLS & (QPOOL_MAX_POOLS - 1)) == 0);
static_assert((QPOOL_MAX_HOLDINGS & (QPOOL_MAX_HOLDINGS - 1)) == 0);
static_assert((QPOOL_MAX_PROPOSALS & (QPOOL_MAX_PROPOSALS - 1)) == 0);
static_assert((QPOOL_MAX_CONTRIBUTIONS & (QPOOL_MAX_CONTRIBUTIONS - 1)) == 0);
static_assert((QPOOL_MAX_OWNERSHIP & (QPOOL_MAX_OWNERSHIP - 1)) == 0);
static_assert((QPOOL_MAX_OFFERS & (QPOOL_MAX_OFFERS - 1)) == 0);
static_assert((QPOOL_MAX_SOURCES & (QPOOL_MAX_SOURCES - 1)) == 0);
static_assert((QPOOL_MAX_CONTRIBUTORS_PER_POOL & (QPOOL_MAX_CONTRIBUTORS_PER_POOL - 1)) == 0);

// ---- Timing. TARGET_TICK_DURATION is 1000 ms, so 1 tick ~ 1 second.
constexpr uint64 QPOOL_TICKS_PER_HOUR   = 3600;
constexpr uint64 QPOOL_VOTE_WINDOW      = 72 * QPOOL_TICKS_PER_HOUR; // 3 days
// A passed proposal must be executed within this window or it expires, so a
// stale mandate cannot be fired months later at a very different price.
constexpr uint64 QPOOL_EXECUTE_WINDOW   = 48 * QPOOL_TICKS_PER_HOUR; // 2 days

// ---- Vote thresholds (permille of eligible weight) ----
constexpr uint64 QPOOL_QUORUM_PERMILLE  = 500; // 50% of eligible weight must vote
static_assert(QPOOL_QUORUM_PERMILLE <= 1000);

// ---- Fees ---------------------------------------------------------------
// 50M QU, ten times MSVAULT's 5M vault-registration fee: a pool can hold
// many members' funds, and creating one should be priced well above spam.
constexpr uint64 QPOOL_CREATE_POOL_FEE  = 50000000ULL;
// Charged once, the first time an address ever contributes to a GIVEN pool
// (becomes a new roster slot/voting member). A cheap top-up afterward is
// free -- this only prices becoming a NEW member, the same way
// QPOOL_CREATE_POOL_FEE prices becoming a new pool, so spinning up many
// identities just to flood a pool's roster isn't free.
constexpr uint64 QPOOL_JOIN_FEE         = 100000ULL;
// Charged per DepositHoldingAsset. A deposit takes a holding slot, a roster
// slot and a place in the issuer's payout chain, so it must not be free.
constexpr uint64 QPOOL_DEPOSIT_FEE      = 1000000ULL;
// Proposing is FREE. With a 1% management fee on payouts the contract already
// earns from pools that perform, so charging per proposal would double-dip and
// tax the governance the design depends on.
//
// Spam is held off structurally instead, the same way QPI's own ProposalVoting
// does it ("each proposer/computor can have one proposal at a time"): a member
// may have only ONE live proposal per pool. Without that, one member could fill
// all 256 slots and block governance for every pool.
constexpr uint64 QPOOL_PROPOSAL_FEE     = 0ULL;

// ---- Running (management) fee -------------------------------------------
// Charged as a share of every PAYOUT -- dividends and sale proceeds --
// skimmed before the payout accumulator advances. Members receive the rest.
//
// Deliberately NOT a flat per-epoch charge. MSVAULT does that, and when a vault
// cannot pay its 500,000 QU holding fee the vault is wiped: balance seized,
// owners cleared, and its own code notes assets get stuck needing "manual
// patches". Applied here that would destroy member-owned holdings over an
// unpaid fee. A percentage of payouts cannot fail: it is self-funding, never
// touches principal or committed capital, needs no per-member debit to keep
// sum(member.uncommitted) == pool.uncommittedTotal, and only earns when a pool
// actually earns.
constexpr uint64 QPOOL_MANAGEMENT_PERMILLE = 10; // 1.0% of each payout
// Also charged on position-market sales (BuyPosition): a seat changing
// hands is still revenue-generating activity for the pool, same category
// as a dividend or a sale back to the market -- taken off the ask price
// before the seller is paid, never off the buyer's side.
static_assert(QPOOL_MANAGEMENT_PERMILLE < 1000);

// ---- Revenue split to QPOOL's own 676 IPO shares ------------------------
// The burn share is not only tokenomics: qpi.burn credits the contract's
// execution fee reserve, which QPOOL needs to keep running.
constexpr uint64 QPOOL_REVENUE_SHAREHOLDER_PERMILLE = 800; // 80%
constexpr uint64 QPOOL_REVENUE_BURN_PERMILLE        = 200; // 20%
static_assert(QPOOL_REVENUE_SHAREHOLDER_PERMILLE + QPOOL_REVENUE_BURN_PERMILLE == 1000);
// Below this, integer division per 676 shares rounds to nothing, so carry over.
constexpr uint64 QPOOL_MIN_DISTRIBUTION = 676000ULL;
// Revenue END_EPOCH leaves undistributed. Moving shares to QX for a sale
// costs QX's transfer fee, paid from revenue, and a sale never moves shares
// unless revenue covers the fee, so this keeps sales possible right after a
// distribution.
constexpr uint64 QPOOL_OPERATING_RESERVE = 100000ULL;
// Used only if QX's Fees function cannot be read.
constexpr sint64 QPOOL_QX_TRANSFER_FEE  = 100LL;
// Dust floor: below this a contribution cannot be meaningfully split pro-rata.
constexpr uint64 QPOOL_MIN_CONTRIBUTION = 10000ULL;
// Mirrors QSWAP_ADDITIONAL_FEE (Qswap.h), a flat fee QSWAP keeps on every
// swap and refunds if the swap fails.
//   - Buy (SwapExactQuForAsset): taken out of the QU attached, so only
//     budget - fee is swapped.
//   - Sell (SwapExactAssetForQu): must be attached on top, out of QPOOL's own
//     balance, and the proceeds come back gross. The voted minimum for a
//     sell is NET of this fee.
constexpr sint64 QPOOL_QSWAP_FEE        = 100000LL;

// ---- Proposal kinds ----
constexpr uint64 QPOOL_KIND_BUY_QSWAP   = 1; // atomic swap QU -> asset
constexpr uint64 QPOOL_KIND_BUY_QX      = 2; // place QX bid order
constexpr uint64 QPOOL_KIND_BUY_IPO     = 3; // bid in a contract IPO
constexpr uint64 QPOOL_KIND_SELL_QSWAP  = 4; // atomic swap asset -> QU
constexpr uint64 QPOOL_KIND_SELL_QX     = 5; // place QX ask order

// ---- Proposal status ----
constexpr uint64 QPOOL_PROP_OPEN      = 0;
constexpr uint64 QPOOL_PROP_PASSED    = 1;
constexpr uint64 QPOOL_PROP_REJECTED  = 2;
constexpr uint64 QPOOL_PROP_EXECUTED  = 3;
constexpr uint64 QPOOL_PROP_EXPIRED   = 4;
constexpr uint64 QPOOL_PROP_FAILED    = 5;

// ---- External contracts ----
constexpr uint16 QPOOL_QX_CONTRACT_INDEX    = 1;
constexpr uint16 QPOOL_QUTIL_CONTRACT_INDEX = 4;
constexpr uint16 QPOOL_QSWAP_CONTRACT_INDEX = 13;
// Contract indices fit in 16 bits (share management uses uint16).
constexpr uint64 QPOOL_MAX_CONTRACT_INDEX   = 0xFFFF;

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
constexpr uint32 QPOOL_ERR_IPO_PRICE_TAKEN = 17; // no longer returned; code kept reserved
constexpr uint32 QPOOL_ERR_IPO_NOT_ACTIVE = 18;
constexpr uint32 QPOOL_ERR_ABOVE_CEILING = 19;
constexpr uint32 QPOOL_ERR_PROPOSAL_PENDING = 20;
constexpr uint32 QPOOL_ERR_NOT_ADMITTED = 21;
constexpr uint32 QPOOL_ERR_NOT_AUTHORIZED = 22;
constexpr uint32 QPOOL_ERR_IPO_BUSY = 23;      // another IPO holding is still unsettled
constexpr uint32 QPOOL_ERR_VOTE_LOCKED = 24;   // seats back an open sell vote
constexpr uint32 QPOOL_ERR_OFFER_CHANGED = 25; // the offer no longer matches what the buyer expected
constexpr uint32 QPOOL_ERR_BUSY = 26;          // called back while Execute is calling another contract
constexpr uint32 QPOOL_ERR_VOTE_LIMIT = 27;    // QPOOL_MAX_LIVE_VOTES_PER_MEMBER reached in this pool

struct QPOOL2 {};

struct QPOOL : public ContractBase
{
    struct Pool
    {
        id creator;
        uint64 poolName;
        uint64 uncommittedTotal; // QU contributed and not yet deployed
        uint64 committedTotal;   // lifetime QU deployed into holdings
        uint64 contributorCount;
        uint64 holdingCount;     // live holdings, listed in poolHoldings
        // 0 = open to anyone, 1 = permissioned (creator curates the member set).
        //
        // IMPORTANT: this is ACCESS CONTROL, not confidentiality. Every byte of
        // contract state is replicated to every node, so member addresses,
        // contributions and holdings are public whatever this is set to. A
        // "private" pool controls who may JOIN; it cannot hide who has joined.
        uint64 permissioned;
        // Reserved for a future zero-knowledge membership set: with the planned
        // BN254+Groth16 verifier in core, a member could prove inclusion in an
        // admitted set via a Merkle proof without revealing which member they
        // are. Held as a field NOW because changing StateData's size later
        // forces a state migration; reserving it costs one id and avoids that.
        // Zero means unused, and the explicit allowlist governs.
        id admissionRoot;
        uint64 active;
        uint64 admittedCount; // entries this pool holds in `admitted`
        uint64 depositCount;  // live deposited holdings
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
        // QU backing this member's buy votes that have not reached a final
        // status. WithdrawUncommitted may never take uncommitted below this,
        // so a member cannot vote with capital and then pull it out before the
        // proposal is executed. Released when the proposal is rejected,
        // executed or expires (_releaseVotes), not when it merely passes.
        uint64 lockedForVotes;
        // Proposal id + 1 of the last proposal this member opened in this
        // pool, 0 = none. Lets Propose enforce "one live proposal per member"
        // by looking at one slot instead of scanning all of them.
        uint64 liveProposal;
        // Votes this member has on proposals of this pool that are not final
        // yet (both kinds), capped at QPOOL_MAX_LIVE_VOTES_PER_MEMBER.
        uint64 liveVotes;
    };

    struct Holding
    {
        uint64 poolId;
        Asset asset;
        uint64 shares;            // shares currently held
        uint64 costBasis;         // ownership denominator: sum of every member's cost
        uint128 payoutPerCostX64; // dividends + sale proceeds per QU of cost
        uint64 totalPayouts;
        // 1 = the asset was DEPOSITED by a member rather than bought with
        // pooled QU. costBasis then means "seat units" declared by the
        // depositor, not QU spent, so it is excluded from pool.committedTotal.
        uint64 deposited;
        // Payout attribution. Every holding paid by the same payer (the asset
        // issuer, or the contract for IPO shares) is linked into one chain that
        // starts at payoutSources[payer]. QU from that payer is split across
        // the chain by shares held, so a holding earns exactly what its shares
        // earn no matter how many pools hold the same asset.
        id payer;                 // NULL_ID until linked
        uint64 nextSamePayer;     // holding id + 1 of the next holding in the chain, 0 = end
        uint64 ipoContractIndex;  // non-zero for an IPO-acquired holding
        uint64 pendingShares;     // IPO slots seated at the last reconciliation
        // IPO auctions are competitive: a bid that is outbid is refunded
        // immediately (TransferType::ipoBidRefund) and can be re-placed
        // higher. The budget is committed once; these track how much of it is
        // currently locked in the book versus free to re-bid.
        uint64 ipoMaxPrice;       // per-seat ceiling the vote funded (budget / quantity)
        uint64 ipoQuantity;       // seats sought
        uint64 ipoAtRisk;         // QU sent into bids and not yet seen refunded
        uint64 ipoAvailable;      // QU free to re-bid (refunded or unspent)
        uint64 ipoSettled;        // 1 once SettleIpo has run; it can run only once
        uint64 active;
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
        uint64 cost;            // this member's permanent share of costBasis
        uint128 payoutDebtX64;  // accumulator snapshot at last crystallisation
        uint64 claimable;       // crystallised QU owed
        // Sell votes cast with these seats that have not reached a final
        // status. Seats cannot be sold while this is non-zero, otherwise the
        // same units could vote again in the buyer's hands.
        uint64 voteLocks;
    };

    struct Proposal
    {
        uint64 poolId;
        uint64 kind;
        id proposer;
        Asset asset;
        uint64 quAmount;    // QU to deploy (buys) or min proceeds (sells)
        uint64 shares;      // shares to sell, IPO quantity, or QX share count
        uint64 price;       // QX limit price or IPO price per share
        uint64 holdingId;   // target holding for sells; target contract index for IPO buys
        uint64 yesWeight;
        uint64 noWeight;
        uint64 eligibleWeight; // weight snapshot when the vote opened
        uint64 openTick;
        uint64 passedTick;
        uint64 status;
        // 1 once a sell has moved shares to its venue. A proposal may move
        // shares only once, so two sells of one asset on different venues
        // cannot shuttle the shares back and forth at the contract's cost.
        uint64 moved;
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
    };

    struct VoteKey
    {
        id voter;
        uint64 proposalId;
        bool operator==(const VoteKey& o) const { return voter == o.voter && proposalId == o.proposalId; }
        bool operator!=(const VoteKey& o) const { return voter != o.voter || proposalId != o.proposalId; }
    };

    struct VoteChoice
    {
        uint64 weight;   // recorded at vote time; released by _releaseVotes
        uint64 approve;  // 1 = yes, 0 = no -- lets Execute skip a no-voter's pro-rata buy-in
    };

    struct StateData
    {
        Array<Pool, QPOOL_MAX_POOLS> pools;
        uint64 poolCount;

        // Flattened member roster: pool p owns [p*256, p*256+256). Everyone
        // who holds a seat in one of the pool's holdings is on it.
        Array<id, QPOOL_MAX_POOLS * QPOOL_MAX_CONTRIBUTORS_PER_POOL> members;
        // Flattened live-holding index: pool p owns [p*128, p*128+128).
        // Retired holdings are swap-removed, so the first holdingCount entries
        // are exactly the pool's live holdings.
        Array<uint64, QPOOL_MAX_POOLS * QPOOL_MAX_HOLDINGS_PER_POOL> poolHoldings;

        HashMap<ContribKey, Contribution, QPOOL_MAX_CONTRIBUTIONS> contributions;
        // (member, poolId) -> 1 for permissioned pools. Unused for open pools.
        HashMap<ContribKey, uint64, QPOOL_MAX_CONTRIBUTIONS> admitted;
        Array<Holding, QPOOL_MAX_HOLDINGS> holdings;
        uint64 holdingCount; // high-water mark of holding slots ever used
        HashMap<OwnKey, Ownership, QPOOL_MAX_OWNERSHIP> ownership;
        Array<Proposal, QPOOL_MAX_PROPOSALS> proposals;
        uint64 proposalCount;
        HashMap<VoteKey, VoteChoice, QPOOL_MAX_VOTES> votes;
        HashMap<OfferKey, Offer, QPOOL_MAX_OFFERS> offers;
        // Payer -> (holding id + 1) of the first holding in its chain; see
        // Holding::payer.
        HashMap<id, uint64, QPOOL_MAX_SOURCES> payoutSources;

        uint64 totalContributed;
        uint64 totalDeployed;
        uint64 totalPayoutsDistributed;
        // Lifetime QU that arrived from no known payer. It is credited to
        // revenue, so it is never stranded in the contract.
        uint64 globalUnattributed;
        // Refunds carry no IPO identity. Only one IPO holding may have bids or
        // an unsettled result at a time (activeIpoHolding), so everything
        // here belongs to that holding; ReconcileIpo and SettleIpo move it.
        uint64 ipoRefundEscrow;
        uint64 totalIpoRefunded;
        uint64 activeIpoHolding; // holding id + 1, 0 = none
        // 1 while Execute or RebidIpo is calling QX, QSWAP or the IPO. QU the
        // venues send back during the call is measured by Execute from the
        // balance change and must not also be routed as a payout, and every
        // procedure refuses to run (QPOOL_ERR_BUSY), so a contract paid during
        // the call cannot call back into QPOOL. Cleared at every epoch change
        // as a safety net; no call is ever in progress then.
        uint64 venueCallActive;
        uint64 proposalCursor;   // where the next free-slot search starts

        // ---- revenue ----
        uint64 pendingRevenue;              // collected, awaiting distribution
        uint64 totalRevenue;                // lifetime fees collected
        uint64 totalManagementFees;         // lifetime skimmed from payouts
        uint64 totalDistributedToShareholders;
        uint64 totalBurned;
    };

    // ======================== I/O structs ========================

    struct CreatePool_input { uint64 poolName; uint64 permissioned; };
    struct CreatePool_output { uint32 returnCode; uint64 poolId; };
    struct CreatePool_locals { Pool pool; uint64 i; };

    struct Contribute_input { uint64 poolId; };
    struct Contribute_output { uint32 returnCode; uint64 uncommitted; };
    struct Contribute_locals
    {
        Pool pool; ContribKey key; Contribution c; uint64 existed; uint64 amount; uint64 base;
        uint64 joinFee;
    };

    struct WithdrawUncommitted_input { uint64 poolId; uint64 amount; };
    struct WithdrawUncommitted_output { uint32 returnCode; uint64 withdrawn; };
    struct WithdrawUncommitted_locals { Pool pool; ContribKey key; Contribution c; uint64 available; };

    struct SetAdmission_input { uint64 poolId; id member; uint64 allowed; };
    struct SetAdmission_output { uint32 returnCode; };
    struct SetAdmission_locals { Pool pool; ContribKey key; };

    struct SetPermissioned_input { uint64 poolId; uint64 permissioned; };
    struct SetPermissioned_output { uint32 returnCode; };
    struct SetPermissioned_locals { Pool pool; };

    // ---- private procedures ----

    struct _releaseVotes_input { uint64 proposalId; };
    struct _releaseVotes_output { uint64 released; };
    struct _releaseVotes_locals
    {
        Proposal p; Pool pool; uint64 base; uint64 j; VoteKey vk; VoteChoice vc;
        ContribKey ck; Contribution c; OwnKey ok; Ownership own;
    };

    struct _retireHolding_input { uint64 holdingId; };
    struct _retireHolding_output { uint64 retired; };
    struct _retireHolding_locals { Holding h; Pool pool; uint64 hbase; uint64 i; uint64 last; };

    struct _linkPayer_input { uint64 holdingId; id payer; };
    struct _linkPayer_output { uint64 linked; };
    struct _linkPayer_locals { Holding h; uint64 head; };

    struct _reconcileIpo_input { uint64 holdingId; };
    struct _reconcileIpo_output { uint64 readable; uint64 seated; uint64 freed; };
    struct _reconcileIpo_locals { Holding h; uint64 i; uint64 seatedValue; sint64 price; };

    struct _claimedShares_input { Asset asset; uint64 excludeHolding; };
    struct _claimedShares_output { uint64 shares; };
    struct _claimedShares_locals { Holding h; uint64 hid; };

    // ---- governance ----

    struct Propose_input
    {
        uint64 poolId; uint64 kind; Asset asset;
        uint64 quAmount; uint64 shares; uint64 price; uint64 holdingId;
    };
    struct Propose_output { uint32 returnCode; uint64 proposalId; };
    struct Propose_locals
    {
        Pool pool; ContribKey key; Contribution c; Proposal p; Proposal prev; Holding h;
        uint64 i; uint64 slot; uint64 weight; uint64 slotStatus; uint128 orderValue;
        _releaseVotes_input relIn; _releaseVotes_output relOut;
    };

    struct Vote_input { uint64 proposalId; uint64 approve; };
    struct Vote_output { uint32 returnCode; uint64 weight; };
    struct Vote_locals
    {
        Proposal p; VoteKey vk; ContribKey ck; Contribution c;
        OwnKey ok; Ownership own; uint64 weight; VoteChoice vc;
    };

    struct Tally_input { uint64 proposalId; };
    struct Tally_output { uint32 returnCode; uint64 status; };
    struct Tally_locals
    {
        Proposal p; uint64 quorum; uint64 cast;
        _releaseVotes_input relIn; _releaseVotes_output relOut;
    };

    struct Execute_input { uint64 proposalId; };
    struct Execute_output { uint32 returnCode; uint64 holdingId; uint64 acquired; uint64 proceeds; };
    struct Execute_locals
    {
        Proposal p; Pool pool; Holding h; ContribKey ck; Contribution c;
        OwnKey ok; Ownership own; uint128 scaled;
        VoteKey vk; VoteChoice voteChoice;
        uint64 i; uint64 base; uint64 share; uint64 cost; uint64 assigned; uint64 costBasis;
        uint64 newHoldingId; uint64 hbase; uint64 orderShares; uint64 filled; uint64 lost;
        uint64 spent; uint64 acquired; uint64 sold; uint64 surplus; uint64 ipoCost;
        Entity ent; uint64 balBefore; uint64 balAfter; uint64 received; uint64 fee;
        sint64 rel; sint64 heldBefore; sint64 heldAfter; sint64 ipoResult; sint64 alreadyManaged;
        sint64 managedBySelf; uint64 minOut; uint64 moved;
        uint64 need; uint64 fromSelf; uint64 fromOther; uint64 moveFee; uint64 moveCost;
        id sourceId;
        QX::Fees_input feesIn; QX::Fees_output feesOut;
        QSWAP::SwapExactQuForAsset_input swapBuyIn; QSWAP::SwapExactQuForAsset_output swapBuyOut;
        QSWAP::SwapExactAssetForQu_input swapSellIn; QSWAP::SwapExactAssetForQu_output swapSellOut;
        QX::AddToBidOrder_input qxBidIn; QX::AddToBidOrder_output qxBidOut;
        QX::RemoveFromBidOrder_input qxBidCancelIn; QX::RemoveFromBidOrder_output qxBidCancelOut;
        QX::AddToAskOrder_input qxAskIn; QX::AddToAskOrder_output qxAskOut;
        QX::RemoveFromAskOrder_input qxAskCancelIn; QX::RemoveFromAskOrder_output qxAskCancelOut;
        // Named by which contract is CALLED (asked to hand shares over),
        // not by the destination -- e.g. xferToQswapIn is passed to QX's
        // own TransferShareManagementRights (QX currently holds the shares
        // and is asked to move them to QSWAP), so its type is QX's input.
        QX::TransferShareManagementRights_input xferToQswapIn;
        QX::TransferShareManagementRights_output xferToQswapOut;
        QSWAP::TransferShareManagementRights_input xferToQxIn;
        QSWAP::TransferShareManagementRights_output xferToQxOut;
        _releaseVotes_input relIn; _releaseVotes_output relOut;
        _retireHolding_input retIn; _retireHolding_output retOut;
        _linkPayer_input linkIn; _linkPayer_output linkOut;
        _reconcileIpo_input recIn; _reconcileIpo_output recOut;
    };

    struct ClaimPayout_input { uint64 holdingId; };
    struct ClaimPayout_output { uint32 returnCode; uint64 paid; };
    struct ClaimPayout_locals
    {
        Holding h; OwnKey ok; Ownership own; uint128 pending; uint64 owed;
    };

    struct OfferPosition_input { uint64 holdingId; uint64 costUnits; uint64 askPrice; };
    struct OfferPosition_output { uint32 returnCode; };
    struct OfferPosition_locals { OwnKey ok; Ownership own; OfferKey fk; Offer f; Holding h; };

    struct CancelOffer_input { uint64 holdingId; };
    struct CancelOffer_output { uint32 returnCode; };
    struct CancelOffer_locals { OfferKey fk; };

    // costUnits must equal the offer's: an offer can be replaced at any time,
    // so the buyer states what they expect to get. The invocation reward is
    // the most they will pay; the offer's askPrice is charged, plus
    // QPOOL_JOIN_FEE if the buyer is new to the pool.
    struct BuyPosition_input { uint64 holdingId; id seller; uint64 costUnits; };
    struct BuyPosition_output { uint32 returnCode; uint64 costUnitsBought; };
    struct BuyPosition_locals
    {
        Holding h; Pool pool; OfferKey fk; Offer f;
        OwnKey sellerKey; Ownership sellerOwn; OwnKey buyerKey; Ownership buyerOwn;
        uint128 pending; uint64 buyerExisted; uint64 i; uint64 base; uint64 onRoster;
        ContribKey admitKey; ContribKey ck; Contribution c; uint64 needRecord; uint64 fee;
        uint64 joinFee;
    };

    struct ReleaseShares_input { Asset asset; sint64 numberOfShares; uint32 newManagingContractIndex; };
    struct ReleaseShares_output { uint32 returnCode; sint64 transferredNumberOfShares; };
    struct ReleaseShares_locals { sint64 managed; sint64 fee; };

    struct RebidIpo_input { uint64 holdingId; uint64 price; uint64 quantity; };
    struct RebidIpo_output { uint32 returnCode; uint64 bidsRegistered; uint64 atRisk; uint64 available; };
    struct RebidIpo_locals
    {
        Holding h; OwnKey ok; Ownership own; uint64 cost; sint64 ipoResult;
        _reconcileIpo_input recIn; _reconcileIpo_output recOut;
    };

    struct DepositHoldingAsset_input
    {
        uint64 poolId; Asset asset; uint64 amount; uint64 seatUnits;
    };
    struct DepositHoldingAsset_output { uint32 returnCode; uint64 holdingId; };
    struct DepositHoldingAsset_locals
    {
        Pool pool; Holding h; OwnKey ok; Ownership own; ContribKey ck; Contribution c;
        uint64 i; uint64 base; uint64 hbase; uint64 newHoldingId; uint64 onRoster; uint64 needRecord;
        sint64 managed; sint64 xfer;
        _linkPayer_input linkIn; _linkPayer_output linkOut;
    };

    struct ReconcileIpo_input { uint64 holdingId; };
    struct ReconcileIpo_output
    {
        uint32 returnCode; uint64 seatedShares; uint64 atRisk; uint64 available; uint64 recovered;
    };
    struct ReconcileIpo_locals
    {
        Holding h; _reconcileIpo_input recIn; _reconcileIpo_output recOut;
    };

    struct _settleIpo_input { uint64 holdingId; };
    struct _settleIpo_output { uint32 returnCode; uint64 shares; uint64 returned; };
    struct _settleIpo_locals
    {
        Holding h; Pool pool; ContribKey ck; Contribution c; OwnKey ok; Ownership own;
        uint64 i; uint64 base; uint64 refundEach; uint64 returned; uint64 leftover; uint64 newBasis;
        sint64 held; uint64 isActive;
        _retireHolding_input retIn; _retireHolding_output retOut;
        _claimedShares_input claimIn; _claimedShares_output claimOut;
    };

    struct SettleIpo_input { uint64 holdingId; };
    struct SettleIpo_output { uint32 returnCode; uint64 shares; uint64 returnedToMembers; };
    struct SettleIpo_locals { _settleIpo_input in; _settleIpo_output out; };

    struct GetPool_input { uint64 poolId; };
    struct GetPool_output
    {
        uint32 found; id creator; uint64 poolName; uint64 uncommittedTotal;
        uint64 committedTotal; uint64 contributorCount; uint64 holdingCount;
        uint64 permissioned; uint64 admittedCount; uint64 depositCount;
    };
    struct GetPool_locals { Pool pool; };

    struct GetMember_input { uint64 poolId; id member; };
    struct GetMember_output
    {
        uint32 found; uint64 uncommitted; uint64 committed; uint64 lockedForVotes; uint64 liveVotes;
    };
    struct GetMember_locals { ContribKey key; Contribution c; };

    struct GetHolding_input { uint64 holdingId; };
    struct GetHolding_output
    {
        uint32 found; uint64 poolId; id issuer; uint64 assetName;
        uint64 shares; uint64 costBasis; uint64 totalPayouts;
        uint64 pendingShares; uint64 ipoContractIndex; uint64 active;
        uint64 ipoMaxPrice; uint64 ipoQuantity; uint64 ipoAtRisk; uint64 ipoAvailable;
        uint64 deposited; uint64 ipoSettled;
    };
    struct GetHolding_locals { Holding h; };

    struct GetPosition_input { uint64 holdingId; id member; };
    struct GetPosition_output
    {
        uint32 found; uint64 cost; uint64 costBasis; uint64 owed;
        uint64 offeredCostUnits; uint64 askPrice; uint64 voteLocks;
    };
    struct GetPosition_locals
    {
        Holding h; OwnKey ok; Ownership own; OfferKey fk; Offer f; uint128 pending;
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

    struct GetStats_input {};
    struct GetStats_output
    {
        uint64 poolCount; uint64 holdingCount; uint64 proposalCount;
        uint64 totalContributed; uint64 totalDeployed; uint64 totalPayoutsDistributed;
        uint64 globalUnattributed;
        uint64 ipoRefundEscrow; uint64 totalIpoRefunded;
        uint64 pendingRevenue; uint64 totalRevenue; uint64 totalManagementFees;
        uint64 totalDistributedToShareholders; uint64 totalBurned;
        uint64 activeIpoHolding;
    };

    // ======================== Functions ========================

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
        output.admittedCount = locals.pool.admittedCount;
        output.depositCount = locals.pool.depositCount;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetMember)
    {
        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        if (!state.get().contributions.get(locals.key, locals.c)) return;
        output.found = 1;
        output.uncommitted = locals.c.uncommitted;
        output.committed = locals.c.committed;
        output.lockedForVotes = locals.c.lockedForVotes;
        output.liveVotes = locals.c.liveVotes;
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
        output.ipoQuantity = locals.h.ipoQuantity;
        output.ipoAtRisk = locals.h.ipoAtRisk;
        output.ipoAvailable = locals.h.ipoAvailable;
        output.deposited = locals.h.deposited;
        output.ipoSettled = locals.h.ipoSettled;
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetPosition)
    {
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) return;
        locals.h = state.get().holdings.get(input.holdingId);
        output.costBasis = locals.h.costBasis;
        locals.ok.member = input.member;
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own)) return;
        output.found = 1;
        output.cost = locals.own.cost;
        output.voteLocks = locals.own.voteLocks;
        locals.pending = (uint128)locals.own.cost
            * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
        output.owed = sadd(locals.own.claimable, locals.pending.high);
        locals.fk.seller = input.member;
        locals.fk.holdingId = input.holdingId;
        if (state.get().offers.get(locals.fk, locals.f))
        {
            output.offeredCostUnits = locals.f.costUnits;
            output.askPrice = locals.f.askPrice;
        }
    }

    PUBLIC_FUNCTION_WITH_LOCALS(GetProposal)
    {
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) return;
        locals.p = state.get().proposals.get(input.proposalId);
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

    PUBLIC_FUNCTION(GetStats)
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
        output.activeIpoHolding = state.get().activeIpoHolding;
    }

    // ======================== Internal helpers ========================

    // A proposal has reached a final status (rejected, executed or expired):
    // undo every lock its votes placed and delete the vote records, so the
    // slot can be reused without stale votes. Bounded by the roster (<=256);
    // every voter is on the roster because voting needs a contribution record
    // (buys) or a seat (sells), and both put the member on it.
    PRIVATE_PROCEDURE_WITH_LOCALS(_releaseVotes)
    {
        output.released = 0;
        locals.p = state.get().proposals.get(input.proposalId);
        locals.pool = state.get().pools.get(locals.p.poolId);
        locals.base = locals.p.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        for (locals.j = 0; locals.j < locals.pool.contributorCount; locals.j++)
        {
            locals.vk.voter = state.get().members.get(locals.base + locals.j);
            locals.vk.proposalId = input.proposalId;
            if (!state.get().votes.get(locals.vk, locals.vc)) continue;
            locals.ck.member = locals.vk.voter;
            locals.ck.poolId = locals.p.poolId;
            if (state.get().contributions.get(locals.ck, locals.c))
            {
                if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
                {
                    locals.c.lockedForVotes = (locals.c.lockedForVotes > locals.vc.weight)
                        ? locals.c.lockedForVotes - locals.vc.weight : 0;
                }
                locals.c.liveVotes = (locals.c.liveVotes > 0) ? locals.c.liveVotes - 1 : 0;
                state.mut().contributions.set(locals.ck, locals.c);
            }
            if (locals.p.kind > QPOOL_KIND_BUY_IPO)
            {
                locals.ok.member = locals.vk.voter;
                locals.ok.holdingId = locals.p.holdingId;
                if (state.get().ownership.get(locals.ok, locals.own) && locals.own.voteLocks > 0)
                {
                    locals.own.voteLocks = locals.own.voteLocks - 1;
                    state.mut().ownership.set(locals.ok, locals.own);
                }
            }
            state.mut().votes.removeByKey(locals.vk);
            output.released = output.released + 1;
        }
    }

    // Take a holding off its pool's live list. The slot itself is kept while
    // members still have cost in it, so they can claim what it earned.
    PRIVATE_PROCEDURE_WITH_LOCALS(_retireHolding)
    {
        output.retired = 0;
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.active == 0) return;
        locals.h.active = 0;
        state.mut().holdings.set(input.holdingId, locals.h);

        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.hbase = locals.h.poolId * QPOOL_MAX_HOLDINGS_PER_POOL;
        for (locals.i = 0; locals.i < locals.pool.holdingCount; locals.i++)
        {
            if (state.get().poolHoldings.get(locals.hbase + locals.i) != input.holdingId) continue;
            locals.last = locals.pool.holdingCount - 1;
            state.mut().poolHoldings.set(locals.hbase + locals.i,
                state.get().poolHoldings.get(locals.hbase + locals.last));
            state.mut().poolHoldings.set(locals.hbase + locals.last, 0);
            locals.pool.holdingCount = locals.last;
            if (locals.h.deposited != 0 && locals.pool.depositCount > 0)
            {
                locals.pool.depositCount = locals.pool.depositCount - 1;
            }
            state.mut().pools.set(locals.h.poolId, locals.pool);
            output.retired = 1;
            return;
        }
    }

    // Put a holding at the head of its payer's chain. A linked slot is never
    // reused (see the slot search in Execute and DepositHoldingAsset),
    // so chains cannot form cycles.
    PRIVATE_PROCEDURE_WITH_LOCALS(_linkPayer)
    {
        output.linked = 0;
        if (input.payer == NULL_ID) return;
        locals.head = 0;
        if (!state.get().payoutSources.get(input.payer, locals.head)
            && state.get().payoutSources.population() >= QPOOL_MAX_SOURCES) return;
        if (state.mut().payoutSources.set(input.payer, input.holdingId + 1) == NULL_INDEX) return;
        locals.h = state.get().holdings.get(input.holdingId);
        locals.h.payer = input.payer;
        locals.h.nextSamePayer = locals.head;
        state.mut().holdings.set(input.holdingId, locals.h);
        output.linked = 1;
    }

    // Compare an IPO holding with the live order book. Only one IPO holding
    // can have bids at a time, so every slot this contract holds in the book
    // is that holding's, and every refund in the escrow is too. Whatever the
    // holding believes is at risk beyond the value still seated has been
    // refunded; move it from the escrow back to the re-bid budget.
    PRIVATE_PROCEDURE_WITH_LOCALS(_reconcileIpo)
    {
        output.readable = 0;
        output.seated = 0;
        output.freed = 0;
        locals.h = state.get().holdings.get(input.holdingId);
        // Negative = the contract is not in its IPO epoch, so the book is gone.
        if (qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, 0) < 0) return;
        output.readable = 1;
        locals.seatedValue = 0;
        for (locals.i = 0; locals.i < (uint64)NUMBER_OF_COMPUTORS; locals.i++)
        {
            if (qpi.ipoBidId((uint32)locals.h.ipoContractIndex, (uint32)locals.i) != SELF) continue;
            locals.price = qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, (uint32)locals.i);
            if (locals.price <= 0) continue;
            output.seated = output.seated + 1;
            locals.seatedValue = sadd(locals.seatedValue, (uint64)locals.price);
        }
        if (locals.h.ipoAtRisk > locals.seatedValue)
        {
            // Clamped, so a holding can never take refunds that did not arrive.
            output.freed = locals.h.ipoAtRisk - locals.seatedValue;
            if (output.freed > state.get().ipoRefundEscrow) output.freed = state.get().ipoRefundEscrow;
            state.mut().ipoRefundEscrow = state.get().ipoRefundEscrow - output.freed;
            locals.h.ipoAtRisk = locals.h.ipoAtRisk - output.freed;
            locals.h.ipoAvailable = sadd(locals.h.ipoAvailable, output.freed);
        }
        locals.h.pendingShares = output.seated;
        state.mut().holdings.set(input.holdingId, locals.h);
    }

    // Shares of an asset that live holdings other than `excludeHolding`
    // already account for. SettleIpo may only take what is left, so a vote
    // that names another contract's share asset cannot take over shares that
    // another holding owns. Runs once per IPO, so the full scan is affordable.
    PRIVATE_PROCEDURE_WITH_LOCALS(_claimedShares)
    {
        output.shares = 0;
        for (locals.hid = 0; locals.hid < state.get().holdingCount; locals.hid++)
        {
            if (locals.hid == input.excludeHolding) continue;
            locals.h = state.get().holdings.get(locals.hid);
            if (locals.h.active == 0) continue;
            if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0) continue;
            if (locals.h.asset.issuer != input.asset.issuer
                || locals.h.asset.assetName != input.asset.assetName) continue;
            output.shares = sadd(output.shares, locals.h.shares);
        }
    }

    // Close out an IPO holding once its auction is over. Runs once per
    // holding, from SettleIpo or from BEGIN_EPOCH.
    //
    // For the active holding, finishIPOs has by then seated the winners,
    // issued their shares and paid every winning slot the gap between its bid
    // and the clearing price; all of that, and every earlier outbid refund, is
    // in the escrow and belongs to this holding. The escrow and the unspent
    // budget go back to the members pro-rata, shrinking their cost in step, so
    // cost basis ends up equal to the QU really spent on shares. If nothing
    // was won everyone gets their money back and the holding is retired.
    PRIVATE_PROCEDURE_WITH_LOCALS(_settleIpo)
    {
        output.shares = 0;
        output.returned = 0;
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0 || locals.h.active == 0)
        {
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }
        locals.isActive = (state.get().activeIpoHolding == input.holdingId + 1) ? 1 : 0;
        if (locals.isActive != 0)
        {
            // While the book is readable the auction is still running.
            if (qpi.ipoBidPrice((uint32)locals.h.ipoContractIndex, 0) >= 0)
            {
                output.returnCode = QPOOL_ERR_WINDOW_OPEN; return;
            }
            // Every refund in the escrow is this holding's.
            locals.h.ipoAvailable = sadd(locals.h.ipoAvailable, state.get().ipoRefundEscrow);
            state.mut().ipoRefundEscrow = 0;
            // The shares won are what QPOOL holds of the asset beyond what
            // other holdings already own, and never more seats than were
            // sought.
            locals.held = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            locals.claimIn.asset = locals.h.asset;
            locals.claimIn.excludeHolding = input.holdingId;
            CALL(_claimedShares, locals.claimIn, locals.claimOut);
            locals.h.shares = (locals.held > 0 && (uint64)locals.held > locals.claimOut.shares)
                ? (uint64)locals.held - locals.claimOut.shares : 0;
            if (locals.h.shares > locals.h.ipoQuantity) locals.h.shares = locals.h.ipoQuantity;
        }
        else
        {
            // Parked by a later IPO buy (see Execute): it had no seat, no QU in
            // the book and no refund outstanding, and could not bid again, so
            // it won nothing and its whole budget is in ipoAvailable.
            if (locals.h.ipoAtRisk != 0)
            {
                output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
            }
            locals.h.shares = 0;
        }
        locals.h.ipoAtRisk = 0;
        locals.h.pendingShares = 0;
        locals.leftover = locals.h.ipoAvailable;

        locals.returned = 0;
        locals.newBasis = 0;
        locals.pool = state.get().pools.get(locals.h.poolId);
        locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
        {
            locals.ok.member = state.get().members.get(locals.base + locals.i);
            locals.ok.holdingId = input.holdingId;
            if (!state.get().ownership.get(locals.ok, locals.own)) continue;
            locals.refundEach = 0;
            if (locals.leftover > 0 && locals.own.cost > 0)
            {
                locals.refundEach = div((uint128)locals.own.cost * (uint128)locals.leftover,
                    (uint128)locals.h.costBasis).low;
                if (locals.refundEach > locals.own.cost) locals.refundEach = locals.own.cost;
            }
            if (locals.refundEach > 0)
            {
                locals.own.cost = locals.own.cost - locals.refundEach;
                locals.ck.member = locals.ok.member;
                locals.ck.poolId = locals.h.poolId;
                setMemory(locals.c, 0);
                state.get().contributions.get(locals.ck, locals.c);
                locals.c.uncommitted = sadd(locals.c.uncommitted, locals.refundEach);
                locals.c.committed = (locals.c.committed > locals.refundEach)
                    ? locals.c.committed - locals.refundEach : 0;
                state.mut().contributions.set(locals.ck, locals.c);
                locals.returned = sadd(locals.returned, locals.refundEach);
            }
            if (locals.own.cost == 0)
            {
                // Nothing left in this holding. No payout can have accrued yet
                // (POST_INCOMING_TRANSFER skips unsettled IPO holdings), so
                // nothing is lost.
                state.mut().ownership.removeByKey(locals.ok);
            }
            else
            {
                state.mut().ownership.set(locals.ok, locals.own);
                locals.newBasis = sadd(locals.newBasis, locals.own.cost);
            }
        }
        locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, locals.returned);
        locals.pool.committedTotal = (locals.pool.committedTotal > locals.returned)
            ? locals.pool.committedTotal - locals.returned : 0;
        state.mut().pools.set(locals.h.poolId, locals.pool);
        state.mut().totalDeployed = (state.get().totalDeployed > locals.returned)
            ? state.get().totalDeployed - locals.returned : 0;
        // Rounding dust (less than 1 QU per member) cannot be split; it is revenue.
        if (locals.leftover > locals.returned)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.leftover - locals.returned);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.leftover - locals.returned);
        }

        locals.h.ipoAvailable = 0;
        locals.h.costBasis = locals.newBasis;
        locals.h.ipoSettled = 1;
        state.mut().holdings.set(input.holdingId, locals.h);
        if (locals.isActive != 0) state.mut().activeIpoHolding = 0;

        // Already linked to the contract's id at Execute, so from now on it
        // takes its part of the dividends -- even with no shares found (a
        // wrong asset name in the vote), weighted by cost in that case.
        if (locals.h.costBasis == 0)
        {
            locals.retIn.holdingId = input.holdingId;
            CALL(_retireHolding, locals.retIn, locals.retOut);
        }

        output.shares = locals.h.shares;
        output.returned = locals.returned;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Pool membership ========================

    PUBLIC_PROCEDURE_WITH_LOCALS(CreatePool)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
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
        for (locals.i = 0; locals.i < QPOOL_MAX_POOLS; locals.i++)
        {
            if (state.get().pools.get(locals.i).active == 0) break;
        }
        if (locals.i >= QPOOL_MAX_POOLS)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }

        locals.pool = state.get().pools.get(locals.i);
        locals.pool.creator = qpi.invocator();
        locals.pool.poolName = input.poolName;
        locals.pool.uncommittedTotal = 0;
        locals.pool.committedTotal = 0;
        locals.pool.contributorCount = 0;
        locals.pool.holdingCount = 0;
        locals.pool.permissioned = input.permissioned;
        locals.pool.admissionRoot = NULL_ID;
        locals.pool.active = 1;
        locals.pool.admittedCount = 0;
        locals.pool.depositCount = 0;
        state.mut().pools.set(locals.i, locals.pool);
        state.mut().poolCount = state.get().poolCount + 1;

        // Fees accrue as revenue and are split to shareholders and burn at
        // END_EPOCH, rather than being burned outright here.
        state.mut().pendingRevenue = sadd(state.get().pendingRevenue, QPOOL_CREATE_POOL_FEE);
        state.mut().totalRevenue = sadd(state.get().totalRevenue, QPOOL_CREATE_POOL_FEE);

        output.poolId = locals.i;
        output.returnCode = QPOOL_OK;

        // Paid last: the invocator may be a contract that calls back in.
        if ((uint64)qpi.invocationReward() > QPOOL_CREATE_POOL_FEE)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - (sint64)QPOOL_CREATE_POOL_FEE);
        }
    }

    // Contribute QU. It stays withdrawable until a passed proposal deploys it.
    PUBLIC_PROCEDURE_WITH_LOCALS(Contribute)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (input.poolId >= QPOOL_MAX_POOLS)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        // Permissioned pool: only an admitted address may contribute. The
        // creator curates admission and counts as admitted.
        if (locals.pool.permissioned != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.key.member = qpi.invocator();
            locals.key.poolId = input.poolId;
            if (!state.get().admitted.contains(locals.key))
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }

        locals.key.member = qpi.invocator();
        locals.key.poolId = input.poolId;
        setMemory(locals.c, 0);
        locals.existed = state.get().contributions.get(locals.key, locals.c) ? 1 : 0;

        // First-time joiners also pay a flat, one-time join fee (see
        // QPOOL_JOIN_FEE) -- collected as pool revenue, same bucket as
        // QPOOL_CREATE_POOL_FEE. A repeat top-up from an existing member
        // pays none of this.
        locals.joinFee = (locals.existed == 0) ? QPOOL_JOIN_FEE : 0;
        if ((uint64)qpi.invocationReward() < locals.joinFee + QPOOL_MIN_CONTRIBUTION)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.amount = (uint64)qpi.invocationReward() - locals.joinFee;

        if (locals.existed == 0)
        {
            // Capacity checks BEFORE the QU is retained, so a full roster
            // refunds rather than swallowing the contribution.
            if (locals.pool.contributorCount >= QPOOL_MAX_CONTRIBUTORS_PER_POOL
                || state.get().contributions.population() >= QPOOL_MAX_CONTRIBUTIONS)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
        }
        locals.c.uncommitted = sadd(locals.c.uncommitted, locals.amount);
        if (state.mut().contributions.set(locals.key, locals.c) == NULL_INDEX)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        if (locals.existed == 0)
        {
            locals.base = input.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
            state.mut().members.set(locals.base + locals.pool.contributorCount, qpi.invocator());
            locals.pool.contributorCount = locals.pool.contributorCount + 1;
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.joinFee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.joinFee);
        }
        locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, locals.amount);
        state.mut().pools.set(input.poolId, locals.pool);
        state.mut().totalContributed = sadd(state.get().totalContributed, locals.amount);

        output.uncommitted = locals.c.uncommitted;
        output.returnCode = QPOOL_OK;
    }

    // Pull back QU that has not been deployed. Committed capital is not
    // withdrawable -- exit an active holding through the position market.
    PUBLIC_PROCEDURE_WITH_LOCALS(WithdrawUncommitted)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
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
        // Capital currently backing an open vote cannot be withdrawn until
        // that vote resolves via Tally -- see Contribution::lockedForVotes.
        locals.available = (locals.c.uncommitted > locals.c.lockedForVotes)
            ? locals.c.uncommitted - locals.c.lockedForVotes : 0;
        if (locals.available < input.amount)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }

        // Effects before the transfer.
        locals.c.uncommitted = locals.c.uncommitted - input.amount;
        state.mut().contributions.set(locals.key, locals.c);
        locals.pool.uncommittedTotal = (locals.pool.uncommittedTotal > input.amount)
            ? locals.pool.uncommittedTotal - input.amount : 0;
        state.mut().pools.set(input.poolId, locals.pool);

        if (qpi.transfer(qpi.invocator(), (sint64)input.amount) < 0)
        {
            // A contract that cannot receive right now (in a callback, in an
            // error state or destroyed) keeps its balance here. Re-read: the
            // failed transfer ran no callback, but stay safe.
            state.get().contributions.get(locals.key, locals.c);
            locals.c.uncommitted = sadd(locals.c.uncommitted, input.amount);
            state.mut().contributions.set(locals.key, locals.c);
            locals.pool = state.get().pools.get(input.poolId);
            locals.pool.uncommittedTotal = sadd(locals.pool.uncommittedTotal, input.amount);
            state.mut().pools.set(input.poolId, locals.pool);
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }
        output.withdrawn = input.amount;
        output.returnCode = QPOOL_OK;
    }

    // Curate a permissioned pool's member set. Creator only.
    //
    // Creator control is safe HERE specifically because of the per-acquisition
    // ownership model: a new member's contribution funds only later
    // acquisitions and can never touch an existing holding's cost basis. So
    // admitting someone cannot dilute anyone already in -- which would not be
    // true of a NAV-priced fund, where late entry at a stale price transfers
    // value from existing members.
    PUBLIC_PROCEDURE_WITH_LOCALS(SetAdmission)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.poolId >= QPOOL_MAX_POOLS || input.member == NULL_ID || input.allowed > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (locals.pool.permissioned == 0) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }

        locals.key.member = input.member;
        locals.key.poolId = input.poolId;
        if (input.allowed == 0)
        {
            // Revoking blocks FUTURE joining only. It cannot claw back seats
            // already owned -- those are the member's property and leave only
            // through the position market.
            if (state.get().admitted.contains(locals.key))
            {
                state.mut().admitted.removeByKey(locals.key);
                if (locals.pool.admittedCount > 0) locals.pool.admittedCount = locals.pool.admittedCount - 1;
                state.mut().pools.set(input.poolId, locals.pool);
            }
            output.returnCode = QPOOL_OK; return;
        }
        if (state.get().admitted.contains(locals.key))
        {
            output.returnCode = QPOOL_OK; return;
        }
        // One entry per possible roster seat and pool, so no creator can fill
        // the map that every permissioned pool shares.
        if (locals.pool.admittedCount >= QPOOL_MAX_ADMITTED_PER_POOL
            || state.get().admitted.population() >= QPOOL_MAX_CONTRIBUTIONS)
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

    // Toggle a pool between open and permissioned after creation. Creator only.
    //
    // Safe for the same reason SetAdmission is: the per-acquisition ownership
    // model means neither direction can touch an existing holding's cost
    // basis or claw back a seat -- this only ever gates FUTURE Contribute/
    // BuyPosition/DepositHoldingAsset calls, exactly like SetAdmission's own
    // admit/revoke. Existing seats and voting rights are untouched either way.
    //
    // Switching open -> permissioned does NOT retroactively admit existing
    // contributors -- none of them were ever added to `admitted` while the
    // pool was open, so every one of them is locked out of further
    // Contribute/BuyPosition/DepositHoldingAsset calls until the creator
    // explicitly SetAdmission's them, same as any other permissioned pool.
    // The creator always counts as admitted.
    //
    // Switching permissioned -> open does not clear `admitted` -- it simply
    // stops being consulted while permissioned == 0. If the pool is later
    // switched back to permissioned, that old list becomes active again as-is.
    PUBLIC_PROCEDURE_WITH_LOCALS(SetPermissioned)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.poolId >= QPOOL_MAX_POOLS || input.permissioned > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (qpi.invocator() != locals.pool.creator) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }

        locals.pool.permissioned = input.permissioned;
        state.mut().pools.set(input.poolId, locals.pool);
        output.returnCode = QPOOL_OK;
    }

    // ======================== Governance ========================

    // Open a proposal. Buy votes are weighted by uncommitted QU (the money that
    // would actually be spent); sell votes are weighted by cost basis in the
    // target holding (the people who own the thing being sold).
    PUBLIC_PROCEDURE_WITH_LOCALS(Propose)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        // Free: refund anything attached exactly once, before any check. No
        // path below may refund again.
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.poolId >= QPOOL_MAX_POOLS || input.kind < QPOOL_KIND_BUY_QSWAP
            || input.kind > QPOOL_KIND_SELL_QX)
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
        // One live proposal per member per pool: the spam guard that replaces
        // a fee. The member record points at their last proposal, so this is
        // one slot read instead of a scan of every slot.
        if (locals.c.liveProposal != 0)
        {
            locals.prev = state.get().proposals.get(locals.c.liveProposal - 1);
            if (locals.prev.kind != 0 && locals.prev.poolId == input.poolId
                && locals.prev.proposer == qpi.invocator())
            {
                if (locals.prev.status == QPOOL_PROP_PASSED
                    && (uint64)qpi.tick() - locals.prev.passedTick > QPOOL_EXECUTE_WINDOW)
                {
                    // The mandate lapsed unexecuted: close it here.
                    locals.prev.status = QPOOL_PROP_EXPIRED;
                    state.mut().proposals.set(locals.c.liveProposal - 1, locals.prev);
                    locals.relIn.proposalId = locals.c.liveProposal - 1;
                    CALL(_releaseVotes, locals.relIn, locals.relOut);
                }
                else if (locals.prev.status == QPOOL_PROP_OPEN || locals.prev.status == QPOOL_PROP_PASSED)
                {
                    output.returnCode = QPOOL_ERR_PROPOSAL_PENDING; return;
                }
            }
        }

        // Per-kind validation.
        if (input.kind == QPOOL_KIND_BUY_QSWAP || input.kind == QPOOL_KIND_BUY_QX)
        {
            // `shares` is mandatory for both: it is the minimum shares out on a
            // QSWAP swap and the order size on QX. A zero min-out would let the
            // swap be sandwiched, so the vote must commit to a bound.
            if (input.quAmount == 0 || input.quAmount > locals.pool.uncommittedTotal
                || input.asset.issuer == NULL_ID || input.asset.assetName == 0
                || input.shares == 0)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // QSWAP keeps its flat fee out of the budget; a budget that does
            // not clear it can never buy anything.
            if (input.kind == QPOOL_KIND_BUY_QSWAP && input.quAmount <= (uint64)QPOOL_QSWAP_FEE)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            if (input.kind == QPOOL_KIND_BUY_QX)
            {
                // The order is exactly price x shares, and that is what the
                // vote funds. Anything else would leave QU the order can never
                // use, or an order the budget cannot cover.
                if (input.price == 0 || input.price >= (uint64)MAX_AMOUNT
                    || input.shares >= (uint64)MAX_AMOUNT)
                {
                    output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
                }
                locals.orderValue = (uint128)input.price * (uint128)input.shares;
                if (locals.orderValue.high != 0 || locals.orderValue.low != input.quAmount)
                {
                    output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
                }
            }
        }
        else if (input.kind == QPOOL_KIND_BUY_IPO)
        {
            // bidInIPO requires SELF_INDEX < IPOContractIndex, so a pool can
            // only bid on contracts registered AFTER it.
            //
            // The proposal must also carry the target's share-asset name in
            // asset.assetName (issuer NULL_ID, because contract shares are
            // protocol-issued). Contracts cannot read contractDescriptions --
            // it is defined after the contract includes precisely to keep it
            // out of reach -- so the name has to come from the vote, and
            // members must check it before voting.
            //
            // quAmount is the budget for `shares` seats; RebidIpo may raise the
            // bid up to quAmount / shares per seat without a fresh vote,
            // because an IPO auction moves faster than a vote can.
            // The index is bounded, so the contract that is bid on and the id
            // its dividends come from are built from the same value.
            if (input.shares == 0 || input.shares > (uint64)NUMBER_OF_COMPUTORS
                || input.price == 0
                || input.price > div((uint64)MAX_AMOUNT, (uint64)NUMBER_OF_COMPUTORS)
                || input.holdingId <= (uint64)SELF_INDEX
                || input.holdingId > QPOOL_MAX_CONTRACT_INDEX
                || input.asset.assetName == 0 || input.asset.issuer != NULL_ID
                || input.quAmount == 0 || input.quAmount > locals.pool.uncommittedTotal
                || input.price * input.shares > input.quAmount)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
        }
        else
        {
            // Sell: the holding must exist and belong to this pool.
            if (input.holdingId >= QPOOL_MAX_HOLDINGS)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            locals.h = state.get().holdings.get(input.holdingId);
            if (locals.h.active == 0 || locals.h.poolId != input.poolId)
            {
                output.returnCode = QPOOL_ERR_NOT_FOUND; return;
            }
            // An IPO holding's seats and cost are only final after SettleIpo.
            if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0)
            {
                output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
            }
            // For a sell, quAmount is the MINIMUM acceptable proceeds. Requiring
            // it to be non-zero stops a passed mandate being executed into a
            // sandwiched swap that returns almost nothing.
            if (input.shares == 0 || input.shares > locals.h.shares || input.quAmount == 0)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            // The minimum is what the members get after QSWAP's fee; the
            // swap is asked for that plus the fee.
            if (input.kind == QPOOL_KIND_SELL_QSWAP
                && input.quAmount >= (uint64)MAX_AMOUNT - (uint64)QPOOL_QSWAP_FEE)
            {
                output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
            }
            if (input.kind == QPOOL_KIND_SELL_QX)
            {
                if (input.price == 0 || input.price >= (uint64)MAX_AMOUNT)
                {
                    output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
                }
                locals.orderValue = (uint128)input.price * (uint128)input.shares;
                if (locals.orderValue.high != 0 || locals.orderValue.low >= (uint64)MAX_AMOUNT)
                {
                    output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
                }
            }
        }

        // Find a free slot: never used, or finished. The search starts where
        // the last one ended, so it normally stops at the first slot it reads.
        locals.slot = state.get().proposalCursor;
        for (locals.i = 0; locals.i < QPOOL_MAX_PROPOSALS; locals.i++)
        {
            if (state.get().proposals.get(locals.slot).kind == 0) break;
            locals.slotStatus = state.get().proposals.get(locals.slot).status;
            if (locals.slotStatus != QPOOL_PROP_OPEN && locals.slotStatus != QPOOL_PROP_PASSED) break;
            locals.slot = mod(locals.slot + 1, QPOOL_MAX_PROPOSALS);
        }
        if (locals.i >= QPOOL_MAX_PROPOSALS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // No stale votes can be keyed to a reused slot: every proposal reaches
        // its final status through _releaseVotes, which deletes them.

        // Eligible weight snapshot: whoever can vote on this kind.
        if (input.kind <= QPOOL_KIND_BUY_IPO)
        {
            locals.weight = locals.pool.uncommittedTotal;
        }
        else
        {
            locals.weight = locals.h.costBasis;
        }

        locals.p.poolId = input.poolId;
        locals.p.kind = input.kind;
        locals.p.proposer = qpi.invocator();
        locals.p.asset = input.asset;
        locals.p.quAmount = input.quAmount;
        locals.p.shares = input.shares;
        locals.p.price = input.price;
        locals.p.holdingId = input.holdingId;
        locals.p.yesWeight = 0;
        locals.p.noWeight = 0;
        locals.p.eligibleWeight = locals.weight;
        locals.p.openTick = qpi.tick();
        locals.p.passedTick = 0;
        locals.p.status = QPOOL_PROP_OPEN;
        locals.p.moved = 0;
        state.mut().proposals.set(locals.slot, locals.p);
        state.mut().proposalCount = state.get().proposalCount + 1;
        state.mut().proposalCursor = mod(locals.slot + 1, QPOOL_MAX_PROPOSALS);

        // Re-read: releasing a lapsed proposal above may have changed the record.
        state.get().contributions.get(locals.key, locals.c);
        locals.c.liveProposal = locals.slot + 1;
        state.mut().contributions.set(locals.key, locals.c);

        output.proposalId = locals.slot;
        output.returnCode = QPOOL_OK;
    }

    PUBLIC_PROCEDURE_WITH_LOCALS(Vote)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.proposalId >= QPOOL_MAX_PROPOSALS || input.approve > 1)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.p = state.get().proposals.get(input.proposalId);
        if (locals.p.kind == 0 || locals.p.status != QPOOL_PROP_OPEN)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        if ((uint64)qpi.tick() - locals.p.openTick > QPOOL_VOTE_WINDOW)
        {
            output.returnCode = QPOOL_ERR_WINDOW_CLOSED; return;
        }

        // Every voter has a member record in the pool (seat holders get one
        // with their first seat); it carries the live-vote count.
        locals.ck.member = qpi.invocator();
        locals.ck.poolId = locals.p.poolId;
        if (!state.get().contributions.get(locals.ck, locals.c))
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }
        // Weight depends on the kind: money at stake for buys, ownership of the
        // asset for sells.
        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            locals.weight = locals.c.uncommitted;
        }
        else
        {
            locals.ok.member = qpi.invocator();
            locals.ok.holdingId = locals.p.holdingId;
            if (!state.get().ownership.get(locals.ok, locals.own))
            {
                output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
            }
            locals.weight = locals.own.cost;
        }
        if (locals.weight == 0) { output.returnCode = QPOOL_ERR_NOT_MEMBER; return; }

        locals.vk.voter = qpi.invocator();
        locals.vk.proposalId = input.proposalId;
        if (state.get().votes.contains(locals.vk))
        {
            output.returnCode = QPOOL_ERR_ALREADY_VOTED; return;
        }
        // Each member's own allowance, so no pool can fill the vote map that
        // all pools share, and nobody can use up anyone else's allowance.
        if (locals.c.liveVotes >= QPOOL_MAX_LIVE_VOTES_PER_MEMBER)
        {
            output.returnCode = QPOOL_ERR_VOTE_LIMIT; return;
        }
        // Record approve/reject alongside the weight -- Execute uses this to
        // exclude a no-voter from being pro-rata'd into a buy they voted
        // against.
        locals.vc.weight = locals.weight;
        locals.vc.approve = input.approve;
        if (state.mut().votes.set(locals.vk, locals.vc) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }

        // Lock what backs the vote until the proposal reaches a final status
        // (see _releaseVotes). Buy votes lock capital so it cannot be voted
        // and then withdrawn before Execute spends it. Sell votes lock the
        // seats so they cannot be sold and vote a second time. Voting on
        // several open buy proposals with the same balance sums the locks;
        // that only ever over-blocks a withdrawal, never lets one through.
        locals.c.liveVotes = locals.c.liveVotes + 1;
        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            locals.c.lockedForVotes = sadd(locals.c.lockedForVotes, locals.weight);
        }
        state.mut().contributions.set(locals.ck, locals.c);
        if (locals.p.kind > QPOOL_KIND_BUY_IPO)
        {
            locals.own.voteLocks = locals.own.voteLocks + 1;
            state.mut().ownership.set(locals.ok, locals.own);
        }

        if (input.approve == 1) locals.p.yesWeight = sadd(locals.p.yesWeight, locals.weight);
        else locals.p.noWeight = sadd(locals.p.noWeight, locals.weight);
        state.mut().proposals.set(input.proposalId, locals.p);
        output.weight = locals.weight;
        output.returnCode = QPOOL_OK;
    }

    // Close the vote once its window expires. Permissionless.
    PUBLIC_PROCEDURE_WITH_LOCALS(Tally)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.p = state.get().proposals.get(input.proposalId);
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
        if (locals.cast < locals.quorum || locals.p.yesWeight <= locals.p.noWeight)
        {
            locals.p.status = QPOOL_PROP_REJECTED;
            state.mut().proposals.set(input.proposalId, locals.p);
            locals.relIn.proposalId = input.proposalId;
            CALL(_releaseVotes, locals.relIn, locals.relOut);
        }
        else
        {
            // Passed: the votes stay locked until Execute spends the money (or
            // sells the seats) or the mandate expires.
            locals.p.status = QPOOL_PROP_PASSED;
            locals.p.passedTick = qpi.tick();
            state.mut().proposals.set(input.proposalId, locals.p);
        }

        output.status = locals.p.status;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Execution ========================

    // Carry out a passed proposal. Any member who voted YES may fire it: QX
    // orders are immediate-or-cancel and fill what the market holds at that
    // moment, so the timing belongs to the people who want the trade, not to
    // whoever is fastest. Must run inside the execute window so a stale
    // mandate cannot be fired at a new price; once that has passed, anyone
    // may call it to close the proposal and release its votes.
    //
    // Users only, not other contracts: called from a contract's callback,
    // QX could not pay QPOOL for what it sells (transfers to contracts are
    // refused inside callbacks), and the shares would leave for nothing.
    //
    // Nothing is written until the venue call has succeeded. If the venue
    // fills nothing, Execute returns an error, the proposal stays PASSED and
    // the members' money stays exactly where it was, so the mandate can be
    // retried within its window.
    //
    // QX orders are immediate-or-cancel: whatever does not fill at once is
    // cancelled before Execute returns, so the pool never has QU or shares
    // sitting in the QX book where they could not be accounted for.
    //
    // IPO bids are executed here rather than in END_EPOCH because
    // qpi.bidInIPO refuses to run while a contract callback is active.
    PUBLIC_PROCEDURE_WITH_LOCALS(Execute)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (qpi.invocator() != qpi.originator()) { output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return; }
        if (input.proposalId >= QPOOL_MAX_PROPOSALS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.p = state.get().proposals.get(input.proposalId);
        if (locals.p.kind == 0 || locals.p.status != QPOOL_PROP_PASSED)
        {
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        if ((uint64)qpi.tick() - locals.p.passedTick > QPOOL_EXECUTE_WINDOW)
        {
            locals.p.status = QPOOL_PROP_EXPIRED;
            state.mut().proposals.set(input.proposalId, locals.p);
            locals.relIn.proposalId = input.proposalId;
            CALL(_releaseVotes, locals.relIn, locals.relOut);
            output.returnCode = QPOOL_ERR_WINDOW_CLOSED; return;
        }
        locals.vk.voter = qpi.invocator();
        locals.vk.proposalId = input.proposalId;
        if (!state.get().votes.get(locals.vk, locals.voteChoice) || locals.voteChoice.approve == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }
        locals.pool = state.get().pools.get(locals.p.poolId);
        if (locals.pool.active == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }

        // ---------------- BUY paths ----------------
        if (locals.p.kind <= QPOOL_KIND_BUY_IPO)
        {
            if (locals.p.quAmount > locals.pool.uncommittedTotal)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }

            // Pass 1: size every member's share of the budget, pro-rata to
            // uncommitted QU, without writing anything. A member who voted NO
            // is never forced into this buy; abstainers are.
            locals.base = locals.p.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
            locals.assigned = 0;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ck.member = state.get().members.get(locals.base + locals.i);
                locals.ck.poolId = locals.p.poolId;
                if (!state.get().contributions.get(locals.ck, locals.c)) continue;
                if (locals.c.uncommitted == 0) continue;
                locals.vk.voter = locals.ck.member;
                locals.vk.proposalId = input.proposalId;
                if (state.get().votes.get(locals.vk, locals.voteChoice) && locals.voteChoice.approve == 0) continue;
                locals.share = div((uint128)locals.c.uncommitted * (uint128)locals.p.quAmount,
                    (uint128)locals.pool.uncommittedTotal).low;
                if (locals.share > locals.c.uncommitted) locals.share = locals.c.uncommitted;
                locals.assigned = sadd(locals.assigned, locals.share);
            }
            if (locals.assigned == 0) { output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return; }

            // Every capacity limit is checked before the venue is called, so
            // nothing bought can end up without a holding to record it in.
            if (locals.pool.holdingCount >= QPOOL_MAX_HOLDINGS_PER_POOL
                || state.get().ownership.population() + locals.pool.contributorCount > QPOOL_MAX_OWNERSHIP)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            if (state.get().holdingCount < QPOOL_MAX_HOLDINGS)
            {
                locals.newHoldingId = state.get().holdingCount;
            }
            else
            {
                // All slots used once: reuse one nobody has a claim on.
                for (locals.newHoldingId = 0; locals.newHoldingId < QPOOL_MAX_HOLDINGS; locals.newHoldingId++)
                {
                    locals.h = state.get().holdings.get(locals.newHoldingId);
                    if (locals.h.costBasis == 0 && locals.h.active == 0 && locals.h.payer == NULL_ID) break;
                }
                if (locals.newHoldingId >= QPOOL_MAX_HOLDINGS)
                {
                    output.returnCode = QPOOL_ERR_CAPACITY; return;
                }
            }
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                locals.sourceId = id(locals.p.holdingId, 0, 0, 0);
            }
            else
            {
                locals.sourceId = locals.p.asset.issuer;
            }
            if (!state.get().payoutSources.contains(locals.sourceId)
                && state.get().payoutSources.population() >= QPOOL_MAX_SOURCES)
            {
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
            // Refunds carry no IPO identity, so only one IPO holding may have
            // money in an auction at a time. The current one keeps that role
            // while it still has a seat, QU in the book or refunds in the
            // escrow. Once it has none of these (outbid everywhere and
            // reconciled), it is parked: it can no longer bid and can be
            // settled at once, which returns its whole budget. Otherwise the
            // proposal stays PASSED and can run once the current one is done.
            if (locals.p.kind == QPOOL_KIND_BUY_IPO && state.get().activeIpoHolding != 0)
            {
                locals.recIn.holdingId = state.get().activeIpoHolding - 1;
                CALL(_reconcileIpo, locals.recIn, locals.recOut);
                locals.h = state.get().holdings.get(locals.recIn.holdingId);
                if (locals.recOut.readable == 0 || locals.recOut.seated != 0
                    || locals.h.ipoAtRisk != 0 || state.get().ipoRefundEscrow != 0)
                {
                    output.returnCode = QPOOL_ERR_IPO_BUSY; return;
                }
                // Parked only if this buy succeeds: the new holding replaces
                // it as activeIpoHolding below. Any failure before that
                // leaves it active.
            }
            qpi.getEntity(SELF, locals.ent);
            locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            if (locals.assigned > locals.balBefore)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            locals.heldBefore = qpi.numberOfShares(locals.p.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));

            // ---- the venue call ----
            locals.ipoResult = 0;
            locals.ipoCost = 0;
            if (locals.p.kind == QPOOL_KIND_BUY_QSWAP)
            {
                if (locals.assigned <= (uint64)QPOOL_QSWAP_FEE)
                {
                    output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
                }
                // The vote fixed a price: p.shares for (p.quAmount - fee) QU
                // swapped. If less is assigned (NO voters left out), the
                // minimum scales with it, rounded up, so the price never gets
                // worse than voted.
                locals.scaled = (uint128)locals.p.shares
                    * (uint128)(locals.assigned - (uint64)QPOOL_QSWAP_FEE);
                locals.minOut = div(locals.scaled + (uint128)(locals.p.quAmount - (uint64)QPOOL_QSWAP_FEE - 1),
                    (uint128)(locals.p.quAmount - (uint64)QPOOL_QSWAP_FEE)).low;
                locals.swapBuyIn.assetIssuer = locals.p.asset.issuer;
                locals.swapBuyIn.assetName = locals.p.asset.assetName;
                locals.swapBuyIn.assetAmountOutMin = (sint64)locals.minOut; // slippage bound
                state.mut().venueCallActive = 1;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, SwapExactQuForAsset,
                    locals.swapBuyIn, locals.swapBuyOut, (sint64)locals.assigned, swapErr);
                state.mut().venueCallActive = 0;
                if (swapErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
            }
            else if (locals.p.kind == QPOOL_KIND_BUY_QX)
            {
                // Bid only what the assigned money covers at the voted price.
                locals.orderShares = div(locals.assigned, locals.p.price);
                if (locals.orderShares > locals.p.shares) locals.orderShares = locals.p.shares;
                if (locals.orderShares == 0) { output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return; }
                locals.qxBidIn.issuer = locals.p.asset.issuer;
                locals.qxBidIn.assetName = locals.p.asset.assetName;
                locals.qxBidIn.price = (sint64)locals.p.price;
                locals.qxBidIn.numberOfShares = (sint64)locals.orderShares;
                state.mut().venueCallActive = 1;
                INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, AddToBidOrder,
                    locals.qxBidIn, locals.qxBidOut, (sint64)(locals.orderShares * locals.p.price), qxErr);
                if (qxErr == NoCallError && locals.qxBidOut.addedNumberOfShares > 0)
                {
                    // Immediate-or-cancel: take back whatever did not fill.
                    locals.heldAfter = qpi.numberOfShares(locals.p.asset,
                        AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                    locals.filled = (locals.heldAfter > locals.heldBefore)
                        ? (uint64)(locals.heldAfter - locals.heldBefore) : 0;
                    if (locals.filled < (uint64)locals.qxBidOut.addedNumberOfShares)
                    {
                        locals.qxBidCancelIn.issuer = locals.p.asset.issuer;
                        locals.qxBidCancelIn.assetName = locals.p.asset.assetName;
                        locals.qxBidCancelIn.price = (sint64)locals.p.price;
                        locals.qxBidCancelIn.numberOfShares = locals.qxBidOut.addedNumberOfShares - (sint64)locals.filled;
                        INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, RemoveFromBidOrder,
                            locals.qxBidCancelIn, locals.qxBidCancelOut, 0, qxCancelErr);
                    }
                }
                state.mut().venueCallActive = 0;
                if (qxErr != NoCallError) { output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return; }
            }
            else
            {
                // IPO bid. holdingId carries the target contract index, and the
                // asset is {NULL_ID, shareAssetName} from the proposal.
                locals.orderShares = div(locals.assigned, locals.p.price);
                if (locals.orderShares > locals.p.shares) locals.orderShares = locals.p.shares;
                if (locals.orderShares == 0) { output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return; }
                locals.ipoCost = locals.p.price * locals.orderShares;
                // Slots rejected outright are refunded into the escrow during
                // this call; _reconcileIpo below moves them back to the budget.
                // Outbid bidders are refunded during it too, and one of them
                // may be a contract that calls back in.
                state.mut().venueCallActive = 1;
                locals.ipoResult = qpi.bidInIPO((uint32)locals.p.holdingId,
                    (sint64)locals.p.price, (uint32)locals.orderShares);
                state.mut().venueCallActive = 0;
                if (locals.ipoResult < 0) { output.returnCode = QPOOL_ERR_IPO_REJECTED; return; }
            }

            // ---- what actually happened ----
            qpi.getEntity(SELF, locals.ent);
            locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.heldAfter = qpi.numberOfShares(locals.p.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            locals.acquired = (locals.heldAfter > locals.heldBefore)
                ? (uint64)(locals.heldAfter - locals.heldBefore) : 0;
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                // The whole budget is committed to the IPO position: what is not
                // in the book is its re-bid reserve, and SettleIpo hands back
                // whatever is left at the end.
                locals.spent = locals.assigned;
            }
            else
            {
                locals.spent = (locals.balBefore > locals.balAfter) ? locals.balBefore - locals.balAfter : 0;
                if (locals.acquired == 0 || locals.spent == 0)
                {
                    // The venue filled nothing and gave the QU back. Nothing
                    // was written; the mandate can be retried.
                    output.returnCode = QPOOL_ERR_EXTERNAL_CALL; return;
                }
                if (locals.spent > locals.assigned) locals.spent = locals.assigned;
            }

            // Pass 2: charge each member their share of what was really spent,
            // rounded up so the members together never pay less than the venue
            // took. The rounding surplus (at most 1 QU per member) is revenue.
            locals.costBasis = 0;
            for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
            {
                locals.ck.member = state.get().members.get(locals.base + locals.i);
                locals.ck.poolId = locals.p.poolId;
                if (!state.get().contributions.get(locals.ck, locals.c)) continue;
                if (locals.c.uncommitted == 0) continue;
                locals.vk.voter = locals.ck.member;
                locals.vk.proposalId = input.proposalId;
                if (state.get().votes.get(locals.vk, locals.voteChoice) && locals.voteChoice.approve == 0) continue;
                locals.share = div((uint128)locals.c.uncommitted * (uint128)locals.p.quAmount,
                    (uint128)locals.pool.uncommittedTotal).low;
                if (locals.share > locals.c.uncommitted) locals.share = locals.c.uncommitted;
                if (locals.share == 0) continue;
                locals.cost = div((uint128)locals.share * (uint128)locals.spent
                    + (uint128)(locals.assigned - 1), (uint128)locals.assigned).low;
                if (locals.cost > locals.share) locals.cost = locals.share;
                if (locals.cost == 0) continue;

                locals.c.uncommitted = locals.c.uncommitted - locals.cost;
                locals.c.committed = sadd(locals.c.committed, locals.cost);
                state.mut().contributions.set(locals.ck, locals.c);

                locals.ok.member = locals.ck.member;
                locals.ok.holdingId = locals.newHoldingId;
                setMemory(locals.own, 0);
                locals.own.cost = locals.cost;
                state.mut().ownership.set(locals.ok, locals.own);
                locals.costBasis = sadd(locals.costBasis, locals.cost);
            }
            locals.surplus = (locals.costBasis > locals.spent) ? locals.costBasis - locals.spent : 0;
            if (locals.surplus > 0)
            {
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.surplus);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.surplus);
            }

            setMemory(locals.h, 0);
            locals.h.poolId = locals.p.poolId;
            locals.h.asset = locals.p.asset;
            locals.h.costBasis = locals.costBasis;
            locals.h.payoutPerCostX64 = uint128(0, 0);
            locals.h.payer = NULL_ID;
            locals.h.active = 1;
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                locals.h.ipoContractIndex = locals.p.holdingId;
                locals.h.ipoQuantity = locals.orderShares;
                locals.h.ipoMaxPrice = div(locals.assigned, locals.orderShares);
                locals.h.ipoAtRisk = locals.ipoCost;
                locals.h.ipoAvailable = locals.assigned - locals.ipoCost;
                locals.h.pendingShares = (uint64)locals.ipoResult;
                output.acquired = (uint64)locals.ipoResult;
            }
            else
            {
                locals.h.shares = locals.acquired;
                output.acquired = locals.acquired;
            }
            state.mut().holdings.set(locals.newHoldingId, locals.h);
            if (locals.newHoldingId >= state.get().holdingCount)
            {
                state.mut().holdingCount = locals.newHoldingId + 1;
            }

            locals.hbase = locals.p.poolId * QPOOL_MAX_HOLDINGS_PER_POOL;
            state.mut().poolHoldings.set(locals.hbase + locals.pool.holdingCount, locals.newHoldingId);
            locals.pool.holdingCount = locals.pool.holdingCount + 1;
            locals.pool.uncommittedTotal = (locals.pool.uncommittedTotal > locals.costBasis)
                ? locals.pool.uncommittedTotal - locals.costBasis : 0;
            locals.pool.committedTotal = sadd(locals.pool.committedTotal, locals.costBasis);
            state.mut().pools.set(locals.p.poolId, locals.pool);
            state.mut().totalDeployed = sadd(state.get().totalDeployed, locals.costBasis);

            // Linked now, while the capacity checked above is still free. An
            // IPO holding is paid by the contract once it is built, but takes
            // no payouts until SettleIpo has fixed its shares and cost.
            locals.linkIn.holdingId = locals.newHoldingId;
            locals.linkIn.payer = locals.sourceId;
            CALL(_linkPayer, locals.linkIn, locals.linkOut);
            if (locals.p.kind == QPOOL_KIND_BUY_IPO)
            {
                state.mut().activeIpoHolding = locals.newHoldingId + 1;
                locals.recIn.holdingId = locals.newHoldingId;
                CALL(_reconcileIpo, locals.recIn, locals.recOut);
            }
            output.holdingId = locals.newHoldingId;
        }
        else
        {
            // ---------------- SELL paths ----------------
            locals.h = state.get().holdings.get(locals.p.holdingId);
            if (locals.h.active == 0 || locals.h.shares < locals.p.shares)
            {
                output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
            }
            // What QX charges to take over the management of shares. QSWAP
            // takes them over for free.
            locals.moveFee = 0;
            if (locals.p.kind == QPOOL_KIND_SELL_QX)
            {
                CALL_OTHER_CONTRACT_FUNCTION_E(QX, Fees, locals.feesIn, locals.feesOut, feesErr);
                locals.moveFee = (feesErr == NoCallError)
                    ? (uint64)locals.feesOut.transferFee : (uint64)QPOOL_QX_TRANSFER_FEE;
            }
            qpi.getEntity(SELF, locals.ent);
            locals.balBefore = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.heldBefore = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));

            // The venue can only trade shares it manages. QPOOL's shares of
            // one asset are fungible across holdings and may be spread over
            // QPOOL itself (deposits), QX (QX buys, IPO shares) and QSWAP, so
            // whatever the venue lacks is moved there: first from QPOOL's own
            // management, then from the other venue. A move into QX costs
            // its transfer fee, paid from revenue, so it needs revenue to
            // cover it, and a proposal moves shares only once -- two sells of
            // one asset on different venues cannot shuttle the shares back
            // and forth at the contract's cost. Retries that need no move
            // cost nothing.
            if (locals.p.kind == QPOOL_KIND_SELL_QSWAP)
            {
                locals.alreadyManaged = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QSWAP_CONTRACT_INDEX, false, false });
            }
            else
            {
                locals.alreadyManaged = qpi.numberOfShares(locals.h.asset,
                    AssetOwnershipSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false },
                    AssetPossessionSelect{ SELF, QPOOL_QX_CONTRACT_INDEX, false, false });
            }
            locals.managedBySelf = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect{ SELF, SELF_INDEX, false, false },
                AssetPossessionSelect{ SELF, SELF_INDEX, false, false });
            locals.need = (locals.alreadyManaged < (sint64)locals.p.shares)
                ? locals.p.shares - (uint64)locals.alreadyManaged : 0;
            locals.fromSelf = (locals.managedBySelf > 0) ? (uint64)locals.managedBySelf : 0;
            if (locals.fromSelf > locals.need) locals.fromSelf = locals.need;
            locals.fromOther = locals.need - locals.fromSelf;
            locals.moveCost = ((locals.fromSelf > 0) ? locals.moveFee : 0)
                + ((locals.fromOther > 0) ? locals.moveFee : 0);
            locals.moved = 1;
            if (locals.need > 0)
            {
                if (locals.p.moved != 0 || state.get().pendingRevenue < locals.moveCost)
                {
                    locals.moved = 0;
                }
                else
                {
                    locals.p.moved = 1;
                    state.mut().proposals.set(input.proposalId, locals.p);
                }
            }

            // Everything QX and QSWAP pay back during this section -- a
            // refunded fee, a failed swap's refund, sale proceeds -- is
            // measured from the balance change, so POST_INCOMING_TRANSFER
            // must not also book it.
            state.mut().venueCallActive = 1;
            if (locals.moved != 0 && locals.fromSelf > 0)
            {
                if (locals.p.kind == QPOOL_KIND_SELL_QSWAP)
                {
                    locals.rel = qpi.releaseShares(locals.h.asset, SELF, SELF, (sint64)locals.fromSelf,
                        QPOOL_QSWAP_CONTRACT_INDEX, QPOOL_QSWAP_CONTRACT_INDEX, (sint64)locals.moveFee);
                }
                else
                {
                    locals.rel = qpi.releaseShares(locals.h.asset, SELF, SELF, (sint64)locals.fromSelf,
                        QPOOL_QX_CONTRACT_INDEX, QPOOL_QX_CONTRACT_INDEX, (sint64)locals.moveFee);
                }
                if (locals.rel < 0) locals.moved = 0;
            }
            if (locals.moved != 0 && locals.fromOther > 0)
            {
                if (locals.p.kind == QPOOL_KIND_SELL_QSWAP)
                {
                    locals.xferToQswapIn.asset = locals.h.asset;
                    locals.xferToQswapIn.numberOfShares = (sint64)locals.fromOther;
                    locals.xferToQswapIn.newManagingContractIndex = QPOOL_QSWAP_CONTRACT_INDEX;
                    INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, TransferShareManagementRights,
                        locals.xferToQswapIn, locals.xferToQswapOut, 0, xferQswapErr);
                    if (xferQswapErr != NoCallError
                        || locals.xferToQswapOut.transferredNumberOfShares < (sint64)locals.fromOther)
                    {
                        locals.moved = 0;
                    }
                }
                else
                {
                    locals.xferToQxIn.asset = locals.h.asset;
                    locals.xferToQxIn.numberOfShares = (sint64)locals.fromOther;
                    locals.xferToQxIn.newManagingContractIndex = QPOOL_QX_CONTRACT_INDEX;
                    INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, TransferShareManagementRights,
                        locals.xferToQxIn, locals.xferToQxOut, (sint64)locals.moveFee, xferQxErr);
                    if (xferQxErr != NoCallError
                        || locals.xferToQxOut.transferredNumberOfShares < (sint64)locals.fromOther)
                    {
                        locals.moved = 0;
                    }
                }
            }
            if (locals.moved != 0)
            {
                if (locals.p.kind == QPOOL_KIND_SELL_QSWAP)
                {
                    locals.swapSellIn.assetIssuer = locals.h.asset.issuer;
                    locals.swapSellIn.assetName = locals.h.asset.assetName;
                    locals.swapSellIn.assetAmountIn = (sint64)locals.p.shares;
                    // The voted minimum is net of the fee QSWAP keeps.
                    locals.swapSellIn.quAmountOutMin = (sint64)locals.p.quAmount + QPOOL_QSWAP_FEE;
                    INVOKE_OTHER_CONTRACT_PROCEDURE_E(QSWAP, SwapExactAssetForQu,
                        locals.swapSellIn, locals.swapSellOut, QPOOL_QSWAP_FEE, sellErr);
                }
                else
                {
                    locals.qxAskIn.issuer = locals.h.asset.issuer;
                    locals.qxAskIn.assetName = locals.h.asset.assetName;
                    locals.qxAskIn.price = (sint64)locals.p.price;
                    locals.qxAskIn.numberOfShares = (sint64)locals.p.shares;
                    INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, AddToAskOrder,
                        locals.qxAskIn, locals.qxAskOut, 0, askErr);
                    if (askErr == NoCallError && locals.qxAskOut.addedNumberOfShares > 0)
                    {
                        // Immediate-or-cancel: withdraw whatever did not match.
                        locals.heldAfter = qpi.numberOfShares(locals.h.asset,
                            AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
                        locals.filled = (locals.heldBefore > locals.heldAfter)
                            ? (uint64)(locals.heldBefore - locals.heldAfter) : 0;
                        if (locals.filled < (uint64)locals.qxAskOut.addedNumberOfShares)
                        {
                            locals.qxAskCancelIn.issuer = locals.h.asset.issuer;
                            locals.qxAskCancelIn.assetName = locals.h.asset.assetName;
                            locals.qxAskCancelIn.price = (sint64)locals.p.price;
                            locals.qxAskCancelIn.numberOfShares = locals.qxAskOut.addedNumberOfShares - (sint64)locals.filled;
                            INVOKE_OTHER_CONTRACT_PROCEDURE_E(QX, RemoveFromAskOrder,
                                locals.qxAskCancelIn, locals.qxAskCancelOut, 0, askCancelErr);
                        }
                    }
                }
            }
            state.mut().venueCallActive = 0;

            qpi.getEntity(SELF, locals.ent);
            locals.balAfter = locals.ent.incomingAmount - locals.ent.outgoingAmount;
            locals.heldAfter = qpi.numberOfShares(locals.h.asset,
                AssetOwnershipSelect::byOwner(SELF), AssetPossessionSelect::byPossessor(SELF));
            locals.sold = (locals.heldBefore > locals.heldAfter)
                ? (uint64)(locals.heldBefore - locals.heldAfter) : 0;
            locals.received = (locals.balAfter > locals.balBefore) ? locals.balAfter - locals.balBefore : 0;
            // A move into QX costs its transfer fee. A sale pays it out of the
            // proceeds; if the balance went down overall (nothing sold, or a
            // sale too small to cover the fee), it is an operating cost of the
            // contract and comes out of revenue, which was checked above to
            // cover it, not out of anyone's capital.
            locals.lost = (locals.balBefore > locals.balAfter) ? locals.balBefore - locals.balAfter : 0;
            if (locals.lost > state.get().pendingRevenue) locals.lost = state.get().pendingRevenue;
            state.mut().pendingRevenue = state.get().pendingRevenue - locals.lost;
            if (locals.sold == 0)
            {
                // Nothing sold; the proposal stays PASSED.
                output.returnCode = (locals.moved == 0) ? QPOOL_ERR_TRANSFER_FAILED : QPOOL_ERR_EXTERNAL_CALL;
                return;
            }
            if (locals.sold > locals.h.shares) locals.sold = locals.h.shares;
            locals.h.shares = locals.h.shares - locals.sold;

            // Management fee first, then proceeds ride the SAME accumulator as
            // dividends. costBasis is untouched, so every member's fraction is
            // preserved.
            locals.fee = div((uint128)locals.received * (uint128)QPOOL_MANAGEMENT_PERMILLE,
                (uint128)1000ULL).low;
            locals.received = locals.received - locals.fee;
            if (locals.fee > 0)
            {
                state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.fee);
                state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.fee);
                state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
            }
            if (locals.received > 0)
            {
                locals.scaled.high = locals.received;
                locals.scaled.low = 0;
                locals.h.payoutPerCostX64 = locals.h.payoutPerCostX64
                    + div(locals.scaled, (uint128)locals.h.costBasis);
                locals.h.totalPayouts = sadd(locals.h.totalPayouts, locals.received);
                state.mut().totalPayoutsDistributed =
                    sadd(state.get().totalPayoutsDistributed, locals.received);
            }
            state.mut().holdings.set(locals.p.holdingId, locals.h);
            if (locals.h.shares == 0)
            {
                locals.retIn.holdingId = locals.p.holdingId;
                CALL(_retireHolding, locals.retIn, locals.retOut);
            }
            output.holdingId = locals.p.holdingId;
            output.proceeds = locals.received;
        }

        locals.p.status = QPOOL_PROP_EXECUTED;
        state.mut().proposals.set(input.proposalId, locals.p);
        locals.relIn.proposalId = input.proposalId;
        CALL(_releaseVotes, locals.relIn, locals.relOut);
        output.returnCode = QPOOL_OK;
    }

    // ======================== Payouts ========================

    // Claim this member's share of one holding's dividends and sale proceeds.
    PUBLIC_PROCEDURE_WITH_LOCALS(ClaimPayout)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own))
        {
            output.returnCode = QPOOL_ERR_NOT_MEMBER; return;
        }
        locals.pending = (uint128)locals.own.cost
            * (locals.h.payoutPerCostX64 - locals.own.payoutDebtX64);
        locals.owed = sadd(locals.own.claimable, locals.pending.high);
        if (locals.owed == 0) { output.returnCode = QPOOL_ERR_NOTHING_OWED; return; }

        // Effects before the transfer.
        locals.own.payoutDebtX64 = locals.h.payoutPerCostX64;
        locals.own.claimable = 0;
        state.mut().ownership.set(locals.ok, locals.own);

        if (qpi.transfer(qpi.invocator(), (sint64)locals.owed) < 0)
        {
            // A contract that cannot receive right now keeps its claim.
            state.get().ownership.get(locals.ok, locals.own);
            locals.own.claimable = sadd(locals.own.claimable, locals.owed);
            state.mut().ownership.set(locals.ok, locals.own);
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }
        output.paid = locals.owed;
        output.returnCode = QPOOL_OK;
    }

    // Place another bid for the pool's active IPO holding, without a new vote.
    // An IPO auction moves far faster than a 3-day vote, so the vote approves a
    // budget for a number of seats once, and the members who funded it may
    // defend the position inside that mandate:
    //   - only owners of the holding may call it,
    //   - the price per seat may not exceed budget / seats (ipoMaxPrice),
    //   - seats already in the book plus the new ones may not exceed the seats
    //     voted, and the cost must fit in the unspent budget.
    // Funds refunded by being outbid are reconciled back into the budget first.
    //
    // bidInIPO enforces the IPO epoch window itself, returning -1 outside it.
    PUBLIC_PROCEDURE_WITH_LOCALS(RebidIpo)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.price == 0 || input.quantity == 0
            || input.quantity > (uint64)NUMBER_OF_COMPUTORS)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        if (state.get().activeIpoHolding != input.holdingId + 1)
        {
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own) || locals.own.cost == 0)
        {
            output.returnCode = QPOOL_ERR_NOT_AUTHORIZED; return;
        }

        locals.recIn.holdingId = input.holdingId;
        CALL(_reconcileIpo, locals.recIn, locals.recOut);
        if (locals.recOut.readable == 0) { output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return; }
        locals.h = state.get().holdings.get(input.holdingId);

        if (input.price > locals.h.ipoMaxPrice) { output.returnCode = QPOOL_ERR_ABOVE_CEILING; return; }
        if (locals.recOut.seated + input.quantity > locals.h.ipoQuantity)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.cost = input.price * input.quantity; // price <= budget, quantity <= 676: no overflow
        if (locals.cost > locals.h.ipoAvailable)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }

        // Outbid bidders are refunded during the bid; one may be a contract
        // that calls back in.
        state.mut().venueCallActive = 1;
        locals.ipoResult = qpi.bidInIPO((uint32)locals.h.ipoContractIndex,
            (sint64)input.price, (uint32)input.quantity);
        state.mut().venueCallActive = 0;
        if (locals.ipoResult < 0) { output.returnCode = QPOOL_ERR_IPO_REJECTED; return; }

        locals.h = state.get().holdings.get(input.holdingId);
        locals.h.ipoAvailable = locals.h.ipoAvailable - locals.cost;
        locals.h.ipoAtRisk = sadd(locals.h.ipoAtRisk, locals.cost);
        state.mut().holdings.set(input.holdingId, locals.h);

        // The new bid may have pushed out one of this holding's own cheaper
        // slots, and slots that did not make the book were refunded at once.
        // Fold both back into the budget now, while the book is readable.
        CALL(_reconcileIpo, locals.recIn, locals.recOut);
        locals.h = state.get().holdings.get(input.holdingId);

        output.bidsRegistered = (uint64)locals.ipoResult;
        output.atRisk = locals.h.ipoAtRisk;
        output.available = locals.h.ipoAvailable;
        output.returnCode = QPOOL_OK;
    }

    // Reconcile the active IPO holding against the LIVE order book. Permissionless.
    //
    // Refunds arrive with no IPO identity, so they pool in ipoRefundEscrow, and
    // ground truth is read back here: qpi.ipoBidId and qpi.ipoBidPrice expose
    // all 676 slots. Because only one IPO holding can have bids at a time, every
    // slot this contract holds is that holding's. Anything no longer seated has
    // been refunded, so it moves from at-risk to available and can be re-bid.
    PUBLIC_PROCEDURE_WITH_LOCALS(ReconcileIpo)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        if (state.get().activeIpoHolding != input.holdingId + 1)
        {
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }
        locals.recIn.holdingId = input.holdingId;
        CALL(_reconcileIpo, locals.recIn, locals.recOut);
        if (locals.recOut.readable == 0)
        {
            // The IPO epoch is over: SettleIpo takes it from here.
            output.returnCode = QPOOL_ERR_IPO_NOT_ACTIVE; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        output.seatedShares = locals.recOut.seated;
        output.atRisk = locals.h.ipoAtRisk;
        output.available = locals.h.ipoAvailable;
        output.recovered = locals.recOut.freed;
        output.returnCode = QPOOL_OK;
    }

    // Close out an IPO holding once its auction is over (see _settleIpo).
    // Permissionless. BEGIN_EPOCH settles the active holding by itself right
    // after the auction; this is for parked holdings, or to settle earlier.
    PUBLIC_PROCEDURE_WITH_LOCALS(SettleIpo)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.holdingId >= QPOOL_MAX_HOLDINGS) { output.returnCode = QPOOL_ERR_INVALID_INPUT; return; }
        locals.in.holdingId = input.holdingId;
        CALL(_settleIpo, locals.in, locals.out);
        output.shares = locals.out.shares;
        output.returnedToMembers = locals.out.returned;
        output.returnCode = locals.out.returnCode;
    }

    // ======================== Syndication ========================

    // Deposit an asset you already own into a pool and receive 100% of the
    // resulting holding's seats. You may then sell any fraction of those seats
    // for QU via OfferPosition, and buyers share every future dividend on the
    // asset pro-rata -- without the pool ever having to buy anything.
    //
    // The shares must already sit under this contract's management (transfer
    // them with QX TransferShareManagementRights first), same as QTREAT and
    // IEscrow's general-asset deposits.
    //
    // `seatUnits` is the ownership denominator you are carving the holding into.
    // It is a free choice of granularity, not a valuation: pick 1,000,000 and
    // you can sell seats in millionths. No QU is committed, so this holding is
    // deliberately kept out of pool.committedTotal.
    //
    // Costs QPOOL_DEPOSIT_FEE, so holding and roster slots cannot be filled
    // for free, and a pool takes at most QPOOL_MAX_DEPOSITS_PER_POOL live
    // deposits, so deposits can never use up the slots its buys need.
    // Dividends from the issuer are split between every holding of
    // that issuer by shares held, so a small deposit earns only what its own
    // shares earn.
    PUBLIC_PROCEDURE_WITH_LOCALS(DepositHoldingAsset)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if ((uint64)qpi.invocationReward() < QPOOL_DEPOSIT_FEE)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }
        if (input.poolId >= QPOOL_MAX_POOLS || input.amount == 0 || input.seatUnits == 0
            || input.asset.issuer == NULL_ID || input.asset.assetName == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.pool = state.get().pools.get(input.poolId);
        if (locals.pool.active == 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NOT_FOUND; return;
        }
        if (locals.pool.permissioned != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.ck.member = qpi.invocator();
            locals.ck.poolId = input.poolId;
            if (!state.get().admitted.contains(locals.ck))
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }
        // Deposits need no vote, so they may take only part of the pool's
        // holding slots; buys always keep the rest.
        if (locals.pool.holdingCount >= QPOOL_MAX_HOLDINGS_PER_POOL
            || locals.pool.depositCount >= QPOOL_MAX_DEPOSITS_PER_POOL
            || state.get().ownership.population() >= QPOOL_MAX_OWNERSHIP)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // The depositor must be on the roster (every seat holder is), so check
        // there is room before anything moves.
        locals.base = input.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        locals.onRoster = 0;
        for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
        {
            if (state.get().members.get(locals.base + locals.i) == qpi.invocator()) locals.onRoster = 1;
        }
        locals.ck.member = qpi.invocator();
        locals.ck.poolId = input.poolId;
        locals.needRecord = state.get().contributions.contains(locals.ck) ? 0 : 1;
        if ((locals.onRoster == 0 && locals.pool.contributorCount >= QPOOL_MAX_CONTRIBUTORS_PER_POOL)
            || (locals.needRecord != 0 && state.get().contributions.population() >= QPOOL_MAX_CONTRIBUTIONS))
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        if (!state.get().payoutSources.contains(input.asset.issuer)
            && state.get().payoutSources.population() >= QPOOL_MAX_SOURCES)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        if (state.get().holdingCount < QPOOL_MAX_HOLDINGS)
        {
            locals.newHoldingId = state.get().holdingCount;
        }
        else
        {
            for (locals.newHoldingId = 0; locals.newHoldingId < QPOOL_MAX_HOLDINGS; locals.newHoldingId++)
            {
                locals.h = state.get().holdings.get(locals.newHoldingId);
                if (locals.h.costBasis == 0 && locals.h.active == 0 && locals.h.payer == NULL_ID) break;
            }
            if (locals.newHoldingId >= QPOOL_MAX_HOLDINGS)
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_CAPACITY; return;
            }
        }

        // The depositor must genuinely hold the shares under this contract's
        // management.
        locals.managed = qpi.numberOfShares(input.asset,
            AssetOwnershipSelect{ qpi.invocator(), SELF_INDEX, false, false },
            AssetPossessionSelect{ qpi.invocator(), SELF_INDEX, false, false });
        if (locals.managed < (sint64)input.amount)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        locals.xfer = qpi.transferShareOwnershipAndPossession(
            input.asset.assetName, input.asset.issuer,
            qpi.invocator(), qpi.invocator(), (sint64)input.amount, SELF);
        if (locals.xfer < 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }

        state.mut().pendingRevenue = sadd(state.get().pendingRevenue, QPOOL_DEPOSIT_FEE);
        state.mut().totalRevenue = sadd(state.get().totalRevenue, QPOOL_DEPOSIT_FEE);

        setMemory(locals.h, 0);
        locals.h.poolId = input.poolId;
        locals.h.asset = input.asset;
        locals.h.shares = input.amount;
        locals.h.costBasis = input.seatUnits;
        locals.h.payoutPerCostX64 = uint128(0, 0);
        locals.h.deposited = 1;
        locals.h.payer = NULL_ID;
        locals.h.active = 1;
        state.mut().holdings.set(locals.newHoldingId, locals.h);
        if (locals.newHoldingId >= state.get().holdingCount)
        {
            state.mut().holdingCount = locals.newHoldingId + 1;
        }

        // Depositor starts owning every seat.
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = locals.newHoldingId;
        setMemory(locals.own, 0);
        locals.own.cost = input.seatUnits;
        state.mut().ownership.set(locals.ok, locals.own);

        locals.hbase = input.poolId * QPOOL_MAX_HOLDINGS_PER_POOL;
        state.mut().poolHoldings.set(locals.hbase + locals.pool.holdingCount, locals.newHoldingId);
        locals.pool.holdingCount = locals.pool.holdingCount + 1;
        locals.pool.depositCount = locals.pool.depositCount + 1;

        // Put the depositor on the roster so they can propose and vote, and so
        // vote locks on their seats can be found and released.
        if (locals.onRoster == 0)
        {
            state.mut().members.set(locals.base + locals.pool.contributorCount, qpi.invocator());
            locals.pool.contributorCount = locals.pool.contributorCount + 1;
        }
        if (locals.needRecord != 0)
        {
            setMemory(locals.c, 0);
            state.mut().contributions.set(locals.ck, locals.c);
        }
        state.mut().pools.set(input.poolId, locals.pool);

        locals.linkIn.holdingId = locals.newHoldingId;
        locals.linkIn.payer = input.asset.issuer;
        CALL(_linkPayer, locals.linkIn, locals.linkOut);

        output.holdingId = locals.newHoldingId;
        output.returnCode = QPOOL_OK;

        // Paid last: the invocator may be a contract that calls back in.
        if ((uint64)qpi.invocationReward() > QPOOL_DEPOSIT_FEE)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - (sint64)QPOOL_DEPOSIT_FEE);
        }
    }

    // Move your own shares that sit under QPOOL's management to another
    // contract (normally QX), e.g. shares moved here and then not deposited,
    // or only partly. Only the caller's own shares can be moved; shares QPOOL
    // itself owns belong to holdings and never leave this way. The invocation
    // reward is offered as the fee the receiving contract may ask for; the
    // rest is refunded.
    PUBLIC_PROCEDURE_WITH_LOCALS(ReleaseShares)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (input.numberOfShares <= 0 || input.asset.assetName == 0
            || input.newManagingContractIndex == SELF_INDEX)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.managed = qpi.numberOfShares(input.asset,
            AssetOwnershipSelect{ qpi.invocator(), SELF_INDEX, false, false },
            AssetPossessionSelect{ qpi.invocator(), SELF_INDEX, false, false });
        if (locals.managed < input.numberOfShares)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        locals.fee = qpi.releaseShares(input.asset, qpi.invocator(), qpi.invocator(), input.numberOfShares,
            input.newManagingContractIndex, input.newManagingContractIndex, qpi.invocationReward());
        if (locals.fee < 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_TRANSFER_FAILED; return;
        }
        if (qpi.invocationReward() > locals.fee)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward() - locals.fee);
        }
        output.transferredNumberOfShares = input.numberOfShares;
        output.returnCode = QPOOL_OK;
    }

    // ======================== Position market (buy-outs) ========================

    // Offer part or all of a position for sale. Not vote-gated: a member's
    // position is their own property, and gating exit behind a vote would let a
    // majority trap them.
    PUBLIC_PROCEDURE_WITH_LOCALS(OfferPosition)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.costUnits == 0 || input.askPrice == 0)
        {
            output.returnCode = QPOOL_ERR_INVALID_INPUT; return;
        }
        locals.h = state.get().holdings.get(input.holdingId);
        if (locals.h.costBasis == 0) { output.returnCode = QPOOL_ERR_NOT_FOUND; return; }
        if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0)
        {
            // Cost units of an unsettled IPO holding still change at settlement.
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        locals.ok.member = qpi.invocator();
        locals.ok.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.ok, locals.own) || locals.own.cost < input.costUnits)
        {
            output.returnCode = QPOOL_ERR_INSUFFICIENT_BALANCE; return;
        }
        locals.fk.seller = qpi.invocator();
        locals.fk.holdingId = input.holdingId;
        if (!state.get().offers.contains(locals.fk)
            && state.get().offers.population() >= QPOOL_MAX_OFFERS)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        locals.f.costUnits = input.costUnits;
        locals.f.askPrice = input.askPrice;
        if (state.mut().offers.set(locals.fk, locals.f) == NULL_INDEX)
        {
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        output.returnCode = QPOOL_OK;
    }

    PUBLIC_PROCEDURE_WITH_LOCALS(CancelOffer)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
        locals.fk.seller = qpi.invocator();
        locals.fk.holdingId = input.holdingId;
        if (!state.get().offers.contains(locals.fk)) { output.returnCode = QPOOL_ERR_NO_OFFER; return; }
        state.mut().offers.removeByKey(locals.fk);
        output.returnCode = QPOOL_OK;
    }

    // Fill an offer: QU goes to the seller, cost units transfer to the buyer.
    // The asset never moves, so the pool's holdings are unchanged -- only the
    // seat changes hands. A buyer who was not previously a member joins, and
    // pays QPOOL_JOIN_FEE for it on top of the ask.
    PUBLIC_PROCEDURE_WITH_LOCALS(BuyPosition)
    {
        if (state.get().venueCallActive != 0)
        {
            if (qpi.invocationReward() > 0) qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_BUSY; return;
        }
        if (input.holdingId >= QPOOL_MAX_HOLDINGS || input.seller == NULL_ID
            || input.seller == qpi.invocator())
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
        if (locals.f.costUnits != input.costUnits)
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
        if (locals.h.ipoContractIndex != 0 && locals.h.ipoSettled == 0)
        {
            // Cost units of an unsettled IPO holding still change at settlement.
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_WRONG_STATUS; return;
        }
        // Without this, buying a seat would be a back door into a permissioned
        // pool: the buyer would gain ownership and voting weight having never
        // been admitted.
        locals.pool = state.get().pools.get(locals.h.poolId);
        if (locals.pool.permissioned != 0 && qpi.invocator() != locals.pool.creator)
        {
            locals.admitKey.member = qpi.invocator();
            locals.admitKey.poolId = locals.h.poolId;
            if (!state.get().admitted.contains(locals.admitKey))
            {
                qpi.transfer(qpi.invocator(), qpi.invocationReward());
                output.returnCode = QPOOL_ERR_NOT_ADMITTED; return;
            }
        }
        locals.sellerKey.member = input.seller;
        locals.sellerKey.holdingId = input.holdingId;
        if (!state.get().ownership.get(locals.sellerKey, locals.sellerOwn)
            || locals.sellerOwn.cost < locals.f.costUnits)
        {
            // Seller no longer holds what they offered; drop the stale offer.
            state.mut().offers.removeByKey(locals.fk);
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_NO_OFFER; return;
        }
        // Seats that back an open sell vote cannot change hands, otherwise the
        // buyer could vote with the same units again.
        if (locals.sellerOwn.voteLocks > 0)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_VOTE_LOCKED; return;
        }

        locals.buyerKey.member = qpi.invocator();
        locals.buyerKey.holdingId = input.holdingId;
        setMemory(locals.buyerOwn, 0);
        locals.buyerOwn.payoutDebtX64 = locals.h.payoutPerCostX64;
        locals.buyerExisted = state.get().ownership.get(locals.buyerKey, locals.buyerOwn) ? 1 : 0;
        if (locals.buyerExisted == 0 && state.get().ownership.population() >= QPOOL_MAX_OWNERSHIP)
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // Every seat holder is on the roster, so a new buyer needs room there.
        locals.base = locals.h.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL;
        locals.onRoster = 0;
        for (locals.i = 0; locals.i < locals.pool.contributorCount; locals.i++)
        {
            if (state.get().members.get(locals.base + locals.i) == qpi.invocator()) locals.onRoster = 1;
        }
        locals.ck.member = qpi.invocator();
        locals.ck.poolId = locals.h.poolId;
        locals.needRecord = state.get().contributions.contains(locals.ck) ? 0 : 1;
        if ((locals.onRoster == 0 && locals.pool.contributorCount >= QPOOL_MAX_CONTRIBUTORS_PER_POOL)
            || (locals.needRecord != 0 && state.get().contributions.population() >= QPOOL_MAX_CONTRIBUTIONS))
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_CAPACITY; return;
        }
        // A buyer new to the pool takes a roster seat, so they pay the same
        // join fee as joining by Contribute; otherwise one cheap seat split
        // over many addresses could fill a roster.
        locals.joinFee = (locals.onRoster == 0) ? QPOOL_JOIN_FEE : 0;
        if ((uint64)qpi.invocationReward() < sadd(locals.f.askPrice, locals.joinFee))
        {
            qpi.transfer(qpi.invocator(), qpi.invocationReward());
            output.returnCode = QPOOL_ERR_INSUFFICIENT_FEE; return;
        }

        // Crystallise BOTH sides against the current accumulator before moving
        // cost units, so the transfer cannot shift payouts already earned.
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
        state.mut().ownership.set(locals.sellerKey, locals.sellerOwn);
        state.mut().offers.removeByKey(locals.fk);

        // A buyer new to this pool joins the roster and gets a member record,
        // so they can propose, vote and have their vote locks released.
        if (locals.onRoster == 0)
        {
            state.mut().members.set(locals.base + locals.pool.contributorCount, qpi.invocator());
            locals.pool.contributorCount = locals.pool.contributorCount + 1;
            state.mut().pools.set(locals.h.poolId, locals.pool);
        }
        if (locals.needRecord != 0)
        {
            setMemory(locals.c, 0);
            state.mut().contributions.set(locals.ck, locals.c);
        }

        // Management fee off the ask price, same rate and bucket as a
        // dividend or a sale back to the market -- a seat changing hands is
        // revenue-generating activity too. Taken from the seller's proceeds,
        // never added on top of what the buyer pays.
        locals.fee = div((uint128)locals.f.askPrice * (uint128)QPOOL_MANAGEMENT_PERMILLE,
            (uint128)1000ULL).low;
        if (locals.fee > 0)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.fee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.fee);
            state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
        }
        if (locals.joinFee > 0)
        {
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, locals.joinFee);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, locals.joinFee);
        }
        output.costUnitsBought = locals.f.costUnits;
        output.returnCode = QPOOL_OK;

        // Payments last: buyer and seller may be contracts that call back in.
        if ((uint64)qpi.invocationReward() > locals.f.askPrice + locals.joinFee)
        {
            qpi.transfer(qpi.invocator(),
                qpi.invocationReward() - (sint64)(locals.f.askPrice + locals.joinFee));
        }
        if (qpi.transfer(input.seller, (sint64)(locals.f.askPrice - locals.fee)) < 0)
        {
            // A seller contract that cannot receive right now finds the
            // proceeds in its claim on this holding instead.
            state.get().ownership.get(locals.sellerKey, locals.sellerOwn);
            locals.sellerOwn.claimable = sadd(locals.sellerOwn.claimable, locals.f.askPrice - locals.fee);
            state.mut().ownership.set(locals.sellerKey, locals.sellerOwn);
        }
    }

    // ======================== Registration ========================

    REGISTER_USER_FUNCTIONS_AND_PROCEDURES()
    {
        REGISTER_USER_FUNCTION(GetPool, 1);
        REGISTER_USER_FUNCTION(GetMember, 2);
        REGISTER_USER_FUNCTION(GetHolding, 3);
        REGISTER_USER_FUNCTION(GetPosition, 4);
        REGISTER_USER_FUNCTION(GetProposal, 5);
        REGISTER_USER_FUNCTION(GetStats, 6);

        REGISTER_USER_PROCEDURE(CreatePool, 1);
        REGISTER_USER_PROCEDURE(Contribute, 2);
        REGISTER_USER_PROCEDURE(WithdrawUncommitted, 3);
        REGISTER_USER_PROCEDURE(Propose, 4);
        REGISTER_USER_PROCEDURE(Vote, 5);
        REGISTER_USER_PROCEDURE(Tally, 6);
        REGISTER_USER_PROCEDURE(Execute, 7);
        // 8 was ReconcileHolding: every venue call now settles inside Execute.
        REGISTER_USER_PROCEDURE(ClaimPayout, 9);
        REGISTER_USER_PROCEDURE(OfferPosition, 10);
        REGISTER_USER_PROCEDURE(CancelOffer, 11);
        REGISTER_USER_PROCEDURE(BuyPosition, 12);
        REGISTER_USER_PROCEDURE(RebidIpo, 13);
        REGISTER_USER_PROCEDURE(SettleIpo, 14);
        REGISTER_USER_PROCEDURE(ReconcileIpo, 15);
        REGISTER_USER_PROCEDURE(DepositHoldingAsset, 16);
        REGISTER_USER_PROCEDURE(SetAdmission, 17);
        REGISTER_USER_PROCEDURE(SetPermissioned, 18);
        REGISTER_USER_PROCEDURE(ReleaseShares, 19);
    }

    INITIALIZE()
    {
        // Nothing to seed: there is no admin, and every pool is created by a
        // user. Deliberately so -- no key in this contract can move member funds.
    }

    // Route incoming QU.
    //   - IPO refunds go to the escrow of the one active IPO holding.
    //   - QU that QX or QSWAP pay back while Execute is calling them is left
    //     alone: Execute measures it from the balance change.
    //   - QU from a known payer (an asset issuer, or a contract paying
    //     dividends on its shares) is split across every live holding in that
    //     payer's chain by shares held, after the management fee. A holding
    //     therefore earns exactly what its own shares earn, whoever registered
    //     first and however small any other holding is. QU paid out by QUtil
    //     counts as paid by the transaction's originator.
    //   - Anything else matches no holding and is credited to revenue, so it
    //     is distributed to QPOOL's shareholders instead of being stranded.
    struct POST_INCOMING_TRANSFER_locals
    {
        uint64 head; uint64 found; uint64 hid; Holding h; uint128 scaled;
        uint64 fee; uint64 net; uint64 totalShares; uint64 totalBasis; uint64 useBasis;
        uint64 totalWeight; uint64 weight; uint64 part; uint64 paid;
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

        // Outbid in an IPO, or the clearing-price refund after it. The refund
        // carries no IPO identity -- only this type, with sourceId NULL_ID --
        // which is why only one IPO holding may have bids at a time. It is
        // returned capital, not a distribution, so it never touches the
        // payout accumulator.
        if (input.type == TransferType::ipoBidRefund)
        {
            state.mut().ipoRefundEscrow = sadd(state.get().ipoRefundEscrow, (uint64)input.amount);
            state.mut().totalIpoRefunded = sadd(state.get().totalIpoRefunded, (uint64)input.amount);
            return;
        }

        if (state.get().venueCallActive != 0
            && (input.sourceId == id(QPOOL_QX_CONTRACT_INDEX, 0, 0, 0)
                || input.sourceId == id(QPOOL_QSWAP_CONTRACT_INDEX, 0, 0, 0)))
        {
            return;
        }

        // QUtil pays out from its own id (DistributeQuToShareholders,
        // SendToMany), which matches no payer. When the issuer runs it
        // themselves, the transaction's originator is the issuer, so the QU
        // goes to the issuer's chain. An originator is a user (or NULL_ID in
        // a system procedure), never a contract, so this cannot be confused
        // with a contract's dividends, and NULL_ID has no chain.
        locals.head = 0;
        locals.found = state.get().payoutSources.get(input.sourceId, locals.head) ? 1 : 0;
        if (locals.found == 0 && input.sourceId == id(QPOOL_QUTIL_CONTRACT_INDEX, 0, 0, 0))
        {
            locals.found = state.get().payoutSources.get(qpi.originator(), locals.head) ? 1 : 0;
        }

        // First pass over the payer's chain: what do the live holdings hold?
        locals.totalShares = 0;
        locals.totalBasis = 0;
        if (locals.found != 0)
        {
            locals.hid = locals.head;
            while (locals.hid != 0)
            {
                locals.h = state.get().holdings.get(locals.hid - 1);
                if (locals.h.active != 0 && locals.h.costBasis > 0
                    && (locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0))
                {
                    locals.totalShares = sadd(locals.totalShares, locals.h.shares);
                    locals.totalBasis = sadd(locals.totalBasis, locals.h.costBasis);
                }
                locals.hid = locals.h.nextSamePayer;
            }
        }
        if (locals.totalBasis == 0)
        {
            state.mut().globalUnattributed = sadd(state.get().globalUnattributed, (uint64)input.amount);
            state.mut().pendingRevenue = sadd(state.get().pendingRevenue, (uint64)input.amount);
            state.mut().totalRevenue = sadd(state.get().totalRevenue, (uint64)input.amount);
            return;
        }
        // Normally weighted by shares. Only if no live holding has a share
        // count (an IPO voted with the wrong asset name) fall back to cost.
        locals.useBasis = (locals.totalShares == 0) ? 1 : 0;
        locals.totalWeight = (locals.useBasis != 0) ? locals.totalBasis : locals.totalShares;

        // Management fee: skimmed BEFORE the accumulator advances, so members'
        // entitlements are computed on the net amount.
        locals.fee = div((uint128)(uint64)input.amount * (uint128)QPOOL_MANAGEMENT_PERMILLE,
            (uint128)1000ULL).low;
        locals.net = (uint64)input.amount - locals.fee;

        // Second pass: credit each holding its part.
        locals.paid = 0;
        locals.hid = locals.head;
        while (locals.hid != 0)
        {
            locals.h = state.get().holdings.get(locals.hid - 1);
            if (locals.h.active != 0 && locals.h.costBasis > 0
                && (locals.h.ipoContractIndex == 0 || locals.h.ipoSettled != 0))
            {
                locals.weight = (locals.useBasis != 0) ? locals.h.costBasis : locals.h.shares;
                locals.part = div((uint128)locals.net * (uint128)locals.weight,
                    (uint128)locals.totalWeight).low;
                if (locals.part > 0)
                {
                    locals.scaled.high = locals.part;
                    locals.scaled.low = 0;
                    locals.h.payoutPerCostX64 = locals.h.payoutPerCostX64
                        + div(locals.scaled, (uint128)locals.h.costBasis);
                    locals.h.totalPayouts = sadd(locals.h.totalPayouts, locals.part);
                    state.mut().holdings.set(locals.hid - 1, locals.h);
                    locals.paid = sadd(locals.paid, locals.part);
                }
            }
            locals.hid = locals.h.nextSamePayer;
        }
        state.mut().totalPayoutsDistributed = sadd(state.get().totalPayoutsDistributed, locals.paid);
        // Fee plus the rounding remainder of the split.
        state.mut().pendingRevenue = sadd(state.get().pendingRevenue, (uint64)input.amount - locals.paid);
        state.mut().totalRevenue = sadd(state.get().totalRevenue, (uint64)input.amount - locals.paid);
        state.mut().totalManagementFees = sadd(state.get().totalManagementFees, locals.fee);
    }

    // Settle the active IPO holding as soon as its auction is over. QPOOL's
    // BEGIN_EPOCH runs before that of the contract just built (contracts run
    // in index order, and an IPO target always has a higher index), so the
    // new contract's first dividends already find the holding settled and
    // reach its members instead of becoming revenue. While the auction is
    // still running, _settleIpo leaves everything as it is.
    struct BEGIN_EPOCH_locals { _settleIpo_input in; _settleIpo_output out; };
    BEGIN_EPOCH_WITH_LOCALS()
    {
        state.mut().venueCallActive = 0;
        if (state.get().activeIpoHolding != 0)
        {
            locals.in.holdingId = state.get().activeIpoHolding - 1;
            CALL(_settleIpo, locals.in, locals.out);
        }
    }

    // Split collected revenue to QPOOL's own 676 IPO shares and burn the rest.
    // Reserve / distribute / reconcile: only what actually leaves is deducted,
    // so integer remainders carry to the next epoch instead of being lost.
    // QPOOL_OPERATING_RESERVE stays behind for the venue fees of sales.
    struct END_EPOCH_locals
    {
        Entity ent; uint64 contractBalance; uint64 amount;
        uint64 shareholderCut; uint64 burnCut; uint64 perShare; uint64 paid; uint64 distributed;
    };
    END_EPOCH_WITH_LOCALS()
    {
        state.mut().venueCallActive = 0;
        state.mut().contributions.cleanupIfNeeded();
        state.mut().ownership.cleanupIfNeeded();
        state.mut().votes.cleanupIfNeeded();
        state.mut().offers.cleanupIfNeeded();
        state.mut().payoutSources.cleanupIfNeeded();
        state.mut().admitted.cleanupIfNeeded();

        if (state.get().pendingRevenue < QPOOL_MIN_DISTRIBUTION + QPOOL_OPERATING_RESERVE) return;

        qpi.getEntity(SELF, locals.ent);
        locals.contractBalance = locals.ent.incomingAmount - locals.ent.outgoingAmount;
        locals.amount = state.get().pendingRevenue - QPOOL_OPERATING_RESERVE;
        if (locals.amount > locals.contractBalance) locals.amount = locals.contractBalance;
        if (locals.amount == 0) return;

        locals.shareholderCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_SHAREHOLDER_PERMILLE,
            (uint128)1000ULL).low;
        locals.burnCut = div((uint128)locals.amount * (uint128)QPOOL_REVENUE_BURN_PERMILLE,
            (uint128)1000ULL).low;
        locals.distributed = 0;

        locals.perShare = div(locals.shareholderCut, (uint64)NUMBER_OF_COMPUTORS);
        if (locals.perShare > 0
            && locals.perShare * (uint64)NUMBER_OF_COMPUTORS <= locals.contractBalance
            && qpi.distributeDividends((sint64)locals.perShare))
        {
            locals.paid = locals.perShare * (uint64)NUMBER_OF_COMPUTORS;
            locals.distributed = sadd(locals.distributed, locals.paid);
            locals.contractBalance -= locals.paid;
            state.mut().totalDistributedToShareholders =
                sadd(state.get().totalDistributedToShareholders, locals.paid);
        }

        if (locals.burnCut > 0 && locals.burnCut <= locals.contractBalance
            && qpi.burn((sint64)locals.burnCut) >= 0)
        {
            locals.distributed = sadd(locals.distributed, locals.burnCut);
            locals.contractBalance -= locals.burnCut;
            state.mut().totalBurned = sadd(state.get().totalBurned, locals.burnCut);
        }

        state.mut().pendingRevenue = state.get().pendingRevenue - locals.distributed;
    }

    // Assets bought on QX arrive under this contract's management.
    PRE_ACQUIRE_SHARES()
    {
        output.allowTransfer = true;
        output.requestedFee = 0;
    }
};
