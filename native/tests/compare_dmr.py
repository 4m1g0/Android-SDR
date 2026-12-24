"""Compares the C++ DMR decoder with the Python original on the same IQ.

    <web-sdr>/.venv/bin/python native/tests/compare_dmr.py <web-sdr> <dmr_cli> <dmr_cli_checked> [group ...]

Groups: calls, content, voice, demo, noise, limit (default: all).
"""
import ctypes
import json
import math
import os
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

WEB, CLI, CHECKED = sys.argv[1:4]
GROUPS = sys.argv[4:] or ["calls", "content", "voice", "demo", "noise", "limit"]
sys.dont_write_bytecode = True
sys.path.insert(0, WEB)
sys.path.insert(1, str(Path(__file__).resolve().parents[2] / "native" / "tests"))
TMP = tempfile.TemporaryDirectory(dir=Path(CLI).parent)
os.environ["XDG_CACHE_HOME"] = TMP.name                         # the Python side builds its own mbelib there

from websdr.apps.dmr import coding as C  # noqa: E402
from websdr.apps.dmr import synth as S  # noqa: E402
from websdr.apps.dmr.dsp import Demod, Framer  # noqa: E402
from websdr.apps.dmr.tracker import Link  # noqa: E402
from websdr.apps.dmr.voice import Vocoder  # noqa: E402

FS, CENTER, OFF = 1_024_000, 446_220_250, -64_000
IQ, AUDIO = Path(TMP.name) / "iq", Path(TMP.name) / "audio"
VOC, LIBC = Vocoder(), ctypes.CDLL(None)
assert VOC.available
bad = 0
loads = []


def report(ok, name, text=""):
    global bad
    bad += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name:34s} {text}", flush=True)


class Strict(Framer):
    """The two deliberate differences of the C++, which keep voice that the original drops: no weak sync word is accepted in the voice bursts
    B to F, which have none, and a voice sync word right after burst F is not taken for an inverted data burst."""

    def _classify(self, t, sign, b):
        if sign and sign * self.pol < 0 and t.vc == 5 and not t.miss:
            b.voice = t.vc = 0
            return True
        return super()._classify(t, sign, b)

    def _expected(self, limit, out):
        while due := [t for t in self.tracks if t.p + 5760 <= limit]:
            t = min(due, key=lambda t: t.p)
            self.THR_KNOWN = self.THR if 0 <= t.vc < 5 else Framer.THR_KNOWN
            super()._expected(t.p + 5760, out)                  # just this burst


class OneSlot(Link):
    """Only one slot goes through the vocoder, as in C++: mbelib draws from rand()."""
    heard = 1

    def _decode(self, s, frames, late=False):
        if s.n == self.heard:
            super()._decode(s, frames, late)
        elif s.clear is True:
            s.nsamp += 480 * len(frames)
            s.call["audio_s"] = round(s.nsamp / 8000, 2)


def run_py(blocks, slot=1, framer=Strict):
    """The chunks of the demodulator one by one, as the C++ does."""
    LIBC.srand(1)
    fr, lk, out = framer(Demod(FS, OFF)), OneSlot(VOC, CENTER + OFF, 1e9), []
    lk.heard = slot
    for x in blocks:
        for i in range(0, len(x), 32768):
            bursts = fr.feed(x[i:i + 32768])
            p = fr.dem.power
            lk.level_db = round(10 * math.log10(p), 1) if p > 1e-15 else None
            for b in bursts:
                out += lk.handle(b)
            out += lk.poll(fr.time, fr.lost)
            fr.lost.clear()
    live = lk.live[slot]
    return json.loads(json.dumps(out)), np.concatenate(live) if live else np.zeros(0, np.int16)


