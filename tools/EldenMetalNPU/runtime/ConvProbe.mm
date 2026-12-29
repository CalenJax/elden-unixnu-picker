// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standard Metal im2col, dense projection and channel reduction.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "Unified.h"
#include <chrono>
#include <cstdio>

static NSString *source=@R"metal(
#include <metal_stdlib>
using namespace metal;
struct Args {
    int depth, weights;
    ulong stepW, planeW, volumeW;
    int batches, unused;
    ulong scalar, stepX, planeX, volumeX;
    int columns, rows;
    short rep2, rep3;
    uint reserved;
};
kernel void project_features(constant Args &a [[buffer(0)]],
                             device const half *w [[buffer(1)]],
                             device const half *x [[buffer(2)]],
                             device float *out [[buffer(3)]],
                             threadgroup float *partial [[threadgroup(0)]],
                             uint2 g [[threadgroup_position_in_grid]],
                             uint lane [[thread_index_in_threadgroup]]) {
    for (uint t=lane;t<2048;t+=128) {
        uint row=g.x*32+t/64, col=g.y*64+t%64;
        float acc=0;
        if (row<uint(a.rows) && col<uint(a.columns)) {
            for (int k=0;k<a.depth;k++) acc+=float(x[row*a.depth+k])*float(w[col*a.depth+k]);
        }
        partial[t]=acc;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint t=lane;t<2048;t+=128) {
        uint row=g.x*32+t/64, col=g.y*64+t%64;
        if (row<uint(a.rows) && col<uint(a.columns))
            out[row*a.columns+col]=partial[t];
    }
}
kernel void lower(device const half *image [[buffer(0)]],device half *patches [[buffer(1)]],
                  constant uint4 &s [[buffer(2)]],uint i [[thread_position_in_grid]]) {
    uint k=9*s.z,row=i/k,t=i%k,block=t/s.z;
    if (row>=s.x*s.y) return;
    int x=int(row%s.x+block%3)-1,y=int(row/s.x+block/3)-1;
    patches[i]=x<0 || y<0 || x>=int(s.x) || y>=int(s.y) ? half(0) : image[(y*s.x+x)*s.z+t%s.z];
}
kernel void channel_sum(constant uint2 &s [[buffer(0)]],device const float *a [[buffer(1)]],
                        device float *sum [[buffer(2)]],uint i [[threadgroup_position_in_grid]]) {
    float v=0;
    for (uint j=0;j<s.x;j++) v+=a[i*s.x+j];
    sum[i]=v;
}
)metal";
int main() {
    @autoreleasepool {
        using namespace elden::compute;
        using Clock=std::chrono::steady_clock;
        constexpr unsigned width=23,heightIn=17,c=96,n=width*heightIn,m=1633,k=9*c;
        Layout l={k,1,k*2,m*k*2,m*k*2,1,0,2,k*2,n*k*2,n*k*2,m,n,1,1,0};
        auto gpu=MTLCreateSystemDefaultDevice();
        NSError *error=nil;
        auto lib=[gpu newLibraryWithSource:source options:nil error:&error];
        if (!lib) {fprintf(stderr,"%s\n",error.localizedDescription.UTF8String);return 2;}
        auto build=[&](NSString *name) {
            return [gpu newComputePipelineStateWithFunction:[lib newFunctionWithName:name] error:nil];
        };
        auto project=build(@"project_features"),lower=build(@"lower"),reduce=build(@"channel_sum");
        auto q=[gpu newCommandQueue];
        auto buffer=[&](unsigned len){return [gpu newBufferWithLength:len options:MTLResourceStorageModeShared];};
        auto image=buffer(n*c*2),patch=buffer(n*k*2),w=buffer(m*k*2),out=buffer(n*m*4),sum=buffer(n*4);
        if (!project || !lower || !reduce || !q || !image || !patch || !w || !out || !sum) return 3;
        // Resolve the shared views once. Access their elements only after
        // producer completion, including every result of every timed round.
        auto *wData=static_cast<Half *>(w.contents);
        auto *imageData=static_cast<Half *>(image.contents);
        auto *outData=static_cast<const float *>(out.contents);
        auto *sumData=static_cast<const float *>(sum.contents);
        // Separable integer-valued weights permit a direct spatial
        // reference independent of patch layout and matrix arithmetic.
        auto factor=[](unsigned f){return f%3==1 ? -1 : 1;};
        for (unsigned i=0;i<m*k;i++)
            wData[i]=Half(factor(i/k)*(int((i%k)%3)-1));
        const unsigned dims[4]={width,heightIn,c,0},shape[2]={m,n};
        for (unsigned pass=0;pass<12;pass++) {
            auto pixel=[&](unsigned i){return Half((int((i*17+pass*5+i/13)%7)-3+(pass%2 ? 1 : 0))/8.f);};
            for (unsigned i=0;i<n*c;i++) imageData[i]=pixel(i);
            auto start=Clock::now();
            auto cb=[q commandBuffer];
            auto e=[cb computeCommandEncoder];
            [e setComputePipelineState:lower];
            [e setBuffer:image offset:0 atIndex:0];
            [e setBuffer:patch offset:0 atIndex:1];
            [e setBytes:dims length:sizeof dims atIndex:2];
            [e dispatchThreadgroups:MTLSizeMake((n*k+127)/128,1,1) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
            [e setComputePipelineState:project];
            [e setBytes:&l length:sizeof l atIndex:0];
            [e setBuffer:w offset:0 atIndex:1];
            [e setBuffer:patch offset:0 atIndex:2];
            [e setBuffer:out offset:0 atIndex:3];
            [e setThreadgroupMemoryLength:8192 atIndex:0];
            [e dispatchThreadgroups:MTLSizeMake((n+31)/32,(m+63)/64,1) threadsPerThreadgroup:MTLSizeMake(128,1,1)];
            [e setComputePipelineState:reduce];
            [e setBytes:shape length:sizeof shape atIndex:0];
            [e setBuffer:out offset:0 atIndex:1];
            [e setBuffer:sum offset:0 atIndex:2];
            [e dispatchThreadgroups:MTLSizeMake(n,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
            [e endEncoding];[cb commit];[cb waitUntilCompleted];
            auto ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
            if (cb.status!=MTLCommandBufferStatusCompleted) return 4;
            for (int row=0;row<int(n);row++) {
                double v=0,all=0;
                for(int dy=-1;dy<=1;dy++) for(int dx=-1;dx<=1;dx++) {
                    int x=row%int(width)+dx,y=row/int(width)+dy;
                    if (x<0 || x>=int(width) || y<0 || y>=int(heightIn)) continue;
                    for(unsigned d=0;d<c;d++) v+=float(pixel((y*width+x)*c+d))*(int(d%3)-1);
                }
                for(unsigned j=0;j<m;j++) {
                    if (outData[row*m+j]!=v*factor(j)) return 5;
                    all+=v*factor(j);
                }
                if (sumData[row]!=all) return 6;
            }
            printf("PASS CONV round=%u elements=%u reduced=%u ms=%.5f\n",pass,n*m,n,ms);
        }
    }
}
