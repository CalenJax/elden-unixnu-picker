// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hexagon V79. LLVM 22 has no -mhmx. Encodings from LLVM #240595,
// M8 encodings and the HexagonTestWriter v73_hmx.s test vectors.
// r0: A row of 8 tiles, r1: B column of 8 tiles, r2: C tile, r3: scales.
// Each .long is one instruction. The activation/weight packet is inseparable.
.text
.p2align 4
.globl elden_hmx_tile
.hidden elden_hmx_tile
.type elden_hmx_tile,@function
elden_hmx_tile:
    r4 = #2047
    r5 = #2
    r6 = #0
    .long 0xa6e0c013 // mxclracc.hf
    .long 0x9203c3fe // bias = mxmem2(r3)
    loop0(.Lmac,#8)
.Lmac:
    .long 0x920044e2 // { activation.hf = mxmem(r0,r4):deep
    .long 0x9201e4ef //   weight.hf = mxmem(r1,r4) }
    { r0 = add(r0,#2048)
      r1 = add(r1,#2048) } :endloop0
    .long 0xa6e5da10 // cvt.hf = acc(r5)
    .long 0xa6e2c618 // mxmem(r2,r6) = cvt
    jumpr r31
.size elden_hmx_tile,.-elden_hmx_tile

// Panel kernel. The fifth argument is the number of 32-wide inner tiles.
// Only the three validated shapes reach this internal routine.
.p2align 4
.globl elden_hmx_panel
.hidden elden_hmx_panel
.type elden_hmx_panel,@function
elden_hmx_panel:
    r7 = r4
    r4 = #2047
    r5 = #2
    r6 = #0
    .long 0xa6e0c013
    .long 0x9203c3fe
    loop0(.Lpanel,r7)
.Lpanel:
    .long 0x920044e2
    .long 0x9201e4ef
    { r0 = add(r0,#2048)
      r1 = add(r1,#2048) } :endloop0
    .long 0xa6e5da10
    .long 0xa6e2c618
    jumpr r31
.size elden_hmx_panel,.-elden_hmx_panel
