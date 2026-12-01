#define NO_UEFI

#include "contract_testing.h"

std::string assetNameFromInt64(uint64 assetName);
std::string getCurrentMbondIndex(uint16_t epoch)
{
    if (epoch < QBOND_CYCLIC_START_EPOCH)
    {
        return std::to_string(epoch);
    }
    else
    {
        uint16_t index = (epoch - QBOND_CYCLIC_START_EPOCH + 1) % 53 == 0 ? 53 : (epoch - QBOND_CYCLIC_START_EPOCH + 1) % 53;
        return index < 10 ? std::string("0").append(std::to_string(index)) : std::to_string(index);
    }
}
const id adminAddress = ID(_B, _O, _N, _D, _A, _A, _F, _B, _U, _G, _H, _E, _L, _A, _N, _X, _G, _H, _N, _L, _M, _S, _U, _I, _V, _B, _K, _B, _H, _A, _Y, _E, _Q, _S, _Q, _B, _V, _P, _V, _N, _B, _H, _L, _F, _J, _I, _A, _Z, _F, _Q, _C, _W, _W, _B, _V, _E);
const id testAddress1 = ID(_H, _O, _G, _T, _K, _D, _N, _D, _V, _U, _U, _Z, _U, _F, _L, _A, _M, _L, _V, _B, _L, _Z, _D, _S, _G, _D, _D, _A, _E, _B, _E, _K, _K, _L, _N, _Z, _J, _B, _W, _S, _C, _A, _M, _D, _S, _X, _T, _C, _X, _A, _M, _A, _X, _U, _D, _F);
const id testAddress2 = ID(_E, _Q, _M, _B, _B, _V, _Y, _G, _Z, _O, _F, _U, _I, _H, _E, _X, _F, _O, _X, _K, _T, _F, _T, _A, _N, _E, _K, _B, _X, _L, _B, _X, _H, _A, _Y, _D, _F, _F, _M, _R, _E, _E, _M, _R, _Q, _E, _V, _A, _D, _Y, _M, _M, _E, _W, _A, _C);

class QBondChecker : public QBOND, public QBOND::StateData
{
public:
    int64_t getCFAPopulation()
    {
        return _commissionFreeAddresses.population();
    }
};

class ContractTestingQBond : protected ContractTesting
{
public:
    ContractTestingQBond()
    {
        initEmptySpectrum();
        initEmptyUniverse();
        INIT_CONTRACT(QBOND);
        callSystemProcedure(QBOND_CONTRACT_INDEX, INITIALIZE);
        INIT_CONTRACT(QEARN);
        callSystemProcedure(QEARN_CONTRACT_INDEX, INITIALIZE);
    }

    QBondChecker* getState()
    {
        return (QBondChecker*)contractStates[QBOND_CONTRACT_INDEX];
    }

    void beginEpoch(bool expectSuccess = true)
    {
        callSystemProcedure(QBOND_CONTRACT_INDEX, BEGIN_EPOCH, expectSuccess);
    }

    void endEpoch(bool expectSuccess = true)
    {
        callSystemProcedure(QBOND_CONTRACT_INDEX, END_EPOCH, expectSuccess);
    }

