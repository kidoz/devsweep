"""Release preparation tests. Git writes are confined to a temporary repository."""

import hashlib
import io
import json
import os
import shutil
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "packaging"))
import prepare as tool


class Preparation(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.dest = self.root / "ready"
        self.info = {
            "path": ".github/workflows/ci.yml",
            "head_repository": {"full_name": tool.REPO},
            "head_branch": "main",
            "head_sha": "abc",
            "event": "push",
            "status": "completed",
            "conclusion": "success",
        }

    def test_require_successful_main_build(self):
        for key, value in (
            ("event", "pull_request"),
            ("head_sha", "wrong"),
            ("path", "other.yml"),
            ("head_branch", "feature"),
            ("head_repository", {"full_name": "another/repo"}),
            ("head_repository", None),
            ("status", "queued"),
            ("conclusion", "failure"),
        ):
            with (
                self.subTest(key=key),
                patch.object(tool, "api", return_value={**self.info, key: value}),
                self.assertRaisesRegex(ValueError, "successful"),
            ):
                tool.fetch(1, "abc", self.root, [])

    def test_artifact_integrity(self):
        data = io.BytesIO()
        with zipfile.ZipFile(data, "w") as archive:
            archive.writestr("SHA256SUMS", b"fixture")
        artifact = {
            "name": "devsweep-verified",
            "id": 2,
            "expired": False,
            "digest": "sha256:" + hashlib.sha256(data.getvalue()).hexdigest(),
        }

        def fetch(artifacts, names):
            with (
                patch.object(
                    tool, "api", side_effect=[self.info, {"artifacts": artifacts}]
                ),
                patch.object(
                    tool.subprocess, "check_output", return_value=data.getvalue()
                ),
            ):
                tool.fetch(1, "abc", self.root, names)

        for invalid in (
            [],
            [artifact, artifact],
            [dict(artifact, expired=True)],
            [dict(artifact, digest="wrong")],
        ):
            with self.assertRaises(ValueError):
                fetch(invalid, ["SHA256SUMS"])
        with self.assertRaisesRegex(ValueError, "contents"):
            fetch([artifact], ["different"])
        self.assertFalse((self.root / "SHA256SUMS").exists())
        fetch([artifact], ["SHA256SUMS"])
        self.assertEqual((self.root / "SHA256SUMS").read_bytes(), b"fixture")

    @unittest.skipUnless(shutil.which("git"), "git required")
    def test_local_tag_never_moves(self):
        with (
            patch.object(tool, "ROOT", self.root),
            patch.dict(
                os.environ,
                {"PATH": os.environ["PATH"], "HOME": str(self.root)},
                clear=True,
            ),
        ):
            tool.run("git", "init", "-q")
            tool.run("git", "config", "user.email", "test@example.invalid")
            tool.run("git", "config", "user.name", "Test")
            tool.run("git", "config", "tag.gpgSign", "false")
            tool.run("git", "config", "commit.gpgSign", "false")
            tool.run("git", "commit", "-q", "--allow-empty", "-m", "Release")
            commit = tool.run("git", "rev-parse", "HEAD")
            tool.tag_local("v1", commit, "Test")
            tool.tag_local("v1", commit, "Test")
            with self.assertRaisesRegex(ValueError, "different"):
                tool.tag_local("v1", "different", "Test")
            self.assertEqual(tool.run("git", "cat-file", "-t", "v1"), "tag")
            self.assertEqual(tool.run("git", "rev-parse", "v1^{}"), commit)

    def test_signing_order_and_rejection(self):
        for status in ("Invalid", "Accepted"):
            with patch.object(
                tool, "run", return_value=json.dumps({"status": status, "id": "test"})
            ) as run:
                args = ("input.zip", "signed.zip", self.root, "identity", "profile")
                if status == "Accepted":
                    tool.notarize(*args)
                else:
                    with self.assertRaisesRegex(ValueError, "Notarization failed"):
                        tool.notarize(*args)
                commands = [c.args for c in run.call_args_list]
                signs = [cmd for cmd in commands if "--sign" in cmd]
                self.assertEqual(
                    [cmd[-1].name for cmd in signs],
                    ["libNodalKit.0.11.dylib", "devsweep", "DevSweep.app"],
                )
                self.assertTrue(
                    all("--timestamp" in cmd and "runtime" in cmd for cmd in signs)
                )
                self.assertEqual(
                    [cmd[2] for cmd in commands if cmd[0] == "xcrun"],
                    ["submit", "staple", "validate"]
                    if status == "Accepted"
                    else ["submit"],
                )
                self.assertEqual(
                    commands[-1][0], "spctl" if status == "Accepted" else "xcrun"
                )

    def test_draft_gates(self):
        for flags in (["--draft"], ["--identity", "-"], ["--notary-profile", "only"]):
            with (
                patch.object(sys, "argv", ["prepare.py", "1", "out", *flags]),
                patch.object(sys, "stderr", io.StringIO()),
            ):
                with self.assertRaises(SystemExit) as error:
                    tool.main()
                self.assertEqual(error.exception.code, 2)

    def test_refuse_conflicts_before_download(self):
        argv = ["prepare.py", "1", str(self.dest), "--tag"]
        tag = "refs/tags/v" + tool.version(tool.ROOT)
        with (
            patch.object(sys, "argv", argv),
            patch.object(
                tool, "run", side_effect=["abc", "meson.build", "abc", "", "abc", ""]
            ),
            patch.object(tool, "api", return_value=[{"ref": tag}]) as api,
            patch.object(tool, "fetch") as fetch,
        ):
            with self.assertRaisesRegex(ValueError, "metadata"):
                tool.main()
            with self.assertRaisesRegex(ValueError, "Remote tag"):
                tool.main()
            self.dest.mkdir()
            with self.assertRaisesRegex(ValueError, "new output"):
                tool.main()
            api.assert_called_once()
            fetch.assert_not_called()

    def test_draft_targets_exact_commit_after_verification(self):
        args = [
            "prepare.py",
            "1",
            str(self.dest),
            "--identity",
            "Developer ID Application: Example",
            "--notary-profile",
            "profile",
            "--draft",
        ]

        def fetch(run_id, commit, dest, names):
            for name in names:
                (dest / name).write_bytes(b"fixture")

        with (
            patch.object(sys, "argv", args),
            patch.object(sys, "platform", "darwin"),
            patch.object(tool, "api", return_value=[]),
            patch.object(tool, "fetch", fetch),
            patch.object(tool, "notarize"),
            patch.object(tool, "check") as check,
            patch.object(tool, "run", side_effect=["abc", "", "url"]) as run,
        ):
            check.side_effect = [None, ValueError("verification")]
            with self.assertRaisesRegex(ValueError, "verification"):
                tool.main()
            self.assertFalse(self.dest.exists())
            self.assertEqual(run.call_count, 2)
            check.side_effect = None
            run.side_effect = ["abc", "", "url"]
            tool.main()
            cmd = run.call_args.args
            self.assertEqual(cmd[:3], ("gh", "release", "create"))
            self.assertIn("--draft", cmd)
            self.assertEqual(cmd[cmd.index("--target") + 1], "abc")
            self.assertEqual(cmd[-1], self.dest / "SHA256SUMS")
            self.assertEqual(len([v for v in cmd if isinstance(v, Path)]), 5)


if __name__ == "__main__":
    unittest.main()
