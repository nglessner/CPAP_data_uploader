"""The bench stand-in on a clock of its own: no adapter, no bus."""
import argparse
import json
import os
import pty
import re
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

import airsense_sim as sim

FLOW = sim.READS["StartStream"][0]
POWER = sim.READS["StartStream"][1]


class Bench:
    def __init__(self, plan=((10, "Standby"), (3600, "Therapy"), (60, "Standby")), **faults):
        self.now, self.nid, self.joiner = 1000.0, 0, sim.Joiner()
        self.machine = sim.AirSense(self.now, plan, **faults)
        self.messages, self.others = [], []

    def run(self, seconds):
        end = self.now + seconds
        while self.machine.next() <= end:
            self.now = max(self.now, self.machine.next())
            for cid, payload in self.machine.due(self.now):
                self.others.append(cid) if cid != sim.ANSWER else None
                body = self.joiner.add(payload) if cid == sim.ANSWER else None
                if body:
                    self.messages.append((self.now, json.loads(body)))
        self.now = end

    def ask(self, method, params=None):
        self.nid += 1
        request = {"jsonrpc": "1.0", "method": method, "id": self.nid}
        if params is not None:
            request["params"] = params
        for payload in sim.frames(json.dumps(request).encode()):
            self.machine.hear(payload, self.now)
        self.run(0.05)
        return next((m for _, m in self.messages if m.get("id") == self.nid), None)

    def reports(self, stream):
        return [(t, m["params"]) for t, m in self.messages
                if m.get("method") == "StreamData" and m["params"]["streamId"] == stream]


class AirSense(unittest.TestCase):
    def test_starts_with_its_log_and_then_the_start_notice(self):
        b = Bench()
        b.run(1)
        self.assertEqual([sim.LOG] * 40 + [sim.START], b.others)
        self.assertEqual([], b.messages)

    def test_streams_only_in_therapy_at_the_real_rate(self):
        b = Bench()
        self.assertEqual(3, len(b.ask("SubscribeEvent", {"dataIds": list(sim.NOTICES)})["result"]["dataIds"]))
        stream = b.ask("StartStream", FLOW)["result"]["streamId"]
        b.run(9)
        self.assertEqual([], b.reports(stream))
        b.run(61)
        got = b.reports(stream)
        self.assertAlmostEqual(300, len(got), delta=3)
        self.assertEqual({13}, {len(p["data"]) for _, p in got})
        self.assertAlmostEqual(0.2, got[-1][0] - got[-2][0], places=3)
        self.assertEqual(["TherapyStart", "Therapy"],
                         [next(iter(m["params"]["events"][0].values())) for _, m in b.messages
                          if m.get("method") == "EventNotification"])

    def test_the_last_stream_asked_for_wins(self):
        b = Bench(plan=((60, "Therapy"),))
        first = b.ask("StartStream", FLOW)["result"]["streamId"]
        b.run(5)
        second = b.ask("StartStream", POWER)["result"]["streamId"]
        before = len(b.reports(first))
        b.run(5)
        self.assertEqual(before, len(b.reports(first)))
        self.assertEqual(5, len(b.reports(second)))

    def test_faults(self):
        b = Bench(lose=4, refuse=5)
        answers = [b.ask("Get", ["FGState"]) for _ in range(20)]
        self.assertEqual(5, answers.count(None))
        self.assertEqual(3, sum("error" in a for a in answers if a))  # one of four was lost
        b = Bench(plan=((900, "Therapy"),), steal=5)
        stream = b.ask("StartStream", FLOW)["result"]["streamId"]
        b.run(600)
        self.assertAlmostEqual(1300, b.reports(stream)[-1][0], delta=1)

    def test_anything_but_the_docks_reads_ends_the_run(self):
        for method, params in (("Set", {"x": 1}), ("Get", ["Other"]), ("StartStream", {"dataIds": ["_RFL"]}),
                               ("GetVersion", {})):
            with self.assertRaises(sim.Stop):
                Bench().ask(method, params)
        with self.assertRaises(sim.Stop):
            Bench().machine.hear(b"\x03junk", 1000)

    def test_knows_exactly_what_the_dock_asks(self):
        source = (Path(__file__).parents[1] / "lib/dock/dock_can.cpp").read_text()
        asked = [json.loads("{" + p + "}")["params"] for p in re.findall(r'params = R"\(,(.*)\)";', source)]
        known = [p for params in sim.READS.values() for p in params if p is not None]
        key = lambda p: json.dumps(p, sort_keys=True)
        self.assertEqual(sorted(known, key=key), sorted(asked, key=key))

    def test_a_capture_gives_the_shape_but_no_identity(self):
        def line(kind, o):
            return "1.0 %s %s\n" % (kind, json.dumps(json.dumps(o)))
        with tempfile.NamedTemporaryFile("w", suffix=".log") as f:
            f.write(line("SEND", {"id": 1, "method": "GetVersion"}))
            f.write(line("382", {"id": 1, "result": {"Software": "made up"}}))
            f.write(line("382", {"method": "StreamData", "params": {
                "streamId": 77, "startTime": "2001-01-01T00:00:00.000Z", "intervalMs": 40,
                "data": [{"PatientFlow": [1, 2, 3, 4, 5]}]}}))
            f.write("1.0 796 \"cut")
            f.flush()
            b = Bench(plan=((60, "Therapy"),), capture=sim.load_capture(f.name))
        self.assertEqual({"Software": "made up"}, b.ask("GetVersion")["result"])
        self.assertEqual({"SerialNumber": sim.SERIAL}, b.ask("Get", ["SerialNumber"])["result"])
        stream = b.ask("StartStream", FLOW)["result"]["streamId"]
        b.run(2)
        report = b.reports(stream)[0][1]
        self.assertEqual([{"PatientFlow": [1, 2, 3, 4, 5]}], report["data"])
        self.assertTrue(report["startTime"].startswith("1970-"))


class Guards(unittest.TestCase):
    def test_refuses_the_airsense_firmware(self):
        for version in ("", "canable2-84b1b59-dirty-AS11REQ", "canable2-x-silentfix-RO"):
            with self.assertRaises(sim.Stop):
                sim.check_version(version)
        sim.check_version("canable2-84b1b59 github.com/x")

    def test_leaves_the_bus_when_it_hears_an_airsense(self):
        host, device = pty.openpty()
        adapter = sim.Adapter(os.ttyname(device))
        seen = b""

        def firmware():
            nonlocal seen
            while not seen.endswith(b"O\r"):
                seen += os.read(host, 100)
                if seen.endswith(b"V\r"):
                    os.write(host, b"canable2-stock\r")
            os.write(host, b"t79621234\r")
            while not seen.endswith(b"O\rC\r"):
                seen += os.read(host, 100)
        t = threading.Thread(target=firmware, daemon=True)
        t.start()
        args = argparse.Namespace(replay=None, minutes="1,1,1", loops=1, lose=0, refuse=0, steal=0, restart=0)
        with self.assertRaisesRegex(sim.Stop, "unplug"):
            sim.run(adapter, args)
        t.join(2)
        self.assertEqual(b"C\rV\rS8\rM0\rO\rC\r", seen)
        self.assertNotIn(b"t", seen)

    def test_needs_the_dummy_bus_said_aloud(self):
        with mock.patch("sys.argv", ["airsense_sim.py"]), mock.patch("sys.stderr"), self.assertRaises(SystemExit):
            sim.main()


if __name__ == "__main__":
    unittest.main()
