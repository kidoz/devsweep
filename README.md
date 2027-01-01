# <img src="assets/logo.svg" alt="DevSweep" width="352">

DevSweep ranks developer storage by volume, shows the gap to a free-space target, and previews scoped cleanup. The CLI and NodalKit desktop share one C++20 session implementation.

## Local release packages

The 0.2.0 release candidate targets Apple silicon on macOS 26 or newer and ARM64 Debian 13 with Wayland. Verify the files with `shasum -a 256 -c SHA256SUMS` from the directory containing both packages.

- **macOS** — Extract the ZIP and open `DevSweep/DevSweep.app`. Run the CLI from `DevSweep/DevSweep.app/Contents/MacOS/devsweep`. This local build is ad-hoc signed. Developer ID signing and notarization are still required for public distribution. Gatekeeper can block downloaded copies.
- **Debian** — Install with `sudo apt install ./devsweep_0.2.0_arm64.deb`. Launch DevSweep from the desktop menu or run `devsweep-desktop` in a Wayland session. The CLI is `/usr/bin/devsweep`.

Start with a project folder and inspect the results. Only enable Cargo metadata for projects you trust. Docker volumes are protected even when unattached. Read the cleanup rules below before confirming a plan.

## Build and verify

Use macOS or Linux with C and C++20 compilers, Meson 1.1 or newer, Ninja, pkg-config and Python 3 for the tests. The desktop requires Meson 1.11 or newer and Git or `patch` to apply the NodalKit build patch. Git and a Cargo installation with verbose dry-run support enable the disposable Cargo integration test.

Meson fetches and verifies pinned sources from [subprojects/](subprojects/) on first setup. It builds json-c 0.18 and SQLite 3.54.1 as static libraries and NodalKit 0.9.1 as a shared library. NodalKit builds only its library as a Meson subproject, so the desktop build skips its examples, tests, tools and Catch2 dependency. The desktop uses this wrapped library directly, so no separate SDK installation is needed. Platform dependencies still come from the OS, including the Wayland and font development packages for a Linux desktop.

For the CLI alone, disable the desktop to skip the NodalKit download. Set `-Dhistory=disabled` to skip SQLite and build for inventory only.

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

To prepare an offline build, run `meson subprojects download json-c sqlite3 nodalkit` while online, then pass `--wrap-mode=nodownload` to `meson setup`. Omit unused dependencies from the download command. Use a fresh build directory when migrating from a build configured with system libraries, since Meson caches dependency choices.

Before running the repository's strict workspace validator, use `meson subprojects purge --confirm json-c` if the downloaded sources are unmodified. The validator checks upstream test symlinks and issue templates even in ignored directories. This removes the extracted json-c tree, keeps the verified archives, and lets the next build restore it offline.

Launch without arguments to enter an absolute folder path. Use the sidebar to opt into additional providers. The app scans project folders on opening and refreshes stale inventory when idle. **No items are selected for cleanup by default.** Choose a row to read its evidence and consequences, add eligible rows to review, then review the exact scopes. Cancel is the default dialog response.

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

[Application](src/app/application.cpp) is the composition root. The CLI creates one per invocation and the desktop creates one per window. It owns the native adapters, registry, services, store and session. The desktop controller borrows the session and stores. Stop and join its workers before destroying the application.

| Consumer | Dependencies |
|---|---|
| Argument parser | `VolumeSampler` and `SettingsStore` |
| Session | [Inventory and cleanup services](src/app/resources.hpp), monitoring, [settings, history and journal interfaces](src/app/state.hpp), and a clock for plan expiry |
| [MonitoringService](src/app/monitoring.cpp) | Volume sampling and history recording. It can run during a scan and has no cleanup interface. |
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
devsweep scan ROOT --target-gib 50 --pin ROOT/active
devsweep scan ROOT --unpin ROOT/active --caches --docker --temp
devsweep monitor ROOT [ROOT ...]
devsweep history
devsweep preview ROOT --trust-cargo --select /absolute/path/to/target/debug
devsweep clean ROOT --trust-cargo --select /absolute/path/to/target/debug
~~~

Replace `ROOT` with a directory containing the projects. Repeat `--select` for several items and use the physical path or full image ID shown in the inventory. Use `--caches` or `--docker` on the preview and clean commands to include those providers. Tool calls time out after 10 seconds by default. Override with `--timeout-ms N`.

`preview` cannot authorize a later invocation. `clean` scans again, shows the plan and requires its exact confirmation phrase in an interactive terminal. Plans expire after five minutes. Stop builds and other writers first. Cleanup is irreversible. DevSweep rechecks identity, contents, pins and tool scope under a per-user lock, but another program could start writing after the checks. An interrupted or failed tool may have removed some data. Inspect the receipt and renewed inventory before retrying. Ctrl+C requests cancellation.

## Coverage and cleanup rules

