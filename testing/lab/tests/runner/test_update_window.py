"""Auto-update window event and run check through the production C code.

Requires libcurl and Jansson development files; accepts CPPFLAGS/LDFLAGS/LDLIBS.
SPDX-License-Identifier: MPL-2.0
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCENARIOS = ROOT / 'scenarios/p0/software-update'
ENV = {**os.environ, 'ULAB_SOFTWARE_CURRENT_VERSION': 'test-current',
       'ULAB_SOFTWARE_TARGET_VERSION': 'test-target'}


class UpdateWindow(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='ulab-update-window-')
        self.addCleanup(tmp.cleanup)
        self.build = Path(tmp.name)
        (self.build / 'version.h').write_text('#define VERSION "update-window-test"\n')

    def compile(self, output, *sources):
        subprocess.run([
            *shlex.split(os.environ.get('CC', 'cc')),
            '-std=gnu11', '-D_POSIX_C_SOURCE=200809L', '-O0',
            '-Wall', '-Wextra', '-Werror', '-Wdeclaration-after-statement',
            '-ffunction-sections', '-fdata-sections',
            *shlex.split(os.environ.get('CPPFLAGS', '')),
            '-I' + str(ROOT / 'inc'), '-I' + str(self.build),
            *map(str, sources),
            '-Wl,--gc-sections', *shlex.split(os.environ.get('LDFLAGS', '')),
            *shlex.split(os.environ.get('LDLIBS', '-lcurl -ljansson -lm')),
            '-o', str(output),
        ], check=True)

    def test_event_and_check(self):
        binary = self.build / 'probe'
        self.compile(binary, ROOT / 'tests/runner/update_window_probe.c',
                     *(ROOT / 'src' / name for name in (
                         'bff.c', 'bff_queries.c', 'scenario.c', 'world.c',
                         'selector.c', 'util.c', 'log.c')))
        subprocess.run([str(binary)], check=True, timeout=60)

    def lint(self, text):
        binary = self.build / 'scenario-lint'
        if not binary.exists():
            self.compile(binary, ROOT / 'utils/scenario-lint/main.c',
                         *(ROOT / 'src' / name for name in (
                             'scenario.c', 'validate.c', 'scenario_webapp.c',
                             'scenario_lint.c', 'util.c')))
        scenario = self.build / 'scenario.yaml'
        scenario.write_text(text)
        return subprocess.run([str(binary), str(scenario)], env=ENV,
                              capture_output=True, text=True, timeout=30)

    def test_scenarios_and_rejected_fields(self):
        files = sorted(SCENARIOS.glob('tc-19[78]-auto-update-*.yaml'))
        self.assertEqual(len(files), 2)
        for path in files:
            text = path.read_text()
            result = self.lint(text)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        for old, new in (('duration_minutes: 60', 'duration_minutes: 45'),
                         ('duration_minutes: 60', 'duration_minutes: 210'),
                         ('        status: done\n', '')):
            self.assertIn(old, text)
            result = self.lint(text.replace(old, new))
            self.assertNotEqual(result.returncode, 0, new)


if __name__ == '__main__':
    unittest.main()
