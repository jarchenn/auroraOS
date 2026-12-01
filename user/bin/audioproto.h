/* The mixer's protocol on the local socket "system.audio" (0.8h, 2.2).
 * Local sockets keep message boundaries: one write is one message, its
 * first byte the type.
 *
 * Players (any program):
 *   'P' + PCM      signed 16-bit LE stereo frames at 48 kHz (<= 16 KiB),
 *                  answered with 'A' once consumed (keep <= 8 outstanding)
 *   'V' + u8       this client's volume 0-100;  'M' + u8  system volume 0-100
 *   'D'            answered with 'd' when everything sent has played
 *   'S'            answered with 's' + struct aurora_audioinfo + 3 x u64 stats
 *   'Q'            answered with 'q' + one text line: "output=speakers|bluetooth|none
 *                  name=... master=N absvol=0|1 paused=0|1 ..." (2.2)
 *   'K' + u8       a media key (AVRCP operation ids below), as a keyboard would send it
 *   from the mixer: 'k' + u8  a media key for players (next, previous, play, pause)
 *
 * The output sink (2.2, D-2.2-2): btd, while a Bluetooth headset's A2DP
 * stream is open. While a sink is connected all audio goes to it instead
 * of /dev/audio.
 *   'O' + struct audio_sink_hello   "I am the output"; answered with 'o' + u8 system volume
 *   from the mixer: 'p' + PCM       mixed audio, at most AUDIO_SINK_PERIOD frames
 *   'a' + u64      total PCM frames the sink has consumed (cumulative, so a
 *                  lost message costs nothing); the mixer keeps at most
 *                  AUDIO_SINK_WINDOW frames unacknowledged
 *   'F' + u8       absolute volume supported (1: the mixer stops scaling)
 *   'v' + u8       the device changed its volume: the system volume follows
 *   'K' + u8       a button on the device
 *   from the mixer: 'm' + u8        the system volume changed
 *   'X'            the sink is gone (closing the connection means the same)
 * Without absolute volume the mixer applies the system volume to the PCM. */
#ifndef AURORA_AUDIOPROTO_H
#define AURORA_AUDIOPROTO_H
#include <stdint.h>

#define AUDIO_SOCKET "system.audio"
#define AUDIO_RATE 48000
#define AUDIO_SINK_PERIOD 1024  /* frames per 'p' message */
#define AUDIO_SINK_WINDOW 8192  /* frames in flight to the sink: 170.7 ms */

/* media keys: AVRCP PASS THROUGH operation ids */
#define AUDIO_KEY_VOLUP 0x41
#define AUDIO_KEY_VOLDOWN 0x42
#define AUDIO_KEY_MUTE 0x43
#define AUDIO_KEY_PLAY 0x44
#define AUDIO_KEY_STOP 0x45
#define AUDIO_KEY_PAUSE 0x46
#define AUDIO_KEY_PLAYPAUSE 0x47 /* not AVRCP: a single play/pause key (keyboards) */
#define AUDIO_KEY_NEXT 0x4B
#define AUDIO_KEY_PREV 0x4C

struct audio_sink_hello {
    uint32_t rate;
    uint8_t channels;
    uint8_t absvol;   /* the device does absolute volume */
    uint8_t reserved[2];
    char name[40];
    char addr[18];
};

#endif
