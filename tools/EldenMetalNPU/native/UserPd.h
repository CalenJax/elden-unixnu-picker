// SPDX-License-Identifier: BSD-2-Clause-Patent
// One bounded V79 session. The data path has no user-selectable PD, filename, DMA
// address, scalar code or RPC handle. Each application request has its own frame.
#pragma once
#include "Query.h"
#include "ModuleFile.h"
#include "mix.h"
#ifdef ELDEN_HMX_ENABLED
#include "matrix.h"
#endif
namespace elden_pd {
constexpr uint32_t mb=1u<<20, shell=2*mb, shellBytes=1335000, heap=4*mb, heapSize=6*mb;
constexpr uint32_t extra=heap+heapSize, loanEnd=extra+2*mb, client=2;
#ifdef ELDEN_HMX_ENABLED
constexpr uint32_t wide=loanEnd, wideOut=wide+3*ELDEN_PANEL_MAX, total=wideOut+ELDEN_PANEL_MAX;
static_assert(total==28*mb && !(wide%kPageBytes) && !(wideOut%kPageBytes));
#else
constexpr uint32_t total=loanEnd;
#endif
// Dedicated, aligned IOVAs inside the same pinned descriptor. Keeping
// large arguments out of line avoids a >1 MiB allocation on the RPC stack.
constexpr uint32_t stream=mb, streamOut=stream+ELDEN_FILTER_BYTES;
static_assert(stream>=0x80000+4096 && streamOut+ELDEN_FILTER_BYTES<=shell);
constexpr uint32_t listener=0x40000, auxiliary=0x80000, tensor=0x10000, frame=0x11000;
static_assert(tensor+frame<=listener && listener+0x21000<=auxiliary && auxiliary+4096<=shell &&
              shell+shellBytes<=heap && total<=32*mb);

// This is the outer CDSP IOMMU, never an AP executable mapping. Only the
// pinned factory ELF's RX segment and the DSP process's private loader
// memory can source instruction fetches. QuRT manages the inner ELF pages.
// AP traffic including all tensor, metadata and listener pages stays XN.
constexpr uint64_t xn=(1ull<<54)|(1ull<<53), readOnly=1ull<<7;
constexpr uint64_t attributes(unsigned offset,uint64_t data) {
    if (offset>=shell && offset<shell+0xfd000) return (data & ~xn) | readOnly;
    if (offset>=heap && offset<extra) return data & ~xn;
    return data;
}
struct Frame {
    elden_query::Reply reply{};
    uint32_t offsets[kMaxArgs] = {}, bytes=0;
    uint8_t msg[kMessageBytes] = {};
    uint8_t *ptr=nullptr;
    uint8_t *arg(unsigned i) {return ptr+offsets[i];}
};
inline WireArg in(const void *bytes,unsigned n) {return {static_cast<const uint8_t *>(bytes),n};}
inline WireArg out(unsigned n) {return {nullptr,n};}

// Transport T completes requests by context ID. next2 must remain outstanding
// while the remote loader asks us for file blocks.
template<class T>
struct Session {
    uint8_t *dma;
    uint32_t io;
    ModuleFile file;
    uint8_t *scratch; // two 64 KiB halves in ordinary memory, outside the DMA window
    T &transport;
    Frame main{}, reverse{}, map{};
    unsigned sequence=8, used=0, calls=0;
    uint32_t context=0, result=~0u, answer=0;
    struct Loan { uint32_t addr=0, bytes=0; } loans[8]={};
    unsigned issued=0;

