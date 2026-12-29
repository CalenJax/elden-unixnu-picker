# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check a two-device AirDrop discovery trial in Everyone mode.

With only this pair nearby, open AirDrop on both devices. Capture the same
fresh interval on each with /usr/bin/log show --style compact --info
--start ... --end ... --predicate 'category BEGINSWITH "AirDropNW" OR
category == "Server.LE.Advertise"'. Run on the host with TABLET_LOG MAC_LOG.
"""
import argparse
from pathlib import Path
import re
import unittest


class AirDropDiscoveryTest(unittest.TestCase):
    def test_tablet_advertising(self):
        request = "AirDropNW.BLE] Starting Type 5 advertisement for AirDrop"
        _, found, attempt = tablet.rpartition(request)
        self.assertTrue(found, "capture a fresh AirDrop browse on the tablet")
        self.assertTrue(
            "Server.LE.Advertise] Started advertising successfully status=0" in attempt,
            "bluetoothd did not confirm advertising after the tablet's last AirDrop request",
        )

    def check_discovery(self, sender, receiver):
        self.assertTrue(
            "AirDropNW] Received DISCOVER request" in receiver,
            "receiver did not get a DISCOVER request",
        )
        self.assertTrue(
            re.search(r"AirDropNW\.Discovery\.Bonjour\] Bonjour service .* completed discovery", sender),
            "sender did not complete Bonjour discovery",
        )

    def test_mac_discovers_tablet(self):
        self.check_discovery(mac, tablet)

    def test_tablet_discovers_mac(self):
        self.check_discovery(tablet, mac)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tablet_log", type=Path)
    parser.add_argument("mac_log", type=Path)
    args = parser.parse_args()
    tablet = args.tablet_log.read_text()
    mac = args.mac_log.read_text()
    unittest.main(argv=[__file__])
