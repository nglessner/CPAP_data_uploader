#!/usr/bin/env python3
"""Stand in for an AirSense on a bench bus, so a dock can be left to run for a night.

    python3 host/airsense_sim.py --dummy-bus --minutes 5,480,30 --loops 1

For a CANable with its stock slcan firmware and a dummy bus only: this adapter, the
dock, 120 ohm at both ends. It acknowledges and sends as an AirSense does, so it must
never share a bus with a real one. It stops when it hears one, but by then it has
already acknowledged a frame: check the plug, not the script.

It starts as the machine does: its log on 0x796, which the adapter repeats until the
dock acknowledges it, then 0x2C8. It answers the dock's fixed reads on 0x382, streams
25 Hz samples five times a second and the heater currents once a second. A method the
dock should never use stops the run. Values are invented. With --replay a private
capture made by ask.py supplies the shape and size of the answers; nothing from it is
shown or written, and the serial number stays invented.

Faults to try: --lose N and --refuse N spoil one reply in N, --steal M takes the stream
away every M minutes, --restart M switches the stand-in off for 10 s after M minutes.
The dock must record through the first three. It must lock out on the last.
"""
import argparse
import collections
import glob
import heapq
import itertools
import json
import math
import os
import select
import sys
import time
import tty
import zlib
from datetime import datetime, timezone

ASK, ANSWER, START, LOG = 0x383, 0x382, 0x2C8, 0x796
SERIAL = "TEST0000001"
FAST = ("_RFL", "_MKP", "_MKF", "_MKI", "_MKE", "_LKF", "_RR2", "_TD2", "_MV2", "_SNI", "_FFL", "_HRT", "_SAO")
POWER = ("_HCL", "_HTL", "_APC", "_ATC", "_PCS", "_TCS", "_CUR", "_HPT")
NOTICES = ("FGState", "TherapyEvents-RespiratoryEvents", "UsageEvents-TherapyStatusEvents")
READS = {
    "GetVersion": [None],
    "GetDateTime": [None],
    "Get": [["FGState"], ["SerialNumber"]],
    "SubscribeEvent": [{"dataIds": list(NOTICES)}],
    "StartStream": [
        {"dataIds": list(FAST), "sampleIntervalMs": 40, "reportIntervalMs": 200},
        {"dataIds": list(POWER), "sampleIntervalMs": 1000, "reportIntervalMs": 1000},
    ],
}


class Stop(Exception):
    pass


def frames(body):
    """A message as the payloads of its CAN frames."""
    if len(body) <= 7:
        return [b"\x03" + body]
    rest = [body[i:i + 7] for i in range(3, len(body), 7)]
    return ([b"\x01" + zlib.crc32(body).to_bytes(4, "little") + body[:3]]
            + [(b"\x02" if i == len(rest) - 1 else b"\x00") + r for i, r in enumerate(rest)])


class Joiner:
    """Messages from CAN payloads. None until one is complete and intact."""

    def __init__(self):
        self.crc, self.body = None, b""

    def add(self, d):
        kind = d[0] & 3 if d else 0
        if kind == 3:
            return d[1:]
        if kind == 1:
            self.crc, self.body = int.from_bytes(d[1:5], "little"), d[5:]
        elif self.crc is not None:
            self.body += d[1:]
            if kind == 2:
                ok, self.crc = zlib.crc32(self.body) == self.crc, None
                return self.body if ok else None
        return None


