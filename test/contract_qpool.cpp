#define NO_UEFI

#include "contract_testing.h"

#include <map>
#include <random>
#include <string>
#include <vector>

// Pause contract logging for the whole binary (same rationale as
// contract_qtreat.cpp: the logging path does misaligned stores that abort under
// the clang test build's -fsanitize=alignment).
namespace
{
class QPoolLoggingEnv : public ::testing::Environment
{
public:
    void SetUp() override { __pauseLogMessage(); }
};
::testing::Environment* const qpoolLoggingEnv =
    ::testing::AddGlobalTestEnvironment(new QPoolLoggingEnv);
}

static const id CREATOR = id::randomValue();
static const id ALICE = id::randomValue();
static const id BOB = id::randomValue();
static const id CAROL = id::randomValue();
static const id DAVE = id::randomValue();
static const id OUTSIDER = id::randomValue();
static const id TOKEN_ISSUER = id::randomValue();

// A contract's own identity is id(contractIndex, 0, 0, 0).
static const id QPOOL_ID = id(QPOOL_CONTRACT_INDEX, 0, 0, 0);

static constexpr uint64 POOL_NAME = 1;
static constexpr uint64 TOKEN_NAME = 1413629259ULL; // "KOIN"

enum QPoolProcIds
{
    QP_CREATE_POOL = 1,
    QP_CONTRIBUTE = 2,
    QP_WITHDRAW = 3,
    QP_PROPOSE = 4,
    QP_VOTE = 5,
    QP_TALLY = 6,
    QP_EXECUTE = 7,
    // 8 is unused (was ReconcileHolding; venue calls now settle inside Execute)
    QP_CLAIM_PAYOUT = 9,
    QP_OFFER_POSITION = 10,
    QP_CANCEL_OFFER = 11,
    QP_BUY_POSITION = 12,
    QP_REBID_IPO = 13,
    QP_SETTLE_IPO = 14,
    QP_RECONCILE_IPO = 15,
    QP_DEPOSIT_ASSET = 16,
    QP_SET_ADMISSION = 17,
    QP_SET_PERMISSIONED = 18,
    QP_RELEASE_SHARES = 19,
};

enum QPoolFuncIds
{
    QP_GET_POOL = 1,
    QP_GET_MEMBER = 2,
    QP_GET_HOLDING = 3,
    QP_GET_POSITION = 4,
    QP_GET_PROPOSAL = 5,
    QP_GET_STATS = 6,
};

class ContractTestingQPool : protected ContractTesting
{
public:
    ContractTestingQPool()
    {
        initEmptySpectrum();
        initEmptyUniverse();
        system.epoch = contractDescriptions[QPOOL_CONTRACT_INDEX].constructionEpoch;
        INIT_CONTRACT(QPOOL);
        callSystemProcedure(QPOOL_CONTRACT_INDEX, INITIALIZE);

        __pauseLogMessage();
        increaseEnergy(CREATOR, 0);
        increaseEnergy(ALICE, 0);
        increaseEnergy(BOB, 0);
        increaseEnergy(CAROL, 0);
        increaseEnergy(DAVE, 0);
        increaseEnergy(OUTSIDER, 0);
        increaseEnergy(TOKEN_ISSUER, 0);
    }

    QPOOL::StateData* getState()
    {
        return (QPOOL::StateData*)contractStates[QPOOL_CONTRACT_INDEX];
    }

    void endEpoch() { callSystemProcedure(QPOOL_CONTRACT_INDEX, END_EPOCH); }
    void advanceTicks(uint64 n) { system.tick += (unsigned int)n; }

    // ---- procedures ----

    QPOOL::CreatePool_output createPool(const id& from, uint64 name, uint64 permissioned,
        uint64 fee = QPOOL_CREATE_POOL_FEE)
    {
        QPOOL::CreatePool_input input{ name, permissioned };
        QPOOL::CreatePool_output output;
        increaseEnergy(from, fee);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CREATE_POOL, input, output, from, fee);
        return output;
    }

    QPOOL::Contribute_output contribute(const id& from, uint64 poolId, uint64 amount)
    {
        QPOOL::Contribute_input input{ poolId };
        QPOOL::Contribute_output output;
        increaseEnergy(from, amount);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CONTRIBUTE, input, output, from, amount);
        return output;
    }

    QPOOL::WithdrawUncommitted_output withdraw(const id& from, uint64 poolId, uint64 amount)
    {
        QPOOL::WithdrawUncommitted_input input{ poolId, amount };
        QPOOL::WithdrawUncommitted_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_WITHDRAW, input, output, from, 0);
        return output;
    }

    QPOOL::Propose_output propose(const id& from, uint64 poolId, uint64 kind, const Asset& asset,
        uint64 quAmount, uint64 shares, uint64 price, uint64 holdingId)
    {
        QPOOL::Propose_input input{ poolId, kind, asset, quAmount, shares, price, holdingId };
        QPOOL::Propose_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_PROPOSE, input, output, from, 0);
        return output;
    }

    QPOOL::Vote_output vote(const id& from, uint64 proposalId, uint64 approve)
    {
        QPOOL::Vote_input input{ proposalId, approve };
        QPOOL::Vote_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_VOTE, input, output, from, 0);
        return output;
    }

    QPOOL::Tally_output tally(const id& from, uint64 proposalId)
    {
        QPOOL::Tally_input input{ proposalId };
        QPOOL::Tally_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_TALLY, input, output, from, 0);
        return output;
    }

    QPOOL::Execute_output execute(const id& from, uint64 proposalId)
    {
        QPOOL::Execute_input input{ proposalId };
        QPOOL::Execute_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_EXECUTE, input, output, from, 0);
        return output;
    }

    QPOOL::ClaimPayout_output claimPayout(const id& from, uint64 holdingId)
    {
        QPOOL::ClaimPayout_input input{ holdingId };
        QPOOL::ClaimPayout_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CLAIM_PAYOUT, input, output, from, 0);
        return output;
    }

    uint32 offerPosition(const id& from, uint64 holdingId, uint64 costUnits, uint64 askPrice)
    {
        QPOOL::OfferPosition_input input{ holdingId, costUnits, askPrice };
        QPOOL::OfferPosition_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_OFFER_POSITION, input, output, from, 0);
        return output.returnCode;
    }

    uint32 cancelOffer(const id& from, uint64 holdingId)
    {
        QPOOL::CancelOffer_input input{ holdingId };
        QPOOL::CancelOffer_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CANCEL_OFFER, input, output, from, 0);
        return output.returnCode;
    }

    // costUnits = 0: expect whatever the seller currently offers.
    QPOOL::BuyPosition_output buyPosition(const id& from, uint64 holdingId, const id& seller, uint64 pay,
        uint64 costUnits = 0)
    {
        if (costUnits == 0)
        {
            QPOOL::Offer f{ 0, 0 };
            getState()->offers.get(QPOOL::OfferKey{ seller, holdingId }, f);
            costUnits = f.costUnits;
        }
        QPOOL::BuyPosition_input input{ holdingId, seller, costUnits };
        QPOOL::BuyPosition_output output;
        increaseEnergy(from, pay);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_BUY_POSITION, input, output, from, pay);
        return output;
    }

    QPOOL::DepositHoldingAsset_output depositAsset(const id& from, uint64 poolId,
        const Asset& asset, uint64 amount, uint64 seatUnits, uint64 fee = QPOOL_DEPOSIT_FEE)
    {
        QPOOL::DepositHoldingAsset_input input{ poolId, asset, amount, seatUnits };
        QPOOL::DepositHoldingAsset_output output;
        increaseEnergy(from, fee);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_DEPOSIT_ASSET, input, output, from, fee);
        return output;
    }

    uint32 setAdmission(const id& from, uint64 poolId, const id& member, uint64 allowed)
    {
        QPOOL::SetAdmission_input input{ poolId, member, allowed };
        QPOOL::SetAdmission_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SET_ADMISSION, input, output, from, 0);
        return output.returnCode;
    }

    uint32 setPermissioned(const id& from, uint64 poolId, uint64 permissioned)
    {
        QPOOL::SetPermissioned_input input{ poolId, permissioned };
        QPOOL::SetPermissioned_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SET_PERMISSIONED, input, output, from, 0);
        return output.returnCode;
    }

    QPOOL::SettleIpo_output settleIpo(const id& from, uint64 holdingId)
    {
        QPOOL::SettleIpo_input input{ holdingId };
        QPOOL::SettleIpo_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SETTLE_IPO, input, output, from, 0);
        return output;
    }

    // ---- functions ----

    QPOOL::GetPool_output getPool(uint64 poolId)
    {
        QPOOL::GetPool_input input{ poolId };
        QPOOL::GetPool_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_POOL, input, output);
        return output;
    }

    QPOOL::GetMember_output getMember(uint64 poolId, const id& member)
    {
        QPOOL::GetMember_input input{ poolId, member };
        QPOOL::GetMember_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_MEMBER, input, output);
        return output;
    }

    QPOOL::GetHolding_output getHolding(uint64 holdingId)
    {
        QPOOL::GetHolding_input input{ holdingId };
        QPOOL::GetHolding_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_HOLDING, input, output);
        return output;
    }

    QPOOL::GetPosition_output getPosition(uint64 holdingId, const id& member)
    {
        QPOOL::GetPosition_input input{ holdingId, member };
        QPOOL::GetPosition_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_POSITION, input, output);
        return output;
    }

    QPOOL::GetProposal_output getProposal(uint64 proposalId)
    {
        QPOOL::GetProposal_input input{ proposalId };
        QPOOL::GetProposal_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_PROPOSAL, input, output);
        return output;
    }

    QPOOL::GetStats_output getStats()
    {
        QPOOL::GetStats_input input;
        QPOOL::GetStats_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_STATS, input, output);
        return output;
    }

    // ---- helpers ----

    Asset token() const { return Asset{ TOKEN_ISSUER, TOKEN_NAME }; }

    // Create an open pool with two contributors, 60/40.
    uint64 poolWith6040()
    {
        auto c = createPool(CREATOR, POOL_NAME, 0);
        EXPECT_EQ(c.returnCode, QPOOL_OK);
        // Both are first-time joins, so each attaches QPOOL_JOIN_FEE on top
        // of the 600000/400000 they actually want left as uncommitted.
        EXPECT_EQ(contribute(ALICE, c.poolId, 600000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
        EXPECT_EQ(contribute(BOB, c.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
        return c.poolId;
    }

    // Drive a proposal to PASSED with unanimous approval from both members.
    void passProposal(uint64 proposalId)
    {
        EXPECT_EQ(vote(ALICE, proposalId, 1).returnCode, QPOOL_OK);
        EXPECT_EQ(vote(BOB, proposalId, 1).returnCode, QPOOL_OK);
        advanceTicks(QPOOL_VOTE_WINDOW + 1);
        auto t = tally(CREATOR, proposalId);
        EXPECT_EQ(t.returnCode, QPOOL_OK);
        EXPECT_EQ(t.status, QPOOL_PROP_PASSED);
    }

    // Build a holding directly, bypassing the acquisition path, so payout and
    // seat-market behaviour can be tested without a live QSWAP pool.
    // cost is split 60/40 between Alice and Bob to mirror poolWith6040().
    uint64 fabricateHolding(uint64 poolId, uint64 costBasis)
    {
        // Holding embeds a uint128, which has no default constructor, so take a
        // copy of an untouched (zero-initialised) slot as the template.
        uint64 hid = getState()->holdingCount;
        QPOOL::Holding h = getState()->holdings.get(hid);
        h.poolId = poolId;
        h.asset = token();
        h.shares = 1000;
        h.costBasis = costBasis;
        h.active = 1;
        getState()->holdings.set(hid, h);
        getState()->holdingCount = hid + 1;

        QPOOL::OwnKey ok;
        QPOOL::Ownership own{ 0, uint128(0, 0), 0, 0 };
        own.cost = (costBasis * 60) / 100;
        ok.member = ALICE; ok.holdingId = hid;
        getState()->ownership.set(ok, own);
        own.cost = costBasis - ((costBasis * 60) / 100);
        ok.member = BOB;
        getState()->ownership.set(ok, own);

        // Mirror the deployment in pool + member accounting.
        auto p = getState()->pools.get(poolId);
        p.uncommittedTotal = (p.uncommittedTotal > costBasis) ? p.uncommittedTotal - costBasis : 0;
        p.committedTotal += costBasis;
        getState()->poolHoldings.set(poolId * QPOOL_MAX_HOLDINGS_PER_POOL + p.holdingCount, hid);
        p.holdingCount += 1;
        getState()->pools.set(poolId, p);
        return hid;
    }

    // Credit a payout against a holding the way a dividend would, including the
    // management fee skim, so claim maths can be asserted.
    void creditPayout(uint64 holdingId, uint64 amount)
    {
        auto h = getState()->holdings.get(holdingId);
        uint64 fee = (amount * QPOOL_MANAGEMENT_PERMILLE) / 1000;
        uint64 net = amount - fee;
        getState()->pendingRevenue += fee;
        getState()->totalRevenue += fee;
        getState()->totalManagementFees += fee;
        uint128 scaled(0, 0);
        scaled.high = net;
        scaled.low = 0;
        h.payoutPerCostX64 = h.payoutPerCostX64 + div(scaled, (uint128)h.costBasis);
        h.totalPayouts += net;
        getState()->holdings.set(holdingId, h);
        increaseEnergy(QPOOL_ID, amount);
    }
};

// ======================== Pool creation & membership ========================

TEST(TestQPool, CreatePoolChargesFeeAndValidates)
{
    ContractTestingQPool t;

    // Underpaying the registration fee is refused and refunded.
    sint64 before = getBalance(CREATOR);
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0, QPOOL_CREATE_POOL_FEE - 1).returnCode,
              QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(getBalance(CREATOR) - before, (sint64)(QPOOL_CREATE_POOL_FEE - 1));

    EXPECT_EQ(t.createPool(CREATOR, 0, 0).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 2).returnCode, QPOOL_ERR_INVALID_INPUT);

    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    EXPECT_EQ(c.poolId, 0ULL);

    auto p = t.getPool(0);
    EXPECT_EQ(p.found, 1u);
    EXPECT_EQ(p.creator, CREATOR);
    EXPECT_EQ(p.permissioned, 0ULL);

    // The fee becomes revenue rather than being burned outright.
    EXPECT_EQ(t.getStats().pendingRevenue, QPOOL_CREATE_POOL_FEE);
    EXPECT_EQ(t.getStats().totalRevenue, QPOOL_CREATE_POOL_FEE);
}

TEST(TestQPool, ContributeTracksUncommittedAndRoster)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    auto p = t.getPool(pid);
    EXPECT_EQ(p.uncommittedTotal, 1000000ULL);
    EXPECT_EQ(p.contributorCount, 2ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);

    // Topping up accumulates without adding a roster slot.
    EXPECT_EQ(t.contribute(ALICE, pid, 100000).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 700000ULL);
    EXPECT_EQ(t.getPool(pid).contributorCount, 2ULL);

    // Dust below the minimum is refused and refunded.
    sint64 before = getBalance(CAROL);
    EXPECT_EQ(t.contribute(CAROL, pid, QPOOL_MIN_CONTRIBUTION - 1).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(getBalance(CAROL) - before, (sint64)(QPOOL_MIN_CONTRIBUTION - 1));
}

// QPOOL_JOIN_FEE prices becoming a NEW member of a pool -- a one-time cost,
// charged only the first time an address ever contributes to THIS pool.
// Repeat top-ups from an already-joined member are free of it, same as the
// create-pool fee only ever applies once per pool, not per contribution.
TEST(TestQPool, JoinFeeChargedOnceOnFirstContributionOnly)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    uint64 revenueBefore = t.getStats().pendingRevenue;

    // Below (join fee + minimum) is refused and fully refunded -- a
    // first-timer cannot sneak in under just the ordinary minimum.
    sint64 before = getBalance(ALICE);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, QPOOL_JOIN_FEE + QPOOL_MIN_CONTRIBUTION - 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(getBalance(ALICE) - before, (sint64)(QPOOL_JOIN_FEE + QPOOL_MIN_CONTRIBUTION - 1));

    // First real contribution: the join fee is skimmed into pool revenue,
    // only the remainder becomes her uncommitted balance.
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 500000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(c.poolId, ALICE).uncommitted, 500000ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore + QPOOL_JOIN_FEE);
    EXPECT_EQ(t.getStats().totalRevenue, revenueBefore + QPOOL_JOIN_FEE);

    // A repeat top-up from the SAME member pays none of it: the ordinary
    // minimum alone is enough, and the full amount lands as uncommitted.
    uint64 revenueAfterJoin = t.getStats().pendingRevenue;
    EXPECT_EQ(t.contribute(ALICE, c.poolId, QPOOL_MIN_CONTRIBUTION).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(c.poolId, ALICE).uncommitted, 500000ULL + QPOOL_MIN_CONTRIBUTION);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueAfterJoin);
}

TEST(TestQPool, UndeployedCapitalIsWithdrawable)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    EXPECT_EQ(t.withdraw(ALICE, pid, 700000).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);
    EXPECT_EQ(t.withdraw(OUTSIDER, pid, 1).returnCode, QPOOL_ERR_NOT_MEMBER);

    sint64 before = getBalance(ALICE);
    auto w = t.withdraw(ALICE, pid, 200000);
    EXPECT_EQ(w.returnCode, QPOOL_OK);
    EXPECT_EQ(w.withdrawn, 200000ULL);
    EXPECT_EQ(getBalance(ALICE) - before, 200000LL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 400000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 800000ULL);
}

// ======================== Governance ========================

TEST(TestQPool, ProposingIsFreeAndLimitedToOneLivePerMember)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    // Free: nothing is deducted.
    sint64 before = getBalance(ALICE);
    auto p1 = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    EXPECT_EQ(p1.returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(ALICE), before);
    // unchanged by proposing -- just the create-pool fee + both members' join fees from poolWith6040()
    EXPECT_EQ(t.getStats().pendingRevenue, QPOOL_CREATE_POOL_FEE + 2 * QPOOL_JOIN_FEE);

    // Second live proposal from the same member in the same pool is refused --
    // this is the spam guard that replaces the old per-proposal fee.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0).returnCode,
              QPOOL_ERR_PROPOSAL_PENDING);

    // A different member is unaffected.
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 150000, 20, 0, 0).returnCode,
              QPOOL_OK);

    // Non-members cannot propose.
    EXPECT_EQ(t.propose(OUTSIDER, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 1000, 1, 0, 0).returnCode,
              QPOOL_ERR_NOT_MEMBER);

    // Once the first proposal is resolved, the member may propose again.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).status, QPOOL_PROP_REJECTED); // no quorum
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0).returnCode,
              QPOOL_OK);
}

TEST(TestQPool, BuyProposalRequiresSlippageBound)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    // shares == 0 means a zero min-shares-out, which would be sandwichable.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 0, 0, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // Asking to deploy more than the pool holds.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 2000000, 50, 0, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0).returnCode,
              QPOOL_OK);
}

TEST(TestQPool, VoteWeightIsUncommittedForBuys)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);

    auto va = t.vote(ALICE, p.proposalId, 1);
    EXPECT_EQ(va.returnCode, QPOOL_OK);
    EXPECT_EQ(va.weight, 600000ULL); // weighted by money at stake

    EXPECT_EQ(t.vote(ALICE, p.proposalId, 1).returnCode, QPOOL_ERR_ALREADY_VOTED);
    EXPECT_EQ(t.vote(OUTSIDER, p.proposalId, 1).returnCode, QPOOL_ERR_NOT_MEMBER);

    auto vb = t.vote(BOB, p.proposalId, 0);
    EXPECT_EQ(vb.weight, 400000ULL);

    auto pr = t.getProposal(p.proposalId);
    EXPECT_EQ(pr.yesWeight, 600000ULL);
    EXPECT_EQ(pr.noWeight, 400000ULL);
    EXPECT_EQ(pr.eligibleWeight, 1000000ULL);
}

TEST(TestQPool, TallyEnforcesQuorumAndMajority)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    // Only Bob votes: 400k of 1M cast, below the 50% quorum.
    auto p1 = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    EXPECT_EQ(t.vote(BOB, p1.proposalId, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).returnCode, QPOOL_ERR_WINDOW_OPEN);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).status, QPOOL_PROP_REJECTED);

    // Quorum met but a tie loses (yes must strictly exceed no).
    auto p2 = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    EXPECT_EQ(t.vote(ALICE, p2.proposalId, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.vote(BOB, p2.proposalId, 1).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p2.proposalId).status, QPOOL_PROP_REJECTED);
}

// A capital-weighted vote is only a real commitment if the capital backing
// it can't be pulled back out before the vote resolves. Otherwise one
// wallet could serially veto every proposal in a pool for free: contribute,
// vote no, withdraw, repeat -- with the same QU, at zero cost and zero
// capital ever genuinely at risk.
TEST(TestQPool, VoteThenWithdrawIsBlockedUntilProposalResolves)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);

    // Alice votes with her full 600000 uncommitted balance as weight.
    auto va = t.vote(ALICE, p.proposalId, 1);
    EXPECT_EQ(va.returnCode, QPOOL_OK);
    EXPECT_EQ(va.weight, 600000ULL);

    // While her vote is outstanding, none of the QU backing it is
    // withdrawable -- not even a small fraction of it.
    EXPECT_EQ(t.withdraw(ALICE, pid, 1).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);
    EXPECT_EQ(t.withdraw(ALICE, pid, 600000).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);
    // Her balance itself is untouched -- this is a hold, not a debit.
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);

    // Bob's balance was never locked (he hasn't voted), so his withdrawal is
    // unaffected by Alice's outstanding vote.
    EXPECT_EQ(t.withdraw(BOB, pid, 400000).returnCode, QPOOL_OK);

    // Passing is not the end: the money is spent by Execute, so the lock
    // holds until the proposal is final. Otherwise a voter could pass a buy
    // and pull out before Execute, leaving the others to pay for it.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.withdraw(ALICE, pid, 1).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);
    EXPECT_EQ(t.getMember(pid, ALICE).lockedForVotes, 600000ULL);

    // Once the mandate expires unexecuted, the lock is released.
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(CREATOR, p.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.getMember(pid, ALICE).lockedForVotes, 0ULL);
    EXPECT_EQ(t.withdraw(ALICE, pid, 600000).returnCode, QPOOL_OK);
}

