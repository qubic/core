#define NO_UEFI

#include "contract_testing.h"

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

// Up to 7 characters, as the asset name of the universe stores them.
static uint64 assetNameOf(const char* s)
{
    uint64 v = 0;
    for (int i = 0; i < 7 && s[i]; ++i) v |= uint64((unsigned char)s[i]) << (8 * i);
    return v;
}

// Issues `total` shares of `name` from `issuer` (managed by `managingContract`) and gives `give` of them to `to`.
static void issueAndGive(const id& issuer, const char* name, long long total, unsigned short managingContract,
    const id& to, long long give)
{
    char nm[8] = { 0 };
    for (int i = 0; i < 7 && name[i]; ++i) nm[i] = name[i];
    char unit[8] = { 0 };
    int issuanceIndex, ownershipIndex, possessionIndex, dstOwnershipIndex, dstPossessionIndex;
    ASSERT_EQ(issueAsset(issuer, nm, 0, unit, total, managingContract, &issuanceIndex, &ownershipIndex, &possessionIndex), total);
    if (give > 0)
    {
        ASSERT_TRUE(transferShareOwnershipAndPossession(ownershipIndex, possessionIndex, to, give,
            &dstOwnershipIndex, &dstPossessionIndex, true));
    }
}
static constexpr uint64 TOKEN_NAME = 1413629259ULL; // "KOIN"
static const id DEV_WALLET = ID(
    _B, _O, _Z, _Z, _A, _T, _A, _L, _H, _M, _J, _D, _P, _F, _H, _P, _L, _H, _S, _M, _A, _Q, _D, _F, _J, _O, _X, _C,
    _L, _T, _T, _U, _R, _Q, _C, _G, _P, _M, _M, _N, _Y, _D, _P, _I, _G, _J, _H, _S, _P, _M, _F, _Y, _J, _A, _J, _E);
static const id QDOGE_ISSUER = ID(
    _Q, _D, _O, _G, _E, _E, _E, _S, _K, _Y, _P, _A, _I, _C, _E, _C, _H, _E, _A, _H, _O, _X, _P, _U, _L, _E, _O, _A,
    _D, _T, _K, _G, _E, _J, _H, _A, _V, _Y, _P, _F, _K, _H, _L, _E, _W, _G, _X, _X, _Z, _Q, _U, _G, _I, _G, _M, _B);

enum QPoolProcIds
{
    QP_CREATE_POOL = 1,
    QP_CONTRIBUTE = 2,
    QP_WITHDRAW = 3,
    QP_PROPOSE = 4,
    QP_VOTE = 5,
    QP_TALLY = 6,
    QP_EXECUTE = 7,
    QP_RECONCILE_HOLDING = 8,
    QP_CLAIM_PAYOUT = 9,
    QP_OFFER_POSITION = 10,
    QP_CANCEL_OFFER = 11,
    QP_BUY_POSITION = 12,
    QP_REBID_IPO = 13,
    QP_SETTLE_IPO = 14,
    QP_DEPOSIT_ASSET = 15,
    QP_SET_ADMISSION = 16,
    QP_SET_PERMISSIONED = 17,
    QP_REGISTER_DIVIDEND_PAYER = 24,
    QP_RESCALE_HOLDING = 26,
    QP_PAY_DIVIDEND = 27,
    QP_CLAIM_PAYOUT_FOR = 20,
    QP_CANCEL_QX_BID = 21,
    QP_CANCEL_QX_ASK = 23,
};

enum QPoolFuncIds
{
    QP_GET_POOL = 1,
    QP_GET_MEMBER = 2,
    QP_GET_HOLDING = 3,
    QP_GET_POSITION = 4,
    QP_GET_PROPOSAL = 5,
    QP_GET_STATS = 6,
    QP_GET_SOURCE = 7,
};

class ContractTestingQPool : protected ContractTesting
{
public:
    ContractTestingQPool()
    {
        initEmptySpectrum();
        initEmptyUniverse();
        system.epoch = contractDescriptions[QPOOL_CONTRACT_INDEX].constructionEpoch;
        // QPOOL calls QX and QSWAP, and END_EPOCH pays QTREAT and QPAYHUB, so their states must exist.
        INIT_CONTRACT(QX);
        callSystemProcedure(QX_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QSWAP);
        callSystemProcedure(QSWAP_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QPAYHUB);
        callSystemProcedure(QPAYHUB_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QTREAT);
        callSystemProcedure(QTREAT_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QPOOL);
        callSystemProcedure(QPOOL_CONTRACT_INDEX, INITIALIZE);
        // A healthy execution-fee reserve, so END_EPOCH distributes revenue normally (see QPOOL_FEE_RESERVE_TARGET).
        setContractFeeReserve(QPOOL_CONTRACT_INDEX, QPOOL_FEE_RESERVE_TARGET);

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
    // An END_EPOCH, then the next epoch: QSWAP pools seen here become the reference for the next buy.
    void endEpochAndNext() { endEpoch(); ++system.epoch; }
    void beginEpoch() { callSystemProcedure(QPOOL_CONTRACT_INDEX, BEGIN_EPOCH); }
    void advanceTicks(uint64 n) { system.tick += (unsigned int)n; }

    // ---- procedures ----

    // Funds `from` with QPOOL's action fee, attached to every procedure that isn't paid otherwise.
    sint64 actionFee(const id& from)
    {
        increaseEnergy(from, QPOOL_ACTION_FEE);
        return (sint64)QPOOL_ACTION_FEE;
    }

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
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_WITHDRAW, input, output, from, actionFee(from));
        return output;
    }

    // WithdrawUncommitted with an explicit invocation reward (the action fee is checked first).
    QPOOL::WithdrawUncommitted_output withdrawPaying(const id& from, uint64 poolId, uint64 amount, sint64 reward)
    {
        QPOOL::WithdrawUncommitted_input input{ poolId, amount };
        QPOOL::WithdrawUncommitted_output output;
        increaseEnergy(from, reward);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_WITHDRAW, input, output, from, reward);
        return output;
    }

    QPOOL::Propose_output propose(const id& from, uint64 poolId, uint64 kind, const Asset& asset,
        uint64 quAmount, uint64 shares, uint64 price, uint64 holdingId)
    {
        QPOOL::Propose_input input{ poolId, kind, asset, quAmount, shares, price, holdingId };
        QPOOL::Propose_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_PROPOSE, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::Vote_output vote(const id& from, uint64 proposalId, uint64 approve)
    {
        QPOOL::Vote_input input{ proposalId, approve };
        QPOOL::Vote_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_VOTE, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::Tally_output tally(const id& from, uint64 proposalId)
    {
        QPOOL::Tally_input input{ proposalId };
        QPOOL::Tally_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_TALLY, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::Execute_output execute(const id& from, uint64 proposalId)
    {
        QPOOL::Execute_input input{ proposalId };
        QPOOL::Execute_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_EXECUTE, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::ClaimPayout_output claimPayout(const id& from, uint64 holdingId)
    {
        QPOOL::ClaimPayout_input input{ holdingId };
        QPOOL::ClaimPayout_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CLAIM_PAYOUT, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::ClaimPayoutFor_output claimPayoutFor(const id& from, const id& owner, uint64 holdingId)
    {
        QPOOL::ClaimPayoutFor_input input{ owner, holdingId };
        QPOOL::ClaimPayoutFor_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CLAIM_PAYOUT_FOR, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::RebidIpo_output rebidIpo(const id& from, uint64 holdingId, uint64 price, uint64 quantity)
    {
        QPOOL::RebidIpo_input input{ holdingId, price, quantity };
        QPOOL::RebidIpo_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_REBID_IPO, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::ReconcileHolding_output reconcile(const id& from, uint64 holdingId)
    {
        QPOOL::ReconcileHolding_input input{ holdingId };
        QPOOL::ReconcileHolding_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_RECONCILE_HOLDING, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::CancelQxBid_output cancelQxBid(const id& from, uint64 poolId, uint64 holdingId)
    {
        QPOOL::CancelQxBid_input input{ poolId, holdingId };
        QPOOL::CancelQxBid_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CANCEL_QX_BID, input, output, from, actionFee(from));
        return output;
    }

    QPOOL::CancelQxAsk_output cancelQxAsk(const id& from, uint64 poolId, uint64 holdingId)
    {
        QPOOL::CancelQxAsk_input input{ poolId, holdingId };
        QPOOL::CancelQxAsk_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CANCEL_QX_ASK, input, output, from, actionFee(from));
        return output;
    }

    // A third party's order on QX (QX procedures 5 and 6). A bid escrows price x shares.
    sint64 qxAsk(const id& from, const Asset& a, sint64 price, sint64 shares)
    {
        QX::AddToAskOrder_input input{ a.issuer, a.assetName, price, shares };
        QX::AddToAskOrder_output output;
        invokeUserProcedure(QX_CONTRACT_INDEX, 5, input, output, from, 0);
        return output.addedNumberOfShares;
    }

    sint64 qxBid(const id& from, const Asset& a, sint64 price, sint64 shares)
    {
        QX::AddToBidOrder_input input{ a.issuer, a.assetName, price, shares };
        QX::AddToBidOrder_output output;
        increaseEnergy(from, price * shares);
        invokeUserProcedure(QX_CONTRACT_INDEX, 6, input, output, from, price * shares);
        return output.addedNumberOfShares;
    }

    sint64 sharesOf(const Asset& a, const id& who)
    {
        return numberOfShares(a, AssetOwnershipSelect::byOwner(who), AssetPossessionSelect::byPossessor(who));
    }

    // A QSWAP pool for `a` (shares managed by QSWAP, held by `lp`) with `assets` and `qu` of liquidity.
    void qswapPool(const id& lp, const Asset& a, sint64 assets, sint64 qu)
    {
        QSWAP::CreatePool_input ci{ a.issuer, a.assetName };
        QSWAP::CreatePool_output co;
        increaseEnergy(lp, 1000000000LL);
        invokeUserProcedure(QSWAP_CONTRACT_INDEX, 3, ci, co, lp, 1000000000LL);
        ASSERT_TRUE(co.success);
        QSWAP::AddLiquidity_input li{ a.issuer, a.assetName, assets, 0, 0 };
        QSWAP::AddLiquidity_output lo;
        increaseEnergy(lp, qu + QSWAP_ADDITIONAL_FEE);
        invokeUserProcedure(QSWAP_CONTRACT_INDEX, 4, li, lo, lp, qu + QSWAP_ADDITIONAL_FEE);   // QSWAP keeps its fee
        ASSERT_EQ(lo.assetAmount, assets);
        ASSERT_EQ(lo.quAmount, qu);
    }

    sint64 qswapQuoteQuIn(const Asset& a, sint64 qu)
    {
        QSWAP::QuoteExactQuInput_input in{ a.issuer, a.assetName, qu };
        QSWAP::QuoteExactQuInput_output out;
        callFunction(QSWAP_CONTRACT_INDEX, 4, in, out);
        return out.assetAmountOut;
    }

    sint64 qswapQuoteAssetIn(const Asset& a, sint64 assets)
    {
        QSWAP::QuoteExactAssetInput_input in{ a.issuer, a.assetName, assets };
        QSWAP::QuoteExactAssetInput_output out;
        callFunction(QSWAP_CONTRACT_INDEX, 6, in, out);
        return out.quAmountOut;
    }

    // Someone swaps qu QU into a's QSWAP pool (moves its price).
    void qswapSwapQuIn(const id& from, const Asset& a, sint64 qu)
    {
        QSWAP::SwapExactQuForAsset_input in{ a.issuer, a.assetName, 0 };
        QSWAP::SwapExactQuForAsset_output out;
        increaseEnergy(from, qu);
        invokeUserProcedure(QSWAP_CONTRACT_INDEX, 6, in, out, from, qu);
    }

    // TESTEXD (index above QPOOL's) as a live IPO: an empty 676-slot book. Its IPO runs only in the epoch
    // before its construction epoch, so the caller must set system.epoch to that.
    void initIpoTarget() { INIT_CONTRACT(TESTEXD); }

    IPO* ipoBook() { return (IPO*)contractStates[TESTEXD_CONTRACT_INDEX]; }

    uint32 offerPosition(const id& from, uint64 holdingId, uint64 costUnits, uint64 askPrice)
    {
        QPOOL::OfferPosition_input input{ holdingId, costUnits, askPrice };
        QPOOL::OfferPosition_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_OFFER_POSITION, input, output, from, actionFee(from));
        return output.returnCode;
    }

    uint32 cancelOffer(const id& from, uint64 holdingId)
    {
        QPOOL::CancelOffer_input input{ holdingId };
        QPOOL::CancelOffer_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_CANCEL_OFFER, input, output, from, actionFee(from));
        return output.returnCode;
    }

    // Names the offer's current cost units and the holding's current shares, as a buyer reading them first would.
    QPOOL::BuyPosition_output buyPosition(const id& from, uint64 holdingId, const id& seller, uint64 pay)
    {
        QPOOL::OfferKey fk{ seller, holdingId };
        QPOOL::Offer f{ 0, 0, 0 };
        getState()->offers.get(fk, f);
        QPOOL::BuyPosition_input input{ holdingId, seller, (f.costUnits != 0) ? f.costUnits : 1,
            getState()->holdings.get(holdingId).shares };
        QPOOL::BuyPosition_output output;
        increaseEnergy(from, pay);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_BUY_POSITION, input, output, from, pay);
        return output;
    }

    QPOOL::DepositHoldingAsset_output depositAsset(const id& from, uint64 poolId,
        const Asset& asset, uint64 amount, uint64 seatUnits)
    {
        QPOOL::DepositHoldingAsset_input input{ poolId, asset, amount, seatUnits };
        QPOOL::DepositHoldingAsset_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_DEPOSIT_ASSET, input, output, from, actionFee(from));
        return output;
    }

    uint32 setAdmission(const id& from, uint64 poolId, const id& member, uint64 allowed)
    {
        QPOOL::SetAdmission_input input{ poolId, member, allowed };
        QPOOL::SetAdmission_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SET_ADMISSION, input, output, from, actionFee(from));
        return output.returnCode;
    }

    uint32 setPermissioned(const id& from, uint64 poolId, uint64 permissioned)
    {
        QPOOL::SetPermissioned_input input{ poolId, permissioned };
        QPOOL::SetPermissioned_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SET_PERMISSIONED, input, output, from, actionFee(from));
        return output.returnCode;
    }

    uint32 registerDividendPayer(const id& from, const Asset& asset, const id& payer)
    {
        // Same layout as QPOOL's RegisterDividendPayer_input/_output, which aren't public.
        struct { Asset asset; id payer; } input{ asset, payer };
        struct { uint32 returnCode; } output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_REGISTER_DIVIDEND_PAYER, input, output, from, actionFee(from));
        return output.returnCode;
    }

    uint32 rescaleHolding(const id& from, uint64 holdingId, uint64 factor)
    {
        QPOOL::RescaleHolding_input input{ holdingId, factor };
        QPOOL::RescaleHolding_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_RESCALE_HOLDING, input, output, from, actionFee(from));
        return output.returnCode;
    }

    QPOOL::SettleIpo_output settleIpo(const id& from, uint64 holdingId)
    {
        QPOOL::SettleIpo_input input{ holdingId };
        QPOOL::SettleIpo_output output;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_SETTLE_IPO, input, output, from, actionFee(from));
        return output;
    }

    // Same layout as QPOOL's PayDividend_input/_output.
    uint32 payDividend(const id& from, const Asset& asset, uint64 amount)
    {
        struct { Asset asset; } input{ asset };
        struct { uint32 returnCode; uint64 paid; } output;
        increaseEnergy(from, amount);
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, QP_PAY_DIVIDEND, input, output, from, amount);
        return output.returnCode;
    }

    // A plain QU transfer (no procedure) from a wallet to QPOOL, as the tick processor delivers it.
    void plainTransfer(const id& from, uint64 amount)
    {
        increaseEnergy(QPOOL_ID, amount);
        notifyContractOfIncomingTransfer(from, QPOOL_ID, amount, QPI::TransferType::standardTransaction);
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

    // A contract that pays QPOOL with qpi.payDividend() (TESTEXC, a core test contract).
    void initTestExC()
    {
        INIT_CONTRACT(TESTEXC);
        callSystemProcedure(TESTEXC_CONTRACT_INDEX, INITIALIZE);
    }
    sint64 contractPayDividend(const Asset& asset, sint64 amount)
    {
        increaseEnergy(id(TESTEXC_CONTRACT_INDEX, 0, 0, 0), amount);
        TESTEXC::QpiPayDividend_input input{ QPOOL_ID, amount, asset };
        TESTEXC::QpiPayDividend_output output = 0;
        invokeUserProcedure(TESTEXC_CONTRACT_INDEX, 22, input, output, OUTSIDER, 0);
        return output;
    }

    // Core's default shareholder voting (procedures 65534/65535, functions 65531-65533).
    uint16 proposeSetting(const id& from, uint64 variable, sint64 value, sint64 fee = QPOOL_SHAREHOLDER_PROPOSAL_FEE)
    {
        QPOOL::SetShareholderProposal_input input;
        setMemory(input, 0);
        input.epoch = (uint16)system.epoch;
        input.type = ProposalTypes::VariableYesNo;
        input.data.variableOptions.variable = variable;
        input.data.variableOptions.value = value;
        QPOOL::SetShareholderProposal_output output = INVALID_PROPOSAL_INDEX;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, 65534, input, output, from, fee);
        return output;
    }

    // All of the voter's shares vote yes (1) or no (0).
    bool voteSetting(const id& from, uint16 proposalIndex, sint64 voteValue)
    {
        QPOOL::GetShareholderProposal_input gin{ proposalIndex };
        QPOOL::GetShareholderProposal_output gout;
        callFunction(QPOOL_CONTRACT_INDEX, 65533, gin, gout);
        ProposalSingleVoteDataV1 input{ proposalIndex, gout.proposal.type, gout.proposal.tick, voteValue };
        QPOOL::SetShareholderVotes_output output = 0;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, 65535, input, output, from, 0, false);
        return output;
    }

    // A full ProposalMultiVoteDataV1-format vote (what wallets send): all of the voter's votes on voteValue.
    bool voteSettingMulti(const id& from, uint16 proposalIndex, sint64 voteValue)
    {
        QPOOL::GetShareholderProposal_input gin{ proposalIndex };
        QPOOL::GetShareholderProposal_output gout;
        callFunction(QPOOL_CONTRACT_INDEX, 65533, gin, gout);
        QPOOL::CastShareholderVotes_input v;
        setMemory(v, 0);
        v.proposalIndex = proposalIndex;
        v.proposalType = gout.proposal.type;
        v.proposalTick = gout.proposal.tick;
        v.voteValues.set(0, voteValue);
        for (int i = 1; i < 8; ++i) v.voteValues.set(i, NO_VOTE_VALUE);
        QPOOL::CastShareholderVotes_output out = 0;
        invokeUserProcedure(QPOOL_CONTRACT_INDEX, 65535, v, out, from, 0);
        return out;
    }

    void initTestExA()
    {
        INIT_CONTRACT(TESTEXA);
        callSystemProcedure(TESTEXA_CONTRACT_INDEX, INITIALIZE);
    }
    // TESTEXA, as a QPOOL shareholder, votes through qpi.setShareholderVotes (QPOOL's SET_SHAREHOLDER_VOTES).
    bool contractVoteSetting(uint16 proposalIndex, sint64 voteValue)
    {
        QPOOL::GetShareholderProposal_input gin{ proposalIndex };
        QPOOL::GetShareholderProposal_output gout;
        callFunction(QPOOL_CONTRACT_INDEX, 65533, gin, gout);
        TESTEXA::SetVotesInOtherContractAsShareholder_input in;
        setMemory(in, 0);
        in.voteData.proposalIndex = proposalIndex;
        in.voteData.proposalType = gout.proposal.type;
        in.voteData.proposalTick = gout.proposal.tick;
        in.voteData.voteValues.set(0, voteValue);
        for (int i = 1; i < 8; ++i) in.voteData.voteValues.set(i, NO_VOTE_VALUE);
        in.otherContractIndex = QPOOL_CONTRACT_INDEX;
        TESTEXA::SetVotesInOtherContractAsShareholder_output out;
        out.success = 0;
        invokeUserProcedure(TESTEXA_CONTRACT_INDEX, 41, in, out, OUTSIDER, 0);
        return out.success;
    }

    QPOOL::GetStats_output getStats()
    {
        QPOOL::GetStats_input input;
        QPOOL::GetStats_output output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_STATS, input, output);
        return output;
    }

    // Same layout as QPOOL's GetSource_input/_output. Returns found (0/1) and the ledger's holdings count.
    uint32 getSource(const id& source, uint64 kind, uint64 assetName, uint64& holdings)
    {
        struct { id source; uint64 kind; uint64 assetName; } input{ source, kind, assetName };
        struct { uint32 found; uint64 v[12]; } output;
        callFunction(QPOOL_CONTRACT_INDEX, QP_GET_SOURCE, input, output);
        holdings = output.v[1];
        return output.found;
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
        // Money only votes on proposals opened after the tick it arrived in.
        advanceTicks(1);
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
        QPOOL::Ownership own{ 0, uint128(0, 0), 0 };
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
        p.holdingCount += 1;
        getState()->pools.set(poolId, p);
        return hid;
    }

    // An IPO target row as END_EPOCH's snapshot (and, if reconciled, BEGIN_EPOCH) leaves it.
    uint64 fabricateIpoTarget(uint64 index, uint64 bidEpoch, uint64 snapshotEpoch, uint64 finalPrice,
        uint64 reconciled, uint64 liveSeats = 0, uint64 liveValue = 0)
    {
        for (uint64 r = 0; r < QPOOL_MAX_IPO_TARGETS; ++r)
        {
            QPOOL::IpoTarget row = getState()->ipoTargets.get(r);
            if (row.ipoContractIndex != 0) continue;
            setMemory(row, 0);
            row.ipoContractIndex = index;
            row.unsettled = 1;
            row.bidEpoch = bidEpoch;
            row.snapshotEpoch = snapshotEpoch;
            row.finalPrice = finalPrice;
            row.liveSeats = liveSeats;
            row.liveValue = liveValue;
            row.reconciled = reconciled;
            getState()->ipoTargets.set(r, row);
            return r;
        }
        return QPOOL_MAX_IPO_TARGETS;
    }

    QPOOL::IpoTarget ipoTargetOf(uint64 index)
    {
        for (uint64 r = 0; r < QPOOL_MAX_IPO_TARGETS; ++r)
        {
            if (getState()->ipoTargets.get(r).ipoContractIndex == index) return getState()->ipoTargets.get(r);
        }
        QPOOL::IpoTarget none;
        setMemory(none, 0);
        return none;
    }

    void setIpoSeat(uint64 index, uint64 price, uint64 shares, uint64 spent)
    {
        QPOOL::IpoPriceKey k{ index, price };
        QPOOL::IpoSeat seat{ shares, spent };
        getState()->ipoSeats.set(k, seat);
    }

    bool getIpoSeat(uint64 index, uint64 price, QPOOL::IpoSeat& seat)
    {
        QPOOL::IpoPriceKey k{ index, price };
        return getState()->ipoSeats.get(k, seat);
    }

    // An unsettled IPO holding bidding at `prices`, funded 60/40 by Alice and Bob (poolWith6040).
    uint64 fabricateIpoHolding(uint64 poolId, uint64 index, std::vector<uint64> prices, uint64 atRisk, uint64 available)
    {
        uint64 hid = getState()->holdingCount;
        QPOOL::Holding h = getState()->holdings.get(hid);
        h.poolId = poolId;
        h.asset = Asset{ NULL_ID, 0 };
        h.shares = 0;
        h.costBasis = atRisk + available;
        h.ipoContractIndex = index;
        h.ipoMaxPrice = prices[0];
        h.ipoAtRisk = atRisk;
        h.ipoAvailable = available;
        h.active = 1;
        getState()->holdings.set(hid, h);
        getState()->holdingCount = hid + 1;
        QPOOL::IpoBids bids;
        setMemory(bids, 0);
        bids.count = prices.size();
        for (uint64 j = 0; j < prices.size(); ++j) bids.prices.set(j, prices[j]);
        getState()->ipoBids.set(hid, bids);

        QPOOL::OwnKey ok;
        QPOOL::Ownership own{ 0, uint128(0, 0), 0 };
        own.cost = (h.costBasis * 60) / 100; ok.member = ALICE; ok.holdingId = hid;
        getState()->ownership.set(ok, own);
        own.cost = h.costBasis - own.cost; ok.member = BOB;
        getState()->ownership.set(ok, own);

        QPOOL::ContribKey ck;
        QPOOL::Contribution cc;
        ck.member = ALICE; ck.poolId = poolId;
        getState()->contributions.get(ck, cc);
        cc.uncommitted -= (h.costBasis * 60) / 100; cc.committed += (h.costBasis * 60) / 100;
        getState()->contributions.set(ck, cc);
        ck.member = BOB;
        getState()->contributions.get(ck, cc);
        cc.uncommitted -= h.costBasis - (h.costBasis * 60) / 100; cc.committed += h.costBasis - (h.costBasis * 60) / 100;
        getState()->contributions.set(ck, cc);
        auto p = getState()->pools.get(poolId);
        p.uncommittedTotal -= h.costBasis;
        p.committedTotal += h.costBasis;
        p.holdingCount += 1;
        p.ipoHoldings += 1;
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
    auto p1 = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
    EXPECT_EQ(p1.returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(ALICE), before);
    // unchanged by proposing -- just the create-pool fee + both members' join fees from poolWith6040()
    EXPECT_EQ(t.getStats().pendingRevenue, QPOOL_CREATE_POOL_FEE + 2 * QPOOL_JOIN_FEE);

    // Second live proposal from the same member in the same pool is refused —
    // this is the spam guard that replaces the old per-proposal fee.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0).returnCode,
              QPOOL_ERR_PROPOSAL_PENDING);

    // A different member is unaffected.
    EXPECT_EQ(t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 20, 0, 0).returnCode,
              QPOOL_OK);

    // Non-members cannot propose.
    EXPECT_EQ(t.propose(OUTSIDER, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 1000, 1, 0, 0).returnCode,
              QPOOL_ERR_NOT_MEMBER);

    // Once the first proposal is resolved, the member may propose again.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).status, QPOOL_PROP_REJECTED); // no quorum
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0).returnCode,
              QPOOL_OK);
}

