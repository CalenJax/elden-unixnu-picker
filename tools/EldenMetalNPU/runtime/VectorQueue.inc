// SPDX-License-Identifier: BSD-2-Clause-Patent
// Called in submission order. Never replace a vector before comparing all
// candidate rows with a completed original grid on the same input.
template<class Submit>
bool runVector(const Segment &s,bool probe,adreno::Device *gpu,adreno::Queue *queue,Submit submit) {
    auto &dma=elden::queueSession();
    if (busy.test_and_set(std::memory_order_acquire)) return false;
    Guard guard;
    ++generation;
    const auto &v=s.vector;
    auto &cost=*v.decision;
    if (!dma.queued || !dma.shared || disabled || !v.prefix || !v.output || !v.checked.contents) return false;
    const unsigned choice=cost.choice(v.depth,v.rows);
    if (probe) {
        uint64_t ticks[3];
        memcpy(ticks,s.comparison.stamps,sizeof ticks);
        if (ticks[2]<=ticks[1]) return false;
        cost.gpuUs=unsigned(micros(adreno::hostTime(gpu,ticks[2])-adreno::hostTime(gpu,ticks[1])));
        cost.wallUs[0]=cost.wallUs[1]=0;
    } else if (!choice) return false;
    auto wait=[&](uint64_t f) {
        return f && adreno::wait(gpu,queue,f,UINT64_MAX) && !adreno::lost(gpu) && !adreno::newestFault(queue);
    };
    uint64_t last=0;
    auto reject=[&]() {
        if (last) (void)wait(last);
        cost.selection.store(0,std::memory_order_release);
        (void)dma.drain();
        return false;
    };
    for (unsigned h=0;h<2;h++) {
        if ((!probe && choice!=h+1) || !v.prepare[h] || !v.join[h]) continue;
        const uint64_t start=mach_absolute_time();
        if (!dma.begin(1) || !wait(submit(v.prepare[h]))) return reject();
        const uint64_t prepared=mach_absolute_time();
        uint64_t stats[ELDEN_QFIELDS]{};
        auto plan=h ? eldenTilePlan(1,v.count/32,v.depth/32) : v.plan;
        if (!dma.post(0,plan)) return reject();
        // The GPU concurrently owns the prefix plus a guard stripe.
        last=submit(v.prefix);
        if (!last || !dma.pop(stats) || !wait(last)) return reject();
        last=0;
        const uint64_t served=mach_absolute_time();
        if (!wait(submit(v.join[h]))) return reject();
        double error=0,norm=0,peak=0;
        unsigned n=probe ? v.count : 32;
        auto *y=static_cast<const float *>(v.checked.contents);
        for (unsigned j=0;j<n;j++) {
            double ref=v.output[v.first+j],d=ref-y[j];
            error+=d*d;norm+=ref*ref;peak=std::max(peak,std::abs(d));
        }
        const double rms=std::sqrt(error/std::max(1.e-30,norm));
        bool valid=std::isfinite(norm) && norm>0 && std::isfinite(rms) && rms<=0.00002 &&
                   peak<=0.0002*std::sqrt(norm/n)+0.00002;
        if (!probe) for (unsigned j=n;j<v.count;j++) valid&=std::isfinite(v.output[v.first+j]);
        const auto end=mach_absolute_time();
        auto us=unsigned(micros(end-start));
        elden::VectorReport report{};
        report.request.method=h;
        report.gpu=cost.gpuUs;
        report.prepare=unsigned(micros(prepared-start));
        report.service=unsigned(micros(served-prepared));
        report.store=unsigned(micros(end-served));
        report.total=us;
        report.ppm=std::isfinite(rms) ? unsigned(std::min(1.e9,rms*1.e6+0.5)) : UINT32_MAX;
        report.valid=valid;
        report.adopted=!probe && valid;
        if (!elden::transfer(dma.channel.stream(),&report,sizeof report,true)) return reject();
        if (valid) {
            unsigned observed=unsigned(micros(mach_absolute_time()-start));
            cost.wallUs[h]=probe ? observed : unsigned((3ull*cost.wallUs[h]+observed+2)/4);
        } else cost.wallUs[h]=0;
        if (!probe) {
            cost.publish(v.depth,v.rows);
            return valid;
        }
    }
    cost.publish(v.depth,v.rows);
    return false;
}
