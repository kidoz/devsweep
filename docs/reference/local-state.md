# Local state

DevSweep stores per-user state in the private `~/.devsweep` directory. This directory holds settings and history. Because paths and cleanup receipts can identify projects, keep backups of this directory private.

## Settings

The `~/.devsweep/settings` file stores pins and volume targets.

| Format | Behavior |
|---|---|
| Version 1 | Read by the current release. Reading preserves the original file. The next explicit preference change writes version 2 atomically, retaining pins and targets. |
| Version 2 | Current format. DevSweep 0.3.0 cannot read it. |

The monitoring interval is stored in settings. The default is 300 seconds. `--monitor-seconds N` sets a persistent interval from 5 to 86400 seconds. Restart open monitors to pick up a change.

## History

History is stored in the SQLite database `~/.devsweep/history.db`. Upgrading from 0.3.0 keeps the same SQLite format.

## Uninstall behavior

Removing the DevSweep app or Debian package leaves per-user settings and history in place.

## Related

- [Upgrade from 0.3.0](../how-to/upgrade-from-0.3.0.md)
- [Troubleshoot DevSweep](../how-to/troubleshoot.md)
- [Release packages](packages.md)