    bool send(Frame &f,uint32_t page,uint32_t limit,bool kernel,uint32_t handle,uint32_t sc,
              const WireArg *args,unsigned count) {
        if (sequence>=0x7fffffffu || page>total || limit>total-page) return false;
        f.ptr=dma+page;
        ++sequence;
        f.reply={makeCtx(sequence,(sequence%125)+1,kPdUser)};
        memset(f.ptr,0,limit);
        // The DSP serializes calls per thread. next2 sleeps until another
        // thread asks for a file. Sharing its TID with open deadlocks both.
        uint32_t tid=(&f==&reverse) ? client+1000 : (&f==&map) ? client+1001 : client;
        return buildInvoke(f.ptr,limit,io+page,kernel?0:client,tid,f.reply.expected,handle,sc,args,count,
                           f.msg,f.offsets,&f.bytes) && transport.start(f);
    }
    bool create() {
        const char name[]="elden-metal";
        const uint32_t cfg[]={client,sizeof name,shellBytes,1,kModeUnsignedModule,0};
        const uint64_t memory[]={bus(io+heap),heapSize};
        WireArg a[]={in(cfg,sizeof cfg),in(name,sizeof name),{nullptr,shellBytes,io+shell,0,-1,true},in(memory,16)};
        return send(main,0x3000,kPageBytes,true,kHandleInit,0x07040000,a,4) && transport.wait(main);
    }
    bool listen() {
        const uint32_t header[]={context,result,answer,capacity};
        WireArg a[]={in(header,16),in(scratch+capacity,answer),out(16),out(capacity)};
        return send(reverse,listener,0x21000,false,3,0x04020200,a,4);
    }
    bool addPages(const Request &k) {
        if (k.in[0].size<32 || k.out[0].size<16 || get32(k.in[0].data+8)!=0x1000) return false;
        uint64_t requested=get64(k.in[0].data+24);
        if (!requested || requested>loanEnd-extra-used || issued>=8) return false;
        uint32_t len=alignUp(uint32_t(requested),kPageBytes);
        const uint32_t req[]={client,0x1000,0,0,16,0};
        const uint64_t pages[]={bus(io+extra+used),len};
        WireArg a[]={in(req,sizeof req),in(pages,16),out(8)};
        if (!send(map,auxiliary,kPageBytes,true,kHandleInit,0x04020100,a,3) || !transport.wait(map)) return false;
        uint32_t addr=get32(map.arg(2));
        if (!addr || (addr&(kPageBytes-1)) || addr>UINT32_MAX-len) return false;
        loans[issued++]={addr,len};
        used+=len;
        put64(k.out[0].data+8,addr);
        return true;
    }
    bool retirePages(const Request &k) {
        // As in SensorsRpc, keep the pages reserved for the rest of this
        // boot. A release notification never recycles or unmaps an IOVA.
        if (k.in[0].size!=16) return false;
        uint64_t addr=get64(k.in[0].data), n=get64(k.in[0].data+8);
        for (auto &loan:loans) if (loan.addr && addr==loan.addr && n==loan.bytes) {
            loan={};
            return true;
        }
        return false;
    }
    bool serve() {
        if (!transport.wait(reverse) || ++calls>256) return false;
        const auto *h=reverse.arg(2);
        context=get32(h);
        uint32_t handle=get32(h+4), sc=get32(h+8), len=get32(h+12);
        transport.log("reverse",handle,sc,len);
        if (len>capacity) return false;
        memcpy(scratch,reverse.arg(3),len);
        memset(scratch+capacity,0,capacity);
        Request k{};
        if (!k.parse(sc,scratch,len,scratch+capacity)) return false;
        if (handle==2 && sc==0x02010100) {
            if (!addPages(k)) return false;
            result=0;
        } else if (handle==2 && sc==0x03010000) {
            if (!retirePages(k)) return false;
            result=0;
        } else result=uint32_t(file.serve(handle,sc,k));
        if (result) transport.log(result==unsupported ? "no-fd" : "declined",handle,sc,result);
        answer=k.bytes;
        return listen();
    }
    bool complete() {
        while (!main.reply.received) {
            if (reverse.reply.received) {
                if (!serve()) return false;
            } else if (!transport.pollOnce()) return false;
        }
        return transport.wait(main);
    }
    bool compute(uint32_t handle,const uint8_t *x,uint8_t *y,bool filter) {
        unsigned bytes=filter ? ELDEN_FILTER_BYTES : ELDEN_MIX_BYTES;
        unsigned size=filter ? kPageBytes : frame;
        unsigned sc=filter ? ELDEN_FILTER_SC : ELDEN_MIX_TIMED_SC;
        WireArg args[]={in(x,bytes),out(bytes),out(8)};
        if (filter) {
            args[0]={nullptr,bytes,io+stream,0,-1,true};
            args[1]={nullptr,bytes,io+streamOut,0,-1,true};
        }
        uint64_t started=transport.us();
        unsigned first=0, dsp=0;
        for (unsigned i=0;i<=ELDEN_REPLAYS;++i) {
            if (filter) {
                memcpy(dma+stream,x,bytes);
                memset(dma+streamOut,0,bytes);
                transport.publish(dma+stream,2*bytes);
            }
            if (!send(main,tensor,size,false,handle,sc,args,3) || !complete()) return false;
            const uint8_t *resultData=filter ? dma+streamOut : main.arg(1);
            uint64_t elapsed=get64(main.arg(2));
            if (elapsed>10000000) return false;
            if (i==0) {
                memcpy(y,resultData,bytes);
                uint64_t now=transport.us();
                first=unsigned(now-started);
                started=now;
            } else {
                if (memcmp(y,resultData,bytes)) return false;
                dsp+=unsigned(elapsed);
            }
        }
        transport.timing(filter,first,unsigned(transport.us()-started),dsp);
        return true;
    }
    uint32_t moduleHandle=0;
    bool open() {
        if (moduleHandle || !scratch || !dma || io>UINT32_MAX-total) return false;
        if (!create()) return false;
        if (!send(main,0x4000,kPageBytes,false,3,0x03000000,nullptr,0) || !transport.wait(main) || !listen())
            return false;
        const char uri[]="file:///libelden_mix_skel.so?elden_mix_skel_invoke&_modver=1.0&_dom=cdsp";
        const uint32_t openParams[]={sizeof uri,255};
        WireArg openArgs[]={in(openParams,8),in(uri,sizeof uri),out(8),out(255)};
        if (!send(main,0x5000,kPageBytes,false,kHandleRemotectl,0x00020200,openArgs,4) || !complete()) return false;
        moduleHandle=get32(main.arg(2));
        const uint32_t error=get32(main.arg(2)+4);
        transport.log("module",moduleHandle,error,file.reads);
        if (error) transport.loaderError(main.arg(3),255);
        if (error || moduleHandle<=4 || moduleHandle==UINT32_MAX || !file.reads) return false;
        return true;
    }
#ifdef ELDEN_HMX_ENABLED
    unsigned weights=0;
    unsigned completed=0;
    bool idle() {
        if (!moduleHandle) return false;
        if (!weights) return true;
        if (!send(main,tensor,kPageBytes,false,moduleHandle,ELDEN_GEMM_STOP_SC,nullptr,0) || !complete())
            return false;
        weights=0;
        return true;
    }
#ifdef ELDEN_SHARED_DMA
    // One full packet, at fixed IOVAs in the second descriptor. The HMX
    // routine overwrites all output tiles. No clear or staging copy per call.
    bool processShared(uint8_t *base,uint32_t &dsp) {
        static_assert(ELDEN_DMA_INPUT==3*mb && ELDEN_DMA_BYTES==4*mb);
        if (!base || !moduleHandle || io>UINT32_MAX-total-ELDEN_DMA_BYTES) return false;
        transport.publish(base,ELDEN_DMA_INPUT);
        transport.publish(base+ELDEN_DMA_INPUT,mb);
        WireArg args[]={{nullptr,ELDEN_DMA_INPUT,io+total,0,-1,true},
                        {nullptr,mb,io+total+ELDEN_DMA_INPUT,0,-1,true},out(8)};
        if (!send(main,tensor,kPageBytes,false,moduleHandle,ELDEN_PANEL_SC,args,3) || !complete()) return false;
        auto elapsed=get64(main.arg(2));
        if (elapsed>10000000) return false;
        dsp=uint32_t(elapsed);
        weights=ELDEN_PANEL_1024;
        ++completed;
        return true;
    }
#endif
    bool process(unsigned method,const void *x,void *y,uint32_t &dsp) {
        static_assert(ELDEN_GEMM_BYTES==ELDEN_MATRIX_BYTES && ELDEN_SIGNAL_BYTES==ELDEN_FILTER_BYTES);
        static_assert(ELDEN_SIGNAL_BYTES==ELDEN_GEMM_BATCH_COUNT*ELDEN_MATRIX_BYTES);
        static_assert(2*ELDEN_GEMM_BYTES<=streamOut-stream && streamOut+ELDEN_GEMM_BYTES<=shell);
        const unsigned n=eldenInputBytes(method), m=eldenOutputBytes(method);
        if (!moduleHandle || !n || !x || !y || (eldenUsesWeights(method) && weights!=eldenWeightKey(method))) return false;
        bool panel=eldenPanelSide(method)!=0;
        unsigned sc=panel ? ELDEN_PANEL_SC : method==ELDEN_MATRIX ? ELDEN_GEMM_SC :
            method==ELDEN_MATRIX_REUSE ? ELDEN_GEMM_REUSE_SC :
            method==ELDEN_MATRIX_BATCH ? ELDEN_GEMM_BATCH_SC :
            method==ELDEN_STREAM_FILTER ? ELDEN_FILTER_SC : ELDEN_MIX_TIMED_SC;
        // Data buffers are disjoint, even when a caller reuses an input.
        unsigned src=panel?wide:stream, dst=panel?wideOut:streamOut;
        // In reuse mode B stays in private, non-executable DMA memory.
        // The remote sees the complete input, never an application pointer.
        unsigned packet=panel ? 3*m : n;
        if (x!=dma+src) memcpy(dma+src,x,n);
        memset(dma+dst,0,m);
        transport.publish(dma+src,n);
        transport.publish(dma+dst,m);
        WireArg args[]={{nullptr,packet,io+src,0,-1,true},{nullptr,m,io+dst,0,-1,true},out(8)};
        if (!send(main,tensor,kPageBytes,false,moduleHandle,sc,args,3) || !complete()) return false;
        auto elapsed=get64(main.arg(2));
        if (elapsed>10000000) return false;
        dsp=uint32_t(elapsed);
        if (panel || method==ELDEN_MATRIX) weights=eldenWeightKey(method);
        if (y!=dma+dst) memcpy(y,dma+dst,m);
        ++completed;
        return true;
    }
#endif
    bool execute(const void *x,void *y,bool compare=false) {
        if (!x || !y || !open()) return false;
        auto *input=static_cast<const uint8_t *>(x);
        auto *output=static_cast<uint8_t *>(y);
        if (!compute(moduleHandle,input,output,false)) return false;
        if (compare && !compute(moduleHandle,input+ELDEN_MIX_BYTES,output+ELDEN_MIX_BYTES,true)) return false;
        return close();
    }
    bool close() {
        if (!moduleHandle) return false;
#ifdef ELDEN_HMX_ENABLED
        if (!idle()) return false;
#endif
        const uint32_t closeParams[]={moduleHandle,255};
        WireArg closeArgs[]={in(closeParams,8),out(8),out(255)};
        if (!send(main,0x6000,kPageBytes,false,kHandleRemotectl,0x01010200,closeArgs,3) || !complete()) return false;
        moduleHandle=0;
        WireArg release[]={in(&client,4)};
        return send(main,0x7000,kPageBytes,true,kHandleInit,0x01010000,release,1) && transport.wait(main);
    }
};
} // namespace elden_pd
