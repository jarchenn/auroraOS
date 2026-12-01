# Aurora OS user guide

This guide covers installing Aurora, the desktop and its apps, and the
shell. It is written for Aurora 0.8 with the 1.0 installer work (upgrade
and rollback). Everything in it was followed step by step in QEMU
(`tools/guide_test.py`, see "How this guide is checked" at the end).

**Hardware.** Aurora has run only on QEMU's emulated devices so far; no
physical PC has been verified (see [supported-hardware.md](supported-hardware.md)).
Installing on a real machine erases the disk you name and may not work.
Try it in QEMU first.

## 1. Get the image

You need the source tree and the toolchain from the
[developer guide](developer-guide.md#1-build) (Python 3, LLVM/clang and
lld, QEMU 8 or later, GNU make optional). Then:

```
python tools/fetch_deps.py        # Limine, newlib, Lua, fonts, OVMF (hash-checked)
python tools/build.py build       # or: make
```

The system needs at least 256 MiB of memory (since 0.9.0; it was 128 MiB
before the desktop gained text shaping, CJK fonts and the other 1.x
features, see D-INT-3).

The result is `build/aurora.img`, a 64 MiB disk image: an MBR with one
FAT partition holding the Limine boot loader, the kernel and the system
image (initramfs). It boots on UEFI and on BIOS machines. This image is
the "live" system: it runs entirely from memory and does not change the
disk it was started from.

## 2. Install in QEMU (recommended first)

`tools/vm.py` starts a virtual PC with UEFI firmware, a USB keyboard and
mouse, a network card and an empty 1 GiB NVMe disk
(`build/vm/nvme.img`). Only that image file is written.

1. Start the live system from a virtual USB stick:

   ```
   python tools/vm.py live
   ```

   A QEMU window opens. The firmware starts the Limine boot menu, which
   boots its only entry, **Aurora OS (live image)**, after one second.
   The desktop appears with the **Welcome** window.

   The mouse: click inside the QEMU window to give it the mouse; press
   **Ctrl+Alt+G** to get the host pointer back.

2. Press **Enter** (or click **Get Started**) to close Welcome.

3. Open the **Terminal**: press **Ctrl+1**, or click the first icon in the
   dock at the bottom of the screen.

4. List the disks:

   ```
   install --list
   ```

   The virtual NVMe disk is `nvme0` (2097152 sectors of 512 bytes). The
   USB stick you booted from is `usb0`.

5. Install:

   ```
   install --yes nvme0
   ```

   `--yes` is required: a fresh install **erases the whole disk**. The
   installer writes a partition table with an EFI system partition (64 MiB)
   and an Aurora partition (the rest, for `/home`), copies the running
   system onto it, reads every file back and compares it. It ends with

   ```
   install: done; nvme0 now boots Aurora 0.8.0 (files verified, crc ...)
   ```

   It refuses the disk it booted from, partitions (`nvme0p1`), read-only
   disks and disks under 128 MiB.

6. Switch the machine off:

   ```
   poweroff
   ```

   The QEMU window closes.

7. Boot the installed system, without the stick:

   ```
   python tools/vm.py disk
   ```

   The boot menu shows **Aurora OS 0.8.0** for three seconds, then boots
   it. On the first boot Aurora formats the Aurora partition; from now on
   everything under `/home` is stored on the disk and survives restarts
   and power loss.

To start over, `python tools/vm.py reset` deletes the virtual disk.

## 3. Install on a PC (not verified on real hardware)

1. Write `build/aurora.img` to a USB stick of at least 64 MiB with a raw
   image writer (on Linux `dd if=build/aurora.img of=/dev/sdX bs=4M
   conv=fsync`; on Windows a tool such as Rufus in "DD image" mode).
   **Double-check the device name**: the stick is overwritten.
2. Boot the PC from the stick (UEFI; Secure Boot off, since Limine's
   loader is not signed).
3. Follow steps 2 to 6 of section 2. `install --list` shows the internal
   disk, for example `nvme0` (NVMe) or `ahci0` (SATA). Everything on it is
   erased.
4. Remove the stick and boot from the disk.

The drivers were written for UEFI PCs with NVMe or AHCI storage, USB
keyboards and mice, Intel HDA audio and an Intel 82574L network card. None
of them has run on real hardware; expect problems.

## 3a. Setting up without a keyboard

