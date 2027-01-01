# Write a Lua inventory rule

DevSweep 0.4.0 can report project output folders that its built-in detectors do not recognize. A rule can label a directory for inspection. Only DevSweep measures it, assigns ownership and decides which native operations are available. Custom findings have no cleanup action or recovery estimate.

## Try a detector

Save this example as `inventory.lua`. It recognizes a site generator's `.output` directory when the project has both a site configuration and an assets folder. It checks for two generated markers to avoid matching unrelated directories with the same name.

~~~lua
return {
  markers = {"site.toml", "assets", "generated", "index.cache"},
  detect = function(d)
    if d.name == ".output" and d.parent_files["site.toml"]
        and d.parent_dirs.assets and d.dirs.generated and d.files["index.cache"] then
      return "Site output"
    end
  end
}
~~~

Pass the project root and one reviewed rules file explicitly. For example, try a disposable fixture.

~~~sh
project=$(mktemp -d)
mkdir -p "$project/assets" "$project/.output/generated"
touch "$project/site.toml" "$project/.output/index.cache"
devsweep scan "$project" --rules ./inventory.lua --json
devsweep-desktop "$project" --rules ./inventory.lua
~~~

Expect one **Lua: Site output** finding under Projects. In JSON, `eligible` is false and `estimated_bytes` is null. The dashboard disables **Add to review**. Omitting `--rules` disables the detector. DevSweep never discovers scripts automatically. It reads the requested file once per scan, including dashboard rescans. The option also applies to the inventory phase of `preview` and `clean`. Monitoring and history do not run rules.

## Rule contract

Return a table with a `markers` array and a `detect` function. Declare up to 32 distinct basenames of 1–128 bytes. Use an empty array for name-only rules. The detector receives a fresh table for each candidate directory below a selected root.

| Field | Value |
|---|---|
| `name` | Directory basename |
| `files`, `dirs` | Declared regular files and directory names in this directory |
| `parent_files`, `parent_dirs` | Declared regular files and directory names in its parent |

Marker tables map matching names to `true`. Missing keys yield `nil`. Use exact names. Links and version control internals cannot supply markers. The walker skips excluded scopes and other volumes. Return a label or `nil` for no match. Labels accept 1–48 ASCII letters, digits, internal spaces, periods, underscores, plus signs and hyphens. Add more conditions to the same function for multiple detectors.

The outermost custom match covers its nested output. A built-in project match takes precedence when scopes overlap. A fresh interpreter is created for each root, and directory order is unspecified. Keep decisions independent of prior calls.

## Limits and failure behavior

Use trusted text files only. The interpreter runs inside DevSweep. The runtime exposes Lua language operations with no standard libraries, package loading, shell, file access or DevSweep action functions. Input contains marker metadata only. The loader rejects binary chunks, final-component symlinks, non-regular files and files over 64 KiB.

Each interpreter has a 1 MiB allocation budget. Initialization and each detector call have separate 20,000-instruction budgets. The interpreter checks cancellation every 100 instructions. Invalid source, an invalid result or a runtime limit marks coverage partial, disables cleanup and reports an issue. Native discovery continues. The CLI returns 1 for partial coverage and 2 for an unreadable file or a build with Lua disabled.
