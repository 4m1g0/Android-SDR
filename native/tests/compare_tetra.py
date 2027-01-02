"""Compares the C++ TETRA decoder with the Python original on synthetic signals.

    <web-sdr>/.venv/bin/python native/tests/compare_tetra.py <web-sdr> <directory of the test programs> [name of a test]
"""
import json
import re
import subprocess
import sys
import tempfile
from fractions import Fraction
from pathlib import Path

import numpy as np
from scipy import signal

sys.path[:0] = [sys.argv[1], str(Path(__file__).resolve().parent)]
from make_demo_tetra import CHANNEL, cell, cmce, encode_speech, modulate, speech_like, symbols_of  # noqa: E402
from tetra_sdr import codec, coding as cd, phy, synth as sy  # noqa: E402
from tetra_sdr.decoder import Decoder  # noqa: E402

BIN, ONLY = Path(sys.argv[2]), sys.argv[3] if len(sys.argv) > 3 else ""
FS, OFF, BLOCK = 1_800_000, 250_000, 65536
bad = 0
TMP = tempfile.TemporaryDirectory()


def check(ok, text):
    global bad
    bad += not ok
    print("ok  " if ok else "FAIL", text, flush=True)


def pad_end(iq):
    return np.concatenate([iq, np.zeros(len(iq) // 50 + 200_000, np.complex64)])


def python(iq, fs=FS, offset=OFF):
    """(events, traffic frames) of the Python decoder.  It only takes multiples of 72 kHz."""
    events, frames = [], []

    class Sink:
        def tick(self, t):
            pass

        def frame(self, key, type4, t):
            frames.append((key[0], key[1], "".join(map(str, type4))))
    dec = Decoder(lambda e: events.append((e.kind, e.text, e.data)))
    dec.voice = Sink()
    fe, finder = phy.Frontend(fs, offset), phy.BurstFinder()
    n = 262_144 - 262_144 % 25
    for a in range(0, len(iq), n):
        for b in finder.feed(fe.process(iq[a:a + n])):
            dec.process(b)
            finder.mode_hint = dec.mode
    return events, frames, dec.state


def cpp(iq, *settings, fs=FS, offset=OFF, block=BLOCK, prog="tetra_cli", center=CHANNEL - OFF, everything=True):
    f = Path(TMP.name) / "iq"
    iq.astype(np.complex64).tofile(f)
    out = subprocess.run([str(BIN / prog), str(f), str(fs), str(center), str(block), f"{f}.f32", f"channel_hz={center + offset}",
                          f"all_events={int(everything)}", *settings], capture_output=True, text=True, encoding="utf-8", errors="strict")
    if out.returncode:
        raise SystemExit(f"{prog} failed: {out.returncode} {out.stderr}")
    lines = out.stdout.rstrip("\n").split("\n")          # not splitlines(): the texts can have any character
    msgs = [json.loads(x) for x in lines if x.startswith("{")]
    load = float(lines[-1].split()[1])
    ev = [m for m in msgs if m["type"] == "event"]
    frames = [(m["timeslot"], m["aach"]["field1"], bin(int("1" + m["bits"], 16))[3:]) for m in ev if m["event"] == "traffic" and "bits" in m]
    return ev, frames, [m for m in msgs if m["type"] == "state"], np.fromfile(f"{f}.f32", np.float32), load


def plain(ev):
    """Events of either decoder in the same form (no times, frequency errors nor traffic marks)."""
    out = []
    for e in ev:
        kind, text, data = e if isinstance(e, tuple) else (e["event"], e["text"], {k: v for k, v in e.items() if k not in ("type", "event", "t", "text")})
        if kind != "traffic":
            out.append((kind, re.sub(r"  freq error.*", "", text), json.dumps(data, sort_keys=True, default=int)))
    return out


def same(name, iq, **kw):
    a, b = python(iq), cpp(iq, **kw)
    pa, pb = plain(a[0]), plain(b[0])
    ok = pa == pb and a[1] == b[1]
    check(ok and len(pa) > 0, f"{name}: events {len(pb)} vs {len(pa)}, traffic bursts {len(b[1])} vs {len(a[1])}, freq error "
          f"{(b[2][-1]['freq_error_hz'] or 0):.0f} vs {a[2].freq_error_hz:.0f} Hz, load {b[4] * 100:.1f} %")
    if not ok:
        for x, y in zip(pa, pb):
            if x != y:
                print("  python", x, "\n  c++   ", y)
                break
    return a, b


def test_signals():
    for cfo in (-2500, 0, 2500):
        same(f"TMO, -3 dB, {cfo:+d} Hz", pad_end(sy.make_downlink(seconds=4.0, snr_db=-3, cfo_hz=cfo)))
        iq = pad_end(sy.make_downlink(seconds=4.0, snr_db=-8, cfo_hz=cfo))
        a, b = plain(python(iq)[0]), plain(cpp(iq)[0])
        check(len(b) >= len(a), f"TMO, -8 dB, {cfo:+d} Hz: events {len(b)} vs {len(a)}")
    for cfo in (-2500, 2500):
        same(f"DMO, -6 dB, {cfo:+d} Hz", pad_end(sy.make_dmo_sync(cfo_hz=cfo)))


def test_algorithm():
    """The encryption algorithm, in every message that says it: the same events, and the state says it too."""
    for name, mm, want in (("reject", sy.location_reject(1), ("3", 1, "TEA2", None)), ("command", sy.location_command(0, 2, 9), ("2", 0, "TEA1", 9)),
                           ("accept", sy.location_accept(4), ("3", 4, "TEA5", None)), ("OTAR CCKX", sy.otar_cckx(6), ("3", 6, "TEA7", None)),
                           ("OTAR NEWCELL-X", sy.otar_cckx(9, True), ("3", 9, "proprietary (KSG 9)", None)), ("reject in clear", sy.location_reject(None), ("3", None, None, None))):
        a, b = same(f"algorithm, {name}", pad_end(sy.make_downlink(seconds=3.0, snr_db=-3, enc=1, security=int(want[0]), mm=mm)))
        s = b[2][-1]
        check((s["security_class"], s["ksg"], s["algorithm"], s["key_number"]) == want and (a[2].security_class, a[2].ksg, a[2].key_number) == (want[0], want[1], want[3]),
              f"  state {s['security_class']} {s['algorithm']} {s['key_number']}")
    for enc, sc in ((2, "2-A"), (3, "2-B"), (1, "2-C"), (0, None)):
        a, b = same(f"algorithm, DMO {sc}", pad_end(sy.make_dmo_sync(enc=enc, ksg=2, sckn=32)))
        got = {(s["encryption"], s["security_class"], s["algorithm"], s["key_number"]) for s in b[2] if s["mode"] == "DMO"}
        check(got == {(True, sc, "TEA3", 32) if enc else (False, None, None, None)}, f"  state {got}")


def test_rates():
    iq = pad_end(sy.make_downlink(seconds=4.0, snr_db=-3))
    ref = plain(python(iq)[0])
    for fs in (1_024_000, 2_048_000, 2_400_000):
        r = Fraction(fs, FS)
        x = signal.resample_poly(iq, r.numerator, r.denominator)
        for off in (0, 1) if fs == 2_400_000 else (0,):           # 1: the channel close to the edge of the band
            offset = 1_100_000 if off else OFF
            y = x * np.exp(2j * np.pi * (offset - OFF) / fs * np.arange(len(x)))
            b = cpp(y, fs=fs, offset=offset)
            check(plain(b[0]) == ref, f"{fs / 1e6} MS/s, channel at {offset / 1e3:+.0f} kHz: events {len(plain(b[0]))} vs {len(ref)}, load {b[4] * 100:.1f} %")


def test_drift():
    calls = [dict(tn=1, start=100, frames=list(np.random.default_rng(1).integers(0, 2, (60, 432)).astype(np.uint8)), group=1, talker=2, id=3, usage=7)]
    sym = symbols_of(cell(calls, 500))
    for ppm in (-60, 60):
        same(f"clock error {ppm:+d} ppm", pad_end(modulate(sym, FS, OFF, 1000, 0, ppm=ppm)))


def test_noise():
    """Near the limit: correct blocks and bit errors of the traffic, several signals."""
    rng = np.random.default_rng(5)
    for snr in (-11, -13, -15):
        tot = {"python": np.zeros(4), "c++": np.zeros(4)}
        for seed in range(3):
            frames = list(rng.integers(0, 2, (50, 432)).astype(np.uint8))
            iq = pad_end(sy.make_voice_call(frames, snr_db=snr, cfo_hz=[-2500, 900, 2500][seed], seed=seed))
            sent = np.array(frames)
            a, b = python(iq), cpp(iq)
            for who, ev, fr, st in (("python", a[0], a[1], (a[2].bursts_ok, a[2].bursts_bad)), ("c++", b[0], b[1], (b[2][-1]["bursts_ok"], b[2][-1]["bursts_bad"]))):
                got = np.array([[int(c) for c in f[2]] for f in fr if f[0] == 1 and f[1] == 5]).reshape(-1, 432)
                errs = [np.mean(sent != g, axis=1).min() for g in got]
                good = [e for e in errs if e < 0.25]
                tot[who] += (len(good), sum(good), st[0], st[1])
        res = {k: (int(v[0]), v[1] / max(v[0], 1) * 100, int(v[2]), int(v[3])) for k, v in tot.items()}
        p, c = res["python"], res["c++"]
        check(c[0] >= p[0] * 0.98 - 1 and c[1] <= p[1] * 1.05 + 0.1 and c[2] >= p[2] * 0.98,
              f"noise {snr} dB: traffic bursts {c[0]} vs {p[0]} of 150, bit errors {c[1]:.2f} vs {p[1]:.2f} %, good blocks {c[2]} vs {p[2]}, bad {c[3]} vs {p[3]}")


def test_silence():
    rng = np.random.default_rng(9)
    n = FS * 12
    for name, iq in (("noise", 0.1 * (rng.standard_normal(n, np.float32) + 1j * rng.standard_normal(n, np.float32))),
                     ("carrier", 0.5 * np.exp(2j * np.pi * (OFF + 700) / FS * np.arange(n)) + 0.001 * rng.standard_normal(n)),
                     ("zeros", np.zeros(n)), ("full scale random bits", (rng.integers(0, 2, n) * 2.0 - 1) + 1j * (rng.integers(0, 2, n) * 2.0 - 1))):
        b = cpp(iq)
        check(not b[0] and not len(b[3]) and not any(s["lock"] for s in b[2]), f"{name}: no sync, events {len(b[0])}, load {b[4] * 100:.1f} %")


def two_calls(voice):
    calls = [dict(tn=2, start=100, frames=voice[:50], group=1001, talker=11, id=70, usage=5),
             dict(tn=4, start=140, frames=voice[50:110], group=1002, talker=12, id=71, usage=6),
             dict(tn=3, start=180, frames=voice[:60], group=1003, talker=13, id=72, usage=7, encrypted=1)]
    return cell(calls, 640, sds=[(90, 5, 6, "HOLA")])


def test_voice():
    pcm = speech_like(6.6)
    voice = encode_speech(pcm)
    if voice is None or not codec.binaries():
        print("skip voice: no ETSI codec")
        return
    import ctypes
    lib = ctypes.CDLL(str(BIN / "libtetra_codec.so"))
    lib.tetra_codec_new.restype = ctypes.c_void_p
    lib.tetra_codec_decode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p]
    rng = np.random.default_rng(3)
    noisy = [f ^ (rng.random(432) < p).astype(np.uint8) for f, p in zip(voice, np.linspace(0, 0.12, len(voice)))]
    streams = [voice, noisy, voice[::-1]]
    ref = [codec.SpeechDecoder().decode(s) for s in streams]
    ctx = [lib.tetra_codec_new() for _ in streams]
    out, crc = [[] for _ in streams], [0, 0, 0]
    for i in range(len(voice)):                    # interleaved: every stream has its own state
        for k, s in enumerate(streams):
            p = np.zeros(480, np.int16)
            crc[k] += lib.tetra_codec_decode(ctx[k], s[i].tobytes(), p.ctypes.data)
            out[k].append(p)
    check(all(np.array_equal(np.concatenate(o), r[0]) for o, r in zip(out, ref)) and [c / 2 / len(voice) for c in crc] == [r[1] for r in ref],
          f"codec: 3 interleaved streams of {len(voice)} bursts bit-exact with the ETSI programs, bad frames {[round(r[1], 2) for r in ref]}")

    iq = pad_end(modulate(symbols_of(two_calls(voice)), FS, OFF, 1200, 3))
    a, b = same("cell with three calls", iq)
    want = {tn: codec.SpeechDecoder().decode([np.array(list(map(int, f[2])), np.uint8) for f in a[1] if f[0] == tn])[0] for tn in (2, 4)}
    for tn in (2, 4):
        got = np.round(cpp(iq, f"slot={tn}")[3] * 32768).astype(np.int16)
        check(np.array_equal(got, want[tn]), f"voice of slot {tn}: {len(got)} samples bit-exact with the Python chain")
    check(not len(cpp(iq, "slot=3")[3]), "encrypted call: no audio")
    auto = np.round(b[3] * 32768).astype(np.int16)
    k = len(want[2])
    tail = auto[k:]
    check(np.array_equal(auto[:k], want[2]) and len(tail) > 480 and np.array_equal(tail, want[4][len(want[4]) - len(tail):]),
          f"automatic: the whole first call ({k} samples), then the rest of the second ({len(tail)} of {len(want[4])})")
    st = max(b[2], key=lambda s: sum(x["active"] for x in s["slots"]))
    rows = [(x["group"], x["talker"], x["encrypted"], x["voice"]) for x in st["slots"][1:]]
    check(rows == [(1001, 11, False, True), (1003, 13, True, False), (1002, 12, False, True)], f"state of the slots {rows}")
    nv = cpp(iq, prog="tetra_cli_novoice")
    check(plain(nv[0]) == plain(b[0]) and not len(nv[3]) and not nv[2][-1]["codec"], "without the codec: the same events, no audio")
    hidden = [dict(tn=2, start=100, frames=voice[:60], group=1001, talker=11, id=70, usage=5, aie=1)]
    x = cpp(pad_end(modulate(symbols_of(cell(hidden, 420, cell_encryption=1)), FS, OFF, 0, 3)), "slot=2", everything=False)
    marks = [s["slots"][1]["encrypted"] for s in x[2] if s["slots"][1]["active"]]
    check(marks and all(marks) and not len(x[3]) and any(e.get("encrypted") for e in x[0]), f"encrypted air interface: marked in {sum(marks)} states, no audio")
    dmo = dmo_call(voice[:50])
    x = cpp(pad_end(modulate(dmo, FS, OFF, -800, 3)))
    want = codec.SpeechDecoder().decode(voice[:50])[0]
    got = np.round(x[3] * 32768).astype(np.int16)
    check(np.array_equal(got, want), f"DMO voice (not in Python): {len(got)} samples, group/talker {[s['slots'][0]['group'] for s in x[2]][len(x[2]) // 2]}")


def dmo_call(frames, coded=False):
    """DM-SETUP bursts, then one traffic burst per frame in slot 1 and a synchronisation burst in frame 18.
    coded: the frames are the 268 bits of a signalling block."""
    src, dst = 0xABCD, 0x123
    scr = cd.scrambler_init_dmo(9, src)
    s1 = sy.pad(sy.cat(sy.b(12, 4), sy.b(0, 2), sy.b(0, 2), sy.b(1, 1), sy.b(0, 1), sy.b(0, 2), sy.b(0, 2), sy.b(5, 5), sy.b(0, 2)), 60)
    s2 = sy.pad(sy.cat(sy.b(0, 10), sy.b(1, 1), sy.b(0, 1), sy.b(0, 2), sy.b(1, 2), sy.b(dst, 24), sy.b(1, 2), sy.b(src, 24), sy.b(214, 10), sy.b(9, 14), sy.b(6, 5)), 124)
    sync = np.zeros(510, np.uint8)
    sync[94:214] = cd.encode_punctured(s1, 3, cd.SCH_S[1], 120)
    sync[214:252] = phy._bits(phy.STS)
    sync[252:468] = cd.encode_punctured(s2, 3, cd.SCH_H[1], 216)
    todo, sym, mod, rng = list(frames), [], sy.Modulator(), np.random.default_rng(1)
    for s in range(4 * (len(frames) + 12)):
        if s % 4:
            sym.append(np.zeros(255, complex))
        elif s // 4 < 3 or s // 4 % 18 == 17:
            sym.append(mod.symbols(sync))
        elif todo:
            b = rng.integers(0, 2, 510).astype(np.uint8)
            t = todo.pop(0)
            t = cd.encode_punctured(t, scr, cd.SCH_F[1], 432) if coded else cd.scramble(t, scr)
            b[14:230], b[230:252], b[252:468] = t[:216], phy._bits(phy.NTS1), t[216:]
            sym.append(mod.symbols(b))
        else:
            sym.append(np.zeros(255, complex))
    return np.concatenate([np.zeros(300, complex)] + sym)


def random_pdu(rng):
    """Mostly valid PDUs with random contents, to reach every branch of the parser."""
    r = lambda n: rng.integers(0, 2, n).astype(np.uint8)  # noqa: E731
    kind = rng.integers(0, 12)
    if kind == 0:
        return r(268)
    if kind == 1:                                  # broadcast
        return sy.cat(sy.b(2, 2), sy.b(rng.integers(0, 4), 2), r(264))
    if kind in (2, 3):                             # fragments
        start = sy.cat(sy.b(0, 2), sy.b(rng.integers(0, 2), 1), sy.b(0, 4), sy.b(63, 6), sy.b(1, 3), r(24), sy.b(0, 3), sy.b(2, 4), sy.b(2, 3), sy.b(15, 5), r(216))
        return start[:268] if kind == 2 else sy.cat(sy.b(1, 2), sy.b(rng.integers(0, 2), 1), r(2), sy.b(rng.integers(5, 40), 6), sy.b(0, 2), r(255))[:268]
    if kind in (4, 5):                             # SDS text in every coding scheme
        chars = rng.integers(0, 256, rng.integers(1, 12))
        body = sy.cat(sy.b([2, 9, 0x82, 0x89][rng.integers(0, 4)], 8), *([] if kind == 4 else [sy.b(0, 4), r(12)]),
                      sy.b(rng.integers(0, 2), 1), sy.b(rng.choice([k for k in range(30) if k != 26]), 7), *[sy.b(int(c), 8) for c in chars])
        return cmce(int(rng.integers(1, 1 << 24)), sy.cat(sy.b(2, 4), sy.b(2, 3), sy.b(15, 5), sy.b(1, 2), r(24), sy.b(3, 2), sy.b(len(body), 11), body))
    pdu = sy.cat(sy.b(rng.choice([0, 1, 2, 3]), 4), r(rng.integers(0, 3)), sy.b(2, 3), sy.b(rng.integers(0, 20), 5), r(rng.integers(0, 120)))
    if kind == 6:                                  # with the LLC checksum
        body = sy.cat(sy.b(2, 3), sy.b(rng.integers(0, 17), 5), r(60))
        reg = 0xFFFFFFFF
        for x in body:
            y = int(x) ^ (reg & 1)
            reg = (reg >> 1) ^ (0xEDB88320 if y else 0)
        reg ^= 0xFFFFFFFF
        pdu = sy.cat(sy.b(6, 4), body, [(reg >> i) & 1 for i in range(32)])
    out = cmce(int(rng.integers(1, 1 << 24)), pdu, usage=5 if kind == 7 else None, alloc=sy.cat(sy.b(1, 1), r(22), sy.b(1, 2)) if kind == 8 else None)
    if kind == 9:
        out[4:6] = r(2)                            # encryption mode
    if kind == 10:
        out[rng.integers(0, 40, 3)] ^= 1
    return out


def random_mm(rng):
    """Registration and key messages with random contents."""
    r = lambda n: rng.integers(0, 2, n).astype(np.uint8)  # noqa: E731
    kind, ptype = rng.integers(0, 3), int(rng.choice([0, 5, 6, 7, rng.integers(0, 16)]))
    body = r(rng.integers(0, 200))
    if ptype == 0 and len(body) > 8:
        body[:8] = sy.cat(sy.b(15, 4), sy.b(int(rng.choice([0, 4, 1])), 4))
    if ptype == 5 and kind:
        body = sy.cat(sy.location_accept(int(rng.integers(0, 16)))[11:], r(rng.integers(0, 40)))
        body[rng.integers(0, len(body))] ^= 1
    return cmce(int(rng.integers(1, 1 << 24)), sy.mm_pdu(ptype, body))


def test_parser():
    parser("random PDUs", random_pdu, np.random.default_rng(11))


def test_registration():
    a = parser("random registration messages", random_mm, np.random.default_rng(12), dmo=False)
    said = {e[2]["mm"] for e in a[0] if "ksg" in e[2]}
    check(len(said) == 4, f"  algorithm said in {sorted(said)}")


def parser(name, random_pdu, rng, dmo=True):
    scr = cd.scrambler_init_tmo(214, 9, 17)
    bits = []
    for s in range(72 * 25):
        tn, fn, mn = s % 4 + 1, (s // 4) % 18 + 1, (s // 72) % 60 + 1
        if fn == 18 and tn == 1:
            bits.append(sy.build_burst("SB", scr, sb=sy.sync_pdu(17, 0, fn, mn, 214, 9), aach=sy.aach_bits(), bkn2=sy.sysinfo_pdu(1000 + mn, 3, mn % 4, 1)))
        elif s % 5:
            bits.append(sy.build_burst("NDB1", scr, aach=sy.aach_bits(), sch_f=random_pdu(rng)))
        else:
            a = int(rng.integers(0, 2))
            bits.append(sy.build_burst("NDB2", scr, aach=sy.aach_bits(a, 9 * a, 0), bkn=random_pdu(rng)[:124], bkn2=random_pdu(rng)[:124]))
    iq = pad_end(modulate(symbols_of(bits), FS, OFF, 0, 0))
    a, _ = same(name, iq, prog="tetra_cli_checked")
    if not dmo:
        return a
    pdus = [sy.cat(sy.b(0 if i % 8 else 1, 2), rng.integers(0, 2, 266)) for i in range(300)]
    same("random DMO PDUs", pad_end(modulate(dmo_call(pdus, True), FS, OFF, 500, 3)), prog="tetra_cli_checked")
    print("     ", {k: sum(e[0] == k for e in a[0]) for k in ("call", "sds", "mac", "sysinfo", "carrier")})


def test_blocks():
    voice = encode_speech(speech_like(6.6)) or list(np.random.default_rng(1).integers(0, 2, (110, 432)).astype(np.uint8))
    iq = pad_end(modulate(symbols_of(two_calls(voice)), FS, OFF, 1800, -8))
    keep = lambda b: ([{k: v for k, v in e.items() if k != "t"} for e in b[0]], b[1], b[3].tobytes())  # noqa: E731
    ref = keep(cpp(iq))
    for block in (263, 1777, 16384, 100_001, 1_000_003):
        x = cpp(iq, block=block)
        check(keep(x) == ref, f"blocks of {block}: the same events ({len(x[0])}) and audio ({len(x[3])} samples), load {x[4] * 100:.1f} %")
    x = cpp(iq, everything=False)
    print("      events without repetitions:", len(x[0]), "of", len([e for e in ref[0] if e["event"] != "traffic"]))


for name, f in list(globals().items()):
    if name.startswith("test_") and ONLY in name:
        f()
print(f"{bad} failures")
sys.exit(bool(bad))
