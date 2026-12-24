"""Compares the C++ antennas application with the Python original: designs, station and level meter.

    <web-sdr>/.venv/bin/python native/tests/compare_antenna.py <web-sdr> <antenna_cli> [random designs per type]     (<antenna_cli>_checked: checked indexes)

Every field of the result of Python is compared, texts included.  Tolerances: see TOL.
"""
import json
import math
import random
import subprocess
import sys
import tempfile
from collections import defaultdict
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.antennas import measure  # noqa: E402
from websdr.apps.antennas.analyse import Model, analyse, swr  # noqa: E402
from websdr.apps.antennas.designs import C0, PRESETS, TYPES, normalise, presets_info, types_info  # noqa: E402
from websdr.apps.antennas.station import CONNECTORS, COAX, NOISE_ENV, station  # noqa: E402
from websdr.apps.lora import synth  # noqa: E402

CLI, FS = sys.argv[2], 1_024_000
RANDOM = int(sys.argv[3]) if len(sys.argv) > 3 else 6
bad = 0
worst = defaultdict(float)


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def batch(lines, cli=CLI):
    out = subprocess.run([cli, "batch"], check=True, capture_output=True, text=True, input="\n".join(lines) + "\n").stdout.splitlines()
    assert len(out) == len(lines)
    r = [x.split(" ", 1) for x in out]
    return [float(t) for t, _ in r], [json.loads(j, parse_constant=lambda c: 1 / 0) for _, j in r]


def line(kind, f, tune, p):
    return f"design\t{kind}\t{f!r}\t{int(tune)}\t" + ";".join(f"{k}={v}" for k, v in p.items())


# ---------------------------------------------------------------- designs
# last place of the rounding in most cases; what depends on iterations or on a band edge between two points has more
TOL = {"z": 0.11, "gain_dbi": 0.011, "efficiency": 2e-4, "peak_el": 1, "peak_az": 1, "axial_ratio_db": 0.11, "front_back_db": 0.11, "beam_el": 1, "beam_az": 1,
       "wavelength_mm": 0.11, "freq_hz": 1, "params": 2e-5, "tuned": 2e-5, "auto": 0, "sweep.f": 1, "sweep.r": 0.02, "sweep.x": 0.02, "sweep": 0.02, "cover": 0.011,
       "pattern": 0.011, "dims": 0.11, "drawing": 0.02, "match": 0.011, "quality": 2e-4, "usable_hz": 1, "bands": 1, "ground": 0}


def differences(a, b, path=""):
    """-> [(path, Python, C++)] of what differs by more than the tolerance; also notes the largest differences."""
    if isinstance(a, dict):
        if not isinstance(b, dict):
            return [(path, a, b)]
        return [d for k in a for d in (differences(a[k], b[k], f"{path}.{k}" if path else k) if k in b else [(f"{path}.{k}", a[k], "missing")])]
    if isinstance(a, list):
        if not isinstance(b, list) or len(a) != len(b):
            return [(path, a, b)]
        return [d for x, y in zip(a, b) for d in differences(x, y, path)]
    if isinstance(a, bool) or not isinstance(a, (int, float)) or not isinstance(b, (int, float)):
        return [] if a == b else [(path, a, b)]
    key = path if path in TOL else path.split(".")[0]
    d = abs(a - b)
    if path.endswith("_az") or path.endswith("el_az"):
        d = min(d, 360 - d) if d <= 360 else d
    if key.startswith("sweep"):
        d /= max(1, abs(a) / 100)
    worst[key] = max(worst[key], d)
    return [(path, a, b)] if d > TOL[key] * 1.0001 else []