    void stake(const id& staker, const int64_t& quMillions, const int64_t& quAmount)
    {
        QBOND::Stake_input input{ quMillions };
        QBOND::Stake_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 1, input, output, staker, quAmount);
    }

    QBOND::TransferMBondOwnershipAndPossession_output transfer(const id& from, const id& to, const int64_t& epoch, const int64_t& mbondsAmount, const int64_t& quAmount)
    {
        QBOND::TransferMBondOwnershipAndPossession_input input{ to, epoch, mbondsAmount };
        QBOND::TransferMBondOwnershipAndPossession_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 2, input, output, from, quAmount);
        return output;
    }

    QBOND::AddAskOrder_output addAskOrder(const id& asker, const int64_t& epoch, const int64_t& price, const int64_t& mbondsAmount, const int64_t& quAmount)
    {
        QBOND::AddAskOrder_input input{ epoch, price, mbondsAmount };
        QBOND::AddAskOrder_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 3, input, output, asker, quAmount);
        return output;
    }

    QBOND::RemoveAskOrder_output removeAskOrder(const id& asker, const uint16_t& epoch, const int64_t& price, const int64_t& mbondsAmount, const int64_t& quAmount)
    {
        QBOND::RemoveAskOrder_input input{ epoch, price, mbondsAmount };
        QBOND::RemoveAskOrder_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 4, input, output, asker, quAmount);
        return output;
    }

    QBOND::AddBidOrder_output addBidOrder(const id& bider, const uint16_t& epoch, const int64_t& price, const int64_t& mbondsAmount, const int64_t& quAmount)
    {
        QBOND::AddBidOrder_input input{ epoch, price, mbondsAmount };
        QBOND::AddBidOrder_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 5, input, output, bider, quAmount);
        return output;
    }

    QBOND::RemoveBidOrder_output removeBidOrder(const id& bider, const uint16_t& epoch, const int64_t& price, const int64_t& mbondsAmount, const int64_t& quAmount)
    {
        QBOND::RemoveBidOrder_input input{ epoch, price, mbondsAmount };
        QBOND::RemoveBidOrder_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 6, input, output, bider, quAmount);
        return output;
    }

    QBOND::BurnQU_output burnQU(const id& invocator, const int64_t& quToBurn, const int64_t& quAmount)
    {
        QBOND::BurnQU_input input{ quToBurn };
        QBOND::BurnQU_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 7, input, output, invocator, quAmount);
        return output;
    }

    bool updateCFA(const id& invocator, const id& address, const bool operation)
    {
        QBOND::UpdateCFA_input input{ address, operation };
        QBOND::UpdateCFA_output output;
        invokeUserProcedure(QBOND_CONTRACT_INDEX, 8, input, output, invocator, 0);
        return output.result;
    }

    QBOND::GetEarnedFees_output getEarnedFees()
    {
        QBOND::GetEarnedFees_input input;
        QBOND::GetEarnedFees_output output;
        callFunction(QBOND_CONTRACT_INDEX, 2, input, output);
        return output;
    }

    QBOND::GetInfoPerEpoch_output getInfoPerEpoch(const uint16_t& epoch)
    {
        QBOND::GetInfoPerEpoch_input input{ epoch };
        QBOND::GetInfoPerEpoch_output output;
        callFunction(QBOND_CONTRACT_INDEX, 3, input, output);
        return output;
    }

    QBOND::GetOrders_output getOrders(const uint16_t& epoch, const int64_t& asksOffset, const int64_t& bidsOffset)
    {
        QBOND::GetOrders_input input{ epoch, asksOffset, bidsOffset };
        QBOND::GetOrders_output output;
        callFunction(QBOND_CONTRACT_INDEX, 4, input, output);
        return output;
    }

    QBOND::GetUserOrders_output getUserOrders(const id& user, const int64_t& asksOffset, const int64_t& bidsOffset)
    {
        QBOND::GetUserOrders_input input{ user, asksOffset, bidsOffset };
        QBOND::GetUserOrders_output output;
        callFunction(QBOND_CONTRACT_INDEX, 5, input, output);
        return output;
    }

    QBOND::GetMBondsTable_output getMBondsTable()
    {
        QBOND::GetMBondsTable_input input;
        QBOND::GetMBondsTable_output output;
        callFunction(QBOND_CONTRACT_INDEX, 6, input, output);
        return output;
    }

    QBOND::GetUserMBonds_output getUserMBonds(const id& user)
    {
        QBOND::GetUserMBonds_input input{ user };
        QBOND::GetUserMBonds_output output;
        callFunction(QBOND_CONTRACT_INDEX, 7, input, output);
        return output;
    }

    QBOND::GetCFA_output getCFA()
    {
        QBOND::GetCFA_input input;
        QBOND::GetCFA_output output;
        callFunction(QBOND_CONTRACT_INDEX, 8, input, output);
        return output;
    }
};

static id qbondOrderIdentity(ContractTestingQBond& qbond, uint16_t epoch)
{
    QBOND::MBondInfo info;
    qbond.getState()->_epochMbondInfoMap.get(epoch, info);
    id mbondId = id(QBOND_CONTRACT_INDEX, 0, 0, 0);
    mbondId.u64._3 = info.name;
    if (epoch >= QBOND_CYCLIC_START_EPOCH)
    {
        mbondId.u16._3 = epoch;
    }
    return mbondId;
}

