// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sole owner of one admin IOKit connection. No client controls an RPC handle,
// buffer length, DMA address, executable, or disk path. Exit closes the PD.
#include "Transport.h"
#include <IOKit/IOKitLib.h>
#include <sys/stat.h>
#include <sys/poll.h>
#include <fcntl.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include "System.h"
using namespace elden;
using Clock=std::chrono::steady_clock;
static volatile sig_atomic_t stopping;
static void stop(int){stopping=1;}
static bool authorized(int fd) {
    struct stat st{};
    uid_t uid;
    gid_t gid;
    return !getpeereid(fd,&uid,&gid) && !stat("/dev/console",&st) &&
        (uid==0 || (uid>=501 && uid==st.st_uid));
}
alignas(16384) static uint8_t input[3*ELDEN_PANEL_MAX],output[ELDEN_PANEL_MAX];
int main(int argc,char **argv) {
    setbuf(stdout,nullptr);
    if (argc!=2 || getuid()!=0) return 64;
    bool systemMode=!strcmp(argv[1],"--system");
    bool inspect=!strcmp(argv[1],"--check");
    char *tail=nullptr;
    auto seconds=strtol(argv[1],&tail,10);
    if (!systemMode && !inspect && (*tail || seconds<5 || seconds>1800)) return 64;
    umask(0077);
    signal(SIGTERM,stop);
    signal(SIGINT,stop);
    if (systemMode) {
        if (!enabled()) {puts("DISABLED");return 0;}
        // Stay out of boot, including the loader's early recovery window.
        while (!stopping && clock_gettime_nsec_np(CLOCK_UPTIME_RAW)<120000000000ULL) sleep(1);
        if (stopping || !matchingDriver()) return 0;
    }
    auto sensor=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("Sm8750Sensors"));
    io_connect_t device=0;
    if (!sensor) return 2;
    if (inspect) {
        bool ok=ready(sensor);
        printf("sensors=%s enabled=%u match=%u guard=%u\n",ok ? "ready" : "inactive",enabled(),matchingDriver(),!access(pendingFile,F_OK));
        IOObjectRelease(sensor);
        return ok ? 0 : 2;
    }
    auto kr=IOServiceOpen(sensor,mach_task_self(),ELDEN_CAPS_TYPE,&device);
    if (kr) {printf("open failed %#x\n",kr);return 3;}
    if (systemMode) {
        if (!beginGuard()) {puts("BLOCKED by session guard");return 6;}
        if (!armOnce(sensor,device)) {puts("sensor arm refused");return 7;}
        for (int i=0;i<30 && !stopping && !ready(sensor);++i) sleep(1);
        if (stopping || !ready(sensor)) {puts("sensor isolation unavailable");return 8;}
        puts("sensor isolation ready");
    }
    int server=socket(AF_UNIX,SOCK_STREAM,0);
    auto name=address();
    if(server<0 || bind(server,reinterpret_cast<sockaddr *>(&name),sizeof name)) return 4;
    if (listen(server,4) || chmod(socketPath,0666)) {unlink(socketPath);return 5;}
    const auto end=systemMode ? Clock::time_point::max() : Clock::now()+std::chrono::seconds(seconds);
    auto lastMatrix=Clock::time_point::min();
    bool powered=false;
    unsigned serial=0;
    bool failed=false;
    puts("READY fixed matrix service");
    while (!failed && !stopping && Clock::now()<end) {
        if (systemMode && !enabled()) break;
        if (powered && Clock::now()-lastMatrix>=std::chrono::seconds(5)) {
            // Between clients only. No old user can rely on the released weights.
            kr=IOConnectCallScalarMethod(device,ELDEN_MATRIX_IDLE,nullptr,0,nullptr,nullptr);
            if (kr) {printf("idle failed %#x\n",kr);failed=true;break;}
            powered=false;
            printf("IDLE serial=%u\n",serial);
        }
        pollfd p{server,POLLIN,0};
        if (poll(&p,1,systemMode?1000:100)<=0) continue;
        int client=accept(server,nullptr,nullptr);
        if (client<0) continue;
        unsigned cached=0;
        if (authorized(client) && setup(client,3)) {
            int size=ELDEN_SIGNAL_BYTES;
            (void)setsockopt(client,SOL_SOCKET,SO_RCVBUF,&size,sizeof size);
            (void)setsockopt(client,SOL_SOCKET,SO_SNDBUF,&size,sizeof size);
            while (!stopping && Clock::now()<end) {
                Request request{};
                if (!transfer(client,&request,sizeof request,false) || request.magic!=signature) break;
                unsigned method=request.method;
                unsigned n=eldenInputBytes(method);
                size_t m=eldenOutputBytes(method);
                if (!n || n>sizeof input || !m || m>sizeof output ||
                    (eldenUsesWeights(method) && cached!=eldenWeightKey(method)) ||
                    !transfer(client,input,n,false) || !authorized(client)) break;
                auto start=Clock::now();
                kr=IOConnectCallStructMethod(device,method,input,n,output,&m);
                auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
                if (kr || m!=eldenOutputBytes(method)) {
                    printf("FAIL IOConnect method=%u rc=%#x size=%zu\n",method,kr,m);
                    failed=true;
                    break;
                }
                if (method==ELDEN_MATRIX || eldenPanelSide(method)) cached=eldenWeightKey(method);
                if (method==ELDEN_MATRIX || eldenUsesWeights(method) || eldenPanelSide(method)) {
                    powered=true;
                    lastMatrix=Clock::now();
                }
                Reply response{signature,method,uint32_t(elapsed),++serial};
                if (!transfer(client,&response,sizeof response,true) || !transfer(client,output,m,true)) break;
                if (serial<=4 || !(serial%64)) printf("seq=%u method=%u io_us=%u\n",serial,method,response.us);
                // Do not let one idle connection monopolize all other processes.
                pollfd pending[2]={{server,POLLIN,0},{client,POLLIN,0}};
                if (poll(pending,2,200)<=0 || pending[0].revents || !(pending[1].revents&POLLIN)) break;
            }
        }
        close(client);
    }
    unlink(socketPath);
    close(server);
    bzero(input,sizeof input);
    bzero(output,sizeof output);
    kr=IOServiceClose(device);
    IOObjectRelease(sensor);
    if (systemMode && !kr && !failed) unlink(pendingFile);
    printf("CLOSED serial=%u rc=%#x failed=%d\n",serial,kr,int(failed));
    return kr||failed ? 1:0;
}
