// SPDX-License-Identifier: BSD-2-Clause-Patent
// Ordinary Metal client, independent of the service and of the probe's inputs.
#include "MetalProduct.h"
#include <cstdio>
#include <vector>
static bool check(elden::MetalProduct &op,unsigned m,unsigned k,unsigned n) {
    std::vector<int8_t> a(m*k),b(k*n);
    std::vector<int32_t> c(m*n);
    for (unsigned r=0;r<m;++r) for (unsigned s=0;s<k;++s)
        a[r*k+s]=int((r*r+7*s+r*s+3*(r^s))%5)-2;
    for (unsigned r=0;r<k;++r) for (unsigned s=0;s<n;++s)
        b[r*n+s]=int((s*s+11*r+3*(r|s)+s*r)%5)-2;
    a.back()=3;
    if (op.run(m,k,n,a.data(),b.data(),c.data())) return false;
    a.back()=-2;
    if (!op.run(m,k,n,a.data(),b.data(),c.data())) return false;
    for (unsigned r=0;r<m;++r) for (unsigned s=0;s<n;++s) {
        int32_t acc=0;
        for (unsigned t=0;t<k;++t) acc+=int32_t(a[r*k+t])*b[t*n+s];
        if (c[r*n+s]!=acc) return false;
    }
    printf("PASS row-major m=%u k=%u n=%u matched=%u\n",m,k,n,m*n);
    return true;
}
int main() {
    @autoreleasepool {
        elden::MetalProduct op(MTLCreateSystemDefaultDevice());
        if (!check(op,513,257,321) || !check(op,17,41,35) || !check(op,512,256,256)) return 1;
    }
}
