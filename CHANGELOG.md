# DevSweep changes

## 0.12.0

- Balance slow Linux metadata reads in small runs. Linux users can opt into up to four workers with `--scan-workers 4`. Two remain the default. Background scans use fewer workers on busy systems.
- Index smaller Linux source folders on restart, skip unchanged SQLite hint writes and retire obsolete Node manifest entries.
- Keep learning recurring Lua detector inputs during long CLI scans within the existing cache budget.

## 0.11.0

- Mark unfinished cleanup receipts as uncertain after the cleanup lock is released. Recovery never repeats an operation.
- Check targets, settings and plan expiry after the journal write and before dispatch.
- Compare per-item estimates with observed changes in available space in the desktop, CLI and JSON history.

## 0.10.0

- Skip per-file metadata requests in verified flat source folders and use persistent directory hints on desktop restart.
- Pace adaptive Linux scans when CPU or storage stalls rise.
- Use generational garbage collection for embedded Lua and compare large scan results with a baseline CLI.

## 0.9.0

- Wake the CLI interrupt watcher immediately when a scan finishes.
- Adjust Linux metadata workers to CPU and I/O pressure and reduce memory use for repeated Lua decisions.
- Reuse eligible Node directory measurements after verified macOS event replay and fall back to a live walk when coverage is uncertain.
- Update SQLite indexes only when records change or need renewal.

## 0.8.0

- Show cached inventory while a live scan runs and reuse unchanged directories during watched refreshes.
- Add adaptive pacing, background priority, memory and worker controls, and scan performance measurements.
- Cache incremental Lua results and report detector support during validation. Update the seven local example packages to 1.1.0.

## 0.7.0

- Manage local Lua plugins in the desktop, update or roll back packages and save typed plugin settings.
- Show diagnostics and add inspection-only detectors for Angular, Astro, Nuxt, Mix, SwiftPM and Zig.
- Keep deep scans within the desktop worker stack and report Linux watch invalidation before rescanning.

## 0.6.0

- Add a local Lua package catalog, SDK template, dependency checks and installation management.
- Reload selected scripts in the desktop and show plugin summaries, recommendations and optional execution profiles.

## 0.5.0

- Add Lua API v2 for named, versioned inventory plugins with typed parameters, classification and scores. Keep API v1 rules compatible.
- Manage the user collection with devsweep plugins list, enable and disable. Configure and validate plugins in the desktop or CLI.
- Include a tested plugin example and API reference. Plugin findings remain inspect-only.

## 0.4.1

- Run independent Lua detectors with repeated --rules FILE or opt in to ~/.devsweep/rules with --user-rules.
- Validate versioned rules using devsweep rules validate and manage active rules in the dashboard.
- Include sample inventory rules for Next.js, Vite, Flutter and SvelteKit.

## 0.4.0

- Add opt-in Lua inventory detectors to the CLI and dashboard with --rules FILE. Custom findings are inspect-only.
- Limit rule source size, memory and instructions. Build without scripting using -Dlua=disabled.

## 0.3.1

- Keep pins and storage targets when upgrading settings. Configure sampling with --monitor-seconds. Reject invalid settings and conflicting edits.
- Reduce sorting, allocation and SQLite work during scans. Ignore version control metadata changes when scheduling refreshes.
- Check keyboard cancellation when the review opens and exercise concurrent diagnostics, filesystem changes and cancellation.
- Validate package metadata and checksums together and generate release notes from the changelog.

## 0.3.0

- Added JSON reports, structured diagnostics, native filesystem notifications, more project detectors, dashboard search and storage history.
- Added Debian x86-64 packages alongside Debian ARM64 and macOS Apple silicon.
