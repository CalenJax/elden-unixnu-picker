// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the single-lease CDSP transport. The DSP can observe
// commands, never process pointers. Only completion retires a slot.
struct ResidentRing {
    static constexpr unsigned request=0xc0000,reply=request+4096;
    static_assert(request>elden_pd::auxiliary+4096 && reply+4096<=elden_pd::stream);
    static_assert(ELDEN_QOFFSET>=elden_pd::loanEnd && ELDEN_QBYTES+ELDEN_QOFFSET==32*elden_pd::mb);
    unsigned posted=0,retired=0,busy=0,slot[ELDEN_QSLOTS]={};
    uint64_t since[ELDEN_QSLOTS]={},last[ELDEN_QFIELDS]={},latest=0;
    bool active=false;
    unsigned operation[ELDEN_QSLOTS]={},vectors=0;
    void profile(uint64_t start,uint32_t dsp) {
        auto &t=residentTransport;
        const auto end=t.us();
        last[0]=resident.completed;last[1]=end-start;last[2]=t.cacheUs;
        last[3]=t.sentUs-start;last[4]=t.replyUs-t.sentUs;last[5]=end-t.replyUs;
        last[6]=t.sleepUs;last[7]=t.naps;last[8]=dsp;last[9]=0;
    }
    bool readProfile(uint64_t *out) {
        if (!last[0] || last[0]!=resident.completed) return false;
        memcpy(out,last,sizeof last);
        return true;
    }
    bool open() {
        using namespace elden_pd;
        if (active || busy || !resident.moduleHandle) return false;
#ifndef ELDEN_NPU_RELEASE
        if (!panelBytes) return false;
#endif
        memset(gInvokeVa+request,0,8192);
        cleanToPoc(gInvokeVa+request,8192);
        WireArg a[10]{};
        for (unsigned j=0;j<ELDEN_QSLOTS;j++) {
            uint32_t src=resident.io+ELDEN_QOFFSET+j*ELDEN_DMA_BYTES;
            a[j]={nullptr,ELDEN_DMA_INPUT,src,0,-1,true};
            a[j+5]={nullptr,ELDEN_DMA_BYTES-ELDEN_DMA_INPUT,src+ELDEN_DMA_INPUT,0,-1,true};
        }
        a[4]={nullptr,4096,resident.io+request,0,-1,true};
        a[9]={nullptr,4096,resident.io+reply,0,-1,true};
        residentTransport.renew();
        if (!resident.send(resident.main,tensor,kPageBytes,false,resident.moduleHandle,ELDEN_QUEUE_SC,a,10)) return false;
        posted=retired=0;
        active=true;
        return true;
    }
    void issue(unsigned tag,unsigned which,unsigned plan=ELDEN_QFULL) {
        auto *p=reinterpret_cast<volatile uint32_t *>(gInvokeVa+request+128*((tag-1)%ELDEN_QSLOTS));
        p[2]=plan;
        p[1]=which;
        __asm__ volatile("dsb sy" ::: "memory");
        p[0]=tag;
        cleanToPoc(const_cast<uint32_t *>(p),128);
    }
    bool close() {
        if (!active) return true;
        // A full ring cannot be overwritten, even to send a stop. Its
        // consumer exits after the bounded idle period in that case.
        if (posted-retired<ELDEN_QSLOTS) issue(posted+1,ELDEN_QSLOTS);
        residentTransport.renew();
        bool ok=resident.complete();
        active=false;
        busy=posted=retired=0;
        resident.weights=ELDEN_PANEL_1024;
        return ok;
    }
    bool submit(unsigned id,uint64_t *out,unsigned plan=ELDEN_QFULL) {
        if (plan>65535 && (!eldenVectorValid(plan) || id || busy)) return false;
        if ((plan&ELDEN_QSAME_W) && id) return false;
        if (id>=ELDEN_QSLOTS || busy&(1u<<id) || posted-retired>=ELDEN_QSLOTS || posted>=0x7ffffffdu) return false;
        if (!busy && active && residentTransport.us()-latest>140000 && !close()) return false;
        if (!active && !open()) return false;
        unsigned j=posted%ELDEN_QSLOTS;
        operation[j]=plan;
        busy|=1u<<id;
        slot[j]=id;
        since[j]=latest=residentTransport.us();
        issue(++posted,id,plan);
        *out=uint64_t(resident.completed)+(posted-retired);
        return true;
    }
    bool take(uint64_t *out) {
        if (!active || retired>=posted) return false;
        const unsigned j=retired%ELDEN_QSLOTS, id=slot[j];
        const uint64_t start=residentTransport.us();
        auto *p=reinterpret_cast<volatile uint32_t *>(gInvokeVa+reply+128*j);
        residentTransport.renew();
        residentTransport.spinUntil=start+2600;
        unsigned polls=0;
        for (;;) {
            cleanToPoc(const_cast<uint32_t *>(p),128);
            if (p[0]==retired+1) break;
            if (resident.main.reply.received || !residentTransport.pollOnce()) return false;
            ++polls;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if (p[1]!=id || !p[2] || p[2]>10000000 || p[4]<p[2]) return false;
        auto f=sm8750cdsp::smmu::readFault(gSmmuPlan,smmuRead);
        if (gError || !healthy() || (f.fsr & sm8750cdsp::smmu::kFsrFaults) || f.gfsr) return false;
        const uint64_t finish=residentTransport.us(), elapsed=finish-since[j];
        ++resident.completed;
        residentTime+=elapsed;
        residentDsp+=p[2];
        out[0]=resident.completed;out[1]=elapsed;out[2]=finish-start;
        out[3]=residentTransport.sleepUs;out[4]=p[2];out[5]=p[3];out[6]=p[4];out[7]=p[5];
        out[8]=p[6];out[9]=p[7];
        if (eldenVectorValid(operation[j]) && (++vectors<=8 || !(vectors%64)))
            say("HVX vector seq=%u rows=%u depth=%u elapsed_us=%llu dsp_us=%u",
                resident.completed,eldenGroups(operation[j])*32,eldenBlocks(operation[j])*32,(unsigned long long)elapsed,p[2]);
        if (retired<2 || !(resident.completed%64))
            say("queue seq=%u slot=%u batch=%u elapsed_us=%llu wait_us=%llu polls=%u dsp_us=%u",
                resident.completed,id,posted-retired,(unsigned long long)elapsed,(unsigned long long)(finish-start),polls,p[2]);
        ++retired;
        busy&=~(1u<<id);
        return true;
    }
};
ResidentRing ring{};
