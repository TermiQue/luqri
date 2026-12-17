# Automatic update specification

[简体中文](auto-update.md) · **English**

[Overview](../README.en.md) · [Example manifest](latest.example.json) · [Release guidelines](../AGENTS.en.md)

## Architecture

- GitHub Releases is the sole source of stable updates. The `release` branch and latest stable tag must point to the same commit. Prereleases must leave both Latest and `release` unchanged.
- The existing background process checks for updates, downloads packages, and verifies them. The window process displays status and sends user actions over the existing IPC channel. Updates must require no additional background process, separate service, or third-party runtime.
- Both platforms share one release version and one manifest. Only these three packages qualify for updates. Standalone Windows executables are excluded.

| Platform | App architecture | Package |
| --- | --- | --- |
| macOS | arm64 | `Luqri-{version}-macOS-arm64.dmg` |
| Windows | x64 | `Luqri-{version}-Setup-Windows-x64.exe` |
| Windows | arm64 | `Luqri-{version}-Setup-Windows-arm64.exe` |

The filename component `{version}` must match the manifest’s `version` exactly, without the tag prefix `v`.

## latest.json

The manifest must use UTF-8 without a BOM and must not exceed 256 KiB. The root JSON object contains exactly these three required fields.

| Field | Type | Requirement |
| --- | --- | --- |
| `schemaVersion` | Integer | Only `2` is accepted. |
| `version` | String | Stable `major.minor.patch` version. Each component is a decimal integer from 0 to 4294967295 with no leading zeros. Exclude the `v` prefix, prerelease identifiers, and build metadata. |
| `packages` | Object | All three complete filenames above, with the version substituted, are required as case-sensitive keys. |

Each package object contains exactly two required fields. Both describe the final published file after any signing and notarization.

| Field | Type | Requirement |
| --- | --- | --- |
| `size` | Positive integer | Exact file size in bytes. |
| `sha256` | String | SHA-256 digest in 64 lowercase hexadecimal characters without a prefix. |

Duplicate keys, extra fields, download URLs, and installation commands are prohibited. The [example manifest](latest.example.json) uses versioned names with the actual sizes and digests of the 1.0.4 packages. The [published v1.0.4 manifest](https://github.com/TermiQue/luqri/releases/download/v1.0.4/latest.json) uses fixed names. The 1.0.4 clients cannot read versioned keys.

## Releases

Each stable release must use the tag `v{version}` and contain exactly four assets, consisting of `latest.json` and the three versioned packages. The tag, manifest, and packages must agree on the version. Published assets must never be replaced in place.

The repository base URL is `https://github.com/TermiQue/luqri`. All requests and redirects must use HTTPS.

| Purpose | Path relative to the repository |
| --- | --- |
| Latest manifest | `/releases/latest/download/latest.json` |
| Release notes | `/releases/tag/v{version}` |
| Package | `/releases/download/v{version}/{filename}` |
| Manual download | `/releases/latest` |

## Client behavior

1. Enable automatic checks by default. Check about eight seconds after launch and every six hours thereafter. Settings → About must offer a toggle and a manual check that remains available when automatic checks are off.
2. Background checks fetch only the manifest. Compare major, minor, and patch numerically in that order. Offer only newer releases. Never downgrade automatically.
3. After confirmation, select the package matching the app’s build architecture. Keep the version, filename, size, and digest fixed for the entire update, even if Latest changes. Allow only one update at a time.
4. Show progress and allow cancellation. Open a package only after both size and SHA-256 match. Retain system security checks.
5. On macOS, open the verified DMG for the user to replace the app. On Windows, start the matching installer for an in-place upgrade. Exit the old process only once Setup has started successfully. Restart the app after installation.
6. Preserve preferences, shortcuts, and credentials. Report success only after verifying the running version on relaunch.
7. Stop on an invalid manifest, unsupported architecture, network error, or failed verification. Never execute a package in these cases. After cancellation or failure, remove temporary files, preserve the current app, and offer retry and manual download options. Checks must never block translation or OCR.
