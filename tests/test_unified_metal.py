# SPDX-License-Identifier: BSD-2-Clause-Patent
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.EldenMetalNPU.runtime.check_overlap import check, check_vector
from tools.EldenMetalNPU.runtime.driver import build


class UnifiedMetal(unittest.TestCase):
    header = ['TEST Metal driver: ExperimentAdrenoDevice Adreno 830',
              'ggml_metal_device_init: simdgroup matrix mul. = true']
    audit = 'UNIFIED 512 2048 1024 1088 1 1 1 8 1 2300 100 110 7000 120 6200 7100 0.0002 0.001'
    split = 'UNIFIED 512 3072 1024 2112 0 1 1 9 1 2200 7200 7300 16000 7500 14000 16200 0.0002 0.001'

    def test_profile_is_not_a_release_option(self):
        for options in (dict(reference=True), dict(isolated=False)):
            with self.assertRaisesRegex(ValueError, 'restricted to isolated'):
                build(Path(), Path(), Path(), Path(), simdgroup_trial=True, **options)

    def test_control_and_enclosed_split(self):
        rows = check(self.header+[self.audit,self.split], 'parallel')
        self.assertFalse(rows[0].contained())
        self.assertTrue(rows[1].contained())
        self.assertEqual(check(self.header, 'gpu'), [])
        with self.assertRaises(ValueError):
            check(self.header+[self.audit], 'gpu')
        with self.assertRaises(ValueError):
            check(self.header+[self.audit,self.split], 'serial')

    def test_interleaving_without_proof(self):
        for sample in (self.split.replace('7500 14000', '7500 16100'),
                       self.split.replace('0 1 1 9', '0 0 1 9'),
                       self.split.replace('0 1 1 9', '0 1 1 11'),
                       self.split.replace('0.0002', 'nan')):
            with self.assertRaises(ValueError):
                check(self.header+[self.audit,sample], 'parallel')
        with self.assertRaises(ValueError):
            check(self.header+[self.split], 'parallel')

    def test_schedule_evidence(self):
        sample = self.header + [
            'SCHED 512 2048 1024 0 0 0 0 1', 'RANGE 8 0 115 120 6400 7110', self.audit,
            'SCHED 512 2048 1024 0 7000 12000 0 0',
            'SCHED 512 3072 1024 3072 30500 12000 960 1',
            'RANGE 9 3072 7400 7500 14100 16300', self.split]
        self.assertEqual(len(check(sample, 'parallel')), 2)
        for invalid in (sample[:-1], sample[:-2]+[self.split],
                        [s.replace('960 1', '640 1') for s in sample],
                        [s.replace('14100 16300', '14100 15900') for s in sample]):
            with self.assertRaises(ValueError):
                check(invalid, 'parallel')

    def test_shared_dma_proof(self):
        sample = self.header + ['DMA mapped bytes=4194304 prior=7', 'DMA Metal alias=1 pack=1 store=1',
                                'ALIAS 8 120 0', self.audit, 'ALIAS 9 110 60', self.split]
        self.assertEqual(len(check(sample, 'parallel', shared_dma=True)), 2)
        for invalid in (sample[:3]+sample[4:], sample[:6]+sample[7:],
                        [s.replace('prior=7','prior=8') for s in sample],
                        [s.replace('110 60','110 0') for s in sample],
                        [s.replace('alias=1','alias=0') for s in sample]):
            with self.assertRaises(ValueError):
                check(invalid, 'parallel', shared_dma=True)
        with self.assertRaises(ValueError):
            check(sample[:3], 'gpu')

    def test_vector_qualification(self):
        good = 'VECTOR fmt=2 rows=1426 k=357 ok=1 use=1 rms=1e-7 peak=0.0000005 ticks=200,179'
        self.assertEqual(len(check_vector([good])), 1)
        for bad in ['use=0', 'ok=0', 'rms=nan', 'peak=inf', 'ticks=200,180', 'ticks=200,0']:
            changed = ' '.join(bad if x.startswith(bad.split('=')[0] + '=') else x for x in good.split())
            with self.assertRaises(ValueError):
                check_vector([changed])

    def test_independent_grid(self):
        records = [self.header[0], self.audit, self.split]
        records += [f'PASS grid round={i} elements=801229 tensors=3 sum=ok' for i in range(10)]
        records += [f'GRID round={i} ms=12.3' for i in range(2, 10)]
        self.assertEqual(len(check(records, 'parallel', independent=True)), 2)
        with self.assertRaises(ValueError):
            check(records[:-1], 'parallel', independent=True)
        with self.assertRaises(ValueError):
            check(records, 'parallel')
