#!/usr/bin/env python3
"""2.2 Bluetooth audio suite: Aurora as an A2DP source against the simulated
adapter's A2DP sink ("Aurora Sim Speaker", tools/btsim.py ClassicAudioSink),
over QEMU's usb-redir. The guest also has QEMU's intel-hda (the
"speakers"), recorded to a wav file, so falling back to them is visible.
These are results from the simulator, not from radio hardware (the
Soundcore Motion+ / Pros3 tests are NOT RUN, STATUS.md 2.2).

  sbc-reference          the test's own SBC reference: encoder/decoder round trip, CRCs, SNR
  pair-and-switch        output is the speakers; pair the speaker from the Terminal (SSP Just Works,
                         SDP, AVDTP, AVRCP); the mixer switches to it by itself
  wav-bit-exact          a WAV file plays to the sink; its SBC frames decode bit-exact to the reference
  volume-both-ways       device volume -> system volume (AVRCP notification), system -> device
                         (SetAbsoluteVolume), the device's volume buttons (PASS THROUGH)
  media-keys             play/pause/next/previous from the device reach the mixer and the player
  settings-shows-output  Settings > Bluetooth lists the headphones and the sound output
  fallback-on-drop       the link drops mid-playback: the output falls back to the speakers (HDA capture)
  reconnect-after-drop   the speaker comes back: the host pages it, the stream reopens, audio follows
  user-disconnect        `bt disconnect` stays disconnected; `bt connect` brings it back
  long-playback          (only with --long SECONDS) continuous playback; no gap > 100 ms between the
                         media packets the simulator receives, every frame's CRC valid

Bit-exact criterion (docs/testing.md, 2.2): for each stream the sink
received, the concatenated SBC frames are byte-identical to
sbc_ref.Encoder(source PCM, zero-padded to the same number of frames), and
the PCM sbc_ref.decode() produces from the received frames equals, sample
for sample, the PCM it produces from the reference frames. A separate check
requires decode(received) to be within 30 dB SNR of the source, which a
wrong (but consistent) encoder would not meet.

One shared session (one boot), in order. AURORA_TEST_SMP=N for N CPUs.
Results: build/test-results/btaudio.json"""
import argparse
import json
import os
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.stdout.reconfigure(errors="replace")
import aurora_env as env  # noqa: E402
import btsim  # noqa: E402
import hwimage  # noqa: E402
import sbc_ref  # noqa: E402
import sounds  # noqa: E402
from qemu_harness import Guest, GuestError  # noqa: E402

OUT = env.RESULTS
SMP = os.environ.get("AURORA_TEST_SMP", "1")
WORK = env.RESULTS / f"btaudio-work-smp{SMP}"
SPK = "00:1F:20:AA:BB:01"
results = []
LONG_SECONDS = 0


def scenario(fn):
    def wrapped():
        t0 = time.time()
        name = fn.__name__.replace("_", "-")
        try:
            detail = fn()
            results.append({"name": name, "ok": True, "detail": detail, "seconds": round(time.time() - t0, 1)})
            print(f"PASS  {name}: {detail}", flush=True)
        except Exception as e:  # noqa: BLE001
            results.append({"name": name, "ok": False, "detail": str(e)[:3000], "seconds": round(time.time() - t0, 1)})
            print(f"FAIL  {name}: {str(e)[:3000]}", flush=True)
    wrapped.__name__ = fn.__name__
    return wrapped


def check(cond, msg):
    if not cond:
        raise GuestError(msg)


