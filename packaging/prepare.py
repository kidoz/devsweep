"""Prepare a verified main build locally, optionally creating a GitHub draft."""

import argparse
import hashlib
import io
import json
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

from release import NODALKIT_DYLIB, ROOT, check, package_names, version

REPO = "kidoz/devsweep"


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def api(path):
    return json.loads(run("gh", "api", f"repos/{REPO}/{path}"))


def fetch(run_id, commit, dest, names):
    path = f"actions/runs/{run_id}"
    info = api(path)
    if (
        info["path"] != ".github/workflows/ci.yml"
        or (info["head_repository"] or {}).get("full_name") != REPO
        or info["event"] not in ("push", "workflow_dispatch")
        or info["head_branch"] != "main"
        or info["head_sha"] != commit
        or info["status"] != "completed"
        or info["conclusion"] != "success"
    ):
        raise ValueError("Expected successful DevSweep CI on main at local HEAD")
    artifacts = [
        a
        for a in api(path + "/artifacts")["artifacts"]
        if a["name"] == "devsweep-verified" and not a["expired"]
    ]
    if len(artifacts) != 1:
        raise ValueError("Expected one available devsweep-verified artifact")
    artifact = artifacts[0]
    data = subprocess.check_output(
        ["gh", "api", f"repos/{REPO}/actions/artifacts/{artifact['id']}/zip"], cwd=ROOT
    )
    if artifact["digest"] != "sha256:" + hashlib.sha256(data).hexdigest():
        raise ValueError("GitHub artifact digest mismatch")
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        if sorted(archive.namelist()) != sorted(names):
            raise ValueError("Unexpected release artifact contents")
        for name in names:
            (dest / name).write_bytes(archive.read(name))
    print(
        f"Verified GitHub artifact {artifact['id']} at {commit} ({artifact['digest']})"
    )


def notarize(source, dest, work, identity, profile):
    folder = work / "DevSweep"
    app = folder / "DevSweep.app"
    run("ditto", "-x", "-k", source, work)
    run("codesign", "--verify", "--deep", "--strict", app)
    # Sign nested code first. Signing the bundle covers the main executable.
    for target in (
        app / "Contents/Frameworks" / NODALKIT_DYLIB,
        app / "Contents/MacOS/devsweep",
        app,
    ):
        run(
            "codesign",
            "--force",
            "--options",
            "runtime",
            "--timestamp",
            "--sign",
            identity,
            target,
        )
    run("codesign", "--verify", "--deep", "--strict", app)
    submission = work / "submit.zip"
    run("ditto", "-c", "-k", "--keepParent", app, submission)
    result = json.loads(
        run(
            "xcrun",
            "notarytool",
            "submit",
            submission,
            "--keychain-profile",
            profile,
            "--wait",
            "--output-format",
            "json",
        )
    )
    print(f"Apple submission {result['id']} returned {result['status']}")
    if result["status"] != "Accepted":
        raise ValueError(
            "Notarization failed. Inspect the submission using notarytool log."
        )
    run("xcrun", "stapler", "staple", app)
    run("ditto", "-c", "-k", "--keepParent", folder, dest)
    extracted = work / "extracted"
    run("ditto", "-x", "-k", dest, extracted)
    final = extracted / "DevSweep/DevSweep.app"
    run("codesign", "--verify", "--deep", "--strict", final)
    run("xcrun", "stapler", "validate", final)
    run("spctl", "--assess", "--type", "execute", final)


def tag_local(tag, commit, title):
    ref = f"refs/tags/{tag}"
    if run("git", "tag", "--list", tag):
        if run("git", "rev-parse", ref + "^{commit}") != commit:
            raise ValueError(f"{tag} already points to a different commit")
    else:
        run("git", "tag", "-a", tag, commit, "-m", title)


def prepare(args):
    release = version(ROOT)
    title = f"DevSweep {release}"
    tag = f"v{release}"
    commit = run("git", "rev-parse", "HEAD")
    if run("git", "diff", "--name-only", commit, "--", "meson.build", "CHANGELOG.md"):
        raise ValueError("Release metadata differs from HEAD")
    dest = args.directory.absolute()
    if dest.exists() or dest.is_symlink():
        raise ValueError("Use a new output directory")
    if args.tag or args.draft:
        refs = api(f"git/matching-refs/tags/{tag}")
        if any(ref["ref"] == f"refs/tags/{tag}" for ref in refs):
            raise ValueError(f"Remote tag {tag} already exists")
    mac, debs = package_names(release)
    assets = [mac, *debs.values(), "SHA256SUMS"]
    notes = "RELEASE_NOTES.md"
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as temp:
        work = Path(temp)
        original = work / "ci"
        original.mkdir()
        fetch(args.run_id, commit, original, [*assets, notes])
        check(ROOT, original)
        ready = original
        if args.identity:
            ready = work / "signed"
            ready.mkdir()
            notarize(
                original / mac, ready / mac, work, args.identity, args.notary_profile
            )
            for name in debs.values():
                shutil.copyfile(original / name, ready / name)
            check(ROOT, ready, assemble=True)
        ready.rename(dest)
    print(f"Prepared {tag} in {dest}")
    if args.tag:
        tag_local(tag, commit, title)
        print(f"Local tag {tag} at {commit}")
    if args.draft:
        # Never push a tag or publish. Pin the pending GitHub tag to this exact SHA.
        print(
            run(
                "gh",
                "release",
                "create",
                tag,
                "--repo",
                REPO,
                "--draft",
                "--target",
                commit,
                "--title",
                title,
                "--notes-file",
                dest / notes,
                *(dest / name for name in assets),
            )
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run_id", type=int)
    parser.add_argument("directory", type=Path)
    parser.add_argument(
        "--tag", action="store_true", help="Create a local annotated tag"
    )
    parser.add_argument("--identity", help="Full Developer ID Application identity")
    parser.add_argument("--notary-profile", help="Keychain profile for notarytool")
    parser.add_argument(
        "--draft", action="store_true", help="Upload a notarized draft to GitHub"
    )
    args = parser.parse_args()
    if (args.identity is not None or args.notary_profile is not None) and (
        sys.platform != "darwin"
        or not (args.identity or "").startswith("Developer ID Application: ")
        or not (args.notary_profile or "").strip()
    ):
        parser.error(
            "Signing requires macOS, a Developer ID Application and a Keychain profile"
        )
    if args.draft and not args.identity:
        parser.error("A GitHub draft requires signing and notarization")
    prepare(args)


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
