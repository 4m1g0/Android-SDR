"""Compares the C++ ADS-B decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_adsb.py <web-sdr> <adsb_cli>        (<adsb_cli>_checked: build with checked indexes)
"""
import json
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.adsb import modes  # noqa: E402
from websdr.apps.adsb.demod import FS, ModeSReceiver  # noqa: E402
from websdr.apps.adsb.synth import (AdsbDemo, encode_airborne_pos, encode_df4, encode_df5, encode_df11, encode_ident,  # noqa: E402
                                    encode_surface_pos, encode_velocity, modulate)
from websdr.apps.adsb.tracker import Tracker  # noqa: E402

CLI = sys.argv[2]
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq"
rng = np.random.default_rng(1)
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def noise(n, rms):
    return ((rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32)) * (rms / np.sqrt(2))).astype(np.complex64)


def py_frames(iq):
    rx = ModeSReceiver()
    return [f["raw"] for a in range(0, len(iq), 131072) for f in rx.process(iq[a:a + 131072], now=a / FS)]


def cpp_frames(iq=None, sizes="65536", cli=CLI):
    if iq is not None:
        np.concatenate((iq, np.zeros(20000, np.complex64))).tofile(IQ)
    return [x.split() for x in subprocess.run([cli, "frames", IQ, sizes], check=True, capture_output=True, text=True).stdout.splitlines()]


def decoder(*args, cli=CLI):
    out = subprocess.run([cli, IQ, str(FS), "1090e6", "65536", *args], check=True, capture_output=True, text=True).stdout.splitlines()
    return [json.loads(x) for x in out if x[0] == "{"], float(out[-1].split()[1])


# ---------------------------------------------------------------- frames without noise, every sample phase
A = 0x40621D
msgs = [encode_airborne_pos(A, 38000, 52.2572, 3.91937, False), encode_ident(0x4840D6, "KLM1023", "A0"), encode_df11(A), encode_velocity(A, 400, 45, 0),
        encode_df5(A, "2000"), encode_df4(A, 12000), encode_surface_pos(A, 40, 90.0, 52.0, 4.0, True), modes.flip(encode_ident(A, "BAW1"), 40)]
want = [m.hex().upper() for m in msgs[:-1]] + [encode_ident(A, "BAW1").hex().upper()]
offs = (0.0, 0.1, 0.25, 0.4, 0.5, 0.6, 0.75, 0.9)
res = [[f[0] for f in cpp_frames(modulate(msgs, gap_us=400, offset_us=o, cfo=7000))] == want for o in offs]
check(all(res), f"clean frames of all kinds and one repaired bit, {sum(res)} of {len(offs)} sample phases")

# ---------------------------------------------------------------- sensitivity
msgs = [encode_airborne_pos(A, 20000 + 25 * i, 52.0 + 0.001 * i, 4.0, bool(i & 1)) for i in range(40)]
sent = {m.hex().upper() for m in msgs}
for snr in (40, 30, 26, 22, 20, 18, 16, 14):
    iq = np.concatenate([modulate(msgs, amp=0.5, gap_us=500, noise=0.5 * 10 ** (-snr / 20), offset_us=float(rng.uniform(0, 0.5)), cfo=float(rng.uniform(-50e3, 50e3)),
                                  seed=100 * snr + k) for k in range(12)])
    p, c = py_frames(iq), [f[0] for f in cpp_frames(iq)]
    false = sum(x not in sent for x in c)
    check(len(c) >= 0.98 * len(p) and false <= sum(x not in sent for x in p), f"SNR {snr} dB: C++ {len(c)}, Python {len(p)} of 480 frames, {false} false")

# ---------------------------------------------------------------- noise
n_false = 0
for _ in range(5):
    n_false += len(cpp_frames(noise(10 * FS, 0.1)))
_, load = decoder()
check(n_false == 0, f"50 s of noise: {n_false} frames, load {100 * load:.1f} % of a core")

# ---------------------------------------------------------------- demo traffic: frames, tracks, blocks
secs, home, demo = 16, (40.4, -3.7), AdsbDemo()
n = 131072
iq = np.concatenate([noise(n, 0.01) + (0 if (y := demo.render(1090e6, FS, np.arange(a, a + n))) is None else y) for a in range(0, secs * FS, n)])
py, cc = py_frames(iq), cpp_frames(iq)
raw = [f[0] for f in cc]
common = sum((Counter(py) & Counter(raw)).values())
check(len(raw) >= len(py) and common >= 0.97 * len(py), f"demo traffic, {secs} s: C++ {len(raw)}, Python {len(py)} frames, {common} in both")
same = [cpp_frames(sizes=s, cli=c) for s, c in (("1000000", CLI), ("1,5000,33,12345", CLI), ("16627,16626", CLI), ("997", CLI + "_checked"))]
strip = lambda fs: [(f[0], f[1], round(float(f[2]) * 1e5)) for f in fs]  # noqa: E731
check(all(len(s) == len(cc) and all(a[:2] == b[:2] and abs(a[2] - b[2]) <= 1 for a, b in zip(strip(s), strip(cc))) for s in same), "same frames with other block sizes")

