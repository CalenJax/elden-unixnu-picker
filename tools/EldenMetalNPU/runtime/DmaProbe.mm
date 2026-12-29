// SPDX-License-Identifier: BSD-2-Clause-Patent
// The host never writes the payload. GPU creates both HMX operands and
// verifies the entire HMX result in place before returning the error count.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "Dma.h"
#include <cstring>
#include <chrono>
#include <initializer_list>
using namespace elden;
static NSString *source=@R"msl(
#include <metal_stdlib>
using namespace metal;
kernel void generate(device half *panel [[buffer(0)]],constant uint &seed [[buffer(1)]],
                     uint i [[thread_position_in_grid]]) {
    uint block=i/1024, a=block/32, b=block%32;
    uint r=i%1024/64*2+i%2, c=i%64/2;
    if (i<524288) panel[i]=half(int((32*a+r+seed+3*(32*b+c))%31)-4);
    else panel[i]=half((32*b+r)==((32*(a-16)+c+seed)%1024) ? 1 : 0);
}
kernel void consume(device const half *panel [[buffer(0)]],constant uint &seed [[buffer(1)]],
                    device atomic_uint *bad [[buffer(2)]],uint i [[thread_position_in_grid]]) {
    uint row=i/32768*32+i%1024/64*2+i%2;
    uint col=i/1024%32*32+i%64/2;
    uint k=(col+seed)%1024;
    if (panel[1572864+i]!=half(int((row+seed+3*k)%31)-4)) atomic_fetch_add_explicit(bad,1,memory_order_relaxed);
}
)msl";
int main(int argc,char **argv) {
    @autoreleasepool {
        Dma d;
        if (!d.open()) return 2;
        if (argc==2 && !strcmp(argv[1],"stop")) {
            uint64_t n=0;
            if (Dma::command(d.client,ELDEN_DMA_STOP,n)) return 3;
            printf("closed after %llu\n",(unsigned long long)n);
            return 0;
        }
        auto *raw=reinterpret_cast<uint8_t *>(d.address);
        for (unsigned i=0;i<d.length;++i) if (raw[i]) return 4;
        Dma other;
        if (other.open()) return 5;
        mach_vm_address_t addr=0;
        mach_vm_size_t size=0;
        if (!IOConnectMapMemory64(d.client,ELDEN_DMA_MEMORY+1,mach_task_self(),&addr,&size,kIOMapAnywhere)) return 6;
        uint32_t count=1;
        uint64_t v=0,extra=0;
        if (!IOConnectCallScalarMethod(d.client,ELDEN_DMA_EXEC,&extra,1,&v,&count)) return 7;
        puts("PASS clean mapping, exclusive, invalid type and malformed submit rejected");
        auto gpu=MTLCreateSystemDefaultDevice();
        auto panel=[gpu newBufferWithBytesNoCopy:raw length:d.length options:MTLResourceStorageModeShared deallocator:nil];
        if (!panel || panel.contents!=raw) {puts("GPU import failed"); return 8;}
        auto status=[gpu newBufferWithLength:4 options:MTLResourceStorageModeShared];
        auto queue=[gpu newCommandQueue];
        NSError *err=nil;
        auto lib=[gpu newLibraryWithSource:source options:nil error:&err];
        if (!lib) {fprintf(stderr,"%s\n",err.localizedDescription.UTF8String); return 9;}
        auto gen=[gpu newComputePipelineStateWithFunction:[lib newFunctionWithName:@"generate"] error:&err];
        auto read=[gpu newComputePipelineStateWithFunction:[lib newFunctionWithName:@"consume"] error:&err];
        if (!gen || !read || !queue || !status) return 10;
        auto launch=[&](bool write,unsigned seed,unsigned slot) {
                auto cb=[queue commandBuffer];
                auto enc=[cb computeCommandEncoder];
                [enc setComputePipelineState:write?gen:read];
                [enc setBuffer:panel offset:slot*ELDEN_DMA_BYTES atIndex:0];
                [enc setBytes:&seed length:4 atIndex:1];
                if (!write) [enc setBuffer:status offset:0 atIndex:2];
                [enc dispatchThreadgroups:MTLSizeMake((write?3:1)*4096,1,1) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
                [enc endEncoding]; [cb commit]; [cb waitUntilCompleted];
                return cb.status==MTLCommandBufferStatusCompleted;
            };
        using Clock=std::chrono::steady_clock;
        auto show=[&](const char *kind,unsigned slot,const uint64_t *v,Clock::time_point start) {
            auto us=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
            printf("%s %u %.1f",kind,slot,us);
            for (unsigned j=0;j<ELDEN_QFIELDS;j++) printf(" %llu",(unsigned long long)v[j]);
            puts("");
        };
        unsigned control=d.queued ? ELDEN_QSLOTS-1 : 0;
        for (unsigned seed=1;seed<=(d.queued ? 20 : 4);seed++) {
            *static_cast<unsigned *>(status.contents)=0;
            if (!launch(true,seed,control)) return 11;
            auto start=Clock::now();
            if (!d.run()) return 11;
            if (d.queued) {
                uint64_t v[ELDEN_QFIELDS]={};
                if (!d.stats(ELDEN_QPROFILE,v) || v[0]!=d.serial) return 13;
                show("PROFILE",control,v,start);
            }
            if (!launch(false,seed,control)) return 11;
            auto errors=*static_cast<unsigned *>(status.contents);
            printf("GPU-HMX-GPU seq=%llu checked=524288 errors=%u\n",(unsigned long long)d.serial,errors);
            if (errors) return 12;
        }
        if (d.queued) {
            uint64_t v[ELDEN_QFIELDS]={};
            if (d.stats(ELDEN_QWAIT,v)) return 14;
            for (unsigned round=0;round<16;round++) {
                unsigned count=round<8 ? 1 : ELDEN_QSLOTS;
                Clock::time_point starts[ELDEN_QSLOTS];
                *static_cast<unsigned *>(status.contents)=0;
                for (unsigned j=0;j<count;j++) {
                    if (!launch(true,round*4+j+1,j)) return 15;
                    starts[j]=Clock::now();
                    if (!d.push(j)) return 16;
                    uint64_t extra=0;
                    if (!Dma::command(d.client,ELDEN_QPUSH+j,extra)) return 17;
                }
                for (unsigned j=0;j<count;j++) {
                    if (!d.pop(v)) return 18;
                    show("RING",j,v,starts[j]);
                    if (!launch(false,round*4+j+1,j)) return 19;
                }
                auto errors=*static_cast<unsigned *>(status.contents);
                printf("QUEUE round=%u slots=%u checked=%u errors=%u\n",round,count,524288*count,errors);
                if (errors) return 20;
                if (round==4 && !d.drain()) return 21;
            }
            if (!d.drain()) return 22;
        }
        panel=nil;
    }
}
