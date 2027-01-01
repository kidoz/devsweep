"""Exercise the release CLI in an isolated source tree."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class Release(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.tool = self.root / "packaging/release.py"
        self.tool.parent.mkdir()
        shutil.copy(
            Path(__file__).resolve().parents[1] / "packaging/release.py", self.tool
        )
        (self.root / "meson.build").write_text(
            "project('devsweep', 'cpp', version : '1.2.3')\n"
        )
        (self.root / "README.md").write_text(
            "local 1.2.3 packages devsweep_1.2.3_amd64.deb"
        )
        self.notes = self.root / "CHANGELOG.md"
        self.notes.write_text("# DevSweep changes\n\n## 1.2.3\n\n- Previous release\n")

    def invoke(self, *args, success=True):
        result = subprocess.run(
            [sys.executable, self.tool, *args],
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_version_and_changelog(self):
        for part, expected in (
            ("patch", "1.2.4"),
            ("minor", "1.3.0"),
            ("major", "2.0.0"),
        ):
            self.assertEqual(
                self.invoke("bump", part, "--note", "Check migration"), expected
            )
            self.assertIn(
                f"version : '{expected}'", (self.root / "meson.build").read_text()
            )
            self.assertIn(
                f"devsweep_{expected}_amd64", (self.root / "README.md").read_text()
            )
            self.assertTrue(
                self.notes.read_text().startswith(
                    f"# DevSweep changes\n\n## {expected}\n"
                )
            )
        self.assertIn("- Previous release", self.notes.read_text())
        self.assertEqual(self.notes.read_text().count("- Check migration"), 3)

    def test_fail_closed(self):
        original = (self.root / "meson.build").read_bytes()
        self.invoke("bump", "patch", "--note", " ", success=False)
        self.invoke("assemble", self.root, success=False)
        self.assertFalse((self.root / "SHA256SUMS").exists())
        self.notes.write_text("Wrong version")
        self.invoke("bump", "patch", "--note", "Test", success=False)
        self.assertEqual(original, (self.root / "meson.build").read_bytes())


if __name__ == "__main__":
    unittest.main()
