"""Traffic delivery before a policy block, checked on real iperf3 3.21 logs.

SPDX-License-Identifier: MPL-2.0
"""
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
UE_ROOT = ROOT.parent / 'ue'
FIXTURES = Path(__file__).resolve().parent / 'fixtures' / 'traffic-delivery'
TWO_MB = 2 * 1048576

FAKE_PODMAN = '''#!/bin/sh
case "$1" in
    inspect) echo true ;;
    logs)
        [ "${FAKE_LOGS_RC:-0}" -eq 0 ] || exit "$FAKE_LOGS_RC"
        [ -n "${FAKE_SERVER:-}" ] && cat "$FAKE_SERVER"
        ;;
    exec)
        case "$3" in
            test|ip) exit 0 ;;
        esac
        cat "$FAKE_CLIENT"
        exit "${FAKE_RC:-0}"
        ;;
esac
exit 0
'''

FAKE_TRAFFIC_UE = '''#!/bin/sh
cat "$FAKE_CLIENT"
exit "${FAKE_RC:-0}"
'''


def load_counter():
    spec = importlib.util.spec_from_file_location(
        'traffic_received_bytes', ROOT / 'scripts' / 'traffic-received-bytes.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def fixture(name):
    return (FIXTURES / name).read_text()


def write_exec(path, text):
    path.write_text(text)
    path.chmod(0o755)


class ReceivedBytes(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.counter = load_counter()

    def received(self, client, server):
        return self.counter.received_bytes(fixture(client), fixture(server))

    def test_counts_only_what_the_media_server_received(self):
        for case, expected in [('race', TWO_MB), ('race-error', TWO_MB),
                               ('ok', TWO_MB), ('early', 1441792),
                               ('slow', 1048576)]:
            with self.subTest(case=case):
                self.assertEqual(
                    self.received(f'{case}.client.log', f'{case}.server.log'),
                    expected)

    def test_other_client_stream_is_not_counted(self):
        self.assertEqual(self.received('race.client.log', 'early.server.log'), 0)

    def test_client_without_connection_counts_nothing(self):
        self.assertEqual(self.received('noserver.client.log', 'race.server.log'), 0)


class TrafficScript(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='ulab-traffic-delivery-')
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        self.bin = root / 'bin'
        self.bin.mkdir()
        write_exec(self.bin / 'podman', FAKE_PODMAN)
        ue_dir = root / 'ue'
        (ue_dir / 'scripts').mkdir(parents=True)
        write_exec(ue_dir / 'scripts' / 'traffic-ue.sh', FAKE_TRAFFIC_UE)
        self.run_dir = root / 'run'
        (self.run_dir / 'runtime-ues').mkdir(parents=True)
        self.state = self.run_dir / 'runtime-ues' / 'ue-1.env'
        self.write_state(media_container='media-1')
        self.ue_dir = ue_dir

    def write_state(self, media_container):
        lines = [f'UE_DIR={Path(self.tmp.name) / "ue"}', 'UE_CONTAINER=ue-1',
                 'IMSI=001010000000001', 'MEDIA_IP=10.89.1.6']
        if media_container:
            lines.append(f'MEDIA_CONTAINER={media_container}')
        self.state.write_text('\n'.join(lines) + '\n')

    def traffic(self, case, rc, accept=True, server=None, logs_rc=0):
        env = dict(os.environ, PATH=f'{self.bin}:{os.environ["PATH"]}',
                   FAKE_CLIENT=str(FIXTURES / f'{case}.client.log'),
                   FAKE_RC=str(rc), FAKE_LOGS_RC=str(logs_rc))
        server = case if server is None else server
        if server:
            env['FAKE_SERVER'] = str(FIXTURES / f'{server}.server.log')
        args = [str(ROOT / 'scripts' / 'traffic.sh'), 'ue-1', '2', str(self.run_dir)]
        if accept:
            args.append('accept-delivered-before-block')
        return subprocess.run(args, env=env, capture_output=True, text=True,
                              timeout=30)

    def assertPasses(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def assertFails(self, result):
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)

    def test_full_delivery_cut_before_the_end_passes_with_option(self):
        for case, rc in [('race', 124), ('race-error', 1)]:
            with self.subTest(case=case, rc=rc):
                result = self.traffic(case, rc)
                self.assertPasses(result)
                self.assertIn(f'traffic-delivered-before-block ue=ue-1 '
                              f'received={TWO_MB} expected={TWO_MB}', result.stdout)

    def test_full_delivery_cut_before_the_end_fails_without_option(self):
        for case, rc in [('race', 124), ('race-error', 1)]:
            with self.subTest(case=case, rc=rc):
                self.assertFails(self.traffic(case, rc, accept=False))

    def test_real_failures_still_fail_with_option(self):
        for case, rc, server in [('early', 124, None), ('slow', 124, None),
                                 ('early', 1, None), ('noserver', 124, ''),
                                 ('noserver', 1, ''), ('race', 124, 'early'),
                                 ('race-error', 1, 'early')]:
            with self.subTest(case=case, rc=rc, server=server):
                self.assertFails(self.traffic(case, rc, server=server))

    def test_unreadable_media_log_fails(self):
        self.assertFails(self.traffic('race', 124, logs_rc=1))

    def test_missing_media_container_fails(self):
        self.write_state(media_container='')
        self.assertFails(self.traffic('race', 124))

    def test_completed_transfer_passes(self):
        for accept in (True, False):
            with self.subTest(accept=accept):
                self.assertPasses(self.traffic('ok', 0, accept=accept))

    def test_unknown_option_is_refused(self):
        result = subprocess.run(
            [str(ROOT / 'scripts' / 'traffic.sh'), 'ue-1', '2', str(self.run_dir),
             'accept-anything'], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)


class TrafficUeScript(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='ulab-traffic-ue-')
        self.addCleanup(self.tmp.cleanup)
        self.bin = Path(self.tmp.name)
        write_exec(self.bin / 'podman', FAKE_PODMAN)

    def traffic_ue(self, case, rc):
        env = dict(os.environ, PATH=f'{self.bin}:{os.environ["PATH"]}',
                   FAKE_CLIENT=str(FIXTURES / f'{case}.client.log'),
                   FAKE_RC=str(rc), MEDIA_IP='10.89.1.6', IPERF_TIMEOUT_SEC='60')
        return subprocess.run(
            [str(UE_ROOT / 'scripts' / 'traffic-ue.sh'), '--imsi', '001010000000001',
             '--mode', 'iperf', '--mb', '2'],
            env=env, capture_output=True, text=True, timeout=30)

    def test_client_killed_by_its_timeout_is_a_timeout(self):
        for case in ('race', 'early', 'slow', 'noserver'):
            with self.subTest(case=case):
                result = self.traffic_ue(case, 0)
                self.assertEqual(result.returncode, 124,
                                 result.stdout + result.stderr)

    def test_completed_and_failed_clients_keep_their_status(self):
        for case, rc in [('ok', 0), ('ok', 1)]:
            with self.subTest(case=case, rc=rc):
                self.assertEqual(self.traffic_ue(case, rc).returncode, rc)


if __name__ == '__main__':
    unittest.main()
