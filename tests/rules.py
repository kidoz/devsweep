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
        self.assertFalse((self.home / ".devsweep").exists())


@unittest.skipIf(disabled, "built without Lua")
class RuleSets(Fixture):
    def test_validate_contracts(self):
        other = self.home / "other.lua"
        self.assertIn("OK", self.validate(self.script, plain=True))
        for version in ("0", "2", '"1"', "1.0", "false"):
            other.write_text(
                rule.replace("markers =", f"api_version={version}, markers =")
            )
            result = self.validate(self.script, other, status=1)
            self.assertEqual(result["api_version"], 1)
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
class LuaRules(Fixture):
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
