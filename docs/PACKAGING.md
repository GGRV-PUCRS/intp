# Packaging `intp` for distributions

This document is the playbook for getting `intp` from a tagged release
into a distribution's package repository. It is written from the
perspective of the upstream maintainer. If you are a distro packager
adopting `intp`, this is also the document that should answer your
questions about the project's packaging promises.

The big-picture roadmap (which distro, in what order, against which
gates) lives in [ROADMAP.md](ROADMAP.md). This document is the *how*.

---

## Project promises to packagers

We commit to:

- **Reproducible source releases.** Each tag produces a
  `intp-X.Y.Z.tar.gz` that builds identically from a clean checkout
  on any reasonable build host, for at least five years from the
  release date.
- **Stable build inputs.** No optional dependency surprises within a
  major version: if `1.0.0` builds against `libbpf ≥ 0.8`, every
  `1.x` release also does.
- **Conventional install layout.** `meson install` honours `--prefix`,
  `--libdir`, and the standard FHS paths. No "magic" install steps.
- **DEP-5 / SPDX-correct copyright** in the upstream tarball.
- **Manpages** at `share/man/man1/intp.1` and friends, for `intp`
  itself and any in-tree binary plugins.
- **A versioned `libintp` ABI** post-1.0, with `abidiff` gating in CI.
- **A maintained `MAINTAINERS` file** so packagers know who to ping.

We ask packagers to:

- Use the system `libbpf-dev`, `libmicrohttpd-dev`, etc. rather than
  vendoring; we have no out-of-tree forks of those.
- File any packaging quirks via the
  [distro-packaging issue template](../.github/ISSUE_TEMPLATE/distro-packaging.yml).
- Not ship `intp-plugin-*` packages for plugins we have not blessed in
  [PLUGINS.md](PLUGINS.md) under the same name; pick a vendor-prefixed
  name to avoid namespace collisions.

---

## Artefacts shipped per distro

The base build produces these artefacts (sub-packages where the distro
allows):

| Artefact                | Contents                                                        |
|-------------------------|-----------------------------------------------------------------|
| `intp`                  | The CLI binary and manpage. Depends on `libintp0`.              |
| `libintp0`              | The shared library `libintp.so.0`. Runtime-linkable.            |
| `libintp-dev`           | Public headers, `intp.pc`, static lib (if built).               |
| `intp-doc`              | The `docs/` tree as installed `share/doc/intp/`.                |
| `intp-plugin-gpu-nvml`  | NVIDIA GPU plugin (often a *contrib* / *non-free* repo).        |
| `intp-plugin-gpu-rocm`  | AMD GPU plugin.                                                 |
| `intp-plugin-gpu-zes`   | Intel GPU plugin.                                               |
| `intp-plugin-db-*`      | Database plugins (one sub-package per database).                |

A static-binary release (`intp-static-x86_64.tar.gz`) is attached to
each GitHub release as a fallback for users on distros where `intp`
hasn't landed yet. It is not the recommended distribution path.

---

## Debian (and Ubuntu)

### Source layout

`packaging/debian/` follows standard `debhelper`-13 conventions:

```
packaging/debian/
├── control                # source + binary stanzas
├── changelog              # Debian changelog (separate from upstream CHANGELOG.md)
├── copyright              # DEP-5, lists vendored deps if any
├── rules                  # dh-based, very short
├── README.source
├── source/                # format (3.0 quilt) and dpkg-source options
├── intp.install           # binary and manpage
├── libintp0.install
├── libintp-dev.install
├── intp-doc.docs
├── watch                  # tracks the signed tags
├── upstream/              # signing key and metadata
└── tests/                 # autopkgtest entries
```

`debian/rules` uses `dh $@ --buildsystem=meson`. No patches needed for
the upstream tarball — it builds straight. The example service in
`packaging/systemd/` is not installed; it ships, hardened, at 1.0.

