"""Compares the C++ APRS decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_aprs.py <web-sdr> <aprs_cli> [parser|modem|noise|demo ...]

Without a part: all of them.  <aprs_cli>_checked is the build with checked indexes.
"""
import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

sys.path.insert(0, sys.argv[1])
from websdr.apps.aprs import afsk, ax25  # noqa: E402
from websdr.apps.aprs import synth as S  # noqa: E402
from websdr.apps.aprs.chain import AprsChain  # noqa: E402
from websdr.apps.aprs.parser import parse_aprs  # noqa: E402
from websdr.apps.aprs.stations import StationDB  # noqa: E402

CLI, CHECKED, PARTS = sys.argv[2], sys.argv[2] + "_checked", sys.argv[3:] or ["parser", "modem", "noise", "demo"]
FS, FREQ = 256_000, 144.8e6
tmp = tempfile.TemporaryDirectory()
IQ, AUDIO = Path(tmp.name) / "iq", Path(tmp.name) / "audio"
bad = 0


def check(ok, text):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {text}", flush=True)


def run(*args, cli=CLI, stdin=None):
    return subprocess.run([cli, *map(str, args)], check=True, capture_output=True, text=True, input=stdin).stdout.split("\n")[:-1]


def decode(iq=None, fs=FS, center=FREQ + 64e3, block=12800, cli=CLI, opts=()):
    """-> messages, load"""
    if iq is not None:
        iq.astype(np.complex64).tofile(IQ)
    out = run(IQ, fs, center, block, *opts, cli=cli)
    return [json.loads(x) for x in out[:-1]], float(out[-1].split()[1])


def python(iq, fs=FS, center=FREQ + 64e3):
    ch = AprsChain(fs, FREQ - center)
    b = fs // 20
    return [f["frame"] for i in range(0, len(iq), b) for f in ch.process(iq[i:i + b])[1]], ch


def packets(msgs):
    return [m for m in msgs if m["type"] == "packet"]


def alike(a, b):
    """The same messages; numbers may differ by one rounding, as the sum of the block lengths does."""
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(alike(a[k], b[k]) for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(map(alike, a, b))
    return a == b or isinstance(a, float) and isinstance(b, float) and abs(a - b) < 0.101


def raw(frames):
    return [ax25.tnc2(f) for f in map(ax25.parse_frame, frames) if f and f["ui"]]


def noise(n, sigma, rng):
    return sigma * (rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32))


def traffic(n, seed, fs=FS, center=FREQ + 64e3, cn=None, off=0.0, dev=3000.0, ppm=0.0, amp=0.1):
    """n random packets one after another, noise for that C/N in 12.5 kHz -> IQ, frames"""
    rng = np.random.default_rng(seed)
    frames, parts = [], [np.zeros(4800)]
    on = [np.zeros(4800)]
    for i in range(n):
        frames.append(ax25.encode_frame(f"EA{i % 10}T{chr(65 + i % 26)}{chr(65 + i // 26)}-{i % 16}", "APRS", ["WIDE1-1*", "WIDE2-1"],
                                        S.info_position(rng.uniform(-80, 80), rng.uniform(-170, 170), "/", ">", f"test {i} {rng.integers(1e9)}", course=9, speed_kn=20)))
        a = afsk.afsk_modulate(ax25.hdlc_bits(frames[-1], 20), amp=1.0, baud_ppm=ppm, tail_s=0.02)
        gap = int(rng.integers(4000, 7000))
        parts += [a, np.zeros(gap)]
        on += [np.ones(len(a)), np.zeros(gap)]
    a, on = np.concatenate(parts), np.concatenate(on)
    ph = np.cumsum(2 * np.pi * (dev * a + off) / 48000)
    t = np.arange(int(len(a) * fs / 48000) - 8) * (48000 / fs)
    x = amp * on[t.astype(int)] * np.exp(1j * (np.interp(t, np.arange(len(ph)), ph) + 2 * np.pi * np.mod((FREQ - center) / fs * np.arange(len(t)), 1)))
    if cn is not None:
        x = x + noise(len(x), amp * math.sqrt(fs / 12500 / 10 ** (cn / 10) / 2), rng)
    return x.astype(np.complex64), frames


