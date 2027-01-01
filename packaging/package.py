"""Package an already tested, native release build with its wrapped libraries."""

import argparse
import configparser
import json
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def output(*args, **kwargs):
    return subprocess.check_output(args, text=True, **kwargs).strip()


def wrap_dir(name):
    config = configparser.ConfigParser()
    config.read(ROOT / "subprojects" / (name + ".wrap"))
    return ROOT / "subprojects" / config["wrap-file"]["directory"]


def copy_readme(directory):
    for document in ("README.md", "CHANGELOG.md"):
        shutil.copy(ROOT / document, directory)
    shutil.copytree(ROOT / "docs", directory / "docs")
    (directory / "assets").mkdir()
    shutil.copy(ROOT / "assets/logo.svg", directory / "assets")


def stage(targets, binary_dir, library_dir, docs):
    for directory in (binary_dir, library_dir, docs):
        directory.mkdir(parents=True, exist_ok=True)
    cli, desktop, library = (
        Path(shutil.copy(targets[name], directory))
        for name, directory in (
            ("devsweep", binary_dir),
            ("devsweep-desktop", binary_dir),
            ("NodalKit", library_dir),
        )
    )
    copy_readme(docs)
    lua_header = (wrap_dir("lua") / "src/lua.h").read_text()
    start = lua_header.index("* Copyright (C)")
    end = lua_header.index("********", start)
    notices = [
        "NodalKit\n" + (wrap_dir("nodalkit") / "LICENSE").read_text(),
        "json-c\n" + (wrap_dir("json-c") / "COPYING").read_text(),
        "SQLite is in the public domain.\n",
        "Lua\n" + lua_header[start:end],
    ]
    (docs / "copyright").write_text("\n".join(notices))
    return cli, desktop, library


def macos_icon(work, resources):
    iconset = work / "DevSweep.iconset"
    iconset.mkdir()
    for size in (16, 32, 128, 256, 512):
        for scale, suffix in ((1, ""), (2, "@2x")):
            pixels = size * scale
            # Leave room around the tile to align with other macOS app icons.
            side = str(round(pixels * 0.875))
            png = iconset / f"icon_{size}x{size}{suffix}.png"
            output(
                "sips", "-s", "format", "png", "-z", side, side,
                "-p", str(pixels), str(pixels), ROOT / "packaging/devsweep.svg",
                "--out", png,
            )
    icon = resources / "DevSweep.icns"
    output("iconutil", "-c", "icns", iconset, "-o", icon)
    return icon.name


def macos(targets, version, work, dest):
    folder = work / "DevSweep"
    app = folder / "DevSweep.app"
    contents = app / "Contents"
    cli, desktop, library = stage(
        targets, contents / "MacOS", contents / "Frameworks", contents / "Resources"
    )
    arch = output("lipo", "-archs", desktop)
    paths = re.findall(
        r"path (@loader_path/subprojects/\S+) \(offset", output("otool", "-l", desktop)
    )
    (old_path,) = paths
    output(
        "install_name_tool",
        "-rpath",
        old_path,
        "@executable_path/../Frameworks",
        desktop,
    )
    minimum = []
    for binary in (cli, desktop, library):
        if output("lipo", "-archs", binary) != arch:
            raise ValueError(f"Architecture mismatch in {binary}")
        minimum.append(re.search(r"minos (\S+)", output("otool", "-l", binary))[1])
        output("codesign", "--force", "--sign", "-", binary)
    info = {
        "CFBundleExecutable": desktop.name,
        "CFBundleIconFile": macos_icon(work, contents / "Resources"),
        "CFBundleName": "DevSweep",
        "CFBundleIdentifier": "local.devsweep.desktop",
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": version,
        "CFBundleShortVersionString": version,
        "LSMinimumSystemVersion": max(
            minimum, key=lambda s: tuple(map(int, s.split(".")))
        ),
        "NSHighResolutionCapable": True,
    }
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    output("codesign", "--force", "--sign", "-", app)
    output("codesign", "--verify", "--deep", "--strict", app)
    copy_readme(folder)
    archive = dest / f"devsweep-{version}-macos-{arch}.zip"
    output("ditto", "-c", "-k", "--keepParent", folder, archive)
    return archive


def debian(targets, version, work, dest):
    arch = output("dpkg", "--print-architecture")
    root = work / "package"
    usr = root / "usr"
    cli, desktop, library = stage(
        targets, usr / "bin", usr / "lib/devsweep", usr / "share/doc/devsweep"
    )
    # Meson builds the full version, but the loader requests the minor SONAME.
    soname = output("patchelf", "--print-soname", library)
    library = library.rename(library.with_name(soname))
    output("patchelf", "--set-rpath", "$ORIGIN/../lib/devsweep", desktop)
    entry = ROOT / "packaging/devsweep.desktop"
    output("desktop-file-validate", entry)
    (usr / "share/applications").mkdir()
    shutil.copy(entry, usr / "share/applications")
    icons = usr / "share/icons/hicolor/scalable/apps"
    icons.mkdir(parents=True)
    shutil.copy(ROOT / "packaging/devsweep.svg", icons)
    (root / "DEBIAN").mkdir()
    (work / "debian").mkdir()
    (work / "debian/control").write_text(
        "Source: devsweep\n\nPackage: devsweep\nArchitecture: any\n"
    )
    deps = output(
        "dpkg-shlibdeps",
        "-O",
        "-l" + str(library.parent),
        cli,
        desktop,
        library,
        cwd=work,
    )
    depends = deps.removeprefix("shlibs:Depends=")
    if not depends or depends == deps or "\n" in depends:
        raise ValueError(f"Unexpected dependencies: {deps}")
    (root / "DEBIAN/control").write_text(f"""Package: devsweep
Version: {version}
Architecture: {arch}
Section: devel
Priority: optional
Maintainer: DevSweep local builds <devsweep@localhost.invalid>
Depends: {depends}
Description: Developer storage inventory and reviewed cleanup
 Includes a command line tool and a Wayland desktop application.
""")
    archive = dest / f"devsweep_{version}_{arch}.deb"
    output("dpkg-deb", "-Zxz", "--build", "--root-owner-group", root, archive)
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    info = args.build / "meson-info"
    project = json.loads((info / "intro-projectinfo.json").read_text())
    options = json.loads((info / "intro-buildoptions.json").read_text())
    if not any(o["name"] == "buildtype" and o["value"] == "release" for o in options):
        parser.error("Use a release build")
    if not (ROOT / "CHANGELOG.md").read_text().startswith(
        "# DevSweep changes\n\n## " + project["version"] + "\n"
    ):
        parser.error("Reconfigure the build to match the release changelog")
    if project["descriptive_name"] != "devsweep" or not {
        "nodalkit",
        "sqlite3",
        "json-c",
        "lua",
    }.issubset(p["name"] for p in project["subprojects"]):
        parser.error("Use a full DevSweep build with the four wrapped dependencies")
    targets = {
        t["name"]: Path(t["filename"][0])
        for t in json.loads((info / "intro-targets.json").read_text())
        if t["filename"]
    }
    dest = args.output.resolve()
    dest.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        package = {"darwin": macos, "linux": debian}[sys.platform]
        print(package(targets, project["version"], Path(work), dest))


if __name__ == "__main__":
    main()