static sint64 qbondMBonds(uint16_t epoch, const id& owner)
{
    return numberOfPossessedShares(assetNameFromString(std::string("MBND").append(getCurrentMbondIndex(epoch)).c_str()), id(QBOND_CONTRACT_INDEX, 0, 0, 0), owner, owner, QBOND_CONTRACT_INDEX, QBOND_CONTRACT_INDEX);
}

TEST(ContractQBond, Stake)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();

    increaseEnergy(testAddress1, 100000000LL);
    increaseEnergy(testAddress2, 100000000LL);

    // scenario 1: testAddress1 want to stake 50 millions, but send to sc 30 millions
    qbond.stake(testAddress1, 50, 30000000LL);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 0);

    // scenario 2: testAddress1 want to stake 50 millions, but send to sc 50 millions (without commission)
    qbond.stake(testAddress1, 50, 50000000LL);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 0);

    // scenario 3: testAddress1 want to stake 50 millions and send full amount with commission
    qbond.stake(testAddress1, 50, 50250000LL);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 50LL);

    // scenario 4.1: testAddress2 want to stake 5 millions, recieve 0 MBonds, because minimum is 10 and 5 were put in queue
    qbond.stake(testAddress2, 5, 5025000);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 0);

    // scenario 4.2: testAddress1 want to stake 7 millions, testAddress1 recieve 0 MBonds and testAddress2 recieve 0 MBonds, because the stake queue is no longer supported
    qbond.stake(testAddress1, 7, 7035000);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 50);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 0);
}

TEST(ContractQBond, TransferMBondOwnershipAndPossession)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    qbond.stake(testAddress1, 50, 50250000);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 50);

    // scenario 1: not enough gas, 100 needed
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 10, 50).transferredMBonds, 0);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 0);

    // scenario 2: enough gas, not enough mbonds
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 70, 100).transferredMBonds, 0);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 0);

    // scenario 3: success
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 40, 100).transferredMBonds, 40);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 40);
}

TEST(ContractQBond, AddRemoveAskOrder)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    qbond.stake(testAddress1, 50, 50200000);

    // scenario 1: not enough mbonds
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1500000, 100, 0).addedMBondsAmount, 0);

    // scenario 2: success to add ask, asked mbonds are blocked and cannot be transferred to another address
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1500000, 30, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 30);
    // not enough free mbonds
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 21, 100).transferredMBonds, 0);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 0);
    // successful transfer
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 20, 100).transferredMBonds, 20);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 20);

    // scenario 3: no orders to remove at this price
    EXPECT_EQ(qbond.removeAskOrder(testAddress1, system.epoch, 1400000, 30, 0).removedMBondsAmount, 0);
    EXPECT_EQ(qbond.removeAskOrder(testAddress1, system.epoch, 1600000, 30, 0).removedMBondsAmount, 0);

    // scenario 4: no free mbonds, then successful removal ask order and transfer to another address
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 1, 100).transferredMBonds, 0);
    EXPECT_EQ(qbond.removeAskOrder(testAddress1, system.epoch, 1500000, 5, 0).removedMBondsAmount, 5);
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 5, 100).transferredMBonds, 5);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 25);

    EXPECT_EQ(qbond.removeAskOrder(testAddress1, system.epoch, 1500000, 500, 0).removedMBondsAmount, 25);
}

