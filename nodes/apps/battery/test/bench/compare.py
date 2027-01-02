# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

"""Replay candump -L through battery.d in capture time, without a CAN socket."""
import argparse
import csv
import json
import math
import re
import struct
import subprocess
import sys
from pathlib import Path

REPLAY = Path(__file__).resolve().with_name("replay")
LINE = re.compile(r"\((\d+)\.(\d{6})\)\s+(\S+)\s+([0-9A-Fa-f]{3}|[0-9A-Fa-f]{8})#(\S*)")
DATA = re.compile(r"(?:[0-9A-Fa-f]{2}){0,8}")
RECORD = struct.Struct("=QIB3x8s")
SNAPSHOT = 0xffffffff
ERROR = 0x20000000
IDS = {"351", "355", "356", "359", "35C", "35E", "35A", "35F"}


def metadata(directory):
    info = json.loads((directory / "metadata.json").read_text())
    keys = ("board_rev", "pack_model", "pack_firmware", "interface", "reference")
    if not isinstance(info, dict) or not all(isinstance(info.get(k), str) and
                                              info[k].strip() for k in keys):
        raise ValueError("Incomplete capture identity")
    if info.get("status") != "ok" or info.get("link_kind") not in ("can", "vcan"):
        raise ValueError("Capture was incomplete or its CAN interface is unknown")
    if info["pack_model"] != "US2000C":
        raise ValueError("Only the US2000C bench profile is supported")
    return info


def references(path):
    result = {}
    if not path:
        return result
    with path.open(newline="") as stream:
        reader = csv.reader(stream)
        if next(reader, []) != ["offset_ms", "signal", "expected", "tolerance", "max_age_ms"]:
            raise ValueError("Invalid reference CSV header")
        for offset, name, expected, tolerance, age in reader:
            offset, age = int(offset), int(age)
            expected, tolerance = float(expected), float(tolerance)
            if (offset < 0 or age < 0 or tolerance < 0 or not math.isfinite(expected)
                    or not math.isfinite(tolerance) or not name):
                raise ValueError("Invalid reference row")
            group = result.setdefault(offset, {})
            if name in group:
                raise ValueError("Repeated reference signal at the same time")
            group[name] = (expected, tolerance, age)
    if not result:
        raise ValueError("No reference observations")
    return result


def frames(path, interface):
    last = 0
    with path.open(encoding="ascii") as stream:
        for number, line in enumerate(stream, 1):
            match = LINE.fullmatch(line.strip())
            if not match or match[3] != interface:
                raise ValueError(f"Bad candump record or interface at line {number}")
            when = int(match[1]) * 1000000 + int(match[2])
            if not 0 < when <= (2**63 - 1) or when < last:
                raise ValueError(f"Invalid or decreasing capture time at line {number}")
            last = when
            ident, payload = match[4].upper(), match[5]
            code = int(ident, 16)
            if (len(ident) == 3 and code > 0x7ff) or code >= 0x40000000:
                raise ValueError(f"Invalid CAN identifier at line {number}")
            if re.fullmatch(r"R[0-8]?", payload):
                yield when, ident, None
            elif DATA.fullmatch(payload):
                yield when, ident, bytes.fromhex(payload)
            else:
                raise ValueError(f"Bad payload or non-classical CAN frame at line {number}")


