// SPDX-License-Identifier: BSD-2-Clause-Patent
// One HVX lane per row. A 32-value activation block occupies three
// signed byte planes and a scale. Each vrmpy adds four signed products.
// Even -128 * -128 * 32 fits in one signed word. Keep each partial sum
// exact and apply the two scales only once, during Metal writeback.
#include <hexagon_types.h>
#include <hexagon_protos.h>
__attribute__((noinline))
static void vectorLocked(const void *vx,const void *vw,void *vy,unsigned plan) {
    const uint32_t *x=vx;
    const HVX_Vector *weights=vw;
    HVX_Vector *y=vy;
    for (unsigned g=0;g<eldenGroups(plan);g++) {
        for (unsigned b=0;b<eldenBlocks(plan);b++) {
            HVX_Vector lo=Q6_V_vzero(),mid=Q6_V_vzero(),hi=Q6_V_vzero();
            const uint32_t *a=x+b*32;
            for (unsigned j=0;j<8;j++) {
                HVX_Vector w=weights[j];
                lo=Q6_Vw_vrmpyacc_VwVbVb(lo,w,Q6_V_vsplat_R(a[j]));
                mid=Q6_Vw_vrmpyacc_VwVbVb(mid,w,Q6_V_vsplat_R(a[j+8]));
                hi=Q6_Vw_vrmpyacc_VwVbVb(hi,w,Q6_V_vsplat_R(a[j+16]));
            }
            *y++=lo;
            *y++=mid;
            *y++=hi;
            weights+=9; // ninth vector holds the original per-row scales
        }
    }
    __asm__ volatile("barrier" ::: "memory");
}
static int queueVector(const void *vx,const void *vw,void *vy,unsigned plan,uint64_t *work) {
    if (!eldenVectorValid(plan) || qurt_hvx_try_lock(1)) return -15;
    uint64_t start=HAP_perf_get_time_us();
    vectorLocked(vx,vw,vy,plan);
    uint64_t dt=HAP_perf_get_time_us()-start;
    *work=dt ? dt : 1;
    return qurt_hvx_unlock() ? -17 : 0;
}