def cases():
    rng = random.Random(5)
    for kind, (_, _, spec, tune) in TYPES.items():
        for f in (137.5e6, 433.92e6, 1090e6):
            yield kind, f, {}, False, "meteor" if f < 2e8 else "ism433" if f < 1e9 else "adsb"
        yield kind, 14.2e6, {}, tune is not None, None
        yield kind, 868e6, {"mount": "vertical"} if "mount" in spec else {}, tune is not None, "lora868"
        if "env" in spec:
            yield kind, 145e6, {"env": "perfect ground", "height_m": 3.0, "material": "steel"}, False, "2m"
        for k, s in spec.items():                                         # every option once
            for o in s["options"] if s["kind"] == "choice" and k not in ("coax", "material", "env", "mount") else []:
                if o != s["default"]:
                    yield kind, 403e6, {k: o}, False, "sonde"
        for i in range(RANDOM):
            f = float(round(10 ** rng.uniform(6.8, 9.6)))
            p, lam = {}, C0 / f * 1000
            for k, s in spec.items():
                if rng.random() < 0.45:
                    continue
                if s["kind"] == "choice":
                    p[k] = rng.choice(s["options"])
                elif s["kind"] == "int":
                    p[k] = rng.randint(s["min"], s["max"])
                elif k == "d_mm":
                    p[k] = min(60, max(0.05, round(lam * 10 ** rng.uniform(-4.5, -1.7), 3)))
                elif k == "spacing_mm":
                    p[k] = min(200, max(3, round(lam * rng.uniform(0.005, 0.07), 2)))
                elif k == "loop_mm":
                    p[k] = min(3000, max(20, round(lam * rng.uniform(0.01, 0.1), 1)))
                elif k == "h_mm":
                    p[k] = min(30, max(0.2, round(lam * rng.uniform(0.002, 0.055), 2)))
                elif k == "trim":
                    p[k] = round(rng.uniform(0.9, 1.1), 4)
                elif k == "height_m":
                    p[k] = min(100, max(0.01, round(lam / 1000 * rng.uniform(0.1, 13), 3)))
                else:
                    p[k] = round(rng.uniform(s["min"], s["max"]), 3)
            yield kind, f, p, tune is not None and i % 3 == 0, rng.choice(PRESETS)[0]


def absurd_cases():
    """Limits of the parameters, and what is not a number."""
    rng = random.Random(9)
    for kind, (_, _, spec, tune) in TYPES.items():
        for f in (1e6, 6e9):
            yield kind, f, {}, tune is not None, None
        for _ in range(8):
            p = {}
            for k, s in spec.items():
                wrong = rng.random() < 0.02
                if rng.random() < 0.5:
                    continue
                if s["kind"] == "choice":
                    p[k] = "?" if wrong else rng.choice(s["options"])
                else:
                    p[k] = rng.choice([math.nan, math.inf, -1e300, "x"]) if wrong else rng.choice([s["min"], s["max"]])
            yield kind, rng.choice([1e6, 14e6, 145e6, 1.5e9, 6e9]), p, tune is not None and rng.random() < 0.3, None


def original(c):
    """-> result of Python, and the box in mm that holds the wires of its model"""
    try:
        r = json.loads(json.dumps(analyse(*c)))
        if r["method"] == "estimate":
            return r, None
        w = Model(c[0], c[1], {k: v for k, v in r["params"].items()}).w
        ends = np.concatenate([w.a, w.b]) * 1000
        return r, [ends.min(0).tolist(), ends.max(0).tolist()]
    except (ValueError, ZeroDivisionError) as e:
        return {"error": str(e)}, None


def same_box(box, r):
    q = np.array([p for w in r["drawing"]["wires3d"] if w["cls"] == "wire" for p in w["pts"]])
    return abs(q.min(0) - box[0]).max() < 0.02 and abs(q.max(0) - box[1]).max() < 0.02


