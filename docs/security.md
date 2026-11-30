# Security: accounts, elevation, sandboxes, audit (1.3)

Release 1.3 turns Aurora from a single root session into a multi-user
system: a login screen, accounts with Argon2id password hashes, private
home directories, a controlled way to become root, capability-style
sandboxes for programs, and an audit log. Decisions: D-1.3-1..13 in
[decisions.md](decisions.md); evidence: STATUS.md section "1.3";
tests: [testing.md](testing.md) (host suite `users`, guest suite
`make users`). System calls 260-263 are listed in [syscalls.md](syscalls.md).

All of this is enforced by the kernel. There are no set-user-ID programs:
`su`, `sudo` and the login screen ask the kernel, which checks the
password itself and changes the credentials of the calling process.

## Threat model

In scope: a local user (or a program a user runs) trying to read or
change another user's files, to become root without the password, to
erase the traces of failed attempts, or - for a sandboxed program - to
reach anything outside what it was granted. Out of scope: physical
access (boot another system, read the disk: use the 1.7 disk encryption
for /home), root itself (root can read every file and replace the
kernel on the next boot), side channels, denial of service by a local
user (CPU, memory, filling the disk), and the network (there is no TLS;
no network login exists).

## Accounts

* **Where:** `/home/.aurora/accounts`, on the same disk as the home
  directories (`/system` is read-only). The directory is root, mode 0700;
  the file root, mode 0600. Only the kernel writes it (`SYS_ACCOUNT`); the
  system call layer refuses every write, create, remove, rename, chmod,
  chown and truncate below `/home/.aurora` from user space, root
  included, and so does `snapshot restore`. Without a data disk `/home`
  is in RAM and accounts last until the next restart.
* **Format:** one line per account, `name:uid:gid:flags:home:hash`, for
  example
  `alice:1000:1000:admin:/home/alice:$argon2id$v=19$m=32768,t=3,p=1$<salt>$<tag>`.
  Names are `[a-z_][a-z0-9_-]{0,30}`; `flags` is `admin` or `-`; `hash` is
  a PHC string (unpadded base64, 16-byte salt, 32-byte tag) or `!` for a
  locked account (no password: cannot log in, cannot be the target of
  `su` by a user). The parser (`kernel/core/accounts.c`) is strict and
  bounded: control characters, wrong field counts, non-canonical numbers
  or base64, relative or `..` home paths, Argon2 costs outside
  t 1..16, m 8 KiB..128 MiB, p 1..4, duplicate names or uids, and lines
  past 32 accounts are refused line by line. It is fuzzed on every
  `make test`.
* **Root** always exists (uid 0, home `/home`, admin) and is locked until
  root sets a password (`passwd root`).
* **New accounts** (`useradd`, root only; the login screen's first-account
  mode) get the lowest free uid from 1000, a private group with the same
  number, the home `/home/<name>` created with mode 0700 and owned by the
  user, and optionally a 1.7 quota (`useradd --quota 50M`).