# ---------------------------------------------------------------- parser

def flat(d, at=""):
    return {k: v for a, b in d.items() for k, v in (flat(b, f"{at}{a}.") if isinstance(b, dict) else {at + a: b}).items()}


def same(ref, got):
    """Keys that differ between the Python and the C++ result."""
    ref = {k: v for k, v in ref.items() if k not in ("symbol_table", "symbol_code") and v != ""}
    if "lat" in ref and not (abs(ref["lat"]) <= 90 and abs(ref["lon"]) <= 180):         # impossible position: C++ drops it
        del ref["lat"], ref["lon"]
    if ref.get("speed_kmh", 0) < 0:                         # wrong characters: the same
        ref = {k: v for k, v in ref.items() if k not in ("speed_kmh", "course")}
    a, b = flat(ref), flat(got)
    num = (int, float)
    return [(k, a.get(k), b.get(k)) for k in a.keys() | b.keys() if a.get(k) != b.get(k)
            and not (isinstance(a.get(k), num) and isinstance(b.get(k), num) and abs(a[k] - b[k]) <= (2e-6 if k in ("lat", "lon") else 0.1001))]


def parser():
    rng = np.random.default_rng(1)
    base = ["!4903.50N/07201.75W>088/036/A=001234PHG2360 Test", "=4903.50N/07201.75W#PHG5132Digi", "!4903.5 N/07201.7 W>", "!4903.  N/07201.  W>",
            "!49  .  N/072  .  W>x", "/092345z4903.50N/07201.75W>Hello", "@092345/4903.50N/07201.75W>RNG0050 far", "=/5L!!<*e7>7P[", "!\\5L!!<*e7#{?!text",
            "!a5L!!<*e7#  !text", "!Z5L!!<*e7#S]Qalt", "_10090000c220s004g005t077r000p000P000h50b09900wRSW", "!4903.50N/07201.75W_.../...g005t-05r010p020P030h00b10132 x",
            "@092345z4903.50N/07201.75W_220/004g005t-05r010p020P030h00b10132s010L123l045F001#002tail", ":EA4XYZ-9 :Hello there{123", ":EA4XYZ-9 :Hi{12}ab",
            ":EA4XYZ-9 :Hi{12}", ":EA4XYZ-9 :a{b{c", ":EA4XYZ-9 :ack123", ":EA4XYZ-9 :rej7 ", ":BLN1     :Net tonight", ":nws-wx   :storm", ":short", ":123456789:",
            ";LEADER   *092345z4903.50N/07201.75W>088/036", ";LEADER   _092345z4903.50N/07201.75W>", ";LEADER   *4903.50N/07201.75W_220/004g005", ")AID #2!4903.50N/07201.75WA",
            ")AI!x", ")ABC_/5L!!<*e7>7P[", ">Net control", ">092345zNet", "T#005,199,000,255,073,123,01101001", "T#005,199,000,255,073,123,01101001,hello",
            "T#MIC,1,2,3,4,5 c", "T#1,2,3", "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A",
            "$GPGGA,123519,4807.038,S,01131.000,W,1,08,0.9,545.4,M,46.9,M,,*47", "$GPGLL,4916.45,N,12311.12,W,225444,A", "!$GPGLL,4916.45,N,12311.12,W,225444,A",
            "!4903.50N/07201.75W>comment !w5L! x", "!4903.50N/07201.75W>!W12!", "!4903.50N/07201.75W>!Wab!", "<IGATE,MSG_CNT=1", "?APRS?", "}EA1A>APRS:>x", "garbage", "",
            "!4903.50N/07201.75W>/A=-00123low", ">caf\xe9", ">caf\xc3\xa9 \xe2\x82\xac", "/bad", "@1234567"]
    base += [S.info_position(*p, "\\", "#", "hi", course=10, speed_kn=5, alt_ft=2100) for p in ((40.4, -3.7), (-33.9, 151.2))]
    cases = [("APRS", b) for b in base]
    for _ in range(400):
        lat, lon = rng.uniform(-80, 80), rng.uniform(-179, 179)
        dst, info = S.mice(lat, lon, int(rng.integers(0, 150)), int(rng.integers(360)), "/", ">", msg=int(rng.integers(8)), alt_m=int(rng.integers(-99, 9000)),
                           custom=bool(rng.integers(2)), comment=rng.choice(["", ">x", "]y=", " text"]))
        cases.append((dst, info))
        if rng.integers(2):
            cases.append(("".join(rng.choice(list("0123456789ABJKLPYZX"), 6)), info))
    # damaged packets; without the characters in which both differ on purpose (line ends, Latin-1 spaces and letters)
    chars = [chr(c) for c in range(32, 127)] + list("0123456789 .,:/!NSEW{}z_") * 3 + ["\t", "\x01", "\x7f"]
    for k in range(40000):
        dst, s = cases[int(rng.integers(len(base) + 200))]
        s = list(s)
        for _ in range(int(rng.integers(1, 4))):
            i, what = int(rng.integers(len(s) + 1)), rng.integers(4)
            if what == 0:
                s.insert(i, rng.choice(chars))
            elif what == 1:
                del s[i:i + 1 + int(rng.integers(3))]
            elif what == 2:
                s = s[:i] if rng.integers(4) == 0 else s
            elif i < len(s):
                s[i] = rng.choice(chars)
        cases.append((dst, "".join(s)))
    out = run("parse", cli=CHECKED, stdin="".join(f"{d} {s.encode('latin-1').hex()}\n" for d, s in cases))
    kinds, wrong, odd = {}, 0, 0
    for (dst, s), g in zip(cases, out, strict=True):
        ref = parse_aprs({"dst": dst, "info": s.encode("latin-1")})
        kinds[ref["type"]] = kinds.get(ref["type"], 0) + 1
        d = same(ref, json.loads(g))
        # known: a longitude without digits where the latitude has them; numbers that only Python takes (1_2, " 12")
        if d and ("." in s and " " in s and {k for k, *_ in d} <= {"lat", "lon", "type", "comment", "symbol", "symbol_name", "course", "speed_kmh"}
                  or "$G" in s and ("_" in s or " " in s)):
            odd += 1
            continue
        if d:
            wrong += 1
            if wrong < 6:
                print(repr(dst), repr(s), d)
    check(not wrong and odd < 40, f"parser: {len(cases)} packets of {len(kinds)} types, {wrong} different, {odd} known cases")
    r = np.random.default_rng(2)                            # any bytes at all
    junk = [bytes(r.integers(0, 256, int(r.integers(0, 90)), np.uint8)) for _ in range(20000)]
    junk = [bytes([r.choice(list(b"!=/@`'_:;)>T$<?}"))]) + j if i % 2 else j for i, j in enumerate(junk)]
    out = run("parse", cli=CHECKED, stdin="".join(f"S32UVT {j.hex()}\n" for j in junk))
    check(len([json.loads(x) for x in out]) == len(junk), f"parser: valid JSON for {len(junk)} random byte strings")
    got = json.loads(run("parse", stdin="APRS " + b":EA4XYZ-9 :Hello{12\r".hex() + "\n")[0])
    check(got["message"]["id"] == "12", "message number before a line end (Python misses it)")
    frames = [ax25.encode_frame("EA4XYZ-9", "APRS", ["WIDE1-1*", "EA4DIG-15", "Q"], b"x\r\ny\x01\xff"), ax25.encode_frame("A", "B"), b"", b"\0" * 20]
    for i in range(3000):
        f = bytearray(ax25.encode_frame("EA4XYZ-9", "APRS", ["WIDE1-1*"] * int(r.integers(9)), "hello"))
        for _ in range(int(r.integers(3))):
            f[int(r.integers(len(f)))] = int(r.integers(0x40, 256))
        frames.append(bytes(f[:int(r.integers(16, len(f) + 1))]) if i % 3 == 0 else bytes(f))
    net()
    wrong = valid = 0
    for f, g in zip(frames, run("frames", cli=CHECKED, stdin="".join(f.hex() + "\n" for f in frames)), strict=True):
        p, g = ax25.parse_frame(f), json.loads(g)
        ref = {"text": ax25.tnc2(p), "src": p["src"], "dst": p["dst"], "path": ax25.path_str(p["path"])} if p and p["ui"] else None
        valid += ref is not None
        wrong += ref != g
    check(not wrong, f"AX.25: {len(frames)} frames ({valid} valid), {wrong} different")


