# Signed system updates (2.3)

An installed Aurora checks a signed release feed over HTTPS, downloads the
new system, verifies it against the release key that is built into the
system, and installs it with the 1.0e upgrade path. If the new system does
not reach the desktop twice, the machine goes back to the previous system
by itself and says so after it boots. Decisions: D-2.3-1 to D-2.3-10 in
`decisions.md`. Tested in QEMU only (`make update`, STATUS.md "2.3").

## Pieces

| Piece | Where |
|---|---|
| Feed parser, SSHSIG + Ed25519 verifier, freshness and anti-rollback rules | `user/update/feed.c`, `user/update/ed25519.c` (portable; host tests `tests/host/test_update.c`, fuzz target `feed`) |
| The `update` command | `user/bin/update.c` |
| Boot-state record (trial, boot counter, feed serial, anti-rollback floor) | `kernel/fs/bootstate.c` (portable), `kernel/core/bootcount.c` (kernel, `/dev/bootstate`) |
| Rollback switch, default-entry-aware upgrade, `aurora.gen` per entry | `kernel/fs/espboot.c` (`espb_set_default`, `espb_upgrade`) |
| "Boot ok" mark, rollback notice | display server (`boot_reached_desktop`), Settings > About |
| What a build trusts | `tools/build.py` `update_files()`: `/system/etc/update/` |
| Test keys, test CA | `tools/update_keys.py`, `tests/update/test-ca.pem` |
| Test feed server and acceptance tests | `tools/update_test.py` (`make update`) |

## The feed

`https://<server>/<channel>/feed` and, next to it, `feed.sig`:

```
aurora-update-feed 1
channel stable
serial 42
issued 1796000000
expires 1797209600
release 20300
version 2.3.0
file kernel 6066304 <sha256 hex> https://<server>/2.3.0/aurora-2.3.0-kernel.elf
file initramfs 10573137 <sha256 hex> https://<server>/2.3.0/aurora-2.3.0-initramfs.img
file loader 1170432 <sha256 hex> https://<server>/2.3.0/aurora-2.3.0-BOOTX64.EFI
```

The parser is strict: LF line ends, every key exactly once and in this
order, no leading zeros, lower-case hex, `https://` URLs only, at most
4 KiB, nothing after the last line. `feed.sig` is the output of
`ssh-keygen -Y sign -n aurora-update-feed` over the feed bytes with the
release key: an armored SSHSIG, Ed25519, SHA-512 (D-2.3-1). The namespace
is not the `aurora-release` namespace of `SHA256SUMS.sig`, so neither
signature can stand in for the other.

## When a feed is accepted

In this order (`feed_check`, D-2.3-2 and D-2.3-3):

1. The signature verifies with `/system/etc/update/trusted.pub` and the
   feed parses. Otherwise: *bad signature*, *signed by an untrusted key*,
   *malformed*.
2. The clock is set (after 2026-01-01). The RTC is the only clock at this
   point; a machine whose clock is years off refuses every feed.
3. **Replay:** `serial` is at least the highest serial this machine has
   accepted (kept in the boot-state record, not in /home). An old feed,
   even a genuine one, is refused. The same feed fetched again is fine.
4. **Freshness:** `expires` is in the future, at most 31 days after
   `issued`, and `issued` is at most one day ahead of the clock. An
   attacker who keeps serving the newest feed he has seen (a freeze) gets
   at most until that feed expires; the release server re-signs the feed
   (same release, higher serial, new dates) at least every two weeks.
5. **Anti-rollback:** `release` (major*10000 + minor*100 + patch, or a
   number a test build sets) must be newer than the running system and
   not older than the newest release that has reached the desktop on this
   machine (the floor). A release this machine rolled back is refused
   until a newer one is published. The same release as the running one is
   *up to date*.

`update check` records the serial of every accepted feed (also when it is
up to date). `download` and `install` verify the saved feed again.

## Downloads

`update download` fetches the three files over HTTPS into its memory and
stores each in `/boot/update/` on the ESP, a directory no menu entry
names. A connection that breaks leaves `<name>.part`; the next
`update download` asks for the rest with `Range: bytes=N-` (a server
answering 200 restarts the file). A file is stored under its final name
only when its size and SHA-256 match the signed feed; a mismatch deletes
it, and more bytes than the feed says is an error. A power cut during a
download loses only what was in memory: that file starts again. The
verified feed is kept in `/tmp/update` (RAM, root only); after a restart run
`update check` again (D-2.3-8). RAM and PFS files are limited to 64 KiB,
which is why the ESP holds the staged files; current, previous and staged
system fit its three-generation budget, and `install` deletes the staged
copies before writing the new generation.

