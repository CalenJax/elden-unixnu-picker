// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stddef.h>
#include <stdint.h>

// FastRPC handle ABI v1 reserves methods 0/1 for open and close.
#define ELDEN_MIX_SC 0x02010100u
#define ELDEN_MIX_COUNT (16u * 1024u)
#define ELDEN_MIX_BYTES (ELDEN_MIX_COUNT * sizeof(int16_t))
#define ELDEN_MIX_TIMED_SC 0x02010200u
#define ELDEN_FILTER_SC 0x03010200u
#define ELDEN_CHANNELS 64u
#define ELDEN_SAMPLES 4096u
#define ELDEN_STAGES 16u
#define ELDEN_FILTER_COUNT (ELDEN_CHANNELS * ELDEN_SAMPLES)
#define ELDEN_FILTER_BYTES (ELDEN_FILTER_COUNT * sizeof(uint16_t))
#define ELDEN_REPLAYS 16u

// remote_arg.buf is the first member of the remote_arg union. Only buffer args are used.
typedef union {
    struct { void *pv; size_t len; } buf;
    uint64_t handle;
    struct { int32_t fd; uint32_t offset; } dma;
} EldenArg;
#ifdef __cplusplus
extern "C"
#endif
int elden_mix_skel_invoke(uint64_t handle, uint32_t sc, EldenArg *args);
