// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Batched FP16 weights, contiguous or interleaved, possibly broadcast
// over several input planes. The last axis is a contiguous dot product.
namespace elden::compute {
struct Planes {
    unsigned rows=0,cols=0,depth=0,batches=0,repeat=0,scalar=0;
    unsigned sw=0,pw=0,sx=0,px=0;
    unsigned remote=0;
    unsigned prefix() const {return batches-remote+1;}  // one plane in common
    unsigned waves() const {return (remote+3)/4;}
    unsigned width(unsigned wave) const {return std::min(4u,remote-4*wave);}
    unsigned kind() const {return (sw==depth ? 0u : 1u) | (sx==depth ? 0u : 2u);}
};
inline bool planeLayout(const Layout &l,Span w,Span x,Span y,unsigned gx,unsigned gy,unsigned gz,Planes &p) {
    if (l.inputBatches<4 || l.inputBatches>256 || l.inputBatches!=int(gz) || l.weightBatches<1 ||
        l.weightBatches>l.inputBatches || l.repeat2<1 || l.repeat3!=1 ||
        int64_t(l.repeat2)*l.weightBatches!=l.inputBatches || (l.scalar!=2 && l.scalar!=4) ||
        l.depth<32 || l.depth>1024 || l.depth%32 || l.rows<1 || l.rows>512 ||
        l.columns<1 || l.columns>1024 || int(gx)!=(l.rows+31)/32 || int(gy)!=(l.columns+63)/64) return false;
    unsigned m=l.rows,n=l.columns,k=l.depth,b=l.inputBatches,a=l.weightBatches;
    auto dense=[&](unsigned count,unsigned planes,unsigned bytes,uint64_t row,uint64_t plane,uint64_t vol) {
        uint64_t span=k*bytes;
        return vol==count*planes*span && ((row==span && plane==span*count) ||
                                           (plane==span && row==span*planes));
    };
    uint64_t out=4ull*m*n*b;
    if (!dense(n,a,2,l.weightStride,l.weightPlane,l.weightVolume) ||
        !dense(m,b,l.scalar,l.inputStride,l.inputPlane,l.inputVolume) ||
        !w.covers(l.weightVolume) || !x.covers(l.inputVolume) || !y.covers(out) ||
        uintptr_t(w.base)%2 || uintptr_t(x.base)%l.scalar || uintptr_t(y.base)%4 ||
        !apart(w.base,l.weightVolume,x.base,l.inputVolume) || !apart(w.base,l.weightVolume,y.base,out) ||
        !apart(x.base,l.inputVolume,y.base,out) || uint64_t(m)*n*k*b < (1ull<<27)) return false;
    p={m,n,k,b,unsigned(l.repeat2),unsigned(l.scalar),unsigned(l.weightStride/2),unsigned(l.weightPlane/2),
       unsigned(l.inputStride/l.scalar),unsigned(l.inputPlane/l.scalar),0};
    return true;
}
struct PlaneCosts {
    std::atomic<int> qualified{0};
    std::atomic<unsigned> gpu{0},dsp{0},overhead{0},skip{0};
    bool assign(Planes &p) {
        if (qualified.load()<0) return false;
        double g=gpu.load(),d=dsp.load(),f=overhead.load();
        const unsigned cap=std::min(16u,p.batches);
        // Cold parallel trials use one wave. Audit covers up to four waves.
        p.remote=mode()==Mode::Parallel ? 4u : cap;
        if (!g || !d || mode()!=Mode::Parallel) return true;
        double best=g*p.batches*0.92;
        unsigned take=0;
        for (unsigned i=2;i<=cap;i++) {
            double waves=(i+3)/4;
            // The first wave overlaps the prefix. Later waves share the GPU with stores.
            double v=std::max((p.batches-i+1)*g,std::min(i,4u)*d)+(i>4 ? (i-4)*d : 0)+f*waves;
            if (v<best) {best=v;take=i;}
        }
        if (!take) return skip.fetch_add(1)%32==31;
        p.remote=take;
        return true;
    }
    void observe(const Planes &p,bool audit,unsigned gpuUs,unsigned dspUs,unsigned totalUs) {
        auto sample=[](auto &v,unsigned us) {
            unsigned old=v.load();
            v=std::clamp(old ? (3*old+us+2)/4 : us,1u,100000u);
        };
        sample(gpu,gpuUs/(audit ? p.batches : p.prefix()));
        sample(dsp,dspUs/p.remote);
        if (!audit) {
            unsigned first=dspUs*std::min(4u,p.remote)/p.remote;
            unsigned base=std::max(gpuUs,first)+dspUs-first;
            sample(overhead,totalUs>base ? (totalUs-base)/p.waves() : 0);
        }
    }
};
} // namespace elden::compute