def net():
    """The lines of APRS-IS (no counterpart in Python): a Mic-E with bytes that are not text, others, rubbish, and forgetting."""
    lines = [b"TEST1>TP2UPP,TCPIP*,qAC,T2TEST:`yF3l\x1c\x1c>/", b"TEST2-9>APRS,WIDE1-1*,qAR,TEST3:!4025.00N/00340.00W>caf\xe9", b"TEST4>APRS:>no position",
             b"# aprsc 2.1", b"nonsense", b"TOOLONGCALL1>APRS:>x", b">APRS:>x", b"TEST5>:x", b"TEST5>APRS:", b"TE ST>APRS:>x", b""]
    ask = lambda oldest: {s["call"]: s for s in json.loads(run("net", oldest, cli=CHECKED, stdin="".join(x.hex() + "\n" for x in lines))[0])}
    got = ask(0)
    mice, plain = got.get("TEST1", {}), got.get("TEST2-9", {})
    check(set(got) == {"TEST1", "TEST2-9", "TEST4"} and abs(mice["lat"] - 40.416667) < 1e-5 and abs(mice["lon"] + 3.703833) < 1e-5 and mice["symbol"] == "/>"
          and plain["comment"] == "caf\xe9" and plain["path"] == "WIDE1-1*,qAR,TEST3" and set(ask(1001)) == {"TEST2-9", "TEST4"},
          f"APRS-IS lines: {sorted(got)}, Mic-E at {mice.get('lat')}, {mice.get('lon')}")