`packaging/debian/` targets Debian unstable. The `lintian` workflow
builds it on trixie (amd64) and sid (amd64 and arm64), with the test
suite, and runs the autopkgtest commands on the installed packages. The
bpftrace plugin is still a stub, so it is not packaged.

### Build dependencies

`debian/control` `Build-Depends:` includes:

```
debhelper-compat (= 13),
meson,
ninja-build,
pkgconf,
clang,
bpftool,
libbpf-dev,
linux-bpf-dev [amd64 arm64 ppc64el riscv64 s390x],
libmicrohttpd-dev,
```

`linux-bpf-dev` has the kernel types the BPF objects compile against
([BUILDING.md](BUILDING.md#kernel-types-vmlinuxh)). On loong64 its header
holds only an `#error`, so intp ships the pure-C engine there
(`EBPF_ARCHES` in `debian/rules`). The 32-bit architectures are left out
because the code keeps byte rates in a `long`. The test suite passes on
all six, natively on amd64 and under qemu-user on the others; the BPF
objects were loaded on amd64 only.

Optional builds (`gpu-nvml`, `otel`, etc.) get their own
`Build-Depends:` lines under separate `Build-Profiles:` so they don't
gate the base build.

### Lintian

We aim for **zero errors** and minimal, justified warnings. The
acceptance bar for the personal PPA, mentors.debian.net, and the
NEW-queue review.

No override is in use. A tag gets one only if the maintainer is
confident it is wrong, with a comment explaining why.

### Debian upload

The first upload closes the ITP,
[Debian bug 1158791](https://bugs.debian.org/1158791). After the remote
gate passes and the tag is on `main`:

```bash
# source package for unstable, version as committed in debian/changelog
packaging/make-source-package.sh --series none --signed
# with the lintian of sid; older ones do not know the current Policy
lintian --profile debian -EvIL +pedantic ../intp_0.11.0-1_source.changes
dput mentors ../intp_0.11.0-1_source.changes
```

[mentors.debian.net](https://mentors.debian.net) holds the package for
review. Then file the Request For Sponsorship (RFS), a bug against
`sponsorship-requests`; the package page on mentors has the template. A
Debian Developer uploads the package to the archive.

A change to the packaging alone keeps the orig tarball: branch from the
tag, change only `packaging/debian/`, and build with that tarball in
`../`.

### Personal PPA workflow

**Frozen at 0.10.2.** Later versions go to Debian. An urgent fix for the
PPA is cut from the tag `v0.10.2`, whose `debian/` still has the
transitional `libintp1`, and follows this document as of that tag. The
rest of this section keeps the workflow in step with the current tree.

Human-gated: pushes, tags and uploads are performed by the maintainer,
never by automation. Two PPAs are in play:

| PPA | Purpose |
| --- | --- |
| `ppa:norohim/intp` | What users install. Receives only binaries copied from staging after they passed there. |
| `ppa:norohim/intp-staging` | Betas, release candidates and every first build of a release. Version numbers are checked per PPA, so candidates never burn a version in the main PPA. |

Both build amd64 and arm64. One orig tarball serves three series; each
series gets its own source upload, versioned with a `~ppaN~ubuntuYY.MM.1`
suffix that sorts below the eventual archive version:

| Kind | Git tag | Source version (noble) |
| --- | --- | --- |
| Final | `v0.10.0` | `0.10.0-1~ppa1~ubuntu24.04.1` |
| Release candidate | `v0.10.0-rc1` | `0.10.0~rc1-1~ppa1~ubuntu24.04.1` (staging only) |
| Beta (no RDT gate) | `v0.10.0-beta1` | `0.10.0~beta1-1~ppa1~ubuntu24.04.1` (staging only) |
| Packaging-only fix | none | `0.10.0-1~ppa2~ubuntu24.04.1` |
| Other series | none | `...~ubuntu22.04.1` (jammy), `...~ubuntu26.04.1` (resolute) |

```bash
# one-time: dpkg expects debian/ at the source root
ln -s packaging/debian debian

# binary build + lintian locally
dpkg-buildpackage -us -uc
lintian -EvIL +pedantic ../intp_0.10.0-1_amd64.changes

# source packages for jammy, noble and resolute from one orig tarball
# (after the remote gate passes and the tag is stamped on main)
packaging/make-source-package.sh --signed
dput ppa:norohim/intp-staging ../intp_0.10.0-1~ppa1~ubuntu*_source.changes
```

**Rehearsal before staging.** `packaging/check-series-build.sh SERIES`
reproduces a PPA build without Launchpad: it cuts that series' source
package from committed `HEAD` with `make-source-package.sh`, rebuilds it
from the `.dsc` with first-alternative Build-Depends resolution, installs
the binaries and runs the autopkgtest smoke commands. It installs
packages, so it only runs as root in a throwaway container of the
target series:

```bash
podman run --rm -v "$PWD":/src:ro ubuntu:24.04 \
    bash -c 'cd /src && packaging/check-series-build.sh noble'
```

The `ppa-rehearsal` workflow, started by hand, runs the same script for
all six series x architecture pairs. A green rehearsal does not replace
staging (the archive snapshot and builder differ), but it catches
series-specific dependency failures without burning a version.

Once all six builds (3 series x 2 architectures) succeed in staging and
pass the smoke test, copy the binaries to `ppa:norohim/intp` with
Launchpad's *Copy packages* (same series, no rebuild), so users get
exactly what was tested. Never copy a binary across series.

**Burned versions.** Launchpad never accepts a version, or an orig
tarball name with different content, twice. `0.1.0~placeholder-1` (two
failed builds, bad orig tarball), `0.1.0~placeholder2-1` and
`0.2.0~placeholder-1` are used forever in the main PPA. `0.9.0~rc1-1`
and `0.9.0-1` were gated but never uploaded; their tags are
upstream-only history.

**Tarball discipline.** Cut the orig tarball once per upstream version
with `make-source-package.sh`, attach it to the GitHub release with
`SHA256SUMS`, and fetch it from there for later series or rebuilds:
`git archive` output is not guaranteed byte-identical across git
versions.

**libintp1 → libintp0.** The 0.2.0 placeholder published the binary
package `libintp1` on noble, with the same library paths as
`libintp0`. `libintp0` (the right name for SONAME 0) carried
`Breaks`/`Replaces: libintp1 (<< 0.10.0~)` up to 0.10.2, so `apt install
intp` and `apt full-upgrade` swap them. `apt upgrade` removes no package,
so it keeps `intp` back at the placeholder (seen with 0.10.1 from the
main PPA on noble). Test that path in staging: install the placeholder, add
staging, `apt full-upgrade`.

In 0.10.2, the last PPA release, the source also builds `libintp1` as
an empty transitional package (`Section: oldlibs`) that depends on
`libintp0`. With it, `apt upgrade` upgrades the placeholder's `libintp1`
in place and installs `libintp0`, with no removal; `apt autoremove`
drops the transitional package afterwards. `apt-get upgrade` installs
no new package and still keeps `intp` and `libintp1` back. The package
also supersedes the placeholder's `libintp1` in the PPA index. If the
SONAME ever reaches 1, the real library takes the name back with a
higher version.

**Tagging.** Every `chore(release)` commit on `main` gets an annotated
`v<version>` tag at release time; pre-releases use `-rc1`-style
suffixes because `~` is illegal in git refnames (`debian/watch`
mangles the suffix back to `~rc1` for Debian ordering). The tags
`v0.1.0-placeholder2` and `v0.2.0-placeholder` mark PPA states;
`v0.9.0-rc1` and `v0.9.0` mark gated commits that were never
published. Sign release tags (`git tag -s`) with the release key
(SECURITY.md, "Verifying releases"), which also signs the PPA uploads
and the orig tarballs. `debian/watch` tracks the tags and verifies the
newest against `debian/upstream/signing-key.asc` (`pgpmode=gittag`), so
a tag signed with another key, or not signed, fails `uscan`.

**GitHub release.** `release.yml` fires on any `v*` tag and creates a
*draft* release: tags with a `-` suffix are marked as pre-releases,
the notes come from the tag's `CHANGELOG.md` section, and the assets
are the two binary tarballs and the `meson dist` source tarball, each
with a `.sha256`. Before publishing the draft:

```bash
# attach the orig tarball the source packages were built from (see
# "Tarball discipline") and detached signatures for the tarballs
gpg --armor --detach-sign ../intp_0.10.0.orig.tar.gz
gh release upload v0.10.0 ../intp_0.10.0.orig.tar.gz ../intp_0.10.0.orig.tar.gz.asc
gh release edit v0.10.0 --draft=false
```

Publishing the release, not creating the draft, makes Zenodo archive
it and mint a version DOI. A tag cannot carry its own DOI, so the
`doi` and `identifiers` of `CITATION.cff` and the version DOI in the
README's "Citation" section are updated after publication, in a
`docs:` commit on `main`.

For a tag pushed while the workflow was broken, rebuild the draft with
the current workflow: `gh workflow run release.yml -f tag=v0.10.0-beta1`.

Notes for the Launchpad build environment:

- noble has `linux-bpf-dev` only in its updates and security pockets,
  which PPA builds use by default.
- `jammy` (22.04) cannot build eBPF from its archive (libbpf 0.5 <
  0.8, no standalone `bpftool`, and Launchpad resolves only the first
  alternative of a Build-Depends entry). `make-source-package.sh`
  applies a jammy variant to its temporary `debian/` copy: no clang,
  bpftool, libbpf-dev or linux-bpf-dev, and an empty `EBPF_ARCHES`, so
  `-Dwith_ebpf=disabled`. The binary stays
  schema-compatible per ADR-0003.
- `noble` (24.04) has no real `bpftool` package: the name is virtual,
  provided by `linux-tools-common` and `linux-lowlatency-tools-common`,
  which carry at most the `/usr/sbin/bpftool` wrapper. The noble variant
  names `linux-tools-generic` alone, which installs a versioned
  `/usr/lib/linux-tools/<kver>/bpftool` that the meson probe finds.
  `packaging/debian/control` keeps `bpftool` first for Debian.

---

## Fedora / RHEL / CentOS Stream

### Source layout

`packaging/rpm/intp.spec` is a single-file spec.

```
%global meson_options -Dwith_tests=true -Dwith_examples=false

Name:           intp
Version:        0.1.0
Release:        1%{?dist}
Summary:        Linux interference profiler
License:        MIT
URL:            https://github.com/GGRV-PUCRS/intp
Source0:        %{url}/archive/v%{version}/intp-%{version}.tar.gz

BuildRequires:  meson ninja-build clang
BuildRequires:  libbpf-devel bpftool kernel-devel
BuildRequires:  elfutils-libelf-devel zlib-devel
BuildRequires:  libmicrohttpd-devel
...

%package        libs
Summary:        Shared library for %{name}

%package        devel
Summary:        Development files for %{name}
```

Sub-packages mirror the Debian split (`intp-libs`, `intp-devel`,
`intp-doc`, plus per-plugin sub-packages).

### COPR → official Fedora

1. Push the spec + tarball to a COPR project owned by the maintainer.
2. Once COPR builds clean for current Fedora and EPEL, file a
   [Fedora package review](https://docs.fedoraproject.org/en-US/packaging-guidelines/).
3. Address review feedback; on approval, the package enters Fedora
   rawhide and stable releases follow.

EPEL builds (RHEL/AlmaLinux/Rocky) are derived from the Fedora
package via the standard `fedpkg` workflow.

---

## Arch Linux

### Source layout

`packaging/arch/PKGBUILD` is the standard PKGBUILD.

```bash
pkgname=intp
pkgver=0.1.0
pkgrel=1
pkgdesc="Linux interference profiler"
arch=('x86_64' 'aarch64')
url='https://github.com/GGRV-PUCRS/intp'
license=('MIT')
depends=('libbpf' 'libelf' 'zlib' 'libmicrohttpd')
makedepends=('meson' 'ninja' 'clang' 'bpf' 'linux-headers')
source=("$url/archive/v$pkgver/$pkgname-$pkgver.tar.gz")
sha256sums=('SKIP')

build() {
    cd "$pkgname-$pkgver"
    meson setup build --buildtype=release --prefix=/usr
    meson compile -C build
}

check() {
    cd "$pkgname-$pkgver"
    meson test -C build
}

package() {
    cd "$pkgname-$pkgver"
    meson install -C build --destdir="$pkgdir"
    install -Dm644 LICENSE "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
```

### AUR → official `extra`

1. Submit `intp` to AUR.
2. After it has been on AUR with active users for a release cycle or
   two, request a Trusted User to adopt it into the `extra`
   repository. Some TU activity is unavoidable here; the
   [Arch packaging guidelines](https://wiki.archlinux.org/title/Arch_package_guidelines)
   are the binding spec.

---

## Alpine

`packaging/alpine/APKBUILD` follows Alpine conventions. Two
gotchas:

- **musl-clean:** any glibc-only call site (e.g. `strlcpy` was
  glibc-only until recently) breaks here first. CI runs an Alpine
  build to catch this.
- **No SystemTap:** confirm at the `APKBUILD` level that we never
  pull in stap-related deps even transitively.

Submit via the standard `aports` workflow.

---

## Nix / NixOS

`packaging/nix/default.nix` is a standard `mkDerivation`. A `flake.nix`
lands post-1.0. The hermetic nature of Nix builds is a forcing
function for build-determinism cleanups; we welcome bug reports here.

---

## Static-binary release

The release workflow builds, on Ubuntu 24.04 runners:

- `intp-<version>-x86_64-linux.tar.gz`
- `intp-<version>-aarch64-linux.tar.gz`

Each holds the `intp` binary with libintp linked in statically
(`-Dwith_static=true`); it still links dynamically against glibc,
libbpf, libelf, zlib and libmicrohttpd, so it runs on Ubuntu 24.04 or
a newer system with those libraries. A fully static or musl build is
not produced yet. The tarballs carry `.sha256` files, and the
maintainer adds `.asc` signatures before publishing the release (see
"GitHub release" above). They are *fallbacks*: users running them miss
out on distro-managed updates, so prefer the distro package whenever
possible.

---

## When the upstream version doesn't match the distro version

Distros do not always update at the same cadence. We commit to:

- Backporting *security fixes* to the previous LTS-compatible major
  version for the lifetime of the supported Debian / Ubuntu LTS.
- Clearly tagging which `intp` version corresponds to which kernel
  ABI assumptions in [`docs/ARCHITECTURE.md`](ARCHITECTURE.md) and
  [`docs/METRICS.md`](METRICS.md).
- Not requiring a kernel newer than what the distro itself ships in
  any given LTS.

If a distro's shipped `intp` is incompatible with a feature you need,
the static binary or building from source remains an option. The
project will not ship "newer than the distro's kernel" requirements
in a way that breaks the distro package.

---

## Reach goals (post-1.0)

- **Snap** package — for users who want auto-updating but live on
  older LTS releases.
- **Flatpak** — less obviously a fit for a tool that needs host
  capabilities, but the integration model with Flatpak's permission
  system is worth exploring.
- **Container image** — a minimal `intp:latest` for use as a
  Kubernetes DaemonSet image, mirroring the Helm chart in
  `integrations/k8s/`.

These are not on the critical path; they will land as PRs from
maintainers who care about a specific channel.
