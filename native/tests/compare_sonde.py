"""Compares the C++ radiosonde decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_sonde.py <web-sdr> <sonde_cli> [formats|weak|band|noise ...]

Without a part: all of them.  <sonde_cli>_checked is the build with checked indexes.  Uses the signal helpers of web-sdr/tests/test_sonde.py.
"""
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path[:0] = [sys.argv[1], sys.argv[1] + "/tests"]
import test_sonde as T  # noqa: E402
from websdr.apps.sonde import dfm, fec, geo, imet, meteomodem, rs41, synth  # noqa: E402
from websdr.apps.sonde.dsp import gfsk_phase  # noqa: E402
from websdr.apps.sonde.receiver import Receiver  # noqa: E402
from websdr.apps.sonde.tracker import Tracker  # noqa: E402

CLI, CHECKED, PARTS = sys.argv[2], sys.argv[2] + "_checked", sys.argv[3:] or ["formats", "weak", "band", "noise"]
FS, CENTER = T.FS, T.CENTER
tmp = tempfile.TemporaryDirectory()
IQ = Path(tmp.name) / "iq"
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def run(*args, cli=CLI, stdin=None):
    return subprocess.run([cli, *map(str, args)], check=True, capture_output=True, text=True, input=stdin).stdout.split("\n")[:-1]


def frames(iq=None, fs=FS, center=CENTER, sizes="65536", cli=CLI, manual=()):
    """-> frames, {load, carriers, channels}.  manual: a frequency, negative = also look for others"""
    if iq is not None:
        iq.astype(np.complex64).tofile(IQ)
    out = run("frames", IQ, fs, center, sizes, *manual, cli=cli)
    return [json.loads(x) for x in out[:-1]], json.loads(out[-1][2:])


