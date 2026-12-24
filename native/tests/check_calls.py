"""Two calls at the same time must give two correct recordings, whatever slot is heard.

    <web-sdr>/.venv/bin/python native/tests/check_calls.py <web-sdr> <directory of the test programs>
"""
import json
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import numpy as np

sys.dont_write_bytecode = True
WEB, BIN = sys.argv[1], Path(sys.argv[2])
sys.path[:0] = [WEB, str(Path(__file__).resolve().parent)]
import make_demo_tetra as T  # noqa: E402
from make_demo_dmr import babble  # noqa: E402
from tetra_sdr import codec  # noqa: E402
from websdr.apps.dmr import synth as S  # noqa: E402

FS, CHANNEL, OFF = 1_024_000, 446_156_250, -64_000
TMP = tempfile.TemporaryDirectory(dir=BIN)
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print("ok  " if ok else "FAIL", text, flush=True)


def run(app, iq, *settings, center, tail=2):
    global msgs
    d = Path(tempfile.mkdtemp(dir=TMP.name))
    iq = np.concatenate([iq, np.zeros(FS * tail, np.complex64)]).astype(np.complex64)
    (iq + 1e-4).astype(np.complex64).tofile(d / "iq")
    (d / "calls").mkdir()
    out = subprocess.run([BIN / "calls_test", app, d / "iq", str(FS), str(center), d / "calls", d / "audio", *settings], check=True, capture_output=True, text=True).stdout
    msgs = [json.loads(x) for x in out.split("\n") if x]
    recs = []
    for m in msgs:
        if m["type"] == "recording":
            with wave.open(m["path"]) as w:
                assert (w.getframerate(), w.getnchannels(), w.getsampwidth()) == (8000, 1, 2)
                recs.append((m["call"], np.frombuffer(w.readframes(w.getnframes()), "<i2")))
            assert abs(m["audio_s"] - len(recs[-1][1]) / 8000) < 0.011
    assert len(list((d / "calls").iterdir())) == len(recs), "files left over"
    ends = [m["call"] for m in msgs if m["type"] == "call" and m["event"] == "end"]
    return recs, ends, np.fromfile(d / "audio", np.float32)[::2]


def db(a, b):
    """Error."""
    if len(a) != len(b):
        return 99.0
    a, b = a.astype(float), b.astype(float)
    return 10 * np.log10(np.mean((a - b) ** 2) / np.mean(b ** 2) + 1e-12)


def alike(a, b):
    """Correlation of the spectrograms: mbelib draws the phases at random, so the same voice never has the same samples twice."""
    n = min(len(a), len(b)) // 160 * 160
    x, y = (np.log(np.abs(np.fft.rfft(v[:n].reshape(-1, 160) * np.hanning(160), axis=1)) + 30).ravel() for v in (a, b))
    return np.corrcoef(x, y)[0, 1]


def dmr():
    a, b = S.call(9, 1, 2.52, frames=babble(2.52, 50, 3)), S.call(8, 2, 3.6, frames=babble(3.6, 60, 4))
    mod = lambda one, two, n: 0.1 * S.modulate(S.repeater(one, two, n), FS, OFF)
    both = mod({2: a}, {8: b}, 80)
    ref = {n: heard_before(both, n) for n in (1, 2)}                          # what is heard of each slot
    live = {}
    other = f"channel_hz={CHANNEL}"
    alone = {1: run("dmr", mod({2: a}, {}, 80), other, "slot=2", center=CHANNEL - OFF)[0][0][1], 2: run("dmr", mod({}, {8: b}, 80), other, "slot=1", center=CHANNEL - OFF)[0][0][1]}
    for slot in ("1", "2", "auto"):
        recs, ends, live[slot] = run("dmr", both, f"channel_hz={CHANNEL}", f"slot={slot}", center=CHANNEL - OFF)
        who = {(c["slot"], c["dst"], c["src"], len(p)) for c, p in recs}
        check(who == {(1, 9, 1, 160 * 126), (2, 8, 2, 160 * 180)}, f"DMR, hearing {slot}: two calls at once, recordings {sorted(who)}")
        for c, p in recs:
            n = c["slot"]
            if str(n) == slot or slot == "auto" and n == 1:
                check(db(p, ref[n]) < -60, f"  slot {n}, heard: the same as before, {db(p, ref[n]):.0f} dB")
            else:
                own, wrong = alike(p, ref[n]), alike(p, ref[3 - n])
                check(own > 0.8 and wrong < 0.3 and np.array_equal(p[:12000], alone[n][:12000]) and (slot == "auto" or np.array_equal(p, alone[n])),
                      f"  slot {n}, not heard: the same samples as when it is alone; spectrogram like its own voice {own:.2f}, like the other slot {wrong:.2f}")
    check(all(len(live[k]) == 6 * len(ref[int(k)]) for k in ("1", "2")), "  what is heard has the same length as before")
    # The link control that says who calls, and that it is clear, comes after four superframes with something else.
    late = mod({2: S.call(9, 1, 3.6, headers=0, extra=S.lc_alias("Ana, workshop 12", 0) + [S.lc_gps(40, -3)], frames=babble(3.6, 50, 3))[6:]}, {}, 70)
    recs, _, heard = run("dmr", late, f"channel_hz={CHANNEL}", "slot=1", center=CHANNEL - OFF)
    check(len(recs) == 1 and len(recs[0][1]) > len(heard) / 6 + 4000, f"DMR, late entry: {len(recs[0][1]) / 8000:.2f} s recorded, {len(heard) / 48000:.2f} s heard")
    recs, ends, heard = run("dmr", mod({2: S.call(9, 1, 2.0, so=0x40)}, {8: S.call(8, 2, 2.0, frames=babble(2, 60, 4))}, 60), f"channel_hz={CHANNEL}", "slot=1", center=CHANNEL - OFF)
    check([c["slot"] for c, _ in recs] == [2] and any(c["encrypted"] for c in ends) and not len(heard), "DMR, encrypted: listed and not recorded, the other slot is")
    recs, ends, _ = run("dmr", both[:int(FS * 2)], f"channel_hz={CHANNEL}", "slot=1", "engine=1", center=CHANNEL - OFF, tail=0)
    check(len(recs) == 2 and not ends, f"DMR through the engine, stopped in the middle: both recordings closed, {[round(len(p) / 8000, 2) for _, p in recs]} s")


