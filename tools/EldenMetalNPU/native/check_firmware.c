// SPDX-License-Identifier: BSD-2-Clause-Patent
// Offline only. Feed the board's own modem split files through the driver's ELF parser.
#include "QcomMdt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    QcomMdtSplit split;
    FILE *file[QCOM_MDT_MAX_SEGMENTS];
} Image;

static int piece(void *ctx, unsigned i, uint64_t off, void *to, size_t n) {
    FILE *f = ((Image *)ctx)->file[i];
    return !f || fseek(f, off, SEEK_SET) || fread(to, 1, n, f) != n;
}

static int joined(void *ctx, uint64_t off, void *to, size_t n) {
    return qcom_mdt_split_read(&((Image *)ctx)->split, piece, ctx, off, to, n);
}

static int check(const char *name, uint64_t base, uint64_t capacity, uint64_t expectedSpan) {
    Image s = {0};
    QcomMdtImage m;
    unsigned char buf[65536];
    char path[48];
    int result = 1;
    snprintf(path, sizeof path, "%s.mdt", name);
    FILE *mdt = fopen(path, "rb");
    if (!mdt) { perror(path); return 1; }
    size_t length = fread(buf, 1, sizeof buf, mdt);
    if (fgetc(mdt) != EOF || ferror(mdt) || qcom_mdt_split(&s.split, buf, length)) goto end;
    for (unsigned i = 0; i < s.split.count; ++i) {
        if (!s.split.piece[i].size) continue;
        snprintf(path, sizeof path, "%s.b%02u", name, i);
        FILE *f = s.file[i] = fopen(path, "rb");
        if (!f || fseek(f, 0, SEEK_END) || ftell(f) != (long)s.split.piece[i].size) {
            fprintf(stderr, "missing or wrong size %s\n", path);
            goto end;
        }
    }
    if (qcom_mdt_parse(&m, s.split.size, joined, &s) || !m.relocatable ||
        qcom_mdt_span(&m) != expectedSpan || qcom_mdt_metadata_size(&m) != length ||
        qcom_mdt_metadata(&m, joined, &s, buf, sizeof buf)) goto end;
    rewind(mdt);
    for (size_t i = 0; i < length; ++i) if (buf[i] != fgetc(mdt)) goto end;
    unsigned count = 0;
    uint64_t prev = 0, zero = 0;
    for (unsigned i = 0; i < m.count; ++i) {
        QcomMdtSegment *seg = &m.segment[i];
        if (!seg->load) continue;
        uint64_t at;
        if (qcom_mdt_place(&m, i, base, capacity, &at) || at < prev ||
            seg->file_size > seg->memory_size) goto end;
        ++count;
        prev = at + seg->memory_size;
        zero += seg->memory_size - seg->file_size;
        for (uint64_t o = 0; o < seg->file_size; o += sizeof buf) {
            uint64_t n = seg->file_size - o;
            if (joined(&s, seg->file_offset+o, buf, n < sizeof buf ? n : sizeof buf)) goto end;
        }
    }
    printf("PASS %s segments=%u base=%#llx span=%#llx zero_fill=%llu metadata=%zu (no authentication)\n",
           name, count, (unsigned long long)base, (unsigned long long)expectedSpan, (unsigned long long)zero, length);
    result = 0;
end:
    if (result) fprintf(stderr, "FAIL %s firmware layout\n", name);
    for (unsigned i = 0; i < QCOM_MDT_MAX_SEGMENTS; ++i) if (s.file[i]) fclose(s.file[i]);
    fclose(mdt);
    return result;
}

int main(void) {
    return check("cdsp", 0x9d200000, 0x1900000, 0x1900000) ||
           check("cdsp_dtb", 0x9eb00000, 0x80000, 0x8000);
}