def iso(t):
    return datetime.fromtimestamp(t, timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def load_capture(path):
    """Answers and stream reports of an ask.py log, by what was asked."""
    asked, answers, reports = {}, {}, collections.defaultdict(list)
    with open(path, errors="replace") as f:
        lines = f.readlines()
    for line in lines:
        try:
            _, kind, text = line.split(" ", 2)
            o = json.loads(json.loads(text))
        except ValueError:
            continue
        if kind == "SEND":
            asked[o["id"]] = o["method"]
        elif kind == "382" and o.get("method") == "StreamData":
            p = o["params"]
            if p.get("intervalMs") in (40, 1000):
                reports[p["intervalMs"]].append(p)
        elif kind == "382" and asked.get(o.get("id")) == "GetVersion" and "result" in o:
            answers["GetVersion"] = o["result"]
    return answers, reports


class AirSense:
    """The machine's side of the bus. `now` is given, so tests need no clock."""

    def __init__(self, now, plan, lose=0, refuse=0, steal=0, capture=({}, {}), ahead=240):
        self.queue, self.order = [], itertools.count()
        self.lose, self.refuse, self.steal, self.ahead = lose, refuse, steal, ahead
        self.answers, self.reports = capture
        self.counts, self.asked = collections.Counter(), 0
        self.state, self.stream, self.streams, self.subscription = "Standby", None, 0, 0
        self.joiner, began = Joiner(), now
        for i in range(40):
            self.put(now, LOG, b"log %d\r\n" % (i % 10))
        self.put(now, START, b"\x00")
        for seconds, state in plan:
            self.at(now, lambda t, s=state: self.go(t, s))
            now += seconds
        self.over = now
        if steal:
            self.at(began + steal * 60, self.take)

    # --- what is to happen when
    def at(self, t, what):
        heapq.heappush(self.queue, (t, next(self.order), what))

    def put(self, t, cid, payload):
        self.at(t, (cid, payload))

    def due(self, now):
        """Frames to send by now, oldest first."""
        while self.queue and self.queue[0][0] <= now:
            t, _, what = heapq.heappop(self.queue)
            if callable(what):
                what(t)
            else:
                yield what

    def next(self):
        return self.queue[0][0] if self.queue else math.inf

    def say(self, t, message):
        for f in frames(json.dumps(message, separators=(",", ":")).encode()):
            self.put(t, ANSWER, f)

    # --- behaviour
    def go(self, t, state):
        if state == self.state:
            return
        self.state = state
        event = "TherapyStart" if state == "Therapy" else "TherapyStop"
        self.notice(t, "UsageEvents-TherapyStatusEvents", {"event": event, "reportTime": iso(t + self.ahead)})
        self.notice(t, "FGState", {"value": state})

    def notice(self, t, what, event):
        if self.subscription:
            self.say(t, {"jsonrpc": "1.0", "method": "EventNotification", "params": {
                "subscriptionId": self.subscription, "dataId": what, "events": [event]}})

    def take(self, t):
        self.stream = None                     # someone else has it now
        self.streams += 1
        self.counts["streams taken away"] += 1
        self.at(t + self.steal * 60, self.take)

    def hear(self, payload, now):
        body = self.joiner.add(payload)
        if body is None:
            return
        try:
            o = json.loads(body)
            method, params = o["method"], o.get("params")
        except (ValueError, KeyError, TypeError):
            raise Stop("the dock sent something that is not a request") from None
        if params not in READS.get(method, []):
            raise Stop(f"the dock used {method} in a way it never should")
        self.asked += 1
        self.counts[method] += 1
        if self.lose and self.asked % self.lose == 0:
            self.counts["replies lost on purpose"] += 1
            return
        reply = {"jsonrpc": "1.0", "id": o["id"]}
        if self.refuse and self.asked % self.refuse == self.refuse // 2:
            self.counts["requests refused on purpose"] += 1
            reply["error"] = {"code": -32000, "message": "refused by the stand-in"}
        else:
            reply["result"] = self.answer(method, params, now)
        self.say(now + 0.012, reply)

    def answer(self, method, params, now):
        if method == "GetVersion":
            return self.answers.get(method, {"FlowGenerator": {"Software": "invented"}})
        if method == "GetDateTime":
            return {"dateTime": iso(now + self.ahead)}
        if method == "Get":
            return {"FGState": self.state} if params == ["FGState"] else {"SerialNumber": SERIAL}
        valid = [{"dataId": i, "valid": True} for i in params["dataIds"]]
        if method == "SubscribeEvent":
            self.subscription += 1
            return {"subscriptionId": self.subscription, "dataIds": valid}
        self.streams += 1
        self.stream = self.streams             # one at a time: the last asked for
        self.at(now + params["reportIntervalMs"] / 1000,
                lambda t, i=self.stream, ms=params["sampleIntervalMs"]: self.report(t, i, ms, 0))
        return {"streamId": self.stream, "dataIds": valid}

    def report(self, t, stream, ms, n):
        if self.stream != stream:
            return
        step = 0.2 if ms == 40 else 1.0
        if ms == 1000 or self.state == "Therapy":
            recorded = self.reports.get(ms)
            data = recorded[n % len(recorded)]["data"] if recorded else self.invent(t, ms)
            self.say(t, {"jsonrpc": "1.0", "method": "StreamData", "params": {
                "streamId": stream, "startTime": iso(t + self.ahead - step), "intervalMs": ms, "data": data}})
            self.counts["reports"] += 1
        self.at(t + step, lambda u: self.report(u, stream, ms, n + 1))

    @staticmethod
    def invent(t, ms):
        if ms == 1000:
            return [{k: [v]} for k, v in (
                ("HumidifierPlateCurrent", 10), ("HeatedTubeCurrent", 0), ("MotorCurrent", 5), ("_APC", 0),
                ("_ATC", 0), ("_PCS", 0), ("_TCS", 0), ("HumidifierPlateTemperature", 30))]
        wave = [math.sin(math.pi / 2 * (t + i * 0.04)) for i in range(5)]
        steady = (("MaskPressure-TwoSecond", 9.0), ("InspiratoryPressure-TwoSecond", 9.0),
                  ("ExpiratoryPressure-TwoSecond", 8.0), ("Leak", 0.05), ("_RR2", 15.0), ("_TD2", 0.4),
                  ("_MV2", 6.0), ("SnoreIndex", 0.1), ("FlowLimitation", 0.1), ("HeartRate", None), ("SpO2", None))
        return ([{"PatientFlow": [round(0.5 * w, 3) for w in wave]},
                 {"MaskPressure": [round(9 + 0.4 * w, 2) for w in wave]}]
                + [{k: [v] * 5} for k, v in steady])


class Adapter:
    """slcan. The stock firmware neither confirms nor refuses a frame."""
    BURST, PAUSE = 24, 0.005                   # it queues 64 frames and drops the rest

    def __init__(self, path):
        self.fd, self.buf = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK), b""
        tty.setraw(self.fd)

    def write(self, data):
        while data:
            select.select([], [self.fd], [], 1)
            try:
                data = data[os.write(self.fd, data):]
            except BlockingIOError:
                pass

    def lines(self, wait):
        if select.select([self.fd], [], [], max(0, wait))[0]:
            data = os.read(self.fd, 65536)
            if not data:
                raise Stop("adapter disconnected")
            *found, self.buf = (self.buf + data.replace(b"\a", b"")).split(b"\r")
            yield from (f.decode("ascii", "replace") for f in found if f)

    def open(self):
        self.write(b"C\rV\r")
        end, version = time.monotonic() + 1, ""
        while time.monotonic() < end:
            version += "".join(self.lines(0.1))
        check_version(version)
        self.on()

    def on(self):
        self.write(b"S8\rM0\rO\r")

    def off(self):
        self.write(b"C\r")

    def send(self, batch):
        for i in range(0, len(batch), self.BURST):
            self.write(b"".join(b"t%03X%d%s\r" % (cid, len(p), p.hex().upper().encode())
                                for cid, p in batch[i:i + self.BURST]))
            time.sleep(self.PAUSE)

    def heard(self, wait):
        """Payloads of the dock's frames. Anything else on the bus ends the run."""
        for l in self.lines(wait):
            if l[0] not in "tTrRdDbB":
                continue
            if l[:4] != "t383":
                self.off()
                raise Stop("a frame that is not the dock's: if an AirSense is on this bus, unplug it now")
            try:
                yield bytes.fromhex(l[5:5 + 2 * int(l[4], 16)])
            except ValueError:
                pass


