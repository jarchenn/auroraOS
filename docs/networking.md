# Networking (0.4, 1.5)

One NIC (virtio-net or, since 0.8, e1000e), IPv4 and (1.5) IPv6. Tested
against QEMU user-mode networking (slirp): IPv4 guest 10.0.2.15/24,
gateway and host 10.0.2.2, DNS 10.0.2.3; IPv6 prefix fec0::/64 from
slirp's router advertisement, host fec0::2. `make run` adds the NIC
(`-netdev user` + `-device virtio-net-pci`), and `--no-net` leaves it out
(`-nic none`). The design decisions are D-0.4-* and D-1.5-1..13 in
[decisions.md](decisions.md).

## Layers

| Layer | File | What is implemented |
|---|---|---|
| Drivers | `drivers/virtio_net.c`, `drivers/e1000e.c` | 128 receive and 128 transmit buffers each (1.5; were 64/32); the e1000e receives all multicast for IPv6 |
| Task | `net/stack.c` | a kernel task polls the NIC (e1000e: woken by its interrupt) about every 4 ms and runs the timers |
| ARP | `net/stack.c` | cache with learning; blocking resolve with retries |
| IPv4 | `net/stack.c`, `net/proto.c` | header checks; DF set on output; **fragment reassembly** (1.5, below); on-link or via the gateway |
| IPv6 | `net/ipv6.c`, `net/proto6.c` | link-local + SLAAC + RFC 8981 temporary addresses with DAD; router solicitation; neighbor discovery (16-entry cache); RA options prefix, MTU, SLLA, RDNSS; extension headers (hop-by-hop, destination options, routing with 0 segments left, fragment); reassembly; source address selection |
| ICMP / ICMPv6 | | echo request/reply in both families (`ping`, `ping -6`) |
| UDP | `net/stack.c` | 64 sockets, up to 16 datagrams / 192 KiB queued each, datagrams up to 65507 bytes received (reassembled), 1472/1452 bytes sent |
| TCP | `net/tcp.c`, `net/tcp_opt.c` | see below |
| Packet filter | `net/pf.c` | stateful, see below |
| DHCP | `net/stack.c` | DISCOVER/OFFER/REQUEST/ACK at boot |
| DNS | `net/stack.c`, `net/proto*.c` | A and AAAA lookups (3 tries, random query IDs and ports), CNAMEs skipped |

Every random value (ISNs, ports, DNS IDs, temporary addresses) comes from
`net_random_bytes()` (`net/netrand.c`), **a stopgap generator until 0.9's
CSPRNG is merged** (D-1.5-4).

The portable modules are host-tested and fuzzed: `proto.c` (IPv4, DNS,
DHCP), `proto6.c` (IPv6 headers, ND, SLAAC, AAAA, address text),
`frag.c`, `tcp_opt.c` (options, SACK lists, RTO, NewReno) and `pf.c`.

## TCP (1.5)

* Active and passive open: `listen` (backlog up to 16) and `accept`; 32
  connections, each with 128 KiB send and receive buffers.
* Window scaling (scale 3 offered, RFC 7323) and SACK (RFC 2018) in both
  directions; MSS 1460 (IPv4) / 1440 (IPv6).
* Congestion control: **NewReno** (RFC 5681 + RFC 6582, initial window 10
  segments, byte counting), with SACK-based loss recovery when SACK was
  negotiated (RFC 6675, simplified).
* Retransmission timer per RFC 6298 (SRTT/RTTVAR, Karn, 1 s minimum,
  backoff to 60 s); 6 SYN and 8 data retries; zero-window probes.
* RFC 5961 challenge ACKs; non-blocking sockets (EAGAIN, EINPROGRESS +
  SO_ERROR); `shutdown`; `poll` wake-ups.
* Not implemented: timestamps, keep-alives, urgent data, Nagle, SYN
  cookies, simultaneous open.

## Fragment reassembly (1.5)

IPv4 and IPv6 share one table of 8 datagrams. Overlapping fragments drop
the whole datagram (and its later fragments) except for exact repeats;
misaligned, oversized and inconsistent fragments are refused; 30 s / 60 s
timeouts; the oldest datagram is evicted when the table is full. Counters
in `ifconfig -s`. Details: D-1.5-6.

## Packet filter (1.5)

