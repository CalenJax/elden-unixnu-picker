// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "mix.h"
#if defined(ELDEN_HMX_ENABLED)
#include "matrix.h"
#endif
#if defined(__hexagon__)
#if !defined(__HVX__) || __HVX_LENGTH__ != 128
#error Requires 128-byte HVX
#endif
_Static_assert(sizeof(EldenArg) == 8, "Hexagon FastRPC buffer ABI");
extern int qurt_hvx_try_lock(int mode);
extern int qurt_hvx_unlock(void);
extern uint64_t HAP_perf_get_time_us(void);
#include <hexagon_types.h>
#include <hexagon_protos.h>
typedef uint16_t lanes __attribute__((vector_size(128), may_alias));
#elif defined(ELDEN_TEST_LOOPBACK)
typedef uint16_t lanes;
#else
#error Only build for Hexagon or the explicit loopback test
#endif

// x is in units of 1/8. y is in units of 1/32. Unsigned arithmetic defines wrapping
// even for malformed data. Our tested input range [-15,15] always fits exactly.
static __attribute__((noinline)) void mix(EldenArg *args) {
    const lanes *restrict x = args[0].buf.pv;
    lanes *restrict y = args[1].buf.pv;
    enum { stride = 1024 * sizeof(uint16_t) / sizeof(lanes) };
    for (unsigned c = 0; c < 16; ++c) {
        unsigned next = (c + 1) & 15;
        for (unsigned p = 0; p < stride; ++p) {
            unsigned i = c * stride + p;
            y[i] = x[i] + x[i] - x[next * stride + p] + (uint16_t)(2*c);
        }
    }
}

// Each row is one sample from 64 independent signals. Cascade sixteen
// first-order low-pass sections. Keep the state on the DSP between rows.
static __attribute__((noinline)) void smooth(EldenArg *args) {
    const lanes *restrict x = args[0].buf.pv;
    lanes *restrict y = args[1].buf.pv;
    enum { width = ELDEN_CHANNELS*sizeof(uint16_t)/sizeof(lanes) };
    for (unsigned c=0;c<width;++c) {
        lanes history[ELDEN_STAGES]={0};
        for (unsigned t=0;t<ELDEN_SAMPLES;++t) {
            lanes v=x[t*width+c];
#if defined(__hexagon__)
#pragma clang loop unroll(full)
#endif
            for (unsigned k=0;k<ELDEN_STAGES;++k) {
#if defined(__hexagon__)
                v=(lanes)Q6_Vuh_vavg_VuhVuh((HVX_Vector)v,(HVX_Vector)history[k]);
#else
                v=(uint16_t)(((unsigned)v + history[k]) >> 1);
#endif
                history[k]=v;
            }
            y[t*width+c]=v;
        }
    }
}

int elden_mix_skel_invoke(uint64_t handle, uint32_t sc, EldenArg *args) {
    (void)handle;
    if ((sc >> 24) < 2) return 0; // stateless module
#if defined(ELDEN_HMX_ENABLED)
    if (sc==ELDEN_GEMM_SC || sc==ELDEN_GEMM_REUSE_SC || sc==ELDEN_GEMM_STOP_SC ||
        sc==ELDEN_GEMM_BATCH_SC || sc==ELDEN_PANEL_SC || sc==ELDEN_QUEUE_SC)
        return elden_matrix_invoke(sc,args);
#endif
    int timed = sc==ELDEN_MIX_TIMED_SC || sc==ELDEN_FILTER_SC;
    size_t size = sc==ELDEN_FILTER_SC ? ELDEN_FILTER_BYTES : ELDEN_MIX_BYTES;
    if ((!timed && sc!=ELDEN_MIX_SC) || !args || args[0].buf.len!=size ||
        args[1].buf.len!=size) return -1;
    uintptr_t a = (uintptr_t)args[0].buf.pv, b = (uintptr_t)args[1].buf.pv;
    if (!a || !b || ((a | b) & 127u) || (a < b ? b-a : a-b) < size) return -2;
    if (timed) {
        uintptr_t t=(uintptr_t)args[2].buf.pv;
        if (args[2].buf.len!=8 || !t || (t&7u) ||
            (t<a ? a-t<8 : t-a<size) || (t<b ? b-t<8 : t-b<size)) return -2;
    }
    uint64_t elapsed=0;
#if defined(__hexagon__)
    if (qurt_hvx_try_lock(1)) return -3; // QURT_HVX_MODE_128B
    uint64_t start=HAP_perf_get_time_us();
#endif
    if (sc==ELDEN_FILTER_SC) smooth(args);
    else mix(args);
#if defined(__hexagon__)
    elapsed=HAP_perf_get_time_us()-start;
    if (qurt_hvx_unlock()) return -4;
#endif
    if (timed) *(uint64_t *)args[2].buf.pv=elapsed;
    return 0;
}