TEST(ContractQBond, AddRemoveBidOrder)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    increaseEnergy(testAddress2, 1000000000);
    qbond.stake(testAddress1, 50, 50250000);

    // scenario 1: not enough qu
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1500000, 10, 100).addedMBondsAmount, 0);

    // scenario 2: success to add bid
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1500000, 10, 15000000).addedMBondsAmount, 10);

    // scenario 3: testAddress1 add ask order which matches the bid order
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1500000, 3, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 3);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 47);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 3);

    // scenario 3: no orders to remove at this price
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 1400000, 30, QBOND_PROCEDURE_FEE).removedMBondsAmount, 0);
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 1600000, 30, QBOND_PROCEDURE_FEE).removedMBondsAmount, 0);

    // scenario 4: successful removal bid order, qu are returned (7 mbonds per 1500000 each)
    int64_t prevBalance = getBalance(testAddress2);
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 1500000, 100, QBOND_PROCEDURE_FEE).removedMBondsAmount, 7);
    EXPECT_EQ(getBalance(testAddress2) - prevBalance, 10400000);

    // check earned fees
    auto fees = qbond.getEarnedFees();
    EXPECT_EQ(fees.stakeFees, 200000);
    EXPECT_EQ(fees.tradeFees, 100000); // minimum commission for one ask order

    // getOrders checks
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1600000, 5, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 5);
    EXPECT_EQ(qbond.addAskOrder(testAddress2, system.epoch, 1500000, 3, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 3);
    EXPECT_EQ(qbond.addBidOrder(testAddress1, system.epoch, 1400000, 10, 14000000).addedMBondsAmount, 10);
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1300000, 5, 6500000).addedMBondsAmount, 5);

    // all orders sorted by price, therefore the element with index 0 contains an order with a price of 1500000
    auto orders = qbond.getOrders(system.epoch, 0, 0);
    EXPECT_EQ(orders.askOrders.get(0).epoch, (sint64) QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(orders.askOrders.get(0).numberOfMBonds, 3);
    EXPECT_EQ(orders.askOrders.get(0).owner, testAddress2);
    EXPECT_EQ(orders.askOrders.get(0).price, 1500000);

    EXPECT_EQ(orders.bidOrders.get(0).epoch, (sint64) QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(orders.bidOrders.get(0).numberOfMBonds, 10);
    EXPECT_EQ(orders.bidOrders.get(0).owner, testAddress1);
    EXPECT_EQ(orders.bidOrders.get(0).price, 1400000);

    // with offset
    orders = qbond.getOrders(system.epoch, 1, 1);
    EXPECT_EQ(orders.askOrders.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(orders.askOrders.get(0).numberOfMBonds, 5);
    EXPECT_EQ(orders.askOrders.get(0).owner, testAddress1);
    EXPECT_EQ(orders.askOrders.get(0).price, 1600000);

    EXPECT_EQ(orders.bidOrders.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(orders.bidOrders.get(0).numberOfMBonds, 5);
    EXPECT_EQ(orders.bidOrders.get(0).owner, testAddress2);
    EXPECT_EQ(orders.bidOrders.get(0).price, 1300000);

    // user orders
    auto userOrders = qbond.getUserOrders(testAddress1, 0, 0);
    EXPECT_EQ(userOrders.askOrders.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(userOrders.askOrders.get(0).numberOfMBonds, 5);
    EXPECT_EQ(userOrders.askOrders.get(0).owner, testAddress1);
    EXPECT_EQ(userOrders.askOrders.get(0).price, 1600000);

    EXPECT_EQ(userOrders.bidOrders.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(userOrders.bidOrders.get(0).numberOfMBonds, 10);
    EXPECT_EQ(userOrders.bidOrders.get(0).owner, testAddress1);
    EXPECT_EQ(userOrders.bidOrders.get(0).price, 1400000);

    // with offset
    userOrders = qbond.getUserOrders(testAddress1, 1, 1);
    EXPECT_EQ(userOrders.askOrders.get(0).epoch, 0);
    EXPECT_EQ(userOrders.askOrders.get(0).numberOfMBonds, 0);
    EXPECT_EQ(userOrders.askOrders.get(0).owner, NULL_ID);
    EXPECT_EQ(userOrders.askOrders.get(0).price, 0);

    EXPECT_EQ(userOrders.bidOrders.get(0).epoch, 0);
    EXPECT_EQ(userOrders.bidOrders.get(0).numberOfMBonds, 0);
    EXPECT_EQ(userOrders.bidOrders.get(0).owner, NULL_ID);
    EXPECT_EQ(userOrders.bidOrders.get(0).price, 0);
}

TEST(ContractQBond, TestFees)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 6000000000);
    increaseEnergy(testAddress2, 6000000000);
    qbond.stake(testAddress1, 5000, 5025000000);

    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1000000, 1399, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 1399);
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1000000, 1400, 1400674800).addedMBondsAmount, 1400);

    EXPECT_EQ(qbondMBonds(system.epoch, testAddress1), 3601);
    EXPECT_EQ(qbondMBonds(system.epoch, testAddress2), 1399);

    auto fees = qbond.getEarnedFees();
    EXPECT_EQ(fees.stakeFees, 20000000);
    EXPECT_EQ(fees.tradeFees, 419700);

    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 900000, 1401, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 1401);

    fees = qbond.getEarnedFees();
    EXPECT_EQ(fees.stakeFees, 20000000);
    EXPECT_EQ(fees.tradeFees, 519700);

    const id mbondId = qbondOrderIdentity(qbond, system.epoch);
    auto index = qbond.getState()->_askOrders.headIndex(mbondId, 0);
    auto order = qbond.getState()->_askOrders.element(index);
    EXPECT_EQ(order.feeDebt, 278300);   // (1400 * 900000 * 0.03% + 1 * 1000000 * 0.03%) - QBOND_ASK_ORDER_FEE
}

