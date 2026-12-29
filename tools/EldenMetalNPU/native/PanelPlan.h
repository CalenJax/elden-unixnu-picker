// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// V79 keeps one stripe of B while it iterates over all row groups of A.
// Depth, rows and columns are measured in 32 x 32 half tiles.
enum { eldenPanelBytes=4u<<20, eldenTileBytes=2048, eldenScaleBytes=256 };
typedef struct {
    unsigned depth, rows, columns;
} EldenStripe;
static inline EldenStripe eldenStripe(unsigned side) {
    switch (side) {
        case 1024: return (EldenStripe){32,8,32};
        case 1536: return (EldenStripe){48,8,24};
        case 2048: return (EldenStripe){64,4,22};
        default: return (EldenStripe){0,0,0};
    }
}
static inline unsigned eldenStripeBytes(EldenStripe p) {
    return ((p.rows+p.columns)*p.depth+p.rows*p.columns)*eldenTileBytes+eldenScaleBytes;
}
