"""Run with: python3 -m unittest discover -s host"""
import json
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

import fetch

T0 = 1_800_000_000_000 // 60_000 * 60_000


def block(start):
    head = b"CDS1" + struct.pack("<BBHQB", 1, 1, 40, start, 3) + b"123"
    return head + struct.pack("<BBH25h", 1, 0, 25, *range(25))


def record(body):
    return struct.pack("<II", len(body), zlib.crc32(body)) + body


def clock(machine, offset):
    return record(b"TIME" + struct.pack("<QQ", machine, machine + offset))


class Card:
    """Serves files like the recorder, optionally cutting a download short."""

    def __init__(self, files, limit=None):
        self.files, self.limit = files, limit

    def get(self, path, **query):
        if path == "/files":
            return json.dumps({n: len(d) for n, d in self.files.items()}).encode()
        return self.files[query["name"]][query["from"]:][:self.limit]


class FetchTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        (self.root / "raw").mkdir()

    def run_with(self, files, limit=None):
        complete = fetch.download(Card(files, limit), self.root / "raw")
        fetch.convert(self.root)
        return complete

    def minutes(self):
        return sorted((self.root / "spool/blocks").glob("*.cds1s"))

    def starts(self):
        return [s for p in self.minutes() for s in sorted(fetch.existing(p))]

    def test_grows_across_runs_into_minute_files_with_true_mtimes(self):
        first = b"".join(record(block(T0 + i * 1000)) for i in range(50)) + clock(T0 + 50_000, -391_600)
        event = b'{"event":"HypopneaObstructive","reportTime":"2027-01-15T08:00:01.000Z"}'
        more = record(b"EVNT" + event) + b"".join(record(block(T0 + i * 1000)) for i in range(50, 70))
        self.run_with({"a-0000.log": first})
        # The second file repeats a block, as after a card error.
        self.run_with({"a-0000.log": first + more, "a-0001.log": record(block(T0 + 69_000))})
        self.assertEqual(self.starts(), [T0 + i * 1000 for i in range(70)])
        self.assertEqual([p.name for p in self.minutes()], [f"{T0:015d}.cds1s", f"{T0 + 60_000:015d}.cds1s"])
        self.assertEqual([round(p.stat().st_mtime * 1000) for p in self.minutes()],
                         [T0 + 60_000 - 391_600, T0 + 70_000 - 391_600])
        self.assertEqual((self.root / "spool/events.jsonl").read_bytes(), event + b"\n")

    def test_a_cut_short_download_continues(self):
        data = clock(T0, 0) + b"".join(record(block(T0 + i * 1000)) for i in range(10))
        self.assertFalse(self.run_with({"a-0000.log": data}, limit=500))
        self.assertTrue(self.run_with({"a-0000.log": data}))
        self.assertEqual(self.starts(), [T0 + i * 1000 for i in range(10)])

    def test_damage_costs_only_the_damaged_record(self):
        parts = [record(block(T0 + i * 1000)) for i in range(5)]
        parts[2] = parts[2][:40] + b"\xff" + parts[2][41:]
        parts[4] = parts[4][:30]    # power cut
        self.run_with({"a-0000.log": clock(T0, 0) + b"".join(parts)})
        self.assertEqual(self.starts(), [T0, T0 + 1000, T0 + 3000])

    def test_waits_for_a_clock_reading(self):
        files = {"a-0000.log": record(block(T0))}
        fetch.download(Card(files), self.root / "raw")
        self.assertFalse(fetch.convert(self.root))
        self.assertEqual(self.minutes(), [])
        self.run_with(files | {"a-0001.log": clock(T0 + 1000, 5000)})
        self.assertEqual(self.minutes()[0].stat().st_mtime * 1000, T0 + 6000)


if __name__ == "__main__":
    unittest.main()
