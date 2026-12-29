// SPDX-License-Identifier: BSD-2-Clause-Patent
// Fixed FP16 GEMM for the stock TB322FC V79 process. All addresses passed
// to the matrix unit are owned by the resource manager, inside VTCM.
#include "matrix.h"
#include "PanelPlan.h"
#if !defined(__hexagon__) || !defined(__HVX__) || __HVX_LENGTH__!=128
#error Build for Hexagon V79 with HVX128
#endif
_Static_assert(ELDEN_SIDE==256,"tile loop in hmx.S");
enum {vtcmBytes=512*1024, tileBytes=2048, tiles=ELDEN_SIDE/32};
_Static_assert(3*ELDEN_MATRIX_BYTES+256<=vtcmBytes,"VTCM bounds");
extern int HAP_power_set(void *,void *);
extern uint64_t HAP_perf_get_time_us(void);
extern int compute_resource_attr_init(void *);
extern int compute_resource_attr_set_hmx_param(void *,int);
extern int compute_resource_attr_set_vtcm_param(void *,unsigned,int);
extern unsigned compute_resource_acquire(void *,unsigned);
extern void *compute_resource_attr_get_vtcm_ptr(void *);
extern int compute_resource_hmx_lock(unsigned);
extern int compute_resource_hmx_unlock(unsigned);
extern int compute_resource_release(unsigned);
extern int qurt_hvx_try_lock(int);
extern int qurt_hvx_unlock(void);
extern void elden_hmx_tile(const void *,const void *,void *,const void *);

