import fcntl
import json
import os
import pty
import select
import shutil
import sqlite3
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

cli = Path(sys.argv.pop(1)).absolute()
image = "sha256:" + "a" * 64
fake = r"""
import json, os, sys, time
from pathlib import Path
base = Path(os.environ["HOME"])
tool = Path(sys.argv[0]).name
args = sys.argv[1:]
with (base/"calls").open("a") as log:
    print(tool, *args, file=log)
if (base/"slow").exists():
    time.sleep(20)
if args in (["--version"], ["version"]):
    print("11.21.3")
elif tool=="go":
    build = base/"go-build"
    if (base/"redirect").exists(): build = base
    if args[0]=="env":
        print(json.dumps({"GOCACHE":str(build),"GOMODCACHE":str(base/"mod")}))
    elif args==["clean","-cache"]:
        (base/"go-build/ab/file").unlink()
        if (base/"fail").exists(): sys.exit(1)
    elif args==["clean","-modcache"]:
        (base/"mod/file").unlink()
    else: sys.exit(1)
elif tool=="npm":
    if args==["config","get","cache"]: print(base/".npm")
    elif args==["cache","clean","--force","--cache",str(base/".npm")]:
        (base/".npm/_cacache/file").unlink()
    else: sys.exit(1)
elif tool=="dotnet":
    if args[2]=="all":
        for kind in ("http-cache","global-packages","plugins-cache","temp"):
            print(kind+":",base/kind)
    elif args[2]=="http-cache":
        (base/"http-cache/file").unlink()
    else: sys.exit(1)
elif tool=="docker":
    if args[0]=="context":
        print("tcp://host" if (base/"remote").exists() else "unix:///fake.sock")
    elif args[:5]==["--host","unix:///fake.sock","image","rm","--no-prune"]:
        (base/"removed").touch()
    else: sys.exit(1)
elif tool=="curl":
    if args[-1].endswith("/info"):
        print(json.dumps({"ID":"b" if (base/"restart").exists() else "a"}))
    else:
        usage=json.loads((base/"usage").read_text())
        if (base/"removed").exists():usage["Images"]=[]
        print(json.dumps(usage["Containers"] if "all=1" in args[-1] else usage))
elif tool=="cargo":
    if args[0]=="metadata":
        workspace=Path.cwd()
        target=workspace/"target"
        if (base/"shared").exists():target=base/"project/target"
        print(json.dumps(dict(workspace_root=str(workspace),target_directory=str(target),packages=[])))
    elif "--dry-run" in args:
        print(Path.cwd()/"target/release")
    else: sys.exit(1)
"""