TEST(TestQPool, BuyProposalRequiresSlippageBound)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();

    // shares == 0 means a zero min-shares-out, which would be sandwichable.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 0, 0, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // Asking to deploy more than the pool holds.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), 2000000, 50, 0, 0).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // Below the floor QSWAP's flat fee would eat too much of it (R9).
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY - 1, 50, 0, 0).returnCode,
              QPOOL_ERR_BUY_TOO_SMALL);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0).returnCode,
              QPOOL_OK);
}

TEST(TestQPool, VoteWeightIsUncommittedForBuys)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);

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
    auto p1 = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
    EXPECT_EQ(t.vote(BOB, p1.proposalId, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).returnCode, QPOOL_ERR_WINDOW_OPEN);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p1.proposalId).status, QPOOL_PROP_REJECTED);

    // Quorum met but a tie loses (yes must strictly exceed no).
    auto p2 = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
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
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);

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

    // The vote passes (quorum met, Alice's yes clears Bob's absent no). A passed
    // BUY charges its YES voters at Execute, so Alice stays locked until then...
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.withdraw(ALICE, pid, 1).returnCode, QPOOL_ERR_INSUFFICIENT_BALANCE);

    // ...or until the mandate expires unexecuted; then her full balance is free again.
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.withdraw(ALICE, pid, 600000).returnCode, QPOOL_OK);
}

TEST(TestQPool, PassedProposalExpiresOutsideExecuteWindow)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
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

// A later contributor must not dilute an existing holding's payouts — the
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

    // Carol is new to the pool, so she also pays the one-time join fee.
    sint64 sellerBefore = getBalance(ALICE);
    auto b = t.buyPosition(CAROL, hid, ALICE, 50000 + QPOOL_JOIN_FEE);
    EXPECT_EQ(b.returnCode, QPOOL_OK);
    EXPECT_EQ(b.costUnitsBought, 300000ULL);
    // QU goes to the seller, not the pool -- minus the 1% management fee
    // (50000 * 1% = 500), same rate as a dividend or a market sale.
    EXPECT_EQ(getBalance(ALICE) - sellerBefore, 49500LL);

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
    // Admission gates who may JOIN; an existing member can still top up.
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 100000).returnCode, QPOOL_OK);
    // A new address that was never admitted can't get in.
    EXPECT_EQ(t.contribute(CAROL, c.poolId, 100000 + QPOOL_JOIN_FEE).returnCode, QPOOL_ERR_NOT_ADMITTED);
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
    EXPECT_EQ(t.setPermissioned(CREATOR, QPOOL_MAX_POOLS - 1, 1), QPOOL_ERR_NOT_FOUND);  // valid range, never created

    // Flip to permissioned.
    EXPECT_EQ(t.setPermissioned(CREATOR, c.poolId, 1), QPOOL_OK);
    EXPECT_EQ(t.getPool(c.poolId).permissioned, 1ULL);

    // The gate is on joining: ALICE, already a member, keeps her balance and can still top up.
    EXPECT_EQ(t.getMember(c.poolId, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.contribute(ALICE, c.poolId, 100000).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getMember(c.poolId, ALICE).uncommitted, 700000ULL);

    // A brand-new address is refused entirely while permissioned, and refunded.
    sint64 before = getBalance(CAROL);
    EXPECT_EQ(t.contribute(CAROL, c.poolId, 100000 + QPOOL_JOIN_FEE).returnCode, QPOOL_ERR_NOT_ADMITTED);
    EXPECT_EQ(getBalance(CAROL) - before, (sint64)(100000 + QPOOL_JOIN_FEE));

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

TEST(TestQPool, EndEpochSplitsRevenueThirtyTwentyEighteenTenTenTenTwo)
{
    ContractTestingQPool t;
    // Two pool registrations put 2 x 25,000,000 QU of revenue on the books.
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.createPool(ALICE, POOL_NAME + 1, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getStats().pendingRevenue, 2 * QPOOL_CREATE_POOL_FEE);
    const QTREAT::StateData* qtreat = (const QTREAT::StateData*)contractStates[QTREAT_CONTRACT_INDEX];
    const uint64 qtreatFund0 = qtreat->dividendFund;

    t.endEpoch();

    // 30% = 15,000,000 -> 22,189 per share x 676 = 14,999,764 to QPOOL's shareholders.
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 14999764ULL);
    // 20% into QTREAT's dividend fund, 18% to QPAYHUB, 10% earmarked for the QPAY buy-and-burn.
    EXPECT_EQ(t.getState()->totalQtreatDeposited, 10000000ULL);
    EXPECT_EQ(qtreat->dividendFund - qtreatFund0, 10000000ULL);           // booked in QTREAT's fund
    EXPECT_EQ(t.getState()->totalQpayhubDeposited, 9000000ULL);
    EXPECT_EQ(t.getState()->qpayBuyPot, 5000000ULL);
    // 10% to the dev wallet.
    EXPECT_EQ(getBalance(DEV_WALLET), 5000000);
    EXPECT_EQ(t.getStats().totalDevPaid, 5000000ULL);
    // 10% QDOGE leg: no QDOGE pool on QSWAP here, so nothing is bought and the QU waits in the pot.
    EXPECT_EQ(t.getState()->totalQdogeBought, 0ULL);
    EXPECT_EQ(t.getState()->qdogeBuyPot, 5000000ULL);
    EXPECT_EQ(t.getStats().qdogeBuyPot, 5000000ULL);
    // Only the 2% and the rounding are burned: 1,000,000 + 236.
    EXPECT_EQ(t.getStats().totalBurned, 1000236ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, 0ULL);
}

// A low execution-fee reserve is refilled first: the shareholders' 30% goes to the burn, up to what the
// reserve misses below QPOOL_FEE_RESERVE_TARGET.
TEST(TestQPool, EndEpochRefillsALowFeeReserveFromTheShareholderPart)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.createPool(ALICE, POOL_NAME + 1, 0).returnCode, QPOOL_OK);

    // Missing 5,000,000: the shareholders get 15,000,000 - 5,000,000 = 10,000,000 -> 14,792 x 676 = 9,999,392.
    setContractFeeReserve(QPOOL_CONTRACT_INDEX, QPOOL_FEE_RESERVE_TARGET - 5000000);
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 9999392ULL);
    // The other legs are unchanged; the burn takes the 5,000,000 plus the usual 2% and rounding.
    EXPECT_EQ(t.getState()->totalQtreatDeposited, 10000000ULL);
    EXPECT_EQ(t.getState()->totalQpayhubDeposited, 9000000ULL);
    EXPECT_EQ(t.getStats().totalBurned,
        50000000ULL - 9999392ULL - 10000000ULL - 9000000ULL - 5000000ULL - 5000000ULL - 5000000ULL);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), QPOOL_FEE_RESERVE_TARGET - 5000000 + (sint64)t.getStats().totalBurned);

    // An empty reserve takes the whole shareholder part.
    EXPECT_EQ(t.createPool(BOB, POOL_NAME + 2, 0).returnCode, QPOOL_OK);
    setContractFeeReserve(QPOOL_CONTRACT_INDEX, 0);
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 9999392ULL);
}

TEST(TestQPool, EndEpochSmallRevenueSkipsOnlyTheShareholderLeg)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    // Drain the registration and join fees first so only the small skim remains.
    t.endEpoch();
    EXPECT_EQ(t.getStats().pendingRevenue, 0ULL);
    uint64 distBefore = t.getStats().totalDistributedToShareholders;
    uint64 burnedBefore = t.getStats().totalBurned;
    uint64 qtreatBefore = t.getState()->totalQtreatDeposited;
    uint64 qpayhubBefore = t.getState()->totalQpayhubDeposited;
    uint64 potBefore = t.getState()->qpayBuyPot;
    uint64 qdPotBefore = t.getState()->qdogeBuyPot;
    uint64 devBefore = t.getStats().totalDevPaid;

    // A 100,000 dividend yields a 1,000 fee. 30% of it is less than one QU per share, so the
    // shareholder leg pays nothing; the other legs still run and the rest is burned.
    t.creditPayout(hid, 100000);
    EXPECT_EQ(t.getStats().pendingRevenue, 1000ULL);
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, distBefore);
    EXPECT_EQ(t.getState()->totalQtreatDeposited - qtreatBefore, 200ULL);
    EXPECT_EQ(t.getState()->totalQpayhubDeposited - qpayhubBefore, 180ULL);
    EXPECT_EQ(t.getState()->qpayBuyPot - potBefore, 100ULL);
    EXPECT_EQ(t.getStats().totalDevPaid - devBefore, 100ULL);
    // QDOGE's 100 is kept in the pot, not burned.
    EXPECT_EQ(t.getState()->qdogeBuyPot - qdPotBefore, 100ULL);
    // 300 (shareholders, unpaid) + 20 (the 2%) burned.
    EXPECT_EQ(t.getStats().totalBurned - burnedBefore, 320ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, 0ULL);
}

