#pragma once

#include "contract_core/contract_exec.h"
#include "spectrum/spectrum.h"
#include "spectrum/special_entities.h"


QPI::bit QPI::QpiContextFunctionCall::getEntity(const m256i& id, QPI::Entity& entity) const
{
    int index = spectrumIndex(id);
    if (index < 0)
    {
        entity.publicKey = id;
        entity.incomingAmount = 0;
        entity.outgoingAmount = 0;
        entity.numberOfIncomingTransfers = 0;
        entity.numberOfOutgoingTransfers = 0;
        entity.latestIncomingTransferTick = 0;
        entity.latestOutgoingTransferTick = 0;

        return false;
    }
    else
    {
        entity.publicKey = spectrum[index].publicKey;
        entity.incomingAmount = spectrum[index].incomingAmount;
        entity.outgoingAmount = spectrum[index].outgoingAmount;
        entity.numberOfIncomingTransfers = spectrum[index].numberOfIncomingTransfers;
        entity.numberOfOutgoingTransfers = spectrum[index].numberOfOutgoingTransfers;
        entity.latestIncomingTransferTick = spectrum[index].latestIncomingTransferTick;
        entity.latestOutgoingTransferTick = spectrum[index].latestOutgoingTransferTick;

        return true;
    }
}

QPI::bit QPI::QpiContextFunctionCall::isFrozenIdentity(const QPI::id& id) const
{
    return isFrozenAddress(id);
}