class Workflows(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name).resolve()
        self.root = self.base / "project"
        self.root.mkdir()
        self.bin = self.base / "bin"
        self.bin.mkdir()
        # macOS ASan also resolves its symbolizer through this isolated PATH.
        if sys.platform == "darwin" and Path("/usr/bin/atos").exists():
            (self.bin / "atos").symlink_to("/usr/bin/atos")
        self.env = dict(os.environ, HOME=str(self.base), PATH=str(self.bin))
        for key in [
            "DOCKER_HOST",
            "DOCKER_TLS_VERIFY",
            "CARGO_TARGET_DIR",
            "CARGO_BUILD_BUILD_DIR",
        ]:
            self.env.pop(key, None)
        for tool in ["go", "npm", "dotnet", "docker", "curl", "cargo"]:
            file = self.bin / tool
            file.write_text("#!" + sys.executable + "\n" + fake)
            file.chmod(0o700)

    def invoke(self, *args, code=0):
        proc = subprocess.run(
            [cli, *args],
            check=False,
            env=self.env,
            text=True,
            capture_output=True,
            timeout=20,
        )
        text = proc.stdout + proc.stderr
        self.assertEqual(proc.returncode, code, text)
        return text

    def clean(self, *args, change=lambda: None, answer="CLEAN 1", code=0):
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        proc = subprocess.Popen(
            [cli, "clean", self.root, *args],
            stdin=slave,
            stdout=slave,
            stderr=slave,
            env=self.env,
        )
        os.close(slave)
        self.addCleanup(proc.kill)
        buf = b""
        sent = False
        while select.select([master], [], [], 15)[0]:
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            if not sent and b"to confirm this plan" in buf:
                change()
                os.write(master, (answer + "\n").encode())
                sent = True
        text = buf.decode()
        self.assertTrue(sent, text)
        self.assertEqual(proc.wait(timeout=5), code, text)
        return text

    def file(self, name):
        p = self.base / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"x" * 8192)
        return p

    def test_json_preview_confirmation_and_history(self):
        file = self.file("go-build/ab/file")
        args = ("--caches", "--select", self.base / "go-build", "--json")
        preview = json.loads(self.invoke("preview", self.root, *args))
        self.assertEqual(preview["revision"], 1)
        self.assertEqual(preview["items"][0]["path"], str(self.base / "go-build"))
        self.assertTrue(preview["items"][0]["scope"])
        rejected = json.loads(self.invoke("clean", self.root, *args, code=2))
        self.assertIn("Interactive", rejected["message"])
        self.assertTrue(file.exists())
        cancelled = self.clean(*args, answer="no", code=1)
        self.assertTrue(json.loads(cancelled.splitlines()[-1])["cancelled"])
        self.assertTrue(file.exists())
        accepted = json.loads(self.clean(*args).splitlines()[-1])
        self.assertEqual(accepted["outcomes"][0]["state"], "Completed")
        self.assertFalse(file.exists())
        self.assertEqual(accepted["after"]["errors"], 0)
        history = json.loads(self.invoke("history", "--json"))
        self.assertGreater(history["samples"][0]["available_bytes"], 0)
        self.assertEqual(history["receipts"][0]["state"], "Completed")

    def test_diagnostics_and_monitor(self):
        self.file("remote")
        proc = subprocess.run(
            [cli, "scan", self.root, "--docker", "--log-json", "--json"],
            capture_output=True, text=True, env=self.env, check=True,
        )
        logs = [json.loads(line) for line in proc.stderr.splitlines()]
        self.assertTrue(any(event.get("provider") == "Docker" and
                            event["status"] == "limited" for event in logs))
        self.assertNotIn(str(self.base), proc.stderr)
        self.assertNotIn("tcp://", proc.stderr)
        self.assertIn("Docker", json.loads(proc.stdout)["providers"])
        with subprocess.Popen([cli, "monitor", self.root, "--json"],
                              stdout=subprocess.PIPE, env=self.env) as monitor:
            try:
                self.assertTrue(select.select([monitor.stdout], [], [], 10)[0])
                sample = json.loads(monitor.stdout.readline())
                self.assertEqual(sample["type"], "monitor")
                self.assertGreater(sample["capacity_bytes"], 0)
            finally:
                monitor.terminate()

    def test_overlap_pins_history_and_temp(self):
        self.file("project/package.json")
        self.file("project/node_modules/lib")
        (self.base / "alias").symlink_to(self.root)
        text = self.invoke(
            "scan",
            self.root,
            self.base / "alias",
            self.root / "node_modules",
            "--pin",
            self.root,
            "--target-gib",
            "60",
        )
        self.assertIn("1 matches.", text)
        self.assertIn("Pinned", text)
        self.assertIn("Target 60.0 GiB", self.invoke("scan", self.root))
        self.assertNotIn("Pinned", self.invoke("scan", self.root, "--unpin", self.root))
        old = self.file(".devsweep/tmp/devsweep-old.tmp")
        os.utime(old, (1, 1))
        self.file(".devsweep/tmp/devsweep-new.tmp")
        text = self.invoke("scan", self.root, "--temp")
        self.assertIn("devsweep-old", text)
        self.assertNotIn("devsweep-new", text)
        self.assertIn("bytes available", self.invoke("history"))
        with sqlite3.connect(self.base / ".devsweep/history.db") as db:
            self.assertEqual(db.execute("SELECT COUNT(*) FROM scans").fetchone()[0], 4)

    def test_provider_isolation(self):
        for tool in self.bin.iterdir():
            tool.unlink()
        self.assertIn("go unavailable", self.invoke("scan", self.root, "--caches"))
        self.assertFalse((self.base / "calls").exists())

    def test_timeout(self):
        (self.base / "slow").touch()
        text = self.invoke("scan", self.root, "--timeout-ms", "100", "--caches", code=1)
        self.assertIn("timed out", text)
        self.assertIn("Interrupted", text)

    def test_cache_scopes(self):
        args = ["--caches"]
        for path in ["go-build/ab", "mod", ".npm/_cacache", "http-cache"]:
            self.file(path + "/file")
            args.extend(
                [
                    "--select",
                    self.base / ("go-build" if path == "go-build/ab" else path),
                ]
            )
        text = self.clean(*args)
        self.assertIn("Offline", text)
        calls = (self.base / "calls").read_text()
        for cmd in [
            "go clean -cache",
            "go clean -modcache",
            "npm cache clean --force",
            "dotnet nuget locals http-cache --clear",
        ]:
            self.assertIn(cmd, calls)
        self.assertNotIn("all --clear", calls)
        self.assertNotIn("cache verify", calls)

    def test_confirmation_and_revalidation(self):
        file = self.file("go-build/ab/file")
        args = ["--caches", "--select", self.base / "go-build"]
        self.invoke("clean", self.root, *args, code=2)
        self.clean(*args, answer="yes", code=1)
        self.clean(*args, change=lambda: file.write_text("changed"), code=1)
        self.clean(*args, change=lambda: (self.base / "redirect").touch(), code=1)
        self.assertTrue(file.exists())
        self.assertNotIn("go clean", (self.base / "calls").read_text())
        self.assertIn("Unsafe cache root", self.invoke("scan", self.root, "--caches"))

    def test_lock_and_failed_journal(self):
        file = self.file("go-build/ab/file")
        args = ["--caches", "--select", self.base / "go-build"]
        with open(f"/tmp/devsweep-clean-{os.geteuid()}.lock", "a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertIn("lock unavailable", self.clean(*args, code=2))

        def block():
            db = self.base / ".devsweep/history.db"
            db.rename(db.with_suffix(".backup"))
            db.mkdir()

        self.assertIn("journal unavailable", self.clean(*args, change=block, code=1))
        self.assertTrue(file.exists())
        self.assertNotIn("go clean", (self.base / "calls").read_text())

    def test_partial_inventory(self):
        file = self.file("go-build/ab/file")
        folder = self.root / "unreadable"
        folder.mkdir()
        if os.geteuid() == 0:
            folder.joinpath(*(["x"] * 257)).mkdir(parents=True)
        else:
            folder.chmod(0)
            self.addCleanup(folder.chmod, 0o700)
        text = self.invoke(
            "preview", self.root, "--caches", "--select", self.base / "go-build", code=1
        )
        self.assertIn("Cannot fully inspect", text)
        self.assertIn("Partial", text)
        self.assertTrue(file.exists())

    def test_recovery_excludes_retained_files_and_external_links(self):
        file = self.file("go-build/ab/file")
        self.file("go-build/README")
        os.link(file, self.base / "outside")
        text = self.invoke(
            "preview", self.root, "--caches", "--select", self.base / "go-build"
        )
        self.assertIn("0 B estimated", text)

    def test_partial_and_audit(self):
        self.file("go-build/ab/file")
        self.file("mod/file")
        (self.base / "fail").touch()
        text = self.clean(
            "--caches",
            "--select",
            self.base / "go-build",
            "--select",
            self.base / "mod",
            code=1,
        )
        self.assertIn("Partial", text)
        self.assertIn("Skipped", text)
        self.assertTrue((self.base / "mod/file").exists())
        log = self.invoke("history")
        self.assertIn("Partial", log)
        self.assertNotIn("Completion unknown", log)

    def test_engine(self):
        usage = {
            "Images": [
                {
                    "Id": image,
                    "RepoTags": ["test:local"],
                    "RepoDigests": [],
                    "Size": 8192,
                    "SharedSize": 4096,
                    "Containers": 0,
                }
            ],
            "Volumes": [
                {
                    "Name": "data",
                    "Driver": "local",
                    "Labels": {},
                    "CreatedAt": "now",
                    "UsageData": None,
                }
            ],
            "Containers": [],
        }

        def save():
            (self.base / "usage").write_text(json.dumps(usage))

        save()
        args = ["--docker", "--select", image]
        text = self.invoke("scan", self.root, "--docker")
        self.assertIn("Protected", text)
        self.assertIn("4.0 KiB in engine", text)
        self.invoke("preview", self.root, "--docker", "--select", "data", code=2)
        self.clean(*args, change=lambda: (self.base / "restart").touch(), code=1)
        self.clean(*args, change=lambda: (self.base / "remote").touch(), code=1)
        (self.base / "remote").unlink()

        def stopped():
            usage["Containers"] = [
                {
                    "Id": "stopped",
                    "ImageID": image,
                    "State": "exited",
                    "Mounts": [{"Type": "volume", "Name": "data"}],
                }
            ]
            save()

        def retag():
            usage["Images"][0]["RepoTags"] = ["changed:tag"]
            save()

        self.clean(*args, change=retag, code=1)
        self.clean(*args, change=stopped, code=1)
        self.assertFalse((self.base / "removed").exists())
        self.assertIn("stopped", self.invoke("scan", self.root, "--docker"))
        usage["Containers"] = []
        save()
        self.clean(*args)
        self.assertIn("image rm --no-prune " + image, (self.base / "calls").read_text())

    def test_unreliable_cargo(self):
        self.file("project/Cargo.toml")
        debug = self.root / "target/debug"
        for d in [".fingerprint", "deps"]:
            (debug / d).mkdir(parents=True)
        args = ["--trust-cargo", "--days", "0", "--select", debug]
        self.assertIn(
            "Unexpected Cargo", self.invoke("preview", self.root, *args, code=2)
        )
        self.file("project/member/Cargo.toml")
        (self.base / "shared").touch()
        self.assertIn("shared target", self.invoke("preview", self.root, *args, code=2))

    @unittest.skipUnless(
        shutil.which("cargo") and shutil.which("git"), "requires Cargo and Git"
    )
    def test_real_cargo(self):
        self.env.update(
            PATH=os.environ["PATH"],
            RUSTUP_HOME=os.environ.get("RUSTUP_HOME", str(Path.home() / ".rustup")),
            CARGO_HOME=str(self.base / "cargo-home"),
        )

        def run(*cmd):
            subprocess.run(cmd, cwd=self.root, env=self.env, check=True)

        run("cargo", "init", "--name", "devsweep_fixture", "--vcs", "git")
        run("cargo", "build", "--offline")
        run("cargo", "build", "--release", "--offline")
        debug = self.root / "target/debug"
        args = ["--trust-cargo", "--days", "0", "--select", debug]
        if "--dry-run" not in subprocess.check_output(
            ["cargo", "clean", "--help"], cwd=self.root, env=self.env, text=True
        ):
            self.skipTest("Cargo lacks dry-run")
        self.invoke("preview", self.root, *args, "--pin", self.root, code=2)
        self.invoke("scan", self.root, "--unpin", self.root)
        with (debug / ".cargo-lock").open("a") as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertIn(
                "in progress", self.invoke("preview", self.root, *args, code=2)
            )
        outside = self.file("important")
        (debug / "link").symlink_to(outside)
        self.invoke("preview", self.root, *args, code=2)
        (debug / "link").unlink()
        run("git", "add", "-f", "target/debug/.cargo-lock")
        self.assertIn("Tracked", self.invoke("preview", self.root, *args, code=2))
        run("git", "rm", "--cached", "-f", "target/debug/.cargo-lock")
        # A plausible short name alone must never authorize removal.
        session = debug / "incremental" / "fixture-abc" / "s-one"
        session.mkdir(parents=True)
        index = session / "work-products.bin"
        candidate = session / "3pbjv99ylco2fjr6.o"
        candidate.touch()
        index.write_bytes(b"\x13x" + candidate.name.encode() + b"\xc1")
        self.assertIn("Unrecognized", self.invoke("preview", self.root, *args, code=2))
        index.write_bytes(b"\x12" + candidate.name.encode() + b"\xc1")
        self.invoke("preview", self.root, *args)
        candidate.unlink()
        index.unlink()
        session.rmdir()
        session.parent.rmdir()
        self.clean(*args, change=lambda: (debug / "notes").touch(), code=1)
        self.assertTrue((debug / "notes").exists())
        self.assertIn("Unrecognized", self.invoke("preview", self.root, *args, code=2))
        (debug / "notes").unlink()
        self.clean(*args)
        self.assertFalse(debug.exists())
        self.assertTrue((self.root / "target/release/devsweep_fixture").exists())
        self.assertTrue((self.root / "src/main.rs").exists())
        self.assertTrue(outside.exists())


# Share the fixture lock with dashboard and plan tests across build trees.
path = f"/tmp/devsweep-fixture-{os.geteuid()}.lock"
flags = os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK
with os.fdopen(os.open(path, flags, 0o600), "r+") as fixture:
    info = os.fstat(fixture.fileno())
    if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_nlink != 1:
        raise RuntimeError("Invalid fixture lock")
    fcntl.flock(fixture, fcntl.LOCK_EX)
    unittest.main(verbosity=2)