def run_cpp(fs=FS, center=CENTER, block=100_003, cli=CLI, slot="1", channel=CENTER + OFF):
    p = subprocess.run([cli, IQ, str(fs), str(center), str(block), AUDIO, f"channel_hz={channel}", f"slot={slot}"], check=True, capture_output=True, text=True)
    lines = p.stdout.splitlines()
    loads.append(float(lines[-1].split()[1]))
    msgs = [json.loads(x) for x in lines[:-1]]
    return [m for m in msgs if m["type"] != "state"], np.fromfile(AUDIO, np.float32), [m for m in msgs if m["type"] == "state"], p.stdout[:p.stdout.rindex("#load")]


TOL = {"t": 2e-3, "t_last": 2e-3, "t_start": 2e-3, "t_end": 2e-3, "duration": 0.011, "ber": 2e-3, "offset_hz": 2, "level_db": 0.11, "lat": 2e-6, "lon": 2e-6, "audio_s": 0.011}


def diff(a, b, key=""):
    if isinstance(a, dict) and isinstance(b, dict):
        if a.keys() != b.keys():
            return f"{key}: fields {sorted(a.keys() ^ b.keys())}"
        return next((d for k in a if (d := diff(a[k], b[k], k))), "")
    if key in TOL and a is not None and b is not None and abs(a - b) <= TOL[key] + 1e-9:
        return ""
    return "" if a == b and type(a) is type(b) or key == "freq_hz" and a == b else f"{key}: {a!r} vs {b!r}"


def same(a, b):
    if len(a) != len(b):
        return f"{len(a)} vs {len(b)} messages"
    return next((f"message {i}: {d}" for i, (x, y) in enumerate(zip(a, b)) if (d := diff(x, y))), "")


def noise(x, snr_db, seed=0, fs=FS):
    """``snr_db`` in 12.5 kHz, signal power 1."""
    rng = np.random.default_rng(seed)
    s = np.sqrt(fs / 12500 / 10 ** (snr_db / 10) / 2)
    return (0.1 * (x + s * (rng.standard_normal(len(x), np.float32) + 1j * rng.standard_normal(len(x), np.float32)))).astype(np.complex64)


def both(name, iq, slot=1, want=lambda m: True, quiet=False):
    """Same messages and the same voice from both; returns them."""
    iq.tofile(IQ)
    ref, pcm = run_py([iq], slot)
    got, audio, state, _ = run_cpp(slot=str(slot))
    d = same(ref, got)
    v = np.trunc(audio * 32768)                                     # the Python voice is int16
    err = 0.0
    if len(v) != len(pcm):
        d = d or f"voice: {len(pcm)} vs {len(v)} samples"
    elif len(v):
        err = float(np.sqrt(np.mean((v - pcm) ** 2.0) / max(1.0, np.mean(pcm.astype(float) ** 2))))
    ok = not d and want(got) and err < 0.02
    if not quiet or not ok:
        report(ok, name, d or f"{len(got)} messages equal, voice {len(v) / 8000:.2f} s" + (f", error {20 * math.log10(err + 1e-6):.0f} dB" if len(v) else ""))
    return got, audio, state


def ended(m):
    return [x["call"] for x in m if x["type"] == "call" and x["event"] == "end"]


