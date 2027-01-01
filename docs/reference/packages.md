# Release packages

Local DevSweep releases provide one macOS archive and two Debian packages, with a `SHA256SUMS` manifest covering all three packages.

## Supported targets

| Platform | Architecture | Package | Requirement |
|---|---|---|---|
| macOS | Apple silicon | `devsweep-<version>-macos-arm64.zip` | macOS 26 or newer |
| Debian | ARM64 | `devsweep_<version>_arm64.deb` | Debian 13 |
| Debian | x86-64 | `devsweep_<version>_amd64.deb` | Debian 13 |

## Installed locations

| Platform | Component | Location |
|---|---|---|
| macOS | Desktop application | `/Applications/DevSweep.app` |
| macOS | CLI | `/Applications/DevSweep.app/Contents/MacOS/devsweep` |
| Debian | CLI | `/usr/bin/devsweep` |
| Debian | Desktop application | `/usr/bin/devsweep-desktop` or the desktop application menu |
| Debian | Documentation | `/usr/share/doc/devsweep/` |

The macOS ZIP contains a `DevSweep` folder with `DevSweep.app`. Keep the bundled NodalKit library with the matching executable.

## Signing and verification

- Local macOS builds are ad-hoc signed.
- `SHA256SUMS` lists all three release packages.
- A matching SHA-256 digest checks file integrity but cannot authenticate the publisher.

See [Verify a downloaded package](../how-to/verify-a-download.md) for the verification commands.

## Related

- [Install on macOS](../how-to/install-on-macos.md)
- [Install on Debian](../how-to/install-on-debian.md)
- [Local state](local-state.md)
