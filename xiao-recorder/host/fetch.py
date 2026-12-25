#!/usr/bin/env python3
"""Copy new recordings off the XIAO and turn them into a cpap-relay style spool.

DIR/raw/*.log               exact copies of the files on the card
DIR/spool/blocks/*.cds1s    one file per minute of machine time
DIR/spool/events.jsonl      events the machine scored

Each minute file's mtime is the true (NTP) time of its last block, so the
difference between the two is the error of the machine's clock.

The recorder turns Wi-Fi off during therapy, so not reaching it is normal; that
exits with status 75. Nothing is ever deleted from the card; a nearly full one
exits with status 1.
"""
import argparse
import bisect
import http.client
import json
import os
from pathlib import Path
import struct
import sys
import urllib.error
import urllib.parse
import urllib.request
import zlib

MINUTE_MS = 60_000
MAX_RECORD = 65536
UNREACHABLE = 75
LOW_SPACE = 60_000_000      # about ten nights


class Recorder:
    def __init__(self, host, token):
        self.base, self.token = f"http://{host}", token

    def get(self, path, **query):
        url = self.base + path + ("?" + urllib.parse.urlencode(query) if query else "")
        request = urllib.request.Request(url, headers={"Authorization": f"Bearer {self.token}"})
        with urllib.request.urlopen(request, timeout=20) as reply:
            try:
                return reply.read()
            except http.client.IncompleteRead as cut:
                if path != "/file":
                    raise
                return cut.partial     # the next run continues from here


def write(path, data):
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)


def download(recorder, raw):
    """Append whatever is new. Returns False if a file is still incomplete."""
    complete = True
    for name, size in sorted(json.loads(recorder.get("/files")).items()):
        if not name.endswith(".log") or "/" in name:
            continue
        path = raw / name
        have = path.stat().st_size if path.exists() else 0
        if size > have:
            data = recorder.get("/file", name=name, **{"from": have})
            with open(path, "ab") as f:
                f.write(data)
            print(f"{name}: {len(data)} new bytes")
        complete &= size <= path.stat().st_size if path.exists() else size == 0
    return complete


def bodies(data):
    """Yield each intact record's body. Yields the number of bytes skipped, as
    an int, wherever damage had to be stepped over."""
    at = skipped = 0
    while at + 8 <= len(data):
        size, crc = struct.unpack_from("<II", data, at)
        body = data[at + 8:at + 8 + size]
        if 4 <= size <= MAX_RECORD and len(body) == size and zlib.crc32(body) == crc:
            if skipped:
                yield skipped
                skipped = 0
            yield body
            at += 8 + size
        else:
            at, skipped = at + 1, skipped + 1


def block_times(body):
    interval, start, slen = struct.unpack_from("<HQB", body, 6)
    count, = struct.unpack_from("<H", body, 17 + slen + 2)
    return start, start + count * interval


def existing(path):
    """The blocks already in a minute file, by start time."""
    blocks, data, at = {}, path.read_bytes() if path.exists() else b"", 0
    while at < len(data):
        size, = struct.unpack_from("<I", data, at)
        body = data[at + 4:at + 4 + size]
        blocks[block_times(body)[0]] = body
        at += 4 + size
    return blocks


def load_clock(path):
    if not path.exists():
        return {}
    return {int(m): int(u) for m, u in (line.split(",") for line in path.read_text().split())}


def convert(root):
    """Fold raw files that have grown into the spool. Returns False if they
    have to wait for a clock reading."""
    raw, spool = root / "raw", root / "spool"
    (spool / "blocks").mkdir(parents=True, exist_ok=True)
    state_path = root / "converted.json"
    state = json.loads(state_path.read_text()) if state_path.exists() else {}
    changed = {p.name: p.stat().st_size for p in sorted(raw.glob("*.log"))}
    changed = {n: size for n, size in changed.items() if state.get(n) != size}
    if not changed:
        return True
    minutes, events, clock_new = {}, [], {}
    for name in changed:
        for body in bodies((raw / name).read_bytes()):
            if isinstance(body, int):
                print(f"{name}: skipped {body} damaged bytes", file=sys.stderr)
            elif body[:4] == b"CDS1":
                start, _ = block_times(body)
                minutes.setdefault(start // MINUTE_MS, {})[start] = body
            elif body[:4] == b"EVNT":
                events.append(body[4:].decode())
            elif body[:4] == b"TIME":
                machine, utc = struct.unpack_from("<QQ", body, 4)
                clock_new[machine] = utc
                minutes.setdefault(machine // MINUTE_MS, {})

    events_path = spool / "events.jsonl"
    known = events_path.read_text().splitlines() if events_path.exists() else []
    fresh = [e for e in dict.fromkeys(events) if e not in set(known)]
    if fresh:
        write(events_path, "".join(e + "\n" for e in known + fresh).encode())

    clock_path = root / "clock.csv"
    clock = load_clock(clock_path)
    if clock_new.items() - clock.items():
        clock |= clock_new
        write(clock_path, "".join(f"{m},{u}\n" for m, u in sorted(clock.items())).encode())
    if minutes and not clock:
        # Without one NTP reading the true time is unknown. Try again next run.
        print("no clock reading yet; recordings are kept in raw/", file=sys.stderr)
        return False

    samples = sorted(clock)
    for minute, blocks in sorted(minutes.items()):
        path = spool / "blocks" / f"{minute * MINUTE_MS:015d}.cds1s"
        blocks = existing(path) | blocks
        if not blocks:
            continue
        data = b"".join(struct.pack("<I", len(b)) + b for _, b in sorted(blocks.items()))
        end = block_times(blocks[max(blocks)])[1]
        i = bisect.bisect(samples, end)
        nearest = min(samples[max(0, i - 1):i + 1], key=lambda m: abs(m - end))
        true_ns = (end + clock[nearest] - nearest) * 1_000_000
        if not path.exists() or path.read_bytes() != data:
            write(path, data)
        os.utime(path, ns=(true_ns, true_ns))

    write(state_path, json.dumps(state | changed).encode())
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dir", type=Path)
    parser.add_argument("--host", default="as11-xiao.local")
    parser.add_argument("--token-file", type=Path, required=True)
    args = parser.parse_args()
    (args.dir / "raw").mkdir(parents=True, exist_ok=True)
    status = 0
    try:
        recorder = Recorder(args.host, args.token_file.read_text().strip())
        if not download(recorder, args.dir / "raw"):
            print("a download was cut short; the next run continues it", file=sys.stderr)
            status = UNREACHABLE
        free = json.loads(recorder.get("/status"))["card"]["free_bytes"]
        if free < LOW_SPACE:
            print(f"the card is nearly full ({free // 1_000_000} MB left)", file=sys.stderr)
            status = 1
    except urllib.error.HTTPError as e:
        sys.exit(f"The recorder answered {e.code} {e.reason}")
    except (OSError, http.client.HTTPException) as e:
        print(f"recorder not reachable ({e}); normal during therapy", file=sys.stderr)
        status = UNREACHABLE
    if not convert(args.dir):
        status = status or 1
    sys.exit(status)


if __name__ == "__main__":
    main()