def calls():
    call = S.repeater({2: S.call(9, 1234, 1.1)}, {}, 28)
    for snr, off, inv, dev, ppm in [(30, 0, False, 1, 0), (7, 0, False, 1, 0), (12, 2000, False, 1, 0), (12, -2000, True, 1, 0), (12, 300, False, .8, 60),
                                    (12, -300, False, 1.2, -60)]:
        want = lambda m: len(c := ended(m)) == 1 and (c[0]["dst"], c[0]["src"], c[0]["end"]) == (9, 1234, "terminator")
        _, _, st = both(f"call {snr} dB {off} Hz{' inverted' if inv else ''} x{dev} {ppm} ppm",
                        noise(S.modulate(call, FS * (1 + ppm * 1e-6), OFF + off, invert=inv, dev=dev), snr, seed=snr), want=want)
        sig = [s["signal"] for s in st if s["signal"]["locked"]]
        report(bool(sig) and sig[-1]["cc"] == 1 and sig[-1]["mode"] == "repeater" and sig[-1]["inverted"] == inv, "  state")
    for kind, slot, mode in (("MS", 1, "simplex"), ("TS1", 1, "direct"), ("TS2", 2, "direct")):
        iq = noise(S.modulate(S.mobile(S.call(77, 4321, 0.8, group=False, cc=3, kind=kind)), FS, OFF, tail=0.6), 12)
        both(f"one radio, {kind}", iq, slot, lambda m: [(c["slot"], c["mode"], c["cc"], c["dst"], c["src"]) for c in ended(m)] == [(slot, mode, 3, 77, 4321)])
    s = S.repeater(S.call(9, 1234, 2.2, headers=0, term=False), {}, 60)[:33 * 288]
    both("late entry, signal lost", noise(S.modulate(s, FS, OFF, tail=1.2), 15), want=lambda m: ended(m)[0]["late_entry"] and ended(m)[0]["end"] == "signal lost")
    both("two lone voice bursts", noise(S.modulate(S.mobile(S.call(9, 1, 0.36, headers=0, kind="TS1")[:2]), FS, OFF, tail=1.5), 15), want=lambda m: not m)
    # any block size, and the build with checked containers
    iq = noise(S.modulate(S.repeater({2: S.call(9, 1234, 1.1)}, {5: S.call(8, 77, 0.8)}, 28), FS, OFF), 12)
    iq.tofile(IQ)
    res = [run_cpp(block=n, cli=c, slot="auto")[1:4:2] for c, n in ((CLI, 1), (CLI, 4099), (CLI, 65536), (CLI, len(iq)), (CHECKED, 777))]
    report(all(r[1] == res[0][1] and (r[0] == res[0][0]).all() for r in res[:4]), "blocks of 1, 4099, 65536 and all", f"{len(res[0][0]) / 8000:.2f} s of voice")
    report(not same(*([m for m in map(json.loads, r[1].splitlines()) if m["type"] != "state"] for r in (res[0], res[4]))), "build with checked containers")
    for fs, off in ((2_048_000, 700_000), (2_400_000, -1_100_000), (2_400_000, 312_500), (1_024_000, 0), (1_000_000, 200_000), (250_000, -60_000)):
        noise(S.modulate(call, fs, off), 12, fs=fs).tofile(IQ)
        got = run_cpp(fs, 446_000_000, channel=446_000_000 + off)[0]
        report([(c["dst"], c["src"], c["end"]) for c in ended(got)] == [(9, 1234, "terminator")], f"{fs / 1e6} MS/s, channel at {off / 1e3:+} kHz")


