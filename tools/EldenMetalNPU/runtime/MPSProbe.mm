// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compare with an optimized, ordinary row-major Metal Performance Shaders GEMM.
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#include "Inputs.h"
#include <chrono>
#include <cstdio>
#include <cstring>
int main() {
    @autoreleasepool {
        setbuf(stdout,nullptr);
        auto gpu=MTLCreateSystemDefaultDevice();
        if (![gpu.name containsString:@"Adreno 830"] || !MPSSupportsMTLDevice(gpu)) return 2;
        auto queue=[gpu newCommandQueue];
        auto op=[[MPSMatrixMultiplication alloc] initWithDevice:gpu transposeLeft:NO transposeRight:NO
                   resultRows:256 resultColumns:256 interiorColumns:256 alpha:1 beta:0];
        auto layout=[MPSMatrixDescriptor matrixDescriptorWithRows:256 columns:256 rowBytes:512 dataType:MPSDataTypeFloat16];
        auto matrix=[&]() {
            auto buffer=[gpu newBufferWithLength:ELDEN_MATRIX_BYTES options:MTLResourceStorageModeShared];
            return [[MPSMatrix alloc] initWithBuffer:buffer descriptor:layout];
        };
        auto a=matrix(),b=matrix(),c=matrix();
        if (!queue || !op || !a || !b || !c) return 3;
        using Clock=std::chrono::steady_clock;
        for (unsigned round=0;round<5;++round) {
            long long warm=0;
            for (unsigned f=0;f<17;++f) @autoreleasepool {
                const unsigned left=10+f,right=71+f/8;
                auto *x=static_cast<_Float16 *>(a.data.contents);
                auto *y=static_cast<_Float16 *>(b.data.contents);
                auto *z=static_cast<_Float16 *>(c.data.contents);
                memset(z,0x55,ELDEN_MATRIX_BYTES);
                for (unsigned i=0;i<256;++i)
                    for (unsigned j=0;j<256;++j) {
                        x[256*i+j]=element(i,j,left);
                        y[256*i+j]=element(i,j,right);
                    }
                auto start=Clock::now();
                auto cmd=[queue commandBuffer];
                [op encodeToCommandBuffer:cmd leftMatrix:a rightMatrix:b resultMatrix:c];
                [cmd commit];
                [cmd waitUntilCompleted];
                auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
                if (cmd.status!=MTLCommandBufferStatusCompleted) {
                    fprintf(stderr,"FAIL MPS %s\n",cmd.error.localizedDescription.UTF8String);return 4;
                }
                if (f) warm+=us;
                for (unsigned i=0;i<256;++i)
                    for (unsigned j=0;j<256;++j)
                        if (float(z[256*i+j])!=oracle(i,j,left,right)) {
                            printf("FAIL round=%u frame=%u row=%u col=%u\n",round,f,i,j);
                            return 5;
                        }
            }
            printf("PASS mode=mps round=%u frames=17 matched=1114112 warm_total_us=%lld\n",round,warm);
        }
    }
}