Everything from the first boot to an installed system can be done with a
mouse or touchpad alone, for example when your only keyboard is a
Bluetooth one that Aurora cannot use yet. Aurora shows an **on-screen
keyboard** at the bottom of the screen; you click its keys. It was
checked in QEMU with no keyboard device at all, only a USB mouse
(`tools/osk_test.py`); not on a real PC.

**What still needs a keyboard.** The PC's firmware: entering its setup to
turn Secure Boot off, or its one-time boot menu (often F12) to start from
the stick. Most firmware does not drive Bluetooth keyboards. If your PC
already starts from USB sticks with Secure Boot off, you need no keyboard
at all; otherwise borrow a USB keyboard for that one step. Choosing the
"(previous)" entry in Aurora's own boot menu (section 4) also needs a
key; without one the menu starts the first entry after three seconds.

**The on-screen keyboard.**

* It appears by itself on the first-account and login screens when no
  keyboard has typed anything since the PC started, and stays during the
  session. The first key typed on a real keyboard hides it.
* Click a key to type it. Holding the button down repeats the key.
* **Shift**, **Ctrl**, **Alt** and **AltGr** stick: click Shift, then a
  letter, for one capital letter; click it twice to keep it on (it turns
  solid blue), a third time to release it. **Ctrl+C** in the Terminal is:
  click Ctrl, then c. **Caps Lock** is a normal Caps Lock.
* The keys show what they type in the current layout (Settings >
  Keyboard). With `us-intl`, dead keys are drawn in blue: ' then e gives é.
* It never takes the focus away from the window you are typing in, and
  windows are moved above it, so the field you type in stays visible.
* Show or hide it at any time: the **keyboard button** in the menu bar
  (top right, left of the input-method badge), **Show/Hide On-Screen
  Keyboard** at the bottom of the **Aurora** menu, or its own **Hide**
  button. **Settings > Keyboard > On-screen keyboard** chooses
  **Automatic** (the behaviour above), **Always** or **Off**; Aurora
  remembers the choice.
* Password fields still show dots, and the keyboard keeps no record of
  what was typed.

**Installing from a USB stick with the mouse only** (the steps of
sections 2 and 3, as `tools/osk_test.py usb-install` performs them):

1. Start the PC from the stick (see "What still needs a keyboard"). The
   boot menu starts Aurora after one second.
2. If `/home` is encrypted (1.7), a **passphrase keypad** appears below
   the prompt: move its arrow with the mouse and click the characters,
   then **Enter**. Shift gives the next character in upper case.
3. On the **Welcome to Aurora** screen the cursor is in **User name**.
   Click the letters of the name (lower-case letters and digits), then
   **Enter**; the password, **Enter**; the password again, **Enter**.
4. Close the Welcome window (red button) and click the first icon in the
   dock to open the **Terminal**.
5. Click `install --list` and **Enter**: the internal disk is listed, for
   example `nvme0`, next to the stick `usb0`.
6. Click `sudo install --yes nvme0` and **Enter**; at
   `[sudo] password for ...` click your password (nothing is shown) and
   **Enter**. The installer **erases that disk**, copies Aurora and ends
   with `install: done; nvme0 now boots Aurora ...`.