def content():
    csbk = "55e105fbbde427040a68305294fdff57d75df5dcae42369824097da3bedb329255"           # captured, from ok-dmrlib (see tests/test_dmr.py)
    lc = "015149880ba01b3816406c80c46d5d7f77fd757e32990118206005a02341391033"
    tms = ("7abc3520240678e3a3436a8b55bdff57d75df5d55ed179b2304122624d0589a7bc", "430d22106233407c00b0219a55ddff57d75df5d6f1492a46d43d20c20b8291214b",
           "008a00da01b401400330180015ddff57d75df5d6f104025802700ae0250010001e")
    air = lambda h: C.DIBIT_SYM[C.bits(bytes.fromhex(h)).reshape(-1, 2) @ [2, 1]].astype(np.float32)
    send = lambda b, snr=20: noise(S.modulate(S.repeater(b, [], len(b) + 6), FS, OFF), snr)
    both("captured CSBK and message", send([*map(air, (csbk, csbk, *tms)), S.data_burst(9, C.bptc_encode(C.bits(S.IDLE)), 5)]),
         want=lambda m: m[-1]["name"] == "text message acknowledged (TMS)")
    both("captured encrypted LC", send([air(lc)] * 2 + [S.voice_burst(0, S.SILENCE * 3)]), want=lambda m: ended(m)[0]["encrypted"] and ended(m)[0]["dst"] == 9)
    for rate, conf in ((7, False), (7, True), (8, True), (8, False), (10, False), (10, True)):
        b = S.packet(S.udp(S.tms("Hola, ¿qué tal? <b>1</b>"), 4007), 1001, 1004, rate=rate, confirmed=conf)
        both(f"text, rate type {rate}{' confirmed' if conf else ''}", send(b, 13), want=lambda m: [x["text"] for x in m if x["type"] == "message"] == ["Hola, ¿qué tal? <b>1</b>"])
    b = S.packet(S.udp(S.tms("Hola"), 4007), 1001, 1004)
    del b[-2]
    both("damaged packet", send(b), want=lambda m: not any(x["type"] == "message" for x in m))
    alias = [S.call(214, 1000 + i, 1.8, extra=S.lc_alias(t, f)) for i, (f, t) in enumerate(((0, "Ana, workshop"), (1, "Muñoz 7"), (2, "Zoë 🚒 x"), (3, "Señal Ñ")))]
    got, *_ = both("aliases, position", send(sum(alias, []) + S.call(8, 9, 2.6, extra=[S.lc_gps(-33.86, 151.2), S.lc_gps(40.4168, -3.7038, 7)])))
    report([c["alias"] for c in ended(got)] == ["Ana, workshop", "Muñoz 7", "Zoë 🚒 x", "Señal Ñ", None], "  alias texts")
    rng = np.random.default_rng(6)
    # random control blocks, link controls and headers with valid check fields
    b = []
    for i in range(240):
        p = bytearray(rng.bytes(10))
        if i % 8:
            p[0], p[1] = p[0] & 0x3F, 0
        if i % 5 == 0:
            p[0], p[2], p[3] = 0x30 | i // 5 % 9, 0xFF, p[3] | 0xF0
            b += [S.crc_burst(4, bytes(p)), S.crc_burst(5, bytes([0x80 | p[4] & 0x3F, 0, p[5] & 15]) + rng.bytes(7))]
        else:
            b.append(S.crc_burst(3, bytes(p)))
    both("random CSBK and MBC", send(b))
    b = []
    for i in range(150):
        p = bytearray(rng.bytes(9))
        p[0], p[1] = (p[0] & 0x3F if i % 3 else p[0]), (0 if i % 4 else p[1])
        b += [S.lc_burst(bytes(p), term=i % 7 == 6), S.crc_burst(6, rng.bytes(10)), S.crc_burst(0, rng.bytes(10))][: 1 + i % 3]
    both("random LC, headers, PI", send(b))
    b = []
    for i in range(12):
        x = [bytes([rng.integers(0, 9) if i % 2 else rng.integers(0, 64), 0]) + rng.bytes(7) for _ in range(3)]
        b += S.call(5, 6 + i, 1.1, extra=x, cc=i)
    both("random embedded LC", send(b))
    b = [S.data_burst(dt, rng.integers(0, 2, 196, dtype=np.uint8)) for dt in (11, 12, 15, 11, 13, 7, 8, 10)]
    both("other data types", send([S.data_burst(9, C.bptc_encode(C.bits(S.IDLE)))] * 3 + b))
    slc = [S.repeater([], [], 6, slc=C.from_int(int(v), 28)) for v in [0x2ABCDEF, 0x3123456, 0x1F20000, 0x0000000, 0x7654321]]
    got, _, st = both("short LC", noise(S.modulate(np.concatenate(slc), FS, OFF), 20))
    report(st[-1]["activity"] is not None and st[-1]["site"] is not None, "  site and activity in the state")
    # short data in every format, valid and broken; other packets
    enc = {0: None, 1: None, 2: None, 12: "iso8859-10", 13: "iso8859-11", 14: "iso8859-13", 18: "utf-8", 19: "utf-16", 20: "utf-16-be", 21: "utf-16-le", 22: "utf-32",
           23: "utf-32-be", 24: "utf-32-le"} | {2 + i: f"iso8859-{i}" for i in range(1, 10)}
    for part in range(3):
        b = []
        for dd in list(range(part, 27, 3)):
            t = ("Hi " + rng.bytes(8).decode("latin-1") if part else "Text\u00a0é ") + chr(rng.integers(0x20, 0x250))
            b += S.packet(t.encode(enc.get(dd) or "utf-8", "ignore"), 7, 8, dd=dd, sap=10, preambles=1)
            b += S.packet(rng.bytes(rng.integers(2, 21)), 7, 8, dd=dd, sap=10, preambles=0)
            b += S.packet(b"\0\1" + "BCD \u20ac \ud83d\ude92".encode("utf-16-le", "surrogatepass"), 7, 9 + dd, dd=1, sap=10, preambles=0)
        both(f"short data formats, part {part + 1}", send(b, 25))
    b = []
    for i in range(16):
        port, t = (4007, 5016, 99, 0)[i % 4], S.tms("Ünï %d 🚒" % i, i)
        body = t if i % 4 != 1 else "Direct ñ".encode("utf-16-be")
        head = rng.bytes(3) + (bytes([i & 1, 0]) + bytes(0 if i & 1 else 2) + port.to_bytes(2, "big") if i < 8 else bytes([1, 1 + i % 4]))
        b += S.packet(head + body, 20 + i, 30, sap=3, preambles=0)
        b += S.packet(S.udp(body if i % 3 else rng.bytes(9), port), 50 + i, 30, group=True, preambles=0, rate=(7, 8)[i & 1])
        b += S.packet(bytes([0x40 | i, 0, 0, 40, 0, 0, 0, 0, 9, 17]) + rng.bytes(26), 90 + i, 30, preambles=0, rate=8)
        b += S.packet(rng.bytes(9), 70 + i, 30, sap=i, preambles=0)
    both("UDP, compressed UDP, other SAPs", send(b, 25))