def read_snapshot(proc, when):
    proc.stdin.write(RECORD.pack(when // 1000, SNAPSHOT, 0, b""))
    proc.stdin.flush()
    return json.loads(proc.stdout.readline())


def compare(proc, when, offset, rows):
    snap = read_snapshot(proc, when)
    for name, (expected, tolerance, age) in rows.items():
        if name not in snap["signals"]:
            raise ValueError(f"Unknown signal {name}")
        item = snap["signals"][name]
        actual = item["value"]
        matched = (item["quality"] == "valid" and item["age_ms"] <= age and
                   abs(actual - expected) <= tolerance + 1e-9)
        yield {"offset_ms": offset, "signal": name, "unit": item["unit"],
               "expected": expected, "tolerance": tolerance, "max_age_ms": age,
               "actual": actual, "quality": item["quality"], "age_ms": item["age_ms"],
               "matched": matched}


def replay(proc, directory, info, rows, dropLimits):
    offsets = sorted(rows, reverse=True)
    comparisons = []
    first = last = 0
    stats = {}
    dropped = ignored = heartbeats = 0
    for when, ident, data in frames(directory / "candump.log", info["interface"]):
        first = first or when
        last = when
        # Compare only after all records at the requested instant have arrived.
        while offsets and first + offsets[-1] * 1000 < when:
            offset = offsets.pop()
            comparisons.extend(compare(proc, first + offset * 1000, offset, rows[offset]))

        if data is None or (len(ident) == 8 and not int(ident, 16) & ERROR):
            ignored += 1
            continue
        if ident not in IDS and ident != "305" and len(ident) == 3:
            ignored += 1
            continue

        group = stats.setdefault(ident, {"count": 0, "dlc": {}, "max_gap_us": 0})
        group["count"] += 1
        group["max_gap_us"] = max(group["max_gap_us"], when - group.get("last_us", when))
        group["last_us"] = when
        size = str(len(data))
        group["dlc"][size] = group["dlc"].get(size, 0) + 1
        if ident == "305":
            heartbeats += int(data == bytes(8))
            continue
        if dropLimits and ident == "351" and group["count"] > 1:
            dropped += 1
            continue

        proc.stdin.write(RECORD.pack(when // 1000, int(ident, 16), len(data), data))

    if not first:
        raise ValueError("Empty capture")
    # Include silence between the last frame and the end of candump.
    end = info.get("ended_us")
    if type(end) is not int or not last <= end <= 2**63 - 1:
        raise ValueError("Missing or inconsistent end timestamp")
    for offset in reversed(offsets):
        if first + offset * 1000 > end:
            raise ValueError("Reference falls outside the capture")
        comparisons.extend(compare(proc, first + offset * 1000, offset, rows[offset]))
    snap = read_snapshot(proc, end)
    expiryUs = snap["signals"]["battery_soc"]["max_age_ms"] * 1000
    gaps = []
    for ident, group in stats.items():
        group["tail_us"] = end - group.pop("last_us")
        if ident in IDS and max(group["max_gap_us"], group["tail_us"]) >= expiryUs:
            gaps.append(ident)
    if dropLimits:
        signals = snap["signals"]
        good = (dropped > 0 and signals["battery_soc"]["quality"] == "valid" and
                signals["charge_current_limit"]["quality"] == "stale" and
                snap["charge_reason"] == "limits_unavailable" and not snap["charge_authorized"])
    else:
        good = snap["complete"] and all(row["matched"] for row in comparisons)
    good = good and not (gaps or snap["invalid"] or snap["unsupported"] or snap["can_errors"])
    if info["link_kind"] == "can" and info.get("bitrate") != 500000:
        good = False
    return {"capture": info, "first_us": first, "last_us": last, "ids": stats,
            "gap_ids": gaps, "ignored_frames": ignored, "zero_payload_305": heartbeats,
            "injected_limit_loss": dropLimits, "omitted_351": dropped,
            "comparisons": comparisons, "last_snapshot": snap, "checks_ok": good}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--reference", type=Path, help="CSV with independently observed readings")
    mode.add_argument("--drop-limits", action="store_true", help="omit 0x351 after the first frame")
    args = parser.parse_args()
    try:
        info = metadata(args.directory)
        rows = references(args.reference)
        if rows and info["reference"].lower() == "none":
            raise ValueError("No reference identified in capture metadata")
        with subprocess.Popen([REPLAY], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
            result = replay(proc, args.directory, info, rows, args.drop_limits)
        if proc.returncode:
            raise ValueError("Offline decoder failed")
        print(json.dumps(result, indent=2, allow_nan=False))
        return 0 if result["checks_ok"] else 1
    except (OSError, ValueError, csv.Error) as error:
        parser.error(str(error))


if __name__ == "__main__":
    sys.exit(main())
