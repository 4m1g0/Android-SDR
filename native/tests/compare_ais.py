"""Compares the C++ AIS decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_ais.py <web-sdr> <ais_cli>          (<ais_cli>_checked: build with checked indexes)
"""
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.ais import modem, synth  # noqa: E402
from websdr.apps.ais.app import _info  # noqa: E402
from websdr.apps.ais.modem import AisReceiver  # noqa: E402
from websdr.apps.ais.parser import nmea, parse  # noqa: E402
from websdr.apps.ais.tracker import Tracker  # noqa: E402

CLI, FS = sys.argv[2], 1_024_000
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq"
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def run(*args, cli=CLI, stdin=None):
    return subprocess.run([cli, *map(str, args)], check=True, capture_output=True, text=True, input=stdin).stdout.splitlines()


def bursts(iq=None, fs=FS, center=162e6, sizes="65536", cli=CLI):
    """-> [(channel, bits, carrier error, level, SNR, time)], (bad CRC, out of span, load)"""
    if iq is not None:
        iq.tofile(IQ)
    out = [x.split() for x in run("bursts", IQ, fs, center, sizes, cli=cli)]
    return [(c, b, int(f), float(lv), float(s), float(t)) for c, b, f, lv, s, t in out[:-1]], [float(x) for x in out[-1][1:]]


