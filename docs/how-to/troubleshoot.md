# Troubleshoot DevSweep

Use these checks when settings, scanning, the desktop window, or cleanup do not behave as expected.

## DevSweep reports unsupported settings or an invalid target

- Preserve the file and inspect its first line and numeric values.
- Restore a known good backup or install a compatible version.
- Never discard pins to bypass an error.

## Settings change while you edit them

Another process saved a preference. Reopen DevSweep and check the current pins before retrying.

## The desktop window fails to open on Linux

- Check that the session uses Wayland and that `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` are available to the current user.
- Use the CLI for a headless scan.

## Results appear stale

- Close review and history, clear the selection, or use **Scan**.
- Watch limits can force timed refresh.
- An active selection defers automatic refresh.

## Coverage is partial or a tool is inaccessible

- Inspect the listed provider status and directory permissions.
- Use `devsweep scan ROOT --json --log-json` for a report on stdout and diagnostics on stderr.
- Review reports for private paths before sharing.

## Cleanup is unavailable

- Inspect the reason and the last receipt.
- Check free space and write permissions for the private history directory.
- Never retry a partial operation before rescanning.
- Docker volumes stay protected.

## Related

- [Local state](../reference/local-state.md)
- [Release packages](../reference/packages.md)
- [Upgrade from 0.3.0](upgrade-from-0.3.0.md)