def designs(cs, pool):
    lines = [line(k, f, t, {**p, **({"preset": s} if s else {})}) for k, f, p, t, s in cs]
    ms, got = batch(lines)
    want = list(pool.map(original, cs, chunksize=4))
    _, slow = batch(lines[::2], CLI + "_checked")
    again = 0
    for i, (a, b) in enumerate(zip(want, got)):                           # a tuned length may round to the next 0.00001: compare at the same one
        t, u = a[0].get("params", {}).get("trim"), b.get("params", {}).get("trim")
        if t and u and 0 < abs(t - u) < 1.1e-5:
            k, f, p, _, s = cs[i]
            p = {**p, **{x: b["params"][x] for x in ("trim", "tap_pct") if x in b["params"]}}
            cs[i], want[i], again = (k, f, p, False, s), original((k, f, p, False, s)), again + 1
            got[i] = batch([line(k, f, False, {**p, **({"preset": s} if s else {})})])[1][0]
    count, errors, failed, times = defaultdict(lambda: [0, 0]), 0, 0, defaultdict(float)
    for c, (a, box), b, t in zip(cs, want, got, ms):
        kind = c[0]
        times[kind + (" tuned" if c[3] else "")] = max(times[kind + (" tuned" if c[3] else "")], t)
        if "error" in a or "error" in b:
            errors += 1
            ok = a.get("error") == b.get("error") or a.get("error") in ("math domain error", "float division by zero", "division by zero")     # not handled in Python
            failed += a.get("error") != b.get("error")
            d = [] if ok else [("error", a.get("error"), b.get("error"))]
        else:
            d = differences(a, b)
            if box and not same_box(box, b):
                d.append(("wires3d", box, "another"))
            s = b["sweep"]
            if s:                                                         # the two curves that Python leaves to the page
                z = np.array(s["r"]) + 1j * np.array(s["x"])
                for r in (50, 75):
                    w = np.minimum(swr(z, r), 999)
                    e = float((abs(w - s[f"swr{r}"]) / w)[np.array(s["r"]) > 1].max(initial=0))
                    worst["swr curve, relative"] = max(worst["swr curve, relative"], e)
                    d += [("swr", r, e)] if e > 0.02 else []
        count[kind][0] += 1
        count[kind][1] += not d
        for path, x, y in d[:4]:
            print(f"     {c}: {path}: Python {str(x)[:90]}, C++ {str(y)[:90]}")
    for k, (n, good) in count.items():
        check(n == good, f"{k}: {good} of {n} designs equal")
    print(f"     {errors} of them are errors, with the same text except {failed} that Python does not handle")
    print(f"     {again} tuned lengths differed by 0.00001 and were compared at the same length")
    builds = sum(x == y if "error" in x or "error" in y else abs(x["gain_dbi"] - y["gain_dbi"]) < 0.02 and math.dist(x["z"], y["z"]) < 0.2 for x, y in zip(got[::2], slow))
    check(builds == len(slow), f"the build with checked indexes gives the same impedance and gain: {builds} of {len(slow)}")
    print("     largest differences: " + ", ".join(f"{k} {v:.2g}" for k, v in worst.items() if v))
    print("     slowest, ms: " + ", ".join(f"{k} {v:.0f}" for k, v in sorted(times.items(), key=lambda x: -x[1])[:8]) + f"; median {np.median(ms):.0f}")
    check(max(ms) < 1000, "every design in less than 1 s")


def info():
    got = json.loads(subprocess.run([CLI, "info"], check=True, capture_output=True, text=True).stdout)
    want = [{**t, "params": [{"name": k, **s} for k, s in t["params"].items()]} for t in json.loads(json.dumps(types_info()))]
    keep = [{**t, "params": [{k: v for k, v in s.items() if k in ("name", "kind", "label", "default", "options", "min", "max", "unit", "step", "help")} for s in t["params"]]}
            for t in got["types"]]
    check(want == keep, f"info: {len(want)} types with the same parameters")
    check(got["presets"] == presets_info() and [c["name"] for c in got["coax"]] == list(COAX) and got["connectors"] == list(CONNECTORS)
          and got["noise"] == list(NOISE_ENV), "info: presets, cables, connectors, noise")
    return got