// The dev wallet constant is the identity profitphil gave, checksum included.
TEST(TestQPool, DevWalletIsTheGivenIdentity)
{
    CHAR16 w[61];
    getIdentity(DEV_WALLET.m256i_u8, w, false);
    char c[61];
    for (int i = 0; i < 61; ++i) c[i] = (char)w[i];
    EXPECT_STREQ(c, "BOZZATALHMJDPFHPLHSMAQDFJOXCLTTURQCGPMMNYDPIGJHSPMFYJAJEMEED");
}

// The QDOGE cut is never burned as QU: it waits in qdogeBuyPot while there is no pool or the pot is under
// 10x QSWAP's fee, and the whole pot is swapped (then the QDOGE burned) once it can buy, even in an epoch
// with no new revenue.
TEST(TestQPool, QdogePotWaitsUntilItCanBuyAndIsNeverBurnedAsQu)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    const uint64 rev = t.getStats().pendingRevenue;                        // pool fee and join fees
    t.endEpoch();
    const uint64 pot0 = t.getState()->qdogeBuyPot;
    EXPECT_EQ(pot0, rev / 10);                                             // no QDOGE pool yet: kept
    ASSERT_GE(pot0, 10 * (uint64)QPOOL_QSWAP_SELL_FEE);
    EXPECT_EQ(t.getState()->totalQdogeSpent, 0ULL);
    // Everything else was paid out or burned; the QDOGE part was not burned.
    EXPECT_EQ(t.getStats().totalBurned, rev - t.getStats().totalDistributedToShareholders
        - t.getState()->totalQtreatDeposited - t.getState()->totalQpayhubDeposited - t.getState()->qpayBuyPot
        - t.getStats().totalDevPaid - pot0);

    issueAndGive(QDOGE_ISSUER, "QDOGE", 1000000000LL, QSWAP_CONTRACT_INDEX, QDOGE_ISSUER, 0);
    const Asset qdoge{ QDOGE_ISSUER, QPOOL_QDOGE_ASSET_NAME };
    ASSERT_EQ(assetNameOf("QDOGE"), QPOOL_QDOGE_ASSET_NAME);
    t.qswapPool(QDOGE_ISSUER, qdoge, 100000000LL, 100000000LL);
    // The END_EPOCH that first sees the pool only reads it; nothing is bought.
    t.endEpochAndNext();
    EXPECT_EQ(t.getState()->qdogeBuyPot, pot0);
    EXPECT_EQ(t.getState()->qdogeRefQu, 100000000ULL);

    // No new revenue this epoch; the carried pot still buys, but only 1% of the pool's 100,000,000 QU.
    const uint64 spend = 100000000ULL / QPOOL_QSWAP_POOL_SHARE_DIV;
    ASSERT_GT(pot0, spend);
    const sint64 quote = t.qswapQuoteQuIn(qdoge, (sint64)spend - QSWAP_ADDITIONAL_FEE);
    ASSERT_GT(quote, 0);
    const sint64 bal0 = getBalance(QPOOL_ID);
    const uint64 burned0 = t.getStats().totalBurned;
    t.endEpoch();
    EXPECT_EQ(t.getState()->qdogeBuyPot, pot0 - spend);                    // the rest waits
    EXPECT_EQ(t.getState()->totalQdogeSpent, spend);
    EXPECT_EQ(t.getState()->totalQdogeBought, (uint64)quote);
    EXPECT_EQ(t.getState()->totalQdogeBurned, (uint64)quote);
    EXPECT_EQ(t.getState()->qdogeUnburned, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - (sint64)spend);
    EXPECT_EQ(t.getStats().totalBurned, burned0);                          // no QU burned

    // The next epoch buys the next slice.
    ++system.epoch;
    t.endEpoch();
    EXPECT_GT(t.getState()->totalQdogeSpent, spend);
    EXPECT_LT(t.getState()->qdogeBuyPot, pot0 - spend);
}

// A shallow QDOGE pool gets nothing even once it is the reference: 1% of its 5,000,000 QU is under 10x
// QSWAP's fee, so the pot waits and nothing is swapped.
TEST(TestQPool, ShallowQdogePoolCannotTakeThePot)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    t.fabricateHolding(pid, 1000000);
    t.endEpoch();
    const uint64 pot0 = t.getState()->qdogeBuyPot;
    ASSERT_GT(pot0, 1000000ULL);

    issueAndGive(QDOGE_ISSUER, "QDOGE", 1000000000LL, QSWAP_CONTRACT_INDEX, QDOGE_ISSUER, 0);
    const Asset qdoge{ QDOGE_ISSUER, QPOOL_QDOGE_ASSET_NAME };
    t.qswapPool(QDOGE_ISSUER, qdoge, 1000LL, 5000000LL);                   // QDOGE priced at 5,000 QU
    const sint64 bal0 = getBalance(QPOOL_ID);
    t.endEpochAndNext();                                                   // read as the reference
    t.endEpoch();
    EXPECT_EQ(t.getState()->qdogeBuyPot, pot0);
    EXPECT_EQ(t.getState()->totalQdogeSpent, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0);
}

// ======================== IPO accounting ========================

TEST(TestQPool, IpoProposalValidatesIndexNameAndBudget)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    // The share name of a contract in its IPO isn't known yet: the asset must be all-zero.
    Asset noAsset{ NULL_ID, 0 };
    Asset shareAsset{ NULL_ID, 18671117686362193ULL }; // "QPAYHUB"

    // bidInIPO needs SELF_INDEX < target, so a lower index must be refused.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        10000, 10, 1000, QPOOL_CONTRACT_INDEX - 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // A named asset (or any issuer) is refused.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, shareAsset,
                        10000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, t.token(),
                        10000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    // The budget must be exactly price x shares, and within the pool's uncommitted QU.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        1000000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        2000000, 2000, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_INVALID_INPUT);

    // Below QPOOL_IPO_MIN_BID (1,000,000): refused, whatever the split between price and shares.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        10000, 10, 1000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_IPO_BID_TOO_SMALL);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        999000, 1, 999000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_ERR_IPO_BID_TOO_SMALL);
    EXPECT_EQ(t.getStats().proposalCount, 0ULL);

    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset,
                        1000000, 500, 2000, QPOOL_CONTRACT_INDEX + 1).returnCode,
              QPOOL_OK);
}

// An IPO that wins nothing must return every committed QU to its funders so
// they are free to fund the next attempt.
TEST(TestQPool, LostIpoReturnsCapitalAndRetiresHolding)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;

    // A failed IPO attempt: budget committed, nothing won, the bid refunded into ipoAvailable.
    uint64 hid = t.fabricateIpoHolding(pid, target, { 1000 }, 0, 1000000);
    // Snapshot: the IPO failed (finalPrice 0), already reconciled; the epoch has moved on.
    t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 0, 1);
    system.epoch = (unsigned short)(bidEpoch + 1);

    auto s = t.settleIpo(CREATOR, hid);
    EXPECT_EQ(s.returnCode, QPOOL_OK);
    EXPECT_EQ(s.shares, 0ULL);
    EXPECT_EQ(s.returnedToMembers, 1000000ULL);

    // Capital is back as uncommitted, ready for a fresh attempt.
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);
    EXPECT_EQ(t.getPool(pid).uncommittedTotal, 1000000ULL);
    // The empty holding is retired, and the target row is freed with it.
    EXPECT_EQ(t.getHolding(hid).active, 0ULL);
    EXPECT_EQ(t.ipoTargetOf(target).ipoContractIndex, 0ULL);
}

TEST(TestQPool, SettleIpoRefusesWhileCapitalStillAtRisk)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;

    uint64 hid = t.fabricateIpoHolding(pid, target, { 1000 }, 500000, 500000);
    uint64 row = t.fabricateIpoTarget(target, bidEpoch, 0, 0, 0);

    // The auction is still running: no snapshot yet.
    EXPECT_EQ(t.settleIpo(CREATOR, hid).returnCode, QPOOL_ERR_WINDOW_OPEN);

    // Snapshot taken at the end of the bid epoch, but that epoch hasn't ended for everyone yet.
    QPOOL::IpoTarget r = t.getState()->ipoTargets.get(row);
    r.snapshotEpoch = bidEpoch;
    t.getState()->ipoTargets.set(row, r);
    EXPECT_EQ(t.settleIpo(CREATOR, hid).returnCode, QPOOL_ERR_WINDOW_OPEN);

    // Next epoch, but BEGIN_EPOCH hasn't checked the snapshot yet: contracts with a lower index
    // could still bid after QPOOL's snapshot, so it isn't final until ReconcileIpoTarget ran.
    system.epoch = (unsigned short)(bidEpoch + 1);
    EXPECT_EQ(t.settleIpo(CREATOR, hid).returnCode, QPOOL_ERR_WINDOW_OPEN);
}

// H1: a contract with a lower index runs END_EPOCH after QPOOL and can still bid. Here it raised
// the clearing price from 900 to 950 after QPOOL's snapshot: QPOOL's 5 seats at 900 were outbid
// and its 10 seats at 1000 pay 950 each. BEGIN_EPOCH reconciles the seat rows from the refunds
// that actually arrived and the shares QPOOL actually holds, then settles from the corrected rows.
TEST(TestQPool, IpoReconcileCorrectsSnapshotOutbidByLowerIndexContract)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    // QPOOL bid 10 seats at 1000 and 5 at 900 (value 14,500, all at risk).
    uint64 hid = t.fabricateIpoHolding(pid, target, { 1000, 900 }, 14500, 0);
    // The snapshot: book full at 900, QPOOL in it with all 15 seats.
    t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 900, 0, 15, 14500);
    t.setIpoSeat(target, 1000, 10, 9000);
    t.setIpoSeat(target, 900, 5, 4500);
    t.getState()->ipoSnapEpoch = bidEpoch;
    t.getState()->ipoSnapPot = 777;
    // What really happened: 4,500 refunded for the outbid seats, 500 for the 10 that paid 950.
    t.getState()->ipoRefundEscrow = 777 + 5000;
    increaseEnergy(QPOOL_ID, 777 + 5000);
    // The new contract's shares: QPOOL holds the 10 it won; the name is already paired.
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 10);
    t.getState()->indexNames.set(target, name);
    t.getState()->contractNames.set(name, target);

    system.epoch = (unsigned short)(bidEpoch + 1);
    t.beginEpoch();

    QPOOL::IpoTarget row = t.ipoTargetOf(target);
    QPOOL::IpoSeat seat;
    EXPECT_EQ(t.getState()->ipoReconcileChanged, 1ULL);
    EXPECT_EQ(t.getState()->ipoReconcileFallbacks, 0ULL);
    // The holding settled in the same BEGIN_EPOCH, from the corrected rows: 10 shares for 9,500,
    // and the 5,000 that came back returned to Alice and Bob 60/40.
    auto h = t.getHolding(hid);
    EXPECT_EQ(h.shares, 10ULL);
    EXPECT_EQ(h.costBasis, 9500ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 600000ULL - 8700ULL + 3000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL - 5800ULL + 2000ULL);
    EXPECT_EQ(t.getState()->ipoRefundEscrow, 777ULL);
    // Rows are cleared once the last holding of the target settled.
    EXPECT_FALSE(t.getIpoSeat(target, 900, seat));
    EXPECT_EQ(row.ipoContractIndex, 0ULL);
}

// The reconciled rows themselves. No holding bids here, so nothing settles and the rows stay to be read.
TEST(TestQPool, IpoReconcileRewritesSeatRows)
{
    ContractTestingQPool t;
    t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    uint64 rowIdx = t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 900, 0, 15, 14500);
    t.setIpoSeat(target, 1000, 10, 9000);
    t.setIpoSeat(target, 900, 5, 4500);
    t.getState()->ipoSnapEpoch = bidEpoch;
    t.getState()->ipoSnapPot = 0;
    t.getState()->ipoRefundEscrow = 5000;
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 10);
    t.getState()->indexNames.set(target, name);
    t.getState()->contractNames.set(name, target);

    system.epoch = (unsigned short)(bidEpoch + 1);
    t.beginEpoch();

    QPOOL::IpoTarget row = t.getState()->ipoTargets.get(rowIdx);
    EXPECT_EQ(row.reconciled, 1ULL);
    EXPECT_EQ(row.finalPrice, 950ULL);
    QPOOL::IpoSeat seat;
    ASSERT_TRUE(t.getIpoSeat(target, 1000, seat));
    EXPECT_EQ(seat.shares, 10ULL);
    EXPECT_EQ(seat.spent, 9500ULL);
    EXPECT_FALSE(t.getIpoSeat(target, 900, seat));
}

// The book wasn't full at QPOOL's snapshot (the IPO looked failed), then lower-index contracts
// filled it at 800. QPOOL won all 10 of its seats. The share name wasn't paired yet either: it is
// the one zero-issuer name QPOOL holds that no contract has, so reconciliation pairs it.
TEST(TestQPool, IpoReconcileFindsWinAfterEmptySnapshotAndPairsName)
{
    ContractTestingQPool t;
    t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    uint64 rowIdx = t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 0, 0, 10, 10000);
    t.setIpoSeat(target, 1000, 10, 0);
    t.getState()->ipoSnapEpoch = bidEpoch;
    t.getState()->ipoSnapPot = 0;
    t.getState()->ipoRefundEscrow = 2000;
    // An older contract's share whose name was never paired, sent to QPOOL: not new this epoch,
    // so it can't be mistaken for the target's.
    issueAndGive(NULL_ID, "OLDNAME", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 1);
    t.getState()->contractNames.set(assetNameOf("OLDNAME"), 0);
    t.getState()->nameBaselineDone = 1;       // as after QPOOL's first BEGIN_EPOCH
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 10);

    system.epoch = (unsigned short)(bidEpoch + 1);
    t.beginEpoch();

    QPOOL::IpoTarget row = t.getState()->ipoTargets.get(rowIdx);
    EXPECT_EQ(row.reconciled, 1ULL);
    EXPECT_EQ(row.finalPrice, 800ULL);
    QPOOL::IpoSeat seat;
    ASSERT_TRUE(t.getIpoSeat(target, 1000, seat));
    EXPECT_EQ(seat.shares, 10ULL);
    EXPECT_EQ(seat.spent, 8000ULL);
    EXPECT_EQ(t.getState()->indexNames.get(target), name);
}

// Numbers that don't add up (more refunds than QPOOL had at stake) but QPOOL holds every seat's
// share: nothing to trim, the snapshot's rows stand.
TEST(TestQPool, IpoReconcileKeepsSnapshotWhenRefundsDontAddUp)
{
    ContractTestingQPool t;
    t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    uint64 rowIdx = t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 900, 0, 15, 14500);
    t.setIpoSeat(target, 1000, 10, 9000);
    t.setIpoSeat(target, 900, 5, 4500);
    t.getState()->ipoSnapEpoch = bidEpoch;
    t.getState()->ipoSnapPot = 0;
    t.getState()->ipoRefundEscrow = 20000;
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 15);
    t.getState()->indexNames.set(target, name);
    t.getState()->contractNames.set(name, target);

    system.epoch = (unsigned short)(bidEpoch + 1);
    t.beginEpoch();

    QPOOL::IpoTarget row = t.getState()->ipoTargets.get(rowIdx);
    EXPECT_EQ(row.reconciled, 1ULL);
    EXPECT_EQ(row.finalPrice, 900ULL);
    EXPECT_EQ(t.getState()->ipoReconcileFallbacks, 1ULL);
    EXPECT_EQ(t.getState()->ipoReconcileChanged, 0ULL);
    QPOOL::IpoSeat seat;
    ASSERT_TRUE(t.getIpoSeat(target, 900, seat));
    EXPECT_EQ(seat.shares, 5ULL);
    EXPECT_EQ(seat.spent, 4500ULL);
}

// Refunds that don't add up and fewer shares than the snapshot's seats (a lower-index contract
// outbid QPOOL after it): the seats are trimmed to the shares held, lowest price first, so the
// holding settles instead of failing NAME_UNPROVEN forever.
TEST(TestQPool, IpoReconcileTrimsSeatsToHeldSharesWhenRefundsDontAddUp)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    uint64 hid = t.fabricateIpoHolding(pid, target, { 1000, 900 }, 14500, 0);
    uint64 rowIdx = t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 900, 0, 15, 14500);
    t.setIpoSeat(target, 1000, 10, 9000);
    t.setIpoSeat(target, 900, 5, 4500);
    // Refunds can't be told apart (the snapshot's pot isn't from this epoch).
    t.getState()->ipoSnapEpoch = bidEpoch - 1;
    t.getState()->ipoSnapPot = 0;
    t.getState()->ipoRefundEscrow = 5000;
    increaseEnergy(QPOOL_ID, 5000);
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 12);
    t.getState()->indexNames.set(target, name);
    t.getState()->contractNames.set(name, target);

    system.epoch = (unsigned short)(bidEpoch + 1);
    t.beginEpoch();

    EXPECT_EQ(t.getState()->ipoReconcileFallbacks, 1ULL);
    // 3 seats trimmed from the 900 run: 10 at 1000 and 2 at 900 kept, each at the snapshot's 900.
    auto h = t.getHolding(hid);
    EXPECT_EQ(h.ipoSettled, 1ULL);
    EXPECT_EQ(h.shares, 12ULL);
    EXPECT_EQ(h.costBasis, 12ULL * 900ULL);
    // 14,500 - 10,800 = 3,700 came back to Alice and Bob from the refund escrow.
    EXPECT_EQ(t.getState()->ipoRefundEscrow, 5000ULL - 3700ULL);
    EXPECT_EQ(t.getState()->ipoTargets.get(rowIdx).ipoContractIndex, 0ULL);
}