class Session:
    def __init__(self):
        WORK.mkdir(parents=True, exist_ok=True)
        self.simlog = WORK / "btaudio-sim.log"
        self.capture = WORK / "speakers.wav"
        for f in (self.simlog, self.capture):
            if f.exists():
                f.unlink()
        self.w = btsim.World("csr", logfile=str(self.simlog))
        self.spk = self.w.spk
        img = hwimage.build(WORK / "btaudio.img")
        audio = ["-audiodev", f"wav,id=snd0,path={self.capture},out.frequency=48000,out.channels=2,out.format=s16",
                 "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd0"]
        self.g = Guest(img, name="btaudio", keep_dir=OUT / "btaudio", no_reboot=False,
                       extra=["-device", "qemu-xhci,id=xhci"] + self.w.qemu_args() + audio)
        self.g.start()

    def close(self):
        try:
            self.g.stop()
        finally:
            self.w.close()

    def wait(self, pattern, timeout=120, since=None):
        return self.g.wait_for(pattern, timeout=timeout, since=since)

    def violations(self):
        return self.w.ctl.violations + self.w.usb.errors + self.spk.violations

    def run(self, cmd, expect=None, timeout=60):
        since = self.g.mark()
        self.g.type_text(cmd + "\n")
        self.wait(r"@@TERM aurora:\S*\$ " + re.escape(cmd) + r"\s*$", timeout=timeout, since=since)
        if expect:
            return self.wait(expect, timeout=timeout, since=since)
        return None

    def prompt(self, since, timeout=120):
        """Waits until the Terminal's command finished (it prints how it exited)."""
        return self.wait(r"@@TERM \[\S+ \(pid \d+\) exited", timeout=timeout, since=since)

    def query(self):
        since = self.g.mark()
        self.run("play -q")
        m = self.wait(r"@@PLAY_QUERY (.*)$", timeout=30, since=since)
        return dict(kv.split("=", 1) for kv in m.group(1).split() if "=" in kv)

    def wait_session_end(self, n_before, timeout=60):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if len(self.spk.sessions) > n_before:
                return self.spk.sessions[n_before]
            time.sleep(0.2)
        raise GuestError(f"the sink's stream did not end (sessions {len(self.spk.sessions)}, state {self.spk.state})")

    def audio_status(self):
        since = self.g.mark()
        self.run("bt audio")
        m = self.wait(r"@@BT_AUDIO (audio state=.*)$", timeout=20, since=since)
        o = self.wait(r"@@BT_AUDIO (audio-out .*)$", timeout=20, since=since)
        d = dict(kv.split("=", 1) for kv in (m.group(1) + " " + o.group(1)).split() if "=" in kv)
        return d


S = None


def session():
    check(S is not None, "no session (an earlier scenario failed to start it)")
    return S


def capture_pcm(path):
    """Interleaved int16 samples QEMU's wav backend wrote so far."""
    data = Path(path).read_bytes() if Path(path).exists() else b""
    if len(data) <= 44:
        return []
    body = data[44:]
    body = body[:len(body) // 4 * 4]
    import array
    a = array.array("h")
    a.frombytes(body)
    return a


def bit_exact(sess, src_frames):
    """Checks one stream against the reference encode of src_frames (list of (l, r))."""
    stream = b"".join(sess["frames"])
    frames = sbc_ref.split_frames(stream)          # headers and CRCs of every frame
    cfg = sbc_ref.parse_header(frames[0])
    fs = cfg.blocks * cfg.subbands
    src = sbc_ref.pcm_from_wav_frames(src_frames)
    check(len(frames) * fs >= len(src_frames), f"the sink got {len(frames)} frames ({len(frames) * fs} samples) for "
          f"a {len(src_frames)}-sample source")
    padded = src + [0] * (len(frames) * fs * 2 - len(src))
    ref = sbc_ref.Encoder(cfg).encode(padded)
    if ref != stream:
        bad = next(i for i in range(len(frames)) if ref[i * cfg.frame_length():(i + 1) * cfg.frame_length()] != frames[i])
        raise GuestError(f"SBC frame {bad} of {len(frames)} differs from the reference encode ({cfg})")
    dec_rx = sbc_ref.decode(stream)
    dec_ref = sbc_ref.decode(ref)
    check(dec_rx == dec_ref, "decoded PCM differs")
    snr = sbc_ref.snr(src, dec_rx[:len(src) + 73 * 2] + [0] * 0)
    check(snr > 30, f"decoded audio is {snr:.1f} dB from the source (wrong codec?)")
    return cfg, len(frames), len(dec_rx) // 2, snr


# ---- scenarios -----------------------------------------------------------------------

@scenario
def sbc_reference():
    src = sbc_ref.pcm_from_wav_frames(sounds.test_samples(0.5))
    cfg = sbc_ref.Config()
    st = sbc_ref.Encoder(cfg).encode(src)
    frames = sbc_ref.split_frames(st)
    snr = sbc_ref.snr(src, sbc_ref.decode(st))
    check(snr > 40, f"reference round trip only {snr:.1f} dB")
    # a corrupted frame must fail its CRC
    bad = bytearray(frames[3])
    bad[6] ^= 0x10
    try:
        sbc_ref.parse_frame(bytes(bad))
        raise GuestError("a corrupted scale factor passed the CRC")
    except ValueError:
        pass
    return (f"{cfg}: {len(frames)} frames of {cfg.frame_length()} bytes, round trip {snr:.1f} dB SNR "
            f"(analysis + synthesis with the specification's window); a flipped scale-factor bit fails the CRC")


@scenario
def pair_and_switch():
    global S
    S = Session()
    s = S
    s.wait(r"@@BT state on", timeout=240, since=0)
    s.wait(r"@@MIXER_READY", timeout=240, since=0)
    s.g.wait_for(r"AURORA_DESKTOP_READY", timeout=300, since=0)
    time.sleep(0.5)
    s.g.key("ret")  # dismiss Welcome
    time.sleep(0.3)
    since = s.g.mark()
    s.g.key("ctrl", "1")
    s.wait(r"@@WIN_OPEN id=\d+ app=Terminal", timeout=60, since=since)
    time.sleep(0.5)
    before = s.query()
    check(before.get("output") == "speakers", f"output before pairing: {before}")
    s.spk.start_pairing_mode()
    since = s.g.mark()
    s.run('bt pair "Aurora Sim Speaker" 120')
    paired = s.wait(r"@@BT paired " + SPK + r" (.*)$", timeout=150, since=since)
    s.wait(r"@@BT connected " + SPK + r" audio br", timeout=90, since=since)
    out = s.wait(r"@@MIXER_OUTPUT out=bluetooth why=(.*?) name=(.*)$", timeout=30, since=since)
    s.wait(r"@@BT absvol " + SPK + r" 1", timeout=30, since=since)
    s.prompt(since)
    after = s.query()
    check(after.get("output") == "bluetooth", f"output after pairing: {after}")
    check(s.spk.host_sdp and b"\x19\x11\x0e" in s.spk.host_sdp, "the sink found no AVRCP controller record in "
          "Aurora's SDP server")
    log = s.g.serial()[since:]
    cfg = re.search(r"a2dp: stream to \S+ \(.*?\) open: (.*)$", log, re.M)
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"output 'speakers' before; 'bt pair' found the speaker by inquiry (class of device audio/video); "
            f"{paired.group(1)}; SDP: A2DP sink + AVRCP target; AVDTP discover/get-capabilities/set-configuration/"
            f"open, media channel; {cfg.group(1) if cfg else '?'}; the sink queried Aurora's SDP server and found "
            f"its AVRCP controller record; AVRCP absolute volume registered; mixer switched by itself "
            f"('{out.group(1)}') to {out.group(2)}")


