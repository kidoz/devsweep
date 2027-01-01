# Local state

DevSweep stores per-user state in the private `~/.devsweep` directory. This directory holds settings and history. Because paths and cleanup receipts can identify projects, keep backups of this directory private.

## Settings

The `~/.devsweep/settings` file stores pins, volume targets, the monitoring interval and any disabled user rule filenames.

| Format | Behavior |
|---|---|
| Version 1 | Read by the current release. Reading preserves the original file. Preference changes preserve existing pins and targets. |
| Version 2 | Written when no filenames are disabled. DevSweep 0.3.0 cannot read it. |
| Version 3 | Written when any user rule filename is disabled. Requires DevSweep 0.5.0 or later. Enabling the last disabled file writes version 2 again. |

The monitoring interval is stored in settings. The default is 300 seconds. `--monitor-seconds N` sets a persistent interval from 5 to 86400 seconds. Restart open monitors to pick up a change.

## Plugins

[Lua rules and plugins](lua-plugins.md) live in `~/.devsweep/rules/`. Managed packages and hidden uninstall backups live in ~/.devsweep/plugins/. The optional local catalog lives in ~/.devsweep/catalog/. Disabled filenames apply only to collection loading. Settings never store script contents or parameter overrides. Keep a backup before downgrading, including any disabled filenames for files you have since moved or removed.

## History

History is stored in the SQLite database `~/.devsweep/history.db`. Upgrading from 0.3.0 keeps the same SQLite format.

## Uninstall behavior

Removing the DevSweep app or Debian package leaves per-user settings and history in place.

## Related

- [Upgrade from 0.3.0](../how-to/upgrade-from-0.3.0.md)
- [Troubleshoot DevSweep](../how-to/troubleshoot.md)
- [Release packages](packages.md)