def heard_before(iq, slot):
    """The decoder of before: the audio of one slot, from its command line."""
    f = Path(TMP.name) / "live"
    np.concatenate([iq, np.zeros(FS * 2)]).astype(np.complex64).tofile(f)
    subprocess.run([BIN / "dmr_cli", f, str(FS), str(CHANNEL - OFF), "32768", f"{f}.f32", f"channel_hz={CHANNEL}", f"slot={slot}"], check=True, capture_output=True)
    return np.round(np.fromfile(f"{f}.f32", np.float32) * 32768).astype(np.int16)


def tetra():
    voice = T.encode_speech(T.speech_like(6.6))
    if voice is None or not codec.binaries():
        print("skip TETRA: no ETSI codec")
        return
    calls = [dict(tn=2, start=100, frames=voice[:50], group=1001, talker=11, id=70, usage=5),
             dict(tn=4, start=140, frames=voice[50:110], group=1002, talker=12, id=71, usage=6),
             dict(tn=3, start=180, frames=voice[:60], group=1003, talker=13, id=72, usage=7, encrypted=1)]
    iq = T.modulate(T.symbols_of(T.cell(calls, 640)), FS, T.CHANNEL - T.CENTER, 300, 10)
    want = {tn: codec.SpeechDecoder().decode(f)[0] for tn, f in ((2, voice[:50]), (4, voice[50:110]))}
    for slot in ("2", "4", "auto"):
        recs, ends, heard = run("tetra", iq, f"channel_hz={T.CHANNEL}", f"slot={slot}", center=T.CENTER)
        who = sorted((c["slot"], c["dst"], c["src"], c["call_id"]) for c, _ in recs)
        check(who == [(2, 1001, 11, 70), (4, 1002, 12, 71)], f"TETRA, hearing {slot}: two calls at once, recordings {who}")
        check(all(np.array_equal(p, want[c["slot"]]) for c, p in recs), "  bit-exact with the ETSI programs")
        check(slot == "auto" or len(heard) == 6 * len(want[int(slot)]), "  what is heard has the length of its call")
        enc = [(c["slot"], c["dst"], c["encrypted"], c["audio_s"]) for c in ends if c["slot"] == 3]
        check(enc == [(3, 1003, True, 0)] and len(ends) == 3, f"  the encrypted one is only listed: {enc}")
        check(all(abs(c["duration"] - n * 0.06) < 0.1 for c, n in zip(sorted(ends, key=lambda c: c["slot"]), (50, 60, 60))),
              f"  durations {[c['duration'] for c in ends]}")


def talkers():
    """A new talker in the same call, without a pause: two recordings."""
    voice = T.encode_speech(T.speech_like(6.6))
    if voice is None:
        return
    one = dict(tn=2, start=100, frames=voice[:40], group=1001, talker=11, id=70, usage=5)
    two = dict(tn=2, start=100 + 4 * 43, frames=voice[40:80], group=1001, talker=12, id=71, usage=6)
    iq = T.modulate(T.symbols_of(T.cell([one, two], 560)), FS, T.CHANNEL - T.CENTER, 0, 10)
    recs, _, _ = run("tetra", iq, f"channel_hz={T.CHANNEL}", "slot=1", center=T.CENTER)
    got = [(c["src"], len(p)) for c, p in recs]
    check(got == [(11, 19200), (12, 19200)], f"TETRA, two talkers in a row, nobody listening: {got}")
    # The set-up of an encrypted call arrives when it has been on the air for a while: what was recorded goes.
    late = [b.copy() for b in T.cell([dict(one, start=60)], 400)]
    says = T.cell([dict(tn=2, start=60 + 80, frames=[], group=1001, talker=11, id=70, usage=5, encrypted=1)], 400)
    for i in range(60 + 60, 60 + 84, 4):
        late[i // 4 * 4] = says[i // 4 * 4]
    recs, ends, _ = run("tetra", T.modulate(T.symbols_of(late), FS, T.CHANNEL - T.CENTER, 0, 10), f"channel_hz={T.CHANNEL}", "slot=1", center=T.CENTER)
    most = max(m["call"]["audio_s"] for m in msgs if m["type"] == "call")
    check(not recs and len(ends) == 1 and ends[0]["encrypted"] and not ends[0]["audio_s"] and most > 0.5, f"TETRA, known to be encrypted after {most:.2f} s: nothing is kept")


dmr()
tetra()
talkers()
print(f"{bad} failures")
sys.exit(bad > 0)