def python(iq, fs=FS, center=CENTER, **kw):
    rx = Receiver(center, fs, **kw)
    return T.rx_run(rx, iq, fs // 10), rx


LIMIT = {"lat": 2e-6, "lon": 2e-6, "freq": 25, "level_db": 0.1, "snr_db": 0.1, "ecc": 0, "course": 1e-3}


def same(ref, got, skip=()):
    """Fields that differ between a Python and a C++ frame."""
    return [(k, ref.get(k), got.get(k)) for k in ref.keys() | got.keys() if k not in skip and ref.get(k, 0) != got.get(k, 0)
            and not (isinstance(ref.get(k), (int, float)) and isinstance(got.get(k), (int, float)) and abs(ref[k] - got[k]) <= LIMIT.get(k, 1e-4))]


def key(m):
    return m["type"], m["serial"], m.get("frame"), m.get("t") or m.get("clock")


def compare(text, y, need=0, minus=1, **kw):
    """The same signal through both: C++ may miss ``minus`` frames of the Python ones; frames in both must have the same fields."""
    man = kw.get("manual")
    ref = python(y, manual=man, auto=man is None)[0]
    got, st = frames(y, manual=() if man is None else (man,))
    a, b = {key(m): m for m in ref}, {key(m): m for m in got}
    both = a.keys() & b.keys()
    lost = ("temp", "humidity", "pressure", "subtype", "firmware", "tx_freq") if a.keys() != b.keys() else ()          # they need the rows of other frames
    diff = [d for k in both for d in same(a[k], b[k], ("ecc", "level_db", "snr_db", *lost))]
    near = max([abs(a[k]["level_db"] - b[k]["level_db"]) for k in both] or [0])
    check(len(got) >= max(need, len(ref) - minus) and not diff and near < 0.3, f"{text}: C++ {len(got)}, Python {len(ref)} frames, {len(both)} in both {diff[:4] or ''}")
    return ref, got, st


def bursts(chips, dev, bt, sign=1, gap=0.0, fs=FS):
    """[(chips, baud)] -> IQ of amplitude 1"""
    out = []
    for c, baud in chips:
        out += [np.exp(1j * sign * gfsk_phase(np.asarray(c) * 2.0 - 1, fs / baud, dev, fs, bt)), np.zeros(int(gap * fs))]
    return np.concatenate(out).astype(np.complex64)


def m20(n, gap=0.0, fs=FS):
    return bursts([(np.concatenate(([1, 0] * 60, meteomodem.chips(T.m20_frame(i)), [1, 0] * 60)), 9600.0) for i in range(n)], meteomodem.DEVIATION, 1.0, gap=gap, fs=fs)


def imet4(n, fs=FS):
    parts = []
    for i in range(n):
        a = imet.modulating(imet.make_ptu(7 + i, 250.5, -41.25, 33.5, 5.8) + imet.make_gps(40.5 + i / 1000, -100.25, 9876 + i, 8, 12, 34, 10 + i), fs)
        parts += [np.exp(2j * np.pi * imet.DEVIATION * np.cumsum(a) / fs), np.ones(fs // 5)]
    return np.concatenate(parts).astype(np.complex64)


def dfm09(seconds, start=60, fs=FS, amp=0.02):
    d = synth.SondeDemo(405.9e6, CENTER + 40e3)
    return np.concatenate([d.render(CENTER, fs, np.arange(s * fs, (s + 1) * fs)) for s in range(start, start + seconds)]) / amp


# ---------------------------------------------------------------- checks, frames, tracker

def formats():
    rng = np.random.default_rng(1)
    lines, ref = [], []
    for i in range(1500):
        w = fec.rs_encode(rng.integers(0, 256, fec.RS_K))
        era = int(rng.integers(0, 25)) if i % 3 else 0
        err = (24 - era) // 2 + int(rng.integers(-1, 2)) if i % 2 else int(rng.integers(0, 14))
        pos = rng.permutation(255)[:era + max(0, err)].tolist()
        for p in pos:
            w[p] ^= int(rng.integers(0 if p in pos[:era] else 1, 256))
        r = fec.rs_decode(w, pos[:era])
        ref.append("null" if r is None else f"{r[0].tobytes().hex()} {r[1]}")
        lines.append(f"{w.tobytes().hex()} {','.join(map(str, pos[:era]))}\n")
    out = run("rs", stdin="".join(lines), cli=CHECKED)
    check(out == ref, f"Reed-Solomon: {len(ref)} words, {sum(r != 'null' for r in ref)} corrected, the same as in Python")

    # RS41: the real frame, all rows of a calibration, long frames, other blocks, damaged frames
    def rs(blocks, n=rs41.STD_LEN):
        f = bytearray(n)
        f[:8] = rs41.HEADER_BYTES
        pos = 0x39
        for k, d in blocks:
            f[pos:pos + 4 + len(d)] = bytes((k, len(d))) + d + fec.crc16(d).to_bytes(2, "little")
            pos += 4 + len(d)
        a = np.frombuffer(bytes(f[:n]), np.uint8).copy()
        for cw in (0, 1):
            ix = rs41._positions(cw, n)
            m = np.zeros(fec.RS_K, np.uint8)
            m[:len(ix) - fec.RS_R] = a[ix[fec.RS_R:]]
            a[ix[:fec.RS_R]] = fec.rs_encode(m)[:fec.RS_R]
        return a.tobytes()
    cases = [("rs41", T.REAL_RS41)]
    air = lambda f: rs41.whiten(np.frombuffer(f, np.uint8)).tobytes()                                                    # noqa: E731
    for i in range(110):                                                                                                # twice the table
        h = 200 + i * 290
        cases.append(("rs41", air(rs41.make_frame("X1234567", i, 1782045000 + i, geo.geo_to_ecef(-33 + i / 9, 170 + i / 9, h), (i, -20, 5), i % 13,
                                                  synth.counts(*synth.weather(h)), 100, synth.calibration(403.5e6, countdown=30000 - i), i % 51, 2.8))))
    st = lambda i, sn=b"S7654321", row=None: (0x79, bytes((i & 255, i >> 8)) + sn + bytes(13) + bytes([i % 51]) + (row or T.REAL_CAL[i % 51 * 16:i % 51 * 16 + 16]))   # noqa: E731
    for i in range(60):
        x = [int(v * 100) for v in geo.geo_to_ecef(48 + i / 100, 11, 9000 + i)]
        pos = np.array(x, "<i4").tobytes() + np.array([100, -200, 300], "<i2").tobytes()
        m10 = pos + np.array([2026 if i % 9 else 0], "<u2").tobytes() + bytes([6, 1 + i % 31, 12, 30, i, 50]) + bytes(12)
        ptu = T.REAL_PTU[:27]
        cases.append(("rs41", rs([st(i), (0x7F, ptu), (0x82, m10[:38]), (0x83, bytes(range(41)))])))
        cases.append(("rs41", rs([st(i), (0x7A, T.REAL_PTU), (0x7E, b"\1ab%d" % i), (0x7E, b"\1xyz")], rs41.EXT_LEN)))
        cases.append(("rs41", rs([st(i, b"M1112223"), (0x80, bytes(100))])))
    for i in range(60):                                                                                                 # calibration of random numbers, NaN too
        cases.append(("rs41", rs([st(i, b"JUNK0001", rng.integers(0, 256, 16, np.uint8).tobytes()), (0x7A, rng.integers(0, 256, 42, np.uint8).tobytes())])))
    n = len(cases)
    for i in range(1500):
        f = bytearray(cases[int(rng.integers(n))][1])
        for p in rng.integers(8, len(f), int(rng.integers(1, 30))):
            f[p] = int(rng.integers(256))
        cases.append(("rs41", bytes(f)))
    cases += [("m10", T.REAL_M10)]
    for i in range(1500):
        f = bytearray(T.REAL_M10)
        if i % 2:
            f[1] = 0xAF
            f[4:12] = np.array([i * 50000 - 4000 * 9000, i * 100000 - 75000000], ">i4").tobytes()
            f[0x0C:0x0F] = (i * 2000).to_bytes(3, "big")
            f[0x0F:0x15] = rng.integers(0, 256, 6, np.uint8).tobytes()
            f[0x15:0x1B] = (int(rng.integers(24)) * 10000 + 5959).to_bytes(3, "big") + (int(rng.integers(1, 32)) * 10000 + int(rng.integers(1, 14)) * 100 + 26).to_bytes(3, "big")
        else:
            f[4:22] = rng.integers(0, 256, 18, np.uint8).tobytes()
            f[22:26] = int(rng.integers(-2000000, 70000000)).to_bytes(4, "big", signed=True)
            f[0x1D], f[0x1E], f[0x20], f[0x21] = int(rng.integers(2)), int(rng.integers(12)), 2400 >> 8 if i % 4 else 1, i % 256
        f[0x32:0x47] = bytes(np.where(rng.random(21) < 0.2, rng.integers(0, 256, 21), np.frombuffer(bytes(f[0x32:0x47]), np.uint8)).astype(np.uint8))
        f[0x3E] = i % 4 if i % 4 < 3 else 0
        f[0x5D:0x62] = rng.integers(0, 256, 5, np.uint8).tobytes()
        cases.append(("m10", bytes(f)))
    for i in range(1500):
        p = [imet.make_ptu(i, 900 - i / 2, 20 - i / 20, i / 15, 5.8), imet.make_gps(rng.uniform(-90, 90), rng.uniform(-180, 180), i * 20, i % 12, i % 26, i % 62, i % 60)]
        if i % 5 == 0:
            b = b"\1\3" + bytes([4]) + b"\1\2\3" + bytes([i % 256]) + b"\5\6"
            b = b[:7]
            p.append(b + fec.crc16(b, imet.CRC_INIT).to_bytes(2, "big"))
        d = bytearray(b"".join(p[int(k)] for k in rng.permutation(len(p))))
        if i % 3 == 0:
            d[int(rng.integers(len(d)))] = int(rng.integers(256))
        cases.append(("imet", bytes(d[:int(rng.integers(len(d)))] if i % 7 == 0 else d)))
    mem, wrong, valid = {}, {}, {}
    rx = rs41.Rs41(mem)
    keep = {}
    out = run("decode", stdin="".join(f"{k} {f.hex()}\n" for k, f in cases), cli=CHECKED)
    fast = run("decode", stdin="".join(f"{k} {f.hex()}\n" for k, f in cases))
    for (k, f), g, g2 in zip(cases, out, fast, strict=True):
        junk = b"JUNK0001" in f
        try:
            r = rx.decode(np.frombuffer(f, np.uint8)) if k == "rs41" else meteomodem.decode_m10(f) if k == "m10" else imet.decode(f)
        except (OverflowError, ValueError, ZeroDivisionError):
            continue                                        # Python stops at numbers that C++ leaves out
        g, g2 = json.loads(g), json.loads(g2)
        r = r and {a: b for a, b in r.items() if b is not None or a == "burst_timer"}
        valid[k] = valid.get(k, 0) + (r is not None)
        skip = ("temp", "humidity", "pressure") if junk else ()
        d = [("valid", r, g)] if (r is None) != (g is None) else same(r, g, skip) + same(r, g2, skip) if r else []
        if d:
            wrong[k] = wrong.get(k, 0) + 1
            keep.setdefault(k, (f.hex(), d))
    check(not wrong, f"frames: {len(cases)} of RS41, M10 and iMet-4 {valid}: different {wrong} {keep or ''}")
    m = json.loads(out[0])
    check((m["serial"], m["frame"], m["sats"]) == ("L1830070", 3172, 8) and abs(m["lat"] - 46.0189) < 1e-4,
          f"real RS41 frame: {m['lat']:.4f}, {m['lon']:.4f}, {m['alt']:.0f} m")

    # tracker: whole flights with damaged points, restarts, many sondes
    for name, seed, step, end, up in (("flight to the landing", 0, 5, 9900, 5.3), ("ascent", 1, 1, 3000, 4), ("jumps, late points and two flights", 2, 7, 9000, 5)):
        r, fl, tr, lines = np.random.default_rng(seed), synth.Flight(40.47, -3.58 + 183 * (seed == 2), 630.0, 30800.0, up, 9.0 * seed), Tracker(), []
        tr.home = (40.4, -3.7, 650.0)
        clock = [t + (20000 if seed == 2 and t > 7000 else 0) for t in np.arange(0, end, step)]
        for t in clock:
            la, lo, h, vn, ve, vu = fl.at(t % 20000)
            if seed == 2 and r.random() < 0.05:
                la, t = la + r.uniform(-30, 30), t - r.uniform(0, 100)
            m = {"type": "RS41", "serial": "T1", "ecc": 0, "t": 1e9 + t, "lat": la, "lon": lo, "alt": h, "speed": math.hypot(vn, ve), "course": geo.course(vn, ve), "climb": vu}
            if seed == 1 and r.random() < 0.3:
                del m["climb"], m["speed"], m["course"]
            m["t"], m["lat"], m["lon"], m["alt"] = (round(m[k], 6) for k in ("t", "lat", "lon", "alt"))
            tr.update(m, 5e9 + t)
            lines.append(" ".join(str(m.get(k, "-")) for k in ("type", "serial", "ecc", "t", "lat", "lon", "alt", "speed", "course", "climb")))
            lines[-1] = f"{5e9 + t} " + lines[-1]
        ref, got = tr.listing(5e9 + t), json.loads(run("track", "40.4,-3.7,650", stdin="\n".join(lines) + "\n")[0])
        names = {"alt": "alt_m", "course": "heading", "last": "seen"}
        diff = []
        for a in ref:
            g = got[0]
            for k, v in a.items():
                w = g.get(names.get(k, k))
                if isinstance(v, dict):
                    for q, x in v.items():
                        y = (w or {}).get({"alt": "alt_m", "ground_alt": "alt_m"}.get(q, q))
                        if x != y and not (isinstance(y, (int, float)) and abs(x - y) <= (1.01 if q == "ground_alt" else 0.6 if q in ("t", "in_s") else 0.11 if q in ("alt", "sink") else 2e-4)):
                            diff.append((k, q, x, y))
                elif v != w and not (isinstance(v, (int, float)) and isinstance(w, (int, float)) and abs(v - w) <= (2e-5 if k in ("lat", "lon") else 0.11)):
                    diff.append((k, v, w))
        check(len(got) == len(ref) == 1 and not diff, f"tracker, {name}: phase {got[0]['phase']}, {got[0]['points']} points, landing {got[0].get('landing')} {diff[:4] or ''}")
    lines = [f"{100 + i} RS41 A{i} 0 - - - - - - -" for i in range(80)] + ["200 RS41 BAD -1 - - - - - - -", "200 DFM DFM-1 3 - - - - - - -"]
    got = json.loads(run("track", "-", stdin="\n".join(lines) + "\n", cli=CHECKED)[0])
    got2 = json.loads(run("track", "-", stdin="\n".join(lines + ["201 DFM DFM-1 3 - - - - - - -"]) + "\n")[0])
    names = {s["serial"] for s in got2}
    check(len(got) == len(got2) == 50 and "A79" in names and "A29" not in names and "BAD" not in names and "DFM-1" in names and "DFM-1" not in {s["serial"] for s in got},
          "tracker: at most 50 sondes, weak formats must repeat the serial number")


# ---------------------------------------------------------------- sensitivity, C/N in 10 kHz

def weak():
    for cn, off, sign, n in ((20, 5000, 1, 12), (10, -5000, -1, 12), (6, 0, 1, 12), (4, 0, -1, 40), (3.5, 0, 1, 40), (3, 0, 1, 20)):
        y = T.shift(T.pad(T.rs41_iq(n, sign)), -50e3 + off)
        compare(f"RS41, C/N {cn} dB, {off} Hz of error, polarity {sign}, {n} sent", y + T.noise(len(y), T.sigma_for(cn), int(5 + cn)), manual=CENTER - 50e3,
                need=n * 0.7 if cn > 3.6 else 0, minus=1 + n // 20)
    for cn, sign in ((20, 1), (6, -1), (3, 1), (1, 1)):
        y = dfm09(24)
        y = (y if sign > 0 else np.conj(y)) + T.noise(len(y), T.sigma_for(cn), cn)
        compare(f"DFM-09, C/N {cn} dB, polarity {sign}", y, manual=CENTER + sign * 40e3, need=10 if cn > 3 else 0, minus=2)
    for cn in (20, 12, 10, 8):
        y = T.shift(T.pad(m20(40)), 31e3 + 2500)
        compare(f"M20, C/N {cn} dB", y + T.noise(len(y), T.sigma_for(cn), cn), manual=CENTER + 31e3, need=30 if cn > 9 else 0, minus=2)
    for cn in (20, 13, 11, 10):
        y = T.shift(T.pad(imet4(12), after=9.0), 25e3 - 1500)
        compare(f"iMet-4, C/N {cn} dB", y + T.noise(len(y), T.sigma_for(cn), cn), manual=CENTER + 25e3, need=10 if cn > 12 else 0, minus=1)


# ---------------------------------------------------------------- several at once, drift, rates, blocks

def band():
    x = T.pad(T.rs41_iq(16))
    n = np.arange(len(x)) / FS
    y = (x * np.exp(2j * np.pi * (20e3 * n + 600 * n * n / 2))).astype(np.complex64)
    got = compare("RS41 that drifts 600 Hz/s, found automatically", y + T.noise(len(y), T.sigma_for(15)), need=13)[1]
    check(got[-1]["freq"] - got[0]["freq"] > 7000, f"followed for {got[-1]['freq'] - got[0]['freq']:.0f} Hz")
    a, b = T.rs41_iq(10), T.rs41_iq(10, -1, serial="Y7654321", first=200)
    y = T.pad(T.shift(a, -60e3) + 0.1 * T.shift(np.roll(b, 100_000), 45e3))
    y = y + T.noise(len(y), T.sigma_for(15, 0.1))
    _, got, st = compare("two RS41, one 20 dB weaker, found automatically", y, need=16)
    check(sorted(round(c["freq"] / 1e3) for c in st["channels"] if c["type"]) == [402940, 403045], "each on its channel")
    base = [{k: v for k, v in m.items()} for m in got]
    check(all(frames(None, sizes=s)[0] == base for s in ("1000", "7,65536,40001", "3000000")) and [key(m) for m in frames(None, sizes="997", cli=CHECKED)[0]] == [key(m) for m in base],
          f"same {len(base)} frames with other block sizes; checked build")
    out = [[json.loads(x) for x in run(IQ, FS, CENTER, s, "home=40.4,-3.7,600")[:-1]] for s in (1000, 77777)]
    strip = lambda m: json.dumps({**m, "now": 0, "list": [{k: v for k, v in s.items() if k not in ("age", "seen", "first")} for s in m["list"]]})     # noqa: E731
    check([strip(m) for m in out[0]] == [strip(m) for m in out[1]] and all(abs(p["now"] - q["now"]) < 0.11 for p, q in zip(*out)), f"same {len(out[0])} lists with other block sizes")

    fs = 2_400_000                                          # the whole band: five sondes of five types
    secs, d = 12, synth.SondeDemo()
    up = {"m20": (T.pad(m20(60, 0.02)), 401.1e6, 0.03), "imet": (T.pad(imet4(12), after=4.0), 404.0e6, 0.03), "rs": (T.rs41_iq(secs), 402.0e6, 0.02)}
    file = IQ.open("wb")
    r = np.random.default_rng(8)
    for s in range(secs):
        idx = np.arange(s * fs, (s + 1) * fs)
        z = d.render(CENTER, fs, idx) + 0.02 * math.sqrt(fs / 10e3 / 10 ** 1.5 / 2) * (r.standard_normal(fs, np.float32) + 1j * r.standard_normal(fs, np.float32))
        for x, f, amp in up.values():
            seg = x[s * FS:(s + 1) * FS + 1]
            t = np.arange(fs) * (FS / fs)
            if len(seg) > 1:                                # the phase, not the samples, is interpolated
                ph, on = np.unwrap(np.angle(seg)), np.abs(seg) > 0.5
                k = np.minimum(t.astype(int), len(seg) - 1)
                z += (amp * on[k] * np.exp(1j * (np.interp(t, np.arange(len(seg)), ph) + 2 * np.pi * np.mod((f - CENTER) * (idx / fs), 1)))).astype(np.complex64)
        z.astype(np.complex64).tofile(file)
    file.close()
    ref = python(np.memmap(IQ, np.complex64, "r"), fs)[0]
    got, st = frames(None, fs)
    count = lambda ms: {t: sum(m["type"] == t for m in ms) for t in sorted({m["type"] for m in ms})}                                             # noqa: E731
    a, b = {key(m): m for m in ref}, {key(m): m for m in got}
    diff = [q for k in a.keys() & b.keys() for q in same(a[k], b[k], ("ecc", "level_db", "snr_db"))]
    check(len(got) >= len(ref) - 2 and not diff and set(count(got)) == {"RS41", "DFM", "M20", "iMet"}, f"2.4 MS/s, five sondes: C++ {count(got)}, Python {count(ref)} {diff[:4] or ''}")
    lists = [json.loads(x) for x in run(IQ, fs, CENTER, 131072, "home=40.4,-3.7")[:-1]]
    check(len(lists[-1]["list"]) >= 4, f"{len(lists)} lists in {secs} s, load {100 * st['load']:.1f} % of a core with five sondes\n     stats {lists[-1]['stats']}\n     channel {lists[-1]['channels'][0]}")
    for s in lists[-1]["list"]:
        print("    ", {**s, "track": f"{len(s.get('track', []))} points, last {s.get('track', [0])[-1]}"})
    for fs2, c2 in ((2_048_000, 403.0e6), (1_024_000, 403.0e6), (2_400_000, 403.025e6), (250_000, 402.7e6)):
        z = np.concatenate([d.render(c2, fs2, np.arange(s * fs2, (s + 1) * fs2)) for s in range(6)])
        z = z + T.noise(len(z), 0.02 * math.sqrt(fs2 / 10e3 / 10 ** 1.5))
        g, st = frames(z, fs2, c2)
        ref = python(z, fs2, c2)[0]
        check(len(g) >= max(3, len(ref) - 1), f"{fs2 / 1e6} MS/s at {c2 / 1e6} MHz: C++ {len(g)}, Python {len(ref)} frames, load {100 * st['load']:.1f} %")


# ---------------------------------------------------------------- noise and foreign signals

def noise():
    n, total, load, r = 24 * FS, 0, 0, np.random.default_rng(3)
    t = np.arange(n) / FS
    for i in range(10):
        y = T.noise(n, T.sigma_for(20), 20 + i)
        if i % 2:                                           # speech-like FM, a carrier and digital signals that are not sondes
            voice = np.convolve(np.repeat(r.standard_normal(n // 48 + 1), 48)[:n] * (np.sin(2 * np.pi * 1.7 * t) > -0.3), np.hanning(120) / 60, "same")
            y = y + T.shift(np.exp(2j * np.pi * np.cumsum(2500 * voice) / FS), 50e3) + 0.3 * np.exp(-2j * np.pi * 40e3 * t)
            y = y + T.shift(np.exp(2j * np.pi * np.cumsum(2400 * np.repeat(r.choice([-1, 1], n // 50 + 1), 50)[:n]) / FS), -80e3)
            y = y + T.shift(np.exp(2j * np.pi * np.cumsum(3000 * np.repeat(r.choice([-1, 1], n // 25 + 1), 25)[:n]) / FS), 95e3)
        got, st = frames(y, manual=(-(CENTER + (50e3 if i % 2 else 20e3)),))
        out = json.loads(run(IQ, FS, CENTER, 65536)[-2])
        total, load = total + len(got) + len(out["list"]), max(load, st["load"])
        if i % 2:
            tried = len(st["channels"])
    check(not total, f"4 min of noise, voice, carriers and other digital signals: {total} frames, {tried} channels tried at the end, load {100 * load:.1f} %")
    t = np.arange(4 * 480_000) / 480_000
    y = sum(np.exp(1j * (2 * np.pi * f * 1e3 * t + 4 * np.sin(2 * np.pi * 1000 * t + f))).astype(np.complex64) for f in range(-210, 211, 30))
    got, st = frames(y + T.noise(len(y), 0.3), 480_000, cli=CHECKED)
    check(not got and st["carriers"] > 8 and len(st["channels"]) == 8, f"{st['carriers']} carriers: {len(st['channels'])} channels at most")
    y = (r.random(4 * FS) - 0.5 + 1j * (r.random(4 * FS) - 0.5)) * np.repeat(r.random(4 * FS // 5000 + 1) > 0.5, 5000)[:4 * FS]
    a = frames(y, cli=CHECKED, manual=(-CENTER,))[0] + frames(np.zeros(2 * FS))[0] + frames(np.ones(2 * FS))[0]
    check(not a, "interrupted noise, silence, a constant: nothing")
    codes = [subprocess.run([CLI, IQ, "240000", "403e6", "1000", o], capture_output=True).returncode for o in
             ("home=1,2,3,4", "home=95,0", "manual_hz=x", "auto=2", "home=40.4,-3.7,650", "manual_hz=403.1e6", "manual_hz=403100000", "auto=0", "home=", "manual_hz=")]
    check(codes == [4, 4, 4, 4, 0, 4, 0, 0, 0, 0], "settings: wrong values are rejected")


for part in PARTS:
    {"formats": formats, "weak": weak, "band": band, "noise": noise}[part]()
sys.exit(bool(bad))
