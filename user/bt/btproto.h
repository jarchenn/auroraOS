/* The btd control protocol (2.1f): newline-terminated text lines on the
 * local socket "bt". Requests:
 *   status                      -> "adapter ...", "device ..." lines, then "end"
 *   subscribe | agent           -> "ok"; afterwards "event <line>" lines arrive
 *   power on|off, discover on|off
 *   pair ADDR, forget ADDR, disconnect ADDR
 *   passkey ADDR NNNNNN, confirm ADDR yes|no      (agent replies)
 *   l2test ADDR PSM LEN COUNT                     (LE credit-based channel test)
 *   connect ADDR                -> page a paired headset (2.2)
 *   audio                       -> "audio ..." and "audio-out ..." lines, then "end" (2.2)
 * 2.2 events: "connected ADDR audio br", "audio-started|audio-suspended|
 * audio-gone ADDR", "audio-failed ADDR WHY", "volume ADDR N" (0-100, from
 * the device), "absvol ADDR 0|1", "key ADDR play|pause|stop|next|previous|
 * volume-up|volume-down|mute|other". "status" ends with one "audio ..." line.
 * Replies: "ok", "pending" or "error <reason>". Events: "state on ADDR",
 * "state off", "discovery on|off", "device ADDR le|br KIND RSSI NAME",
 * "pairing ADDR", "passkey ADDR NNNNNN", "passkey-request ADDR",
 * "confirm ADDR NNNNNN", "paired ADDR HOW", "pair-failed ADDR WHY",
 * "connected ADDR KIND le|br", "disconnected ADDR REASON", "battery ADDR N",
 * "forgotten ADDR", "bond-lost ADDR". */
#ifndef AURORA_BTPROTO_H
#define AURORA_BTPROTO_H

#define BT_SOCKET "bt"

/* Client helper (btclient.c): connects, sends one request, collects the
 * reply (up to "end"/"ok"/"error"/"pending") into out. Returns 0, or -1 if
 * btd is not running. */
int bt_request(const char *req, char *out, unsigned cap, int timeout_ms);
/* A subscribed, non-blocking connection for events (-1 if btd is down). */
int bt_subscribe(void);

#endif
