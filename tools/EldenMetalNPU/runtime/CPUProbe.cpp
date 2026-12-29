// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline throughput test. Fixed arithmetic work per thread. No network use.
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sys/sysctl.h>
#include <thread>
static int cap(const char* key) {
    int value=-1;
    size_t length=sizeof value;
    if (sysctlbyname(key,&value,&length,nullptr,0)) return -1;
    return value;
}
using Clock=std::chrono::steady_clock;
__attribute__((noinline)) static uint64_t work(uint64_t seed,unsigned loops) {
    uint64_t a=seed+41, b=seed+73, c=seed+91, d=seed+125;
    for(unsigned i=0;i<loops;++i) {
        a=(a*5+b)^(d>>7);
        b=(b*43+c)^(a>>9);
        c=(c*3+d)^(b>>11);
        d=(d*37+a)^(c>>13);
    }
    return a+b+c+d;
}
int main(int argc,char **argv) {
    if(argc!=3)return 1;
    int threads=atoi(argv[1]), samples=atoi(argv[2]);
    if((threads!=1 && threads!=8) || samples<1 || samples>50)return 1;
    setbuf(stdout,nullptr);
    for(int k=0;k<samples;++k) {
        std::array<uint64_t,8> out{};
        std::array<std::thread,7> workers;
        const auto begin=Clock::now();
        const auto f=[&](int i){ out[i]=work(i+1,24000000); };
        for(int i=1;i<threads;++i)workers[i-1]=std::thread(f,i);
        f(0);
        for(int i=1;i<threads;++i)workers[i-1].join();
        auto us=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-begin).count();
        uint64_t result=0;
        for(auto v:out)result+=v;
        printf("threads=%d k=%d us=%lld c0=%d c1=%d g=%d sum=%llx\n",threads,k,us,
            cap("kern.erhai_cpu.cap0_khz"),cap("kern.erhai_cpu.cap1_khz"),
            cap("machdep.sm8750_gpu_max_mhz"),(unsigned long long)result);
    }
}
