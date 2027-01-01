"""Opt-in local Docker test. Only disposable, uniquely labeled fixtures are used."""

import io
import os
import pty
import select
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
import uuid
from pathlib import Path


def run(*args, **kwargs):
    return (
        subprocess.run(args, check=True, stdout=subprocess.PIPE, timeout=60, **kwargs)
        .stdout.decode()
        .strip()
    )


class LiveDocker(unittest.TestCase):
    def setUp(self):
        for key in ("DOCKER_HOST", "DOCKER_TLS_VERIFY"):
            self.assertNotIn(key, os.environ)
        host = run(
            "docker", "context", "inspect", "--format", "{{.Endpoints.docker.Host}}"
        )
        self.assertTrue(host.startswith("unix:///") and Path(host[7:]).is_socket())
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        home = Path(tmp.name).resolve()
        self.project = home / "project"
        self.project.mkdir()
        self.env = dict(os.environ, HOME=str(home), DOCKER_CONFIG=str(home / ".docker"))
        self.env.pop("DOCKER_CONTEXT", None)
        self.docker("context", "create", "local", "--docker", "host=" + host)
        self.env["DOCKER_CONTEXT"] = "local"
        self.name = "devsweep-test-" + uuid.uuid4().hex
        self.label = "devsweep.fixture=" + self.name
        self.tag = self.name + ":local"
        archive = io.BytesIO()
        data = self.name.encode()
        with tarfile.open(fileobj=archive, mode="w") as tar:
            info = tarfile.TarInfo("fixture")
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
        self.image = self.docker(
            "image",
            "import",
            "--change",
            "LABEL " + self.label,
            "-",
            self.tag,
            input=archive.getvalue(),
        )
        self.assertRegex(self.image, "^sha256:[0-9a-f]{64}$")
        self.addCleanup(self.remove_image)
        self.assertEqual(self.image, self.owned_image())
        self.volume = self.docker("volume", "create", "--label", self.label, self.name)
        self.assertEqual(self.volume, self.name)
        self.addCleanup(self.remove_volume)

    def docker(self, *args, **kwargs):
        return run("docker", *args, env=self.env, **kwargs)

    def owned_image(self):
        return self.docker(
            "image",
            "ls",
            "--no-trunc",
            "-q",
            "--filter",
            "label=" + self.label,
            self.tag,
        )

    def remove_image(self):
        if self.owned_image() == self.image:
            self.docker("image", "rm", "--no-prune", self.image)

    def check_volume(self):
        self.assertEqual(
            self.docker(
                "volume",
                "inspect",
                "--format",
                '{{index .Labels "devsweep.fixture"}}',
                self.volume,
            ),
            self.name,
        )

    def remove_volume(self):
        self.check_volume()
        self.docker("volume", "rm", self.volume)

    def command(self, action, resource):
        return [
            cli,
            action,
            self.project,
            "--docker",
            "--timeout-ms",
            "30000",
            "--select",
            resource,
        ]

    def blocked(self, resource):
        result = subprocess.run(
            self.command("preview", resource),
            check=False,
            env=self.env,
            capture_output=True,
            timeout=90,
        )
        self.assertEqual(result.returncode, 2)
        self.assertTrue(
            b"Protected, recent, incomplete or inspect-only" in result.stderr
        )

    def clean(self, change, expected):
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        proc = subprocess.Popen(
            self.command("clean", self.image),
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=self.env,
        )
        os.close(slave)
        self.addCleanup(proc.wait, 10)
        self.addCleanup(proc.kill)
        deadline = time.monotonic() + 120
        buf = bytearray()
        sent = False
        while select.select([master], [], [], max(0, deadline - time.monotonic()))[0]:
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
            if not sent and b"Type CLEAN 1 to confirm this plan" in buf:
                review = buf.rpartition(b"Review 1 ")[2]
                self.assertEqual(review.count(b"Docker image  "), 1)
                self.assertTrue(
                    b"Docker image  " + self.image.encode() + b"  " in review
                )
                self.assertTrue(self.tag.encode() in review)
                self.assertEqual(self.owned_image(), self.image)
                change()
                os.write(master, b"CLEAN 1\n")
                sent = True
        self.assertTrue(sent, "No review prompt for fixture image")
        self.assertEqual(proc.wait(timeout=10), expected)
        return buf

    def test_scoped_cleanup(self):
        def create_reference():
            self.container = self.docker(
                "create",
                "--label",
                self.label,
                "--mount",
                f"type=volume,source={self.volume},target=/data",
                self.image,
                "/never-started",
            )
            self.assertRegex(self.container, "^[0-9a-f]{64}$")
            self.addCleanup(remove_reference)

        def remove_reference():
            if self.container:
                self.docker("container", "rm", self.container)
                self.container = None

        self.blocked(self.volume)
        result = self.clean(create_reference, 1)
        self.assertTrue(b"references changed" in result)
        self.assertEqual(self.owned_image(), self.image)
        self.blocked(self.image)
        self.blocked(self.volume)
        remove_reference()
        result = self.clean(lambda: None, 0)
        self.assertTrue(b"Completed  " + self.image.encode() in result)
        self.assertFalse(self.owned_image())
        self.check_volume()


if __name__ == "__main__":
    cli = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