* **Who can see what:** the account list without hashes is public
  (`users`, `getpwnam`, the login screen's user name); hashes never leave
  the kernel.

## Passwords

Argon2id version 0x13 (RFC 9106) from 1.7's implementation
(`kernel/lib/argon2.c`, shared with the encrypted /home), cost t=3,
m=32 MiB, p=1, a fresh 16-byte salt per password from the kernel's key
material pool (BLAKE2b over RDRAND when present, HPET/TSC jitter; 0.9's
`random_bytes()` replaces it after that merge). The derivation runs with
the big kernel lock released, so other CPUs keep working; the tag is
compared in constant time; an unknown or locked account costs the same
derivation as a real one. Passwords are 1..127 bytes and are wiped from
kernel and tool buffers after use.

## Home directories and permissions

Home directories are 0700, so other users cannot list, enter or reach
anything in them, whatever the files' own modes. Since 1.3 the kernel
checks search (x) permission on every directory of a path, as POSIX
requires (before, only the final file's mode was checked). The desktop
apps start in `$HOME` (Files, Notes' folder `~/notes`, the Terminal, file
dialogs).

## Logging in

The display server stays root (it owns `/dev/display` and `/dev/input`).
Until someone logs in it shows only the login screen, a normal app run
as the unprivileged uid 65534: no dock, launches refused. The login
screen sends the name and password to the server, which asks the kernel
(`SYS_AUTH` login, root only). On success the server starts the
session's apps through `/system/bin/runas`, which sets the group and
user id, `HOME`, `USER` and the working directory and executes the app.
Log Out (Aurora menu) kills every process of the session's user and
shows the login screen again. On a system where no account can log in
yet, the login screen asks for a first account, which is an
administrator.

Test builds log in as root automatically unless the kernel command line
contains `login` (the 1.3 suite boots that way); the switch is compiled
out of release builds, which always show the login screen. Automatic
logins are reported on the serial log only, not written to the audit
log.

## Becoming root

* `sudo COMMAND` asks for the caller's own password; only administrators
  (`admin` flag) may use it.
* `su [USER]` asks for USER's password (root's, by default); root needs
  none. `su` to root therefore works only after root has a password.
* Every attempt is rate limited per key - the caller's uid for su/sudo,
  the account for logins: after a failure the next attempt within 1 s is
  refused with `EAGAIN`, then 2, 4, 8, 16, 32 s; a success resets it. There
  is no lockout (it would let anyone lock an administrator out).
* Every attempt - failed, refused by the rate limit, refused because the
  caller is not an administrator or the target is locked, or successful -
  is written to the audit log before the call returns.
* A sandboxed process cannot authenticate at all.

## Sandboxes

`sandbox [--ro DIR] [--rw DIR] [--dev DEVICE] [--net] [--display] [--ipc]
[--keep FD] PROGRAM [ARGS]` starts a program with only these grants (`/system` is
added read-only unless `--no-system`). The kernel object behind it
(`SYS_SANDBOX`) holds up to 8 directories with read and/or write access,
up to 8 device paths and three flags.

* **Enforced in the kernel** for the process and everything it starts
  (fork, spawn and exec inherit it) on: open (files, directories,
  devices), stat, access, chdir, create, mkdir, unlink, rmdir, rename
  (both names), chmod, chown, truncate, exec; TCP/UDP sockets, name
  resolution and ping (`--net`); connecting to the display server
  (`--display`); other local sockets (`--ipc`). Write access lets a
  program create and remove entries strictly inside the granted
  directory, not the directory itself.
* **For every uid**, root included: a sandboxed root process is confined
  the same way.
* **Narrow only.** A sandboxed process may apply another sandbox, but
  every directory and access bit, device and flag must already be
  granted; anything wider is refused with `EPERM` and logged.
* **Never allowed inside a sandbox:** authentication (`su`, `sudo`,
  logins), account changes, power off/restart, mounting or ejecting
  media, snapshot changes, setting quotas, test-only calls; signals only
  reach processes in the same sandbox or in sandboxes started from it.
* **Always allowed:** `/dev/null`, `/dev/zero`, `/dev/random`,
  `/dev/urandom` and the controlling terminal `/dev/tty`, and every
  handle the program holds within its rights (granted at launch or
  received over a local socket): descriptors are capability handles
  (2.0b, [capabilities.md](capabilities.md)).
* **On handles (2.0b).** The `sandbox` tool starts the program through
  `SYS_HANDLE_SANDBOX`: each `--ro`/`--rw` directory (and `/system`) is
  granted as a directory handle, whose rights bound the grant (a directory
  handle opened inside a read-only grant has no write right, so it cannot
  become a write grant), and the program holds only standard input, output
  and error plus `--keep FD`; every other handle of the launcher is
  closed. 1.x programs calling `AURORA_SB_APPLY` keep the 1.3 behaviour
  (path grants, nothing closed; deprecated, [abi/deprecations.md](abi/deprecations.md)).
* **Denials** return `EACCES` (`EPERM` for widening and privileged
  calls) and are written to the audit log, at most 64 per sandbox (then
  one line saying the rest is not logged), so a looping program cannot
  rotate the log.
* Paths are compared after normalisation; Aurora has no symbolic or hard
  links, so a path inside a granted directory cannot lead outside it.

## The audit log

`/home/.aurora/audit.log` (root, 0600), on the data disk with the home
directories. One line per event:

    1794115159 seq=14 elevate fail method=sudo reason=bad-password user=alice from=alice pid=34

(seconds since 1970, a sequence number per boot, the event). Events:
`login ok|fail`, `elevate ok|fail` (sudo, su to root), `su ok|fail`
(other users), `passwd`, `account add|delete`, `sandbox start`,
`sandbox deny`, and `user` events that any process can add with
`audit log TEXT` (tagged with its uid and pid, 20 per minute per user);
the display server adds `logout`.

* Only the kernel writes it: each event is opened, appended and closed,
  so it is on the disk when the system call that caused it returns. User
  space can append only through `SYS_AUDIT` (with the caller's identity
  attached) and cannot open the file for writing, truncate, rename,
  remove or chmod it - root included. Control characters in event text
  become `?`, so no event can forge a line.
* PFS files are limited to 64 KiB, so a log that would pass 48 KiB is
  renamed to `audit.log.1` (replacing the older one); `audit show`
  reads both.
* Reading needs root: `sudo audit show 50`, `audit stats`.

## Limits

* Root is all-powerful: it can change the kernel on disk, read every
  home directory and disable the audit log by reinstalling. The audit
  log protects against users and sandboxed programs, not against root.
* No groups beyond each user's private group; no ACLs.
* Rotation keeps 2 x 48 KiB of history; a determined local user can
  produce events (20 per minute, 64 per sandbox, failed `su` attempts
  at most one per back-off period) and over time push old events out.
* Sessions are one at a time on the one screen; there is no fast user
  switching, no screen lock, no remote login.
* If the display server crashes during a user session, init restarts it
  and it shows the login screen; the old session's processes keep
  running until they exit.
* The kernel's random pool for salts is the 1.7 stopgap until 0.9's
  CSPRNG is merged.