TEST(TestQPool, PassedProposalExpiresOutsideExecuteWindow)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    t.passProposal(p.proposalId);

    // A stale mandate must not be firable at a much later price.
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(CREATOR, p.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_EXPIRED);
}

// ======================== Payouts ========================

TEST(TestQPool, PayoutSplitsProRataByCostBasisAfterManagementFee)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 600000ULL);
    EXPECT_EQ(t.getPosition(hid, BOB).cost, 400000ULL);

    // 100,000 QU dividend: 1% = 1,000 management fee, 99,000 to members.
    t.creditPayout(hid, 100000);
    EXPECT_EQ(t.getStats().totalManagementFees, 1000ULL);

    // 60/40 of 99,000, less 2 units of Q64.64 fixed-point rounding dust.
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);
    EXPECT_EQ(t.getPosition(hid, BOB).owed, 39599ULL);

    sint64 before = getBalance(ALICE);
    auto ca = t.claimPayout(ALICE, hid);
    EXPECT_EQ(ca.returnCode, QPOOL_OK);
    EXPECT_EQ(ca.paid, 59399ULL);
    EXPECT_EQ(getBalance(ALICE) - before, 59399LL);

    // Claiming twice pays nothing more.
    EXPECT_EQ(t.claimPayout(ALICE, hid).returnCode, QPOOL_ERR_NOTHING_OWED);
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 0ULL);
    // Bob is untouched by Alice's claim.
    EXPECT_EQ(t.getPosition(hid, BOB).owed, 39599ULL);

    EXPECT_EQ(t.claimPayout(OUTSIDER, hid).returnCode, QPOOL_ERR_NOT_MEMBER);
}

// A later contributor must not dilute an existing holding's payouts -- the
// central promise of the per-acquisition ownership model.
TEST(TestQPool, LaterContributorDoesNotDiluteExistingHolding)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    // Carol joins with more capital than the whole existing holding.
    EXPECT_EQ(t.contribute(CAROL, pid, 5000000).returnCode, QPOOL_OK);

    t.creditPayout(hid, 100000);

    // Alice and Bob still split it 60/40; Carol is owed nothing.
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);
    EXPECT_EQ(t.getPosition(hid, BOB).owed, 39599ULL);
    EXPECT_EQ(t.getPosition(hid, CAROL).found, 0u);
    EXPECT_EQ(t.claimPayout(CAROL, hid).returnCode, QPOOL_ERR_NOT_MEMBER);
}

// ======================== Seat market / buy-outs ========================

TEST(TestQPool, SeatSaleTransfersCostUnitsAndPaysSeller)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    EXPECT_EQ(t.offerPosition(ALICE, hid, 700000, 1000), QPOOL_ERR_INSUFFICIENT_BALANCE);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 0, 1000), QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 300000, 50000), QPOOL_OK);

    auto pos = t.getPosition(hid, ALICE);
    EXPECT_EQ(pos.offeredCostUnits, 300000ULL);
    EXPECT_EQ(pos.askPrice, 50000ULL);

    // Underpaying is refused and refunded.
    sint64 before = getBalance(CAROL);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 49999).returnCode, QPOOL_ERR_PRICE_TOO_HIGH);
    EXPECT_EQ(getBalance(CAROL) - before, 49999LL);

    // Carol is new to the pool, so the ask alone is not enough: a first seat
    // takes a roster slot and costs the join fee on top. Refunded in full.
    before = getBalance(CAROL);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 50000).returnCode, QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(getBalance(CAROL) - before, 50000LL);

    sint64 sellerBefore = getBalance(ALICE);
    uint64 revenueBefore = t.getStats().pendingRevenue;
    before = getBalance(CAROL);
    auto b = t.buyPosition(CAROL, hid, ALICE, 50000 + QPOOL_JOIN_FEE + 7);
    EXPECT_EQ(b.returnCode, QPOOL_OK);
    EXPECT_EQ(b.costUnitsBought, 300000ULL);
    // Charged the ask plus the join fee; the extra 7 comes back.
    EXPECT_EQ(getBalance(CAROL) - before, 7LL);
    // QU goes to the seller, not the pool -- minus the 1% management fee
    // (50000 * 1% = 500), same rate as a dividend or a market sale.
    EXPECT_EQ(getBalance(ALICE) - sellerBefore, 49500LL);
    EXPECT_EQ(t.getStats().pendingRevenue - revenueBefore, 500 + QPOOL_JOIN_FEE);

    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 300000ULL);
    EXPECT_EQ(t.getPosition(hid, CAROL).cost, 300000ULL);
    // The asset itself never moved.
    EXPECT_EQ(t.getHolding(hid).shares, 1000ULL);
    EXPECT_EQ(t.getHolding(hid).costBasis, 1000000ULL);

    // The offer is consumed.
    EXPECT_EQ(t.buyPosition(DAVE, hid, ALICE, 50000).returnCode, QPOOL_ERR_NO_OFFER);
}

// A seat transfer must not move payouts that were already earned.
TEST(TestQPool, SeatSaleDoesNotStealAlreadyEarnedPayouts)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    t.creditPayout(hid, 100000);
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);

    // Alice sells her whole seat AFTER the dividend accrued.
    EXPECT_EQ(t.offerPosition(ALICE, hid, 600000, 10000), QPOOL_OK);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 10000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    // Alice keeps what she earned while holding the seat.
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);
    // Carol earned nothing yet, despite now owning the cost units.
    EXPECT_EQ(t.getPosition(hid, CAROL).cost, 600000ULL);
    EXPECT_EQ(t.getPosition(hid, CAROL).owed, 0ULL);

    // A fresh dividend accrues to Carol, not Alice.
    t.creditPayout(hid, 100000);
    EXPECT_EQ(t.getPosition(hid, CAROL).owed, 59399ULL);
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);

    EXPECT_EQ(t.claimPayout(ALICE, hid).paid, 59399ULL);
    EXPECT_EQ(t.claimPayout(CAROL, hid).paid, 59399ULL);
}

TEST(TestQPool, CancelOfferWorks)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    EXPECT_EQ(t.cancelOffer(ALICE, hid), QPOOL_ERR_NO_OFFER);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 100000, 5000), QPOOL_OK);
    EXPECT_EQ(t.cancelOffer(ALICE, hid), QPOOL_OK);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 5000).returnCode, QPOOL_ERR_NO_OFFER);
}

// ======================== Permissioned pools ========================

TEST(TestQPool, PermissionedPoolGatesEveryEntryPoint)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 1);
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).permissioned, 1ULL);

    // Only the creator curates, and only on a permissioned pool.
    EXPECT_EQ(t.setAdmission(ALICE, c.poolId, ALICE, 1), QPOOL_ERR_NOT_AUTHORIZED);

    // Contributing without admission is refused and refunded.
    sint64 before = getBalance(ALICE);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 500000).returnCode, QPOOL_ERR_NOT_ADMITTED);
    EXPECT_EQ(getBalance(ALICE) - before, 500000LL);

    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, ALICE, 1), QPOOL_OK);
    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, BOB, 1), QPOOL_OK);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 600000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.contribute(BOB, c.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    // Buying a seat must not be a back door for an unadmitted address.
    uint64 hid = t.fabricateHolding(c.poolId, 1000000);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 100000, 5000), QPOOL_OK);
    before = getBalance(OUTSIDER);
    EXPECT_EQ(t.buyPosition(OUTSIDER, hid, ALICE, 5000).returnCode, QPOOL_ERR_NOT_ADMITTED);
    EXPECT_EQ(getBalance(OUTSIDER) - before, 5000LL);

    // Admitted buyers can still fill it.
    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, CAROL, 1), QPOOL_OK);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 5000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    // The creator curates admission and counts as admitted everywhere.
    EXPECT_EQ(t.contribute(CREATOR, c.poolId, 100000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.offerPosition(BOB, hid, 1000, 100), QPOOL_OK);
    EXPECT_EQ(t.buyPosition(CREATOR, hid, BOB, 100).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).admittedCount, 3ULL);
}

TEST(TestQPool, RevokingAdmissionCannotClawBackOwnedSeats)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 1);
    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, ALICE, 1), QPOOL_OK);
    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, BOB, 1), QPOOL_OK);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 600000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.contribute(BOB, c.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    uint64 hid = t.fabricateHolding(c.poolId, 1000000);

    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, ALICE, 0), QPOOL_OK);

    // Revocation blocks future joining only: the seat and its payouts remain.
    t.creditPayout(hid, 100000);
    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 600000ULL);
    EXPECT_EQ(t.claimPayout(ALICE, hid).paid, 59399ULL);
    // But she cannot add new capital.
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 100000).returnCode, QPOOL_ERR_NOT_ADMITTED);
}

TEST(TestQPool, SetPermissionedTogglesGateWithoutTouchingExistingMembers)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);  // starts OPEN
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).permissioned, 0ULL);

    // Anyone can contribute while open.
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 600000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.contribute(BOB, c.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    // Only the creator may toggle it, value must be 0/1, pool must exist.
    EXPECT_EQ(t.setPermissioned(ALICE, c.poolId, 1), QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.setPermissioned(CREATOR, c.poolId, 2), QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.setPermissioned(CREATOR, 500, 1), QPOOL_ERR_NOT_FOUND);  // valid range, never created

    // Flip to permissioned.
    EXPECT_EQ(t.setPermissioned(CREATOR, c.poolId, 1), QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).permissioned, 1ULL);

    // Existing members are NOT retroactively admitted -- even ALICE, already
    // a contributor, is locked out of adding MORE capital until explicitly
    // admitted, same as any other permissioned pool.
    sint64 before = getBalance(ALICE);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 100000).returnCode, QPOOL_ERR_NOT_ADMITTED);
    EXPECT_EQ(getBalance(ALICE) - before, 100000LL);
    // Her EXISTING seat and voting weight are untouched by the toggle.
    EXPECT_EQ(t.getMember(c.poolId, ALICE).uncommitted, 600000ULL);

    // Once admitted, she can add capital again.
    EXPECT_EQ(t.setAdmission(CREATOR, c.poolId, ALICE, 1), QPOOL_OK);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 100000).returnCode, QPOOL_OK);

    // A brand-new address is refused entirely while permissioned.
    EXPECT_EQ(t.contribute(CAROL, c.poolId, 100000).returnCode, QPOOL_ERR_NOT_ADMITTED);

    // Flip back to open: anyone, admitted or not, can contribute again.
    EXPECT_EQ(t.setPermissioned(CREATOR, c.poolId, 0), QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).permissioned, 0ULL);
    EXPECT_EQ(t.contribute(CAROL, c.poolId, 200000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
}

// ======================== Syndication ========================

TEST(TestQPool, DepositAssetGivesDepositorEverySeat)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);

    // Nothing under SC management yet, so the deposit must fail rather than
    // fabricating a holding out of nothing.
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, t.token(), 1000, 1000000).returnCode,
              QPOOL_ERR_INSUFFICIENT_BALANCE);

    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, t.token(), 0, 1000000).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, t.token(), 1000, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
}

// The gap the test above admits: nobody ever exercised the SUCCESS path,
// because nothing in this file grants a wallet real, directly-held
// possession of an asset first. Mirrors contract_testing.h's own
// issueContractShares() pattern to do exactly that.
//
// REAL FINDING while chasing a live "DepositHoldingAsset never succeeds"
// report: DepositHoldingAsset's own precondition check
// (qpi.numberOfShares with byOwner/byPossessor, which use
// anyManagingContract=true per qpi.h's AssetOwnershipSelect/
// AssetPossessionSelect) matches shares under ANY managing contract. But
// the actual transfer it then attempts, qpi.transferShareOwnershipAndPossession,
// is implemented (qpi_asset_impl.h, the ownership/possession
// managingContractIndex checks) to only move shares whose ownership AND
// possession records are ALREADY managed by the calling contract itself
// (QPOOL). So a depositor holding the asset raw, or via QX/QSWAP, passes
// the precondition cleanly and then fails at the transfer with
// QPOOL_ERR_TRANSFER_FAILED. The procedure's own doc comment ("The
// depositor must genuinely hold the shares under SC management") is
// technically correct but easy to misread as "holds it, period" -- this
// test pins down the real requirement: management rights must already be
// with QPOOL (e.g. via QX's TransferShareManagementRights) BEFORE calling
// DepositHoldingAsset. This is a live-usability gap worth documenting
// clearly for integrators, not a QPool.h defect requiring a code change.
TEST(TestQPool, DepositAssetSucceedsWhenAssetIsAlreadyQpoolManaged)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);

    int issuanceIndex, ownershipIndex, possessionIndex;
    long long issued = issueAsset(CREATOR, "DEPTEST", 0, "TEST", 5000000, QPOOL_CONTRACT_INDEX,
        &issuanceIndex, &ownershipIndex, &possessionIndex);
    ASSERT_EQ(issued, 5000000);

    Asset depositToken{ CREATOR, *(uint64*)"DEPTEST" };
    EXPECT_EQ(numberOfShares(depositToken, AssetOwnershipSelect::byOwner(CREATOR),
        AssetPossessionSelect::byPossessor(CREATOR)), 5000000);

    auto out = t.depositAsset(CREATOR, c.poolId, depositToken, 1000000, 1000);
    EXPECT_EQ(out.returnCode, QPOOL_OK);
    // Holding IDs are 0-indexed slot numbers, so 0 is a perfectly valid id
    // for the first holding ever created -- just confirm the position it
    // points to genuinely exists with the right cost.
    if (out.returnCode == QPOOL_OK)
    {
        EXPECT_EQ(t.getPosition(out.holdingId, CREATOR).cost, 1000ULL);
    }
}

// Found live during the mega-comprehensive test: three pools independently
// hit QPOOL_MAX_HOLDINGS_PER_POOL after heavy real use (IPO participation +
// QSWAP/QX buys), which was 16 -- raised to 64 (with QPOOL_MAX_HOLDINGS
// raised in step, 512->4096, so MAX_POOLS*MAX_HOLDINGS_PER_POOL still fits
// exactly in the global array). This pins the new ceiling down: fabricate
// holdings up to one below it, confirm the boundary-th DepositHoldingAsset
// call still succeeds, then confirm the next one correctly refuses with
// QPOOL_ERR_CAPACITY.
TEST(TestQPool, HoldingsPerPoolCapacityRaisedTo64AndStillEnforced)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);

    for (uint64 i = 0; i < QPOOL_MAX_HOLDINGS_PER_POOL - 1; ++i)
    {
        t.fabricateHolding(c.poolId, 1000);
    }
    EXPECT_EQ(t.getPool(c.poolId).holdingCount, QPOOL_MAX_HOLDINGS_PER_POOL - 1);

    int issuanceIndex, ownershipIndex, possessionIndex;
    ASSERT_EQ(issueAsset(CREATOR, "CAPTEST", 0, "TEST", 5000000, QPOOL_CONTRACT_INDEX,
        &issuanceIndex, &ownershipIndex, &possessionIndex), 5000000);
    Asset capToken{ CREATOR, *(uint64*)"CAPTEST" };

    // The 64th holding: should still succeed under the new cap.
    auto lastOk = t.depositAsset(CREATOR, c.poolId, capToken, 1000000, 1000);
    EXPECT_EQ(lastOk.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).holdingCount, QPOOL_MAX_HOLDINGS_PER_POOL);

    // The 65th: must be refused, not silently accepted past the cap.
    auto overCap = t.depositAsset(CREATOR, c.poolId, capToken, 1000000, 1000);
    EXPECT_EQ(overCap.returnCode, QPOOL_ERR_CAPACITY);
}

// ======================== Revenue distribution ========================

TEST(TestQPool, EndEpochSplitsRevenueEightyTwenty)
{
    ContractTestingQPool t;
    // Two pool registrations put 100,000,000 QU of revenue on the books.
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.createPool(ALICE, POOL_NAME + 1, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getStats().pendingRevenue, 100000000ULL);

    t.endEpoch();

    // The operating reserve (100,000) stays; 99,900,000 is split.
    // 80% = 79,920,000 -> 118,224 per share * 676 = 79,919,424 distributed.
    // 20% = 19,980,000 burned. Reserve plus remainder carry over.
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 79919424ULL);
    EXPECT_EQ(t.getStats().totalBurned, 19980000ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, 100000000ULL - 79919424ULL - 19980000ULL);
    EXPECT_GE(t.getStats().pendingRevenue, QPOOL_OPERATING_RESERVE);

    // Below reserve + distribution floor nothing more is paid out.
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 79919424ULL);
    EXPECT_EQ(t.getStats().totalBurned, 19980000ULL);
}

TEST(TestQPool, EndEpochCarriesRevenueBelowThreshold)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    // Drain the registration fee first so only the small skim remains.
    t.endEpoch();
    uint64 carried = t.getStats().pendingRevenue;

    // A 100,000 dividend yields only a 1,000 fee -- below the distribution floor.
    t.creditPayout(hid, 100000);
    uint64 beforeDist = t.getStats().totalDistributedToShareholders;
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, beforeDist);
    EXPECT_EQ(t.getStats().pendingRevenue, carried + 1000ULL);
}

// ======================== IPO accounting ========================

TEST(TestQPool, IpoProposalValidatesIndexNameAndBudget)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    Asset shareAsset{ NULL_ID, 18671117686362193ULL }; // "QPAYHUB"

    // bidInIPO needs SELF_INDEX < target, so a lower index must be refused.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, shareAsset,
                        1000000, 10, 1000, QPOOL_CONTRACT_INDEX - 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // Contract shares are protocol-issued: a non-NULL issuer is wrong.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, t.token(),
                        1000000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // price * shares must fit inside the approved budget.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, shareAsset,
                        1000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);

    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, shareAsset,
                        1000000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_OK);
}

// An IPO that wins nothing must return every committed QU to its funders so
// they are free to fund the next attempt.
TEST(TestQPool, LostIpoReturnsCapitalAndRetiresHolding)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    // Stand in for a failed IPO attempt: 1,000,000 committed, 500,000 of it
    // bid and outbid (now in the refund escrow), 500,000 never bid. There is
    // no contract at QPOOL+1, so the book reads as closed.
    uint64 hid = t.getState()->holdingCount;
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    h.poolId = pid;
    h.asset = Asset{ NULL_ID, 18671117686362193ULL };
    h.shares = 0;
    h.costBasis = 1000000;
    h.ipoContractIndex = QPOOL_CONTRACT_INDEX + 1;
    h.ipoMaxPrice = 2000;
    h.ipoQuantity = 500;
    h.ipoAtRisk = 500000;
    h.ipoAvailable = 500000;
    h.active = 1;
    t.getState()->holdings.set(hid, h);
    t.getState()->holdingCount = hid + 1;
    t.getState()->activeIpoHolding = hid + 1;
    t.getState()->ipoRefundEscrow = 500000;

    QPOOL::OwnKey ok;
    QPOOL::Ownership own{ 0, uint128(0, 0), 0, 0 };
    own.cost = 600000; ok.member = ALICE; ok.holdingId = hid;
    t.getState()->ownership.set(ok, own);
    own.cost = 400000; ok.member = BOB;
    t.getState()->ownership.set(ok, own);

    // Mirror the commitment in member accounting.
    QPOOL::ContribKey ck;
    QPOOL::Contribution cc;
    ck.member = ALICE; ck.poolId = pid;
    t.getState()->contributions.get(ck, cc);
    cc.uncommitted = 0; cc.committed = 600000;
    t.getState()->contributions.set(ck, cc);
    ck.member = BOB;
    t.getState()->contributions.get(ck, cc);
    cc.uncommitted = 0; cc.committed = 400000;
    t.getState()->contributions.set(ck, cc);
    auto p = t.getState()->pools.get(pid);
    p.uncommittedTotal = 0;
    p.committedTotal = 1000000;
    t.getState()->poolHoldings.set(pid * QPOOL_MAX_HOLDINGS_PER_POOL + p.holdingCount, hid);
    p.holdingCount += 1;
    t.getState()->pools.set(pid, p);

    auto s = t.settleIpo(CREATOR, hid);
    EXPECT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 0ULL);
    EXPECT_EQ(s.returnedToMembers, 1000000ULL);

    // Capital is back as uncommitted, ready for a fresh attempt.
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 1000000ULL);
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 0ULL);
    EXPECT_EQ(t.getStats().activeIpoHolding, 0ULL);
    // The empty holding is retired and off the pool's list.
    EXPECT_EQ(t.getHolding(hid).active, 0ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_EQ(t.getPosition(hid, ALICE).found, 0u);
}

TEST(TestQPool, SettleIpoOnlyForTheActiveUnsettledHolding)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    uint64 hid = t.getState()->holdingCount;
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    h.poolId = pid;
    h.asset = Asset{ NULL_ID, 18671117686362193ULL };
    h.costBasis = 1000000;
    h.ipoContractIndex = QPOOL_CONTRACT_INDEX + 1;
    h.ipoAtRisk = 500000;
    h.ipoAvailable = 500000;
    h.active = 1;
    t.getState()->holdings.set(hid, h);
    t.getState()->holdingCount = hid + 1;

    // Not the active IPO holding, yet QU still at risk (a parked holding has
    // none): refused.
    EXPECT_EQ(t.settleIpo(CREATOR, hid).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
    // Not an IPO holding at all: refused.
    uint64 plain = t.fabricateHolding(pid, 1000);
    t.getState()->activeIpoHolding = plain + 1;
    EXPECT_EQ(t.settleIpo(CREATOR, plain).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
}

TEST(TestQPool, StatsAggregate)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    EXPECT_EQ(t.getStats().poolCount, 1ULL);
    EXPECT_EQ(t.getStats().totalContributed, 1000000ULL);
    uint64 hid = t.fabricateHolding(pid, 1000000);
    t.creditPayout(hid, 50000);
    EXPECT_EQ(t.getStats().totalManagementFees, 500ULL);
    EXPECT_EQ(t.getHolding(hid).totalPayouts, 49500ULL);
}

// ======================== Audit regressions ========================
// One test per audit finding (F1-F8) plus the medium/low ones. Each sets up
// the situation that broke the original contract and checks it now holds.

namespace
{
class ContractTestingQPoolVenues : public ContractTestingQPool
{
public:
    ContractTestingQPoolVenues()
    {
        INIT_CONTRACT(QX);
        callSystemProcedure(QX_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QSWAP);
        callSystemProcedure(QSWAP_CONTRACT_INDEX, INITIALIZE);
    }

