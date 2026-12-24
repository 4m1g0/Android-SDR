"""Compares the C++ RDS decoder with the Python original.   compare_rds.py <web-sdr> <rds_cli>"""
import datetime
import json
import subprocess
import sys
import tempfile

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.fm.rds import RdsDecoder  # noqa: E402
from websdr.apps.fm.rds_synth import RdsStream  # noqa: E402

KEYS = ("pi", "ps", "pty", "tp", "ta", "ms", "rt", "clock", "af", "locked")
rng = np.random.default_rng(3)
clock = datetime.datetime(2026, 12, 24, 23, 58, tzinfo=datetime.timezone(datetime.timedelta(hours=1)))
bad = 0


def station(rate, seconds, noise, amplitude=0.027, carrier=57000.0, text="Ñandú y canción: ¿qué tal? 100 % RADIO", rt_period_s=20.0):
    s = RdsStream(pi=0xE2A7, ps="RÁDIO 5 ", rt=[text, "Second text"], pty=10, tp=True, ta=False, af=(88.5, 94.0, 101.6), clock=clock, carrier_hz=carrier,
                  amplitude=amplitude, carrier_phase=0.7, rt_period_s=rt_period_s)
    idx = np.arange(int(rate * seconds))
    x = np.concatenate([s.baseband(a, rate) for a in np.array_split(idx, max(1, len(idx) // 500000))])
    return (x + 0.1 * np.sin(2 * np.pi * 19000 * idx / rate) + 0.3 * np.sin(2 * np.pi * 1000 * idx / rate) + noise * rng.standard_normal(len(idx))).astype(np.float32)


def python(x, rate, block):
    d, last, out = RdsDecoder(rate), None, []
    for a in range(0, len(x), block):
        d.process(x[a:a + block])
        if d.info()["version"] != last:
            last = d.info()["version"]
            out.append((min(a + block, len(x)) / rate, d.info()))
    return out, d.info()


def cpp(x, rate, block):
    with tempfile.NamedTemporaryFile() as f:
        x.tofile(f.name)
        rows = [r.split(" ", 1) for r in subprocess.run([sys.argv[2], f.name, str(rate), str(block)], check=True, capture_output=True, text=True).stdout.splitlines()]
    out = [(float(t), json.loads(j)) for t, j in rows]
    return out[:-1], out[-1][1], out[-1][0]


def when(events, key):
    return next((round(t, 1) for t, i in events if i.get(key)), None)


for name, rate, seconds, kw, block in (
        ("clean", 200000, 12, {"noise": 0.001}, 5461), ("266 kHz", 2400000 / 9, 12, {"noise": 0.01}, 7282), ("other blocks", 200000, 12, {"noise": 0.01}, 997),
        ("carrier +150 Hz", 200000, 12, {"noise": 0.01, "carrier": 57150.0}, 5461), ("noise .05", 200000, 14, {"noise": 0.05}, 5461),
        ("noise .08", 200000, 14, {"noise": 0.08}, 5461), ("noise .12", 200000, 14, {"noise": 0.12}, 5461), ("new text", 200000, 14, {"noise": 0.01, "rt_period_s": 7}, 5461),
        ("no RDS", 200000, 14, {"noise": 0.05, "amplitude": 0.0}, 5461)):
    x = station(rate, seconds, **kw)
    (ep, p), (ec, c, load) = python(x, rate, block), cpp(x, rate, block)
    want = {k: p[k] for k in KEYS if p[k] is not None}
    got = {k: c[k] for k in KEYS if k in c}
    # Against what was sent; the Python decoder is the reference of how much noise must be bearable.
    sent = {} if name == "no RDS" else {"pi": "E2A7", "ps": "RÁDIO 5 ", "pty": 10, "tp": True, "ta": False, "ms": "music", "af": [88.5, 94.0, 101.6], "clock": "2026-12-24T23:58+01:00",
                                        "rt": "Second text" if name == "new text" else "Ñandú y canción: ¿qué tal? 100 % RADIO", "locked": True}
    ok = got == sent if sent and name != "noise .12" else not set(got) & {"pi", "ps", "rt", "clock"} or all(got[k] == sent.get(k) for k in ("pi", "ps", "rt", "clock") if k in got)
    ok = ok and all(k in got for k in want)
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} RDS {name}: ps {when(ep, 'ps')} / {when(ec, 'ps')} s, text {when(ep, 'rt')} / {when(ec, 'rt')} s, ber {p['ber']} / {c['ber']}, load {load * 100:.1f} %",
          "" if want == got else f"\n     python {want}\n     c++    {got}")
sys.exit(bool(bad))