# ---------------------------------------------------------------- station
def stations(fields):
    rng = random.Random(3)
    reqs = [{}, {"coax": "nothing"}, {"length_m": 501}, {"distance_km": 36000, "remote_height_m": 3.6e7}, {"remote_w": 0}, {"height_m": 0}]
    for f in fields:
        reqs += [{f["name"]: o} for o in f["options"]] if f["kind"] == "choice" else [{f["name"]: f["min"]}, {f["name"]: f["max"]}]
    for _ in range(300):
        r = {}
        for f in fields:
            if f["kind"] == "choice":
                r[f["name"]] = rng.choice(f["options"])
            elif f["name"] in ("freq_hz", "distance_km", "bandwidth_hz", "remote_height_m"):
                r[f["name"]] = float(f"{math.exp(rng.uniform(math.log(max(f['min'], 0.1)), math.log(f['max']))):.6g}")
            else:
                r[f["name"]] = round(f["min"] + (f["max"] - f["min"]) * rng.random() ** 2, 2)
        reqs.append(r)
    _, got = batch(["station\t\t\t\t" + ";".join(f"{k}={v}" for k, v in r.items()) for r in reqs])
    good, most, texts = 0, 0.0, 0

    def same(a, b):
        nonlocal most, texts
        if isinstance(a, dict):
            return isinstance(b, dict) and set(a) == set(b) and all(same(v, b[k]) for k, v in a.items())
        if isinstance(a, list):
            return len(a) == len(b) and all(same(x, y) for x, y in zip(a, b))
        if isinstance(a, bool) or not isinstance(a, (int, float)):
            texts += 1
            return a == b
        d = abs(a - b) / max(1, abs(a))
        most = max(most, d)
        return d < 1e-3
    for r, b in zip(reqs, got):
        try:
            a = station(r)
        except ValueError as e:
            a = {"error": str(e)}
        ok = same(a, b)
        good += ok
        if not ok:
            print("    ", r, {k: (v, b.get(k)) for k, v in a.items() if not same(v, b.get(k))})
    check(good == len(reqs), f"station: {good} of {len(reqs)} equal (largest difference {most:.1g}, relative or absolute; {texts} texts)")


# ---------------------------------------------------------------- level meter
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq"


def noise(n, db, rng):
    return ((rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32)) * np.float32(10 ** (db / 20) / 2 ** 0.5)).astype(np.complex64)


def tone(n, db, hz=-200e3):
    return (10 ** (db / 20) * np.exp(2j * np.pi * hz * np.arange(n) / FS)).astype(np.complex64)


def meter(x, bw, *sets, block=65536, cli=CLI):
    if x is not None:
        x.astype(np.complex64).tofile(IQ)
    out = subprocess.run([cli, "level", str(IQ), str(FS), "868200000", str(block), "channel_hz=868000000", f"bandwidth_hz={bw}", *sets], check=True,
                         capture_output=True, text=True).stdout.splitlines()
    ms = [json.loads(m) for m in out[:-1]]
    return [m for m in ms if m["type"] == "level"], [m for m in ms if m["type"] == "measured"], float(out[-1].split()[1])


def take(x, mode, bw, **k):
    m, t = measure.LevelMeter(FS, -200e3, bw), measure.Take(mode, **k)
    for i in range(0, len(x), 65536):
        t.feed(m.process(x[i:i + 65536]))
    return t.result


