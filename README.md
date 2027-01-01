# <img src="assets/logo.svg" alt="DevSweep" width="352">

DevSweep ranks developer storage by volume, shows the gap to a free-space target, and previews scoped cleanup. The CLI and NodalKit desktop share one C++20 session implementation.

See the [documentation](docs/README.md) and [changelog](CHANGELOG.md).

## Local release packages

The local 0.12.0 packages target Apple silicon on macOS 26 or newer and Debian 13 with Wayland on ARM64 and x86-64. Verify the files with `shasum -a 256 -c SHA256SUMS` from the directory containing all three packages.

- **macOS** — Extract the ZIP and open `DevSweep/DevSweep.app`. Run the CLI from `DevSweep/DevSweep.app/Contents/MacOS/devsweep`. This local build is ad-hoc signed. Developer ID signing and notarization are still required for public distribution. Gatekeeper can block downloaded copies.
- **Debian** — Choose the package matching `dpkg --print-architecture` and run `sudo apt install ./devsweep_0.12.0_$(dpkg --print-architecture).deb`. Launch DevSweep from the desktop menu or run `devsweep-desktop` in a Wayland session. The CLI is `/usr/bin/devsweep`.

Start with a project folder and inspect the results. Only enable Cargo metadata for projects you trust. Docker volumes are protected even when unattached. Read the cleanup rules below before confirming a plan.

## Build and verify

Use macOS or Linux with C and C++20 compilers, Meson 1.1 or newer, Ninja, pkg-config and Python 3 for the tests. The desktop requires Meson 1.11 or newer. Git and a Cargo installation with verbose dry-run support enable the disposable Cargo integration test.