// The snapshot over-counts the shares QPOOL holds (BEGIN_EPOCH kept it because it couldn't check it).
// Settlement takes the shares that are really there and pays the missing seats back from the refund
// pot instead of refusing forever (which kept every dividend of the contract in escrow).
TEST(TestQPool, SettleIpoCapsAtTheSharesReallyHeld)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    const uint64 bidEpoch = system.epoch;
    const uint64 name = assetNameOf("IPOTGT");

    uint64 hid = t.fabricateIpoHolding(pid, target, { 1000, 900 }, 14500, 0);
    t.fabricateIpoTarget(target, bidEpoch, bidEpoch, 900, 1, 15, 14500);
    t.setIpoSeat(target, 1000, 10, 9000);
    t.setIpoSeat(target, 900, 5, 4500);
    t.getState()->ipoRefundEscrow = 5000;
    increaseEnergy(QPOOL_ID, 5000);
    issueAndGive(NULL_ID, "IPOTGT", NUMBER_OF_COMPUTORS, QX_CONTRACT_INDEX, QPOOL_ID, 12);
    t.getState()->indexNames.set(target, name);
    t.getState()->contractNames.set(name, target);
    system.epoch = (unsigned short)(bidEpoch + 1);

    auto r = t.settleIpo(OUTSIDER, hid);
    EXPECT_EQ(r.returnCode, QPOOL_OK);
    auto h = t.getHolding(hid);
    EXPECT_EQ(h.ipoSettled, 1ULL);
    EXPECT_EQ(h.shares, 12ULL);
    // 12 of the 15 seats at their snapshot cost: 13,500 x 12 / 15 = 10,800; 3,700 back from the pot.
    EXPECT_EQ(h.costBasis, 10800ULL);
    EXPECT_EQ(r.returnedToMembers, 3700ULL);
    EXPECT_EQ(t.getState()->ipoRefundEscrow, 1300ULL);
}

// Every state-changing procedure that isn't paid otherwise needs QPOOL_ACTION_FEE, burned into the
// execution-fee reserve; with less attached, nothing happens and the reward comes back.
TEST(TestQPool, ActionFeeIsRequiredAndBurnedIntoTheReserve)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    sint64 aliceBefore = getBalance(ALICE);
    sint64 reserveBefore = getContractFeeReserve(QPOOL_CONTRACT_INDEX);
    uint64 uncommitted = t.getMember(pid, ALICE).uncommitted;

    EXPECT_EQ(t.withdrawPaying(ALICE, pid, 10000, QPOOL_ACTION_FEE - 1).returnCode, QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(getBalance(ALICE) - aliceBefore, (sint64)QPOOL_ACTION_FEE - 1);      // funded, then refunded in full
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, uncommitted);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), reserveBefore);

    // More than the fee: the rest comes back, the fee is burned, the withdrawal goes through.
    aliceBefore = getBalance(ALICE);
    EXPECT_EQ(t.withdrawPaying(ALICE, pid, 10000, 5000).returnCode, QPOOL_OK);
    EXPECT_EQ(getBalance(ALICE) - aliceBefore, 5000 - (sint64)QPOOL_ACTION_FEE + 10000);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, uncommitted - 10000);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), reserveBefore + (sint64)QPOOL_ACTION_FEE);

    // A refused call still burns the fee (anti-spam).
    EXPECT_EQ(t.withdrawPaying(ALICE, pid, 0, QPOOL_ACTION_FEE).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), reserveBefore + 2 * (sint64)QPOOL_ACTION_FEE);
}

// Dividend dust can't force a state write: a plain transfer under QPOOL_MIN_DIVIDEND from a wallet is
// handed back, and PayDividend refuses it.
TEST(TestQPool, DividendDustIsNotBooked)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    issueAndGive(TOKEN_ISSUER, "TOKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ TOKEN_ISSUER, assetNameOf("TOKA") };
    auto d = t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000);
    ASSERT_EQ(d.returnCode, QPOOL_OK);

    uint64 revenueBefore = t.getStats().pendingRevenue;
    sint64 issuerBefore = getBalance(TOKEN_ISSUER);
    t.plainTransfer(TOKEN_ISSUER, QPOOL_MIN_DIVIDEND - 1);
    EXPECT_EQ(getBalance(TOKEN_ISSUER) - issuerBefore, (sint64)QPOOL_MIN_DIVIDEND - 1);
    EXPECT_EQ(t.getHolding(d.holdingId).totalPayouts, 0ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore);

    issuerBefore = getBalance(TOKEN_ISSUER);
    EXPECT_EQ(t.payDividend(TOKEN_ISSUER, tokA, QPOOL_MIN_DIVIDEND - 1), QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(getBalance(TOKEN_ISSUER) - issuerBefore, (sint64)QPOOL_MIN_DIVIDEND - 1);      // funded by the helper, refunded in full
    EXPECT_EQ(t.getHolding(d.holdingId).totalPayouts, 0ULL);

    // From the minimum on it is a dividend.
    t.plainTransfer(TOKEN_ISSUER, QPOOL_MIN_DIVIDEND);
    // 99% after the management fee, less per-share rounding.
    EXPECT_NEAR((double)t.getHolding(d.holdingId).totalPayouts, (double)(QPOOL_MIN_DIVIDEND - QPOOL_MIN_DIVIDEND / 100), 1.0);
}

// A contract's transfers can't be handed back from inside the callback (and a lower-index contract can't
// call PayDividend), so a contract payer may pay for one token only.
TEST(TestQPool, ContractPayerPaysForOneTokenOnly)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    const id contractIssuer(4, 0, 0, 0);
    issueAndGive(contractIssuer, "CTKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    issueAndGive(contractIssuer, "CTKB", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ contractIssuer, assetNameOf("CTKA") };
    Asset tokB{ contractIssuer, assetNameOf("CTKB") };
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000).returnCode, QPOOL_OK);
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, tokB, 1000, 1000).returnCode, QPOOL_ERR_SOURCE_CONFLICT);
    // More of the same token is fine.
    EXPECT_EQ(t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000).returnCode, QPOOL_OK);
}

// Sale fees revenue couldn't cover are a deficit, repaid from the next revenue before anything is paid out.
TEST(TestQPool, RevenueDeficitIsRepaidFirst)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);      // 25,000,000 revenue
    t.getState()->revenueDeficit = 30000000;
    t.endEpoch();
    EXPECT_EQ(t.getStats().revenueDeficit, 5000000ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, 0ULL);
    EXPECT_EQ(t.getState()->totalQtreatDeposited, 0ULL);

    EXPECT_EQ(t.createPool(ALICE, POOL_NAME + 1, 0).returnCode, QPOOL_OK);
    t.endEpoch();
    EXPECT_EQ(t.getStats().revenueDeficit, 0ULL);
    // 20% of the 20,000,000 left after the repayment.
    EXPECT_EQ(t.getState()->totalQtreatDeposited, 4000000ULL);
}

// Kinds past SELL_QX_LIMIT (the last one) are refused.
TEST(TestQPool, UnknownProposalKindIsRefused)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_SELL_QX_LIMIT + 1, t.token(), 1000, 0, 0, hid).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.propose(ALICE, pid, 0, t.token(), 1000, 0, 0, hid).returnCode, QPOOL_ERR_INVALID_INPUT);
}

// ======================== Security regressions ========================

// F1: a token's issuer can't make another contract's plain transfers count as its dividends.
// QUTIL (index 4) pays dividends for many tokens with plain transfers; naming it as payer needs its
// consent, which it can never give (it can't call QPOOL).
TEST(TestQPool, DividendPayerNeedsThePayersConsent)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    const id QUTIL_ID = id(QUTIL_CONTRACT_INDEX, 0, 0, 0);
    issueAndGive(TOKEN_ISSUER, "TOKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    issueAndGive(TOKEN_ISSUER, "TOKB", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ TOKEN_ISSUER, assetNameOf("TOKA") };
    Asset tokB{ TOKEN_ISSUER, assetNameOf("TOKB") };

    // Only the issuer names a payer, and only for a token that exists.
    EXPECT_EQ(t.registerDividendPayer(OUTSIDER, tokA, OUTSIDER), QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.registerDividendPayer(TOKEN_ISSUER, Asset{ TOKEN_ISSUER, assetNameOf("NOPE") }, BOB), QPOOL_ERR_INVALID_INPUT);

    // Naming QUTIL is recorded but never takes effect.
    EXPECT_EQ(t.registerDividendPayer(TOKEN_ISSUER, tokA, QUTIL_ID), QPOOL_OK);
    auto dA = t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000);
    EXPECT_EQ(dA.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getState()->holdings.get(dA.holdingId).dividendPayer, NULL_ID);

    // Naming BOB: only BOB can accept (or decline), and only for himself.
    EXPECT_EQ(t.registerDividendPayer(TOKEN_ISSUER, tokB, BOB), QPOOL_OK);
    EXPECT_EQ(t.registerDividendPayer(CAROL, tokB, CAROL), QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.registerDividendPayer(BOB, tokB, CAROL), QPOOL_ERR_NOT_AUTHORIZED);
    EXPECT_EQ(t.registerDividendPayer(BOB, tokB, BOB), QPOOL_OK);
    auto dB = t.depositAsset(CREATOR, c.poolId, tokB, 1000, 1000);
    EXPECT_EQ(dB.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getState()->holdings.get(dB.holdingId).dividendPayer, BOB);

    // GetSource finds each TOKEN ledger by (source, kind, assetName): TOKA's under its issuer,
    // TOKB's under BOB, and none under QUTIL.
    uint64 ledgerHoldings = 0;
    EXPECT_EQ(t.getSource(TOKEN_ISSUER, QPOOL_SOURCE_TOKEN, tokA.assetName, ledgerHoldings), 1U);
    EXPECT_EQ(ledgerHoldings, 1ULL);
    EXPECT_EQ(t.getSource(BOB, QPOOL_SOURCE_TOKEN, tokB.assetName, ledgerHoldings), 1U);
    EXPECT_EQ(ledgerHoldings, 1ULL);
    EXPECT_EQ(t.getSource(QUTIL_ID, QPOOL_SOURCE_TOKEN, tokA.assetName, ledgerHoldings), 0U);
    EXPECT_EQ(t.getSource(TOKEN_ISSUER, QPOOL_SOURCE_TOKEN, tokB.assetName, ledgerHoldings), 0U);

    // While QPOOL holds the token its payer is frozen, so it never has two ledgers.
    EXPECT_EQ(t.registerDividendPayer(TOKEN_ISSUER, tokB, NULL_ID), QPOOL_ERR_PAYER_LOCKED);
    EXPECT_EQ(t.registerDividendPayer(TOKEN_ISSUER, tokA, CAROL), QPOOL_ERR_PAYER_LOCKED);
}

// A wallet that pays for two tracked tokens can't be auto-attributed: its plain transfer is handed
// back instead of becoming QPOOL revenue, and PayDividend credits the token it names. A payer with one
// tracked token is still attributed from a plain transfer.
TEST(TestQPool, AmbiguousPlainTransferIsHandedBackAndPayDividendNamesTheToken)
{
    ContractTestingQPool t;
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    issueAndGive(TOKEN_ISSUER, "TOKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    issueAndGive(TOKEN_ISSUER, "TOKB", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ TOKEN_ISSUER, assetNameOf("TOKA") };
    Asset tokB{ TOKEN_ISSUER, assetNameOf("TOKB") };
    auto dA = t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000);
    ASSERT_EQ(dA.returnCode, QPOOL_OK);

    // One tracked token: a plain transfer from the issuer is TOKA's dividend.
    t.plainTransfer(TOKEN_ISSUER, 100000);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 99000ULL);

    // A second token of the same issuer (anyone holding one share could add it).
    auto dB = t.depositAsset(CREATOR, c.poolId, tokB, 1, 1);
    ASSERT_EQ(dB.returnCode, QPOOL_OK);
    uint64 revenueBefore = t.getStats().pendingRevenue;
    sint64 issuerBefore = getBalance(TOKEN_ISSUER);
    t.plainTransfer(TOKEN_ISSUER, 100000);
    EXPECT_EQ(getBalance(TOKEN_ISSUER) - issuerBefore, 100000);         // handed back
    EXPECT_EQ(t.getStats().pendingRevenue, revenueBefore);               // not kept as revenue
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 99000ULL);

    // PayDividend names the token: TOKA's holders get it, TOKB's don't.
    EXPECT_EQ(t.payDividend(TOKEN_ISSUER, tokA, 50000), QPOOL_OK);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 99000ULL + 49500ULL);
    EXPECT_EQ(t.getHolding(dB.holdingId).totalPayouts, 0ULL);
    // A token QPOOL doesn't track is refunded.
    sint64 outsiderBefore = getBalance(OUTSIDER);
    EXPECT_EQ(t.payDividend(OUTSIDER, Asset{ TOKEN_ISSUER, assetNameOf("NOPE") }, 7000), QPOOL_ERR_NOT_FOUND);
    EXPECT_EQ(getBalance(OUTSIDER) - outsiderBefore, 7000);
}

// F4: rescaling a holding while a SELL vote on it may still be cast would let a small holder outvote
// the rest (cast votes and eligibleWeight stay at the old scale). The check is O(1): the latest SELL
// proposal's open tick, waited out for its lifetime. A bought holding's rescale also keeps the pool's
// committedTotal in step.
TEST(TestQPool, RescaleHoldingRefusedWhileProposalOpenAndKeepsCommittedTotal)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    uint64 committedBefore = t.getPool(pid).committedTotal;

    // A real SELL proposal records its open tick on the holding.
    auto pr = t.propose(ALICE, pid, QPOOL_KIND_SELL_QX, t.token(), 1000, 100, 10, hid);
    ASSERT_EQ(pr.returnCode, QPOOL_OK);
    EXPECT_EQ(t.getState()->holdings.get(hid).lastSellOpenTick, (uint64)system.tick);

    EXPECT_EQ(t.rescaleHolding(ALICE, hid, 10), QPOOL_ERR_PROPOSAL_OPEN);
    t.advanceTicks(QPOOL_PROPOSAL_LIFETIME);
    EXPECT_EQ(t.rescaleHolding(ALICE, hid, 10), QPOOL_ERR_PROPOSAL_OPEN);

    t.advanceTicks(1);
    EXPECT_EQ(t.rescaleHolding(OUTSIDER, hid, 10), QPOOL_ERR_NOT_MEMBER);
    EXPECT_EQ(t.rescaleHolding(ALICE, hid, 10), QPOOL_OK);
    EXPECT_EQ(t.getHolding(hid).costBasis, 10000000ULL);
    EXPECT_EQ(t.getPosition(hid, ALICE).cost, 6000000ULL);
    EXPECT_EQ(t.getPosition(hid, BOB).cost, 4000000ULL);
    EXPECT_EQ(t.getPool(pid).committedTotal, committedBefore + 9000000ULL);

    // A resting offer from any roster member still blocks it.
    ASSERT_EQ(t.offerPosition(BOB, hid, 4000000, 1), QPOOL_OK);
    EXPECT_EQ(t.rescaleHolding(ALICE, hid, 2), QPOOL_ERR_OFFERS_PENDING);
}

