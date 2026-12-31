#!/usr/bin/env python3
"""Measure one night on the AirSense's CAN bus: how many replies get lost, how often the
stream stalls, how many samples are missing.

    python3 host/can_night.py ASK_PY --approved --bluetooth-recorder-off [--hours 9]

THIS TALKS TO THE AIRSENSE ALL NIGHT. It needs an OK for that night. ASK_PY is the bench
tool ask.py, whose adapter checks, read-only list and private log it uses. It asks the
dock's reads, polls the state every 2 s and goes on after a lost reply, as the dock does.
A CAN error, or an adapter that does not report what it should, ends it.

It prints numbers only. The log, about 200 MB for a night, holds the recording itself:
it stays in ask.py's private folder.
"""
import argparse
import glob
import importlib.util
import json
import sys
import time

STREAM = {"dataIds": ["_RFL", "_MKP", "_MKF", "_MKI", "_MKE", "_LKF", "_RR2", "_TD2", "_MV2", "_SNI", "_FFL",
                      "_HRT", "_SAO"], "sampleIntervalMs": 40, "reportIntervalMs": 200}
NOTICES = {"dataIds": ["FGState", "TherapyEvents-RespiratoryEvents", "UsageEvents-TherapyStatusEvents"]}
VERSIONS = {"GetVersion": "2.0"}
TIMEOUT, POLL, QUIET, FIRST = 1.0, 2.0, 0.6, 3.0


