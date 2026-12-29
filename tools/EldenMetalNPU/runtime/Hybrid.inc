// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included from Submissions.mm, after the recording and device definitions.
#include "Transport.h"
#include "Dma.h"
#include <new>
#include <mach/mach_time.h>
#include <cstdio>

namespace elden::compute {
static_assert(sizeof(Scratch::input)==1024u*1024u);
inline uint64_t micros(uint64_t ticks) {
    mach_timebase_info_data_t b{};
    mach_timebase_info(&b);
    return ticks/b.denom*b.numer/1000;
}
struct Worker {
    Client channel;
    Dma &dma=elden::dmaSession();
    Packet *mapped=nullptr;
    bool disabled=false;
    uint32_t sequence() const {return mapped ? uint32_t(dma.serial) : channel.last.serial;}
    Scratch *scratch=nullptr;
    pid_t owner=0;
    ~Worker() {
        if (scratch) {
            auto bytes=reinterpret_cast<volatile unsigned char *>(scratch);
            for (size_t i=0;i<sizeof(Scratch);i++) bytes[i]=0;
            free(scratch);
        }
    }
    bool ready() {
        if (disabled || (owner && owner!=getpid())) return false;
        if (!channel.stillConnected()) channel.reset();
        owner=getpid();
        if (!scratch) scratch=static_cast<Scratch *>(malloc(sizeof(Scratch)));
        if (!scratch) return false;
#ifdef ELDEN_SIMDGROUP_TRIAL
        if (dmaRequested()) {
            if (!mapped) {
                static_assert(sizeof(Packet)==ELDEN_DMA_BYTES);
                if (!dma.open() || dma.queued) {disabled=true; return false;}
                mapped=new(reinterpret_cast<void *>(dma.address)) Packet;
            }
            return true;
        }
#endif
        return channel.connectLocal(120000);
    }
};

// Up to two independent GPU dispatches may follow the prefix. All inputs
// must be ready before packing, and all consumers wait for publication.
inline bool worthTrying(const Segment &s,unsigned following) {
    const auto &p=s.product;
    const int state=p.qualification->load();
    if (state<0) return false;
    const bool use=!state || mode()!=Mode::Parallel || s.balance->select(p,following);
#if ELDEN_UNIFIED_TRACE
    const auto c=s.balance->readCosts();
    fprintf(stderr,"SCHED %u %u %u %u %llu %llu %u %d\n",p.rows,p.columns,p.depth,following,
            uint64_t(c.duration(p,p.columns+following)),uint64_t(c.remote(p)),
            use && state && mode()!=Mode::Audit ? p.columns-p.gpuColumns : 0,use);
#endif
    return use;
}
template<class Submit,class Convert>
bool split(const Segment &s,unsigned following,adreno::Device *gpu,adreno::Queue *queue,uint64_t before,Submit submit,Convert convert) {
    const auto &p=s.product;
    int state=p.qualification->load();
    if (state<0 || adreno::lost(gpu) || adreno::newestFault(queue)) return false;
    static std::atomic_flag inUse=ATOMIC_FLAG_INIT;
    if (inUse.test_and_set(std::memory_order_acquire)) return false;
    struct Guard { ~Guard(){ inUse.clear(std::memory_order_release); } } guard;
    static Worker worker;
    if (!worker.ready()) return false;
    const bool audit=!state || mode()==Mode::Audit;
    const bool metal=worker.mapped && s.pack && s.store;
    if (metal && !(before=convert(s.pack))) return true;
    uint64_t submitted=mach_absolute_time();
    const auto fence=submit(audit?s.commands:s.prefix);
    if (!fence) return true; // submission failure belongs to the command buffer
    auto join=[&] {
        return adreno::wait(gpu,queue,fence,UINT64_MAX) && !adreno::lost(gpu) && !adreno::newestFault(queue);
    };
    if (mode()==Mode::Serial && !join()) return true;
    // Queue the GPU grids before sleeping on their producers. The GPU
    // already orders the jobs, and the CPU reads only after this fence.
    if (!adreno::wait(gpu,queue,before,UINT64_MAX) || adreno::lost(gpu) || adreno::newestFault(queue)) {
        (void)join();
        return audit;
    }
    uint64_t inputs=mach_absolute_time();
    Scratch &b=*worker.scratch;
    Packet &packet=worker.mapped ? *worker.mapped : static_cast<Packet &>(b);
    uint64_t start[4]={},stop[4]={};
    unsigned count=0,io=0;
    bool ok=true;
    const bool direct=p.depth<=tile;
    for (unsigned k=0;k<p.depth;k+=tile) {
        if (!metal && !packet.pack(p,k)) {ok=false; break;}
        start[count]=mach_absolute_time();
        if (worker.mapped) {
            if (!worker.dma.run()) {worker.disabled=true; ok=false; break;}
        } else if (!worker.channel.run(ELDEN_PANEL_1024,&packet,packet.output)) {ok=false; break;}
        stop[count]=mach_absolute_time();
        io+=worker.mapped ? micros(stop[count]-start[count]) : worker.channel.last.us;
        ++count;
        if (!(direct ? packet.finitePanel() : b.collect(p,k!=0,worker.mapped))) {ok=false; break;}
    }
    const uint64_t ready=mach_absolute_time();
    if (!join()) return true;
    uint64_t done=mach_absolute_time();
    double rel=0,peak=0;
    if (ok) {
        ok=b.compare(p,audit,rel,peak,direct,worker.mapped);
        if (!ok) *p.qualification=-1;
        else if (audit) *p.qualification=1;
        else if (metal) {
            // The next producer may be on a different command queue.
            // Retain the lease until the GPU has consumed this output.
            auto stamp=convert(s.store);
            if (!stamp || !adreno::wait(gpu,queue,stamp,UINT64_MAX) ||
                adreno::lost(gpu) || adreno::newestFault(queue)) return true;
        } else if (direct) packet.direct(p);
        else b.publish(p);
    }
    const uint64_t published=mach_absolute_time();
    uint64_t t[2];
    memcpy(t,s.stamps.contents,sizeof t);
    uint64_t a=adreno::hostTime(gpu,t[0]), z=adreno::hostTime(gpu,t[1]);
    const bool valid=submitted<=a && a<z && z<=done;
    uint64_t packTicks=0, storeTicks=0;
    if (metal && ok) {
        uint64_t ticks[4]={};
        memcpy(ticks,s.conversion.contents,audit ? 16 : 32);
        auto duration=[&](uint64_t from,uint64_t to) {
            return to>from ? adreno::hostTime(gpu,to)-adreno::hostTime(gpu,from) : uint64_t(0);
        };
        packTicks=duration(ticks[0],ticks[1]);
        storeTicks=duration(ticks[2],ticks[3]);
#if ELDEN_UNIFIED_TRACE
        fprintf(stderr,"ALIAS %u %llu %llu\n",worker.sequence(),micros(packTicks),micros(storeTicks));
#endif
    }
    if (ok && valid && mode()==Mode::Parallel) {
        // Exclude the producer wait and overlap. Include launch lag, pack,
        // RPC, validation and output conversion in the HMX cost.
        uint64_t host=ready-inputs+(inputs>a ? inputs-a : 0)+
            (metal ? packTicks+storeTicks : published-done);
        s.balance->sample(p,audit?p.columns:p.gpuColumns,micros(z-a),micros(host));
    }
#if ELDEN_UNIFIED_TRACE
    fprintf(stderr,"RANGE %u %u %llu %llu %llu %llu\n",worker.sequence(),following,micros(inputs),
            micros(start[0]),micros(ready),micros(published));
    unsigned inside=0;
    for (unsigned r=0;r<count;++r)
        inside+=valid && a<start[r] && stop[r]<z;
    fprintf(stderr,"UNIFIED %u %u %u %u %d %d %u %u %u %u %llu %llu %llu %llu %llu %llu %.8g %.8g\n",
            p.rows,p.columns,p.depth,p.gpuColumns,audit,ok,count,worker.sequence(),inside,io,
            micros(submitted),micros(a),micros(z),micros(start[0]),micros(count?stop[count-1]:0),micros(done),rel,peak);
#else
    (void)published; (void)following; (void)done; (void)start; (void)stop; (void)io;
#endif
    return audit || ok;
}
} // namespace elden::compute

#if defined(ELDEN_SIMDGROUP_TRIAL) || defined(ELDEN_NPU_RELEASE)
#include "Queue.inc"
#endif
