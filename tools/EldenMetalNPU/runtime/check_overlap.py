#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Validate the test driver's stderr. Measure containment, not just two counters."""
import argparse
from dataclasses import dataclass
import math
from pathlib import Path


@dataclass(frozen=True)
class Dispatch:
    rows: int
    columns: int
    depth: int
    gpu: int
    audit: int
    ok: int
    requests: int
    seq: int
    inside: int
    io_us: int
    submitted: int
    begin: int
    end: int
    send: int
    receive: int
    joined: int
    relative: float
    peak: float

    @classmethod
    def parse(cls, line):
        parts = line.split()
        if len(parts) != 19 or parts[0] != 'UNIFIED':
            raise ValueError('unexpected driver trace')
        return cls(*map(int, parts[1:17]), *map(float, parts[17:]))

    def validate(self):
        if not (self.rows > 0 and self.depth > 0 and 0 < self.gpu < self.columns
                and self.audit in (0, 1) and self.ok == 1 and self.seq > 0
                and self.requests == (self.depth + 1023) // 1024
                and 0 <= self.inside <= self.requests and self.io_us > 0
                and self.submitted <= self.send < self.receive <= self.joined
                and 0 <= self.relative <= 0.001 and math.isfinite(self.peak)):
            raise ValueError(f'invalid split or fallback at seq={self.seq}')
        if self.inside and not self.submitted <= self.begin < self.end <= self.joined:
            raise ValueError(f'inconsistent GPU timestamp at seq={self.seq}')

    def contained(self):
        # For several packets the trace encloses all of them. Do not infer
        # an individual overlap just from the first start and last end.
        return (not self.audit and self.ok and self.inside == self.requests
                and self.submitted <= self.begin < self.send < self.receive < self.end <= self.joined)


def schedule(lines, rows, mode):
    """Reconcile each selected window with one real reply and publication."""
    choices = [list(map(int, line.split()[1:])) for line in lines if line.startswith('SCHED ')]
    spans = [list(map(int, line.split()[1:])) for line in lines if line.startswith('RANGE ')]
    if not choices and not spans:
        return  # #160 has only per-dispatch records
    selected = []
    for n, m, k, following, total, cost, assigned, use in choices:
        if (min(n, m, k) <= 0 or min(following, total, cost, assigned) < 0 or use not in (0, 1)
                or mode == 'gpu' or (not use and (mode != 'parallel' or assigned or not cost))):
            raise ValueError('inconsistent scheduling decision')
        if use:
            selected.append((n, m, k, following, assigned))
    if len(selected) != len(rows) or len(spans) != len(rows):
        raise ValueError('missing request or timing data')
    for choice, span, row in zip(selected, spans, rows):
        seq, following, inputs, send, ready, published = span
        cols = 0 if row.audit else row.columns - row.gpu
        if (choice != (row.rows, row.columns, row.depth, following, cols)
                or seq != row.seq or send != row.send
                or not row.submitted <= inputs <= send < row.receive <= ready <= row.joined <= published):
            raise ValueError(f'inconsistent schedule or publication at seq={row.seq}')


def check_mapping(lines, rows):
    """Trace joins must cover the entire single-packet hardware trial."""
    mapped = [s for s in lines if s.startswith('DMA mapped ')]
    imports = [s for s in lines if s.startswith('DMA Metal ')]
    aliases = [list(map(int, s.split()[1:])) for s in lines if s.startswith('ALIAS ')]
    if (not rows or len(mapped) != 1 or len(imports) != 1
            or mapped[0] != f'DMA mapped bytes=4194304 prior={rows[0].seq - 1}'
            or imports[0].strip() != 'DMA Metal alias=1 pack=1 store=1'
            or len(rows) != len(aliases)):
        raise ValueError('missing shared DMA or GPU import evidence')
    for row, (seq, pack, store) in zip(rows, aliases):
        if (row.seq != seq or row.requests != 1 or pack <= 0
                or (store != 0 if row.audit else store <= 0)):
            raise ValueError(f'bad GPU conversion timing at seq={row.seq}')


def check_vector(lines):
    """Verify every selected reduction against its original grid and timestamps."""
    selected = []
    for line in lines:
        if not line.startswith('VECTOR '):
            continue
        fields = dict(part.split('=', 1) for part in line.split()[1:])
        if fields.get('use') == '0':
            continue
        original, candidate = map(int, fields.get('ticks', '').split(','))
        if (fields.get('use') != '1' or fields.get('ok') != '1'
                or fields.get('fmt') not in ('0', '1', '2', '3')
                or not 0 <= float(fields.get('rms', 'nan')) <= 0.00002
                or not 0 <= float(fields.get('peak', 'nan')) < math.inf
                or not 0 < candidate * 10 < original * 9):
            raise ValueError('invalid vector qualification')
        selected.append(fields)
    if not selected:
        raise ValueError('no qualified vector product')
    return selected


def check(lines, mode, shared_dma=False, independent=False):
    if not any('TEST Metal driver: ExperimentAdrenoDevice' in line for line in lines):
        raise ValueError('trial device not selected')
    if not independent and not any('simdgroup matrix mul.' in line and '= true' in line for line in lines):
        raise ValueError('matrix compute profile not active')
    if independent and (sum(s.startswith('PASS grid round=') and s.endswith('tensors=3 sum=ok') for s in lines) != 10
                        or sum(s.startswith('GRID round=') for s in lines) != 8):
        raise ValueError('incomplete independent grid benchmark')
    rows = [Dispatch.parse(s) for s in lines if s.startswith('UNIFIED ')]
    schedule(lines, rows, mode)
    if mode == 'gpu':
        if rows or any(s.startswith(('DMA ', 'ALIAS ')) for s in lines):
            raise ValueError('unexpected HMX in GPU control')
        return rows
    if not rows or not rows[0].audit:
        raise ValueError('no initial full-grid validation')
    for row in rows:
        row.validate()
    if any(a.seq + b.requests != b.seq for a, b in zip(rows, rows[1:])):
        raise ValueError('nonconsecutive HMX requests')
    if shared_dma:
        check_mapping(lines, rows)
    if mode == 'audit':
        if not all(r.audit for r in rows):
            raise ValueError('partial grid in reference pass')
        return rows
    if all(r.audit for r in rows):
        raise ValueError('no split result used')
    if mode == 'serial' and any(r.inside or r.send < r.end for r in rows):
        raise ValueError('overlap in serial control')
    if mode == 'parallel' and not any(r.contained() for r in rows):
        raise ValueError('no fully enclosed request on an accepted split')
    return rows


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=['gpu', 'audit', 'serial', 'fixed', 'parallel'])
    parser.add_argument('log', type=Path)
    parser.add_argument('--shared-dma', action='store_true', help='verify the GPU import and both conversion kernels')
    parser.add_argument('--vector', action='store_true', help='require a qualified, faster vector product')
    parser.add_argument('--grid', action='store_true', help='check combined gridprobe --bench output')
    args = parser.parse_args()
    lines = args.log.read_text().splitlines()
    rows = check(lines, args.mode, args.shared_dma, args.grid)
    if args.vector:
        print('qualified_vectors', len(check_vector(lines)))
    print('requests', sum(r.requests for r in rows),
          'validated_full', sum(r.audit for r in rows),
          'accepted_splits', sum(not r.audit for r in rows),
          'enclosed', sum(r.contained() for r in rows),
          'max_relative_rmse', max((r.relative for r in rows), default=0))
