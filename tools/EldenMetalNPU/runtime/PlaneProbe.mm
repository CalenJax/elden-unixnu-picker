// SPDX-License-Identifier: BSD-2-Clause-Patent
// Independent client. Odd dimensions, broadcast weights, strided planes,
// changing contents and a deliberate semantic mismatch in the third pass.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "Unified.h"
using namespace elden::compute;
static NSString *source=@R"metal(
#include <metal_stdlib>
using namespace metal;
struct Shape {
    int k, groups;
    ulong sw,pw,vw;
    int planes,pad;
    ulong bytes,sx,px,vx;
    int n,m;
    short repeat,volume;
    uint tail;
};
kernel void correlate(constant Shape &a [[buffer(0)]],
                      device const half *w [[buffer(1)]],
                      device const float *x [[buffer(2)]],
                      device float *out [[buffer(3)]],
                      threadgroup float *temp [[threadgroup(0)]],
                      uint3 g [[threadgroup_position_in_grid]],
                      uint t [[thread_index_in_threadgroup]]) {
    for (uint i=t;i<2048;i+=128) {
        uint r=g.x*32+i/64,c=g.y*64+i%64;
        float v=0;
        if (r<uint(a.m) && c<uint(a.n)) {
            uint xi=(r*a.sx+g.z*a.px)/4,wi=(c*a.sw+g.z/a.repeat*a.pw)/2;
            for (int h=0;h<a.k;h++) v+=x[xi+h]*float(w[wi+h]);
        }
        temp[i]=v;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint i=t;i<2048;i+=128) {
        uint r=g.x*32+i/64,c=g.y*64+i%64;
        if (r<uint(a.m) && c<uint(a.n))
            out[(g.z*a.m+r)*a.n+c]=temp[i]+(x[0]<0 ? 8.f : 0.f);
    }
}
)metal";

int main() {
    @autoreleasepool {
        constexpr unsigned m=285,n=389,k=160,b=10,a=5;
        Layout l={k,a,k*a*2,k*2,n*k*a*2,b,0,4,k*b*4,k*4,m*k*b*4,n,m,b/a,1,0};
        auto gpu=MTLCreateSystemDefaultDevice();
        NSError *error=nil;
        auto lib=[gpu newLibraryWithSource:source options:nil error:&error];
        auto pipe=[gpu newComputePipelineStateWithFunction:[lib newFunctionWithName:@"correlate"] error:&error];
        auto q=[gpu newCommandQueue];
        auto buffer=[&](unsigned bytes){return [gpu newBufferWithLength:bytes options:MTLResourceStorageModeShared];};
        auto w=buffer(l.weightVolume),x=buffer(l.inputVolume),out=buffer(m*n*b*4);
        if (!pipe || !q || !w || !x || !out) {fprintf(stderr,"%s\n",error.localizedDescription.UTF8String);return 2;}
        for (unsigned i=0;i<n*k*a;i++) ((Half *)w.contents)[i]=Half(int(i/k%7)-3);
        for (unsigned run=0;run<4;run++) {
            auto value=[&](unsigned row){return (run==2 ? -1.f : 1.f)*((row+run)%5+1)/8;};
            for (unsigned i=0;i<m*k*b;i++) ((float *)x.contents)[i]=value(i/k);
            memset(out.contents,0xff,out.length);
            auto cb=[q commandBuffer];
            auto enc=[cb computeCommandEncoder];
            [enc setComputePipelineState:pipe];
            [enc setBytes:&l length:sizeof l atIndex:0];
            [enc setBuffer:w offset:0 atIndex:1];
            [enc setBuffer:x offset:0 atIndex:2];
            [enc setBuffer:out offset:0 atIndex:3];
            [enc setThreadgroupMemoryLength:8192 atIndex:0];
            [enc dispatchThreadgroups:MTLSizeMake((m+31)/32,(n+63)/64,b) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
            [enc endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status!=MTLCommandBufferStatusCompleted) return 3;
            auto *data=static_cast<const float *>(out.contents);
            for (unsigned i=0;i<m*n*b;i++) {
                unsigned z=i/(m*n),r=i/n%m,c=i%n;
                float expected=k*value(r*b+z)*(int((c*a+z/(b/a))%7)-3)+(run==2?8:0);
                if (expected!=data[i]) {fprintf(stderr,"error %u %u %g %g\n",run,i,data[i],expected);return 4;}
            }
            printf("PASS interleaved round=%u elements=%u\n",run,m*n*b);
        }
    }
}
