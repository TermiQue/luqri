# Contribution guidelines

[简体中文](AGENTS.md) · **English**

Luqri is a lightweight native utility for the macOS menu bar and Windows system tray. It translates selections, extracts text from screenshots, and translates captured text. Keep the app small, native, and focused on these tasks.

## Repository layout

```text
.gitignore
.git/
README.md
AGENTS.md
LICENSE
docs/
macOS/
Windows/
video/
README.assets/
```

## Contributions

- Commit messages follow `<type in English>: <description in Chinese>`.
- Develop platform code only for the operating system you are running.
- Keep each commit focused on one change.

## Packaging

Use `Luqri-{version}[-Setup]-{os}-{architecture}.{extension}`. Build one macOS arm64 DMG, standalone Windows executables for arm64 and x64, and Windows Setup installers for both architectures.

## Branches and merges

The primary branch is `main`. Each stable release must update `release` to the latest stable revision. Do not develop directly on either branch.

Use `{platform}-{type}-{description}` for development branches, such as `windows-fixed-something` or `mac-docs-something`. Submit changes through a pull request to the main repository.

## Pull request template

```markdown
## Background and goals
<!-- Summarize the problem or requested change. -->
- Related issue or request: Closes #123

## Changes
<!-- Group changes by feature or module. -->
- Added ...
- Changed ...
- Removed ...

## Change type
- [ ] feat — New feature
- [ ] fix — Bug fix
- [ ] refactor — Code restructuring without behavior changes
- [ ] perf — Performance improvement
- [ ] docs — Documentation only
- [ ] chore — Build, dependency, or tooling changes
- [ ] BREAKING CHANGE — Incompatible change
```

## Releases

Release assets consist of `latest.json`, the macOS DMG, and both Windows Setup installers.

```markdown
| Platform | Installer |
| --- | --- |
| macOS-arm64 | Link |
| Windows-x64 | Link |
| Windows-arm64 | Link |

## New features
- Added ...

## Bug fixes
- Fixed ...

## Other changes
- Improved ...
```

## Related documents

- [Project overview](README.en.md)
- [License](LICENSE)
- [Alibaba Cloud configuration](docs/aliyun.en.md)
- [Volcengine configuration](docs/volcengine.en.md)
- [Automatic update specification](docs/auto-update.en.md)
- [macOS requirements](macOS/README.en.md)
- [Windows requirements](Windows/README.en.md)