    template <typename I, typename O>
    void call(const id& from, unsigned short proc, const I& in, O& out, sint64 reward)
    {
        increaseEnergy(from, reward);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, proc, in, out, from, reward);
    }

    template <typename I, typename O>
    void callQx(const id& from, unsigned short proc, const I& in, O& out, sint64 reward)
    {
        increaseEnergy(from, reward);
        invokeUserProcedure(QX_CONTRACT_INDEX, proc, in, out, from, reward);
    }

    // QU arriving at QPOOL from `source` outside any procedure call.
    void incoming(const id& source, sint64 amount, uint8 type)
    {
        increaseEnergy(QPOOL_ID, amount);
        notifyContractOfIncomingTransfer(source, QPOOL_ID, amount, type);
    }

    QPOOL::RebidIpo_output rebidIpo(const id& from, uint64 holdingId, uint64 price, uint64 quantity)
    {
        QPOOL::RebidIpo_input in{ holdingId, price, quantity };
        QPOOL::RebidIpo_output out;
        call(from, QP_REBID_IPO, in, out, 0);
        return out;
    }

    // An IPO holding as Execute leaves it, funded 60/40 by Alice and Bob,
    // with their member records showing the commitment.
    uint64 ipoHolding(uint64 pid, const Asset& asset, uint64 budget, uint64 atRisk)
    {
        uint64 hid = getState()->holdingCount;
        QPOOL::Holding h = getState()->holdings.get(hid);
        h.poolId = pid;
        h.asset = asset;
        h.costBasis = budget;
        h.ipoContractIndex = QPOOL_CONTRACT_INDEX + 1;
        h.ipoQuantity = 100;
        h.ipoMaxPrice = budget / 100;
        h.ipoAtRisk = atRisk;
        h.ipoAvailable = budget - atRisk;
        h.active = 1;
        // Linked to the target contract's id, as Execute does.
        uint64 head = 0;
        getState()->payoutSources.get(id(h.ipoContractIndex, 0, 0, 0), head);
        h.payer = id(h.ipoContractIndex, 0, 0, 0);
        h.nextSamePayer = head;
        getState()->payoutSources.set(h.payer, hid + 1);
        getState()->holdings.set(hid, h);
        getState()->holdingCount = hid + 1;
        getState()->activeIpoHolding = hid + 1;

        QPOOL::Ownership own{ 0, uint128(0, 0), 0, 0 };
        own.cost = budget * 6 / 10;
        getState()->ownership.set(QPOOL::OwnKey{ ALICE, hid }, own);
        own.cost = budget - budget * 6 / 10;
        getState()->ownership.set(QPOOL::OwnKey{ BOB, hid }, own);

        QPOOL::Contribution c{ 0, 0, 0, 0, 0 };
        getState()->contributions.get(QPOOL::ContribKey{ ALICE, pid }, c);
        c.uncommitted -= budget * 6 / 10; c.committed += budget * 6 / 10;
        getState()->contributions.set(QPOOL::ContribKey{ ALICE, pid }, c);
        getState()->contributions.get(QPOOL::ContribKey{ BOB, pid }, c);
        c.uncommitted -= budget - budget * 6 / 10; c.committed += budget - budget * 6 / 10;
        getState()->contributions.set(QPOOL::ContribKey{ BOB, pid }, c);

        auto p = getState()->pools.get(pid);
        p.uncommittedTotal -= budget;
        p.committedTotal += budget;
        getState()->poolHoldings.set(pid * QPOOL_MAX_HOLDINGS_PER_POOL + p.holdingCount, hid);
        p.holdingCount += 1;
        getState()->pools.set(pid, p);
        return hid;
    }
};

// Contract shares are issued by NULL_ID; give `to` some, as finishIPOs does
// for IPO winners. They are managed by QX, like real IPO shares.
static Asset giveContractLikeShares(const char* name, const id& to, long long count)
{
    int issuanceIndex, ownershipIndex, possessionIndex, dstO, dstP;
    EXPECT_EQ(issueAsset(m256i::zero(), name, 0, CONTRACT_ASSET_UNIT_OF_MEASUREMENT, NUMBER_OF_COMPUTORS,
        QX_CONTRACT_INDEX, &issuanceIndex, &ownershipIndex, &possessionIndex), NUMBER_OF_COMPUTORS);
    EXPECT_TRUE(transferShareOwnershipAndPossession(ownershipIndex, possessionIndex, to, count, &dstO, &dstP, true));
    return Asset{ NULL_ID, assetNameFromString(name) };
}

// Issue `total` shares of `name` by TOKEN_ISSUER under QX and give `count` to `to`.
static Asset giveQxShares(const char* name, const id& to, long long total, long long count)
{
    int issuanceIndex, ownershipIndex, possessionIndex, dstO, dstP;
    EXPECT_EQ(issueAsset(TOKEN_ISSUER, name, 0, "0000000", total, QX_CONTRACT_INDEX,
        &issuanceIndex, &ownershipIndex, &possessionIndex), total);
    EXPECT_TRUE(transferShareOwnershipAndPossession(ownershipIndex, possessionIndex, to, count, &dstO, &dstP, true));
    return Asset{ TOKEN_ISSUER, assetNameFromString(name) };
}

static sint64 sharesOf(const Asset& asset, const id& who)
{
    return numberOfShares(asset, AssetOwnershipSelect::byOwner(who), AssetPossessionSelect::byPossessor(who));
}
}

// F1: Propose refunds the attached QU once, whatever path it takes.
TEST(TestQPoolAudit, F1_ProposeRefundsAttachedQuExactlyOnce)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    const sint64 contractBefore = getBalance(QPOOL_ID);
    const sint64 aliceBefore = getBalance(ALICE);

    // Attach the whole contract balance to a sell proposal for a holding that does not exist.
    QPOOL::Propose_input in{ pid, QPOOL_KIND_SELL_QSWAP, t.token(), 200000, 1, 0, 77 };
    QPOOL::Propose_output out;
    t.call(ALICE, QP_PROPOSE, in, out, contractBefore);
    EXPECT_EQ(out.returnCode, QPOOL_ERR_NOT_FOUND);
    EXPECT_EQ(getBalance(ALICE), aliceBefore + contractBefore); // got back exactly what was attached
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);

    // Same on the capacity path and on success.
    in.kind = QPOOL_KIND_BUY_QSWAP; in.quAmount = 200000; in.shares = 50; in.holdingId = 0;
    t.call(ALICE, QP_PROPOSE, in, out, 12345);
    EXPECT_EQ(out.returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
}

// F2: SettleIpo runs exactly once; a second call cannot wipe the won shares.
// Also: the escrow (clearing-price refund) goes back to the members, and the
// holding is linked to the contract so its dividends reach them.
TEST(TestQPoolAudit, F2_SettleIpoRunsOnceAndKeepsWonShares)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    Asset ipoShares = giveContractLikeShares("IPOWON", QPOOL_ID, 100);

    // 1,000,000 budget, 100 seats bid at 5,000 (500,000 at risk). The auction
    // cleared at 4,000, so finishIPOs refunded 100 x 1,000 into the escrow.
    uint64 hid = t.ipoHolding(pid, ipoShares, 1000000, 500000);
    t.incoming(NULL_ID, 100000, TransferType::ipoBidRefund);

    auto s = t.settleIpo(OUTSIDER, hid);
    EXPECT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 100ULL);
    EXPECT_EQ(s.returnedToMembers, 600000ULL); // 500,000 never bid + 100,000 refunded
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 360000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 240000ULL);
    EXPECT_EQ(t.getHolding(hid).costBasis, 400000ULL); // what the 100 seats really cost
    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 240000ULL);
    EXPECT_EQ(t.getHolding(hid).ipoSettled, 1ULL);
    EXPECT_EQ(t.getStats().activeIpoHolding, 0ULL);
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 0ULL);

    // A second settle is refused and changes nothing.
    EXPECT_EQ(t.settleIpo(OUTSIDER, hid).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
    EXPECT_EQ(t.getHolding(hid).shares, 100ULL);
    EXPECT_EQ(t.getHolding(hid).active, 1ULL);

    // The won shares can be proposed for sale.
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_SELL_QX, ipoShares, 1, 10, 100, hid).returnCode, QPOOL_OK);

    // The contract's dividends are attributed to the holding.
    t.incoming(id(QPOOL_CONTRACT_INDEX + 1, 0, 0, 0), 10000, TransferType::qpiDistributeDividends);
    EXPECT_EQ(t.getHolding(hid).totalPayouts, 9900ULL);
    EXPECT_NEAR((double)t.getPosition(hid, ALICE).owed, 5940.0, 1.0);
}

// F3: payouts from one issuer are split by shares held across all of its
// holdings, so a one-share deposit no longer captures everything.
TEST(TestQPoolAudit, F3_IssuerPayoutSplitBySharesAcrossHoldings)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    int iI, oI, pI, dO, dP;
    ASSERT_EQ(issueAsset(TOKEN_ISSUER, "DIVTKN", 0, "0000000", 1000000, QPOOL_CONTRACT_INDEX, &iI, &oI, &pI), 1000000);
    Asset tok{ TOKEN_ISSUER, assetNameFromString("DIVTKN") };
    ASSERT_TRUE(transferShareOwnershipAndPossession(oI, pI, OUTSIDER, 1, &dO, &dP, true));
    ASSERT_TRUE(transferShareOwnershipAndPossession(oI, pI, ALICE, 999999, &dO, &dP, true));

    auto a = t.depositAsset(OUTSIDER, pid, tok, 1, 1);
    auto b = t.depositAsset(ALICE, pid, tok, 999999, 999999);
    ASSERT_EQ(a.returnCode, QPOOL_OK);
    ASSERT_EQ(b.returnCode, QPOOL_OK);

    // 1 QU per share; 1% management fee.
    t.incoming(TOKEN_ISSUER, 1000000, TransferType::standardTransaction);
    EXPECT_EQ(t.getPosition(a.holdingId, OUTSIDER).owed, 0ULL);       // 0.99 QU rounds down to 0
    EXPECT_NEAR((double)t.getPosition(b.holdingId, ALICE).owed, 989999.0, 1.0);
    EXPECT_EQ(t.getStats().globalUnattributed, 0ULL);
}

// F4: refunds carry no IPO identity, so only one IPO holding may be in an
// auction at a time; a second IPO buy waits (stays PASSED, money untouched).
TEST(TestQPoolAudit, F4_SecondIpoBuyWaitsForTheActiveOne)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    auto other = t.createPool(CREATOR, POOL_NAME + 1, 0);
    ASSERT_EQ(t.contribute(CAROL, other.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    t.getState()->activeIpoHolding = 1; // some other pool's IPO is in progress

    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, Asset{ NULL_ID, assetNameFromString("TARGET") },
        1000000, 100, 10000, QPOOL_CONTRACT_INDEX + 1);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    t.passProposal(p.proposalId);
    const sint64 contractBefore = getBalance(QPOOL_ID);
    EXPECT_EQ(t.execute(ALICE, p.proposalId).returnCode, QPOOL_ERR_IPO_BUSY);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
}

// F5 + F6: a QSWAP buy that fills nothing leaves everyone's money where it was
// and the mandate retryable; a voter cannot withdraw between Tally and Execute.
TEST(TestQPoolAudit, F5_F6_FailedSwapChangesNothingAndVoterStaysLocked)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    ASSERT_EQ(t.contribute(DAVE, pid, 2000000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 1000000, 1, 0, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(DAVE, p.proposalId, 1).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);

    // F6: Dave's vote keeps his money locked after the proposal passes.
    EXPECT_EQ(t.withdraw(DAVE, pid, 2000000).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);

    // F5: there is no QSWAP pool for the token, so QSWAP refunds everything.
    const sint64 contractBefore = getBalance(QPOOL_ID);
    EXPECT_EQ(t.execute(DAVE, p.proposalId).returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, DAVE).uncommitted, 2000000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 3000000ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_EQ(t.getStats().globalUnattributed, 0ULL);

    // When the mandate lapses, the lock goes and Dave can leave.
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(CREATOR, p.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.withdraw(DAVE, pid, 2000000).returnCode, QPOOL_OK);
}

// F5b + F5c: a QX buy spends only what fills (immediate-or-cancel), members
// are charged only that, and a QX sell credits its proceeds to the holding.
TEST(TestQPoolAudit, F5b_QxBuyAndSellAreSettledInsideExecute)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    Asset tok = giveQxShares("QXTKN", CAROL, 1000, 100);

    // Carol offers 10 shares at 1,000 on QX.
    QX::AddToAskOrder_input ask{ tok.issuer, tok.assetName, 1000, 10 };
    QX::AddToAskOrder_output askOut;
    t.callQx(CAROL, 5, ask, askOut, 0);
    ASSERT_EQ(askOut.addedNumberOfShares, 10);

    // The pool votes to buy 20 at 1,000; only 10 are on offer.
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QX, tok, 20000, 20, 1000, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    t.passProposal(p.proposalId);
    const sint64 contractBefore = getBalance(QPOOL_ID);
    auto e = t.execute(ALICE, p.proposalId);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    EXPECT_EQ(e.acquired, 10ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore - 10000); // the unfilled half came back
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 10);
    EXPECT_EQ(t.getHolding(e.holdingId).shares, 10ULL);
    EXPECT_EQ(t.getHolding(e.holdingId).costBasis, 10000ULL);
    EXPECT_EQ(t.getPosition(e.holdingId, ALICE).cost, 6000ULL);
    EXPECT_EQ(t.getPosition(e.holdingId, BOB).cost, 4000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 594000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 990000ULL);
    EXPECT_EQ(t.getStats().globalUnattributed, 0ULL);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_EXECUTED);
    EXPECT_EQ(t.getMember(pid, ALICE).lockedForVotes, 0ULL);

    // Dave bids 900 for 10; the pool votes to sell its 10 at 900.
    QX::AddToBidOrder_input bid{ tok.issuer, tok.assetName, 900, 10 };
    QX::AddToBidOrder_output bidOut;
    t.callQx(DAVE, 6, bid, bidOut, 9000);
    ASSERT_EQ(bidOut.addedNumberOfShares, 10);
    auto s = t.propose(ALICE, pid, QPOOL_KIND_SELL_QX, tok, 1, 10, 900, e.holdingId);
    ASSERT_EQ(s.returnCode, QPOOL_OK);
    t.passProposal(s.proposalId);
    auto x = t.execute(ALICE, s.proposalId);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    // 9,000 less QX's 28 fee = 8,972; less QPOOL's 1% = 8,883 to the members.
    EXPECT_EQ(x.proceeds, 8883ULL);
    EXPECT_EQ(sharesOf(tok, DAVE), 10);
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 0);
    EXPECT_NEAR((double)t.getPosition(e.holdingId, ALICE).owed, 5329.8, 1.0);
    EXPECT_NEAR((double)t.getPosition(e.holdingId, BOB).owed, 3553.2, 1.0);
    // Fully sold: retired and off the pool's list, but still claimable.
    EXPECT_EQ(t.getHolding(e.holdingId).active, 0ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_GT(t.claimPayout(ALICE, e.holdingId).paid, 5000ULL);
    EXPECT_EQ(t.getStats().globalUnattributed, 0ULL);
}

// F7: seats that back an open sell vote cannot be sold, so they cannot vote twice.
TEST(TestQPoolAudit, F7_VotedSeatsCannotChangeHandsUntilFinal)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    auto p = t.propose(BOB, pid, QPOOL_KIND_SELL_QSWAP, t.token(), 200000, 1, 0, hid);
    ASSERT_EQ(p.returnCode, QPOOL_OK);

    ASSERT_EQ(t.vote(ALICE, p.proposalId, 1).weight, 600000ULL);
    EXPECT_EQ(t.getPosition(hid, ALICE).voteLocks, 1ULL);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 600000, 1), QPOOL_OK);
    const sint64 carolBefore = getBalance(CAROL);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 1).returnCode, QPOOL_ERR_VOTE_LOCKED);
    EXPECT_EQ(getBalance(CAROL), carolBefore + 1); // refunded (helper adds the 1 QU it pays)
    EXPECT_EQ(t.vote(CAROL, p.proposalId, 1).returnCode, QPOOL_ERR_NOT_MEMBER);
    EXPECT_LE(t.getProposal(p.proposalId).yesWeight, t.getProposal(p.proposalId).eligibleWeight);

    // Passing does not release it; expiry does.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 1).returnCode, QPOOL_ERR_VOTE_LOCKED);
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(CREATOR, p.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.getPosition(hid, ALICE).voteLocks, 0ULL);
    // Carol is new to the pool, so she also pays the join fee.
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 1).returnCode, QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 1 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
}

// F8: a failed Execute writes nothing: no frozen money, no half-made holding.
TEST(TestQPoolAudit, F8_FailedExecuteLeavesMembersUntouched)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    // bidInIPO returns -1: there is no contract at QPOOL+1 in its IPO epoch.
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, Asset{ NULL_ID, assetNameFromString("TARGET") },
        1000000, 100, 10000, QPOOL_CONTRACT_INDEX + 1);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    t.passProposal(p.proposalId);

    const sint64 contractBefore = getBalance(QPOOL_ID);
    EXPECT_EQ(t.execute(ALICE, p.proposalId).returnCode, QPOOL_ERR_IPO_REJECTED);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).committed, 0ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 1000000ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_EQ(t.getHolding(0).found, 0u);
    EXPECT_EQ(t.getStats().activeIpoHolding, 0ULL);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_PASSED);
}

// Medium: only owners of the active IPO holding may re-bid, inside the mandate.
TEST(TestQPoolAudit, RebidIpoIsLimitedToOwnersOfTheActiveHolding)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.ipoHolding(pid, Asset{ NULL_ID, assetNameFromString("TARGET") }, 1000000, 500000);

    EXPECT_EQ(t.rebidIpo(OUTSIDER, hid, 5000, 1).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.rebidIpo(ALICE, hid + 1, 5000, 1).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 5000, NUMBER_OF_COMPUTORS + 1).returnCode, QPOOL_ERR_INVALID_INPUT);
    // An owner gets through to the book, which is closed here.
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 5000, 1).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
}

// Medium: an IPO holding cannot be sold or have seats traded before settlement.
TEST(TestQPoolAudit, UnsettledIpoHoldingIsFrozen)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    Asset ipoShares = giveContractLikeShares("IPOFRZ", QPOOL_ID, 100);
    uint64 hid = t.ipoHolding(pid, ipoShares, 1000000, 500000);
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    h.shares = 100;
    t.getState()->holdings.set(hid, h);

    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_SELL_QX, ipoShares, 1, 10, 100, hid).returnCode,
              QPOOL_ERR_WRONG_STATUS);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 1000, 1000), QPOOL_ERR_WRONG_STATUS);
}

// Medium: deposits cost a fee, refunded on failure.
TEST(TestQPoolAudit, DepositChargesFee)
{
    ContractTestingQPoolVenues t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    int iI, oI, pI;
    ASSERT_EQ(issueAsset(CREATOR, "FEETKN", 0, "0000000", 1000, QPOOL_CONTRACT_INDEX, &iI, &oI, &pI), 1000);
    Asset tok{ CREATOR, assetNameFromString("FEETKN") };

    sint64 before = getBalance(CREATOR);
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, tok, 10, 10, QPOOL_DEPOSIT_FEE - 1).returnCode,
              QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(getBalance(CREATOR), before + (sint64)QPOOL_DEPOSIT_FEE - 1);

    uint64 revenue = t.getStats().pendingRevenue;
    before = getBalance(CREATOR);
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, tok, 10, 10, QPOOL_DEPOSIT_FEE + 5).returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(CREATOR), before + 5);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue + QPOOL_DEPOSIT_FEE);
    EXPECT_EQ(t.getPool(c.poolId).contributorCount, 1ULL); // depositor joined the roster
}

// Medium: a seat buyer must fit on the roster (every seat holder is on it).
TEST(TestQPoolAudit, SeatPurchaseNeedsRosterRoom)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    for (uint64 i = 2; i < QPOOL_MAX_CONTRIBUTORS_PER_POOL; ++i)
    {
        ASSERT_EQ(t.contribute(id::randomValue(), pid, QPOOL_JOIN_FEE + QPOOL_MIN_CONTRIBUTION).returnCode, QPOOL_OK);
    }
    ASSERT_EQ(t.getPool(pid).contributorCount, QPOOL_MAX_CONTRIBUTORS_PER_POOL);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 1000, 1000), QPOOL_OK);
    const sint64 before = getBalance(OUTSIDER);
    EXPECT_EQ(t.buyPosition(OUTSIDER, hid, ALICE, 1000).returnCode, QPOOL_ERR_CAPACITY);
    EXPECT_EQ(getBalance(OUTSIDER), before + 1000);
    // An existing member can still buy.
    EXPECT_EQ(t.buyPosition(BOB, hid, ALICE, 1000).returnCode, QPOOL_OK);
}

// Medium/low: proposal validation that replaced the removed or unsafe paths.
TEST(TestQPoolAudit, ProposalValidation)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 100000);

    // ALLOCATE (kind 6) no longer exists.
    EXPECT_EQ(t.propose(ALICE, pid, 6, t.token(), 1000, 0, 0, hid).returnCode, QPOOL_ERR_INVALID_INPUT);
    // A QX buy must fund exactly price x shares.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QX, t.token(), 100000, 10, 1000, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // A QSWAP buy's budget must exceed the fee QSWAP keeps out of it.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), (uint64)QPOOL_QSWAP_FEE, 10, 0, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // A QSWAP sell's minimum is net of the fee, so it only has to be non-zero.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_SELL_QSWAP, t.token(), 0, 10, 0, hid).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // An IPO buy cannot ask for more seats than exist.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, Asset{ NULL_ID, assetNameFromString("TARGET") },
                        1000000, NUMBER_OF_COMPUTORS + 1, 1, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QX, t.token(), 10000, 10, 1000, 0).returnCode, QPOOL_OK);
}

