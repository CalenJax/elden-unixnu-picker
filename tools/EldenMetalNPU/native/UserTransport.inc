// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in CdspProbe.cpp only by the dedicated --mix diagnostic build.
// The signed system firmware remains on device. No writable disk path or
// caller-selected executable. Refuse unknown dsp_a layouts before starting a PD.
bool loadFactoryShell() {
    using namespace elden_pd;
    constexpr uint64_t lba=0x2040000/4096, blocks=(shellBytes+4095)/4096;
    uint32_t lun;
    uint64_t first,size;
    if (!native_ufs_part_find("dsp_a",&lun,&first,&size) || lun!=4 || size<lba+blocks ||
        first>UINT64_MAX-size) return false;
    auto *target=gInvokeVa+shell;
    for (unsigned i=0;i<blocks;) {
        unsigned n=blocks-i>32?32:unsigned(blocks-i);
        if (!native_ufs_part_read(lun,first+lba+i,n,target+i*4096)) return false;
        i+=n;
    }
    alignas(16) uint8_t ctx[256]={};
    uint8_t hash[32];
    SHA256_Init(ctx);
    SHA256_Update(ctx,target,shellBytes);
    SHA256_Final(hash,ctx);
    if (memcmp(hash,kShellDigest,sizeof hash)) return false;
    memset(target+shellBytes,0,blocks*4096-shellBytes);
    cleanToPoc(target,blocks*4096);
    say("verified local V79 factory shell, %u bytes",shellBytes);
    return true;
}

struct PdTransport {
    using Frame=elden_pd::Frame;
    Frame *pending[3]={};
    uint64_t deadline=0;
#ifdef ELDEN_RESIDENT_QUEUE
    uint64_t cacheUs=0,sentUs=0,replyUs=0,sleepUs=0;
    unsigned naps=0;
#endif
    void renew() {
        deadline=sm8750_adsp_now_ms()+10000;
        spinUntil=0;
#ifdef ELDEN_RESIDENT_QUEUE
        cacheUs=sentUs=replyUs=sleepUs=naps=0;
#endif
    }
    uint64_t spinUntil=0;
    unsigned completions=0;
    static bool measured(uint32_t sc) {
#ifdef ELDEN_HMX_ENABLED
        if (sc==ELDEN_PANEL_SC || sc==ELDEN_GEMM_SC || sc==ELDEN_GEMM_REUSE_SC || sc==ELDEN_GEMM_BATCH_SC) return true;
#endif
        return sc==ELDEN_MIX_TIMED_SC || sc==ELDEN_FILTER_SC;
    }
    void timing(bool filter,unsigned first,unsigned totalUs,unsigned dspUs) {
        say("pd %s first_us=%u replays=%u total_us=%u dsp_us=%u",
            filter ? "filter" : "mix",first,ELDEN_REPLAYS,totalUs,dspUs);
    }
    uint64_t us() const { return nowUs(nullptr); }
    void publish(void *data,unsigned bytes) {
#ifdef ELDEN_RESIDENT_QUEUE
        const auto start=us();
#endif
        cleanToPoc(data,bytes);
#ifdef ELDEN_RESIDENT_QUEUE
        cacheUs+=us()-start;
#endif
    }

    void loaderError(const uint8_t *message,unsigned bytes) {
        char reason[96]={};
        for (unsigned i=0;i<bytes && i+1<sizeof reason && message[i];++i)
            reason[i]=message[i]>=32 && message[i]<127 ? char(message[i]) : '?';
        say("pd loader error %s",reason);
    }
    void log(const char *label,unsigned a,unsigned b,unsigned c) {
        say("pd %s %#x %#x %u",label,a,b,c);
    }
    void receive(const uint8_t *data,uint32_t length) {
        for (auto *f:pending) if (f && length>=12 && sm8750cdsp::get64(data)==f->reply.expected) {
            f->reply.receive(data,length);
            if (f->reply.received) {
#ifdef ELDEN_RESIDENT_QUEUE
                replyUs=us();
#endif
                ++completions;
            }
            return;
        }
        log("unmatched",length>=8 ? unsigned(sm8750cdsp::get64(data)) : 0,length,0);
    }
    bool pollOnce() {
        unsigned prior=completions;
        if (sm8750_adsp_now_ms()>=deadline || !poll() || !gChannel->up) return false;
        // A bounded fast path only for actual tensor calls. The listener
        // can remain outstanding for seconds and must never busy wait.
        if (prior==completions && us()>=spinUntil) {
#ifdef ELDEN_RESIDENT_QUEUE
            auto start=us();
#endif
            IOSleep(1);
#ifdef ELDEN_RESIDENT_QUEUE
            sleepUs+=us()-start;
            ++naps;
#endif
        }
        return true;
    }
    bool start(Frame &f) {
        using namespace sm8750cdsp;
        cleanToPoc(f.ptr,f.bytes);
        for (auto &p:pending) if (!p) {
            for (;;) {
                if (sm8750_adsp_now_ms()>=deadline || !healthy() || !gChannel->up) return false;
                int rc=qcom_glink_send(&gGlink,gChannel,f.msg,kMessageBytes);
                if (rc==QcomGlinkOk) {
                    p=&f;
#ifdef ELDEN_RESIDENT_QUEUE
                    sentUs=us();
#endif
                    if (measured(get32(f.msg+20))) spinUntil=us()+2500;
                    else log("sent",get32(f.msg+16),get32(f.msg+20),get32(f.msg+4));
                    return true;
                }
                if (rc!=QcomGlinkAgain || !pollOnce()) return false;
            }
        }
        return false;
    }
    bool wait(Frame &f) {
        while (!f.reply.received) if (!pollOnce()) {
            log("timeout",sm8750cdsp::get32(f.msg+16),sm8750cdsp::get32(f.msg+20),0);
            return false;
        }
        __asm__ volatile("dsb sy" ::: "memory");
        for (auto &p:pending) if (p==&f) p=nullptr;
        if (!measured(sm8750cdsp::get32(f.msg+20)) || f.reply.result)
            log("result",sm8750cdsp::get32(f.msg+16),sm8750cdsp::get32(f.msg+20),unsigned(f.reply.result));
        return !f.reply.result;
    }
};
PdTransport *activePd;

bool runTensor(const void *x,void *y,bool compare) {
    static_assert(ELDEN_COMPARE_BYTES==ELDEN_MIX_BYTES+ELDEN_FILTER_BYTES);
    if (!x || !y || !healthy() || !loadFactoryShell()) return false;
    auto *scratch=static_cast<uint8_t *>(IOMallocZeroData(2*elden_pd::capacity));
    if (!scratch) return false;
    PdTransport transport{};
    transport.renew();
    elden_pd::Session<PdTransport> session{gInvokeVa,sm8750cdsp::smmu::kIovaBase,
        {kEldenModule,sizeof kEldenModule},scratch,transport};
    activePd=&transport;
    bool ok=session.execute(x,y,compare);
    activePd=nullptr;
    IOFreeData(scratch,2*elden_pd::capacity);
    say("pd exchange ok=%u listener calls=%u module reads=%u",unsigned(ok),session.calls,session.file.reads);
    return ok;
}
