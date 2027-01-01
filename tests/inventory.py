import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

cli = Path(sys.argv.pop(1)).absolute()


class Inventory(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        os.environ["HOME"] = str(self.root)

    def file(self, name, size=0):
        p = self.root / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b'x' * size)
        return p

    def scan(self):
        return subprocess.check_output([cli, 'scan', self.root], text=True)

    def test_scan_limits(self):
        self.file("project/package.json")
        for i in range(24):
            self.file(f"project/node_modules/{i}", 1)
        command = [cli, "scan", self.root / "project", "--json"]
        normal = json.loads(subprocess.check_output(command))
        start = time.monotonic()
        paced = subprocess.run(
            [*command, "--scan-workers", "1", "--scan-rate", "100", "--scan-adaptive", "--progress"],
            check=True, capture_output=True, text=True, timeout=8,
        )
        limited = json.loads(paced.stdout)
        self.assertGreaterEqual(time.monotonic() - start, 0.22)
        self.assertTrue(any(0 < json.loads(line)["count"] < 26
                            for line in paced.stderr.splitlines()))
        self.assertEqual(normal["resources"], limited["resources"])
        self.assertEqual(limited["entries"], 26)
        maximum = 4 if sys.platform == "linux" else 2
        for workers in range(2, maximum + 1):
            report = json.loads(subprocess.check_output([*command, "--scan-workers", str(workers)]))
            self.assertEqual(normal["resources"], report["resources"])
        for flag, value in (("--scan-workers", "0"), ("--scan-workers", str(maximum + 1)),
                            ("--scan-rate", "1000001"), ("--scan-rate", "-1"),
                            ("--lua-memory-kib", "63"), ("--lua-memory-kib", "1025")):
            result = subprocess.run([*command, flag, value], check=False, capture_output=True)
            self.assertEqual(result.returncode, 2)

    def test_batched_metadata_and_streamed_descent(self):
        # Keep caches created by the runtime in HOME out of the exact count.
        self.root = self.root / "workspace"
        self.file("package.json")
        # Short directory records, multiple batches, and a nested batch that
        # reuses the same buffer before the parent enumeration resumes.
        base = self.root / "node_modules/packages"
        files = [self.file(f"node_modules/packages/{i}/a", i % 17) for i in range(800)]
        files.extend(self.file(f"node_modules/packages/0/f{i}", i % 13) for i in range(700))
        sparse = self.file("node_modules/packages/0/sparse")
        with sparse.open("wb") as stream:
            stream.seek(1024 * 1024)
            stream.write(b"x")
        files.append(sparse)
        os.link(sparse, base / "799/alias")
        (base / "0/loop").symlink_to(base)
        report = json.loads(subprocess.check_output([cli, "scan", self.root, "--json"]))
        self.assertEqual(report["errors"], 0)
        self.assertEqual(report["entries"], len(files) + 805)
        self.assertEqual(report["links_skipped"], 1)
        self.assertEqual(len(report["resources"]), 1)
        finding = report["resources"][0]
        self.assertEqual(finding["logical_bytes"], sum(p.stat().st_size for p in files))
        self.assertEqual(finding["allocated_bytes"], sum(p.stat().st_blocks * 512 for p in files))

    def test_inventory_only_detectors(self):
        for name in (
            "py/module.py", "py/__pycache__/module.cpython-313.pyc",
            "py/.venv/pyvenv.cfg", "py/.venv/bin/activate", "py/.venv/lib/site/p.py",
            "app/build.gradle.kts", "app/build/classes/output",
            "java/pom.xml", "java/target/maven-status/manifest",
            "php/composer.json", "php/vendor/composer/installed.json", "php/vendor/autoload.php",
            "other/__pycache__/notes.pyc", "other/target/classes/file", "other/build/outputs/log",
            "other/pyvenv.cfg", "other/vendor/autoload.php", "app/target/classes/file",
        ):
            self.file(name, 10)
        output = subprocess.run(
            [cli, 'scan', self.root, '--json', '--log-json', '--progress'],
            text=True, capture_output=True, check=True,
        )
        result = json.loads(output.stdout)
        self.assertEqual(result["schema_version"], 1)
        self.assertEqual(result["type"], "scan")
        self.assertGreater(result["volumes"][0]["capacity_bytes"], 0)
        rows = result["resources"]
        self.assertEqual(len(rows), 5)
        self.assertEqual({row["kind"] for row in rows},
                         {"Python bytecode", "Python venv", "Gradle", "Maven", "Composer"})
        for row in rows:
            self.assertFalse(row["eligible"])
            self.assertEqual(row["status"], "Inspect")
            self.assertIsNone(row["estimated_bytes"])
            self.assertGreater(row["logical_bytes"], 0)
            self.assertTrue(row["owners"] and row["evidence"])
        logs = [json.loads(line) for line in output.stderr.splitlines()]
        self.assertNotIn(str(self.root), output.stderr)
        self.assertEqual(logs[-1]["type"], "scan")
        self.assertEqual(logs[-1]["count"], 5)
        preview = subprocess.run(
            [cli, "preview", self.root, "--select", rows[0]["path"], "--json"],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(preview.returncode, 2)
        self.assertEqual(json.loads(preview.stdout)["type"], "error")
        self.assertTrue(Path(rows[0]["path"]).exists())

    def test_json_paths_and_age(self):
        suffix = os.fsdecode(b'\xff') if sys.platform == 'linux' else '\ufffd'
        directory = 'quote"\n' + suffix
        self.file(directory + '/package.json')
        self.file(directory + '/node_modules/test')
        report = json.loads(subprocess.check_output([cli, 'scan', self.root, '--json']))
        self.assertIn('quote"\n\ufffd', report["resources"][0]["path"])
        filtered = json.loads(subprocess.check_output([cli, 'scan', self.root, '--days', '1', '--json']))
        self.assertEqual(filtered["resources"], [])

    def test_settings_migration(self):
        self.file('project/package.json')
        self.file('project/node_modules/file')
        state = self.root / '.devsweep'
        state.mkdir(mode=0o700)
        settings = state / 'settings'
        legacy = f'devsweep-1\npin "{self.root}/project"\ntarget {self.root.stat().st_dev} 123\n'
        settings.write_text(legacy)
        self.assertIn('Pinned', self.scan())
        self.assertEqual(settings.read_text(), legacy)
        result = json.loads(subprocess.check_output(
            [cli, 'scan', self.root, '--monitor-seconds', '45', '--json']
        ))
        self.assertTrue(result['resources'][0]['pinned'])
        self.assertEqual(result['volumes'][0]['target_bytes'], 123)
        migrated = settings.read_text()
        self.assertTrue(migrated.startswith("devsweep-2\nmonitor-seconds 45\n"))
        self.assertIn('Pinned', self.scan())
        self.assertEqual(settings.stat().st_mode & 0o077, 0)
        for seconds in ('0', '4', '86401'):
            rejected = subprocess.run(
                [cli, "scan", self.root, "--monitor-seconds", seconds], check=False, capture_output=True
            )
            self.assertEqual(rejected.returncode, 2)
            self.assertEqual(settings.read_text(), migrated)

    def test_settings_reject_invalid(self):
        state = self.root / '.devsweep'
        state.mkdir(mode=0o700)
        settings = state / 'settings'
        for data in ('devsweep-3\n', 'devsweep-2\n', 'devsweep-2\nmonitor-seconds 0\n',
                     'devsweep-2\nmonitor-seconds 5\nmonitor-seconds 5\n',
                     'devsweep-1\ntarget 10 -1\n', 'devsweep-1\npin "relative"\n'):
            settings.write_text(data)
            rejected = subprocess.run(
                [cli, 'scan', self.root, '--target-gib', '1'], check=False, capture_output=True
            )
            self.assertEqual(rejected.returncode, 2, data)
            self.assertEqual(settings.read_text(), data)

    def test_rust(self):
        self.file('app/Cargo.toml')
        for profile in ('debug', 'release'):
            self.file(f'app/target/{profile}/.fingerprint/hash')
            self.file(f'app/target/{profile}/deps/lib', 8192)
        self.file('other/target/debug/.fingerprint/hash')
        self.file('other/target/debug/deps/lib')
        self.file('third/Cargo.toml')
        self.file('third/target/debug/notes')
        result = self.scan()
        self.assertIn('2 matches.', result)
        self.assertIn('app/target/debug', result)
        self.assertIn('app/target/release', result)

    def test_cargo_build_layout(self):
        self.file('Cargo.toml')
        self.file('target/debug/.cargo-lock')
        self.file('target/debug/build/app/hash/fingerprint/invoked.timestamp')
        self.file('target/debug/incremental/object')
        self.file('target/release/build/notes')
        self.file('target/release/incremental/notes')
        result = self.scan()
        self.assertIn('1 matches.', result)
        self.assertIn('target/debug', result)
        self.assertNotIn('target/release', result)

    def test_ownership_and_order(self):
        self.file('dot/app.csproj')
        self.file('dot/obj/project.assets.json', 65536)
        self.file('dot/bin/out', 32768)
        self.file('buildDir/meson-info/intro-projectinfo.json')
        self.file('buildDir/meson-private/coredata.dat')
        self.file('out/CMakeCache.txt')
        self.file('out/CMakeFiles/info')
        self.file('bin/important')
        self.file('.git/out/CMakeCache.txt')
        self.file('.git/out/CMakeFiles/info')
        result = self.scan()
        self.assertIn('4 matches.', result)
        self.assertIn('Meson', result)
        self.assertIn('CMake', result)
        self.assertLess(result.index('dot/obj'), result.index('dot/bin'))

    def test_links_and_nested_outputs(self):
        self.file('web/package.json')
        self.file('web/node_modules/library/package.json')
        f = self.file('web/node_modules/library/node_modules/sub/lib', 8192)
        os.link(f, f.with_name('copy'))
        (self.root / 'web/node_modules/loop').symlink_to(self.root)
        (self.root / 'alias').symlink_to(self.root / 'web')
        result = self.scan()
        self.assertIn('1 matches.', result)
        self.assertIn('8.0 KiB  Node', result)
        self.assertIn('Skipped links: 2', result)
        self.assertEqual(f.read_bytes(), b'x' * 8192)

    def test_invalid_input(self):
        for args in (['clean', self.root], ['scan', self.root / 'missing']):
            proc = subprocess.run([cli, *args], check=False, capture_output=True)
            self.assertEqual(proc.returncode, 2)


unittest.main()
