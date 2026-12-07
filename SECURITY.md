# Security policy

Aurora OS is an experimental hobby operating system. It has not been
audited, and it has run only in QEMU. Since 1.3 it has user accounts, a
login screen, sandboxes and an audit log ([docs/security.md](docs/security.md)
describes them and their limits).
Do not use it to protect anything valuable. Security reports are still
welcome: they are how the system gets better.

## Reporting a vulnerability

**Contact:** `<FILL IN: a private contact address for security reports>`

<!-- Maintainer: replace the line above with a real, private channel (an
     e-mail address you read, or a private security-advisory link on the
     hosting service) before publishing a release. Until then there is no
     private channel, and reporters should be told so. -->

Please report privately first; do not open a public issue for an
unpatched vulnerability. Include:

* the Aurora version (`uname -a` in the Terminal, or the version in the
  boot menu) and the git commit if you built it yourself;
* how to reproduce it: a program, a disk image, a sequence of commands or a
  network exchange, and whether it needs local access, a crafted disk or
  file, or only the network;
* what happens (crash, privilege change, data disclosure or corruption) and
  the serial log or `/dev/pstore` contents if the kernel panicked.

## What to expect

This is a volunteer project without a security team, so there are no
guaranteed response times. The aim is to acknowledge a report within two
weeks, agree on a disclosure date with the reporter (90 days by default),
fix the issue in the next release, and credit the reporter unless they ask
not to be named.

## Scope

In scope: the kernel (system calls, memory isolation between processes,
permission checks, filesystem and partition parsing, the network stack,
drivers), the display server and its protocol, the installer, and the
build's supply chain (pinned third-party downloads in
`tools/fetch_deps.py`).

Known and documented limitations are not vulnerabilities by themselves,
for example: root can read every file and is not confined by the audit
log (see `docs/security.md`, "Limits"); there is no TLS, so
`fetch` over HTTP is readable and modifiable by the network; Limine's
loader is not signed for Secure Boot; anyone with physical access can boot
another system. `STATUS.md` lists the known limitations.

## Supported versions

Only the latest release and the main branch receive fixes. There is no
long-term support branch.