def levels():
    rng = np.random.default_rng(1)
    n = int(2.6 * FS)
    t = np.arange(n) / FS
    pulse = tone(n, -40)
    pulse[FS:FS + FS // 2] *= 10
    over = 1.5 * tone(n, 0) + noise(n, -45, rng)
    steady = {f"carrier of {db} dB": (noise(n, -45, rng) + tone(n, db, -203e3), db) for db in (-10, -40, -62)}
    steady |= {"nothing": (noise(n, -45, rng), None), "overload": (np.clip(over.real, -1, 1) + 1j * np.clip(over.imag, -1, 1), None),
               "a level that moves": (noise(n, -45, rng) + tone(n, -20) * (1 + 0.5 * np.sin(2 * np.pi * 0.7 * t)), None),
               "a message of another": (noise(n, -45, rng) + pulse, -40)}
    lora = synth.modulate(b"beacon", 7, 125000, FS, cfo=2000.0, fc=868.1e6)
    bursts = {}
    for db in (-15, -45):
        x = noise(int(5.2 * FS), -45, rng)
        for a in (0.7, 2.2, 3.7):
            i = int(a * FS)
            x[i:i + len(lora)] += lora * tone(len(lora), db)
        bursts[f"LoRa of {db} dB"] = (x, db)
    bursts["no bursts"] = (noise(int(2.6 * FS), -45, rng), None)
    bursts["a carrier that does not stop"] = (noise(4 * FS, -45, rng) + tone(4 * FS, -20), -20)
    for mode, group, bw in (("continuous", steady, 30e3), ("bursts", bursts, 150e3)):
        for name, (x, db) in group.items():
            k = {"timeout_s": 2.0} if name == "no bursts" else {}
            a = take(x, mode, bw, **k)
            sets = ("kind=steady", "measure=2") if mode == "continuous" else ("kind=bursts", f"measure={k.get('timeout_s', 60)}")
            lv, got, load = meter(x, bw, *sets)
            b = got[0] if len(got) == 1 else {}
            ok = bool(b) and abs(a["level_db"] - b["db"]) <= 0.021 and abs(a["snr_db"] - b["snr_db"]) <= 0.11 and abs(a["spread_db"] - b["spread_db"]) <= 0.021
            ok = ok and all(a[q] == b[q] for q in ("below", "clipped", "count")) and (db is None or abs(b["db"] - db) < 0.7)
            check(ok, f"level, {name}: Python {a['level_db']} dB, C++ {b.get('db')} dB, SNR {b.get('snr_db')}, spread {b.get('spread_db')}, count {b.get('count')}, "
                      f"{len(lv) / len(x) * FS:.1f} messages/s, load {load:.3f}")
    x = steady["carrier of -40 dB"][0]
    ref = meter(x, 30e3, "measure=2")
    good = all(meter(None, 30e3, "measure=2", block=b)[:2] == ref[:2] for b in (1000, 16384, 262144))
    check(good and ref[0] and all(abs(m["db"] + 40) < 1 for m in ref[0]), "level: the same with other block sizes; messages within 1 dB")
    other = meter(None, 30e3, "measure=2", cli=CLI + "_checked")
    close = [abs(a["db"] - b["db"]) <= 0.11 for a, b in zip(ref[0] + ref[1], other[0] + other[1])]
    check(all(close) and len(close) == len(ref[0]) + 1, "level: the same with the build with checked indexes")
    lv, got, _ = meter(None, 30e3, "channel_hz=900000000", "measure=1")
    check(lv and not got and all(m["db"] is None and not m["in_band"] for m in lv), "level: a channel outside the band is told")
    for wrong in ("kind=x", "bandwidth_hz=1", "bandwidth_hz=nan", "measure=-1", "measure=1e9", "channel_hz=", "other=1"):
        r = subprocess.run([CLI, "level", str(IQ), str(FS), "868200000", "65536", wrong], capture_output=True).returncode
        check(r == 4, f"level: rejects {wrong}")


# ---------------------------------------------------------------- requests that make no sense
def nonsense():
    lines = [line(k, f, 0, {}) for k in ("", "nothing", "dipole") for f in (0.0, -1.0, 1e300, 999999.0, 6000000001.0)]
    lines += ["design\tdipole\tnan\t1\t", "design\tyagi\tinf\t0\t", "design", "", "design\tdipole\t145e6\t0\td_mm=0x10", "design\tdipole\t145e6\t0\td_mm=1e999",
              "station\t\t\t\tfreq_hz=nan", "station\t\t\t\tlength_m=1e999"]
    a, b = batch(lines)[1], batch(lines, CLI + "_checked")[1]
    check(a == b and all("error" in r for r in a), f"{len(lines)} requests without sense give an error")
    moved = batch([line("yagi", 145.1e6, 0, {})])[1][0]                   # the comparison itself must see a small change
    check(len(differences(original(("yagi", 145e6, {}))[0], moved)) > 100, "the comparison sees a change of 0.07 % in the frequency")
    worst.clear()


if __name__ == "__main__":
    with ProcessPoolExecutor(2) as pool:
        list(pool.map(abs, (0, 0)))                                       # start them while this process is small
        stations(info()["station"])
        levels()
        nonsense()
        designs(list(cases()) + list(absurd_cases()), pool)
    print("all equal" if not bad else f"{bad} FAILED")
    sys.exit(bool(bad))