// Low: a member whose passed proposal lapsed can propose again; the lapsed one
// is closed and its votes released.
TEST(TestQPoolAudit, LapsedProposalIsClosedByTheNextOne)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    t.passProposal(p.proposalId);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0).returnCode,
              QPOOL_ERR_PROPOSAL_PENDING);
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    auto q = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 200000, 50, 0, 0);
    EXPECT_EQ(q.returnCode, QPOOL_OK);
    EXPECT_NE(q.proposalId, p.proposalId);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_EXPIRED);
    EXPECT_EQ(t.getMember(pid, ALICE).lockedForVotes, 0ULL);
    EXPECT_EQ(t.getMember(pid, BOB).lockedForVotes, 0ULL);
}

// Low: QU from an unknown sender is revenue, not stranded.
TEST(TestQPoolAudit, UnknownIncomingQuBecomesRevenue)
{
    ContractTestingQPoolVenues t;
    t.poolWith6040();
    uint64 revenue = t.getStats().pendingRevenue;
    t.incoming(OUTSIDER, 5000, TransferType::standardTransaction);
    EXPECT_EQ(t.getStats().globalUnattributed, 5000ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue + 5000);
}

TEST(TestQPoolAudit, StateSize)
{
    std::cout << "sizeof(QPOOL::StateData) = " << sizeof(QPOOL::StateData) << " bytes" << std::endl;
}

// ======================== End-to-end flows with invariants ========================
// Real venue calls (QX order book, QSWAP pool, a real IPO of the TESTEXD test
// contract) with the contract's books checked after every step:
//   - the QU the contract holds covers everything it owes,
//   - each pool's uncommittedTotal is the sum of its members' balances,
//   - each live holding's costBasis is the sum of its owners' cost,
//   - live holdings' shares add up to what the contract really owns.

namespace
{
static const id TESTEXD_ID(TESTEXD_CONTRACT_INDEX, 0, 0, 0);

// A real IPO needs a contract after QPOOL whose IPO epoch is not before
// QPOOL's construction epoch: before that, the core treats QPOOL as not yet
// built and drops its incoming-transfer callbacks (no refund would reach the
// escrow). The test contracts' epochs are fixed, so these tests only run
// where such a target exists.
static bool ipoTargetAfterQpool()
{
    return TESTEXD_CONTRACT_INDEX > QPOOL_CONTRACT_INDEX
        && contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1
            >= contractDescriptions[QPOOL_CONTRACT_INDEX].constructionEpoch;
}
// The Windows build uses googletest 1.8.1, which has no GTEST_SKIP, so the
// test just reports why it does nothing and returns.
#define QPOOL_REQUIRE_IPO_TARGET() \
    if (!ipoTargetAfterQpool()) \
    { \
        std::cout << "[  NOTE    ] no IPO contract after QPOOL in this build; test not run" << std::endl; \
        return; \
    }

class ContractTestingQPoolFlows : public ContractTestingQPoolVenues
{
public:
    ContractTestingQPoolFlows()
    {
        INIT_CONTRACT(TESTEXD);
        callSystemProcedure(TESTEXD_CONTRACT_INDEX, INITIALIZE);
    }

    Asset testexdShares() const { return Asset{ NULL_ID, assetNameFromString("TESTEXD") }; }

    void enterIpoEpoch() { system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1; }
    void closeIpo()
    {
        finishIPOs();
        system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch;
    }

    // A third party bidding in the IPO by transaction.
    long long userBid(const id& who, long long price, unsigned short quantity)
    {
        increaseEnergy(who, price * quantity);
        return bidInContractIPO(price, quantity, who, spectrumIndex(who), TESTEXD_CONTRACT_INDEX);
    }

    long long seatsOf(const id& who)
    {
        long long n = 0;
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; ++i)
        {
            const IPO* ipo = (const IPO*)contractStates[TESTEXD_CONTRACT_INDEX];
            if (ipo->publicKeys[i] == who) ++n;
        }
        return n;
    }

    QPOOL::ReconcileIpo_output reconcileIpo(const id& from, uint64 holdingId)
    {
        QPOOL::ReconcileIpo_input in{ holdingId };
        QPOOL::ReconcileIpo_output out;
        call(from, QP_RECONCILE_IPO, in, out, 0);
        return out;
    }

    // Propose, pass with Alice and Bob, execute.
    QPOOL::Execute_output proposePassExecute(const id& proposer, uint64 pid, uint64 kind, const Asset& asset,
        uint64 quAmount, uint64 shares, uint64 price, uint64 holdingId)
    {
        auto p = propose(proposer, pid, kind, asset, quAmount, shares, price, holdingId);
        EXPECT_EQ(p.returnCode, QPOOL_OK);
        passProposal(p.proposalId);
        return execute(ALICE, p.proposalId); // only a YES voter may execute
    }

    // Returns the QU the contract holds beyond everything it owes.
    sint64 checkInvariants(const char* where)
    {
        SCOPED_TRACE(where);
        QPOOL::StateData* s = getState();
        uint64 owed = s->pendingRevenue + s->ipoRefundEscrow;

        for (uint64 p = 0; p < QPOOL_MAX_POOLS; ++p)
        {
            QPOOL::Pool pool = s->pools.get(p);
            if (pool.active == 0) continue;
            uint64 sum = 0;
            for (uint64 j = 0; j < pool.contributorCount; ++j)
            {
                QPOOL::Contribution c{ 0, 0, 0, 0, 0 };
                s->contributions.get(QPOOL::ContribKey{ s->members.get(p * QPOOL_MAX_CONTRIBUTORS_PER_POOL + j), p }, c);
                sum += c.uncommitted;
            }
            EXPECT_EQ(sum, pool.uncommittedTotal) << "pool " << p;
            owed += pool.uncommittedTotal;
            // The live-holding list holds exactly the active holdings of this pool.
            for (uint64 j = 0; j < pool.holdingCount; ++j)
            {
                uint64 hid = s->poolHoldings.get(p * QPOOL_MAX_HOLDINGS_PER_POOL + j);
                EXPECT_EQ(s->holdings.get(hid).active, 1ULL);
                EXPECT_EQ(s->holdings.get(hid).poolId, p);
            }
        }

        std::map<uint64, uint64> costSum;
        for (sint64 i = 0; i < (sint64)s->ownership.capacity(); ++i)
        {
            if (s->ownership.isEmptySlot(i)) continue;
            const QPOOL::OwnKey& k = s->ownership.key(i);
            const QPOOL::Ownership& o = s->ownership.value(i);
            QPOOL::Holding h = s->holdings.get(k.holdingId);
            uint128 pending = (uint128)o.cost * (h.payoutPerCostX64 - o.payoutDebtX64);
            owed += o.claimable + pending.high;
            costSum[k.holdingId] += o.cost;
        }

        std::vector<std::pair<Asset, uint64>> sharesSum;
        uint64 activeHoldings = 0;
        for (uint64 hid = 0; hid < s->holdingCount; ++hid)
        {
            QPOOL::Holding h = s->holdings.get(hid);
            if (h.costBasis == 0 && h.active == 0) continue;
            owed += h.ipoAvailable;
            EXPECT_EQ(costSum[hid], h.costBasis) << "holding " << hid;
            if (h.active)
            {
                ++activeHoldings;
                if (h.ipoContractIndex == 0 || h.ipoSettled)
                {
                    bool found = false;
                    for (auto& e : sharesSum)
                        if (e.first.issuer == h.asset.issuer && e.first.assetName == h.asset.assetName) { e.second += h.shares; found = true; }
                    if (!found) sharesSum.push_back({ h.asset, h.shares });
                }
            }
        }
        for (const auto& e : sharesSum)
            EXPECT_EQ((uint64)sharesOf(e.first, QPOOL_ID), e.second);
        uint64 poolHoldingTotal = 0;
        for (uint64 p = 0; p < QPOOL_MAX_POOLS; ++p) poolHoldingTotal += s->pools.get(p).holdingCount;
        EXPECT_EQ(poolHoldingTotal, activeHoldings);

        EXPECT_GE((uint64)getBalance(QPOOL_ID), owed) << "contract cannot cover what it owes";
        EXPECT_EQ(s->venueCallActive, 0ULL);
        checkRecords();
        return getBalance(QPOOL_ID) - (sint64)owed;
    }

    bool onRoster(uint64 poolId, const id& who)
    {
        QPOOL::Pool pool = getState()->pools.get(poolId);
        for (uint64 j = 0; j < pool.contributorCount; ++j)
            if (getState()->members.get(poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL + j) == who) return true;
        return false;
    }

    static std::string keyOf(const id& who, uint64 n)
    {
        return std::string((const char*)&who, sizeof(who)) + std::string((const char*)&n, sizeof(n));
    }

    // Records that must agree with each other: rosters, vote locks, live
    // proposals, payer chains, the active IPO holding, and QX orders.
    void checkRecords()
    {
        QPOOL::StateData* s = getState();

        // Rosters hold no duplicates.
        for (uint64 p = 0; p < s->poolCount && p < QPOOL_MAX_POOLS; ++p)
        {
            QPOOL::Pool pool = s->pools.get(p);
            for (uint64 a = 0; a < pool.contributorCount; ++a)
                for (uint64 b = a + 1; b < pool.contributorCount; ++b)
                    EXPECT_NE(s->members.get(p * QPOOL_MAX_CONTRIBUTORS_PER_POOL + a),
                              s->members.get(p * QPOOL_MAX_CONTRIBUTORS_PER_POOL + b)) << "duplicate in roster of pool " << p;
        }

        // Every vote belongs to a proposal that is still open or passed and to
        // a voter on that pool's roster (or _releaseVotes could not find it),
        // and the locks add up to exactly the votes that back them.
        std::map<std::string, uint64> buyLocks, sellLocks, liveCount;
        for (sint64 i = s->votes.nextElementIndex(NULL_INDEX); i != NULL_INDEX; i = s->votes.nextElementIndex(i))
        {
            const QPOOL::VoteKey& k = s->votes.key(i);
            const QPOOL::VoteChoice& v = s->votes.value(i);
            QPOOL::Proposal p = s->proposals.get(k.proposalId);
            EXPECT_TRUE(p.kind != 0 && (p.status == QPOOL_PROP_OPEN || p.status == QPOOL_PROP_PASSED))
                << "vote left on proposal " << k.proposalId << " with status " << p.status;
            EXPECT_TRUE(onRoster(p.poolId, k.voter)) << "voter not on the roster of pool " << p.poolId;
            if (p.kind <= QPOOL_KIND_BUY_IPO) buyLocks[keyOf(k.voter, p.poolId)] += v.weight;
            else sellLocks[keyOf(k.voter, p.holdingId)] += 1;
            liveCount[keyOf(k.voter, p.poolId)] += 1;
        }
        for (sint64 i = s->contributions.nextElementIndex(NULL_INDEX); i != NULL_INDEX;
             i = s->contributions.nextElementIndex(i))
        {
            const QPOOL::ContribKey& k = s->contributions.key(i);
            const QPOOL::Contribution& c = s->contributions.value(i);
            EXPECT_EQ(c.lockedForVotes, buyLocks[keyOf(k.member, k.poolId)]) << "buy-vote lock drifted";
            EXPECT_EQ(c.liveVotes, liveCount[keyOf(k.member, k.poolId)]) << "live-vote count drifted";
            EXPECT_LE(c.liveVotes, QPOOL_MAX_LIVE_VOTES_PER_MEMBER);
            EXPECT_TRUE(onRoster(k.poolId, k.member)) << "member record without a roster entry";
        }
        // Admission and deposit counters match their records and stay within their caps.
        std::map<uint64, uint64> admittedPerPool, depositsPerPool;
        for (sint64 i = s->admitted.nextElementIndex(NULL_INDEX); i != NULL_INDEX; i = s->admitted.nextElementIndex(i))
            admittedPerPool[s->admitted.key(i).poolId] += 1;
        for (uint64 hid = 0; hid < s->holdingCount; ++hid)
        {
            QPOOL::Holding h = s->holdings.get(hid);
            if (h.active != 0 && h.deposited != 0) depositsPerPool[h.poolId] += 1;
        }
        for (uint64 p = 0; p < s->poolCount && p < QPOOL_MAX_POOLS; ++p)
        {
            QPOOL::Pool pool = s->pools.get(p);
            EXPECT_EQ(pool.admittedCount, admittedPerPool[p]) << "admitted count of pool " << p;
            EXPECT_LE(pool.admittedCount, QPOOL_MAX_ADMITTED_PER_POOL);
            EXPECT_EQ(pool.depositCount, depositsPerPool[p]) << "deposit count of pool " << p;
            EXPECT_LE(pool.depositCount, QPOOL_MAX_DEPOSITS_PER_POOL);
        }
        for (sint64 i = s->ownership.nextElementIndex(NULL_INDEX); i != NULL_INDEX; i = s->ownership.nextElementIndex(i))
        {
            const QPOOL::OwnKey& k = s->ownership.key(i);
            const QPOOL::Ownership& o = s->ownership.value(i);
            EXPECT_EQ(o.voteLocks, sellLocks[keyOf(k.member, k.holdingId)]) << "sell-vote lock drifted";
            EXPECT_TRUE(onRoster(s->holdings.get(k.holdingId).poolId, k.member)) << "owner not on the roster";
        }

        // One live proposal per member per pool, and the member record
        // points at it.
        for (uint64 pid = 0; pid < s->proposalCount && pid < QPOOL_MAX_PROPOSALS; ++pid)
        {
            QPOOL::Proposal p = s->proposals.get(pid);
            if (p.kind == 0 || (p.status != QPOOL_PROP_OPEN && p.status != QPOOL_PROP_PASSED)) continue;
            QPOOL::Contribution c{ 0, 0, 0, 0, 0 };
            EXPECT_TRUE(s->contributions.get(QPOOL::ContribKey{ p.proposer, p.poolId }, c));
            EXPECT_EQ(c.liveProposal, pid + 1) << "proposer has another live proposal besides " << pid;
        }

        // Payer chains: every linked holding is in its payer's chain exactly
        // once, chains end, and nothing unlinked is in a chain.
        std::vector<int> seen(s->holdingCount, 0);
        for (sint64 i = s->payoutSources.nextElementIndex(NULL_INDEX); i != NULL_INDEX;
             i = s->payoutSources.nextElementIndex(i))
        {
            const id payer = s->payoutSources.key(i);
            uint64 next = s->payoutSources.value(i);
            uint64 guard = 0;
            while (next != 0 && next <= s->holdingCount && guard++ <= s->holdingCount)
            {
                QPOOL::Holding h = s->holdings.get(next - 1);
                EXPECT_EQ(h.payer, payer) << "holding " << next - 1 << " in the wrong chain";
                seen[next - 1]++;
                next = h.nextSamePayer;
            }
            EXPECT_EQ(next, 0ULL) << "payer chain does not end";
        }
        for (uint64 hid = 0; hid < s->holdingCount; ++hid)
        {
            QPOOL::Holding h = s->holdings.get(hid);
            EXPECT_EQ(seen[hid], (h.payer != NULL_ID) ? 1 : 0) << "holding " << hid << " chain membership";
            // Only the active IPO holding may have QU in a book.
            if (h.active && h.ipoContractIndex != 0 && h.ipoSettled == 0 && s->activeIpoHolding != hid + 1)
                EXPECT_EQ(h.ipoAtRisk, 0ULL) << "parked IPO holding " << hid << " still has QU at risk";
        }
        if (s->activeIpoHolding != 0)
        {
            QPOOL::Holding h = s->holdings.get(s->activeIpoHolding - 1);
            EXPECT_TRUE(h.active == 1 && h.ipoContractIndex != 0 && h.ipoSettled == 0) << "activeIpoHolding is stale";
        }
        else
        {
            EXPECT_EQ(s->ipoRefundEscrow, 0ULL) << "refunds in escrow with no IPO holding to own them";
        }

        // Execute's QX orders are immediate-or-cancel: nothing of QPOOL's
        // may rest in the book.
        QX::EntityAskOrders_input qin{ QPOOL_ID, 0 };
        QX::EntityAskOrders_output asks;
        callFunction(QX_CONTRACT_INDEX, 4, qin, asks);
        QX::EntityBidOrders_input bin{ QPOOL_ID, 0 };
        QX::EntityBidOrders_output bids;
        callFunction(QX_CONTRACT_INDEX, 5, bin, bids);
        for (uint64 i = 0; i < 256; ++i)
        {
            EXPECT_EQ(asks.orders.get(i).numberOfShares, 0) << "QPOOL ask left resting on QX";
            EXPECT_EQ(bids.orders.get(i).numberOfShares, 0) << "QPOOL bid left resting on QX";
        }
    }

    // TOKEN_ISSUER issues `name` under QX; `toQswap` of them are moved to QSWAP
    // and put into a 1:1 QSWAP pool against the same amount of QU.
    Asset qxAssetWithQswapPool(const char* name, long long total, long long toQswap)
    {
        Asset a = giveQxShares(name, TOKEN_ISSUER, total, total);
        addQswapPool(a, toQswap);
        return a;
    }

    // TOKEN_ISSUER moves `toQswap` of its QX-managed shares of `a` to QSWAP
    // and puts them into a 1:1 QSWAP pool against the same amount of QU.
    void addQswapPool(const Asset& a, long long toQswap)
    {
        QX::TransferShareManagementRights_input mv{ a, toQswap, QSWAP_CONTRACT_INDEX };
        QX::TransferShareManagementRights_output mvOut;
        callQx(TOKEN_ISSUER, 9, mv, mvOut, 1000);
        EXPECT_EQ(mvOut.transferredNumberOfShares, toQswap);

        QSWAP::CreatePool_input cp{ a.issuer, a.assetName };
        QSWAP::CreatePool_output cpOut;
        increaseEnergy(TOKEN_ISSUER, 1000000000LL);
        invokeUserProcedure(QSWAP_CONTRACT_INDEX, 3, cp, cpOut, TOKEN_ISSUER, 1000000000LL);
        EXPECT_TRUE(cpOut.success);

        QSWAP::AddLiquidity_input al{ a.issuer, a.assetName, toQswap, 0, 0 };
        QSWAP::AddLiquidity_output alOut;
        increaseEnergy(TOKEN_ISSUER, toQswap + QSWAP_ADDITIONAL_FEE);
        invokeUserProcedure(QSWAP_CONTRACT_INDEX, 4, al, alOut, TOKEN_ISSUER, toQswap + QSWAP_ADDITIONAL_FEE);
        EXPECT_GT(alOut.userIncreaseLiquidity, 0);
    }
};
}

// IPO won at a clearing price below the bid: the clearing refund and the
// unused budget go back to the members, cost basis ends up equal to what the
// seats cost, dividends arrive, and part of the position sells on QX.
TEST(TestQPoolFlows, IpoWonThenDividendThenPartialSell)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolFlows t;
    t.enterIpoEpoch();
    uint64 pid = t.poolWith6040();

    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_IPO, t.testexdShares(), 200000, 100, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;
    EXPECT_EQ(e.acquired, 100ULL);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 100);
    EXPECT_EQ(t.getHolding(hid).ipoAtRisk, 100000ULL);
    EXPECT_EQ(t.getHolding(hid).ipoAvailable, 100000ULL);
    EXPECT_EQ(t.getHolding(hid).ipoMaxPrice, 2000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 480000ULL);
    EXPECT_EQ(t.getStats().activeIpoHolding, hid + 1);
    EXPECT_TRUE(t.getState()->payoutSources.contains(TESTEXD_ID)); // capacity taken now, not at settlement
    t.checkInvariants("after IPO bid");

    // The rest of the book fills at 500, so the clearing price is 500.
    EXPECT_EQ(t.userBid(OUTSIDER, 500, NUMBER_OF_COMPUTORS - 100), NUMBER_OF_COMPUTORS - 100);
    auto r = t.reconcileIpo(CAROL, hid);
    EXPECT_EQ(r.returnCode, QPOOL_OK);
    EXPECT_EQ(r.seatedShares, 100ULL);
    EXPECT_EQ(r.recovered, 0ULL);
    EXPECT_EQ(t.settleIpo(CAROL, hid).returnCode, QPOOL_ERR_WINDOW_OPEN);

    t.closeIpo();
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 50000ULL); // 100 x (1000 - 500)
    // Paid before settlement fixed the holding's cost: revenue, not the holding.
    uint64 revenueBefore = t.getStats().pendingRevenue;
    t.incoming(TESTEXD_ID, 500, TransferType::qpiDistributeDividends);
    EXPECT_EQ(t.getHolding(hid).totalPayouts, 0ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore + 500);
    auto s = t.settleIpo(CAROL, hid);
    ASSERT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 100ULL);
    EXPECT_EQ(s.returnedToMembers, 150000ULL);
    EXPECT_EQ(t.getHolding(hid).costBasis, 50000ULL);
    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 30000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 570000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 380000ULL);
    EXPECT_EQ(sharesOf(t.testexdShares(), QPOOL_ID), 100);
    t.checkInvariants("after settlement");

    // TESTEXD pays 10 QU per share.
    t.incoming(TESTEXD_ID, 1000, TransferType::qpiDistributeDividends);
    EXPECT_EQ(t.getHolding(hid).totalPayouts, 990ULL);
    t.checkInvariants("after dividend");

    // Sell 50 on QX into Dave's bid at 600.
    QX::AddToBidOrder_input bid{ NULL_ID, t.testexdShares().assetName, 600, 50 };
    QX::AddToBidOrder_output bidOut;
    t.callQx(DAVE, 6, bid, bidOut, 30000);
    ASSERT_EQ(bidOut.addedNumberOfShares, 50);
    auto x = t.proposePassExecute(ALICE, pid, QPOOL_KIND_SELL_QX, t.testexdShares(), 1, 50, 600, hid);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    EXPECT_EQ(x.proceeds, 29610ULL); // 30,000 - QX fee 91 - 1% of 29,909
    EXPECT_EQ(t.getHolding(hid).shares, 50ULL);
    EXPECT_EQ(t.getHolding(hid).active, 1ULL);
    EXPECT_EQ(sharesOf(t.testexdShares(), DAVE), 50);
    t.checkInvariants("after partial sell");

    sint64 before = getBalance(ALICE);
    auto c = t.claimPayout(ALICE, hid);
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    EXPECT_NEAR((double)c.paid, (990.0 + 29610.0) * 0.6, 2.0);
    EXPECT_EQ(getBalance(ALICE), before + (sint64)c.paid);
    t.checkInvariants("after claim");
}

