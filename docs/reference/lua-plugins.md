# Lua inventory plugins

DevSweep 0.6.0 supports Lua inventory API versions 1 and 2. Version 2 adds provider metadata, typed options, structured findings and an optional automated test. Existing [version 1 rules](../how-to/inventory-rules.md) keep their string result and single-argument detector. An omitted `api_version` selects version 1. Use the integer `2` for a plugin.

## Run the example

The [site plugin](../examples/plugins/site.lua) identifies generated static sites. Review the file before running it. The following commands run from the project root.

~~~sh
project=$(mktemp -d)
mkdir -p "$project/dist/assets"
touch "$project/site.toml" "$project/dist/index.html"
file=docs/examples/plugins/site.lua
devsweep plugins validate "$file" --plugin-option site.folder=dist --json
devsweep scan "$project" --rules "$file" --plugin-option site.folder=dist --plugin-option site.priority=85 --json
~~~

Expect one `Lua: Site output` resource with classification `Generated site`, score 85, `eligible` false and `estimated_bytes` null. The CLI and dashboard show the score in the evidence. The score breaks ties after the volume and allocated size comparisons. Higher scores appear first. Unscored resources use zero for this comparison. Cleanup eligibility and estimates always come from DevSweep.

## Create and install a package

Generate a starter that detects `public` beside `site.toml`, includes a positive self-test and reports the total. Edit the matcher and fixtures for your project. The [static site package](../examples/packages/static.lua) also checks for `index.html` and tests a negative case.

~~~sh
work=$(mktemp -d)
devsweep plugins init demo "$work/demo.lua"
devsweep plugins catalog "$work" --json
devsweep plugins validate "$work/demo.lua"
devsweep plugins install "$work/demo.lua"
devsweep plugins installed
devsweep scan "$project" --user-rules --plugin-option demo.folder=dist --profile-plugins --json
devsweep plugins uninstall demo
~~~

`init` creates a new file and refuses to overwrite an existing one. A package is a single Lua script with a JSON manifest on the first line. Keep the line within 4,096 bytes and include all six fields. Match the ID, display name, version and API exactly in the Lua descriptor.

~~~lua
-- devsweep-package {"format":1,"id":"demo","name":"demo","version":"1.0.0","api_version":2,"requires":[]}
~~~

- `requires` lists distinct exact versions such as `["base@1.2.0"]`. Install prerequisites first. Include them in the selection for validation and scans. A missing, disabled, incompatible or cyclic prerequisite fails the manifest check. Dependencies describe which packages must be present. Each interpreter stays isolated and the order of detectors is unchanged.
- `catalog [DIR]` reads local manifests without running Lua. The default directory is `~/.devsweep/catalog/`. It lists up to 128 visible regular `.lua` files in the directory itself. A catalog entry is compatible if its manifest, API and prerequisites match the installed collection. Review the source before validating or installing. A compatible manifest alone cannot establish that the code works or is trustworthy.
- `install FILE` checks the manifest, initializes the script with defaults, probes detection and reporting, then runs the self-test if supplied. It installs the checked bytes as `~/.devsweep/plugins/ID.lua` without replacing any file. Keep both `~/.devsweep` and its `plugins` directory private to your user. `installed` shows managed files. `list` includes loose rules too.
- `uninstall ID` refuses to remove a prerequisite of another installed package. It moves the managed file to a hidden backup and prints its path. To replace a package, archive it first and install the new file. A saved disabled filename still applies after reinstallation.
- These local commands support `--json`. Reports have type `packages`, an `action` and a `packages` array. Each entry has `path`, `installed`, `compatible` and the available manifest fields. The catalog matches installed packages by ID and version. Check the per-entry `error` for invalid manifests. No network service is involved.

## Desktop reload and profiling

The desktop watches the selected file paths, including edits saved by replacing a file. It checks metadata every half second and schedules a fresh scan when the window is idle. Changes wait while a dialog, history or cleanup selection is active. New files require selection in **Rules**. Each scan keeps one copy of each selected script, so a save during a scan takes effect on a subsequent scan. Apply only files whose future edits you trust.

Choose **Profile plugin calls** in **Rules** or pass `--profile-plugins` to a scan. JSON adds `plugin_profiles` with the provider `id`, detector `calls`, cumulative detector wall time in `elapsed_ns` and the largest individual Lua heap allocation total in `peak_bytes`. Timing excludes initialization, report generation and filesystem traversal. Heap measurements include Lua initialization and successful reporting. A plugin that appears after a matching detector can receive fewer calls.

## Manage the user collection

Copy reviewed files into a private `~/.devsweep/rules/` directory. The following commands show a complete cycle.

~~~sh
(umask 077 && mkdir -p "$HOME/.devsweep/rules")
cp -i docs/examples/plugins/site.lua "$HOME/.devsweep/rules/"
devsweep plugins list --json
devsweep plugins disable site.lua
devsweep plugins enable site.lua
devsweep plugins validate
devsweep scan "$project" --user-rules --plugin-option site.folder=dist
~~~