class Night:
    """Asks and counts. `send` and `now` come from outside, so tests need no bus."""

    def __init__(self, send):
        self.send, self.nid = send, 1000       # apart from ask.py's own numbers
        self.waiting, self.expired = None, {}
        self.asked = self.lost = self.late = self.refused = 0
        self.delays, self.late_delays, self.stalls, self.restarts = [], [], [], 0
        self.state, self.stream, self.heard, self.first, self.began = None, None, 0, False, 0
        self.quiet_since, self.poll_at, self.retry_at, self.misses = None, 0, 0, 0
        self.samples, self.nulls, self.therapy, self.since = {}, {}, 0.0, None
        self.todo = [("SubscribeEvent", NOTICES)]

    def ask(self, method, params, now):
        self.nid += 1
        request = {"jsonrpc": VERSIONS.get(method, "1.0"), "method": method, "id": self.nid, "params": params}
        self.waiting = (self.nid, method, now)
        self.asked += 1
        self.send(json.dumps(request, separators=(",", ":")).encode())

    def tick(self, now):
        if self.waiting and now - self.waiting[2] >= TIMEOUT:
            nid, method, at = self.waiting
            self.lost += 1
            self.expired[nid] = at
            self.waiting = None
            if method == "StartStream":
                self.miss(now)
        if self.stream is not None and now - self.heard > (FIRST if self.first else QUIET):
            self.stream = None
            self.quiet_since = self.quiet_since or self.heard
            self.miss(now)
        if self.waiting:
            return
        if self.todo:
            self.ask(*self.todo.pop(0), now)
        elif self.state == "Therapy" and self.stream is None and now >= self.retry_at:
            self.restarts += 1
            self.ask("StartStream", STREAM, now)
        elif now >= self.poll_at:
            self.poll_at = now + POLL
            self.ask("Get", ["FGState"], now)

    def miss(self, now):
        self.misses += 1
        self.retry_at = now + (0 if self.misses < 2 else min(60, 0.25 * 2 ** min(self.misses - 2, 8)))

    def set_state(self, state, now):
        if state == self.state:
            return
        if self.state == "Therapy":
            self.therapy += now - self.since
            self.stream = self.quiet_since = None
        if state == "Therapy":
            self.since, self.misses, self.retry_at = now, 0, 0
        self.state = state

    def reply(self, o, now):
        nid = o.get("id")
        if nid in self.expired:
            self.late += 1
            self.late_delays.append(now - self.expired.pop(nid))
            return
        if not self.waiting or nid != self.waiting[0]:
            return
        _, method, at = self.waiting
        self.waiting = None
        self.delays.append(now - at)
        result = o.get("result")
        if not isinstance(result, dict):
            self.refused += 1
            if method == "StartStream":
                self.miss(now)
        elif method == "Get":
            self.set_state(result.get("FGState"), now)
        elif method == "StartStream" and self.state == "Therapy":
            self.stream, self.heard, self.first, self.began = result.get("streamId"), now, True, now

    def note(self, o, now):
        p = o["params"]
        if o["method"] == "EventNotification" and p.get("dataId") == "FGState":
            for e in p.get("events", []):
                self.set_state(e.get("value"), now)
        if o["method"] != "StreamData" or p.get("streamId") != self.stream or self.stream is None:
            return
        if self.quiet_since:
            self.stalls.append(now - self.quiet_since)
            self.quiet_since = None
        self.heard, self.first = now, False
        if now - self.began > 300:
            self.misses = 0
        for item in p["data"]:
            for k, v in item.items():
                self.samples[k] = self.samples.get(k, 0) + len(v)
                self.nulls[k] = self.nulls.get(k, 0) + sum(x is None for x in v)

    def summary(self, now):
        therapy = self.therapy + (now - self.since if self.state == "Therapy" else 0)
        flow = self.samples.get("PatientFlow", 0) * 0.04
        delays = sorted(self.delays) or [0]
        return {
            "requests": self.asked, "lost": self.lost, "late": self.late, "refused": self.refused,
            "reply_ms": {"median": round(1000 * delays[len(delays) // 2]), "max": round(1000 * delays[-1])},
            "late_max_ms": round(1000 * max(self.late_delays, default=0)),
            "therapy_min": round(therapy / 60, 1), "recorded_min": round(flow / 60, 1),
            "stalls": len(self.stalls), "longest_stall_s": round(max(self.stalls, default=0), 1),
            "stream_starts": self.restarts,
            # The server refuses a session with over 1 % missing in any channel but the last two.
            "missing_percent": {k: round(100 * self.nulls[k] / n, 2) for k, n in self.samples.items() if n},
        }


def run(tool, hours):
    paths = glob.glob(tool.PORT)
    if len(paths) != 1:
        sys.exit(f"found {len(paths)} adapters, need one")
    bus = tool.Bus(paths[0])

    def send(body):
        for f in tool.frames(body):
            bus.cmd(b"t383%d" % len(f) + f.hex().upper().encode())

    night, problem = Night(send), None
    try:
        bus.open()                             # proves HW=MON and a clean bus before it takes part
        end = time.time() + hours * 3600
        checked = told = time.time()
        while time.time() < end:
            bus.pump(0.02)
            now = time.time()
            while bus.notes:
                n = bus.notes.pop(0)
                night.note(n, n["at"])
            for nid in list(bus.replies):
                night.reply(bus.replies.pop(nid), now)
            night.tick(now)
            if now - checked >= 60:
                checked = now
                bus.check("HW=NORMAL")
            if now - told >= 900:
                told = now
                print(time.strftime("%H:%M"), json.dumps(night.summary(now)), flush=True)
    except tool.Stop as e:
        problem = str(e)
    except KeyboardInterrupt:
        problem = "stopped by hand"
    finally:
        result = night.summary(time.time()) | {"damaged_messages": bus.bad, "ended": problem or "on time"}
        bus.close()
        print(json.dumps(result, indent=1), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("ask_py")
    parser.add_argument("--hours", type=float, default=9)
    parser.add_argument("--approved", action="store_true", required=True, help="this night has an OK")
    parser.add_argument("--bluetooth-recorder-off", action="store_true", required=True,
                        help="it is unplugged: two recorders take the stream from each other")
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location("ask", args.ask_py)
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    run(tool, args.hours)


if __name__ == "__main__":
    main()