// Outbid completely, reconciled, re-bid inside the mandate, won.
TEST(TestQPoolFlows, IpoOutbidReconciledAndRebid)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolFlows t;
    t.enterIpoEpoch();
    uint64 pid = t.poolWith6040();
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_IPO, t.testexdShares(), 200000, 100, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;

    // A whale takes the whole book at 1,500: every pool slot is refunded.
    EXPECT_EQ(t.userBid(OUTSIDER, 1500, NUMBER_OF_COMPUTORS), NUMBER_OF_COMPUTORS);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 0);
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 100000ULL);
    t.checkInvariants("after being outbid");

    auto r = t.reconcileIpo(CAROL, hid);
    EXPECT_EQ(r.seatedShares, 0ULL);
    EXPECT_EQ(r.recovered, 100000ULL);
    EXPECT_EQ(r.available, 200000ULL);
    EXPECT_EQ(r.atRisk, 0ULL);
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 0ULL);

    EXPECT_EQ(t.rebidIpo(OUTSIDER, hid, 1600, 100).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 2001, 100).returnCode, QPOOL_ERR_ABOVE_CEILING);
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 1600, 101).returnCode, QPOOL_ERR_INVALID_INPUT);
    auto rb = t.rebidIpo(ALICE, hid, 1600, 100);
    ASSERT_EQ(rb.returnCode, QPOOL_OK);
    EXPECT_EQ(rb.bidsRegistered, 100ULL);
    EXPECT_EQ(rb.atRisk, 160000ULL);
    EXPECT_EQ(rb.available, 40000ULL);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 100);
    // Already holding every voted seat: no more.
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 1700, 1).returnCode, QPOOL_ERR_INVALID_INPUT);
    t.checkInvariants("after rebid");

    t.closeIpo(); // clears at 1,500: 100 x 100 refunded
    auto s = t.settleIpo(BOB, hid);
    ASSERT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 100ULL);
    EXPECT_EQ(s.returnedToMembers, 50000ULL);
    EXPECT_EQ(t.getHolding(hid).costBasis, 150000ULL);
    t.checkInvariants("after settlement");
}

// A higher re-bid pushes out the pool's own cheapest slot; the refund is
// folded back into the budget inside the same call.
TEST(TestQPoolFlows, IpoRebidThatEvictsOwnSlotsIsReconciled)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolFlows t;
    t.enterIpoEpoch();
    uint64 pid = t.poolWith6040();
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_IPO, t.testexdShares(), 100000, 50, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;

    EXPECT_EQ(t.userBid(OUTSIDER, 1500, NUMBER_OF_COMPUTORS - 50), NUMBER_OF_COMPUTORS - 50); // book full, pool lowest
    EXPECT_EQ(t.userBid(DAVE, 1600, 10), 10);                                               // pushes out 10 pool slots
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 40);

    auto rb = t.rebidIpo(ALICE, hid, 1100, 10); // its 10 new slots push out 10 of the pool's own 1,000 slots
    ASSERT_EQ(rb.returnCode, QPOOL_OK);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 40);
    EXPECT_EQ(rb.atRisk, 30ULL * 1000 + 10 * 1100);
    EXPECT_EQ(rb.available, 100000ULL - (30 * 1000 + 10 * 1100));
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 0ULL);
    t.checkInvariants("after self-evicting rebid");

    t.closeIpo();
    auto s = t.settleIpo(BOB, hid);
    ASSERT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 40ULL);
    t.checkInvariants("after settlement");
}

// The book never fills, so the IPO fails and every slot is refunded: the
// members get everything back and the holding disappears.
TEST(TestQPoolFlows, FailedIpoReturnsEverything)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolFlows t;
    t.enterIpoEpoch();
    uint64 pid = t.poolWith6040();
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_IPO, t.testexdShares(), 200000, 100, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;

    // A second pool's IPO buy has to wait.
    auto other = t.createPool(CREATOR, POOL_NAME + 1, 0);
    ASSERT_EQ(t.contribute(CAROL, other.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    auto p2 = t.propose(CAROL, other.poolId, QPOOL_KIND_BUY_IPO, t.testexdShares(), 100000, 10, 2000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(p2.returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(CAROL, p2.proposalId, 1).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, p2.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.execute(CAROL, p2.proposalId).returnCode, QPOOL_ERR_IPO_BUSY);
    EXPECT_EQ(t.getMember(other.poolId, CAROL).uncommitted, 400000ULL);
    t.checkInvariants("while one IPO is active");

    t.closeIpo();
    EXPECT_EQ(sharesOf(t.testexdShares(), QPOOL_ID), 0);
    auto s = t.settleIpo(CAROL, hid);
    ASSERT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 0ULL);
    EXPECT_EQ(s.returnedToMembers, 200000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);
    EXPECT_EQ(t.getHolding(hid).found, 0u);
    EXPECT_EQ(t.getStats().activeIpoHolding, 0ULL);
    t.checkInvariants("after failed IPO settled");

    // The waiting proposal can now run, but the auction is over.
    EXPECT_EQ(t.execute(CAROL, p2.proposalId).returnCode, QPOOL_ERR_IPO_REJECTED);
    EXPECT_EQ(t.getMember(other.poolId, CAROL).uncommitted, 400000ULL);
    t.checkInvariants("after late IPO attempt");
}

// Buy and sell through a real QSWAP pool, including a sell that misses its
// minimum (nothing changes) and a buy that misses its slippage bound.
TEST(TestQPoolFlows, QswapBuyAndSell)
{
    ContractTestingQPoolFlows t;
    uint64 pid = t.poolWith6040();
    Asset tok = t.qxAssetWithQswapPool("SWPTKN", 20000000, 10000000);

    // Slippage bound too tight: nothing happens.
    auto bad = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_QSWAP, tok, 500000, 600000, 0, 0);
    EXPECT_EQ(bad.returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    t.checkInvariants("after failed buy");

    // 400,000 of the 500,000 is swapped; QSWAP keeps 100,000.
    auto e = t.proposePassExecute(ALICE, pid, QPOOL_KIND_BUY_QSWAP, tok, 500000, 350000, 0, 0);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;
    EXPECT_GT(e.acquired, 350000ULL);
    EXPECT_LT(e.acquired, 400000ULL);
    EXPECT_EQ((uint64)sharesOf(tok, QPOOL_ID), e.acquired);
    EXPECT_EQ(t.getHolding(hid).costBasis, 500000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 300000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 200000ULL);
    t.checkInvariants("after buy");

    // Sell everything with a minimum the pool cannot meet: nothing sold, nothing lost.
    sint64 contractBefore = getBalance(QPOOL_ID);
    auto miss = t.proposePassExecute(BOB, pid, QPOOL_KIND_SELL_QSWAP, tok, 10000000, e.acquired, 0, hid);
    EXPECT_EQ(miss.returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
    EXPECT_EQ(t.getHolding(hid).shares, e.acquired);
    t.checkInvariants("after missed sell");

    // Bob's sell proposal is still PASSED; Alice proposes a realistic one.
    auto x = t.proposePassExecute(ALICE, pid, QPOOL_KIND_SELL_QSWAP, tok, 200000, e.acquired, 0, hid);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    EXPECT_GT(x.proceeds, 250000ULL); // net of QSWAP's fee and the 1% management fee
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 0);
    EXPECT_EQ(t.getHolding(hid).active, 0ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    t.checkInvariants("after sell");
    EXPECT_EQ(t.claimPayout(ALICE, hid).returnCode, QPOOL_OK);
    EXPECT_EQ(t.claimPayout(BOB, hid).returnCode, QPOOL_OK);
    t.checkInvariants("after claims");
}

// Bought on QX, sold on QSWAP: Execute moves management rights between the
// venues. A failed attempt costs the transfer fee, which comes out of revenue.
TEST(TestQPoolFlows, CrossVenueQxBuyQswapSell)
{
    ContractTestingQPoolFlows t;
    uint64 pid = t.poolWith6040();
    Asset tok = t.qxAssetWithQswapPool("XVTKN", 20000000, 10000000);

    QX::AddToAskOrder_input ask{ tok.issuer, tok.assetName, 1, 300000 };
    QX::AddToAskOrder_output askOut;
    t.callQx(TOKEN_ISSUER, 5, ask, askOut, 0);
    ASSERT_EQ(askOut.addedNumberOfShares, 300000);
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_QX, tok, 300000, 300000, 1, 0);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;
    EXPECT_EQ(e.acquired, 300000ULL);
    t.checkInvariants("after QX buy");

    // QX moves management rights for free and refunds the fee it was sent;
    // that refund must not be booked as revenue (it used to be, every call).
    uint64 revenueBefore = t.getStats().pendingRevenue;
    sint64 balanceBefore = getBalance(QPOOL_ID);
    auto miss = t.proposePassExecute(BOB, pid, QPOOL_KIND_SELL_QSWAP, tok, 10000000, 300000, 0, hid);
    EXPECT_EQ(miss.returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore);
    EXPECT_EQ(getBalance(QPOOL_ID), balanceBefore);
    // Only a YES voter may fire the PASSED proposal again, and a retry moves
    // nothing: the shares already sit with QSWAP.
    EXPECT_EQ(t.execute(OUTSIDER, t.getState()->proposalCount - 1).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.execute(CREATOR, t.getState()->proposalCount - 1).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(t.execute(BOB, t.getState()->proposalCount - 1).returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore);
    t.checkInvariants("after failed cross-venue sell");

    auto x = t.proposePassExecute(ALICE, pid, QPOOL_KIND_SELL_QSWAP, tok, 150000, 300000, 0, hid);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    EXPECT_GT(x.proceeds, 150000ULL);
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 0);
    t.checkInvariants("after cross-venue sell");
}

// Two pools hold the same asset; the issuer's dividend is split by shares.
TEST(TestQPoolFlows, TwoPoolsSameAssetShareIssuerDividend)
{
    ContractTestingQPoolFlows t;
    uint64 pidA = t.poolWith6040();
    auto b = t.createPool(CREATOR, POOL_NAME + 1, 0);
    ASSERT_EQ(t.contribute(CAROL, b.poolId, 500000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    Asset tok = giveQxShares("DUOTKN", TOKEN_ISSUER, 1000, 1000);
    QX::AddToAskOrder_input ask{ tok.issuer, tok.assetName, 1000, 300 };
    QX::AddToAskOrder_output askOut;
    t.callQx(TOKEN_ISSUER, 5, ask, askOut, 0);

    auto ea = t.proposePassExecute(BOB, pidA, QPOOL_KIND_BUY_QX, tok, 200000, 200, 1000, 0);
    ASSERT_EQ(ea.returnCode, QPOOL_OK);
    auto pb = t.propose(CAROL, b.poolId, QPOOL_KIND_BUY_QX, tok, 100000, 100, 1000, 0);
    ASSERT_EQ(t.vote(CAROL, pb.proposalId, 1).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, pb.proposalId).status, QPOOL_PROP_PASSED);
    auto eb = t.execute(CAROL, pb.proposalId);
    ASSERT_EQ(eb.returnCode, QPOOL_OK);
    t.checkInvariants("after both buys");

    t.incoming(TOKEN_ISSUER, 3000, TransferType::standardTransaction); // 10 per share
    EXPECT_EQ(t.getHolding(ea.holdingId).totalPayouts, 1980ULL);
    EXPECT_EQ(t.getHolding(eb.holdingId).totalPayouts, 990ULL);
    t.checkInvariants("after dividend");
}

// The QSWAP slippage bound scales with the money actually assigned: with Bob
// voting NO only Alice's part is swapped, and the voted price still holds.
TEST(TestQPoolFlows, QswapBuyMinimumScalesWithAssignedBudget)
{
    ContractTestingQPoolFlows t;
    uint64 pid = t.poolWith6040();
    Asset tok = t.qxAssetWithQswapPool("SCLTKN", 20000000, 10000000);

    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, tok, 500000, 350000, 0, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(ALICE, p.proposalId, 1).returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(BOB, p.proposalId, 0).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);
    // Alice is assigned 300,000; 200,000 is swapped, so the minimum is
    // 350,000 x 200,000 / 400,000 = 175,000 instead of the full 350,000.
    // Bob voted NO, so he cannot execute it; Alice can.
    EXPECT_EQ(t.execute(BOB, p.proposalId).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    auto e = t.execute(ALICE, p.proposalId);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    EXPECT_GE(e.acquired, 175000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 300000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);
    EXPECT_EQ(t.getHolding(e.holdingId).costBasis, 300000ULL);
    t.checkInvariants("after partial-budget swap");
}

// An IPO holding that has been outbid everywhere no longer blocks other
// pools: the next IPO buy parks it, and it can be settled straight away.
TEST(TestQPoolFlows, OutbidIpoHoldingIsTakenOver)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolFlows t;
    t.enterIpoEpoch();
    uint64 pidA = t.poolWith6040();
    auto ea = t.proposePassExecute(BOB, pidA, QPOOL_KIND_BUY_IPO, t.testexdShares(), 200000, 100, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(ea.returnCode, QPOOL_OK);
    uint64 hidA = ea.holdingId;

    auto b = t.createPool(CREATOR, POOL_NAME + 1, 0);
    ASSERT_EQ(t.contribute(CAROL, b.poolId, 400000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    auto pb = t.propose(CAROL, b.poolId, QPOOL_KIND_BUY_IPO, t.testexdShares(), 100000, 10, 2000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(t.vote(CAROL, pb.proposalId, 1).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, pb.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.execute(CAROL, pb.proposalId).returnCode, QPOOL_ERR_IPO_BUSY); // A still has seats

    EXPECT_EQ(t.userBid(OUTSIDER, 1500, NUMBER_OF_COMPUTORS), NUMBER_OF_COMPUTORS);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 0);
    auto eb = t.execute(CAROL, pb.proposalId);
    ASSERT_EQ(eb.returnCode, QPOOL_OK);
    uint64 hidB = eb.holdingId;
    EXPECT_EQ(t.getStats().activeIpoHolding, hidB + 1);
    EXPECT_EQ(t.seatsOf(QPOOL_ID), 10);
    EXPECT_EQ(t.getHolding(hidA).ipoAvailable, 200000ULL); // its refund was folded back first
    t.checkInvariants("after takeover");

    // A is parked: no more bids, but it can settle now and pays everything back.
    EXPECT_EQ(t.rebidIpo(ALICE, hidA, 1600, 100).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
    auto sa = t.settleIpo(BOB, hidA);
    ASSERT_EQ(sa.returnCode, QPOOL_OK);
    EXPECT_EQ(sa.shares, 0ULL);
    EXPECT_EQ(sa.returnedToMembers, 200000ULL);
    EXPECT_EQ(t.getMember(pidA, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getHolding(hidA).found, 0u);
    EXPECT_EQ(t.getStats().activeIpoHolding, hidB + 1);
    t.checkInvariants("after parked holding settled");

    t.closeIpo(); // clears at 1,500: B's 10 seats at 2,000 get 500 each back
    auto sb = t.settleIpo(CAROL, hidB);
    ASSERT_EQ(sb.returnCode, QPOOL_OK);
    EXPECT_EQ(sb.shares, 10ULL);
    EXPECT_EQ(sb.returnedToMembers, 85000ULL);
    EXPECT_EQ(t.getHolding(hidB).costBasis, 15000ULL);
    t.checkInvariants("after B settled");
}

// H1: an IPO holding whose vote named another contract's share asset must
// not take the shares a different holding already owns.
TEST(TestQPoolAudit, MisnamedIpoCannotTakeAnotherHoldingsShares)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    Asset x = giveContractLikeShares("CTRX", QPOOL_ID, 10);

    // H1: a settled IPO holding that owns those 10 shares.
    uint64 h1 = t.ipoHolding(pid, x, 10000, 0);
    QPOOL::Holding h = t.getState()->holdings.get(h1);
    h.ipoSettled = 1; h.shares = 10; h.ipoAvailable = 0;
    t.getState()->holdings.set(h1, h);
    t.getState()->activeIpoHolding = 0;

    // H2: another pool's... here the same pool's, IPO holding naming "CTRX".
    uint64 h2 = t.ipoHolding(pid, x, 20000, 0);
    auto s2 = t.settleIpo(CAROL, h2);
    ASSERT_EQ(s2.returnCode, QPOOL_OK);
    EXPECT_EQ(s2.shares, 0ULL);
    EXPECT_EQ(s2.returnedToMembers, 20000ULL);
    EXPECT_EQ(t.getHolding(h1).shares, 10ULL);
    EXPECT_EQ(t.getHolding(h2).found, 0u);
}

// M5: an offer can be replaced at any time, so a buyer names the units they
// expect and a switched offer is refused with the payment returned.
TEST(TestQPoolAudit, BuyerGetsTheOfferTheyExpected)
{
    ContractTestingQPoolVenues t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 100000);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 30000, 5000), QPOOL_OK);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 1, 5000), QPOOL_OK); // switched before the buy lands

    sint64 before = getBalance(CAROL);
    EXPECT_EQ(t.buyPosition(CAROL, hid, ALICE, 5000, 30000).returnCode, QPOOL_ERR_OFFER_CHANGED);
    EXPECT_EQ(getBalance(CAROL), before + 5000); // helper funded 5000; all of it came back
    EXPECT_EQ(t.getPosition(hid, CAROL).cost, 0ULL);
    auto ok = t.buyPosition(CAROL, hid, ALICE, 5000 + QPOOL_JOIN_FEE, 1); // Carol is new: join fee
    EXPECT_EQ(ok.returnCode, QPOOL_OK);
    EXPECT_EQ(ok.costUnitsBought, 1ULL);
}

// M4: shares a user moved under QPOOL's management but did not deposit can
// be moved back out, and only by their owner.
TEST(TestQPoolAudit, UndepositedSharesCanBeReleased)
{
    ContractTestingQPoolVenues t;
    Asset tok = giveQxShares("RELTKN", CAROL, 1000, 1000);
    QX::TransferShareManagementRights_input mv{ tok, 600, QPOOL_CONTRACT_INDEX };
    QX::TransferShareManagementRights_output mvOut;
    t.callQx(CAROL, 9, mv, mvOut, 0);
    ASSERT_EQ(mvOut.transferredNumberOfShares, 600);

    QPOOL::ReleaseShares_input in{ tok, 700, QX_CONTRACT_INDEX };
    QPOOL::ReleaseShares_output out;
    t.call(CAROL, QP_RELEASE_SHARES, in, out, 1000);
    EXPECT_EQ(out.returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);
    in.numberOfShares = 600;
    t.call(OUTSIDER, QP_RELEASE_SHARES, in, out, 1000);
    EXPECT_EQ(out.returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);

    sint64 before = getBalance(CAROL);
    sint64 qpoolBefore = getBalance(QPOOL_ID);
    t.call(CAROL, QP_RELEASE_SHARES, in, out, 1000);
    EXPECT_EQ(out.returnCode, QPOOL_OK);
    EXPECT_EQ(out.transferredNumberOfShares, 600);
    EXPECT_EQ(numberOfPossessedShares(tok.assetName, tok.issuer, CAROL, CAROL, QX_CONTRACT_INDEX, QX_CONTRACT_INDEX), 1000);
    EXPECT_EQ(numberOfPossessedShares(tok.assetName, tok.issuer, CAROL, CAROL, QPOOL_CONTRACT_INDEX, QPOOL_CONTRACT_INDEX), 0);
    EXPECT_GE(getBalance(CAROL), before);          // call() funded the 1000; at most that was spent
    EXPECT_EQ(getBalance(QPOOL_ID), qpoolBefore);  // QPOOL keeps nothing
}

// ======================== Randomized long run ========================
// Seeded random operations by eight people across three pools (one of them
// permissioned), against a live QX book (asks from the issuer, bids from a
// market maker), a QSWAP pool and dividends from the issuer, with END_EPOCH
// running now and then. After every step all of checkInvariants() must hold,
// and every call is checked from the caller's side:
//   - a refused call gave back everything that was attached,
//   - a successful call moved exactly the QU it reports,
//   - Execute moved the contract's QU and shares exactly as it reports.
// At the end the QU the contract holds beyond what it owes must still be
// rounding dust, and every kind of operation must have succeeded often
// enough for the run to mean something.

namespace
{
static id fuzzPerson(uint64 i) { return id(1000 + i, 77, 77, 77); }

static Asset issueQxSharesTo(const char* name, const id& issuer, long long total,
    const std::vector<std::pair<id, long long>>& gifts)
{
    int issuanceIndex, ownershipIndex, possessionIndex, dstO, dstP;
    EXPECT_EQ(issueAsset(issuer, name, 0, "0000000", total, QX_CONTRACT_INDEX,
        &issuanceIndex, &ownershipIndex, &possessionIndex), total);
    for (const auto& g : gifts)
        EXPECT_TRUE(transferShareOwnershipAndPossession(ownershipIndex, possessionIndex, g.first, g.second,
            &dstO, &dstP, true));
    return Asset{ issuer, assetNameFromString(name) };
}

class QPoolRandomRun : public ContractTestingQPoolFlows
{
public:
    std::mt19937_64 rng;
    std::vector<id> people;
    std::vector<uint64> pools;
    std::vector<uint64> proposals;
    std::vector<Asset> tokens;
    const id maker = id(2000, 77, 77, 77);
    std::map<std::string, uint64> succeeded;
    std::map<std::string, uint64> refused; // Execute outcomes other than OK, by kind and code
    sint64 maxSurplus = 0;

    explicit QPoolRandomRun(uint64 seed) : rng(seed)
    {
        for (uint64 i = 0; i < 8; ++i) people.push_back(fuzzPerson(i));
        tokens.push_back(qxAssetWithQswapPool("FZA", 20000000, 10000000));
        tokens.push_back(issueQxSharesTo("FZB", TOKEN_ISSUER, 10000000,
            { { people[0], 50000 }, { people[1], 50000 }, { people[2], 50000 } }));
        for (uint64 i = 0; i < 3; ++i)
        {
            auto c = createPool(CREATOR, POOL_NAME + i, i == 2 ? 1 : 0);
            EXPECT_EQ(c.returnCode, QPOOL_OK);
            pools.push_back(c.poolId);
        }
        for (uint64 i = 0; i < people.size(); i += 2)
            EXPECT_EQ(setAdmission(CREATOR, pools[2], people[i], 1), QPOOL_OK);
        increaseEnergy(maker, 1000000000000LL);
        for (int i = 0; i < 8; ++i) opMarket();
    }

    uint64 pick(uint64 n) { return n ? rng() % n : 0; }
    bool chance(uint64 percent) { return pick(100) < percent; }
    template <typename T> const T& any(const std::vector<T>& v) { return v[pick(v.size())]; }

