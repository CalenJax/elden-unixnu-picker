// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../native/matrix.h"
#include <stdint.h>

// Mixed signs, no rounding ambiguity even after 256 products. The seed
// changes every row between submissions while weights can stay resident.
static inline int element(unsigned r,unsigned c,unsigned seed) {
    uint32_t z=(r+1)*0x7f4a7c15u+(c+2)*0x91e10da5u+(seed+1)*0x41c64e6du;
    z=(z^(z>>16))*0x85ebca6bu;
    return int((z^(z>>13))%5)-2;
}
static inline int oracle(unsigned r,unsigned c,unsigned seed,unsigned weights) {
    int acc=0;
    for (unsigned k=0;k<ELDEN_SIDE;++k) acc+=element(r,k,seed)*element(k,c,weights);
    return acc;
}