7. **Aurora menu > Shut Down**. Remove the stick and start the PC from the
   disk; it shows the first-account screen with the on-screen keyboard
   again (the live system's account was in memory only).

When your Bluetooth keyboard works (and is paired), its first key hides
the on-screen keyboard; the menu-bar button brings it back.

## 4. Upgrade and roll back

To upgrade an installed system, boot the **newer** live image (a stick,
or `python tools/vm.py live --image path/to/new/aurora.img`) and run the
same command:

```
install --yes nvme0
```

When the disk already holds Aurora, the installer **upgrades** it instead
of erasing it:

* only the EFI system partition is written; the Aurora partition, and so
  every file in `/home`, is not touched;
* the new system becomes the boot menu's first entry, and the system that
  was running until now stays as the second entry,
  **"Aurora OS (version) (previous)"**;
* the files are written so that switching the power off at any moment
  still leaves a bootable entry. Running `install --yes nvme0` again after
  an interruption finishes the job.

`install --status nvme0` shows what each menu entry boots.

![Boot menu after an upgrade](screenshots/boot-menu-after-upgrade.png)

**Rolling back:** when the boot menu appears (three seconds), press the
**Down** arrow to select the "(previous)" entry and **Enter**. Your files
are the same in both systems.

To erase an installed disk and start again (this deletes `/home`):
`install --yes --erase nvme0`. Without `--erase`, a disk with an Aurora
partition is never erased.

### 4a. Updates over the network (2.3)

An installed system can update itself. In the Terminal (as root, or with
`sudo`):

```
update check       # is there a newer release? (verifies the signed feed)
update download    # fetch it (run it again to resume an interrupted download)
update install     # install it; your files in /home are not touched
```

then restart. `update status` shows what is running, what the boot menu
holds and whether the last update was confirmed; Settings > About shows a
"Software update" line.

* Everything downloaded is checked against the Aurora release key built
  into your system. A changed, old or expired feed, a file that does not
  match, a download that stopped half way, or an older release than the
  one you run is refused, and nothing on the disk changes.
* The new system starts **on trial**. When it reaches the desktop (or the
  login screen), it is confirmed. If it fails to get there twice, the
  machine goes back to the previous system **by itself** on the next
  start, and Settings opens to tell you. That release is not offered
  again; a newer one is.
* Switching the power off during a download or an install is safe: the
  machine still starts, and running the same command again finishes.
* Without a working network or with a clock that is far off, `update check`
  says so and nothing happens.

There is no public update server yet (the release build's feed address is
a placeholder); the updates have been tested in QEMU only.

## 5. The desktop

**Logging in (1.3).** The first time Aurora starts it asks for an account:
type a user name (lower-case letters and digits), a password and the
password again, and press Enter. This first account is an administrator.
Afterwards the login screen asks for the password; after a wrong one,
wait a second before the next try (the wait grows with each failure).
Your files live in `/home/<name>`, which other users cannot open.
**Log Out** in the Aurora menu ends the session. Without a data disk the
account lasts until the next restart, like every file in `/home`.

The screen has three parts:

* **Menu bar** (top): the **Aurora** menu (About Aurora, Settings, Welcome
  Guide, Dark Appearance, Log Out, Restart, Shut Down), the menu of the focused app
  (Minimize, Close Window, Next Window) and a clock.
* **Windows**: drag a window by its title bar; resize it from the
  lower-right corner. The three buttons at the top left close (red),
  minimize (amber) and maximize (green) it.
* **Dock** (bottom): Terminal, Files, Notes, Settings. Clicking an icon
  opens the app, brings it to the front, or restores it when minimized.
  Each app has one window.

Keyboard shortcuts:

| Keys | Action |
|---|---|
| Ctrl+1, Ctrl+2, Ctrl+3, Ctrl+4 | open Terminal, Files, Notes, Settings |
| Alt+Tab | next window |
| Ctrl+W | close the focused window |
| Ctrl+M | minimize the focused window |
| Ctrl+C, Ctrl+X, Ctrl+V | copy, cut, paste (the clipboard is shared by all apps) |

### Terminal

A terminal with a command line. Type a command and press Enter; Up and
Down recall earlier commands; PgUp/PgDn or the mouse wheel scroll.
`help` lists the built-in commands. See section 6.

### Files

Shows the folders and files under `/home` (and the read-only `/system`).
Double-click (or Enter) opens a folder, or opens a text file in Notes;
Backspace goes to the parent folder. The list updates when another app
changes a file.

### Notes

A plain-text editor.

* Type to edit. Shift with the arrows selects; Ctrl+C/X/V copy, cut, paste.
* **Ctrl+S** saves. The first time, a save sheet opens in `/home/notes`
  with the name `untitled.txt` selected: press **Ctrl+A**, type a name,
  press **Enter**. Saving over an existing file asks first.
* **Ctrl+O** opens a file, **Ctrl+N** starts a new note,
  **Ctrl+Shift+S** saves under another name. The sheets have a New Folder
  button.
* Closing a note with unsaved changes asks whether to save.

### Settings

* **Appearance**: light or dark theme.
* **Display**: the screen resolution (the windows are moved to fit).
* **Keyboard**: layout (`us`, or `us-intl` with dead keys for accents),
  key-repeat delay and rate, a field to try them, and the on-screen
  keyboard (Automatic, Always, Off; section 3a).
* **Shortcuts**: the list above.
* **About**: version, CPUs, memory, storage and uptime.

Settings are kept in `/home/.display.conf`.

### Welcome

Shown at start-up; reopen it from the Aurora menu (Welcome Guide).

## 6. Shell basics

The Terminal understands a set of built-in commands and runs any program
in `/system/bin`. A command line containing `|`, `<`, `>`, `;`, `$`, `*`
or `&&` is handed to `sh`, the POSIX-style shell (pipes, redirection,
variables, wildcards, single and double quotes). Other lines are split by
the Terminal itself, which understands double quotes only; type `sh` to
get a full shell prompt inside the Terminal (`exit` leaves it).

| Command | Does |
|---|---|
| `ls [dir]` | list a folder |
| `cd dir`, `pwd` | change / show the current folder |
| `cat file` | print a file |
| `echo text` | print text; `echo text > file` writes a file, `>>` appends |
| `mkdir dir`, `touch file` | create a folder / an empty file |
| `cp a b`, `mv a b`, `rm file` | copy, move or rename, delete |
| `grep word file`, `wc -l file`, `head file` | search, count, first lines |
| `df`, `sync` | storage in use; write everything to disk now |
| `ps`, `kill pid` | list / stop programs |
| `uname -a`, `about`, `mem`, `cpus`, `uptime` | system information |
| `ping 10.0.2.2`, `nslookup example.org`, `fetch http://...` | network (DHCP at boot) |
| `lua` | the Lua 5.4 interpreter |
| `theme dark`, `display 1280x800`, `keymap us-intl` | desktop settings |
| `install ...` | see sections 2 to 4 |
| `reboot`, `poweroff` | restart / switch off |

Pipes and redirection work as in other shells, for example

```
cat /system/about.txt | grep Aurora | wc -l > /home/count.txt
```

Ctrl+C stops the running program; Ctrl+D ends its input.

**Where files live.** `/home` is yours: on an installed system it is on
the disk. `/system` is the read-only system image. `/tmp` is in memory and
empty after a restart. When Aurora runs from the live image, `/home` is in
memory too (unless the machine has an installed Aurora disk, see below),
and Notes, Files and Settings say so.

**Users.** The desktop session runs as the user who logged in (`id`);
administrators run a command as root with `sudo COMMAND` (their own
password). Root's own password is not set until you run `sudo passwd
root`. More in section 7.

Note: a live image started on a machine that already has an installed
Aurora disk uses that disk's Aurora partition for `/home`.

## 7. Accounts, sandboxes and the audit log

Administrators manage accounts in the Terminal: `sudo useradd NAME`
(add `--admin` for another administrator, `--quota 50M` for a limit on
the data disk), `passwd` (your password), `users` (the list), `sudo
users delete NAME` (the home directory is kept). `su NAME` starts a
shell as another user with that user's password.

`sandbox` starts a program that can reach only what you grant it:
`sandbox --rw /home/alice/project --net fetch ...` may read and write
that folder and use the network, and nothing else of your files; add
`--ro DIR` for read-only folders and `--dev /dev/audio` for a device.
Everything the program starts is confined the same way.

Logins, every attempt to become root and everything a sandbox refused
are recorded in the audit log: `sudo audit show 50`. Nobody can edit or
delete it, root included. Details: `docs/security.md`.

## 8. Limits

Aurora is an experimental system. Among other things: files in `/home` are
at most 64 KiB and there are at most 512 of them; there is no TLS
(`https://`), no IPv6, no symbolic links and no job control; one monitor,
software rendering; Latin text only. The full list is in `STATUS.md`.

## How this guide is checked

`python tools/guide_test.py user-guide-walkthrough` follows sections 2, 5
and 6 in QEMU with the machine of `tools/vm.py`: the same keys, the same
commands, in the order written here. It uses the `test` build of the image
(`build/test/aurora.img`), which is the release system plus serial markers
the test reads; the release image has no markers to observe. The test
build logs in as root by itself, so the walkthrough starts at the
desktop; the login screen is checked by `tools/users_test.py`. What the
first walkthrough found is listed in `STATUS.md` (1.0f).

Section 3a is checked by `tools/osk_test.py` (`make osk`) in QEMU with no
keyboard device (no PS/2 controller, only a USB mouse): the first account,
the Terminal commands, sudo, Notes, the on-screen keyboard's buttons and
settings, the passphrase keypad, and the USB-stick install with
`sudo install --yes nvme0`. The installed disk there runs the copied test
build, which logs in as root by itself; the first-account screen with the
on-screen keyboard is checked on the release image (`release-image`).