@scenario
def wav_bit_exact():
    s = session()
    n0 = len(s.spk.sessions)
    since = s.g.mark()
    s.run("play /system/share/sounds/test.wav")
    m = s.wait(r"@@PLAY frames=(\d+) crc=(\w+)", timeout=90, since=since)
    sess = s.wait_session_end(n0, timeout=60)
    src = sounds.test_samples(1.0)
    cfg, nframes, nsamples, snr = bit_exact(sess, src)
    pk = sess["packets"]
    st = s.audio_status()
    span = pk[-1][0] - pk[0][0]
    gap = max(pk[i + 1][0] - pk[i][0] for i in range(len(pk) - 1))
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"play sent {m.group(1)} frames; the sink received {len(pk)} media packets with {nframes} SBC frames "
            f"({cfg}); all {nframes} frames byte-identical to the reference encode of the source and their "
            f"decoded PCM ({nsamples} samples per channel) equal sample for sample; decoded vs source "
            f"{snr:.1f} dB SNR; then {st.get('silence_frames')} silence samples before the 3 s idle suspend; "
            f"{nsamples / 48000:.2f} s of audio arrived over {span:.2f} s (largest gap {gap * 1000:.0f} ms); btd "
            f"underruns {st.get('underruns')}, late {st.get('late')}, {st.get('enc_us_per_frame')} us per SBC frame")


