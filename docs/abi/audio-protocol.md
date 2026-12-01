# Audio-service protocol 1

Definition: `user/bin/mixproto.h`; service: `user/bin/mixer.c` (0.8h, D-0.8-*);
client: `user/bin/play.c`. Frozen constants: `tests/abi/proto-1.0.h`.
Versioning: D-1.0-23. Exercised by `abitest -a` and by `make hardware`
(`hda-wav-playback`) and `make media` (`audio-mix`).

The mixer is the only opener of `/dev/audio`. Clients connect to the local
message socket `system.audio`. Every message in both directions is one
local-socket message:

| Offset | Field |
|---|---|
| 0 | tag (one byte) |
| 1 | version byte: `MIX_PROTO_VERSION` (1) |
| 2 | payload |

A message whose version byte is not 1 (or that is shorter than two bytes)
is answered with `'E'` + `MIX_E_VERSION` and otherwise ignored (test builds
log `@@MIXER_PROTO_DROP`); messages from before 1.0 had no version byte.
1.x may add tags and append to payloads; the version byte only changes
with a new major protocol (2.0).

| Tag | Direction | Payload | Meaning |
|---|---|---|---|
| `P` | client | signed 16-bit little-endian stereo frames at 48 kHz, at most 16 KiB | queue PCM; answered with `A` once consumed. At most 8 `P` messages may be outstanding (`E` + `MIX_E_WINDOW` otherwise) |
| `V` | client | 1 byte, 0-100 | this client's volume (default 100) |
| `M` | client | 1 byte, 0-100 | master volume (default 100) |
| `D` | client | - | answered with `d` when everything this client sent has played |
| `S` | client | - | answered with `s` + `struct aurora_audioinfo` + three `uint64` (bytes written, periods mixed, most clients mixed at once) |
| `A` | mixer | - | one `P` message consumed |
| `d` | mixer | - | drained |
| `s` | mixer | see `S` | statistics |
| `E` | mixer | 1 byte: `MIX_E_WINDOW` (1), `MIX_E_VERSION` (2) | refused |

Tags added in 2.2 (Bluetooth audio; payloads in `user/bin/audioproto.h`), with
the same two-byte header:

| Tag | Direction | Payload | Meaning |
|---|---|---|---|
| `Q` | client | - | answered with `q` + one text line (output, name, volume, absolute volume) |
| `K` | client or sink | 1 byte: media key (AVRCP operation id) | a media key; the mixer passes it to players as `k` |
| `k` | mixer | 1 byte: media key | for players |
| `O` | sink | `struct audio_sink_hello` | "I am the output"; answered with `o` + 1 byte system volume |
| `p` | mixer | PCM, at most `AUDIO_SINK_PERIOD` frames | mixed audio for the sink |
| `a` | sink | `uint64` | total frames consumed |
| `F` | sink | 1 byte | absolute volume supported (1: the mixer stops scaling) |
| `v` | sink | 1 byte, 0-100 | the device changed its volume |
| `m` | mixer | 1 byte, 0-100 | the system volume changed |
| `X` | sink | - | the sink is gone |

Mixing: per period of 1,024 frames each client's samples are scaled by its
volume and the master volume, summed in 32 bits and saturated to 16 bits;
one client at 100/100 comes out bit-exact.