// #10: money handed back or deposited after a BUY proposal opened has no vote on it, but the money
// the member already had keeps its vote (before, any new money took the member's whole vote away).
TEST(TestQPool, NewMoneyDoesNotTakeAwayTheVoteOfOldMoney)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    // QPOOL counts money added within one vote window as new (it doesn't keep a per-tick history),
    // so the members' first deposits are made older than that here.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);

    // Alice tops up after the proposal opened: she still votes with the 600,000 she had.
    EXPECT_EQ(t.contribute(ALICE, pid, 300000).returnCode, QPOOL_OK);
    auto va = t.vote(ALICE, p.proposalId, 1);
    EXPECT_EQ(va.returnCode, QPOOL_OK);
    EXPECT_EQ(va.weight, 600000ULL);

    // Carol joins after it opened: she had nothing then, so she has no vote on it.
    EXPECT_EQ(t.contribute(CAROL, pid, 500000 + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
    EXPECT_EQ(t.vote(CAROL, p.proposalId, 1).returnCode, QPOOL_ERR_DEPOSIT_AFTER_OPEN);

    // The cast weight never exceeds what was eligible when the vote opened.
    auto pr = t.getProposal(p.proposalId);
    EXPECT_LE(pr.yesWeight + pr.noWeight, pr.eligibleWeight);

    // A proposal opened after the top-up counts all of it.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    t.tally(CREATOR, p.proposalId);
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    auto p2 = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
    ASSERT_EQ(p2.returnCode, QPOOL_OK);
    EXPECT_EQ(t.vote(ALICE, p2.proposalId, 1).weight, 900000ULL);
}

// #8: one pool can't fill the shared votes table for every other pool.
TEST(TestQPool, VoteRowsHaveAPerPoolQuota)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    auto p = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, t.token(), QPOOL_QSWAP_MIN_BUY, 50, 0, 0);
    ASSERT_EQ(p.returnCode, QPOOL_OK);

    EXPECT_EQ(t.vote(ALICE, p.proposalId, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getState()->pools.get(pid).voteRows, 1ULL);

    // Quota reached: refused before anything is written.
    auto pool = t.getState()->pools.get(pid);
    pool.voteRows = QPOOL_MAX_VOTES_PER_POOL;
    t.getState()->pools.set(pid, pool);
    EXPECT_EQ(t.vote(BOB, p.proposalId, 0).returnCode, QPOOL_ERR_CAPACITY);
    pool.voteRows = 1;
    t.getState()->pools.set(pid, pool);
    EXPECT_EQ(t.vote(BOB, p.proposalId, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.getState()->pools.get(pid).voteRows, 2ULL);

    // Released rows give the quota back. The BUY passes: the tally releases Bob's NO row and keeps
    // Alice's YES row (she pays at Execute); the mandate then expires and releases that one too.
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    EXPECT_EQ(t.tally(CREATOR, p.proposalId).status, QPOOL_PROP_PASSED);
    EXPECT_EQ(t.getState()->pools.get(pid).voteRows, 1ULL);
    t.advanceTicks(QPOOL_EXECUTE_WINDOW + 1);
    EXPECT_EQ(t.execute(CREATOR, p.proposalId).returnCode, QPOOL_ERR_WINDOW_CLOSED);
    EXPECT_EQ(t.getState()->pools.get(pid).voteRows, 0ULL);
    EXPECT_EQ(t.getState()->votes.population(), 0ULL);
}

// F6: a seat can only be offered whole, or in parts of at least QPOOL_MIN_OFFER_UNITS that leave at
// least as much behind, so dust parcels can't be cut off and used to fill a pool's offer quota.
TEST(TestQPool, OffersHaveAMinimumParcel)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);

    EXPECT_EQ(t.offerPosition(ALICE, hid, QPOOL_MIN_OFFER_UNITS - 1, 1000), QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 600000 - QPOOL_MIN_OFFER_UNITS + 1, 1000), QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.offerPosition(ALICE, hid, QPOOL_MIN_OFFER_UNITS, 1000), QPOOL_OK);
    EXPECT_EQ(t.offerPosition(ALICE, hid, 600000 - QPOOL_MIN_OFFER_UNITS, 1000), QPOOL_OK);
    // The whole seat can always be offered.
    EXPECT_EQ(t.offerPosition(ALICE, hid, 600000, 1000), QPOOL_OK);
}

// CreatePool is paid in QU only: QPAY under QPOOL's management is not taken in place of the fee.
TEST(TestQPool, CreatePoolIsPaidInQuOnly)
{
    ContractTestingQPool t;
    const id QPAY_ISSUER = ID(
        _Q, _P, _A, _Y, _N, _O, _W, _S, _W, _Z, _M, _G, _H, _F, _E, _A,
        _E, _V, _J, _X, _G, _Z, _A, _V, _S, _H, _A, _B, _A, _Z, _D, _D,
        _B, _D, _I, _H, _T, _E, _B, _O, _P, _C, _O, _G, _H, _R, _G, _B,
        _C, _Y, _C, _U, _Z, _O, _H, _C);
    issueAndGive(QPAY_ISSUER, "QPAY", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset qpay{ QPAY_ISSUER, assetNameOf("QPAY") };
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0, 0).returnCode, QPOOL_ERR_INSUFFICIENT_FEE);
    EXPECT_EQ(numberOfShares(qpay, AssetOwnershipSelect::byOwner(CREATOR), AssetPossessionSelect::byPossessor(CREATOR)), 1000000);
    EXPECT_EQ(t.getState()->totalQpayBurned, 0ULL);
    EXPECT_EQ(t.getState()->poolCount, 0ULL);
}

// L1: QPUMP (index 31, below QPOOL) is in the embedded name table, so its shares need no pairing.
TEST(TestQPool, QpumpIsAKnownContract)
{
    EXPECT_EQ(QPOOL_KNOWN_CONTRACTS, 31ULL);
    EXPECT_EQ(assetNameOf("QPUMP"), 344894820433ULL);
    EXPECT_EQ(assetNameOf((const char*)contractDescriptions[31].assetName), 344894820433ULL);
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

// ======================== End to end: QX buy, resting bid, cancel, sell ========================

// One holding through its whole QX life with real QX orders: a buy that fills partly at once and rests the
// rest, a later fill credited by ReconcileHolding, the rest cancelled back to the YES voters, then a sale.
TEST(TestQPool, QxBuyRestReconcileCancelThenSell)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    issueAndGive(TOKEN_ISSUER, "QXT", 1000000, QX_CONTRACT_INDEX, DAVE, 1000);
    const Asset qxt{ TOKEN_ISSUER, assetNameOf("QXT") };
    ASSERT_EQ(t.qxAsk(DAVE, qxt, 1000, 300), 300);

    // Buy 500 at 1,000 with 500,000: 300 fill now against Dave's ask, 200 rest as a QX bid.
    auto pr = t.propose(ALICE, pid, QPOOL_KIND_BUY_QX, qxt, 500000, 500, 1000, 0);
    ASSERT_EQ(pr.returnCode, QPOOL_OK);
    t.passProposal(pr.proposalId);
    sint64 bal0 = getBalance(QPOOL_ID);
    auto ex = t.execute(CREATOR, pr.proposalId);
    ASSERT_EQ(ex.returnCode, QPOOL_OK);
    const uint64 hid = ex.holdingId;
    EXPECT_EQ(ex.acquired, 300ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 500000);                // 300,000 paid + 200,000 escrowed in QX
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 300);
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    EXPECT_EQ(h.shares, 300ULL);
    EXPECT_EQ(h.pendingShares, 200ULL);
    EXPECT_EQ(h.costBasis, 500000ULL);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 300000ULL);    // 60/40 of 500,000
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 200000ULL);
    EXPECT_EQ(t.getProposal(pr.proposalId).status, QPOOL_PROP_EXECUTED);

    // Dave sells 150 more into the resting bid; ReconcileHolding credits them.
    ASSERT_EQ(t.qxAsk(DAVE, qxt, 1000, 150), 150);
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 450);
    auto rc = t.reconcile(CREATOR, hid);
    EXPECT_EQ(rc.returnCode, QPOOL_OK);
    EXPECT_EQ(rc.shares, 450ULL);
    EXPECT_EQ(rc.pendingShares, 50ULL);

    // The operator cancels the unfilled 50: 50,000 comes back from QX to the buyers, 60/40.
    EXPECT_EQ(t.cancelQxBid(ALICE, pid, hid).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    auto cb = t.cancelQxBid(CREATOR, pid, hid);
    EXPECT_EQ(cb.returnCode, QPOOL_OK);
    EXPECT_EQ(cb.cancelledShares, 50ULL);
    EXPECT_EQ(cb.refunded, 50000ULL);
    EXPECT_EQ(cb.pendingLeft, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 450000);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 330000ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 220000ULL);
    h = t.getState()->holdings.get(hid);
    EXPECT_EQ(h.shares, 450ULL);
    EXPECT_EQ(h.pendingShares, 0ULL);
    EXPECT_EQ(h.costBasis, 450000ULL);

    // Sell 200 now with a floor of 1,000 while Carol bids 1,200: they trade at Carol's price.
    ASSERT_EQ(t.qxBid(CAROL, qxt, 1200, 200), 200);
    auto sp = t.propose(ALICE, pid, QPOOL_KIND_SELL_QX, qxt, 200000, 200, 1000, hid);
    ASSERT_EQ(sp.returnCode, QPOOL_OK);
    t.passProposal(sp.proposalId);
    sint64 bal1 = getBalance(QPOOL_ID);
    auto sx = t.execute(CREATOR, sp.proposalId);
    ASSERT_EQ(sx.returnCode, QPOOL_OK);
    EXPECT_EQ(sx.sold, 200ULL);
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 250);
    EXPECT_EQ(t.sharesOf(qxt, CAROL), 200);
    EXPECT_EQ(t.getState()->holdings.get(hid).shares, 250ULL);
    // QX's trade fee is 0.3% + 1 = 721 of 240,000, so QPOOL receives 239,279; the 1% management fee (2,392)
    // stays as revenue and 236,887 is owed to the seat owners.
    EXPECT_EQ(getBalance(QPOOL_ID) - bal1, 239279);
    EXPECT_EQ(sx.proceeds, 236887ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).totalPayouts, 236887ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).costBasis, 450000ULL);
    EXPECT_EQ(t.getStats().totalManagementFees, 2392ULL);

    // The proceeds are owed to the seat owners in proportion to cost; each claim pays exactly that.
    sint64 a0 = getBalance(ALICE), b0 = getBalance(BOB);
    auto ca = t.claimPayout(ALICE, hid);
    auto cbo = t.claimPayout(BOB, hid);
    EXPECT_EQ(ca.returnCode, QPOOL_OK);
    EXPECT_EQ(cbo.returnCode, QPOOL_OK);
    EXPECT_EQ(ca.paid, 142132ULL);                                // 60% of 236,887, rounded down
    EXPECT_EQ(cbo.paid, 94754ULL);                                // 40%, rounded down (1 QU dust stays)
    EXPECT_EQ(t.claimPayout(ALICE, hid).paid, 0ULL);              // nothing twice
    EXPECT_EQ(getBalance(ALICE) - a0, (sint64)ca.paid);
    EXPECT_EQ(getBalance(BOB) - b0, (sint64)cbo.paid);
}

// Limit sell: what bids cover fills now, the rest rests as a QX ask; a later fill is credited, the rest cancelled.
TEST(TestQPool, QxLimitSellRestsThenCancelAsk)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    issueAndGive(TOKEN_ISSUER, "QXT", 1000000, QX_CONTRACT_INDEX, DAVE, 1000);
    const Asset qxt{ TOKEN_ISSUER, assetNameOf("QXT") };
    ASSERT_EQ(t.qxAsk(DAVE, qxt, 1000, 400), 400);
    auto pr = t.propose(ALICE, pid, QPOOL_KIND_BUY_QX, qxt, 400000, 400, 1000, 0);
    ASSERT_EQ(pr.returnCode, QPOOL_OK);
    t.passProposal(pr.proposalId);
    auto ex = t.execute(CREATOR, pr.proposalId);
    ASSERT_EQ(ex.returnCode, QPOOL_OK);
    const uint64 hid = ex.holdingId;
    ASSERT_EQ(ex.acquired, 400ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).pendingShares, 0ULL);

    // Limit sell 300 at 1,500 while Carol bids 1,500 for only 100.
    ASSERT_EQ(t.qxBid(CAROL, qxt, 1500, 100), 100);
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_SELL_QX_LIMIT, qxt, 1, 300, 1500, hid).returnCode, QPOOL_ERR_INVALID_INPUT);
    auto sp = t.propose(ALICE, pid, QPOOL_KIND_SELL_QX_LIMIT, qxt, 0, 300, 1500, hid);
    ASSERT_EQ(sp.returnCode, QPOOL_OK);
    t.passProposal(sp.proposalId);
    sint64 bal0 = getBalance(QPOOL_ID);
    auto sx = t.execute(CREATOR, sp.proposalId);
    ASSERT_EQ(sx.returnCode, QPOOL_OK);
    EXPECT_EQ(sx.sold, 100ULL);
    EXPECT_EQ(t.sharesOf(qxt, CAROL), 100);
    // 150,000 less QX's fee (450 + 1) arrives; 1% of that (1,495) is the management fee.
    EXPECT_EQ(getBalance(QPOOL_ID) - bal0, 149549);
    EXPECT_EQ(sx.proceeds, 148054ULL);
    auto rc = t.reconcile(CREATOR, hid);
    EXPECT_EQ(rc.returnCode, QPOOL_OK);
    EXPECT_EQ(rc.askShares, 200ULL);
    EXPECT_EQ(rc.shares, 100ULL);                                 // free shares; the 200 in the ask are still owned
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 300);

    // Carol buys 50 more from the resting ask: QX pays 75,000 - 226 at once, but it is credited to the holding
    // only by ReconcileHolding (1% fee: 747, so 74,027 more owed to the seat owners).
    sint64 bal1 = getBalance(QPOOL_ID);
    ASSERT_EQ(t.qxBid(CAROL, qxt, 1500, 50), 50);
    EXPECT_EQ(t.sharesOf(qxt, CAROL), 150);
    EXPECT_EQ(getBalance(QPOOL_ID) - bal1, 74774);
    EXPECT_EQ(t.getState()->holdings.get(hid).totalPayouts, 148054ULL);
    rc = t.reconcile(OUTSIDER, hid);                              // anyone may reconcile, not only the operator
    EXPECT_EQ(rc.returnCode, QPOOL_OK);
    EXPECT_EQ(rc.askShares, 150ULL);
    EXPECT_EQ(rc.shares, 100ULL);
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 250);
    EXPECT_EQ(t.getState()->holdings.get(hid).totalPayouts, 148054ULL + 74027ULL);

    // The operator takes the remaining 150 off the book.
    EXPECT_EQ(t.cancelQxAsk(BOB, pid, hid).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    auto ca = t.cancelQxAsk(CREATOR, pid, hid);
    EXPECT_EQ(ca.returnCode, QPOOL_OK);
    EXPECT_EQ(ca.cancelledShares, 150ULL);
    EXPECT_EQ(ca.pendingLeft, 0ULL);
    EXPECT_EQ(t.sharesOf(qxt, QPOOL_ID), 250);
    EXPECT_EQ(t.getState()->holdings.get(hid).shares, 250ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).totalPayouts, 222081ULL);   // a cancel pays nothing
}

// ======================== End to end: QPAY buy-and-burn ========================

static id qpayIssuer()
{
    id issuer;
    getPublicKeyFromIdentity((const unsigned char*)"QPAYNOWSWZMGHFEAEVJXGZAVSHABAZDDBDIHTEBOPCOGHRGBCYCUZOHCVLXG", issuer.m256i_u8);
    return issuer;
}

// The 10% QPAY pot waits while there is no QPAY pool on QSWAP. Once there is one, END_EPOCH buys at the pool's
// price for at most 1% of its QU reserve per epoch, burns the QPAY, and the rest of the pot waits. No QU is burned.
TEST(TestQPool, QpayPotBuysOnQswapAndBurns)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);   // 25,000,000 revenue
    t.endEpoch();
    const uint64 pot0 = t.getState()->qpayBuyPot;
    ASSERT_EQ(pot0, 2500000ULL);                                           // its 10%, kept: no pool yet
    EXPECT_EQ(t.getState()->totalQpaySpent, 0ULL);

    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    ASSERT_EQ(assetNameOf("QPAY"), QPOOL_QPAY_ASSET_NAME);
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 100000000LL, 100000000LL);
    t.endEpochAndNext();                                                   // first sight of the pool: read only
    EXPECT_EQ(t.getState()->qpayBuyPot, pot0);

    const uint64 spend = 100000000ULL / QPOOL_QSWAP_POOL_SHARE_DIV;     // 1,000,000
    const sint64 quote = t.qswapQuoteQuIn(qpay, (sint64)spend - QSWAP_ADDITIONAL_FEE);
    ASSERT_GT(quote, 0);
    const sint64 bal0 = getBalance(QPOOL_ID);
    const uint64 burned0 = t.getStats().totalBurned;
    t.endEpoch();
    EXPECT_EQ(t.getState()->qpayBuyPot, pot0 - spend);
    EXPECT_EQ(t.getState()->totalQpaySpent, spend);
    EXPECT_EQ(t.getStats().totalQpayBought, (uint64)quote);
    EXPECT_EQ(t.getState()->totalQpayBurned, (uint64)quote);
    EXPECT_EQ(t.getState()->qpayUnburned, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - (sint64)spend);
    EXPECT_EQ(t.getStats().totalBurned, burned0);
    // Burned for real: QPOOL holds no QPAY.
    EXPECT_EQ(numberOfShares(qpay, AssetOwnershipSelect::byOwner(QPOOL_ID), AssetPossessionSelect::byPossessor(QPOOL_ID)), 0);

    // The next epoch buys the next slice.
    ++system.epoch;
    t.endEpoch();
    EXPECT_GT(t.getState()->totalQpaySpent, spend);
    EXPECT_LT(t.getState()->qpayBuyPot, pot0 - spend);
}

// With both pools live, QDOGE and QPAY each buy their own slice from their own pot in the same END_EPOCH,
// and QPOOL's balance goes down by exactly the two spends.
TEST(TestQPool, QdogeAndQpayPotsBuyFromTheirOwnPots)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    t.endEpoch();
    const uint64 qpayPot0 = t.getState()->qpayBuyPot;
    const uint64 qdogePot0 = t.getState()->qdogeBuyPot;
    ASSERT_EQ(qpayPot0, 2500000ULL);
    ASSERT_EQ(qdogePot0, 2500000ULL);

    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 100000000LL, 100000000LL);              // 1% = 1,000,000
    const Asset qdoge{ QDOGE_ISSUER, QPOOL_QDOGE_ASSET_NAME };
    issueAndGive(QDOGE_ISSUER, "QDOGE", 1000000000LL, QSWAP_CONTRACT_INDEX, QDOGE_ISSUER, 0);
    t.qswapPool(QDOGE_ISSUER, qdoge, 100000000LL, 200000000LL);            // 1% = 2,000,000
    t.endEpochAndNext();

    const sint64 bal0 = getBalance(QPOOL_ID);
    t.endEpoch();
    EXPECT_EQ(t.getState()->qpayBuyPot, qpayPot0 - 1000000ULL);
    EXPECT_EQ(t.getState()->qdogeBuyPot, qdogePot0 - 2000000ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 3000000);
    EXPECT_GT(t.getState()->totalQpayBurned, 0ULL);
    EXPECT_GT(t.getState()->totalQdogeBurned, 0ULL);
}

