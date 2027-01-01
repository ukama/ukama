# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

"""Loopback HTTPS, a private PTY and the test-only controller binary."""

import fcntl
import json
import os
import pty
import secrets
import select
import shutil
import socket
import subprocess
import sys
import threading
import time
import tty
import urllib.error
import urllib.request
from pathlib import Path

from vendor_origin import Origin

TOOL = b"""#!/bin/sh
set -eu
test "$1" = "-s"
test "$3" = "-f"
test "$4" = "test-state/stage/firmware"
test "$(cat "$4")" = controller-test-image
exec 4<"$2"
flock -n 4
echo launched >> launches
sleep 0.35
if test -f fail; then exit 5; fi
if test -f slow; then sleep 4; fi
touch finished
"""

SETTINGS = {
    0xEDEA: (48, 1), 0xEDEF: (48, 1), 0xEDF1: (255, 1),
    0xEDF7: (1, 2), 0xEDF6: (1, 2), 0xEDF0: (1, 2),
    0xEDFD: (0, 1), 0x0200: (4, 1), 0x200E: (0, 1)
}


def check(condition, name):
    if not condition:
        raise AssertionError(name)
    print("PASS  " + name, flush=True)


def reply(opcode, payload):
    checksum = (0x55 - opcode - sum(payload)) & 255
    return (":%X%s%02X\n" % (opcode, payload.hex().upper(), checksum)).encode()


class Peer(threading.Thread):
    def __init__(self, root, case):
        super().__init__(daemon=True)
        self.master, self.slave = pty.openpty()
        tty.setraw(self.slave)
        self.path = os.ttyname(self.slave)
        self.case = case
        self.root = root
        self.commands = []
        self.stopped = threading.Event()
        self.fw = "167" if case == "current" else "166"
        self.error = None

    def frame(self):
        serial = "TEST-42"
        if (self.root / "finished").exists():
            if self.case != "old":
                self.fw = "167"
            if self.case == "swap":
                serial = "OTHER-42"
        content = ("\r\nPID\t0xA073\r\nSER#\t%s\r\nFW\t%s\r\nV\t51000"
                   "\r\nI\t0\r\nPPV\t0\r\nCS\t0\r\nChecksum\t" % (serial, self.fw))
        data = content.encode()
        return data + bytes([-sum(data) & 255])

    def answer(self, line):
        self.commands.append(line)
        if line == b":154":
            return reply(5, (0x4000 | int(self.fw, 16)).to_bytes(2, "little"))
        if not line.startswith(b":7"):
            raise AssertionError("Unexpected write %r" % line)
        raw = bytes.fromhex(line[2:].decode())
        if len(raw) != 4 or raw[2] or (sum(raw) + 7) % 256 != 0x55:
            raise AssertionError("Invalid GET")
        reg = int.from_bytes(raw[:2], "little")
        value, width = SETTINGS[reg]
        if self.case == "settings" and reg == 0xEDF7:
            value += 1
        if self.case == "missing" and reg == 0xEDF7:
            return reply(7, raw[:2] + b"\x01")
        return reply(7, raw[:3] + value.to_bytes(width, "little"))

    def run(self):
        buf = b""
        try:
            while not self.stopped.is_set():
                if select.select([self.master], [], [], .06)[0]:
                    buf += os.read(self.master, 256)
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        os.write(self.master, self.answer(line))
                else:
                    os.write(self.master, self.frame())
        except Exception as error:
            self.error = error

    def close(self):
        self.stopped.set()
        self.join(timeout=1)
        os.close(self.master)
        os.close(self.slave)
        if self.error:
            raise self.error


