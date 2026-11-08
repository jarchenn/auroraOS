#ifndef AURORA_MIXPROTO_H
#define AURORA_MIXPROTO_H
/* Audio service protocol (0.8h, versioned in 1.0b; docs/abi/audio-protocol.md).
 *
 * The mixer listens on the local socket MIX_SOCKET. Every message, in both
 * directions, is one local-socket message that starts with two bytes:
 *
 *   [0] tag      'P' 'V' 'M' 'D' 'S' (client) / 'A' 'd' 's' 'E' (mixer)
 *   [1] version  MIX_PROTO_VERSION: the protocol's major number
 *
 * followed by the tag's payload. A receiver drops a message whose version
 * byte is not MIX_PROTO_VERSION (the mixer answers 'E' with payload
 * MIX_E_VERSION). 1.x may add tags and append to payloads; it never
 * changes what an existing tag means. Messages from before 1.0 had no
 * version byte and are refused. */
#define MIX_SOCKET "system.audio"
#define MIX_PROTO_VERSION 1
#define MIX_HDR 2
/* 'E' payload (one byte) */
#define MIX_E_WINDOW 1  /* more than the window of outstanding 'P' messages */
#define MIX_E_VERSION 2 /* the version byte was not MIX_PROTO_VERSION */
#endif