out, load = decoder("home=40.4,-3.7")
snaps = [m for m in out if m["type"] == "aircraft"]
rx, tr = ModeSReceiver(), Tracker(home=home)
for a in range(0, len(iq), n):
    for f in rx.process(iq[a:a + n], now=a / FS):
        tr.ingest(f, f["t"])
end = len(iq) / FS
ref, got = {a["hex"]: a for a in tr.snapshot(end, False)}, {a["hex"]: a for a in snaps[-1]["list"]}
err = Counter()
for i, p in enumerate(demo.planes):
    g, r = got.get("%06x" % p.icao), ref.get("%06x" % p.icao)
    if not g or not r:
        err["missing"] += 1
        continue
    err["keys"] += set(g) != set(r)
    err["text"] += any(g[k] != r[k] for k in ("flight", "squawk", "category", "emergency", "surface"))
    err["near"] += any(abs(g[k] - r[k]) > t for k, t in (("alt_baro", 200), ("gs", 3), ("track", 5), ("baro_rate", 200), ("lat", 0.02), ("lon", 0.02),
                                                         ("distance_km", 2), ("bearing", 3), ("rssi", 3)))
    lat, lon, alt, gs, trk, vr, dist = p.state(end - g["seen_pos"], demo.centre)
    err["truth"] += abs(g["lat"] - lat) > 0.003 or abs(g["lon"] - lon) > 0.003 or abs(g["distance_km"] - dist) > 1
check(not +err and len(got) == 8, f"tracks: {len(got)} aircraft as in Python and near the true position {dict(+err) or ''}")
st = snaps[-1]["stats"]
check(set(tr.stats(end)) <= set(st) and st["cpr_rejected"] == 0 and len(snaps) in (secs, secs + 1),
      f"{len(snaps)} snapshots, load {100 * load:.1f} % (Python {100 * rx.cpu_fraction():.0f} %)\n     stats {st}")
print("     example", snaps[-1]["list"][0])

# ---------------------------------------------------------------- tracker logic: every frame decoded by both
seq = []
for i in range(60):
    seq += [encode_airborne_pos(A, 1000 + 25 * i, 40.5 + 0.001 * i, -3.6 - 0.001 * i, bool(i & 1)), encode_velocity(A, 200, 6 * i, -64 * i), encode_df11(0x123456),
            encode_surface_pos(0x123456, 30 + i, 5 * i, 40.47 + 0.0001 * i, -3.56, bool(i & 1)), encode_df5(A, "7700" if 20 < i < 40 else "1200")]
    seq += [encode_airborne_pos(A, 5000, -20.0, 100.0, False)] if i == 30 else []            # impossible jump
iq = modulate(seq, amp=0.5, gap_us=10000, noise=0.002)
iq = np.concatenate((iq, noise(FS, 0.002)))                             # the last snapshot sees every frame
iq.tofile(IQ)
out, _ = decoder("home=40.4,-3.7", cli=CLI + "_checked")
rx, tr = ModeSReceiver(), Tracker(home=home)
for a in range(0, len(iq), 16384):
    for f in rx.process(iq[a:a + 16384], now=(a + 16384) / FS):
        tr.ingest(f, f["t"])
end = len(iq) / FS
last = [m for m in out if m["type"] == "aircraft"][-1]
now = last["now"] - 1e9
ref, got, st = {a["hex"]: a for a in tr.snapshot(now, False)}, {a["hex"]: a for a in last["list"]}, last["stats"]
diff = [(h, k, got.get(h, {}).get(k), v) for h, r in ref.items() for k, v in r.items()
        if k not in ("rssi", "seen", "seen_pos", "messages") and got.get(h, {}).get(k) != v
        and not (isinstance(v, float) and abs(got.get(h, {}).get(k) - v) <= {"lat": .0011, "lon": .0011, "bearing": .5}.get(k, .2))]
al = [m for m in out if m["type"] == "alert"]
check(set(got) == set(ref) and not diff and len(al) == 1 == len(tr.emergencies) and al[0]["reason"] == tr.emergencies[0]["reason"],
      f"airborne, surface, emergency and jump: {len(got)} tracks, {st['cpr_rejected']}/{tr.cpr_rejected} positions rejected, {len(al)} alert {diff or ''}")
print("     example", al[:1])

# ---------------------------------------------------------------- hostile traffic: thousands of invented addresses
iq = np.concatenate([modulate([encode_airborne_pos(int(a), 30000, 40, -3, bool(k & 1)) for a in rng.integers(1 << 24, size=500)], gap_us=150) for k in range(12)] + [noise(FS, 0.002)])
iq.tofile(IQ)
out, _ = decoder(cli=CLI + "_checked")
last = [m for m in out if m["type"] == "aircraft"][-1]
check(len(last["list"]) == 1000 and last["stats"]["messages"] > 5000, f"flood of {last['stats']['messages']} invented aircraft: table limited to {len(last['list'])}")
sys.exit(bool(bad))
