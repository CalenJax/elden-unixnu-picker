# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check one physical power-key cycle using two captures of
sysctl -n kern.boottime machdep.sm8750_sleep, taken before sleep and after wake.

Run on the host: python3 tests/powerkey_wake_smoke.py BEFORE AFTER
"""
import argparse
from pathlib import Path
import re
import unittest


class PowerKeyWakeTest(unittest.TestCase):
    def test_powerkey_wake(self):
        def capture(path):
            raw = path.read_text()
            boot = re.search(r"\{ sec = \d+, usec = \d+ \}", raw)
            self.assertIsNotNone(boot, f"{path}: missing kern.boottime")
            sleep = re.search(r"on; state 3, .*", raw)
            self.assertIsNotNone(sleep, f"{path}: missing state 3 sleep statistics")
            counters = {}
            for name in ("suspends", "aborted", "power-key", "cxsd", "ddr"):
                match = re.search(rf"\b{name}\s+(\d+)\b", sleep[0])
                self.assertIsNotNone(match, f"{path}: missing {name} counter")
                counters[name] = int(match[1])
            return boot[0], counters, sleep[0]

        before_boot, before, _ = capture(args.before)
        after_boot, after, last = capture(args.after)
        self.assertEqual(after_boot, before_boot, "tablet restarted")
        self.assertEqual(after["aborted"], before["aborted"], "sleep aborted")
        self.assertEqual(after["suspends"] - before["suspends"], 1, "expected one system suspend")
        self.assertEqual(after["power-key"] - before["power-key"], 1, "expected one power-key wake")
        self.assertRegex(last, r"last [1-9]\d* ms by power-key,")
        for name in ("cxsd", "ddr"):
            self.assertGreater(after[name], before[name], f"no new {name} entries")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    args = parser.parse_args()
    unittest.main(argv=[__file__])
