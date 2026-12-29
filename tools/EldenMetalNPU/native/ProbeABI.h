// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#define ELDEN_CAPS_TYPE 0x45434431u
#define ELDEN_CAPS_FIELDS 3u
#define ELDEN_NPU_ABI "elden-npu-queue-v1"
#define ELDEN_SENSOR_READY "elden-sensors-isolated-v1"
#define ELDEN_SENSOR_ARM 1u
#define ELDEN_TENSOR 2u
#define ELDEN_TENSOR_BYTES 32768u
#define ELDEN_COMPARE 3u
#define ELDEN_COMPARE_BYTES (ELDEN_TENSOR_BYTES + 524288u)
#define ELDEN_SENSOR_WAITING "elden-sensors-awaiting-arm-v1"
// Fixed privileged streaming methods. The large descriptors contain data
// only, never a scalar code, client-selected handle or physical address.
#define ELDEN_MATRIX 4u
#define ELDEN_MATRIX_REUSE 5u
#define ELDEN_STREAM_FILTER 6u
#define ELDEN_STREAM_MIX 7u
#define ELDEN_MATRIX_BATCH 8u
// Admin-only control. No socket client can select this method.
#define ELDEN_MATRIX_IDLE 9u
#define ELDEN_GEMM_BYTES 131072u
#define ELDEN_SIGNAL_BYTES 524288u
// A row panel holds half a square matrix, each element two bytes.
// Even selectors load a whole right operand. The following odd selector
// accepts only a new left panel on the same connection at the same depth.
#define ELDEN_PANEL_1024 10u
#define ELDEN_PANEL_1536 12u
#define ELDEN_PANEL_2048 14u
#define ELDEN_PANEL_MAX (2048u*2048u)
static inline unsigned eldenPanelSide(unsigned s) {
    return s>=ELDEN_PANEL_1024 && s<=ELDEN_PANEL_2048+1 ?
           1024u+512u*((s-ELDEN_PANEL_1024)/2) : 0;
}
static inline unsigned eldenWeightKey(unsigned s) {
    return eldenPanelSide(s) ? s&~1u : ELDEN_MATRIX;
}
static inline unsigned eldenOutputBytes(unsigned s) {
    switch (s) {
        case ELDEN_MATRIX: case ELDEN_MATRIX_REUSE: return ELDEN_GEMM_BYTES;
        case ELDEN_STREAM_FILTER: case ELDEN_MATRIX_BATCH: return ELDEN_SIGNAL_BYTES;
        case ELDEN_STREAM_MIX: return ELDEN_TENSOR_BYTES;
        default: return eldenPanelSide(s)*eldenPanelSide(s);
    }
}
static inline bool eldenUsesWeights(unsigned s) {
    return s==ELDEN_MATRIX_REUSE || s==ELDEN_MATRIX_BATCH || (eldenPanelSide(s) && (s&1u));
}
static inline unsigned eldenInputBytes(unsigned s) {
    if (eldenPanelSide(s)) return eldenOutputBytes(s)*(eldenUsesWeights(s) ? 1u : 3u);
    return eldenOutputBytes(s)*(s==ELDEN_MATRIX ? 2u : 1u);
}

// Opt-in diagnostic kernel only. No user-specified offsets, handles or sizes.
// One private IOBuffer at the end of the CDSP aperture, never a subrange of
// the RPC/loader descriptor. The normal broker accepts none of these methods.
#define ELDEN_DMA_BEGIN 16u
#define ELDEN_DMA_EXEC 17u
#define ELDEN_DMA_STOP 18u
#define ELDEN_DMA_MEMORY 0x45444d41u
#define ELDEN_DMA_INPUT (3u<<20)
#define ELDEN_DMA_BYTES (4u<<20)

// Isolated queue build. Four fixed packets, control pages stay in the kernel.
#define ELDEN_QSLOTS 4u
#define ELDEN_QBYTES (ELDEN_QSLOTS * ELDEN_DMA_BYTES)
#define ELDEN_QOFFSET (32u*1024*1024 - ELDEN_QBYTES)
#define ELDEN_QMEMORY 0x45445131u
#define ELDEN_QPUSH 20u
#define ELDEN_QWAIT (ELDEN_QPUSH+ELDEN_QSLOTS)
#define ELDEN_QDRAIN (ELDEN_QWAIT+1u)
#define ELDEN_QPROFILE (ELDEN_QWAIT+2u)
#define ELDEN_QFIELDS 10u
// One bounded scalar. All dimensions are tile counts minus one. Only
// the fixed slots of the current lease can be named, never byte offsets.
#define ELDEN_QTILES (ELDEN_QPROFILE+1u)
#define ELDEN_QBIND (ELDEN_QTILES+1u)
#define ELDEN_QREUSE 0x4000u
#define ELDEN_QSAME_W 0x8000u
#define ELDEN_QFULL 0x3fffu
// Separate selector and opcode. Never reinterpret an old reuse flag as
// a vector command. Each group holds 32 rows of 32 signed bytes per
// block, and one FP32 scale per row. The input uses three signed byte planes per block.
#define ELDEN_QVECTOR (ELDEN_QBIND+1u)
#define ELDEN_VECTOR 0x10000u
static inline unsigned eldenGroups(unsigned p) {return (p&31)+1;}
static inline unsigned eldenBlocks(unsigned p) {return ((p>>5)&511)+1;}
static inline unsigned eldenVectorWeights(unsigned p) {return eldenGroups(p)*eldenBlocks(p)*1152u;}
static inline unsigned eldenVectorOutput(unsigned p) {return eldenGroups(p)*eldenBlocks(p)*384u;}
static inline int eldenVectorValid(unsigned p) {
    return (p&~0x3fffu)==ELDEN_VECTOR && eldenVectorWeights(p)<=2u*1024*1024 &&
           eldenVectorOutput(p)<=ELDEN_DMA_BYTES-ELDEN_DMA_INPUT;
}
static inline unsigned eldenVectorPlan(unsigned groups,unsigned blocks) {
    if (!groups || groups>32 || !blocks || blocks>512) return ~0u;
    unsigned p=ELDEN_VECTOR|(groups-1)|((blocks-1)<<5);
    return eldenVectorValid(p) ? p : ~0u;
}
static inline unsigned eldenTilePlan(unsigned m,unsigned n,unsigned k) {
    if (!m || m>16 || !n || n>32 || !k || k>32) return 0xffffffffu;
    return (m-1) | ((n-1)<<4) | ((k-1)<<9);
}
static inline unsigned eldenTileRows(unsigned p) {return (p&15)+1;}
static inline unsigned eldenTileCols(unsigned p) {return ((p>>4)&31)+1;}
static inline unsigned eldenTileDepth(unsigned p) {return ((p>>9)&31)+1;}
static inline unsigned eldenTileIndex(unsigned i,unsigned j,unsigned cols) {
    return (i/32*cols+j/32)*1024+(i&30)*32+(j&31)*2+(i&1);
}
#ifdef ELDEN_RESIDENT_QUEUE
#define ELDEN_MAP_LENGTH ELDEN_QBYTES
#define ELDEN_MAP_OFFSET ELDEN_QOFFSET
#define ELDEN_MAP_TYPE ELDEN_QMEMORY
#else
#define ELDEN_MAP_LENGTH ELDEN_DMA_BYTES
#define ELDEN_MAP_OFFSET (28u<<20)
#define ELDEN_MAP_TYPE ELDEN_DMA_MEMORY
#endif
