#pragma once

#include "qpi/qpi.h"

#if defined(__AVX512F__) || !defined(NO_UEFI)

#include "score.h"

static ScoreFunction<1>* score_qpi = nullptr; // NOTE: SC is single-threaded

m256i QPI::QpiContextFunctionCall::computeMiningFunction(const m256i miningSeed, const m256i publicKey, const m256i nonce) const
{
    // Score's currentRandomSeed is initialized to zero by setMem(score_qpi, sizeof(*score_qpi), 0)
    // If the mining seed changes, we must reinitialize it
    if (miningSeed != score_qpi->currentRandomSeed)
    {
        score_qpi->initMiningData(miningSeed);
    }
    m256i bpp9000Nonce = nonce;

    bpp9000Nonce.m256i_u8[0] = (unsigned char)score_engine::AlgoType::Bpp9000;
    bpp9000Nonce.m256i_u8[1] = 5;
    bpp9000Nonce.m256i_u8[2] = 0;
    (*score_qpi)(0, publicKey, miningSeed, bpp9000Nonce);
    return score_qpi->getLastOutput(0);
}

#else

// A test build without AVX-512 has no score engine, the mining function returns zero there.
m256i QPI::QpiContextFunctionCall::computeMiningFunction(const m256i miningSeed, const m256i publicKey, const m256i nonce) const
{
    return m256i::zero();
}

#endif
