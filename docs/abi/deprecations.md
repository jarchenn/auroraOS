# Deprecation list for 2.0e (compatibility layer)

2.0 is the one release allowed to break the 1.0 ABI, and only behind the
2.0e compatibility layer, which runs 1.x binaries for the whole 2.x series
(D-1.0-20, roadmap 2.0e). Every 1.x interface a 2.0 slice changes or
supersedes is listed here with what 2.0e must keep doing. Nothing on this
list has been removed: each item still works as in 1.x on the tree that
added it.

## From 2.0b (capability handles, ABI 1.2; docs/capabilities.md)

2.0b broke nothing: the 1.0 tables hold (`tools/abi_freeze.py --check`),
the pinned 1.0 binaries run (`make conformance`), and every 1.x way of
creating a descriptor gives it the full default rights, so no 1.x program
can meet a missing right. What 2.0b supersedes:

| Interface | Status | Replacement | What 2.0e must do |
|---|---|---|---|
| `SYS_SANDBOX` `AURORA_SB_APPLY` with path grants (`struct aurora_sandbox.dirs[]`), keeping every descriptor the process holds | **deprecated** | `SYS_HANDLE_SANDBOX` (directory grants from directory handles; only kept handles survive) | keep `AURORA_SB_APPLY` with the 1.x meaning for 1.x binaries (today: `sys_sandbox` -> `sandbox_enter`, path grants, nothing closed). It may be refused to 2.x binaries. |
| `struct aurora_sandbox.dirs[]`, `ndirs` | **deprecated** as an input (`AURORA_SB_GET` still reports the grants) | directory handles with `AURORA_HG_DIR` | as above |
| `SYS_SENDMSG` / `SYS_RECVMSG` (`struct aurora_msg`) | **superseded**, not deprecated | `SYS_HANDLE_SEND` / `SYS_HANDLE_RECV` (per-handle masks, handle values and rights returned) | nothing: they now carry rights (a reduced handle arrives reduced) and stay |
| descriptor numbers as names of handles | kept (POSIX) | handle values (tagged, stale-safe) | nothing in 2.0e. A future "handles only" process mode (numbers refused outside 0-2) would be opt-in and would have to leave 1.x binaries on numbers. |
| `AURORA_SB_NET`, `AURORA_SB_DISPLAY`, `AURORA_SB_IPC` (service grants as flags) and `devs[]` (device grants as paths) | kept; **candidates** for handles in 2.x | a pre-connected display socket, a network capability, pre-opened device handles | if 2.x replaces them, keep the flags' meaning for 1.x binaries |

Behaviour that is new in 2.0b and visible to 2.x programs only (a 1.x
program cannot reduce rights, so it cannot observe these):

* descriptor passing (`SYS_SENDMSG`) and spawn inheritance require
  `AURORA_RIGHT_TRANSFER` (`EACCES`; spawn leaves such a slot empty);
* a call needing a right the entry lacks fails with `EACCES`;
* `mprotect` fails with `EACCES` when it would add `PROT_WRITE` to a shared
  mapping made through a handle without `AURORA_RIGHT_WRITE`;
* values with bit 30 set are accepted where a descriptor is expected (in
  1.x they were `EBADF`, as they still are when they do not resolve).

Tool change (not ABI): the `sandbox` command closes every descriptor except
0-2 and `--keep FD` before starting the program; scripts that passed extra
descriptors into a sandbox need `--keep`.

## From 2.0c (user-space drivers, ABI 1.3; docs/drivers.md)

No 1.x interface was removed or changed: calls 311-315 are additions, and
`/dev/disk/nvme*`, the block layer and the network stack behave the same
whether the in-kernel driver or a driver process serves the device. What
1.x programs can observe:

| Interface / behaviour | Status | What 2.0e must do |
|---|---|---|
| NVMe served by a process (`nvmed`) by default; virtio-net by `vnetd` only with `netdrv=user` (D-INT-9) | new default (`drivers=kernel` restores 1.x) | nothing: same results; slower (STATUS.md 2.0c) |
| a block request may pause the system while a driver restarts (the BKL gate, D-2.0c-2) | new behaviour | nothing (timing only) |
| `/dev/usbraw<N>` (2.1 interim Bluetooth transport) | kept; **candidate** to become a device handle once xHCI moves to user space (D-2.0c-10) | keep the node for 1.x binaries if it is replaced |
| `SYS_DEVICE_MMIO/IRQ/DMA` on a real device: derived handles have no `TRANSFER` and bind the device to the caller | new (2.0b offered only capstub) | nothing (2.x only) |

## From 2.0d (asynchronous I/O rings, ABI 1.1)

No 1.x interface was changed or superseded (calls 320-322 are additions;
`SYS_SEND`/`SYS_RECV` also accept local sockets, D-2.0d-7, which only
turns an error into success).
