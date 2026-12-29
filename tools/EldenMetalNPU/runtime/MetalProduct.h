// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import <Metal/Metal.h>
#include "../native/matrix.h"
#include "ProductShader.h"
#include <algorithm>
#include <cstring>

namespace elden {
// Contiguous, row-major signed integers in [-2,2]. A, B and C are disjoint.
// Use a separate instance per concurrent caller. One submission per tile.
// On failure discard C as it may contain a partial sum.
class MetalProduct {
    id<MTLComputePipelineState> pipe=nil;
    id<MTLCommandQueue> queue=nil;
    id<MTLBuffer> input=nil, output=nil;

    static bool valid(const int8_t *p,size_t count) {
        if (!p) return false;
        for (size_t i=0;i<count;++i) if (p[i]<-2 || p[i]>2) return false;
        return true;
    }
    bool dispatch() {
        auto cmd=[queue commandBuffer];
        auto e=[cmd computeCommandEncoder];
        if (!e) return false;
        [e setComputePipelineState:pipe];
        [e setBuffer:input offset:0 atIndex:0];
        [e setBuffer:output offset:0 atIndex:1];
        [e dispatchThreadgroups:MTLSizeMake(16,16,1) threadsPerThreadgroup:MTLSizeMake(16,16,1)];
        [e endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        return cmd.status==MTLCommandBufferStatusCompleted;
    }
public:
    MetalProduct(const MetalProduct &)=delete;
    MetalProduct &operator=(const MetalProduct &)=delete;
    explicit MetalProduct(id<MTLDevice> gpu) {
        auto lib=[gpu newLibraryWithSource:productSource options:nil error:nullptr];
        auto kernel=[lib newFunctionWithName:@"gpu_mm"];
        if (!kernel) return;
        pipe=[gpu newComputePipelineStateWithFunction:kernel error:nullptr];
        queue=[gpu newCommandQueue];
        input=[gpu newBufferWithLength:2*ELDEN_MATRIX_BYTES options:MTLResourceStorageModeShared];
        output=[gpu newBufferWithLength:ELDEN_MATRIX_BYTES options:MTLResourceStorageModeShared];
    }
    bool run(size_t m,size_t k,size_t n,const int8_t *a,const int8_t *b,int32_t *c) {
        if (!pipe || !queue || !input || !output || !c || !m || !k || !n ||
            k>INT32_MAX/4 || m>SIZE_MAX/k || n>SIZE_MAX/k || m>SIZE_MAX/sizeof(*c)/n ||
            !valid(a,m*k) || !valid(b,k*n)) return false;
        memset(c,0,m*n*sizeof(*c));
        constexpr size_t tile=ELDEN_SIDE;
        auto x=static_cast<_Float16 *>(input.contents);
        auto w=x+ELDEN_MATRIX_VALUES;
        const auto y=static_cast<const _Float16 *>(output.contents);
        for (size_t j=0;j<n;j+=tile) for (size_t t=0;t<k;t+=tile) {
            const size_t cols=std::min(tile,n-j), depth=std::min(tile,k-t);
            memset(w,0,ELDEN_MATRIX_BYTES);
            for (unsigned r=0;r<depth;++r) for (unsigned s=0;s<cols;++s)
                w[elden_tile(r,s,true)]=b[(t+r)*n+j+s];
            for (size_t i=0;i<m;i+=tile) @autoreleasepool {
                const size_t rows=std::min(tile,m-i);
                memset(x,0,ELDEN_MATRIX_BYTES);
                for (unsigned r=0;r<rows;++r) for (unsigned s=0;s<depth;++s)
                    x[elden_tile(r,s,false)]=a[(i+r)*k+t+s];
                if (!dispatch()) return false;
                for (unsigned r=0;r<rows;++r) for (unsigned s=0;s<cols;++s)
                    c[(i+r)*n+j+s]+=int32_t(y[elden_tile(r,s,false)]);
            }
        }
        return true;
    }
};
} // namespace elden
