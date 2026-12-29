// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "mix.h"

// A and B are packed by the producer. Each 32x32 FP16 tile interleaves
// pairs of rows. A and C are tile-row-major, B is tile-column-major.
#define ELDEN_SIDE 256u
#define ELDEN_MATRIX_VALUES (ELDEN_SIDE*ELDEN_SIDE)
#define ELDEN_MATRIX_BYTES (2u*ELDEN_MATRIX_VALUES)
#define ELDEN_GEMM_SC 0x04010200u
#define ELDEN_GEMM_REUSE_SC 0x05010200u
#define ELDEN_GEMM_STOP_SC 0x06000000u
#define ELDEN_GEMM_BATCH_SC 0x07010200u
#define ELDEN_QUEUE_SC 0x09050500u
#define ELDEN_PANEL_SC 0x08010200u
#define ELDEN_GEMM_BATCH_COUNT 4u

static inline unsigned elden_tile(unsigned r,unsigned c,int weight) {
    unsigned tr=r>>5,tc=c>>5;
    unsigned tile=weight ? tc*(ELDEN_SIDE/32)+tr : tr*(ELDEN_SIDE/32)+tc;
    return tile*1024+(r&30u)*32+(c&31u)*2+(r&1u);
}
#ifdef __cplusplus
extern "C"
#endif
__attribute__((visibility("hidden"))) int elden_matrix_invoke(uint32_t sc,EldenArg *args);
