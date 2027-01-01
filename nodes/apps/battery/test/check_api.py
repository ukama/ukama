# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.


"""Run the daemon on loopback with synthetic classic CAN frames."""
import contextlib
import json
import math
import os
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import build_opener, ProxyHandler, Request

workDir = Path(sys.argv[1]).resolve()
env = {key: value for key, value in os.environ.items()
       if not key.startswith(("BATTERY_", "TEST_NOTIFY_PORT"))}
opener = build_opener(ProxyHandler({}))
events = []


def check(result, text):
    if not result:
        raise AssertionError(text)
    print("PASS ", text, flush=True)


def wait_for(condition):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        try:
            if condition():
                return True
        except URLError:
            pass
        time.sleep(0.02)
    return False


class Notify(BaseHTTPRequestHandler):
    def do_POST(self):
        data = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        events.append((self.path, data))
        self.send_response(503 if data["type"] == "low_voltage_warning" else 202)
        self.end_headers()

    def log_message(self, *args):
        pass


def get(base, route):
    with opener.open(base + "/v1/" + route, timeout=2) as answer:
        return json.load(answer)


def status(base, method, route):
    try:
        with opener.open(Request(base + "/v1/" + route, method=method), timeout=2) as res:
            return res.status
    except HTTPError as exc:
        exc.close()
        return exc.code


@contextlib.contextmanager
def daemon(testMode, notifyPort=0):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    base = f"http://127.0.0.1:{port}"
    config = dict(env, BATTERY_PORT=str(port), BATTERY_CAN_IFACE="stdin" if testMode else "absent0",
                  TEST_NOTIFY_PORT=str(notifyPort), NODE_ID="test-cnode", BATTERY_MAX_AGE_MS="1000")
    proc = subprocess.Popen([workDir / f"battery-{testMode}"], env=config, stdin=subprocess.PIPE)
    try:
        state = "online" if testMode else "offline"
        check(wait_for(lambda: get(base, "status")["link_state"] == state), "Start " + state)
        yield base, proc
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise
        proc.stdin.close()
        check(proc.returncode == 0, "Clean daemon shutdown")


def cycle(scenario):
    return subprocess.check_output([workDir / "can_peer", "--stdout", "--count", "1",
                                    "--scenario", scenario], timeout=3)


def check_settings():
    for key, value in [("BATTERY_PORT", "70000"), ("BATTERY_CAN_IFACE", "stdin"),
                       ("BATTERY_PROFILE", "other"), ("BATTERY_CAN_IFACE", "bad/name")]:
        config = dict(env, BATTERY_PORT="34217")
        config[key] = value
        result = subprocess.run([workDir / "battery-0"], env=config, timeout=3,
                                stderr=subprocess.PIPE)
        check(result.returncode == 1 and b"Invalid battery configuration" in result.stderr,
              f"Reject {key}={value} in the standard build")

    with daemon(0) as (base, _):
        subprocess.run(["bash", "test/test_api.sh", base], check=True, timeout=15)
        snap = get(base, "snapshot")
        check(not snap["comm_ok"] and not snap["complete"] and
              snap["signals"]["battery_soc"]["value"] is None and not get(base, "metrics")["metrics"],
              "Missing interface leaves no numeric readings")
        check(all(status(base, verb, "limits") == 405 for verb in ("PUT", "POST", "DELETE"))
              and status(base, "GET", "unknown") == 404, "Reject writes and unknown resources")


def exercise(base, proc):
    def read(route):
        return get(base, route)

    def diagnostics():
        return read("diagnostics")["diagnostics"]

    def send(data):
        target = diagnostics()["frames"] + len(data) // 16
        proc.stdin.write(data)
        proc.stdin.flush()
        if not wait_for(lambda: diagnostics()["frames"] >= target):
            raise AssertionError("Frames did not reach the daemon")

    normal = cycle("normal")
    send(normal)
    snap = read("snapshot")
    signals = snap["signals"]
    check(snap["complete"] and snap["manufacturer"] == "PYLON" and
          signals["battery_soc"]["value"] == 75 and signals["battery_soh"]["value"] == 98 and
          math.isclose(signals["battery_power"]["value"], 100.4) and
          signals["battery_temperature"]["value"] == 25, "Decoded pack readings and power")
    check(not any(snap[key] for key in ("application_tx_enabled", "profile_qualified",
              "charge_authorized", "discharge_authorized", "current_direction_verified",
              "control_available")) and snap["charge_reason"] == "monitor_only",
          "A complete sample never authorizes control")
    send(cycle("zero"))
    check(read("limits")["charge_reason"] == "zero_charge_limit" and
          any(m["name"] == "charge_current_limit" and m["value"] == 0
              for m in read("metrics")["metrics"]), "Preserve an explicit zero limit")
    send(cycle("inhibit"))
    check(read("limits")["charge_reason"] == "bms_inhibit", "Respect a disabled charge bit")
    send(cycle("force"))
    snap = read("limits")
    check(snap["signals"]["force_charge_i"]["value"] and not snap["charge_authorized"],
          "Report a force request without acting")
    send(cycle("fault") * 2)
    check(read("limits")["charge_reason"] == "bms_protection" and
          {"type": "high_temperature", "severity": "critical"} in read("alarms")["alarms"],
          "Protection is visible to alarm and limit clients")
    send(normal)
    check(wait_for(lambda: any(data["type"] == "high_temperature_warning" and
                               data["severity"] == "ok" for _, data in events)) and
          [data["severity"] for path, data in events if path == "/notify/v1/event/" and
           data["type"] == "high_temperature" and data["service"] == "battery.d" and
           data["node_id"] == "test-cnode"] == ["critical", "ok"],
          "Send one raise and one clear to the local notification receiver")
    send(cycle("low"))
    check(wait_for(lambda: diagnostics()["notifications_failed"] > 0) and
          read("snapshot")["signals"]["battery_soc"]["value"] == 10,
          "HTTP 503 at the receiver leaves monitoring available")
    send(normal)
    for _ in range(8):
        time.sleep(0.15)
        send(normal[16:])
    snap = read("snapshot")
    limit = snap["signals"]["charge_current_limit"]
    check(snap["comm_ok"] and not snap["complete"] and limit["quality"] == "stale" and
          limit["value"] is None and snap["signals"]["battery_soc"]["value"] == 75 and
          all(m["name"] != "charge_current_limit" for m in read("metrics")["metrics"]),
          "Expired limits disappear while SOC keeps updating")
    send(cycle("malformed"))
    check(read("limits")["signals"]["charge_current_limit"]["quality"] == "invalid",
          "Invalid length never refreshes limits")
    send(cycle("duplicate"))
    check(read("snapshot")["complete"] and len(diagnostics()["recent_frames"]) == 12,
          "Fresh readings recover and the diagnostic trace stays bounded")
    send(cycle("unsupported") + normal)
    check(read("snapshot")["profile_mismatch"] and not read("metrics")["metrics"],
          "Incompatible traffic invalidates the session")


if __name__ == "__main__":
    check_settings()
    with ThreadingHTTPServer(("127.0.0.1", 0), Notify) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            with daemon(1, server.server_port) as connection:
                exercise(*connection)
        finally:
            server.shutdown()
            thread.join()
