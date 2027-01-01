# DevSweep documentation

DevSweep ranks developer storage by volume, shows the gap to a free-space target, and previews scoped cleanup. Use this index to find installation, upgrade, troubleshooting, and reference material.

## Install and upgrade

- [Verify a downloaded package](how-to/verify-a-download.md) — check package integrity before installing.
- [Install on macOS](how-to/install-on-macos.md) — Apple silicon on macOS 26 or newer.
- [Install on Debian](how-to/install-on-debian.md) — Debian 13 on ARM64 or x86-64.
- [Upgrade from 0.3.0](how-to/upgrade-from-0.3.0.md) — replace the app or package, keep settings, and change the monitoring interval.

## Customize a scan

- [Write and validate Lua rules](how-to/inventory-rules.md) — select detectors in the CLI or desktop and try the [example rules](examples/rules/).
- [Lua inventory plugins](reference/lua-plugins.md) — manage local packages, update and roll back versions, save settings and profile [example detectors](examples/packages/).

## Resolve a problem

- [Troubleshoot DevSweep](how-to/troubleshoot.md) — settings errors, desktop startup, stale results, partial coverage, and unavailable cleanup.

## Reference

- [Release packages](reference/packages.md) — supported platforms, package names, installed locations, and bundled libraries.
- [Local state](reference/local-state.md) — `~/.devsweep` settings, history, settings format compatibility, and uninstall behavior.

## Maintainers

- [Prepare a release](how-to/prepare-a-release.md) — verify CI packages, tag a commit locally, sign the app and prepare a draft.

## Related documentation

- [README](../README.md) — project overview, build and verification steps, CLI reference, provider coverage, and cleanup rules.
- [Changelog](../CHANGELOG.md) — notable changes by release.