def voice():
    from make_demo_dmr import babble
    for name, kw, snr in (("voice", {}, 20), ("voice, 7 dB", {}, 7), ("voice, late entry", {"headers": 0}, 20)):
        both(name, noise(S.modulate(S.repeater(S.call(9, 1234, 4, frames=babble(4, 50, 3), **kw), {}, 74), FS, OFF), snr, seed=2))
    long = noise(S.modulate(S.repeater(S.call(9, 1234, 28.8, frames=babble(28.8, 50, 9)), {}, 486), FS, OFF), 15)
    _, a, _ = both("long call", long)
    report(len(a) == 160 * 1440, "  nothing lost", f"{160 * 1440 - len(a)} samples lost, {160 * 1440 - len(run_py([long], framer=Framer)[1])} by the original Python")
    del long
    rng = np.random.default_rng(3)
    fr = rng.integers(0, 2, (66, 216), dtype=np.uint8)
    both("voice, random bits", noise(S.modulate(S.repeater(S.call(9, 1234, 4, frames=lambda i: fr[i % 66]), {}, 74), FS, OFF), 20, seed=2))
    two = S.repeater(S.call(9, 1, 2.2, frames=babble(3, 50, 3)), {8: S.call(8, 2, 3.6, frames=babble(4, 60, 4))}, 76)
    iq = noise(S.modulate(two, FS, OFF), 20)
    got = [len(both(f"voice on both slots, slot {n}", iq, n)[1]) for n in (1, 2)]
    auto = run_cpp(slot="auto")[1]
    report(got == [160 * 108, 160 * 180] and got[0] < len(auto) < sum(got), "  automatic", f"slot 1 {got[0]}, slot 2 {got[1]}, automatic {len(auto)} samples")
    pi = bytes([0x21, 0x10, 5]) + bytes(7)
    for kw in (dict(so=0x40), dict(so=0x40, headers=0), dict(pi=pi), dict(pi=pi, headers=0)):
        _, a, _ = both("encrypted " + ",".join(kw), noise(S.modulate(S.repeater(S.call(9, 1234, 1.8, **kw), {}, 40), FS, OFF), 20), want=lambda m: ended(m)[0]["encrypted"])
        report(not len(a) and not len(run_cpp(slot="auto")[1]), "  no voice")
    lc = bytes([0, 0x22, 0, 0, 0, 9, 0, 4, 1])
    _, a, _ = both("unknown manufacturer", noise(S.modulate(S.repeater([S.lc_burst(lc)] * 2 + S.call(1, 2, 1.1, headers=0, term=False)[:6], {}, 16), FS, OFF), 20))
    report(not len(a), "  no voice")


