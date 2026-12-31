#!/usr/bin/env python3
"""What a dock's card holds: recorded time, holes, and the dock's own status records.

    python3 host/card_report.py /path/to/card/as11 [BOOT]

Reads the *.log files only. Prints numbers and status records, no recordings and no
serial number. Without BOOT it reports the boot with the newest file.
"""
import json
from pathlib import Path
import sys

from fetch import block_times, bodies


def report(files):
    times, clock, events, serials, status, damaged = {}, 0, 0, set(), [], 0
    for path in files:
        for body in bodies(path.read_bytes()):
            if isinstance(body, int):
                damaged += body
            elif body[:4] == b"CDS1":
                start, end = block_times(body)
                times[start] = end
                serials.add(body[17:17 + body[16]])
            elif body[:4] == b"STAT":
                status.append(json.loads(body[4:]))
            clock += not isinstance(body, int) and body[:4] == b"TIME"
            events += not isinstance(body, int) and body[:4] == b"EVNT"
    starts = sorted(times)
    holes = [b - times[a] for a, b in zip(starts, starts[1:]) if b - times[a] > 40]
    return {
        "files": len(files),
        "recorded_min": round(sum(times[s] - s for s in starts) / 60000, 1),
        "holes": len(holes), "holes_s": round(sum(holes) / 1000, 1),
        "longest_hole_s": round(max(holes, default=0) / 1000, 1),
        "serial": "none" if serials <= {b""} else "present" if len(serials) == 1 else "MIXED",
        "clock_readings": clock, "events": events, "damaged_bytes": damaged,
        "lockout": next((s["gate"] for s in status if s["why"] == "lockout"), None),
    }, status


def main():
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    logs = sorted(Path(sys.argv[1]).glob("*.log"))
    if not logs:
        sys.exit("no .log files there")
    boot = sys.argv[2] if len(sys.argv) == 3 else max(logs, key=lambda p: p.stat().st_mtime).name[:8]
    summary, status = report([p for p in logs if p.name.startswith(boot + "-")])
    for s in status:
        print(json.dumps(s))
    print(json.dumps({"boot": boot} | summary, indent=1))


if __name__ == "__main__":
    main()
