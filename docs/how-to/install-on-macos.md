# Install on macOS

Install DevSweep on an Apple silicon Mac running macOS 26 or newer.

## Prerequisites

- Apple silicon and macOS 26 or newer.
- A package from a trusted source, checked with [Verify a downloaded package](verify-a-download.md).

## Install

1. Extract the ZIP.
2. Move `DevSweep.app` from the `DevSweep` folder into Applications.
3. Launch the app and enter the absolute path to a project folder.

The CLI is inside the app bundle:

~~~sh
/Applications/DevSweep.app/Contents/MacOS/devsweep scan "$HOME/Projects"
~~~

## If macOS blocks launch

The local build is ad-hoc signed. Verify the package source. You can build from reviewed source using the [build instructions](../../README.md#build-and-verify). Leave Gatekeeper enabled.

## Related

- [Release packages](../reference/packages.md)
- [Upgrade from 0.3.0](upgrade-from-0.3.0.md)
- [Troubleshoot DevSweep](troubleshoot.md)