Meson fetches and verifies pinned sources from [subprojects/](subprojects/) on first setup. It builds json-c 0.18, SQLite 3.54.1 and Lua 5.5.1 as static libraries and [NodalKit 0.11.0](https://github.com/kidoz/nodalkit/releases/tag/v0.11.0) as a shared library. NodalKit builds only its library as a Meson subproject, so the desktop build skips its examples, tests, tools and Catch2 dependency. The desktop uses this wrapped library directly, so no separate SDK installation is needed. Platform dependencies still come from the OS, including the Wayland and font development packages for a Linux desktop.

For the CLI alone, disable the desktop to skip the NodalKit download. Set `-Dhistory=disabled` to skip SQLite and build for inventory only. Set `-Dlua=disabled` to omit the optional scripting runtime. Full packages include Lua.

~~~sh
meson setup out -Ddesktop=disabled
meson compile -C out
meson test -C out --print-errorlogs
./out/devsweep scan "$HOME/Projects"
~~~

The desktop and history settings default to `auto`. To require both, use a fresh build directory.

~~~sh
meson setup ui -Ddesktop=enabled -Dhistory=enabled
meson compile -C ui
meson test -C ui --print-errorlogs
./ui/devsweep-desktop "$HOME/Projects"
~~~

To prepare an offline build, run `meson subprojects download json-c sqlite3 lua nodalkit` while online, then pass `--wrap-mode=nodownload` to `meson setup`. Omit unused dependencies from the download command. Use a fresh build directory when migrating from a build configured with system libraries, since Meson caches dependency choices.

Before running the repository's strict workspace validator, use `meson subprojects purge --confirm json-c` if the downloaded sources are unmodified. The validator checks upstream test symlinks and issue templates even in ignored directories. This removes the extracted json-c tree, keeps the verified archives, and lets the next build restore it offline.

Launch without arguments to enter an absolute folder path. Use the sidebar to opt into additional providers. The app scans project folders on opening and refreshes stale inventory when idle. **No items are selected for cleanup by default.** Choose a row to read its evidence and consequences, add eligible rows to review, then review the exact scopes. Cancel is the default dialog response.

Filter the current results by type, path, owner or status. Matching ignores ASCII case. Filtering preserves items already in review. The storage bar shows used space for the displayed volume. Use **Next volume** to cycle between volumes. **History** plots available GiB for that volume in sample order, with up to 50 recent samples across all volumes. The details pane lists the measurements and up to 50 recent receipts. Select a category to return to the table.

The dashboard watches project roots with FSEvents on macOS and inotify on Linux. It starts registration before the first walk. If the scan worker begins before registration completes, a follow-up full scan covers the gap once watches are active. It waits for two quiet seconds and at least 30 seconds between scan starts. It defers refresh while you inspect a row, have review items, view history or use a dialog. A filesystem event can trigger inventory only. Use **Scan** to refresh immediately.

With built-in project detection, automatic refresh can reuse unchanged roots and subdirectories, even within a single large output like `node_modules`. DevSweep keeps a bounded set of directory summaries in memory. A changed project marker or lockfile also invalidates dependent siblings. Roots containing hard-linked files skip subdirectory caching to avoid double counting.

On startup with one project root and built-in detection, the dashboard can display the last complete [SQLite inventory](docs/reference/local-state.md#history) while the live scan runs. Rows marked **Cached** show previous allocations. They cannot be selected for cleanup or pinning. On restart the [directory index](docs/reference/local-state.md#history) helps choose a read strategy for large folders. On macOS, large Node projects on local APFS can reuse measurements for unchanged folders after replaying events from the previous session. On Linux and macOS, indexed source folders can skip individual metadata lookups after a fresh check of every name and type. Linux always remeasures outputs after restart. Use **Performance** to see elapsed scan time, newly visited entries per second, peak process memory, SQLite write time and how many entries, manifests and Lua decisions were reused. The same dialog controls worker count, rate, Lua heap, cache size, background priority and adaptive mode for this window. Applying changes starts a fresh scan when a folder is open.

Manual scans, Lua rules without [incremental detection](docs/reference/lua-plugins.md#incremental-detection), external providers, lost events, more than 256 pending paths and changes to root identities require a full walk. Project-only scans with active watches reconcile every six hours. External providers or unavailable watches retain a 30-minute interval. Linux falls back to timed refresh if it cannot watch the tree within 8,192 directories or the OS watch limit.

## Project layout

All application code lives under [src/](src/). [src/meson.build](src/meson.build) defines the three static libraries used by both front ends and the optional desktop controller.

| Directory | Responsibility |
|---|---|
| [src/core/](src/core/) | `space_core` defines resource identities, snapshots, plans, cleanup policy, size estimates and alerts. |
| [src/providers/](src/providers/) | `space_providers` walks directories, queries tools and implements provider actions. Start with `inventory.cpp` for project detection and `actions.cpp` for cleanup dispatch. |
| [src/app/](src/app/) | `space_app` coordinates scans in `discovery.cpp`, owns plan confirmation and monitoring in `session.cpp`, and persists settings and history in `store.cpp`. |
| [src/cli/](src/cli/) and [src/desktop/](src/desktop/) | Command-line and NodalKit entry points. Both use the shared argument parser in `src/app/options.cpp`. |
| [tests/](tests/) | C++ checks and Python workflows. Register automated tests in [tests/meson.build](tests/meson.build). |

Keep new detectors inventory-only until their cleanup scope and revalidation rules have tests. Both front ends go through `Session::preview` and `Session::apply` for cleanup.

### Dependency injection

[Application](src/app/application.cpp) is the composition root. The CLI creates one per invocation and the desktop creates one per window. It owns the native adapters, registry, services, store and session. The desktop controller receives a `DashboardServices` bundle with the session, stores, diagnostics writer, change source factory, monotonic clock and dialog presenter. A window owns its change source. Diagnostics serialize writes across threads and can use a separate stream and clock in tests. Stop and join its workers before destroying the application.

| Consumer | Dependencies |
|---|---|
| Argument parser | `VolumeSampler`, `SettingsStore` and the [rule service](src/app/rule_service.hpp) |
| Session | [Inventory and cleanup services](src/app/resources.hpp), monitoring, [settings, history and journal interfaces](src/app/state.hpp), and a clock for plan expiry |
| [MonitoringService](src/app/monitoring.cpp) | Volume sampling and history recording. It can run during a scan and has no cleanup interface. |
| [LocalInventory](src/app/discovery.cpp) | A provider registry and an optional [rule factory](src/providers/rules.hpp). Each rule gets a separate interpreter per root. |
| [ProviderRegistry](src/providers/registry.cpp) | [Filesystem](src/providers/filesystem.hpp) and [ProcessRunner](src/providers/process.hpp) adapters |

The registry resolves cache roots before the directory walk to prevent double counting. Optional detectors run after the walk. Add inventory-only providers to the detector table with their opt-in flag and inspection function. A cleanup operation needs an explicit typed binding in [actions.cpp](src/providers/actions.cpp) for preview and execution. The session owns confirmation, revalidates the operation and scope under the OS lock, and requires a journal receipt before execution.

With history enabled, run `meson test -C out providers dependencies --print-errorlogs`. [Provider tests](tests/providers.cpp) exercise real discovery and action dispatch against in-memory files and a simulated tool runner. [Session tests](tests/dependencies.cpp) inject a clock and test expiry, cancellation, journal failures and concurrent monitoring.

## C++ formatting and analysis

Install `just`, `clang-format` and `clang-tidy` on your `PATH`. Run `just` to list the commands.

~~~sh
just format    # Format C++ sources and headers in place (f, fmt)
just fmt-check # Check formatting without editing files (fc)
just lint      # Run clang-tidy using out/compile_commands.json (t, tidy)
just lint ui   # Use the desktop build in ui/ instead
~~~

Formatting covers `src/` and `tests/`. Run Meson setup before `just lint`. It checks only the project sources enabled in the selected build and skips third-party subprojects.

## CLI

~~~sh
devsweep scan ROOT [ROOT ...] [--progress] [--days 30]
devsweep scan ROOT --scan-workers 1 --scan-rate 20000 --scan-adaptive
devsweep scan ROOT --target-gib 50 --pin ROOT/active
devsweep scan ROOT --unpin ROOT/active --caches --docker --temp
devsweep scan ROOT --json --log-json
devsweep rules validate docs/examples/rules/*.lua --json
devsweep plugins validate docs/examples/plugins/site.lua
devsweep scan ROOT --rules docs/examples/plugins/site.lua --plugin-option site.folder=dist
devsweep plugins list --json
devsweep plugins init demo ./demo.lua
devsweep plugins catalog docs/examples/packages --json
devsweep plugins install docs/examples/packages/static.lua
devsweep plugins configure --plugin-option static.folder=dist
devsweep plugins installed --json
devsweep scan ROOT --user-rules --profile-plugins --json
devsweep plugins reset static
devsweep plugins uninstall static
devsweep scan ROOT --rules docs/examples/rules/nextjs.lua --rules docs/examples/rules/vite.lua
devsweep scan ROOT --user-rules --json
devsweep monitor ROOT [ROOT ...] --json
devsweep scan ROOT --monitor-seconds 300
devsweep history --json
devsweep preview ROOT --trust-cargo --select /absolute/path/to/target/debug
devsweep clean ROOT --trust-cargo --select /absolute/path/to/target/debug
~~~

Replace `ROOT` with a directory containing the projects. Repeat `--select` for several items and use the physical path or full image ID shown in the inventory. Use `--caches` or `--docker` on the preview and clean commands to include those providers. Tool calls time out after 10 seconds by default. Override with `--timeout-ms N`.

Use these options with `devsweep scan` or when launching `devsweep-desktop`. They apply to the current invocation. To reduce activity on a single volume, set a scan rate. On Linux, using one worker also keeps metadata lookups serial on a single volume.

| Option | Default | Scope |
|---|---|---|
| `--scan-workers N` | 2 | Allow 1–2 workers on macOS and 1–4 on Linux. Up to two volumes run concurrently with one walker each. On Linux, a single foreground volume can use extra workers for slow metadata reads in batches of up to 512 files. Workers take 16 lookups at a time. The walker checks CPU affinity and Linux pressure metrics once a second when needed. It pauses parallel reads when the 10-second CPU or I/O stall average reaches 20% or 10% respectively. Use 1 for lower CPU demand. Background and paced scans keep these lookups serial. |
| `--scan-rate N` | 0 | Pace project and cache walks at up to 1,000,000 entries per second across workers. Zero disables pacing. Small batches can briefly exceed the requested rate. |
| `--scan-background` | Off | Run filesystem walks on dedicated low-priority threads. Uses background QoS on macOS and requests nice 10 and idle I/O on Linux. Background scans start with one worker when load reaches 0.75 per CPU, Linux reports the pressure levels above or only one logical CPU is available. Scheduler support varies. |
| `--scan-adaptive` | Off | Sample one-minute system load once a second. At 0.75 load per logical CPU, cap traversal at 20,000 entries/s. At 1.0, cap it at 5,000. Linux also caps the rate at 20,000 when CPU stalls reach 20% and 5,000 when I/O stalls reach 10% over ten seconds. The lowest active limit wins. |
| `--lua-memory-kib N` | 1024 | Limit each embedded Lua interpreter to 64–1024 KiB during scans. Exhausting the budget marks the scan incomplete. |
| `--scan-cache-dirs N` | 4096 | Desktop only. Divide up to 65,536 directory summaries across roots. Zero disables subdirectory reuse and the startup preview. |

These settings control traversal and Lua allocations. They do not impose process-wide CPU, RAM or disk bandwidth limits or throttle external tools.

Open **Plugins** to browse the offline catalog, install or update packages, roll back one version and check scan diagnostics. Use **Rules** to select reviewed files for this window. **Save options** validates and stores typed overrides. The [example library](docs/examples/packages/) includes Angular, Astro, Elixir Mix, Nuxt, SwiftPM, Zig and static site detectors.

The [plugin SDK and package guide](docs/reference/lua-plugins.md) covers local installation, exact version dependencies, summaries and recommendations. The desktop reloads selected scripts after edits. Use **Profile plugin calls** to measure detection time and peak Lua heap usage.

Lua rules are opt-in. Repeat `--rules FILE` for individual scripts or use `--user-rules` for installed packages and reviewed scripts in `~/.devsweep/rules/`. Use `devsweep plugins disable FILE.lua` or `devsweep plugins enable FILE.lua` to change collection membership. Run `devsweep rules validate` to check enabled files without scanning projects. In the desktop, open **Rules**, select files, then use **Validate selected** and **Apply**. See the [rule guide and examples](docs/how-to/inventory-rules.md) and [Lua API v2](docs/reference/lua-plugins.md) for plugin metadata, configuration, classification, scores and self-tests.

`preview` cannot authorize a later invocation. `clean` scans again, shows the plan and requires its exact confirmation phrase in an interactive terminal. Plans expire after five minutes. Stop builds and other writers first. Cleanup is irreversible. DevSweep rechecks identity, contents, pins and tool scope under a per-user lock, but another program could start writing after the checks. An interrupted or failed tool may have removed some data. Inspect the receipt and renewed inventory before retrying. Ctrl+C requests cancellation.

Open **History** or run `devsweep history` to compare each estimate with the observed change in available space. After an interruption, a scan or history read checks for unfinished receipts. If DevSweep can acquire the cleanup lock, it marks them **Uncertain**. Check for running tools, inspect the target and rescan before considering a new review. Recovery never repeats an operation. See [cleanup receipts](docs/reference/local-state.md#cleanup-receipts).

### Machine-readable reports

Add `--json` to any CLI command for schema version 1. Standard output contains one JSON document with `schema_version` and `type`. Monitoring streams one document per line. Times are Unix seconds and sizes are bytes. Unknown measurements are null. Reports contain local paths and can include provider messages. Invalid UTF-8 bytes in filenames appear as replacement characters, so verify such paths manually.

- Scans include volumes, provider status, resources, eligibility, issues and skipped counts. Check the process exit status and provider coverage before using the results.
- Previews add a revision, item scopes, consequences and per-volume estimates. Cleanup adds outcomes and the refreshed scan when available. It still requires a terminal on stdin and stdout. The review and confirmation prompt use the terminal separately from the JSON result. Redirected and unattended cleanup requests are rejected.
- History includes `samples` and `receipts` arrays. Receipts and cleanup outcomes include `estimated_bytes`, `before_bytes`, `after_bytes` and signed `available_delta_bytes` (after minus before). Request errors use type `error` with a message.

Use `--log-json` on the CLI or desktop for DevSweep diagnostics on standard error. Each line records a timestamp, event type, status and count, plus a provider name when applicable. Diagnostics omit resource paths and raw tool output. The CLI also emits structured progress on stderr when combining `--progress` with JSON reporting.

## Coverage and cleanup rules

| Provider | Scope |
|---|---|
| Cargo | Project scans identify debug and release profiles by manifest and output markers. Only use `--trust-cargo` for trusted roots. It runs frozen Cargo metadata in the discovered workspaces and resolves custom target and build paths. Only standard, unshared debug profiles with a matching `dev` dry run can be cleaned. The age threshold defaults to 30 days. `--days N` changes the threshold and filters by last observed write. |
| Node, .NET, Meson, CMake | Inspect-only matches include manifest-adjacent installations and outputs, Meson metadata, and CMake caches with generated files. Mixed or edited contents may be irreplaceable. |
| Python | Inspect virtual environments with `pyvenv.cfg`, scripts and libraries. Bytecode caches require a Python source or project marker beside `__pycache__` and a `.pyc` inside. |
| Gradle and Maven | Inspect generated subdirectories in Gradle `build` or Maven `target` beside the corresponding manifest. Generic output directory names alone do not qualify. |
| Composer | Inspect `vendor` beside `composer.json` when both autoload and Composer metadata are present. |
| `--rules FILE`, `--user-rules` | Run up to 16 [Lua detectors](docs/how-to/inventory-rules.md) in order. Each custom finding is inspect-only. |
| `--caches` | Queries installed dotnet, npm and Go from a neutral directory. Each NuGet kind, npm content cache, Go build cache and Go module cache has its own whole-cache review. Nonstandard paths can be inspection-only. npm cleanup requires version 11. Clearing downloads can break offline builds. |
| `--docker` | Uses Docker context inspection and curl over a local Unix socket. Engine figures stay separate from host estimates. Only unreferenced images with full IDs and known shared sizes qualify. Stopped containers count. Volumes stay protected. Aggregate fallback data cannot authorize actions. |
| `--temp` | Only user-owned, singly linked `~/.devsweep/tmp/devsweep-*.tmp` files at least seven days old are listed. Inspection only. |

A plain project scan invokes no project tools. Providers use executables found in absolute PATH entries. Installed tools can update their own state during discovery. DevSweep never runs a global prune, executes a shell command from a rule, or recursively deletes a selected directory itself.

**Reading results.** Allocated bytes count regular file blocks once per finding. Logical bytes count file lengths. Nested matches fold into their outer match. Recovery estimates exclude unaccounted hard links and known retained content. Shared blocks, snapshots, open handles and concurrent activity affect actual free space. The walker skips VCS internals, descendant links and other volumes. Cycles, depths beyond 256 directories and read errors reduce coverage and block cleanup. Interrupted scans preserve the previous results for display.

**Local state.** Private `~/.devsweep/settings` holds versioned pins and volume targets. The default target is 50 GiB. The dashboard and CLI monitor sample every five minutes by default. Set the persistent interval with `--monitor-seconds N` from 5 through 86400 seconds. The application reads version 1 settings and upgrades them on the next explicit save. Both monitors alert once below 10% or 20 GiB. Both limits must recover with a margin of two percentage points and 2 GiB to re-arm. Monitoring never cleans. SQLite stores summary paths, samples and receipts in `~/.devsweep/history.db` for 30 days with an 8,192-page cap. Below 128 MiB of free space on the state volume or if journal writes fail, inventory remains available. Cleanup needs a writable journal. Build with `-Dhistory=disabled` for inventory only.

**Exit status.** Zero indicates success. One indicates partial coverage, interruption, cancellation or an unsuccessful operation. Two indicates invalid usage, a root error or a blocked request. Provider availability is shown separately.

### Source folder scans

For built-in discovery, DevSweep can count a flat folder of regular files from the directory listing. This avoids separate size and ownership lookups for files outside any measured output. The CLI can try this on its first walk. The desktop uses its saved directory hints on startup, even for projects that previously had no findings. A nested directory, link, unknown entry type or possible output switches back to ordinary metadata reads. Paced scans and custom detectors keep their normal traversal. See [local state](docs/reference/local-state.md#history) for cache limits.

## Verification coverage

Meson runs detector fixtures, JSON report and diagnostics checks, native filesystem notification and refresh timing tests, session and alert checks, and, with SQLite, confirmation, tool, journal, revalidation and disposable Cargo workflows. The desktop suite exercises SDK consumption, selection announcements, filtering, default focus on Cancel and a rendered review with a fake cache.

- The normal Docker tests simulate engine responses. For a live local engine, run `python3 tests/live_docker.py ui/devsweep` separately after Meson finishes. The test creates a labeled image, an empty volume and a container it never starts. It checks protection of the volume and a newly referenced image, then confirms removal of the isolated image and clears its own fixtures. Cleanup tests share the same per-user lock as the application.
- Under Wayland, run `dbus-run-session -- /usr/bin/python3 tests/atspi.py ui/devsweep-desktop` with AT-SPI, PyGObject and its Atspi bindings installed. This tests the live accessibility tree, focus and a filter action in a private bus session.
- Run `python3 tests/upgrade.py OLD_CLI NEW_CLI OLD_STATIC NEW_STATIC` with the 0.7.0 and 0.12.0 executables and their respective `docs/examples/packages/static.lua` files. The test uses a temporary home directory and verifies saved options, SQLite history, an incremental plugin update and rollback before opening the profile in the older CLI again.
- Run `python3 tests/workflows.py NEW_CLI --previous-cli OLD_CLI` with 0.12.0 and 0.10.0 to check cleanup journal upgrades and older-client writes. Workflows also kill a disposable CLI during simulated cleanup, read history while the lock is held and inject a failed final write.
- Run `python3 tests/project_benchmark.py OLD_CLI NEW_CLI PROJECT` on an idle project to compare median elapsed and CPU time over seven paired runs. Add `--rules docs/examples/packages/static.lua` to include embedded Lua. The script uses isolated homes and checks the inventory on every run, excluding timestamps and volume statistics.
- Run `meson test -C out --benchmark --verbose` to compare a one-file refresh with a full scan across 64 directories of 500 files each. After a warm-up, the benchmark checks seven pairs for matching results, at least 70% lower median scan time before history writes and cancellation within 250 ms. It compares the default scan with a single-worker reference, checking result parity and failing if the median traversal exceeds the reference by more than both 35% and 3 ms. It also reports end-to-end latency, SQLite write time, startup preview latency and a comparison of indexed startup versus manual scans on 32,000 source files. A slow history commit can reduce the end-to-end gain. Results depend on tree shape, disk speed and system load.
- Run `python3 tests/million.py out/devsweep` on a machine with room for one million temporary entries to check mid-scan cancellation, the final entry count and peak RSS below 128 MiB. Add `--millions 5` for five million files or choose any whole number from 1 to 10. Use `python3 tests/million.py out/devsweep --millions 10 --mixed` to check ten million files across Node, Gradle, Maven and .NET projects. The test verifies each output path, project type, logical size and inspection status. Add `--baseline OLD_CLI` to compare inventories and elapsed time on the same files or `--background` to test low-priority walks. On Linux, add `--workers 4` to test the candidate with extra metadata workers. The baseline uses its default worker count. Allow enough inodes and disk space for the fixture and its metadata.

CI downloads the pinned wraps in a clean checkout, then configures with `--wrap-mode=nodownload`. It checks full and minimal configurations, runs the CLI with AddressSanitizer and UndefinedBehaviorSanitizer, tests the macOS bundle and both installed Debian packages, and assembles the three packages with a verified `SHA256SUMS` file in the `devsweep-verified` workflow artifact. The workflow does not publish releases.

## Build a local package

Use Python 3.9 or newer and run these commands on each target OS. On macOS, use the macOS 26 SDK or newer and export `MACOSX_DEPLOYMENT_TARGET=26.0` first. The wrapped toolkit requires floating-point `std::from_chars`. On Debian 13, install `dpkg-dev`, `patchelf` and `desktop-file-utils` alongside the Wayland build dependencies listed in [CI](.github/workflows/ci.yml). The dashboard tests require a Wayland display. CI uses headless Weston.

~~~sh
meson subprojects download json-c sqlite3 lua nodalkit
meson setup out/release-build --buildtype=release --wrap-mode=nodownload -Ddesktop=enabled -Dhistory=enabled
meson compile -C out/release-build
meson test -C out/release-build --print-errorlogs
python3 packaging/package.py out/release-build out/release
~~~

Package before purging extracted wrap sources so their license notices are available. The script stages copies of the executables and the private NodalKit library. Verify the extracted macOS app with `codesign --verify --deep --strict DevSweep/DevSweep.app`. For Debian, inspect dependencies with `dpkg-deb -f devsweep_0.12.0_arm64.deb Depends` and check the installed files with `dpkg -V devsweep`. Run the inventory, rule and workflow scripts against the packaged CLI.

### Prepare a new version

Run the following command once at the start of the next release. Use `minor` or `major` for larger changes and repeat `--note` for each user-facing change. Review the resulting Meson version, README and changelog, then rebuild and test each target.

~~~sh
python3 packaging/release.py bump patch --note "Describe the user-visible fix"
~~~

Collect exactly one macOS ZIP and both Debian packages in a fresh directory. On macOS or Linux with Python 3.9+ and `ar`, assemble release notes and checksums, then verify the set. Existing manifests must match. These commands do not commit, tag or publish.

~~~sh
python3 packaging/release.py assemble out/release
python3 packaging/release.py verify out/release
(cd out/release && shasum -a 256 -c SHA256SUMS)
~~~

For a hosted build, follow [Prepare a release](docs/how-to/prepare-a-release.md) to verify the GitHub artifact, create a local version tag, sign and notarize the macOS app, or stage an unpublished GitHub draft.