class Bench:
    def __init__(self, folder, binary, origin, case):
        self.root = folder / case
        self.root.mkdir()
        self.state = self.root / "test-state"
        self.state.mkdir(mode=0o700)
        self.package = self.root / "test-package"
        self.package.mkdir()
        for file in ("manifest.json", "manifest.sig"):
            shutil.copy(origin.workDir / file, self.package / file)
        shutil.copy(origin.workDir / "public.pem", self.state / "release.pem")
        self.token = secrets.token_hex(32)
        (self.state / "local.token").write_text(self.token)
        (self.state / "journal.json").write_text('{"enroll":true}')
        (self.root / "test-site.lock").touch()
        (self.root / case).touch()
        self.binary = binary
        self.origin = origin
        self.peer = Peer(self.root, case)
        self.peer.start()
        self.client = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        self.process = None

    def start(self, wait_for_link=True):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = str(sock.getsockname()[1])
        self.url = "http://127.0.0.1:" + port + "/v1/"
        env = dict(os.environ, CONTROLLER_SERIAL_PORT=self.peer.path,
                   CONTROLLER_SAMPLE_MS="50", CONTROLLER_ENABLE_NOTIFY="false",
                   CONTROLLER_VENDOR_TEST_CA=str(self.origin.workDir / "ca.pem"),
                   TEST_PORT=port)
        env.pop("CONTROLLER_EXPECTED_SERIAL", None)
        env.update(CONTROLLER_DRIVER="victron", CONTROLLER_BAUD_RATE="19200")
        self.process = subprocess.Popen([self.binary], env=env, cwd=self.root)
        if wait_for_link:
            return self.wait(lambda s: s["identity_fresh"] and s["job"]["pid"] and not s["busy"])

    def stop(self):
        if self.process:
            self.process.terminate()
            if self.process.wait(timeout=12):
                raise AssertionError("controller.d failed")
            self.process = None

    def call(self, route="firmware", body=None, code=200, auth=True):
        data = json.dumps(body).encode() if body is not None else None
        headers = {"Content-Type": "application/json"}
        if auth:
            headers["Authorization"] = "Bearer " + self.token
        req = urllib.request.Request(self.url + route, data=data, headers=headers)
        try:
            response = self.client.open(req, timeout=3)
        except urllib.error.HTTPError as error:
            response = error
        with response:
            result = json.load(response)
            if response.code != code:
                raise AssertionError((route, code, response.code, result))
            return result

    def wait(self, condition, timeout=8):
        deadline = time.monotonic() + timeout
        state = None
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise AssertionError("controller exited")
            try:
                state = self.call("firmware/status")
            except urllib.error.URLError:
                time.sleep(.04)
                continue
            if condition(state):
                return state
            time.sleep(.04)
        raise AssertionError(state)

    def phase(self, name):
        return self.wait(lambda s: s["job"]["phase"] == name and not s["busy"])

    def permit(self):
        info = self.call()
        record = dict(job_id=1, expires_at=int(time.time()) + 90, serial="TEST-42",
                      manifest_sha256=info["manifest_sha256"], stable_power=True,
                      settings_saved=True, charging_inhibited=True, local_recovery=True,
                      site_frozen=True, persistent_storage=True, port_qualified=True)
        (self.state / "permit.json").write_text(json.dumps(record))

    def run(self, case):
        job = {"job_id": 1}
        stage = self.state / "stage"
        launches = self.root / "launches"
        before = len(self.origin.requests)
        status = self.start()
        if case == "journal":
            (self.state / "journal.json").unlink()
            state = self.phase("review")
            self.call("firmware/prepare", job, 409)
            check(state["control_hold"] and not state["storage_ready"] and
                  state["reason"] == "journal_failure", "Losing the journal during operation holds control")
            self.stop()
            (self.state / "journal.json").write_text("{")
            self.start(False)
            state = self.phase("review")
            self.call("firmware/probe", {}, 409)
            check(state["job"]["owner_unknown"] and not state["identity_fresh"] and
                  state["reason"] == "journal_unavailable" and not self.peer.commands,
                  "Corrupt state on restart keeps the serial port closed")
            return
        if case == "short":
            original = self.origin.image
            try:
                self.origin.image = original[:-1]
                self.call("firmware/prepare", job, 202)
                state = self.phase("failed")
                check(state["job"]["reason"] == "download_failed" and not stage.exists() and
                      not self.peer.commands and self.call("metrics")["comm_ok"],
                      "Truncated HTTPS image leaves monitoring active and no staged files")
            finally:
                self.origin.image = original
            return
        if case == "current":
            self.call("firmware/prepare", job, 409)
            check(status["reason"] == "already_current" and
                  len(self.origin.requests) == before, "Current target skips all downloads")
            return
        if case == "success":
            check(not self.peer.commands and status["eligible"], "Passive inventory has no serial writes")
            self.call("firmware/prepare", job, 403, False)
            self.call("firmware/prepare", dict(job, url="override"), 400)
            self.call("firmware/apply", job, 409)
            check(len(self.origin.requests) == before, "Reject anonymous, override and unprepared requests")
            scripts = Path(__file__).resolve().parents[1] / "bench"
            info = subprocess.check_output(["bash", scripts / "firmware-check.sh", self.url])
            check(b"TEST-42" not in info and not self.peer.commands and json.loads(info)["identity_fresh"],
                  "Read-only bench script omits the serial")
            subprocess.run(["bash", scripts / "vedirect-probe.sh", "--supervised", self.url,
                            self.state / "local.token"], check=True, stdout=subprocess.PIPE)
            self.wait(lambda s: not s["busy"] and s["probe"] == "passed")
            check(self.peer.commands == [b":154"], "Supervised Ping and TEXT recovery")
        self.call("firmware/prepare", job, 202)
        self.phase("prepared")
        self.call("firmware/prepare", job, 409)
        if case == "restart":
            self.stop()
            self.start()
            self.phase("failed")
            self.call("firmware/apply", job, 409)
            self.call("firmware/prepare", job, 409)
            check(not launches.exists() and not stage.exists(), "Prepared job is discarded on restart")
            return
        if case == "success":
            check(self.call("metrics")["comm_ok"] and len(self.origin.requests) == before + 2,
                  "Both assets prepared with monitoring active")
            self.call("firmware/apply", job, 403)
            self.call("firmware/apply", {"job_id": 2}, 409)
            check(not launches.exists(), "Apply requires matching job and separate approval")
        if case == "tampered":
            (stage / "firmware").chmod(0o600)
            (stage / "firmware").write_bytes(b"changed")
        if case == "locked":
            self.guard = (self.root / "test-site.lock").open()
            fcntl.flock(self.guard, fcntl.LOCK_EX)
        self.permit()
        self.call("firmware/apply", job, 202)
        self.call("firmware/apply", job, 409)
        if case in ("locked", "tampered"):
            self.phase("failed")
            check(not launches.exists() and not stage.exists() and self.call("metrics")["comm_ok"],
                  "Refuse apply and clean both assets on " + case)
            return
        self.wait(lambda s: s["job"]["phase"] == "applying" and launches.exists())
        metrics = self.call("metrics")
        check(not metrics["comm_ok"] and not metrics["metrics"], case + " releases PTY and suppresses KPIs")
        if case == "interrupted":
            self.stop()
            time.sleep(.5)
            self.start(False)
            state = self.phase("review")
            check(state["job"]["owner_unknown"] and not state["identity_fresh"] and
                  launches.read_text().count("launched") == 1, "Interrupted apply never replays or reopens an uncertain port")
            return
        expected = {"success": "verified_control_held", "settings": "settings_mismatch",
                    "fail": "updater_failed", "swap": "unexpected_charger",
                    "old": "target_version_mismatch", "missing": "settings_unavailable",
                    "slow": "updater_timeout"}
        result = self.phase("done" if case == "success" else "review")
        item = result["job"]
        check(item["reason"] == expected[case] and result["control_hold"] and
              not result["charge_authorized"] and not stage.exists() and
              launches.read_text().count("launched") == 1, case + " reports " + expected[case])
        if case in ("success", "settings", "missing"):
            check(item["version_verified"] and item["settings_verified"] == (case == "success"),
                  case + " separates installed version from settings")
        if case == "success":
            self.stop()
            self.start()
            self.call("firmware/apply", job, 409)
            check(launches.read_text().count("launched") == 1, "A completed job cannot replay after restart")
            (self.root / "finished").unlink()
            self.peer.fw = "168"
            item = self.phase("review")["job"]
            check(item["reason"] == "out_of_band_change" and not item["version_verified"] and
                  not item["settings_verified"], "Out-of-band version change invalidates verification")

    def close(self):
        self.stop()
        self.peer.close()


def main():
    os.umask(0o077)
    folder = Path(sys.argv[1]).resolve()
    binary = Path(sys.argv[2]).resolve()
    cases = ["success", "current", "journal", "short", "tampered", "locked", "restart", "settings",
             "old", "missing", "swap", "fail", "interrupted", "slow"]
    with Origin(folder, int(sys.argv[3]), TOOL) as origin:
        for case in cases:
            bench = Bench(folder, binary, origin, case)
            try:
                bench.run(case)
            finally:
                bench.close()


if __name__ == "__main__":
    main()
