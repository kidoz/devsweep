"""Opt-in stress check for traversal, cancellation and peak RSS."""

import argparse
import json
import os
import resource
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

LAYOUTS = (
    ("package.json", "node_modules", "Node"),
    ("build.gradle", "build", "Gradle"),
    ("pom.xml", "target", "Maven"),
    ("project.csproj", "bin", ".NET"),
)


def layout(group, mixed):
    return LAYOUTS[group % len(LAYOUTS) if mixed else 0]


def populate(root, millions, mixed=False):
    for group in range(millions):
        project = root / str(group)
        project.mkdir()
        marker, output, _ = layout(group, mixed)
        (project / marker).write_text("{}", encoding="utf-8")
        for i in range(1000):
            folder = project / output / ("classes" if i == 0 else str(i))
            folder.mkdir(parents=True)
            directory = os.open(folder, os.O_RDONLY)
            try:
                for j in range(1000):
                    os.close(
                        os.open(
                            str(j),
                            os.O_CREAT | os.O_EXCL | os.O_WRONLY,
                            dir_fd=directory,
                        )
                    )
            finally:
                os.close(directory)


def child_cpu():
    usage = resource.getrusage(resource.RUSAGE_CHILDREN)
    return usage.ru_utime + usage.ru_stime


def verify(
    cli, root, home, millions, background, mixed=False, baseline=None, workers=None
):
    env = dict(os.environ, HOME=str(home))
    command = [cli, "scan", root, "--progress"]
    if workers:
        command.extend(["--scan-workers", str(workers)])
    if background:
        command.append("--scan-background")
    with subprocess.Popen(
        command, env=env, stderr=subprocess.PIPE, stdout=subprocess.PIPE, text=True
    ) as process:
        for line in process.stderr:
            if line.startswith("Scanning"):
                start = time.monotonic()
                process.send_signal(signal.SIGINT)
                break
        else:
            raise AssertionError("Scan ended before the cancellation check")
        output, _ = process.communicate(timeout=5)
        cancel_ms = (time.monotonic() - start) * 1000
        assert process.returncode == 1 and "Interrupted" in output, output
    cpu_start = child_cpu()
    start = time.monotonic()
    result = subprocess.run(
        [*command, "--json"], env=env, capture_output=True, check=True, text=True
    )
    elapsed = time.monotonic() - start
    cpu = child_cpu() - cpu_start
    entries = millions * 1_001_003
    report = json.loads(result.stdout)
    assert report["entries"] == entries, report
    assert not report["errors"] and not report["interrupted"], report
    assert len(report["resources"]) == millions, report
    expected = {}
    for group in range(millions):
        _, output, kind = layout(group, mixed)
        expected[str(Path(root).resolve() / str(group) / output)] = kind
    assert {row["path"]: row["kind"] for row in report["resources"]} == expected
    assert all(
        not row["partial"] and not row["eligible"] and row["logical_bytes"] == 0
        for row in report["resources"]
    )
    rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    mib = rss / (1024**2 if sys.platform == "darwin" else 1024)
    print(
        f"{entries} entries in {elapsed:.2f} s, {entries / elapsed:.0f} entries/s, "
        f"peak RSS {mib:.1f} MiB, cancellation {cancel_ms:.1f} ms, CPU {cpu:.2f} s"
    )
    assert mib < 128
    if baseline:
        cpu_start = child_cpu()
        start = time.monotonic()
        raw = subprocess.check_output(
            [baseline, "scan", root, "--progress", "--json"]
            + (["--scan-background"] if background else []),
            env=env,
            timeout=600,
            stderr=subprocess.PIPE,
        )
        reference_seconds = time.monotonic() - start
        reference_cpu = child_cpu() - cpu_start
        reference = json.loads(raw)
        for field in ("started", "finished", "volumes"):
            reference.pop(field)
            report.pop(field)
        if reference != report:
            raise AssertionError("Inventory differs from the baseline")
        print(
            f"Baseline inventory matched in {reference_seconds:.2f} s, CPU {reference_cpu:.2f} s"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cli", type=Path)
    parser.add_argument("--millions", type=int, choices=range(1, 11), default=1)
    parser.add_argument("--baseline", type=Path, help="Compare against a previous CLI")
    parser.add_argument(
        "--workers",
        type=int,
        choices=range(1, 5 if sys.platform == "linux" else 3),
        help="Candidate worker limit",
    )
    parser.add_argument("--background", action="store_true")
    parser.add_argument(
        "--mixed",
        action="store_true",
        help="Cycle Node, Gradle, Maven and .NET layouts",
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "projects"
        root.mkdir()
        populate(root, args.millions, args.mixed)
        verify(
            args.cli.absolute(),
            root,
            tmp,
            args.millions,
            args.background,
            args.mixed,
            args.baseline.absolute() if args.baseline else None,
            args.workers,
        )


if __name__ == "__main__":
    main()
