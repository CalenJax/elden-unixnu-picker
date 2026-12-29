// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
namespace elden::compute {
// Describe a direct grid in logical output coordinates. A prefix may
// cut only the column axis, never a partial group. Compact descriptors
// are accepted only for unpadded, exactly sized half/float operands.
struct NativeGrid {
    unsigned axis=1, width=group;
    bool compact=false;
    unsigned prefix(unsigned columns) const {return columns/width;}
};
inline bool denseLayout(const uint32_t (&dims)[3],Span w,Span x,Span y,Layout &l) {
    const unsigned m=dims[0],n=dims[1],k=dims[2];
    if (!m || m>height || !n || n>(1u<<20) || !k || k>4096 || k%32 ||
        w.bytes!=2ull*n*k || y.bytes!=4ull*m*n ||
        (x.bytes!=2ull*m*k && x.bytes!=4ull*m*k)) return false;
    auto bytes=x.bytes/(m*k);
    l={int(k),1,2ull*k,w.bytes,w.bytes,1,0,bytes,bytes*k,x.bytes,x.bytes,int(n),int(m),1,1,0};
    return true;
}
inline bool nativeGrid(const Layout &l,unsigned gx,unsigned gy,NativeGrid &g) {
    if (l.rows<=0 || l.columns<=0 || !gx || !gy) return false;
    unsigned m=l.rows,n=l.columns;
    if (gx==(m+31)/32 && gy==(n+group-1)/group) {
        g={1,group,false};
        return true;
    }
    // One group per rectangular output tile, or a thread per element.
    // Exact coverage makes the cut unambiguous even for SIMD microtiles.
    if (m%gy || n%gx || m/gy>64 || n/gx>group || group%(n/gx)) return false;
    g={0,n/gx,true};
    return true;
}
} // namespace elden::compute