| Provider | Scope |
|---|---|
| Cargo | Project scans identify debug and release profiles by manifest and output markers. Only use `--trust-cargo` for trusted roots. It runs frozen Cargo metadata in the discovered workspaces and resolves custom target and build paths. Only standard, unshared debug profiles with a matching `dev` dry run can be cleaned. The age threshold defaults to 30 days. `--days N` changes the threshold and filters by last observed write. |
| Node, .NET, Meson, CMake | Inspect-only matches include manifest-adjacent installations and outputs, Meson metadata, and CMake caches with generated files. Mixed or edited contents may be irreplaceable. |
| `--caches` | Queries installed dotnet, npm and Go from a neutral directory. Each NuGet kind, npm content cache, Go build cache and Go module cache has its own whole-cache review. Nonstandard paths can be inspection-only. npm cleanup requires version 11. Clearing downloads can break offline builds. |
| `--docker` | Uses Docker context inspection and curl over a local Unix socket. Engine figures stay separate from host estimates. Only unreferenced images with full IDs and known shared sizes qualify. Stopped containers count. Volumes stay protected. Aggregate fallback data cannot authorize actions. |
| `--temp` | Only user-owned, singly linked `~/.devsweep/tmp/devsweep-*.tmp` files at least seven days old are listed. Inspection only. |

A plain project scan invokes no project tools. Providers use executables found in absolute PATH entries. Installed tools can update their own state during discovery. DevSweep never runs a global prune, executes a shell command from a rule, or recursively deletes a selected directory itself.

**Reading results.** Allocated bytes count regular file blocks once per finding. Logical bytes count file lengths. Nested matches fold into their outer match. Recovery estimates exclude unaccounted hard links and known retained content. Shared blocks, snapshots, open handles and concurrent activity affect actual free space. The walker skips VCS internals, descendant links and other volumes. Cycles, depths beyond 256 directories and read errors reduce coverage and block cleanup. Interrupted scans preserve the previous results for display.

**Local state.** Private `~/.devsweep/settings` holds versioned pins and volume targets. The default target is 50 GiB. While open, the dashboard and the CLI monitor sample every five minutes and alert once below 10% or 20 GiB. Both limits must recover with a margin of two percentage points and 2 GiB to re-arm. Monitoring never cleans. SQLite stores summary paths, samples and receipts in `~/.devsweep/history.db` for 30 days with an 8,192-page cap. Below 128 MiB of free space on the state volume or if journal writes fail, inventory remains available. Cleanup needs a writable journal. Build with `-Dhistory=disabled` for inventory only.

**Exit status.** Zero indicates success. One indicates partial coverage, interruption, cancellation or an unsuccessful operation. Two indicates invalid usage, a root error or a blocked request. Provider availability is shown separately.

## Verification coverage

Meson runs detector fixtures, session and alert checks, and, with SQLite, confirmation, tool, journal, revalidation and disposable Cargo workflows. The desktop suite exercises SDK consumption, selection announcements, filtering, default focus on Cancel and a rendered review with a fake cache.

- The normal Docker tests simulate engine responses. For a live local engine, run `python3 tests/live_docker.py ui/devsweep` separately after Meson finishes. The test creates a labeled image, an empty volume and a container it never starts. It checks protection of the volume and a newly referenced image, then confirms removal of the isolated image and clears its own fixtures. Cleanup tests share the same per-user lock as the application.
- Under Wayland, run `dbus-run-session -- /usr/bin/python3 tests/atspi.py ui/devsweep-desktop` with AT-SPI, PyGObject and its Atspi bindings installed. This tests the live accessibility tree, focus and a filter action in a private bus session.
- Run `python3 tests/million.py out/devsweep` on a machine with room for one million temporary entries to check mid-scan cancellation, the final entry count and peak RSS below 128 MiB.

## Build a local package

Use Python 3.9 or newer and run these commands on each target OS. On macOS, use the macOS 26 SDK or newer and export `MACOSX_DEPLOYMENT_TARGET=26.0` first. The wrapped toolkit requires floating-point `std::from_chars`. On Debian 13, install `dpkg-dev`, `patchelf` and `desktop-file-utils` alongside the Wayland build dependencies listed in [CI](.github/workflows/ci.yml). The dashboard tests require a Wayland display. CI uses headless Weston.

~~~sh
meson subprojects download json-c sqlite3 nodalkit
meson setup out/release-build --buildtype=release --wrap-mode=nodownload -Ddesktop=enabled -Dhistory=enabled
meson compile -C out/release-build
meson test -C out/release-build --print-errorlogs
python3 packaging/package.py out/release-build out/release
~~~

Package before purging extracted wrap sources so their license notices are available. The script stages copies of the executables and the private NodalKit library. Verify the extracted macOS app with `codesign --verify --deep --strict DevSweep/DevSweep.app`. For Debian, inspect dependencies with `dpkg-deb -f devsweep_0.2.0_arm64.deb Depends` and check the installed files with `dpkg -V devsweep`. Run the inventory and workflow scripts against the packaged CLI. After collecting both packages, run `shasum -a 256 *.zip *.deb > SHA256SUMS` in their directory.
