"""The night measurement against the bench stand-in. No adapter, no bus."""
import json
import unittest

import airsense_sim as sim
from can_night import Night


def measure(seconds, plan, **faults):
    now, joiner, sent = 1000.0, sim.Joiner(), []
    machine = sim.AirSense(now, plan, **faults)
    night = Night(sent.append)
    end = now + seconds
    while now < end:
        now += 0.02
        for body in sent:
            for payload in sim.frames(body):
                machine.hear(payload, now)
        sent.clear()
        for cid, payload in machine.due(now):
            body = joiner.add(payload) if cid == sim.ANSWER else None
            if body:
                o = json.loads(body)
                night.note(o, now) if "method" in o else night.reply(o, now)
        night.tick(now)
    return night.summary(now)


class Measurement(unittest.TestCase):
    def test_a_clean_night(self):
        s = measure(1000, ((60, "Standby"), (900, "Therapy"), (60, "Standby")))
        self.assertEqual((0, 0, 0, 0), (s["lost"], s["late"], s["refused"], s["stalls"]))
        self.assertGreater(s["requests"], 490)
        self.assertAlmostEqual(15, s["therapy_min"], delta=0.1)
        self.assertAlmostEqual(15, s["recorded_min"], delta=0.1)
        self.assertEqual(1, s["stream_starts"])
        self.assertEqual(100, s["missing_percent"]["SpO2"])
        self.assertEqual(0, s["missing_percent"]["PatientFlow"])
        self.assertNotIn(sim.SERIAL, json.dumps(s))

    def test_goes_on_after_lost_replies_and_stalls_and_counts_them(self):
        s = measure(1000, ((1000, "Therapy"),), lose=10, refuse=15, steal=4)
        self.assertAlmostEqual(s["requests"] / 10, s["lost"], delta=2)
        self.assertGreater(s["refused"], 20)
        self.assertGreaterEqual(s["stalls"], 3)
        self.assertGreater(s["recorded_min"], 15.5)

    def test_late_replies_are_not_called_lost_only(self):
        n = Night(lambda body: None)
        n.tick(0)
        n.tick(1.5)
        n.reply({"id": 1001, "result": {}}, 1.8)
        s = n.summary(2)
        self.assertEqual((1, 1, 1800), (s["lost"], s["late"], s["late_max_ms"]))


if __name__ == "__main__":
    unittest.main()