// A shallow QPAY pool gets nothing even once it is the reference: 1% of its 5,000,000 QU is under 10x
// QSWAP's fee, so the pot waits.
TEST(TestQPool, ShallowQpayPoolCannotTakeThePot)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    t.endEpoch();
    const uint64 pot0 = t.getState()->qpayBuyPot;
    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 1000LL, 5000000LL);                    // QPAY priced at 5,000 QU
    const sint64 bal0 = getBalance(QPOOL_ID);
    t.endEpochAndNext();
    t.endEpoch();
    EXPECT_EQ(t.getState()->qpayBuyPot, pot0);
    EXPECT_EQ(t.getState()->totalQpaySpent, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0);
}

// The audit's attack: in an epoch's last tick a seller opens the QPAY pool with a few QPAY and 100x the pot
// in QU (QPAY at ~833,000 QU), so 1% of the reserve covers the whole pot, then pulls the liquidity next
// tick. A pool with no reading from an earlier END_EPOCH is never bought from.
TEST(TestQPool, FreshQpayPoolAtAnyPriceCannotTakeThePot)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    t.endEpochAndNext();
    const uint64 pot0 = t.getState()->qpayBuyPot;
    ASSERT_EQ(pot0, 2500000ULL);
    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 300LL, 250000000LL);
    const sint64 bal0 = getBalance(QPOOL_ID);
    t.endEpoch();
    EXPECT_EQ(t.getState()->totalQpaySpent, 0ULL);
    EXPECT_EQ(t.getState()->qpayBuyPot, pot0);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0);
}

// A last-tick pump of a pool that was fair at the previous END_EPOCH: the cap stays 1% of the reference
// reserve, and the pumped price returns far under 90% of what the reference gives, so nothing is swapped.
TEST(TestQPool, LastTickPumpCannotLiftTheCapOrThePrice)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 100000000LL, 100000000LL);
    t.endEpochAndNext();                                                   // pot 2,500,000; reference 100M/100M
    const uint64 pot0 = t.getState()->qpayBuyPot;
    ASSERT_EQ(pot0, 2500000ULL);
    ASSERT_EQ(t.getState()->qpayRefQu, 100000000ULL);

    t.qswapSwapQuIn(DAVE, qpay, 300000000LL);                              // QU reserve 4x, price ~16x
    const sint64 bal0 = getBalance(QPOOL_ID);
    t.endEpoch();
    EXPECT_EQ(t.getState()->totalQpaySpent, 0ULL);
    EXPECT_EQ(t.getState()->qpayBuyPot, pot0);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0);
}

// A full source table (QPOOL_SOURCE_SOFT_CAP ledgers, which deposits of cheap self-issued tokens could fill)
// must not stop the burn: QPOOL's own shares handed over by QSWAP need no ledger.
TEST(TestQPool, FullSourceTableDoesNotStopTheBurn)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    const Asset qpay{ qpayIssuer(), QPOOL_QPAY_ASSET_NAME };
    issueAndGive(qpay.issuer, "QPAY", 1000000000LL, QSWAP_CONTRACT_INDEX, qpay.issuer, 0);
    t.qswapPool(qpay.issuer, qpay, 100000000LL, 100000000LL);
    t.endEpochAndNext();

    alignas(QPOOL::SourceLedger) static unsigned char zero[sizeof(QPOOL::SourceLedger)] = {};
    const QPOOL::SourceLedger& led = *reinterpret_cast<const QPOOL::SourceLedger*>(zero);
    for (uint64 i = 0; t.getState()->sources.population() < QPOOL_SOURCE_SOFT_CAP; ++i)
    {
        QPOOL::SourceKey k{ OUTSIDER, QPOOL_SOURCE_TOKEN, 1000000 + i };
        t.getState()->sources.set(k, led);
    }
    t.endEpoch();
    EXPECT_GT(t.getState()->totalQpayBought, 0ULL);
    EXPECT_EQ(t.getState()->totalQpayBurned, t.getState()->totalQpayBought);
    EXPECT_EQ(t.getState()->qpayUnburned, 0ULL);
    EXPECT_EQ(numberOfShares(qpay, AssetOwnershipSelect::byOwner(QPOOL_ID), AssetPossessionSelect::byPossessor(QPOOL_ID)), 0);
}

// ======================== End to end: one token held by ten pools ========================

// Ten pools buy the same token on QX with different budgets and member splits. One plain-transfer dividend from
// the issuer must reach every pool in proportion to its shares and, inside a pool, every member in proportion to
// what they paid. (profitphil ran this on devnet; this is the automated version on our branch.)
TEST(TestQPool, OneDividendReachesTenPoolsAndEveryHolder)
{
    ContractTestingQPool t;
    const int N = 10;
    const sint64 PRICE = 100;
    issueAndGive(TOKEN_ISSUER, "DIVT", 1000000, QX_CONTRACT_INDEX, DAVE, 100000);
    const Asset divt{ TOKEN_ISSUER, assetNameOf("DIVT") };

    id creator[N], a[N], b[N];
    uint64 pid[N], prop[N], hid[N], aPaid[N], bPaid[N], shares[N];
    uint64 totalShares = 0;
    for (int i = 0; i < N; i++)
    {
        creator[i] = id(9000 + i, 1, 0, 0);
        a[i] = id(9000 + i, 2, 0, 0);
        b[i] = id(9000 + i, 3, 0, 0);
        auto c = t.createPool(creator[i], POOL_NAME + 100 + i, 0);
        ASSERT_EQ(c.returnCode, QPOOL_OK);
        pid[i] = c.poolId;
        // Budgets differ per pool and the split differs per pool too.
        aPaid[i] = 100000ULL * (i + 1);
        bPaid[i] = 50000ULL + 10000ULL * i;
        ASSERT_EQ(t.contribute(a[i], pid[i], aPaid[i] + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
        ASSERT_EQ(t.contribute(b[i], pid[i], bPaid[i] + QPOOL_JOIN_FEE).returnCode, QPOOL_OK);
        shares[i] = (aPaid[i] + bPaid[i]) / PRICE;
        totalShares += shares[i];
    }
    ASSERT_EQ(t.qxAsk(DAVE, divt, PRICE, (sint64)totalShares), (sint64)totalShares);
    t.advanceTicks(1);

    for (int i = 0; i < N; i++)
    {
        auto pr = t.propose(a[i], pid[i], QPOOL_KIND_BUY_QX, divt, aPaid[i] + bPaid[i], shares[i], PRICE, 0);
        ASSERT_EQ(pr.returnCode, QPOOL_OK);
        prop[i] = pr.proposalId;
        ASSERT_EQ(t.vote(a[i], prop[i], 1).returnCode, QPOOL_OK);
        ASSERT_EQ(t.vote(b[i], prop[i], 1).returnCode, QPOOL_OK);
    }
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    for (int i = 0; i < N; i++)
    {
        ASSERT_EQ(t.tally(creator[i], prop[i]).status, QPOOL_PROP_PASSED);
        auto ex = t.execute(creator[i], prop[i]);
        ASSERT_EQ(ex.returnCode, QPOOL_OK);
        ASSERT_EQ(ex.acquired, shares[i]);
        hid[i] = ex.holdingId;
    }
    ASSERT_EQ(t.sharesOf(divt, QPOOL_ID), (sint64)totalShares);

    // The issuer pays 1,000,000 for QPOOL's shares with a plain transfer; 1% management fee.
    const uint64 D = 1000000;
    const uint64 net = D - D * QPOOL_MANAGEMENT_PERMILLE / 1000;
    t.plainTransfer(TOKEN_ISSUER, D);

    uint64 sumPayouts = 0, sumClaims = 0;
    for (int i = 0; i < N; i++)
    {
        // Each pool's holding: its share of the net, at most a few QU of rounding below the exact value.
        const uint64 exactPool = net * shares[i] / totalShares;
        const uint64 got = t.getHolding(hid[i]).totalPayouts;
        EXPECT_LE(got, exactPool) << "pool " << i;
        EXPECT_GE(got + 2, exactPool) << "pool " << i;
        sumPayouts += got;

        // Each member: their share of the pool's payout, by what they paid.
        const uint64 cost = aPaid[i] + bPaid[i];
        sint64 a0 = getBalance(a[i]), b0 = getBalance(b[i]);
        auto ca = t.claimPayout(a[i], hid[i]);
        auto cb = t.claimPayout(b[i], hid[i]);
        ASSERT_EQ(ca.returnCode, QPOOL_OK);
        ASSERT_EQ(cb.returnCode, QPOOL_OK);
        const uint64 exactA = exactPool * aPaid[i] / cost, exactB = exactPool * bPaid[i] / cost;
        EXPECT_LE(ca.paid, exactA + 1) << "pool " << i;
        EXPECT_GE(ca.paid + 3, exactA) << "pool " << i;
        EXPECT_LE(cb.paid, exactB + 1) << "pool " << i;
        EXPECT_GE(cb.paid + 3, exactB) << "pool " << i;
        EXPECT_LE(ca.paid + cb.paid, got) << "pool " << i;     // never more than the pool was credited
        EXPECT_EQ(getBalance(a[i]) - a0, (sint64)ca.paid);
        EXPECT_EQ(getBalance(b[i]) - b0, (sint64)cb.paid);
        sumClaims += ca.paid + cb.paid;
        // The creator never paid in, so they have no seat and nothing to claim.
        EXPECT_EQ(t.getPosition(hid[i], creator[i]).found, 0U);
    }
    // Nothing is created: everything paid out stays within the net dividend, and rounding loses only dust.
    EXPECT_LE(sumPayouts, net);
    EXPECT_GE(sumPayouts + 2 * N, net);
    EXPECT_LE(sumClaims, sumPayouts);
    EXPECT_GE(sumClaims + 4 * N, net);
    EXPECT_EQ(t.getStats().totalManagementFees, D - net);
}

// ======================== End to end: QSWAP buy and sell ========================

// QPOOL mirrors QSWAP's flat per-swap fee (it can't use QSWAP's constant in contract code); keep them equal.
static_assert(QPOOL_QSWAP_SELL_FEE == QSWAP_ADDITIONAL_FEE);

TEST(TestQPool, QswapBuyThenSell)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    issueAndGive(TOKEN_ISSUER, "QSW", 100000000, QSWAP_CONTRACT_INDEX, TOKEN_ISSUER, 0);
    const Asset qsw{ TOKEN_ISSUER, assetNameOf("QSW") };
    t.qswapPool(TOKEN_ISSUER, qsw, 10000000, 10000000);

    // QSWAP keeps a flat 100,000 per swap, so a buy must be at least 10x that.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, qsw, QPOOL_QSWAP_MIN_BUY - 1, 1, 0, 0).returnCode,
              QPOOL_ERR_BUY_TOO_SMALL);

    // Buy with 1,000,000: QSWAP swaps 900,000 and QPOOL gets exactly its quote for that. The min-out is quoted
    // on the swapped part; the fee is part of the members' cost basis.
    const sint64 quote = t.qswapQuoteQuIn(qsw, 1000000 - QSWAP_ADDITIONAL_FEE);
    auto bp = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, qsw, 1000000, (uint64)quote, 0, 0);
    ASSERT_EQ(bp.returnCode, QPOOL_OK);
    t.passProposal(bp.proposalId);
    sint64 bal0 = getBalance(QPOOL_ID);
    auto ex = t.execute(CREATOR, bp.proposalId);
    ASSERT_EQ(ex.returnCode, QPOOL_OK);
    const uint64 hid = ex.holdingId;
    EXPECT_EQ((sint64)ex.acquired, quote);
    EXPECT_EQ(ex.refunded, 0ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 1000000);
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    EXPECT_EQ((sint64)h.shares, quote);
    EXPECT_EQ(h.costBasis, 1000000ULL);
    EXPECT_EQ(numberOfShares(qsw, AssetOwnershipSelect::byOwner(QPOOL_ID), AssetPossessionSelect::byPossessor(QPOOL_ID)), quote);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 0ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 0ULL);

    // Sell 200,000 of them with a 150,000 minimum.
    const sint64 sellQuote = t.qswapQuoteAssetIn(qsw, 200000);
    auto sp = t.propose(ALICE, pid, QPOOL_KIND_SELL_QSWAP, qsw, 150000, 200000, 0, hid);
    ASSERT_EQ(sp.returnCode, QPOOL_OK);
    t.passProposal(sp.proposalId);
    sint64 bal1 = getBalance(QPOOL_ID);
    auto sx = t.execute(CREATOR, sp.proposalId);
    ASSERT_EQ(sx.returnCode, QPOOL_OK);
    EXPECT_EQ(sx.sold, 200000ULL);
    // QSWAP pays its quote; QPOOL paid QSWAP's flat 100,000 for the call; 1% of the rest is the management fee.
    const sint64 received = sellQuote - QPOOL_QSWAP_SELL_FEE;
    EXPECT_EQ(getBalance(QPOOL_ID) - bal1, received);
    EXPECT_EQ(sx.proceeds, (uint64)(received - received * (sint64)QPOOL_MANAGEMENT_PERMILLE / 1000));
    EXPECT_EQ((sint64)t.getState()->holdings.get(hid).shares, quote - 200000);
    EXPECT_EQ(t.getState()->holdings.get(hid).totalPayouts, sx.proceeds);
}

// Partial funding for real: two buys share the same YES voters; the first one executed spends most of their QU.
// The second is then funded with less than it asked: its min-out scales with what QSWAP actually swaps, and
// below QPOOL_QSWAP_MIN_BUY it is refused with nothing written. The two buys use separate QSWAP pools, so the
// first does not move the second's price.
TEST(TestQPool, QswapPartialFundingScalesMinOutAndKeepsTheFloor)
{
    for (int round = 0; round < 2; round++)
    {
        ContractTestingQPool t;
        uint64 pid = t.poolWith6040();
        // round 0: pool 2,000,000 (Alice 1,600,000, Bob 400,000); round 1: pool 1,500,000.
        const uint64 extra = (round == 0) ? 1000000 : 500000;
        EXPECT_EQ(t.contribute(ALICE, pid, extra).returnCode, QPOOL_OK);
        t.advanceTicks(1);
        issueAndGive(TOKEN_ISSUER, "QSW", 2000000000LL, QSWAP_CONTRACT_INDEX, TOKEN_ISSUER, 0);
        issueAndGive(TOKEN_ISSUER, "QS2", 100000000, QSWAP_CONTRACT_INDEX, TOKEN_ISSUER, 0);
        const Asset qsw{ TOKEN_ISSUER, assetNameOf("QSW") };
        const Asset qs2{ TOKEN_ISSUER, assetNameOf("QS2") };
        // A deep pool, so price impact can't hide the fee: the old min-out (scaled on the whole amount) fails here.
        t.qswapPool(TOKEN_ISSUER, qsw, 1000000000LL, 1000000000LL);
        t.qswapPool(TOKEN_ISSUER, qs2, 10000000, 10000000);

        // P1 (Alice) wants 1,500,000 of QSW at the price quoted for its swapped part; P2 (Bob) 1,000,000 of QS2.
        const uint64 q1 = (round == 0) ? 1500000 : 1000000;
        const sint64 minOut1 = t.qswapQuoteQuIn(qsw, (sint64)q1 - QSWAP_ADDITIONAL_FEE);
        auto p1 = t.propose(ALICE, pid, QPOOL_KIND_BUY_QSWAP, qsw, q1, (uint64)minOut1, 0, 0);
        auto p2 = t.propose(BOB, pid, QPOOL_KIND_BUY_QSWAP, qs2, 1000000, 1, 0, 0);
        ASSERT_EQ(p1.returnCode, QPOOL_OK);
        ASSERT_EQ(p2.returnCode, QPOOL_OK);
        for (uint64 pr : { p1.proposalId, p2.proposalId })
        {
            ASSERT_EQ(t.vote(ALICE, pr, 1).returnCode, QPOOL_OK);
            ASSERT_EQ(t.vote(BOB, pr, 1).returnCode, QPOOL_OK);
        }
        t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
        ASSERT_EQ(t.tally(CREATOR, p1.proposalId).status, QPOOL_PROP_PASSED);
        ASSERT_EQ(t.tally(CREATOR, p2.proposalId).status, QPOOL_PROP_PASSED);
        ASSERT_EQ(t.execute(CREATOR, p2.proposalId).returnCode, QPOOL_OK);   // spends 1,000,000 of the YES side
        const uint64 left = 1000000 + extra - 1000000;
        ASSERT_EQ(t.getPool(pid).uncommittedTotal, left);

        sint64 bal0 = getBalance(QPOOL_ID);
        if (round == 0)
        {
            // Funded 1,000,000 of 1,500,000: QSWAP swaps 900,000 of the voted 1,400,000, so the min-out is
            // minOut1 x 900,000 / 1,400,000 (rounded up), and QSWAP's real output for 900,000 clears it.
            const sint64 expected = t.qswapQuoteQuIn(qsw, 900000);
            const uint64 scaledMin = (uint64)((minOut1 * 900000LL + 1400000LL - 1) / 1400000LL);
            ASSERT_GE((uint64)expected, scaledMin);
            // The pre-fix rule, minOut1 x 1,000,000 / 1,500,000, would have refused this buy.
            const uint64 oldMin = (uint64)((minOut1 * 1000000LL + 1500000LL - 1) / 1500000LL);
            ASSERT_LT((uint64)expected, oldMin);
            auto ex = t.execute(CREATOR, p1.proposalId);
            ASSERT_EQ(ex.returnCode, QPOOL_OK);
            EXPECT_EQ((sint64)ex.acquired, expected);
            EXPECT_EQ(t.getState()->holdings.get(ex.holdingId).costBasis, 1000000ULL);
            EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 1000000);
            EXPECT_EQ(t.getPool(pid).uncommittedTotal, 0ULL);
        }
        else
        {
            // Funded only 500,000: below the floor. Refused and FAILED (like an unfunded buy): no QU moves, and
            // the YES voters' locks are released.
            uint64 holdings = t.getState()->holdingCount;
            auto ex = t.execute(CREATOR, p1.proposalId);
            EXPECT_EQ(ex.returnCode, QPOOL_ERR_BUY_TOO_SMALL);
            EXPECT_EQ(getBalance(QPOOL_ID), bal0);
            EXPECT_EQ(t.getState()->holdingCount, holdings);
            EXPECT_EQ(t.getPool(pid).uncommittedTotal, left);
            EXPECT_EQ(t.getProposal(p1.proposalId).status, QPOOL_PROP_FAILED);
            EXPECT_EQ(t.withdraw(ALICE, pid, 1).returnCode, QPOOL_OK);
        }
    }
}

