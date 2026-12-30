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
from make_demo_dmr import babble  # noqa: E402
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


dmr()
print(f"{bad} failures")
sys.exit(bad > 0)