def check_version(version):
    if not version:
        raise Stop("the adapter did not say what firmware it has")
    if any(mark in version for mark in ("AS11REQ", "-RO", "silentfix")):
        raise Stop("this is the AirSense firmware, which cannot stand in. "
                   "Changing it needs an OK, and has to be undone afterwards")


def run(bus, args):
    capture = load_capture(args.replay) if args.replay else ({}, {})
    if args.replay and not capture[1].get(40):
        raise Stop("the capture holds no 25 Hz stream")
    before, therapy, after = (float(m) * 60 for m in args.minutes.split(","))
    plan = [(before, "Standby"), (therapy, "Therapy"), (after, "Standby")] * args.loops
    bus.open()
    end = time.monotonic() + 3
    while time.monotonic() < end:              # an AirSense would be heard here
        for _ in bus.heard(0.1):
            raise Stop("the dock is already asking: switch it on after this script")
    print("Bus quiet. Give the dock its power now.", flush=True)

    def new():
        return AirSense(time.time(), plan, args.lose, args.refuse, args.steal, capture)

    machine, told = new(), time.time()
    restart = time.time() + args.restart * 60 if args.restart else math.inf
    try:
        while time.time() < machine.over:
            now = time.time()
            if now >= restart:
                restart = math.inf
                print("Switched off for 10 s. The dock must lock out now.", flush=True)
                bus.off()
                time.sleep(10)
                bus.on()
                machine = new()
            bus.send(list(machine.due(now)))
            for payload in bus.heard(min(0.05, machine.next() - time.time())):
                machine.hear(payload, time.time())
            if now - told >= 60:
                told = now
                print(time.strftime("%H:%M:%S"), machine.state, dict(machine.counts), flush=True)
    finally:
        bus.off()
        print("Total", dict(machine.counts), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dummy-bus", action="store_true", required=True,
                        help="you have checked that no AirSense is on this bus")
    parser.add_argument("--port", default="/dev/serial/by-id/*CANable2*")
    parser.add_argument("--minutes", default="5,480,30", help="standby, therapy, standby")
    parser.add_argument("--loops", type=int, default=1)
    parser.add_argument("--replay", help="ask.py log with a 25 Hz stream (private)")
    parser.add_argument("--lose", type=int, default=0, metavar="N")
    parser.add_argument("--refuse", type=int, default=0, metavar="N")
    parser.add_argument("--steal", type=float, default=0, metavar="MIN")
    parser.add_argument("--restart", type=float, default=0, metavar="MIN")
    args = parser.parse_args()
    ports = glob.glob(args.port)
    if len(ports) != 1:
        sys.exit(f"found {len(ports)} adapters, need one")
    try:
        run(Adapter(ports[0]), args)
    except Stop as e:
        sys.exit(f"STOPPED: {e}")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