// ======================== R1: minimum IPO bid ========================

// Live IPO books: the only contract above QPOOL with an IPO book in this tree is TESTEXD (IPO epoch 154). The
// tests that need a live auction move system.epoch back to that epoch after setting the pool up. That works as
// long as no IPO refund reaches QPOOL, since core's test harness asserts (common_def.cpp) that an incoming
// transfer never reaches a contract before its construction epoch: so the books here never fill up and
// nothing is evicted. Not covered here: an outbid refund, the END_EPOCH snapshot and the IPO clearing.
TEST(TestQPool, IpoMinimumBidProposeBoundary)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = QPOOL_CONTRACT_INDEX + 1;
    Asset noAsset{ NULL_ID, 0 };

    // 2,000 x 499 = 998,000 is below the floor; 2,000 x 500 = 1,000,000 is exactly on it.
    EXPECT_EQ(t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset, 998000, 499, 2000, target).returnCode,
              QPOOL_ERR_IPO_BID_TOO_SMALL);
    EXPECT_EQ(t.getState()->proposalCount, 0ULL);
    auto pr = t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset, 1000000, 500, 2000, target);
    EXPECT_EQ(pr.returnCode, QPOOL_OK);
}

TEST(TestQPool, IpoMinimumBidExecuteRefusals)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    const uint64 target = TESTEXD_CONTRACT_INDEX;
    Asset noAsset{ NULL_ID, 0 };

    auto pr = t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset, 1000000, 500, 2000, target);
    ASSERT_EQ(pr.returnCode, QPOOL_OK);
    t.passProposal(pr.proposalId);

    // Execute needs a live auction: move to TESTEXD's IPO epoch with an empty book. No bid is placed in this
    // test, so no IPO refund reaches QPOOL before its construction epoch (which the core harness asserts on).
    t.initIpoTarget();
    system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1;

    // Another target's row is still open this epoch: refused as busy.
    uint64 busyRow = t.fabricateIpoTarget(target - 1, system.epoch, 0, 0, 0);
    ASSERT_LT(busyRow, (uint64)QPOOL_MAX_IPO_TARGETS);
    EXPECT_EQ(t.execute(CREATOR, pr.proposalId).returnCode, QPOOL_ERR_IPO_TARGET_BUSY);
    QPOOL::IpoTarget cleared = t.getState()->ipoTargets.get(busyRow);
    setMemory(cleared, 0);
    t.getState()->ipoTargets.set(busyRow, cleared);

    // Partial funding: Alice's uncommitted drops to 300,000 after her vote, so the YES side funds
    // 300,000 + 400,000 = 700,000 -> 350 seats at 2,000 = 700,000 < 1,000,000. Refused and FAILED; no QU moves.
    QPOOL::ContribKey ck{ ALICE, pid };
    QPOOL::Contribution c;
    ASSERT_TRUE(t.getState()->contributions.get(ck, c));
    c.uncommitted -= 300000;
    t.getState()->contributions.set(ck, c);
    auto pool = t.getState()->pools.get(pid);
    pool.uncommittedTotal -= 300000;
    t.getState()->pools.set(pid, pool);

    sint64 qpoolBefore = getBalance(QPOOL_ID);
    uint64 holdingsBefore = t.getState()->holdingCount;
    uint64 aliceBefore = t.getMember(pid, ALICE).uncommitted;
    uint64 bobBefore = t.getMember(pid, BOB).uncommitted;
    auto ex = t.execute(CREATOR, pr.proposalId);
    EXPECT_EQ(ex.returnCode, QPOOL_ERR_IPO_BID_TOO_SMALL);
    EXPECT_EQ(getBalance(QPOOL_ID), qpoolBefore);                 // net of the burned action fee: nothing moved
    EXPECT_EQ(t.getState()->holdingCount, holdingsBefore);
    // FAILED like an unfunded buy: the YES voters' locks go, and the proposer may propose again.
    EXPECT_EQ(t.getState()->poolProposals.get(pr.proposalId).status, QPOOL_PROP_FAILED);
    EXPECT_EQ(t.ipoTargetOf(target).ipoContractIndex, 0ULL);      // no row opened
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, aliceBefore);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, bobBefore);
    for (uint32 i = 0; i < NUMBER_OF_COMPUTORS; i++)
        EXPECT_EQ(t.ipoBook()->publicKeys[i], NULL_ID);           // the book is untouched
    EXPECT_EQ(t.withdraw(BOB, pid, 1).returnCode, QPOOL_OK);      // Bob's YES lock is released
}

// A real opening bid lands in TESTEXD's live book, then RebidIpo spends the leftover. The numbers keep the book
// below 676 slots, so nothing is evicted and no IPO refund reaches QPOOL before its construction epoch.
TEST(TestQPool, IpoRealBidLandsAndRebidFloor)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    EXPECT_EQ(t.contribute(ALICE, pid, 500000).returnCode, QPOOL_OK);   // pool: 1,100,000 + 400,000
    t.advanceTicks(1);
    const uint64 target = TESTEXD_CONTRACT_INDEX;
    Asset noAsset{ NULL_ID, 0 };

    // 214 seats x 7,000 = 1,498,000.
    auto pr = t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset, 1498000, 214, 7000, target);
    ASSERT_EQ(pr.returnCode, QPOOL_OK);
    // Partial funding for real: Bob votes NO, so only Alice's 1,100,000 funds the bid = 157 seats + 1,000 left.
    EXPECT_EQ(t.vote(ALICE, pr.proposalId, 1).returnCode, QPOOL_OK);
    EXPECT_EQ(t.vote(BOB, pr.proposalId, 0).returnCode, QPOOL_OK);
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, pr.proposalId).status, QPOOL_PROP_PASSED);

    t.initIpoTarget();
    system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1;

    sint64 balBefore = getBalance(QPOOL_ID);
    auto ex = t.execute(CREATOR, pr.proposalId);
    ASSERT_EQ(ex.returnCode, QPOOL_OK);
    const uint64 hid = ex.holdingId;
    EXPECT_EQ(getBalance(QPOOL_ID), balBefore - 1099000);
    QPOOL::Holding h = t.getState()->holdings.get(hid);
    EXPECT_EQ(h.ipoContractIndex, target);
    EXPECT_EQ(h.costBasis, 1100000ULL);
    EXPECT_EQ(h.ipoAtRisk, 1099000ULL);
    EXPECT_EQ(h.ipoAvailable, 1000ULL);
    EXPECT_EQ(h.pendingShares, 157ULL);
    QPOOL::IpoTarget row = t.ipoTargetOf(target);
    EXPECT_EQ(row.bidEpoch, (uint64)system.epoch);
    EXPECT_EQ(row.snapshotEpoch, 0ULL);
    EXPECT_EQ(row.reserved0, 0ULL);
    EXPECT_EQ(row.reserved1, 0ULL);
    uint32 inBook = 0;
    for (uint32 i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        if (t.ipoBook()->publicKeys[i] == QPOOL_ID)
        {
            ++inBook;
            EXPECT_EQ(t.ipoBook()->prices[i], 7000LL);
        }
    }
    EXPECT_EQ(inBook, 157U);
    EXPECT_EQ(t.getMember(pid, ALICE).uncommitted, 0ULL);
    EXPECT_EQ(t.getMember(pid, BOB).uncommitted, 400000ULL);       // NO voters are not charged

    // Rebid floor: 5 x 100 = 500 is below the floor while 6 seats still fit in 1,000: refused, nothing moves.
    EXPECT_EQ(t.rebidIpo(CREATOR, hid, 100, 5).returnCode, QPOOL_ERR_IPO_BID_TOO_SMALL);
    EXPECT_EQ(getBalance(QPOOL_ID), balBefore - 1099000);
    // Only the operator may rebid.
    EXPECT_EQ(t.rebidIpo(ALICE, hid, 100, 0).returnCode, QPOOL_ERR_NOT_AUTHORIZED);
    // A sweep of every whole seat the free funds buy is allowed below the floor: 10 x 100 = 1,000.
    auto rb = t.rebidIpo(CREATOR, hid, 100, 0);
    EXPECT_EQ(rb.returnCode, QPOOL_OK);
    EXPECT_EQ(rb.bidQuantity, 10ULL);
    EXPECT_EQ(rb.bidsRegistered, 10ULL);
    EXPECT_EQ(rb.available, 0ULL);
    EXPECT_EQ(rb.atRisk, 1100000ULL);
    EXPECT_EQ(rb.livePrices, 2ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), balBefore - 1100000);
}

// Audit F1: on a full book, an opening bid at or below the lowest seat would be refunded in full inside bidInIPO
// and still claim the epoch's one IPO target. Refused before the bid (FAILED: the lowest seat only rises), and a
// price that does win seats goes through. Outbid bidders here are plain identities, so no refund reaches QPOOL.
TEST(TestQPool, IpoOpeningBidMustWinASeat)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    EXPECT_EQ(t.contribute(ALICE, pid, 1000000).returnCode, QPOOL_OK);
    t.advanceTicks(1);
    const uint64 target = TESTEXD_CONTRACT_INDEX;
    Asset noAsset{ NULL_ID, 0 };
    auto low = t.propose(ALICE, pid, QPOOL_KIND_BUY_IPO, noAsset, 1480ULL * 676, 676, 1480, target);
    auto high = t.propose(BOB, pid, QPOOL_KIND_BUY_IPO, noAsset, 10001ULL * 100, 100, 10001, target);
    ASSERT_EQ(low.returnCode, QPOOL_OK);
    ASSERT_EQ(high.returnCode, QPOOL_OK);
    for (uint64 pr : { low.proposalId, high.proposalId })
    {
        ASSERT_EQ(t.vote(ALICE, pr, 1).returnCode, QPOOL_OK);
        ASSERT_EQ(t.vote(BOB, pr, 1).returnCode, QPOOL_OK);
    }
    t.advanceTicks(QPOOL_VOTE_WINDOW + 1);
    ASSERT_EQ(t.tally(CREATOR, low.proposalId).status, QPOOL_PROP_PASSED);
    ASSERT_EQ(t.tally(CREATOR, high.proposalId).status, QPOOL_PROP_PASSED);

    t.initIpoTarget();
    system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1;
    for (uint32 i = 0; i < NUMBER_OF_COMPUTORS; i++)
    {
        t.ipoBook()->publicKeys[i] = id(7000 + i, 5, 0, 0);
        t.ipoBook()->prices[i] = 10000;
    }

    sint64 bal0 = getBalance(QPOOL_ID);
    const uint64 voteRows0 = t.getState()->pools.get(pid).voteRows;
    auto ex = t.execute(CREATOR, low.proposalId);
    EXPECT_EQ(ex.returnCode, QPOOL_ERR_PRICE_TOO_LOW);
    EXPECT_EQ(t.getProposal(low.proposalId).status, QPOOL_PROP_FAILED);
    EXPECT_EQ(t.getState()->pools.get(pid).voteRows, voteRows0 - 2);  // Alice's and Bob's votes released
    EXPECT_EQ(t.ipoTargetOf(target).ipoContractIndex, 0ULL);      // the epoch's target is still free
    EXPECT_EQ(getBalance(QPOOL_ID), bal0);
    EXPECT_EQ(t.getState()->holdingCount, 0ULL);
    for (uint32 i = 0; i < NUMBER_OF_COMPUTORS; i++)
        EXPECT_NE(t.ipoBook()->publicKeys[i], QPOOL_ID);

    // 10,001 beats the lowest seats: 100 seats won, 100 of the 10,000 bids are pushed out.
    auto ok = t.execute(CREATOR, high.proposalId);
    ASSERT_EQ(ok.returnCode, QPOOL_OK);
    uint32 seats = 0;
    for (uint32 i = 0; i < NUMBER_OF_COMPUTORS; i++)
        if (t.ipoBook()->publicKeys[i] == QPOOL_ID) ++seats;
    EXPECT_EQ(seats, 100U);
    EXPECT_EQ(t.getState()->holdings.get(ok.holdingId).pendingShares, 100ULL);
    EXPECT_EQ(t.ipoTargetOf(target).ipoContractIndex, target);
}

// Audit F3: a sweep rebid capped at 676 seats is "every seat it can bid", so the floor's exception applies even
// though more free funds remain.
TEST(TestQPool, IpoSweepRebidCappedAt676IsNotRefusedByTheFloor)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    EXPECT_EQ(t.contribute(ALICE, pid, 3000000).returnCode, QPOOL_OK);
    EXPECT_EQ(t.contribute(BOB, pid, 2000000).returnCode, QPOOL_OK);
    const uint64 target = TESTEXD_CONTRACT_INDEX;
    t.initIpoTarget();
    system.epoch = contractDescriptions[TESTEXD_CONTRACT_INDEX].constructionEpoch - 1;
    // An IPO holding with 5,000,000 free (e.g. after being outbid) and an open row for this epoch.
    uint64 hid = t.fabricateIpoHolding(pid, target, { 5000 }, 0, 5000000);
    t.fabricateIpoTarget(target, system.epoch, 0, 0, 0);

    // 676 x 1,000 = 676,000 is below the floor, but no bigger bid exists at that price.
    sint64 bal0 = getBalance(QPOOL_ID);
    auto rb = t.rebidIpo(CREATOR, hid, 1000, 0);
    EXPECT_EQ(rb.returnCode, QPOOL_OK);
    EXPECT_EQ(rb.bidQuantity, 676ULL);
    EXPECT_EQ(rb.bidsRegistered, 676ULL);
    EXPECT_EQ(rb.available, 5000000ULL - 676000ULL);
    EXPECT_EQ(getBalance(QPOOL_ID), bal0 - 676000);
}

// ======================== R2: closing another member's worthless seat ========================