TLS: BearSSL (0.9g) with `/system/etc/update/ca.pem` (test builds: the
test CA) or the system bundle. TLS is not what makes an update trusted, the
signature is; a hostile mirror can only withhold updates, which the feed's
expiry bounds.

## Install

`update install` (root):

1. Verifies the saved feed again, reads the three staged files into memory
   and checks size and SHA-256 again (the bytes written are the bytes
   checked), then deletes the staged copies.
2. Finds the partition the kernel was loaded from (the ESP) and its disk,
   reads the boot menu, and refuses unless the running generation is the
   menu's default (so the fallback is a system that just ran).
3. Writes the trial to the boot-state record through `/dev/bootstate`:
   new generation, its release and version, the running generation as the
   fallback. Before anything changes on the ESP.
4. Runs the 1.0e upgrade (`espb_upgrade`): new generation under new
   names, read back, `limine.conf` replaced atomically (the commit point),
   loader replaced, old generations pruned, verified through a fresh mount.
   The running system becomes entry 2, "(previous)". Only the ESP is
   written; the Aurora partition (/home) is never opened for writing.

Power loss: before the commit the old menu boots the old system; after it
the new system boots on trial. The trial record written in step 3 only
matters once the menu names the new generation. Every step of the 1.0e
upgrade was already cut after every single sector write in the host tests;
`make update` cuts the power after the kernel step, after the commit and at
a timed point.

## Boot counting and rollback

Each menu entry passes `aurora.gen=<generation>` to the kernel. The record
is two 512-byte copies in LBA 40 and 41 of the boot disk, in the unused gap
between the GPT partition array and the first partition (D-2.3-5). The
kernel uses it only if that gap is free (GPT array at LBA 2, no partition
before LBA 42, and the sectors are blank or already hold the record).

On every boot, right after the disk drivers start (`bootcount_init`):

* not on trial, or a different generation booted: nothing;
* the trial generation booted, fewer than 2 failed starts recorded: count
  this start, write the record, and for this boot make a panic restart the
  machine after 3 s instead of halting, and start a watchdog that restarts
  it if the desktop is not up after 900 s (`aurora.trial_timeout=` on the
  command line changes it);
* the trial generation booted with 2 failed starts recorded: switch
  `default_entry: 1` to `default_entry: 2` in `limine.conf` (one byte, one
  sector written in place: no FAT or directory change), mark the record
  *rolled back* with a pending notice, reset the machine (D-2.3-6, D-2.3-7).

The display server writes `ok` to `/dev/bootstate` when the desktop (the
login screen or the session) is up. That ends the trial: the record
becomes *good*, and the floor rises to the new release. After a rollback
the display server opens Settings > About, which shows what happened, and
writes `ack`. `update status` shows the record at any time.

Limine 12.9.3 has no boot counting (its configuration keys were checked),
so the counting is the kernel's: a kernel that dies before
`bootcount_init` (very early: memory set-up, ACPI, the disk driver) is not
counted. The machine then needs a person to choose "(previous)" in the boot
menu. The next `update install` keeps the default entry, so after a
rollback the working system stays the fallback and the failed one is
deleted.

## Making and signing the real feed

On the release machine, after `make release`:

```
python tools/release.py feed --serial 42 --base-url https://<server>/2.3.0/
```

This copies the release build's kernel, initramfs and Limine loader to
`build/release-artifacts/update/`, writes `feed` (release number and
version from `tools/build.py`, valid 14 days) and signs it with
`~/.aurora/release-signing-key` (`--key` for another path):

```
ssh-keygen -Y sign -f ~/.aurora/release-signing-key -n aurora-update-feed feed
```

Publish the files under the base URL and `feed` + `feed.sig` at the URL in
`/system/etc/update/feed.url`. Re-sign with a higher serial before the
feed expires, and always with a serial higher than any feed published
before. To check a published feed on a host:

```
echo "release@aurora-os namespaces=\"aurora-update-feed\" $(cut -d' ' -f1,2 release/aurora-release-signing.pub)" > feed_signers
ssh-keygen -Y verify -f feed_signers -I release@aurora-os -n aurora-update-feed -s feed.sig < feed
```

No real feed server exists yet: the release build's `feed.url` is
`https://updates.aurora-os.invalid/stable/feed`, a placeholder.

## Keys

The release build trusts `release/aurora-release-signing.pub` and nothing
else. Every other build (test builds, never shipped) trusts the public
test key that `tools/update_keys.py` derives from a fixed seed, and the test
CA in `tests/update/test-ca.pem` (D-2.3-4). Both private halves can be
derived by anyone: that is the point (the `test` image stays reproducible,
D-1.0-1), and the reason a test build must never be used for real. The
tests write the derived keys to `build/update-test/` and never read
`~/.aurora`.
