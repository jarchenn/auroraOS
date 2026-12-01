# SSH server (Dropbear)

Aurora runs Dropbear 2026.94 as its SSH server, ported like the 1.5
client: compiled from the pinned release (`tools/fetch_deps.py`, SHA-256
`e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81`) by
`tools/dropbear_port.py` without running its configure script, with
Aurora's `config.h`, `localoptions.h`, `sshpty.c` and `aurora_port.c` in
`user/ports/dropbear/` and one source change in
`tools/patches/dropbear-2026.94.py`. Programs in `/system/bin`:
`dropbear` (server), `dbclient`, `dropbearkey`, `scp`, `dbselftest`, plus
Aurora's `sshd` (the service launcher). Decisions: D-SSH-1..11 in
[decisions.md](decisions.md). Tests: `make ssh` (`tools/ssh_test.py`,
[testing.md](testing.md)).

## Turning it on

The server is **off by default**. As root:

    systemctl enable ssh        # starts it now and at every boot
    systemctl disable ssh       # stops it (open sessions keep running)
    systemctl restart ssh       # after editing the config file
    systemctl status ssh        # enabled/disabled, the listener's pid

The setting and the configuration are one file on the data disk,
`/home/.system/ssh/config` (root, 0600; the directory is root, 0700), one
`key value` per line:

| Key | Values | Default |
|---|---|---|
| `enabled` | `yes`, `no` (written by `systemctl enable/disable`) | `no` |
| `port` | 1..65535 | 22 |
| `permit_root_login` | `no`, `yes`, `prohibit-password` | `no` |
| `password_authentication` | `yes`, `no` | `yes` |

init starts `/system/bin/sshd` when the file says `enabled yes` and
restarts it when it exits (at most 5 times a minute, like the display
server and btd). `systemctl enable/disable` signal init (SIGUSR1) to read
the setting again; `restart` sends SIGUSR2. Without a data disk `/home`
is in RAM, and the setting and host keys last until the next restart.

## Host keys

`sshd` generates an Ed25519 and an ECDSA P-256 host key with
`dropbearkey` the first time the service starts
(`/home/.system/ssh/dropbear_ed25519_host_key`,
`dropbear_ecdsa_host_key`, root, 0600) and reuses them afterwards, so the
fingerprints stay the same across reboots. The random numbers come from
the kernel CSPRNG (`getrandom`, 0.9). To see a fingerprint:
`dropbearkey -y -f /home/.system/ssh/dropbear_ed25519_host_key`.

## Logging in

* **Passwords** are those of the 1.3 accounts. Dropbear never sees a
  hash: the one `crypt()` call is replaced by `SYS_AUTH` login (root only),
  so the kernel checks the password with Argon2id in constant time,
  applies its per-account back-off (1, 2, 4 ... 32 s after a failure) and
  writes the audit log. A password containing a NUL byte is refused.
  Locked accounts (no password) cannot log in by password.
* **Public keys** in `~/.ssh/authorized_keys` (Dropbear's checks: the
  home directory, `~/.ssh` and the file must belong to the user or root
  and must not be writable by others). Dropbear accepts Ed25519, ECDSA and RSA keys and
  `authorized_keys` options; the tests use Ed25519 keys without options.
* **Root** cannot log in unless `permit_root_login` says so.
* The user's shell is `/system/bin/sh`; Dropbear accepts only that shell.

## Sessions

Interactive sessions get a pseudo-terminal (`/dev/ptmx`); the shell runs
as the session leader with it as controlling terminal (`tty` prints
`/dev/tty`: Aurora's terminals have no other name), the client's window
size changes reach it (`stty size`; the kernel signals SIGWINCH). Commands run as
`sh -c COMMAND`; their exit status (or signal) goes back to the client.
When a connection drops, the pty's master closes and the session gets
SIGHUP; a command without a pty sees end-of-file on its input. Every
process is reaped (the session's, or init for orphans).

## Privileges and sandboxing

The listener and each connection's process run as root until
authentication succeeds; then the connection's process drops to the
user's uid and gid (`setgid`, `setuid`; Dropbear's `DROP_PRIVS`) before it
handles any channel, so everything a client can ask for afterwards runs
as the user. The pre-authentication process cannot be put in a 1.3
sandbox: the kernel refuses `SYS_AUTH` to sandboxed processes by design,
and the password check needs it (D-SSH-5). Sessions are not sandboxed
either, like a desktop login; a user can still confine a program with
`sandbox`.

## Not provided

SFTP (no sftp-server; use `scp -O` or `cat`), agent, TCP and X11
forwarding, keyboard-interactive, login records (utmp/wtmp/lastlog),
`scp -p` (no call to set file times), a message of the day, and the
post-quantum key exchanges (as in the client). Files are limited to 64
KiB on Aurora's file systems, which bounds what can be stored per file
(streams through `cat` are not limited).

## Limits

* A user may run 24 processes (0.9h RLIMIT_NPROC); a session is 2 (the
  session's Dropbear process and the command) or more, so about 12
  sessions per user. The kernel has 64 process slots and 32 TCP
  connections in all.
* `authorized_keys` is read as root (Aurora has no separate effective uid;
  D-SSH-10).
* Aurora's stack has no IPv4 loopback (127.0.0.1), so `dbclient
  localhost` does not reach the local server.
