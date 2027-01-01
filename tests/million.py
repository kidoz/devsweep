"""Opt-in million-file stress check, including cancellation and peak RSS."""

import os
import resource
import subprocess
import sys
import tempfile
from pathlib import Path

cli = Path(sys.argv[1]).absolute()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / "package.json").touch()
    for i in range(1000):
        folder = root / "node_modules" / str(i)
        folder.mkdir(parents=True)
        for j in range(1000):
            (folder / str(j)).touch()
    env = dict(os.environ, HOME=tmp)
    command = [cli, "scan", root, "--progress"]
    p = subprocess.Popen(
        command, env=env, stderr=subprocess.PIPE, stdout=subprocess.PIPE, text=True
    )
    for line in p.stderr:
        if line.startswith("Scanning"):
            p.send_signal(2)
            break
    output, _ = p.communicate(timeout=5)
    assert p.returncode == 1 and "Interrupted" in output, output
    result = subprocess.run(
        command, env=env, capture_output=True, check=True, text=True
    )
    print(result.stdout, result.stderr.splitlines()[-1])
    assert "1 matches." in result.stdout and "Finished 1001002" in result.stderr
    rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    mib = rss / (1024**2 if sys.platform == "darwin" else 1024)
    print(f"Peak RSS {mib:.1f} MiB")
    assert mib < 128
