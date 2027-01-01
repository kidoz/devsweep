# Prepare a release

Use the GitHub Actions run for the commit you intend to release. The preparation tool downloads the tested packages from `kidoz/devsweep`. It never pushes a tag or publishes a release.

## Verify the candidate

Use Python 3.9 or newer, Git, `ar` and an authenticated GitHub CLI. Check out the exact commit from a successful push or manual DevSweep run on `main`. Keep `meson.build` and `CHANGELOG.md` unchanged. Set `RUN_ID` to the numeric run ID and choose a new directory.

~~~sh
gh run list --workflow ci.yml --branch main --commit "$(git rev-parse HEAD)"
python3 packaging/prepare.py "$RUN_ID" out/candidate --tag
python3 packaging/release.py verify out/candidate
~~~

The tool checks the workflow, commit, GitHub artifact digest, five expected files, package metadata, checksums and release notes. The original CI ZIP is ad-hoc signed. Use it for testing. Inspect the extracted application and run the packaged CLI checks described in the [README](../../README.md#verification-coverage).

The optional `--tag` creates an annotated local `v<version>` tag on that commit. An existing local tag must point to the same commit. A matching remote tag blocks tagging and draft creation. Omit `--tag` to download and verify only.

## Sign the macOS package

Use a Mac with a Developer ID Application certificate and its private key in Keychain. Use a stored `notarytool` Keychain profile. Keep credentials out of the repository and the command line. Set `IDENTITY` to the full identity name beginning with `Developer ID Application: ` and `PROFILE` to the profile name.

~~~sh
python3 packaging/prepare.py "$RUN_ID" out/signed \
  --identity "$IDENTITY" --notary-profile "$PROFILE"
python3 packaging/release.py verify out/signed
~~~

This command downloads the verified CI set again, signs the library, CLI and application with the hardened runtime and timestamps, and submits the app to Apple. On acceptance it staples the ticket and checks the final extracted app with `codesign`, `stapler` and Gatekeeper. The tool regenerates checksums for the new ZIP and unchanged Debian packages. Use the manifest from the same directory as the packages.

If Apple rejects the submission, inspect the reported submission ID with `xcrun notarytool log "$SUBMISSION_ID" --keychain-profile "$PROFILE"`. Resolve the issue before retrying.

## Prepare a GitHub draft

To upload an unpublished draft in the same signing run, add `--draft` to the signing command. Use a fresh output directory. This requires repository write access. The draft targets the full CI commit with the pending version tag, uses the verified notes as its body and attaches the three packages and `SHA256SUMS`.

If the GitHub upload fails, check for a partial draft before retrying. Review the commit, assets, final checksums and installation behavior on each platform before a separate publication decision.
