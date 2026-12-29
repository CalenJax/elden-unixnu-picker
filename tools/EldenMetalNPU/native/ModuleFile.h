// SPDX-License-Identifier: BSD-2-Clause-Patent
// FastRPC listener2. One compiled-in read-only module, no path or file I/O on the AP.
#pragma once
#include "Sm8750CdspWire.h"

namespace elden_pd {
using namespace sm8750cdsp;
constexpr unsigned capacity = 65536;
// AP-side AEE_EUNSUPPORTED. The V79 loader tries apps_std method 36
// first. A generic file error terminates the load. We don't export FDs,
// so tell it to use ordinary fopen_with_env/read on our bounded image.
constexpr unsigned unsupported = 0x14;
struct Arg {
    uint8_t *data = nullptr;
    uint32_t size = 0;
    bool equals(const char *s) const { return strlen(s)+1 == size && !memcmp(data,s,size); }
    bool module() const { return equals("libelden_mix_skel.so") || equals("/libelden_mix_skel.so"); }
};

struct Request {
    Arg in[5], out[2];
    uint32_t bytes = 0;
    bool parse(uint32_t sc, uint8_t *data, unsigned n, uint8_t *dest) {
        if (!data || !dest || n > capacity || inBufsOf(sc)>5 || outBufsOf(sc)>2 || (sc & 0xff)) return false;
        unsigned cursor = 0;
        bytes = 0;
        for (unsigned i=0; i<nBufsOf(sc); ++i) {
            if (cursor > n || n-cursor < 4) return false;
            unsigned len = get32(data+cursor);
            cursor += 4;
            if (i < inBufsOf(sc)) {
                if (len) cursor = alignUp(cursor,8);
                if (cursor > n || len > n-cursor) return false;
                in[i] = {data+cursor,len};
                cursor += len;
            } else {
                if (bytes > capacity-4) return false;
                put32(dest+bytes,len);
                bytes += 4;
                if (len) bytes = alignUp(bytes,8);
                if (bytes > capacity || len > capacity-bytes) return false;
                out[i-inBufsOf(sc)] = {dest+bytes,len};
                bytes += len;
            }
        }
        return true;
    }
};

struct ModuleFile {
    const uint8_t *image;
    uint32_t size, pos = 0, reads = 0;
    bool opened = false;
    static constexpr unsigned fd = 77;
    int serve(unsigned handle, unsigned sc, const Request &k) {
        if (!image || !size) return 1;
        const auto *i=k.in, *o=k.out;
        if (handle==0 && sc==0x20200 && o[0].size>=8) {
            uint32_t id = i[1].equals("apps_std") ? 1 : i[1].equals("apps_mem") ? 2 : 0;
            if (!id) return 1;
            put32(o[0].data,id);
            return 0;
        }
        if (handle!=1) return 1;
        if (sc==0x1f050100 && i[0].size==20 && get32(i[0].data)==36 && o[0].size==8)
            return unsupported;
        if (sc==0x13050100 || sc==0x30100) {
            unsigned name = sc==0x30100 ? 1 : 3;
            if (opened || !i[name].module() || !(i[name+1].equals("rb") || i[name+1].equals("r")) ||
                o[0].size<4) return 1;
            opened = true;
            pos = 0;
            put32(o[0].data,fd);
            return 0;
        }
        if (sc==0x1f020100 && i[1].module() && o[0].size>=96) {
            put32(o[0].data+24,0100444);
            put32(o[0].data+28,1);
            put64(o[0].data+40,size);
            return 0;
        }
        if (!opened || i[0].size<4 || get32(i[0].data)!=fd) return 1;
        if (sc==0x03010000) { opened=false; return 0; }
        if (sc==0x09010000 && i[0].size>=12) {
            const auto origin=get32(i[0].data+8);
            if (origin>2) return 1;
            int64_t at = int64_t(origin==0 ? 0 : origin==1 ? pos : size) + int32_t(get32(i[0].data+4));
            if (at<0 || at>size) return 1;
            pos=uint32_t(at);
            return 0;
        }
        if (sc==0x04010200 && i[0].size>=8 && o[0].size>=8) {
            const auto n=get32(i[0].data+4);
            if (n>o[1].size || pos>size) return 1;
            unsigned take=n<size-pos ? n : size-pos;
            if (take) {
                memcpy(o[1].data,image+pos,take);
                pos+=take;
                ++reads;
            }
            put32(o[0].data,take);
            put32(o[0].data+4,take<n);
            return 0;
        }
        if (sc==0x08010100 && o[0].size>=4) {
            put32(o[0].data,pos);
            return 0;
        }
        if (sc==0x0a010100 && o[0].size>=8) {
            put64(o[0].data,size);
            return 0;
        }
        if (sc==0x0b010000) { pos=0; return 0; }
        if ((sc==0x0c010100 || sc==0x0d010100) && o[0].size>=4) {
            put32(o[0].data,sc==0x0c010100 && pos>=size);
            return 0;
        }
        return 1;
    }
};
} // namespace elden_pd