# ---------------------------------------------------------------- modem

def modem():
    for cn, off, dev, ppm in ((30, 0, 3000, 0), (12, 1500, 3000, 500), (9, -1000, 2500, -500), (8, 0, 3000, 0), (7, 0, 3500, 0), (6, 300, 3000, 0)):
        x, frames = traffic(30, 100 + cn, cn=cn, off=off, dev=dev, ppm=ppm)
        ref, got = python(x)[0], [p["raw"] for p in packets(decode(x)[0])]
        sent, ref = set(raw(frames)), raw(ref)
        check(len(got) >= len(ref) - 2 and set(got) <= sent, f"C/N {cn} dB in 12.5 kHz, {off} Hz, deviation {dev}: C++ {len(got)}, Python {len(ref)} of 30, "
              f"{len(set(got) & set(ref))} in both, {len(set(got) - sent)} false")
    for scale, tilt in ((0.96, 0), (1.03, 0), (1, 6), (1, -6)):                          # tones off by some %, space tone louder or weaker
        rng = np.random.default_rng(5)
        a = [np.zeros(4800)]
        for i in range(30):
            f = ax25.encode_frame("EA4XYZ-9", "APRS", ["WIDE1-1*"], f">test {i}")
            bits = ax25.hdlc_bits(f, 12)
            y = afsk.afsk_modulate(bits, amp=0.4, baud_ppm=(scale - 1) * 1e6, mark=1200 * scale, space=2200 * scale)
            mark = np.repeat(afsk.nrzi_tones(bits), 40)
            y = y * np.where(np.resize(mark, len(y)), 1, 10 ** (tilt / 20)) if scale == 1 else y
            a += [y, np.zeros(3000)]
        a = (np.concatenate(a) + rng.normal(0, 0.25, sum(map(len, a)))).astype(np.float32)
        a.tofile(AUDIO)
        d = afsk.AfskDemodulator()
        ref = [f["frame"].hex() for i in range(0, len(a), 2400) for f in d.process(a[i:i + 2400])]
        got = [line.split()[1] for line in run("afsk", AUDIO)]
        check(len(got) >= len(ref) - 1 and len(set(got)) == len(got), f"tones x {scale}, space {tilt:+d} dB, noise: C++ {len(got)}, Python {len(ref)} of 30, "
              f"{len(set(got) & set(ref))} in both")
    for fs, center in ((1_024_000, FREQ + 64e3), (1_024_000, FREQ - 480e3), (2_048_000, FREQ + 300e3), (2_400_000, FREQ + 250e3), (250_000, FREQ), (1_920_000, FREQ + 5e3)):
        x, frames = traffic(5, 7, fs, center, 10, 400)
        ref, (got, load) = raw(python(x, fs, center)[0]), decode(x, fs, center)
        raws = [p["raw"] for p in packets(got)]
        ok = len(raws) >= len(ref) and set(raws) <= set(raw(frames)) and all(alike(decode(None, fs, center, b)[0], got) for b in (1000, 65537))
        check(ok, f"{fs / 1e6} MS/s, channel at {(FREQ - center) / 1e3:.0f} kHz: C++ {len(raws)}, Python {len(ref)} of 5, same with other blocks, load {100 * load:.1f} %")
    x, frames = traffic(6, 9, cn=9)
    base = decode(x, opts=("home=40.4,-3.7", AUDIO))[0]
    sound = AUDIO.read_bytes()
    ok = all(alike(decode(None, block=b, cli=c, opts=("home=40.4,-3.7", AUDIO))[0], base) and AUDIO.read_bytes() == sound for b, c in ((1, CLI), (333, CLI), (12800 * 7 + 5, CLI)))
    checked = [p["raw"] for p in packets(decode(None, block=997, cli=CHECKED)[0])]
    check(ok and checked == [p["raw"] for p in packets(base)], f"same {len(base)} messages and audio with blocks of 1 to 90 000 samples; checked build")
    a, on = np.frombuffer(sound, np.float32), sum(len(ax25.hdlc_bits(f, 20)) / 1200 + 0.02 for f in frames)
    sp = np.abs(np.fft.rfft(a[:len(a) // 2 * 2]))
    peak = np.argsort(sp)[-200:] * 8000 / (len(a) // 2 * 2)
    check(on - 0.2 < len(a) / 8000 < on + 1.0 and np.all((peak > 900) & (peak < 2600)) and 0.2 < np.abs(a).max() <= 1,
          f"audio only while there is a signal: {len(a) / 8000:.2f} s for {on:.2f} s of packets, level {np.sqrt((a ** 2).mean()):.2f}")
    x, frames = traffic(12, 11, cn=20, off=3500)
    msgs = decode(x)[0]
    check(len(packets(msgs)) >= 11 and abs(msgs[-1]["stats"]["afc_hz"] - 3500) < 700 if msgs[-1]["type"] == "stations" else True, f"carrier 3.5 kHz off: {len(packets(msgs))} of 12")


# ---------------------------------------------------------------- noise and foreign signals

def false():
    rng, n, total, load, sound = np.random.default_rng(3), 60 * FS, 0, 0, []
    t = np.arange(n) / FS
    for i in range(6):
        x = noise(n, 0.05, rng)
        if i % 3 == 1:                                      # speech-like FM on the channel, strong neighbours
            v = np.convolve(np.repeat(rng.standard_normal(n // 40 + 1), 40)[:n], np.hanning(150) / 75, "same") * (np.sin(2 * np.pi * 0.7 * t) > -0.2)
            x += 0.5 * np.exp(1j * (2 * np.pi * np.cumsum(3000 * v - 64e3) / FS)) + np.exp(2j * np.pi * -51e3 * t)
        if i % 3 == 2:                                      # interrupted carrier
            x += 0.4 * np.exp(-2j * np.pi * 64.3e3 * t) * (t % 1.7 < 0.6)
        msgs, ld = decode(x, opts=(AUDIO,))
        total, load = total + len(packets(msgs)), load + ld / 6
        sound.append(AUDIO.stat().st_size / 32000)
    check(not total and sound[0] == sound[3] == 0, f"6 min of noise, voice and carriers: {total} packets, no audio in noise")
    rng = np.random.default_rng(4)
    rng.normal(0, 0.3, 48000 * 600).astype(np.float32).tofile(AUDIO)
    out = run("afsk", AUDIO)
    valid = [x for x in run("frames", stdin="".join(x.split()[1] + "\n" for x in out)) if x != "null"]
    check(len(out) <= 2 and not valid, f"10 min of audio noise: {len(out)} frames with a correct check, {len(valid)} valid")
    msgs = decode(np.zeros(FS * 3, np.complex64))[0]
    out_of = decode(None, center=FREQ + 200e3)[0]
    far = decode(None, center=FREQ + 200e3, opts=("channel_hz=145025000",))[0]
    check(not packets(msgs) and out_of[-1]["stats"]["out_of_span"] and not far[-1]["stats"]["out_of_span"], "silence, channel out of the capture, channel_hz")
    r = subprocess.run([CLI, IQ, "256000", "144.8e6", "1000", "channel_hz=x"], capture_output=True).returncode
    check(r == 4, "invalid channel_hz is rejected")


# ---------------------------------------------------------------- demo traffic: packets and stations

def demo():
    fs, center, home, secs = 1_024_000, FREQ + 64e3, (40.4168, -3.7038), 60
    d, rng = S.AprsDemo(), np.random.default_rng(6)
    ch, db, ref, n = AprsChain(fs, FREQ - center), StationDB(), [], fs // 20
    db.set_home(home)
    with IQ.open("wb") as f:
        for b in range(secs * 20):
            y = d.render(center, fs, np.arange(b * n, b * n + n))
            y = (noise(n, 0.004, rng) + (0 if y is None else y)).astype(np.complex64)
            y.tofile(f)
            for fr in ch.process(y)[1]:
                p = ax25.parse_frame(fr["frame"])
                p["aprs"] = parse_aprs(p)
                db.update(p, 1e9 + (b + 1) / 20)
                ref.append((ax25.tnc2(p), p["aprs"], 1e9 + (b + 1) / 20, p["info"]))
    opts = (f"home={home[0]},{home[1]}",)
    msgs, load = decode(None, fs, center, 65536, opts=opts)
    got = packets(msgs)
    check(len(got) == len(ref) == len(d.script) and all(g["raw"] == r[0] and not same(r[1], g["aprs"]) and abs(g["t"] - r[2]) < 0.011 for g, r in zip(got, ref)),
          f"demo traffic, {secs} s: C++ {len(got)}, Python {len(ref)} packets with the same fields")
    check(all(g["info_hex"] == r[3].hex() for g, r in zip(got, ref)), f"info_hex: the untouched information field of {len(got)} packets")
    snaps = [m for m in msgs if m["type"] == "stations"]
    last, diff = {s["call"]: s for s in snaps[-1]["list"]}, []
    names = {"last_heard": "seen", "speed_kmh": "speed", "type": "ptype", "last_heard_via": "seen_via", "first_heard": "first"}
    for call, s in db.stations.items():
        g = last.get(call, {})
        for k, r in s.items():
            if k in ("track", "weather", "pos_time"):
                continue
            v = g.get(names.get(k, k))
            if v != r and not (isinstance(r, (int, float)) and isinstance(v, (int, float)) and abs(v - r) < 0.11) and not (r is None and v == ""):
                diff.append((call, k, v, r))
        if s["weather"]:
            diff += [(call, k, r) for k, r in s["weather"].items() if k != "t" and abs(g["weather"][k] - r) > 0.11]
        if len(s["track"]) > 1 and len(g["track"]) != len(s["track"]):
            diff.append((call, "track"))
    check(len(last) == len(db.stations) and not diff, f"{len(last)} stations with the same fields as in Python {diff[:5] or ''}")
    checked = decode(None, fs, center, 40000, CHECKED, opts)[0]
    check([p["raw"] for p in packets(checked)] == [p["raw"] for p in got], f"checked build; {len(snaps)} lists in {secs} s, load {100 * load:.1f} % of a core\n     stats {snaps[-1]['stats']}")
    print("     examples", got[0], max(snaps[-1]["list"], key=lambda s: len(json.dumps(s))), sep="\n     ")


for part in PARTS:
    {"parser": parser, "modem": modem, "noise": false, "demo": demo}[part]()
sys.exit(bool(bad))