// Return the amount in the fee reserve of the specified contract (data stored in state of contract 0).
static long long getContractFeeReserve(unsigned int contractIndex)
{
    contractStateLock[0].acquireRead();
    long long reserveAmount = ((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex];
    contractStateLock[0].releaseRead();

    return reserveAmount;
}

// Set the amount in the fee reserve of the specified contract to a new value (data stored in state of contract 0).
// This also sets the contractStateChangeFlag of contract 0.
static void setContractFeeReserve(unsigned int contractIndex, long long newValue)
{
    contractStateLock[0].acquireWrite();
    contractStateChangeFlags[0] |= 1ULL;
    ((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex] = newValue;
    contractStateLock[0].releaseWrite();
}

// Add the given amount to the amount in the fee reserve of the specified contract (data stored in state of contract 0).
// This also sets the contractStateChangeFlag of contract 0.
static void addToContractFeeReserve(unsigned int contractIndex, unsigned long long addAmount)
{
    contractStateLock[0].acquireWrite();
    contractStateChangeFlags[0] |= 1ULL;
    if (addAmount > static_cast<unsigned long long>(INT64_MAX))
        addAmount = INT64_MAX;
    ((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex] =
        math_lib::sadd(((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex], static_cast<long long>(addAmount));
    contractStateLock[0].releaseWrite();
}

// Subtract the given amount from the amount in the fee reserve of the specified contract (data stored in state of contract 0).
// This also sets the contractStateChangeFlag of contract 0.
static void subtractFromContractFeeReserve(unsigned int contractIndex, unsigned long long subtractAmount)
{
    contractStateLock[0].acquireWrite();
    contractStateChangeFlags[0] |= 1ULL;

    long long negativeAddAmount;
    // The smallest representable INT64 number is INT64_MIN = - INT64_MAX - 1
    if (subtractAmount > static_cast<unsigned long long>(INT64_MAX))
        negativeAddAmount = INT64_MIN;
    else
        negativeAddAmount = -1LL * static_cast<long long>(subtractAmount);

    ((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex] =
        math_lib::sadd(((Contract0State*)contractStates[0])->contractFeeReserves[contractIndex], negativeAddAmount);
    contractStateLock[0].releaseWrite();
}

long long QPI::QpiContextFunctionCall::queryFeeReserve(unsigned int contractIndex) const
{
    if (contractIndex < 1 || contractIndex >= contractCount)
        contractIndex = _currentContractIndex;

    return getContractFeeReserve(contractIndex);
}

long long QPI::QpiContextProcedureCall::burn(long long amount, unsigned int contractIndexBurnedFor) const
{
    if (amount < 0 || amount > MAX_AMOUNT)
    {
        return -((long long)(MAX_AMOUNT + 1));
    }

    const int index = spectrumIndex(_currentContractId);

    if (index < 0)
    {
        return -amount;
    }

    if (contractIndexBurnedFor < 1 || contractIndexBurnedFor >= contractCount)
        contractIndexBurnedFor = _currentContractIndex;

    if (contractError[contractIndexBurnedFor] == ContractErrorIPOFailed)
    {
        return -amount;
    }

    const long long remainingAmount = energy(index) - amount;

    if (remainingAmount < 0)
    {
        return remainingAmount;
    }

    if (decreaseEnergy(index, amount))
    {
        addToContractFeeReserve(contractIndexBurnedFor, amount);

        const Burning burning = { _currentContractId , amount, contractIndexBurnedFor };
        logger.logBurning(burning);
    }

    return remainingAmount;
}

long long QPI::QpiContextProcedureCall::__transfer(const m256i& destination, long long amount, unsigned char transferType, const Asset& dividendAsset) const
{
    // Transfer to contract is forbidden inside POST_INCOMING_TRANSFER to prevent nested callbacks
    if (contractCallbacksRunning & ContractCallbackPostIncomingTransfer
        && isPublicKeyOfContract(destination))
    {
        return INVALID_AMOUNT;
    }

    // Reject a transfer to a contract that cannot currently run its POST_INCOMING_TRANSFER callback:
    // in an error state, not yet constructed (its IPO epoch), or past destruction. Without this the
    // callback below would try to build a procedure context for it, fail, and __qpiAbort into
    // while(1), hanging the tick processor on every node.
    if (isPublicKeyOfContract(destination))
    {
        const unsigned int destContractIndex = static_cast<unsigned int>(destination.u64._0);
        if (contractError[destContractIndex] != NoContractError
            || system.epoch < contractDescriptions[destContractIndex].constructionEpoch
            || system.epoch >= contractDescriptions[destContractIndex].destructionEpoch)
        {
            return INVALID_AMOUNT;
        }
    }

    if (amount < 0 || amount > MAX_AMOUNT)
    {
        return -((long long)(MAX_AMOUNT + 1));
    }

    const int index = spectrumIndex(_currentContractId);

    if (index < 0)
    {
        return -amount;
    }

    const long long remainingAmount = energy(index) - amount;

    if (remainingAmount < 0)
    {
        return remainingAmount;
    }

    if (decreaseEnergy(index, amount))
    {
        increaseEnergy(destination, amount);

        if (!contractActionTracker.addQuTransfer(_currentContractId, destination, amount))
            __qpiAbort(ContractErrorTooManyActions);

        __qpiNotifyPostIncomingTransfer(_currentContractId, destination, amount, transferType, dividendAsset);

        const QuTransfer quTransfer = { _currentContractId , destination , amount };
        logger.logQuTransfer(quTransfer);
    }

    return remainingAmount;
}

long long QPI::QpiContextProcedureCall::transfer(const m256i& destination, long long amount) const
{
    return __transfer(destination, amount, TransferType::qpiTransfer);
}

long long QPI::QpiContextProcedureCall::payDividend(const m256i& destination, long long amount, const Asset& asset) const
{
    if (!isAssetIssued(asset.issuer, asset.assetName))
    {
        return INVALID_AMOUNT;
    }

    // Procedures never run while universeLock is held, so numberOfShares() cannot deadlock here.
    if (isPublicKeyOfContract(destination)
        && numberOfShares(asset, AssetOwnershipSelect::any(), AssetPossessionSelect::byPossessor(destination)) <= 0)
    {
        return INVALID_AMOUNT;
    }

    return __transfer(destination, amount, TransferType::qpiTransfer, asset);
}

m256i QPI::QpiContextFunctionCall::nextId(const m256i& currentId) const
{
    int index = spectrumIndex(currentId);
    while (++index < SPECTRUM_CAPACITY)
    {
        const m256i& nextId = spectrum[index].publicKey;
        if (!isZero(nextId))
        {
            return nextId;
        }
    }

    return m256i::zero();
}

m256i QPI::QpiContextFunctionCall::prevId(const m256i& currentId) const
{
    int index = spectrumIndex(currentId);
    while (--index >= 0)
    {
        const m256i& prevId = spectrum[index].publicKey;
        if (!isZero(prevId))
        {
            return prevId;
        }
    }

    return m256i::zero();
}

// Returns true if the id passed belongs to a contract (no user entity).
QPI::bit QPI::QpiContextFunctionCall::isContractId(const QPI::id& id) const
{
    return isPublicKeyOfContract(id);
}