    // Call a QPOOL procedure with `reward` attached; return the change in the
    // caller's balance.
    template <typename I, typename O>
    sint64 run(const id& from, unsigned short proc, const I& in, O& out, sint64 reward)
    {
        increaseEnergy(from, reward);
        sint64 before = getBalance(from);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, proc, in, out, from, reward);
        return getBalance(from) - before;
    }

    void done(const char* op, uint32 rc, sint64 delta, sint64 expectedOnOk)
    {
        if (rc == QPOOL_OK)
        {
            ++succeeded[op];
            EXPECT_EQ(delta, expectedOnOk) << op << " moved the wrong amount";
        }
        else
        {
            ++refused[std::string(op) + ":" + std::to_string(rc)];
            EXPECT_EQ(delta, 0) << op << " was refused with " << rc << " but kept QU";
        }
    }

    void opMarket()
    {
        const Asset& a = any(tokens);
        if (chance(40))
        {
            QX::AddToAskOrder_input ask{ a.issuer, a.assetName, (sint64)(95 + pick(40)), (sint64)(1 + pick(5000)) };
            QX::AddToAskOrder_output out;
            callQx(TOKEN_ISSUER, 5, ask, out, 0);
        }
        else
        {
            sint64 price = (sint64)(70 + pick(30)), n = (sint64)(1 + pick(5000));
            QX::AddToBidOrder_input bid{ a.issuer, a.assetName, price, n };
            QX::AddToBidOrder_output out;
            callQx(maker, 6, bid, out, price * n);
        }
    }

    void opContribute()
    {
        const id& who = any(people);
        uint64 pid = any(pools);
        bool existed = getState()->contributions.contains(QPOOL::ContribKey{ who, pid });
        uint64 before = getMember(pid, who).uncommitted;
        uint64 amount = chance(10) ? pick(QPOOL_MIN_CONTRIBUTION) : QPOOL_MIN_CONTRIBUTION + pick(2000000);
        uint64 attach = amount + ((existed || chance(10)) ? 0 : QPOOL_JOIN_FEE);
        QPOOL::Contribute_input in{ pid };
        QPOOL::Contribute_output out;
        sint64 d = run(who, QP_CONTRIBUTE, in, out, (sint64)attach);
        done("contribute", out.returnCode, d, -(sint64)attach);
        if (out.returnCode == QPOOL_OK)
            EXPECT_EQ(getMember(pid, who).uncommitted, before + attach - (existed ? 0 : QPOOL_JOIN_FEE));
    }

    void opWithdraw()
    {
        const id& who = any(people);
        uint64 pid = any(pools);
        auto m = getMember(pid, who);
        uint64 amount = 1 + pick(m.uncommitted + 1000);
        QPOOL::WithdrawUncommitted_input in{ pid, amount };
        QPOOL::WithdrawUncommitted_output out;
        sint64 d = run(who, QP_WITHDRAW, in, out, chance(20) ? 500 : 0);
        done("withdraw", out.returnCode, d, (sint64)amount);
        if (out.returnCode == QPOOL_OK)
        {
            auto after = getMember(pid, who);
            EXPECT_EQ(after.uncommitted, m.uncommitted - amount);
            EXPECT_GE(after.uncommitted, after.lockedForVotes) << "withdrew capital that backs a vote";
        }
    }

    void submit(const id& who, const QPOOL::Propose_input& in, const char* op)
    {
        QPOOL::Propose_output out;
        sint64 d = run(who, QP_PROPOSE, in, out, chance(10) ? 777 : 0);
        done(op, out.returnCode, d, 0);
        if (out.returnCode == QPOOL_OK) proposals.push_back(out.proposalId);
    }

    void opProposeBuy()
    {
        QPOOL::Propose_input in{};
        in.poolId = any(pools);
        in.asset = any(tokens);
        in.kind = chance(70) ? QPOOL_KIND_BUY_QX : QPOOL_KIND_BUY_QSWAP;
        if (in.kind == QPOOL_KIND_BUY_QX)
        {
            in.price = 95 + pick(45);
            in.shares = 1 + pick(3000);
            in.quAmount = in.price * in.shares + (chance(5) ? 1 : 0);
        }
        else
        {
            in.quAmount = 100000 + pick(700000);
            in.shares = 1 + pick(in.quAmount); // sometimes more than the pool can give
        }
        submit(any(people), in, "proposeBuy");
    }

    void opProposeSell()
    {
        uint64 pid = any(pools);
        QPOOL::Pool pool = getState()->pools.get(pid);
        if (pool.holdingCount == 0) return;
        uint64 hid = getState()->poolHoldings.get(pid * QPOOL_MAX_HOLDINGS_PER_POOL + pick(pool.holdingCount));
        QPOOL::Holding h = getState()->holdings.get(hid);
        QPOOL::Propose_input in{};
        in.poolId = pid;
        in.kind = chance(60) ? QPOOL_KIND_SELL_QX : QPOOL_KIND_SELL_QSWAP;
        in.asset = h.asset;
        in.holdingId = hid;
        in.shares = 1 + pick(h.shares);
        if (in.kind == QPOOL_KIND_SELL_QX)
        {
            in.price = 50 + pick(50);
            in.quAmount = 1 + pick(in.price * in.shares);
        }
        else
        {
            in.quAmount = 1 + pick(in.shares / 2 + 1);
        }
        submit(any(people), in, "proposeSell");
    }

    // Mostly a proposal in the given status, sometimes any at all.
    bool pickProposal(uint64 status, uint64& pid)
    {
        if (proposals.empty()) return false;
        std::vector<uint64> match;
        for (uint64 x : proposals)
            if (getState()->proposals.get(x).status == status) match.push_back(x);
        pid = (!match.empty() && chance(85)) ? any(match) : any(proposals);
        return true;
    }

    // Mostly someone on the proposal's roster, sometimes anyone.
    id pickVoter(uint64 proposalId)
    {
        QPOOL::Pool pool = getState()->pools.get(getState()->proposals.get(proposalId).poolId);
        if (pool.contributorCount == 0 || chance(15)) return any(people);
        return getState()->members.get(getState()->proposals.get(proposalId).poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL
            + pick(pool.contributorCount));
    }

    void castVote(uint64 pid, const id& who, uint64 approve)
    {
        QPOOL::Vote_input in{ pid, approve };
        QPOOL::Vote_output out;
        sint64 d = run(who, QP_VOTE, in, out, chance(10) ? 300 : 0);
        done("vote", out.returnCode, d, 0);
    }

    void opVote()
    {
        uint64 pid;
        if (!pickProposal(QPOOL_PROP_OPEN, pid)) return;
        castVote(pid, pickVoter(pid), chance(75) ? 1ULL : 0ULL);
    }

    void tallyOne(uint64 pid)
    {
        QPOOL::Tally_input in{ pid };
        QPOOL::Tally_output out;
        sint64 d = run(any(people), QP_TALLY, in, out, chance(10) ? 300 : 0);
        done("tally", out.returnCode, d, 0);
    }

    void opTally()
    {
        uint64 pid;
        if (pickProposal(QPOOL_PROP_OPEN, pid)) tallyOne(pid);
    }

    // A whole roster turns out for one open proposal, the window closes and
    // it is tallied -- and often executed straight away.
    void opRally()
    {
        uint64 pid;
        if (!pickProposal(QPOOL_PROP_OPEN, pid)) return;
        QPOOL::Proposal p = getState()->proposals.get(pid);
        QPOOL::Pool pool = getState()->pools.get(p.poolId);
        for (uint64 j = 0; j < pool.contributorCount; ++j)
            if (chance(80))
                castVote(pid, getState()->members.get(p.poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL + j),
                    chance(85) ? 1ULL : 0ULL);
        advanceTicks(QPOOL_VOTE_WINDOW + 1);
        tallyOne(pid);
        if (getState()->proposals.get(pid).status == QPOOL_PROP_PASSED && chance(70)) executeOne(pid);
    }

    void opExecute()
    {
        uint64 pid;
        if (pickProposal(QPOOL_PROP_PASSED, pid)) executeOne(pid);
    }

    // Mostly a YES voter on the proposal (only they may execute), sometimes anyone.
    id pickExecutor(uint64 pid, bool& yesVoter)
    {
        std::vector<id> yes;
        auto& votes = getState()->votes;
        for (sint64 i = votes.nextElementIndex(NULL_INDEX); i != NULL_INDEX; i = votes.nextElementIndex(i))
            if (votes.key(i).proposalId == pid && votes.value(i).approve != 0) yes.push_back(votes.key(i).voter);
        id who = (yes.empty() || chance(15)) ? any(people) : any(yes);
        yesVoter = false;
        for (const id& y : yes) if (y == who) yesVoter = true;
        return who;
    }

    void executeOne(uint64 pid)
    {
        QPOOL::Proposal p = getState()->proposals.get(pid);
        Asset asset = p.asset;
        if (p.kind >= QPOOL_KIND_SELL_QSWAP) asset = getState()->holdings.get(p.holdingId).asset;
        sint64 balBefore = getBalance(QPOOL_ID);
        sint64 sharesBefore = sharesOf(asset, QPOOL_ID);
        uint64 revBefore = getState()->pendingRevenue;
        uint64 activeBefore = getState()->activeIpoHolding;
        uint64 poolUncommittedBefore = getState()->pools.get(p.poolId).uncommittedTotal;

        QPOOL::Execute_input in{ pid };
        QPOOL::Execute_output out;
        bool yesVoter = false;
        const id who = pickExecutor(pid, yesVoter);
        sint64 d = run(who, QP_EXECUTE, in, out, chance(10) ? 300 : 0);
        if (!yesVoter) EXPECT_NE(out.returnCode, QPOOL_OK) << "someone who did not vote YES executed";
        sint64 dBal = getBalance(QPOOL_ID) - balBefore;
        sint64 dShares = sharesOf(asset, QPOOL_ID) - sharesBefore;
        sint64 dRev = (sint64)getState()->pendingRevenue - (sint64)revBefore;
        if (out.returnCode != QPOOL_OK)
        {
            done(p.kind <= QPOOL_KIND_BUY_IPO ? "execBuy" : "execSell", out.returnCode, d, 0);
            EXPECT_EQ(dShares, 0) << "failed Execute moved shares";
            EXPECT_EQ(dBal, dRev) << "failed Execute moved QU other than a booked fee loss";
            return;
        }
        if (p.kind == QPOOL_KIND_BUY_IPO)
        {
            done("executeIpo", out.returnCode, d, 0);
            if (activeBefore != 0) ++succeeded["takeover"];
            QPOOL::Holding h = getState()->holdings.get(out.holdingId);
            EXPECT_EQ(dShares, 0);
            EXPECT_EQ(h.shares, 0ULL);
            EXPECT_EQ(h.ipoAvailable + h.ipoAtRisk, h.costBasis) << "IPO budget split wrongly";
            EXPECT_EQ(poolUncommittedBefore - getState()->pools.get(p.poolId).uncommittedTotal, h.costBasis);
            EXPECT_EQ(getState()->activeIpoHolding, out.holdingId + 1);
        }
        else if (p.kind <= QPOOL_KIND_BUY_IPO)
        {
            done("executeBuy", out.returnCode, d, 0);
            QPOOL::Holding h = getState()->holdings.get(out.holdingId);
            EXPECT_EQ((uint64)dShares, out.acquired);
            EXPECT_EQ(h.shares, out.acquired);
            // Members paid costBasis: what the venue took, plus rounding to revenue.
            EXPECT_EQ(-dBal + dRev, (sint64)h.costBasis);
            EXPECT_EQ(poolUncommittedBefore - getState()->pools.get(p.poolId).uncommittedTotal, h.costBasis);
        }
        else
        {
            done("executeSell", out.returnCode, d, 0);
            EXPECT_LT(dShares, 0);
            // Every QU that came in is either the members' proceeds or a fee.
            EXPECT_EQ(dBal, (sint64)out.proceeds + dRev);
        }
    }

    void opAdvance()
    {
        uint64 r = pick(10);
        advanceTicks(r < 6 ? pick(3600) : r < 9 ? QPOOL_VOTE_WINDOW / 2 + pick(QPOOL_VOTE_WINDOW) : QPOOL_EXECUTE_WINDOW + 1);
    }

    void opClaim()
    {
        if (getState()->holdingCount == 0) return;
        QPOOL::ClaimPayout_input in{ pick(getState()->holdingCount) };
        QPOOL::ClaimPayout_output out;
        sint64 d = run(any(people), QP_CLAIM_PAYOUT, in, out, chance(10) ? 50 : 0);
        done("claim", out.returnCode, d, (sint64)out.paid);
        if (out.returnCode == QPOOL_OK) EXPECT_GT(out.paid, 0ULL);
    }

    void opOffer()
    {
        if (getState()->holdingCount == 0) return;
        uint64 hid = pick(getState()->holdingCount);
        const id& who = any(people);
        QPOOL::Ownership own{ 0, uint128(0, 0), 0, 0 };
        uint64 cost = getState()->ownership.get(QPOOL::OwnKey{ who, hid }, own) ? own.cost : 0;
        uint64 units = (cost && chance(90)) ? 1 + pick(cost) : 1 + pick(1000);
        QPOOL::OfferPosition_input in{ hid, units, 1 + pick(units * 2) };
        QPOOL::OfferPosition_output out;
        sint64 d = run(who, QP_OFFER_POSITION, in, out, chance(10) ? 100 : 0);
        done("offer", out.returnCode, d, 0);
        if (chance(10))
        {
            QPOOL::CancelOffer_input cin{ hid };
            QPOOL::CancelOffer_output cout;
            sint64 cd = run(who, QP_CANCEL_OFFER, cin, cout, chance(50) ? 100 : 0);
            done("cancelOffer", cout.returnCode, cd, 0);
        }
    }

    void opBuyPosition()
    {
        auto& offers = getState()->offers;
        std::vector<sint64> slots;
        for (sint64 i = offers.nextElementIndex(NULL_INDEX); i != NULL_INDEX; i = offers.nextElementIndex(i))
            slots.push_back(i);
        if (slots.empty()) return;
        sint64 slot = any(slots);
        const QPOOL::OfferKey k = offers.key(slot);
        const QPOOL::Offer f = offers.value(slot);
        const id& buyer = any(people);
        // A buyer new to the pool also pays the join fee (sometimes forgets).
        const uint64 joinFee = onRoster(getState()->holdings.get(k.holdingId).poolId, buyer) ? 0 : QPOOL_JOIN_FEE;
        uint64 pay = chance(10) ? f.askPrice - 1 : f.askPrice + (chance(20) ? pick(100) : 0);
        if (joinFee != 0 && chance(90)) pay += joinFee;
        uint64 units = chance(5) ? f.costUnits + 1 : f.costUnits;
        sint64 sellerBefore = getBalance(k.seller);
        uint64 revBefore = getState()->pendingRevenue;
        QPOOL::BuyPosition_input in{ k.holdingId, k.seller, units };
        QPOOL::BuyPosition_output out;
        sint64 d = run(buyer, QP_BUY_POSITION, in, out, (sint64)pay);
        done("buyPosition", out.returnCode, d, -(sint64)(f.askPrice + joinFee));
        if (out.returnCode == QPOOL_OK)
        {
            uint64 fee = f.askPrice * QPOOL_MANAGEMENT_PERMILLE / 1000;
            EXPECT_EQ(getBalance(k.seller) - sellerBefore, (sint64)(f.askPrice - fee));
            EXPECT_EQ(getState()->pendingRevenue - revBefore, fee + joinFee);
            EXPECT_TRUE(onRoster(getState()->holdings.get(k.holdingId).poolId, buyer));
        }
    }

    void opIncoming()
    {
        uint64 amount = 1 + pick(200000);
        if (chance(85)) incoming(TOKEN_ISSUER, (sint64)amount, TransferType::standardTransaction);
        else incoming(id(3000 + pick(4), 77, 77, 77), (sint64)amount, TransferType::standardTransaction);
    }

    sint64 underManager(const Asset& a, const id& who, uint16 manager)
    {
        return numberOfPossessedShares(a.assetName, a.issuer, who, who, manager, manager);
    }

    void opDeposit()
    {
        const id& who = people[pick(3)];
        const Asset& b = tokens[1];
        sint64 underQx = underManager(b, who, QX_CONTRACT_INDEX);
        if (underQx > 0 && (underManager(b, who, QPOOL_CONTRACT_INDEX) == 0 || chance(50)))
        {
            QX::TransferShareManagementRights_input mv{ b, (sint64)(1 + pick(underQx)), QPOOL_CONTRACT_INDEX };
            QX::TransferShareManagementRights_output mvOut;
            callQx(who, 9, mv, mvOut, 0);
        }
        uint64 amount = 1 + pick((uint64)underManager(b, who, QPOOL_CONTRACT_INDEX) + 10);
        QPOOL::DepositHoldingAsset_input in{ any(pools), b, amount, 1 + pick(1000000) };
        QPOOL::DepositHoldingAsset_output out;
        sint64 d = run(who, QP_DEPOSIT_ASSET, in, out, (sint64)QPOOL_DEPOSIT_FEE + (chance(20) ? 5000 : 0));
        done("deposit", out.returnCode, d, -(sint64)QPOOL_DEPOSIT_FEE);
    }

    void opRelease()
    {
        const id& who = people[pick(3)];
        const Asset& b = tokens[1];
        QPOOL::ReleaseShares_input in{ b, (sint64)(1 + pick((uint64)underManager(b, who, QPOOL_CONTRACT_INDEX) + 5)),
            QX_CONTRACT_INDEX };
        QPOOL::ReleaseShares_output out;
        sint64 d = run(who, QP_RELEASE_SHARES, in, out, 1000);
        done("release", out.returnCode, d, -100); // QX's management-transfer fee
    }

    void opEndEpoch()
    {
        sint64 before = getBalance(QPOOL_ID);
        uint64 revBefore = getState()->pendingRevenue;
        endEpoch();
        EXPECT_EQ(before - getBalance(QPOOL_ID), (sint64)(revBefore - getState()->pendingRevenue));
        ++succeeded["endEpoch"];
    }

    void step()
    {
        uint64 r = pick(100);
        if (r < 12) opContribute();
        else if (r < 17) opWithdraw();
        else if (r < 25) opProposeBuy();
        else if (r < 31) opProposeSell();
        else if (r < 41) opVote();
        else if (r < 45) opTally();
        else if (r < 53) opRally();
        else if (r < 64) opExecute();
        else if (r < 70) opAdvance();
        else if (r < 76) opClaim();
        else if (r < 80) opOffer();
        else if (r < 84) opBuyPosition();
        else if (r < 87) opIncoming();
        else if (r < 93) opMarket();
        else if (r < 96) opDeposit();
        else if (r < 98) opRelease();
        else opEndEpoch();
    }
};
}

TEST(TestQPoolFlows, RandomizedLongRunKeepsTheBooks)
{
    const uint64 seeds[] = { 1, 2, 3, 4 };
    const int steps = 2500;
    const char* ops[] = { "contribute", "withdraw", "proposeBuy", "proposeSell", "vote", "tally",
                          "executeBuy", "executeSell", "claim", "offer", "buyPosition", "deposit",
                          "release", "endEpoch" };
    std::map<std::string, uint64> total;
    for (uint64 seed : seeds)
    {
        SCOPED_TRACE("seed " + std::to_string(seed));
        QPoolRandomRun t(seed);
        for (int i = 0; i < steps; ++i)
        {
            t.step();
            sint64 surplus = t.checkInvariants(("step " + std::to_string(i)).c_str());
            if (surplus > t.maxSurplus) t.maxSurplus = surplus;
            if (::testing::Test::HasFailure()) break;
        }
        // Rounding leaves at most about one QU per owner per payout event.
        EXPECT_LE(t.maxSurplus, steps * 16) << "QU is accumulating unattributed in the contract";
        for (const char* op : ops)
        {
            EXPECT_GE(t.succeeded[op], 1u) << op << " never succeeded in this run";
            total[op] += t.succeeded[op];
        }
        std::string summary;
        for (const auto& e : t.succeeded) summary += e.first + "=" + std::to_string(e.second) + " ";
        for (const auto& e : t.refused) summary += "| " + e.first + "=" + std::to_string(e.second) + " ";
        std::cout << "seed " << seed << ": " << summary << " max surplus " << t.maxSurplus << std::endl;
        if (::testing::Test::HasFailure()) return;
    }
    for (const char* op : ops)
        EXPECT_GE(total[op], 10u) << op << " hardly ever succeeded; the run is not testing it";
}

// Randomized IPO auction: three pools bid for the same contract against
// outside bidders -- proposing, voting, executing, re-bidding, reconciling,
// taking over from an outbid holding and settling parked ones -- while
// members keep contributing and withdrawing. While the auction runs, after
// every step:
//   - the active holding's at-risk QU is exactly the value of the
//     contract's seats in the book plus the refunds in the escrow,
//   - every IPO holding's budget is either available or at risk, nothing lost,
//   - the contract never holds more seats than voted, or seats above the
//     voted per-seat ceiling, and holds none without an active holding.
// Then the auction closes and everything is settled: the contract owns
// exactly the seats it won, the winning holding's cost is what those seats
// cost at the clearing price (plus less than 1 QU of rounding per owner),
// the contract's dividends reach it, and all invariants hold. The last case
// rarely bids, so the book does not fill and the IPO fails.
namespace
{
class QPoolIpoRandomRun : public QPoolRandomRun
{
public:
    std::vector<id> bidders;
    uint64 bidPercent;   // how often outsiders bid
    uint64 pricePercent; // how high, relative to the active holding's ceiling

    QPoolIpoRandomRun(uint64 seed, uint64 bidPercentIn, uint64 pricePercentIn)
        : QPoolRandomRun(seed), bidPercent(bidPercentIn), pricePercent(pricePercentIn)
    {
        enterIpoEpoch();
        for (uint64 i = 0; i < 5; ++i) bidders.push_back(id(4000 + i, 77, 77, 77));
        for (uint64 pid : pools)
            for (const id& who : people)
                contribute(who, pid, 300000 + pick(1500000) + QPOOL_JOIN_FEE);
    }