typedef uint16_t vec __attribute__((vector_size(128),may_alias));
static unsigned resource, reserved;
static int has_weights, powered;
static uint8_t *base;
// Give the loader a real, page-aligned writable segment. A BSS-only
// segment behind the RELRO segment failed to load on this V79 shell.
static _Alignas(4096) unsigned powerClient=0x454c444e;
static int power(unsigned enable) {
    // HAP_power_set_HMX (13). The request union is 8-byte aligned.
    _Alignas(8) uint32_t request[32]={0};
    request[0]=13;
    request[2]=enable;
    return HAP_power_set(&powerClient,request);
}
static int stop(void) {
    int failed=0;
    has_weights=0;
    reserved=0;
    base=0;
    if (resource) {
        failed=compute_resource_release(resource)!=0;
        resource=0;
    }
    if (powered) {
        failed|=power(0)!=0;
        powered=0;
    }
    return failed ? -19 : 0;
}
static int prepare(unsigned bytes) {
    if (base && reserved>=bytes) return 0;
    if (base && stop()) return -19;
    _Alignas(16) uint8_t spec[128];
    if (power(1)) return -10;
    powered=1;
    if (compute_resource_attr_init(spec) ||
        compute_resource_attr_set_hmx_param(spec,1) ||
        compute_resource_attr_set_vtcm_param(spec,bytes,1)) return -11;
    resource=compute_resource_acquire(spec,100000);
    if (!resource) return -12;
    base=(uint8_t *)compute_resource_attr_get_vtcm_ptr(spec);
    if (!base || ((uintptr_t)base&255)) return -13;
    reserved=bytes;
    return 0;
}
static __attribute__((noinline)) void move_blocks(void *to,const void *from,unsigned bytes) {
    vec *restrict d=(vec *)to;
    const vec *restrict s=(const vec *)from;
    for (unsigned i=0;i<bytes/128;++i) d[i]=s[i];
}
static int gemm(EldenArg *args,int reuse,unsigned count) {
    if (reuse && !has_weights) return -14;
    int rc=prepare(vtcmBytes);
    if (rc) return rc;
    if (qurt_hvx_try_lock(1)) return -15;
    if (compute_resource_hmx_lock(resource)) {
        qurt_hvx_unlock();
        return -16;
    }
    uint8_t *a=base,*b=a+ELDEN_MATRIX_BYTES,*c=b+ELDEN_MATRIX_BYTES;
    uint32_t *bias=(uint32_t *)(c+ELDEN_MATRIX_BYTES);
    const uint8_t *x=(const uint8_t *)args[0].buf.pv;
    if (!reuse) {
        move_blocks(b,x+ELDEN_MATRIX_BYTES,ELDEN_MATRIX_BYTES);
        // mxmem2 takes the 32 low words followed by 32 high words.
        // Each low word has scale in [15:0], output bias in [31:16].
        // Duplicating FP16 one into both halves added 1 to every product.
        for (unsigned i=0;i<64;++i) bias[i]=i<32 ? 0x00003c00u : 0;
    }
    uint64_t elapsed=0;
    for (unsigned i=0;i<count;++i) {
        move_blocks(a,x+i*ELDEN_MATRIX_BYTES,ELDEN_MATRIX_BYTES);
        __asm__ volatile("barrier" ::: "memory");
        uint64_t start=HAP_perf_get_time_us();
        for (unsigned m=0;m<tiles;++m)
            for (unsigned n=0;n<tiles;++n)
                elden_hmx_tile(a+m*tiles*tileBytes,b+n*tiles*tileBytes,c+(m*tiles+n)*tileBytes,bias);
        __asm__ volatile("barrier" ::: "memory");
        elapsed+=HAP_perf_get_time_us()-start;
        move_blocks((uint8_t *)args[1].buf.pv+i*ELDEN_MATRIX_BYTES,c,ELDEN_MATRIX_BYTES);
    }
    int unlock=compute_resource_hmx_unlock(resource);
    if (qurt_hvx_unlock() || unlock) return -17;
    *(uint64_t *)args[2].buf.pv=elapsed;
    has_weights=1;
    return 0;
}
// One row panel of A times a complete B. B is tile-column-major. Only
// 32x32 tile boundaries enter VTCM. No caller-supplied sizes reach HMX.
extern void elden_hmx_panel(const void *,const void *,void *,const void *,unsigned);
_Static_assert(tileBytes==eldenTileBytes,"HMX tile stride");
static int panel(EldenArg *args,unsigned side) {
    has_weights=0;
    const EldenStripe stripe=eldenStripe(side);
    if (!stripe.depth || eldenStripeBytes(stripe)>eldenPanelBytes) return -18;
    int rc=prepare(eldenPanelBytes);
    if (rc) return rc;
    if (qurt_hvx_try_lock(1)) return -15;
    if (compute_resource_hmx_lock(resource)) {
        qurt_hvx_unlock();
        return -16;
    }
    const unsigned depth=stripe.depth, rows=depth/2, step=stripe.rows;
    uint8_t *a=base,*b=a+step*depth*tileBytes,*c=b+stripe.columns*depth*tileBytes;
    uint32_t *bias=(uint32_t *)(c+step*stripe.columns*tileBytes);
    for (unsigned i=0;i<64;++i) bias[i]=i<32 ? 0x00003c00u : 0;
    const uint8_t *x=(const uint8_t *)args[0].buf.pv;
    const uint8_t *w=x+side*side;
    uint8_t *y=(uint8_t *)args[1].buf.pv;
    uint64_t start=HAP_perf_get_time_us();
    // Use the available VTCM to eliminate one complete reread of A.
    // The last stripe at 2048 has only 20 columns. Do not pad its DMA.
    for (unsigned j=0;j<depth;j+=stripe.columns) {
        const unsigned width=depth-j<stripe.columns ? depth-j : stripe.columns;
        move_blocks(b,w+j*depth*tileBytes,width*depth*tileBytes);
        for (unsigned i=0;i<rows;i+=step) {
            move_blocks(a,x+i*depth*tileBytes,step*depth*tileBytes);
            __asm__ volatile("barrier" ::: "memory");
            for (unsigned r=0;r<step;++r)
                for (unsigned s=0;s<width;++s)
                    elden_hmx_panel(a+r*depth*tileBytes,b+s*depth*tileBytes,c+(r*width+s)*tileBytes,bias,depth);
            __asm__ volatile("barrier" ::: "memory");
            for (unsigned r=0;r<step;++r)
                move_blocks(y+((i+r)*depth+j)*tileBytes,c+r*width*tileBytes,width*tileBytes);
        }
    }
    uint64_t elapsed=HAP_perf_get_time_us()-start;
    int unlock=compute_resource_hmx_unlock(resource);
    if (qurt_hvx_unlock() || unlock) return -17;
    *(uint64_t *)args[2].buf.pv=elapsed;
    return 0;
}
#ifdef ELDEN_RESIDENT_QUEUE
#include "QueueDSP.inc"
#endif
int elden_matrix_invoke(uint32_t sc,EldenArg *args) {
#ifdef ELDEN_RESIDENT_QUEUE
    if (sc==ELDEN_QUEUE_SC) return process_queue(args);
#endif
    if (sc==ELDEN_GEMM_STOP_SC) return stop();
    int reuse=sc==ELDEN_GEMM_REUSE_SC || sc==ELDEN_GEMM_BATCH_SC;
    unsigned count=sc==ELDEN_GEMM_BATCH_SC ? ELDEN_GEMM_BATCH_COUNT : 1;
    if (!args) return -18;
    unsigned side=0;
    if (sc==ELDEN_PANEL_SC) {
        unsigned bytes=args[1].buf.len;
        if (bytes==1024u*1024) side=1024;
        else if (bytes==1536u*1536) side=1536;
        else if (bytes==2048u*2048) side=2048;
        else return -18;
        if (args[0].buf.len!=3*bytes || args[2].buf.len!=8) return -18;
    } else if ((!reuse && sc!=ELDEN_GEMM_SC) ||
        args[0].buf.len!=(reuse?count:2)*ELDEN_MATRIX_BYTES ||
        args[1].buf.len!=count*ELDEN_MATRIX_BYTES || args[2].buf.len!=8) return -18;
    for (unsigned i=0;i<3;++i) {
        uintptr_t p=(uintptr_t)args[i].buf.pv;
        if (!p || (p&(i==2?7:127)) || p>UINTPTR_MAX-args[i].buf.len) return -18;
        for (unsigned j=0;j<i;++j) {
            uintptr_t q=(uintptr_t)args[j].buf.pv;
            if (p<q+args[j].buf.len && q<p+args[i].buf.len) return -18;
        }
    }
    int rc=side ? panel(args,side) : gemm(args,reuse,count);
    if (rc) stop();
    return rc;
}