```
pfctl -n -f FILE      check a rule file
pfctl -f FILE -e      load it and enable filtering
pfctl -d              disable
pfctl -s rules | states | info
pfctl -F states
```

Rule syntax (a subset of OpenBSD pf; `/system/etc/pf.conf` is an
annotated example; `/home/pf.conf` is loaded and enabled at boot):

```
set default block
pass out all keep state
pass in proto tcp to any port 22
block in quick inet6 from fec0::/64 to any port 7000:7010
```

The last matching rule decides unless one says `quick`. `pass` keeps
state, so replies return without a rule. Neighbor discovery and the DHCP
client always pass. A blocked outgoing packet fails the system call with
EPERM. No NAT, logging, tables or anchors (D-1.5-8).

## System calls, libc and programs

Sockets are process file descriptors. 1.5 adds SYS_SOCKET2..SYS_PF
(240-253, [syscalls.md](syscalls.md)) and the BSD socket API in Aurora's
libc: `socket`, `bind`, `listen`, `accept4`, `connect`, `send`/`recv`
(`MSG_PEEK`, `MSG_DONTWAIT`), `sendto`/`recvfrom`, `sendmsg`/`recvmsg`,
`getsockname`/`getpeername`, `getsockopt`/`setsockopt` (`SO_ERROR`,
`IPV6_V6ONLY`, `TCP_INFO` with Aurora's `struct aurora_tcpinfo`, ...),
`shutdown`, `inet_pton`/`inet_ntop`, `getaddrinfo` (A and AAAA; IPv6
first when a global IPv6 address exists), `getnameinfo` (numeric),
`gethostbyname`, `readv`/`writev`, `getrandom`, `syslog` (to stderr).
`AURORA_NAMESERVER=addr:port` or `[v6]:port` overrides the DNS server.

| Program | Does |
|---|---|
| `ifconfig [-s]` (also a Terminal command) | IPv4 and IPv6 addresses, router, DNS; `-s` adds IPv6, reassembly and TCP counters |
| `ping [-6] HOST [N]` | ICMP / ICMPv6 echo |
| `nslookup [-6] NAME [SERVER[:PORT]]` | A or AAAA lookup; the server may be `[v6]:port` |
| `fetch [-v] URL [FILE]` | HTTP/1.1 GET over IPv4 or IPv6 (`http://[fec0::2]:8080/`); `-v` prints the addresses used; no TLS yet |
| `tcpserv [-4\|-6] [-n N] PORT` | TCP echo server (dual-stack by default) |
| `udpserv [-n N] [-e TEXT] PORT` | UDP server answering length and CRC of each datagram |
| `pfctl` | packet filter control |
| `netwait [-4\|-6] [SECONDS]` | wait for an address |
| `dbclient`, `dropbearkey` | the Dropbear SSH client and key generator (2026.94, D-1.5-10) |
| `dbselftest` | known-answer tests of Dropbear's cryptography |
| `netgate`, `tcpecho`, `udpecho` | test helpers |

SSH example: `dbclient -p 2222 user@10.0.2.2 'uname -a'`; with a key:
`dropbearkey -t ed25519 -f /home/id_ed25519`, then `dbclient -i
/home/id_ed25519 ...`. Host keys are stored in `/home/.ssh/known_hosts`.
**Until 0.9 is merged, keys generated on Aurora come from a weak random
source.**

## Tests

* `tools/network_test.py` (0.4): DHCP, ping, DNS, UDP, TCP echo, HTTP,
  errors, killing a blocked `recv` - unchanged, still passing.
* `tools/network2_test.py` (1.5): IPv6-only HTTP fetch, listen/accept,
  the packet filter, fragment reassembly (slirp and crafted fragments on a
  fake link), TCP window scaling/SACK/fast retransmit against a scripted
  peer, the SSH session, TCP throughput against the 1.0 baseline,
  and the fuzz replay. Details in [testing.md](testing.md).
* `tools/net_fuzz.py`: six fuzz targets (D-1.5-9).

## Not implemented

DHCPv6, MLD, IPv6 redirects and ICMPv6 errors; IPv4 options; sending
fragments (UDP datagrams larger than the MTU are refused with EMSGSIZE);
multiple NICs and routing tables; TLS (0.9); an SSH server; Wi-Fi
([wifi-evaluation.md](wifi-evaluation.md)).