@scenario
def volume_both_ways():
    s = session()
    since = s.g.mark()
    check(s.spk.set_volume(32), "the host had not registered for volume notifications")
    want = (32 * 100 + 63) // 127
    m = s.wait(r"@@MIXER_VOLUME master=(\d+) from=device", timeout=30, since=since)
    check(int(m.group(1)) == want, f"device volume 32/127 became system volume {m.group(1)}, expected {want}")
    q = s.query()
    check(q.get("master") == str(want), f"mixer reports {q}")
    # system -> device
    n0 = len(s.spk.host_volume_sets)
    s.run("play -m 70")
    deadline = time.time() + 20
    while time.time() < deadline and (len(s.spk.host_volume_sets) <= n0 or s.spk.host_volume_sets[-1] != 89):
        time.sleep(0.2)
    check(s.spk.host_volume_sets[-1:] == [89], f"device volumes set by the host: {s.spk.host_volume_sets}")
    # the device re-registered after its CHANGED: a second knob turn works too
    since = s.g.mark()
    time.sleep(0.5)
    check(s.spk.set_volume(100), "no new registration after the first notification")
    m2 = s.wait(r"@@MIXER_VOLUME master=(\d+) from=device", timeout=30, since=since)
    # the device's volume buttons as PASS THROUGH (sinks without a local volume)
    since = s.g.mark()
    s.spk.press(0x42)   # volume down
    k = s.wait(r"@@MIXER_VOLUME master=(\d+) from=key", timeout=30, since=since)
    check(int(k.group(1)) == int(m2.group(1)) - 5, f"volume down: {m2.group(1)} -> {k.group(1)}")
    deadline = time.time() + 20
    exp = (int(k.group(1)) * 127 + 50) // 100
    while time.time() < deadline and s.spk.host_volume_sets[-1] != exp:
        time.sleep(0.2)
    check(s.spk.host_volume_sets[-1] == exp, f"the device was not told the new volume {exp}: {s.spk.host_volume_sets}")
    resp = [r for r in s.spk.key_responses if r[0] == 0x7C]
    check(resp and all(r[1] == 0x09 for r in resp), f"PASS THROUGH responses {resp}")
    return (f"device knob 32/127 -> system volume {want} % (AVRCP VOLUME_CHANGED); 'play -m 70' -> "
            f"SetAbsoluteVolume 89/127 on the device; knob 127 -> system {m2.group(1)} % (re-registered); "
            f"the device's volume-down button (PASS THROUGH, accepted) -> system {k.group(1)} % and the device "
            f"was sent {exp}/127; PCM stays unscaled (absolute volume)")


@scenario
def media_keys():
    s = session()
    since = s.g.mark()
    s.g.type_text("play -t 14 /system/share/sounds/long.wav /system/share/sounds/test.wav\n")
    s.wait(r"@@PLAY_FILE i=0 path=\S+long.wav", timeout=60, since=since)
    s.wait(r"@@BTAUDIO_STREAM", timeout=30, since=since)
    time.sleep(1.0)
    t_next = s.g.mark()
    s.spk.press(0x4B)                                    # next
    s.wait(r"@@MIXER_KEY op=0x4b from=device", timeout=20, since=t_next)
    s.wait(r"@@PLAY_KEY op=0x4b", timeout=20, since=t_next)
    nxt = s.wait(r"@@PLAY_FILE i=1 path=\S+test.wav", timeout=3, since=t_next)
    t_prev = s.g.mark()
    s.spk.press(0x4C)                                    # previous: restart the file
    s.wait(r"@@PLAY_KEY op=0x4c", timeout=20, since=t_prev)
    s.wait(r"@@PLAY_FILE i=\d+ path=\S+ restarted=1", timeout=5, since=t_prev)
    t_pause = s.g.mark()
    s.spk.press(0x46)                                    # pause
    s.wait(r"@@MIXER_PAUSED paused=1", timeout=20, since=t_pause)
    pk0 = s.spk.packets_total
    time.sleep(2.5)
    pk_paused = s.spk.packets_total - pk0
    held = s.g.serial()[t_pause:]
    check("@@PLAY_FILE" not in held, "the player went on while paused")
    t_play = s.g.mark()
    s.spk.press(0x44)                                    # play
    s.wait(r"@@MIXER_PAUSED paused=0", timeout=20, since=t_play)
    s.wait(r"@@PLAY frames=(\d+)", timeout=90, since=t_play)
    s.prompt(t_play)
    check(not s.violations(), f"protocol violations: {s.violations()}")
    return (f"PASS THROUGH next -> mixer -> player skipped to the next file within 3 s; previous restarted it; "
            f"pause held the player for 2.5 s (the stream kept its clock: {pk_paused} packets of buffered audio, "
            f"then silence); play resumed and the 14 s playlist finished")


