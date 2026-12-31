"""The card report on made-up records."""
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

from card_report import report


def record(body):
    return struct.pack("<II", len(body), zlib.crc32(body)) + body


def block(start, serial=b"TEST0000001"):
    return record(b"CDS1\x01\x01" + struct.pack("<HQB", 40, start, len(serial)) + serial
                  + struct.pack("<BBH", 1, 1, 25) + bytes(50))


class Report(unittest.TestCase):
    def read(self, data):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "0000000a-0000.log"
            path.write_bytes(data)
            return report([path])

    def test_counts_time_holes_and_lockouts(self):
        lockout = {"why": "lockout", "gate": "send-failed"}
        data = b"".join(block(i * 1000) for i in range(60)) + block(65000) + block(65000)
        data += record(b"STAT" + json.dumps(lockout).encode()) + record(b"TIME" + bytes(16)) + b"cut"
        summary, status = self.read(data)
        self.assertEqual((1.0, 1, 5.0, "present", 1, "send-failed"), tuple(summary[k] for k in (
            "recorded_min", "holes", "longest_hole_s", "serial", "clock_readings", "lockout")))
        self.assertEqual([lockout], status)
        self.assertNotIn("TEST", json.dumps(summary))

    def test_tells_a_missing_serial_and_two_machines(self):
        self.assertEqual("none", self.read(block(0, b""))[0]["serial"])
        self.assertEqual("MIXED", self.read(block(0) + block(1000, b"TEST0000002"))[0]["serial"])


if __name__ == "__main__":
    unittest.main()
