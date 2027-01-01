# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.
#
# Copyright (c) 2026-present, Ukama Inc.

"""Local-only TLS origin for controller firmware tests. Use a private temp directory."""

import copy
import hashlib
import json
import os
import ssl
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class Origin:
    def __init__(self, workDir, port=24431, updater=b'#!/bin/sh\nexit 0\n'):
        self.workDir = Path(workDir).resolve()
        self.image = b'controller-test-image\n'
        self.updater = updater
        self.requests = []
        self.release = threading.Event()
        self.server = None
        self.thread = None
        self.port = port
        self.base = ""
        self.manifest = {}

    def openssl(self, *args):
        subprocess.run(["openssl", *args], cwd=self.workDir, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def sign(self, raw=None):
        if raw is None:
            raw = json.dumps(self.manifest, indent=4).encode()
        (self.workDir / "manifest.json").write_bytes(raw)
        self.openssl("pkeyutl", "-sign", "-rawin", "-inkey", "test-signer.pem",
                     "-in", "manifest.json", "-out", "manifest.sig")

    def __enter__(self):
        self.openssl("genpkey", "-algorithm", "Ed25519", "-out", "test-signer.pem")
        self.openssl("pkey", "-in", "test-signer.pem", "-pubout", "-out", "public.pem")
        self.openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                     "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
                     "-keyout", "test-origin.pem", "-out", "ca.pem")

        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(self.workDir / "ca.pem", self.workDir / "test-origin.pem")
        origin = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                origin.requests.append(self.path)
                if self.path == "/redirect.dup":
                    self.send_response(302)
                    self.send_header("Location", "/charger.dup")
                    self.end_headers()
                    return
                if self.path == "/stall.dup":
                    origin.release.wait(8)
                    return
                payloads = {"/charger.dup": origin.image, "/charger.xup": origin.image,
                            "/dup": origin.updater, "/xupd": origin.updater,
                            "/oversized.dup": origin.image + b'extra',
                            "/partial.dup": origin.image[:-1]}
                if self.path not in payloads:
                    self.send_error(404)
                    return
                data = payloads[self.path]
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.server = ThreadingHTTPServer(("127.0.0.1", self.port), Handler)
        self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        self.port = self.server.server_port
        self.base = f"https://127.0.0.1:{self.port}/"
        app = Path(__file__).resolve().parents[2]
        self.manifest = json.loads((app / "firmware/manifest.example.json").read_text())
        self.manifest.update(firmware_url=self.base + "charger.dup",
                             size_bytes=len(self.image),
                             sha256=hashlib.sha256(self.image).hexdigest())
        self.manifest["updater"].update(url=self.base + "dup",
                                        size_bytes=len(self.updater),
                                        sha256=hashlib.sha256(self.updater).hexdigest())
        self.sign()
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        return self

    def __exit__(self, *args):
        self.release.set()
        self.server.shutdown()
        self.thread.join()
        self.server.server_close()