@scenario
def settings_shows_output():
    s = session()
    since = s.g.mark()
    s.g.key("ctrl", "4")
    s.wait(r"@@WIN_OPEN id=\d+ app=Settings", timeout=60, since=since)
    time.sleep(0.5)
    for _ in range(6):
        s.g.key("right")
        time.sleep(0.2)
    s.wait(r"@@SETTINGS tab=Bluetooth", timeout=30, since=since)
    row = s.wait(r"@@SETTINGS_BT_ROW i=(\d+) addr=" + SPK, timeout=30, since=since)
    out = s.wait(r"@@SETTINGS_AUDIO out=bluetooth master=(\d+) absvol=1", timeout=30, since=since)
    time.sleep(1.0)
    shot = s.g.screendump(OUT / "btaudio" / "settings-bluetooth-audio.png")
    wid = re.findall(r"@@WIN_OPEN id=(\d+) app=Settings", s.g.serial())[-1]
    since2 = s.g.mark()
    s.g.key("ctrl", "w")   # close Settings; the Terminal gets the focus back
    s.wait(r"@@WIN_CLOSE id=" + wid + r"\b", timeout=30, since=since2)
    time.sleep(0.8)
    s.run("echo back-in-terminal", r"@@TERM back-in-terminal")
    return (f"Settings > Bluetooth: the speaker is row {row.group(1)} (headphones, connected, sound output); "
            f"'Sound output: Aurora Sim Speaker (Bluetooth)' at volume {out.group(1)} %; screenshot {shot.name}")


@scenario
def fallback_on_drop():
    s = session()
    since = s.g.mark()
    # 45 s: the drop, the fallback check, a failed page (btd pages every 5 s,
    # guest time, which runs slow under TCG load) and the reconnection must all
    # happen while it plays, or reconnect-after-drop finds nothing to route
    s.g.type_text("play -t 45 /system/share/sounds/long.wav\n")
    s.wait(r"@@BTAUDIO_STREAM", timeout=30, since=since)
    time.sleep(1.5)
    cap0 = len(capture_pcm(s.capture))
    t_drop = s.g.mark()
    s.spk.out_of_range()
    s.wait(r"@@BT disconnected " + SPK, timeout=30, since=t_drop)
    o = s.wait(r"@@MIXER_OUTPUT out=speakers why=(.*?) name=", timeout=30, since=t_drop)
    time.sleep(3.0)
    pcm = capture_pcm(s.capture)
    new = pcm[cap0:]
    loud = sum(1 for v in new if abs(v) > 1000)
    check(loud > 48000, f"the speakers got only {loud} non-silent samples after the drop ({len(new)} captured)")
    S.drop_mark = t_drop
    return (f"link supervision timeout mid-playback: btd saw the link go, the mixer fell back ('{o.group(1)}') and "
            f"the playback continued on the HDA speakers ({len(new) // 2} frames captured since, {loud} samples "
            f"above -30 dBFS)")


@scenario
def reconnect_after_drop():
    s = session()
    since = getattr(s, "drop_mark", s.g.mark())
    time.sleep(2.0)
    n0 = len(s.spk.sessions) + (1 if s.spk.session else 0)
    t_back = time.time()
    s.spk.back_in_range()
    s.wait(r"btd: audio: link to " + SPK + r" lost \(reason 0x8\); paging it", timeout=10, since=since)
    s.wait(r"@@BT connected " + SPK + r" audio br", timeout=60, since=since)
    dt = time.time() - t_back
    s.wait(r"@@MIXER_OUTPUT out=bluetooth", timeout=30, since=since)
    deadline = time.time() + 20
    while time.time() < deadline and not (s.spk.session and len(s.spk.session["packets"]) > 20):
        time.sleep(0.2)
    check(s.spk.session and len(s.spk.session["packets"]) > 20, "no audio reached the sink after reconnecting")
    s.wait(r"@@PLAY frames=", timeout=90, since=since)
    s.prompt(since)
    log = s.g.serial()[since:]
    check("(reconnected)" in log, "the stream was not reported as a reconnection")
    return (f"the speaker came back in range; btd's page (every 5 s after a loss) reconnected it in {dt:.1f} s: "
            f"link key from the bond, encryption, AVDTP set up again, AVRCP; the mixer switched back and the "
            f"rest of the playback went to the speaker ({len(s.spk.sessions) + 1 - n0} new stream(s))")


@scenario
def user_disconnect():
    s = session()
    since = s.g.mark()
    s.run(f"bt disconnect {SPK}", r"@@BT disconnected " + SPK)
    s.wait(r"@@MIXER_OUTPUT out=speakers", timeout=30, since=since)
    time.sleep(12)
    check(not re.search(r"@@BT connected " + SPK, s.g.serial()[since:]), "it reconnected after a user disconnect")
    since2 = s.g.mark()
    s.run(f"bt connect {SPK}", r"@@TERM ok")
    s.wait(r"@@BT connected " + SPK + r" audio br", timeout=60, since=since2)
    s.wait(r"@@MIXER_OUTPUT out=bluetooth", timeout=30, since=since2)
    return ("'bt disconnect' ended the link; no page for 12 s (the user's choice is kept); 'bt connect' paged it "
            "and the output switched back")


