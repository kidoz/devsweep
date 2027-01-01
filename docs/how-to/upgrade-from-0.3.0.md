# Upgrade from 0.3.0

Keep your settings, history, and pins when moving from DevSweep 0.3.0 to the current release.

## Before you start

1. Finish any cleanup and quit DevSweep, including its monitor.
2. Back up the private `~/.devsweep` directory if it exists. Keep the backup private because paths and cleanup receipts can identify projects.

## Upgrade

1. Replace the whole macOS app or install the newer Debian package. Keep the bundled NodalKit library with the matching executable. See [Install on macOS](install-on-macos.md) or [Install on Debian](install-on-debian.md).
2. Run a plain scan and check pinned projects and volume targets. Reading the old settings preserves the original file. The next explicit preference change writes version 2 or [version 3](../reference/local-state.md) atomically, retaining pins and targets. History keeps the same SQLite format.
3. To change the monitoring interval, run `devsweep scan ROOT --monitor-seconds 600` with an existing project directory in place of `ROOT`. This example samples every ten minutes. The range is 5 to 86400 seconds and the default is 300. Restart any open monitors to pick up the change.

## Downgrade to 0.3.0

Version 0.3.0 cannot read version 2 or 3 settings. Before downgrading, follow these steps.

1. Quit all instances.
2. Preserve your newer settings separately.
3. Restore the old settings file from your backup.
4. Review any pins added since that backup before enabling cleanup.

## Related

- [Local state](../reference/local-state.md)
- [Release packages](../reference/packages.md)
- [Troubleshoot DevSweep](troubleshoot.md)