TEST(ContractQBond, BurnQu)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);

    // scenario 1: not enough qu
    EXPECT_EQ(qbond.burnQU(testAddress1, 5000000, 1000).amount, 0);

    // scenario 2: successful burning
    EXPECT_EQ(qbond.burnQU(testAddress1, 5000000, 5000000).amount, 5000000);

    // scenario 3: successful burning, the surplus is returned
    int64_t prevBalance = getBalance(testAddress1);
    EXPECT_EQ(qbond.burnQU(testAddress1, 5000000, 10000000).amount, 5000000);
    EXPECT_EQ(prevBalance - getBalance(testAddress1), 5000000);

    // scenario 4: negative amount must not pay out the contract's balance (escrow, stakes, fees)
    increaseEnergy(testAddress2, 1000000000);
    qbond.stake(testAddress1, 50, 50250000);
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1500000, 10, 15000000).addedMBondsAmount, 10);
    const id contract(QBOND_CONTRACT_INDEX, 0, 0, 0);
    const int64_t contractBalance = getBalance(contract);
    EXPECT_GT(contractBalance, 0);
    prevBalance = getBalance(testAddress2);
    EXPECT_EQ(qbond.burnQU(testAddress2, -contractBalance, 0).amount, 0);
    EXPECT_EQ(getBalance(contract), contractBalance);
    EXPECT_EQ(getBalance(testAddress2), prevBalance);
}

