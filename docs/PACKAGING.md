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
| `intp-doc`              | The user and design documents, in `share/doc/intp/`.            |

Later plugins get one package each, `intp-plugin-<name>`, so that their
dependencies stay out of the base package. There is none yet.

A tarball with the binary is attached to each GitHub release, as a
fallback for users on distros where `intp` hasn't landed yet (see
[Static-binary release](#static-binary-release)). It is not the
recommended distribution path.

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

`-Dwith_otel` needs libcurl and stays off in the package.

### Lintian

We aim for **zero errors** and minimal, justified warnings. The
acceptance bar for the personal PPA, mentors.debian.net, and the
NEW-queue review.

No override is in use. A tag gets one only if the maintainer is
confident it is wrong, with a comment explaining why.

### Debian upload

The first upload closes the ITP,
[Debian bug 1158791](https://bugs.debian.org/1158791), and is meant for
`experimental`. After the remote gate passes and the tag is on `main`:

```bash
# source package for the suite and version committed in debian/changelog
packaging/make-source-package.sh --series none --signed
# with the lintian of sid; older ones do not know the current Policy
lintian --profile debian -EvIL +pedantic ../intp_0.13.0-1_source.changes
dput mentors ../intp_0.13.0-1_source.changes
```

[mentors.debian.net](https://mentors.debian.net) holds the package for
review. Then file the Request For Sponsorship (RFS), a bug against
`sponsorship-requests`; the package page on mentors has the template. A
Debian Developer uploads the package to the archive.

A change to the packaging alone keeps the orig tarball: branch from the
tag, change only `packaging/debian/`, and build with that tarball in
`../`.

### Personal PPA workflow

The PPA follows the releases, with the tag and the orig tarball that go to
Debian. Only 0.11.0 was left out: the PPA goes from 0.10.2 to 0.12.0.

Human-gated: no push, tag or upload happens without the maintainer's
approval, and no CI workflow uploads to a PPA or to Debian. Two PPAs are
in play:

| PPA | Purpose |
| --- | --- |
| `ppa:norohim/intp` | What users install. Receives the final releases, built there. |
| `ppa:norohim/intp-staging` | Betas and release candidates. Version numbers are checked per PPA, so candidates never burn a version in the main PPA. |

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
lintian --profile debian -EvIL +pedantic ../intp_*_amd64.changes

# source packages for jammy, noble and resolute from one orig tarball
# (after the remote gate and the rehearsal below pass and the tag is
# stamped on main)
packaging/make-source-package.sh --signed
dput ppa:norohim/intp ../intp_0.13.0-1~ppa1~ubuntu*_source.changes
```

**Rehearsal before the upload.** `packaging/check-series-build.sh SERIES`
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
all six series x architecture pairs. A build can still fail on Launchpad
after a green rehearsal (the archive snapshot and builder differ), but the
rehearsal catches series-specific dependency failures without burning a
version.

**A final release goes straight to `ppa:norohim/intp`**, after the RDT gate
(`tests/regression/run-remote-gate.sh`) and the rehearsal. 0.10.0 to 0.10.2
were built in staging first and their binaries copied to the main PPA.

- Before the upload, test the upgrade. Install the last version from the PPA
  in a container of each series, and then the packages of the rehearsal (from
  `INTP_CHECK_OUTDIR`, or the artifacts of the workflow). Once the new version
  is published, the PPA no longer offers the old one.
- A build that fails in the main PPA publishes nothing, so the users of that
  series and architecture keep the version that they have. Correct the
  packaging and upload it as the next `~ppaN`, which
  `make-source-package.sh --signed --ppa-rev N` makes.
- When all six builds (3 series x 2 architectures) are published, install
  intp from the PPA in a clean container of each series.

**Burned versions.** Launchpad never accepts a version, or an orig
tarball name with different content, twice. `0.1.0~placeholder-1` (two
failed builds, bad orig tarball), `0.1.0~placeholder2-1` and
`0.2.0~placeholder-1` are used forever in the main PPA. `0.9.0~rc1-1`
and `0.9.0-1` were gated but never uploaded; their tags are
upstream-only history.

**Tarball discipline.** Cut the orig tarball once per upstream version
with `make-source-package.sh`, attach it to the GitHub release with its
signature (`.asc`), and fetch it from there for later series or rebuilds:
`git archive` output is not guaranteed byte-identical across git
versions.

**libintp1 → libintp0.** The 0.2.0 placeholder published the binary
package `libintp1` on noble, with the same library paths as
`libintp0`, the right name for SONAME 0. `make-source-package.sh` gives
`libintp0` the fields `Breaks` and `Replaces: libintp1 (<< 0.10.0~)` in the
copies for the PPA only, since Debian never had that package. So `apt
install intp` and `apt full-upgrade` swap the two. `apt upgrade` removes no
package, so it keeps `intp` back at the placeholder (seen with 0.10.1 from
the main PPA on noble).

0.10.2 has two more binary packages that later versions do not build:
`libintp1`, empty by then, and `intp-plugin-bpftrace`. Each depends on
`libintp0` of exactly that version. Where one of them is installed,
`apt upgrade` keeps `intp` at 0.10.2, and `apt install intp` removes it and
upgrades. A package that the new source does not build stays in the index of
a PPA, so 0.10.2 was deleted from the main PPA once 0.12.0 was published. If
the SONAME ever reaches 1, the real library takes the name `libintp1` back
with a higher version.

Test the upgrade from these two as well: from 0.10.2 with all of its packages,
and from the placeholder. Keep the `.deb` files of both: staging has 0.10.2
only until the next beta goes there, no PPA has the placeholder in its index
any more, and Launchpad deletes the files some weeks after a version leaves a
PPA.

**Tagging.** Every release gets an annotated `v<version>` tag on `main`, on
the merge commit of its pull request, since fixes can follow its
`chore(release)` commit. Pre-releases use `-rc1`-style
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
`identifiers` of `CITATION.cff` and the version DOI in the README's
"Citation" section are updated after publication, in a `docs:` commit on
`main`. The top-level `doi` is the concept DOI and does not change.

For a tag pushed while the workflow was broken, rebuild the draft with
the current workflow: `gh workflow run release.yml -f tag=v0.10.0-beta1`.

Notes for the Launchpad build environment:

- noble has `linux-bpf-dev` only in its updates and security pockets,
  which PPA builds use by default.
- `jammy` (22.04) cannot build eBPF from its archive (libbpf 0.5 <
  0.8, no standalone `bpftool`). `make-source-package.sh`
  applies a jammy variant to its temporary `debian/` copy: no clang,
  bpftool, libbpf-dev or linux-bpf-dev, and an empty `EBPF_ARCHES`, so
  `-Dwith_ebpf=disabled`. The binary stays
  schema-compatible per ADR-0003.
- `noble` (24.04) has no real `bpftool` package: the name is virtual,
  provided by `linux-tools-common` and `linux-lowlatency-tools-common`,
  which carry at most the `/usr/sbin/bpftool` wrapper. The noble variant
  names `linux-tools-generic` alone, which installs a versioned
  `/usr/lib/linux-tools/<kver>/bpftool` that the meson probe finds.
  `packaging/debian/control` names `bpftool`, a real package in Debian.

---

## Fedora / RHEL / CentOS Stream

### Source layout

Not written yet. The plan is a single-file spec, `packaging/rpm/intp.spec`,
along these lines:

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

Not written yet. The plan is a standard `packaging/arch/PKGBUILD`, along
these lines:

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

Not written yet. `packaging/alpine/APKBUILD` is to follow Alpine
conventions. Two gotchas:

- **musl-clean:** any glibc-only call site (e.g. `strlcpy` was
  glibc-only until recently) breaks here first. CI runs an Alpine
  build to catch this.
- **No SystemTap:** confirm at the `APKBUILD` level that we never
  pull in stap-related deps even transitively.

Submit via the standard `aports` workflow.

---

## Nix / NixOS

Not written yet. The plan is a standard `mkDerivation` in
`packaging/nix/default.nix`, and a `flake.nix` after 1.0. The hermetic
nature of Nix builds is a forcing function for build-determinism
cleanups; we welcome bug reports here.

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

- Backporting *security fixes*, as small patches, to the version in each
  supported Debian release that contains `intp` (see
  [SECURITY.md](../SECURITY.md#supported-versions)).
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
  Kubernetes DaemonSet image.

These are not on the critical path; they will land as PRs from
maintainers who care about a specific channel.
