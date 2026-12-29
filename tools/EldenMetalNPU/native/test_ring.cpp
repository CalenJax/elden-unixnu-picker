// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the same ring as the kernel against a deliberately delayed DSP.
#include <cstdint>
#include <cassert>
#include <cstring>
#include <cstdio>
#include "ProbeABI.h"
#include "matrix.h"
#include "Sm8750CdspWire.h"
namespace elden_pd {
using namespace sm8750cdsp;
constexpr unsigned mb=1u<<20,tensor=65536,auxiliary=0x80000,stream=1<<20,loanEnd=12<<20;
}
alignas(128) static uint8_t gInvokeVa[1<<20]; static uint8_t *panelBytes=gInvokeVa;
static unsigned gSmmuPlan,smmuRead,gError;
static uint64_t residentTime,residentDsp;
namespace sm8750cdsp::smmu {
struct Fault{unsigned fsr,gfsr;};
static constexpr unsigned kFsrFaults=1;
static Fault readFault(unsigned,unsigned){return {};}
}
static bool healthy(){return true;}
static void cleanToPoc(void *,unsigned){}
static void say(const char *,...){}
struct {
    uint64_t clock=1000,sentUs=1100,replyUs=1200,cacheUs=0,sleepUs=0,spinUntil=0;
    unsigned naps=0;
    uint64_t us(){return clock++;}
    bool pollOnce(){return false;}
    void renew(){}
} residentTransport;
struct {
    unsigned completed=0,io=0x20000000,moduleHandle=55,weights=0;
    struct {struct {bool received=false;} reply;} main;
    bool complete(){return true;}
    bool send(decltype(main) &,unsigned,unsigned,bool,unsigned,uint32_t sc,sm8750cdsp::WireArg *args,unsigned n) {
        assert(n==10 && sc==ELDEN_QUEUE_SC);
        for(unsigned j=0;j<4;j++) {
            assert(args[j].dmaIova==io+ELDEN_QOFFSET+j*ELDEN_DMA_BYTES);
            assert(args[j+5].dmaIova==args[j].dmaIova+ELDEN_DMA_INPUT);
            assert(args[j].length+args[j+5].length==ELDEN_DMA_BYTES);
            assert(args[j+5].dmaIova+args[j+5].length<=io+(32u<<20));
        }
        return true;
    }
} resident;
#include "ResidentQueue.inc"
int main() {
    uint64_t out[ELDEN_QFIELDS]={};
    assert(!ring.submit(4,out) && !ring.take(out));
    assert(eldenTilePlan(16,32,32)==ELDEN_QFULL);
    assert(!ring.submit(1,out,ELDEN_QSAME_W) && !ring.submit(0,out,eldenTilePlan(0,1,1)));
    assert(!ring.submit(1,out,eldenTilePlan(17,1,1)));
    for(unsigned r=1;r<=16;r++) for(unsigned c=1;c<=32;c++) for(unsigned k=1;k<=32;k++) {
        unsigned p=eldenTilePlan(r,c,k);
        assert(eldenTileRows(p)==r && eldenTileCols(p)==c && eldenTileDepth(p)==k);
        assert(eldenTileIndex(32*r-1,32*c-1,c)==r*c*1024-1);
    }
    for(unsigned i=0;i<32;i++) {
        for(unsigned j=0;j<4;j++) {
            assert(ring.submit(j,out) && *out==i*4+j+1 && !ring.submit(j,out));
        }
        assert(!ring.take(out));
        for(unsigned j=0;j<4;j++) {
            auto *p=reinterpret_cast<uint32_t *>(gInvokeVa+ring.reply+128*j);
            p[0]=i*4+j+1;p[1]=4;p[2]=15;p[4]=20;
            assert(!ring.take(out));
            p[1]=j;
            assert(ring.take(out) && out[0]==p[0] && out[4]==15);
        }
        assert(!ring.take(out));
    }
    assert(ring.close() && ring.submit(2,out) && ring.close() && !ring.busy);
    puts("PASS queue IOVA, full, duplicate, delayed, wrong slot, wrap and drain");
}