def run_checks(origin, compileCommand):
    folder = origin.workDir
    stage = folder / "stage"
    template = copy.deepcopy(origin.manifest)
    env = dict(os.environ, CONTROLLER_VENDOR_TEST_CA=str(folder / "ca.pem"))
    stage.mkdir(mode=0o700)

    subprocess.run([*compileCommand, "-DCONTROLLER_VENDOR_TEST=1",
                    f"-DCONTROLLER_VENDOR_TEST_PORT={origin.port}",
                    "-o", str(folder / "loopback")], check=True)

    def expect(label, expected, *args, binary="loopback"):
        result = subprocess.check_output([folder / binary, *args], cwd=folder,
                                         env=env, timeout=10, text=True).strip()
        if result != expected:
            raise RuntimeError(f"{label} expected {expected}, got {result}")
        print("PASS ", label)

    def change(path, value):
        origin.manifest = copy.deepcopy(template)
        obj = origin.manifest
        keys = path.split(".")
        for key in keys[:-1]:
            obj = obj[key]
        obj[keys[-1]] = value
        origin.sign()

    change("firmware_url", "https://www.victronenergy.com/EXAMPLE-ONLY/test.dup")
    origin.manifest["updater"]["url"] = "https://www.victronenergy.com/EXAMPLE-ONLY/dup"
    origin.sign()
    expect("Release build disables vendor downloads", "vendor_disabled",
           "download", binary="default")
    expect("Fixture cannot use a vendor origin", "invalid_manifest", "load")

    change("pid", "0xA073")
    (folder / "manifest.json").unlink()
    expect("Missing release", "no_target", "load")
    origin.sign()
    with (folder / "manifest.json").open("ab") as data:
        data.write(b"\n")
    expect("Altered manifest bytes", "bad_signature", "load")
    origin.sign()
    (folder / "public.pem").chmod(0o666)
    expect("Reject writable trust key", "bad_signature", "load")
    (folder / "public.pem").chmod(0o600)
    origin.sign(b'{"source":"VENDOR","source":"VENDOR"}')
    expect("Duplicate JSON keys", "invalid_manifest", "load")

    for path, value in [
            ("pid", "0xA042"), ("pid", "0xA04D"), ("pid", "0xA103"),
            ("source", "BUNDLE"), ("target_version", "1.67"),
            ("target_version", "0167"), ("from_versions", ["166", "166"]),
            ("from_versions", ["168"]), ("format", "xup"),
            ("firmware_url", origin.base.replace("https:", "http:") + "a.dup"),
            ("firmware_url", origin.base + "../a.dup"),
            ("firmware_url", "https://www.victronenergy.com.evil.invalid/a.dup"),
            ("updater.url", "file:///tmp/tool"), ("updater.size_bytes", 0),
            ("updater.runtime", "glibc"), ("updater.architecture", "x86_64"),
            ("updater.command", "arbitrary"), ("settings.nominal_v", 12),
            ("settings.equalization_days", 7), ("settings.max_current_da", 451),
            ("size_bytes", 8388609), ("sha256", "invalid")]:
        change(path, value)
        expect(f"Reject {path} = {str(value).replace(origin.base, 'local/')}",
               "invalid_manifest", "load")

    change("pid", "0xA061")
    expect("Original PID accepts dup", "ok", "check", "0xA061", "165")
    change("pid", "0xA06A")
    expect("Rev 2 rejects dup", "invalid_manifest", "load")
    origin.manifest.update(format="xup", firmware_url=origin.base + "charger.xup")
    origin.manifest["updater"].update(name="xupd", url=origin.base + "xupd")
    origin.sign()
    expect("Rev 2 accepts xup with xupd", "ok", "check", "0xA06A", "166")

    change("pid", "0xA073")
    expect("Wrong installed PID", "wrong_pid", "check", "0xA042", "166")
    for version, reason in [("166", "ok"), ("167", "already_current"),
                            ("168", "downgrade"), ("C166", "unknown_version"),
                            ("0166", "unknown_version"), ("164", "unsupported_transition")]:
        expect(f"Installed FW {version}", reason, "check", "0xA073", version)
    if origin.requests:
        raise RuntimeError("Inventory must not contact the network")

    stage.chmod(0o755)
    expect("Reject shared directory", "download_failed", "download")
    stage.chmod(0o700)
    (stage / "updater").symlink_to(folder / "public.pem")
    expect("Do not follow an existing link", "download_failed", "download")
    (stage / "updater").unlink()

    expect("Two HTTPS downloads", "ok", "download")
    expect("Intact files pass recheck", "ok", "verify")
    tool = stage / "updater"
    tool.chmod(0o700)
    tool.write_bytes(b"x" * len(origin.updater))
    tool.chmod(0o500)
    expect("Same-length tool change", "verification_failed", "verify")
    expect("Remove staged assets", "ok", "cleanup")

    env["CONTROLLER_VENDOR_TEST_CA"] = str(folder / "public.pem")
    expect("Untrusted TLS peer", "download_failed", "download")
    env["CONTROLLER_VENDOR_TEST_CA"] = str(folder / "ca.pem")
    for path in ["partial", "oversized", "redirect", "missing"]:
        change("firmware_url", origin.base + path + ".dup")
        expect(f"Reject {path} response", "download_failed", "download")
        if any(stage.iterdir()):
            raise RuntimeError("Partial files retained")

    change("sha256", "0" * 64)
    expect("Image digest mismatch", "verification_failed", "download")
    change("updater.sha256", "1" * 64)
    expect("Tool digest mismatch", "verification_failed", "download")
    change("updater.url", origin.base + "missing")
    expect("Missing tool cleans both files", "download_failed", "download")
    change("firmware_url", origin.base + "stall.dup")
    expect("Stop interrupts stalled TLS download", "download_failed", "cancel")
    if any(stage.iterdir()) or origin.requests.count("/charger.dup") != 4:
        raise RuntimeError("Unexpected redirect or incomplete cleanup")
    print("PASS  No redirected request or retained files")


if __name__ == "__main__":
    with Origin(sys.argv[1], port=0) as active:
        run_checks(active, sys.argv[2:])
