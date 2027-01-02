# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

"""Exercise the offline comparison CLI using a synthetic capture."""
import json
import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
fixture = here.parent / "fixtures/us2000c/synthetic-v1.2"
trace = (fixture / "candump.log").read_text()
metadata = json.loads((fixture / "metadata.json").read_text())
reference = (fixture / "reference.csv").read_text()


def check(condition, label):
    if not condition:
        raise AssertionError(label)
    print("PASS ", label)


def run(log=trace, info=metadata, csv=None, drop=False, code=0):
    with tempfile.TemporaryDirectory() as work:
        folder = Path(work)
        (folder / "candump.log").write_text(log)
        (folder / "metadata.json").write_text(json.dumps(info))
        command = [sys.executable, "-B", here / "compare.py", folder]
        if csv is not None:
            path = folder / "reference.csv"
            path.write_text(csv)
            command.extend(["--reference", path])
        if drop:
            command.append("--drop-limits")
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        if result.returncode != code:
            raise AssertionError((result.returncode, result.stderr, result.stdout[:300]))
        if code == 2:
            return "error:" in result.stderr and "Traceback" not in result.stderr
        return json.loads(result.stdout)


def main():
    result = run(csv=reference)
    snap = result["last_snapshot"]
    checks = result["comparisons"]
    check(len(checks) == 17 and all(row["matched"] for row in checks),
          "Match 17 synthetic readings including masks, request flags and zero limits")
    check(checks[8]["actual"] == 2 and checks[9]["actual"] == -2,
          "A future reading cannot satisfy an earlier comparison")
    check(result["ids"]["351"]["max_gap_us"] == 1000000 and
          result["zero_payload_305"] == 6 and snap["accepted"] == 36,
          "Count observed host replies separately from the six BMS groups")
    check(not any(snap[key] for key in ("charge_authorized", "discharge_authorized",
              "application_tx_enabled", "profile_qualified", "current_direction_verified")),
          "Passing the comparison never grants qualification or control")
    fault = run(drop=True)
    signals = fault["last_snapshot"]["signals"]
    check(fault["omitted_351"] == 5 and signals["charge_current_limit"]["value"] is None
          and signals["battery_soc"]["value"] == 75 and not fault["last_snapshot"]["complete"],
          "Offline loss of limits preserves current SOC")
    wrong = run(csv=reference.replace("current,-2,", "current,2,"), code=1)
    check(not wrong["checks_ok"] and not wrong["comparisons"][9]["matched"],
          "Reject a reversed sign")
    old = run(csv=reference.replace("0.01,100", "0.01,1"), code=1)
    check(not old["comparisons"][0]["matched"], "Respect reference age even for a valid reading")
    silent = run(info=dict(metadata, ended_us=metadata["ended_us"] + 4000000), code=1)
    check(not silent["last_snapshot"]["comm_ok"], "Account for silence at the end of a capture")
    gap = run("".join(line for line in trace.splitlines(True)
                      if " 351#" not in line or line.startswith(("(1700000000.", "(1700000005."))),
              code=1)
    check(gap["gap_ids"] == ["351"] and gap["last_snapshot"]["complete"],
          "Report missing limits even if the sender recovers")
    prefix = "(1700000005.100000) vcan0 "
    other = run(trace + prefix + "00000351#AB\n" + prefix + "355#R4\n")
    check(other["ignored_frames"] == 2 and other["last_snapshot"]["accepted"] == 36,
          "Extended identifiers and remote requests cannot replace battery samples")
    bus = run(trace + prefix + "20000040#0000000000000000\n", code=1)
    check(bus["last_snapshot"]["link_state"] == "bus_off", "Replay a CAN bus-off event")
    profile = run(trace.replace("359#", "35A#", 1), code=1)
    check(profile["last_snapshot"]["profile_mismatch"], "Keep unsupported traffic latched")
    check(run(log=trace.replace("351#", "351#A", 1), code=2), "Reject malformed hex")
    check(run(log=trace.replace("vcan0", "can0", 1), code=2), "Reject mixed interfaces")
    check(run(log=trace + trace, code=2), "Reject clock reversal")
    check(run(info=dict(metadata, status="failed"), code=2), "Reject an incomplete capture")
    check(run(info=dict(metadata, pack_model="US5000"), code=2), "Reject a different pack")
    check(run(info=dict(metadata, link_kind="can", bitrate=250000), code=1)["checks_ok"] is False,
          "Flag a physical bitrate that differs from the provisional profile")
    check(run(csv=reference.replace("5006,", "7000,"), code=2), "Reject out-of-window readings")
    check(run(csv=reference.replace("0.01,", "nan,"), code=2), "Reject a non-finite tolerance")
    check(run(info=dict(metadata, reference="none"), csv=reference, code=2),
          "Reject comparison without a reference identity")


if __name__ == "__main__":
    main()