TEST(TestQPool, ClaimPayoutForFreesRetiredHoldingAndPaysTheOwner)
{
    ContractTestingQPool t;
    uint64 pid = t.poolWith6040();
    uint64 hid = t.fabricateHolding(pid, 1000000);
    // Seat rows: Alice 600,000 and Bob 400,000 (fabricateHolding), Carol below; counted as Execute would.
    auto h = t.getState()->holdings.get(hid);
    h.rows = 3;
    t.getState()->holdings.set(hid, h);
    auto pool = t.getState()->pools.get(pid);
    pool.ownershipRows = 3;
    t.getState()->pools.set(pid, pool);
    // Carol sold her whole seat earlier: cost 0, 5,000 still claimable.
    QPOOL::OwnKey ok{ CAROL, hid };
    QPOOL::Ownership own{ 0, uint128(0, 0), 0 };
    own.claimable = 5000;
    t.getState()->ownership.set(ok, own);
    increaseEnergy(QPOOL_ID, 5000);
    t.creditPayout(hid, 100000);                                  // 99,000 net: Alice 59,399, Bob 39,599

    // A live seat with cost can't be touched by anyone else: refused, nothing paid or written.
    sint64 aliceBefore = getBalance(ALICE);
    sint64 qpoolBefore = getBalance(QPOOL_ID);
    EXPECT_EQ(t.claimPayoutFor(OUTSIDER, ALICE, hid).returnCode, QPOOL_ERR_WRONG_STATUS);
    EXPECT_EQ(getBalance(ALICE), aliceBefore);
    EXPECT_EQ(getBalance(QPOOL_ID), qpoolBefore);
    EXPECT_EQ(t.getPosition(hid, ALICE).owed, 59399ULL);
    EXPECT_EQ(t.claimPayoutFor(OUTSIDER, NULL_ID, hid).returnCode, QPOOL_ERR_INVALID_INPUT);
    EXPECT_EQ(t.claimPayoutFor(OUTSIDER, DAVE, hid).returnCode, QPOOL_ERR_NOT_MEMBER);

    // Carol's cost-0 row can be closed for her: the 5,000 goes to Carol, the caller only pays the fee.
    sint64 carolBefore = getBalance(CAROL);
    sint64 outsiderBefore = getBalance(OUTSIDER);
    auto cf = t.claimPayoutFor(OUTSIDER, CAROL, hid);
    EXPECT_EQ(cf.returnCode, QPOOL_OK);
    EXPECT_EQ(cf.paid, 5000ULL);
    EXPECT_EQ(getBalance(CAROL) - carolBefore, 5000LL);
    EXPECT_EQ(getBalance(OUTSIDER), outsiderBefore);              // the helper funds exactly the burned fee
    EXPECT_EQ(getBalance(QPOOL_ID), qpoolBefore - 5000);
    EXPECT_FALSE(t.getState()->ownership.contains(ok));
    EXPECT_EQ(t.getState()->holdings.get(hid).rows, 2U);
    EXPECT_EQ(t.getState()->pools.get(pid).ownershipRows, 2ULL);
    EXPECT_EQ(t.getHolding(hid).active, 1ULL);

    // The holding sells out and retires.
    h = t.getState()->holdings.get(hid);
    h.shares = 0;
    h.active = 0;
    t.getState()->holdings.set(hid, h);

    // Alice claims her own; Bob never does, so the slot would stay taken.
    EXPECT_EQ(t.claimPayout(ALICE, hid).paid, 59399ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).rows, 1U);
    EXPECT_EQ(t.getPool(pid).holdingCount, 1ULL);

    // Anyone closes Bob's seat: Bob gets his 39,599, the slot and the committed cost are freed.
    sint64 bobBefore = getBalance(BOB);
    outsiderBefore = getBalance(OUTSIDER);
    qpoolBefore = getBalance(QPOOL_ID);
    cf = t.claimPayoutFor(OUTSIDER, BOB, hid);
    EXPECT_EQ(cf.returnCode, QPOOL_OK);
    EXPECT_EQ(cf.paid, 39599ULL);
    EXPECT_EQ(getBalance(BOB) - bobBefore, 39599LL);
    EXPECT_EQ(getBalance(OUTSIDER), outsiderBefore);
    EXPECT_EQ(getBalance(QPOOL_ID), qpoolBefore - 39599);
    EXPECT_EQ(t.getState()->holdings.get(hid).costBasis, 0ULL);
    EXPECT_EQ(t.getState()->holdings.get(hid).incarnation, 0U);
    EXPECT_EQ(t.getPool(pid).holdingCount, 0ULL);
    EXPECT_EQ(t.getState()->pools.get(pid).committedTotal, 0ULL);
    EXPECT_EQ(t.getState()->pools.get(pid).ownershipRows, 0ULL);
    EXPECT_EQ(t.getState()->holdingFreeHint, hid);

    // Nothing left to close.
    EXPECT_EQ(t.claimPayoutFor(OUTSIDER, BOB, hid).returnCode, QPOOL_ERR_NOT_FOUND);
}

// ======================== Shareholder votes on settings ========================

static void giveQpoolShares(const std::vector<std::pair<m256i, unsigned int>>& owners)
{
    std::vector<std::pair<m256i, unsigned int>> copy = owners;
    issueContractShares(QPOOL_CONTRACT_INDEX, copy);
}

TEST(TestQPool, VotableReserveTargetStartsAtTheAgreedValue)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.getStats().feeReserveTarget, 10000000LL);
}

// Only holders of QPOOL shares can propose, only the reserve target, only values in range. The fee is burned into the
// reserve; a refused proposal gets everything back.
TEST(TestQPool, SettingProposalsAreCheckedAndTheFeeGoesToTheReserve)
{
    ContractTestingQPool t;
    giveQpoolShares({ { ALICE, 451 }, { BOB, 225 } });
    increaseEnergy(ALICE, 10 * QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    increaseEnergy(OUTSIDER, 10 * QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    const sint64 reserve0 = getContractFeeReserve(QPOOL_CONTRACT_INDEX);

    const sint64 outsider0 = getBalance(OUTSIDER);
    EXPECT_EQ(t.proposeSetting(OUTSIDER, 0, 20000000), INVALID_PROPOSAL_INDEX);   // no shares
    EXPECT_EQ(getBalance(OUTSIDER), outsider0);

    const sint64 alice0 = getBalance(ALICE);
    EXPECT_EQ(t.proposeSetting(ALICE, 1, 20000000), INVALID_PROPOSAL_INDEX);      // not a votable setting
    EXPECT_EQ(t.proposeSetting(ALICE, 0, -1), INVALID_PROPOSAL_INDEX);            // negative
    EXPECT_EQ(t.proposeSetting(ALICE, 0, 20000000, QPOOL_SHAREHOLDER_PROPOSAL_FEE - 1), INVALID_PROPOSAL_INDEX); // fee short
    EXPECT_EQ(getBalance(ALICE), alice0);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), reserve0);

    // Overpaying: the fee is burned, the rest comes back.
    EXPECT_NE(t.proposeSetting(ALICE, 0, 20000000, QPOOL_SHAREHOLDER_PROPOSAL_FEE + 777), INVALID_PROPOSAL_INDEX);
    EXPECT_EQ(getBalance(ALICE), alice0 - QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), reserve0 + QPOOL_SHAREHOLDER_PROPOSAL_FEE);
}

// Without a quorum (451 of 676 votes) the target stays; with it, it changes at the END_EPOCH that closes
// the vote, and that END_EPOCH's refill already uses it.
TEST(TestQPool, ShareholdersVoteANewReserveTargetAndTheRefillUsesIt)
{
    ContractTestingQPool t;
    giveQpoolShares({ { ALICE, 451 }, { BOB, 225 } });
    increaseEnergy(BOB, QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    increaseEnergy(ALICE, QPOOL_SHAREHOLDER_PROPOSAL_FEE);

    // 225 yes votes: no quorum, nothing changes.
    uint16 p1 = t.proposeSetting(BOB, 0, 20000000);
    ASSERT_NE(p1, INVALID_PROPOSAL_INDEX);
    EXPECT_TRUE(t.voteSetting(BOB, p1, 1));
    t.endEpoch();
    EXPECT_EQ(t.getStats().feeReserveTarget, QPOOL_FEE_RESERVE_TARGET);

    // Next epoch: 451 yes votes. Not applied before the epoch ends.
    ++system.epoch;
    uint16 p2 = t.proposeSetting(ALICE, 0, 20000000);
    ASSERT_NE(p2, INVALID_PROPOSAL_INDEX);
    EXPECT_TRUE(t.voteSetting(ALICE, p2, 1));
    EXPECT_EQ(t.getStats().feeReserveTarget, QPOOL_FEE_RESERVE_TARGET);

    // 25,000,000 revenue: shareholders 7,500,000. Reserve 15,000,000 is fine for the old 10m target but misses
    // 5,000,000 below the new 20m one, so the shareholders get 2,500,000 -> 3,698 x 676 = 2,499,848.
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    setContractFeeReserve(QPOOL_CONTRACT_INDEX, 15000000);
    const uint64 paid0 = t.getStats().totalDistributedToShareholders;
    t.endEpoch();
    EXPECT_EQ(t.getStats().feeReserveTarget, 20000000LL);
    EXPECT_EQ(t.getStats().totalDistributedToShareholders - paid0, 2499848ULL);
}

// CastShareholderVotes' input (procedure 65535) is spelled out for contract-verify; it must stay byte for byte the ProposalMultiVoteDataV1
// that wallets and core send.
static_assert(sizeof(QPOOL::CastShareholderVotes_input) == sizeof(ProposalMultiVoteDataV1));
static_assert(offsetof(QPOOL::CastShareholderVotes_input, proposalIndex) == offsetof(ProposalMultiVoteDataV1, proposalIndex));
static_assert(offsetof(QPOOL::CastShareholderVotes_input, proposalType) == offsetof(ProposalMultiVoteDataV1, proposalType));
static_assert(offsetof(QPOOL::CastShareholderVotes_input, proposalTick) == offsetof(ProposalMultiVoteDataV1, proposalTick));
static_assert(offsetof(QPOOL::CastShareholderVotes_input, voteValues) == offsetof(ProposalMultiVoteDataV1, voteValues));
static_assert(offsetof(QPOOL::CastShareholderVotes_input, voteCounts) == offsetof(ProposalMultiVoteDataV1, voteCounts));

// A full multi-vote (the format wallets send) passes a target; a contract holding QPOOL shares votes through
// core's SET_SHAREHOLDER_VOTES path, here TESTEXA with 451 of the 676 shares.
TEST(TestQPool, MultiVoteAndContractShareholderVotesAreCounted)
{
    {
        ContractTestingQPool t;
        giveQpoolShares({ { ALICE, 451 }, { BOB, 225 } });
        increaseEnergy(ALICE, QPOOL_SHAREHOLDER_PROPOSAL_FEE);
        uint16 p = t.proposeSetting(ALICE, 0, 20000000);
        ASSERT_NE(p, INVALID_PROPOSAL_INDEX);
        EXPECT_TRUE(t.voteSettingMulti(ALICE, p, 1));
        EXPECT_FALSE(t.voteSettingMulti(OUTSIDER, p, 1));                 // no shares: refused
        t.endEpoch();
        EXPECT_EQ(t.getStats().feeReserveTarget, 20000000LL);
    }
    {
        ContractTestingQPool t;
        t.initTestExA();
        giveQpoolShares({ { id(TESTEXA_CONTRACT_INDEX, 0, 0, 0), 451 }, { BOB, 225 } });
        increaseEnergy(BOB, QPOOL_SHAREHOLDER_PROPOSAL_FEE);
        uint16 p = t.proposeSetting(BOB, 0, 30000000);
        ASSERT_NE(p, INVALID_PROPOSAL_INDEX);
        EXPECT_TRUE(t.contractVoteSetting(p, 1));
        t.endEpoch();
        EXPECT_EQ(t.getStats().feeReserveTarget, 30000000LL);
    }
}

// A "no" majority leaves the setting as it is.
TEST(TestQPool, ANoMajorityKeepsTheSetting)
{
    ContractTestingQPool t;
    giveQpoolShares({ { ALICE, 451 }, { BOB, 225 } });
    increaseEnergy(BOB, QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    uint16 p = t.proposeSetting(BOB, 0, QPOOL_VOTE_RESERVE_MIN);
    ASSERT_NE(p, INVALID_PROPOSAL_INDEX);
    EXPECT_TRUE(t.voteSetting(BOB, p, 1));
    EXPECT_TRUE(t.voteSetting(ALICE, p, 0));
    t.endEpoch();
    EXPECT_EQ(t.getStats().feeReserveTarget, QPOOL_FEE_RESERVE_TARGET);
}

// ======================== qpi.payDividend (#1111) ========================

// A contract's qpi.payDividend() names the token, so it reaches that token's holders even when the
// payer's plain transfers would be ambiguous (here: TOKEN_ISSUER's two tracked tokens). A label for a
// token QPOOL doesn't hold is revenue, like any other unmatched contract payment.
TEST(TestQPool, ContractPayDividendIsCreditedToTheTokenItNames)
{
    ContractTestingQPool t;
    t.initTestExC();
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    issueAndGive(TOKEN_ISSUER, "TOKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    issueAndGive(TOKEN_ISSUER, "TOKB", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    issueAndGive(TOKEN_ISSUER, "NOPE", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ TOKEN_ISSUER, assetNameOf("TOKA") };
    Asset tokB{ TOKEN_ISSUER, assetNameOf("TOKB") };
    auto dA = t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000);
    auto dB = t.depositAsset(CREATOR, c.poolId, tokB, 10, 10);
    ASSERT_EQ(dA.returnCode, QPOOL_OK);
    ASSERT_EQ(dB.returnCode, QPOOL_OK);

    // Paid by a contract that is neither issuer nor declared payer: the label alone picks the ledger.
    sint64 qpool0 = getBalance(QPOOL_ID);
    EXPECT_GE(t.contractPayDividend(tokB, 100000), 0);
    EXPECT_EQ(getBalance(QPOOL_ID) - qpool0, 100000);
    EXPECT_EQ(t.getHolding(dB.holdingId).totalPayouts, 99000ULL);    // less the 1% management fee
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 0ULL);

    EXPECT_GE(t.contractPayDividend(tokA, 50000), 0);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 49500ULL);
    EXPECT_EQ(t.getHolding(dB.holdingId).totalPayouts, 99000ULL);

    // Same name, another issuer: not TOKA's ledger.
    issueAndGive(OUTSIDER, "TOKA", 1000, QPOOL_CONTRACT_INDEX, OUTSIDER, 1000);
    uint64 revenue0 = t.getStats().pendingRevenue;
    EXPECT_GE(t.contractPayDividend(Asset{ OUTSIDER, assetNameOf("TOKA") }, 20000), 0);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 49500ULL);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue0 + 20000ULL);

    // An issued token QPOOL doesn't hold: revenue.
    EXPECT_GE(t.contractPayDividend(Asset{ TOKEN_ISSUER, assetNameOf("NOPE") }, 30000), 0);
    EXPECT_EQ(t.getStats().pendingRevenue, revenue0 + 50000ULL);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 49500ULL);
    EXPECT_EQ(t.getHolding(dB.holdingId).totalPayouts, 99000ULL);
}

// The label follows the token's accepted payer, as PayDividend does: the ledger lives under that payer.
TEST(TestQPool, ContractPayDividendFindsTheLedgerOfADeclaredPayer)
{
    ContractTestingQPool t;
    t.initTestExC();
    auto c = t.createPool(CREATOR, POOL_NAME, 0);
    issueAndGive(TOKEN_ISSUER, "TOKA", 1000000, QPOOL_CONTRACT_INDEX, CREATOR, 1000000);
    Asset tokA{ TOKEN_ISSUER, assetNameOf("TOKA") };
    ASSERT_EQ(t.registerDividendPayer(TOKEN_ISSUER, tokA, CAROL), QPOOL_OK);
    ASSERT_EQ(t.registerDividendPayer(CAROL, tokA, CAROL), QPOOL_OK);
    auto dA = t.depositAsset(CREATOR, c.poolId, tokA, 1000, 1000);
    ASSERT_EQ(dA.returnCode, QPOOL_OK);

    EXPECT_GE(t.contractPayDividend(tokA, 100000), 0);
    EXPECT_EQ(t.getHolding(dA.holdingId).totalPayouts, 99000ULL);
}

// Proposals outside the votable range are refused (and refunded): a majority can't vote the reserve
// target to nothing.
TEST(TestQPool, SettingProposalsOutsideTheRangesAreRefused)
{
    ContractTestingQPool t;
    giveQpoolShares({ { ALICE, 676 } });
    increaseEnergy(ALICE, 10 * QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    const sint64 alice0 = getBalance(ALICE);
    EXPECT_EQ(t.proposeSetting(ALICE, 0, QPOOL_VOTE_RESERVE_MIN - 1), INVALID_PROPOSAL_INDEX);
    EXPECT_EQ(t.proposeSetting(ALICE, 0, QPOOL_VOTE_RESERVE_MAX + 1), INVALID_PROPOSAL_INDEX);
    EXPECT_EQ(getBalance(ALICE), alice0);
    // The edges are allowed.
    EXPECT_NE(t.proposeSetting(ALICE, 0, QPOOL_VOTE_RESERVE_MAX), INVALID_PROPOSAL_INDEX);
    EXPECT_NE(t.proposeSetting(ALICE, 0, QPOOL_VOTE_RESERVE_MIN), INVALID_PROPOSAL_INDEX);
}

// Voting is free, so a non-voter is refused before QPOOL's state is touched; QU sent along comes back.
TEST(TestQPool, NonShareholderVoteDoesNotTouchState)
{
    ContractTestingQPool t;
    giveQpoolShares({ { ALICE, 676 } });
    increaseEnergy(ALICE, QPOOL_SHAREHOLDER_PROPOSAL_FEE);
    uint16 p = t.proposeSetting(ALICE, 0, 20000000);
    ASSERT_NE(p, INVALID_PROPOSAL_INDEX);

    contractStateChangeFlags[QPOOL_CONTRACT_INDEX >> 6] &= ~(1ULL << (QPOOL_CONTRACT_INDEX & 63));
    EXPECT_FALSE(t.voteSetting(OUTSIDER, p, 1));
    EXPECT_EQ(contractStateChangeFlags[QPOOL_CONTRACT_INDEX >> 6] & (1ULL << (QPOOL_CONTRACT_INDEX & 63)), 0ULL);
    EXPECT_TRUE(t.voteSetting(ALICE, p, 1));
}

// A negative reserve is refilled by its full gap to the target, not just by the target.
TEST(TestQPool, NegativeReserveIsRefilledByTheWholeGap)
{
    ContractTestingQPool t;
    EXPECT_EQ(t.createPool(CREATOR, POOL_NAME, 0).returnCode, QPOOL_OK);
    EXPECT_EQ(t.createPool(ALICE, POOL_NAME + 1, 0).returnCode, QPOOL_OK);
    // 50,000,000 revenue: shareholders' 15,000,000 is below the 30,000,000 gap, so none of it is paid.
    setContractFeeReserve(QPOOL_CONTRACT_INDEX, -20000000);
    t.endEpoch();
    EXPECT_EQ(t.getStats().totalDistributedToShareholders, 0ULL);
    EXPECT_EQ(getContractFeeReserve(QPOOL_CONTRACT_INDEX), -20000000 + (sint64)t.getStats().totalBurned);
}
