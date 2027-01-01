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

## A cleanup outcome is uncertain

1. Open **History** or run `devsweep history`. Check the recorded time, path and reason.
2. Check whether a cleanup tool or build is still running. Wait for it to finish. A **Started** receipt can belong to another active window.
3. Inspect the target and run a fresh scan with the same providers enabled. Files may have changed or been recreated during the interruption.
4. If cleanup is still appropriate, review and confirm a new plan. DevSweep keeps the original **Uncertain** receipt until it expires.

## Related

- [Local state](../reference/local-state.md)
- [Release packages](../reference/packages.md)
- [Upgrade from 0.3.0](upgrade-from-0.3.0.md)
