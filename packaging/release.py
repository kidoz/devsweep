"""Prepare and verify local DevSweep releases. No commits, tags or uploads."""

import argparse
import hashlib
import io
import plistlib
import re
import subprocess
import tarfile
import zipfile
from email.parser import BytesParser
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NODALKIT_DYLIB = "libNodalKit.0.11.dylib"
VERSION = re.compile(r"project\('devsweep',\s*'cpp',\s*version\s*:\s*'(\d+\.\d+\.\d+)'")


def version(root):
    match = VERSION.search((root / "meson.build").read_text())
    if not match:
        raise ValueError("Missing DevSweep project version")
    return match[1]


def bump(root, part, notes):
    old = version(root)
    numbers = list(map(int, old.split(".")))
    index = ("major", "minor", "patch").index(part)
    numbers[index] += 1
    numbers[index + 1 :] = [0] * (2 - index)
    new = ".".join(map(str, numbers))
    changelog = root / "CHANGELOG.md"
    history = changelog.read_text()
    if not history.startswith("# DevSweep changes\n\n## " + old + "\n"):
        raise ValueError("Resolve the mismatch between changelog and Meson first")
    if not notes or any(not n.strip() or len(n.splitlines()) != 1 for n in notes):
        raise ValueError("Provide one nonempty line for each release note")
    section = "## " + new + "\n\n" + "".join(f"- {n.strip()}\n" for n in notes)
    build = root / "meson.build"
    source = build.read_text()
    start, end = VERSION.search(source).span(1)
    readme = root / "README.md"
    text = readme.read_text().replace(f"local {old} packages", f"local {new} packages")
    text = text.replace(f"devsweep_{old}_", f"devsweep_{new}_")
    changelog.write_text(history.replace("## " + old, section + "\n## " + old, 1))
    readme.write_text(text)
    build.write_text(source[:start] + new + source[end:])
    return new


def check_deb(path, release, arch):
    # Read control metadata without installing or unpacking into the workspace.
    control = subprocess.check_output(["ar", "p", path, "control.tar.xz"])
    with tarfile.open(fileobj=io.BytesIO(control), mode="r:xz") as archive:
        metadata = BytesParser().parsebytes(archive.extractfile("./control").read())
    if (metadata["Package"], metadata["Version"], metadata["Architecture"]) != (
        "devsweep",
        release,
        arch,
    ):
        raise ValueError(f"Unexpected package metadata in {path.name}")


def check_mac(path, release):
    base = "DevSweep/DevSweep.app/Contents/"
    with zipfile.ZipFile(path) as archive:
        if archive.testzip() is not None:
            raise ValueError(f"Invalid ZIP contents in {path.name}")
        info = plistlib.loads(archive.read(base + "Info.plist"))
        if (
            info["CFBundleVersion"] != release
            or info["CFBundleShortVersionString"] != release
        ):
            raise ValueError("Unexpected macOS bundle version")
        for entry in (
            "MacOS/devsweep",
            "MacOS/devsweep-desktop",
            f"Frameworks/{NODALKIT_DYLIB}",
        ):
            with archive.open(base + entry) as binary:
                # Little-endian Mach-O 64 header and CPU_TYPE_ARM64.
                if binary.read(8) != bytes.fromhex("cffaedfe0c000001"):
                    raise ValueError(f"Expected arm64 binary in {entry}")


def package_names(release):
    mac = f"devsweep-{release}-macos-arm64.zip"
    debs = {arch: f"devsweep_{release}_{arch}.deb" for arch in ("amd64", "arm64")}
    return mac, debs


def check(root, directory, assemble=False):
    release = version(root)
    history = (root / "CHANGELOG.md").read_text()
    prefix = f"# DevSweep changes\n\n## {release}\n\n"
    if not history.startswith(prefix):
        raise ValueError("Changelog does not match Meson")
    notes = (
        f"# DevSweep {release}\n\n"
        + history[len(prefix) :].split("\n## ", 1)[0].strip()
        + "\n"
    )
    mac_name, deb_names = package_names(release)
    mac = directory / mac_name
    debs = {arch: directory / name for arch, name in deb_names.items()}
    packages = [mac, *debs.values()]
    found = {p for p in directory.iterdir() if p.suffix in {".deb", ".zip"}}
    if found != set(packages) or any(
        p.is_symlink() or not p.is_file() for p in packages
    ):
        raise ValueError(f"Expected exactly three regular DevSweep {release} packages")
    check_mac(mac, release)
    for arch, path in debs.items():
        check_deb(path, release, arch)
    sums = "".join(
        f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n" for p in packages
    )
    for name, expected in (("SHA256SUMS", sums), ("RELEASE_NOTES.md", notes)):
        path = directory / name
        if assemble and not path.exists():
            with path.open("x") as file:
                file.write(expected)
        if path.is_symlink() or path.read_text() != expected:
            raise ValueError(f"{name} mismatch. Use a fresh directory for a new build.")
    print(f"Verified DevSweep {release} packages, checksums and release notes")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    update = commands.add_parser("bump")
    update.add_argument("part", choices=["major", "minor", "patch"])
    update.add_argument("--note", action="append", required=True)
    for name in ("assemble", "verify"):
        commands.add_parser(name).add_argument("directory", type=Path)
    args = parser.parse_args()
    if args.command == "bump":
        print(bump(ROOT, args.part, args.note))
    else:
        check(ROOT, args.directory, args.command == "assemble")


if __name__ == "__main__":
    try:
        main()
    except (
        OSError,
        ValueError,
        KeyError,
        tarfile.TarError,
        zipfile.BadZipFile,
        subprocess.CalledProcessError,
    ) as error:
        raise SystemExit(str(error)) from error