- `list` shows filenames and their enabled state without executing scripts. `enable` and `disable` take one or more exact filenames and persist the change together. They never modify plugin files. JSON reports use type `plugins` and a `plugins` array containing `file` and `enabled`.
- The collection accepts up to 16 visible regular `.lua` files across the rules and managed package directories. Use unique filenames across both. Hidden files, links and nested folders are skipped. New filenames are enabled for the collection. Disabled filenames stay disabled across restarts and file replacement. See [settings compatibility](local-state.md) before downgrading.
- Plain scans run no plugins. `--user-rules` opts into the enabled collection. An explicit `--rules FILE` selects a file directly, including a disabled file. Explicit files run first, then enabled directory files in filename order. Select up to 16 distinct paths. The first matching detector wins and native detections take priority.
- In the desktop, open **Rules**. Check files to run in this window. Enter one `id.key=value` per line in **Plugin options**. Choose **Validate selected** to check the configuration and run the tests. **Apply** rescans an open project. To update the enabled collection as well, check **Save user file selection for --user-rules** before applying. This stores the check states of all listed user files. Parameter overrides last only for this window. **Cancel** discards edits.
- The command line accepts repeated `--plugin-option id.key=value` arguments. Each override must belong to a selected provider and each key may appear once per provider. Enter values as plain text, quoting for your shell when needed. Use non-sensitive values. The plugin can incorporate its options in a label.

## API version 2

A script returns a table with the following fields. Unknown fields are rejected.

| Field | Contract |
|---|---|
| `api_version` | Integer `2` |
| `id` | Unique provider ID among selected plugins. Start with a lowercase ASCII letter, then use lowercase letters, digits, hyphens or underscores. Maximum 32 characters. |
| `name` | Display label |
| `version` | Three dot-separated decimal components, each one to six digits without leading zeros. For example, `1.0.0`. This identifies the plugin release independently of the API. |
| `markers` | Array of up to 32 distinct basenames, each 1–128 bytes. An empty array is allowed. |
| `parameters` | Optional table with up to 16 keys following the ID syntax. Each default determines the type. |
| `detect(d, params)` | Returns `nil` or one finding table |
| `test(detect, params)` | Optional function for validation and installation. Return the boolean `true` to pass. |
| `report(totals, params)` | Optional scan summary and recommendation |

Parameters accept booleans, signed 32-bit integers or strings of up to 128 printable ASCII characters. Boolean overrides are `true` or `false`. Integer overrides use decimal digits with an optional minus sign. Each host call receives a fresh parameter table with defaults and overrides for that plugin.

For each eligible directory below a root, `d.name` contains its basename. The tables `d.files`, `d.dirs`, `d.parent_files` and `d.parent_dirs` contain declared markers mapped to `true`. Absent markers yield `nil`. Match exact names. Directory order is unspecified.

A finding must contain exactly `label`, `classification` and `score`. Labels, classifications and display names use 1–48 ASCII letters, digits, spaces, periods, underscores, plus signs or hyphens without leading or trailing spaces. Scores are integers from 0 through 100. DevSweep assigns the path, ownership, sizes and inspection status. Plugins cannot supply paths or actions.

Scan JSON includes `providers["Lua/site"]` for the example provider. Each v2 finding has a `plugin` object with `id`, `name`, `version` and `api_version`, plus sibling `classification` and `score` fields. Provider errors mark the scan partial and block cleanup. The failed detector stops for that root. Other detectors continue.

## Report a summary

A v2 plugin can define `report(totals, params)`. DevSweep calls it once per completed scan for a working provider, using a fresh interpreter and the same configured options. It receives the final `matches`, `logical_bytes` and `allocated_bytes` across roots after native providers have taken precedence. These totals precede UI and age filters. They carry no paths or cleanup authority.

~~~lua
report = function(totals, params)
  return {
    summary = params.folder .. " outputs found " .. totals.matches,
    recommendation = "Review the build instructions before removing generated files."
  }
end
~~~

Return a nonempty `summary` and optionally a `recommendation`. Each value accepts 1–128 printable ASCII characters. Other fields fail validation. The CLI and dashboard show these messages as advice. Scan JSON adds `plugin_reports` with `id`, totals and returned text when a provider reports. Use non-sensitive text. A reporting error marks the scan partial and blocks cleanup.

## Test a plugin

`devsweep plugins validate` and `devsweep rules validate` accept the same files and options. Without files they validate the enabled user collection. Validation initializes each script, probes `sample` with empty and full marker sets, checks reporting with zero and one synthetic match, then runs the optional `test` function using that interpreter and the configured options. Self-tests can call the detector with positive and negative fixtures. Scans skip self-tests and check each actual result.

The JSON report has type `rules`. Its top-level `api_version` is the highest supported API. Successful file entries include the actual API version. Plugin entries include metadata and the `parameters` type map. A completed self-test adds `test_passed: true`. Check `valid` plus any report or file `error`. Success exits with 0, validation failures with 1 and usage or availability errors with 2. Run `meson test -C out 'inventory rules' --print-errorlogs` to exercise the repository fixtures in a configured build.

Use trusted scripts only. Lua runs inside the process without standard libraries, package loading or host action functions. Each file has a 64 KiB source limit and its own interpreter per root. The default Lua heap limit is 1 MiB per interpreter. Use `--lua-memory-kib 256` on a scan to lower it to 256 KiB. Validation still uses 1 MiB. Check representative fixtures at the intended scan limit before enabling a plugin.

The scanner indexes marker names once per root across all selected rules. Detectors still receive fresh marker tables on each call, including calls with no matching markers. Initialization, each detection, each report and each self-test have separate budgets of 20,000 instructions. Calls made by a self-test share its budget.
