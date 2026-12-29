// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run on the tablet. Check every value after every submission, outside the
// timed region. No application is allowed to reuse another client's weights.
#include "Inputs.h"
#include "Transport.h"
#include <algorithm>
#include <array>
#include <cstdio>
using Half=_Float16;
using Tile=std::array<Half,ELDEN_MATRIX_VALUES>;
using Group=std::array<Tile,ELDEN_GEMM_BATCH_COUNT>;
static_assert(sizeof(Group)==ELDEN_SIGNAL_BYTES);
static Group input,output,expected;
static Tile load[2];
using Clock=std::chrono::steady_clock;
int main() {
    setbuf(stdout,nullptr);
    const unsigned methods[]={ELDEN_MATRIX,ELDEN_MATRIX_REUSE,ELDEN_MATRIX_BATCH};
    for (unsigned round=0;round<7;++round) {
        auto weights=300+round;
        for (unsigned r=0;r<ELDEN_SIDE;++r)
            for (unsigned c=0;c<ELDEN_SIDE;++c) {
                load[1][elden_tile(r,c,true)]=element(r,c,weights);
                for (unsigned i=0;i<input.size();++i) {
                    unsigned seed=4*round+i;
                    input[i][elden_tile(r,c,false)]=seed==0 ? 0 : element(r,c,seed);
                    expected[i][elden_tile(r,c,false)]=seed==0 ? 0 : oracle(r,c,seed,weights);
                }
            }
        // A new connection must start with a full operation, even if a
        // previous connection or a different process has just loaded B.
        for (unsigned method:{ELDEN_MATRIX_BATCH,ELDEN_MATRIX_REUSE}) {
            elden::Client empty;
            if (empty.run(method,input.data(),output.data())) return 1;
        }
        elden::Client client;
        load[0]=input[0];
        if (!client.run(ELDEN_MATRIX,load,output.data()) || output[0]!=expected[0]) return 2;
        for (unsigned j=0;j<3;++j) {
            unsigned method=methods[(round+j)%3];
            long long total=0;
            unsigned io=0;
            for (unsigned rep=0;rep<6;++rep) {
                // Rotate complete A matrices so replaying an earlier answer fails.
                std::rotate(input.begin(),input.begin()+1,input.end());
                std::rotate(expected.begin(),expected.begin()+1,expected.end());
                memset(output.data(),0x55,sizeof output);
                auto start=Clock::now();
                if (method==ELDEN_MATRIX_BATCH) {
                    if (!client.run(method,input.data(),output.data())) return 3;
                    io+=client.last.us;
                } else for (unsigned i=0;i<input.size();++i) {
                    if (method==ELDEN_MATRIX) load[0]=input[i];
                    const void *x=method==ELDEN_MATRIX ? static_cast<void *>(load) : input[i].data();
                    if (!client.run(method,x,output[i].data())) return 4;
                    io+=client.last.us;
                }
                total+=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
                if (output!=expected) {
                    printf("FAIL round=%u method=%u rep=%u\n",round,method,rep);
                    return 5;
                }
            }
            printf("round=%u method=%u products=24 wall_us=%lld io_us=%u seq=%u\n",
                   round,method,total,io,client.last.serial);
        }
    }
    printf("PASS products=511 matched=33488896 rejected_reuse=14\n");
}