def stream(name, gen, slot, want):
    """Long signals, a second at a time."""
    n = 0

    def tee():
        nonlocal n
        with open(IQ, "wb") as f:
            for x in gen:
                n += len(x)
                x.tofile(f)
                yield x
    ref, pcm = run_py(tee(), slot)
    got, audio, state, _ = run_cpp(slot=str(slot))
    d = same(ref, got) or ("" if len(pcm) == len(audio) else "voice length")
    report(not d and want(got), name, d or f"{n / FS:.0f} s, {len(got)} messages equal, voice {len(audio) / 8000:.1f} s, load {loads[-1] * 100:.1f} % of a core")


def demo():
    rng = np.random.default_rng(4)
    white = lambda a: (a * (rng.standard_normal(32 * 32768, np.float32) + 1j * rng.standard_normal(32 * 32768, np.float32))).astype(np.complex64)
    d = S.DmrDemo()
    zero = np.zeros(1, np.complex64)

    def script():
        for i in range(42):
            x = d.render(CENTER, FS, np.arange(i * 32 * 32768, (i + 1) * 32 * 32768))
            yield (zero if x is None else x) + white(0.05)
    stream("demo script of web-sdr", script(), 1, lambda m: len(ended(m)) == 7 and sum(x["type"] == "message" for x in m) == 2)


def silence():
    rng = np.random.default_rng(5)
    gen = ((0.3 * (rng.standard_normal(32 * 32768, np.float32) + 1j * rng.standard_normal(32 * 32768, np.float32))).astype(np.complex64) for _ in range(75))
    stream("noise", gen, 1, lambda m: not m)
    t = np.arange(FS * 4)
    fm = np.exp(1j * (2 * np.pi * OFF / FS * t + 3 * np.sin(2 * np.pi * 700 / FS * t))).astype(np.complex64)
    both("analogue FM", noise(fm, 20), want=lambda m: not m)
    both("carrier without noise", np.exp(2j * np.pi * OFF / FS * t).astype(np.complex64), want=lambda m: not m)
    both("nothing at all", np.zeros(FS * 2, np.complex64), want=lambda m: not m)


def limit():
    for name, kw in (("with header", {}), ("late entry", {"headers": 0})):
        x = S.modulate(S.repeater({2: S.call(9, 1234, 1.8, **kw)}, {}, 40), FS, OFF)
        for snr in (5, 4, 3):
            hits = [0, 0]
            for seed in range(20):
                iq = noise(x, snr, seed=100 + seed)
                iq.tofile(IQ)
                for i, m in enumerate((run_py([iq], framer=Framer)[0], run_cpp()[0])):
                    hits[i] += any((c["dst"], c["src"]) == (9, 1234) for c in ended(m))
            report(hits[1] >= hits[0] - 1, f"{name}, {snr} dB", f"Python {hits[0]} / 20, C++ {hits[1]} / 20")


for g in GROUPS:
    {"calls": calls, "content": content, "voice": voice, "demo": demo, "noise": silence, "limit": limit}[g]()
print(f"load: median {np.median(loads) * 100:.1f} % of a core; {'all ok' if not bad else f'{bad} FAILED'}")
sys.exit(bad > 0)
