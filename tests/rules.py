"""Black-box rule contract for the development and packaged CLIs."""

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

cli = Path(sys.argv.pop(1)).absolute()
disabled = "--disabled" in sys.argv
if disabled:
    sys.argv.remove("--disabled")

rule = """
return {
  markers = {"site.toml", "assets", "generated", "index.cache"},
  detect = function(d)
    if d.name == ".output" and d.parent_files["site.toml"]
        and d.parent_dirs.assets and d.dirs.generated and d.files["index.cache"] then
      return "Site output"
    end
  end
}
"""


class Fixture(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.home = Path(tmp.name).resolve()
        self.root = self.home / "project"
        self.output = self.root / ".output"
        (self.output / "generated").mkdir(parents=True)
        (self.root / "assets").mkdir()
        (self.root / "site.toml").touch()
        self.index = self.output / "index.cache"
        self.index.write_bytes(b"index")
        self.script = self.home / "rules.lua"
        self.script.write_text(rule)

    def invoke(self, *args, status=0, command="scan", rules=True):
        result = subprocess.run(
            [
                cli,
                command,
                self.root,
                "--json",
                *(["--rules", self.script] if rules else []),
                *args,
            ],
            env={**os.environ, "HOME": str(self.home), "PATH": str(self.home)},
            capture_output=True,
            timeout=8,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def validate(self, *files, status=0, plain=False):
        result = subprocess.run(
            [
                cli,
                "rules",
                "validate",
                *files,
                "--log-json",
                *([] if plain else ["--json"]),
            ],
            env={**os.environ, "HOME": str(self.home)},
            capture_output=True,
            text=True,
            timeout=8,
            check=False,
        )
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        self.assertNotIn(str(self.home), result.stderr)
        self.assertEqual(
            json.loads(result.stderr)["type"], "command" if status == 2 else "rules"
        )
        return result.stdout if plain else json.loads(result.stdout)


class Validation(Fixture):
    def test_require_files_and_enabled_runtime(self):
        self.validate(status=2)
        self.validate("--caches", status=2)
        self.validate("--rules", status=2)
        self.validate(self.script, self.script, status=2)
        if disabled:
            self.assertIn("disabled", self.validate(self.script, status=2)["message"])
            self.invoke("--user-rules", rules=False, status=2)
            result = subprocess.run(
                [cli, "plugins", "list", "--json"],
                env={**os.environ, "HOME": str(self.home)},
                capture_output=True,
                timeout=8,
                check=False,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("disabled", json.loads(result.stdout)["message"])
        self.assertFalse((self.home / ".devsweep").exists())


@unittest.skipIf(disabled, "built without Lua")
class RuleSets(Fixture):
    def test_validate_contracts(self):
        other = self.home / "other.lua"
        self.assertIn("OK", self.validate(self.script, plain=True))
        for version in ("0", "3", '"1"', "1.0", "false"):
            other.write_text(
                rule.replace("markers =", f"api_version={version}, markers =")
            )
            result = self.validate(self.script, other, status=1)
            self.assertEqual(result["api_version"], 2)
            self.assertEqual(result["rules"][0]["api_version"], 1)
            self.assertFalse(result["rules"][0]["incremental"])
            self.assertEqual(result["type"], "rules")
            self.assertFalse(result["valid"])
            good, bad = result["rules"]
            self.assertTrue(good["valid"])
            self.assertFalse(bad["valid"])
            self.assertIn("api_version", bad["error"])
            self.assertEqual(bad["path"], str(other))
        for source, reason in (
            ("-- line one\ninvalid syntax", "source at line 2"),
            ("while true do end", "instruction"),
            ("return {markers={}, detect=function() return os.time() end}", "failed"),
            (
                'return {markers={"x"},detect=function(d) if d.files.x then return 42 end end}',
                "label",
            ),
            ('return {markers={},detect=function() return "bad!" end}', "label"),
        ):
            other.write_text(source)
            self.assertIn(reason, self.validate(other, status=1)["rules"][0]["error"])
        other.unlink()
        self.assertFalse(self.validate(other, status=1)["valid"])
        self.assertFalse((self.home / ".devsweep").exists())

    def test_isolation_and_precedence(self):
        second = self.home / "second.lua"
        second.write_text("""
        return {api_version=1,markers={"index.cache","site.toml"},detect=function(d)
          if d.files["index.cache"] then return "Overlap" end
          if d.name=="assets" and d.parent_files["site.toml"] then return "Assets" end
        end}
        """)
        result = self.invoke("--rules", second)
        self.assertEqual(
            {r["kind"] for r in result["resources"]},
            {"Lua: Site output", "Lua: Assets"},
        )
        result = self.invoke("--rules", second, "--rules", self.script, rules=False)
        self.assertEqual(
            {r["kind"] for r in result["resources"]}, {"Lua: Overlap", "Lua: Assets"}
        )
        for row in result["resources"]:
            self.assertFalse(row["eligible"])
            self.assertIn(str(second), row["evidence"])

    def test_failed_rule_does_not_hide_other_findings(self):
        bad = self.home / "bad.lua"
        for source in (
            None,
            "bad syntax",
            "return {api_version=2}",
            "return {markers={},detect=function() while true do end end}",
        ):
            if source:
                bad.write_text(source)
            result = self.invoke(
                "--rules", bad, "--rules", self.script, rules=False, status=1
            )
            self.assertEqual(result["errors"], 1)
            self.assertIn(str(bad), result["issues"][0])
            self.assertEqual(result["providers"]["Lua"], "Incomplete inventory")
            self.assertEqual(result["resources"][0]["kind"], "Lua: Site output")

    def test_user_rules(self):
        folder = self.home / ".devsweep/rules"
        folder.parent.mkdir(mode=0o700)
        folder.mkdir()
        (folder / "z.lua").write_text(rule)
        (folder / "a.lua").write_text(rule.replace("Site output", "First"))
        (folder / ".hidden.lua").write_text("bad")
        (folder / "other.txt").write_text("bad")
        (folder / "link.lua").symlink_to(self.script)
        (folder / "dir.lua").mkdir()
        (folder / "dir.lua/nested.lua").write_text("bad")
        os.mkfifo(folder / "fifo.lua")
        self.assertEqual(self.invoke(rules=False)["resources"], [])
        report = self.validate()
        self.assertTrue(report["valid"])
        self.assertEqual(
            [Path(r["path"]).name for r in report["rules"]], ["a.lua", "z.lua"]
        )
        result = self.invoke("--user-rules", rules=False)
        self.assertEqual(result["resources"][0]["kind"], "Lua: First")
        result = self.invoke("--user-rules", "--rules", self.script, rules=False)
        self.assertEqual(result["resources"][0]["kind"], "Lua: Site output")
        self.invoke("--user-rules", "--rules", folder / "a.lua", rules=False, status=2)
        self.invoke("--user-rules", command="monitor", rules=False, status=2)
        self.invoke("--user-rules", "--user-rules", rules=False, status=2)
        folder.rename(folder.parent / "other")
        folder.symlink_to(folder.parent / "other")
        self.validate(status=2)
        self.invoke("--user-rules", rules=False, status=2)

    def test_rule_limit(self):
        folder = self.home / ".devsweep/rules"
        folder.parent.mkdir(mode=0o700)
        folder.mkdir()
        for index in range(16):
            (folder / f"{index:02}.lua").write_text(
                rule if index == 15 else "return {markers={},detect=function() end}"
            )
        self.assertEqual(len(self.validate()["rules"]), 16)
        self.assertEqual(
            self.invoke("--user-rules", rules=False)["resources"][0]["kind"],
            "Lua: Site output",
        )
        self.invoke("--user-rules", status=2)
        (folder / "extra.lua").write_text(rule)
        self.validate(status=2)
        self.validate(*folder.iterdir(), status=2)

    def test_packaged_examples(self):
        examples = Path(__file__).resolve().parents[1] / "docs/examples/rules"
        scripts = sorted(examples.glob("*.lua"))
        self.assertEqual(len(scripts), 4)
        self.assertTrue(self.validate(*scripts)["valid"])
        args = [arg for path in scripts for arg in ("--rules", path)]
        for kind, name, parents, file, directory in (
            ("Next.js", ".next", ["package.json"], "build-manifest.json", "server"),
            (
                "Vite",
                "dist",
                ["package.json", "vite.config.ts"],
                "index.html",
                "assets",
            ),
            (
                "Flutter",
                ".dart_tool",
                ["pubspec.yaml"],
                "package_config.json",
                "flutter_build",
            ),
            (
                "SvelteKit",
                ".svelte-kit",
                ["package.json", "svelte.config.js"],
                None,
                "types",
            ),
        ):
            project = self.root / kind
            output = project / name
            output.mkdir(parents=True)
            for parent in parents:
                (project / parent).touch()
            if file:
                (output / file).touch()
            else:
                (output / "generated").mkdir()
            self.assertEqual(self.invoke(*args, rules=False)["resources"], [])
            (output / directory).mkdir()
            (row,) = self.invoke(*args, rules=False)["resources"]
            self.assertEqual(row["kind"], "Lua: " + kind)
            self.assertEqual(row["path"], str(output))
            self.assertFalse(row["eligible"])
            (project / parents[-1]).unlink()
            self.assertEqual(self.invoke(*args, rules=False)["resources"], [])


class Rules(Fixture):
    def test_explicit_opt_in(self):
        (self.root / ".devsweep.lua").write_text("while true do end")
        result = self.invoke(rules=False)
        self.assertEqual(result["resources"], [])
        self.assertNotIn("Lua", result["providers"])
        if disabled:
            self.assertIn("disabled", self.invoke(status=2)["message"])

    def test_command_errors(self):
        self.invoke("--rules", self.script, status=2)
        self.invoke(command="monitor", status=2)
        self.script.unlink()
        self.invoke(status=2)
        self.script.symlink_to(self.index)
        self.invoke(status=2)
        self.script.unlink()
        self.script.write_bytes(b" " * 65537)
        self.invoke(status=2)


@unittest.skipIf(disabled, "built without Lua")
class Plugins(Fixture):
    def setUp(self):
        super().setUp()
        self.example = (
            Path(__file__).resolve().parents[1] / "docs/examples/plugins/site.lua"
        )
        self.script.write_text(self.example.read_text())
        self.site = self.root / "public"
        (self.site / "assets").mkdir(parents=True)
        (self.site / "index.html").touch()

    def manage(self, *args, status=0):
        proc = subprocess.run(
            [cli, "plugins", *args, "--json", "--log-json"],
            env={**os.environ, "HOME": str(self.home)},
            timeout=8,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(proc.returncode, status, proc.stdout + proc.stderr)
        self.assertNotIn(str(self.home), proc.stderr)
        self.assertNotIn(".lua", proc.stderr)
        return json.loads(proc.stdout)

    def package(self, key, requires=()):
        sample = self.example.parents[1] / "packages/static.lua"
        header, body = sample.read_text().split("\n", 1)
        prefix = "-- devsweep-package "
        data = json.loads(header.removeprefix(prefix))
        # Synthetic dependency graphs use 1.0.0 even when the example is upgraded.
        body = body.replace(f'version = "{data["version"]}"', 'version = "1.0.0"')
        data.update(id=key, version="1.0.0", requires=list(requires))
        file = self.home / (key + ".lua")
        file.write_text(
            prefix
            + json.dumps(data)
            + "\n"
            + body.replace('id = "static"', f'id = "{key}"')
        )
        return file

    def test_package_lifecycle(self):
        file = self.home / "sample.lua"
        self.assertEqual(self.manage("catalog")["packages"], [])
        self.assertEqual(self.manage("installed")["packages"], [])
        self.assertFalse((self.home / ".devsweep").exists())
        self.manage("init", "bad/id", file, status=2)
        self.manage("init", "demo", file)
        original = file.read_bytes()
        self.manage("init", "different", file, status=2)
        self.assertEqual(file.read_bytes(), original)
        self.assertTrue(self.validate(file)["rules"][0]["test_passed"])
        (installed,) = self.manage("install", file)["packages"]
        target = self.home / ".devsweep/plugins/demo.lua"
        self.assertEqual(Path(installed["path"]), target)
        self.assertTrue(installed["installed"])
        self.assertEqual(target.read_bytes(), original)
        self.assertEqual(target.stat().st_mode & 0o077, 0)
        self.manage("install", file, status=2)
        self.assertEqual(self.manage("installed")["packages"], [installed])
        self.assertEqual(self.invoke(rules=False)["resources"], [])
        result = self.invoke("--user-rules", rules=False)
        self.assertEqual(result["resources"][0]["plugin"]["id"], "demo")
        self.assertNotIn("plugin_profiles", result)
        self.assertTrue(self.manage("catalog", self.home)["packages"][-1]["installed"])
        self.manage("disable", "demo.lua")
        self.assertEqual(self.invoke("--user-rules", rules=False)["resources"], [])
        (backup,) = self.manage("uninstall", "demo")["packages"]
        self.assertFalse(target.exists())
        self.assertEqual(Path(backup["path"]).read_bytes(), original)
        self.assertEqual(self.manage("list")["plugins"], [])
        self.manage("install", file)
        self.assertFalse(self.manage("list")["plugins"][0]["enabled"])
        self.manage("enable", "demo.lua")
        self.assertTrue(self.validate()["valid"])

    def test_catalog_reads_only_headers(self):
        folder = self.home / "catalog"
        folder.mkdir()
        file = self.package("demo")
        header = file.read_text().splitlines()[0]
        (folder / "a.lua").write_text(header + "\nwhile true do end")
        (folder / "b.lua").write_text(
            header.replace('"api_version": 2', '"api_version": 3')
        )
        (folder / "c.lua").write_text("return {}")
        (folder / "d.lua").symlink_to(file)
        (folder / ".hidden.lua").write_text("ignored")
        (folder / "sub.lua").mkdir()
        os.mkfifo(folder / "fifo.lua")
        a, b, c = self.manage("catalog", folder)["packages"]
        self.assertTrue(a["compatible"])
        self.assertFalse(b["compatible"])
        self.assertFalse(c["compatible"])
        self.assertFalse((self.home / ".devsweep").exists())
        for row in (a, b, c):
            self.manage("install", row["path"], status=2)
        self.assertEqual(self.manage("installed")["packages"], [])

    def test_package_requirements(self):
        base = self.package("base")
        child = self.package("child", ["base@1.0.0"])
        self.manage("install", child, status=2)
        self.validate(child, status=1)
        self.assertTrue(self.validate(child, base)["valid"])
        self.manage("install", base)
        self.manage("install", self.package("wrong", ["base@1.0.1"]), status=2)
        self.manage("install", child)
        self.manage("uninstall", "base", status=2)
        self.manage("disable", "base.lua")
        self.validate(status=1)
        snap = self.invoke("--user-rules", status=1, rules=False)
        self.assertEqual(snap["resources"], [])
        self.assertIn("base@1.0.0", str(snap["issues"]))
        self.manage("enable", "base.lua")
        self.assertTrue(self.validate()["valid"])
        self.manage("uninstall", "child")
        self.manage("uninstall", "base")
        cycle = self.validate(self.package("base", ["child@1.0.0"]), child, status=1)
        self.assertTrue(all(not r["valid"] for r in cycle["rules"]))

    def test_reject_bad_packages_and_paths(self):
        file = self.package("demo")
        source = file.read_text()
        for bad in (
            source.replace('id = "demo"', 'id = "other"'),
            source.replace('"format": 1', '"format": 2'),
            source.replace('"requires": []', '"requires": ["bad"]'),
            source.replace('"requires": []', '"requires": ["demo@1.0.0"]'),
            source.replace("== 70", "== 90"),
            "-- devsweep-package {}\n" + source,
        ):
            file.write_text(bad)
            self.manage("install", file, status=2)
            self.validate(file, status=1)
        file.write_text(source)
        folder = self.home / ".devsweep/plugins"
        folder.rmdir()
        folder.symlink_to(self.root)
        self.manage("install", file, status=2)
        self.assertFalse((self.root / "demo.lua").exists())
        folder.unlink()
        (folder.parent / "rules").mkdir()
        (folder.parent / "rules/demo.lua").write_text(rule)
        self.manage("install", file, status=2)
        self.assertEqual((folder.parent / "rules/demo.lua").read_text(), rule)

    def test_report_and_profile_aggregation(self):
        sample = self.example.parents[1] / "packages/static.lua"
        self.assertTrue(self.validate(sample)["valid"])
        second = self.home / "second"
        (second / "public").mkdir(parents=True)
        (second / "site.toml").touch()
        (second / "public/index.html").write_bytes(b"hello")
        result = self.invoke(
            second, "--rules", sample, "--profile-plugins", rules=False
        )
        self.assertEqual(len(result["resources"]), 2)
        (report,) = result["plugin_reports"]
        self.assertEqual(report["matches"], 2)
        self.assertEqual(report["summary"], "public outputs found 2")
        self.assertIn("rebuild", report["recommendation"])
        for key in ["allocated_bytes", "logical_bytes"]:
            self.assertEqual(report[key], sum(r[key] for r in result["resources"]))
        (profile,) = result["plugin_profiles"]
        self.assertEqual(profile["id"], "static")
        self.assertGreaterEqual(profile["calls"], 2)
        self.assertGreater(profile["elapsed_ns"], 0)
        self.assertTrue(0 < profile["peak_bytes"] <= 1024**2)
        (self.root / "package.json").touch()
        self.site.rename(self.root / "node_modules")
        snap = self.invoke(
            "--rules",
            sample,
            "--plugin-option",
            "static.folder=node_modules",
            rules=False,
        )
        self.assertEqual(snap["resources"][0]["kind"], "Node")
        (report,) = snap["plugin_reports"]
        self.assertEqual(report["summary"], "node_modules outputs found 0")
        self.assertNotIn("recommendation", report)

    def test_report_constraints_and_budget(self):
        for body in (
            'return {summary="one",action="clean"}',
            'return {summary="bad\\nvalue"}',
            'return {summary="' + ("x" * 129) + '"}',
            'return {recommendation="empty"}',
            "return {summary=1}",
            "while true do end",
            'local s="x"; for i=1,24 do s=s..s end',
        ):
            self.script.write_text(
                'return {api_version=2,id="advice",name="Advice",version="1.0.0",markers={},detect=function() end,report=function() '
                + body
                + " end}"
            )
            self.validate(self.script, status=1)
            snap = self.invoke("--rules", self.example, status=1)
            self.assertNotIn("plugin_reports", snap)
            self.assertEqual(snap["providers"]["Lua/advice"], "Incomplete inventory")
            self.assertEqual(snap["providers"]["Lua/site"], "Available")
            self.assertFalse(snap["resources"][0]["eligible"])

    def test_persistent_typed_options(self):
        self.invoke("--pin", self.root, "--monitor-seconds", "45", rules=False)
        settings = self.home / ".devsweep/settings"
        args = [
            "configure",
            self.script,
            "--plugin-option",
            "site.priority=82",
            "--plugin-option",
            "site.require_assets=false",
            "--plugin-option",
            'site.folder=my "site"',
        ]
        self.assertTrue(self.manage(*args)["valid"])
        current = settings.read_text()
        self.assertIn("devsweep-4", current)
        for token in ("boolean", "integer", "string", "pin ", "monitor-seconds 45"):
            self.assertIn(token, current)
        self.assertEqual(settings.stat().st_mode & 0o077, 0)
        self.assertEqual(self.invoke()["resources"], [])
        folder = self.root / 'my "site"'
        folder.mkdir()
        (folder / "index.html").touch()
        self.assertEqual(self.invoke()["resources"][0]["score"], 82)
        self.assertEqual(
            self.invoke("--plugin-option", "site.priority=24")["resources"][0]["score"],
            24,
        )
        self.assertEqual(self.invoke()["resources"][0]["score"], 82)
        other = self.invoke("--rules", self.example, rules=False)["resources"][0]
        self.assertEqual(other["score"], 60)
        self.manage(
            "configure", self.script, "--plugin-option", "site.priority=261", status=1
        )
        self.manage(
            "configure", self.script, "--plugin-option", "site.priority=text", status=1
        )
        self.assertEqual(settings.read_text(), current)
        self.manage("configure", self.script, "--plugin-option", "site.priority=81")
        self.assertEqual(self.invoke()["resources"][0]["score"], 81)
        self.manage("reset", "site")
        self.assertTrue(settings.read_text().startswith("devsweep-2\n"))
        self.assertEqual(self.invoke()["resources"][0]["score"], 60)
        self.manage("reset", "site", status=2)

    def test_malformed_option_records(self):
        base = self.home / ".devsweep"
        base.mkdir(mode=0o700)
        settings = base / "settings"
        prefix = "devsweep-4\nmonitor-seconds 45\n"
        for record in [
            'site "relative" x boolean true',
            'site "/a.lua" x integer invalid',
            'site "/a.lua" x binary 1',
            'site "/a.lua" x boolean no',
            'site "/a.lua" x string "val"\nplugin-option site "/a.lua" x integer 4',
        ]:
            settings.write_text(prefix + "plugin-option " + record + "\n")
            self.invoke(status=2)

    def test_update_and_rollback(self):
        file = self.package("demo")
        original = file.read_text()
        (item,) = self.manage("install", file)["packages"]
        installed = Path(item["path"])
        self.manage("configure", "--plugin-option", "demo.folder=dist")
        self.manage("disable", "demo.lua")
        self.manage("update", file, status=2)
        self.manage("rollback", "demo", status=2)
        for bad in (
            original.replace("1.0.0", "0.9.9"),
            original.replace("1.0.0", "1.1.0").replace("== 70", "== 80"),
            original.replace("1.0.0", "1.1.0").replace(
                'folder = "public"', "folder = 3"
            ),
        ):
            file.write_text(bad)
            self.manage("update", file, status=2)
            self.assertEqual(installed.read_text(), original)
        for version in ["1.2.0", "1.10.0"]:
            file.write_text(original.replace("1.0.0", version))
            update = self.manage("update", file)["packages"][0]
            self.assertEqual(update["version"], version)
            self.assertEqual(installed.read_bytes(), file.read_bytes())
        self.assertEqual(
            self.manage("installed")["packages"][0]["rollback_version"], "1.2.0"
        )
        self.assertFalse(self.manage("list")["plugins"][0]["enabled"])
        self.manage("enable", "demo.lua")
        (report,) = self.invoke("--user-rules", rules=False)["plugin_reports"]
        self.assertEqual(report["summary"], "dist outputs found 0")
        previous = installed.parent / ".previous/demo.lua"
        old = previous.read_bytes()
        previous.write_text("invalid")
        self.manage("rollback", "demo", status=2)
        self.assertEqual(installed.read_bytes(), file.read_bytes())
        previous.write_bytes(old)
        self.manage("rollback", "demo")
        self.assertEqual(installed.read_text(), original.replace("1.0.0", "1.2.0"))
        self.manage("rollback", "demo", status=2)
        self.manage("uninstall", "demo")
        self.manage("install", file)
        self.manage("rollback", "demo", status=2)

    def test_update_preserves_dependency_pins(self):
        base = self.package("base")
        original = base.read_text()
        self.manage("install", base)
        self.manage("install", self.package("child", ["base@1.0.0"]))
        base.write_text(original.replace("1.0.0", "2.0.0"))
        catalog = self.manage("catalog", self.home)["packages"]
        entry = next(e for e in catalog if e.get("id") == "base")
        self.assertEqual(entry["installed_version"], "1.0.0")
        self.assertFalse(entry["compatible"])
        self.manage("update", base, status=2)
        self.manage("uninstall", "child")
        self.manage("update", base)
        self.manage("install", self.package("child", ["base@2.0.0"]))
        self.manage("rollback", "base", status=2)
        self.assertTrue(self.validate()["valid"])

    def test_library(self):
        library = self.example.parents[1] / "packages"
        scripts = sorted(library.glob("*.lua"))
        self.assertTrue(self.validate(*scripts)["valid"])
        fixtures = [
            ("angular", ".angular", "angular.json", "cache", True),
            ("astro", "dist", "astro.config.mjs", "_astro", True),
            ("nuxt", ".nuxt", "nuxt.config.ts", "tsconfig.json", False),
            ("swiftpm", ".build", "Package.swift", "build.db", False),
            ("mix", "_build", "mix.exs", "dev", True),
            ("zig", ".zig-cache", "build.zig", "o", True),
        ]
        for key, folder, parent, marker, subdir in fixtures:
            script = library / (key + ".lua")
            self.manage("install", script)
            output = self.root / key / folder
            output.mkdir(parents=True)
            (output.parent / parent).touch()
            self.assertEqual(
                self.invoke("--rules", script, rules=False)["resources"], []
            )
            if subdir:
                (output / marker).mkdir()
            else:
                (output / marker).touch()
        scan = self.invoke("--user-rules", "--profile-plugins", rules=False)
        self.assertEqual(
            {row["plugin"]["id"] for row in scan["resources"]}, {f[0] for f in fixtures}
        )
        self.assertTrue(
            all(
                not row["eligible"] and row["estimated_bytes"] is None
                for row in scan["resources"]
            )
        )

    def test_incremental_packages(self):
        library = self.example.parents[1] / "packages"
        scripts = sorted(library.glob("*.lua"))
        starter = self.home / "starter.lua"
        self.manage("init", "starter", starter)
        checks = self.manage("validate", *scripts, starter)["rules"]
        self.assertEqual(len(checks), 8)
        self.assertTrue(all(c["valid"] and c["incremental"] for c in checks))
        self.assertIn("Incremental", self.validate(*scripts, plain=True))

        # Repeated inputs with and without a parent marker must stay distinct.
        for i in range(12):
            project = self.root / str(i)
            (project / "public").mkdir(parents=True)
            (project / "public/index.html").touch()
            if i % 2:
                (project / "site.toml").touch()
        for script in scripts:
            self.manage("install", script)
        result = self.invoke("--user-rules", "--profile-plugins", rules=False)
        self.assertEqual(len(result["resources"]), 7)
        self.assertEqual(result["plugin_reports"][0]["matches"], 7)
        self.assertTrue(all(p["calls"] < 24 for p in result["plugin_profiles"]))

    def test_metadata_and_self_test(self):
        report = self.manage("validate", self.example)
        self.assertTrue(report["valid"])
        (item,) = report["rules"]
        self.assertEqual(item["api_version"], 2)
        self.assertEqual(
            item["plugin"],
            {
                "api_version": 2,
                "id": "site",
                "name": "Static site output",
                "version": "1.0.0",
            },
        )
        self.assertTrue(item["test_passed"])
        self.assertEqual(
            item["parameters"],
            {"priority": "integer", "require_assets": "boolean", "folder": "string"},
        )
        self.assertIn("Test passed", self.validate(self.example, plain=True))
        self.assertFalse((self.home / ".devsweep").exists())

    def test_plugin_types_and_inspect_only(self):
        snapshot = self.invoke()
        self.assertEqual(snapshot["providers"]["Lua/site"], "Available")
        (row,) = snapshot["resources"]
        self.assertEqual(row["classification"], "Generated site")
        self.assertEqual(row["score"], 60)
        self.assertEqual(row["plugin"]["id"], "site")
        self.assertEqual(row["path"], str(self.site))
        self.assertFalse(row["eligible"])
        self.assertIsNone(row["estimated_bytes"])
        for command in ["preview", "clean"]:
            error = self.invoke(
                "--select", self.site, "--days", "0", command=command, status=2
            )
            self.assertIn("inspect-only", error["message"])
        (self.site / "assets").rmdir()
        self.assertEqual(self.invoke()["resources"], [])
        new = self.root / "not public"
        self.site.rename(new)
        opts = [
            "--plugin-option",
            "site.folder=not public",
            "--plugin-option",
            "site.require_assets=false",
            "--plugin-option",
            "site.priority=100",
        ]
        (row,) = self.invoke(*opts)["resources"]
        self.assertEqual((row["path"], row["score"]), (str(new), 100))
        (new / "index.html").unlink()
        self.assertEqual(self.invoke(*opts)["resources"], [])
        self.assertTrue(self.validate(self.script, *opts)["valid"])
        self.assertEqual(self.invoke()["resources"], [])

    def test_settings_and_nonexecuting_management(self):
        directory = self.home / ".devsweep/rules"
        self.assertEqual(self.manage("list")["plugins"], [])
        self.invoke("--pin", self.root, "--monitor-seconds", "45", rules=False)
        settings = directory.parent / "settings"
        before = settings.read_text()
        directory.mkdir()
        (directory / "broken.lua").write_text("while true do end")
        (directory / "site.lua").write_text(self.example.read_text())
        self.assertEqual(
            self.manage("list")["plugins"],
            [
                {"file": "broken.lua", "enabled": True},
                {"file": "site.lua", "enabled": True},
            ],
        )
        for arg in ("../site.lua", "missing.lua", "site.lua/"):
            self.manage("disable", "site.lua", arg, status=2)
        self.assertEqual(settings.read_text(), before)
        self.manage("disable", "broken.lua")
        self.assertIn("devsweep-3", settings.read_text())
        self.assertIn("monitor-seconds 45", settings.read_text())
        self.assertFalse(self.manage("list")["plugins"][0]["enabled"])
        self.assertTrue(self.validate()["valid"])
        self.assertEqual(self.invoke(rules=False)["resources"], [])
        (row,) = self.invoke("--user-rules", rules=False)["resources"]
        self.assertTrue(row["pinned"])
        self.manage("disable", "site.lua")
        self.assertEqual(self.invoke("--user-rules", rules=False)["resources"], [])
        self.validate(status=2)
        self.assertTrue(self.validate(directory / "site.lua")["valid"])
        self.manage("enable", "site.lua", "broken.lua")
        self.assertEqual(settings.read_text(), before)
        self.assertFalse(self.validate(status=1)["valid"])

    def test_invalid_configuration(self):
        for arg in (
            "site.x",
            "site.=x",
            "bad key.x=x",
            "site.a=one\ntwo",
            "site.folder=" + "x" * 129,
        ):
            self.validate(self.script, "--plugin-option", arg, status=2)
        for arg in (
            "site.require_assets=1",
            "site.priority=2147483648",
            "site.priority=1.5",
            "other.key=x",
            "site.unknown=private-string",
        ):
            result = self.validate(self.script, "--plugin-option", arg, status=1)
            self.assertFalse(result["valid"])
            self.assertNotIn("private-string", str(result))
            self.invoke("--plugin-option", arg, status=1)
        self.invoke(
            "--plugin-option",
            "site.priority=1",
            "--plugin-option",
            "site.priority=2",
            status=2,
        )
        self.invoke("--plugin-option", "site.priority=2", rules=False, status=2)
        self.invoke(
            "--plugin-option",
            "site.priority=2",
            command="monitor",
            rules=False,
            status=2,
        )

    def test_reject_bad_descriptors(self):
        for field in (
            'id="Bad"',
            'id="a.b"',
            'version="1.0"',
            'version="01.0.0"',
            'name=" "',
            "parameters={k={}}",
            "parameters={k=1.0}",
            "parameters={k=2147483648}",
            "parameters={[1]=true}",
            "parameters={" + ",".join(f"p{i}=1" for i in range(17)) + "}",
            'action="remove"',
            "test=true",
        ):
            with self.subTest(field=field):
                self.script.write_text(
                    'return {api_version=2,id="fixture",name="Fixture",version="1.0.0",markers={},detect=function() end,'
                    + field
                    + "}"
                )
                self.assertFalse(self.validate(self.script, status=1)["valid"])

    def test_isolate_failed_results_and_duplicate_ids(self):
        bad = self.home / "first.lua"
        for result in (
            '"label"',
            '{label="x"}',
            '{label="x",classification="output",score=55,action="delete"}',
            '{label="x",classification="output",score=0,path="elsewhere"}',
            *(
                '{label="x",classification="output",score=' + score + "}"
                for score in ("-1", "101", "0.5", '"1"')
            ),
        ):
            bad.write_text(
                'return {api_version=2,id="bad",name="Bad",version="1.0.0",markers={},detect=function() return '
                + result
                + " end}"
            )
            self.validate(bad, status=1)
            snapshot = self.invoke(
                "--rules", bad, "--rules", self.script, rules=False, status=1
            )
            self.assertEqual(snapshot["errors"], 1)
            self.assertEqual(snapshot["providers"]["Lua/bad"], "Incomplete inventory")
            self.assertEqual(snapshot["providers"]["Lua/site"], "Available")
            self.assertEqual(snapshot["resources"][0]["plugin"]["id"], "site")
        self.assertIn(
            "Duplicate",
            self.validate(self.script, self.example, status=1)["rules"][1]["error"],
        )
        snap = self.invoke("--rules", self.example, status=1)
        self.assertEqual(len(snap["resources"]), 1)

    def test_independent_configuration_and_score_order(self):
        other = self.home / "other.lua"
        other.write_text(
            self.example.read_text().replace('id = "site"', 'id = "another"')
        )
        (self.root / "z-site" / "assets").mkdir(parents=True)
        (self.root / "z-site" / "index.html").touch()
        rows = self.invoke(
            "--rules",
            other,
            "--plugin-option",
            "another.folder=z-site",
            "--plugin-option",
            "another.priority=99",
            "--plugin-option",
            "site.priority=0",
        )["resources"]
        self.assertEqual([r["score"] for r in rows], [99, 0])
        self.assertEqual([r["plugin"]["id"] for r in rows], ["another", "site"])

    def test_self_test_is_explicit_and_bounded(self):
        for body in (
            "return false",
            "return 1",
            "while true do end",
            "return os.execute('secret')",
        ):
            self.script.write_text(
                'return {api_version=2,id="check",name="Check",version="1.0.0",markers={}, detect=function() end, test=function() '
                + body
                + " end}"
            )
            self.assertEqual(self.invoke()["errors"], 0)
            report = self.validate(self.script, status=1)
            self.assertNotIn("secret", str(report))
            self.assertFalse(report["valid"])


@unittest.skipIf(disabled, "built without Lua")
class LuaRules(Fixture):
    def test_shared_marker_index_and_fresh_tables(self):
        other = self.home / "other.lua"
        other.write_text("""
        return {markers={"site.toml"}, detect=function(d)
          if d.name=="assets" and d.parent_files["site.toml"] then return "Other" end
        end}
        """)
        self.script.write_text("""
        local names = {}
        for i=1,31 do names[i]="other"..i end
        names[32]="site.toml"
        return {markers=names, detect=function(d)
          if d.parent_files.injected then return "Leaked" end
          d.parent_files.injected=true
          if d.name==".output" and d.parent_files["site.toml"] then return "Shared" end
        end}
        """)
        result = self.invoke("--rules", other)
        self.assertCountEqual(
            [r["kind"] for r in result["resources"]], ["Lua: Shared", "Lua: Other"]
        )

    def test_lower_scan_memory_limit(self):
        self.script.write_text("""
        return {markers={}, detect=function(d)
          local value="x"
          for i=1,17 do value=value..value end
        end}
        """)
        self.assertEqual(self.invoke()["errors"], 0)
        result = self.invoke("--lua-memory-kib", "64", status=1)
        self.assertIn("memory limit", " ".join(result["issues"]))

    def test_measure_identity_and_inspection(self):
        nested = self.output / "generated"
        (nested / "data").write_bytes(b"x" * 100)
        os.link(self.index, nested / "duplicate")
        (nested / "linked").symlink_to(self.root)
        result = self.invoke()
        self.assertEqual(result["providers"]["Lua"], "Available")
        (row,) = result["resources"]
        self.assertEqual(row["path"], str(self.output))
        self.assertEqual(row["owners"], [str(self.root)])
        self.assertEqual(row["kind"], "Lua: Site output")
        self.assertEqual(row["logical_bytes"], 105)
        self.assertEqual(row["status"], "Inspect")
        self.assertFalse(row["eligible"])
        self.assertIsNone(row["estimated_bytes"])
        self.assertEqual(result["links_skipped"], 1)
        for command in ("preview", "clean"):
            error = self.invoke(
                "--select", self.output, "--days", "0", command=command, status=2
            )
            self.assertIn("inspect-only", error["message"])
        self.assertEqual(self.index.read_bytes(), b"index")

    def test_false_positives(self):
        self.index.unlink()
        self.index.symlink_to(self.root / "site.toml")
        self.assertEqual(self.invoke()["resources"], [])
        self.index.unlink()
        self.index.mkdir()
        self.assertEqual(self.invoke()["resources"], [])
        self.index.rmdir()
        self.index.touch()
        (self.root / "site.toml").unlink()
        self.assertEqual(self.invoke()["resources"], [])

    def test_native_precedence_and_no_duplicate_totals(self):
        self.script.write_text(
            'return {markers={},detect=function(d) return "Cargo" end}'
        )
        (self.output / "package.json").touch()
        modules = self.output / "node_modules"
        (modules / "nested").mkdir(parents=True)
        rows = self.invoke()["resources"]
        self.assertEqual(
            {(r["kind"], Path(r["path"]).name) for r in rows},
            {("Node", "node_modules"), ("Lua: Cargo", "assets")},
        )
        self.assertTrue(all(not r["eligible"] for r in rows))

    def test_independent_roots(self):
        other = self.home / "other"
        (other / "only").mkdir(parents=True)
        self.script.write_text(
            'local n=0; return {markers={}, detect=function(d) n=n+1; if n==1 then return "First" end end}'
        )
        result = self.invoke(other)
        self.assertEqual(len(result["resources"]), 2)

    def test_configured_cargo_output_wins(self):
        (self.root / "Cargo.toml").touch()
        profile = self.output / "debug"
        (profile / "deps").mkdir(parents=True)
        (profile / ".fingerprint").mkdir()
        cargo = self.home / "cargo"
        metadata = {
            "workspace_root": str(self.root),
            "target_directory": str(self.output),
            "packages": [],
        }
        (self.home / "metadata").write_text(json.dumps(metadata))
        cargo.write_text(
            '#!/bin/sh\n[ "$1" = metadata ] && /bin/cat "$HOME/metadata"\n'
        )
        cargo.chmod(0o700)
        (row,) = self.invoke("--trust-cargo")["resources"]
        self.assertEqual(row["path"], str(profile))
        self.assertEqual(row["kind"], "Cargo")
        self.assertFalse(row["eligible"])

    def test_pure_detector_reuses_equal_inputs_within_one_walk(self):
        for i in range(32):
            parent = self.root / str(i)
            (parent / "generated").mkdir(parents=True)
            (parent / "other").mkdir()
            if i % 2:
                (parent / "enabled").touch()

        def run(pure):
            self.script.write_text(
                """
            return {api_version=2,id="repeat",name="Repeated",version="1.0.0",
              incremental=PURE,markers={"enabled"},detect=function(d)
              if d.name=="generated" and d.parent_files.enabled then
                return {label="Generated",classification="Output",score=50}
              end end}
            """.replace("PURE", pure)
            )
            return self.invoke("--profile-plugins", "--lua-memory-kib", "64")

        reference = run("false")
        cached = run("true")
        self.assertEqual(len(cached["resources"]), 16)
        self.assertEqual(cached["resources"], reference["resources"])
        slow, fast = (r["plugin_profiles"][0] for r in (reference, cached))
        self.assertLess(fast["calls"], slow["calls"] // 2)
        self.assertLessEqual(fast["peak_bytes"], 64 * 1024)

    def test_incremental_detector_learns_after_many_distinct_inputs(self):
        for group in range(40):
            for i in range(16):
                parent = self.root / str(group) / f"unique_{group}_{i}"
                (parent / f"output_{group}").mkdir(parents=True)
                if i % 2:
                    (parent / "enabled").touch()
        self.script.write_text("""
        return {api_version=2,id="late",name="Late",version="1.0.0",
          incremental=true,markers={"enabled"},detect=function(d)
          if d.parent_files.enabled then
            return {label=d.name,classification="Output",score=50}
          end end}
        """)
        cached = self.invoke("--profile-plugins")
        self.script.write_text(
            self.script.read_text().replace("incremental=true", "incremental=false")
        )
        fresh = self.invoke("--profile-plugins")
        self.assertEqual(len(fresh["resources"]), 320)
        self.assertEqual(cached["resources"], fresh["resources"])
        # 680 distinct parents and 80 combinations of output name and marker.
        self.assertLess(cached["plugin_profiles"][0]["calls"], 900)

    def test_retained_memory_is_bounded_across_calls(self):
        for i in range(80):
            (self.root / str(i)).mkdir()
        self.script.write_text("""
        local saved = {}
        return {markers={}, detect=function(d)
          local value = "x"
          for i=1,15 do value=value..value end
          saved[d.name] = value
        end}
        """)
        result = self.invoke(status=1)
        self.assertIn("memory limit", " ".join(result["issues"]))
        self.assertEqual(result["errors"], 1)

    def test_no_libraries(self):
        names = "io os debug load loadfile dofile require package coroutine print pcall collectgarbage string table getmetatable"
        self.script.write_text(
            "return {markers={},detect=function(d) if "
            + " or ".join(names.split())
            + ' then return "Unexpected" end end}'
        )
        self.assertEqual(self.invoke()["resources"], [])

    def test_reject_invalid_contracts(self):
        for source in (
            "bad syntax",
            "return 123",
            "return {detect=function() end}",
            'return {markers={"x","x"},detect=function() end}',
            'return {markers={"../file"},detect=function() end}',
            'return {markers={[2]="a"},detect=function() end}',
            'local t={}; for i=1,33 do t[i]="m"..i end; return {markers=t,detect=function() end}',
            'return {markers={},detect=function() return {action="clean"} end}',
            'return {markers={},detect=function() return "bad\\nlabel" end}',
            'return {markers={},detect=function() return io.open("secret") end}',
            'return {markers={},detect=function() return "devsweep-secret"() end}',
        ):
            with self.subTest(source=source):
                self.script.write_text(source)
                result = self.invoke(status=1)
                self.assertGreater(result["errors"], 0)
                self.assertNotIn("secret", str(result["issues"]))
        self.script.write_bytes(b"\x1bLua\x55")
        self.invoke(status=1)

    def test_failure_retains_native_results(self):
        (self.root / "package.json").touch()
        (self.root / "node_modules").mkdir()
        for source in (
            "bad syntax",
            "return {markers={},detect=function(d) while true do end end}",
        ):
            self.script.write_text(source)
            result = self.invoke(status=1)
            (row,) = result["resources"]
            self.assertEqual(row["kind"], "Node")
            self.assertFalse(row["eligible"])

    def test_budgets(self):
        for body, reason in (
            ("while true do end", "instruction"),
            ('local s="x"; for i=1,24 do s=s..s end', "memory"),
        ):
            for source in (
                body,
                "return {markers={},detect=function(d) " + body + " end}",
            ):
                with self.subTest(source=source):
                    self.script.write_text(source)
                    self.assertIn(reason, " ".join(self.invoke(status=1)["issues"]))


if __name__ == "__main__":
    unittest.main()
