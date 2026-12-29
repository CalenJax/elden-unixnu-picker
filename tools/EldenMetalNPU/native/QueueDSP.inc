// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single producer, single consumer. FastRPC retains these ten mappings
// throughout a burst. Only the two kernel-owned control pages carry work.
#include <stdbool.h>
#include "ProbeABI.h"
#include "VectorDSP.inc"
extern int qurt_mem_cache_clean(uintptr_t,unsigned,int,int);
enum { flushData=0, invalidateData=1, dCache=1, lineBytes=128 };
static int cache(const void *p,unsigned bytes,int op) {
    return qurt_mem_cache_clean((uintptr_t)p,bytes,op,dCache);
}
// A always occupies the first MiB, B the following two. Consecutive
// products may keep the same read-only inputs in this session's VTCM.
// Short packets are dense. Only live tiles participate in cache traffic.
_Static_assert((16*32+32*32+8*32)*2048+256<=eldenPanelBytes,"stripe bound");
static int queueTiles(const void *x,const void *w,void *y,unsigned plan,bool keepX,bool keepW,
                 uint64_t *work) {
    const unsigned m=eldenTileRows(plan),n=eldenTileCols(plan),k=eldenTileDepth(plan);
    int rc=prepare(eldenPanelBytes);
    if (rc) return rc;
    if (qurt_hvx_try_lock(1)) return -15;
    if (compute_resource_hmx_lock(resource)) {qurt_hvx_unlock();return -16;}
    has_weights=0;
    uint8_t *a=base,*b=base+(1u<<20),*c=base+(3u<<20);
    uint32_t *bias=(uint32_t *)(c+8*32*tileBytes);
    for (unsigned i=0;i<64;i++) bias[i]=i<32 ? 0x3c00u : 0;
    uint64_t start=HAP_perf_get_time_us();
    if (!keepX) move_blocks(a,x,m*k*tileBytes);
    if (!keepW) move_blocks(b,w,n*k*tileBytes);
    __asm__ volatile("barrier" ::: "memory");
    for (unsigned i=0;i<m;i+=8) {
        const unsigned step=m-i>8 ? 8 : m-i;
        for (unsigned r=0;r<step;r++)
            for (unsigned s=0;s<n;s++)
                elden_hmx_panel(a+(i+r)*k*tileBytes,b+s*k*tileBytes,c+(r*n+s)*tileBytes,bias,k);
        __asm__ volatile("barrier" ::: "memory");
        move_blocks((uint8_t *)y+i*n*tileBytes,c,step*n*tileBytes);
    }
    uint64_t dt=HAP_perf_get_time_us()-start;
    *work=dt ? dt : 1;
    int unlock=compute_resource_hmx_unlock(resource);
    return qurt_hvx_unlock() || unlock ? -17 : 0;
}
static int process_queue(EldenArg *args) {
    if (!args) return -21;
    for (unsigned i=0;i<10;i++) {
        unsigned len=i%5==4 ? 4096 : i<5 ? ELDEN_DMA_INPUT : ELDEN_DMA_BYTES-ELDEN_DMA_INPUT;
        uintptr_t ptr=(uintptr_t)args[i].buf.pv;
        if (!ptr || ptr%128 || args[i].buf.len!=len || ptr>UINTPTR_MAX-len) return -22;
        for (unsigned j=0;j<i;j++) {
            uintptr_t other=(uintptr_t)args[j].buf.pv;
            if (ptr<other+args[j].buf.len && other<ptr+len) return -23;
        }
    }
    uint8_t *in=(uint8_t *)args[4].buf.pv,*out=(uint8_t *)args[9].buf.pv;
    uint64_t until=HAP_perf_get_time_us()+250000;
    unsigned savedA=0,savedB=0;
    for (unsigned next=1;next<0x7fffffffu;next++) {
        unsigned offset=((next-1)%ELDEN_QSLOTS)*lineBytes;
        volatile uint32_t *request=(volatile uint32_t *)(in+offset);
        volatile uint32_t *reply=(volatile uint32_t *)(out+offset);
        for (;;) {
            if (cache(in+offset,lineBytes,invalidateData)) return -24;
            if (request[0]==next) break;
            if (HAP_perf_get_time_us()>=until) return 0;
        }
        unsigned slot=request[1];
        if (slot==ELDEN_QSLOTS) return 0;
        if (slot>=ELDEN_QSLOTS) return -25;
        unsigned plan=request[2];
        const bool vector=eldenVectorValid(plan);
        if (plan>65535 && (!vector || slot)) return -25;
        if ((plan&ELDEN_QSAME_W) && slot) return -25;
        unsigned m=eldenTileRows(plan),n=eldenTileCols(plan),k=eldenTileDepth(plan);
        bool shared=(plan&ELDEN_QREUSE)!=0;
        const void *x=args[shared ? 0 : slot].buf.pv;
        const void *w=(const uint8_t *)args[slot].buf.pv+(1u<<20);
        void *y=args[slot+5].buf.pv;
        bool keepX=shared && savedA==m*64+k;
        bool keepW=(plan&ELDEN_QSAME_W) && savedB==n*64+k;
        uint64_t work=0;
        const uint64_t t=HAP_perf_get_time_us();
        const unsigned xb=vector ? eldenBlocks(plan)*128 : m*k*tileBytes;
        const unsigned wb=vector ? eldenVectorWeights(plan) : n*k*tileBytes;
        const unsigned yb=vector ? eldenVectorOutput(plan) : m*n*tileBytes;
        if ((!keepX && cache(x,xb,invalidateData)) ||
            (!keepW && cache(w,wb,invalidateData))) return -26;
        const uint64_t a=HAP_perf_get_time_us();
        int rc=vector ? queueVector(x,w,y,plan,&work) : queueTiles(x,w,y,plan,keepX,keepW,&work);
        savedA=!vector && (!slot || shared) ? m*64+k : 0;
        savedB=vector || slot ? 0 : n*64+k;
        const uint64_t z=HAP_perf_get_time_us();
        if (rc) { stop();return rc; }
        if (cache(y,yb,flushData)) return -27;
        const uint64_t done=HAP_perf_get_time_us();
        reply[1]=slot;reply[2]=(uint32_t)work;
        reply[3]=(uint32_t)(a-t);reply[4]=(uint32_t)(z-a);reply[5]=(uint32_t)(done-z);
        reply[6]=(uint32_t)t;reply[7]=(uint32_t)done;
        __asm__ volatile("barrier" ::: "memory");
        reply[0]=next;
        if (cache(out+offset,lineBytes,flushData)) return -28;
        until=done+250000;
    }
    return 0;
}
