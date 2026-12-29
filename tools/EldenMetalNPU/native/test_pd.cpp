// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <cassert>
#include <cstdio>
#include <vector>
#include "UserPd.h"
using namespace elden_pd;

// Only tests framing. Fake replies never call the DSP or derive a tensor value.
struct Mock {
    Frame *listener=nullptr, *loader=nullptr;
    unsigned next=0, fault=0, tensors=0;
    uint8_t *large=nullptr;
#ifdef ELDEN_HMX_ENABLED
    unsigned method=0, stops=0;
    bool shared=false;
    uint8_t *published=nullptr;
#endif
    void publish(uint8_t *p,unsigned n) {
#ifdef ELDEN_HMX_ENABLED
        if (method) {
            if (!large) {
                assert(n==eldenInputBytes(method) && p[0]==99 && p[n-1]==99);
                large=p;
            } else {
                assert(n==eldenOutputBytes(method) && (shared ? (p[0]==11 && p[n-1]==11) : (!p[0] && !p[n-1])));
                assert(p==large+(shared ? 3*mb : eldenPanelSide(method) ? wideOut-wide : streamOut-stream));
                published=p;
            }
            return;
        }
#endif
        assert(n==2*ELDEN_FILTER_BYTES);
        assert(p[0]==99 && p[n/2-1]==99 && !p[n/2] && !p[n-1]);
        large=p;
    }
    uint64_t us() const {return tensors*10;}
    void timing(bool filter,unsigned first,unsigned totalUs,unsigned dspUs) {
        assert(first==10 && totalUs==160 && dspUs==(filter?80u:48u));
    }
    void loaderError(const uint8_t *,unsigned) {assert(false);}
    void log(const char *,unsigned,unsigned,unsigned) {}
    bool start(Frame &f) {
        unsigned h=get32(f.msg+16),sc=get32(f.msg+20);
        assert((f.reply.expected&15)==1 && f.bytes<=0x21000);
        if (h==1 && sc==0x04020100) {
            assert(get32(f.msg+4)==client+1001 && get32(f.msg)==0);
            assert(get32(f.arg(0))==client && get32(f.arg(0)+4)==0x1000);
            assert(get64(f.arg(1))==bus(0x40000000+extra) && get64(f.arg(1)+8)==4096);
            put64(f.arg(2),0x400000);
            f.reply.received=true;
            return true;
        }
        assert(get32(f.msg+4)==((sc==0x04020200) ? client+1000 : client));
        if (h==3 && sc==0x04020200) {
            listener=&f;
            if (next) {
                assert(get32(f.arg(0)+4)==(next==1 ? 0x14u : 0u));
                if (next==2) assert(get32(f.arg(1)+8)==ModuleFile::fd);
                if (next==3) assert(get32(f.arg(1)+8)==5 && f.arg(1)[24]==17);
            }
            return true;
        }
        if (h==0 && sc==0x20200) {loader=&f; return true;}
        if (h==1 && sc==0x07040000) {
            assert(get32(f.msg)==0 && get32(f.arg(0)+8)==shellBytes && get32(f.arg(0)+16)==8);
            assert(get64(f.arg(3))==bus(0x40000000+heap));
            if (fault==1) return false;
#ifdef ELDEN_HMX_ENABLED
        } else if (h==49 && sc==ELDEN_GEMM_STOP_SC) {
            ++stops;
        } else if (h==49 && method) {
            assert(sc==(eldenPanelSide(method) ? ELDEN_PANEL_SC : method==ELDEN_MATRIX ? ELDEN_GEMM_SC :
                       method==ELDEN_MATRIX_REUSE ? ELDEN_GEMM_REUSE_SC :
                       method==ELDEN_MATRIX_BATCH ? ELDEN_GEMM_BATCH_SC :
                       method==ELDEN_STREAM_MIX ? ELDEN_MIX_TIMED_SC : ELDEN_FILTER_SC));
            assert(large && published && f.bytes==kPageBytes);
            const bool panel=eldenPanelSide(method)!=0;
            assert(get64(f.ptr+72)==bus(0x40000000+(shared ? total : panel ? wide : stream)));
            assert(get64(f.ptr+80)==(panel ? 3*eldenOutputBytes(method) : eldenInputBytes(method)));
            assert(get64(f.ptr+88)==bus(0x40000000+(shared ? total+3*mb : panel ? wideOut : streamOut)));
            assert(get64(f.ptr+96)==eldenOutputBytes(method));
            memset(published,method,eldenOutputBytes(method));
            large=published=nullptr;
            put64(f.arg(2),fault==5 ? UINT64_MAX : 19);
            ++tensors;
#endif
        } else if (h==49 && (sc==ELDEN_MIX_TIMED_SC || sc==ELDEN_FILTER_SC)) {
            bool filter=sc==ELDEN_FILTER_SC;
            if (filter) {
                assert(large && f.bytes==kPageBytes);
                assert(get64(f.ptr)==0x40000000+stream && get64(f.ptr+16)==0x40000000+streamOut);
                assert(get64(f.ptr+72)==bus(0x40000000+stream));
                assert(get64(f.ptr+88)==bus(0x40000000+streamOut));
                assert(get64(f.ptr+96)==ELDEN_FILTER_BYTES && f.offsets[2]>=128);
            } else assert(f.bytes==frame && f.arg(0)[0]==99);
            assert(f.offsets[2]+8<=f.bytes);
            if (fault==3) return false;
            if (!filter) assert(f.arg(1)[0]==0);
            ++tensors;
            if (filter) memset(large+ELDEN_FILTER_BYTES,47,ELDEN_FILTER_BYTES);
            else memset(f.arg(1),(fault==4 && tensors==9) ? 31 : 32,ELDEN_MIX_BYTES);
            put64(f.arg(2),fault==5 ? UINT64_MAX : filter ? 5 : 3);
        } else assert((h==3 && sc==0x03000000) || (h==0 && sc==0x01010200) || (h==1 && sc==0x01010000));
        f.reply.received=true;
        return true;
    }
    bool pollOnce() {
        assert(listener && loader);
        if (next==3) {
            put32(loader->arg(2),49);
            loader->reply.received=true;
            return true;
        }
        auto *h=listener->arg(2), *p=listener->arg(3);
        unsigned cursor=0;
        auto append=[&](const void *src,unsigned size) {
            put32(p+cursor,size);
            cursor+=4;
            if (!src || !size) return;
            cursor=alignUp(cursor,8);
            memcpy(p+cursor,src,size);
            cursor+=size;
        };
        put32(h,3+next);
        put32(h+4,1);
        if (next<2) {
            put32(h+8,next ? 0x13050100 : 0x1f050100);
            const char name[]="libelden_mix_skel.so";
            const char env[]="ADSP_LIBRARY_PATH";
            const uint32_t spec[]={36,sizeof env,2,sizeof name,2};
            append(spec+next,20-4*next);
            append(env,sizeof env);
            append(";",2);
            append(name,sizeof name);
            append("r",2);
            append(nullptr,next ? 4 : 8);
            if (!next) assert(cursor==102);
        } else {
            put32(h+8,0x04010200);
            const uint32_t r[]={ModuleFile::fd,8};
            append(r,8);
            append(nullptr,8);
            append(nullptr,8);
        }
        put32(h+12,fault==2 ? capacity+1 : cursor);
        ++next;
        listener->reply.received=true;
        return true;
    }
    bool wait(Frame &f) {return f.reply.received;}
};
int main() {
    for (unsigned i=0;i<total;i+=kPageBytes) {
        auto flags=attributes(i,xn|3u);
        if (i>=shell && i<shell+0xfd000) assert(flags==(readOnly|3));
        else if (i>=heap && i<extra) assert(flags==3);
        else assert(flags==(xn|3));
    }
    std::vector<uint8_t> dma(total), scratch(2*capacity), x(ELDEN_MIX_BYTES,99), y(ELDEN_MIX_BYTES);
    const uint8_t image[]={17,18,19,20,21};
    {
        ModuleFile file{image,sizeof image};
        uint8_t name[]="libelden_mix_skel.so", badName[]="other.so", mode[]="rb", write[]="wb";
        Request req{};
        req.in[3]={badName,sizeof badName};
        req.in[4]={mode,sizeof mode};
        req.out[0]={scratch.data(),4};
        assert(file.serve(1,0x13050100,req) && !file.opened);
        req.in[3]={name,sizeof name};
        req.in[4]={write,sizeof write};
        assert(file.serve(1,0x13050100,req) && !file.opened);
        req.in[4]={mode,sizeof mode};
        assert(!file.serve(1,0x13050100,req) && file.opened);
        assert(file.serve(1,0x13050100,req));
        uint32_t seek[]={ModuleFile::fd,0xffffffff,0};
        req.in[0]={reinterpret_cast<uint8_t *>(seek),sizeof seek};
        assert(file.serve(1,0x09010000,req) && file.pos==0);
        seek[2]=2;
        assert(!file.serve(1,0x09010000,req) && file.pos==4);
        assert(!file.serve(1,0x03010000,req) && !file.opened);
        uint8_t invalid[8]={255,255,255,255};
        assert(!req.parse(0x10000,invalid,8,scratch.data()));
        assert(!req.parse(0x100,invalid,8,scratch.data()));
        assert(!req.parse(0x10100,invalid,3,scratch.data()));
        assert(!req.parse(0x60100,invalid,8,scratch.data()));
    }
    for (unsigned i=0;i<6;++i) {
        Mock m{};
        m.fault=i;
        Session<Mock> pd{dma.data(),0x40000000,{image,sizeof image},scratch.data(),m};
        y[0]=0;
        assert(pd.execute(x.data(),y.data())==(i==0));
        if (!i) assert(y[0]==32 && m.tensors==17);
        if (i==4) assert(m.tensors==9);
    }
    x.resize(ELDEN_COMPARE_BYTES,99);
    y.resize(ELDEN_COMPARE_BYTES);
    Mock m{};
    Session<Mock> pd{dma.data(),0x40000000,{image,sizeof image},scratch.data(),m};
    uint64_t release[]={0x400000,8192};
    Request unmap{};
    unmap.in[0]={reinterpret_cast<uint8_t *>(release),sizeof release};
    uint64_t pageInfo[4]={0,0,0,4096}, mapped[2]={};
    Request map{};
    map.in[0]={reinterpret_cast<uint8_t *>(pageInfo),sizeof pageInfo};
    map.out[0]={reinterpret_cast<uint8_t *>(mapped),sizeof mapped};
    assert(!pd.addPages(map));
    pageInfo[1]=0x1000;
    pageInfo[3]=loanEnd-extra+1;
    assert(!pd.addPages(map) && !pd.used);
    pageInfo[3]=4095;
    assert(pd.addPages(map) && pd.used==4096 && mapped[1]==0x400000);
    assert(!pd.retirePages(unmap));
    release[1]=4096;
    assert(pd.retirePages(unmap) && pd.used==4096);
    assert(!pd.retirePages(unmap));
    assert(pd.execute(x.data(),y.data(),true) && m.tensors==34);
    assert(y[ELDEN_MIX_BYTES-1]==32 && y[ELDEN_MIX_BYTES]==47 && y.back()==47);
#ifdef ELDEN_HMX_ENABLED
    // Both packings must be permutations of the full 128 KiB operand.
    // Validate the tile order and row pairing independently of elden_tile().
    for (bool weight:{false,true}) {
        std::vector<unsigned char> seen(ELDEN_MATRIX_VALUES);
        for (unsigned r=0;r<ELDEN_SIDE;++r) for (unsigned c=0;c<ELDEN_SIDE;++c) {
            unsigned slot=elden_tile(r,c,weight);
            assert(slot<seen.size() && !seen[slot]);
            seen[slot]=1;
            unsigned block=slot/1024, local=slot%1024;
            assert(block/8==(weight?c:r)/32 && block%8==(weight?r:c)/32);
            assert((local/64)*2+local%2==r%32 && local%64/2==c%32);
        }
    }
    {
        Mock wideChannel{};
        Session<Mock> v{dma.data(),0x40000000,{image,sizeof image},scratch.data(),wideChannel};
        uint32_t elapsed=0;
        assert(v.open());
        std::vector<uint8_t> src(3*ELDEN_PANEL_MAX,99), dst(ELDEN_PANEL_MAX+1);
        for (unsigned method:{10u,12u,14u}) {
            const auto bytes=eldenOutputBytes(method);
            assert(!v.process(method+1,src.data(),dst.data(),elapsed));
            wideChannel.method=method;
            dst[bytes]=21;
            assert(v.process(method,src.data(),dst.data(),elapsed));
            assert(dst[bytes-1]==method && dst[bytes]==21 && dma[wide+3*bytes-1]==99);
            assert(!v.process(ELDEN_MATRIX_REUSE,src.data(),dst.data(),elapsed));
            assert(!v.process(method==10 ? 13 : 11,src.data(),dst.data(),elapsed));
            wideChannel.method=method+1;
            assert(v.process(method+1,src.data(),dst.data(),elapsed));
            assert(dst[bytes-1]==method+1 && dst[bytes]==21 && dma[wide+3*bytes-1]==99);
            assert(v.idle() && !v.process(method+1,src.data(),dst.data(),elapsed));
        }
#ifdef ELDEN_SHARED_DMA
        wideChannel.shared=true;
        wideChannel.method=ELDEN_PANEL_1024;
        std::vector<uint8_t> mapped(ELDEN_DMA_BYTES+2,99);
        std::fill(mapped.begin()+1+ELDEN_DMA_INPUT,mapped.end()-1,11);
        assert(!v.processShared(nullptr,elapsed) && v.processShared(mapped.data()+1,elapsed));
        assert(mapped[0]==99 && mapped[ELDEN_DMA_INPUT]==99 && mapped.back()==99);
        for (unsigned i=ELDEN_DMA_INPUT+1;i<mapped.size()-1;i++) assert(mapped[i]==ELDEN_PANEL_1024);
        assert(elapsed==19 && v.idle());
        puts("PASS fixed DMA IOVAs, no output clear, canaries and idle");
#endif
        assert(!eldenInputBytes(16) && !eldenInputBytes(~0u) && v.close());
    }
    Mock channel{};
    Session<Mock> s{dma.data(),0x40000000,{image,sizeof image},scratch.data(),channel};
    uint32_t us=0;
    assert(!s.process(ELDEN_MATRIX,x.data(),y.data(),us));
    assert(s.open() && !s.open());
    assert(!s.process(ELDEN_MATRIX_BATCH,x.data(),y.data(),us));
    assert(!s.process(ELDEN_MATRIX_REUSE,x.data(),y.data(),us));
    assert(!s.process(0,x.data(),y.data(),us));
    assert(!s.process(ELDEN_MATRIX,nullptr,y.data(),us));
    for (auto method:{ELDEN_MATRIX,ELDEN_MATRIX_REUSE,ELDEN_MATRIX_BATCH,ELDEN_STREAM_MIX,ELDEN_STREAM_FILTER,ELDEN_MATRIX}) {
        channel.method=method;
        auto n=eldenOutputBytes(method);
        y[n]=23;
        assert(s.process(method,x.data(),y.data(),us));
        assert(y.front()==method && y[n-1]==method && y[n]==23 && us==19);
    }
    assert(!eldenInputBytes(ELDEN_MATRIX_IDLE) && !eldenOutputBytes(ELDEN_MATRIX_IDLE));
    assert(s.idle() && s.idle() && channel.stops==1 && !s.weights);
    assert(!s.process(ELDEN_MATRIX_REUSE,x.data(),y.data(),us));
    assert(!s.process(ELDEN_MATRIX_BATCH,x.data(),y.data(),us));
    assert(s.process(ELDEN_MATRIX,x.data(),y.data(),us) && s.weights);
    channel.fault=5;
    y[0]=23;
    assert(!s.process(ELDEN_MATRIX,x.data(),y.data(),us) && y[0]==23 && s.completed==7);
    assert(s.close() && !s.weights && !s.close() && !s.idle() && channel.stops==2);
    assert(!s.process(ELDEN_MATRIX_REUSE,x.data(),y.data(),us));
    puts("PASS streaming PD, weight reuse, matrix and vector sizes, invalid timer, resource teardown");
#endif
    puts("PASS synthetic PD, bounded module, two tensor shapes, timers, replay checks, failure paths");
}
