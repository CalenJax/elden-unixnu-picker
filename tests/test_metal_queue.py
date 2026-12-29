# SPDX-License-Identifier: BSD-2-Clause-Patent
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.EldenMetalNPU.runtime.check_queue import check, clock_bounds, match_kernel


class ResidentQueue(unittest.TestCase):
    driver = 'TEST Metal driver: ExperimentAdrenoDevice Adreno 830'
    log = [
        driver,
        'DMA mapped bytes=16777216 prior=7',
        'DMA Metal alias=1 pack=1 store=1',
        'LOAD 431 1000 896 0 0 0 250 180 64 1',
        'PHASE 8 80 100 0 0',
        'SLOT 8 0 20 0 120 310 180 170 0 140 20 150 10 9700 9880 80',
        'RING 8 1 431 1000 896 64 1 1 110 400 330 420 500 10 0 0.0002 0.001',
        'LOAD 431 1000 896 2000 180 0 200 120 64 1',
        'PHASE 9 600 620 875 900',
        'SLOT 9 0 20 25 650 850 180 170 0 140 20 150 10 10200 10380 600',
        'RING 9 1 431 1000 896 64 0 1 630 860 854 870 921 10 0 0.0002 0.001',
    ]

    def test_gpu_only_and_overlap(self):
        self.assertEqual(check([self.driver], 'gpu'), [])
        batches = check(self.log, 'parallel')
        b, slots, *_ = batches[-1]
        self.assertTrue(slots[0].enclosed(b.start, b.end))
        self.assertFalse(slots[0].enclosed(680, 840))
        self.assertTrue(slots[0].intersects(680, 840))
        self.assertFalse(slots[0].intersects(790, 840))
        self.assertIsNone(clock_bounds([]))
        self.assertIsNone(clock_bounds(batches))  # The two offset ranges are disjoint.
        aligned = [s.replace('10200 10380', '10230 10410') for s in self.log]
        runs = check(aligned, 'parallel')
        self.assertEqual(clock_bounds(runs), (-9580, -9570, dict(grid=1, prepare=0, store=0)))
        self.assertEqual(clock_bounds(runs, margin=80)[2]['grid'], 0)
        wrapped = [s.replace('10200 10380', '4294967256 140') for s in self.log]
        self.assertIsNone(clock_bounds(check(wrapped, 'parallel')[1:]))
        for mode in ['gpu', 'serial', 'audit']:
            with self.assertRaises(ValueError):
                check(self.log, mode)

    def test_invalid_trace(self):
        for a,b in [('alias=1','alias=0'), ('SLOT 9 0','SLOT 9 1'), ('150 10 10200','150 90 10200'),
                    ('875 900','0 0'), ('0.0002','nan'), ('64 0 1','64 0 0')]:
            with self.assertRaises(ValueError):
                check([s.replace(a,b) for s in self.log], 'parallel')
        with self.assertRaises(ValueError):
            check(self.log[:-1], 'parallel')

    def test_kernel_samples(self):
        records = check(self.log, 'parallel')
        sample = 'queue seq=9 slot=0 batch=1 elapsed_us=180 wait_us=170 polls=25 dsp_us=140'
        self.assertEqual(match_kernel([sample], records), {9: (1,25)})
        with self.assertRaises(ValueError):
            match_kernel([sample.replace('140','139')], records)

    def test_planes_and_tiles(self):
        plan = (431-1)//32 | (31 << 4) | (27 << 9)
        lines = self.log[:7]+[f'TILES 8 0 {plan}']+self.log[7:]+[f'TILES 9 16384 {plan+16384}']
        self.assertEqual(len(check(lines, 'parallel')), 2)
        for bad in [f'TILES 9 0 {plan+1}', f'TILES 9 32768 {plan}', 'TILES 10 0 0']:
            with self.assertRaises(ValueError):
                check(lines[:-1]+[bad], 'parallel')
        jobs = ['BJOB 10 0 120 10 40 5 50 10', 'BJOB 11 1 130 20 40 5 50 10',
                'BATCH_RUN 10 256 256 256 8 2 1 1 400 130 600 0.0002 0.01']
        self.assertEqual(len(check(lines+jobs, 'parallel')), 2)
        for old, new in [('11 1', '11 2'), ('130 600', '129 600'), ('0.0002 0.01', 'nan 0.01')]:
            with self.assertRaises(ValueError):
                check(lines+[j.replace(old,new) for j in jobs], 'parallel')
        with self.assertRaises(ValueError):
            check(lines+jobs[:-1], 'parallel')


class MetalPort(unittest.TestCase):
    def test_experiment_is_isolated(self):
        from tools.EldenMetalNPU.runtime import driver

        for isolated, reference in [(False, False), (True, True)]:
            with self.assertRaisesRegex(ValueError, 'isolated'):
                driver.build(None, None, None, None, isolated, reference, True)

    def test_wrong_source_does_not_write_to_output(self):
        from tempfile import TemporaryDirectory
        from tools.EldenMetalNPU.runtime import driver

        with TemporaryDirectory() as tmp:
            root = Path(tmp) / 'source'
            root.mkdir()
            out = Path(tmp) / 'experiment'
            with self.assertRaisesRegex(ValueError, driver.PIN):
                driver.stage(root, out, trial=True)
            self.assertFalse(out.exists())
            with self.assertRaisesRegex(ValueError, 'outside'):
                driver.stage(root, root / 'experiment', trial=True)