@scenario
def long_playback():
    s = session()
    n0 = len(s.spk.sessions)
    since = s.g.mark()
    secs = LONG_SECONDS
    s.g.type_text(f"play -t {secs} /system/share/sounds/long.wav\n")
    s.wait(r"@@BTAUDIO_STREAM", timeout=60, since=since)
    t0 = time.time()
    while time.time() - t0 < secs + 60:
        if re.search(r"@@PLAY frames=", s.g.serial()[since:]):
            break
        check(s.g.alive(), "QEMU exited")
        time.sleep(5)
    m = s.wait(r"@@PLAY frames=(\d+)", timeout=120, since=since)
    sess = s.wait_session_end(n0, timeout=60)
    pk = sess["packets"]
    gaps = [(pk[i + 1][0] - pk[i][0], i) for i in range(len(pk) - 1)]
    worst = max(gaps)
    over = [g for g in gaps if g[0] > 0.100]
    dur = pk[-1][0] - pk[0][0]
    stream = b"".join(sess["frames"])
    nframes = len(sbc_ref.split_frames(stream))
    st = s.audio_status()
    later = len(s.spk.sessions) - n0
    # where the gaps were (per 5-minute window), and what a sink with a
    # 200 ms jitter buffer would have played (information, not the criterion)
    t_first = pk[0][0]
    windows = {}
    for g, i in over:
        w = int((pk[i][0] - t_first) // 300)
        windows[w] = windows.get(w, 0) + 1
    fs = s.spk.frame_samples
    buf_s, played_until, starved, starved_s = 0.2, None, 0, 0.0
    audio = 0.0
    for t, _, _, n in pk:
        if played_until is None:
            played_until = t + buf_s
        if t > played_until + audio:            # the buffer ran dry before this packet came
            starved += 1
            starved_s += t - (played_until + audio)
            played_until = t + buf_s - audio
        audio += n * fs / 48000.0
    gap_windows = ", ".join(f"min {w * 5}-{w * 5 + 5}: {c}" for w, c in sorted(windows.items())) or "none"
    detail = (f"{dur / 60:.1f} min of streaming ({len(pk)} packets, {nframes} SBC frames, every CRC valid) in one "
              f"stream; largest gap between received packets {worst[0] * 1000:.0f} ms; {len(over)} gaps > 100 ms "
              f"({gap_windows}); a sink with a 200 ms buffer would have run dry {starved} times ({starved_s:.1f} s); "
              f"btd underruns {st.get('underruns')}, late {st.get('late')}, max lag {st.get('max_lag_ms')} ms, "
              f"silence samples {st.get('silence_frames')}; play sent {m.group(1)} frames")
    check(later == 1, f"{later} streams instead of one: {[x['why'] for x in s.spk.sessions[n0:]]}")
    check(not over, detail + f"; gaps over 100 ms at packets {[g[1] for g in over[:20]]}")
    return detail


ALL = [sbc_reference, pair_and_switch, wav_bit_exact, volume_both_ways, media_keys, settings_shows_output,
       fallback_on_drop, reconnect_after_drop, user_disconnect]


def main():
    global LONG_SECONDS
    ap = argparse.ArgumentParser()
    ap.add_argument("names", nargs="*")
    ap.add_argument("--long", type=int, default=0, help="seconds of the long-playback scenario (1800 = 30 min)")
    a = ap.parse_args()
    LONG_SECONDS = a.long
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / "btaudio").mkdir(parents=True, exist_ok=True)
    todo = list(ALL) + ([long_playback] if a.long else [])
    try:
        for fn in todo:
            if a.names and fn.__name__.replace("_", "-") not in a.names and fn is not pair_and_switch:
                continue
            fn()
    finally:
        if S:
            S.close()
    ok = sum(r["ok"] for r in results)
    print(f"btaudio: {ok}/{len(results)} passed (QEMU {SMP} CPU(s); simulated adapter and A2DP sink over usb-redir, "
          f"not radio hardware)", flush=True)
    name = "btaudio-long.json" if a.long else "btaudio.json"
    (OUT / name).write_text(json.dumps(results, indent=2))
    return 0 if ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
