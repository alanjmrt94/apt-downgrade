# apt-downgrade

<small>by [alanjmrt94](https://github.com/alanjmrt94) · Launchpad: [~alanjmrt94](https://launchpad.net/~alanjmrt94) · PPA: [ubuntu-tools](https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools) · umbrella: [ubuntu-tools](https://github.com/alanjmrt94/ubuntu-tools) · <a href="README-es.md">Leer en Español</a></small>

[![CI](https://github.com/alanjmrt94/apt-downgrade/actions/workflows/ci.yml/badge.svg)](https://github.com/alanjmrt94/apt-downgrade/actions/workflows/ci.yml)

Command-line tool to downgrade packages on Ubuntu/Debian.

- **package** (default): match exact `--current` → `--downgrade` (supports `--map` / multiple pairs).
- **phasing**: roll back packages currently on a phased update.
- **release** (experimental): plan a move toward an older Ubuntu series.
- **proposed**: roll back packages installed from `*-proposed` or nightly pockets.

**Version:** 1.5.5-beta — phasing, proposed/nightly rollback, experimental release, stonking, completions, sanitization CI. This is a beta: apply on a disposable system first.

## Usage

```bash
# Help
apt-downgrade --help

# Package mode — simulate (no sudo)
apt-downgrade --current <current_version> --downgrade <target_version> --dry-run

# Several version pairs in one run
apt-downgrade --map 1.2.3-1=1.0.0-1 --map 9.0=8.0 --dry-run

# Machine-readable plan (implies dry-run; includes schema_version)
apt-downgrade --current <current_version> --downgrade <target_version> --json

# Phasing — packages on (phased N%)
apt-downgrade phasing --dry-run
apt-downgrade phasing --show-pending --dry-run
apt-downgrade phasing --include 'nvidia-*' --dry-run

# Release — EXPERIMENTAL; default is dry-run
apt-downgrade release --list-targets
apt-downgrade release --to noble --dry-run --write-plan /tmp/plan.sh

# Proposed / nightly — roll back to the series stable version
apt-downgrade proposed --dry-run
apt-downgrade proposed --json

# Apply package downgrade (sudo only to install)
sudo apt-downgrade --current <current_version> --downgrade <target_version> --yes
```

Localized man page example: `man -L es 1 apt-downgrade`.

### Flow (package mode)

1. Lists packages with `apt list --installed` (no root required).
2. Filters packages that match `--current` exactly (or each `--map` pair).
3. Shows a summary and the `apt install --allow-downgrades ...` command.
4. With `--dry-run` / `--json`, exits without changes.
5. Installing requires root; if privileges are missing, it fails before asking.
6. Otherwise asks for confirmation (`y/N`) unless `--yes` is used. `--yes` also passes `-y` to apt.

Package, **phasing** and **proposed** apply after confirmation. **release** stays
in dry-run unless `--apply` is given. If `--apply` and `--dry-run` are both
present, dry-run wins.

### Release warnings

`release` can break Ubuntu (glibc, kernel, Mesa, boot). It stays in dry-run unless
you pass `--apply` **and** `--i-understand-this-can-break-ubuntu` (plus root).
Essential packages are not auto-removed unless `--allow-essential-changes`.
The planner probes package availability with isolated apt lists of the **target**
suite, not the current series. Apply aborts if that probe finds no packages.
Identity rewrite is skipped if apply fails. `--restore-sources` keeps the Ubuntu
`/etc/os-release` symlink and restores the target file content. Restore also
requires `--yes` and `--i-understand-this-can-break-ubuntu`. The isolated probe
uses HTTPS against the matching Ubuntu archive host (`archive` or `ports`).

## Local development

### Requirements

```bash
sudo apt update
sudo apt install build-essential debhelper curl
# To sign and upload to the PPA:
sudo apt install devscripts dput
```

### Build, test, install

```bash
make build          # binary in build/apt-downgrade
make test           # fixture tests (does not modify the system)
./scripts/ci-check-metadata.sh
./scripts/ci-check-sanitized-docs.sh
make install        # install to /usr/bin (use DESTDIR=... for staging)
make uninstall
make package        # creates dist/apt-downgrade_1.5.5-2~beta1_<arch>.deb
make deb            # debhelper binary package → dist/
make deb-src        # source package → dist/
make sign           # sign the .changes in dist/

```

Artifacts (`.deb`, `.changes`, `.buildinfo`, `.dsc`, …) go under `dist/` (gitignored).

Local-only helpers (gitignored; not pushed): `scripts/build-deb.sh`,
`scripts/ppa-release-series.sh`, `tests/test-language.sh`,
`tests/run-phasing-test.sh`, `fix-downgrades.sh`, `tests/vm/`, and
`tests/docker/`. Keep them on your machine for manual checks;
CI uses `make test`, `scripts/ci-check-metadata.sh`, and
`scripts/ci-check-sanitized-docs.sh`.

### CI (GitHub Actions)

On pushes/PRs to `main` that change code, packaging, tests, or CI.
Markdown-only changes (`**.md`) do not start this workflow.

1. **Lint & metadata** — `shellcheck`, `bash -n`, VERSION/changelog/LICENSE consistency, sanitized docs  
2. **Build/test** — `gcc`/`clang` × Ubuntu 22.04/24.04 with `-Werror`, tests and real dry-run  
3. **Build/test (arm64)** — same tests on `ubuntu-24.04-arm`, plus a host-arch `.deb`  
4. **Package & lintian** — `make package`, `debhelper` build, source package, artifacts  
5. **Distro matrix** — containers `focal`…`stonking`: build, test, `.deb`, and `~series1` source  

It does **not** upload to the PPA (use `make ppa-series-upload` locally with your GPG key).

Install the local `.deb` (only if you want):

```bash
sudo dpkg -i dist/apt-downgrade_1.5.5-2~beta1_amd64.deb
```

### Language

Follows the system locale (`LANGUAGE` → `LC_ALL` → `LC_MESSAGES` → `LANG`).
Unsupported locales fall back to **English**.

Force a language:

```bash
APT_DOWNGRADE_LANG=es apt-downgrade --help
APT_DOWNGRADE_LANG=pt_BR apt-downgrade --help
APT_DOWNGRADE_LANG=zh_TW apt-downgrade --help
```

Supported: `en` (default), `es`, `pt`, `pt_BR`, `fr`, `de`, `it`, `ru`,
`zh_CN`, `zh_TW`, `ja`, `ko`, `ar`, `hi`, `nl`, `pl`, `tr`, `gl`, `ca`, `eu`.

### Test environment variables

Test overrides are honoured only when `APT_DOWNGRADE_ALLOW_HOOKS=1`.
`APT_DOWNGRADE_LIST_CMD` overrides the installed-package listing command (default
`apt list --installed`). Tests use `cat` on a fixture. Hooks are split on
whitespace and executed with `execve`; shell metacharacters are rejected.
`APT_DOWNGRADE_OS_RELEASE` and `APT_DOWNGRADE_SOURCES_DIR` follow the same gate.
Production commands (`apt`, `apt-get`, `dpkg`, `curl`) also run without a shell.
`curl` is recommended at runtime for the release mirror check.

## Layout

```
apt-downgrade/
├── src/
│   ├── main.c / apt_util.c / phasing.c / proposed.c / release.c / mode_msgs.c / i18n.*
├── completions/        # bash + zsh
├── tests/
│   ├── fixtures/…                     # CI (list, policy, sources, probes)
│   └── run_tests.sh                   # CI
├── debian/
│   ├── control
│   ├── rules
│   ├── changelog
│   ├── compat          # 12 (Ubuntu 20.04+)
│   ├── copyright
│   └── source/…        # format + options (PPA tar excludes)
├── man/                # en + localized man1 pages (es, pt, ja, …)
├── scripts/
│   ├── ci-check-metadata.sh           # CI
│   └── ci-check-sanitized-docs.sh     # CI (ppa-release-series.sh is local-only)
├── .github/workflows/ci.yml           # GitHub Actions (not in PPA tarball)
├── Makefile
├── LICENSE
├── README.md           # English
└── README-es.md        # Español
```

PPA source tarball excludes `.github/`, `.cursor/`, `dist/`, `build/`, `scripts/`,
and `tests/` (see `debian/source/options`).

## Ubuntu 20.04–26.x compatibility

| Ubuntu | Series | PPA upload | Build / CI / local `.deb` |
|--------|--------|------------|---------------------------|
| 20.04 LTS | `focal` | yes | yes |
| 22.04 LTS | `jammy` | yes | yes |
| 24.04 LTS | `noble` | yes | yes |
| 25.04 | `plucky` | **no** (obsolete on Launchpad) | yes |
| 25.10 | `questing` | **no** (obsolete on Launchpad) | yes |
| 26.04 LTS | `resolute` | yes | yes |
| 26.10 | `stonking` | yes | yes |

On 25.04 / 25.10 the PPA has **no** series: install a `.deb` built locally/CI, or use
the nearest published series (`noble` / `resolute`) if appropriate.

- `Build-Depends: debhelper-compat (= 13)` by default; the Focal source uses `debhelper-compat (= 12)`.
- PPA publishes `1.5.5-2~beta1~SERIES1` (e.g. `1.5.5-2~beta1~jammy1`) for uploadable series only.
- Target PPA architectures: `amd64` and `arm64`. `make package` names the `.deb` after the host arch.
- Man pages keep `@DISPLAY_VERSION@` in git; `make package` / `debhelper` stamp `DISPLAY_VERSION` from the Makefile.

### Shell completions

```bash
# bash
source completions/apt-downgrade.bash
# zsh
source completions/apt-downgrade.zsh
```

### JSON plan schema (stable fields)

All modes emit `"schema_version": 1` and `"mode"` (`package` | `phasing` | `proposed` | `release`).
Package mode includes `current`/`downgrade` (single pair) plus `maps` and `packages`.
Phasing adds `pending` when relevant. Proposed lists packages whose installed
version comes from `*-proposed` or nightly. Release includes `from`, `to`,
`third_party_sources`, and per-package `action` (`pin` | `remove` | `blocked`).

## PPA: Ubuntu Tools

PPA: **[ppa:alanjmrt94/ubuntu-tools](https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools)**

- Maintainer: `alanjmrt94 <alanjmartinez94@gmail.com>`
- GPG signing key: `5077A813F9AE818752168EA173140C59FF3EBE5D`
- Optional env file: `export SHARED_KEYS=/path/to/_shared-keys`  
  (loads `launchpad/ubuntu-tools.env` if present; no absolute paths in the repo)

### Publish to all series (recommended)

Requires the local helper `scripts/ppa-release-series.sh` (gitignored).

```bash
sudo apt install devscripts dput
export SHARED_KEYS=/path/to/_shared-keys   # optional

# Build + sign for focal jammy noble resolute stonking
make ppa-series

# Sign and upload everything to the PPA
make ppa-series-upload
```

Subset:

```bash
SERIES="jammy noble resolute" make ppa-series-upload
```

### Publish only the changelog series (e.g. resolute)

```bash
make deb-src
make sign
make upload
# or: make ppa-release
```

Track builds at:  
https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools

Install:

```bash
sudo add-apt-repository ppa:alanjmrt94/ubuntu-tools
sudo apt update
sudo apt install apt-downgrade
```

### Update

Bump `VERSION` / `DEB_VERSION` in the `Makefile` (and align `debian/changelog`
and the test that checks `--help`). Man pages take the version from the
Makefile at build time. Then `make ppa-series-upload`. A beta uses
`DEB_VERSION=1~beta1` so a later `1.5.5-1` sorts newer.

## What is tested

`make test` and GitHub Actions use fixtures and dry-run. They **never** downgrade
the maintainer host. An optional local Docker matrix (disposable Ubuntu
containers, not CI) applied real package and proposed downgrades on
**1.5.5-beta** for `focal` through `stonking` (2026-12-30).

| Area | Status |
| --- | --- |
| Unit / fixture tests (`make test`) | Tested in CI |
| Distro matrix in CI (build, fixture tests, `.deb`) | Tested in CI (`focal`…`stonking`) |
| Package mode: dry-run, JSON, `--map`, globs, apply | Tested in the local Docker matrix (real archive packages) |
| Proposed / nightly rollback apply | Tested in the local Docker matrix |
| Phasing dry-run / JSON / `--show-pending` / `--hold-phased` | Commands tested; those images had **no** `(phased N%)` candidates |
| Release: `--list-targets`, dry-run, JSON, `--write-plan` | Tested in the local Docker matrix |
| Release **apply** (series change) | **Experimental / risky** — not run in that matrix; disposable system only |
| Completions | Shipped; not re-checked in the Docker matrix |
| `phasing --hold-phased` apply | Dry-run only in the matrix |
| VM upgrade/downgrade (26.04 ↔ 26.10) | **Untested** |
| Full distro conversion, automatic rollback after a failed release apply, rebuilding third-party PPAs | Out of scope / untested |

## Notes

- Automated tests **never** perform a real downgrade.
- Do not run `make upload` / `dput` until the `.changes` file is signed.

## Donations

If this tool helps you, you can support the work here:

[https://cafecito.app/alanjmrt94](https://cafecito.app/alanjmrt94)
