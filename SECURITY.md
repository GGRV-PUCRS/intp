# Security policy

`intp` reads from kernel interfaces, opens `perf_event` file descriptors,
and (when built with eBPF) loads programs that the kernel verifier
runs in privileged context. Bugs in this code can have outsized
consequences. We treat security reports accordingly.

---

## Reporting a vulnerability

**Please do not open a public issue for security problems.** Instead,
use one of the private channels below.

### Preferred: GitHub Security Advisories

Open a private advisory at
<https://github.com/GGRV-PUCRS/intp/security/advisories/new>. This is
encrypted, audited, and lets us coordinate a fix and disclosure
timeline before the report becomes public.

### Email

If you cannot use GitHub Security Advisories, email the maintainer,
André Sacilotto Santos, with `[intp-security]` in the subject line:

- **andre.santos01@edu.pucrs.br** if the report comes through PUCRS
  or concerns a deployment there;
- **sacilotto.andre@gmail.com** otherwise.

PGP is welcome but not required; encrypt to the release key,
`1A99 2128 420B F440 F9A5  EDDA C634 7426 CDE6 5FE1` (see
[Verifying releases](#verifying-releases)). Include a short summary in
the body and attach details as needed.

### What to include

- A description of the issue and the affected version(s) (`intp
  --version`).
- Reproduction steps. A minimal proof-of-concept is ideal.
- Kernel version (`uname -r`), distribution, CPU, and whether the
  eBPF backend was active.
- Your assessment of impact (DoS, info-leak, privilege escalation,
  metric falsification, etc.).
- Whether you intend to publish independently and on what timeline,
  so we can align disclosure.

We aim to acknowledge reports within **3 business days** and to land
a fix or a documented mitigation within **90 days** of acknowledgement,
sooner for high-severity issues. Reporters are credited in the advisory
and the changelog unless they ask to remain anonymous.

---

## Supported versions

Security fixes go to:

- **the latest release.** The fix comes out as a new release. Older
  releases get none, so update to the latest one.
- **the version in each supported Debian release that contains `intp`.**
  No Debian release has it yet. A release is supported as stable, then
  as oldstable, then by LTS (long-term support), about five years in all.
  The fix is a small patch for that version, not a new upstream version.
  The maintainer first agrees on it with the Debian security team or,
  when the release is in LTS, with the LTS team.

`ppa:norohim/intp` carries the latest release.

---

## Verifying releases

The release tags from `v0.10.0` on, the orig tarballs attached to the
GitHub releases and the source packages uploaded to
`ppa:norohim/intp` are signed with the release key:

```
pub   rsa4096/C6347426CDE65FE1 2026-12-12 [SC] [expires: 2028-12-14]
      1A992128420BF440F9A5EDDAC6347426CDE65FE1
uid   André Sacilotto Santos
```

The key is on keyserver.ubuntu.com and in this repository as
`packaging/debian/upstream/signing-key.asc`. Compare the fingerprint
above with both before trusting it. Then:

```bash
gpg --import packaging/debian/upstream/signing-key.asc
# or: gpg --keyserver hkps://keyserver.ubuntu.com --recv-keys 1A992128420BF440F9A5EDDAC6347426CDE65FE1
git tag -v v0.12.0
gpg --verify intp_0.12.0.orig.tar.gz.asc intp_0.12.0.orig.tar.gz
```

Packages installed from the PPA are verified by apt itself, against
the archive key Launchpad generated for the PPA, which is a different
key. Older tags: `v0.10.0-beta2` is signed with an earlier key,
`9D75E2B4064C5643`, that signs no release; `v0.10.0-beta1`, the
placeholder tags and the `v0.9.0` tags are not signed. When the
release key's expiry is extended, `signing-key.asc` is refreshed in
the same change.

---

## Scope

In scope:

- The `intp` binary, `libintp`, and any in-tree plugin shipped from
  this repository.
- The plugin loader (`src/core/`) — including how it validates plugin
  descriptors and handles malicious or malformed `.so` files.
- The eBPF programs in `src/backends/ebpf/` and the verifier interaction.
- The metrics server of `intp --serve`.
- The Debian packaging in `packaging/` — packaging bugs
  with security impact (e.g. world-writable directories, dangerous
  default config) are in scope.
- Out-of-tree plugins distributed via official `intp-plugin-*` packages
  by the project maintainers.

Out of scope (please report upstream):

- Bugs in `libbpf`, the kernel, `libelf`, `bpftool`, or other
  dependencies.
- Bugs in third-party plugins not shipped by this project.
- Issues that require a malicious local administrator who already has
  `CAP_SYS_ADMIN` or `CAP_BPF` — those capabilities trivially defeat
  any user-space defence; we document this in
  [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

---

## Threat model summary

- `intp` is a *measurement* tool, not a security boundary. Its job is
  to produce honest numbers; protecting the host is the kernel's job.
- We assume the operator running `intp` has the capabilities they
  declared they have (`CAP_PERFMON`, `CAP_BPF`, `CAP_DAC_READ_SEARCH`,
  etc.). The plugin descriptor mechanism is a *clarity* tool, not a
  *containment* tool — a malicious plugin loaded by a privileged
  caller has the privileges of that caller.
- Where we do harden: `/proc` and `/sys` text is parsed with bounded
  reads. A plugin is loaded only if its directory belongs to root, or to
  the user for the directories the user names (`--plugin-dir`,
  `$INTP_PLUGIN_DIR`, `$XDG_DATA_HOME`), and its file to root or to the
  owner of the directory. Neither may be writable by everyone, nor, in the
  system directories, by a group. An `intp` that can have more rights than
  the user who started it, because it is setuid or has file capabilities
  (`setcap`), ignores the user's directories. Plugins built for a newer
  plugin ABI are refused. The metrics server listens on loopback unless
  `--serve` names another address.

---

## Disclosure timeline

For coordinated disclosure on validated vulnerabilities:

1. **T+0:** Report received and acknowledged privately.
2. **T+0–14 days:** Triage, severity assessment, reproduction.
3. **T+14–60 days:** Fix developed and tested privately, for each
   supported version. If a Debian release is affected, the Debian
   security team, or the LTS team, gets the patch before the
   disclosure, and the date is agreed with them. CVE requested if
   appropriate.
4. **T+60–90 days:** Coordinated public disclosure: GitHub advisory
   published, fix released. If other distributions ship `intp` too, the
   private `linux-distros` list is told at most 14 days before.

We can move faster on critical severity, and can hold longer if the
reporter requests it for responsible-disclosure reasons.