def make_iq(msgs, eb, fs=FS, center=162e6, seed=0, gap=0.04):
    """[(bits, channel, frequency error)] -> one burst every ``gap`` s at random sub-sample times, noise for that Eb/N0 (tests/test_ais.py)."""
    rng = np.random.default_rng(seed)
    n = int((len(msgs) * gap + 0.25) * fs)
    x = np.zeros(n, np.complex64)
    for i, (bits, ch, off) in enumerate(msgs):
        t0 = i * gap + 0.002 + rng.random() * 0.002
        k = np.arange(int(t0 * fs), min(n, int((t0 + gap) * fs)))
        f = modem.CHANNELS[ch] - center + off
        x[k] += 0.1 * synth.burst(bits, k / fs - t0, first=1 - 2 * (i // 2 % 2)) * np.exp(1j * (2 * np.pi * f * k / fs + rng.random() * 6))
    if eb is not None:
        sigma = 0.1 * math.sqrt(fs / modem.BAUD / 10 ** (eb / 10) / 2)
        x += sigma * (rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32))
    return x


def random_msgs(n, off=0.0, seed=0, size=168):
    rng = np.random.default_rng(seed)
    return [("".join(rng.choice(["0", "1"], size)), "AB"[i % 2], off) for i in range(n)]


# ---------------------------------------------------------------- parser and NMEA: random contents of every type and length
rng = np.random.default_rng(1)
lines = []
for t in range(64):
    for n in range(38, 440, 1 if t < 28 else 40):
        b = "".join("01"[int(v)] for v in rng.random(n) < rng.choice([0.1, 0.5, 0.9]))
        lines.append(f"{t:06b}" + b[6:8] + f"{int(rng.integers(1_100_000_000)):030b}" + b[38:])
for mmsi in (1, 2241234, 23212345, 823212345, 111232500, 970123456, 972123456, 974123456, 982240001, 992351234, *rng.integers(1e9, size=3000)):
    lines.append(synth.msg_static(int(mmsi), "NAME ", "C@LL", 1, int(rng.integers(256)), tuple(rng.integers(64, size=4)), (5, 6, 7, 8), 3.3, "D\\E\"F"))
    lines.append(synth.msg_static_b(int(mmsi), "AB"[mmsi & 1], "NAME", 52, "CALL", (1, 2, 3, 4)))
    lines.append(synth.msg_position(int(mmsi), rng.uniform(-91, 91), rng.uniform(-181, 181), rng.uniform(0, 102), rng.uniform(0, 361), 5, int(mmsi) % 16,
                                    int(rng.integers(-128, 128)), 5))
for m in (synth.msg_aircraft(111224000, 1, 2, 4095, 1023, None), synth.msg_long_range(224000001, -12.345, -179.99, 20, 359),
          synth.msg_aid(992240001, 36, -5, "A NAME LONGER THAN TWENTY", 30, virtual=True), synth.msg_safety(970000001, "SART TEST")):
    lines.append(m)
wrong = valid = 0
for bits, got in zip(lines, run("parse", stdin="\n".join(lines) + "\n", cli=CLI + "_checked"), strict=True):
    ref, got = parse(bits), json.loads(got)
    if ref:
        valid += 1
        ref = {**{k: v for k, v in ref.items() if k not in ("repeat", "coarse")}, "nmea": " ".join(nmea(bits, "A", 3))}
    if ref != got:
        wrong += 1
        if wrong < 4:
            print(ref, got, sep="\n")
check(not wrong, f"parser and NMEA: {len(lines)} messages ({valid} valid) of every type and length, {wrong} different")

# ---------------------------------------------------------------- sensitivity
for eb, off in ((30, 0), (14, 2500), (10, 4000), (9, -1500), (8, 0), (7, 1500), (6, -3000), (5, 0)):
    p = c = both = false = 0
    df = []
    for k in range(4):
        msgs = random_msgs(50, off, 10 * eb + k)
        x = make_iq(msgs, eb, seed=10 * eb + k)
        ref, (got, _) = AisReceiver(162e6, FS).process(x), bursts(x)
        sent = {m[0] for m in msgs}
        p, c, both = p + len(ref), c + len(got), both + len({g["bits"] for g in ref} & {g[1] for g in got})
        false += sum(g[1] not in sent for g in got)
        r = {g["bits"]: g for g in ref}
        df += [max(abs(g[2] - r[g[1]]["freq_hz"]) / 100, abs(g[3] - r[g[1]]["level_db"]), abs(g[4] - r[g[1]]["snr_db"])) for g in got if g[1] in r]
    check(c >= p - 2 and not false and max(df) < 0.25, f"Eb/N0 {eb} dB, {off} Hz: C++ {c}, Python {p} of 200 messages, {both} in both, {false} false")

# ---------------------------------------------------------------- rates, centres, blocks
for fs, center in ((1_024_000, 162e6), (1_024_000, 161.7e6), (2_048_000, 162e6), (2_400_000, 162e6), (2_400_000, 162.7e6), (2_048_000, 161.35e6), (1_920_000, 162.3e6),
                   (250_000, 162e6)):
    msgs = random_msgs(24, 300, 5)
    x = make_iq(msgs, 10, fs, center, 5)
    ref = AisReceiver(center, fs).process(x)
    got, (_, _, load) = bursts(x, fs, center)
    ok = len(got) >= len(ref) and {g[1] for g in got} <= {m[0] for m in msgs}
    if fs != FS or center != 162e6:
        ok &= all(bursts(None, fs, center, s)[0] == got for s in ("1000", "65536,7,40001"))
    check(ok, f"{fs / 1e6} MS/s at {center / 1e6} MHz, 10 dB: C++ {len(got)}, Python {len(ref)} of 24, load {100 * load:.1f} %")
x = make_iq(random_msgs(12, 700, 3), 9, seed=3)
got = bursts(x)[0]
sizes = ("1000000", "102400", "1000", "65536,7,40001", "1,33333,2")
check(len(got) >= 10 and all(bursts(None, sizes=s)[0] == got for s in sizes) and bursts(None, sizes="997", cli=CLI + "_checked")[0] == got,
      f"same {len(got)} messages with other block sizes")
rng = np.random.default_rng(6)
msgs = [("".join(rng.choice(["0", "1"], n)), "A", 0.0) for n in (72, 96, 312, 424, 1008, 1064, 168)]
other = [(b[::-1], "B", 900.0) for b, _, _ in msgs]
x = make_iq(msgs, 28, seed=6, gap=0.15) + 0.2 * make_iq(other, None, seed=7, gap=0.15)
ref, got = {(g["ch"], g["bits"]) for g in AisReceiver(162e6, FS).process(x)}, {g[:2] for g in bursts(x, cli=CLI + "_checked")[0]}
check(ref <= got <= {(c, b) for b, c, _ in msgs + other}, f"long messages on both channels at the same time, 28 and 14 dB: C++ {len(got)}, Python {len(ref)} of 14")
check(bursts(np.zeros(FS, np.complex64), center=163e6)[1][1] == 1 and not bursts(None)[0], "out of span, silence")

# ---------------------------------------------------------------- noise and foreign signals
false, load, t = 0, 0, np.arange(4 * FS) / FS
for i in range(20):
    x = 0.05 * (rng.standard_normal(4 * FS, np.float32) + 1j * rng.standard_normal(4 * FS, np.float32))
    if i % 4 == 1:
        x = x + np.exp(1j * (2 * np.pi * -25e3 * t + 3 * np.sin(2 * np.pi * 700 * t))) + np.exp(2j * np.pi * 25.3e3 * t)
    got, st = bursts(x.astype(np.complex64))
    false, load = false + len(got), load + st[2] / 20
check(not false, f"80 s of noise, voice and carriers: {false} messages, load {100 * load:.1f} % of a core")

# ---------------------------------------------------------------- demo traffic: messages, tracks
secs, home, demo = 24, (36.0, -5.6), synth.AisDemo()
x = np.concatenate([0.004 * (rng.standard_normal(FS, np.float32) + 1j * rng.standard_normal(FS, np.float32)) +
                    (0 if (y := demo.render(162e6, FS, np.arange(a, a + FS))) is None else y) for a in range(0, secs * FS, FS)]).astype(np.complex64)
x.tofile(IQ)
rx, tr, ref, alerts = AisReceiver(162e6, FS), Tracker(), [], []
tr.set_home(home)
for a in range(0, len(x), rx.block):
    now = 1e9 + (a + rx.block) / FS
    for f in rx.process(x[a:a + rx.block]):
        m = parse(f["bits"])
        alerts += filter(None, [tr.update(m, now, **{k: f[k] for k in ("ch", "level_db", "snr_db", "freq_hz")})])
        ref.append((f["ch"], m["type"], m["mmsi"], tr.vessels[m["mmsi"]].get("name"), _info(m), nmea(f["bits"], f["ch"])[0][-20:], round(now, 1)))
out = run(IQ, FS, 162e6, 10000, f"home={home[0]},{home[1]}", cli=CLI + "_checked")
load = float(run(IQ, FS, 162e6, 65536)[-1].split()[1])
out = [json.loads(m) for m in out[:-1]]
log = [m for m in out if m["type"] == "message"]
got = [(m["ch"], m["msg"], m["mmsi"], m["name"], m["info"], m["nmea"][0][-20:] if len(m["nmea"]) == 1 else None, round(m["t"], 1)) for m in log]
ref = [r if g[5] else (*r[:5], None, r[6]) for r, g in zip(ref, got)] if len(ref) == len(got) else ref
check(len(got) == len(ref) and all(g[:6] == r[:6] and abs(g[6] - r[6]) < 0.11 for g, r in zip(got, ref)), f"demo traffic, {secs} s: C++ {len(got)}, Python {len(ref)} messages")
snaps = [m for m in out if m["type"] == "vessels"]
last, diff = {v["mmsi"]: v for v in snaps[-1]["list"]}, []
for mmsi, v in tr.vessels.items():
    g = last.get(mmsi, {})
    diff += [(mmsi, k, g.get(k), r) for k, r in v.items() if k not in ("trail", "coarse", "pos_time") and g.get(k) != r
             and not (isinstance(r, float) and abs((g.get(k) or 0) - r) < 0.11)]
al = [m for m in out if m["type"] == "alert"]
check(len(last) == len(tr.vessels) and not diff and len(snaps) in (secs, secs + 1), f"{len(last)} vessels with the same fields as in Python {diff[:5] or ''}")
check([(a["mmsi"], a["kind"], a["title"], a["active"], a["text"]) for a in al] == [(a["mmsi"], a["kind"], a["title"], a["active"], a["text"]) for a in alerts]
      and len(snaps[-1]["alerts"]) == len(tr.alerts), f"{len(al)} alert, load {100 * load:.1f} %\n     stats {snaps[-1]['stats']}")
print("     examples", max(snaps[-1]["list"], key=len), log[0], al[:1], sep="\n     ")
sys.exit(bool(bad))