    id pickMember(uint64 poolId)
    {
        QPOOL::Pool pool = getState()->pools.get(poolId);
        if (pool.contributorCount == 0 || chance(10)) return any(people);
        return getState()->members.get(poolId * QPOOL_MAX_CONTRIBUTORS_PER_POOL + pick(pool.contributorCount));
    }

    void opProposeIpo()
    {
        uint64 pid = any(pools);
        QPOOL::Pool pool = getState()->pools.get(pid);
        if (pool.uncommittedTotal < 2) return;
        QPOOL::Propose_input in{};
        in.poolId = pid;
        in.kind = QPOOL_KIND_BUY_IPO;
        in.asset = testexdShares();
        in.holdingId = TESTEXD_CONTRACT_INDEX;
        in.quAmount = 1 + pick(pool.uncommittedTotal);
        in.shares = 1 + pick(200);
        if (in.shares > in.quAmount) in.shares = in.quAmount;
        in.price = 1 + pick(in.quAmount / in.shares);
        submit(pickMember(pid), in, "proposeIpo");
    }

    // Priced relative to the active holding's ceiling, so how often pools
    // are outbid depends on the case.
    void opOutsiderBid()
    {
        uint64 active = getState()->activeIpoHolding;
        uint64 ceiling = active ? getState()->holdings.get(active - 1).ipoMaxPrice : 1000;
        userBid(any(bidders), (long long)(1 + pick(ceiling * pricePercent / 100 + 2)), (unsigned short)(1 + pick(300)));
    }

    void opRebid()
    {
        uint64 active = getState()->activeIpoHolding;
        if (active == 0) return;
        QPOOL::Holding h = getState()->holdings.get(active - 1);
        QPOOL::RebidIpo_input in{ active - 1, 1 + pick(h.ipoMaxPrice + 10), 1 + pick(h.ipoQuantity + 2) };
        QPOOL::RebidIpo_output out;
        sint64 d = run(pickMember(h.poolId), QP_REBID_IPO, in, out, chance(10) ? 100 : 0);
        done("rebid", out.returnCode, d, 0);
    }

    void opReconcile()
    {
        uint64 active = getState()->activeIpoHolding;
        QPOOL::ReconcileIpo_input in{ active ? active - 1 : pick(getState()->holdingCount + 1) };
        QPOOL::ReconcileIpo_output out;
        sint64 d = run(any(people), QP_RECONCILE_IPO, in, out, 0);
        done("reconcile", out.returnCode, d, 0);
    }

    void opSettle()
    {
        if (getState()->holdingCount == 0) return;
        QPOOL::SettleIpo_input in{ pick(getState()->holdingCount) };
        QPOOL::SettleIpo_output out;
        sint64 d = run(any(people), QP_SETTLE_IPO, in, out, 0);
        done("settle", out.returnCode, d, 0);
    }

    void ipoStep()
    {
        uint64 r = pick(100);
        if (r < 10) opProposeIpo();
        else if (r < 22) opRally();
        else if (r < 32) opExecute();
        else if (r < 32 + bidPercent) opOutsiderBid();
        else if (r < 70) opRebid();
        else if (r < 77) opReconcile();
        else if (r < 83) opSettle();
        else if (r < 89) opContribute();
        else if (r < 95) opWithdraw();
        else opVote();
    }

    void checkAuction()
    {
        QPOOL::StateData* s = getState();
        const IPO* ipo = (const IPO*)contractStates[TESTEXD_CONTRACT_INDEX];
        uint64 seats = 0, value = 0;
        sint64 topSeatPrice = 0;
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; ++i)
        {
            if (ipo->publicKeys[i] != QPOOL_ID) continue;
            ++seats;
            value += (uint64)ipo->prices[i];
            if (ipo->prices[i] > topSeatPrice) topSeatPrice = ipo->prices[i];
        }
        for (uint64 hid = 0; hid < s->holdingCount; ++hid)
        {
            QPOOL::Holding h = s->holdings.get(hid);
            if (!h.active || h.ipoContractIndex == 0 || h.ipoSettled) continue;
            EXPECT_EQ(h.ipoAvailable + h.ipoAtRisk, h.costBasis) << "IPO budget of holding " << hid << " leaked";
            if (s->activeIpoHolding == hid + 1)
            {
                EXPECT_EQ(h.ipoAtRisk, value + s->ipoRefundEscrow) << "at-risk QU is not the book plus the escrow";
                EXPECT_LE(seats, h.ipoQuantity) << "more seats than the vote allowed";
                EXPECT_LE((uint64)topSeatPrice, h.ipoMaxPrice) << "a seat above the voted ceiling";
            }
            else
            {
                EXPECT_EQ(h.ipoAtRisk, 0ULL) << "parked holding " << hid << " still at risk";
            }
        }
        if (s->activeIpoHolding == 0) EXPECT_EQ(seats, 0u) << "seats in the book with no holding to own them";
    }

    uint64 ownersOf(uint64 hid)
    {
        uint64 n = 0;
        for (sint64 i = getState()->ownership.nextElementIndex(NULL_INDEX); i != NULL_INDEX;
             i = getState()->ownership.nextElementIndex(i))
            if (getState()->ownership.key(i).holdingId == hid) ++n;
        return n;
    }

    void finish()
    {
        const IPO* ipo = (const IPO*)contractStates[TESTEXD_CONTRACT_INDEX];
        const sint64 finalPrice = ipo->prices[NUMBER_OF_COMPUTORS - 1];
        uint64 seats = 0;
        for (unsigned int i = 0; i < NUMBER_OF_COMPUTORS; ++i)
            if (ipo->publicKeys[i] == QPOOL_ID) ++seats;
        const uint64 won = finalPrice > 0 ? seats : 0;
        const uint64 active = getState()->activeIpoHolding;

        closeIpo();
        checkInvariants("after the auction closed");
        EXPECT_EQ((uint64)sharesOf(testexdShares(), QPOOL_ID), won);

        if (active != 0)
        {
            const uint64 hid = active - 1;
            if (chance(50))
            {
                auto s = settleIpo(any(people), hid);
                EXPECT_EQ(s.returnCode, QPOOL_OK);
                EXPECT_EQ(s.shares, won);
            }
            else
            {
                // Nobody calls SettleIpo: the next epoch's BEGIN_EPOCH does it.
                callSystemProcedure(QPOOL_CONTRACT_INDEX, BEGIN_EPOCH);
                EXPECT_EQ(getState()->activeIpoHolding, 0ULL);
                if (won > 0) EXPECT_EQ(getState()->holdings.get(hid).shares, won);
                ++succeeded["autoSettle"];
            }
            if (won > 0)
            {
                QPOOL::Holding h = getState()->holdings.get(hid);
                const uint64 paid = won * (uint64)finalPrice;
                EXPECT_GE(h.costBasis, paid) << "cost basis below what the seats cost";
                EXPECT_LE(h.costBasis - paid, ownersOf(hid)) << "more than rounding left in the cost basis";

                const uint64 dividend = won * 10;
                const uint64 before = h.totalPayouts;
                incoming(TESTEXD_ID, (sint64)dividend, TransferType::qpiDistributeDividends);
                EXPECT_EQ(getState()->holdings.get(hid).totalPayouts - before,
                    dividend - dividend * QPOOL_MANAGEMENT_PERMILLE / 1000);
                ++succeeded["won"];
            }
            else
            {
                EXPECT_EQ(getHolding(hid).found, 0u);
                ++succeeded["lost"];
            }
        }
        else
        {
            EXPECT_EQ(won, 0u);
        }
        for (uint64 hid = 0; hid < getState()->holdingCount; ++hid)
        {
            QPOOL::Holding h = getState()->holdings.get(hid);
            if (!h.active || h.ipoContractIndex == 0 || h.ipoSettled) continue;
            auto s = settleIpo(any(people), hid);
            EXPECT_EQ(s.returnCode, QPOOL_OK) << "parked holding " << hid << " cannot be settled";
            EXPECT_EQ(s.shares, 0ULL);
        }
        EXPECT_EQ(getState()->activeIpoHolding, 0ULL);
        EXPECT_EQ(getState()->ipoRefundEscrow, 0ULL);
        checkInvariants("after everything settled");
    }
};
}

TEST(TestQPoolFlows, RandomizedIpoAuctionKeepsTheBooks)
{
    QPOOL_REQUIRE_IPO_TARGET();
    struct Case { uint64 seed; uint64 bidPercent; uint64 pricePercent; };
    const Case cases[] = { { 11, 25, 200 }, { 12, 20, 100 }, { 13, 30, 60 }, { 15, 25, 80 }, { 14, 0, 100 } };
    std::map<std::string, uint64> total;
    for (const Case& c : cases)
    {
        SCOPED_TRACE("seed " + std::to_string(c.seed));
        QPoolIpoRandomRun t(c.seed, c.bidPercent, c.pricePercent);
        for (int i = 0; i < 600; ++i)
        {
            t.ipoStep();
            t.checkInvariants(("step " + std::to_string(i)).c_str());
            t.checkAuction();
            if (::testing::Test::HasFailure()) break;
        }
        if (!::testing::Test::HasFailure()) t.finish();
        std::string summary;
        for (const auto& e : t.succeeded) { summary += e.first + "=" + std::to_string(e.second) + " "; total[e.first] += e.second; }
        for (const auto& e : t.refused) summary += "| " + e.first + "=" + std::to_string(e.second) + " ";
        std::cout << "ipo seed " << c.seed << ": " << summary << std::endl;
        if (::testing::Test::HasFailure()) return;
    }
    for (const char* op : { "executeIpo", "takeover", "rebid", "reconcile", "settle", "won", "lost", "autoSettle" })
        EXPECT_GE(total[op], 1u) << op << " never happened; the run is not testing it";
}

// ======================== Second review regressions ========================
// One test per finding of the second review (R1-R9). Each sets up the
// situation that broke the previous version and checks it now holds.

namespace
{
// A user procedure call whose invocator is not the transaction's originator,
// which is what QPOOL sees when another contract calls it.
struct QPoolCallFromContract : public QpiContextUserProcedureCall
{
    QPoolCallFromContract(const id& originator, const id& invocator)
        : QpiContextUserProcedureCall(QPOOL_CONTRACT_INDEX, originator, 0)
    {
        _invocator = invocator;
    }
};

class ContractTestingQPoolReview : public ContractTestingQPoolFlows
{
public:
    ContractTestingQPoolReview()
    {
        INIT_CONTRACT(QUTIL);
        callSystemProcedure(QUTIL_CONTRACT_INDEX, INITIALIZE);
    }

    template <typename I, typename O>
    void callAs(const id& originator, const id& invocator, unsigned short proc, const I& in, O& out)
    {
        setMemory(out, 0);
        QPoolCallFromContract ctx(originator, invocator);
        ctx.call(proc, &in, sizeof(in));
        copyMem(&out, ctx.outputBuffer, sizeof(out));
        ctx.freeBuffer();
    }

    void beginEpoch() { callSystemProcedure(QPOOL_CONTRACT_INDEX, BEGIN_EPOCH); }

    QUTIL::DistributeQuToShareholders_output qutilDistribute(const id& from, const Asset& asset, sint64 amount)
    {
        QUTIL::DistributeQuToShareholders_input in{ asset };
        QUTIL::DistributeQuToShareholders_output out;
        increaseEnergy(from, amount);
        invokeUserProcedure(QUTIL_CONTRACT_INDEX, 7, in, out, from, amount);
        return out;
    }

    sint64 qxTransferFee()
    {
        QX::Fees_input in;
        QX::Fees_output out;
        callFunction(QX_CONTRACT_INDEX, 1, in, out);
        return out.transferFee;
    }

    sint64 qpoolSharesManagedBy(const Asset& a, uint16 manager)
    {
        return numberOfPossessedShares(a.assetName, a.issuer, QPOOL_ID, QPOOL_ID, manager, manager);
    }

    // Alice gets `count` shares of an asset that also has a 1:1 QSWAP pool,
    // moves them under QPOOL's management and deposits them all into `pid`
    // as one holding she alone owns.
    uint64 aliceDeposits(uint64 pid, const char* name, long long count, Asset& tok)
    {
        tok = issueQxSharesTo(name, TOKEN_ISSUER, 20000000 + count, { { ALICE, count } });
        addQswapPool(tok, 10000000);
        QX::TransferShareManagementRights_input mv{ tok, count, QPOOL_CONTRACT_INDEX };
        QX::TransferShareManagementRights_output mvOut;
        callQx(ALICE, 9, mv, mvOut, 0);
        EXPECT_EQ(mvOut.transferredNumberOfShares, count);
        auto d = depositAsset(ALICE, pid, tok, (uint64)count, (uint64)count);
        EXPECT_EQ(d.returnCode, QPOOL_OK);
        return d.holdingId;
    }

    // A sale of Alice's deposit: proposed by `proposer`, approved by Alice.
    uint64 proposeSell(const id& proposer, uint64 pid, uint64 kind, const Asset& tok, uint64 quAmount,
        uint64 shares, uint64 price, uint64 hid)
    {
        auto p = propose(proposer, pid, kind, tok, quAmount, shares, price, hid);
        EXPECT_EQ(p.returnCode, QPOOL_OK);
        EXPECT_EQ(vote(ALICE, p.proposalId, 1).returnCode, QPOOL_OK);
        return p.proposalId;
    }

    void closeVotes(std::initializer_list<uint64> proposalIds)
    {
        advanceTicks(QPOOL_VOTE_WINDOW + 1);
        for (uint64 pid : proposalIds) EXPECT_EQ(tally(CREATOR, pid).status, QPOOL_PROP_PASSED);
    }
};
}

// The contract hard-codes the indices of the contracts it calls.
TEST(TestQPoolReview, ExternalContractIndicesMatchTheCore)
{
    EXPECT_EQ(QPOOL_QX_CONTRACT_INDEX, QX_CONTRACT_INDEX);
    EXPECT_EQ(QPOOL_QSWAP_CONTRACT_INDEX, QSWAP_CONTRACT_INDEX);
    EXPECT_EQ(QPOOL_QUTIL_CONTRACT_INDEX, QUTIL_CONTRACT_INDEX);
    // A contract may only call contracts with a lower index.
    EXPECT_GT(QPOOL_CONTRACT_INDEX, QSWAP_CONTRACT_INDEX);
}

// R1: while Execute is inside a venue call (QX, QSWAP, an IPO bid), no QPOOL
// procedure may run: a contract called back from there could otherwise act
// on state that Execute overwrites when the call returns. Each procedure
// refunds what was attached and changes nothing at all.
TEST(TestQPoolReview, R1_NothingRunsDuringAVenueCall)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 100000);
    t.creditPayout(hid, 10000);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 1000, 100), QPOOL_OK);
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QX, t.token(), 1000, 10, 100, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);

    t.getState()->venueCallActive = 1;
    const unsigned char* raw = (const unsigned char*)t.getState();
    const std::vector<unsigned char> snapshot(raw, raw + sizeof(QPOOL::StateData));

    auto busy = [&](const char* name, unsigned short proc, const auto& in, auto& out, const id& from, sint64 reward)
    {
        const sint64 before = getBalance(from);
        t.call(from, proc, in, out, reward); // funds `from` with `reward` first
        EXPECT_EQ(out.returnCode, QPOOL_ERR_BUSY) << name;
        EXPECT_EQ(getBalance(from), before + reward) << name << " kept what was attached";
    };
    { QPOOL::CreatePool_input in{ POOL_NAME + 7, 0 }; QPOOL::CreatePool_output out;
      busy("CreatePool", QP_CREATE_POOL, in, out, CAROL, QPOOL_CREATE_POOL_FEE); }
    { QPOOL::Contribute_input in{ pid }; QPOOL::Contribute_output out;
      busy("Contribute", QP_CONTRIBUTE, in, out, CAROL, 200000); }
    { QPOOL::WithdrawUncommitted_input in{ pid, 1000 }; QPOOL::WithdrawUncommitted_output out;
      busy("WithdrawUncommitted", QP_WITHDRAW, in, out, ALICE, 7); }
    { QPOOL::Propose_input in{ pid, QPOOL_KIND_BUY_QX, t.token(), 1000, 10, 100, 0 }; QPOOL::Propose_output out;
      busy("Propose", QP_PROPOSE, in, out, ALICE, 7); }
    { QPOOL::Vote_input in{ p.proposalId, 1 }; QPOOL::Vote_output out;
      busy("Vote", QP_VOTE, in, out, ALICE, 7); }
    { QPOOL::Tally_input in{ p.proposalId }; QPOOL::Tally_output out;
      busy("Tally", QP_TALLY, in, out, OUTSIDER, 7); }
    { QPOOL::Execute_input in{ p.proposalId }; QPOOL::Execute_output out;
      busy("Execute", QP_EXECUTE, in, out, ALICE, 7); }
    { QPOOL::ClaimPayout_input in{ hid }; QPOOL::ClaimPayout_output out;
      busy("ClaimPayout", QP_CLAIM_PAYOUT, in, out, ALICE, 7); }
    { QPOOL::OfferPosition_input in{ hid, 500, 50 }; QPOOL::OfferPosition_output out;
      busy("OfferPosition", QP_OFFER_POSITION, in, out, BOB, 7); }
    { QPOOL::CancelOffer_input in{ hid }; QPOOL::CancelOffer_output out;
      busy("CancelOffer", QP_CANCEL_OFFER, in, out, ALICE, 7); }
    { QPOOL::BuyPosition_input in{ hid, ALICE, 1000 }; QPOOL::BuyPosition_output out;
      busy("BuyPosition", QP_BUY_POSITION, in, out, CAROL, 100 + QPOOL_JOIN_FEE); }
    { QPOOL::RebidIpo_input in{ hid, 100, 10 }; QPOOL::RebidIpo_output out;
      busy("RebidIpo", QP_REBID_IPO, in, out, ALICE, 7); }
    { QPOOL::SettleIpo_input in{ hid }; QPOOL::SettleIpo_output out;
      busy("SettleIpo", QP_SETTLE_IPO, in, out, OUTSIDER, 7); }
    { QPOOL::ReconcileIpo_input in{ hid }; QPOOL::ReconcileIpo_output out;
      busy("ReconcileIpo", QP_RECONCILE_IPO, in, out, OUTSIDER, 7); }
    { QPOOL::DepositHoldingAsset_input in{ pid, t.token(), 10, 10 }; QPOOL::DepositHoldingAsset_output out;
      busy("DepositHoldingAsset", QP_DEPOSIT_ASSET, in, out, CAROL, QPOOL_DEPOSIT_FEE); }
    { QPOOL::SetAdmission_input in{ pid, CAROL, 1 }; QPOOL::SetAdmission_output out;
      busy("SetAdmission", QP_SET_ADMISSION, in, out, CREATOR, 7); }
    { QPOOL::SetPermissioned_input in{ pid, 1 }; QPOOL::SetPermissioned_output out;
      busy("SetPermissioned", QP_SET_PERMISSIONED, in, out, CREATOR, 7); }
    { QPOOL::ReleaseShares_input in{ t.token(), 10, QX_CONTRACT_INDEX }; QPOOL::ReleaseShares_output out;
      busy("ReleaseShares", QP_RELEASE_SHARES, in, out, CAROL, 1000); }
    EXPECT_EQ(memcmp(snapshot.data(), raw, snapshot.size()), 0) << "a refused call changed the state";

    // Normal service once the venue call is over.
    t.getState()->venueCallActive = 0;
    EXPECT_EQ(t.vote(ALICE, p.proposalId, 1).returnCode, QPOOL_OK);
    // A flag left set by an aborted tick is cleared at the epoch boundaries.
    t.getState()->venueCallActive = 1;
    t.endEpoch();
    EXPECT_EQ(t.getState()->venueCallActive, 0ULL);
    t.getState()->venueCallActive = 1;
    t.beginEpoch();
    EXPECT_EQ(t.getState()->venueCallActive, 0ULL);
}

// R1: Execute is for users only. A contract calling it (the invocator is not
// the originator) is refused, even if the invocator voted YES.
TEST(TestQPoolReview, R1_ExecuteIsForUsersOnly)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    Asset tok = giveQxShares("USRTKN", DAVE, 1000, 100);
    QX::AddToAskOrder_input ask{ tok.issuer, tok.assetName, 100, 10 };
    QX::AddToAskOrder_output askOut;
    t.callQx(DAVE, 5, ask, askOut, 0);
    ASSERT_EQ(askOut.addedNumberOfShares, 10);
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QX, tok, 1000, 10, 100, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    t.passProposal(p.proposalId);

    QPOOL::Execute_input in{ p.proposalId };
    QPOOL::Execute_output out;
    t.callAs(OUTSIDER, ALICE, QP_EXECUTE, in, out);
    EXPECT_EQ(out.returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 0);

    auto e = t.execute(ALICE, p.proposalId);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    EXPECT_EQ(e.acquired, 10ULL);
}

// R2: a permissioned pool's admission list holds at most one entry per
// roster seat, so no creator can fill the map every pool shares.
TEST(TestQPoolReview, R2_AdmissionListIsCappedPerPool)
{
    ContractTestingQPool t;
    uint64 pid = t.createPool(CREATOR, POOL_NAME, 1).poolId;
    for (uint64 i = 0; i < QPOOL_MAX_ADMITTED_PER_POOL; ++i)
        ASSERT_EQ(t.setAdmission(CREATOR, pid, id(5000 + i, 1, 2, 3), 1), QPOOL_OK) << "entry " << i;
    EXPECT_EQ(t.getPool(pid).admittedCount, QPOOL_MAX_ADMITTED_PER_POOL);
    const id late(9999, 1, 2, 3);
    EXPECT_EQ(t.setAdmission(CREATOR, pid, late, 1), QPOOL_ERR_CAPACITY);
    // Admitting someone already admitted takes no new place.
    EXPECT_EQ(t.setAdmission(CREATOR, pid, id(5000, 1, 2, 3), 1), QPOOL_OK);
    EXPECT_EQ(t.getPool(pid).admittedCount, QPOOL_MAX_ADMITTED_PER_POOL);
    // Revoking someone never admitted frees nothing; revoking an entry does.
    EXPECT_EQ(t.setAdmission(CREATOR, pid, late, 0), QPOOL_OK);
    EXPECT_EQ(t.getPool(pid).admittedCount, QPOOL_MAX_ADMITTED_PER_POOL);
    EXPECT_EQ(t.setAdmission(CREATOR, pid, id(5000, 1, 2, 3), 0), QPOOL_OK);
    EXPECT_EQ(t.getPool(pid).admittedCount, QPOOL_MAX_ADMITTED_PER_POOL - 1);
    EXPECT_EQ(t.setAdmission(CREATOR, pid, late, 1), QPOOL_OK);
    EXPECT_EQ(t.getPool(pid).admittedCount, QPOOL_MAX_ADMITTED_PER_POOL);
    // Every pool has its own allowance.
    uint64 other = t.createPool(CREATOR, POOL_NAME + 1, 1).poolId;
    EXPECT_EQ(t.setAdmission(CREATOR, other, late, 1), QPOOL_OK);
    EXPECT_EQ(t.getPool(other).admittedCount, 1ULL);
}

