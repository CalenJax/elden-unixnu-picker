// SPDX-License-Identifier: BSD-2-Clause-Patent
// One serialized owner of the privileged queue. Clients supply only matrix
// bytes. Enabling is volatile and succeeds only after a known-answer test.
#define ELDEN_NPU_RELEASE 1
#include "Transport.h"
#include "System.h"
#include "Wave.h"
#include "Dma.h"
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <sys/poll.h>
#include <sys/file.h>
#include <sys/mount.h>
#include <csignal>
#include <algorithm>
#include <array>

namespace {
using namespace elden;
using Clock = std::chrono::steady_clock;
constexpr char control[] = "/var/run/elden-npu-control-v1.sock";
constexpr char marker[] = "/System/Library/Extensions/TurnipMetal.bundle/Contents/Resources/elden-npu-queue-v1";
constexpr unsigned method = ELDEN_PANEL_1024;
volatile sig_atomic_t stopping;
volatile sig_atomic_t wakeWriter=-1;
void stop(int) {
    const int saved=errno;
    stopping=1;
    // Also wake poll if the signal landed just before it went to sleep.
    // A full nonblocking pipe already guarantees the same wakeup.
    const char byte=1;
    if (wakeWriter>=0) (void)write(wakeWriter,&byte,1);
    errno=saved;
}

bool authorized(int fd) {
    struct stat st{};
    uid_t uid;
    gid_t gid;
    return !getpeereid(fd,&uid,&gid) && !stat("/dev/console",&st) &&
           (uid==0 || (uid>=501 && uid==st.st_uid));
}

bool supported() {
    struct stat st{};
    // Rootless assembly can leave the builder UID on the read-only Project
    // volume. Never accept a marker from a writable volume.
    struct statfs fs{};
    if (lstat(marker,&st) || !S_ISREG(st.st_mode) || st.st_size!=2 || (st.st_mode&022) ||
        statfs(marker,&fs) || !(fs.f_flags&MNT_RDONLY)) return false;
    auto service=IOServiceGetMatchingService(kIOMainPortDefault,IOServiceMatching("Sm8750Sensors"));
    if (!service) return false;
    bool ok=property(service,CFSTR(ELDEN_NPU_ABI),kCFBooleanTrue) && ready(service);
    IOObjectRelease(service);
    return ok;
}

int listenAt(const char *path) {
    auto addr=address();
    if (strlcpy(addr.sun_path,path,sizeof addr.sun_path)>=sizeof addr.sun_path) return -1;
    int fd=socket(AF_UNIX,SOCK_STREAM,0);
    if (fd<0) return -1;
    if (fcntl(fd,F_SETFL,O_NONBLOCK) || bind(fd,reinterpret_cast<sockaddr *>(&addr),sizeof addr) ||
        listen(fd,8) || chmod(path,0666)) {
        close(fd);
        unlink(path);
        return -1;
    }
    return fd;
}

int acceptPeer(int listener) {
    int fd=accept(listener,nullptr,nullptr);
    if (fd<0) return -1;
    if (!authorized(fd) || fcntl(fd,F_SETFL,0) || !setup(fd,0,125000)) {
        close(fd);
        return -1;
    }
    return fd;
}

struct Service {
    Dma dma;
    Retained retained{};
    WaveMeter meter{};
    struct Timings {
        uint64_t checked=0,invalid=0,adopted=0,gpu=0,prepare=0,service=0,store=0,total=0,peak=0;
        void add(const VectorReport &v) {
            ++checked;
            invalid+=!v.valid;
            adopted+=v.adopted!=0;
            gpu+=v.gpu;prepare+=v.prepare;service+=v.service;store+=v.store;total+=v.total;
            peak=std::max(peak,uint64_t(v.ppm));
        }
    } timings[2];
    // -1 means no mappings. The legacy socket-only protocol lazily owns
    // a separate scratch window and never shares data with Metal clients.
    static constexpr int legacy=-2;
    Arena scratch;
    int bound=-1;
    unsigned direct=0,staged=0,switches=0,refused=0;
    bool selectWindow(int fd,uint8_t *base) {
        const int target=base || fd<0 ? fd : legacy;
        if (target==bound) return true;
        retained={};
        if (target==legacy) {
            if (!scratch.bytes && !scratch.create()) return false;
            base=scratch.bytes;
        }
        if (!dma.bindWindow(base)) {
            ++refused;
            release();
            return false;
        }
        ++switches;
        bound=target;
        return true;
    }
    struct Mapping {int peer=-1; Arena arena;};
    std::array<Mapping,8> mappings{};
    void forget(int fd) {
        if (retained.peer==fd) retained={};
        if (bound==fd) selectWindow(-1,nullptr);
        for (auto &m:mappings) if (m.peer==fd) {
            m.peer=-1;
            m.arena.clear();
        }
    }
    int listener=-1;
    // Persistent connections, one bounded operation per poll iteration.
    static constexpr size_t wake=0, controlSlot=1, listenerSlot=2, peers=3;
    std::array<pollfd,peers+8> sockets{};
    unsigned completed=0;
    bool failed=false;
    Clock::time_point idle{};
    IOPMAssertionID work=kIOPMNullAssertionID;
    void beginWork() {
        // An idle sleep can invalidate a live cDSP queue between two
        // packets. Hold no display or system-wide sleep override. The
        // listener and its idle clients alone never keep the device up.
        if (!work) {
            IOPMAssertionID id=kIOPMNullAssertionID;
            if (IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleSystemSleep,kIOPMAssertionLevelOn,
                                          CFSTR("Elden Metal compute queue"),&id)==kIOReturnSuccess) work=id;
        }
        idle=Clock::now()+std::chrono::seconds(2);
    }
    Service() { for (auto &p:sockets) p={-1,POLLIN,0}; }
    bool execute() {
        uint64_t stats[ELDEN_QFIELDS]{};
        beginWork();
        return dma.push(0) && dma.pop(stats) && stats[4];
    }
    bool test() {
        if (!dma.open(true)) return false;
        // A single nonzero dot product (2 * 3). Verify every output,
        // including the padded rows. Never count probes as client work.
        // Self-test the same page binding as an application. This also
        // rejects an older kernel which implements the queue but not QBIND.
        Arena testArena;
        if (!testArena.create() || !dma.bindWindow(testArena.bytes)) return false;
        auto *p=reinterpret_cast<uint16_t *>(testArena.bytes);
        memset(p,0,ELDEN_DMA_INPUT);
        memset(testArena.bytes+ELDEN_DMA_INPUT,0xff,ELDEN_DMA_BYTES-ELDEN_DMA_INPUT);
        p[0]=0x4000;
        p[512*1024]=0x4200;
        if (!execute() || !dma.bindWindow(nullptr)) {
            release();
            return false;
        }
        p+=ELDEN_DMA_INPUT/2;
        return *p==0x4600 && std::all_of(p+1,p+512*1024,[](uint16_t x){return !(x&0x7fff);});
    }
    void release() {
        retained={};
        if (dma.client && !dma.drain()) failed=true;
        // IOServiceClose idles the resident PD, zeroes the DMA arena and
        // drops the lease. DMA_STOP would consume the once-per-boot session.
        dma.close();
        scratch.clear();
        if (work) {
            IOPMAssertionRelease(work);
            work=kIOPMNullAssertionID;
        }
        bound=-1;
    }
    void disable() {
        if (listener>=0) unlink(socketPath);
        for (size_t i=listenerSlot;i<sockets.size();++i) {
            if (sockets[i].fd>=0) {forget(sockets[i].fd);close(sockets[i].fd);}
            sockets[i]={-1,POLLIN,0};
        }
        listener=-1;
        release();
    }
    void command() {
        int fd=acceptPeer(sockets[controlSlot].fd);
        if (fd<0) return;
        char op=0;
        if (recv(fd,&op,1,0)!=1) {close(fd);return;}
        if (op=='V') {
            for (unsigned h=0;h<2;h++) {
                char line[512];
                const auto &v=timings[h];
                int n=snprintf(line,sizeof line,
                    "%s calls=%llu dsp_us=%llu cache_us=%llu reports=%llu invalid=%llu adopted=%llu gpu=%llu prepare=%llu service=%llu store=%llu total=%llu peak_ppm=%llu\n",
                    h?"hmx":"hvx",meter.calls[h],meter.compute[h],meter.cache[h],v.checked,v.invalid,v.adopted,v.gpu,
                    v.prepare,v.service,v.store,v.total,v.peak);
                if (n>0 && size_t(n)<sizeof line) (void)send(fd,line,n,0);
            }
        } else if (op=='D') {
            char data[144];
            int n=snprintf(data,sizeof data,"wired=%u staged=%u switches=%u refused=%u active=%u\n",
                           direct,staged,switches,refused,unsigned(bound>=0));
            (void)send(fd,data,n,0);
        } else if (op=='?' || op=='0' || op=='1') {
            if (op=='0') disable();
            bool available=supported();
            if (!available && listener>=0) disable();
            if (op=='1' && available && listener<0) {
                failed=false;
                if (test()) listener=listenAt(socketPath);
                if (listener<0) { failed=true; disable(); }
                sockets[listenerSlot]={listener,POLLIN,0};
            }
            char reply[40];
            int n=snprintf(reply,sizeof reply,"%c %u\n",
                           listener>=0 ? '1' : !available ? 'X' : failed ? 'E' : '0', completed);
            (void)send(fd,reply,n,0);
        }
        close(fd);
    }
    bool calculate(int fd) {
        Request req{};
        if (!authorized(fd) || !transfer(fd,&req,sizeof req,false) ||
            (req.magic!=reportMagic && req.magic!=arenaMagic && req.magic!=waveMagic && (req.magic!=signature || req.method!=method))) return false;
        uint8_t *shared=nullptr;
        for (auto &m:mappings) if (m.peer==fd) shared=m.arena.bytes;
        if (req.magic==reportMagic) {
            VectorReport report{};
            if (!shared || req.method>1 || !transfer(fd,&report.gpu,sizeof report-sizeof req,false)) return false;
            timings[req.method].add(report);
            return true;
        }
        if (req.magic==arenaMagic) {
            uid_t uid;
            gid_t gid;
            if (shared || req.method || getpeereid(fd,&uid,&gid)) return false;
            for (auto &m:mappings) if (m.peer<0) {
                if (!m.arena.receive(fd,uid)) return false;
                m.peer=fd;
                return transfer(fd,&req.magic,sizeof req.magic,true);
            }
            return false;
        }
        if (req.magic==waveMagic && (!req.method || req.method>ELDEN_QSLOTS)) return false;
        if (!dma.client && !dma.open(true)) { failed=true; return false; }
        beginWork();
        if (req.magic==waveMagic) {
            // Only the daemon's verified mmap can name a window. Peers
            // send geometry, never a task, an address or an IOVA.
            if (!selectWindow(fd,shared)) return false;
            const unsigned before=completed;
            bool ok=receiveWave(fd,req.method,dma,retained,completed,bound==fd,&meter);
            (bound==fd ? direct : staged)+=completed-before;
            // A disconnect after the first tile must not strand the other
            // slots, even if it happens during an OFF transition.
            if (!ok && dma.pending && !dma.drain()) failed=true;
            return ok;
        }
        retained={};
        if (!selectWindow(legacy,nullptr) || !transfer(fd,dma.payload(),ELDEN_DMA_INPUT,false)) return false;
        const auto start=Clock::now();
        if (!execute()) { failed=true; return false; }
        unsigned us=unsigned(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
        ++staged;
        Reply reply{signature,method,us,++completed};
        return transfer(fd,&reply,sizeof reply,true) &&
               transfer(fd,dma.payload()+ELDEN_DMA_INPUT,ELDEN_DMA_BYTES-ELDEN_DMA_INPUT,true);
    }
    int serve(int wakeReader) {
        sockets[wake].fd=wakeReader;
        unlink(socketPath);
        unlink(control);
        sockets[controlSlot].fd=listenAt(control);
        if (sockets[controlSlot].fd<0) return 1;
        while (!stopping) {
            int n=poll(sockets.data(),sockets.size(),dma.client ? 500 : -1);
            if (n<0 && errno!=EINTR) break;
            if (n<0) continue;
            if (stopping || sockets[wake].revents) break;
            if (dma.client && Clock::now()>=idle) release();
            if (failed && listener>=0) disable();
            if (sockets[controlSlot].revents&POLLIN) { command(); continue; }
            if (listener<0) continue;
            if (sockets[listenerSlot].revents&POLLIN) {
                int fd=acceptPeer(listener);
                if (fd>=0) {
                    auto slot=std::find_if(sockets.begin()+peers,sockets.end(),[](pollfd p){return p.fd<0;});
                    if (slot==sockets.end()) close(fd);
                    else *slot={fd,POLLIN,0};
                }
            }
            for (size_t i=peers;i<sockets.size();++i) {
                auto &p=sockets[i];
                if (p.fd<0 || !p.revents) continue;
                if (!(p.revents&POLLIN) || !calculate(p.fd)) {
                    forget(p.fd);
                    close(p.fd);
                    p={-1,POLLIN,0};
                }
                if (failed) disable();
                // Rotate busy clients and check for OFF before every packet.
                std::rotate(sockets.begin()+i,sockets.begin()+i+1,sockets.end());
                break;
            }
        }
        disable();
        close(sockets[controlSlot].fd);
        unlink(control);
        return 0;
    }
};
}

int main(int argc,char **) {
    if (argc!=1 || geteuid()!=0) return 64;
    umask(0077);
    int lock=open("/var/run/elden-npud.lock",O_CREAT|O_RDWR|O_NOFOLLOW|O_CLOEXEC,0600);
    if (lock<0 || flock(lock,LOCK_EX|LOCK_NB)) return 1;
    int notification[2];
    if (pipe(notification) || fcntl(notification[1],F_SETFL,O_NONBLOCK)) return 1;
    wakeWriter=notification[1];
    struct sigaction action{};
    action.sa_handler=stop;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM,&action,nullptr) || sigaction(SIGINT,&action,nullptr)) return 1;
    Service service;
    return service.serve(notification[0]);
}
