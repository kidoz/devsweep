# Write and validate Lua inventory rules

DevSweep 0.10.0 can report project output folders that its built-in detectors do not recognize. A rule can label a directory for inspection. Only DevSweep measures it, assigns ownership and decides which native operations are available. Custom findings have no cleanup action or recovery estimate.

For named providers, typed parameters, classification, scores and automated tests, see [Lua inventory plugins](../reference/lua-plugins.md).

## Try a detector

Save this example as `inventory.lua`. It recognizes a site generator's `.output` directory when the project has both a site configuration and an assets folder. It checks for two generated markers to avoid matching unrelated directories with the same name.

~~~lua
return {
  api_version = 1,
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
devsweep rules validate ./inventory.lua
devsweep scan "$project" --rules ./inventory.lua --json
devsweep-desktop "$project" --rules ./inventory.lua
~~~

Expect one **Lua: Site output** finding under Projects. In JSON, `eligible` is false and `estimated_bytes` is null. The dashboard disables **Add to review**. The evidence includes the script path.

## Choose rules

DevSweep starts with no scripts enabled. Review the files before running them, including validation. Try the examples from the repository root or use the copies under the packaged documentation directory.

~~~sh
devsweep rules validate docs/examples/rules/*.lua --json
devsweep scan "$project" --rules ./inventory.lua --rules docs/examples/rules/vite.lua
~~~

| Example | Output directory | Required markers |
|---|---|---|
| [Next.js](../examples/rules/nextjs.lua) | `.next` | Parent `package.json`, local `build-manifest.json` and `server/` |
| [Vite](../examples/rules/vite.lua) | `dist` | Parent `package.json` and `vite.config.ts` or `vite.config.js`, local `index.html` and `assets/` |
| [Flutter](../examples/rules/flutter.lua) | `.dart_tool` | Parent `pubspec.yaml`, local `package_config.json` and `flutter_build/` |
| [SvelteKit](../examples/rules/sveltekit.lua) | `.svelte-kit` | Parent `package.json` and `svelte.config.js`, local `generated/` and `types/` |

To keep a personal collection, create a private directory and copy only reviewed scripts into it.

~~~sh
(umask 077 && mkdir -p "$HOME/.devsweep/rules")
cp -i docs/examples/rules/nextjs.lua "$HOME/.devsweep/rules/"
devsweep rules validate
devsweep scan "$project" --user-rules
~~~

The collection also includes [installed Lua packages](../reference/lua-plugins.md). Each directory must be real. DevSweep lists only visible, regular `.lua` files directly inside it, skipping links and subdirectories. Project files never enable themselves. Use up to 16 distinct paths. Explicit files run in argument order, followed by enabled user files in filename order when requested. The first matching detector supplies the label. An empty or oversized user collection produces an error when requested from the CLI.

In the desktop, use **Plugins** to browse the local catalog and manage installed files. Open **Rules** to list command-line files and the current collection. Opening the list does not execute scripts. Check the desired files and choose **Validate selected** for per-file diagnostics. The optional **Save user file selection for --user-rules** checkbox persists which directory files are enabled. **Apply** uses the selection for this window and rescans the current project. Clear all checks and apply to disable scripts. **Cancel** leaves the selection unchanged. Options already stored with **Save options** remain saved. The desktop rescans saved changes to selected scripts when idle. Reopen **Rules** to see newly added files.

Each scan reads each selected file once, including rescans and the inventory phase of `preview` and `clean`. Monitoring and history do not run rules.

## Validate a selection

`devsweep rules validate [FILE ...]` checks specific files or defaults to enabled files in the user directory. Use `--user-rules` to include that directory alongside named files. Validation loads each script and calls its detector on a synthetic directory named `sample`, first with empty marker tables and then with all declared markers present. These probes catch common errors without scanning a project or saving settings. Test actual project layouts separately to cover other branches.

With `--json`, the report has type `rules`, the supported `api_version`, an overall `valid` flag and an ordered `rules` array with `path`, `valid` and `error` for each file. Successful checks also report `incremental` for each detector. Validation exits with 0 for success, 1 for any failed check or 2 for a usage error, unavailable collection or disabled Lua runtime. `--log-json` emits a separate event on standard error without file paths.

## Rule API version 1

Use the integer `api_version = 1`. Rules that omit this field use version 1 for compatibility with DevSweep 0.4.0. Version 2 uses the plugin contract. All other versions and non-integer values are rejected.

Return a table with a `markers` array and a `detect` function. Declare up to 32 distinct basenames of 1–128 bytes. Use an empty array for name-only rules. The detector receives a fresh table for each candidate directory below a selected root.

| Field | Value |
|---|---|
| `name` | Directory basename |
| `files`, `dirs` | Declared regular files and directory names in this directory |
| `parent_files`, `parent_dirs` | Declared regular files and directory names in its parent |

Marker tables map matching names to `true`. Missing keys yield `nil`. Use exact names. Links and version control internals cannot supply markers. The walker skips excluded scopes and other volumes. Return a label or `nil` for no match. Labels accept 1–48 ASCII letters, digits, internal spaces, periods, underscores, plus signs and hyphens. Add more conditions to the same function for multiple detectors.

The outermost custom match covers its nested output. A built-in project match takes precedence when scopes overlap. Each script gets a fresh interpreter for each root, and directory order is unspecified. Keep decisions independent of prior calls.

## Limits and failure behavior

Use trusted text files only. The interpreter runs inside DevSweep. The runtime exposes Lua language operations with no standard libraries, package loading, shell, file access or DevSweep action functions. Input contains marker metadata only. The loader rejects binary chunks, final-component symlinks, non-regular files and files over 64 KiB.

Each interpreter has a 1 MiB allocation budget. Initialization and each detector call have separate 20,000-instruction budgets. The interpreter checks cancellation every 100 instructions. Invalid source, an invalid result or a runtime limit marks coverage partial, disables cleanup and reports an issue. The failed detector stops for that root. Other scripts and native discovery continue. Scans exit with 1 for partial coverage, including a failed file in a multi-file selection. An unreadable single file or a build with Lua disabled yields exit code 2.