TEST(ContractQBond, EpochAliasPhantomAsk)
{
    // MBond lookups use (uint16)epoch, but _NumberOfReservedMBonds compares the full sint64 epoch,
    // so epoch + 65536 sees MBonds locked in an ask order as unreserved.
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    const id seller = testAddress1;
    const id buyer = testAddress2;
    const id accomplice = ID(_A, _C, _C, _O, _M, _P, _L, _I, _C, _E, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A, _A);
    increaseEnergy(seller, 1000000000);
    increaseEnergy(buyer, 1000000000);

    qbond.stake(seller, 50, 50250000);
    EXPECT_EQ(qbondMBonds(system.epoch, seller), 50);

    // seller lists all 50 MBonds, which reserves them: a normal transfer is rejected
    EXPECT_EQ(qbond.addAskOrder(seller, system.epoch, 1500000, 50, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 50);
    EXPECT_EQ(qbond.transfer(seller, accomplice, system.epoch, 50, QBOND_MBOND_TRANSFER_FEE).transferredMBonds, 0);

    // same MBond epoch aliased by +-65536 must be rejected as well
    EXPECT_EQ(qbond.transfer(seller, accomplice, system.epoch + 65536, 50, QBOND_MBOND_TRANSFER_FEE).transferredMBonds, 0);
    EXPECT_EQ(qbond.transfer(seller, accomplice, (int64_t)system.epoch - 65536, 50, QBOND_MBOND_TRANSFER_FEE).transferredMBonds, 0);
    EXPECT_EQ(qbond.addAskOrder(seller, system.epoch + 65536, 1500000, 50, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 0);
    EXPECT_EQ(qbondMBonds(system.epoch, seller), 50);
    EXPECT_EQ(qbondMBonds(system.epoch, accomplice), 0);

    // buyer fills the ask: must receive the MBonds it pays for
    const int64_t buyerBalance = getBalance(buyer);
    qbond.addBidOrder(buyer, system.epoch, 1500000, 50, 75000000);
    EXPECT_EQ(qbondMBonds(system.epoch, buyer), 50);
    EXPECT_EQ(buyerBalance - getBalance(buyer), qbondMBonds(system.epoch, buyer) * 1500000);
}

TEST(ContractQBond, UpdateCFA)
{
    ContractTestingQBond qbond;
    increaseEnergy(testAddress1, 1000);
    increaseEnergy(adminAddress, 1000);

    // only adminAddress can update CFA
    EXPECT_EQ(qbond.getState()->getCFAPopulation(), 1);
    EXPECT_FALSE(qbond.updateCFA(testAddress1, testAddress2, 1));
    EXPECT_EQ(qbond.getState()->getCFAPopulation(), 1);
    EXPECT_TRUE(qbond.updateCFA(adminAddress, testAddress2, 1));
    EXPECT_EQ(qbond.getState()->getCFAPopulation(), 2);

    auto cfa = qbond.getCFA();
    EXPECT_EQ(cfa.commissionFreeAddresses.get(0), testAddress2);
    EXPECT_EQ(cfa.commissionFreeAddresses.get(1), adminAddress);
    EXPECT_EQ(cfa.commissionFreeAddresses.get(2), NULL_ID);

    EXPECT_FALSE(qbond.updateCFA(testAddress1, testAddress2, 0));
    EXPECT_EQ(qbond.getState()->getCFAPopulation(), 2);
    EXPECT_TRUE(qbond.updateCFA(adminAddress, testAddress2, 0));
    EXPECT_EQ(qbond.getState()->getCFAPopulation(), 1);
}

TEST(ContractQBond, GetInfoPerEpoch)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    increaseEnergy(testAddress2, 1000000000);

    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).stakersAmount, 0);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).totalStaked, 0);

    qbond.stake(testAddress1, 50, 50250000);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).stakersAmount, 1);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).totalStaked, 50);

    qbond.stake(testAddress2, 100, 100500000);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).stakersAmount, 2);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).totalStaked, 150);

    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 50, 100).transferredMBonds, 50);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).stakersAmount, 1);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).totalStaked, 150);
}

