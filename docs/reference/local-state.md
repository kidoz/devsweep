# Local state

DevSweep stores per-user state in the private `~/.devsweep` directory. This directory holds settings and history. Because paths and cleanup receipts can identify projects, keep backups of this directory private.

## Settings

The `~/.devsweep/settings` file stores pins, volume targets, the monitoring interval, disabled user rule filenames and saved plugin parameters.

| Format | Behavior |
|---|---|
| Version 1 | Read by the current release. Reading preserves the original file. Preference changes preserve existing pins and targets. |
| Version 2 | Written when no filenames are disabled and no plugin options are saved. DevSweep 0.3.0 cannot read it. |
| Version 3 | Written when any user rule filename is disabled and no plugin options are saved. Requires DevSweep 0.5.0 or later. Enabling the last disabled file writes version 2 again. |
| Version 4 | Written when typed plugin options are saved. Requires DevSweep 0.7.0 or later. Resetting the last saved ID returns to version 2 or 3. |

The monitoring interval is stored in settings. The default is 300 seconds. `--monitor-seconds N` sets a persistent interval from 5 to 86400 seconds. Restart open monitors to pick up a change.

## Plugins

[Lua rules and plugins](lua-plugins.md) live in `~/.devsweep/rules/`. Managed packages and hidden uninstall backups live in `~/.devsweep/plugins/`. Updates retain one previous version in `~/.devsweep/plugins/.previous/`. The optional local catalog lives in `~/.devsweep/catalog/`. Disabled filenames apply only to collection loading. Settings store explicitly saved options with their types, script path and plugin ID. One-time overrides and source code stay out of settings. Use `devsweep plugins reset ID` for each saved plugin before downgrading. Keep a backup before downgrading, including any disabled filenames for files you have since moved or removed.

## History

History is stored in the SQLite database `~/.devsweep/history.db`. Upgrading from 0.3.0 keeps the same SQLite format.

The desktop keeps a reference to the latest successful built-in scan for each single project root in `inventory_cache`. Preview reads check the canonical root, device and directory identity and use the existing history rows for paths, kinds and allocated bytes. The preview expires with history after 30 days. It is skipped when more than 4,096 findings or the configured directory limit would be needed, or if the database is unavailable. Set `--scan-cache-dirs 0` to turn off this preview.

The desktop keeps a SQLite connection open between indexed scans. On recognized local filesystems it enables write-ahead logging (WAL) with full synchronization. A `history.db-wal` file may contain committed records, so use SQLite's backup facilities or close DevSweep before copying the database. Cleanup receipts use independent transactions. The warm writer checks permissions and space on each scan and runs history retention at startup and hourly during use.

For Node projects the optional `node_cache` stores up to 4,096 paths, file identity and timestamp metadata, and two flags for workspaces and local dependencies. It stores no manifest text. During startup DevSweep reopens each package.json without following a final symlink and checks device, inode, size, modification time and change time before reusing those flags. Missing entries, second-only timestamps or mismatches cause a fresh read. Flags expire after 30 days. Setting `--scan-cache-dirs 0` disables this reuse as well.

After a complete built-in walk of a single root, `directory_hints` indexes up to 4,096 directories containing at least 16 direct regular files on macOS or 64 on Linux. On Linux, flat source folders qualify with eight regular files. It stores the project root, relative directory name, inode and recording time for up to 30 days. The desktop applies a hint only after finding the same directory under the verified root. Linux samples 16 consecutive ordinary files for indexed directories and for directories larger than 4 KiB after a slow batch. Other directories use 64 files. macOS can start bulk enumeration earlier. A hint can also select a live listing for a flat source folder. The walker checks the name and type of every entry and the current parent markers before omitting file metadata. Hints never supply file sizes or skip traversal. Projects without findings can load hints without displaying an empty preview. Set `--scan-cache-dirs 0` to disable the index.

On macOS the desktop can reuse measurements for inspection-only Node output during startup. This requires one watched project on local APFS, built-in detection and the private state directory on the same volume outside the project. The index covers up to 4,096 flat folders containing at least 64 ordinary files each. At least 262,144 files must qualify in total to justify replay overhead. Hard links, unsafe entries and incomplete walks prevent reuse of affected measurements.

The `node_leaves` table records relative paths, inodes, counts, sizes, fingerprints and latest timestamps. A complete walk saves a `node_checkpoints` entry for the root with its identity, boot and journal identifiers and the event position captured before scanning. Checkpoints expire after six hours. At startup DevSweep replays FSEvents, creates a temporary file in `~/.devsweep` after the historical events arrive, waits for its notification and removes the file. Changed paths are rescanned. A changed identity, lost events, more than 256 paths or a replay timeout of 300 ms triggers a full walk. Setting `--scan-cache-dirs 0` disables this feature.

Linux reopens directories and measures outputs on every startup. It uses no cached sizes from a previous process. The source listing shortcut requires searchable folders of up to 65,536 regular entries. A nested mount or unavailable mount information disables it on Linux. Manual rescans also walk the tree. Cached preview rows have no cleanup actions. Restart measurements never authorize cleanup. After a complete replacement scan of the same root, DevSweep drops manifest flags for Node installations that disappeared from the inventory. Unchanged scheduling hints and manifest flags are renewed after one day instead of being rewritten on every full scan.

## Cleanup receipts

Open **History** in the desktop or run `devsweep history --json`. The available-space chart follows the selected volume. Receipts cover all volumes and show the time, target, tool category, outcome and reason. History returns the latest 50 receipts plus up to 50 recent uncertain receipts, with duplicates removed. The 30-day retention limit still applies.

| State | What it means |
|---|---|
| Started | The journal entry was committed. A final result is still pending. |
| Completed | The tool succeeded and DevSweep verified the result. |
| Rejected or Cancelled | A check failed or cancellation arrived before dispatch. |
| Skipped | The item was left untouched after cancellation or an earlier failure. |
| Partial | The tool may have changed data. Execution, verification or final recording failed. |
| Uncertain | DevSweep found an unfinished receipt after acquiring the cleanup lock. The tool may have run or may still be running. |

A successful scan that records history or a history read reconciles unfinished receipts inside a database transaction. If the per-user cleanup lock is busy or unavailable, the records stay at **Started** until another check. Recovery preserves the original timestamp and measurements. It never runs a tool, changes the target, infers success from a missing path or restores deleted data. A failed final write can produce a live **Partial** result and an **Uncertain** receipt on the next check.

The per-item estimate excludes blocks credited only to a group of selected hard links. The observed change is the difference between available bytes on the target volume before preflight and after the tool returns. Other writes, open files and snapshots affect both readings. A negative change means the volume has less space available. Missing readings and unknown estimates appear as `null` in JSON. Docker engine sizes stay separate from host space.

DevSweep 0.11.0 stores estimates in `receipt_estimates` alongside the original seven-column `receipts` table. Older clients can still read and append receipts. Deleting a receipt during retention also deletes its estimate. Older records have no stored estimate.

## Uninstall behavior

Removing the DevSweep app or Debian package leaves per-user settings and history in place.

## Related

- [Upgrade from 0.3.0](../how-to/upgrade-from-0.3.0.md)
- [Troubleshoot DevSweep](../how-to/troubleshoot.md)
- [Release packages](packages.md)
