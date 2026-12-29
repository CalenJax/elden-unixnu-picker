// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Plain Metal source shared by applications and the qualification probe.
// The default driver can always run this unchanged on the GPU.
namespace elden {
static NSString *const productSource=@R"metal(
#include <metal_stdlib>
using namespace metal;
inline uint index32(uint r,uint c,bool weight) {
    uint t=weight?(c/32)*8+(r/32):(r/32)*8+(c/32);
    return t*1024+(r%32/2)*64+2*(c%32)+(r%2);
}
kernel void gpu_mm(device const half *x [[buffer(0)]],device half *y [[buffer(1)]],
                   uint2 id [[thread_position_in_grid]]) {
    float a=0;
    for (uint k=0;k<256;++k)
        a+=float(x[index32(id.y,k,false)])*float(x[65536+index32(k,id.x,true)]);
    y[index32(id.y,id.x,false)]=half(a);
}
)metal";
} // namespace elden
