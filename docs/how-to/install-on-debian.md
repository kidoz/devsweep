# Install on Debian

Install DevSweep on Debian 13 for ARM64 or x86-64.

## Prerequisites

- Debian 13 on ARM64 or x86-64.
- A package from a trusted source, checked with [Verify a downloaded package](verify-a-download.md).

## Install

1. Identify the matching package architecture, either `arm64` or `amd64`:

   ~~~sh
   dpkg --print-architecture
   ~~~

2. From a directory containing just one release, install the matching file:

   ~~~sh
   sudo apt install ./devsweep_*_"$(dpkg --print-architecture)".deb
   ~~~

3. Verify the installed files:

   ~~~sh
   dpkg -V devsweep
   ~~~

   A clean verification prints no differences.

4. Run the application as your regular user:

   ~~~sh
   devsweep scan "$HOME/Projects"
   ~~~

Launch DevSweep from a Wayland session or run `devsweep-desktop`. The CLI works without a display.

## Related

- [Release packages](../reference/packages.md)
- [Upgrade from 0.3.0](upgrade-from-0.3.0.md)
- [Troubleshoot DevSweep](troubleshoot.md)
