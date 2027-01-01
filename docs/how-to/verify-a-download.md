# Verify a downloaded package

Check that a downloaded DevSweep package matches its published digest before you install or run it.

## Prerequisites

- Download packages only from a trusted source.
- To check a full release, keep all three packages and the matching `SHA256SUMS` file in one directory.
- To check a single package, keep the package and its line from `SHA256SUMS`.

## Verify all three packages

Run one of these commands from the directory that contains the packages and `SHA256SUMS`.

On macOS:

~~~sh
shasum -a 256 -c SHA256SUMS
~~~

On Debian:

~~~sh
sha256sum -c SHA256SUMS
~~~

Each package should print `OK`.

## Verify a single package

Compute the package's SHA-256 digest and compare it with its line in `SHA256SUMS`.

A matching digest checks file integrity. It cannot authenticate the publisher.

## Related

- [Release packages](../reference/packages.md)
- [Install on macOS](install-on-macos.md)
- [Install on Debian](install-on-debian.md)