TEST(ContractQBond, GetMBondsTable)
{
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    increaseEnergy(testAddress2, 1000000000);

    qbond.stake(testAddress1, 50, 50250000);
    qbond.stake(testAddress2, 100, 100500000);
    qbond.endEpoch();

    system.epoch++;
    qbond.beginEpoch();
    qbond.stake(testAddress1, 10, 10050000);
    qbond.stake(testAddress2, 20, 20100000);

    auto table = qbond.getMBondsTable();
    EXPECT_EQ(table.info.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(table.info.get(1).epoch, (sint64)QBOND_CYCLIC_START_EPOCH + 1);
    EXPECT_EQ(table.info.get(2).epoch, 0);

    auto userMBonds = qbond.getUserMBonds(testAddress1);
    EXPECT_EQ(userMBonds.totalMBondsAmount, 60);
    EXPECT_EQ(userMBonds.mbonds.get(0).epoch, (sint64)QBOND_CYCLIC_START_EPOCH);
    EXPECT_EQ(userMBonds.mbonds.get(0).amount, 50);
    EXPECT_EQ(userMBonds.mbonds.get(1).epoch, (sint64)QBOND_CYCLIC_START_EPOCH + 1);
    EXPECT_EQ(userMBonds.mbonds.get(1).amount, 10);
}

TEST(ContractQBond, MaturedEpochIdIsNotTradable)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    for (system.epoch = QBOND_CYCLIC_START_EPOCH + 1; system.epoch <= QBOND_CYCLIC_START_EPOCH + QBOND_FULL_CYCLE_EPOCHS_AMOUNT; system.epoch++)
    {
        qbond.beginEpoch();
    }
    system.epoch = QBOND_CYCLIC_START_EPOCH + QBOND_FULL_CYCLE_EPOCHS_AMOUNT;
    const uint16_t oldEpoch = QBOND_CYCLIC_START_EPOCH;
    const uint16_t newEpoch = system.epoch;
    ASSERT_EQ(getCurrentMbondIndex(oldEpoch), getCurrentMbondIndex(newEpoch)); // same MBond name

    const id seller = testAddress1;
    const id buyer = testAddress2;
    const id accomplice = id(5, 6, 7, 8);
    increaseEnergy(seller, 1000000000);
    increaseEnergy(buyer, 1000000000);

    qbond.stake(seller, 10, 10040000);
    EXPECT_EQ(qbondMBonds(newEpoch, seller), 10);
    EXPECT_EQ(qbond.addAskOrder(seller, newEpoch, 1500000, 10, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 10);

    // the same (reserved) MBonds must not be offered / transferred under the old epoch id
    EXPECT_EQ(qbond.addAskOrder(seller, oldEpoch, 1500000, 10, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 0);
    EXPECT_EQ(qbond.transfer(seller, accomplice, oldEpoch, 10, QBOND_MBOND_TRANSFER_FEE).transferredMBonds, 0);
    EXPECT_EQ(qbondMBonds(newEpoch, accomplice), 0);

    // bids on the old epoch id are rejected and fully refunded
    int64_t buyerBalance = getBalance(buyer);
    EXPECT_EQ(qbond.addBidOrder(buyer, oldEpoch, 1500000, 10, 15000000).addedMBondsAmount, 0);
    EXPECT_EQ(getBalance(buyer), buyerBalance);

    // the live epoch still trades normally
    EXPECT_EQ(qbond.addBidOrder(buyer, newEpoch, 1500000, 10, 15000000).addedMBondsAmount, 10);
    EXPECT_EQ(qbondMBonds(newEpoch, buyer), 10);
    EXPECT_EQ(buyerBalance - getBalance(buyer), 15000000);

    // the oldest still tradable epoch (newEpoch - 52) is accepted
    buyerBalance = getBalance(buyer);
    EXPECT_EQ(qbond.addBidOrder(buyer, oldEpoch + 1, 1000000, 1, 1000000).addedMBondsAmount, 1);
    EXPECT_EQ(buyerBalance - getBalance(buyer), 1000000);
}

TEST(ContractQBond, BidDoesNotPayForUndeliverableAsk)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    const id phantomSeller = id(9, 9, 9, 9);
    const id seller = testAddress1;
    const id buyer = testAddress2;
    increaseEnergy(seller, 1000000000);
    increaseEnergy(buyer, 1000000000);

    qbond.stake(seller, 10, 10040000);
    EXPECT_EQ(qbond.addAskOrder(seller, system.epoch, 1600000, 10, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 10);

    QBOND::Order phantomAsk{ phantomSeller, (sint64)system.epoch, 10, 0 };
    const id mbondId = qbondOrderIdentity(qbond, system.epoch);
    ASSERT_NE(qbond.getState()->_askOrders.add(mbondId, phantomAsk, -1500000), NULL_INDEX);

    const int64_t buyerBalance = getBalance(buyer);
    EXPECT_EQ(qbond.addBidOrder(buyer, system.epoch, 1600000, 10, 16000000).addedMBondsAmount, 10);

    EXPECT_EQ(getBalance(phantomSeller), 0);                         // phantom seller is not paid
    EXPECT_EQ(qbondMBonds(system.epoch, buyer), 10);                 // buyer got real MBonds from the next ask
    EXPECT_EQ(buyerBalance - getBalance(buyer), 16000000);           // and paid exactly for them
    EXPECT_EQ(qbond.getState()->_askOrders.population(mbondId), 0);  // phantom ask removed, real ask filled
}

TEST(ContractQBond, TailAskOrderIsChargedTradeFee)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    const id buyer = id(3, 3, 3, 3);
    increaseEnergy(testAddress1, 100000000LL);
    increaseEnergy(testAddress2, 2000000000LL);
    increaseEnergy(buyer, 3000000000LL);

    qbond.stake(testAddress1, 10, 10040000LL);
    qbond.stake(testAddress2, 1000, 1004000000LL);
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1000000, 10, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 10);
    EXPECT_EQ(qbond.addAskOrder(testAddress2, system.epoch, 2000000, 1000, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 1000); // appended at the tail

    const int64_t sellerBalance = getBalance(testAddress2);
    EXPECT_EQ(qbond.addBidOrder(buyer, system.epoch, 2000000, 1010, 2020000000LL).addedMBondsAmount, 1010);

    // 100000 (min fee of 1st ask) + 100000 (min fee of 2nd ask) + 500000 (fee debt of 2nd ask: 1000 * 2000000 * 0.03% - 100000)
    EXPECT_EQ(qbond.getEarnedFees().tradeFees, 700000);
    EXPECT_EQ(getBalance(testAddress2) - sellerBalance, 2000000000LL - 500000LL);
}

TEST(ContractQBond, FullOrderBookRefunds)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    increaseEnergy(testAddress2, 1000000000);
    qbond.stake(testAddress1, 10, 10040000);

    auto* state = qbond.getState();
    const uint64 capacity = state->_bidOrders.capacity();
    for (uint64 i = 0; i < capacity; i++)
    {
        QBOND::Order order{ id(i, 1, 1, 1), (sint64)system.epoch, 1, 0 };
        ASSERT_NE(state->_bidOrders.add(id(i, 1, 1, 1), order, 1), NULL_INDEX);
        ASSERT_NE(state->_askOrders.add(id(i, 1, 1, 1), order, -1000000000), NULL_INDEX);
    }
    ASSERT_EQ(state->_bidOrders.population(), capacity);
    ASSERT_EQ(state->_askOrders.population(), capacity);

    int64_t balance = getBalance(testAddress2);
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1000000, 10, 10000000).addedMBondsAmount, 0);
    EXPECT_EQ(getBalance(testAddress2), balance);

    balance = getBalance(testAddress1);
    EXPECT_EQ(qbond.addAskOrder(testAddress1, system.epoch, 1500000, 10, QBOND_ASK_ORDER_FEE).addedMBondsAmount, 0);
    EXPECT_EQ(getBalance(testAddress1), balance);
    // MBonds are not reserved by a phantom order
    EXPECT_EQ(qbond.transfer(testAddress1, testAddress2, system.epoch, 10, QBOND_MBOND_TRANSFER_FEE).transferredMBonds, 10);
}