// R2: a member may have at most QPOOL_MAX_LIVE_VOTES_PER_MEMBER votes on a
// pool's proposals that are not final yet, so the vote map every pool shares
// can never fill up. A proposal reaching a final status frees its place.
TEST(TestQPoolReview, R2_LiveVotesPerMemberAreCapped)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    for (const id& who : { CAROL, DAVE, OUTSIDER, CREATOR })
        ASSERT_EQ(t.contribute(who, pid, QPOOL_MIN_CONTRIBUTION + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    std::vector<uint64> props;
    for (const id& who : { BOB, CAROL, DAVE, OUTSIDER, CREATOR })
    {
        auto p = t.propose(who, pid, QPOOL_KIND_BUY_QX, t.token(), 1000, 10, 100, 0);
        ASSERT_EQ(p.returnCode, QPOOL_OK);
        props.push_back(p.proposalId);
    }
    EXPECT_EQ(t.vote(ALICE, props[0], 0).returnCode, QPOOL_OK);
    for (int i = 1; i < 4; ++i) EXPECT_EQ(t.vote(ALICE, props[i], 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(pid, ALICE).liveVotes, QPOOL_MAX_LIVE_VOTES_PER_MEMBER);
    EXPECT_EQ(t.vote(ALICE, props[4], 1).returnCode, QPOOL_ERR_VOTE_LIMIT);
    EXPECT_EQ(t.getProposal(props[4]).yesWeight, 0ULL);
    // The allowance is each member's own.
    EXPECT_EQ(t.vote(BOB, props[4], 1).returnCode, QPOOL_OK);

    // Alice's NO rejects proposal 0, which frees her place; a passed proposal
    // keeps its votes until it is executed or expires.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(OUTSIDER, props[0]).status, QPOOL_PROP_REJECTED);
    EXPECT_EQ(t.tally(OUTSIDER, props[1]).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.getMember(pid, ALICE).liveVotes, QPOOL_MAX_LIVE_VOTES_PER_MEMBER - 1);
    auto again = t.propose(BOB, pid, QPOOL_KIND_BUY_QX, t.token(), 1000, 10, 100, 0);
    ASSERT_EQ(again.returnCode, QPOOL_OK);
    EXPECT_EQ(t.vote(ALICE, again.proposalId, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(pid, ALICE).liveVotes, QPOOL_MAX_LIVE_VOTES_PER_MEMBER);
    EXPECT_EQ((uint64)t.getState()->votes.capacity(), QPOOL_MAX_VOTES);
}

// R3: deposits need no vote, so they may take only QPOOL_MAX_DEPOSITS_PER_POOL
// of a pool's holding slots; the rest stay free for what members vote to buy.
TEST(TestQPoolReview, R3_DepositsTakeOnlyPartOfAPoolsSlots)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    int iI, oI, pI, dO, dP;
    ASSERT_EQ(issueAsset(TOKEN_ISSUER, "DEPCAP", 0, "0000000", 1000, QPOOL_CONTRACT_INDEX, &iI, &oI, &pI), 1000);
    ASSERT_TRUE(transferShareOwnershipAndPossession(oI, pI, CAROL, 100, &dO, &dP, true));
    const Asset tok{ TOKEN_ISSUER, assetNameFromString("DEPCAP") };
    for (uint64 i = 0; i < QPOOL_MAX_DEPOSITS_PER_POOL; ++i)
        ASSERT_EQ(t.depositAsset(CAROL, pid, tok, 1, 1).returnCode, QPOOL_OK) << "deposit " << i;
    EXPECT_EQ(t.getPool(pid).depositCount, QPOOL_MAX_DEPOSITS_PER_POOL);
    const sint64 before = getBalance(CAROL);
    EXPECT_EQ(t.depositAsset(CAROL, pid, tok, 1, 1).returnCode, QPOOL_ERR_CAPACITY);
    EXPECT_EQ(getBalance(CAROL), before + (sint64)QPOOL_DEPOSIT_FEE); // the helper attached it; all came back
    EXPECT_EQ(t.getPool(pid).holdingCount, QPOOL_MAX_DEPOSITS_PER_POOL);
    EXPECT_LT(t.getPool(pid).holdingCount, QPOOL_MAX_HOLDINGS_PER_POOL);
    // Every pool has its own allowance.
    uint64 other = t.createPool(CREATOR, POOL_NAME + 1, 0).poolId;
    EXPECT_EQ(t.depositAsset(CAROL, other, tok, 1, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPool(other).depositCount, 1ULL);
}

// R4: QUtil pays shareholders from its own id. When the issuer runs the
// distribution, the QU reaches the issuer's holdings; when anyone else runs
// it, nothing says whose it is, and it becomes revenue.
TEST(TestQPoolReview, R4_QutilDistributionByTheIssuerReachesTheHolding)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    int iI, oI, pI, dO, dP;
    ASSERT_EQ(issueAsset(TOKEN_ISSUER, "UTLTKN", 0, "0000000", 1000, QPOOL_CONTRACT_INDEX, &iI, &oI, &pI), 1000);
    ASSERT_TRUE(transferShareOwnershipAndPossession(oI, pI, ALICE, 100, &dO, &dP, true));
    const Asset tok{ TOKEN_ISSUER, assetNameFromString("UTLTKN") };
    auto d = t.depositAsset(ALICE, pid, tok, 100, 100);
    ASSERT_EQ(d.returnCode, QPOOL_OK);

    // Two shareholders (the issuer's 900, QPOOL's 100): 10 QU of fees, 10 QU a share.
    auto q = t.qutilDistribute(TOKEN_ISSUER, tok, 10010);
    EXPECT_EQ(q.shareholders, 2);
    EXPECT_EQ(q.amountPerShare, 10);
    EXPECT_EQ(t.getHolding(d.holdingId).totalPayouts, 990ULL);
    EXPECT_NEAR((double)t.getPosition(d.holdingId, ALICE).owed, 990.0, 1.0);
    EXPECT_EQ(t.getStats().globalUnattributed, 0ULL);

    const uint64 revenueBefore = t.getStats().pendingRevenue;
    auto r = t.qutilDistribute(OUTSIDER, tok, 10010);
    EXPECT_EQ(r.amountPerShare, 10);
    EXPECT_EQ(t.getHolding(d.holdingId).totalPayouts, 990ULL);
    EXPECT_EQ(t.getStats().globalUnattributed, 1000ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore + 1000);
    t.checkInvariants("after QUtil distributions");
}

// R5: two passed sales of one asset on different venues used to shuttle the
// shares back and forth, each trip into QX paying its transfer fee out of
// revenue. A proposal now pays for at most one move.
TEST(TestQPoolReview, R5_SalesCannotShuttleSharesAtTheContractsCost)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    ASSERT_EQ(t.contribute(CAROL, pid, QPOOL_MIN_CONTRIBUTION + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    Asset tok;
    uint64 hid = t.aliceDeposits(pid, "PNGTKN", 300000, tok);
    const sint64 fee = t.qxTransferFee();
    ASSERT_GT(fee, 0);

    // Nobody bids on QX, and the QSWAP minimum cannot be met.
    uint64 qxSell = t.proposeSell(ALICE, pid, QPOOL_KIND_SELL_QX, tok, 1, 300000, 1, hid);
    uint64 swapSell = t.proposeSell(CAROL, pid, QPOOL_KIND_SELL_QSWAP, tok, 10000000, 300000, 0, hid);
    t.closeVotes({ qxSell, swapSell });

    uint64 revenue = t.getStats().pendingRevenue;
    sint64 balance = getBalance(QPOOL_ID);
    EXPECT_EQ(t.execute(ALICE, qxSell).returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QX_CONTRACT_INDEX), 300000);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue - (uint64)fee); // the one paid move
    EXPECT_EQ(getBalance(QPOOL_ID), balance - fee);
    revenue -= (uint64)fee;
    balance -= fee;

    for (int i = 0; i < 3; ++i)
    {
        // QX hands the shares to QSWAP for free; the swap misses its minimum.
        EXPECT_EQ(t.execute(ALICE, swapSell).returnCode, QPOOL_ERR_EXTERNAL_CALL);
        EXPECT_EQ(t.qpoolSharesManagedBy(tok, QSWAP_CONTRACT_INDEX), 300000);
        // The QX sale already used its move, so it does not pay for another.
        EXPECT_EQ(t.execute(ALICE, qxSell).returnCode, QPOOL_ERR_TRANSFER_FAILED);
        EXPECT_EQ(t.qpoolSharesManagedBy(tok, QSWAP_CONTRACT_INDEX), 300000);
    }
    EXPECT_EQ(t.getStats().pendingRevenue, revenue);
    EXPECT_EQ(getBalance(QPOOL_ID), balance);
    EXPECT_EQ(t.getHolding(hid).shares, 300000ULL);
    t.checkInvariants("after the shuttle attempts");
}

// R5: QPOOL's shares of one asset can sit with QPOOL itself, QX and QSWAP at
// the same time; a sale gathers what its venue lacks from the other two. A
// move that revenue cannot pay for is not attempted and does not use up the
// proposal's one move.
TEST(TestQPoolReview, R5_SaleGathersSharesFromEveryManager)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    ASSERT_EQ(t.contribute(CAROL, pid, QPOOL_MIN_CONTRIBUTION + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    Asset tok;
    uint64 hid = t.aliceDeposits(pid, "FRGTKN", 300000, tok);
    EXPECT_EQ(t.getPool(pid).depositCount, 1ULL);
    const sint64 fee = t.qxTransferFee();

    uint64 qxSell = t.proposeSell(ALICE, pid, QPOOL_KIND_SELL_QX, tok, 1, 100000, 1, hid);
    t.closeVotes({ qxSell });

    // Revenue below QX's fee: the move is not attempted.
    const uint64 revenue = t.getStats().pendingRevenue;
    t.getState()->pendingRevenue = (uint64)fee - 1;
    const sint64 balance = getBalance(QPOOL_ID);
    EXPECT_EQ(t.execute(ALICE, qxSell).returnCode, QPOOL_ERR_TRANSFER_FAILED);
    EXPECT_EQ(getBalance(QPOOL_ID), balance);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QPOOL_CONTRACT_INDEX), 300000);
    EXPECT_EQ(t.getState()->proposals.get(qxSell).moved, 0ULL);
    t.getState()->pendingRevenue = revenue;

    // Nobody bids on QX, so 100,000 shares stay with QX, unsold.
    EXPECT_EQ(t.execute(ALICE, qxSell).returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(getBalance(QPOOL_ID), balance - fee);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue - (uint64)fee);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QX_CONTRACT_INDEX), 100000);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QPOOL_CONTRACT_INDEX), 200000);
    // A retry needs no move and costs nothing.
    EXPECT_EQ(t.execute(ALICE, qxSell).returnCode, QPOOL_ERR_EXTERNAL_CALL);
    EXPECT_EQ(getBalance(QPOOL_ID), balance - fee);

    // Selling all of it on QSWAP takes 200,000 from QPOOL and 100,000 from QX.
    uint64 swapSell = t.proposeSell(CAROL, pid, QPOOL_KIND_SELL_QSWAP, tok, 150000, 300000, 0, hid);
    t.closeVotes({ swapSell });
    auto x = t.execute(ALICE, swapSell);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    EXPECT_GT(x.proceeds, 150000ULL);
    EXPECT_EQ(sharesOf(tok, QPOOL_ID), 0);
    EXPECT_EQ(t.getHolding(hid).active, 0ULL);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_EQ(t.getPool(pid).depositCount, 0ULL); // a sold-out deposit frees its place
    t.checkInvariants("after the gathered sale");
}

// R5: shares bought on QSWAP sell on QX: QSWAP hands them to QX, QX's
// transfer fee comes out of the sale, and nothing is booked as a loss.
TEST(TestQPoolReview, R5_QswapSharesSellOnQx)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    Asset tok = t.qxAssetWithQswapPool("QSXTKN", 20000000, 10000000);
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_QSWAP, tok, 500000, 350000, 0, 0);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    const sint64 bought = (sint64)e.acquired;
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QSWAP_CONTRACT_INDEX), bought);

    QX::AddToBidOrder_input bid{ tok.issuer, tok.assetName, 2, 1000 };
    QX::AddToBidOrder_output bidOut;
    t.callQx(DAVE, 6, bid, bidOut, 2000);
    ASSERT_EQ(bidOut.addedNumberOfShares, 1000);

    const uint64 revenueBefore = t.getStats().pendingRevenue;
    const sint64 balanceBefore = getBalance(QPOOL_ID);
    auto x = t.proposePassExecute(ALICE, pid, QPOOL_KIND_SELL_QX, tok, 1, 1000, 2, e.holdingId);
    ASSERT_EQ(x.returnCode, QPOOL_OK);
    EXPECT_EQ(sharesOf(tok, DAVE), 1000);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QSWAP_CONTRACT_INDEX), bought - 1000);
    EXPECT_EQ(t.qpoolSharesManagedBy(tok, QX_CONTRACT_INDEX), 0);
    EXPECT_EQ(t.getHolding(e.holdingId).shares, (uint64)(bought - 1000));
    // 2,000 less QX's trade fee and its 100 transfer fee, less the 1% management fee.
    EXPECT_LT(x.proceeds, 2000ULL - 100ULL);
    EXPECT_GT(x.proceeds, 1800ULL);
    EXPECT_GE(t.getStats().pendingRevenue, revenueBefore);
    EXPECT_EQ(getBalance(QPOOL_ID) - balanceBefore,
        (sint64)x.proceeds + (sint64)(t.getStats().pendingRevenue - revenueBefore));
    t.checkInvariants("after the QSWAP-to-QX sale");
}

// R6: the IPO target index must fit in 16 bits, so the contract that is bid
// on and the id its dividends are expected from are always the same.
TEST(TestQPoolReview, R6_IpoTargetIndexFitsSixteenBits)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const Asset target{ NULL_ID, assetNameFromString("TARGET") };
    // 0x10000 + n used to be bid on as contract n.
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, target, 100000, 10, 1000,
        0x10000ULL + QPOOL_CONTRACT_INDEX + 1).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, target, 100000, 10, 1000,
        0xFFFFFFFFULL).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, target, 100000, 10, 1000,
        QPOOL_MAX_CONTRACT_INDEX).returnCode, QPOOL_OK);
}

// R7: only a member who voted YES may execute a passed proposal: whether and
// when a mandate is used is up to those who gave it. Closing a lapsed one is
// open to anyone, and frees the voters' locks.
TEST(TestQPoolReview, R7_OnlyYesVotersExecuteAnyoneExpires)
{
    ContractTestingQPoolReview t;
    uint64 pid = t.poolWith6040();
    ASSERT_EQ(t.contribute(CAROL, pid, QPOOL_MIN_CONTRIBUTION + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    Asset tok = giveQxShares("YESTKN", DAVE, 1000, 100);
    QX::AddToAskOrder_input ask{ tok.issuer, tok.assetName, 100, 10 };
    QX::AddToAskOrder_output askOut;
    t.callQx(DAVE, 5, ask, askOut, 0);
    ASSERT_EQ(askOut.addedNumberOfShares, 10);

    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QX, tok, 1000, 10, 100, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(ALICE, p.proposalId, 1).returnCode, QPOOL_OK);
    ASSERT_EQ(t.vote(BOB, p.proposalId, 0).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(OUTSIDER, p.proposalId).status, QPOOL_PROP_PASSED);
    const sint64 contractBefore = getBalance(QPOOL_ID);
    // The proposer who voted NO, a member who did not vote, the pool's
    // creator, outsiders: all refused.
    for (const id& who : { BOB, CAROL, CREATOR, OUTSIDER, DAVE })
        EXPECT_EQ(t.execute(who, p.proposalId).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.getProposal(p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
    auto e = t.execute(ALICE, p.proposalId);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    // Bob's NO keeps his part out: 1,000 x 610,000 / 1,010,000 = 603 QU buys 6.
    EXPECT_EQ(e.acquired, 6ULL);

    auto q = t.propose(CAROL, pid, QPOOL_KIND_BUY_QX, tok, 1000, 10, 100, 0);
    ASSERT_EQ(q.returnCode, QPOOL_OK);
    t.passProposal(q.proposalId);
    EXPECT_GT(t.getMember(pid, ALICE).lockedForVotes, 0ULL);
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(OUTSIDER, q.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.getProposal(q.proposalId).status, QPOOL_PROP_EXPIRED);
    EXPECT_EQ(t.getMember(pid, ALICE).lockedForVotes, 0ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).liveVotes, 0ULL);
    t.checkInvariants("after the lapsed mandate");
}

// R8: the active IPO holding settles itself in the BEGIN_EPOCH after the
// auction (QPOOL runs before the new contract), so the new contract's first
// dividends reach the members instead of becoming revenue. While the auction
// still runs, BEGIN_EPOCH leaves the holding alone.
TEST(TestQPoolReview, R8_BeginEpochSettlesTheIpoHolding)
{
    QPOOL_REQUIRE_IPO_TARGET();
    ContractTestingQPoolReview t;
    t.enterIpoEpoch();
    uint64 pid = t.poolWith6040();
    auto e = t.proposePassExecute(BOB, pid, QPOOL_KIND_BUY_IPO, t.testexdShares(), 200000, 100, 1000, TESTEXD_CONTRACT_INDEX);
    ASSERT_EQ(e.returnCode, QPOOL_OK);
    uint64 hid = e.holdingId;
    EXPECT_EQ(t.userBid(OUTSIDER, 500, NUMBER_OF_COMPUTORS - 100), NUMBER_OF_COMPUTORS - 100);

    t.beginEpoch();
    EXPECT_EQ(t.getStats().activeIpoHolding, hid + 1);
    EXPECT_EQ(t.getHolding(hid).ipoSettled, 0ULL);

    t.closeIpo();
    t.beginEpoch();
    EXPECT_EQ(t.getStats().activeIpoHolding, 0ULL);
    EXPECT_EQ(t.getStats().ipoRefundEscrow, 0ULL);
    EXPECT_EQ(t.getHolding(hid).ipoSettled, 1ULL);
    EXPECT_EQ(t.getHolding(hid).shares, 100ULL);
    EXPECT_EQ(t.getHolding(hid).costBasis, 50000ULL); // 100 seats at the 500 clearing price
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 570000ULL);
    EXPECT_EQ(t.settleIpo(CAROL, hid).returnCode, QPOOL_ERR_IPO_NOT_ACTIVE);
    t.checkInvariants("after automatic settlement");

    t.incoming(TESTEXD_ID, 1000, TransferType::qpiDistributeDividends);
    EXPECT_EQ(t.getHolding(hid).totalPayouts, 990ULL);
    t.checkInvariants("after the first dividend");
}

// R9: QU that a member contract cannot receive right now (here: it is in an
// error state) is never lost. A withdrawal is refused and changes nothing; a
// seat sale completes and the proceeds wait in the seller's claim; a claim
// is refused and keeps what is owed. All of it arrives once it can.
TEST(TestQPoolReview, R9_PaymentsAContractCannotReceiveAreKept)
{
    ContractTestingQPool t;
    const id member(RANDOM_CONTRACT_INDEX, 0, 0, 0); // no incoming-transfer callback
    const unsigned int savedError = contractError[RANDOM_CONTRACT_INDEX];
    // Put the error state back however the test ends; later tests share it.
    struct RestoreError
    {
        unsigned int saved;
        ~RestoreError() { contractError[RANDOM_CONTRACT_INDEX] = saved; }
    } restoreError{ savedError };
    uint64 pid = t.poolWith6040();
    ASSERT_EQ(t.contribute(member, pid, 300000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);

    contractError[RANDOM_CONTRACT_INDEX] = ContractErrorTimeout;
    const sint64 contractBefore = getBalance(QPOOL_ID);
    EXPECT_EQ(t.withdraw(member, pid, 100000).returnCode, QPOOL_ERR_TRANSFER_FAILED);
    EXPECT_EQ(t.getMember(pid, member).uncommitted, 300000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 1300000ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), contractBefore);
    contractError[RANDOM_CONTRACT_INDEX] = savedError;
    sint64 memberBefore = getBalance(member);
    EXPECT_EQ(t.withdraw(member, pid, 100000).returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(member), memberBefore + 100000);

    uint64 hid = t.fabricateHolding(pid, 100000);
    ASSERT_EQ(t.offerPosition(ALICE, hid, 10000, 10000), QPOOL_OK);
    ASSERT_EQ(t.buyPosition(member, hid, ALICE, 10000).returnCode, QPOOL_OK); // already a member: no join fee
    ASSERT_EQ(t.offerPosition(member, hid, 10000, 20000), QPOOL_OK);

    contractError[RANDOM_CONTRACT_INDEX] = ContractErrorTimeout;
    auto b = t.buyPosition(CAROL, hid, member, 20000 + QPOOL_JOIN_FEE);
    EXPECT_EQ(b.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getPosition(hid, CAROL).cost, 10000ULL);
    EXPECT_EQ(t.getPosition(hid, member).cost, 0ULL);
    EXPECT_EQ(t.getPosition(hid, member).owed, 19800ULL); // 20,000 less the 1% fee
    EXPECT_EQ(t.claimPayout(member, hid).returnCode, QPOOL_ERR_TRANSFER_FAILED);
    EXPECT_EQ(t.getPosition(hid, member).owed, 19800ULL);
    contractError[RANDOM_CONTRACT_INDEX] = savedError;

    memberBefore = getBalance(member);
    auto c = t.claimPayout(member, hid);
    EXPECT_EQ(c.returnCode, QPOOL_OK);
    EXPECT_EQ(c.paid, 19800ULL);
    EXPECT_EQ(getBalance(member), memberBefore + 19800);
}