TEST(ContractQBond, PartialBidRemoval)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress2, 1000000000);

    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 200000, 10, 2000000).addedMBondsAmount, 10);

    // remaining 1 * 200000 < QBOND_MIN_BID_AMOUNT -> rejected, fee returned
    int64_t balance = getBalance(testAddress2);
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 200000, 9, QBOND_PROCEDURE_FEE).removedMBondsAmount, 0);
    EXPECT_EQ(getBalance(testAddress2), balance);

    // remaining 5 * 200000 == QBOND_MIN_BID_AMOUNT -> allowed
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 200000, 5, QBOND_PROCEDURE_FEE).removedMBondsAmount, 5);
    EXPECT_EQ(getBalance(testAddress2) - balance, 5 * 200000 - (int64_t)QBOND_PROCEDURE_FEE);

    // ordinary partial removal
    EXPECT_EQ(qbond.addBidOrder(testAddress2, system.epoch, 1000000, 10, 10000000).addedMBondsAmount, 10);
    EXPECT_EQ(qbond.removeBidOrder(testAddress2, system.epoch, 1000000, 4, QBOND_PROCEDURE_FEE).removedMBondsAmount, 4);
    auto orders = qbond.getUserOrders(testAddress2, 0, 0);
    EXPECT_EQ(orders.bidOrders.get(0).numberOfMBonds, 6);
}

TEST(ContractQBond, StakeRejectsNonPositiveAmount)
{
    system.epoch = QBOND_CYCLIC_START_EPOCH;
    ContractTestingQBond qbond;
    qbond.beginEpoch();
    increaseEnergy(testAddress1, 1000000000);
    const id contract(QBOND_CONTRACT_INDEX, 0, 0, 0);
    const int64_t balance = getBalance(testAddress1);
    const int64_t contractBalance = getBalance(contract);

    qbond.stake(testAddress1, -1000, 0);
    qbond.stake(testAddress1, -1000, 100000000);
    qbond.stake(testAddress1, 0, 100000000);
    qbond.stake(testAddress1, INT64_MIN, 100000000);

    EXPECT_EQ(getBalance(testAddress1), balance);
    EXPECT_EQ(getBalance(contract), contractBalance);
    EXPECT_EQ(qbond.getInfoPerEpoch(system.epoch).totalStaked, 0);
}
